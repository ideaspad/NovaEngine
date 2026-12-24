"""BUD-01: sum per-file Brotli byte counts for a single release profile."""

from pathlib import PurePosixPath, PureWindowsPath
import re
import sys

from common import count, flag, label, rows

sys.dont_write_bytecode = True

_TOP_KEYS = frozenset(("required_wasm", "files"))
_REQUIRED_FILE_KEYS = frozenset(("name", "br_bytes", "first_screen"))
_ALLOWED_FILE_KEYS = _REQUIRED_FILE_KEYS | frozenset(("sha256",))
_SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
_MAX_U64 = (1 << 64) - 1
_WASM_BUDGET_BYTES = 1_200_000


def _u64_positive(value, field: str) -> int:
    parsed = count(value)
    if parsed == 0:
        raise ValueError(f"empty Brotli measurement: {field}")
    if parsed > _MAX_U64:
        raise ValueError(f"{field} exceeds uint64 range")
    return parsed


def _safe_rel_path(value) -> str:
    if type(value) is not str:
        raise ValueError("file path must be a string")
    name = label(value)
    if name != name.strip():
        raise ValueError(f"file path must not have leading or trailing whitespace: {name!r}")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in name):
        raise ValueError(f"file path contains control characters: {name!r}")
    if "\\" in name or name.startswith("/") or name.endswith("/") or "//" in name:
        raise ValueError(f"file path must be a canonical relative POSIX path: {name!r}")
    if PurePosixPath(name).is_absolute() or PureWindowsPath(name).is_absolute() or PureWindowsPath(name).drive:
        raise ValueError(f"file path must not be absolute or drive-qualified: {name!r}")
    for seg in name.split("/"):
        if not seg or seg in (".", "..") or seg != seg.strip() or ":" in seg:
            raise ValueError(f"file path contains unsafe segment: {name!r}")
    return name


def analyze(data: dict) -> dict:
    if type(data) is not dict or set(data) != _TOP_KEYS:
        raise ValueError("expected a JSON object containing only 'required_wasm' and 'files'")

    required = data["required_wasm"]
    if type(required) is not list or not required:
        raise ValueError("required_wasm must be a nonempty list")
    expected = set()
    expected_folded = set()
    for raw_name in required:
        name = _safe_rel_path(raw_name)
        if not name.lower().endswith(".wasm"):
            raise ValueError(f"required_wasm entry must end with .wasm: {name}")
        folded = name.casefold()
        if name in expected or folded in expected_folded:
            raise ValueError(f"duplicate required WASM file: {name}")
        expected.add(name)
        expected_folded.add(folded)

    raw_files = data["files"]
    if type(raw_files) is not list:
        raise ValueError("files must be a nonempty list")

    seen = set()
    seen_folded = set()
    wasm = set()
    wasm_bytes = first_bytes = total_bytes = 0
    for index, item in enumerate(rows(raw_files)):
        if type(item) is not dict:
            raise ValueError(f"files[{index}] must be a JSON object")
        keys = set(item)
        if not _REQUIRED_FILE_KEYS.issubset(keys) or not keys.issubset(_ALLOWED_FILE_KEYS):
            raise ValueError(f"files[{index}] contains missing or unexpected schema keys")
        if "sha256" in item:
            digest = item["sha256"]
            if type(digest) is not str or not _SHA256_RE.fullmatch(digest):
                raise ValueError(f"files[{index}].sha256 must be a 64-character lowercase hex digest")

        name = _safe_rel_path(item["name"])
        folded = name.casefold()
        if name in seen or folded in seen_folded:
            raise ValueError(f"duplicate file: {name}")
        seen.add(name)
        seen_folded.add(folded)

        size = _u64_positive(item["br_bytes"], name)
        total_bytes += size
        if total_bytes > _MAX_U64:
            raise ValueError("total_bytes exceeds uint64 range")
        if flag(item["first_screen"]):
            first_bytes += size
        if name.lower().endswith(".wasm"):
            wasm.add(name)
            wasm_bytes += size

    if wasm != expected:
        raise ValueError("required_wasm does not match the packaged WASM files")
    return {
        "wasm_bytes": wasm_bytes,
        "first_bytes": first_bytes,
        "total_bytes": total_bytes,
        "passed": wasm_bytes <= _WASM_BUDGET_BYTES,
    }
