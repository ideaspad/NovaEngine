"""Strict daScript artifact lock shared by final review and its Web consumers."""
import hashlib
import hmac
import json
import os
from pathlib import Path
import re
import stat


WASM_KEYS = {
    "libnova_das_nano.a": "libNanoWasmSha256",
    "libnova_das_full.a": "libFullWasmSha256",
    "libnova_das_uriparser.a": "libUriparserWasmSha256",
    "libnova_das_isolated_oz.a": "libIsolatedOzWasmSha256",
}
HOST_KEY = "daslangHostSha256"
KEYS = {HOST_KEY, *WASM_KEYS.values()}
SHA256_RE = re.compile(r"[0-9a-fA-F]{64}", re.ASCII)
MAX_LOCK_BYTES = 64 * 1024
REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))


def _unique_object(pairs):
    values = {}
    for name, value in pairs:
        if name in values:
            raise ValueError(f"duplicate vendor lock key: {name}")
        values[name] = value
    return values


def _reject_json_constant(token):
    raise ValueError(f"invalid JSON constant: {token}")


def _is_link_or_reparse(path: Path, st) -> bool:
    is_junction = getattr(os.path, "isjunction", None)
    if is_junction is not None and is_junction(path):
        return True
    return stat.S_ISLNK(st.st_mode) or getattr(st, "st_reparse_tag", 0) in REPARSE_LINK_TAGS


def _validate_path(path, label: str) -> Path:
    try:
        raw = os.fspath(path)
    except TypeError as exc:
        raise ValueError(f"invalid {label} path: {path!r}") from exc
    if not isinstance(raw, str) or not raw.strip() or "\x00" in raw:
        raise ValueError(f"invalid {label} path: {path!r}")
    candidate = Path(raw)
    if ".." in candidate.parts:
        raise ValueError(f"path traversal not allowed in {label}: {candidate}")
    return candidate


def _same_file_identity(lstat_info, fstat_info) -> bool:
    if not stat.S_ISREG(fstat_info.st_mode):
        return False
    if lstat_info.st_ino and fstat_info.st_ino:
        return (lstat_info.st_dev, lstat_info.st_ino) == (fstat_info.st_dev, fstat_info.st_ino)
    return True


def _validate_cache_dir(path: Path, label: str) -> tuple[Path, Path]:
    raw = _validate_path(path, label)
    try:
        st = os.lstat(raw)
    except OSError as exc:
        raise ValueError(f"missing or unreadable {label} {raw}: {exc}") from exc
    if _is_link_or_reparse(raw, st):
        raise ValueError(f"symlink or junction not allowed for {label}: {raw}")
    if not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"{label} is not a directory: {raw}")
    return raw, raw.resolve(strict=True)


def _resolve_artifact(raw_base: Path, resolved_base: Path, *segments: str) -> tuple[Path, os.stat_result]:
    cur = raw_base
    for index, seg in enumerate(segments):
        if (not isinstance(seg, str) or not seg or seg in (".", "..")
                or "/" in seg or "\\" in seg or "\x00" in seg or Path(seg).is_absolute()):
            raise ValueError(f"invalid artifact path segment: {seg!r}")
        cur = cur / seg
        try:
            st = os.lstat(cur)
        except OSError as exc:
            raise ValueError(f"missing or unreadable {cur}: {exc}") from exc
        if _is_link_or_reparse(cur, st):
            raise ValueError(f"symlink or junction not allowed in artifact path: {cur}")
        if index < len(segments) - 1:
            if not stat.S_ISDIR(st.st_mode):
                raise ValueError(f"expected directory in artifact path: {cur}")
        else:
            if not stat.S_ISREG(st.st_mode):
                raise ValueError(f"artifact is not a regular file: {cur}")
            if st.st_size == 0:
                raise ValueError(f"artifact is empty: {cur}")
    resolved = cur.resolve(strict=True)
    if not resolved.is_relative_to(resolved_base):
        raise ValueError(f"artifact escapes cache root: {cur}")
    return cur, st


def load_vendor_lock(path: Path) -> dict[str, str]:
    lock_path = _validate_path(path, "vendor lock")
    try:
        st = os.lstat(lock_path)
    except OSError as exc:
        raise ValueError(f"invalid vendor lock {lock_path}: {exc}") from exc
    if _is_link_or_reparse(lock_path, st):
        raise ValueError(f"symlink or junction not allowed for vendor lock: {lock_path}")
    if not stat.S_ISREG(st.st_mode):
        raise ValueError(f"invalid vendor lock {lock_path}: not a regular file")
    if st.st_size == 0:
        raise ValueError(f"invalid vendor lock {lock_path}: empty file")
    if st.st_size > MAX_LOCK_BYTES:
        raise ValueError(f"invalid vendor lock {lock_path}: exceeds {MAX_LOCK_BYTES} bytes")
    try:
        with lock_path.open("rb") as stream:
            if not _same_file_identity(st, os.fstat(stream.fileno())):
                raise ValueError(f"vendor lock changed while opening: {lock_path}")
            raw_bytes = stream.read(MAX_LOCK_BYTES + 1)
    except OSError as exc:
        raise ValueError(f"invalid vendor lock {lock_path}: {exc}") from exc
    if len(raw_bytes) > MAX_LOCK_BYTES:
        raise ValueError(f"invalid vendor lock {lock_path}: exceeds {MAX_LOCK_BYTES} bytes")
    if b"\x00" in raw_bytes or raw_bytes.startswith(b"\xef\xbb\xbf"):
        raise ValueError(f"invalid vendor lock {lock_path}: corrupt binary or BOM bytes")
    try:
        pins = json.loads(
            raw_bytes.decode("utf-8"),
            object_pairs_hook=_unique_object,
            parse_constant=_reject_json_constant,
        )
    except (UnicodeDecodeError, ValueError) as exc:
        raise ValueError(f"invalid vendor lock {lock_path}: {exc}") from exc
    if not isinstance(pins, dict) or pins.keys() != KEYS:
        raise ValueError(f"vendor lock {lock_path} must contain exactly the five keys {sorted(KEYS)}")
    for key, value in pins.items():
        if not isinstance(value, str) or not SHA256_RE.fullmatch(value):
            raise ValueError(f"invalid SHA-256 for {key} in vendor lock {lock_path}")
    return {key: pins[key].lower() for key in sorted(KEYS)}


def verify_vendor_lock(path: Path, das_cache: Path, restore_cache: Path) -> dict[str, str]:
    pins = load_vendor_lock(path)
    raw_das, resolved_das = _validate_cache_dir(das_cache, "das_cache")
    raw_restore, resolved_restore = _validate_cache_dir(restore_cache, "restore_cache")
    specs = {HOST_KEY: (raw_das, resolved_das, ("native", "nova_daslang_host.exe"))}
    for name, key in sorted(WASM_KEYS.items()):
        if name == "libnova_das_nano.a":
            specs[key] = (raw_das, resolved_das, ("wasm", name))
        else:
            specs[key] = (raw_restore, resolved_restore, (name,))
    for key in sorted(specs):
        raw_base, resolved_base, segments = specs[key]
        artifact, st = _resolve_artifact(raw_base, resolved_base, *segments)
        try:
            with artifact.open("rb") as stream:
                if not _same_file_identity(st, os.fstat(stream.fileno())):
                    raise ValueError(f"artifact changed while opening: {artifact}")
                actual = hashlib.file_digest(stream, "sha256").hexdigest()
        except OSError as exc:
            raise ValueError(f"missing or unreadable {artifact}: {exc}") from exc
        if not hmac.compare_digest(actual, pins[key]):
            raise ValueError(f"{artifact}: SHA-256 mismatch for {key} in {path}: expected {pins[key]}, got {actual}")
    return pins


def configured_vendor_lock(das_cache: Path) -> dict[str, str] | None:
    """Check the entire batch before a consumer checks its own local copies."""
    if "NOVA_VENDOR_LOCK" not in os.environ:
        return None
    raw_lock = os.environ["NOVA_VENDOR_LOCK"]
    restore = os.environ.get("NOVA_RESTORE_CACHE_DIR")
    try:
        if not raw_lock or not raw_lock.strip():
            raise ValueError("empty NOVA_VENDOR_LOCK path")
        das_path = Path(das_cache)
        if restore is not None and restore != "":
            if not restore.strip():
                raise ValueError("empty NOVA_RESTORE_CACHE_DIR path")
            restore_path = Path(restore)
        else:
            candidate = das_path / "restore"
            is_junction = getattr(os.path, "isjunction", None)
            has_restore = candidate.is_symlink() or (is_junction is not None and is_junction(candidate)) or candidate.is_dir()
            restore_path = candidate if has_restore else das_path / "wasm"
        return verify_vendor_lock(Path(raw_lock), das_path, restore_path)
    except ValueError as exc:
        raise RuntimeError(f"NOVA_VENDOR_LOCK: {exc}") from exc
