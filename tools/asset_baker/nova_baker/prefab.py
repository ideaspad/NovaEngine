"""Versioned Prefab field table and stable-ID override resolution."""
import math
import re
import struct

from .registry import CookError, document, guid

HEADER = struct.Struct("<4sQII")
FIELD = struct.Struct("<QBBI")
MAX_FIELDS = 4096


def _scalar(value):
    if type(value) is bool:
        return 1, bytes([value])
    if type(value) is int and -(1 << 63) <= value < (1 << 63):
        return 2, struct.pack("<q", value)
    if type(value) is float and math.isfinite(value):
        return 3, struct.pack("<d", 0.0 if value == 0.0 else value)
    if type(value) is str:
        if "\x00" in value:
            raise CookError("invalid_prefab_value", valueType="str", reason="nul")
        try:
            encoded = value.encode("utf-8")
        except UnicodeEncodeError as exc:
            raise CookError("invalid_prefab_value", valueType="str", reason=str(exc)) from exc
        if len(encoded) > 0xFFFFFFFF:
            raise CookError("invalid_prefab_value", valueType="str", reason="too_large")
        return 4, encoded
    raise CookError("invalid_prefab_value", valueType=type(value).__name__)


def _fields(values):
    if not isinstance(values, dict) or len(values) > MAX_FIELDS:
        raise CookError("invalid_fields")
    for key, value in values.items():
        if not isinstance(key, str) or not re.fullmatch("[1-9][0-9]{0,19}", key) or int(key) >= 1 << 64:
            raise CookError("invalid_field_id", stableFieldId=key)
        _scalar(value)
    return values


def resolve(base, overrides):
    """Reapply the complete patch to the given base. Never mutate either input."""
    if not isinstance(base, dict):
        raise CookError("invalid_prefab")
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
        if key == asset.id:
            raise CookError("prefab_cycle", path=asset.name, base=key)
        if (set(obj) != {"base", "overrides"} or key not in asset.deps
                or key not in assets or assets[key].kind != "Prefab" or key not in outputs):
            raise CookError("invalid_prefab_base", path=asset.name, base=key)
        base_id = int(key, 16)
        base = decode(outputs[key])
        try:
            resolved = resolve(base, obj["overrides"])
        except CookError as exc:
            diag = dict(exc.diagnostic)
            diag["path"] = asset.name
            diag["base"] = key
            raise CookError(**diag) from exc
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
    if not isinstance(data, (bytes, bytearray, memoryview)) or len(data) < HEADER.size:
        raise CookError("invalid_prefab_binary")
    magic, base, version, count = HEADER.unpack_from(data)
    if magic != b"NPF1" or not 1 <= version <= 0xFFFFFFFF or count > MAX_FIELDS:
        raise CookError("invalid_prefab_binary")
    fields, overrides = {}, {}
    pos = HEADER.size
    prev_key = 0
    for _ in range(count):
        if pos + FIELD.size > len(data):
            raise CookError("invalid_prefab_binary")
        key, tag, patched, size = FIELD.unpack_from(data, pos)
        pos += FIELD.size
        if key == 0 or key <= prev_key or tag not in (1, 2, 3, 4) or patched not in (0, 1):
            raise CookError("invalid_prefab_binary")
        prev_key = key
        if size > len(data) - pos:
            raise CookError("invalid_prefab_binary")
        raw = bytes(data[pos:pos + size])
        pos += size
        if tag == 1:
            if size != 1 or raw[0] not in (0, 1):
                raise CookError("invalid_prefab_binary")
            value = bool(raw[0])
        elif tag == 2:
            if size != 8:
                raise CookError("invalid_prefab_binary")
            value = struct.unpack("<q", raw)[0]
        elif tag == 3:
            if size != 8:
                raise CookError("invalid_prefab_binary")
            value = struct.unpack("<d", raw)[0]
            if not math.isfinite(value):
                raise CookError("invalid_prefab_binary")
        else:
            try:
                value = raw.decode("utf-8")
            except UnicodeDecodeError as exc:
                raise CookError("invalid_prefab_binary") from exc
            if "\x00" in value:
                raise CookError("invalid_prefab_binary")
        fields[str(key)] = value
        if patched:
            overrides[str(key)] = value
    if pos != len(data):
        raise CookError("invalid_prefab_binary")
    return {"base": base, "version": version, "fields": fields, "overrides": overrides}
