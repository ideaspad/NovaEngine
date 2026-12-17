"""Standalone Wave 2 verification, with no writes to the source tree."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[2]
DIRS = ("engine/platform/core", "engine/kernel/jobs", "engine/kernel/core", "shells/headless")
INCLUDES = ("engine/foundation", *DIRS)
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions"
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


def run(out, *cmd, timeout=180):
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


def build(out, wasm):
    target = "wasm" if wasm else "native"
    dest = out/target
    compiler = "em++" if wasm else "g++"
    run(out, compiler, "--version")
    run(out, *(["emcmake"] if wasm else []), "cmake", "-G", "Ninja", "-S", out, "-B", dest,
        "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON")
    run(out, "cmake", "--build", dest, "-j", "4", "-v")
    headers = []
    for folder in DIRS:
        for header in sorted((ROOT/folder).glob("*.hpp")):
            unit = dest/(header.stem+"_check.cpp")
            unit.write_text(f'#include "{header.as_posix()}"\n', encoding="utf-8")
            run(out, compiler, *FLAGS.split(), *["-I"+str(ROOT/d) for d in INCLUDES],
                "-MD", "-MF", str(unit)+".d", "-c", unit, "-o", str(unit)+".o")
            headers.append(header.name)
    print(target, "standalone", headers)
    records = []
    for name in ("nova_headless", "nova_headless_tests"):
        base = dest/"headless"/name
        linkmap = base.with_suffix(".map").read_text(encoding="utf-8", errors="replace")
        inspect(linkmap)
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
        stdout, stderr = run(out, *cmd, timeout=45)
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
    out = parser.parse_args().output.resolve()
    if out.is_relative_to(ROOT.parent) or (out.exists() and any(out.iterdir())):
        parser.error("provide a fresh directory outside the repository")
    out.mkdir(parents=True, exist_ok=True)
    os.environ["TEMP"] = os.environ["TMP"] = str(out)
    (out/"CMakeLists.txt").write_text(WRAPPER.replace("@ROOT@", ROOT.as_posix()), encoding="utf-8")
    before = snapshot()
    (out/"sources.json").write_text(json.dumps(before, indent=2), encoding="utf-8")
    for tool in ("cmake", "ninja", "node"):
        run(out, tool, "--version")
    for injected in ("user32.dll", "libgdi32.a", "vulkan-1.dll", "opengl32", "RmlUi", "winmm", "WebAudio"):
        try:
            inspect(injected)
        except RuntimeError:
            continue
        raise RuntimeError("missing negative dependency check")
    native = build(out, False)
    wasm = build(out, True)
    if before != snapshot() or native != wasm:
        raise RuntimeError("input drift or different output")
    print("PASS identical normalized traces and unchanged sources")


if __name__ == "__main__":
    main()
