"""Generate the local script contract from the isolated ClassDB exporter."""
import json
import os
from pathlib import Path
import re
import stat
import sys

sys.dont_write_bytecode = True

_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x0400)
_MAX_TEXT_BYTES = 4 * 1024 * 1024
_MAX_UINT64 = (1 << 64) - 1
_IDENT_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
_LABEL_RE = re.compile(r"^[A-Za-z0-9_-]{1,64}$")
_UINT_DECIMAL_RE = re.compile(r"^(?:0|[1-9][0-9]*)$")
_WIN_RESERVED_NAMES = frozenset({
    "CON", "PRN", "AUX", "NUL",
    *(f"COM{i}" for i in range(1, 10)),
    *(f"LPT{i}" for i in range(1, 10)),
})
_TYPE_MAP = {"Int64": "int", "Nil": "void"}


def _reject_json_constant(token: str):
    raise ValueError(f"non-standard JSON constant not allowed: {token}")


def _reject_duplicate_keys(pairs: list[tuple[str, object]]) -> dict[str, object]:
    result: dict[str, object] = {}
    for key, value in pairs:
        if not isinstance(key, str) or "\x00" in key:
            raise ValueError("invalid JSON object key")
        if key in result:
            raise ValueError(f"duplicate JSON key: {key}")
        result[key] = value
    return result


def parse_json_strict(text: str, *, expect_object: bool = False):
    """Parse JSON strictly, rejecting NUL bytes, NaN/Infinity, and duplicate object keys."""
    if not isinstance(text, str):
        raise ValueError("JSON input must be a string")
    if "\x00" in text:
        raise ValueError("NUL byte in JSON input")
    if len(text.encode("utf-8")) > _MAX_TEXT_BYTES:
        raise ValueError("JSON input exceeds size limit")
    data = json.loads(
        text,
        parse_constant=_reject_json_constant,
        object_pairs_hook=_reject_duplicate_keys,
    )
    if expect_object and not isinstance(data, dict):
        raise ValueError("JSON root must be an object")
    return data


def _is_reparse_or_symlink(st: os.stat_result) -> bool:
    if stat.S_ISLNK(st.st_mode):
        return True
    attrs = getattr(st, "st_file_attributes", 0)
    return bool(attrs & _FILE_ATTRIBUTE_REPARSE_POINT)


def _check_not_symlink_or_junction(path: Path) -> os.stat_result | None:
    """Return lstat result if path exists, raising ValueError if it is a symlink/junction."""
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                raise ValueError(f"junction not allowed: {path}")
        except OSError:
            pass
    try:
        st = os.lstat(path)
    except FileNotFoundError:
        return None
    if _is_reparse_or_symlink(st):
        raise ValueError(f"symlink or reparse point not allowed: {path}")
    return st


def validate_safe_label(label: str) -> str:
    """Validate a single path-safe label (no traversal, separators, NUL, or device names)."""
    if not isinstance(label, str) or "\x00" in label or not _LABEL_RE.fullmatch(label):
        raise ValueError(f"unsafe path label: {label!r}")
    if label.upper() in _WIN_RESERVED_NAMES:
        raise ValueError(f"reserved device name not allowed: {label!r}")
    return label


def validate_safe_path(path: Path | str, *, base_dir: Path | None = None) -> Path:
    """Reject NUL bytes, parent traversal, symlinks/junctions, and base_dir escapes."""
    if isinstance(path, Path):
        raw = os.fspath(path)
    elif isinstance(path, str):
        raw = path
    else:
        raise ValueError("path must be a Path or str")
    if not raw or "\x00" in raw:
        raise ValueError("empty path or NUL byte in path")
    candidate = Path(raw)
    if ".." in candidate.parts:
        raise ValueError(f"path traversal not allowed: {raw}")
    for part in candidate.parts:
        if part in (candidate.drive, candidate.root, candidate.anchor):
            continue
        if ":" in part:
            raise ValueError(f"alternate data stream or colon not allowed in path: {raw}")
        stem = part.split(".", 1)[0].upper()
        if stem in _WIN_RESERVED_NAMES:
            raise ValueError(f"reserved path component not allowed: {raw}")

    if base_dir is not None:
        base_checked = validate_safe_path(base_dir)
        base_resolved = base_checked.resolve()
        if not candidate.is_absolute():
            candidate = base_resolved / candidate
        try:
            rel = candidate.relative_to(base_resolved)
        except ValueError:
            try:
                rel = candidate.resolve(strict=False).relative_to(base_resolved)
            except ValueError as exc:
                raise ValueError(f"path escapes base directory: {raw}") from exc
        current = base_resolved
        _check_not_symlink_or_junction(current)
        for part in rel.parts:
            if part in ("", ".", ".."):
                raise ValueError(f"invalid relative path segment: {raw}")
            current = current / part
            _check_not_symlink_or_junction(current)
        resolved = current.resolve(strict=False)
        if not resolved.is_relative_to(base_resolved):
            raise ValueError(f"resolved path escapes base directory: {raw}")
        return current

    # Without base_dir, inspect candidate and all existing non-root ancestors.
    abs_path = candidate if candidate.is_absolute() else (Path.cwd() / candidate)
    ancestors: list[Path] = []
    cur = abs_path
    while cur.parent != cur:
        ancestors.append(cur)
        cur = cur.parent
    for node in reversed(ancestors):
        _check_not_symlink_or_junction(node)
    return abs_path


def ensure_safe_dir(path: Path | str, *, base_dir: Path | None = None) -> Path:
    """Create a directory safely after rejecting symlinks, junctions, and traversal."""
    safe = validate_safe_path(path, base_dir=base_dir)
    st = _check_not_symlink_or_junction(safe)
    if st is not None:
        if not stat.S_ISDIR(st.st_mode):
            raise ValueError(f"expected directory, found non-directory: {safe}")
        return safe
    safe.mkdir(parents=True, exist_ok=True)
    st_after = _check_not_symlink_or_junction(safe)
    if st_after is None or not stat.S_ISDIR(st_after.st_mode):
        raise ValueError(f"failed to verify safe directory: {safe}")
    return safe


def safe_read_bytes(path: Path | str, *, base_dir: Path | None = None, max_bytes: int = _MAX_TEXT_BYTES) -> bytes:
    """Read a regular non-symlink file with bounded size."""
    safe = validate_safe_path(path, base_dir=base_dir)
    st = _check_not_symlink_or_junction(safe)
    if st is None:
        raise FileNotFoundError(str(safe))
    if not stat.S_ISREG(st.st_mode):
        raise ValueError(f"not a regular file: {safe}")
    if st.st_size > max_bytes:
        raise ValueError(f"file exceeds size limit ({max_bytes} bytes): {safe}")
    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    fd = os.open(safe, flags)
    try:
        fd_st = os.fstat(fd)
        if not stat.S_ISREG(fd_st.st_mode) or fd_st.st_size > max_bytes:
            raise ValueError(f"file changed or exceeded size limit: {safe}")
        chunks: list[bytes] = []
        total = 0
        while True:
            chunk = os.read(fd, 65536)
            if not chunk:
                break
            total += len(chunk)
            if total > max_bytes:
                raise ValueError(f"file exceeded size limit during read: {safe}")
            chunks.append(chunk)
        return b"".join(chunks)
    finally:
        os.close(fd)


def safe_read_text(path: Path | str, *, base_dir: Path | None = None, max_bytes: int = _MAX_TEXT_BYTES) -> str:
    """Read a regular non-symlink UTF-8 text file and reject embedded NUL bytes."""
    raw = safe_read_bytes(path, base_dir=base_dir, max_bytes=max_bytes)
    text = raw.decode("utf-8", errors="strict")
    if "\x00" in text:
        raise ValueError(f"NUL byte in text file: {path}")
    return text.replace("\r\n", "\n").replace("\r", "\n")


def safe_write_bytes(path: Path | str, data: bytes, *, base_dir: Path | None = None) -> Path:
    """Atomically write bytes to a validated non-symlink target path."""
    if not isinstance(data, (bytes, bytearray)):
        raise ValueError("data must be bytes")
    safe = validate_safe_path(path, base_dir=base_dir)
    st = _check_not_symlink_or_junction(safe)
    if st is not None and not stat.S_ISREG(st.st_mode):
        raise ValueError(f"refusing to overwrite non-regular path: {safe}")
    parent = ensure_safe_dir(safe.parent, base_dir=base_dir)
    tmp_name = f".{safe.name}.tmp.{os.getpid()}"
    tmp_path = parent / tmp_name
    _check_not_symlink_or_junction(tmp_path)
    flags = os.O_WRONLY | os.O_CREAT | os.O_TRUNC | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    fd = os.open(tmp_path, flags, 0o644)
    try:
        view = memoryview(data)
        written = 0
        while written < len(view):
            written += os.write(fd, view[written:])
    except BaseException:
        os.close(fd)
        try:
            tmp_path.unlink(missing_ok=True)
        except OSError:
            pass
        raise
    os.close(fd)
    try:
        st_before = _check_not_symlink_or_junction(safe)
        if st_before is not None and not stat.S_ISREG(st_before.st_mode):
            raise ValueError(f"refusing to replace non-regular path: {safe}")
        os.replace(tmp_path, safe)
    except BaseException:
        try:
            tmp_path.unlink(missing_ok=True)
        except OSError:
            pass
        raise
    return safe


def _parse_stable_field_id(value: object) -> int:
    if isinstance(value, bool):
        raise ValueError("stableFieldId must not be boolean")
    if isinstance(value, int):
        if value < 0 or value > _MAX_UINT64:
            raise ValueError(f"stableFieldId out of uint64 range: {value}")
        return value
    if isinstance(value, str) and _UINT_DECIMAL_RE.fullmatch(value):
        parsed = int(value, 10)
        if parsed > _MAX_UINT64:
            raise ValueError(f"stableFieldId out of uint64 range: {value}")
        return parsed
    raise ValueError(f"invalid stableFieldId: {value!r}")


def _validate_identifier(value: object, kind: str) -> str:
    if not isinstance(value, str) or not _IDENT_RE.fullmatch(value):
        raise ValueError(f"invalid {kind} identifier: {value!r}")
    return value


def _validate_host_schema(schema: object) -> dict:
    if not isinstance(schema, dict):
        raise ValueError("schema must be a JSON object")
    types_list = schema.get("types")
    if not isinstance(types_list, list) or len(types_list) != 1:
        raise ValueError("schema must define exactly one host type")
    host = types_list[0]
    if not isinstance(host, dict) or host.get("name") != "HostState":
        raise ValueError("host type")
    methods = host.get("methods")
    properties = host.get("properties")
    if not isinstance(methods, list) or not isinstance(properties, list):
        raise ValueError("host schema must contain method and property lists")
    return host


def signatures(schema):
    host = _validate_host_schema(schema)
    # ClassDB's integer Variant transport maps to the bridge's int32.
    seen_methods: set[str] = set()
    sigs: list[str] = []
    for method in host["methods"]:
        if not isinstance(method, dict):
            raise ValueError("method entry must be an object")
        mname = _validate_identifier(method.get("name"), "method")
        if mname in seen_methods:
            raise ValueError(f"duplicate method name: {mname}")
        seen_methods.add(mname)
        ret_type = method.get("returnType")
        if not isinstance(ret_type, str) or ret_type not in _TYPE_MAP:
            raise ValueError(f"unsupported return type: {ret_type!r}")
        raw_params = method.get("parameters")
        if not isinstance(raw_params, list):
            raise ValueError(f"method {mname} parameters must be a list")
        params = ["var host : HostState"]
        seen_params: set[str] = set()
        for param in raw_params:
            if not isinstance(param, dict):
                raise ValueError(f"parameter in {mname} must be an object")
            pname = _validate_identifier(param.get("name"), "parameter")
            if pname in seen_params or pname == "host":
                raise ValueError(f"duplicate or reserved parameter name in {mname}: {pname}")
            seen_params.add(pname)
            ptype = param.get("type")
            if ptype != "Int64":
                raise ValueError(f"unsupported parameter type in {mname}: {ptype!r}")
            params.append(f"{pname} : {_TYPE_MAP[ptype]}")
        sigs.append(f"{mname}({'; '.join(params)}) : {_TYPE_MAP[ret_type]}")
    for sig in sorted(sigs):
        yield sig


def verify_bindings(doc, bridge):
    """Read the registered externs and their actual C++ prototypes independently."""
    if not isinstance(doc, str) or "\x00" in doc:
        raise ValueError("invalid API document")
    source = safe_read_text(Path(bridge))
    found: list[str] = []
    seen_symbols: set[str] = set()
    seen_names: set[str] = set()
    for symbol, name in re.findall(r'addExtern<DAS_BIND_FUN\((\w+)\)>.*?"(\w+)"', source):
        if symbol in seen_symbols or name in seen_names:
            raise ValueError(f"duplicate extern binding: {symbol}/{name}")
        seen_symbols.add(symbol)
        seen_names.add(name)
        proto = re.search(rf"\b(int32_t|void)\s+{re.escape(symbol)}\(([^)]*)\)", source)
        if proto is None:
            raise ValueError(f"missing C++ prototype for extern {symbol}")
        ret, raw_params = proto.groups()
        parts = [p.strip() for p in raw_params.split(",") if p.strip()]
        if not parts or parts[0] != "Invocation& frame":
            raise ValueError(symbol)
        args = ["var host : HostState"]
        for param in parts[1:]:
            match = re.fullmatch(r"int32_t\s+(\w+)", param)
            if match is None:
                raise ValueError(f"unsupported C++ parameter in {symbol}: {param}")
            args.append(f"{match.group(1)} : int")
        found.append(f"{name}({'; '.join(args)}) : {ret.replace('int32_t', 'int')}")
    doc_sigs = re.findall(r"^- `([^`]+)`$", doc, re.M)
    if len(found) != 3 or len(doc_sigs) != len(set(doc_sigs)) or sorted(found) != sorted(doc_sigs):
        raise ValueError("public bridge signature mismatch")


def generate(schema):
    host = _validate_host_schema(schema)
    fields = host["properties"]
    seen_field_names: set[str] = set()
    seen_field_ids: set[int] = set()
    exported_items: list[tuple[int, str]] = []
    for prop in fields:
        if not isinstance(prop, dict):
            raise ValueError("property entry must be an object")
        pname = _validate_identifier(prop.get("name"), "property")
        if pname in seen_field_names:
            raise ValueError(f"duplicate property name: {pname}")
        seen_field_names.add(pname)
        field_id = _parse_stable_field_id(prop.get("stableFieldId"))
        if field_id in seen_field_ids:
            raise ValueError(f"duplicate stableFieldId: {field_id}")
        seen_field_ids.add(field_id)
        flags = prop.get("flags")
        if not isinstance(flags, list) or not all(isinstance(f, str) for f in flags):
            raise ValueError(f"property {pname} flags must be a list of strings")
        if "Export" in flags:
            ptype = prop.get("type")
            if ptype is not None and ptype != "Int64":
                raise ValueError(f"unsupported exported property type for {pname}: {ptype!r}")
            exported_items.append((field_id, pname))
    if not exported_items:
        raise ValueError("no exported fields in host schema")
    exported_items.sort(key=lambda item: (item[0], item[1]))
    exported = [f"{pname} (field {field_id}, int)" for field_id, pname in exported_items]
    sigs = list(signatures(schema))
    text = "# Local gameplay API\n\n" + "\n".join(f"- `{sig}`" for sig in sigs)
    text += "\n\nObserved fields available to scripts — " + ", ".join(exported)
    text += """

The score bundle accepts one exported hit rule in res://patch/game.das.
Use the gen2 form below, replacing the decimal multiplier with an integer
from 0 to 999. No unsafe code, globals, additional imports or macros.
The host also exposes owner_score for the scene attribute. This restricted
rule reads the script field instead. The optional res://patch/game.json
sets a unit delta using {"delta":1} with an integer from 0 to 100.

Use res://patch/hud.rml with this exact score binding and button.
<rml><body><span id="score">{{score}}</span><button id="hit">Hit</button></body></rml>
In res://patch/hud.rcss use #hit { left: 0px; } with a decimal offset.
The button is 8 by 6 pixels at y=8. The label is a score bar in the
offscreen preview. Submit a replacement rule at a fixed tick boundary.
"""
    for factor in (1, 2, 7):
        text += f"""
```das
options gen2
require nova_host
[export]
def hit(var host : HostState; delta : int) : int {{
    let score = read_field(host, 7) + delta * {factor}
    write_field(host, 7, score)
    return score
}}
```
"""
    return text


def main(argv: list[str] | None = None) -> int:
    args = sys.argv[1:] if argv is None else argv
    if len(args) != 2:
        raise ValueError("usage: generate_api.py <schema.json> <output.md>")
    schema = parse_json_strict(safe_read_text(args[0]), expect_object=True)
    safe_write_bytes(args[1], generate(schema).encode("utf-8"))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
