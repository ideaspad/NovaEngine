"""Read-only COST replay. Exit 1 for a missed desktop target, 2 for bad input."""
import sys

sys.dont_write_bytecode = True

import os

os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import argparse
import hashlib
import json
import math
from pathlib import Path
import stat

WASM_BUDGET_BYTES = 1_200_000
COLD_START_LIMIT_MS = 1500
COLD_START_ROUNDS = 20
EXPECTED_VARIANTS = ("C11", "C41")
MAX_JSON_BYTES = 64 * 1024 * 1024
REPO_ROOT = Path(__file__).resolve().parents[2]

_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
_REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))
_HEX_CHARS = frozenset("0123456789abcdef")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def _is_exact_int(value) -> bool:
    return type(value) is int


def _is_finite_number(value) -> bool:
    return type(value) in (int, float) and math.isfinite(value)


def _is_sha256_hex(value) -> bool:
    return isinstance(value, str) and len(value) == 64 and all(ch in _HEX_CHARS for ch in value)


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
    require(bool(rel_parts), "missing relative path")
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
    return json.dumps(obj, indent=indent, allow_nan=False)


def read(path):
    if not isinstance(path, (str, Path)):
        raise ValueError("json path must be a path string or Path")
    text = os.fspath(path)
    if not isinstance(text, str) or not text or not text.strip():
        raise ValueError("json path must be a non-empty path")
    if text.replace("/", "\\").startswith("\\\\"):
        raise ValueError(f"json path must not use a UNC or device path prefix: {path}")
    raw = Path(text)
    if raw.is_absolute():
        cur = Path(raw.anchor)
        walk_parts = raw.parts[1:] if raw.anchor else raw.parts
    elif os.name == "nt" and not raw.drive and raw.root:
        cur = Path(Path.cwd().anchor)
        walk_parts = raw.parts[1:]
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd, "json path")
        cur = cwd
        walk_parts = raw.parts
    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"json path must not traverse a symlink or NTFS junction: {cur}")
            continue
        cur = cur / part
        if _is_reparse_point(cur):
            raise ValueError(f"json path must not be or traverse a symlink or NTFS junction: {cur}")
    target = Path(os.path.abspath(text))
    _reject_reparse_ancestors(target, "json path")
    st = os.lstat(target)
    require(stat.S_ISREG(st.st_mode), f"expected regular JSON file: {target}")
    require(st.st_size <= MAX_JSON_BYTES, f"JSON file exceeds size limit: {target}")
    return strict_json_loads(target.read_bytes())


def _safe_read_json(root: Path, *rel_parts: str):
    return strict_json_loads(_safe_read_bytes(root, *rel_parts, max_bytes=MAX_JSON_BYTES))


def _decompress_brotli(packed: bytes, key: str) -> bytes:
    import brotli

    try:
        return brotli.decompress(packed)
    except brotli.error as exc:
        raise ValueError("bad Brotli data " + key) from exc


def judge(key, wasm, rounds):
    require(isinstance(key, str) and bool(key) and all(ch.isalnum() or ch in ("_", "-") for ch in key),
            "invalid variant key")
    require(_is_exact_int(wasm) and wasm > 0, "invalid WASM size")
    require(isinstance(rounds, list), "rounds must be a list")
    require(all(isinstance(row, dict) for row in rounds), "each round must be an object")
    names = [f"{key}-cold-{i:02d}" for i in range(1, COLD_START_ROUNDS + 1)]
    require([row.get("name") for row in rounds] == names, "expected 20 distinct rounds")
    misses = []
    for row in rounds:
        require("error" not in row, "invalid process timing " + row["name"])
        require("ms" in row, "invalid process timing " + row["name"])
        ms = row["ms"]
        require(_is_finite_number(ms) and ms > 0, "invalid process timing " + row["name"])
        if "navigation" in row:
            nav = row["navigation"]
            require(_is_finite_number(nav) and nav > 0, "invalid navigation timing " + row["name"])
        if "withinReference" in row:
            require(type(row["withinReference"]) is bool, "invalid withinReference " + row["name"])
        if ms >= COLD_START_LIMIT_MS:
            misses.append(row["name"])
    return dict(
        wasmBytes=wasm,
        wasmPass=wasm <= WASM_BUDGET_BYTES,
        processUnder1500=COLD_START_ROUNDS - len(misses),
        processMisses=misses,
        processPass=not misses,
    )


def replay(cost, joined):
    cost_dir = validate_dir_path(cost, label="--cost", must_exist=True)
    joined_dir = validate_dir_path(joined, label="--joined", must_exist=True)
    summary = _safe_read_json(cost_dir, "summary.json")
    require(isinstance(summary, dict), "summary.json must be an object")
    seal = _safe_read_bytes(joined_dir, "seal.json", max_bytes=MAX_JSON_BYTES)
    seal_obj = strict_json_loads(seal)
    require(isinstance(seal_obj, dict), "seal.json must be an object")
    require(_is_sha256_hex(summary.get("seal")) and summary["seal"] == hashlib.sha256(seal).hexdigest(),
            "seal mismatch")
    require(summary.get("physicalWechat") == "unverified", "expected desktop data")
    files = seal_obj.get("files")
    require(isinstance(files, dict), "seal.json files must be an object")
    packages_obj = _safe_read_json(cost_dir, "packages.json")
    require(isinstance(packages_obj, dict) and isinstance(packages_obj.get("table"), dict),
            "packages.json table must be an object")
    table = packages_obj["table"]
    variants = summary.get("variants")
    require(isinstance(variants, dict), "summary.json variants must be an object")
    result = {}
    for key in EXPECTED_VARIANTS:
        record = variants.get(key)
        require(isinstance(record, dict), "missing variant record " + key)
        table_row = table.get(key)
        require(isinstance(table_row, dict), "missing package table entry " + key)
        table_wasm = table_row.get("wasm")
        require(_is_exact_int(table_wasm) and table_wasm > 0, "invalid table WASM size " + key)
        name = key + ".wasm"
        expected_hash = files.get(name)
        require(_is_sha256_hex(expected_hash), "missing seal hash " + key)
        packed = _safe_read_bytes(joined_dir, "compressed", name + ".br")
        payload = _decompress_brotli(packed, key)
        require(hashlib.sha256(payload).hexdigest() == expected_hash, "unsealed WASM " + key)
        require(table_wasm == len(packed), "size mismatch " + key)
        metric = judge(key, len(packed), record.get("rounds"))
        for row in record["rounds"]:
            round_name = row["name"]
            plan = _safe_read_json(cost_dir, round_name, "plan.json")
            require(isinstance(plan, dict) and plan == {"key": key}, "plan mismatch")
            raw = _safe_read_json(cost_dir, round_name, "raw.json")
            require(isinstance(raw, dict), "invalid raw.json " + round_name)
            data = raw.get("result")
            require(isinstance(data, dict), "missing result " + round_name)
            require(raw.get("failure") in (None, False, ""), "failed session " + round_name)
            require(_is_exact_int(data.get("instances")) and data["instances"] == 1,
                    "failed session " + round_name)
            require(isinstance(data.get("errors"), list) and len(data["errors"]) == 0,
                    "failed session " + round_name)
            require(_is_exact_int(data.get("leaks")) and data["leaks"] == 0,
                    "failed session " + round_name)
            initial_requests = raw.get("initialRequests")
            require(isinstance(initial_requests, list) and all(isinstance(f, str) for f in initial_requests),
                    "unexpected WASM request " + round_name)
            require([f for f in initial_requests if f.endswith(".wasm")] == [name],
                    "unexpected WASM request " + round_name)
            proc_ms = raw.get("processToFeedbackMs")
            require(_is_finite_number(proc_ms) and proc_ms > 0, "timing mismatch " + round_name)
            require("withinReference" in row and type(row["withinReference"]) is bool,
                    "timing mismatch " + round_name)
            require(proc_ms == row["ms"] and row["withinReference"] is (row["ms"] < COLD_START_LIMIT_MS),
                    "timing mismatch " + round_name)
        cold = record.get("cold")
        require(isinstance(cold, dict), "summary mismatch")
        require(_is_exact_int(cold.get("completed")) and cold["completed"] == COLD_START_ROUNDS,
                "summary mismatch")
        require(_is_exact_int(cold.get("under1500")) and cold["under1500"] == metric["processUnder1500"],
                "summary mismatch")
        if "n" in cold:
            require(_is_exact_int(cold["n"]) and cold["n"] == COLD_START_ROUNDS, "summary mismatch")
        result[key] = metric
    return dict(
        chromeColdSamples="complete",
        variants=result,
        desktopSizeAndCold="pass" if all(m["wasmPass"] and m["processPass"]
                                         for m in result.values()) else "fail",
        physicalWechat="unverified",
        gameResidentBytes=None,
        combinedBudget="blocked",
    )


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cost", type=Path, required=True)
    parser.add_argument("--joined", type=Path, required=True)
    args = parser.parse_args(argv)
    try:
        report = replay(args.cost, args.joined)
    except (OSError, KeyError, TypeError, ValueError, ImportError, ArithmeticError) as exc:
        parser.error(str(exc))
    print(strict_json_dumps(report, indent=2))
    return int(report["desktopSizeAndCold"] == "fail")


if __name__ == "__main__":
    raise SystemExit(main())
