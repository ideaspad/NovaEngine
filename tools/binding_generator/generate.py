#!/usr/bin/env python3
"""Deterministic NovaEngine binding generator consuming api_schema.json.

Emits:
  * engine_c_api.h   (strict C99, self-contained)
  * das_bindings.hpp (C++20, no STL, self-contained descriptors)
  * DAS_GAME_API.md  (deterministic API documentation)

Unmapped Variant types are rejected with an error naming the exact type and
field/method/parameter. Output is generated in memory first and written only
after the whole schema validates.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

from export_schema import (
    FLAG_ORDER,
    SchemaError,
    canonical_digest,
    canonical_json,
    canonicalize,
    check_schema_compatibility,
    load_json,
)

IDENTIFIER_PATTERN = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")

TYPE_MAP = {
    "Bool": {"c": "uint8_t", "cpp": "bool", "tag": "b"},
    "Int64": {"c": "int64_t", "cpp": "int64_t", "tag": "i64"},
    "Float64": {"c": "double", "cpp": "double", "tag": "f64"},
    "Vec2": {"c": "NovaVec2", "cpp": "Vec2", "tag": "vec2"},
    "Vec3": {"c": "NovaVec3", "cpp": "Vec3", "tag": "vec3"},
    "Vec4": {"c": "NovaVec4", "cpp": "Vec4", "tag": "vec4"},
    "Quat": {"c": "NovaQuat", "cpp": "Quat", "tag": "quat"},
    "Color": {"c": "NovaColor", "cpp": "Color", "tag": "color"},
    "Rect2": {"c": "NovaRect2", "cpp": "Rect2", "tag": "rect2"},
    "EntityHandle": {"c": "NovaEntityHandle", "cpp": "EntityHandle", "tag": "entity"},
    "EntityUuid": {"c": "NovaEntityUuid", "cpp": "EntityUuid", "tag": "uuid"},
    "EntityUUID": {"c": "NovaEntityUuid", "cpp": "EntityUuid", "tag": "uuid"},
    "AssetHandle": {"c": "NovaAssetHandle", "cpp": "AssetHandle", "tag": "asset"},
    "StringName": {"c": "NovaStringName", "cpp": "StringName", "tag": "sname"},
    "String": {"c": "NovaStringView", "cpp": "StringView", "tag": "str"},
    "Callable": {"c": "NovaCallableRef", "cpp": "CallableRef", "tag": "callable"},
    "OptionalBool": {"c": "NovaOptionalBool", "cpp": "Optional<bool>", "tag": "opt_b"},
    "OptionalI32": {"c": "NovaOptionalI32", "cpp": "Optional<int32_t>", "tag": "opt_i32"},
    "OptionalI64": {"c": "NovaOptionalI64", "cpp": "Optional<int64_t>", "tag": "opt_i64"},
    "OptionalU64": {"c": "NovaOptionalU64", "cpp": "Optional<uint64_t>", "tag": "opt_u64"},
    "OptionalF32": {"c": "NovaOptionalF32", "cpp": "Optional<float>", "tag": "opt_f32"},
    "OptionalF64": {"c": "NovaOptionalF64", "cpp": "Optional<double>", "tag": "opt_f64"},
    "OptionalEntityUuid": {"c": "NovaOptionalEntityUuid", "cpp": "Optional<EntityUuid>", "tag": "opt_uuid"},
}

# Aligned 1:1 with nova::ErrorCode (engine/foundation/sequence/error.hpp, 0..28).
NOVA_ERROR_CODES = (
    ("Ok", "NOVA_ERR_OK", 0),
    ("InvalidArgument", "NOVA_ERR_INVALID_ARGUMENT", 1),
    ("NotFound", "NOVA_ERR_NOT_FOUND", 2),
    ("AlreadyExists", "NOVA_ERR_ALREADY_EXISTS", 3),
    ("OutOfCapacity", "NOVA_ERR_OUT_OF_CAPACITY", 4),
    ("CyclicDependency", "NOVA_ERR_CYCLIC_DEPENDENCY", 5),
    ("MissingDependency", "NOVA_ERR_MISSING_DEPENDENCY", 6),
    ("InvalidHandle", "NOVA_ERR_INVALID_HANDLE", 7),
    ("InvalidState", "NOVA_ERR_INVALID_STATE", 8),
    ("VersionMismatch", "NOVA_ERR_VERSION_MISMATCH", 9),
    ("CompileFailed", "NOVA_ERR_COMPILE_FAILED", 10),
    ("IOError", "NOVA_ERR_IO_ERROR", 11),
    ("UnsupportedPlatform", "NOVA_ERR_UNSUPPORTED_PLATFORM", 12),
    ("DeviceLost", "NOVA_ERR_DEVICE_LOST", 13),
    ("SurfaceLost", "NOVA_ERR_SURFACE_LOST", 14),
    ("InternalError", "NOVA_ERR_INTERNAL_ERROR", 15),
    ("Canceled", "NOVA_ERR_CANCELED", 16),
    ("QuotaExceeded", "NOVA_ERR_QUOTA_EXCEEDED", 17),
    ("IncompatibleContent", "NOVA_ERR_INCOMPATIBLE_CONTENT", 18),
    ("OutOfMemory", "NOVA_ERR_OUT_OF_MEMORY", 19),
    ("SizeOverflow", "NOVA_ERR_SIZE_OVERFLOW", 20),
    ("InvalidAlignment", "NOVA_ERR_INVALID_ALIGNMENT", 21),
    ("CrossContext", "NOVA_ERR_CROSS_CONTEXT", 22),
    ("DuplicateKey", "NOVA_ERR_DUPLICATE_KEY", 23),
    ("InvalidEncoding", "NOVA_ERR_INVALID_ENCODING", 24),
    ("Overflow", "NOVA_ERR_OVERFLOW", 25),
    ("SingularMatrix", "NOVA_ERR_SINGULAR_MATRIX", 26),
    ("StaleLease", "NOVA_ERR_STALE_LEASE", 27),
    ("BufferTooSmall", "NOVA_ERR_BUFFER_TOO_SMALL", 28),
)

# (suffix, c_struct, c_val_type, cpp_alias, cpp_val_type, size, align, value_offset, assert_slug)
OPTIONAL_SPECS = (
    ("Bool", "NovaOptionalBool", "uint8_t", "OptionalBool", "bool", 2, 1, 1, "bool"),
    ("I32", "NovaOptionalI32", "int32_t", "OptionalI32", "int32_t", 8, 4, 4, "i32"),
    ("I64", "NovaOptionalI64", "int64_t", "OptionalI64", "int64_t", 16, 8, 8, "i64"),
    ("U64", "NovaOptionalU64", "uint64_t", "OptionalU64", "uint64_t", 16, 8, 8, "u64"),
    ("F32", "NovaOptionalF32", "float", "OptionalF32", "float", 8, 4, 4, "f32"),
    ("F64", "NovaOptionalF64", "double", "OptionalF64", "double", 16, 8, 8, "f64"),
    ("EntityUuid", "NovaOptionalEntityUuid", "NovaEntityUuid", "OptionalEntityUuid", "EntityUuid", 24, 8, 8, "entity_uuid"),
)

FLAG_BITS = {name: (1 << index) for index, name in enumerate(FLAG_ORDER)}


def validate_identifier(name, context):
    if not IDENTIFIER_PATTERN.match(name):
        raise SchemaError(f"invalid identifier '{name}' at {context}")
    return name


def to_snake(name):
    pieces = []
    for index, character in enumerate(name):
        if character.isupper():
            previous = name[index - 1] if index > 0 else ""
            following = name[index + 1] if index + 1 < len(name) else ""
            if index > 0 and (
                previous.islower()
                or previous.isdigit()
                or (previous.isupper() and following.islower())
            ):
                pieces.append("_")
            pieces.append(character.lower())
        else:
            pieces.append(character)
    return "".join(pieces)


def to_pascal(name):
    pieces = [piece for piece in name.split("_") if piece]
    if not pieces:
        return "Value"
    return "".join(piece[0].upper() + piece[1:] for piece in pieces)


def c_int64_literal(value_text):
    value = int(value_text)
    if value == -(2**63):
        return "INT64_MIN"
    if value < 0:
        return f"(-INT64_C({-value}))"
    return f"INT64_C({value})"


def cpp_string_literal(text):
    escaped = text.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n").replace("\r", "\\r")
    return f'"{escaped}"'


def default_repr(default):
    if default is None:
        return None
    value = default["value"]
    if value is None:
        return "Nil"
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, str):
        return value
    if isinstance(value, (int, float)):
        return repr(value)
    return json.dumps(value, separators=(",", ":"), sort_keys=True, ensure_ascii=False)


def check_type(type_name, context, allow_void=False):
    if allow_void and type_name == "Nil":
        return "void"
    if type_name not in TYPE_MAP:
        raise SchemaError(f"unmapped type '{type_name}' at {context}")
    return TYPE_MAP[type_name]["c"]


def build_enum_lookup(schema):
    lookup = {}
    enum_macros = {}
    for enum in schema["enums"]:
        validate_identifier(enum["name"], f"enum '{enum['name']}'")
        enum_snake = to_snake(enum["name"]).upper()
        for value in enum["values"]:
            validate_identifier(value["name"], f"enum '{enum['name']}' value '{value['name']}'")
            macro_name = f"NOVA_ENUM_{enum_snake}_{to_snake(value['name']).upper()}"
            owner = f"enum '{enum['name']}' value '{value['name']}'"
            if macro_name in enum_macros:
                raise SchemaError(
                    f"generated C enum macro '{macro_name}' at {owner} collides with {enum_macros[macro_name]}"
                )
            enum_macros[macro_name] = owner
        lookup[enum["guid"]] = enum
    return lookup


def resolve_parameter(param, enum_lookup, context):
    c_type = check_type(param["type"], context)
    enum_name = None
    if param["enumTypeGuid"] != "0":
        if param["type"] != "Int64":
            raise SchemaError(f"enum parameter must use Int64 at {context}")
        enum = enum_lookup.get(param["enumTypeGuid"])
        if enum is None:
            raise SchemaError(f"unknown enum guid '{param['enumTypeGuid']}' at {context}")
        enum_name = enum["name"]
    return c_type, enum_name


def make_c_symbols(schema, enum_lookup):
    """Validate identifiers, types and produce deterministic C symbol tables."""
    symbol_owner = {}
    types_info = []
    type_names = set()
    for type_obj in schema["types"]:
        type_name = validate_identifier(type_obj["name"], f"type '{type_obj['name']}'")
        if type_name in type_names:
            raise SchemaError(f"duplicate type name '{type_name}'")
        type_names.add(type_name)
        opaque_name = f"Nova{type_name}"
        validate_identifier(opaque_name, f"type '{type_name}'")
        type_snake = to_snake(type_name)
        if not IDENTIFIER_PATTERN.match(type_snake):
            raise SchemaError(f"invalid C identifier derived from type '{type_name}'")

        properties_info = []
        property_snake_seen = set()
        for prop in type_obj["properties"]:
            prop_name = validate_identifier(prop["name"], f"type '{type_name}' field '{prop['name']}'")
            context = f"type '{type_name}' field '{prop_name}'"
            c_type = check_type(prop["type"], context)
            prop_snake = to_snake(prop_name)
            if prop_snake in property_snake_seen:
                raise SchemaError(f"C symbol collision for property '{prop_name}' at {context}")
            property_snake_seen.add(prop_snake)
            getter = f"nova_{type_snake}_get_{prop_snake}"
            setter = f"nova_{type_snake}_set_{prop_snake}" if "Writable" in prop["flags"] else None
            for symbol in (getter, setter):
                if symbol is None:
                    continue
                if symbol in symbol_owner:
                    raise SchemaError(
                        f"generated C symbol '{symbol}' at {context} collides with {symbol_owner[symbol]}"
                    )
                symbol_owner[symbol] = context
            properties_info.append(
                {
                    "schema": prop,
                    "name": prop_name,
                    "pascal": to_pascal(prop_name),
                    "c_type": c_type,
                    "getter": getter,
                    "setter": setter,
                    "flags_mask": sum(FLAG_BITS[flag] for flag in prop["flags"]),
                }
            )

        method_name_counts = {}
        for method in type_obj["methods"]:
            validate_identifier(method["name"], f"type '{type_name}' method '{method['name']}'")
            method_name_counts[method["name"]] = method_name_counts.get(method["name"], 0) + 1

        methods_info = []
        method_pascal_seen = set()
        for method in type_obj["methods"]:
            method_name = method["name"]
            method_context = f"type '{type_name}' method '{method_name}'"
            return_type = method["returnType"]
            if return_type == "Nil":
                c_return = "void"
            else:
                c_return = check_type(return_type, f"{method_context} return type")
            parameters_info = []
            required_count = 0
            seen_default = False
            for param in method["parameters"]:
                param_name = validate_identifier(
                    param["name"], f"{method_context} parameter '{param['name']}'"
                )
                param_context = f"{method_context} parameter '{param_name}'"
                c_type, enum_name = resolve_parameter(param, enum_lookup, param_context)
                if not seen_default and not param["hasDefault"]:
                    required_count += 1
                if param["hasDefault"]:
                    seen_default = True
                parameters_info.append(
                    {
                        "schema": param,
                        "name": param_name,
                        "c_type": c_type,
                        "enum_name": enum_name,
                        "default_repr": default_repr(param["defaultValue"]) if param["hasDefault"] else None,
                    }
                )
            method_snake = to_snake(method_name)
            if method_name_counts[method_name] > 1:
                tags = [TYPE_MAP[param["type"]]["tag"] for param in method["parameters"]]
                suffix = "_".join(tags) if tags else "void"
                c_symbol = f"nova_{type_snake}_{method_snake}__{suffix}"
                descriptor_key = f"{type_name}{to_pascal(method_name)}{''.join(to_pascal(tag) for tag in tags) or 'Void'}"
            else:
                c_symbol = f"nova_{type_snake}_{method_snake}"
                descriptor_key = f"{type_name}{to_pascal(method_name)}"
            if c_symbol in symbol_owner:
                raise SchemaError(
                    f"generated C symbol '{c_symbol}' at {method_context} collides with {symbol_owner[c_symbol]}"
                )
            symbol_owner[c_symbol] = method_context
            pascal_name = to_pascal(method_name)
            if descriptor_key in method_pascal_seen:
                descriptor_key = f"{descriptor_key}_{len(method_pascal_seen)}"
            method_pascal_seen.add(descriptor_key)
            validate_identifier(descriptor_key, method_context)
            methods_info.append(
                {
                    "schema": method,
                    "name": method_name,
                    "pascal": pascal_name,
                    "descriptor_key": descriptor_key,
                    "c_symbol": c_symbol,
                    "c_return": c_return,
                    "parameters": parameters_info,
                    "required_params": required_count,
                }
            )
        signals_info = []
        for signal in type_obj["signals"]:
            signal_name = validate_identifier(signal["name"], f"type '{type_name}' signal '{signal['name']}'")
            signal_params = []
            for param in signal["parameters"]:
                param_name = validate_identifier(
                    param["name"], f"type '{type_name}' signal '{signal_name}' parameter '{param['name']}'"
                )
                c_type, enum_name = resolve_parameter(
                    param,
                    enum_lookup,
                    f"type '{type_name}' signal '{signal_name}' parameter '{param_name}'",
                )
                signal_params.append(
                    {
                        "schema": param,
                        "name": param_name,
                        "c_type": c_type,
                        "enum_name": enum_name,
                        "default_repr": default_repr(param["defaultValue"]) if param["hasDefault"] else None,
                    }
                )
            signals_info.append({"schema": signal, "name": signal_name, "parameters": signal_params})
        types_info.append(
            {
                "schema": type_obj,
                "name": type_name,
                "opaque": opaque_name,
                "snake": type_snake,
                "properties": properties_info,
                "methods": methods_info,
                "signals": signals_info,
            }
        )
    return types_info


def render_c_header(schema, types_info, api_schema_sha256):
    lines = []
    lines.append("/* Generated by NovaEngine binding_generator. Do not edit. */")
    lines.append("#ifndef NOVA_GENERATED_ENGINE_C_API_H")
    lines.append("#define NOVA_GENERATED_ENGINE_C_API_H")
    lines.append("")
    lines.append("#include <stdint.h>")
    lines.append("#include <stddef.h>")
    lines.append("")
    lines.append("#ifdef __cplusplus")
    lines.append('extern "C" {')
    lines.append("#endif")
    lines.append("")
    lines.append(f"#define NOVA_GEN_API_MAJOR {schema['abi']['major']}u")
    lines.append(f"#define NOVA_GEN_API_MINOR {schema['abi']['minor']}u")
    lines.append(f"#define NOVA_GEN_SCHEMA_VERSION {schema['schemaVersion']}u")
    lines.append(f'#define NOVA_GEN_API_SCHEMA_SHA256 "{api_schema_sha256}"')
    lines.append("")
    lines.append("/* Error codes (aligned 1:1 with nova::ErrorCode) */")
    lines.append("typedef enum NovaErrorCode {")
    for idx, (_err_name, c_macro, err_val) in enumerate(NOVA_ERROR_CODES):
        comma = "," if idx + 1 < len(NOVA_ERROR_CODES) else ""
        lines.append(f"    {c_macro} = {err_val}{comma}")
    lines.append("} NovaErrorCode;")
    lines.append(f"#define NOVA_ERR_COUNT {len(NOVA_ERROR_CODES)}u")
    lines.append("typedef char nova_assert_error_code_ok[(NOVA_ERR_OK == 0) ? 1 : -1];")
    lines.append("typedef char nova_assert_error_code_last[(NOVA_ERR_BUFFER_TOO_SMALL == 28) ? 1 : -1];")
    lines.append("")
    lines.append("/* Enums */")
    for enum in schema["enums"]:
        enum_snake = to_snake(enum["name"]).upper()
        lines.append(f"/* enum {enum['name']} (GUID {enum['guid']}) */")
        lines.append(f"typedef int64_t NovaEnum{enum['name']};")
        for value in enum["values"]:
            value_upper = to_snake(value["name"]).upper()
            lines.append(
                f"#define NOVA_ENUM_{enum_snake}_{value_upper} {c_int64_literal(value['value'])}"
            )
        lines.append("")
    lines.append("/* Value structs */")
    lines.append("typedef struct NovaVec2 { float x; float y; } NovaVec2;")
    lines.append("typedef struct NovaVec3 { float x; float y; float z; } NovaVec3;")
    lines.append("typedef struct NovaVec4 { float x; float y; float z; float w; } NovaVec4;")
    lines.append("typedef struct NovaQuat { float x; float y; float z; float w; } NovaQuat;")
    lines.append("typedef struct NovaColor { float r; float g; float b; float a; } NovaColor;")
    lines.append("typedef struct NovaRect2 { NovaVec2 position; NovaVec2 size; } NovaRect2;")
    lines.append("typedef struct NovaEntityHandle { uint32_t index; uint32_t generation; } NovaEntityHandle;")
    lines.append("typedef struct NovaEntityUuid { uint64_t high; uint64_t low; } NovaEntityUuid;")
    lines.append(
        "typedef struct NovaEntityRef { uint64_t world_key; NovaEntityHandle handle; } NovaEntityRef;"
    )
    lines.append("typedef struct NovaAssetHandle { uint64_t guid; } NovaAssetHandle;")
    lines.append(
        "typedef struct NovaStringName { uint64_t table_instance_id; uint32_t index; uint32_t reserved; } NovaStringName;"
    )
    lines.append(
        "typedef struct NovaStringView { const char* data; uint32_t length; uint32_t reserved; } NovaStringView;"
    )
    lines.append(
        "typedef struct NovaCallableRef { NovaEntityRef target; uint32_t method_id; uint32_t script_slot; } NovaCallableRef;"
    )
    lines.append(
        "typedef char nova_assert_entity_uuid_size[(sizeof(NovaEntityUuid) == 16u) ? 1 : -1];"
    )
    lines.append(
        "typedef char nova_assert_entity_uuid_high_off[(offsetof(NovaEntityUuid, high) == 0u) ? 1 : -1];"
    )
    lines.append(
        "typedef char nova_assert_entity_uuid_low_off[(offsetof(NovaEntityUuid, low) == 8u) ? 1 : -1];"
    )
    lines.append(
        "typedef char nova_assert_string_view_ptr_width[(sizeof(const char*) == 4u || sizeof(const char*) == 8u) ? 1 : -1];"
    )
    lines.append(
        "typedef char nova_assert_string_view_size[(sizeof(NovaStringView) == (sizeof(const char*) == 4u ? 12u : 16u)) ? 1 : -1];"
    )
    lines.append(
        "typedef char nova_assert_string_view_data_off[(offsetof(NovaStringView, data) == 0u) ? 1 : -1];"
    )
    lines.append(
        "typedef char nova_assert_string_view_len_off[(offsetof(NovaStringView, length) == sizeof(const char*)) ? 1 : -1];"
    )
    lines.append(
        "typedef char nova_assert_string_view_res_off[(offsetof(NovaStringView, reserved) == sizeof(const char*) + 4u) ? 1 : -1];"
    )
    lines.append("")
    lines.append("/* Optional value structs (explicit hit/miss/error separation) */")
    for _suffix, c_struct, c_val_type, _cpp_alias, _cpp_val_type, _size, _align, _val_off, _slug in OPTIONAL_SPECS:
        lines.append(f"typedef struct {c_struct} {{ uint8_t hasValue; {c_val_type} value; }} {c_struct};")
    for _suffix, c_struct, _c_val_type, _cpp_alias, _cpp_val_type, size, _align, val_off, slug in OPTIONAL_SPECS:
        lines.append(
            f"typedef char nova_assert_opt_{slug}_size[(sizeof({c_struct}) == {size}u) ? 1 : -1];"
        )
        lines.append(
            f"typedef char nova_assert_opt_{slug}_has_off[(offsetof({c_struct}, hasValue) == 0u) ? 1 : -1];"
        )
        lines.append(
            f"typedef char nova_assert_opt_{slug}_val_off[(offsetof({c_struct}, value) == {val_off}u) ? 1 : -1];"
        )
    lines.append("")
    lines.append("/* Reflected types */")
    for type_info in types_info:
        type_schema = type_info["schema"]
        lines.append(
            f"/* {type_info['name']}: TypeGUID {type_schema['guid']}, size {type_schema['size']}, "
            f"alignment {type_schema['alignment']} */"
        )
        lines.append(f"typedef struct {type_info['opaque']} {type_info['opaque']};")
        lines.append("")
        for prop in type_info["properties"]:
            flags = ",".join(prop["schema"]["flags"]) if prop["schema"]["flags"] else "None"
            lines.append(
                f"/* property {prop['name']} (stableFieldId={prop['schema']['stableFieldId']}, {prop['schema']['type']}, flags={flags}) */"
            )
            lines.append(
                f"int32_t {prop['getter']}(const {type_info['opaque']}* self, {prop['c_type']}* out_value);"
            )
            if prop["setter"] is not None:
                lines.append(
                    f"int32_t {prop['setter']}({type_info['opaque']}* self, {prop['c_type']} value);"
                )
        if type_info["properties"]:
            lines.append("")
        for method in type_info["methods"]:
            params = [f"{type_info['opaque']}* self"]
            signature_parts = []
            for param in method["parameters"]:
                params.append(f"{param['c_type']} {param['name']}")
                suffix = "" if param["default_repr"] is None else f" = {param['default_repr']}"
                signature_parts.append(f"{param['name']}: {param['schema']['type']}{suffix}")
            if method["c_return"] != "void":
                params.append(f"{method['c_return']}* out_result")
            lines.append(
                f"/* method {method['name']}({', '.join(signature_parts)}) -> {method['schema']['returnType']}"
                f" [sideEffects={'true' if method['schema']['hasSideEffects'] else 'false'}] */"
            )
            lines.append(f"int32_t {method['c_symbol']}({', '.join(params)});")
        lines.append("")
    lines.append("#ifdef __cplusplus")
    lines.append("}")
    lines.append("#endif")
    lines.append("")
    lines.append("#endif /* NOVA_GENERATED_ENGINE_C_API_H */")
    lines.append("")
    return "\n".join(lines)


def render_das_header(schema, types_info, enum_lookup, api_schema_sha256):
    lines = []
    lines.append("// Generated by NovaEngine binding_generator. Do not edit.")
    lines.append("#pragma once")
    lines.append("")
    lines.append("#include <stdint.h>")
    lines.append("#include <stddef.h>")
    lines.append("")
    lines.append("namespace nova::generated::das_bindings {")
    lines.append("")
    lines.append(f"inline constexpr uint32_t kApiMajor = {schema['abi']['major']}u;")
    lines.append(f"inline constexpr uint32_t kApiMinor = {schema['abi']['minor']}u;")
    lines.append(f"inline constexpr uint32_t kSchemaVersion = {schema['schemaVersion']}u;")
    lines.append(f"inline constexpr const char* kApiSchemaSha256 = {cpp_string_literal(api_schema_sha256)};")
    lines.append("")
    lines.append("/* Error codes (aligned 1:1 with nova::ErrorCode) */")
    lines.append("enum class ErrorCode : uint16_t {")
    for err_name, _c_macro, err_val in NOVA_ERROR_CODES:
        lines.append(f"    {err_name} = {err_val}u,")
    lines.append("};")
    lines.append("")
    lines.append(f"inline constexpr uint32_t kErrorCodeCount = {len(NOVA_ERROR_CODES)}u;")
    for err_name, _c_macro, err_val in NOVA_ERROR_CODES:
        lines.append(f"inline constexpr int32_t kNovaErr{err_name} = {err_val};")
    lines.append("")
    lines.append('static_assert(sizeof(ErrorCode) == 2u, "ErrorCode underlying size");')
    lines.append('static_assert(static_cast<uint16_t>(ErrorCode::Ok) == 0u, "ErrorCode::Ok == 0");')
    lines.append(
        'static_assert(static_cast<uint16_t>(ErrorCode::BufferTooSmall) == 28u, "ErrorCode::BufferTooSmall == 28");'
    )
    lines.append("")
    lines.append("struct Vec2 { float x; float y; };")
    lines.append("struct Vec3 { float x; float y; float z; };")
    lines.append("struct Vec4 { float x; float y; float z; float w; };")
    lines.append("struct Quat { float x; float y; float z; float w; };")
    lines.append("struct Color { float r; float g; float b; float a; };")
    lines.append("struct Rect2 { Vec2 position; Vec2 size; };")
    lines.append("struct EntityHandle { uint32_t index; uint32_t generation; };")
    lines.append("struct EntityUuid {")
    lines.append("    uint64_t high = 0u;")
    lines.append("    uint64_t low = 0u;")
    lines.append("")
    lines.append("    [[nodiscard]] constexpr bool IsValid() const noexcept { return high != 0u || low != 0u; }")
    lines.append("    [[nodiscard]] constexpr bool operator==(const EntityUuid& other) const noexcept {")
    lines.append("        return high == other.high && low == other.low;")
    lines.append("    }")
    lines.append("    [[nodiscard]] constexpr bool operator!=(const EntityUuid& other) const noexcept {")
    lines.append("        return !(*this == other);")
    lines.append("    }")
    lines.append("};")
    lines.append("struct EntityRef { uint64_t worldKey; EntityHandle handle; };")
    lines.append("struct AssetHandle { uint64_t guid; };")
    lines.append("struct StringName { uint64_t tableInstanceId; uint32_t index; uint32_t reserved; };")
    lines.append("struct StringView { const char* data; uint32_t length; uint32_t reserved; };")
    lines.append("struct CallableRef { EntityRef target; uint32_t methodId; uint32_t scriptSlot; };")
    lines.append("")
    lines.append("static_assert(sizeof(Vec2) == 8, \"Vec2 layout\");")
    lines.append("static_assert(sizeof(Vec3) == 12, \"Vec3 layout\");")
    lines.append("static_assert(sizeof(Vec4) == 16, \"Vec4 layout\");")
    lines.append("static_assert(sizeof(Quat) == 16, \"Quat layout\");")
    lines.append("static_assert(sizeof(Color) == 16, \"Color layout\");")
    lines.append("static_assert(sizeof(Rect2) == 16, \"Rect2 layout\");")
    lines.append("static_assert(sizeof(EntityHandle) == 8, \"EntityHandle layout\");")
    lines.append("static_assert(sizeof(EntityUuid) == 16u, \"EntityUuid layout (128-bit)\");")
    lines.append("static_assert(alignof(EntityUuid) == 8u, \"EntityUuid alignment\");")
    lines.append("static_assert(offsetof(EntityUuid, high) == 0u, \"EntityUuid::high offset\");")
    lines.append("static_assert(offsetof(EntityUuid, low) == 8u, \"EntityUuid::low offset\");")
    lines.append("static_assert(sizeof(EntityRef) == 16, \"EntityRef layout\");")
    lines.append("static_assert(sizeof(AssetHandle) == 8, \"AssetHandle layout\");")
    lines.append("static_assert(sizeof(StringName) == 16, \"StringName layout\");")
    lines.append("static_assert(sizeof(const char*) == 4u || sizeof(const char*) == 8u, \"StringView pointer width\");")
    lines.append(
        "static_assert(sizeof(StringView) == (sizeof(const char*) == 4u ? 12u : 16u), "
        "\"StringView layout (12B wasm32 / 16B x64)\");"
    )
    lines.append(
        "static_assert(alignof(StringView) == (sizeof(const char*) == 4u ? 4u : 8u), "
        "\"StringView alignment (4B wasm32 / 8B x64)\");"
    )
    lines.append("static_assert(offsetof(StringView, data) == 0u, \"StringView::data offset\");")
    lines.append("static_assert(offsetof(StringView, length) == sizeof(const char*), \"StringView::length offset\");")
    lines.append(
        "static_assert(offsetof(StringView, reserved) == sizeof(const char*) + 4u, \"StringView::reserved offset\");"
    )
    lines.append("static_assert(sizeof(CallableRef) == 24, \"CallableRef layout\");")
    lines.append("")
    lines.append("/* Optional<T> (zero-STL, unambiguous hit/miss/error separation) */")
    lines.append("template <typename T>")
    lines.append("struct Optional {")
    lines.append("    uint8_t hasValue = 0u;")
    lines.append("    T value{};")
    lines.append("")
    lines.append("    [[nodiscard]] static constexpr Optional None() noexcept { return Optional{0u, T{}}; }")
    lines.append("    [[nodiscard]] static constexpr Optional Some(const T& v) noexcept { return Optional{1u, v}; }")
    lines.append("")
    lines.append("    [[nodiscard]] constexpr bool HasValue() const noexcept { return hasValue != 0u; }")
    lines.append("    [[nodiscard]] constexpr bool IsEmpty() const noexcept { return hasValue == 0u; }")
    lines.append("    [[nodiscard]] constexpr explicit operator bool() const noexcept { return hasValue != 0u; }")
    lines.append("")
    lines.append("    [[nodiscard]] constexpr const T* TryGet() const noexcept { return hasValue != 0u ? &value : nullptr; }")
    lines.append("    [[nodiscard]] constexpr T* TryGet() noexcept { return hasValue != 0u ? &value : nullptr; }")
    lines.append("    [[nodiscard]] constexpr T ValueOr(const T& fallback) const noexcept {")
    lines.append("        return hasValue != 0u ? value : fallback;")
    lines.append("    }")
    lines.append("    constexpr void Reset() noexcept {")
    lines.append("        hasValue = 0u;")
    lines.append("        value = T{};")
    lines.append("    }")
    lines.append("};")
    lines.append("")
    for _suffix, _c_struct, _c_val_type, cpp_alias, cpp_val_type, _size, _align, _val_off, _slug in OPTIONAL_SPECS:
        lines.append(f"using {cpp_alias} = Optional<{cpp_val_type}>;")
    lines.append("")
    for _suffix, _c_struct, _c_val_type, cpp_alias, cpp_val_type, size, align, val_off, _slug in OPTIONAL_SPECS:
        lines.append(f'static_assert(sizeof({cpp_alias}) == {size}u, "Optional<{cpp_val_type}> layout");')
        lines.append(f'static_assert(alignof({cpp_alias}) == {align}u, "Optional<{cpp_val_type}> alignment");')
        lines.append(
            f'static_assert(offsetof({cpp_alias}, hasValue) == 0u, "Optional<{cpp_val_type}>::hasValue offset");'
        )
        lines.append(
            f'static_assert(offsetof({cpp_alias}, value) == {val_off}u, "Optional<{cpp_val_type}>::value offset");'
        )
    lines.append("")
    lines.append("struct EnumValueBinding {")
    lines.append("    const char* name;")
    lines.append("    int64_t value;")
    lines.append("};")
    lines.append("")
    lines.append("struct EnumBinding {")
    lines.append("    uint64_t enum_guid;")
    lines.append("    const char* name;")
    lines.append("    const EnumValueBinding* values;")
    lines.append("    uint32_t value_count;")
    lines.append("};")
    lines.append("")
    lines.append("/* Enums */")
    for enum in schema["enums"]:
        lines.append(f"enum class {enum['name']} : int64_t {{")
        for value in enum["values"]:
            lines.append(f"    {value['name']} = {c_int64_literal(value['value'])},")
        lines.append("};")
        lines.append("")
        lines.append(f"inline constexpr EnumValueBinding k{enum['name']}Values[] = {{")
        for value in enum["values"]:
            lines.append(f"    {{{cpp_string_literal(value['name'])}, {c_int64_literal(value['value'])}}},")
        lines.append("};")
        lines.append("")
    if schema["enums"]:
        lines.append("inline constexpr EnumBinding kEnums[] = {")
        for enum in schema["enums"]:
            lines.append(
                f"    {{UINT64_C({enum['guid']}), {cpp_string_literal(enum['name'])}, "
                f"k{enum['name']}Values, {len(enum['values'])}u}},"
            )
        lines.append("};")
        lines.append(f"inline constexpr uint32_t kEnumCount = {len(schema['enums'])}u;")
    else:
        lines.append("inline constexpr const EnumBinding* kEnums = nullptr;")
        lines.append("inline constexpr uint32_t kEnumCount = 0u;")
    lines.append("")
    lines.append("struct ParameterBinding {")
    lines.append("    const char* name;")
    lines.append("    const char* type_name;")
    lines.append("    const char* enum_name;")
    lines.append("    const char* default_repr;")
    lines.append("    uint64_t enum_type_guid;")
    lines.append("    bool mutable_ref;")
    lines.append("    uint64_t exact_type_guid;")
    lines.append("};")
    lines.append("")
    lines.append("struct PropertyBinding {")
    lines.append("    const char* name;")
    lines.append("    const char* c_getter;")
    lines.append("    const char* c_setter;")
    lines.append("    uint64_t stable_field_id;")
    lines.append("    const char* type_name;")
    lines.append("    uint32_t flags;")
    lines.append("    uint64_t exact_type_guid;")
    lines.append("    const char* default_repr;")
    lines.append("};")
    lines.append("")
    lines.append("struct MethodBinding {")
    lines.append("    const char* name;")
    lines.append("    const char* c_symbol;")
    lines.append("    const char* return_type;")
    lines.append("    uint64_t type_guid;")
    lines.append("    uint32_t required_params;")
    lines.append("    uint32_t param_count;")
    lines.append("    const ParameterBinding* parameters;")
    lines.append("    bool has_side_effects;")
    lines.append("    uint64_t return_type_guid;")
    lines.append("};")
    lines.append("")
    lines.append("struct TypeBinding {")
    lines.append("    uint64_t type_guid;")
    lines.append("    const char* name;")
    lines.append("    uint32_t size;")
    lines.append("    uint32_t alignment;")
    lines.append("    bool trivially_relocatable;")
    lines.append("    const PropertyBinding* properties;")
    lines.append("    uint32_t property_count;")
    lines.append("    const MethodBinding* const* methods;")
    lines.append("    uint32_t method_count;")
    lines.append("    uint32_t schema_version;")
    lines.append("    const uint64_t* tombstone_field_ids;")
    lines.append("    uint32_t tombstone_count;")
    lines.append("};")
    lines.append("")
    lines.append("/* Reflected types */")
    type_entries = []
    for type_info in types_info:
        type_schema = type_info["schema"]
        field_member_names = set()
        lines.append(f"struct {type_info['name']}FieldIds {{")
        for prop in type_info["properties"]:
            member = f"k{prop['pascal']}"
            while member in field_member_names:
                member += "_"
            field_member_names.add(member)
            lines.append(
                f"    static constexpr uint64_t {member} = UINT64_C({prop['schema']['stableFieldId']});"
            )
        lines.append("};")
        lines.append("")
        method_binding_names = []
        for method in type_info["methods"]:
            binding_name = f"k{method['descriptor_key']}"
            method_binding_names.append(binding_name)
            parameter_array = "nullptr"
            if method["parameters"]:
                parameter_array = f"{binding_name}Params"
                lines.append(f"inline constexpr ParameterBinding {parameter_array}[] = {{")
                for param in method["parameters"]:
                    enum_name = param["enum_name"]
                    enum_literal = cpp_string_literal(enum_name) if enum_name is not None else "nullptr"
                    default_literal = (
                        cpp_string_literal(param["default_repr"])
                        if param["default_repr"] is not None
                        else "nullptr"
                    )
                    enum_guid = param["schema"]["enumTypeGuid"]
                    exact_guid = param["schema"]["exactTypeGuid"]
                    lines.append(
                        f"    {{{cpp_string_literal(param['name'])}, "
                        f"{cpp_string_literal(param['schema']['type'])}, {enum_literal}, {default_literal}, "
                        f"UINT64_C({enum_guid}), {'true' if param['schema']['mutableRef'] else 'false'}, "
                        f"UINT64_C({exact_guid})}},"
                    )
                lines.append("};")
            lines.append(f"inline constexpr MethodBinding {binding_name} = {{")
            lines.append(f"    {cpp_string_literal(method['name'])},")
            lines.append(f"    {cpp_string_literal(method['c_symbol'])},")
            lines.append(f"    {cpp_string_literal(method['schema']['returnType'])},")
            lines.append(f"    UINT64_C({type_schema['guid']}),")
            lines.append(f"    {method['required_params']}u,")
            lines.append(f"    {len(method['parameters'])}u,")
            lines.append(f"    {parameter_array},")
            lines.append(f"    {'true' if method['schema']['hasSideEffects'] else 'false'},")
            lines.append(f"    UINT64_C({method['schema']['returnTypeGuid']}),")
            lines.append("};")
            lines.append("")
        if type_info["properties"]:
            lines.append(f"inline constexpr PropertyBinding k{type_info['name']}Properties[] = {{")
            for prop in type_info["properties"]:
                setter = (
                    cpp_string_literal(prop["setter"]) if prop["setter"] is not None else "nullptr"
                )
                default_text = default_repr(prop["schema"]["defaultValue"])
                default_literal = cpp_string_literal(default_text) if default_text is not None else "nullptr"
                lines.append(
                    f"    {{{cpp_string_literal(prop['name'])}, {cpp_string_literal(prop['getter'])}, {setter}, "
                    f"UINT64_C({prop['schema']['stableFieldId']}), {cpp_string_literal(prop['schema']['type'])}, "
                    f"{prop['flags_mask']}u, UINT64_C({prop['schema']['exactTypeGuid']}), {default_literal}}},"
                )
            lines.append("};")
            lines.append("")
        tombstones = type_schema.get("tombstoneFieldIds", [])
        if tombstones:
            lines.append(f"inline constexpr uint64_t k{type_info['name']}TombstoneFieldIds[] = {{")
            for tb_id in tombstones:
                lines.append(f"    UINT64_C({tb_id}),")
            lines.append("};")
            lines.append("")
        if method_binding_names:
            lines.append(f"inline constexpr const MethodBinding* const k{type_info['name']}Methods[] = {{")
            for name in method_binding_names:
                lines.append(f"    &{name},")
            lines.append("};")
            lines.append("")
        properties_ptr = f"k{type_info['name']}Properties" if type_info["properties"] else "nullptr"
        methods_ptr = f"k{type_info['name']}Methods" if method_binding_names else "nullptr"
        tombstones_ptr = f"k{type_info['name']}TombstoneFieldIds" if tombstones else "nullptr"
        type_entries.append(
            f"    {{UINT64_C({type_schema['guid']}), {cpp_string_literal(type_info['name'])}, "
            f"{type_schema['size']}u, {type_schema['alignment']}u, "
            f"{'true' if type_schema['triviallyRelocatable'] else 'false'}, {properties_ptr}, "
            f"{len(type_info['properties'])}u, {methods_ptr}, {len(method_binding_names)}u, "
            f"{type_schema['schemaVersion']}u, {tombstones_ptr}, {len(tombstones)}u}},"
        )
    if type_entries:
        lines.append("inline constexpr TypeBinding kTypes[] = {")
        lines.extend(type_entries)
        lines.append("};")
        lines.append(f"inline constexpr uint32_t kTypeCount = {len(type_entries)}u;")
    else:
        lines.append("inline constexpr const TypeBinding* kTypes = nullptr;")
        lines.append("inline constexpr uint32_t kTypeCount = 0u;")
    lines.append("")
    lines.append("} // namespace nova::generated::das_bindings")
    lines.append("")
    return "\n".join(lines)


def render_markdown(schema, types_info, api_schema_sha256):
    lines = []
    lines.append("# Generated Game API (NovaEngine)")
    lines.append("")
    lines.append(f"- Schema version: {schema['schemaVersion']}")
    lines.append(f"- ABI: {schema['abi']['major']}.{schema['abi']['minor']}")
    lines.append(f"- API schema SHA-256: `{api_schema_sha256}`")
    lines.append(f"- Enums: {len(schema['enums'])}")
    lines.append(f"- Types: {len(schema['types'])}")
    lines.append("")
    lines.append("## Enums")
    lines.append("")
    if not schema["enums"]:
        lines.append("_None._")
        lines.append("")
    for enum in schema["enums"]:
        lines.append(f"### {enum['name']} (GUID `{enum['guid']}`)")
        lines.append("")
        lines.append("| Name | Value |")
        lines.append("| --- | ---: |")
        for value in enum["values"]:
            lines.append(f"| `{value['name']}` | `{value['value']}` |")
        lines.append("")
    lines.append("## Types")
    lines.append("")
    if not types_info:
        lines.append("_None._")
        lines.append("")
    for type_info in types_info:
        type_schema = type_info["schema"]
        lines.append(f"### {type_info['name']} (GUID `{type_schema['guid']}`)")
        lines.append("")
        lines.append(
            f"- Size: {type_schema['size']} bytes; alignment: {type_schema['alignment']}; "
            f"trivially relocatable: {'true' if type_schema['triviallyRelocatable'] else 'false'}"
        )
        lines.append(f"- C opaque type: `{type_info['opaque']}`")
        if type_schema.get("tombstoneFieldIds"):
            tb_list = ", ".join(f"`{tb}`" for tb in type_schema["tombstoneFieldIds"])
            lines.append(f"- Tombstone field IDs (reserved, never reuse): {tb_list}")
        lines.append("")
        lines.append("#### Properties")
        lines.append("")
        if not type_info["properties"]:
            lines.append("_None._")
            lines.append("")
        else:
            lines.append("| Stable Field ID | Name | Type | Flags | Default | C getter | C setter |")
            lines.append("| --- | --- | --- | --- | --- | --- | --- |")
            for prop in type_info["properties"]:
                flags = ", ".join(prop["schema"]["flags"]) if prop["schema"]["flags"] else "None"
                default_text = default_repr(prop["schema"]["defaultValue"])
                setter = prop["setter"] if prop["setter"] is not None else "-"
                lines.append(
                    f"| `{prop['schema']['stableFieldId']}` | `{prop['name']}` | `{prop['schema']['type']}` | "
                    f"{flags} | `{default_text}` | `{prop['getter']}` | `{setter}` |"
                )
            lines.append("")
        lines.append("#### Methods")
        lines.append("")
        if not type_info["methods"]:
            lines.append("_None._")
            lines.append("")
        for method in type_info["methods"]:
            lines.append(f"##### `{method['name']}`")
            lines.append("")
            lines.append(f"- C symbol: `{method['c_symbol']}`")
            lines.append(f"- Return: `{method['schema']['returnType']}`")
            if method["schema"]["returnTypeGuid"] != "0":
                lines.append(f"- Return type GUID: `{method['schema']['returnTypeGuid']}`")
            lines.append(
                f"- Side effects: {'true' if method['schema']['hasSideEffects'] else 'false'}"
            )
            lines.append(f"- C signature return: `{method['c_return']}`")
            lines.append("")
            if method["parameters"]:
                lines.append("| Parameter | Type | Enum GUID | Default | Mutable ref |")
                lines.append("| --- | --- | --- | --- | --- |")
                for param in method["parameters"]:
                    enum_guid = param["schema"]["enumTypeGuid"]
                    enum_text = f"`{enum_guid}`" + (
                        f" ({param['enum_name']})" if param["enum_name"] else ""
                    ) if enum_guid != "0" else "-"
                    default_text = param["default_repr"] if param["default_repr"] is not None else "-"
                    lines.append(
                        f"| `{param['name']}` | `{param['schema']['type']}` | {enum_text} | "
                        f"`{default_text}` | {'true' if param['schema']['mutableRef'] else 'false'} |"
                    )
                lines.append("")
        if type_info["signals"]:
            lines.append("#### Signals")
            lines.append("")
            for signal in type_info["signals"]:
                params = ", ".join(
                    f"{param['name']}: {param['schema']['type']}" for param in signal["parameters"]
                )
                lines.append(f"- `{signal['name']}({params})`")
            lines.append("")
    return "\n".join(lines)


def validate_type_layouts(schema):
    """Fail-closed validation of reflected type size/alignment invariants."""
    for type_obj in schema["types"]:
        size = int(type_obj["size"])
        alignment = int(type_obj["alignment"])
        if alignment != 0 and (alignment & (alignment - 1)) != 0:
            raise SchemaError(f"type '{type_obj['name']}': alignment {alignment} must be a power of two")
        if size != 0 and alignment != 0 and (size % alignment) != 0:
            raise SchemaError(
                f"type '{type_obj['name']}': size {size} is not a multiple of alignment {alignment}"
            )


def check_schema_layout_and_compatibility(baseline_raw, candidate_raw):
    """Fail-closed compatibility gate combining export_schema checks with type layout stability."""
    baseline = canonicalize(baseline_raw)
    candidate = canonicalize(candidate_raw)
    validate_type_layouts(baseline)
    validate_type_layouts(candidate)
    errors = list(check_schema_compatibility(baseline, candidate))
    cand_types = {t["guid"]: t for t in candidate["types"]}
    for base_type in baseline["types"]:
        cur_type = cand_types.get(base_type["guid"])
        if cur_type is None:
            continue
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
    return errors


def generate_all(raw_schema):
    try:
        schema = canonicalize(raw_schema)
    except SchemaError:
        raise
    validate_type_layouts(schema)
    if schema["abi"]["major"] != 1:
        raise SchemaError(
            f"unsupported ABI major {schema['abi']['major']} (generator supports major 1)"
        )
    if schema["schemaVersion"] != 1:
        raise SchemaError(
            f"unsupported schema version {schema['schemaVersion']} (generator supports version 1)"
        )
    api_schema_sha256 = canonical_digest(canonical_json(schema))
    enum_lookup = build_enum_lookup(schema)
    types_info = make_c_symbols(schema, enum_lookup)
    return {
        "engine_c_api.h": render_c_header(schema, types_info, api_schema_sha256),
        "das_bindings.hpp": render_das_header(schema, types_info, enum_lookup, api_schema_sha256),
        "DAS_GAME_API.md": render_markdown(schema, types_info, api_schema_sha256),
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--schema", required=True, type=Path, help="Canonical api_schema.json")
    parser.add_argument("--out-dir", required=True, type=Path, help="Output directory")
    parser.add_argument(
        "--baseline",
        type=Path,
        default=None,
        help="Optional baseline api_schema.json; rejects incompatible or layout-drifted schemas fail-closed",
    )
    parser.add_argument(
        "--manifest", type=Path, default=None, help="Optional JSON manifest with output SHA-256 digests"
    )
    args = parser.parse_args(argv)
    try:
        raw = load_json(args.schema)
        if args.baseline is not None:
            baseline_raw = load_json(args.baseline)
            compat_errors = check_schema_layout_and_compatibility(baseline_raw, raw)
            if compat_errors:
                raise SchemaError("incompatible schema against baseline: " + "; ".join(compat_errors))
        api_schema_sha256 = canonical_digest(canonical_json(raw))
        outputs = generate_all(raw)
        args.out_dir.mkdir(parents=True, exist_ok=True)
        manifest = {"apiSchemaSha256": api_schema_sha256}
        for name, content in outputs.items():
            data = content.encode("utf-8")
            (args.out_dir / name).write_bytes(data)
            manifest[name] = hashlib.sha256(data).hexdigest()
        if args.manifest is not None:
            args.manifest.parent.mkdir(parents=True, exist_ok=True)
            args.manifest.write_text(
                json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n"
            )
        for name in outputs:
            print(f"{name} sha256={manifest[name]}")
        return 0
    except SchemaError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
