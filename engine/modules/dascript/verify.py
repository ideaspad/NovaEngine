"""Build M1 scripts without requiring edits to the integration lead's root project."""
from pathlib import Path
import argparse
import hashlib
import json
import os
import re
import runpy
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]
TEMP = Path("C:/AA/.temp/NovaEngine")
NOVA_TOOLCHAINS = Path.home() / ".nova_toolchains"
OUT = Path(tempfile.gettempdir()) / "nova-dascript-m1"
DAS = (NOVA_TOOLCHAINS / "deps/dascript-886801f9") if (NOVA_TOOLCHAINS / "deps/dascript-886801f9").is_dir() else (TEMP / "deps/dascript-886801f9")
REV = "886801f9d006a878deb83de86f73f02545459338"
CACHE = (NOVA_TOOLCHAINS / "das_cache") if (NOVA_TOOLCHAINS / "das_cache").is_dir() else (TEMP / "TASK-001-01/run-20261215")
HASHES = {
    "native": ("9f58b0aa230544f76783d785028f517a81024e2f588b46e6fa1d947ad5f4532d",
               "09eb6bc590f647324045f80ea50fe87c9f6b91ef7514b9ed671a36cae1da32c5"),
    "wasm": ("ae0d42e0dc89a4f06f9d61da326a9bc157e00927211d67573283be79bf0f1bd8",
             "79c8bd77b5ec105eaa5ff23e5e7b5d438412b3d7183a814ad164632003a6474e"),
}
INCLUDE = """
cmake_minimum_required(VERSION 3.24)
project(NovaScriptVerification LANGUAGES C CXX)
set(NOVA_STRICT_WARNINGS ON)
# Foundation's existing helper locates its files relative to CMAKE_SOURCE_DIR.
set(CMAKE_SOURCE_DIR "${NOVA_ROOT}")
include("${NOVA_ROOT}/cmake/NovaFoundation.cmake")
foreach(dir platform/core kernel scene reflection extension scripting modules/dascript)
    add_subdirectory("${NOVA_ROOT}/engine/${dir}" "engine/${dir}")
endforeach()
"""


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def add_dependency_args(parser):
    # Keep DAS/CACHE constants stable for verifier modules that import this file via runpy.
    parser.add_argument("--dascript-dir", type=Path, default=os.getenv("DASCRIPT_DIR") or DAS,
                        help="Clean daScript 0.6.6 checkout (DASCRIPT_DIR)")
    parser.add_argument("--das-cache", "--das-archive-root", type=Path,
                        default=os.getenv("NOVA_DAS_CACHE") or CACHE,
                        help="Root containing native/ and wasm/ locked archives (NOVA_DAS_CACHE)")
    parser.add_argument("--preflight-only", action="store_true",
                        help="Check offline inputs without compiling or creating build directories")


def check_checkout(source, revision, label, version_pattern, inputs):
    for name in ("CMakeLists.txt", *inputs):
        if not (source / name).is_file():
            raise RuntimeError(f"{label}: missing {source / name}; supply clean checkout {revision}")
    if not re.search(version_pattern, (source / "CMakeLists.txt").read_text(encoding="utf-8")):
        raise RuntimeError(f"{label}: version mismatch in {source / 'CMakeLists.txt'}")

    def git(*args):
        proc = subprocess.run(["git", "--no-optional-locks", *args], cwd=source, capture_output=True,
                              encoding="utf-8", errors="replace", timeout=90)
        if proc.returncode:
            raise RuntimeError(f"{label}: {source}: {proc.stderr.strip()}")
        return proc.stdout.strip()

    if Path(git("rev-parse", "--show-toplevel")).resolve() != source.resolve():
        raise RuntimeError(f"{label}: expected checkout root at {source}")
    actual = git("rev-parse", "HEAD")
    if actual != revision:
        raise RuntimeError(f"{label}: {source}: expected HEAD {revision}, got {actual}")
    if git("status", "--porcelain"):
        raise RuntimeError(f"{label}: dirty checkout at {source}")


def check_dascript(source):
    check_checkout(source, REV, "daScript 0.6.6 (--dascript-dir)", r"project\s*\(DAS VERSION 0\.6\.6\)",
                   ("daslib/builtin.das", "include/daScript/daScript.h", "3rdparty/fmt/include/fmt/format.h"))


def parse_emcc_version(text):
    m = re.search(r"\b(\d+)\.(\d+)\.(\d+)\b", text or "")
    if not m:
        return None
    return tuple(int(m.group(i)) for i in (1, 2, 3))


def require_min_emcc(text, minimum=(3, 1, 41)):
    ver = parse_emcc_version(text)
    if ver is None or ver < minimum:
        raise RuntimeError(f"expected Emscripten >= {'.'.join(map(str, minimum))}, got: {text!r}")
    return ver


def check_archives(directory, target, allow_custom=False, *, das_cache=None):
    pins = None
    if target == "wasm" and "NOVA_VENDOR_LOCK" in os.environ:
        lock = runpy.run_path(str(ROOT / "scripts/nova_vendor_lock.py"))
        pins = lock["configured_vendor_lock"](das_cache or directory.parent)
    custom_allowed = allow_custom or (os.environ.get("NOVA_ALLOW_CUSTOM_DAS_ARCHIVES", "").strip() == "1")
    manifest_hashes = None
    manifest_path = directory / "checksums.json"
    if manifest_path.is_file():
        try:
            data = json.loads(manifest_path.read_text(encoding="utf-8"))
            if isinstance(data, dict):
                manifest_hashes = data
        except (OSError, ValueError):
            manifest_hashes = None
    paths = []
    for library, expected in zip(("full", "uriparser"), HASHES[target], strict=True):
        filename = f"libnova_das_{library}.a"
        path = directory / filename
        if not path.is_file():
            raise RuntimeError(f"{target}: missing {path}; supply --das-cache with native/ and wasm/ archives")
        actual = digest(path)
        manifest_expected = manifest_hashes.get(filename) if manifest_hashes else None
        if pins is not None:
            expected = pins[lock["WASM_KEYS"][filename]]
            if actual != expected:
                raise RuntimeError(f"{target}: {path}: SHA-256 mismatch vs NOVA_VENDOR_LOCK: expected {expected}, got {actual}")
        elif manifest_expected:
            if actual != manifest_expected:
                raise RuntimeError(f"{target}: {path}: SHA-256 mismatch vs checksums.json: expected {manifest_expected}, got {actual}")
        elif not custom_allowed and actual != expected:
            raise RuntimeError(f"{target}: {path}: SHA-256 mismatch: expected {expected}, got {actual}")
        paths.append(path)
    return paths


def vendor_path_in(text, *paths):
    normalized = text.replace("\\", "/").casefold()
    return any(path.as_posix().casefold() + "/" in normalized for path in paths)


def check_tools(names, path=None):
    missing = [name for name in names if not shutil.which(name, path=path)]
    if missing:
        raise RuntimeError("missing tools on PATH: " + ", ".join(missing))


def run(command, log, cwd=ROOT):
    command = list(map(str, command))
    print(" ".join(command), flush=True)
    with log.open("wb") as stream:
        result = subprocess.run(command, cwd=cwd, stdout=stream, stderr=subprocess.STDOUT)
    output = log.read_text(encoding="utf-8", errors="replace")
    if result.returncode:
        print(output[-5000:], flush=True)
        raise RuntimeError(f"{log}: exit {result.returncode}")
    return output


def verify(target, rebuild, out=OUT, das=DAS, cache=CACHE):
    wasm = target == "wasm"
    build = out / (target + "-m1")
    build.mkdir(parents=True, exist_ok=True)
    archives = build / "archives"
    if not rebuild:
        archives.mkdir(exist_ok=True)
        for source in check_archives(cache / target, target):
            dest = archives / source.name
            if not dest.is_file() or digest(dest) != digest(source):
                shutil.copyfile(source, dest)
        check_archives(archives, target, das_cache=cache)
    hook = build / "driver/CMakeLists.txt"
    hook.parent.mkdir(exist_ok=True)
    hook.write_text(INCLUDE, encoding="utf-8")
    prefix = [shutil.which("emcmake"), "cmake"] if wasm else ["cmake", "-DCMAKE_CXX_COMPILER=g++", "-DCMAKE_C_COMPILER=gcc"]
    run(prefix + ["-G", "Ninja", "-S", hook.parent, "-B", build, "-DCMAKE_BUILD_TYPE=Release",
                  "-DNOVA_BUILD_FOUNDATION_TESTS=OFF", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
                  "-DNOVA_BUILD_SCRIPT_TESTS=ON", f"-DNOVA_ROOT={ROOT.as_posix()}",
                  f"-DDASCRIPT_DIR={das.as_posix()}", "-DNOVA_DAS_ARCHIVE_DIR=" + ("" if rebuild else archives.as_posix())],
        build / "configure.log")
    tests = ["nova_script_tests", "nova_e02_channels", "nova_e02_pool"]
    run(["cmake", "--build", build, "--parallel", "3", "--target", *tests], build / "build.log")
    commands = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
    for command in commands:
        if Path(command["file"]).name in ("scripting.cpp", "mock_language.cpp", "test_vm.cpp", "test_main.cpp",
                                         "e02_channels.cpp", "e02_pool.cpp"):
            if (vendor_path_in(command["command"], das) or "dascript-886801f9" in command["command"]
                    or "-fno-exceptions" not in command["command"]):
                raise RuntimeError("vendor flags leaked into " + command["file"])
    compiler = shutil.which("em++" if wasm else "g++")
    for directory in ["scripting", "modules/dascript"]:
        for header in (ROOT / "engine" / directory).glob("*.hpp"):
            source = build / (header.stem + "_standalone.cpp")
            source.write_text(f'#include "{header.as_posix()}"\n', encoding="utf-8")
            trace = run([compiler, "-std=c++20", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra", "-Werror",
                         "-Iengine/foundation", "-Iengine/scene", "-Iengine/kernel/core", "-Iengine/kernel/jobs",
                         "-Iengine/platform/core", "-H", "-fsyntax-only", source], source.with_suffix(".log"))
            if "dascript-886801f9" in trace or vendor_path_in(trace, das):
                raise RuntimeError("vendor header leak " + header.name)
    binaries = build / "engine/modules/dascript"
    launcher = ["node"] if wasm else []
    suffix = ".js" if wasm else ".exe"
    for test in tests:
        link_map = (binaries / (test + ".map")).read_text(encoding="utf-8", errors="replace")
        if "nova_das_full" not in link_map:
            raise RuntimeError("missing interpreter in " + test)
    output = run(launcher + [binaries / (tests[0] + suffix)], build / "tests.log", build)
    print(output, flush=True)
    cases = [line for line in output.splitlines() if line.startswith("PASS ")]
    if {line.split()[1] for line in cases} != {f"{suite}-0{i}" for suite in ("VM", "DVM") for i in range(1, 6)}:
        raise RuntimeError("incomplete VM/DVM coverage")
    for size in ("1000", "10000"):
        for channel in ("direct", "ptr", "variant", "pool"):
            pool = channel == "pool"
            exe = binaries / (tests[2 if pool else 1] + suffix)
            log = build / f"e02-{size}-{channel}.log"
            data = run(launcher + [exe, size] + ([] if pool else [channel]), log, build)
            match = re.search(rf"^E02 {size} {channel} single_us=([0-9.]+) batch_us=([0-9.]+) rounds=160$",
                              data, re.MULTILINE)
            if not match or data.count("sample ") != 18 or min(map(float, match.groups())) <= 0:
                raise RuntimeError(f"missing E02 samples {log}")
            print(match.group(), flush=True)
    return cases


def main(argv=None):
    parser = argparse.ArgumentParser()
    add_dependency_args(parser)
    parser.add_argument("--output", type=Path, default=OUT)
    parser.add_argument("--target", choices=HASHES)
    parser.add_argument("--rebuild-vendor", action="store_true")
    args = parser.parse_args(argv)
    out, das, cache = args.output.resolve(), args.dascript_dir.resolve(), args.das_cache.resolve()
    targets = [args.target] if args.target else list(HASHES)
    if args.rebuild_vendor and "wasm" in targets and "NOVA_VENDOR_LOCK" in os.environ:
        parser.error("--rebuild-vendor cannot replace the prebuilt inputs pinned by NOVA_VENDOR_LOCK")
    try:
        if out.is_relative_to(ROOT) or out.is_relative_to(das):
            raise RuntimeError(f"--output must be outside the project and daScript checkout: {out}")
        check_tools(["git"])
        check_dascript(das)
        if not args.rebuild_vendor:
            for target in targets:
                check_archives(cache / target, target)
        tools = ["cmake", "ninja"]
        if "native" in targets:
            tools += ["gcc", "g++"]
        if "wasm" in targets:
            tools += ["emcmake", "em++", "node"]
        check_tools(tools)
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
        parser.error(str(error))
    if args.preflight_only:
        print(f"PASS preflight {'+'.join(targets)} daScript={das} cache={cache if not args.rebuild_vendor else 'source'}")
        return
    out.mkdir(parents=True, exist_ok=True)
    os.environ.update(TEMP=str(out), TMP=str(out), TMPDIR=str(out))
    os.environ.setdefault("BINARYEN_CORES", "4")
    if run(["git", "rev-parse", "HEAD"], out / "revision.log", das).strip() != REV or run(
            ["git", "status", "--porcelain"], out / "status.log", das).strip():
        raise RuntimeError(f"expected clean locked daScript checkout at {das}")
    results = [verify(target, args.rebuild_vendor, out, das, cache) for target in targets]
    if len(results[0]) != 10 or results[0] != results[-1]:
        raise RuntimeError("missing or inconsistent VM/DVM results")


if __name__ == "__main__":
    main()
