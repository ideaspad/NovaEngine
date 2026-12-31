"""RFCORE-03. Compare four render paths fed by one real managed sprite batch.

Reserve Windows-CoreCLR and the D3D12 device, then run
python -B tests/refactor/native/compare/run.py --out <fresh external directory>
[--vs-root <VS 2022>] [--dxc <dxc.exe>]. Put the installed .NET 10 SDK first
on PATH. --build-only runs the CPU allocation diagnostic but no managed game.
"""
import argparse
import json
from pathlib import Path
import re
import shutil
import sys

import alloc
import managed
import metrics
import sdk

HERE = Path(__file__).resolve().parent
NATIVE = HERE.parent
ROOT = HERE.parents[3]
gfx = sdk.gfx
digest, inventory, write, require = gfx.digest, gfx.inventory, gfx.write, gfx.require
MODES = ("direct", "native", "mixed", "mirror")


def stage_app(work):
    app = work / "app"
    app.mkdir()
    files = [HERE / name for name in ("main.cpp", "CMakeLists.txt", "Managed.cs", "Managed.csproj",
                                      "managed.cpp", "managed.hpp", "scene.cpp", "scene.hpp", "alloc.cpp")]
    files.append(NATIVE / "assets.hpp")
    files.extend(ROOT / "tests/library/resources/project" / f for f in ("io.cpp", "io.hpp"))
    files.extend(ROOT / "templates/library/shared" / f for f in ("project.hpp", "world_objects.hpp"))
    for path in files:
        shutil.copyfile(path, app / path.name)
    require(all(digest(path) == digest(app / path.name) for path in files), "consumer input drift")
    return {p.relative_to(ROOT).as_posix(): digest(p) for p in files}


def stage(work):
    sdk.stage(work / "source")
    scripts = [Path(__file__), NATIVE / "assets.py", *sdk.scripts,
               *(Path(mod.__file__) for mod in (alloc, managed, metrics))]
    inputs = {"source": inventory(work / "source"), "app": stage_app(work),
              "scripts": {p.resolve().relative_to(ROOT).as_posix(): digest(p) for p in scripts}}
    require(all(digest(ROOT / p) == sha for p, sha in inputs["source"].items()), "SDK source drift")
    write(work / "inputs.json", inputs)
    return inputs


def consume(run, profile, roots):
    work = run.work
    build = work / profile
    direct = profile == "direct"
    run(profile + "-configure", "cmake", "-S", work / "app", "-B", build, *gfx.lifetime.OPTIONS,
        *gfx.lifetime.search_paths(*roots), f"-DCMAKE_PROJECT_INCLUDE={(work / 'records.cmake').as_posix()}",
        "-DNOVA_COMPARE_DIRECT=" + ("ON" if direct else "OFF"))
    units, _ = gfx.compile_checked(run, profile, build, work / "app", work / "managed-src",
                                   *(p / "include" for p in roots))
    includes = {p.name for names in units.values() for p in names}
    require({"main.cpp", "io.cpp", "managed.cpp"} <= {p.name for p in units} and
            {"Nova.Game.cpp", "project.hpp", "coreclr.hpp", "language_host.hpp"} <= includes,
            "missing installed managed adapter")
    require(("scene.cpp" in {p.name for p in units}) != direct and ("world_objects.hpp" in includes) != direct and
            ("direct.hpp" in includes) == direct and ("graphics.hpp" in includes) != direct,
            "mixed renderer headers")
    if direct:
        require(not any(p.startswith("world") for p in includes), "World header in Direct")
    commands = run(profile + "-commands", "ninja", "-C", build, "-t", "commands", "compare")
    for folder in (ROOT, work / "source", work / "retired-source", work / "retired-build"):
        require(gfx.embed.normalized(str(folder)) + "/" not in gfx.embed.normalized(commands),
                f"consumer refers to {folder}")
    binary = build / "compare.exe"
    link_map = build / "compare.map"
    imports = run(profile + "-imports", "dumpbin", "/imports", binary)
    return audit(profile, commands.strip().splitlines()[-1], binary, link_map, imports)


def audit(profile, command, binary, link_map, imports):
    mapped = link_map.read_text(encoding="utf-8", errors="replace")
    direct = profile == "direct"
    common = {"runtime", "resources", "coreclr", "language", "halo"}
    expected = common | ({"direct"} if direct else {"graphics", "world", "world_resources"})
    libs = re.findall(r"(?i)\bnova_(\w+)\.lib\b", command)
    require(set(libs) == expected and len(libs) == len(expected), f"{profile}: wrong closure {libs}")
    symbols = ["?Load@coreclr@nova@@", "?Attach@language@nova@@", "NovaGameInput", "NovaGameDraw",
               "?Draw@direct@nova@@" if direct else "?Draw@graphics@nova@@"]
    require(all(s in mapped for s in symbols) and all(s in imports.lower() for s in ("d3d12.dll", "dxgi.dll")),
            "missing managed or graphics path")
    require(("?SubmitDraws@world@nova@@" in mapped) != direct and
            ("nova_direct:" in mapped) == direct and ("nova_graphics:" in mapped) != direct and
            ("?OpenWorld@world@nova@@" in mapped) != direct, "mixed renderer or unexpected World symbols")
    if direct:
        require("Store@world@" not in mapped and "nova_world" not in mapped, "World storage leaked into Direct")
    return {"binary": digest(binary), "bytes": binary.stat().st_size, "map": digest(link_map), "archives": libs}


def oracle(count, state):
    # Straight-alpha RGBA8, six opaque texels sampled with alpha 128/255.
    colors = bytes.fromhex("ff0000 00ff00 0000ff ffff00 ff00ff 00ffff")
    pixels = bytearray(b"\0\0\0\xff" * (64 * 48))
    for i in range(count):
        offset = 2 + 12 * (i % 3) + state % 2
        for y in range(24):
            for x in range(36):
                pos = ((y + 12) * 64 + x + offset) * 4
                src = (y // 12 * 3 + x // 12) * 3
                for c in range(3):
                    pixels[pos + c] = (colors[src + c] * 128 + pixels[pos + c] * 127 + 127) // 255
    return bytes(pixels)


def parse(line):
    fields = dict(item.split("=", 1) for item in line.split()[1:])
    return {k: int(v) if v.isdecimal() else v for k, v in fields.items()}


def exercise(run, report, managed_paths):
    work = run.work
    pins = report["pins"]
    rows = []
    captures = {}
    hardware = set()
    frequencies = set()
    # Reverse process order for the second size. The same assembly and
    # content are used by every executable, including the baseline mirror.
    for count, order in ((3, MODES), (128, reversed(MODES))):
        odd, even = oracle(count, 1), oracle(count, 2)
        require(odd != even, "motion reference is ineffective")
        for mode in order:
            direct = mode == "direct"
            profile = "direct" if direct else "graphics"
            exe = work / profile / "compare.exe"
            require(digest(exe) == report[profile]["binary"], "changed consumer")
            name = f"{mode}-{count}"
            image = work / (name + ".rgba")
            log = run(name, exe, mode, count, pins["compatibility"], pins["delivery"], image.name, *managed_paths)
            samples = [parse(line) for line in log.splitlines() if line.startswith("sample ")]
            require(len(samples) == 120 and all(row["mode"] == mode and row["count"] == count for row in samples),
                    f"{name}: wrong samples")
            rows.extend(samples)
            result, = [parse(line) for line in log.splitlines() if line.startswith("complete ")]
            wanted = {"mode": mode, "count": count, "accepted": 140, "games": 140, "missed": 1, "recovered": 1,
                      "snapshot": "none" if direct else "verified", "cleanup": "ok"}
            require(all(result[k] == v for k, v in wanted.items()) and result["epoch"] and result["device"] and
                    result["completion"] >= result["accepted"], f"{name}: incomplete run")
            hardware.add(result["adapter"])
            frequencies.add(result["frequency"])
            # Reference state 2 was simulated without submitting. The next host
            # frame displays it with no further C# call, then states 3 and 140.
            require(image.read_bytes() == odd + even + odd + even, f"{name}: pixels or recovery order differ")
            captures[name] = {"readback": digest(image), "receipt": result}
    require(len(hardware) == 1 and not next(iter(hardware)).startswith(("0000:", "1414:")), "different adapters")
    require(len(frequencies) == 1, "incompatible counters")
    write(work / "samples.json", rows)
    write(work / "metrics.json", metrics.analyze(rows, frequencies.pop()))
    report.update(captures=captures, samples=digest(work / "samples.json"), metrics=digest(work / "metrics.json"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path)
    parser.add_argument("--dxc", type=Path)
    parser.add_argument("--build-only", action="store_true")
    args = parser.parse_args()
    work = args.out.resolve()
    if work.is_relative_to(ROOT) or work.exists():
        parser.error("--out requires a new external directory")
    work.mkdir(parents=True)
    inputs = stage(work)
    run = gfx.embed.Run(work, vs_root=args.vs_root)
    run.gfx = gfx
    run("compiler", "cl")
    run("cmake", "cmake", "--version")
    run("ninja", "ninja", "--version")
    compiler = args.dxc or shutil.which("dxc.exe", path=run.env["PATH"])
    require(compiler, "pass --dxc with the Windows SDK x64 dxc.exe")
    dxc = Path(compiler).resolve(strict=True)
    run("dxc", dxc, "--version")
    (work / "records.cmake").write_text(
        'string(APPEND CMAKE_CXX_COMPILE_OBJECT " /sourceDependencies <OBJECT>.json")\n', encoding="utf-8")
    pins = json.loads(run("assets", sys.executable, "-B", NATIVE / "assets.py", "--out", work / "content"))
    content = inventory(work / "content")
    require(content["delivery.json"] == pins["delivery"], "asset pin mismatch")
    prefixes = sdk.install(run, dxc)
    files = inventory(work / "sdk")
    write(work / "sdk.json", files)
    write(work / "allocation.json", alloc.measure(run, prefixes["direct"], pins))
    (work / "source").rename(work / "retired-source")
    (work / "build").rename(work / "retired-build")
    game = managed.build(run, work / "sdk/language")
    managed_files = inventory(work / "managed-bin")
    report = {"target": "Windows x64 D3D12 Shipping", "executed": not args.build_only, "pins": pins,
              "content": content, "inputs": digest(work / "inputs.json"), "sdk": digest(work / "sdk.json"),
              "allocation": digest(work / "allocation.json"), "managed": digest(work / "managed-build.json"),
              "runtime": digest(work / "runtime.json"), "assembly": digest(game[2]),
              "dxc": digest(dxc), "toolchain": digest(work / "toolchain.json")}
    for profile in ("direct", "graphics"):
        report[profile] = consume(run, profile, prefixes[profile])
    if not args.build_only:
        exercise(run, report, game)
    require(inventory(work / "sdk") == files and inventory(work / "content") == content and
            inventory(work / "managed-bin") == managed_files, "SDK, game or content changed")
    require(inventory(work / "retired-source") == inputs["source"], "SDK source changed during build")
    require(inventory(work / "app") == {Path(p).name: sha for p, sha in inputs["app"].items()}, "application drift")
    for group in inputs.values():
        require(all(digest(ROOT / p) == sha for p, sha in group.items()), "inputs changed during measurement")
    report.update(commands=digest(work / "commands.jsonl"), logs=inventory(work / "logs"))
    write(work / "summary.json", report)
    print("RFCORE-03", "build only" if args.build_only else "8 processes verified", work / "summary.json")


if __name__ == "__main__":
    main()
