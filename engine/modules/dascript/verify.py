"""Build M1 scripts without requiring edits to the integration lead's root project."""
from pathlib import Path
import argparse
import hashlib
import json
import math
import os
import re
import runpy
import shutil
import stat
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True

REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))
FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
DEFAULT_SUBPROCESS_TIMEOUT = 900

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


def _validate_timeout(timeout):
    if (isinstance(timeout, bool) or not isinstance(timeout, (int, float))
            or not math.isfinite(timeout) or timeout <= 0):
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return timeout


def _child_env(extra=None):
    env = os.environ.copy()
    if extra:
        env.update(extra)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def _is_reparse_or_link(path: Path) -> bool:
    if path.is_symlink():
        return True
    is_junction = getattr(os.path, "isjunction", None)
    if is_junction is not None and is_junction(path):
        return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    if stat.S_ISLNK(st.st_mode):
        return True
    if getattr(st, "st_reparse_tag", 0) in REPARSE_LINK_TAGS:
        return True
    return bool(getattr(st, "st_file_attributes", 0) & FILE_ATTRIBUTE_REPARSE_POINT)


def validate_output_dir(raw_output, forbidden_roots) -> Path:
    raw_str = os.fspath(raw_output)
    if not isinstance(raw_str, str) or not raw_str or not raw_str.strip():
        raise RuntimeError("--output must be a non-empty path")
    if "\x00" in raw_str or any(ord(ch) < 32 or ord(ch) == 127 for ch in raw_str):
        raise RuntimeError("--output contains disallowed control or NUL characters")
    raw_path = Path(raw_str)
    non_drive = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive):
        raise RuntimeError(f"--output contains invalid colon or ADS syntax: {raw_str}")
    prefix = Path(raw_path.anchor) if raw_path.is_absolute() else Path.cwd()
    rel_parts = raw_path.parts[1:] if raw_path.is_absolute() else raw_path.parts
    for part in rel_parts:
        if part == ".":
            continue
        if part == "..":
            prefix = prefix.parent
            continue
        prefix = prefix / part
        if _is_reparse_or_link(prefix):
            raise RuntimeError(f"--output must not traverse symlink or junction: {prefix}")
    candidate = Path(os.path.abspath(raw_str))
    anchor = Path(candidate.anchor) if candidate.anchor else None
    for current in (candidate, *candidate.parents):
        if anchor is not None and current == anchor:
            break
        if sys.platform == "darwin" and str(current) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_or_link(current):
            raise RuntimeError(f"--output must not use symlink or junction: {current}")
    if candidate.exists() and not candidate.is_dir():
        raise RuntimeError(f"--output exists and is not a directory: {candidate}")
    resolved = candidate.resolve(strict=False)
    for path_item in (candidate, resolved):
        if (path_item == path_item.parent
                or (path_item.anchor and path_item == Path(path_item.anchor))
                or len(path_item.parts) <= 1):
            raise RuntimeError(f"--output must not be a filesystem or drive root: {path_item}")
    for forbidden in forbidden_roots:
        for forbidden_root in (forbidden, forbidden.resolve()):
            for path_item in (candidate, resolved):
                if path_item.is_relative_to(forbidden_root):
                    raise RuntimeError(f"--output must be outside {forbidden_root}: {path_item}")
                if forbidden_root.is_relative_to(path_item):
                    raise RuntimeError(f"--output must not be an ancestor of {forbidden_root}: {path_item}")
    return resolved


def _unique_json_object(pairs):
    result = {}
    for key, value in pairs:
        if "\x00" in key:
            raise ValueError("NUL byte is not allowed in JSON key")
        if key in result:
            raise ValueError(f"duplicate JSON key: {key!r}")
        result[key] = value
    return result


def _reject_json_constant(token):
    raise ValueError(f"non-standard JSON constant not allowed: {token!r}")


def _strict_json_float(token):
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"non-finite JSON float not allowed: {token!r}")
    return value


def parse_json_strict(text, *, context="JSON"):
    if not isinstance(text, str):
        raise ValueError(f"{context}: expected JSON string")
    if "\x00" in text:
        raise ValueError(f"{context}: NUL byte is not allowed in JSON")
    try:
        return json.loads(
            text,
            object_pairs_hook=_unique_json_object,
            parse_constant=_reject_json_constant,
            parse_float=_strict_json_float,
        )
    except (ValueError, RecursionError) as exc:
        raise ValueError(f"{context}: invalid JSON: {exc}") from exc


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
        proc = subprocess.run(["git", "--no-optional-locks", *args], cwd=source, env=_child_env(),
                              capture_output=True, encoding="utf-8", errors="replace", shell=False, timeout=90)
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
    if manifest_path.exists() or manifest_path.is_symlink():
        if _is_reparse_or_link(manifest_path):
            raise RuntimeError(f"{target}: symlink or junction not allowed for {manifest_path}")
        if not manifest_path.is_file():
            raise RuntimeError(f"{target}: expected regular file at {manifest_path}")
        try:
            data = parse_json_strict(manifest_path.read_text(encoding="utf-8"), context=str(manifest_path))
        except (OSError, UnicodeDecodeError, ValueError) as exc:
            raise RuntimeError(f"{target}: invalid {manifest_path}: {exc}") from exc
        if not isinstance(data, dict) or not all(isinstance(k, str) and isinstance(v, str) for k, v in data.items()):
            raise RuntimeError(f"{target}: {manifest_path} must be a JSON object of string hashes")
        manifest_hashes = data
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


def run(command, log, cwd=ROOT, timeout=DEFAULT_SUBPROCESS_TIMEOUT):
    _validate_timeout(timeout)
    command = list(map(str, command))
    if os.name == "nt" and command and command[0].lower().endswith((".bat", ".cmd")):
        command = ["cmd", "/c", *command]
    print(" ".join(command), flush=True)
    try:
        with log.open("wb") as stream:
            result = subprocess.run(
                command,
                cwd=cwd,
                env=_child_env(),
                stdout=stream,
                stderr=subprocess.STDOUT,
                shell=False,
                timeout=timeout,
            )
    except subprocess.TimeoutExpired:
        with log.open("ab") as stream:
            stream.write(f"\nTIMEOUT after {timeout}s\n".encode("utf-8"))
        raise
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
    commands = parse_json_strict(
        (build / "compile_commands.json").read_text(encoding="utf-8"),
        context="compile_commands.json",
    )
    if not isinstance(commands, list) or not all(isinstance(item, dict) for item in commands):
        raise RuntimeError("compile_commands.json must be a list of objects")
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
    das, cache = args.dascript_dir.resolve(), args.das_cache.resolve()
    targets = [args.target] if args.target else list(HASHES)
    if args.rebuild_vendor and "wasm" in targets and "NOVA_VENDOR_LOCK" in os.environ:
        parser.error("--rebuild-vendor cannot replace the prebuilt inputs pinned by NOVA_VENDOR_LOCK")
    try:
        out = validate_output_dir(args.output, [ROOT, das])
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
    except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as error:
        parser.error(str(error))
    if args.preflight_only:
        print(f"PASS preflight {'+'.join(targets)} daScript={das} cache={cache if not args.rebuild_vendor else 'source'}")
        return
    out.mkdir(parents=True, exist_ok=True)
    os.environ.update(TEMP=str(out), TMP=str(out), TMPDIR=str(out), PYTHONDONTWRITEBYTECODE="1")
    os.environ.setdefault("BINARYEN_CORES", "4")
    if run(["git", "rev-parse", "HEAD"], out / "revision.log", das, timeout=90).strip() != REV or run(
            ["git", "status", "--porcelain"], out / "status.log", das, timeout=90).strip():
        raise RuntimeError(f"expected clean locked daScript checkout at {das}")
    results = [verify(target, args.rebuild_vendor, out, das, cache) for target in targets]
    if len(results[0]) != 10 or results[0] != results[-1]:
        raise RuntimeError("missing or inconsistent VM/DVM results")


if __name__ == "__main__":
    main()
