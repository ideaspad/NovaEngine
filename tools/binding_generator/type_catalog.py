"""Read REF field declarations and validate source values without any build tools."""
from copy import deepcopy
from dataclasses import dataclass
from decimal import Decimal, InvalidOperation
from hashlib import sha256
import json
import re
import struct


class CatalogError(ValueError):
    def __init__(self, code, path, stable_id=None):
        self.code, self.path, self.stable_id = code, path, stable_id
        super().__init__(f"{path}: {code}" + (f" (field {stable_id})" if stable_id else ""))


@dataclass(frozen=True)
class FieldValue:
    stable_id: str
    name: str
    source_name: str | None
    value: object
    runtime: object
    supplied: bool


def _object(data, path):
    def unique(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise CatalogError("duplicate_key", f"{path}.{key}")
            result[key] = value
        return result

    def invalid(_):
        raise CatalogError("invalid_number", path)

    try:
        if not isinstance(data, bytes):
            raise CatalogError("expected_utf8_bytes", path)
        parsed = json.loads(data.decode("utf-8"), object_pairs_hook=unique, parse_constant=invalid,
                            parse_float=Decimal)
        if not isinstance(parsed, dict):
            raise CatalogError("expected_object", path)
        return parsed
    except CatalogError:
        raise
    except (InvalidOperation, ValueError, RecursionError) as exc:
        raise CatalogError("invalid_json", path) from exc


def _guid(value):
    return isinstance(value, str) and re.fullmatch("[0-9a-f]{16}", value) and value != "0" * 16


def _id(value):
    return (isinstance(value, str) and re.fullmatch("[1-9][0-9]{0,19}", value)
            and int(value) < 2**64)


def _reference(value, field, path):
    if (not isinstance(value, dict) or value.keys() - {"key", "guid", "localId"}
            or ("key" in value) == ("guid" in value)
            or ("guid" in value and not _guid(value["guid"]))
            or ("localId" in value and not _id(value["localId"]))
            or ("key" in value and (not isinstance(value["key"], str)
                or not value["key"].strip() or not value["key"].isprintable()))):
        raise CatalogError("invalid_reference", path, field["stableId"])
    # Resource discovery, graph identity and target kind are checked by the
    # owning asset reader. Here the reference is still a structured value.
    return dict(value)


# The lightweight reader ships without the LIB generator. Check the rounding
# interval in exact decimal, including midpoints that first round to binary64.
def _binary32(value):
    magnitude = Decimal(value).copy_abs()
    if not magnitude:
        return 0.0
    if magnitude <= 2**-150 or magnitude >= 2**128 - 2**103:
        raise OverflowError

    def binary(bits):
        return struct.unpack("<f", struct.pack("<I", bits))[0]

    maximum = 0x7f7fffff
    approx = min(float(magnitude), binary(maximum))
    bits = struct.unpack("<I", struct.pack("<f", approx))[0]
    rounded = binary(bits)
    step = 1 if magnitude > rounded else -1
    if bits < maximum or step < 0:
        neighbor = binary(bits + step)
        midpoint = (rounded + neighbor) / 2
        if (magnitude == midpoint and bits % 2) or (magnitude > midpoint if step > 0 else magnitude < midpoint):
            rounded = neighbor
    return -rounded if value < 0 else rounded


INTEGER_BOUNDS = {"int32": (-2**31, 2**31 - 1), "uint32": (0, 2**32 - 1)}


def _number(text, kind):
    if text is None:
        return None
    if not isinstance(text, str) or not re.fullmatch(r"-?(?:0|[1-9][0-9]*)(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?", text):
        raise ValueError("invalid numeric text")
    if kind == "float32":
        number = Decimal(text)
        _binary32(number)
        return number
    number = int(text)
    low, high = INTEGER_BOUNDS[kind]
    if not low <= number <= high:
        raise ValueError("integer outside type range")
    return number


def _convert(field, value, path):
    kind, fid = field["type"], field["stableId"]
    if kind == "Texture":
        return _reference(value, field, path)
    if type(value) is not int and not (kind == "float32" and type(value) is Decimal and value.is_finite()):
        raise CatalogError("invalid_field_value", path, fid)
    low, high = INTEGER_BOUNDS.get(kind, (None, None))
    if field["minimumText"] is not None:
        low = Decimal(field["minimumText"])
    if field["maximumText"] is not None:
        high = Decimal(field["maximumText"])
    if (low is not None and value < low) or (high is not None and value > high):
        raise CatalogError("field_out_of_range", path, fid)
    try:
        return _binary32(value) if kind == "float32" else value
    except OverflowError as exc:
        raise CatalogError("field_out_of_range", path, fid) from exc


def _check_field(field, development):
    keys = {"name", "member", "stableId", "type", "unit", "finite", "referenceType", "development",
            "required", "aliases", "permissions", "minimumText", "maximumText", "defaultText"}
    if not isinstance(field, dict) or field.keys() != keys:
        raise ValueError("unexpected field layout")
    kind = field["type"]
    if (kind not in ("Texture", "int32", "uint32", "float32") or not _id(field["stableId"])
            or field["finite"] is not (kind == "float32")
            or field["referenceType"] != ("Texture" if kind == "Texture" else None)
            or type(field["required"]) is not bool or type(field["development"]) is not bool
            or not isinstance(field["aliases"], list) or not isinstance(field["permissions"], list)
            or not isinstance(field["unit"], str) or not field["unit"].strip()
            or not isinstance(field["member"], str) or not field["member"]):
        raise ValueError("invalid field")
    permissions = set(field["permissions"])
    if (len(permissions) != len(field["permissions"]) or
            not permissions <= {"read", "create", "update", "prefab", "inspect", "write"}
            or (not development and (field["development"] or permissions & {"write", "inspect"}))):
        raise ValueError("invalid field permissions")
    if field["development"]:
        if permissions != {"inspect"} or kind != "uint32" or field["required"] or field["defaultText"] is not None:
            raise ValueError("invalid development counter")
    elif (not {"create", "read"} <= permissions or field["required"] != (field["defaultText"] is None)
          or ("write" in permissions and not {"inspect", "update"} <= permissions)):
        raise ValueError("invalid field input")
    if kind == "Texture" and not field["required"]:
        raise ValueError("texture must be required")
    low, high, default = [_number(field[key], kind) for key in ("minimumText", "maximumText", "defaultText")]
    if low is not None and high is not None and low > high:
        raise ValueError("inverted range")
    if default is not None:
        _convert(field, default, field["name"])


class Catalog:
    """An in-memory index built once from a pinned declaration snapshot."""

    @classmethod
    def from_bytes(cls, data: bytes, *, digest: str, version: int, development=False):
        if not isinstance(data, bytes) or sha256(data).hexdigest() != digest:
            raise CatalogError("catalog_digest_mismatch", "types.json")
        root = _object(data, "types.json")
        if (type(root.get("schemaVersion")) is not int or root["schemaVersion"] != 1
                or type(version) is not int or not 0 < version < 2**32
                or type(root.get("version")) is not int or root["version"] != version):
            raise CatalogError("catalog_version_mismatch", "types.json")
        if type(development) is not bool or root.get("development") is not development:
            raise CatalogError("catalog_profile_mismatch", "types.json")
        try:
            return cls(root, digest)
        except (KeyError, ValueError, TypeError, InvalidOperation, OverflowError) as exc:
            raise CatalogError("invalid_catalog", "types.json") from exc

    def __init__(self, root, digest):
        self.digest, self.version = digest, root["version"]
        self.development = root["development"]
        self._types, self._fields, guids = {}, {}, set()
        if (root.keys() != {"schemaVersion", "version", "development", "types"}
                or not isinstance(root["types"], list) or not root["types"]):
            raise ValueError("missing types")
        for item in root["types"]:
            name, guid = item["name"], item["guid"]
            keys = {"name", "guid", "origin", "provider", "retiredIds", "fields"}
            if item["origin"] == "managed":
                keys.update(("managedType", "isValueType"))
                if (type(item["isValueType"]) is not bool or not isinstance(item["managedType"], str)
                        or not item["managedType"]):
                    raise ValueError("invalid managed type")
            if item.keys() != keys:
                raise ValueError("unexpected declaration layout")
            if (not _guid(guid) or not re.fullmatch("[A-Za-z][A-Za-z0-9_]*", name)
                    or guid in guids or name in self._types or item["origin"] not in ("native", "managed")
                    or not isinstance(item["provider"], str) or not item["provider"]
                    or not isinstance(item["fields"], list) or not item["fields"]):
                raise ValueError("ambiguous type")
            guids.add(guid)
            self._types[name] = item
            by_name = self._fields[name] = {}
            retired = item["retiredIds"]
            ids = set(retired)
            if not isinstance(retired, list) or len(ids) != len(retired) or not all(_id(i) for i in ids):
                raise ValueError("invalid retirement")
            for field in item["fields"]:
                _check_field(field, self.development)
                if field["stableId"] in ids:
                    raise ValueError("ambiguous field ID")
                ids.add(field["stableId"])
                for key in [field["name"], *field["aliases"]]:
                    if not re.fullmatch("[A-Za-z][A-Za-z0-9_]*", key) or key in by_name:
                        raise ValueError("ambiguous field name")
                    by_name[key] = field

    def _type(self, name):
        if not isinstance(name, str) or name not in self._types:
            raise CatalogError("unknown_type", str(name))
        return self._types[name]

    def describe(self, type_name):
        return deepcopy(self._type(type_name))

    def _lookup(self, type_name, field_name, permission, path):
        self._type(type_name)
        field = self._fields[type_name].get(field_name)
        if field is None:
            raise CatalogError("unknown_field", path)
        if permission not in field["permissions"]:
            raise CatalogError("permission_denied", path, field["stableId"])
        return field

    def field(self, type_name, field_name, *, permission="prefab"):
        return deepcopy(self._lookup(type_name, field_name, permission, f"{type_name}.{field_name}"))

    def complete(self, type_name, prefix="", *, permission="prefab"):
        """Suggest the current name exactly once, including for a historical prefix."""
        return [deepcopy(f) for f in self._type(type_name)["fields"]
                if permission in f["permissions"] and any(n.startswith(prefix) for n in [f["name"], *f["aliases"]])]

    def read_fields(self, type_name, raw: bytes, *, path="fields", partial=False):
        return self.validate_fields(type_name, _object(raw, path), path=path, partial=partial)

    def validate_fields(self, type_name, fields, *, path="fields", partial=False):
        """Validate one source layer. Partial layers never introduce missing defaults."""
        item = self._type(type_name)
        if not isinstance(fields, dict):
            raise CatalogError("expected_object", path)
        values = {}
        for name, value in fields.items():
            at = f"{path}.{name}"
            field = self._lookup(type_name, name, "prefab", at)
            fid = field["stableId"]
            if fid in values:
                raise CatalogError("duplicate_field", at, fid)
            runtime = _convert(field, value, at)
            values[fid] = FieldValue(fid, field["name"], name, deepcopy(value), runtime, True)
        if not partial:
            for field in item["fields"]:
                fid = field["stableId"]
                if fid in values or "prefab" not in field["permissions"]:
                    continue
                at = f"{path}.{field['name']}"
                if field["required"]:
                    raise CatalogError("missing_field", at, fid)
                value = _number(field["defaultText"], field["type"])
                values[fid] = FieldValue(fid, field["name"], None, value, _convert(field, value, at), False)
        return values
