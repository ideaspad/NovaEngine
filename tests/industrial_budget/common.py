"""Shared input, JSON, path, digest, and subprocess guards for offline budget diagnostics."""
from fractions import Fraction
import hashlib
import json
import math
import os
from pathlib import Path
import stat
import subprocess
import sys

sys.dont_write_bytecode = True

MAX_JSON_BYTES = 64 * 1024 * 1024
MAX_ARTIFACT_BYTES = 128 * 1024 * 1024
MAX_WASM_BROTLI_BYTES = 1_200_000

DISHONEST_FLAGS = frozenset({
    "extrapolated",
    "mock",
    "simulated",
    "static_only",
    "waived",
    "disabled",
    "skip",
    "override_passed",
    "skip_absolute",
    "skip_relative",
    "ignore_limit",
    "ignore_tolerance",
    "target_hardware_verified",
    "physical_mobile_verified",
    "physical_wechat_verified",
    "hardware_gate_passed",
})
PROVENANCE_FIELDS = ("source", "environment", "platform")
FORBIDDEN_PROVENANCE_VALUES = frozenset({"mock", "simulated", "synthetic", "extrapolated"})


def _has_surrogate(text: str) -> bool:
    return any(0xD800 <= ord(ch) <= 0xDFFF for ch in text)


def _check_json_string(text: str) -> str:
    if "\x00" in text:
        raise ValueError("NUL byte is not allowed in JSON string")
    if _has_surrogate(text):
        raise ValueError("lone UTF-16 surrogate is not allowed in JSON string")
    return text


def number(x):
    if type(x) not in (int, float) or x < 0:
        raise ValueError("expected a non-negative finite number")
    if type(x) is float and (not math.isfinite(x) or math.copysign(1.0, x) < 0):
        raise ValueError("expected a non-negative finite number")
    return x


def count(x):
    if type(x) is not int or x < 0:
        raise ValueError("expected a non-negative integer")
    return x


def label(x):
    if type(x) is not str or not x or x != x.strip():
        raise ValueError("expected a non-empty trimmed string")
    if any(ord(ch) < 32 or ord(ch) == 127 or 0xD800 <= ord(ch) <= 0xDFFF for ch in x):
        raise ValueError("string contains disallowed control or surrogate characters")
    return x


def rows(x):
    if type(x) is not list or not x or not all(type(row) is dict for row in x):
        raise ValueError("expected a non-empty array of objects")
    return x


def flag(x):
    if type(x) is not bool:
        raise ValueError("expected a boolean")
    return x


def percentile(values, p):
    """Nearest rank, with p expressed in percentage points."""
    if type(p) is not int or not 1 <= p <= 100 or type(values) not in (list, tuple) or not values:
        raise ValueError("expected samples and a percentile in [1, 100]")
    for value in values:
        if (type(value) not in (int, float, Fraction)
                or (type(value) is float and not math.isfinite(value))):
            raise ValueError("expected finite numeric samples")
    return sorted(values)[(len(values) * p - 1) // 100]


def exact_fraction(x) -> Fraction:
    value = number(x)
    if type(value) is int:
        return Fraction(value)
    return Fraction(str(value))


def canonical_fraction(value: Fraction) -> str:
    if not isinstance(value, Fraction):
        raise ValueError("expected a Fraction")
    return f"{value.numerator}/{value.denominator}"


def sha256_bytes(data: bytes) -> str:
    if not isinstance(data, (bytes, bytearray)):
        raise ValueError("expected bytes")
    return hashlib.sha256(data).hexdigest()


def canonical_json(obj) -> str:
    return json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=False, allow_nan=False)


def canonical_sha256(obj) -> str:
    return sha256_bytes(canonical_json(obj).encode("utf-8"))


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        _check_json_string(key)
        if key in result:
            raise ValueError(f"duplicate key {key!r}")
        result[key] = value
    return result


def decode_json(raw: bytes, *, max_bytes: int = MAX_JSON_BYTES):
    if not isinstance(raw, (bytes, bytearray)):
        raise ValueError("expected raw JSON bytes")
    if len(raw) > max_bytes:
        raise ValueError(f"JSON payload exceeds {max_bytes} byte limit")
    if b"\x00" in raw:
        raise ValueError("NUL byte is not allowed in JSON payload")
    text = raw.decode("utf-8-sig", errors="strict")
    if "\x00" in text:
        raise ValueError("NUL byte is not allowed in JSON payload")

    def reject_constant(token):
        raise ValueError(f"invalid JSON number {token}")

    def strict_float(token):
        val = float(token)
        if not math.isfinite(val):
            raise ValueError(f"non-finite JSON number {token}")
        return val

    try:
        parsed = json.loads(
            text,
            object_pairs_hook=unique_object,
            parse_constant=reject_constant,
            parse_float=strict_float,
        )
    except RecursionError as exc:
        raise ValueError("JSON nesting depth exceeded") from exc

    stack = [parsed]
    while stack:
        current = stack.pop()
        if type(current) is str:
            _check_json_string(current)
        elif type(current) is dict:
            for k, v in current.items():
                _check_json_string(k)
                stack.append(v)
        elif type(current) is list:
            stack.extend(current)
    return parsed


def reject_dishonest_fields(mapping: dict, *, context: str = "input",
                            disallowed=DISHONEST_FLAGS) -> None:
    if type(mapping) is not dict:
        raise ValueError(f"{context}: expected an object")
    for key in disallowed:
        if key in mapping and mapping[key] is not False:
            raise ValueError(f"{context}: disallowed or dishonest claim {key!r}={mapping[key]!r}")


def extract_provenance(mapping: dict, *, context: str = "input") -> dict:
    if type(mapping) is not dict:
        raise ValueError(f"{context}: expected an object")
    provenance = {}
    for field in PROVENANCE_FIELDS:
        if field in mapping:
            value = label(mapping[field])
            if value.lower() in FORBIDDEN_PROVENANCE_VALUES:
                raise ValueError(f"{context}: disallowed {field} {value!r}")
            provenance[field] = value
    return provenance


def is_reparse_point(path: Path) -> bool:
    if path.is_symlink():
        return True
    if hasattr(path, "is_junction") and path.is_junction():
        return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag)


def _validate_path_syntax(raw_path, *, what: str = "path") -> Path:
    if not isinstance(raw_path, (str, Path)):
        raise ValueError(f"{what}: expected a path string or Path")
    text = str(raw_path)
    if not text or not text.strip():
        raise ValueError(f"{what}: path must be non-empty")
    if "\x00" in text:
        raise ValueError(f"{what}: NUL byte is not allowed in path")
    if any(ord(ch) < 32 or ord(ch) == 127 for ch in text):
        raise ValueError(f"{what}: control characters are not allowed in path")
    path = Path(text)
    if ".." in path.parts:
        raise ValueError(f"{what}: path traversal ('..') is not allowed")
    non_drive = path.parts[1:] if path.drive else path.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"{what}: alternate data stream or invalid colon in path")
    return path


def _reject_reparse_chain(path: Path, *, what: str = "path") -> None:
    if is_reparse_point(path):
        raise ValueError(f"{what}: symlink or NTFS junction is not allowed: {path}")
    if path.is_absolute():
        anchor = Path(path.anchor) if path.anchor else None
        for ancestor in path.parents:
            if anchor is not None and ancestor == anchor:
                break
            if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
                continue
            if is_reparse_point(ancestor):
                raise ValueError(f"{what}: symlink or NTFS junction in ancestor path: {ancestor}")
    else:
        for idx in range(1, len(path.parts)):
            prefix = Path(*path.parts[:idx])
            if str(prefix) == ".":
                continue
            if is_reparse_point(prefix):
                raise ValueError(f"{what}: symlink or NTFS junction in ancestor path: {prefix}")
        cwd = Path.cwd()
        anchor = Path(cwd.anchor) if cwd.anchor else None
        for ancestor in (cwd, *cwd.parents):
            if anchor is not None and ancestor == anchor:
                break
            if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
                continue
            if is_reparse_point(ancestor):
                raise ValueError(f"{what}: symlink or NTFS junction in cwd ancestor: {ancestor}")


def safe_existing_file(raw_path, *, what: str = "file") -> Path:
    path = _validate_path_syntax(raw_path, what=what)
    _reject_reparse_chain(path, what=what)
    st = os.lstat(path)
    if not stat.S_ISREG(st.st_mode):
        raise ValueError(f"{what}: expected a regular file: {path}")
    return path


def read_safe_file(raw_path, *, max_bytes: int = MAX_ARTIFACT_BYTES, what: str = "file") -> bytes:
    path = safe_existing_file(raw_path, what=what)
    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    fd = os.open(path, flags)
    try:
        stream = os.fdopen(fd, "rb")
    except Exception:
        os.close(fd)
        raise
    with stream:
        st = os.fstat(stream.fileno())
        if not stat.S_ISREG(st.st_mode):
            raise ValueError(f"{what}: expected a regular file: {path}")
        if st.st_size > max_bytes:
            raise ValueError(f"{what}: file exceeds {max_bytes} byte limit")
        data = stream.read(max_bytes + 1)
        if len(data) > max_bytes:
            raise ValueError(f"{what}: file exceeds {max_bytes} byte limit")
        return data


def safe_existing_dir(raw_path, *, what: str = "directory") -> Path:
    path = _validate_path_syntax(raw_path, what=what)
    _reject_reparse_chain(path, what=what)
    st = os.lstat(path)
    if not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"{what}: expected a directory: {path}")
    return path


def safe_child_file(root: Path, filename: str, *, what: str = "file") -> Path:
    root_dir = safe_existing_dir(root, what="root directory")
    if (type(filename) is not str or not filename or filename in (".", "..")
            or "/" in filename or "\\" in filename or ":" in filename
            or any(ord(ch) < 32 or ord(ch) == 127 for ch in filename)):
        raise ValueError(f"{what}: invalid filename {filename!r}")
    target = root_dir / filename
    if is_reparse_point(target):
        raise ValueError(f"{what}: symlink or NTFS junction is not allowed: {filename}")
    st = os.lstat(target)
    if not stat.S_ISREG(st.st_mode):
        raise ValueError(f"{what}: expected a regular file: {filename}")
    if target.resolve().parent != root_dir.resolve():
        raise ValueError(f"{what}: path escapes root directory: {filename}")
    return target


def run_command(argv, *, cwd=None, timeout=30.0, env=None, input_bytes=None, text=False):
    """Execute a subprocess with shell=False and a mandatory positive finite timeout."""
    if type(argv) not in (list, tuple) or not argv:
        raise ValueError("argv must be a non-empty list or tuple")
    cmd = []
    for item in argv:
        if not isinstance(item, (str, Path)):
            raise ValueError("argv items must be str or Path")
        piece = str(item)
        if not piece or "\x00" in piece:
            raise ValueError("argv item must be non-empty and NUL-free")
        cmd.append(piece)
    if (type(timeout) not in (int, float)
            or (type(timeout) is float and not math.isfinite(timeout))
            or timeout <= 0):
        raise ValueError("timeout must be a positive finite number")
    safe_cwd = safe_existing_dir(cwd, what="cwd") if cwd is not None else None
    run_env = None
    if env is not None:
        if type(env) is not dict:
            raise ValueError("env must be a dict")
        run_env = {}
        for k, v in env.items():
            if type(k) is not str or type(v) is not str or not k or "\x00" in k or "\x00" in v:
                raise ValueError("env keys and values must be NUL-free strings")
            run_env[k] = v
    return subprocess.run(
        cmd,
        cwd=safe_cwd,
        env=run_env,
        input=input_bytes,
        capture_output=True,
        text=text,
        shell=False,
        timeout=timeout,
        check=False,
    )
