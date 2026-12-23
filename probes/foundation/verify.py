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


def verify_pinned_text(path, expected):
    data = path.read_bytes()
    raw = hashlib.sha256(data).hexdigest()
    if raw == expected:
        return
    # Accept only a uniform CRLF checkout of the exact pinned LF text. No
    # decoding, whitespace trimming, mixed line endings or digest replacement.
    rest = data.replace(b"\r\n", b"")
    if b"\r\n" in data and b"\r" not in rest and b"\n" not in rest:
        normalized = hashlib.sha256(data.replace(b"\r\n", b"\n")).hexdigest()
        print(f"CRLF checkout {path} raw_sha256={raw} lf_sha256={normalized}")
        if normalized == expected:
            return
    raise ValueError(f"Pinned input differs: {path} raw_sha256={raw} expected_sha256={expected}")


def validate_inputs(include, godot):
    for source in sorted([*HERE.glob("*.h"), *HERE.glob("*.cpp")]):
        errors = list(cpp_violations(source.name, source.read_text(encoding="utf8")))
        if errors:
            raise ValueError(errors)
    if not list(cpp_violations("negative.cpp", "#include <vector>\n")):
        raise ValueError("Expected rejection of a project STL container")
    sources = json.loads((HERE / "sources.json").read_text(encoding="utf8"))
    verify_pinned_text(HERE / "LICENSE-Godot.txt", sources["godot"]["sha256"]["LICENSE.txt"])
    if godot:
        hashes = sources["godot"]["sha256"] | sources["godot"]["reviewed_headers"]
        for name, expected in hashes.items():
            path = godot / name
            verify_pinned_text(path, expected)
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
        verify_pinned_text(include / name, expected)


def reference():
    digest = 2166136261
    for limit in (1, 5, 8):
        total = sum(1 + i % limit for i in range(1024))
        for value in range(1, total + 1):
            digest = ((digest ^ value) * 16777619) & 0xffffffff
    return str(digest)


def verify(directory, include, wasm, native_compiler="auto"):
    directory.mkdir()
    if native_compiler == "auto":
        native_compiler = "cl" if sys.platform == "win32" and not shutil.which("g++") else "g++"
    tool = "em++" if wasm else native_compiler
    compiler = shutil.which(tool)
    if not compiler:
        raise RuntimeError(f"Missing C++ compiler: {tool}")
    msvc = tool == "cl"
    flags = (["/nologo", "/std:c++20", "/O2", "/W4", "/WX", "/EHs-c-", "/GR-", "/utf-8", "/permissive-"]
             if msvc else ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti"])

    def run(*cmd):
        proc = subprocess.run(cmd, cwd=directory, capture_output=True, text=True, errors="replace")
        with (directory / "commands.log").open("a", encoding="utf8") as log:
            log.write(subprocess.list2cmdline(cmd) + "\n" + proc.stdout + proc.stderr + f"\nexit {proc.returncode}\n")
        if proc.returncode:
            raise RuntimeError(proc.stderr or proc.stdout or f"Process failed: {proc.returncode}")
        return proc.stdout.strip()

    def compile_object(stem, source, *extra):
        if msvc:
            run(compiler, *flags, *extra, "/sourceDependencies", stem + ".json", "/c",
                str(HERE / source), "/Fo" + stem + ".obj")
            # MSVC's JSON output is independent of the language of /showIncludes.
            deps = json.loads((directory / (stem + ".json")).read_text(encoding="utf-8-sig"))["Data"]["Includes"]
            if not deps or not all(isinstance(p, str) for p in deps):
                raise ValueError(f"Missing MSVC include evidence: {stem}")
            return stem + ".obj", "\n".join(deps).replace("\\", "/").lower()
        run(compiler, *flags, *extra, "-MD", "-c", str(HERE / source), "-o", stem + ".o")
        deps = (directory / (stem + ".d")).read_text(encoding="utf8")
        return stem + ".o", deps.replace("\\", "/").lower()

    if not msvc:
        run(compiler, "--version")
    for header in ("bridge.h", "bounded_queue.h"):
        (directory / "one.cpp").write_text(f'#include "{header}"\n', encoding="ascii")
        if msvc:
            run(compiler, *flags, "/Bv", "/I" + str(HERE), "/Zs", "one.cpp")
        else:
            run(compiler, *flags, "-I", str(HERE), "-fsyntax-only", "one.cpp")
    for mode in (["pure", "mixed"] if include else ["pure"]):
        defines = (["/DNOVA_TEST_BRIDGE"] if msvc else ["-DNOVA_TEST_BRIDGE"]) if mode == "mixed" else []
        consumer, own_headers = compile_object(mode, "check.cpp", *defines)
        if "rmlui/" in own_headers:
            raise ValueError("Vendor header in the consumer")
        objects = [consumer]
        if mode == "mixed":
            vendor_flags = (["/DNDEBUG", "/DRMLUI_STATIC_LIB", "/external:I" + str(include), "/external:W0"]
                            if msvc else ["-DNDEBUG", "-DRMLUI_STATIC_LIB", "-isystem", str(include)])
            bridge, vendor_headers = compile_object("bridge", "bridge.cpp", *vendor_flags)
            if "rmlui/core/span.h" not in vendor_headers:
                raise ValueError("Private bridge did not consume RmlUi")
            objects.append(bridge)
        binary = mode + (".js" if wasm else ".exe")
        if msvc:
            run(compiler, "/nologo", *objects, "/Fe:" + binary, "/link", "/MAP:" + mode + ".map")
        else:
            link = ["-sENVIRONMENT=node", "-sWASM_ASYNC_COMPILATION=0"] if wasm else []
            run(compiler, *objects, *link, "-Wl,-Map," + mode + ".map", "-o", binary)
        result = run("node", binary) if wasm else run(str(directory / binary))
        if result != reference():
            raise ValueError(f"{mode} returned {result}, expected {reference()}")
        print(directory.name, mode, result, "PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--rml-include", type=Path)
    parser.add_argument("--native-compiler", choices=("auto", "g++", "cl"), default="auto",
                        help="Auto prefers g++; cl requires an x64 Visual Studio developer shell")
    parser.add_argument("--godot", type=Path, help="Pinned Godot source root")
    args = parser.parse_args()
    vendor = args.rml_include.resolve() if args.rml_include else None
    validate_inputs(vendor, args.godot)
    output = args.output.resolve()
    output.mkdir(parents=True)
    for arch in ("native", "wasm"):
        verify(output / arch, vendor, arch == "wasm", args.native_compiler)
    if not vendor:
        print("SKIP mixed (no RmlUi include directory supplied)")
