"""Rebuild the locked RmlUi adapter (Windows) and window stack (wasm32, Node).

python -B tests/refactor/ui/controls/reference.py --out <new external directory>
    --vs-root <VS 2022> --rmlui <unmodified RmlUi 6.1 source directory>
Use --toolchain <Emscripten.cmake> to override the local .NET Web SDK.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import sys


ROOT = Path(__file__).resolve().parents[4]
LOCK = ROOT / "probes/common/baseline.lock.json"
# Pin the exact CMake and compile inputs from the unmodified 58c75153 archive.
RML_INPUTS = "25dc47409b45fa9998a3c83bce47b01fd2455ff5e1682a780a189b27ff31c905"
sys.path[:0] = [str(ROOT / "tests/library/embed"), str(ROOT / "tests/library/build")]
try:
    from run_isolated import Run, digest, require, write_json
    from run_web import environment
finally:
    del sys.path[:2]


def rml_digest(root):
    files = sorted((p.relative_to(root).as_posix(), digest(p)) for p in root.rglob("*")
                   if p.is_file() and p.relative_to(root).parts[0] in
                   {"CMakeLists.txt", "CMake", "Dependencies", "Include", "Source"})
    return hashlib.sha256("".join(f"{sha}  {name}\n" for name, sha in files).encode()).hexdigest()


def build(run, folder, source, target, rmlui, *options):
    where = run.work / folder
    run(folder + "-configure", "cmake", "-G", "Ninja", "-S", ROOT / source, "-B", where,
        "-DCMAKE_BUILD_TYPE=Release", f"-DRMLUI_SOURCE_DIR={rmlui}", *options)
    run(folder + "-build", "cmake", "--build", where, "--parallel", "4", "--target", target)
    cache = (where / "CMakeCache.txt").read_text(encoding="utf-8").splitlines()
    for setting in ("RMLUI_FONT_ENGINE:STRING=none", "RMLUI_SVG_PLUGIN:BOOL=OFF", "RMLUI_LOTTIE_PLUGIN:BOOL=OFF",
                    "RMLUI_THIRDPARTY_CONTAINERS:BOOL=OFF", "BUILD_SHARED_LIBS:BOOL=OFF"):
        require(setting in cache, f"{target} missing {setting}")
    return where / target


def windows(run, rmlui):
    binary = build(run, "windows", "engine/ui", "nova_ui_tests", rmlui).with_suffix(".exe")
    output = run("adapter", binary)
    require("NOVA_UI_TESTS passed_units=18/18 failures=0" in output.splitlines(), "incomplete UI adapter run")
    for suite, count in (("UI", 3), ("GEOM", 3), ("FONT", 6), ("MODEL", 4), ("HUD", 2)):
        for i in range(1, count + 1):
            marker = f"PASS {suite}-{i:02d} "
            require(output.count(marker) == 1, f"missing or repeated {marker}")
    return {"exe": digest(binary), "units": 18, "log": digest(run.logs / "adapter.log")}


def wasm(run, rmlui, toolchain):
    node = shutil.which("node")
    require(node, "Node is required for the wasm32 window stack")
    work = run.work / "web"
    work.mkdir()
    run.env = environment(work, toolchain, Path(node), work)
    run.env["PYTHONDONTWRITEBYTECODE"] = "1"
    run("node", node, "--version")
    run("compiler-web", "emcc", "--version")
    binary = build(run, "wasm", "tests/ui_window_stack", "nova_ui_window_stack_tests", rmlui,
                   f"-DCMAKE_TOOLCHAIN_FILE={toolchain}")
    output = run("stack", node, binary.with_suffix(".js"))
    for i in range(1, 26):
        marker = f"PASS WSTACK-{i:02d} "
        require(output.count(marker) == 1, f"missing or repeated {marker}")
    match = re.search(r"^UI_WINDOW_STACK_TESTS suites=25/25 checks=(\d+) failures=0 "
                      r"allocs=(\d+)/(\d+) leaks=0 overall_fp=([0-9a-f]{16})\r?$", output, re.M)
    require(match and int(match[1]) > 0 and int(match[2]) > 0 and match[2] == match[3], "bad window stack summary")
    return {"js": digest(binary.with_suffix(".js")), "wasm": digest(binary.with_suffix(".wasm")),
            "suites": 25, "checks": int(match[1]), "allocations": int(match[2]),
            "fingerprint": match[4], "log": digest(run.logs / "stack.log")}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--rmlui", required=True, type=Path)
    parser.add_argument("--vs-root", type=Path)
    parser.add_argument("--toolchain", type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    rmlui = args.rmlui.resolve(strict=True)
    toolchain = args.toolchain or (Path(os.environ["LOCALAPPDATA"]) / "NovaEngine/wasm-10.0.405/dotnet/packs"
                                   / "Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64/10.0.16"
                                   / "tools/emscripten/cmake/Modules/Platform/Emscripten.cmake")
    toolchain = toolchain.resolve(strict=True)
    require(args.out.is_absolute() and not out.is_relative_to(ROOT) and not out.is_relative_to(rmlui),
            "use a new absolute output directory outside the checkout and RmlUi")
    lock = json.loads(LOCK.read_bytes())["dependencies"]["RmlUi"]
    require(lock["commit"] == "58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad" and not lock["patches"] and
            rml_digest(rmlui) == RML_INPUTS, "expected unmodified RmlUi 6.1 sources")
    out.mkdir(parents=True)
    run = Run(out, vs_root=args.vs_root)
    run("compiler", "cl")
    run("cmake", "cmake", "--version")
    report = {"task": "RFUI-02-CASES", "scope": "legacy Release, Windows adapter and Node wasm32 window stack",
              "rmlui": lock["commit"], "inputs": RML_INPUTS, "lock": digest(LOCK), "toolchain": str(toolchain)}
    report["windows"] = windows(run, rmlui)
    report["wasm"] = wasm(run, rmlui, toolchain)
    require(rml_digest(rmlui) == RML_INPUTS, "RmlUi inputs changed during the run")
    write_json(out / "summary.json", report)
    print(json.dumps(report))


if __name__ == "__main__":
    main()
