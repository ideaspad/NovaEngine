"""Standalone Headless Shell verification, with no writes to the source tree."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]

sys.path.insert(0, str(ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
DIRS = ("engine/platform/core", "engine/kernel/jobs", "engine/kernel/core", "shells/headless")
INCLUDES = ("engine/foundation", *DIRS)
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions"
DIRECT_CORE_SOURCES = (
    "engine/foundation/nova_foundation.cpp",
    "engine/platform/core/host.cpp",
    "engine/kernel/jobs/graph.cpp",
    "engine/kernel/jobs/jobs.cpp",
    "engine/kernel/core/kernel.cpp",
    "shells/headless/runner.cpp",
)
WRAPPER = """
cmake_minimum_required(VERSION 3.22)
project(NovaWave2 LANGUAGES CXX)
function(nova_apply_own_target_options target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_options(${target} PRIVATE -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti)
endfunction()
add_library(nova_foundation STATIC "@ROOT@/engine/foundation/nova_foundation.cpp")
target_include_directories(nova_foundation PUBLIC "@ROOT@/engine/foundation")
nova_apply_own_target_options(nova_foundation)
add_subdirectory("@ROOT@/engine/platform/core" platform)
add_subdirectory("@ROOT@/engine/kernel" kernel)
add_subdirectory("@ROOT@/shells/headless" headless)
"""
FORBIDDEN = re.compile(r"user32|gdi32|vulkan|opengl|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
                       r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2", re.I)
IMPORTS = """const fs=require('fs');
const mod=new WebAssembly.Module(fs.readFileSync(process.argv[1]));
console.log(JSON.stringify(WebAssembly.Module.imports(mod)))"""


def run(out, *cmd, timeout=600):
    cmd = (shutil.which(str(cmd[0])) or cmd[0], *cmd[1:])
    with (out/"commands.log").open("a", encoding="utf-8") as log:
        print(">", subprocess.list2cmdline(list(map(str, cmd))), file=log, flush=True)
        result = subprocess.run(cmd, cwd=out, capture_output=True, timeout=timeout)
        stdout = result.stdout.decode("utf-8", "replace").replace("\r\n", "\n")
        stderr = result.stderr.decode("utf-8", "replace")
        print("exit", result.returncode, stderr, stdout, file=log)
        if result.returncode:
            raise RuntimeError(stderr[-3000:] + stdout[-3000:])
        return stdout, stderr


def inspect(text):
    match = FORBIDDEN.search(text)
    if match:
        raise RuntimeError(text[max(0, match.start()-80):match.end()+80])


def inspect_link_map(text, out):
    # Redact only the known absolute prefix. Keep all library names, member
    # names, symbols, and subdirectories within each root visible to inspect().
    roots = [out, ROOT]
    if os.environ.get("EM_CACHE"):
        roots.append(Path(os.environ["EM_CACHE"]))
    for root in sorted(roots, key=lambda value: len(str(value)), reverse=True):
        if root.is_absolute() and root != Path(root.anchor) and root.is_dir():
            prefix = re.escape(root.as_posix().rstrip("/")).replace("/", r"[\\/]")
            text = re.sub(r"(?<!\S)" + prefix + r"(?=[\\/])", "<root>", text,
                          flags=re.I if os.name == "nt" else 0)
    inspect(text)


def build_direct_wasm(out, dest):
    headless_dir = dest/"headless"
    obj_dir = dest/"obj"
    headless_dir.mkdir(parents=True, exist_ok=True)
    obj_dir.mkdir(parents=True, exist_ok=True)
    inc_flags = ["-I" + str(ROOT/d) for d in INCLUDES]
    common_flags = [*FLAGS.split(), "-DNOVA_SINGLE_THREADED=1", *inc_flags]
    core_objs = []
    for rel in DIRECT_CORE_SOURCES:
        src = ROOT/rel
        obj = obj_dir/(rel.replace("/", "_") + ".o")
        run(out, "em++", *common_flags, "-c", src, "-o", obj)
        core_objs.append(obj)
    for name, src_name, extra in (
        ("nova_headless", "shells/headless/main.cpp", []),
        ("nova_headless_tests", "shells/headless/tests.cpp", ["-sSTACK_OVERFLOW_CHECK=2"]),
    ):
        obj = obj_dir/(name + ".o")
        run(out, "em++", *common_flags, "-c", ROOT/src_name, "-o", obj)
        base = headless_dir/name
        run(out, "em++", "-O2", *core_objs, obj,
            f"-Wl,-Map={base.with_suffix('.map')}",
            "-sENVIRONMENT=node", "-sWASM_ASYNC_COMPILATION=0", "-sEXIT_RUNTIME=1",
            *extra, "-o", base.with_suffix(".js"))


def build(out, wasm, use_direct=False):
    target = "wasm" if wasm else "native"
    dest = out/target
    dest.mkdir(parents=True, exist_ok=True)
    compiler = "em++" if wasm else "g++"
    run(out, compiler, "--version")
    if wasm and use_direct:
        build_direct_wasm(out, dest)
    else:
        run(out, *(["emcmake"] if wasm else []), "cmake", "-G", "Ninja", "-S", out, "-B", dest,
            "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON")
        run(out, "cmake", "--build", dest, "-j", "4", "-v")
    headers = []
    for folder in DIRS:
        for header in sorted((ROOT/folder).glob("*.hpp")):
            unit = dest/(header.stem+"_check.cpp")
            unit.write_text(f'#include "{header.as_posix()}"\n', encoding="utf-8")
            run(out, compiler, *FLAGS.split(), *(["-DNOVA_SINGLE_THREADED=1"] if wasm else []),
                *["-I"+str(ROOT/d) for d in INCLUDES],
                "-MD", "-MF", str(unit)+".d", "-c", unit, "-o", str(unit)+".o")
            headers.append(header.name)
    print(target, "standalone", headers)
    records = []
    for name in ("nova_headless", "nova_headless_tests"):
        base = dest/"headless"/name
        linkmap = base.with_suffix(".map").read_text(encoding="utf-8", errors="replace")
        inspect_link_map(wasm_link_names(linkmap) if wasm else linkmap, out)
        if wasm:
            blob = base.with_suffix(".wasm")
            imports, _ = run(out, "node", "-e", IMPORTS, blob)
            cmd = ["node", base.with_suffix(".js")]
        else:
            blob = base.with_suffix(".exe")
            dump, _ = run(out, "objdump", "-p", blob)
            imports = "\n".join(re.findall(r"DLL Name:\s*(\S+)", dump))
            cmd = [blob]
        if not imports.strip():
            raise RuntimeError("missing import data")
        inspect(imports)
        base.with_suffix(".imports").write_text(imports, encoding="utf-8")
        stdout, stderr = run(out, *cmd, timeout=180)
        base.with_suffix(".trace").write_bytes(stdout.encode())
        print(target, name, imports, stderr.strip(), hashlib.sha256(stdout.encode()).hexdigest(), flush=True)
        if not stdout:
            raise RuntimeError("empty trace")
        if name.endswith("_tests"):
            groups = stdout.strip().split("merge grain=")[1:]
            merged = [block.splitlines()[1:] for block in groups]
            if len(merged) != 4 or len(merged[0]) != 513 or any(block != merged[0] for block in merged):
                raise RuntimeError("inline, pool or grain mismatch")
        else:
            lines = stdout.splitlines()
            if len(lines) != 15 or len(set(line.split(" ", 1)[1] for line in lines)) != 5:
                raise RuntimeError("headless replay mismatch")
        records.append(stdout)
    return records


def snapshot():
    files = [path for d in INCLUDES for path in (ROOT/d).rglob("*")
             if path.suffix in {".cpp", ".hpp", ".py"} or path.name == "CMakeLists.txt"]
    files.append(ROOT/"engine/kernel/CMakeLists.txt")
    return {str(path.relative_to(ROOT)): hashlib.sha256(path.read_bytes()).hexdigest() for path in files
            if "tests" not in path.parts}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--target", choices=("auto", "wasm", "native", "both"), default="auto")
    parser.add_argument("--direct", action="store_true", help="Compile WASM directly with em++ without cmake/ninja")
    args = parser.parse_args()
    out = args.output.resolve()
    repo = ROOT.parent if (ROOT.parent / ".git").exists() else ROOT
    if out.is_relative_to(repo) or repo.is_relative_to(out) or (out.exists() and any(out.iterdir())):
        parser.error("provide a fresh directory outside the repository")
    out.mkdir(parents=True, exist_ok=True)
    os.environ["TEMP"] = os.environ["TMP"] = str(out)
    os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
    (out/"CMakeLists.txt").write_text(WRAPPER.replace("@ROOT@", ROOT.as_posix()), encoding="utf-8")
    before = snapshot()
    (out/"sources.json").write_text(json.dumps(before, indent=2), encoding="utf-8")

    has_cmake = bool(shutil.which("cmake") and shutil.which("ninja"))
    has_native = bool(has_cmake and shutil.which("g++") and shutil.which("objdump"))
    use_direct = args.direct or not has_cmake

    run(out, "node", "--version")
    if not use_direct:
        for tool in ("cmake", "ninja"):
            run(out, tool, "--version")

    for injected in ("user32.dll", "libgdi32.a", "vulkan-1.dll", "opengl32", "RmlUi", "winmm", "WebAudio"):
        try:
            inspect(injected)
        except RuntimeError:
            continue
        raise RuntimeError("missing negative dependency check")

    want_native = args.target in ("native", "both") or (args.target == "auto" and has_native)
    want_wasm = args.target in ("wasm", "both", "auto")
    if want_native and not has_native:
        raise RuntimeError("native target requested but cmake/ninja/g++/objdump are not available on PATH")

    native = build(out, False, use_direct=False) if want_native else None
    wasm = build(out, True, use_direct=use_direct) if want_wasm else None
    if before != snapshot():
        raise RuntimeError("input drift detected")
    if native is not None and wasm is not None and native != wasm:
        raise RuntimeError("different native vs wasm output")
    mode = "direct-em++" if use_direct else "cmake-ninja"
    print(f"PASS headless ({mode}, targets={'native+wasm' if (native and wasm) else 'wasm' if wasm else 'native'}) and unchanged sources")


if __name__ == "__main__":
    main()
