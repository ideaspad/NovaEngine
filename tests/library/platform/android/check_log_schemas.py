"""Cross-language log schema parity scanner for Android and iOS LIB platforms.

Statically extracts every NOVA_ANDROID, NOVA_VULKAN, NOVA_GLES3, NOVA_IOS, and
NOVA_METAL JSON log schema emitted by C++/ObjC++ host and graphics sources and
cross-checks field sets, JSON value types, event dispatch coverage, backend
isolation, and host state bitmask constants against the Python verifiers:
  - C++/ObjC++ sources:
      shells/android/library/{host.cpp,native_activity.cpp}
      engine/rendering/library/src/{vulkan.cpp,gles3.cpp,metal.mm}
      shells/ios/library/host.mm (plus optional host.hpp for flag parity)
  - Python verifiers:
      tests/library/platform/android/verify_vulkan_log.py
      tests/library/platform/android/verify_gles3_log.py
      tests/library/platform/android/run_device.py
      tests/library/platform/ios/run_device.py
"""
from __future__ import annotations

import argparse
import ast
from dataclasses import dataclass
import json
import os
from pathlib import Path
import re
import stat
import sys
from typing import Any

ALL_STREAMS = ("NOVA_ANDROID", "NOVA_VULKAN", "NOVA_GLES3", "NOVA_IOS", "NOVA_METAL")

CPP_SOURCES: dict[str, dict[str, Any]] = {
    "shells/android/library/host.cpp": {
        "allowedStreams": ("NOVA_ANDROID",),
        "forbiddenStreams": ("NOVA_IOS", "NOVA_METAL", "NOVA_VULKAN", "NOVA_GLES3"),
    },
    "shells/android/library/native_activity.cpp": {
        "allowedStreams": ("NOVA_ANDROID",),
        "forbiddenStreams": ("NOVA_IOS", "NOVA_METAL", "NOVA_VULKAN", "NOVA_GLES3"),
    },
    "engine/rendering/library/src/vulkan.cpp": {
        "allowedStreams": ("NOVA_VULKAN",),
        "forbiddenStreams": ("NOVA_GLES3", "NOVA_IOS", "NOVA_METAL", "NOVA_ANDROID"),
    },
    "engine/rendering/library/src/gles3.cpp": {
        "allowedStreams": ("NOVA_GLES3",),
        "forbiddenStreams": ("NOVA_VULKAN", "NOVA_IOS", "NOVA_METAL", "NOVA_ANDROID"),
    },
    "engine/rendering/library/src/metal.mm": {
        "allowedStreams": ("NOVA_METAL",),
        "forbiddenStreams": ("NOVA_VULKAN", "NOVA_GLES3", "NOVA_ANDROID"),
    },
    "shells/ios/library/host.mm": {
        "allowedStreams": ("NOVA_IOS", "NOVA_METAL"),
        "forbiddenStreams": ("NOVA_ANDROID", "NOVA_VULKAN", "NOVA_GLES3"),
    },
}

PYTHON_VERIFIERS = (
    "tests/library/platform/android/verify_vulkan_log.py",
    "tests/library/platform/android/verify_gles3_log.py",
    "tests/library/platform/android/run_device.py",
    "tests/library/platform/ios/run_device.py",
)

_PRI_MAP: dict[str, str] = {
    "PRIu64": "llu",
    "PRIu32": "u",
    "PRIu16": "u",
    "PRIu8": "u",
    "PRId64": "lld",
    "PRId32": "d",
    "PRIi64": "lld",
    "PRIi32": "d",
    "PRIx64": "llx",
    "PRIx32": "x",
    "PRIX64": "llX",
    "PRIX32": "X",
}

_STREAM_PREFIX_RE = re.compile(r"\b(NOVA_ANDROID|NOVA_VULKAN|NOVA_GLES3|NOVA_IOS|NOVA_METAL)\b")
_INT_FMT_RE = re.compile(r"^%(?:hh|h|ll|l|z|t|j)?[diuxXo]$")
_FLOAT_FMT_RE = re.compile(r"^%[-+#0 ]*\d*(?:\.\d+)?[fFeEgG]$")
_HEX_U32_FMT_RE = re.compile(r"^0x%(?:l|ll)?[xX]$")

_PY_REQUIRE_TYPE_MAP: dict[str, str] = {
    "_require_bool": "bool",
    "_require_int": "int",
    "_require_uint": "int",
    "_require_str": "string",
    "_require_hex_u32": "hex_u32",
    "_require_hex64": "string",
}

_ANDROID_FLAG_MAP = {
    "kFocus": "FLAG_FOCUS",
    "kVisible": "FLAG_VISIBLE",
    "kLost": "FLAG_LOST",
    "kSized": "FLAG_SIZED",
    "kCancel": "FLAG_CANCEL",
}

_IOS_FLAG_MAP = {
    "NOVA_IOS_FLAG_FOCUS": "FLAG_FOCUS",
    "NOVA_IOS_FLAG_VISIBLE": "FLAG_VISIBLE",
    "NOVA_IOS_FLAG_LOST": "FLAG_LOST",
    "NOVA_IOS_FLAG_SIZED": "FLAG_SIZED",
    "NOVA_IOS_FLAG_CANCEL": "FLAG_CANCEL",
    "NOVA_IOS_FLAG_INTERRUPTED": "FLAG_INTERRUPTED",
}


class SchemaParityError(ValueError):
    """Raised on fatal path/input errors before audit findings can be evaluated."""


@dataclass
class Finding:
    code: str
    severity: str
    stream: str
    source: str
    message: str
    line: int | None = None

    def to_dict(self) -> dict[str, Any]:
        out: dict[str, Any] = {
            "code": self.code,
            "severity": self.severity,
            "stream": self.stream,
            "source": self.source,
            "message": self.message,
        }
        if self.line is not None:
            out["line"] = self.line
        return out


@dataclass
class EmittedRecord:
    stream: str
    event: str | None
    fields: dict[str, str]
    source: str
    line: int
    raw_template: str


def _reject_drive_relative(path: Path | str) -> None:
    raw = str(path)
    if len(raw) >= 2 and raw[0].isalpha() and raw[1] == ":" and (len(raw) == 2 or raw[2] not in ("/", "\\")):
        raise SchemaParityError(f"drive-relative path rejected: {raw!r}")


def _check_plain(path: Path, *, expect_dir: bool = False) -> None:
    """Reject symlinks, Windows reparse points/junctions, and mismatched file types BEFORE .resolve()."""
    _reject_drive_relative(path)
    if not os.path.lexists(path):
        raise SchemaParityError(f"missing path: {path}")
    st = path.lstat()
    reparse = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    if stat.S_ISLNK(st.st_mode) or (getattr(st, "st_file_attributes", 0) & reparse):
        raise SchemaParityError(f"symlink or reparse point rejected: {path}")
    if expect_dir:
        if not stat.S_ISDIR(st.st_mode):
            raise SchemaParityError(f"expected directory: {path}")
    else:
        if not stat.S_ISREG(st.st_mode):
            raise SchemaParityError(f"expected regular file: {path}")


# ---------------------------------------------------------------------------
# C / C++ / ObjC++ lexer & printf JSON template extractor
# ---------------------------------------------------------------------------

def _unescape_c_string(raw: str) -> str:
    out: list[str] = []
    i = 0
    n = len(raw)
    escapes = {
        '"': '"',
        "'": "'",
        "\\": "\\",
        "n": "\n",
        "r": "\r",
        "t": "\t",
        "0": "\0",
    }
    while i < n:
        ch = raw[i]
        if ch == "\\" and i + 1 < n:
            nxt = raw[i + 1]
            out.append(escapes.get(nxt, nxt))
            i += 2
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def _extract_c_string_groups(source: str) -> list[tuple[int, str]]:
    """Tokenize C/C++/ObjC++ and concatenate adjacent string literals + PRI* macros."""
    tokens: list[tuple[str, str, int]] = []  # (kind, text, line)
    i = 0
    n = len(source)
    line = 1

    while i < n:
        ch = source[i]
        if ch == "\n":
            line += 1
            i += 1
            continue
        if ch in " \t\r\f\v":
            i += 1
            continue
        # Line comment
        if ch == "/" and i + 1 < n and source[i + 1] == "/":
            i += 2
            while i < n and source[i] != "\n":
                i += 1
            continue
        # Block comment
        if ch == "/" and i + 1 < n and source[i + 1] == "*":
            i += 2
            while i + 1 < n and not (source[i] == "*" and source[i + 1] == "/"):
                if source[i] == "\n":
                    line += 1
                i += 1
            i = min(n, i + 2)
            continue
        # Char literal
        if ch == "'":
            i += 1
            while i < n:
                if source[i] == "\\":
                    i += 2
                elif source[i] == "'":
                    i += 1
                    break
                else:
                    if source[i] == "\n":
                        line += 1
                    i += 1
            tokens.append(("OTHER", "'c'", line))
            continue
        # String literal (skip ObjC @"..." prefix marker '@' cleanly)
        if ch == '"':
            start_line = line
            i += 1
            buf: list[str] = []
            while i < n:
                c = source[i]
                if c == "\\" and i + 1 < n:
                    buf.append(c)
                    buf.append(source[i + 1])
                    if source[i + 1] == "\n":
                        line += 1
                    i += 2
                elif c == '"':
                    i += 1
                    break
                else:
                    if c == "\n":
                        line += 1
                    buf.append(c)
                    i += 1
            tokens.append(("STR", _unescape_c_string("".join(buf)), start_line))
            continue
        # Identifier
        if ch.isalpha() or ch == "_":
            start_line = line
            j = i + 1
            while j < n and (source[j].isalnum() or source[j] == "_"):
                j += 1
            ident = source[i:j]
            tokens.append(("IDENT", ident, start_line))
            i = j
            continue
        tokens.append(("OTHER", ch, line))
        i += 1

    # Merge adjacent STR and PRI* format macro IDENT tokens
    merged: list[tuple[int, str]] = []
    idx = 0
    m = len(tokens)
    while idx < m:
        kind, text, start_line = tokens[idx]
        if kind != "STR":
            idx += 1
            continue
        parts = [text]
        idx += 1
        while idx < m:
            nk, nt, _ = tokens[idx]
            if nk == "STR":
                parts.append(nt)
                idx += 1
            elif nk == "IDENT" and nt in _PRI_MAP:
                parts.append(_PRI_MAP[nt])
                idx += 1
            else:
                break
        merged.append((start_line, "".join(parts)))
    return merged


def _parse_json_template(template: str, stream: str, source: str, line: int) -> tuple[dict[str, str], str | None, list[Finding]]:
    """Parse a printf-formatted JSON object template into {field: type} + literal event name."""
    findings: list[Finding] = []
    s = template.strip()
    if not (s.startswith("{") and s.endswith("}")):
        findings.append(Finding(
            "MALFORMED_CPP_JSON_TEMPLATE", "error", stream, source,
            f"JSON template does not start/end with braces: {template!r}", line,
        ))
        return {}, None, findings

    inner = s[1:-1].strip()
    if not inner:
        findings.append(Finding(
            "EMPTY_CPP_JSON_TEMPLATE", "error", stream, source,
            "emitted JSON template is empty", line,
        ))
        return {}, None, findings

    fields: dict[str, str] = {}
    event_name: str | None = None
    i = 0
    n = len(inner)

    def skip_ws(pos: int) -> int:
        while pos < n and inner[pos] in " \t\r\n":
            pos += 1
        return pos

    def read_quoted(pos: int) -> tuple[str | None, int]:
        if pos >= n or inner[pos] != '"':
            return None, pos
        pos += 1
        buf: list[str] = []
        while pos < n:
            ch = inner[pos]
            if ch == "\\" and pos + 1 < n:
                buf.append(inner[pos + 1])
                pos += 2
            elif ch == '"':
                return "".join(buf), pos + 1
            else:
                buf.append(ch)
                pos += 1
        return None, pos

    while i < n:
        i = skip_ws(i)
        key, i = read_quoted(i)
        if key is None or not key:
            findings.append(Finding(
                "MALFORMED_CPP_JSON_KEY", "error", stream, source,
                f"expected quoted JSON key at offset {i} in {template!r}", line,
            ))
            return fields, event_name, findings
        i = skip_ws(i)
        if i >= n or inner[i] != ":":
            findings.append(Finding(
                "MALFORMED_CPP_JSON_COLON", "error", stream, source,
                f"expected ':' after key {key!r} in {template!r}", line,
            ))
            return fields, event_name, findings
        i = skip_ws(i + 1)

        if key in fields:
            findings.append(Finding(
                "DUPLICATE_CPP_JSON_KEY", "error", stream, source,
                f"duplicate JSON key {key!r} in emitted C++ template", line,
            ))

        if i < n and inner[i] == '"':
            val_str, i = read_quoted(i)
            if val_str is None:
                findings.append(Finding(
                    "MALFORMED_CPP_JSON_VALUE", "error", stream, source,
                    f"unterminated string value for key {key!r}", line,
                ))
                return fields, event_name, findings
            if _HEX_U32_FMT_RE.fullmatch(val_str):
                val_type = "hex_u32"
            else:
                val_type = "string"
                if key == "event" and "%" not in val_str:
                    event_name = val_str
            fields[key] = val_type
        else:
            start = i
            while i < n and inner[i] not in ",}":
                i += 1
            raw_val = inner[start:i].strip()
            if raw_val in ("%s", "true", "false"):
                val_type = "bool"
            elif _INT_FMT_RE.fullmatch(raw_val) or re.fullmatch(r"-?\d+", raw_val):
                val_type = "int"
            elif _FLOAT_FMT_RE.fullmatch(raw_val):
                val_type = "float"
            else:
                findings.append(Finding(
                    "INVALID_CPP_JSON_VALUE_TOKEN", "error", stream, source,
                    f"unrecognized unquoted JSON value token {raw_val!r} for key {key!r}", line,
                ))
                val_type = "unknown"
            fields[key] = val_type

        i = skip_ws(i)
        if i < n:
            if inner[i] != ",":
                findings.append(Finding(
                    "MALFORMED_CPP_JSON_SEPARATOR", "error", stream, source,
                    f"expected ',' after value for key {key!r} in {template!r}", line,
                ))
                return fields, event_name, findings
            i += 1
            if skip_ws(i) >= n:
                findings.append(Finding(
                    "TRAILING_COMMA_CPP_JSON", "error", stream, source,
                    f"trailing comma after key {key!r} in {template!r}", line,
                ))
                return fields, event_name, findings

    return fields, event_name, findings


def extract_cpp_log_schemas(source_text: str, rel_path: str) -> tuple[list[EmittedRecord], list[Finding]]:
    """Extract all NOVA_* JSON log templates emitted in one C++/ObjC++ source file."""
    records: list[EmittedRecord] = []
    findings: list[Finding] = []
    for line, lit in _extract_c_string_groups(source_text):
        matches = list(_STREAM_PREFIX_RE.finditer(lit))
        if not matches:
            continue
        if len(matches) > 1:
            findings.append(Finding(
                "MULTIPLE_STREAMS_IN_LITERAL", "error", matches[0].group(1), rel_path,
                f"multiple NOVA_* stream markers in one string literal: {lit!r}", line,
            ))
            continue
        match = matches[0]
        stream = match.group(1)
        tail = lit[match.end():].strip()
        if not tail.startswith("{"):
            # Skip non-JSON diagnostic strings only if there's no JSON-like payload; flag malformed JSON starts
            if "{" in tail or "}" in tail:
                findings.append(Finding(
                    "MALFORMED_CPP_LOG_MARKER", "error", stream, rel_path,
                    f"malformed JSON payload after {stream}: {lit!r}", line,
                ))
            continue
        fields, event_name, tpl_findings = _parse_json_template(tail, stream, rel_path, line)
        findings.extend(tpl_findings)
        records.append(EmittedRecord(
            stream=stream,
            event=event_name,
            fields=fields,
            source=rel_path,
            line=line,
            raw_template=tail,
        ))
    return records, findings


# ---------------------------------------------------------------------------
# Python AST verifier schema & consumer field extractors
# ---------------------------------------------------------------------------

def _eval_string_collection(node: ast.AST) -> set[str] | None:
    if isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and node.func.id in ("frozenset", "set"):
        if len(node.args) == 1:
            return _eval_string_collection(node.args[0])
        return None
    if isinstance(node, (ast.Set, ast.Tuple, ast.List)):
        out: set[str] = set()
        for elt in node.elts:
            if isinstance(elt, ast.Constant) and type(elt.value) is str:
                out.add(elt.value)
            else:
                return None
        return out
    return None


def _extract_module_constants(tree: ast.Module) -> dict[str, Any]:
    consts: dict[str, Any] = {}
    for stmt in tree.body:
        target_name: str | None = None
        value: ast.AST | None = None
        if isinstance(stmt, ast.Assign) and len(stmt.targets) == 1 and isinstance(stmt.targets[0], ast.Name):
            target_name = stmt.targets[0].id
            value = stmt.value
        elif isinstance(stmt, ast.AnnAssign) and isinstance(stmt.target, ast.Name) and stmt.value is not None:
            target_name = stmt.target.id
            value = stmt.value
        if target_name is None or value is None:
            continue

        if isinstance(value, ast.Constant) and type(value.value) in (int, str, bool):
            consts[target_name] = value.value
            continue

        coll = _eval_string_collection(value)
        if coll is not None:
            consts[target_name] = coll
            continue

        if isinstance(value, ast.Dict):
            mapping: dict[str, set[str]] = {}
            ok = True
            for k, v in zip(value.keys, value.values):
                if isinstance(k, ast.Constant) and type(k.value) is str:
                    vcoll = _eval_string_collection(v)
                    if vcoll is not None:
                        mapping[k.value] = vcoll
                        continue
                ok = False
                break
            if ok and mapping:
                consts[target_name] = mapping
    return consts


def _collect_dict_key_accesses(node: ast.AST, var_names: set[str]) -> set[str]:
    """Collect string keys accessed on any dict variable in var_names via [], .get(), or 'k' in var."""
    keys: set[str] = set()
    for sub in ast.walk(node):
        # var["key"]
        if (
            isinstance(sub, ast.Subscript)
            and isinstance(sub.value, ast.Name)
            and sub.value.id in var_names
            and isinstance(sub.slice, ast.Constant)
            and type(sub.slice.value) is str
        ):
            keys.add(sub.slice.value)
        # var.get("key", ...)
        elif (
            isinstance(sub, ast.Call)
            and isinstance(sub.func, ast.Attribute)
            and sub.func.attr == "get"
            and isinstance(sub.func.value, ast.Name)
            and sub.func.value.id in var_names
            and sub.args
            and isinstance(sub.args[0], ast.Constant)
            and type(sub.args[0].value) is str
        ):
            keys.add(sub.args[0].value)
        # "key" in var / "key" not in var
        elif isinstance(sub, ast.Compare) and len(sub.ops) == 1 and isinstance(sub.ops[0], (ast.In, ast.NotIn)):
            if (
                isinstance(sub.left, ast.Constant)
                and type(sub.left.value) is str
                and len(sub.comparators) == 1
                and isinstance(sub.comparators[0], ast.Name)
                and sub.comparators[0].id in var_names
            ):
                keys.add(sub.left.value)
    return keys


def _collect_require_types(node: ast.AST, payload_var: str = "payload") -> dict[str, str]:
    """Extract {field: expected_type} from _require_bool/_require_int/_require_uint/_require_str/_require_hex* calls."""
    out: dict[str, str] = {}
    for sub in ast.walk(node):
        if not (isinstance(sub, ast.Call) and isinstance(sub.func, ast.Name)):
            continue
        fn = sub.func.id
        if fn not in _PY_REQUIRE_TYPE_MAP:
            continue
        if len(sub.args) >= 2 and isinstance(sub.args[0], ast.Name) and sub.args[0].id == payload_var:
            if isinstance(sub.args[1], ast.Constant) and type(sub.args[1].value) is str:
                out[sub.args[1].value] = _PY_REQUIRE_TYPE_MAP[fn]
        # Also catch dict comprehension over tuple of counter names:
        # {name: _require_uint(payload, name, ...) for name in ("sdkCalls", ...)}
    for sub in ast.walk(node):
        if isinstance(sub, ast.DictComp) and isinstance(sub.value, ast.Call) and isinstance(sub.value.func, ast.Name):
            fn = sub.value.func.id
            if fn in _PY_REQUIRE_TYPE_MAP and len(sub.generators) == 1:
                gen = sub.generators[0]
                if isinstance(gen.iter, (ast.Tuple, ast.List)):
                    for elt in gen.iter.elts:
                        if isinstance(elt, ast.Constant) and type(elt.value) is str:
                            out[elt.value] = _PY_REQUIRE_TYPE_MAP[fn]
    return out


def _find_function(tree: ast.Module, name: str) -> ast.FunctionDef | None:
    for stmt in tree.body:
        if isinstance(stmt, ast.FunctionDef) and stmt.name == name:
            return stmt
    return None


def _extract_event_branches_from_if_chain(if_node: ast.If, name_var: str) -> dict[str, list[ast.stmt]]:
    """Extract {event_name: body_stmts} from an if/elif chain comparing `name_var == "..."`."""
    branches: dict[str, list[ast.stmt]] = {}
    cur: ast.If | None = if_node
    while cur is not None:
        test = cur.test
        if (
            isinstance(test, ast.Compare)
            and isinstance(test.left, ast.Name)
            and test.left.id == name_var
            and len(test.ops) == 1
            and isinstance(test.ops[0], ast.Eq)
            and len(test.comparators) == 1
            and isinstance(test.comparators[0], ast.Constant)
            and type(test.comparators[0].value) is str
        ):
            branches[test.comparators[0].value] = cur.body
        if len(cur.orelse) == 1 and isinstance(cur.orelse[0], ast.If):
            cur = cur.orelse[0]
        else:
            break
    return branches


def _extract_strict_verifier_types(tree: ast.Module) -> tuple[dict[str, str], dict[str, dict[str, str]]]:
    """Extract Vulkan & per-event Android expected field types from verify_{vulkan,gles3}_log.py."""
    vk_types: dict[str, str] = {}
    vk_fn = _find_function(tree, "validate_vulkan_event")
    if vk_fn is not None:
        vk_types = _collect_require_types(vk_fn, "payload")

    and_types: dict[str, dict[str, str]] = {}
    and_fn = _find_function(tree, "_validate_android_event")
    if and_fn is not None:
        # Match sequential `if event == "...":` blocks + final fallback `release` block
        seen_events: set[str] = set()
        last_if_idx = -1
        for idx, stmt in enumerate(and_fn.body):
            if (
                isinstance(stmt, ast.If)
                and isinstance(stmt.test, ast.Compare)
                and isinstance(stmt.test.left, ast.Name)
                and stmt.test.left.id == "event"
                and len(stmt.test.ops) == 1
                and isinstance(stmt.test.ops[0], ast.Eq)
                and len(stmt.test.comparators) == 1
                and isinstance(stmt.test.comparators[0], ast.Constant)
                and type(stmt.test.comparators[0].value) is str
            ):
                ev = stmt.test.comparators[0].value
                seen_events.add(ev)
                types_map = _collect_require_types(stmt, "payload")
                types_map.setdefault("event", "string")
                and_types[ev] = types_map
                last_if_idx = idx
        # Remaining statements after last `if event == ...:` handle the final event ("release")
        if last_if_idx >= 0 and last_if_idx + 1 < len(and_fn.body):
            tail_mod = ast.Module(body=and_fn.body[last_if_idx + 1:], type_ignores=[])
            tail_types = _collect_require_types(tail_mod, "payload")
            if tail_types:
                tail_types.setdefault("event", "string")
                and_types["release"] = tail_types
    return vk_types, and_types


def _extract_runner_consumers(
    tree: ast.Module,
    *,
    device_fn_name: str = "verify_device_logs",
    secondary_fn_name: str | None = None,
    parse_fn_name: str | None = None,
) -> dict[str, Any]:
    """Extract event names and accessed JSON keys from run_device.py AST."""
    secondary_keys: set[str] = set()
    if secondary_fn_name is not None:
        sec_fn = _find_function(tree, secondary_fn_name)
        if sec_fn is not None:
            secondary_keys = _collect_dict_key_accesses(sec_fn, {"evt"})

    color_keys: set[str] = set()
    color_fn = _find_function(tree, "_color_label")
    if color_fn is not None:
        color_keys = _collect_dict_key_accesses(color_fn, {"event"})

    event_keys: dict[str, set[str]] = {}
    if parse_fn_name is not None:
        parse_fn = _find_function(tree, parse_fn_name)
        if parse_fn is not None:
            for sub in ast.walk(parse_fn):
                if (
                    isinstance(sub, ast.If)
                    and isinstance(sub.test, ast.Compare)
                    and isinstance(sub.test.left, ast.Call)
                    and isinstance(sub.test.left.func, ast.Attribute)
                    and sub.test.left.func.attr == "get"
                    and sub.test.left.args
                    and isinstance(sub.test.left.args[0], ast.Constant)
                    and sub.test.left.args[0].value == "event"
                    and len(sub.test.comparators) == 1
                    and isinstance(sub.test.comparators[0], ast.Constant)
                    and type(sub.test.comparators[0].value) is str
                ):
                    ev_name = sub.test.comparators[0].value
                    event_keys[ev_name] = {"event"} | _collect_dict_key_accesses(sub, {"payload"})

    dev_fn = _find_function(tree, device_fn_name)
    if dev_fn is not None:
        # Application event accessed via app_evt
        app_keys = _collect_dict_key_accesses(dev_fn, {"app_evt"})
        if app_keys:
            event_keys["application"] = {"event"} | app_keys

        # Find main event dispatch `if name == "...": ... elif ...` inside verify_device_logs
        for sub in ast.walk(dev_fn):
            if isinstance(sub, ast.If):
                branches = _extract_event_branches_from_if_chain(sub, "name")
                if len(branches) >= 3:
                    for ev_name, body in branches.items():
                        mod = ast.Module(body=body, type_ignores=[])
                        used = {"event"} | _collect_dict_key_accesses(mod, {"evt"})
                        # If _color_label(evt) is called in this branch, include color keys
                        for call in ast.walk(mod):
                            if (
                                isinstance(call, ast.Call)
                                and isinstance(call.func, ast.Name)
                                and call.func.id == "_color_label"
                            ):
                                used |= color_keys
                        event_keys[ev_name] = event_keys.get(ev_name, set()) | used
                    break

    return {
        "secondaryKeys": secondary_keys,
        "eventKeys": event_keys,
    }


def _extract_cpp_flag_consts(source_text: str, names: set[str]) -> dict[str, int]:
    """Extract constexpr int kFlag = N; or #define FLAG N from C/C++ source."""
    found: dict[str, int] = {}
    for name in names:
        m = re.search(rf"\bconstexpr\s+int\s+{re.escape(name)}\s*=\s*(\d+)\s*;", source_text)
        if m:
            found[name] = int(m.group(1))
            continue
        m2 = re.search(rf"^\s*#\s*define\s+{re.escape(name)}\s+(\d+)\b", source_text, re.MULTILINE)
        if m2:
            found[name] = int(m2.group(1))
    return found


def _types_compatible(cpp_type: str, py_type: str) -> bool:
    return cpp_type == py_type


# ---------------------------------------------------------------------------
# Full cross-language schema parity audit
# ---------------------------------------------------------------------------

def audit_repo(repo_root: Path) -> dict[str, Any]:
    """Run full cross-language log schema parity scan across C++/ObjC++ & Python verifiers."""
    _check_plain(repo_root, expect_dir=True)
    root = repo_root.resolve()

    findings: list[Finding] = []
    emitted_by_stream: dict[str, list[EmittedRecord]] = {s: [] for s in ALL_STREAMS}
    cpp_texts: dict[str, str] = {}

    # 1. Parse all C++/ObjC++ emitter sources
    for rel_path, rules in CPP_SOURCES.items():
        full_path = root / rel_path
        if not os.path.lexists(full_path):
            findings.append(Finding(
                "MISSING_CPP_SOURCE", "error", "ALL", rel_path,
                f"required C++/ObjC++ source missing: {rel_path}",
            ))
            continue
        _check_plain(full_path, expect_dir=False)
        text = full_path.read_text(encoding="utf-8")
        cpp_texts[rel_path] = text
        recs, parse_findings = extract_cpp_log_schemas(text, rel_path)
        findings.extend(parse_findings)
        for rec in recs:
            if rec.stream in rules["forbiddenStreams"]:
                findings.append(Finding(
                    "BACKEND_STREAM_ISOLATION_VIOLATION", "error", rec.stream, rel_path,
                    f"{rel_path} must not emit {rec.stream} log records", rec.line,
                ))
            emitted_by_stream[rec.stream].append(rec)

    # 2. Consolidate emitted schemas per (stream, event) and verify multi-site consistency
    canonical: dict[str, dict[str | None, EmittedRecord]] = {s: {} for s in ALL_STREAMS}
    for stream, recs in emitted_by_stream.items():
        for rec in recs:
            if stream in ("NOVA_ANDROID", "NOVA_IOS") and rec.event is None:
                findings.append(Finding(
                    "MISSING_EVENT_LITERAL", "error", stream, rec.source,
                    f"{stream} log record missing literal 'event' field", rec.line,
                ))
            prev = canonical[stream].get(rec.event)
            if prev is None:
                canonical[stream][rec.event] = rec
            else:
                if set(prev.fields.keys()) != set(rec.fields.keys()) or prev.fields != rec.fields:
                    findings.append(Finding(
                        "INCONSISTENT_MULTI_SITE_SCHEMA", "error", stream, rec.source,
                        f"inconsistent emitted schema for {stream} event={rec.event!r} between "
                        f"{prev.source}:{prev.line} and {rec.source}:{rec.line}",
                        rec.line,
                    ))

    # Require baseline Android Vulkan, Android host, and iOS host emitters to exist
    if not canonical["NOVA_VULKAN"]:
        findings.append(Finding(
            "MISSING_EMITTER", "error", "NOVA_VULKAN", "engine/rendering/library/src/vulkan.cpp",
            "no NOVA_VULKAN JSON emitter found in vulkan.cpp",
        ))
    if not canonical["NOVA_ANDROID"]:
        findings.append(Finding(
            "MISSING_EMITTER", "error", "NOVA_ANDROID", "shells/android/library/host.cpp",
            "no NOVA_ANDROID JSON emitters found in host.cpp",
        ))
    if not canonical["NOVA_IOS"]:
        findings.append(Finding(
            "MISSING_EMITTER", "error", "NOVA_IOS", "shells/ios/library/host.mm",
            "no NOVA_IOS JSON emitters found in host.mm",
        ))

    # 3. Parse all 4 Python verifiers via AST
    py_trees: dict[str, ast.Module] = {}
    py_consts: dict[str, dict[str, Any]] = {}
    for rel_path in PYTHON_VERIFIERS:
        full_path = root / rel_path
        if not os.path.lexists(full_path):
            findings.append(Finding(
                "MISSING_PYTHON_VERIFIER", "error", "ALL", rel_path,
                f"required Python verifier missing: {rel_path}",
            ))
            continue
        _check_plain(full_path, expect_dir=False)
        src = full_path.read_text(encoding="utf-8")
        try:
            tree = ast.parse(src, filename=rel_path)
        except SyntaxError as exc:
            findings.append(Finding(
                "PYTHON_SYNTAX_ERROR", "error", "ALL", rel_path,
                f"cannot parse {rel_path}: {exc}", exc.lineno,
            ))
            continue
        py_trees[rel_path] = tree
        py_consts[rel_path] = _extract_module_constants(tree)

    # 4. Strict 1:1 schema + type parity: verify_vulkan_log.py vs vulkan.cpp & host.cpp
    vk_py = "tests/library/platform/android/verify_vulkan_log.py"
    if vk_py in py_trees:
        consts = py_consts[vk_py]
        vk_py_types, and_py_types = _extract_strict_verifier_types(py_trees[vk_py])

        # 4a. NOVA_VULKAN keys + types
        cpp_vk = canonical["NOVA_VULKAN"].get(None)
        py_vk_keys = consts.get("VULKAN_KEYS")
        if not isinstance(py_vk_keys, set):
            findings.append(Finding(
                "MISSING_VERIFIER_SCHEMA", "error", "NOVA_VULKAN", vk_py,
                "VULKAN_KEYS constant missing in verify_vulkan_log.py",
            ))
        elif cpp_vk is not None:
            cpp_keys = set(cpp_vk.fields.keys())
            missing_in_py = sorted(cpp_keys - py_vk_keys)
            extra_in_py = sorted(py_vk_keys - cpp_keys)
            if missing_in_py or extra_in_py:
                findings.append(Finding(
                    "VULKAN_SCHEMA_DRIFT", "error", "NOVA_VULKAN", vk_py,
                    f"VULKAN_KEYS disagrees with {cpp_vk.source}:{cpp_vk.line} "
                    f"(missing_in_verifier={missing_in_py}, extra_in_verifier={extra_in_py})",
                ))
            for k, cpp_t in sorted(cpp_vk.fields.items()):
                py_t = vk_py_types.get(k)
                if py_t is not None and not _types_compatible(cpp_t, py_t):
                    findings.append(Finding(
                        "VULKAN_TYPE_DRIFT", "error", "NOVA_VULKAN", vk_py,
                        f"NOVA_VULKAN field {k!r} type mismatch: C++ emits {cpp_t!r}, verifier requires {py_t!r}",
                        cpp_vk.line,
                    ))

        # 4b. NOVA_ANDROID keys + types in verify_vulkan_log.py
        _compare_strict_android_schema(canonical["NOVA_ANDROID"], consts.get("ANDROID_EVENT_KEYS"), and_py_types, vk_py, findings)

    # 5. Strict 1:1 schema + type parity: verify_gles3_log.py vs host.cpp
    gles_py = "tests/library/platform/android/verify_gles3_log.py"
    if gles_py in py_trees:
        consts = py_consts[gles_py]
        context = canonical["NOVA_GLES3"].get(None)
        expected = consts.get("GLES3_CONTEXT_KEYS")
        if context is None:
            findings.append(Finding("GLES3_MISSING_EMITTER", "error", "NOVA_GLES3", gles_py,
                                    "missing NOVA_GLES3 actual window context record"))
        elif expected != set(context.fields):
            findings.append(Finding("GLES3_SCHEMA_DRIFT", "error", "NOVA_GLES3", gles_py,
                                    f"GLES3_CONTEXT_KEYS disagrees with {context.source}:{context.line}"))
        else:
            for key, actual in context.fields.items():
                field_type = ("bool" if key in ("realEgl", "pbuffer") else
                              "int" if key in ("width", "height", "targetGeneration") else "string")
                if actual != field_type:
                    findings.append(Finding("GLES3_TYPE_DRIFT", "error", "NOVA_GLES3", context.source,
                                            f"expected {key} to be {field_type}, found {actual}", context.line))
        _, and_py_types = _extract_strict_verifier_types(py_trees[gles_py])
        _compare_strict_android_schema(canonical["NOVA_ANDROID"], consts.get("ANDROID_EVENT_KEYS"), and_py_types, gles_py, findings)

    # 6. Consumer AST parity: tests/library/platform/android/run_device.py
    and_runner = "tests/library/platform/android/run_device.py"
    if and_runner in py_trees:
        consumed = _extract_runner_consumers(
            py_trees[and_runner],
            device_fn_name="verify_device_logs",
            secondary_fn_name="_verify_vulkan_negotiations",
        )
        # 6a. NOVA_VULKAN fields consumed by android/run_device.py
        cpp_vk = canonical["NOVA_VULKAN"].get(None)
        if cpp_vk is not None:
            cpp_keys = set(cpp_vk.fields.keys())
            used_vk = consumed["secondaryKeys"]
            unknown_vk = sorted(used_vk - cpp_keys)
            if unknown_vk:
                findings.append(Finding(
                    "RUNNER_UNKNOWN_VULKAN_FIELD", "error", "NOVA_VULKAN", and_runner,
                    f"_verify_vulkan_negotiations accesses fields not emitted by vulkan.cpp: {unknown_vk}",
                ))
            if not used_vk:
                findings.append(Finding(
                    "RUNNER_EMPTY_VULKAN_CONSUMER", "error", "NOVA_VULKAN", and_runner,
                    "no NOVA_VULKAN field accesses found in _verify_vulkan_negotiations",
                ))
        # 6b. NOVA_ANDROID events & fields consumed by android/run_device.py
        _compare_consumer_events(
            "NOVA_ANDROID", canonical["NOVA_ANDROID"], consumed["eventKeys"], and_runner, findings
        )

    # 7. Consumer AST parity: tests/library/platform/ios/run_device.py
    ios_runner = "tests/library/platform/ios/run_device.py"
    metal_consumed_fields: list[str] = []
    if ios_runner in py_trees:
        consumed_ios = _extract_runner_consumers(
            py_trees[ios_runner],
            device_fn_name="verify_device_logs",
            secondary_fn_name="_verify_metal_records",
            parse_fn_name="parse_ios_logs",
        )
        # 7a. NOVA_IOS events & fields consumed by ios/run_device.py
        _compare_consumer_events(
            "NOVA_IOS", canonical["NOVA_IOS"], consumed_ios["eventKeys"], ios_runner, findings
        )
        # 7b. The iOS host must report the active Metal device after readback.
        used_metal = consumed_ios["secondaryKeys"]
        metal_consumed_fields = sorted(used_metal)
        if not used_metal:
            findings.append(Finding(
                "RUNNER_EMPTY_METAL_CONSUMER", "error", "NOVA_METAL", ios_runner,
                "no NOVA_METAL field accesses found in _verify_metal_records",
            ))
        cpp_metal = canonical["NOVA_METAL"].get(None)
        if cpp_metal is None:
            findings.append(Finding(
                "METAL_MISSING_EMITTER", "error", "NOVA_METAL", ios_runner,
                "no NOVA_METAL capability record produced for ios/run_device.py",
            ))
        else:
            cpp_mkeys = set(cpp_metal.fields.keys())
            # Required NOVA_METAL fields in _verify_metal_records: ready, gpuFamily, mslVersion, osVersion, deviceName
            required_metal = {"ready", "gpuFamily", "mslVersion", "osVersion", "deviceName"}
            missing_req = sorted(required_metal - cpp_mkeys)
            if missing_req:
                findings.append(Finding(
                    "METAL_MISSING_REQUIRED_FIELD", "error", "NOVA_METAL", cpp_metal.source,
                    f"NOVA_METAL emitter missing required fields consumed by ios/run_device.py: {missing_req}",
                    cpp_metal.line,
                ))
            unknown_emitted = sorted(cpp_mkeys - used_metal)
            if unknown_emitted:
                findings.append(Finding(
                    "METAL_UNVERIFIED_EMITTED_FIELD", "error", "NOVA_METAL", ios_runner,
                    f"NOVA_METAL fields not handled by _verify_metal_records: {unknown_emitted}",
                    cpp_metal.line,
                ))
            if cpp_metal.fields.get("ready") not in (None, "bool"):
                findings.append(Finding(
                    "METAL_TYPE_DRIFT", "error", "NOVA_METAL", cpp_metal.source,
                    f"NOVA_METAL field 'ready' must be emitted as bool, got {cpp_metal.fields.get('ready')!r}",
                    cpp_metal.line,
                ))

    # 8. Cross-language flag bitmask constant parity (Android & iOS)
    _check_flag_parity(root, cpp_texts, py_consts, findings)

    # Build deterministic summary
    streams_summary: dict[str, Any] = {}
    for stream in ALL_STREAMS:
        if canonical[stream]:
            streams_summary[stream] = {
                "emitterStatus": "emitted_in_source",
                "events": {
                    (ev if ev is not None else "<root>"): {
                        "source": rec.source,
                        "line": rec.line,
                        "fieldCount": len(rec.fields),
                        "fields": dict(sorted(rec.fields.items())),
                    }
                    for ev, rec in sorted(canonical[stream].items(), key=lambda kv: kv[0] or "")
                },
            }
        else:
            entry: dict[str, Any] = {
                "emitterStatus": "not_emitted_in_source",
                "events": {},
            }
            if stream == "NOVA_METAL":
                entry["verifierConsumedFields"] = metal_consumed_fields
            streams_summary[stream] = entry

    return {
        "schema": "nova.platform.android.log_schema_parity.v1",
        "ok": len(findings) == 0,
        "findingCount": len(findings),
        "cppSourcesScanned": len(cpp_texts),
        "pythonVerifiersScanned": len(py_trees),
        "streams": streams_summary,
        "findings": [f.to_dict() for f in findings],
    }


def _compare_strict_android_schema(
    cpp_android: dict[str | None, EmittedRecord],
    py_event_keys: Any,
    py_event_types: dict[str, dict[str, str]],
    verifier_path: str,
    findings: list[Finding],
) -> None:
    if not isinstance(py_event_keys, dict):
        findings.append(Finding(
            "MISSING_VERIFIER_SCHEMA", "error", "NOVA_ANDROID", verifier_path,
            f"ANDROID_EVENT_KEYS constant missing in {verifier_path}",
        ))
        return
    cpp_events = {ev for ev in cpp_android if ev is not None}
    py_events = set(py_event_keys.keys())
    missing_events = sorted(cpp_events - py_events)
    extra_events = sorted(py_events - cpp_events)
    if missing_events or extra_events:
        findings.append(Finding(
            "ANDROID_EVENT_SET_DRIFT", "error", "NOVA_ANDROID", verifier_path,
            f"ANDROID_EVENT_KEYS event set disagrees with host.cpp "
            f"(missing_in_verifier={missing_events}, extra_in_verifier={extra_events})",
        ))
    for ev in sorted(cpp_events & py_events):
        rec = cpp_android[ev]
        cpp_keys = set(rec.fields.keys())
        py_keys = py_event_keys[ev]
        missing_keys = sorted(cpp_keys - py_keys)
        extra_keys = sorted(py_keys - cpp_keys)
        if missing_keys or extra_keys:
            findings.append(Finding(
                "ANDROID_FIELD_SET_DRIFT", "error", "NOVA_ANDROID", verifier_path,
                f"NOVA_ANDROID event {ev!r} keys disagree with {rec.source}:{rec.line} "
                f"(missing_in_verifier={missing_keys}, extra_in_verifier={extra_keys})",
                rec.line,
            ))
        ev_py_types = py_event_types.get(ev, {})
        for k, cpp_t in sorted(rec.fields.items()):
            py_t = ev_py_types.get(k)
            if py_t is not None and not _types_compatible(cpp_t, py_t):
                findings.append(Finding(
                    "ANDROID_TYPE_DRIFT", "error", "NOVA_ANDROID", verifier_path,
                    f"NOVA_ANDROID event {ev!r} field {k!r} type mismatch: C++ emits {cpp_t!r}, verifier requires {py_t!r}",
                    rec.line,
                ))


def _compare_consumer_events(
    stream: str,
    cpp_events_map: dict[str | None, EmittedRecord],
    py_event_keys: dict[str, set[str]],
    verifier_path: str,
    findings: list[Finding],
) -> None:
    cpp_events = {ev for ev in cpp_events_map if ev is not None}
    py_events = set(py_event_keys.keys())
    missing_handlers = sorted(cpp_events - py_events)
    phantom_handlers = sorted(py_events - cpp_events)
    if missing_handlers or phantom_handlers:
        findings.append(Finding(
            "RUNNER_EVENT_SET_DRIFT", "error", stream, verifier_path,
            f"{verifier_path} event handlers disagree with C++/ObjC++ emitters for {stream} "
            f"(unhandled_emitted={missing_handlers}, phantom_handlers={phantom_handlers})",
        ))
    for ev in sorted(cpp_events & py_events):
        rec = cpp_events_map[ev]
        cpp_keys = set(rec.fields.keys())
        used_keys = py_event_keys[ev]
        unknown = sorted(used_keys - cpp_keys)
        if unknown:
            findings.append(Finding(
                "RUNNER_UNKNOWN_FIELD", "error", stream, verifier_path,
                f"{verifier_path} reads {stream} event {ev!r} fields not emitted by {rec.source}:{rec.line}: {unknown}",
                rec.line,
            ))


def _check_flag_parity(
    root: Path,
    cpp_texts: dict[str, str],
    py_consts: dict[str, dict[str, Any]],
    findings: list[Finding],
) -> None:
    # Android flags: shells/android/library/host.cpp & native_activity.cpp vs Android Python verifiers
    host_cpp = "shells/android/library/host.cpp"
    if host_cpp in cpp_texts:
        cpp_flags = _extract_cpp_flag_consts(cpp_texts[host_cpp], set(_ANDROID_FLAG_MAP.keys()))
        for cpp_name, py_name in _ANDROID_FLAG_MAP.items():
            if cpp_name not in cpp_flags:
                findings.append(Finding(
                    "MISSING_CPP_FLAG", "error", "NOVA_ANDROID", host_cpp,
                    f"missing flag constant {cpp_name} in {host_cpp}",
                ))
                continue
            expected_val = cpp_flags[cpp_name]
            # Check native_activity.cpp parity too
            na_cpp = "shells/android/library/native_activity.cpp"
            if na_cpp in cpp_texts:
                na_flags = _extract_cpp_flag_consts(cpp_texts[na_cpp], {cpp_name})
                if cpp_name in na_flags and na_flags[cpp_name] != expected_val:
                    findings.append(Finding(
                        "FLAG_CONSTANT_DRIFT", "error", "NOVA_ANDROID", na_cpp,
                        f"{cpp_name}={na_flags[cpp_name]} disagrees with {host_cpp} ({expected_val})",
                    ))
            # Check all 3 Android Python verifiers
            for py_path in (
                "tests/library/platform/android/verify_vulkan_log.py",
                "tests/library/platform/android/verify_gles3_log.py",
                "tests/library/platform/android/run_device.py",
            ):
                if py_path not in py_consts:
                    continue
                got = py_consts[py_path].get(py_name)
                if got != expected_val:
                    findings.append(Finding(
                        "FLAG_CONSTANT_DRIFT", "error", "NOVA_ANDROID", py_path,
                        f"{py_name}={got!r} disagrees with {host_cpp} {cpp_name}={expected_val}",
                    ))

    # iOS flags: shells/ios/library/host.hpp (if present) vs ios/run_device.py
    ios_hpp_rel = "shells/ios/library/host.hpp"
    ios_hpp = root / ios_hpp_rel
    ios_runner = "tests/library/platform/ios/run_device.py"
    if os.path.lexists(ios_hpp) and ios_runner in py_consts:
        _check_plain(ios_hpp, expect_dir=False)
        hpp_text = ios_hpp.read_text(encoding="utf-8")
        ios_flags = _extract_cpp_flag_consts(hpp_text, set(_IOS_FLAG_MAP.keys()))
        for cpp_name, py_name in _IOS_FLAG_MAP.items():
            if cpp_name not in ios_flags:
                findings.append(Finding(
                    "MISSING_CPP_FLAG", "error", "NOVA_IOS", ios_hpp_rel,
                    f"missing flag macro {cpp_name} in {ios_hpp_rel}",
                ))
                continue
            got = py_consts[ios_runner].get(py_name)
            if got != ios_flags[cpp_name]:
                findings.append(Finding(
                    "FLAG_CONSTANT_DRIFT", "error", "NOVA_IOS", ios_runner,
                    f"{py_name}={got!r} disagrees with {ios_hpp_rel} {cpp_name}={ios_flags[cpp_name]}",
                ))


def main(argv: list[str] | None = None) -> int:
    default_root = Path(__file__).resolve().parents[4]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo-root", type=Path, default=default_root, help="Repository root directory")
    parser.add_argument("--json", action="store_true", help="Emit deterministic JSON report")
    parser.add_argument("--out", type=Path, help="Optional path to write JSON report (must not exist)")
    parser.add_argument("--quiet", action="store_true", help="Suppress human-readable stdout on pass")
    args = parser.parse_args(argv)

    try:
        report = audit_repo(args.repo_root)
    except SchemaParityError as exc:
        print(f"Log schema parity audit error: {exc}", file=sys.stderr)
        return 1

    rendered_json = json.dumps(report, indent=2, sort_keys=True) + "\n"
    if args.out is not None:
        _reject_drive_relative(args.out)
        if os.path.lexists(args.out):
            print(f"Log schema parity audit error: refusing to overwrite {args.out}", file=sys.stderr)
            return 1
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(rendered_json, encoding="utf-8")

    if args.json:
        print(rendered_json, end="")
    elif not (args.quiet and report["ok"]):
        status = "PASS" if report["ok"] else "FAIL"
        streams_emitted = [s for s, info in report["streams"].items() if info["emitterStatus"] == "emitted_in_source"]
        print(
            f"Cross-Language Log Schema Parity Audit: {status} "
            f"(cpp={report['cppSourcesScanned']}, py={report['pythonVerifiersScanned']}, "
            f"emitted_streams={','.join(streams_emitted)}, findings={report['findingCount']})"
        )
        for item in report["findings"]:
            loc = f"{item['source']}:{item['line']}" if "line" in item else item["source"]
            print(f"  [{item['code']}] ({item['stream']}) {loc}: {item['message']}", file=sys.stderr)

    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
