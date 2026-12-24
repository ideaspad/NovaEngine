"""COST-01..03. Measure actual frozen joined shells using separate Chrome profiles."""
import sys

sys.dont_write_bytecode = True

import os

os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import argparse
import gzip
import hashlib
import json
import math
from pathlib import Path
import stat
import statistics
import subprocess
import time

REPO_ROOT = Path(__file__).resolve().parents[2]
WORK = Path("C:/AA/.temp/NovaEngine/M0-WEBGL-COMBINED")
DEFAULT_OUTPUT = WORK / "cost"
DEFAULT_JOINED = WORK / "joined"
MATRIX = tuple(f"C{script}{ui}" for script in range(5) for ui in range(2))
WASM_BUDGET_BYTES = 1_200_000
COLD_START_LIMIT_MS = 1500
COLD_START_ROUNDS = 20
EMPTY_MIN_DURATION_MS = 30000
RSS_BUDGET_BYTES = 40_000_000
DRAW_COUNTS = (1000, 5000, 20000)
DRAW_SAMPLES_PER_BATCH = 30
DEFAULT_SUBPROCESS_TIMEOUT = 120.0
PROCESS_KILL_TIMEOUT = 15.0
MAX_JSON_BYTES = 64 * 1024 * 1024
NODE = Path(os.environ.get("NOVA_NODE") or "C:/nvm4w/nodejs/node.exe")
CHROME = Path(os.environ.get("NOVA_CHROME") or "C:/Program Files/Google/Chrome/Application/chrome.exe")

_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
_REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))
_HEX_CHARS = frozenset("0123456789abcdef")


def check(ok, reason):
    if not ok:
        raise RuntimeError(reason)


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _is_exact_int(value) -> bool:
    return type(value) is int


def _is_finite_number(value) -> bool:
    return type(value) in (int, float) and math.isfinite(value)


def _is_sha256_hex(value) -> bool:
    return isinstance(value, str) and len(value) == 64 and all(ch in _HEX_CHARS for ch in value)


def _validate_timeout(timeout) -> float:
    if (
        isinstance(timeout, bool)
        or not isinstance(timeout, (int, float))
        or not math.isfinite(timeout)
        or timeout <= 0
    ):
        raise ValueError(f"timeout must be a finite positive number, got {timeout!r}")
    return float(timeout)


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


def _reject_reparse_ancestors(path: Path, label: str) -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if _is_root_path(ancestor):
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"{label} must not be or traverse a symlink or NTFS junction: {ancestor}")


def _default_forbidden_roots() -> list[Path]:
    roots = [REPO_ROOT]
    if REPO_ROOT.parent != REPO_ROOT and (REPO_ROOT.parent / ".git").exists():
        roots.append(REPO_ROOT.parent)
    return roots


def validate_dir_path(raw_path, *, label: str = "path", must_exist: bool = True,
                      forbidden_roots=None) -> Path:
    if not isinstance(raw_path, (str, Path)):
        raise ValueError(f"{label} must be a path string or Path")
    text = os.fspath(raw_path)
    if not isinstance(text, str) or not text or not text.strip():
        raise ValueError(f"{label} must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError(f"{label} contains NUL, control, or surrogate characters")
    if text.replace("/", "\\").startswith("\\\\"):
        raise ValueError(f"{label} must not use a UNC or device path prefix: {raw_path}")
    if len(text) >= 2 and text[1] == ":":
        if not text[0].isascii() or not text[0].isalpha():
            raise ValueError(f"{label} contains invalid drive prefix: {raw_path}")
        if len(text) == 2 or text[2] not in ("\\", "/"):
            raise ValueError(f"{label} must not be a drive-relative path: {raw_path}")
        if ":" in text[2:]:
            raise ValueError(f"{label} contains invalid colon or alternate data stream: {raw_path}")
    elif ":" in text:
        raise ValueError(f"{label} contains invalid colon or alternate data stream: {raw_path}")

    raw = Path(text)
    if raw.drive and not raw.root:
        raise ValueError(f"{label} must not be a drive-relative path: {raw_path}")
    non_drive = raw.parts[1:] if raw.drive else raw.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"{label} contains invalid colon or alternate data stream: {raw_path}")

    if raw.is_absolute():
        cur = Path(raw.anchor)
        walk_parts = raw.parts[1:] if raw.anchor else raw.parts
    elif os.name == "nt" and not raw.drive and raw.root:
        cur = Path(Path.cwd().anchor)
        walk_parts = raw.parts[1:]
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd, label)
        cur = cwd
        walk_parts = raw.parts

    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"{label} must not be or traverse a symlink or NTFS junction: {cur}")
            continue
        cur = cur / part
        if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(cur):
            raise ValueError(f"{label} must not be or traverse a symlink or NTFS junction: {cur}")
        try:
            st_cur = os.lstat(cur)
        except (FileNotFoundError, NotADirectoryError):
            st_cur = None
        if st_cur is not None and not stat.S_ISDIR(st_cur.st_mode):
            raise ValueError(f"{label} path or ancestor exists and is not a directory: {cur}")

    normalized = Path(os.path.abspath(text))
    if os.fspath(normalized).replace("/", "\\").startswith("\\\\"):
        raise ValueError(f"{label} must not normalize to a UNC or device path: {normalized}")
    if _is_root_path(normalized):
        raise ValueError(f"{label} must not be a drive or filesystem root: {normalized}")
    _reject_reparse_ancestors(normalized, label)

    try:
        st = os.lstat(normalized)
    except FileNotFoundError:
        st = None
    if st is None:
        if must_exist:
            raise ValueError(f"{label} directory does not exist: {normalized}")
    elif not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"{label} exists and is not a directory: {normalized}")

    resolved = normalized.resolve(strict=False)
    if os.fspath(resolved).replace("/", "\\").startswith("\\\\"):
        raise ValueError(f"{label} must not resolve to a UNC or device path: {resolved}")
    if _is_root_path(resolved):
        raise ValueError(f"{label} resolves to a drive or filesystem root: {resolved}")

    raw_roots = _default_forbidden_roots() if forbidden_roots is None else list(forbidden_roots)
    expanded_roots = []
    for root in raw_roots:
        r = Path(root)
        expanded_roots.append(r)
        expanded_roots.append(r.resolve(strict=False))
        if r.parent != r and (r.parent / ".git").exists():
            expanded_roots.append(r.parent)
            expanded_roots.append(r.parent.resolve(strict=False))

    for forbidden in expanded_roots:
        for candidate in (normalized, resolved):
            if candidate == forbidden or candidate.is_relative_to(forbidden):
                raise ValueError(f"{label} must be outside {forbidden}: {candidate}")
            if forbidden.is_relative_to(candidate):
                raise ValueError(f"{label} must not be an ancestor of {forbidden}: {candidate}")
    return resolved


def _validate_rel_part(part: str, label: str = "relative path component") -> str:
    if not isinstance(part, str) or not part or part in (".", ".."):
        raise ValueError(f"invalid {label}: {part!r}")
    if any(ch in part for ch in ("/", "\\", ":")) or any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in part):
        raise ValueError(f"unsafe {label}: {part!r}")
    return part


def _safe_join_file(root: Path, *rel_parts: str) -> Path:
    if not rel_parts:
        raise ValueError("missing relative path")
    root_resolved = root.resolve(strict=True)
    cur = root_resolved
    for index, raw_part in enumerate(rel_parts):
        part = _validate_rel_part(raw_part)
        cur = cur / part
        if _is_reparse_point(cur):
            raise ValueError(f"symlink or NTFS junction not allowed: {cur}")
        is_last = index == len(rel_parts) - 1
        try:
            st = os.lstat(cur)
        except OSError as exc:
            raise ValueError(f"missing required path: {cur}") from exc
        if is_last:
            if not stat.S_ISREG(st.st_mode):
                raise ValueError(f"expected regular file: {cur}")
        else:
            if not stat.S_ISDIR(st.st_mode):
                raise ValueError(f"expected directory: {cur}")
    resolved = cur.resolve(strict=True)
    if not resolved.is_relative_to(root_resolved) or resolved == root_resolved:
        raise ValueError(f"path escaped root {root_resolved}: {resolved}")
    return resolved


def _safe_read_bytes(root: Path, *rel_parts: str, max_bytes: int | None = None) -> bytes:
    target = _safe_join_file(root, *rel_parts)
    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    fd = os.open(target, flags)
    try:
        st = os.fstat(fd)
        if not stat.S_ISREG(st.st_mode):
            raise ValueError(f"expected regular file: {target}")
        if max_bytes is not None and st.st_size > max_bytes:
            raise ValueError(f"file exceeds size limit ({max_bytes} bytes): {target}")
        with os.fdopen(fd, "rb") as handle:
            fd = -1
            data = handle.read() if max_bytes is None else handle.read(max_bytes + 1)
    finally:
        if fd >= 0:
            os.close(fd)
    if max_bytes is not None and len(data) > max_bytes:
        raise ValueError(f"file exceeds size limit ({max_bytes} bytes): {target}")
    return data


def _reject_duplicate_json_keys(pairs):
    result = {}
    for key, value in pairs:
        if not isinstance(key, str) or "\x00" in key:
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
        try:
            text = data.decode("utf-8", errors="strict")
        except UnicodeDecodeError as exc:
            raise ValueError("invalid UTF-8 in JSON") from exc
    elif isinstance(raw, str):
        if raw.startswith("\ufeff"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if "\x00" in raw:
            raise ValueError("NUL byte is not allowed in JSON")
        text = raw
    else:
        raise TypeError("JSON input must be str or bytes")
    try:
        return json.loads(
            text,
            object_pairs_hook=_reject_duplicate_json_keys,
            parse_constant=_reject_json_constant,
            parse_float=_strict_json_float,
        )
    except RecursionError as exc:
        raise ValueError("JSON nesting depth exceeded") from exc


def strict_json_dumps(obj, *, indent: int = 2) -> str:
    return json.dumps(obj, indent=indent, ensure_ascii=False, allow_nan=False)


def _safe_read_json(root: Path, *rel_parts: str):
    return strict_json_loads(_safe_read_bytes(root, *rel_parts, max_bytes=MAX_JSON_BYTES))


def write_json(path: Path, value) -> None:
    target = Path(path)
    parent = target.parent
    _reject_reparse_ancestors(Path(os.path.abspath(os.fspath(parent))), "output directory")
    if _is_reparse_point(target):
        raise ValueError(f"output file must not be a symlink or NTFS junction: {target}")
    try:
        st_target = os.lstat(target)
    except FileNotFoundError:
        st_target = None
    if st_target is not None and not stat.S_ISREG(st_target.st_mode):
        raise ValueError(f"output path exists and is not a regular file: {target}")
    payload = (strict_json_dumps(value, indent=2) + "\n").encode("utf-8")
    flags = os.O_WRONLY | os.O_CREAT | os.O_TRUNC | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    fd = os.open(target, flags, 0o644)
    try:
        view = memoryview(payload)
        written = 0
        while written < len(view):
            written += os.write(fd, view[written:])
    finally:
        os.close(fd)


def _decompress_brotli(packed: bytes, name: str) -> bytes:
    import brotli

    try:
        return brotli.decompress(packed)
    except brotli.error as exc:
        raise ValueError("broken compression " + name) from exc


def _hashes(folder: Path) -> dict[str, str]:
    root = folder.resolve(strict=True)
    result = {}
    for dirpath, dirnames, filenames in os.walk(root, followlinks=False):
        dirnames.sort()
        filenames.sort()
        base = Path(dirpath)
        for dirname in dirnames:
            sub = base / dirname
            if _is_reparse_point(sub):
                raise ValueError(f"symlink or NTFS junction not allowed in shell tree: {sub}")
        for filename in filenames:
            item = base / filename
            if _is_reparse_point(item):
                raise ValueError(f"symlink or NTFS junction not allowed in shell tree: {item}")
            st = os.lstat(item)
            if not stat.S_ISREG(st.st_mode):
                raise ValueError(f"unexpected non-regular entry in shell tree: {item}")
            rel = item.relative_to(root).as_posix()
            result[rel] = sha(item.read_bytes())
    return result


def sealed(folder: Path) -> dict:
    joined_dir = validate_dir_path(folder, label="--joined", must_exist=True)
    manifest = _safe_read_json(joined_dir, "seal.json")
    check(isinstance(manifest, dict), "seal.json must be an object")
    files = manifest.get("files")
    check(isinstance(files, dict) and all(isinstance(k, str) and _is_sha256_hex(v) for k, v in files.items()),
          "invalid seal.json files table")
    check(manifest.get("programs") == ["A"], "initial programs changed")
    shell_dir = joined_dir / "shell"
    check(not _is_reparse_point(shell_dir) and shell_dir.is_dir(), "missing sealed shell directory")
    check(_hashes(shell_dir) == files, "frozen bytes changed")
    return manifest


def _sample_process_tree_rss(pid: int) -> dict | None:
    try:
        import psutil
    except ImportError as exc:
        raise RuntimeError("psutil is required for live Chrome RSS process-tree sampling") from exc
    try:
        root = psutil.Process(pid)
        tree = [root, *root.children(recursive=True)]
        rss = [p.memory_info().rss for p in tree]
        return dict(epoch=time.time_ns() // 1_000_000, rss=sum(rss), processes=len(tree))
    except (psutil.Error, ValueError):
        return None


def browser(directory: Path, site: Path, plan: dict, *, timeout: float = DEFAULT_SUBPROCESS_TIMEOUT,
            node: Path | None = None, chrome: Path | None = None) -> dict:
    timeout_sec = _validate_timeout(timeout)
    out_dir = validate_dir_path(directory, label="session directory", must_exist=False)
    site_dir = validate_dir_path(site, label="site directory", must_exist=True)
    node_bin = Path(node) if node is not None else NODE
    chrome_bin = Path(chrome) if chrome is not None else CHROME
    check(node_bin.is_file(), f"missing Node executable: {node_bin}")
    check(chrome_bin.is_file(), f"missing Chrome executable: {chrome_bin}")
    driver_script = _safe_join_file(site_dir, "chrome.cjs")

    out_dir.mkdir(parents=True, exist_ok=False)
    write_json(out_dir / "plan.json", plan)
    command = [str(node_bin), str(driver_script), str(chrome_bin), str(site_dir)]
    env = os.environ.copy()
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    start = time.monotonic()
    deadline = start + timeout_sec
    samples = []
    log_path = out_dir / "driver.log"
    with log_path.open("wb") as log:
        proc = subprocess.Popen(
            command,
            cwd=out_dir,
            stdout=log,
            stderr=subprocess.STDOUT,
            shell=False,
            env=env,
        )
        try:
            if plan.get("empty") or plan.get("steps"):
                pid_file = out_dir / "pid.txt"
                while proc.poll() is None:
                    if time.monotonic() > deadline:
                        raise TimeoutError(f"browser session exceeded timeout ({timeout_sec}s): {out_dir.name}")
                    if pid_file.exists() and not _is_reparse_point(pid_file) and pid_file.stat().st_size:
                        try:
                            pid_val = int(pid_file.read_text(encoding="utf-8").strip())
                        except ValueError:
                            pid_val = None
                        if pid_val is not None and pid_val > 0:
                            sample = _sample_process_tree_rss(pid_val)
                            if sample is not None:
                                samples.append(sample)
                    time.sleep(0.05)
                write_json(out_dir / "rss.json", samples)
            remaining = deadline - time.monotonic()
            if remaining <= 0 and proc.poll() is None:
                raise TimeoutError(f"browser session exceeded timeout ({timeout_sec}s): {out_dir.name}")
            rc = proc.wait(timeout=max(0.001, remaining))
        finally:
            if proc.poll() is None:
                proc.kill()
                try:
                    proc.wait(timeout=PROCESS_KILL_TIMEOUT)
                except subprocess.TimeoutExpired:
                    pass
    raw = _safe_read_json(out_dir, "raw.json")
    check(isinstance(raw, dict), f"invalid raw.json in {out_dir}")
    console_tail = raw.get("console", [])
    if isinstance(console_tail, list):
        console_tail = console_tail[-3:]
    check(rc == 0 and raw.get("failure") in (None, False, ""), (out_dir, raw.get("failure"), console_tail))
    data = raw.get("result")
    check(isinstance(data, dict), f"missing result in {out_dir}")
    check(_is_exact_int(data.get("leaks")) and data["leaks"] == 0, out_dir)
    check(isinstance(data.get("errors"), list) and len(data["errors"]) == 0, out_dir)
    check(_is_exact_int(data.get("instances")) and data["instances"] == 1, out_dir)
    print(out_dir.name, plan["key"], round(time.monotonic() - start, 2), raw.get("processToFeedbackMs"), flush=True)
    return raw


def packages(folder, seal):
    joined_dir = validate_dir_path(folder, label="joined", must_exist=True)
    check(isinstance(seal, dict) and isinstance(seal.get("files"), dict), "invalid seal manifest")
    sizes = _safe_read_json(joined_dir, "sizes.json")
    check(isinstance(sizes, dict), "sizes.json must be an object")
    check(set(sizes) == set(seal["files"]) - {"chrome.cjs"}, "incomplete or extra cost input")
    for name, row in sizes.items():
        _validate_rel_part(name, "package filename")
        check(isinstance(row, dict), f"invalid size row {name}")
        check(_is_exact_int(row.get("raw")) and row["raw"] >= 0, f"invalid raw size {name}")
        check(_is_exact_int(row.get("br")) and row["br"] > 0, f"invalid brotli size {name}")
        check(_is_exact_int(row.get("gzip")) and row["gzip"] > 0, f"invalid gzip size {name}")
        data = _safe_read_bytes(joined_dir, "shell", name)
        check(_is_sha256_hex(row.get("sha256")) and seal["files"][name] == sha(data) == row["sha256"]
              and row["raw"] == len(data), name)
        for ext, suffix, unpack in (
            ("br", ".br", lambda b, n=name: _decompress_brotli(b, n)),
            ("gzip", ".gz", gzip.decompress),
        ):
            packed = _safe_read_bytes(joined_dir, "compressed", name + suffix)
            check(row[ext] == len(packed) and unpack(packed) == data, "broken compression " + name)
    check({k for k in sizes if k.endswith(".wasm")} == {k + ".wasm" for k in MATRIX}, "unattributed wasm")
    table = {}
    for k in MATRIX:
        files = [k + ".wasm", k + ".js", "index.html", "host_bridge.js", "play.js", "lock.json", "A.json"]
        if k[1] == "1":
            files.append("A.das")
        if k[1] in "34":
            files.append("A.nvprog")
        raw_obj = _safe_read_json(joined_dir, k, "raw.json")
        check(isinstance(raw_obj, dict), f"invalid raw.json for {k}")
        requests = raw_obj.get("initialRequests")
        check(isinstance(requests, list) and all(isinstance(r, str) for r in requests), (k, requests))
        check(len(files) == len(set(files)) and sorted(files) == sorted(requests), (k, requests))
        wasm = sizes[files[0]]["br"]
        table[k] = dict(
            files=files,
            wasm=wasm,
            glue=sizes[files[1]]["br"],
            initial=sum(sizes[f]["br"] for f in files),
            wasmDifference=wasm - WASM_BUDGET_BYTES,
            withinReference=wasm <= WASM_BUDGET_BYTES,
        )
    for k, t in table.items():
        # Matched-pair deltas. Compression and elimination are not additive.
        t["vsCore"] = t["wasm"] - table["C00"]["wasm"]
        if k.endswith("1"):
            t["uiDelta"] = t["wasm"] - table[k[:2] + "0"]["wasm"]
        t["scriptDelta"] = t["wasm"] - table["C0" + k[-1]]["wasm"]
    return dict(table=table, perFile=sizes)


def stats(values):
    if not isinstance(values, list) or not values:
        raise ValueError("stats requires a non-empty list of non-negative finite numbers")
    for v in values:
        if not _is_finite_number(v) or v < 0:
            raise ValueError(f"invalid metric value in stats: {v!r}")
    ordered = sorted(values)
    return {
        "n": len(ordered),
        "min": ordered[0],
        "median": statistics.median(ordered),
        "p95": ordered[math.ceil(0.95 * len(ordered)) - 1],
        "max": ordered[-1],
    }


def resident(directory, data, raw):
    dir_path = validate_dir_path(directory, label="empty directory", must_exist=True)
    if not isinstance(data, dict) or not isinstance(raw, dict):
        raise ValueError("resident requires dict data and raw inputs")
    pre_epoch = raw.get("preEngineEpoch")
    origin = data.get("origin")
    memory = data.get("memory")
    if not _is_finite_number(pre_epoch) or pre_epoch < 0:
        raise ValueError(f"invalid preEngineEpoch: {pre_epoch!r}")
    if not _is_finite_number(origin) or origin < 0:
        raise ValueError(f"invalid origin: {origin!r}")
    if not isinstance(memory, list) or not memory:
        raise ValueError("invalid memory samples")
    for sample in memory:
        if not isinstance(sample, dict) or not _is_finite_number(sample.get("ms")) or sample["ms"] < 0:
            raise ValueError(f"invalid memory sample timing: {sample!r}")

    series = _safe_read_json(dir_path, "rss.json")
    if not isinstance(series, list):
        raise ValueError("rss.json must be a list")
    for point in series:
        if not isinstance(point, dict):
            raise ValueError("rss.json entry must be an object")
        epoch = point.get("epoch")
        rss = point.get("rss")
        if not _is_finite_number(epoch) or epoch < 0:
            raise ValueError(f"invalid rss epoch: {epoch!r}")
        if not _is_finite_number(rss) or rss < 0:
            raise ValueError(f"invalid rss bytes: {rss!r}")

    baseline = [p for p in series if pre_epoch <= p["epoch"] < pre_epoch + 300]
    start = origin + memory[0]["ms"]
    end = origin + memory[-1]["ms"]
    if end < start:
        raise ValueError("idle window end precedes start")
    idle = [p for p in series if start <= p["epoch"] <= end]
    if not baseline or not idle:
        return {"status": "Unavailable"}
    base = baseline[-1]["rss"]
    peak = max(p["rss"] for p in idle)
    intervals = [b["epoch"] - a["epoch"] for a, b in zip(idle, idle[1:])]
    if any(dt < 0 for dt in intervals):
        raise ValueError("non-monotonic rss timestamps in idle window")
    return dict(
        status="Chrome process tree RSS, shared pages may repeat",
        baseline=base,
        maxBytes=peak,
        delta=peak - base,
        samples=len(idle),
        difference=peak - base - RSS_BUDGET_BYTES,
        intervalsMs=stats(intervals) if len(idle) > 1 else None,
    )


def _require_non_overlapping(out_dir: Path, joined_dir: Path) -> None:
    if (
        out_dir == joined_dir
        or out_dir.is_relative_to(joined_dir)
        or joined_dir.is_relative_to(out_dir)
    ):
        raise ValueError(f"--output ({out_dir}) and --joined ({joined_dir}) must not overlap")


def measure(out, joined, *, timeout: float = DEFAULT_SUBPROCESS_TIMEOUT,
            browser_fn=None, sealed_fn=None):
    timeout_sec = _validate_timeout(timeout)
    out_dir = validate_dir_path(out, label="--output", must_exist=True)
    joined_dir = validate_dir_path(joined, label="--joined", must_exist=True)
    _require_non_overlapping(out_dir, joined_dir)

    seal_checker = sealed if sealed_fn is None else sealed_fn
    run_browser = (lambda d, s, p: browser(d, s, p, timeout=timeout_sec)) if browser_fn is None else browser_fn

    seal = seal_checker(joined_dir)
    site = joined_dir / "shell"
    package = packages(joined_dir, seal)
    write_json(out_dir / "packages.json", package)
    seal_bytes = _safe_read_bytes(joined_dir, "seal.json", max_bytes=MAX_JSON_BYTES)
    summary = {"seal": sha(seal_bytes), "physicalWechat": "unverified", "variants": {}}
    failures = []
    for key in ("C11", "C41"):
        record = summary["variants"][key] = {"rounds": []}
        for trial in range(1, COLD_START_ROUNDS + 1):
            name = f"{key}-cold-{trial:02d}"
            try:
                raw = run_browser(out_dir / name, site, dict(key=key))
                ms = raw.get("processToFeedbackMs")
                nav = raw.get("result", {}).get("timing", {}).get("visible")
                check(_is_finite_number(ms) and ms > 0, f"invalid processToFeedbackMs {ms!r}")
                check(_is_finite_number(nav) and nav > 0, f"invalid navigation timing {nav!r}")
                record["rounds"].append(dict(
                    name=name,
                    ms=ms,
                    difference=ms - COLD_START_LIMIT_MS,
                    withinReference=ms < COLD_START_LIMIT_MS,
                    navigation=nav,
                ))
            except Exception as exc:
                record["rounds"].append(dict(name=name, error=str(exc), withinReference=False))
                failures.append(name)
            write_json(out_dir / "summary.json", summary)
        success = [row for row in record["rounds"] if "ms" in row]
        record["cold"] = {
            "n": COLD_START_ROUNDS,
            "completed": len(success),
            "under1500": sum(1 for row in success if row["withinReference"]),
        }
        if success:
            record["cold"]["process"] = stats([row["ms"] for row in success])
            record["cold"]["navigation"] = stats([row["navigation"] for row in success])
        empty = out_dir / (key + "-empty")
        raw = run_browser(empty, site, dict(key=key, empty=True))
        data = raw["result"]
        empty_ms = data.get("emptyMs")
        memory = data.get("memory")
        check(_is_finite_number(empty_ms) and empty_ms >= EMPTY_MIN_DURATION_MS
              and isinstance(memory, list) and len(memory) > 2, "short empty trace")
        record["idle"] = dict(
            duration=empty_ms,
            samples=len(memory),
            rss=resident(empty, data, raw),
            js=stats([m["jsUsed"] for m in memory]),
            wasm=stats([m["wasm"] for m in memory]),
        )
        raw = run_browser(out_dir / (key + "-draw"), site, dict(key=key, draw=True))
        draws = raw["result"].get("draws")
        check(
            isinstance(draws, list)
            and all(isinstance(d, dict) and _is_exact_int(d.get("count")) for d in draws)
            and [d["count"] for d in draws] == list(DRAW_COUNTS),
            "load gap",
        )
        record["draw"] = {}
        for batch in draws:
            batch_samples = batch.get("samples")
            check(isinstance(batch_samples, list), "invalid draw samples")
            check(all(isinstance(s, dict) and type(s.get("warmup")) is bool for s in batch_samples),
                  "invalid draw warmup flag")
            samples = [s for s in batch_samples if not s["warmup"]]
            check(len(samples) == DRAW_SAMPLES_PER_BATCH, "short load trace")
            record["draw"][batch["count"]] = {
                metric: stats([s[metric] for s in samples]) for metric in ("cpu", "sync")
            }
        write_json(out_dir / "summary.json", summary)
    check(seal_checker(joined_dir) == seal, "seal drift")
    check(not failures, failures)
    return summary


def options(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT,
                        help="Fresh out-of-repo output directory")
    parser.add_argument("--joined", type=Path, default=DEFAULT_JOINED,
                        help="Sealed read-only joined input directory")
    parser.add_argument("--timeout", type=float, default=DEFAULT_SUBPROCESS_TIMEOUT,
                        help="Per-browser-session timeout in seconds (must be finite and > 0)")
    args = parser.parse_args(argv)
    try:
        args.timeout = _validate_timeout(args.timeout)
        args.joined = validate_dir_path(args.joined, label="--joined", must_exist=True)
        args.output = validate_dir_path(args.output, label="--output", must_exist=False)
        _require_non_overlapping(args.output, args.joined)
        if args.output.exists() and any(args.output.iterdir()):
            raise ValueError(f"Use a fresh empty output directory: {args.output}")
        args.output.mkdir(parents=True, exist_ok=True)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
    return args


def main(argv=None) -> int:
    args = options(argv)
    try:
        measure(args.output, args.joined, timeout=args.timeout)
    except (OSError, KeyError, TypeError, ValueError, RuntimeError, TimeoutError, ImportError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
