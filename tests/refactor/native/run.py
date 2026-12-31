"""RFCORE-01. Build an isolated Windows x64 shipping SDK and exercise one D3D12 sprite.

Run python -B tests/refactor/native/run.py --out <new external directory>
[--vs-root <VS 2022>] [--dxc <x64 dxc.exe>]. Reserve the Windows GPU first.
--build-only skips all GPU execution and records no pixel or presentation verdict.
"""
import argparse
import importlib.util
import json
from pathlib import Path
import re
import shutil
import sys

from link_audit import audit

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
LIBRARY = ROOT / "tests/library"
DRIVER = LIBRARY / "resources/graphics/build_windows.py"
SPEC = importlib.util.spec_from_file_location("graphics_windows", DRIVER)
gfx = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(gfx)
require, digest, inventory, write = gfx.require, gfx.digest, gfx.inventory, gfx.write


def stage(work):
    """Snapshot producers, a separate application and the exact runner sources."""
    source = work / "source"
    gfx.stage_provider(source)
    for part in ("cmake/library", "engine/library", "engine/asset/library", "engine/scene/library"):
        shutil.copytree(ROOT / part, source / part, dirs_exist_ok=True)
    for part in ("cmake/NovaMsvcIncludes.cmake", "engine/asset/private/sha256.hpp",
                 "engine/bridges/resources/resource_service.cpp", "engine/bridges/scene/world_service.cpp",
                 "engine/bridges/scene/world_draw.cpp"):
        (source / part).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(ROOT / part, source / part)
    app = work / "app"
    app.mkdir()
    files = [HERE / name for name in ("main.cpp", "store.cpp", "CMakeLists.txt", "assets.hpp")]
    files.extend(LIBRARY / "resources/project" / name for name in ("io.hpp", "io.cpp"))
    for path in files:
        shutil.copyfile(path, app / path.name)
    drivers = [Path(__file__), HERE / "assets.py", HERE / "link_audit.py", DRIVER, gfx.HELPER,
               Path(gfx.lifetime.__file__), Path(gfx.embed.__file__)]
    inputs = {"source": inventory(source), "app": inventory(app),
              "scripts": {p.resolve().relative_to(ROOT).as_posix(): digest(p) for p in drivers}}
    require(all(digest(ROOT / p) == sha for p, sha in inputs["source"].items()), "source drift during staging")
    require(all(digest(p) == inputs["app"][p.name] for p in files), "consumer drift during staging")
    write(work / "inputs.json", inputs)
    return inputs


def configure(run, name, project, build, prefixes, *flags):
    run(name + "-configure", "cmake", "-S", project, "-B", build, *gfx.lifetime.OPTIONS,
        *gfx.lifetime.search_paths(*prefixes),
        f"-DCMAKE_PROJECT_INCLUDE={(run.work / 'records.cmake').as_posix()}", *flags)


def install(run, dxc):
    work = run.work
    source = work / "source"
    prefix = work / "provider"
    runtime = prefix / "runtime"
    resources = prefix / "resources"
    packages = (
        ("runtime", "cmake/library", (), ()),
        ("resources", "engine/asset/library", (runtime,),
         ("-DNOVA_RESOURCES_WORLD=OFF", "-DNOVA_RESOURCES_SHIPPING_STRIP=ON")),
        ("direct", "engine/library/direct", (runtime, resources),
         (f"-DNOVA_DXC={dxc.as_posix()}", f"-DPython3_EXECUTABLE={Path(sys.executable).as_posix()}")),
        ("world", "engine/scene/library", (runtime,), ()),
    )
    for name, project, roots, flags in packages:
        build = work / "build" / name
        configure(run, name, source / project, build, roots, *flags)
        gfx.compile_checked(run, name, build, source, *(p / "include" for p in roots))
        run(name + "-install", "cmake", "--install", build, "--prefix", prefix / name)
    sdk = work / "sdk"
    sdk.mkdir()
    for name in ("runtime", "resources", "direct"):
        (prefix / name).rename(sdk / name)
    # The optional producer is available only to the negative consumer.
    (prefix / "world").rename(work / "extra")
    source.rename(work / "retired-source")
    (work / "build").rename(work / "retired-build")
    files = inventory(sdk)
    require({Path(p).name for p in files if p.endswith(".lib")} ==
            {"nova_runtime.lib", "nova_resources.lib", "nova_direct.lib"}, "unexpected shipping archives")
    require({Path(p).name for p in files if p.endswith(".hpp")} ==
            {"runtime.hpp", "frame.hpp", "resources.hpp", "resources_change.hpp", "direct.hpp"},
            "unexpected shipping headers")
    symbols = run("direct-symbols", "dumpbin", "/symbols", sdk / "direct/lib/nova_direct.lib")
    require("Open@direct@nova" in symbols and "Draw@direct@nova" in symbols, "missing direct API")
    require(not re.search(r"Store@world@|(?:SubmitDraws|WorldService|OpenWorld)@world@", symbols),
            "World store in direct archive")
    write(work / "sdk.json", files)
    return files


def consume(run, name, contaminated):
    work = run.work
    roots = [work / "sdk" / p for p in ("runtime", "resources", "direct")]
    if contaminated:
        roots.append(work / "extra")
    build = work / name
    mode = "ON" if contaminated else "OFF"
    configure(run, name, work / "app", build, roots, "-DNOVA_SHIPPING=ON", f"-DRFCORE_IMPLICIT_STORE={mode}")
    units, _ = gfx.compile_checked(run, name, build, work / "app", *(p / "include" for p in roots))
    require(roots[2] / "include/nova/direct.hpp" in units[build / "include_direct.cpp"], "no standalone public header")
    commands = run(name + "-commands", "ninja", "-C", build, "-t", "commands", "direct_sprite")
    command = commands.strip().splitlines()[-1]
    exe = build / "direct_sprite.exe"
    map_file = build / "direct_sprite.map"
    mapped = map_file.read_text(encoding="utf-8", errors="replace")
    imports = run(name + "-imports", "dumpbin", "/imports", exe)
    errors = audit(command, mapped, imports)
    write(work / (name + "-link.json"), {"command": command, "errors": errors})
    if contaminated:
        require(any("world" in e.lower() for e in errors) and "OpenWorld@world@nova" in mapped,
                "failed to detect actual transitive Store dependency")
    else:
        require(not errors, f"unexpected dependencies: {errors}")
        require(all(symbol in mapped for symbol in ("Draw@direct@nova", "ResourceService@resources@nova",
                                                    "CreateRuntime@nova", "__imp_D3D12CreateDevice",
                                                    "__imp_CreateDXGIFactory2")), "missing implementation")
        require(all(dll in imports.lower() for dll in ("d3d12.dll", "dxgi.dll")), "missing D3D12 imports")
        for folder in (ROOT, work / "extra", work / "source", work / "retired-source", work / "retired-build"):
            require(gfx.embed.normalized(str(folder)) + "/" not in gfx.embed.normalized(commands),
                    f"application refers to {folder}")
    return {"exe": digest(exe), "bytes": exe.stat().st_size, "map": digest(map_file), "errors": errors}


def exercise(run, name, pins, report):
    work = run.work
    binary = work / name / "direct_sprite.exe"
    capture = work / (name + ".rgba")
    require(digest(binary) == report["exe"], f"{name}: executable changed after audit")
    text = run(name + "-draw", binary, "content", pins["compatibility"], pins["delivery"], capture.name)
    require("direct_sprite=ok capacity=refused invalidBatch=refused replay=refused readback=ok present=ok cleanup=ok"
            in text, f"{name}: incomplete result")
    match = re.search(r"adapter=([0-9a-f]+:[0-9a-f]+) frame=1 epoch=\d+ completion=\d+ records=1 draws=1 "
                      r"pixels=3072 frameTicks=(\d+) ticksPerSecond=(\d+)", text)
    require(match and int(match[3]) > 0 and not match[1].startswith("1414:"), f"{name}: missing hardware receipt")
    # Independently reconstruct the expected 64x48 RGBA8 image.
    colors = bytes.fromhex("ff0000ff 00ff00ff 0000ffff ffff00ff ff00ffff 00ffffff")
    expected = bytearray(b"\x00\x00\x00\xff" * (64 * 48))
    for y in range(24):
        for x in range(36):
            i = ((y + 13) * 64 + x + 7) * 4
            j = (y // 12 * 3 + x // 12) * 4
            expected[i:i + 4] = colors[j:j + 4]
    require(capture.read_bytes() == expected, f"{name}: GPU capture differs")
    report.update(pixels=digest(capture), adapter=match[1], frameTicks=int(match[2]), ticksPerSecond=int(match[3]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path)
    parser.add_argument("--dxc", type=Path)
    parser.add_argument("--build-only", action="store_true")
    args = parser.parse_args()
    work = args.out.resolve()
    if work.is_relative_to(ROOT) or work.exists():
        parser.error("--out requires a fresh directory outside the checkout")
    work.mkdir(parents=True)
    inputs = stage(work)
    run = gfx.embed.Run(work, vs_root=args.vs_root)
    run("compiler", "cl")
    run("cmake", "cmake", "--version")
    run("ninja", "ninja", "--version")
    compiler = args.dxc or shutil.which("dxc.exe", path=run.env["PATH"])
    require(compiler, "pass --dxc with the Windows SDK x64 dxc.exe")
    dxc = Path(compiler).resolve(strict=True)
    run("dxc", dxc, "--version")
    (work / "records.cmake").write_text(
        'string(APPEND CMAKE_CXX_COMPILE_OBJECT " /sourceDependencies <OBJECT>.json")\n', encoding="utf-8")
    pins = json.loads(run("assets", sys.executable, "-B", HERE / "assets.py", "--out", work / "content"))
    content = inventory(work / "content")
    require(content["delivery.json"] == pins["delivery"], "incorrect delivery pin")
    sdk = install(run, dxc)
    report = {"target": "Windows x64 D3D12 Shipping", "executed": not args.build_only, "pins": pins,
              "content": content, "inputs": digest(work / "inputs.json"), "sdk": digest(work / "sdk.json"),
              "dxc": digest(dxc), "toolchain": digest(work / "toolchain.json")}
    for name in ("clean", "injected", "restored"):
        result = consume(run, name, name == "injected")
        if name != "injected" and not args.build_only:
            exercise(run, name, pins, result)
        report[name] = result
    if not args.build_only:
        require(all(report["clean"][k] == report["restored"][k] for k in ("adapter", "pixels")),
                "different device or capture after removing Store")
    require(inventory(work / "content") == content and inventory(work / "sdk") == sdk, "SDK or content changed")
    require(inventory(work / "retired-source") == inputs["source"] and inventory(work / "app") == inputs["app"],
            "staged sources changed during isolated build")
    require(all(digest(ROOT / p) == sha for p, sha in inputs["scripts"].items()), "runner changed during test")
    report.update(commands=digest(work / "commands.jsonl"), logs=inventory(work / "logs"))
    write(work / "summary.json", report)
    print("RFCORE-01", "build only" if args.build_only else "D3D12 verified", work / "summary.json")


if __name__ == "__main__":
    main()
