"""Offline TEST-001-09. Use a clean output directory. RmlUi headers are optional."""
import argparse
import hashlib
import json
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


sys.path.insert(0, str(HERE.parents[1] / "scripts"))
from check_docs import cpp_violations


def validate_inputs(include, godot):
    for source in sorted([*HERE.glob("*.h"), *HERE.glob("*.cpp")]):
        errors = list(cpp_violations(source.name, source.read_text(encoding="utf8")))
        if errors:
            raise ValueError(errors)
    if not list(cpp_violations("negative.cpp", "#include <vector>\n")):
        raise ValueError("Expected rejection of a project STL container")
    sources = json.loads((HERE / "sources.json").read_text(encoding="utf8"))
    if hashlib.sha256((HERE / "LICENSE-Godot.txt").read_bytes()).hexdigest() != sources["godot"]["sha256"]["LICENSE.txt"]:
        raise ValueError("Godot license differs from the recorded upstream file")
    if godot:
        hashes = sources["godot"]["sha256"] | sources["godot"]["reviewed_headers"]
        for name, expected in hashes.items():
            path = godot / name
            if hashlib.sha256(path.read_bytes()).hexdigest() != expected:
                raise ValueError(f"Godot input differs: {name}")
            if path.suffix == ".h":
                issues = list(cpp_violations(name, path.read_text(encoding="utf-8-sig")))
                if issues:
                    raise ValueError(issues)
        print("Godot", len(hashes) - 1, "headers and license verified (source scan only)")
    else:
        print("SKIP upstream Godot file comparison")
    if not include:
        return
    lock = json.loads((HERE.parent / "common/baseline.lock.json").read_text(encoding="utf8"))
    if lock["dependencies"]["RmlUi"]["commit"] != sources["RmlUi"]["commit"]:
        raise ValueError("RmlUi baseline changed")
    for name, expected in sources["RmlUi"]["sha256"].items():
        if hashlib.sha256((include / name).read_bytes()).hexdigest() != expected:
            raise ValueError(f"RmlUi header content differs: {name}")


def reference():
    digest = 2166136261
    for limit in (1, 5, 8):
        total = sum(1 + i % limit for i in range(1024))
        for value in range(1, total + 1):
            digest = ((digest ^ value) * 16777619) & 0xffffffff
    return str(digest)


def verify(directory, include, wasm):
    directory.mkdir()
    compiler = shutil.which("em++" if wasm else "g++")
    if not compiler:
        raise RuntimeError("Missing C++ compiler")
    flags = ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti"]

    def run(*cmd):
        proc = subprocess.run(cmd, cwd=directory, capture_output=True, text=True, errors="replace")
        with (directory / "commands.log").open("a", encoding="utf8") as log:
            log.write(subprocess.list2cmdline(cmd) + "\n" + proc.stdout + proc.stderr + f"\nexit {proc.returncode}\n")
        if proc.returncode:
            raise RuntimeError(proc.stderr or proc.stdout or f"Process failed: {proc.returncode}")
        return proc.stdout.strip()

    run(compiler, "--version")
    for header in ("bridge.h", "bounded_queue.h"):
        (directory / "one.cpp").write_text(f'#include "{header}"\n', encoding="ascii")
        run(compiler, *flags, "-I", str(HERE), "-fsyntax-only", "one.cpp")
    for mode in (["pure", "mixed"] if include else ["pure"]):
        objects = [mode + ".o"]
        defines = ["-DNOVA_TEST_BRIDGE"] if mode == "mixed" else []
        run(compiler, *flags, *defines, "-MD", "-c", str(HERE / "check.cpp"), "-o", objects[0])
        if mode == "mixed":
            run(compiler, *flags, "-DNDEBUG", "-DRMLUI_STATIC_LIB", "-isystem", str(include),
                "-MD", "-c", str(HERE / "bridge.cpp"), "-o", "bridge.o")
            objects.append("bridge.o")
        binary = mode + (".js" if wasm else ".exe")
        link = ["-sENVIRONMENT=node", "-sWASM_ASYNC_COMPILATION=0"] if wasm else []
        own_headers = (directory / (mode + ".d")).read_text(encoding="utf8")
        if "RmlUi/" in own_headers.replace("\\", "/"):
            raise ValueError("Vendor header in the consumer")
        if mode == "mixed":
            vendor_headers = (directory / "bridge.d").read_text(encoding="utf8").replace("\\", "/")
            if "RmlUi/Core/Span.h" not in vendor_headers:
                raise ValueError("Private bridge did not consume RmlUi")
        run(compiler, *objects, *link, "-Wl,-Map," + mode + ".map", "-o", binary)
        result = run("node", binary) if wasm else run(str(directory / binary))
        if result != reference():
            raise ValueError(f"{mode} returned {result}, expected {reference()}")
        print(directory.name, mode, result, "PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--rml-include", type=Path)
    parser.add_argument("--godot", type=Path, help="Pinned Godot source root")
    args = parser.parse_args()
    vendor = args.rml_include.resolve() if args.rml_include else None
    validate_inputs(vendor, args.godot)
    output = args.output.resolve()
    output.mkdir(parents=True)
    for arch in ("native", "wasm"):
        verify(output / arch, vendor, arch == "wasm")
    if not vendor:
        print("SKIP mixed (no RmlUi include directory supplied)")
