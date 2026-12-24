"""Shared TEST-001-00 input and oracle. No compiler or SDK needed to read a run."""
import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import hashlib
import json
import math
from pathlib import Path
import re
import stat

MAX_JSON_BYTES = 1024 * 1024
MAX_JSON_DEPTH = 64
MAX_DIGEST_BYTES = 256 * 1024 * 1024
_HASH_CHUNK_BYTES = 65536
_SHA256_RE = re.compile(r"[0-9a-f]{64}")
_COMMIT_RE = re.compile(r"[0-9a-f]{40}")
_RUN_NAME_RE = re.compile(r"[a-z_]{1,32}")
_EXPECTED_DEPENDENCIES = frozenset(("daScript", "RmlUi"))
_EXPECTED_EXPORTS = ["nova_reset", "nova_step", "nova_read"]
_COMPARE_MANIFEST_KEYS = ("schema", "test", "host", "python", "tools", "sources", "exports")
_COMPARE_ARTIFACTS = (
    "cases.json",
    "native/nova_m0.dll",
    "native/results.json",
    "wasm/nova_m0.wasm",
    "wasm/nova_m0.wasm.br",
    "wasm/results.json",
)
_REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))
_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)


def _is_exact_int(value) -> bool:
    return type(value) is int


def _validate_path_string(raw, *, label: str = "path") -> Path:
    if not isinstance(raw, (str, Path)):
        raise ValueError(f"{label} must be a path string or Path")
    text = os.fspath(raw)
    if not isinstance(text, str) or not text or not text.strip():
        raise ValueError(f"{label} must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError(f"{label} contains NUL, control, or surrogate characters")
    if text.startswith(("\\\\", "//", "\\/", "/\\")):
        raise ValueError(f"{label} must not use UNC or device path prefix: {raw}")
    raw_path = Path(text)
    if raw_path.drive and not raw_path.root:
        raise ValueError(f"{label} must not be a drive-relative path: {raw}")
    non_drive = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"{label} contains invalid colon or alternate data stream: {raw}")
    return raw_path


def _is_root_path(path: Path) -> bool:
    return (
        path == path.parent
        or not path.name
        or (bool(path.anchor) and path == Path(path.anchor))
        or len(path.parts) <= 1
    )


def _is_macos_system_link(path: Path) -> bool:
    return sys.platform == "darwin" and str(path) in ("/var", "/tmp", "/etc")


def _is_relative_to_path(child: Path, parent: Path) -> bool:
    c = Path(os.path.normcase(os.path.abspath(os.fspath(child))))
    p = Path(os.path.normcase(os.path.abspath(os.fspath(parent))))
    return c.is_relative_to(p)


def is_reparse_point(path: Path) -> bool:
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


def reject_reparse_ancestors(path: Path, *, label: str = "path") -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if _is_root_path(ancestor):
            break
        if _is_macos_system_link(ancestor):
            continue
        if is_reparse_point(ancestor):
            raise ValueError(f"{label} must not be or traverse a symlink or NTFS junction: {ancestor}")


def _walk_lexical_no_reparse(raw_path: Path, *, label: str, require_dirs: bool = False) -> Path:
    if raw_path.is_absolute():
        cur = Path(raw_path.anchor)
        walk_parts = raw_path.parts[1:] if raw_path.anchor else raw_path.parts
    elif os.name == "nt" and not raw_path.drive and raw_path.root:
        cur = Path(Path.cwd().anchor)
        walk_parts = raw_path.parts[1:]
    else:
        cwd = Path.cwd()
        reject_reparse_ancestors(cwd, label=label)
        cur = cwd
        walk_parts = raw_path.parts

    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and not _is_macos_system_link(cur) and is_reparse_point(cur):
                raise ValueError(f"{label} must not be or traverse a symlink or NTFS junction: {cur}")
            continue
        cur = cur / part
        if _is_macos_system_link(cur):
            continue
        if is_reparse_point(cur):
            raise ValueError(f"{label} must not be or traverse a symlink or NTFS junction: {cur}")
        if require_dirs:
            try:
                st_cur = os.lstat(cur)
            except (FileNotFoundError, NotADirectoryError):
                st_cur = None
            if st_cur is not None and not stat.S_ISDIR(st_cur.st_mode):
                raise ValueError(f"{label} path or ancestor exists and is not a directory: {cur}")

    normalized = Path(os.path.abspath(os.fspath(raw_path)))
    reject_reparse_ancestors(normalized, label=label)
    return normalized


def validate_existing_dir(raw_dir, *, label: str = "directory") -> Path:
    raw_path = _validate_path_string(raw_dir, label=label)
    normalized = _walk_lexical_no_reparse(raw_path, label=label, require_dirs=True)
    if _is_root_path(normalized):
        raise ValueError(f"{label} must not be a drive or filesystem root: {normalized}")
    try:
        st = os.lstat(normalized)
    except OSError as exc:
        raise ValueError(f"{label} does not exist or is unreadable: {normalized}") from exc
    if not stat.S_ISDIR(st.st_mode) or is_reparse_point(normalized):
        raise ValueError(f"{label} must be a real directory: {normalized}")
    resolved = normalized.resolve(strict=True)
    if _is_root_path(resolved) or is_reparse_point(resolved):
        raise ValueError(f"{label} resolves to an unsafe path: {resolved}")
    return resolved


def validate_contained_path(base_dir, rel_path, *, label: str = "path") -> Path:
    base = validate_existing_dir(base_dir, label=f"{label} base")
    if not isinstance(rel_path, (str, Path)):
        raise ValueError(f"{label} must be a relative path string or Path")
    rel_text = os.fspath(rel_path)
    if not isinstance(rel_text, str) or not rel_text or not rel_text.strip():
        raise ValueError(f"{label} must be a non-empty relative path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in rel_text):
        raise ValueError(f"{label} contains NUL, control, or surrogate characters")
    if ":" in rel_text or rel_text.startswith(("/", "\\")):
        raise ValueError(f"{label} must be a safe relative path: {rel_path}")
    rel = Path(rel_text)
    if rel.is_absolute() or rel.drive or rel.root:
        raise ValueError(f"{label} must be relative: {rel_path}")
    parts = [part for part in rel.parts if part not in ("", ".")]
    if not parts or any(part == ".." for part in parts):
        raise ValueError(f"{label} must not escape base directory: {rel_path}")

    cur = base
    for part in parts:
        cur = cur / part
        if is_reparse_point(cur):
            raise ValueError(f"{label} must not be or traverse a symlink or NTFS junction: {cur}")
    if not _is_relative_to_path(cur, base):
        raise ValueError(f"{label} escapes base directory: {cur}")
    resolved = cur.resolve(strict=False)
    if not _is_relative_to_path(resolved, base):
        raise ValueError(f"{label} resolves outside base directory: {resolved}")
    return cur


def _expand_forbidden_roots(forbidden_roots) -> list[Path]:
    roots: list[Path] = []
    for root in forbidden_roots:
        r = Path(root)
        roots.append(r)
        roots.append(r.resolve(strict=False))
        cur = r
        while cur.parent != cur:
            parent = cur.parent
            if (parent / ".git").exists():
                roots.append(parent)
                roots.append(parent.resolve(strict=False))
            cur = parent
    return roots


def validate_output_dir(raw_output, forbidden_roots, *, label: str = "--output") -> Path:
    raw_path = _validate_path_string(raw_output, label=label)
    normalized = _walk_lexical_no_reparse(raw_path, label=label, require_dirs=True)
    if _is_root_path(normalized):
        raise ValueError(f"{label} must not be a drive or filesystem root: {normalized}")
    try:
        st = os.lstat(normalized)
    except (FileNotFoundError, NotADirectoryError):
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"{label} exists and is not a directory: {normalized}")

    resolved = normalized.resolve(strict=False)
    if _is_root_path(resolved):
        raise ValueError(f"{label} resolves to a drive or filesystem root: {resolved}")
    reject_reparse_ancestors(resolved, label=label)

    roots = _expand_forbidden_roots(forbidden_roots)
    for forbidden in roots:
        for candidate in (normalized, resolved):
            if _is_relative_to_path(candidate, forbidden):
                raise ValueError(f"{label} must be outside {forbidden}: {candidate}")
            if _is_relative_to_path(forbidden, candidate):
                raise ValueError(f"{label} must not be an ancestor of {forbidden}: {candidate}")
    return resolved


def _reject_duplicate_json_keys(pairs):
    result = {}
    for key, value in pairs:
        if not isinstance(key, str) or "\x00" in key:
            raise ValueError("invalid JSON key")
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


def _check_json_depth(text: str, max_depth: int = MAX_JSON_DEPTH) -> None:
    depth = 0
    in_string = False
    escaped = False
    for ch in text:
        if in_string:
            if escaped:
                escaped = False
            elif ch == "\\":
                escaped = True
            elif ch == '"':
                in_string = False
            continue
        if ch == '"':
            in_string = True
        elif ch in "[{":
            depth += 1
            if depth > max_depth:
                raise ValueError(f"JSON nesting depth exceeded ({max_depth})")
        elif ch in "]}":
            depth = max(0, depth - 1)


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
    _check_json_depth(text)
    try:
        return json.loads(
            text,
            object_pairs_hook=_reject_duplicate_json_keys,
            parse_constant=_reject_json_constant,
            parse_float=_strict_json_float,
        )
    except RecursionError as exc:
        raise ValueError("JSON nesting depth exceeded") from exc


def strict_json_dumps(data, *, indent=2, sort_keys: bool = True) -> str:
    return json.dumps(data, indent=indent, ensure_ascii=False, allow_nan=False, sort_keys=sort_keys)


def _open_regular_file_fd(path, *, label: str) -> tuple[int, Path]:
    raw_path = _validate_path_string(path, label=label)
    normalized = _walk_lexical_no_reparse(raw_path, label=label, require_dirs=False)
    try:
        st = os.lstat(normalized)
    except OSError as exc:
        raise ValueError(f"{label} does not exist or is unreadable: {normalized}") from exc
    if not stat.S_ISREG(st.st_mode) or is_reparse_point(normalized):
        raise ValueError(f"{label} must be a regular file: {normalized}")
    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    try:
        fd = os.open(normalized, flags)
    except OSError as exc:
        raise ValueError(f"{label} could not be opened safely: {normalized}") from exc
    try:
        fst = os.fstat(fd)
        if not stat.S_ISREG(fst.st_mode):
            raise ValueError(f"{label} is not a regular file: {normalized}")
    except Exception:
        os.close(fd)
        raise
    return fd, normalized


def digest(path) -> str:
    fd, normalized = _open_regular_file_fd(path, label="digest target")
    hasher = hashlib.sha256()
    total = 0
    try:
        while True:
            chunk = os.read(fd, _HASH_CHUNK_BYTES)
            if not chunk:
                break
            total += len(chunk)
            if total > MAX_DIGEST_BYTES:
                raise ValueError(f"oversized artifact file: {normalized.name}")
            hasher.update(chunk)
    finally:
        os.close(fd)
    return hasher.hexdigest()


def read(path):
    fd, normalized = _open_regular_file_fd(path, label="baseline file")
    chunks = []
    total = 0
    try:
        fst = os.fstat(fd)
        if fst.st_size > MAX_JSON_BYTES:
            raise ValueError(f"oversized baseline file: {normalized.name}")
        while True:
            chunk = os.read(fd, min(_HASH_CHUNK_BYTES, MAX_JSON_BYTES + 1 - total))
            if not chunk:
                break
            total += len(chunk)
            if total > MAX_JSON_BYTES:
                raise ValueError(f"oversized baseline file: {normalized.name}")
            chunks.append(chunk)
    finally:
        os.close(fd)
    return strict_json_loads(b"".join(chunks))


def validate_lock(lock) -> None:
    if not isinstance(lock, dict):
        raise ValueError("unsupported baseline")
    if not _is_exact_int(lock.get("schema")) or lock["schema"] != 1:
        raise ValueError("unsupported baseline")
    if not _is_exact_int(lock.get("hz")) or lock["hz"] != 60:
        raise ValueError("unsupported baseline")
    brotli = lock.get("brotli")
    if (
        not isinstance(brotli, dict)
        or set(brotli) != {"quality", "lgwin"}
        or not _is_exact_int(brotli["quality"])
        or not _is_exact_int(brotli["lgwin"])
        or brotli["quality"] != 11
        or brotli["lgwin"] != 22
    ):
        raise ValueError("incompatible compression parameters")
    deps = lock.get("dependencies")
    if not isinstance(deps, dict) or set(deps) != _EXPECTED_DEPENDENCIES:
        raise ValueError("incomplete dependency lock")
    for name in sorted(deps):
        dep = deps[name]
        if not isinstance(dep, dict):
            raise ValueError(f"{name}: invalid dependency lock entry")
        commit = dep.get("commit")
        patches = dep.get("patches")
        if (
            not isinstance(commit, str)
            or not _COMMIT_RE.fullmatch(commit)
            or not isinstance(patches, list)
            or patches != []
        ):
            raise ValueError(f"{name}: expected an unpatched commit")
    exports = lock.get("exports")
    if (
        not isinstance(exports, list)
        or not all(isinstance(item, str) for item in exports)
        or exports != _EXPECTED_EXPORTS
    ):
        raise ValueError("incompatible exports")


def frames(log):
    """Validate the entire log before releasing any tick to a consumer."""
    if not isinstance(log, dict):
        raise ValueError("invalid replay header")
    if not _is_exact_int(log.get("schema")) or log["schema"] != 1:
        raise ValueError("unsupported replay schema")
    runs = log.get("runs")
    if not isinstance(runs, list) or not 1 <= len(runs) <= 32:
        raise ValueError("invalid replay header")
    sessions = {}
    for run in runs:
        if not isinstance(run, dict):
            raise ValueError("invalid run entry")
        if not all(key in run for key in ("name", "end", "clicks")):
            raise ValueError("incomplete run entry")
        name, end, clicks = run["name"], run["end"], run["clicks"]
        if not isinstance(name, str) or not _RUN_NAME_RE.fullmatch(name) or name in sessions:
            raise ValueError("invalid or duplicate run name")
        if not _is_exact_int(end) or not 1 <= end <= 3600:
            raise ValueError(f"{name}: invalid end")
        if not isinstance(clicks, list) or len(clicks) > end * 32:
            raise ValueError(f"{name}: invalid clicks")
        counts = [0] * end
        previous = 1
        for tick in clicks:
            if not _is_exact_int(tick) or not previous <= tick <= end:
                raise ValueError(f"{name}: invalid tick {tick!r}")
            counts[tick - 1] += 1
            if counts[tick - 1] > 32:
                raise ValueError(f"{name}: tick {tick} over capacity")
            previous = tick
        sessions[name] = counts
    return sessions


def consume(directory, dependency):
    """Shared handoff for the script and UI probes, with no automatic fetching."""
    if not isinstance(dependency, str) or dependency not in _EXPECTED_DEPENDENCIES:
        raise ValueError(f"unsupported dependency: {dependency!r}")
    base = validate_existing_dir(directory, label="baseline directory")
    manifest_path = validate_contained_path(base, "manifest.json", label="manifest.json")
    manifest = read(manifest_path)
    if (
        not isinstance(manifest, dict)
        or not _is_exact_int(manifest.get("schema"))
        or manifest["schema"] != 1
        or manifest.get("test") != "TEST-001-00"
    ):
        raise ValueError("incompatible manifest")
    sources = manifest.get("sources")
    if not isinstance(sources, dict):
        raise ValueError("incompatible manifest")
    for filename in ("baseline.lock.json", "input.json"):
        expected_sha = sources.get(filename)
        if not isinstance(expected_sha, str) or not _SHA256_RE.fullmatch(expected_sha):
            raise ValueError(f"baseline mismatch: {filename}")
        source_path = validate_contained_path(base, filename, label=filename)
        if digest(source_path) != expected_sha:
            raise ValueError(f"baseline mismatch: {filename}")
    lock = read(validate_contained_path(base, "baseline.lock.json", label="baseline.lock.json"))
    validate_lock(lock)
    input_data = read(validate_contained_path(base, "input.json", label="input.json"))
    return (digest(manifest_path), lock["dependencies"][dependency], frames(input_data))


def compare(previous, current) -> None:
    """Build paths in CMake metadata and link maps can legitimately differ."""
    prev_dir = validate_existing_dir(previous, label="previous evidence directory")
    curr_dir = validate_existing_dir(current, label="current evidence directory")
    before = read(validate_contained_path(prev_dir, "manifest.json", label="previous manifest.json"))
    after = read(validate_contained_path(curr_dir, "manifest.json", label="current manifest.json"))
    if not isinstance(before, dict) or not isinstance(after, dict):
        raise ValueError("invalid manifest")
    for key in _COMPARE_MANIFEST_KEYS:
        if key not in before or key not in after or before[key] != after[key]:
            raise ValueError(f"baseline changed: {key}")
    before_artifacts = before.get("artifacts")
    after_artifacts = after.get("artifacts")
    if not isinstance(before_artifacts, dict) or not isinstance(after_artifacts, dict):
        raise ValueError("invalid manifest artifacts")
    for name in _COMPARE_ARTIFACTS:
        before_entry = before_artifacts.get(name)
        after_entry = after_artifacts.get(name)
        if not isinstance(before_entry, dict) or not isinstance(after_entry, dict):
            raise ValueError(f"rebuild mismatch: {name}")
        expected = before_entry.get("sha256")
        after_expected = after_entry.get("sha256")
        if (
            not isinstance(expected, str)
            or not _SHA256_RE.fullmatch(expected)
            or after_expected != expected
        ):
            raise ValueError(f"rebuild mismatch: {name}")
        prev_file = validate_contained_path(prev_dir, name, label=f"previous {name}")
        curr_file = validate_contained_path(curr_dir, name, label=f"current {name}")
        if digest(prev_file) != expected or digest(curr_file) != expected:
            raise ValueError(f"rebuild mismatch: {name}")


def checks(sessions):
    """Generate (context, call, expected result) in execution order."""
    if not isinstance(sessions, dict) or not 1 <= len(sessions) <= 32:
        raise ValueError("invalid sessions")
    for name, counts in sessions.items():
        if not isinstance(name, str) or not name:
            raise ValueError("invalid session name")
        if not isinstance(counts, list) or not 1 <= len(counts) <= 3600:
            raise ValueError(f"{name}: invalid session counts")
        for clicks in counts:
            if not _is_exact_int(clicks) or not 0 <= clicks <= 32:
                raise ValueError(f"{name}: invalid click count {clicks!r}")

    def snapshot(label, tick, sequence, events):
        values = (tick, 10 * sequence, 360 + 16 * sequence, 640, sequence, events)
        for field, value in enumerate(values):
            yield label, ["nova_read", field], value

    yield "cold", ["nova_read", 0], -1
    yield "cold", ["nova_step", 1, 1], -1
    for name, counts in sessions.items():
        yield name, ["nova_reset"], 0
        yield from snapshot(name, 0, 0, 0)
        sequence = 0
        for tick, clicks in enumerate(counts, 1):
            label = f"{name}/{tick}"
            yield label, ["nova_step", tick, clicks], 0
            sequence += clicks
            yield from snapshot(label, tick, sequence, clicks)

    yield "limits", ["nova_reset"], 0
    yield "full", ["nova_step", 1, 32], 0
    for label, tick, count, error in [
        ("duplicate", 1, 1, -2),
        ("skip", 3, 0, -2),
        ("negative", 2, -1, -3),
        ("overflow", 2, 33, -3),
    ]:
        yield label, ["nova_step", tick, count], error
        yield from snapshot(label, 1, 32, 32)
    yield "field", ["nova_read", 6], -4
    yield "retry", ["nova_step", 2, 1], 0
    yield from snapshot("retry", 2, 33, 1)
    for tick in range(3, 3601):
        yield "drain", ["nova_step", tick, 0], 0
    yield "end", ["nova_step", 3601, 0], -3
    yield from snapshot("end", 3600, 33, 0)
    yield "restart", ["nova_reset"], 0
    yield "next", ["nova_step", 1, 1], 0
    yield from snapshot("next", 1, 1, 1)


def verify(target, cases, results) -> None:
    if not isinstance(cases, (list, tuple)) or not isinstance(results, (list, tuple)):
        raise ValueError(f"{target}: cases and results must be sequences")
    if len(cases) != len(results):
        raise ValueError(f"{target}: expected {len(cases)} results, got {len(results)}")
    for (label, call, expected), actual in zip(cases, results):
        if not _is_exact_int(actual) or actual != expected:
            raise ValueError(f"{target} {label} {call}: expected {expected}, got {actual}")
