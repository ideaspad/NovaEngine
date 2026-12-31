"""Validate a relocated, linked RuntimeCore host without running its code."""
from pathlib import Path
import re
import stat
import struct

from nova_baker.registry import CookError, MAX_MANIFEST_BYTES, canonical, digest, document


_RECEIPT = "app.json"
_HOSTS = {"windows": ("nova_host.exe",), "web": ("nova_host.js", "nova_host.wasm")}
_IDS = ("planId", "buildId", "sdkSha256", "toolchainSha256")
_FIELDS = {"schema", "linked", "target", "profile", "abi", "modules", "host", "contentRevision", "files", *_IDS}


def _failure(name, reason):
    return CookError("host_receipt" if name == _RECEIPT else "host_artifact", path=name, reason=reason)


def _stat(path, name):
    try:
        info = path.lstat()
    except OSError as exc:
        raise _failure(name, "unavailable") from exc
    if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
        raise _failure(name, "redirect")
    return info


def _snapshot(directory):
    # Do not resolve the path first. That would hide a redirected ancestor.
    for parent in (*reversed(directory.parents), directory):
        if not stat.S_ISDIR(_stat(parent, ".").st_mode):
            raise _failure(".", "not_directory")
    try:
        names = sorted(p.name for p in directory.iterdir())
    except OSError as exc:
        raise _failure(".", "unavailable") from exc
    stamps = {}
    for name in names:
        info = _stat(directory / name, name)
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
            raise _failure(name, "not_independent_file")
        if name == _RECEIPT and info.st_size > MAX_MANIFEST_BYTES:
            raise _failure(name, "too_large")
        stamps[name] = (info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns, info.st_ctime_ns)
    return stamps


def _read(directory, name):
    try:
        return (directory / name).read_bytes()
    except OSError as exc:
        raise _failure(name, "unavailable") from exc


def _windows(raw):
    """Check a PE32+ x64 executable and its file-backed entry point."""
    if len(raw) < 64 or raw[:2] != b"MZ":
        return False
    pe = struct.unpack_from("<I", raw, 60)[0]
    if pe < 64 or pe + 24 > len(raw) or raw[pe:pe + 4] != b"PE\0\0":
        return False
    machine, count, optional, flags = struct.unpack_from("<HH12xHH", raw, pe + 4)
    sections = pe + 24 + optional
    if (machine != 0x8664 or not flags & 2 or flags & 0x2000 or optional < 112
            or sections + count * 40 > len(raw)):
        return False
    magic, entry = struct.unpack_from("<H14xI", raw, pe + 24)
    if magic != 0x20B or not entry:
        return False
    found = False
    for item in range(sections, sections + count * 40, 40):
        address, size, start, attributes = struct.unpack_from("<III12xI", raw, item + 12)
        if size and (start < sections + count * 40 or start + size > len(raw)):
            return False
        if attributes & 0x20000000 and address <= entry < address + size:
            found = True
    return found


def _wasm(raw):
    """Check module framing and nonempty code. Full validation belongs to the Web host."""
    if raw[:8] != b"\x00asm\x01\x00\x00\x00":
        return False
    pos = 8
    sections = set()
    while pos < len(raw):
        kind = raw[pos]
        pos += 1
        if kind > 13 or (kind and kind in sections):
            return False
        sections.add(kind)
        size = 0
        for shift in range(0, 35, 7):
            if pos == len(raw):
                return False
            byte = raw[pos]
            pos += 1
            size |= (byte & 127) << shift
            if byte < 128:
                break
        else:
            return False
        if size > 0xFFFFFFFF or pos + size > len(raw):
            return False
        if kind in (3, 10) and (size < 2 or not raw[pos]):
            return False
        pos += size
    return {3, 10} <= sections


def _javascript(raw):
    try:
        script = raw.decode("utf-8")
    except UnicodeDecodeError:
        return False
    return ("\0" not in script and "WebAssembly" in script
            and re.search(r"""(["'])nova_host\.wasm\1""", script) is not None)


def _inventory(directory, target, before):
    if not isinstance(target, str) or target not in _HOSTS:
        raise CookError("host_target", path=_RECEIPT, field="target")
    expected = _HOSTS[target]
    actual = before.keys() - {_RECEIPT}
    for name in sorted(actual - set(expected)):
        raise _failure(name, "unexpected")
    result = {}
    for name in expected:
        if name not in actual:
            raise _failure(name, "missing")
        raw = _read(directory, name)
        check = {".exe": _windows, ".js": _javascript, ".wasm": _wasm}[Path(name).suffix]
        if not check(raw):
            raise _failure(name, "format")
        result[name] = digest(raw)
    after = _snapshot(directory)
    for name in sorted(before.keys() | after.keys()):
        if before.get(name) != after.get(name):
            raise _failure(name, "changed")
    return result


def inventory(directory: Path, target: str) -> dict[str, str]:
    """Hash exactly the host files before publication. Exclude the receipt itself."""
    directory = Path(directory).absolute()
    return _inventory(directory, target, _snapshot(directory))


def _require(condition, field):
    if not condition:
        raise CookError("host_receipt", path=_RECEIPT, field=field)


def _sha(value):
    return isinstance(value, str) and re.fullmatch("[0-9a-f]{64}", value)


def _receipt(raw):
    try:
        app = document(raw, _RECEIPT)
    except CookError as exc:
        raise _failure(_RECEIPT, exc.diagnostic["code"]) from exc
    _require(raw == canonical(app), "canonical")
    resources = app.get("schema") == "nova.library.host.v2"
    fields = _FIELDS | {"resourcesSha256"} if resources else _FIELDS
    for field in sorted(fields ^ app.keys()):
        raise CookError("host_receipt", path=_RECEIPT, field=field)
    _require(resources or app["schema"] == "nova.library.host.v1", "schema")
    _require(app["linked"] is True, "linked")
    _require(isinstance(app["target"], str) and app["target"] in _HOSTS, "target")
    _require(app["profile"] in ("development", "shipping"), "profile")
    _require(type(app["abi"]) is int and 0 < app["abi"] < 2**32, "abi")
    _require(app["host"] == "custom", "host")
    if resources:
        _require(_sha(app["resourcesSha256"]), "resourcesSha256")
    _require(app["modules"] == (["RuntimeCore", "Resources"] if resources else ["RuntimeCore"]), "modules")
    _require(app["contentRevision"] is None, "contentRevision")
    for field in _IDS:
        _require(_sha(app[field]), field)
    files = app["files"]
    _require(isinstance(files, dict) and files.keys() == set(_HOSTS[app["target"]]), "files")
    for name, value in files.items():
        _require(_sha(value), f"files.{name}")
    payload = {k: v for k, v in app.items() if k != "buildId"}
    _require(app["buildId"] == digest(canonical(payload)), "buildId")
    return app


def inspect_host(directory: Path, *, target=None, build_id=None) -> dict:
    """Read back a host, optionally pinning its target and externally supplied identity."""
    directory = Path(directory).absolute()
    before = _snapshot(directory)
    if _RECEIPT not in before:
        raise _failure(_RECEIPT, "missing")
    app = _receipt(_read(directory, _RECEIPT))
    if target is not None and target != app["target"]:
        raise CookError("host_target", path=_RECEIPT, field="target")
    if build_id is not None and build_id != app["buildId"]:
        raise CookError("host_build_id", path=_RECEIPT, field="buildId")
    for name, actual in _inventory(directory, app["target"], before).items():
        if app["files"][name] != actual:
            raise _failure(name, "digest")
    return app
