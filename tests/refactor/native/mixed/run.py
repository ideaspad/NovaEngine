"""RFCORE-02. Build shipping and diagnostic x64 consumers of one Graphics SDK.

Run python -B tests/refactor/native/mixed/run.py --out <new external directory>
[--vs-root <VS 2022>] [--dxc <x64 dxc.exe>]. Reserve the Windows GPU first.
--build-only checks installation and linking without opening the D3D12 device.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import sys

import sdk
from link_audit import audit

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
NATIVE = HERE.parent
gfx = sdk.gfx
require, digest, inventory, write = gfx.require, gfx.digest, gfx.inventory, gfx.write
PIXELS = 64 * 48 * 4


def stage(work):
    sdk.stage(work / "source")
    app = work / "app"
    app.mkdir()
    files = [HERE / name for name in ("main.cpp", "scene.cpp", "scene.hpp", "CMakeLists.txt")]
    files.append(NATIVE / "assets.hpp")
    files.extend(ROOT / "tests/library/resources/project" / p for p in ("io.hpp", "io.cpp"))
    for path in files:
        shutil.copyfile(path, app / path.name)
    scripts = [Path(__file__), HERE / "link_audit.py", NATIVE / "link_audit.py", NATIVE / "assets.py",
               *(Path(mod.__file__) for mod in (sdk, sdk.trace, gfx, gfx.shared, gfx.lifetime, gfx.embed))]
    inputs = {"source": inventory(work / "source"), "app": inventory(app),
              "scripts": {p.resolve().relative_to(ROOT).as_posix(): digest(p) for p in scripts}}
    require(all(digest(ROOT / p) == sha for p, sha in inputs["source"].items()), "source drift during staging")
    require(all(digest(p) == inputs["app"][p.name] for p in files), "consumer drift during staging")
    write(work / "inputs.json", inputs)
    return inputs


def check_link_order(command, mapped, imports, profile, other):
    # Mutate the recorded command in memory. No duplicate renderer is loaded.
    library = re.search(r'(?i)(?:"[^"]*nova_graphics\.lib"|\S*nova_graphics\.lib)(?=\s)', command)
    require(library, "missing selected renderer")
    faults = {}
    for name, candidate, expected in (("duplicate", f'"{other}"', "duplicate nova_graphics"),
                                      ("direct", "nova_direct.lib", "nova_direct")):
        for side, token in (("before", f"{candidate} {library[0]}"), ("after", f"{library[0]} {candidate}")):
            changed = command[:library.start()] + token + command[library.end():]
            errors = audit(changed, mapped, imports, profile)
            require(any(expected in error.lower() for error in errors), f"{profile}: {name} {side} escaped detection")
            faults[f"{name}-{side}"] = errors
    return faults


def consume(run, profile, prefixes):
    work = run.work
    build = work / profile
    roots = prefixes[profile]
    run(profile + "-configure", "cmake", "-S", work / "app", "-B", build, *gfx.lifetime.OPTIONS,
        *gfx.lifetime.search_paths(*roots), f"-DCMAKE_PROJECT_INCLUDE={(work / 'records.cmake').as_posix()}",
        *sdk.trace.flags(profile))
    units, _ = gfx.compile_checked(run, profile, build, work / "app", *(p / "include" for p in roots))
    includes = units[work / "app/main.cpp"]
    for name in ("graphics_test.hpp", "graphics_trace.hpp"):
        require(any(p.name == name for p in includes) == (profile == "fault"), f"{profile}: unexpected {name}")
    commands = run(profile + "-commands", "ninja", "-C", build, "-t", "commands", "mixed")
    for folder in (ROOT, work / "source", work / "retired-source", work / "retired-build"):
        require(gfx.embed.normalized(str(folder)) + "/" not in gfx.embed.normalized(commands),
                f"application refers to {folder}")
    command = commands.strip().splitlines()[-1]
    exe = build / "mixed.exe"
    map_file = build / "mixed.map"
    mapped = map_file.read_text(encoding="utf-8", errors="replace")
    imports = run(profile + "-imports", "dumpbin", "/imports", exe)
    errors = audit(command, mapped, imports, profile)
    require(not errors, f"{profile}: {errors}")
    other = prefixes["fault" if profile == "ship" else "ship"][-1] / gfx.ARCHIVE
    faults = check_link_order(command, mapped, imports, profile, other)
    write(work / (profile + "-link.json"), {"command": command, "errors": errors, "mutations": faults})
    return {"exe": digest(exe), "bytes": exe.stat().st_size, "map": digest(map_file),
            "link": digest(work / (profile + "-link.json"))}


def oracle(order):
    """Reference straight-alpha blend using distinct texels in the overlap."""
    colors = bytes.fromhex("ff0000 00ff00 0000ff ffff00 ff00ff 00ffff")
    pixels = bytearray(b"\0\0\0\xff" * (64 * 48))
    for sprite in order:
        offset = {"A": 2, "B": 14, "C": 26}[sprite]
        for y in range(24):
            for x in range(36):
                pos = ((y + 12) * 64 + x + offset) * 4
                src = (y // 12 * 3 + x // 12) * 3
                for c in range(3):
                    pixels[pos + c] = (colors[src + c] * 128 + pixels[pos + c] * 127 + 127) // 255
    return bytes(pixels)


def exercise(run, profile, pins, result):
    fault = profile == "fault"
    binary = run.work / profile / "mixed.exe"
    out = run.work / (profile + ".rgba")
    require(digest(binary) == result["exe"], "binary changed after audit")
    log = run(profile + "-draw", binary, "content", pins["compatibility"], pins["delivery"], out.name)
    sequence = [(1, "ABC", 1, 0), (2, "ABC", 3, 0), (3, "CBA", 1, 0)]
    if fault:
        sequence.append((3, "CBA", 1, 1))
    sequence.append((4, "ABC", 1, 0))
    require(f"mixed=ok captures={len(sequence)} stale=3 observed={4 if fault else 0} history=ok cleanup=ok" in log,
            f"{profile}: incomplete run")
    diagnostics = [line for line in log.splitlines() if line.startswith("D3D12 adapter=")]
    if fault and diagnostics:
        require(len(diagnostics) == 2 and "removed=0x887a0005" in diagnostics[0] and
                "removed=0x00000000" in diagnostics[1] and
                all("errors=0 warnings=0 suppressed=0 leaks=0" in line for line in diagnostics),
                "unexpected local-device diagnostics")
    rows = [dict(part.split("=", 1) for part in line.split()) for line in log.splitlines() if line.startswith("frame=")]
    frames = out.read_bytes()
    require(len(rows) == len(sequence) and len(frames) == len(rows) * PIXELS, "missing frame")
    expected = {order: oracle(order) for order in ("ABC", "CBA")}
    images = {}
    for index, (row, (number, order, draws, redraw)) in enumerate(zip(rows, sequence)):
        capture = frames[index * PIXELS:(index + 1) * PIXELS]
        require(row["order"] == order and row["adapter"] == rows[0]["adapter"] and
                not row["adapter"].startswith(("1414:", "0000:")), "unexpected hardware or order")
        image = images.setdefault(order, capture)
        require(capture == image, f"{profile}: {index} changed {order} pixels")
        require(capture == expected[order], f"{profile}: {index} differs from {order} reference")
        uploads = 2 if fault and index >= 3 else 1
        wanted = {"frame": number, "games": number, "draws": draws, "redraw": redraw, "readers": 4,
                  "entities": 2, "gpuBytes": 24, "images": 1, "uploads": uploads, "uploaded": uploads * 24,
                  "submitted": index + 1, "presented": index + 1}
        require(all(int(row[k]) == v for k, v in wanted.items()), f"resource or frame mismatch: {row}")
        require(int(row["device"]) == int(rows[0]["device"]) + uploads - 1 and
                row["cpuBytes"] == rows[0]["cpuBytes"], "unexpected device or resource change")
    require(images["ABC"] != images["CBA"], "order had no effect")
    result.update(capture=digest(out), rows=rows,
                  pixels={name: hashlib.sha256(image).hexdigest() for name, image in images.items()})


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
    pins = json.loads(run("assets", sys.executable, "-B", NATIVE / "assets.py", "--out", work / "content"))
    content = inventory(work / "content")
    require(content["delivery.json"] == pins["delivery"], "incorrect delivery pin")
    prefixes = sdk.install(run, dxc)
    (work / "source").rename(work / "retired-source")
    (work / "build").rename(work / "retired-build")
    files = inventory(work / "sdk")
    write(work / "sdk.json", files)
    report = {"target": "Windows x64 D3D12", "executed": not args.build_only, "pins": pins,
              "content": content, "inputs": digest(work / "inputs.json"), "sdk": digest(work / "sdk.json"),
              "dxc": digest(dxc), "toolchain": digest(work / "toolchain.json")}
    for profile in ("ship", "fault"):
        report[profile] = consume(run, profile, prefixes)
    if not args.build_only:
        for profile in ("ship", "fault"):
            exercise(run, profile, pins, report[profile])
        require(report["ship"]["pixels"] == report["fault"]["pixels"] and
                report["ship"]["rows"][0]["adapter"] == report["fault"]["rows"][0]["adapter"],
                "captures or physical adapters differ between profiles")
    require(inventory(work / "content") == content and inventory(work / "sdk") == files, "SDK or content changed")
    require(inventory(work / "retired-source") == inputs["source"] and inventory(work / "app") == inputs["app"],
            "staged sources changed during isolated build")
    require(all(digest(ROOT / p) == sha for p, sha in inputs["scripts"].items()), "runner changed during test")
    report.update(commands=digest(work / "commands.jsonl"), logs=inventory(work / "logs"))
    write(work / "summary.json", report)
    print("RFCORE-02", "build only" if args.build_only else "D3D12 verified", work / "summary.json")


if __name__ == "__main__":
    main()
