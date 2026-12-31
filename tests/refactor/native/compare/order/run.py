"""RFCORE-03 private order diagnostic. Reserve Windows-CoreCLR and D3D12.

Use the same .NET 10 PATH and --out, --vs-root, --dxc options as compare/run.py.
The extra tracked identities, private headers and observer stay outside the timing run.
"""
import argparse
import importlib.util
import json
from pathlib import Path
import shutil
import sys

import sdk

HERE = Path(__file__).resolve().parent
COMPARE = HERE.parent
ROOT = COMPARE.parents[3]
sys.path.insert(0, str(COMPARE))
try:
    spec = importlib.util.spec_from_file_location("batch_compare", COMPARE / "run.py")
    compare = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(compare)
finally:
    sys.path.pop(0)
gfx = sdk.gfx
digest, inventory, write, require = gfx.digest, gfx.inventory, gfx.write, gfx.require


def stage_app(work):
    app = work / "app"
    app.mkdir()
    files = {p: HERE / p for p in ("main.cpp", "CMakeLists.txt")}
    files.update({p: COMPARE / p for p in ("Managed.cs", "Managed.csproj", "managed.hpp", "managed.cpp",
                                           "scene.hpp", "scene.cpp")})
    files.update({p: ROOT / "tests/library/resources/project" / p for p in ("io.cpp", "io.hpp")})
    files.update({p: ROOT / "templates/library/shared" / p for p in ("project.hpp", "world_objects.hpp")})
    files["consumer.cpp"] = COMPARE / "main.cpp"
    files["assets.hpp"] = COMPARE.parent / "assets.hpp"
    for name, source in files.items():
        shutil.copyfile(source, app / name)
        require(digest(source) == digest(app / name), f"drift in {source}")
    return {p.relative_to(ROOT).as_posix(): digest(p) for p in files.values()}


def consume(run, profile, roots):
    work = run.work
    build = work / profile
    direct = profile == "direct"
    run(profile + "-configure", "cmake", "-S", work / "app", "-B", build, *gfx.lifetime.OPTIONS,
        *gfx.lifetime.search_paths(*roots), f"-DCMAKE_PROJECT_INCLUDE={(work / 'records.cmake').as_posix()}",
        "-DNOVA_COMPARE_DIRECT=" + ("ON" if direct else "OFF"))
    units, _ = gfx.compile_checked(run, profile, build, work / "app", work / "managed-src", work / "source",
                                   *(p / "include" for p in roots))
    headers = {p.name for p in units[work / "app/main.cpp"]}
    require({"consumer.cpp", "graphics_internal.hpp"} <= headers and
            ("direct_internal.hpp" in headers) == direct and ("graphics_trace.hpp" in headers) != direct,
            "wrong private observer headers")
    commands = run(profile + "-commands", "ninja", "-C", build, "-t", "commands", "order")
    binary = build / "order.exe"
    link_map = build / "order.map"
    imports = run(profile + "-imports", "dumpbin", "/imports", binary)
    mapped = link_map.read_text(encoding="utf-8", errors="replace")
    require(("?Expand@Batch@direct@nova" in mapped) == direct and
            ("?DrawObserved@graphics@nova" in mapped) != direct, "missing diagnostic implementation")
    require(("nova_direct:" in mapped) == direct and ("nova_graphics:" in mapped) != direct and
            ("nova_world:" in mapped) != direct and "d3d12.dll" in imports.lower(), "wrong renderer")
    return {"binary": digest(binary), "map": digest(link_map), "link": commands.strip().splitlines()[-1]}


def check_rows(rows, mode, count, frame):
    require(len(rows) == count, "missing accepted records")
    one_span = mode in ("direct", "mirror")
    left = 1 if mode == "mixed" else 0
    sent = list(range(count))
    if frame == 2:
        sent[left], sent[left + 3] = sent[left + 3], sent[left]
    mismatches = []
    identity = {}
    for i, (row, source) in enumerate(zip(rows, sent)):
        scene = mode == "native" or (mode == "mixed" and source % 3 != 1)
        local = source + 1 if mode == "native" else source + 1 - (source + 2) // 3
        expected = {"index": i, "expected": 257 + i, "received": 257 + source, "order": i + 1,
                    "span": 0 if one_span else i, "item": i if one_span else 0, "local": local if scene else 0}
        require(all(row[k] == v for k, v in expected.items()) and (row["batch"] == 0) == scene,
                f"{mode}: malformed source in {row}")
        key = (row["batch"], row["local"])
        require(key not in identity, "duplicate accepted source")
        identity[key] = row["received"]
        if row["received"] != row["expected"]:
            mismatches.append(i)
    require(mismatches == ([left, left + 3] if frame == 2 else []), "unexpected mismatch locations")
    return identity, mismatches


def exercise(run, mode, count, game, pins, report):
    profile = "direct" if mode == "direct" else "graphics"
    binary = run.work / profile / "order.exe"
    require(digest(binary) == report[profile]["binary"], "binary drift")
    name = f"{mode}-{count}"
    image = run.work / (name + ".rgba")
    log = run(name, binary, mode, count, pins["compatibility"], pins["delivery"], image.name, *game)
    lines = log.splitlines()
    rows = [compare.parse(line) for line in lines if line.startswith("row ")]
    checks = [compare.parse(line) for line in lines if line.startswith("check ")]
    result, = [compare.parse(line) for line in lines if line.startswith("order ")]
    frames = 1 if count == 3 else 3
    require(len(rows) == frames * count and len(checks) == frames and result["mode"] == mode and
            result["count"] == count and result["captures"] == frames and result["games"] == 1 and
            result["cleanup"] == "ok" and not result["adapter"].startswith(("1414:", "0000:")), name)
    origin = None
    for frame, check in enumerate(checks, 1):
        current = [row for row in rows if row["frame"] == frame]
        identity, errors = check_rows(current, mode, count, frame)
        if origin is None:
            origin = identity
        require(identity == origin, "a batch or component changed source")
        require(check["frame"] == frame and check["verdict"] == ("reject" if errors else "accept") and
                check["errors"] == len(errors) and check["first"] == (errors[0] if errors else 0xffffffff),
                f"{name}: wrong identity verdict")
    require(image.read_bytes() == compare.oracle(count, 1) * frames, "swapped equal draws changed pixels")
    result.update(rows=len(rows), checks=checks, capture=digest(image))
    return result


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
    sdk.stage(work / "source")
    scripts = [Path(__file__), *sdk.scripts, compare.NATIVE / "assets.py",
               *(Path(m.__file__) for m in (compare, compare.managed, compare.alloc, compare.metrics))]
    inputs = {"source": inventory(work / "source"), "app": stage_app(work),
              "scripts": {p.resolve().relative_to(ROOT).as_posix(): digest(p) for p in scripts}}
    write(work / "inputs.json", inputs)
    staged = inventory(work / "app")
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
    pins = json.loads(run("assets", sys.executable, "-B", compare.NATIVE / "assets.py", "--out", work / "content"))
    content = inventory(work / "content")
    require(content["delivery.json"] == pins["delivery"], "incorrect pin")
    prefixes = sdk.install(run, dxc)
    files = inventory(work / "sdk")
    write(work / "sdk.json", files)
    game = compare.managed.build(run, work / "sdk/language")
    managed = inventory(work / "managed-bin")
    report = {"target": "Windows x64 D3D12 private order check", "executed": not args.build_only,
              "content": content, "inputs": digest(work / "inputs.json"), "sdk": digest(work / "sdk.json"),
              "managed": digest(work / "managed-build.json"), "runtime": digest(work / "runtime.json"),
              "dxc": digest(dxc), "toolchain": digest(work / "toolchain.json")}
    for profile, roots in prefixes.items():
        report[profile] = consume(run, profile, roots)
    if not args.build_only:
        results = {f"{mode}-{count}": exercise(run, mode, count, game, pins, report)
                   for count in (3, 128) for mode in compare.MODES}
        require(len({item["adapter"] for item in results.values()}) == 1, "changed adapter")
        report["runs"] = results
    require(inventory(work / "sdk") == files and inventory(work / "content") == content and
            inventory(work / "managed-bin") == managed and inventory(work / "source") == inputs["source"] and
            inventory(work / "app") == staged, "changed staged inputs")
    for group in inputs.values():
        require(all(digest(ROOT / p) == sha for p, sha in group.items()), "inputs changed during measurement")
    report.update(commands=digest(work / "commands.jsonl"), logs=inventory(work / "logs"))
    write(work / "summary.json", report)
    print("RFCORE-03 order", "build only" if args.build_only else "8 processes verified", work / "summary.json")


if __name__ == "__main__":
    main()
