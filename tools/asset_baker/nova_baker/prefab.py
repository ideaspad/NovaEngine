"""Versioned Prefab field table and stable-ID override resolution."""
import math
import re
import struct

from .registry import CookError, document, guid

HEADER = struct.Struct("<4sQII")
FIELD = struct.Struct("<QBBI")


def _scalar(value):
    if type(value) is bool:
        return 1, bytes([value])
    if type(value) is int and -(1 << 63) <= value < (1 << 63):
        return 2, struct.pack("<q", value)
    if type(value) is float and math.isfinite(value):
        return 3, struct.pack("<d", value)
    if type(value) is str:
        return 4, value.encode("utf-8")
    raise CookError("invalid_prefab_value", valueType=type(value).__name__)


def _fields(values):
    if not isinstance(values, dict) or len(values) > 4096:
        raise CookError("invalid_fields")
    for key, value in values.items():
        if not isinstance(key, str) or not re.fullmatch("[1-9][0-9]{0,19}", key) or int(key) >= 1 << 64:
            raise CookError("invalid_field_id", stableFieldId=key)
        _scalar(value)
    return values


def resolve(base, overrides):
    """Reapply the complete patch to the given base. Never mutate either input."""
    version = base.get("version")
    if type(version) is not int or not 1 <= version <= 0xffffffff:
        raise CookError("invalid_prefab_version")
    fields = _fields(base.get("fields"))
    patch = _fields(overrides)
    conflicts = []
    for key in sorted(patch, key=int):
        if key not in fields:
            conflicts.append({"stableFieldId": key, "reason": "removed"})
        elif type(fields[key]) is not type(patch[key]):
            conflicts.append({"stableFieldId": key, "reason": "type_changed"})
    if conflicts:
        raise CookError("prefab_conflict", baseVersion=version, conflicts=conflicts)
    return {"version": version, "fields": fields | patch, "overrides": patch.copy()}


def prefab(asset, assets, outputs):
    obj = document(asset.data, asset.name)
    base_id = 0
    if "base" in obj:
        key = guid(obj["base"])
        if set(obj) != {"base", "overrides"} or key not in asset.deps or assets[key].kind != "Prefab":
            raise CookError("invalid_prefab_base", path=asset.name, base=key)
        base_id = int(key, 16)
        base = decode(outputs[key])
        try:
            resolved = resolve(base, obj["overrides"])
        except CookError as exc:
            raise CookError(**exc.diagnostic, path=asset.name, base=key) from exc
    else:
        if set(obj) != {"version", "fields"}:
            raise CookError("invalid_prefab", path=asset.name)
        resolved = resolve(obj, {})
    fields = resolved["fields"]
    result = bytearray(HEADER.pack(b"NPF1", base_id, resolved["version"], len(fields)))
    for key in sorted(fields, key=int):
        tag, value = _scalar(fields[key])
        result.extend(FIELD.pack(int(key), tag, int(key in resolved["overrides"]), len(value)))
        result.extend(value)
    return bytes(result)


def decode(data):
    magic, base, version, count = HEADER.unpack_from(data)
    if magic != b"NPF1":
        raise CookError("invalid_prefab_binary")
    fields, overrides = {}, {}
    pos = HEADER.size
    for _ in range(count):
        key, tag, patched, size = FIELD.unpack_from(data, pos)
        pos += FIELD.size
        raw = data[pos:pos+size]
        value = raw.decode("utf-8") if tag == 4 else struct.unpack({1: "<?", 2: "<q", 3: "<d"}[tag], raw)[0]
        fields[str(key)] = value
        if patched:
            overrides[str(key)] = value
        pos += size
    return {"base": base, "version": version, "fields": fields, "overrides": overrides}
