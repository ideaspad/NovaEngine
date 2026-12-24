"""FUZZ-04 cross-replay and four-scale interpreter traversal checks on Emscripten WASM (ADR-0021). Python 3.11+."""
import sys

sys.dont_write_bytecode = True

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import re
import runpy
import shutil
import stat
import statistics
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
OUT = Path(os.environ.get("TEMP", tempfile.gettempdir())) / "nova-fuzz04"
# Use the locked script suite's archive identities, without invoking its driver or writing to its build.
LOCK = runpy.run_path(str(ROOT / "engine/modules/dascript/verify.py"))
SCALES = (1000, 10000, 20000, 50000)
TICKS = 24
DEFAULT_SUBPROCESS_TIMEOUT = 900
VERSION_TIMEOUT = 60
GIT_TIMEOUT = 90
RUN_TIMEOUT = 300
_REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))
_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)

# The hook runs after project() in the existing root build. CMake resolves target
# references at generation time, once Scene and both interpreter bridges exist.
HOOK = """
add_executable(script_core_replay tests/runtime/script_core_replay.cpp)
target_link_libraries(script_core_replay PRIVATE nova_dascript nova_e02_bridge)
target_compile_features(script_core_replay PRIVATE cxx_std_20)
set_target_properties(script_core_replay PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(script_core_replay PRIVATE -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off)
target_link_options(script_core_replay PRIVATE -O2 -Wl,--gc-sections "-Wl,-Map,${CMAKE_BINARY_DIR}/replay.map")
if(EMSCRIPTEN)
    target_link_options(script_core_replay PRIVATE -fwasm-exceptions -sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0
        -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=33554432 -sSTACK_SIZE=2097152)
    set_target_properties(script_core_replay PROPERTIES SUFFIX ".js")
endif()
"""


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def _is_reparse_point(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                return True
        except OSError:
            return True
    os_isjunction = getattr(os.path, "isjunction", None)
    if callable(os_isjunction):
        try:
            if os_isjunction(path):
                return True
        except OSError:
            return True
    try:
        st = os.lstat(path)
    except (FileNotFoundError, NotADirectoryError):
        return False
    except OSError:
        return True
    if stat.S_ISLNK(st.st_mode):
        return True
    if getattr(st, "st_reparse_tag", 0) in _REPARSE_LINK_TAGS:
        return True
    return bool(getattr(st, "st_file_attributes", 0) & _FILE_ATTRIBUTE_REPARSE_POINT)


def _is_root_path(path: Path) -> bool:
    return (
        path == path.parent
        or not path.name
        or (bool(path.anchor) and path == Path(path.anchor))
        or len(path.parts) <= 1
    )


def _reject_reparse_ancestors(path: Path) -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if _is_root_path(ancestor):
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {ancestor}")


def validate_output_dir(raw_output, forbidden_roots) -> Path:
    if not isinstance(raw_output, (str, Path)):
        raise ValueError("--output must be a path string or Path")
    text = os.fspath(raw_output)
    if not isinstance(text, str) or not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError("--output contains NUL, control, or surrogate characters")
    if text.startswith(("\\\\?\\", "\\\\.\\", "//?/", "//./")):
        raise ValueError(f"--output must not use device path prefix: {raw_output}")
    raw_path = Path(text)
    if raw_path.drive and not raw_path.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")
    non_drive = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")

    if raw_path.is_absolute():
        cur = Path(raw_path.anchor)
        walk_parts = raw_path.parts[1:] if raw_path.anchor else raw_path.parts
    elif os.name == "nt" and not raw_path.drive and raw_path.root:
        cur = Path(Path.cwd().anchor)
        walk_parts = raw_path.parts[1:]
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd)
        cur = cwd
        walk_parts = raw_path.parts

    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {cur}")
            continue
        cur = cur / part
        if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(cur):
            raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {cur}")
        try:
            st_cur = os.lstat(cur)
        except (FileNotFoundError, NotADirectoryError):
            st_cur = None
        if st_cur is not None and not stat.S_ISDIR(st_cur.st_mode):
            raise ValueError(f"--output path or ancestor exists and is not a directory: {cur}")

    normalized = Path(os.path.abspath(text))
    if _is_root_path(normalized):
        raise ValueError(f"--output must not be a drive or filesystem root: {normalized}")
    _reject_reparse_ancestors(normalized)
    try:
        st = os.lstat(normalized)
    except (FileNotFoundError, NotADirectoryError):
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {normalized}")

    resolved = normalized.resolve(strict=False)
    if _is_root_path(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")

    roots = []
    for root in forbidden_roots:
        r = Path(root)
        roots.append(r)
        roots.append(r.resolve(strict=False))
        if r.parent != r and (r.parent / ".git").exists():
            roots.append(r.parent)
            roots.append(r.parent.resolve(strict=False))

    for forbidden in roots:
        for candidate in (normalized, resolved):
            if candidate.is_relative_to(forbidden):
                raise ValueError(f"--output must be outside {forbidden}: {candidate}")
            if forbidden.is_relative_to(candidate):
                raise ValueError(f"--output must not be an ancestor of {forbidden}: {candidate}")
    return resolved


def _reject_duplicate_json_keys(pairs):
    result = {}
    for key, value in pairs:
        if "\x00" in key:
            raise ValueError("NUL byte not allowed in JSON key")
        if key in result:
            raise ValueError(f"duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def _reject_json_constant(token: str):
    raise ValueError(f"non-standard JSON constant not allowed: {token!r}")


def _strict_json_float(token: str) -> float:
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"non-finite JSON float not allowed: {token!r}")
    return value


def strict_json_loads(raw):
    if isinstance(raw, (bytes, bytearray)):
        data = bytes(raw)
        if data.startswith(b"\xef\xbb\xbf"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if b"\x00" in data:
            raise ValueError("NUL byte is not allowed in JSON")
        text = data.decode("utf-8", errors="strict")
    elif isinstance(raw, str):
        if raw.startswith("\ufeff"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if "\x00" in raw:
            raise ValueError("NUL byte is not allowed in JSON")
        text = raw
    else:
        raise TypeError("JSON input must be str or bytes")
    return json.loads(
        text,
        object_pairs_hook=_reject_duplicate_json_keys,
        parse_constant=_reject_json_constant,
        parse_float=_strict_json_float,
    )


def strict_json_dumps(obj, *, indent=2) -> str:
    return json.dumps(obj, indent=indent, allow_nan=False)


def _validate_timeout(timeout) -> float:
    if (
        isinstance(timeout, bool)
        or not isinstance(timeout, (int, float))
        or not math.isfinite(timeout)
        or timeout <= 0
    ):
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return float(timeout)


def _validate_cmd(command) -> list[str]:
    if isinstance(command, (str, bytes, bytearray)) or not isinstance(command, (list, tuple)) or not command:
        raise ValueError("subprocess command must be a non-empty sequence of arguments")
    args = []
    for idx, item in enumerate(command):
        if item is None:
            raise ValueError(f"subprocess command argument at index {idx} is None")
        text = os.fspath(item) if isinstance(item, (str, os.PathLike)) else str(item)
        if not isinstance(text, str) or "\x00" in text:
            raise ValueError(f"invalid subprocess argument at index {idx}: {item!r}")
        if idx == 0 and not text.strip():
            raise ValueError("subprocess executable must be non-empty")
        args.append(text)
    if os.name == "nt" and args[0].lower().endswith((".bat", ".cmd")):
        args = ["cmd", "/c", *args]
    return args


def _child_env(extra=None) -> dict[str, str]:
    env = dict(os.environ)
    if extra:
        env.update(extra)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def run(log, command, cwd=ROOT, timeout=DEFAULT_SUBPROCESS_TIMEOUT):
    args = _validate_cmd(command)
    valid_timeout = _validate_timeout(timeout)
    print(" ".join(args), flush=True)
    try:
        with log.open("wb") as output:
            result = subprocess.run(
                args,
                cwd=cwd,
                env=_child_env(),
                stdout=output,
                stderr=subprocess.STDOUT,
                shell=False,
                timeout=valid_timeout,
            )
    except subprocess.TimeoutExpired:
        with log.open("ab") as output:
            output.write(f"\nTIMEOUT after {valid_timeout}s\n".encode("utf-8"))
        raise
    data = log.read_text(encoding="utf-8", errors="replace")
    require(not result.returncode, f"{log} exit {result.returncode}\n{data[-4000:]}")
    return data


def resolve_archive_dir(cache: Path, target: str) -> Path:
    if (cache / target / "libnova_das_full.a").is_file():
        return cache / target
    if (cache / "libnova_das_full.a").is_file():
        return cache
    env_dir = os.environ.get("NOVA_DAS_ARCHIVE_DIR", "").strip()
    if env_dir:
        candidate = Path(env_dir)
        if (candidate / "libnova_das_full.a").is_file():
            return candidate
    return cache / target


def build(out_dir: Path, target: str = "wasm", das: Path = None, cache_root: Path = None,
          allow_custom: bool = False):
    das = (das or LOCK["DAS"]).resolve()
    cache_root = (cache_root or LOCK["CACHE"]).resolve()
    folder = out_dir / target
    cache = folder / "archives"
    cache.mkdir(parents=True, exist_ok=True)
    archive_src = resolve_archive_dir(cache_root, target)
    verified_sources = LOCK["check_archives"](archive_src, target, allow_custom=allow_custom)
    archive_digests = []
    for source in verified_sources:
        name = source.name
        src_digest = LOCK["digest"](source)
        if not (cache / name).exists() or LOCK["digest"](cache / name) != src_digest:
            shutil.copyfile(source, cache / name)
        require(LOCK["digest"](cache / name) == src_digest, f"incorrect local archive {name}")
        archive_digests.append(src_digest)
    hook = folder / "fuzz04.cmake"
    hook.write_text(HOOK, encoding="utf-8")
    emcmake = shutil.which("emcmake")
    require(emcmake is not None, "missing required tool on PATH: emcmake")
    compiler = [emcmake, "cmake"]
    run(folder / "configure.log", compiler + [
        "-S", ROOT, "-B", folder, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
        "-DNOVA_BUILD_FOUNDATION_TESTS=OFF", "-DNOVA_BUILD_RENDERING=OFF", "-DNOVA_BUILD_HEADLESS=ON",
        "-DNOVA_BUILD_DASCRIPT=ON", "-DNOVA_BUILD_SCRIPT_TESTS=ON",
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", f"-DCMAKE_PROJECT_NovaEngine_INCLUDE={hook.as_posix()}",
        f"-DDASCRIPT_DIR={das.as_posix()}", f"-DNOVA_DAS_ARCHIVE_DIR={cache.as_posix()}"])
    commands = strict_json_loads((folder / "compile_commands.json").read_text(encoding="utf-8"))
    require(isinstance(commands, list) and all(isinstance(c, dict) for c in commands),
            "compile_commands.json must be a list of objects")
    entry, = [c["command"] for c in commands if Path(c["file"]).name == "script_core_replay.cpp"]
    for flag in ("-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti"):
        require(flag in entry.split(), f"missing {flag}")
    require(not any(item in entry for item in ("dascript-886801f9", "-fexceptions", "-fwasm-exceptions"))
            and not LOCK["vendor_path_in"](entry, das),
            "private interpreter settings leaked into the replay consumer")
    run(folder / "build.log", ["cmake", "--build", folder, "--target", "script_core_replay", "--parallel", "4"])
    link = (folder / "replay.map").read_text(encoding="utf-8", errors="replace")
    for library in ("nova_scene", "nova_scripting", "nova_c99_mock", "nova_dascript", "nova_e02_bridge", "nova_das_full"):
        require(library in link, f"{target} missing {library} in link map")
    return ["node", folder / "script_core_replay.js"], tuple(archive_digests)


def fnv(data):
    value = 14695981039346656037
    for byte in data:
        value = ((value ^ byte) * 1099511628211) & 0xffffffffffffffff
    return f"{value:016x}"


def replay(out_dir: Path, target, exe, mode):
    folder = out_dir / target
    log = run(folder / f"{mode}.log", exe + [mode], folder, timeout=RUN_TIMEOUT)
    require("ALLOC count=0 bytes=0 invalid=0 cross=0" in log, f"{target} {mode} allocator")
    faults = [line for line in log.splitlines() if line.startswith("RECOVER ")]
    expected = ["RECOVER panic tick=4 file=res://cross.das line=9 unchanged=1",
                "RECOVER reload tick=9 bindings=2 signals=1 unchanged=1"]
    require(faults == (expected if mode == "recovery" else []), f"{target} {mode} fault coverage: {faults}")
    frames = []
    report = []
    for line in log.splitlines():
        if not line.startswith("TICK "):
            continue
        parts = line.split()
        require(len(parts) == 4, f"malformed tick line {line[:40]}")
        _, tick, fingerprint, encoded = parts
        raw = bytes.fromhex(encoded)
        require(int(tick) == len(frames) + 1 and raw and fingerprint == fnv(raw), f"bad tick {line[:40]}")
        frames.append(raw)
        report.append(dict(tick=int(tick), fnv64=fingerprint, sha256=hashlib.sha256(raw).hexdigest()))
    require(len(frames) == TICKS and len(set(frames)) == TICKS, f"{target} {mode} incomplete timeline")
    require(f"FINAL ticks={TICKS} fnv={report[-1]['fnv64']}" in log, "missing final fingerprint")
    (folder / f"{mode}-final.bin").write_bytes(frames[-1])
    (folder / f"{mode}-ticks.json").write_text(strict_json_dumps(report, indent=2), encoding="utf-8")
    print(target, mode, report[-1], flush=True)
    return frames


def benchmark(out_dir: Path, target, exe, size):
    folder = out_dir / target
    data = run(folder / f"bench-{size}.log", exe + [str(size)], folder, timeout=RUN_TIMEOUT)
    require("ALLOC count=0 bytes=0 invalid=0 cross=0" in data, "benchmark allocator")
    chunks = (size + 255) // 256
    total = size * (size - 1) // 2 + size * 3 * 160
    require(f"SUM value={total} dirty={size * 160}" in data, f"incorrect final rows {target} {size}")
    require(f"POOL rows={size} chunks={chunks} single={80*size} batch={80*size} borrows={80*chunks}" in data,
            f"incorrect traversal or borrow count {target} {size}")
    samples = re.findall(rf"^sample {size} pool (single|batch) (\d+) ([0-9.]+)$", data, re.M)
    order = [(mode, str(i)) for i in range(9) for mode in
             (("batch", "single") if i % 2 == 0 else ("single", "batch"))]
    require([(mode, i) for mode, i, _ in samples] == order, "wrong sample sequence")
    summary = re.search(rf"^E02 {size} pool single_us=([0-9.]+) batch_us=([0-9.]+) rounds=160$", data, re.M)
    require(summary, f"missing timing {target} {size}")
    medians = {}
    for name, value in zip(("single", "batch"), summary.groups(), strict=True):
        values = [float(t) for mode, _, t in samples if mode == name]
        summary_val = float(value)
        require(
            all(math.isfinite(v) for v in values)
            and math.isfinite(summary_val)
            and min(values) > 0
            and abs(statistics.median(values) - summary_val) < 0.0006,
            "incorrect median",
        )
        medians[name] = summary_val
    print(target, size, medians, flush=True)
    return medians


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    LOCK["add_dependency_args"](parser)
    parser.add_argument("--allow-custom-archives", action="store_true",
                        help="Allow locally rebuilt daScript archives when SHA-256 differs from M0 locked hashes")
    parser.add_argument("--output", type=Path, default=OUT)
    args = parser.parse_args(argv)
    das = args.dascript_dir.resolve()
    das_cache = args.das_cache.resolve()
    try:
        out_dir = validate_output_dir(args.output, [ROOT, das])
    except ValueError as exc:
        parser.error(str(exc))
    LOCK["check_dascript"](das)
    archive_src = resolve_archive_dir(das_cache, "wasm")
    LOCK["check_archives"](archive_src, "wasm", allow_custom=args.allow_custom_archives)
    if args.preflight_only:
        print(f"PASS preflight wasm daScript={das} archives={archive_src}", flush=True)
        return
    out_dir.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(out_dir) or not out_dir.is_dir():
        parser.error(f"--output must be a real directory: {out_dir}")
    os.environ.update(TEMP=str(out_dir), TMP=str(out_dir), TMPDIR=str(out_dir), PYTHONDONTWRITEBYTECODE="1")
    os.environ.setdefault("BINARYEN_CORES", "4")
    versions = {}
    for tool in ("em++", "node", "python", "cmake", "ninja"):
        tool_path = shutil.which(tool)
        require(tool_path is not None, f"missing required tool on PATH: {tool}")
        versions[tool] = run(out_dir / f"{tool}.log", [tool_path, "--version"], timeout=VERSION_TIMEOUT).splitlines()[0]
    require(run(out_dir / "revision.log", ["git", "rev-parse", "HEAD"], das, timeout=GIT_TIMEOUT).strip() == LOCK["REV"] and
            not run(out_dir / "status.log", ["git", "status", "--porcelain"], das, timeout=GIT_TIMEOUT).strip(),
            "expected clean pinned daScript checkout")
    run(out_dir / "docs.log", [sys.executable, "-B", "scripts/check_docs.py"], timeout=RUN_TIMEOUT)
    wasm_exe, wasm_hashes = build(out_dir, "wasm", das=das, cache_root=das_cache,
                                  allow_custom=args.allow_custom_archives)
    binaries = {"wasm": wasm_exe}
    reference = None
    for target, exe in binaries.items():
        for mode in ("baseline", "recovery"):
            actual = replay(out_dir, target, exe, mode)
            if reference is None:
                reference = actual
            for tick, (a, b) in enumerate(zip(reference, actual, strict=True), 1):
                if a != b:
                    offset = next((i for i, pair in enumerate(zip(a, b)) if pair[0] != pair[1]), min(len(a), len(b)))
                    raise RuntimeError(f"{target} {mode} divergent tick {tick}, byte {offset}")
    timings = {target: {n: benchmark(out_dir, target, exe, n) for n in SCALES} for target, exe in binaries.items()}
    report = dict(versions=versions, revision=LOCK["REV"], archives={"wasm": wasm_hashes},
                  ticks=TICKS, final_fnv64=fnv(reference[-1]),
                  final_sha256=hashlib.sha256(reference[-1]).hexdigest(),
                  trace_sha256=hashlib.sha256(b"".join(reference)).hexdigest(), median_us=timings)
    (out_dir / "summary.json").write_text(strict_json_dumps(report, indent=2), encoding="utf-8")
    print("FUZZ-04 PASS", report, flush=True)


if __name__ == "__main__":
    main()
