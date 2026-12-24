#!/usr/bin/env python3
"""Canonical api_schema.json exporter for NovaEngine reflection metadata.

Normalizes an exported/fixture schema into a deterministic representation:
  * strips non-semantic metadata (paths, timestamps, host/compiler fields);
  * sorts enums/types/properties/methods/flags and normalizes identifiers;
  * emits stable JSON bytes and a SHA-256 digest independent of file location
    and generation time.
"""

from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import hashlib
import json
import math
import re
from pathlib import Path

SCHEMA_VERSION = 1
ABI_MAJOR = 1
ABI_MINOR = 0

FLAG_ORDER = [
    "Readable",
    "Writable",
    "Export",
    "Observe",
    "Transient",
    "Save",
    "Replicated",
    "Animatable",
]
VALID_FLAGS = set(FLAG_ORDER)
KNOWN_VARIANT_TYPES = {
    "Bool",
    "Int64",
    "Float64",
    "Vec2",
    "Vec3",
    "Vec4",
    "Quat",
    "Color",
    "Rect2",
    "EntityHandle",
    "AssetHandle",
    "StringName",
    "String",
    "Array",
    "Dictionary",
    "Callable",
}

INTEGER_PATTERN = re.compile(r"^[+-]?[0-9]+$")


class SchemaError(ValueError):
    """Raised when a schema is structurally invalid or uses unmapped types."""


def require_object(value, context):
    if not isinstance(value, dict):
        raise SchemaError(f"{context}: expected object")
    return value


def require_list(value, context):
    if not isinstance(value, list):
        raise SchemaError(f"{context}: expected array")
    return value


def require_str(value, context):
    if not isinstance(value, str):
        raise SchemaError(f"{context}: expected string")
    return value


def require_bool(value, context):
    if not isinstance(value, bool):
        raise SchemaError(f"{context}: expected boolean")
    return value


MIN_INT64 = -(1 << 63)
MAX_INT64 = (1 << 63) - 1
MAX_UINT64 = (1 << 64) - 1


def parse_int(value, context, allow_negative=True, min_value=None, max_value=None):
    if isinstance(value, bool):
        raise SchemaError(f"{context}: expected integer, got boolean")
    if isinstance(value, int):
        result = value
    elif isinstance(value, str) and INTEGER_PATTERN.match(value):
        result = int(value, 10)
    else:
        raise SchemaError(f"{context}: expected integer or decimal string")
    if not allow_negative and result < 0:
        raise SchemaError(f"{context}: negative value {result} is not allowed")
    if min_value is not None and result < min_value:
        raise SchemaError(f"{context}: integer {result} below minimum {min_value}")
    if max_value is not None and result > max_value:
        raise SchemaError(f"{context}: integer {result} exceeds maximum {max_value}")
    return result


def parse_id(value, context, allow_zero=False):
    result = parse_int(value, context, allow_negative=False, max_value=MAX_UINT64)
    if result == 0 and not allow_zero:
        raise SchemaError(f"{context}: identifier must be non-zero")
    return str(result)


def normalize_default(default, context):
    if default is None:
        return None
    obj = require_object(default, context)
    type_name = require_str(obj.get("type"), f"{context} default.type")
    raw_value = obj.get("value")
    if type_name == "Nil":
        normalized_value = None
    elif type_name == "Bool":
        normalized_value = require_bool(raw_value, f"{context} default.value")
    elif type_name == "Int64":
        normalized_value = str(
            parse_int(raw_value, f"{context} default.value", min_value=MIN_INT64, max_value=MAX_INT64)
        )
    elif type_name == "Float64":
        if isinstance(raw_value, bool) or not isinstance(raw_value, (int, float)):
            raise SchemaError(f"{context} default.value: expected number")
        val = float(raw_value)
        if not math.isfinite(val):
            raise SchemaError(f"{context} default.value: non-finite float")
        normalized_value = 0.0 if val == 0.0 else val
    elif type_name in ("String", "StringName"):
        normalized_value = require_str(raw_value, f"{context} default.value")
    elif type_name in ("Vec2", "Vec3", "Vec4", "Quat", "Color", "Rect2"):
        expected = 2 if type_name == "Vec2" else (3 if type_name == "Vec3" else 4)
        values = require_list(raw_value, f"{context} default.value")
        if len(values) != expected:
            raise SchemaError(f"{context} default.value: expected {expected} components")
        normalized_value = []
        for index, component in enumerate(values):
            if isinstance(component, bool) or not isinstance(component, (int, float)):
                raise SchemaError(f"{context} default.value[{index}]: expected number")
            val = float(component)
            if not math.isfinite(val):
                raise SchemaError(f"{context} default.value[{index}]: non-finite float")
            normalized_value.append(0.0 if val == 0.0 else val)
    elif type_name == "EntityHandle":
        handle = require_object(raw_value, f"{context} default.value")
        normalized_value = {
            "index": parse_int(handle.get("index", 0), f"{context} default.value.index", allow_negative=False),
            "generation": parse_int(
                handle.get("generation", 0), f"{context} default.value.generation", allow_negative=False
            ),
        }
    elif type_name == "AssetHandle":
        normalized_value = str(
            parse_int(raw_value, f"{context} default.value", allow_negative=False, max_value=MAX_UINT64)
        )
    elif type_name == "Callable":
        callable_obj = require_object(raw_value, f"{context} default.value")
        target = require_object(callable_obj.get("target"), f"{context} default.value.target")
        normalized_value = {
            "target": {
                "worldKey": str(
                    parse_int(target.get("worldKey", 0), f"{context} default.value.target.worldKey", allow_negative=False)
                ),
                "index": parse_int(
                    target.get("index", 0), f"{context} default.value.target.index", allow_negative=False
                ),
                "generation": parse_int(
                    target.get("generation", 0), f"{context} default.value.target.generation", allow_negative=False
                ),
            },
            "methodId": parse_int(
                callable_obj.get("methodId", 0), f"{context} default.value.methodId", allow_negative=False
            ),
            "scriptSlot": parse_int(
                callable_obj.get("scriptSlot", 0), f"{context} default.value.scriptSlot", allow_negative=False
            ),
        }
    else:
        normalized_value = raw_value
    return {"type": type_name, "value": normalized_value}


def normalize_parameters(raw_parameters, context, enum_values_by_guid=None):
    parameters = []
    names = set()
    seen_default = False
    for index, raw in enumerate(require_list(raw_parameters, context)):
        param_context = f"{context} parameter[{index}]"
        obj = require_object(raw, param_context)
        name = require_str(obj.get("name"), f"{param_context}.name")
        if name == "":
            raise SchemaError(f"{param_context}.name: empty parameter name")
        if name in names:
            raise SchemaError(f"{param_context}.name: duplicate parameter name '{name}'")
        names.add(name)
        type_name = require_str(obj.get("type"), f"{context} parameter '{name}' type")
        if type_name == "Nil":
            raise SchemaError(f"{context} parameter '{name}': parameter type cannot be Nil")
        exact_guid = parse_id(obj.get("exactTypeGuid", "0"), f"{context} parameter '{name}' exactTypeGuid", allow_zero=True)
        enum_guid = parse_id(obj.get("enumTypeGuid", "0"), f"{context} parameter '{name}' enumTypeGuid", allow_zero=True)
        if enum_guid != "0":
            if type_name in KNOWN_VARIANT_TYPES and type_name != "Int64":
                raise SchemaError(f"{context} parameter '{name}': enum parameter must use Int64")
            if type_name == "Int64" and enum_values_by_guid is not None and enum_guid not in enum_values_by_guid:
                raise SchemaError(f"unknown enum guid '{enum_guid}' at {context} parameter '{name}'")
        mutable_ref = require_bool(obj.get("mutableRef", False), f"{context} parameter '{name}' mutableRef")
        has_default = require_bool(obj.get("hasDefault", False), f"{context} parameter '{name}' hasDefault")
        default_value = normalize_default(
            obj.get("defaultValue"), f"{context} parameter '{name}'"
        )
        if has_default:
            if default_value is None:
                raise SchemaError(f"{context} parameter '{name}': hasDefault requires defaultValue")
            if default_value["type"] != type_name:
                raise SchemaError(
                    f"{context} parameter '{name}': default type '{default_value['type']}' "
                    f"does not match parameter type '{type_name}'"
                )
            if enum_guid != "0" and enum_values_by_guid is not None:
                if default_value["value"] not in enum_values_by_guid[enum_guid]:
                    raise SchemaError(
                        f"{context} parameter '{name}': invalid enum default value '{default_value['value']}'"
                    )
        else:
            if default_value is not None:
                raise SchemaError(f"{context} parameter '{name}': defaultValue present without hasDefault")
        if seen_default and not has_default:
            raise SchemaError(f"{context} parameter '{name}': non-trailing default parameter")
        if has_default:
            seen_default = True
        parameters.append(
            {
                "name": name,
                "type": type_name,
                "exactTypeGuid": exact_guid,
                "enumTypeGuid": enum_guid,
                "mutableRef": mutable_ref,
                "hasDefault": has_default,
                "defaultValue": default_value,
            }
        )
    return parameters


def _required_param_count(method):
    for index, param in enumerate(method["parameters"]):
        if param["hasDefault"]:
            return index
    return len(method["parameters"])


def _method_signatures_conflict(left, right):
    if left["name"] != right["name"]:
        return False
    left_count = len(left["parameters"])
    right_count = len(right["parameters"])
    min_overlap = max(_required_param_count(left), _required_param_count(right))
    max_overlap = min(left_count, right_count)
    if min_overlap > max_overlap:
        return False
    for index in range(min_overlap):
        if left["parameters"][index]["type"] != right["parameters"][index]["type"]:
            return False
    return True


def method_sort_key(method):
    return (
        method["name"],
        tuple(parameter["type"] for parameter in method["parameters"]),
        len(method["parameters"]),
        method["returnType"],
        int(method["returnTypeGuid"]),
        tuple(int(parameter["exactTypeGuid"]) for parameter in method["parameters"]),
        tuple(int(parameter["enumTypeGuid"]) for parameter in method["parameters"]),
    )


def canonicalize(raw):
    """Return the canonical schema dict; raises SchemaError on invalid input."""
    root = require_object(raw, "schema")
    abi_raw = root.get("abi", {"major": ABI_MAJOR, "minor": ABI_MINOR})
    abi_obj = require_object(abi_raw, "abi")
    abi_major = parse_int(abi_obj.get("major", ABI_MAJOR), "abi.major", allow_negative=False)
    abi_minor = parse_int(abi_obj.get("minor", ABI_MINOR), "abi.minor", allow_negative=False)
    schema_version = parse_int(root.get("schemaVersion", SCHEMA_VERSION), "schemaVersion", allow_negative=False)
    if schema_version == 0:
        raise SchemaError("schemaVersion: must be non-zero")

    enums = []
    enum_guids = set()
    enum_names = set()
    enum_values_by_guid = {}
    for enum_index, raw_enum in enumerate(require_list(root.get("enums", []), "enums")):
        enum_context = f"enums[{enum_index}]"
        enum_obj = require_object(raw_enum, enum_context)
        guid = parse_id(enum_obj.get("guid"), f"{enum_context}.guid")
        name = require_str(enum_obj.get("name"), f"{enum_context}.name")
        if name == "":
            raise SchemaError(f"{enum_context}.name: empty enum name")
        if guid in enum_guids:
            raise SchemaError(f"duplicate enum guid '{guid}'")
        if name in enum_names:
            raise SchemaError(f"duplicate enum name '{name}'")
        enum_guids.add(guid)
        enum_names.add(name)
        values = []
        value_names = set()
        value_numbers = set()
        for value_index, raw_value in enumerate(require_list(enum_obj.get("values", []), f"{enum_context}.values")):
            value_context = f"{enum_context}.values[{value_index}]"
            value_obj = require_object(raw_value, value_context)
            value_name = require_str(value_obj.get("name"), f"{value_context}.name")
            if value_name == "":
                raise SchemaError(f"{value_context}.name: empty enum value name")
            value_number = parse_int(
                value_obj.get("value"),
                f"enum '{name}' value '{value_name}'",
                min_value=MIN_INT64,
                max_value=MAX_INT64,
            )
            if value_name in value_names:
                raise SchemaError(f"enum '{name}': duplicate value name '{value_name}'")
            if value_number in value_numbers:
                raise SchemaError(f"enum '{name}': duplicate numeric value {value_number}")
            value_names.add(value_name)
            value_numbers.add(value_number)
            values.append({"name": value_name, "value": str(value_number)})
        if not values:
            raise SchemaError(f"enum '{name}': at least one value is required")
        values.sort(key=lambda item: (int(item["value"]), item["name"]))
        enum_values_by_guid[guid] = {item["value"] for item in values}
        enums.append({"guid": guid, "name": name, "values": values})
    enums.sort(key=lambda item: (int(item["guid"]), item["name"]))

    types = []
    type_guids = set()
    type_names = set()
    for type_index, raw_type in enumerate(require_list(root.get("types", []), "types")):
        type_context = f"types[{type_index}]"
        type_obj = require_object(raw_type, type_context)
        guid = parse_id(type_obj.get("guid"), f"{type_context}.guid")
        name = require_str(type_obj.get("name"), f"{type_context}.name")
        if name == "":
            raise SchemaError(f"{type_context}.name: empty type name")
        if guid in type_guids or guid in enum_guids:
            raise SchemaError(f"duplicate type guid '{guid}'")
        if name in type_names or name in enum_names:
            raise SchemaError(f"duplicate type name '{name}'")
        type_guids.add(guid)
        type_names.add(name)
        type_context = f"type '{name}'"
        schema_type_version = parse_int(
            type_obj.get("schemaVersion", SCHEMA_VERSION), f"{type_context} schemaVersion", allow_negative=False
        )
        if schema_type_version == 0:
            raise SchemaError(f"{type_context} schemaVersion: must be non-zero")
        size = parse_int(type_obj.get("size", 0), f"{type_context} size", allow_negative=False)
        alignment = parse_int(type_obj.get("alignment", 0), f"{type_context} alignment", allow_negative=False)
        if alignment != 0 and (alignment & (alignment - 1)) != 0:
            raise SchemaError(f"{type_context} alignment: must be a power of two")
        trivially_relocatable = require_bool(
            type_obj.get("triviallyRelocatable", False), f"{type_context} triviallyRelocatable"
        )

        properties = []
        field_ids = set()
        property_names = set()
        for property_index, raw_property in enumerate(
            require_list(type_obj.get("properties", []), f"{type_context} properties")
        ):
            property_obj = require_object(raw_property, f"{type_context} properties[{property_index}]")
            property_name = require_str(property_obj.get("name"), f"{type_context} property name")
            if property_name == "":
                raise SchemaError(f"{type_context} properties[{property_index}]: empty property name")
            property_context = f"type '{name}' field '{property_name}'"
            stable_field_id = parse_id(property_obj.get("stableFieldId"), f"{property_context} stableFieldId")
            property_type = require_str(property_obj.get("type"), f"{property_context} type")
            if property_type == "Nil":
                raise SchemaError(f"{property_context}: property type cannot be Nil")
            exact_guid = parse_id(
                property_obj.get("exactTypeGuid", "0"), f"{property_context} exactTypeGuid", allow_zero=True
            )
            flags_raw = require_list(property_obj.get("flags", []), f"{property_context} flags")
            for flag in flags_raw:
                if not isinstance(flag, str) or flag not in VALID_FLAGS:
                    raise SchemaError(f"{property_context}: unknown property flag '{flag}'")
            flags = [flag for flag in FLAG_ORDER if flag in flags_raw]
            if "Transient" in flags and "Save" in flags:
                raise SchemaError(f"{property_context}: Transient+Save flags are forbidden")
            if "Animatable" in flags and "Writable" not in flags:
                raise SchemaError(f"{property_context}: Animatable property must be Writable")
            default_value = normalize_default(
                property_obj.get("defaultValue"), f"{property_context} default"
            )
            if default_value is None:
                raise SchemaError(f"{property_context}: defaultValue is required")
            if default_value["type"] != property_type:
                raise SchemaError(
                    f"{property_context}: default type '{default_value['type']}' does not match type '{property_type}'"
                )
            if stable_field_id in field_ids:
                raise SchemaError(f"type '{name}': duplicate stableFieldId '{stable_field_id}'")
            if property_name in property_names:
                raise SchemaError(f"type '{name}': duplicate property name '{property_name}'")
            field_ids.add(stable_field_id)
            property_names.add(property_name)
            properties.append(
                {
                    "stableFieldId": stable_field_id,
                    "name": property_name,
                    "type": property_type,
                    "exactTypeGuid": exact_guid,
                    "flags": flags,
                    "defaultValue": default_value,
                }
            )
        properties.sort(key=lambda item: int(item["stableFieldId"]))

        tombstones = []
        tombstone_set = set()
        for tb_index, raw_tb in enumerate(
            require_list(type_obj.get("tombstoneFieldIds", []), f"{type_context} tombstoneFieldIds")
        ):
            tb_id = parse_id(raw_tb, f"{type_context} tombstoneFieldIds[{tb_index}]", allow_zero=False)
            if tb_id in tombstone_set:
                raise SchemaError(f"type '{name}': duplicate tombstoneFieldId '{tb_id}'")
            if tb_id in field_ids:
                raise SchemaError(f"type '{name}': stableFieldId '{tb_id}' reuses tombstoned field ID")
            tombstone_set.add(tb_id)
            tombstones.append(tb_id)
        tombstones.sort(key=lambda item: int(item))

        methods = []
        for method_index, raw_method in enumerate(
            require_list(type_obj.get("methods", []), f"{type_context} methods")
        ):
            method_obj = require_object(raw_method, f"{type_context} methods[{method_index}]")
            method_name = require_str(method_obj.get("name"), f"{type_context} method name")
            if method_name == "":
                raise SchemaError(f"{type_context}: empty method name")
            method_context = f"type '{name}' method '{method_name}'"
            return_type = require_str(method_obj.get("returnType", "Nil"), f"{method_context} returnType")
            return_type_guid = parse_id(
                method_obj.get("returnTypeGuid", "0"), f"{method_context} returnTypeGuid", allow_zero=True
            )
            has_side_effects = require_bool(
                method_obj.get("hasSideEffects", True), f"{method_context} hasSideEffects"
            )
            parameters = normalize_parameters(
                method_obj.get("parameters", []), method_context, enum_values_by_guid
            )
            candidate_method = {
                "name": method_name,
                "returnType": return_type,
                "returnTypeGuid": return_type_guid,
                "hasSideEffects": has_side_effects,
                "parameters": parameters,
            }
            for existing in methods:
                if _method_signatures_conflict(existing, candidate_method):
                    raise SchemaError(f"{method_context}: duplicate/ambiguous method signature")
            methods.append(candidate_method)
        methods.sort(key=method_sort_key)

        signals = []
        signal_names = set()
        for signal_index, raw_signal in enumerate(
            require_list(type_obj.get("signals", []), f"{type_context} signals")
        ):
            signal_obj = require_object(raw_signal, f"{type_context} signals[{signal_index}]")
            signal_name = require_str(signal_obj.get("name"), f"{type_context} signal name")
            if signal_name == "":
                raise SchemaError(f"{type_context}: empty signal name")
            if signal_name in signal_names:
                raise SchemaError(f"type '{name}': duplicate signal name '{signal_name}'")
            signal_names.add(signal_name)
            signal_parameters = normalize_parameters(
                signal_obj.get("parameters", signal_obj.get("payloadFields", [])),
                f"type '{name}' signal '{signal_name}'",
                enum_values_by_guid,
            )
            signals.append({"name": signal_name, "parameters": signal_parameters})
        signals.sort(key=lambda item: item["name"])

        types.append(
            {
                "guid": guid,
                "name": name,
                "schemaVersion": schema_type_version,
                "size": size,
                "alignment": alignment,
                "triviallyRelocatable": trivially_relocatable,
                "properties": properties,
                "methods": methods,
                "signals": signals,
                "tombstoneFieldIds": tombstones,
            }
        )
    types.sort(key=lambda item: (int(item["guid"]), item["name"]))

    return {
        "schemaVersion": schema_version,
        "abi": {"major": abi_major, "minor": abi_minor},
        "enums": enums,
        "types": types,
    }


def check_schema_compatibility(baseline_raw, candidate_raw):
    """Validate candidate schema backwards-compatibility against baseline in canonical order.

    Returns a deterministic list of error strings (index 0 is always the first incompatible item).
    """
    baseline = canonicalize(baseline_raw)
    candidate = canonicalize(candidate_raw)
    errors = []

    if candidate["schemaVersion"] != baseline["schemaVersion"]:
        errors.append(
            f"schemaVersion mismatch: baseline={baseline['schemaVersion']} candidate={candidate['schemaVersion']}"
        )
    if candidate["abi"]["major"] != baseline["abi"]["major"]:
        errors.append(
            f"abi.major mismatch: baseline={baseline['abi']['major']} candidate={candidate['abi']['major']}"
        )
    if candidate["abi"]["minor"] < baseline["abi"]["minor"]:
        errors.append(
            f"abi.minor downgrade: baseline={baseline['abi']['minor']} candidate={candidate['abi']['minor']}"
        )

    cand_enums = {e["guid"]: e for e in candidate["enums"]}
    for base_enum in baseline["enums"]:
        cur_enum = cand_enums.get(base_enum["guid"])
        if cur_enum is None:
            errors.append(f"removed baseline enum '{base_enum['name']}' (guid={base_enum['guid']})")
            continue
        if cur_enum["name"] != base_enum["name"]:
            errors.append(
                f"renamed enum guid={base_enum['guid']} from '{base_enum['name']}' to '{cur_enum['name']}'"
            )
        cur_vals = {v["name"]: v["value"] for v in cur_enum["values"]}
        for bv in base_enum["values"]:
            if bv["name"] not in cur_vals:
                errors.append(f"removed enum value '{base_enum['name']}.{bv['name']}'")
            elif cur_vals[bv["name"]] != bv["value"]:
                errors.append(
                    f"renumbered enum value '{base_enum['name']}.{bv['name']}': "
                    f"{bv['value']} -> {cur_vals[bv['name']]}"
                )

    cand_types = {t["guid"]: t for t in candidate["types"]}
    for base_type in baseline["types"]:
        cur_type = cand_types.get(base_type["guid"])
        if cur_type is None:
            errors.append(f"removed baseline type '{base_type['name']}' (guid={base_type['guid']})")
            continue
        if cur_type["schemaVersion"] < base_type["schemaVersion"]:
            errors.append(
                f"type '{base_type['name']}' schemaVersion downgraded: "
                f"{base_type['schemaVersion']} -> {cur_type['schemaVersion']}"
            )
        if cur_type["name"] != base_type["name"]:
            errors.append(
                f"renamed type guid={base_type['guid']} from '{base_type['name']}' to '{cur_type['name']}'"
            )
        if cur_type["size"] != 0 and cur_type["alignment"] != 0 and (cur_type["size"] % cur_type["alignment"]) != 0:
            errors.append(
                f"type '{base_type['name']}' (guid={base_type['guid']}) size={cur_type['size']} "
                f"is not a multiple of alignment={cur_type['alignment']}"
            )
        if (
            cur_type["size"] != base_type["size"]
            or cur_type["alignment"] != base_type["alignment"]
            or cur_type["triviallyRelocatable"] != base_type["triviallyRelocatable"]
        ):
            errors.append(
                f"type '{base_type['name']}' (guid={base_type['guid']}) layout changed: "
                f"size={base_type['size']} alignment={base_type['alignment']} "
                f"triviallyRelocatable={base_type['triviallyRelocatable']} -> "
                f"size={cur_type['size']} alignment={cur_type['alignment']} "
                f"triviallyRelocatable={cur_type['triviallyRelocatable']}"
            )

        cur_props = {p["stableFieldId"]: p for p in cur_type["properties"]}
        for bp in base_type["properties"]:
            fid = bp["stableFieldId"]
            cp = cur_props.get(fid)
            if cp is None:
                errors.append(
                    f"removed required field '{base_type['name']}.{bp['name']}' "
                    f"(stableFieldId={fid}, flags={bp['flags']})"
                )
                continue
            if cp["type"] != bp["type"] or cp["exactTypeGuid"] != bp["exactTypeGuid"]:
                errors.append(
                    f"incompatible type change on '{base_type['name']}.{bp['name']}' "
                    f"(stableFieldId={fid}): {bp['type']}(exact={bp['exactTypeGuid']}) -> "
                    f"{cp['type']}(exact={cp['exactTypeGuid']})"
                )
            base_flags = set(bp["flags"])
            cur_flags = set(cp["flags"])
            # Same first-issue order as ClassDB::CheckCompatibilityDetailed.
            for required_flag in ("Save", "Observe", "Export", "Writable",
                                  "Readable", "Animatable", "Replicated"):
                if required_flag in base_flags and required_flag not in cur_flags:
                    errors.append(
                        f"field '{base_type['name']}.{bp['name']}' (stableFieldId={fid}) lost {required_flag} flag"
                    )

        cur_tombstones = set(cur_type["tombstoneFieldIds"])
        for tb_id in base_type["tombstoneFieldIds"]:
            if tb_id in cur_props:
                errors.append(
                    f"tombstoned field ID reused on type '{base_type['name']}' "
                    f"(stableFieldId={tb_id}, activeField='{cur_props[tb_id]['name']}')"
                )
            elif tb_id not in cur_tombstones:
                errors.append(
                    f"tombstoned field ID dropped on type '{base_type['name']}' (stableFieldId={tb_id})"
                )

        cur_methods = cur_type["methods"]
        for bm in base_type["methods"]:
            found = False
            for cm in cur_methods:
                if (
                    cm["name"] != bm["name"]
                    or cm["returnType"] != bm["returnType"]
                    or cm["returnTypeGuid"] != bm["returnTypeGuid"]
                ):
                    continue
                bparams = bm["parameters"]
                cparams = cm["parameters"]
                if len(cparams) < len(bparams):
                    continue
                ok = True
                for bp, cp in zip(bparams, cparams):
                    if (
                        cp["type"] != bp["type"]
                        or cp["exactTypeGuid"] != bp["exactTypeGuid"]
                        or cp["enumTypeGuid"] != bp["enumTypeGuid"]
                        or cp["mutableRef"] != bp["mutableRef"]
                        or (bp["hasDefault"] and not cp["hasDefault"])
                    ):
                        ok = False
                        break
                if ok and all(cp["hasDefault"] for cp in cparams[len(bparams):]):
                    found = True
                    break
            if not found:
                errors.append(f"removed or broke baseline method '{base_type['name']}.{bm['name']}'")

        cur_signals = {s["name"]: s for s in cur_type["signals"]}
        for bs in base_type["signals"]:
            cs = cur_signals.get(bs["name"])
            if cs is None or len(cs["parameters"]) < len(bs["parameters"]):
                errors.append(f"removed or broke baseline signal '{base_type['name']}.{bs['name']}'")
                continue
            for bf, cf in zip(bs["parameters"], cs["parameters"]):
                if (
                    cf["type"] != bf["type"]
                    or cf["exactTypeGuid"] != bf["exactTypeGuid"]
                    or cf["enumTypeGuid"] != bf["enumTypeGuid"]
                ):
                    errors.append(f"removed or broke baseline signal '{base_type['name']}.{bs['name']}'")
                    break

    return errors


def canonical_json(schema):
    """Serialize an already canonical schema (or canonicalize input first)."""
    canonical = canonicalize(schema)
    return json.dumps(canonical, indent=2, ensure_ascii=False) + "\n"


def canonical_digest(canonical_text):
    return hashlib.sha256(canonical_text.encode("utf-8")).hexdigest()


def load_json(path):
    try:
        return json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise SchemaError(f"cannot read schema '{path}': {exc}") from exc


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", required=True, type=Path, help="Raw schema JSON input")
    parser.add_argument("--output", required=True, type=Path, help="Canonical api_schema.json output")
    parser.add_argument("--digest-out", type=Path, default=None, help="Optional file receiving the SHA-256 digest")
    args = parser.parse_args(argv)
    try:
        canonical = canonicalize(load_json(args.input))
        text = json.dumps(canonical, indent=2, ensure_ascii=False) + "\n"
        digest = canonical_digest(text)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(text, encoding="utf-8", newline="\n")
        if args.digest_out is not None:
            args.digest_out.parent.mkdir(parents=True, exist_ok=True)
            args.digest_out.write_text(digest + "\n", encoding="utf-8", newline="\n")
        print(f"sha256={digest}")
        return 0
    except SchemaError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
