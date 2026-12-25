#!/usr/bin/env python3
"""CORE-27 Scriptable API Coverage, Type-Width, Layout, Optional & Error-Code Auditor.

Audits the formal scriptable C++ contract (`engine/runtime_2d/script_world_api.hpp`)
against:
  * Interpreter daScript bridge (`engine/runtime_2d/script_bridge_das.cpp`)
  * Web/Native NanoAOT module & host (`templates/web/runtime2d_nano_aot_module.das`,
    `templates/web/runtime2d_nano_aot_host.cpp.tmpl`)
  * Runtime script world & presentation commit implementations
    (`engine/runtime_2d/runtime_script_world.cpp`,
     `engine/runtime_2d/runtime_presentation_commands.cpp`)
  * Error-code enums (`engine/foundation/sequence/error.hpp`,
    `engine/runtime_2d/presentation/contract/tickets.hpp`)
  * Input / project builder ID contracts (`engine/input/input_router.hpp`,
    `tools/project_builder/nova_builder/action_map.py`)
  * Binding generator & schema gate (`tools/binding_generator/generate.py`,
    `tools/binding_generator/export_schema.py`,
    `tools/binding_generator/presentation_ops.py`)

Exits 0 in report mode (default) or non-zero under `--strict` whenever any
width truncation, layout mismatch, optional ambiguity, error-code gap, or
missing formal API is detected. Use `--self-test` to verify negative controls
(wrong layout, width truncation, missing API, error/optional drift) and the
patched positive control cleanly in an isolated temp directory.
"""

from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import json
import math
import os
import re
import stat
import tempfile
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Any

HERE = Path(__file__).resolve().parent
DEFAULT_REPO = HERE.parents[1]
MAX_SOURCE_BYTES = 32 * 1024 * 1024
MAX_JSON_BYTES = 32 * 1024 * 1024
_SEVERITY_RANK = {"P0": 0, "P1": 1, "P2": 2}
_CATEGORY_PREFIX = {
    "WIDTH_TRUNCATION": "W",
    "LAYOUT_MISMATCH": "L",
    "OPTIONAL_AMBIGUITY": "O",
    "ERROR_CODE_GAP": "E",
    "MISSING_API": "M",
    "BRIDGE_PARITY_DRIFT": "P",
    "GENERATOR_GAP": "G",
}


@dataclass(frozen=True)
class Finding:
    findingId: str
    category: str  # WIDTH_TRUNCATION | LAYOUT_MISMATCH | OPTIONAL_AMBIGUITY | ERROR_CODE_GAP | MISSING_API | BRIDGE_PARITY_DRIFT | GENERATOR_GAP
    severity: str  # P0 | P1 | P2
    routedCore: str
    symbol: str
    expected: str
    actual: str
    locations: list[str]
    detail: str


@dataclass(frozen=True)
class CoverageRow:
    group: str
    cppMethod: str
    cppReturn: str
    cppParams: str
    interpExposed: bool
    nanoExposed: bool
    bridgeSymbols: list[str]
    status: str  # BOUND_OK | BOUND_DEFECT | MISSING | CPP_HANDLE_COUNTERPART | HOST_PLUMBING
    routedCore: str
    notes: str


def _has_surrogate(text: str) -> bool:
    return any(0xD800 <= ord(ch) <= 0xDFFF for ch in text)


def _check_json_string(text: str) -> str:
    if "\x00" in text:
        raise ValueError("NUL byte is not allowed in JSON string")
    if _has_surrogate(text):
        raise ValueError("lone UTF-16 surrogate is not allowed in JSON string")
    return text


def _unique_object(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for key, value in pairs:
        _check_json_string(key)
        if key in out:
            raise ValueError(f"duplicate JSON key {key!r}")
        out[key] = value
    return out


def decode_strict_json(raw: bytes, *, max_bytes: int = MAX_JSON_BYTES, what: str = "JSON") -> Any:
    if not isinstance(raw, (bytes, bytearray)):
        raise ValueError(f"{what}: expected raw bytes")
    if len(raw) > max_bytes:
        raise ValueError(f"{what}: payload exceeds {max_bytes} byte limit")
    if b"\x00" in raw:
        raise ValueError(f"{what}: NUL byte is not allowed")
    try:
        text = raw.decode("utf-8", errors="strict")
    except UnicodeDecodeError as exc:
        raise ValueError(f"{what}: invalid UTF-8: {exc}") from exc
    if text.startswith("\ufeff"):
        raise ValueError(f"{what}: UTF-8 BOM is not allowed in strict JSON")
    if "\x00" in text:
        raise ValueError(f"{what}: NUL byte is not allowed")

    def reject_constant(token: str) -> Any:
        raise ValueError(f"{what}: non-standard JSON constant {token!r} is not allowed")

    def strict_float(token: str) -> float:
        val = float(token)
        if not math.isfinite(val):
            raise ValueError(f"{what}: non-finite JSON number {token!r} is not allowed")
        return val

    try:
        parsed = json.loads(
            text,
            object_pairs_hook=_unique_object,
            parse_constant=reject_constant,
            parse_float=strict_float,
        )
    except (json.JSONDecodeError, RecursionError) as exc:
        raise ValueError(f"{what}: invalid JSON: {exc}") from exc

    stack: list[Any] = [parsed]
    while stack:
        current = stack.pop()
        if type(current) is str:
            _check_json_string(current)
        elif type(current) is dict:
            for k, v in current.items():
                _check_json_string(k)
                stack.append(v)
        elif type(current) is list:
            stack.extend(current)
    return parsed


def _is_reparse_point(path: Path) -> bool:
    if path.is_symlink():
        return True
    if hasattr(path, "is_junction") and path.is_junction():
        return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag)


def _validate_path_syntax(raw_path: str | Path, *, what: str) -> Path:
    if not isinstance(raw_path, (str, Path)):
        raise ValueError(f"{what}: expected path string or Path")
    text = str(raw_path)
    if not text or not text.strip():
        raise ValueError(f"{what}: path must be non-empty")
    if "\x00" in text:
        raise ValueError(f"{what}: NUL byte is not allowed in path")
    if any(ord(ch) < 32 or ord(ch) == 127 or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError(f"{what}: control or surrogate character is not allowed in path")
    path = Path(text)
    if ".." in path.parts:
        raise ValueError(f"{what}: path traversal ('..') is not allowed")
    non_drive = path.parts[1:] if path.drive else path.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"{what}: alternate data stream or invalid colon in path")
    return path


def _reject_reparse_chain(path: Path, *, what: str) -> None:
    if _is_reparse_point(path):
        raise ValueError(f"{what}: symlink or NTFS junction is not allowed: {path}")
    if path.is_absolute():
        anchor = Path(path.anchor) if path.anchor else None
        for ancestor in path.parents:
            if anchor is not None and ancestor == anchor:
                break
            if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(ancestor):
                raise ValueError(f"{what}: symlink or NTFS junction in ancestor path: {ancestor}")
    else:
        for idx in range(1, len(path.parts)):
            prefix = Path(*path.parts[:idx])
            if str(prefix) == ".":
                continue
            if _is_reparse_point(prefix):
                raise ValueError(f"{what}: symlink or NTFS junction in ancestor path: {prefix}")
        cwd = Path.cwd()
        anchor = Path(cwd.anchor) if cwd.anchor else None
        for ancestor in (cwd, *cwd.parents):
            if anchor is not None and ancestor == anchor:
                break
            if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(ancestor):
                raise ValueError(f"{what}: symlink or NTFS junction in cwd ancestor: {ancestor}")


def _safe_existing_dir(raw_path: str | Path, *, what: str) -> Path:
    path = _validate_path_syntax(raw_path, what=what)
    _reject_reparse_chain(path, what=what)
    try:
        st = os.lstat(path)
    except OSError as exc:
        raise ValueError(f"{what}: cannot access directory '{path}': {exc}") from exc
    if not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"{what}: expected a directory: {path}")
    return path


def _safe_existing_file(raw_path: str | Path, *, what: str) -> Path:
    path = _validate_path_syntax(raw_path, what=what)
    _reject_reparse_chain(path, what=what)
    try:
        st = os.lstat(path)
    except OSError as exc:
        raise ValueError(f"{what}: cannot access file '{path}': {exc}") from exc
    if not stat.S_ISREG(st.st_mode):
        raise ValueError(f"{what}: expected a regular file: {path}")
    return path


def _safe_output_file(raw_path: str | Path, *, what: str) -> Path:
    path = _validate_path_syntax(raw_path, what=what)
    _reject_reparse_chain(path, what=what)
    try:
        st = os.lstat(path)
    except FileNotFoundError:
        return path
    except OSError as exc:
        raise ValueError(f"{what}: cannot inspect output path '{path}': {exc}") from exc
    if not stat.S_ISREG(st.st_mode):
        raise ValueError(f"{what}: output path exists and is not a regular file: {path}")
    return path


def _read_safe_bytes(raw_path: str | Path, *, max_bytes: int, what: str) -> bytes:
    path = _safe_existing_file(raw_path, what=what)
    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    try:
        fd = os.open(path, flags)
    except OSError as exc:
        raise ValueError(f"{what}: failed to open '{path}': {exc}") from exc
    try:
        stream = os.fdopen(fd, "rb")
    except Exception:
        os.close(fd)
        raise
    with stream:
        st = os.fstat(stream.fileno())
        if not stat.S_ISREG(st.st_mode):
            raise ValueError(f"{what}: expected a regular file: {path}")
        if st.st_size > max_bytes:
            raise ValueError(f"{what}: file exceeds {max_bytes} byte limit")
        data = stream.read(max_bytes + 1)
        if len(data) > max_bytes:
            raise ValueError(f"{what}: file exceeds {max_bytes} byte limit")
        return data


def load_strict_json(raw_path: str | Path, *, max_bytes: int = MAX_JSON_BYTES, what: str = "JSON") -> Any:
    raw = _read_safe_bytes(raw_path, max_bytes=max_bytes, what=what)
    return decode_strict_json(raw, max_bytes=max_bytes, what=what)


def _atomic_write_text(dest: Path, text: str, *, what: str) -> None:
    safe_dest = _safe_output_file(dest, what=what)
    parent = safe_dest.parent
    parent.mkdir(parents=True, exist_ok=True)
    _reject_reparse_chain(safe_dest, what=what)
    data = text.encode("utf-8", errors="strict")
    fd, tmp_name = tempfile.mkstemp(prefix=f".{safe_dest.name}.tmp_", dir=str(parent))
    tmp_path = Path(tmp_name)
    try:
        with os.fdopen(fd, "wb") as fh:
            fh.write(data)
            fh.flush()
        os.replace(tmp_path, safe_dest)
    except Exception:
        try:
            tmp_path.unlink(missing_ok=True)
        except OSError:
            pass
        raise


def _line_of_offset(text: str, offset: int) -> int:
    return text.count("\n", 0, offset) + 1


def _find_line(text: str, pattern: str, flags: int = 0) -> int | None:
    m = re.search(pattern, text, flags)
    return _line_of_offset(text, m.start()) if m is not None else None


def _read_text(repo: Path, rel: str) -> str:
    if not isinstance(rel, str) or not rel or "\x00" in rel or "\\" in rel or ":" in rel:
        raise ValueError(f"invalid relative repo path: {rel!r}")
    if any(ord(ch) < 32 or ord(ch) == 127 or 0xD800 <= ord(ch) <= 0xDFFF for ch in rel):
        raise ValueError(f"control or surrogate character in relative repo path: {rel!r}")
    rel_path = Path(rel)
    if rel_path.is_absolute() or ".." in rel_path.parts:
        raise ValueError(f"relative repo path escapes root: {rel!r}")

    cur = repo
    for part in rel_path.parts[:-1]:
        cur = cur / part
        if _is_reparse_point(cur):
            raise ValueError(f"symlink or NTFS junction in repo subpath: {cur}")
        if not cur.exists():
            return ""
        try:
            st_dir = os.lstat(cur)
        except OSError as exc:
            raise ValueError(f"cannot inspect repo subpath '{cur}': {exc}") from exc
        if not stat.S_ISDIR(st_dir.st_mode):
            raise ValueError(f"expected directory in repo subpath: {cur}")

    p = cur / rel_path.parts[-1]
    if _is_reparse_point(p):
        raise ValueError(f"symlink or NTFS junction not allowed for audited source: {p}")
    try:
        st = os.lstat(p)
    except FileNotFoundError:
        return ""
    except OSError as exc:
        raise ValueError(f"cannot inspect audited source '{p}': {exc}") from exc
    if not stat.S_ISREG(st.st_mode):
        raise ValueError(f"audited source is not a regular file: {p}")

    resolved_repo = repo.resolve()
    resolved_target = p.resolve()
    if not resolved_target.is_relative_to(resolved_repo):
        raise ValueError(f"audited source escapes repository root: {p}")

    raw = _read_safe_bytes(p, max_bytes=MAX_SOURCE_BYTES, what=f"source {rel}")
    if b"\x00" in raw:
        raise ValueError(f"NUL byte is not allowed in source file: {rel}")
    return raw.decode("utf-8", errors="replace")


def parse_cpp_enum_values(text: str, enum_name: str) -> list[tuple[str, int]]:
    m = re.search(rf"enum\s+class\s+{re.escape(enum_name)}\b[^{{]*\{{(.*?)\}};", text, re.S)
    if m is None:
        return []
    body = re.sub(r"/\*.*?\*/", "", m.group(1), flags=re.S)
    body = re.sub(r"//[^\n]*", "", body)
    out: list[tuple[str, int]] = []
    next_val = 0
    for raw in body.split(","):
        item = raw.strip()
        if not item:
            continue
        if "=" in item:
            name, expr = [x.strip() for x in item.split("=", 1)]
            expr_clean = re.sub(r"[uUlL]+$", "", expr)
            try:
                val = int(expr_clean, 0)
            except ValueError:
                continue
            next_val = val + 1
            out.append((name, val))
        else:
            out.append((item, next_val))
            next_val += 1
    return out


def _parse_interp_bridge_with_dups(
    bridge_txt: str,
) -> tuple[dict[str, dict[str, Any]], dict[str, int], list[str], list[str]]:
    externs = re.findall(
        r'das::addExtern<DAS_BIND_FUN\((\w+)\)>\(\*this,\s*lib,\s*"([a-z0-9_]+)"',
        bridge_txt,
    )
    funcs: dict[str, dict[str, Any]] = {}
    dup_funcs: list[str] = []
    for cpp_fn, das_name in externs:
        if das_name in funcs:
            dup_funcs.append(das_name)
            continue
        m = re.search(rf"([^\n;{{}}]+?)\b{re.escape(cpp_fn)}\s*\(([^)]*)\)\s*\{{", bridge_txt, re.S)
        if m is None:
            funcs[das_name] = {
                "cppFn": cpp_fn,
                "returnRaw": "NOT_FOUND",
                "paramsRaw": "",
                "returnDas": "unknown",
                "paramDas": [],
                "line": 0,
                "body": "",
            }
            continue
        ret_raw = " ".join(m.group(1).strip().split())
        ret_raw = re.sub(r"^(\[\[nodiscard\]\]\s*)?(static\s+|inline\s+)?", "", ret_raw).strip()
        params_raw = " ".join(m.group(2).strip().split())
        line = _line_of_offset(bridge_txt, m.start())
        body = _extract_brace_block(bridge_txt, m.end() - 1)
        funcs[das_name] = {
            "cppFn": cpp_fn,
            "returnRaw": ret_raw,
            "paramsRaw": params_raw,
            "returnDas": _cpp_type_to_das(ret_raw),
            "paramDas": _parse_cpp_params_to_das(params_raw),
            "line": line,
            "body": body,
        }
    consts: dict[str, int] = {}
    dup_consts: list[str] = []
    for k, v in re.findall(
        r'das::addConstant<int32_t>\(\*this,\s*"([A-Z0-9_]+)",\s*(-?\d+)\)',
        bridge_txt,
    ):
        if k in consts:
            dup_consts.append(k)
            continue
        consts[k] = int(v)
    return funcs, consts, sorted(set(dup_funcs)), sorted(set(dup_consts))


def parse_interp_bridge(bridge_txt: str) -> tuple[dict[str, dict[str, Any]], dict[str, int]]:
    funcs, consts, _, _ = _parse_interp_bridge_with_dups(bridge_txt)
    return funcs, consts


def _extract_brace_block(text: str, open_brace_idx: int) -> str:
    depth = 0
    idx = open_brace_idx
    n = len(text)
    in_str = ""
    while idx < n:
        ch = text[idx]
        if in_str:
            if ch == "\\" and idx + 1 < n:
                idx += 2
                continue
            if ch == in_str:
                in_str = ""
            idx += 1
            continue
        if ch == "/" and idx + 1 < n:
            nxt = text[idx + 1]
            if nxt == "/":
                nl = text.find("\n", idx + 2)
                idx = n if nl == -1 else nl + 1
                continue
            if nxt == "*":
                end = text.find("*/", idx + 2)
                idx = n if end == -1 else end + 2
                continue
        if ch in ('"', "'"):
            in_str = ch
            idx += 1
            continue
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return text[open_brace_idx : idx + 1]
        idx += 1
    return ""


def _cpp_type_to_das(t: str) -> str:
    t = t.replace("const ", "").replace("&", "").strip()
    if t.endswith("ScriptWorldBridgeCtx") or t.endswith("ScriptStepCtx"):
        return "CTX"
    mapping = {
        "void": "void",
        "bool": "bool",
        "int32_t": "int",
        "int": "int",
        "uint32_t": "uint",
        "int64_t": "int64",
        "uint64_t": "uint64",
        "float": "float",
        "double": "double",
    }
    if t in mapping:
        return mapping[t]
    if "char*" in t or "char *" in t:
        return "string"
    if "das::Context*" in t or "das::LineInfoArg*" in t:
        return "DAS_INTERNAL"
    return t


def _parse_cpp_params_to_das(pstr: str) -> list[str]:
    if not pstr.strip():
        return []
    out: list[str] = []
    for part in pstr.split(","):
        part = part.strip().split("=")[0].strip()
        if not part:
            continue
        m = re.match(r"(.+?)[\s*&]+(\w+)$", part)
        ty = part[: m.start(2)].strip() if m else part
        dt = _cpp_type_to_das(ty)
        if dt != "DAS_INTERNAL":
            out.append(dt)
    return out


def _parse_nano_module_with_dups(
    nano_txt: str,
) -> tuple[dict[str, dict[str, Any]], dict[str, int], list[str], list[str]]:
    funcs: dict[str, dict[str, Any]] = {}
    dup_funcs: list[str] = []
    for m in re.finditer(
        r"^def\s+public\s+([a-z0-9_]+)\s*\(([^)]*)\)\s*(?::\s*([^\s{]+))?\s*\{",
        nano_txt,
        re.M,
    ):
        name = m.group(1)
        if name in funcs:
            dup_funcs.append(name)
            continue
        params_raw = " ".join(m.group(2).strip().split())
        ret_das = (m.group(3) or "void").strip()
        line = _line_of_offset(nano_txt, m.start())
        body = _extract_brace_block(nano_txt, m.end() - 1)
        param_das: list[str] = []
        for part in params_raw.split(";"):
            part = part.strip()
            if not part or ":" not in part:
                continue
            _, rhs = part.split(":", 1)
            ty = rhs.strip()
            if "Runtime2DWorldCtx" in ty or "Runtime2DStepCtx" in ty:
                ty = "CTX"
            param_das.append(ty)
        funcs[name] = {
            "returnDas": ret_das,
            "paramDas": param_das,
            "paramsRaw": params_raw,
            "line": line,
            "body": body,
        }
    consts: dict[str, int] = {}
    dup_consts: list[str] = []
    for k, v in re.findall(r"^\s*let\s+public\s+([A-Z0-9_]+)\s*=\s*(-?\d+)\s*$", nano_txt, re.M):
        if k in consts:
            dup_consts.append(k)
            continue
        consts[k] = int(v)
    return funcs, consts, sorted(set(dup_funcs)), sorted(set(dup_consts))


def parse_nano_module(nano_txt: str) -> tuple[dict[str, dict[str, Any]], dict[str, int]]:
    funcs, consts, _, _ = _parse_nano_module_with_dups(nano_txt)
    return funcs, consts


def parse_iscript_world_methods(api_txt: str) -> list[dict[str, Any]]:
    m = re.search(r"class\s+IScriptWorldContext\s*\{(.*?)protected:", api_txt, re.S)
    if m is None:
        return []
    cls_start = m.start(1)
    cls_body = m.group(1)
    # Strip line comments while preserving line count
    cls_nocomment = re.sub(r"//[^\n]*", "", cls_body)
    # Remove nested struct bodies while preserving newlines
    def _blank_struct(match: re.Match[str]) -> str:
        return "\n" * match.group(0).count("\n")

    cls_clean = re.sub(r"struct\s+\w+\s*\{[^}]*\};", _blank_struct, cls_nocomment, flags=re.S)
    methods: list[dict[str, Any]] = []
    # Match declarations ending in `= 0;` or `{`
    pat = re.compile(
        r"(?:\[\[nodiscard\]\]\s*)?(virtual\s+)?([A-Za-z0-9_:<>,\s*&]+?)\s+(\w+)\s*\(([^)]*)\)\s*(const\s*)?(noexcept\s*)?(=\s*0\s*;|\{)"
    )
    skip = {"IScriptWorldContext", "if", "return", "switch", "for", "while", "Make", "Failure", "Success", "static_assert"}
    for mm in pat.finditer(cls_clean):
        name = mm.group(3)
        if name in skip:
            continue
        ret = " ".join(mm.group(2).strip().split())
        if ret.startswith("return") or ret.startswith("else") or ret == "":
            continue
        params = " ".join(mm.group(4).strip().split())
        line = _line_of_offset(api_txt, cls_start + mm.start())
        methods.append(
            {
                "name": name,
                "virtual": bool(mm.group(1)),
                "return": ret,
                "params": params,
                "line": line,
            }
        )
    return methods


def _strict_nonneg_int(val: Any) -> int | None:
    if type(val) is int and val >= 0:
        return val
    return None


def _layout_sort_key(entry: dict[str, Any]) -> tuple[int, str, str]:
    guid = str(entry.get("guid", ""))
    name = str(entry.get("name", "<unknown>"))
    return (int(guid) if guid.isdigit() else -1, guid, name)


def check_layout_compatibility(baseline_schema: dict[str, Any], candidate_schema: dict[str, Any]) -> list[str]:
    """Pinpoint size, alignment, and triviallyRelocatable layout drift between two schemas."""
    if type(baseline_schema) is not dict or type(candidate_schema) is not dict:
        raise ValueError("baseline_schema and candidate_schema must be JSON objects")
    base_types_raw = baseline_schema.get("types", [])
    cand_types_raw = candidate_schema.get("types", [])
    if type(base_types_raw) is not list or type(cand_types_raw) is not list:
        raise ValueError("schema 'types' field must be a list")

    errors: list[str] = []
    cand_by_guid: dict[str, dict[str, Any]] = {}
    for idx, ct in enumerate(cand_types_raw):
        if type(ct) is not dict:
            raise ValueError(f"candidate types[{idx}] must be an object")
        guid = str(ct.get("guid", ""))
        name = str(ct.get("name", "<unknown>"))
        if guid in cand_by_guid:
            errors.append(f"LAYOUT_MISMATCH candidate duplicate type guid={guid} ('{name}')")
            continue
        cand_by_guid[guid] = ct

    seen_base: set[str] = set()
    base_entries: list[dict[str, Any]] = []
    for idx, bt in enumerate(base_types_raw):
        if type(bt) is not dict:
            raise ValueError(f"baseline types[{idx}] must be an object")
        guid = str(bt.get("guid", ""))
        name = str(bt.get("name", "<unknown>"))
        if guid in seen_base:
            errors.append(f"LAYOUT_MISMATCH baseline duplicate type guid={guid} ('{name}')")
            continue
        seen_base.add(guid)
        base_entries.append(bt)

    for bt in sorted(base_entries, key=_layout_sort_key):
        guid = str(bt.get("guid", ""))
        name = str(bt.get("name", "<unknown>"))
        ct = cand_by_guid.get(guid)
        if ct is None:
            continue
        b_size = _strict_nonneg_int(bt.get("size", 0))
        c_size = _strict_nonneg_int(ct.get("size", 0))
        b_align = _strict_nonneg_int(bt.get("alignment", 0))
        c_align = _strict_nonneg_int(ct.get("alignment", 0))
        b_reloc = bt.get("triviallyRelocatable", False)
        c_reloc = ct.get("triviallyRelocatable", False)
        if b_size is None or b_align is None or type(b_reloc) is not bool:
            errors.append(
                f"LAYOUT_MISMATCH baseline type '{name}' (guid={guid}): invalid layout metadata "
                f"(size={bt.get('size')!r} alignment={bt.get('alignment')!r} "
                f"triviallyRelocatable={b_reloc!r})"
            )
            continue
        if c_size is None or c_align is None or type(c_reloc) is not bool:
            errors.append(
                f"LAYOUT_MISMATCH candidate type '{name}' (guid={guid}): invalid layout metadata "
                f"(size={ct.get('size')!r} alignment={ct.get('alignment')!r} "
                f"triviallyRelocatable={c_reloc!r})"
            )
            continue
        extra_notes: list[str] = []
        if c_align != 0 and (c_align & (c_align - 1)) != 0:
            extra_notes.append(f"alignment={c_align} is not a power of two")
        if c_size != 0 and c_align != 0 and (c_size % c_align) != 0:
            extra_notes.append(f"size={c_size} is not a multiple of alignment={c_align}")
        if c_size != b_size or c_align != b_align or c_reloc != b_reloc:
            suffix = f" ({'; '.join(extra_notes)})" if extra_notes else ""
            errors.append(
                f"LAYOUT_MISMATCH type '{name}' (guid={guid}): "
                f"expected size={b_size} alignment={b_align} triviallyRelocatable={b_reloc}, "
                f"got size={c_size} alignment={c_align} triviallyRelocatable={c_reloc}{suffix}"
            )
        elif extra_notes:
            errors.append(
                f"LAYOUT_MISMATCH candidate type '{name}' (guid={guid}): {'; '.join(extra_notes)}"
            )
    return sorted(set(errors))


# Explicit classification of IScriptWorldContext methods into functional groups and expected dual-bridge mappings.
# Every script-callable method maps to its concrete dual-bridge symbol set and is dynamically verified against
# the parsed `interp_fns` (script_bridge_das.cpp) and `nano_fns` (runtime2d_nano_aot_module.das) tables.
_METHOD_META: dict[str, tuple[str, list[str], str]] = {
    # Group 1: Step, Input, Pointer, UI Events, RNG
    "StepInfo": ("Group 1: Step/Input/RNG", ["world_key", "world_sim_tick", "world_fixed_dt", "world_level_id", "world_script_version", "world_is_reset_phase", "world_is_paused", "world_viewport_width", "world_viewport_height", "world_dpr"], "BOUND"),
    "ReadAction": ("Group 1: Step/Input/RNG", ["read_action_x", "read_action_y", "read_action_held", "read_action_just_pressed", "read_action_just_released", "read_action_buffered"], "BOUND"),
    "DeclaredActionCount": ("Group 1: Step/Input/RNG", ["input_declared_action_count"], "BOUND"),
    "ReadActionAt": ("Group 1: Step/Input/RNG", ["input_read_action_at_id", "input_read_action_at_x", "input_read_action_at_y", "input_read_action_at_held", "input_read_action_at_just_pressed", "input_read_action_at_just_released", "input_read_action_at_buffered"], "BOUND"),
    "IsKeyHeld": ("Group 1: Step/Input/RNG", ["is_key_held"], "BOUND"),
    "ActivePointerCount": ("Group 1: Step/Input/RNG", ["active_pointer_count"], "BOUND"),
    "ReadPointer": ("Group 1: Step/Input/RNG", ["pointer_id", "pointer_logical_x", "pointer_logical_y", "pointer_world_x", "pointer_world_y", "pointer_wheel_x", "pointer_wheel_y", "pointer_primary_down", "pointer_primary_just_pressed", "pointer_secondary_down", "pointer_secondary_just_pressed", "pointer_middle_down", "pointer_hovered", "pointer_is_touch", "pointer_active"], "BOUND"),
    "UiActionEventCount": ("Group 1: Step/Input/RNG", ["ui_action_event_count"], "BOUND"),
    "ReadUiActionEvent": ("Group 1: Step/Input/RNG", ["ui_action_event_sequence", "ui_action_event_id", "ui_action_event_window", "ui_action_event_name", "ui_action_event_source", "ui_action_event_arg"], "BOUND"),
    "NextRandomU32": ("Group 1: Step/Input/RNG", ["next_random_u32"], "BOUND"),
    "NextRandomFloat01": ("Group 1: Step/Input/RNG", ["next_random_float01"], "BOUND"),
    "CurrentRngState": ("Group 1: Step/Input/RNG", ["current_rng_state"], "BOUND"),
    "CurrentRngIncrement": ("Group 1: Step/Input/RNG", [], "HOST_PLUMBING"),
    # Group 2: Scene & Entities
    "EntityCount": ("Group 2: Scene/Entities", ["entity_count"], "BOUND"),
    "EntityCapacity": ("Group 2: Scene/Entities", ["entity_capacity"], "BOUND"),
    "FindEntityByUuid": ("Group 2: Scene/Entities", ["find_entity_index_by_uuid"], "BOUND"),
    "ReadEntity": ("Group 2: Scene/Entities", [], "CPP_HANDLE_COUNTERPART"),
    "ReadEntityAt": ("Group 2: Scene/Entities", ["entity_uuid_hi", "entity_uuid_lo", "entity_parent_uuid_hi", "entity_parent_uuid_lo", "entity_kind", "entity_flags", "entity_active", "entity_layer_mask", "entity_local_x", "entity_local_y", "entity_local_rotation", "entity_local_scale_x", "entity_local_scale_y", "entity_world_x", "entity_world_y", "entity_world_rotation", "entity_world_scale_x", "entity_world_scale_y", "entity_vx", "entity_vy", "entity_width", "entity_height", "entity_hp", "entity_custom", "entity_alive"], "BOUND"),
    "QueueSpawnEntity": ("Group 2: Scene/Entities", ["queue_spawn_entity"], "BOUND"),
    "QueueDestroyEntity": ("Group 2: Scene/Entities", [], "CPP_HANDLE_COUNTERPART"),
    "QueueDestroyEntityByUuid": ("Group 2: Scene/Entities", ["queue_destroy_entity_by_uuid"], "BOUND"),
    "QueueSetParent": ("Group 2: Scene/Entities", [], "CPP_HANDLE_COUNTERPART"),
    "QueueSetParentByUuid": ("Group 2: Scene/Entities", ["queue_set_parent_by_uuid"], "BOUND"),
    "QueueSetLocalTransform": ("Group 2: Scene/Entities", [], "CPP_HANDLE_COUNTERPART"),
    "QueueSetLocalTransformByUuid": ("Group 2: Scene/Entities", ["queue_set_local_transform_by_uuid"], "BOUND"),
    "QueueSetEntityProps": ("Group 2: Scene/Entities", [], "CPP_HANDLE_COUNTERPART"),
    "QueueSetEntityPropsByUuid": ("Group 2: Scene/Entities", ["queue_set_entity_props_by_uuid"], "BOUND"),
    # Group 3: Presentation & Feedback
    "StageSpriteVisual": ("Group 3: Presentation/Legacy", [], "CPP_HANDLE_COUNTERPART"),
    "StageSpriteVisualByUuid": ("Group 3: Presentation/Legacy", ["stage_sprite_visual_by_uuid", "stage_sprite_uv_visual_by_uuid"], "BOUND"),
    "StageCameraRequest": ("Group 3: Presentation/Legacy", ["stage_camera_request"], "BOUND"),
    "StageVfxEvent": ("Group 3: Presentation/Legacy", ["stage_vfx_event"], "BOUND"),
    # Group 4: Persistent Fields, UI & Locale
    "ScriptTypeGuid": ("Group 4: Fields/UI/Locale", ["script_type_guid"], "BOUND"),
    "ReadFieldI64": ("Group 4: Fields/UI/Locale", ["read_field_i64"], "BOUND"),
    "WriteFieldI64": ("Group 4: Fields/UI/Locale", ["write_field_i64"], "BOUND"),
    "ReadFieldF64": ("Group 4: Fields/UI/Locale", ["read_field_f64"], "BOUND"),
    "WriteFieldF64": ("Group 4: Fields/UI/Locale", ["write_field_f64"], "BOUND"),
    "ReadFieldBool": ("Group 4: Fields/UI/Locale", ["read_field_bool"], "BOUND"),
    "WriteFieldBool": ("Group 4: Fields/UI/Locale", ["write_field_bool"], "BOUND"),
    "StageUiBindInt32": ("Group 4: Fields/UI/Locale", ["stage_ui_bind_i32"], "BOUND"),
    "StageUiBindFloat32": ("Group 4: Fields/UI/Locale", ["stage_ui_bind_f32"], "BOUND"),
    "StageUiBindBool": ("Group 4: Fields/UI/Locale", ["stage_ui_bind_bool"], "BOUND"),
    "StageUiBindText": ("Group 4: Fields/UI/Locale", ["stage_ui_bind_text"], "BOUND"),
    "StageUiWindowCommand": ("Group 4: Fields/UI/Locale", ["stage_ui_push_window", "stage_ui_pop_window", "stage_ui_close_window", "stage_ui_pop_to_window"], "BOUND"),
    "StageLocaleSwitch": ("Group 4: Fields/UI/Locale", ["stage_locale_switch"], "BOUND"),
    "ActiveLocaleTag": ("Group 4: Fields/UI/Locale", ["active_locale_tag"], "BOUND"),
    "ResolveLocalizedText": ("Group 4: Fields/UI/Locale", ["resolve_localized_text"], "BOUND"),
    # Group 5: Lifecycle & Error Latch
    "RequestLevelSwitch": ("Group 5: Lifecycle/Latch", ["request_level_switch"], "BOUND"),
    "RequestRestart": ("Group 5: Lifecycle/Latch", ["request_restart"], "BOUND"),
    "RequestSetPaused": ("Group 5: Lifecycle/Latch", ["request_set_paused"], "BOUND"),
    "HasPendingLifecycleRequest": ("Group 5: Lifecycle/Latch", ["has_pending_lifecycle_request"], "BOUND"),
    "ErrorLatch": ("Group 5: Lifecycle/Latch", ["has_error_latch"], "BOUND"),
    "LatchScriptFault": ("Group 5: Lifecycle/Latch", [], "HOST_PLUMBING"),
    # Group 6: Unified Presentation Ops, Spine & Receipts (P21)
    "StagePresentationCommand": ("Group 6: Presentation/P21", ["pres_prefab_prewarm", "pres_prefab_instantiate", "pres_spine_play_track", "pres_spine_set_skin", "pres_spine_bind_socket", "pres_spine_split_slot", "pres_effect_play", "pres_effect_burst", "pres_time_subscribe"], "BOUND"),
    "StageSpineMixRule": ("Group 6: Presentation/P21", ["pres_spine_set_mix_rule", "pres_spine_set_mix_rule_by_uuid"], "BOUND"),
    "StageSpineEventVfxRule": ("Group 6: Presentation/P21", ["pres_spine_bind_event_vfx", "pres_spine_bind_event_vfx_by_uuid"], "BOUND"),
    "SpineAnimationEventCount": ("Group 6: Presentation/P21", ["spine_anim_event_count"], "BOUND"),
    "ReadSpineAnimationEventAt": ("Group 6: Presentation/P21", ["spine_anim_event_actor_uuid_hi", "spine_anim_event_actor_uuid_lo", "spine_anim_event_track", "spine_anim_event_key", "spine_anim_event_time_sec", "spine_anim_event_int_value", "spine_anim_event_float_value"], "BOUND"),
    "ActivePresentationReceiptCount": ("Group 6: Presentation/P21", ["pres_active_receipt_count"], "BOUND"),
    "ReadActivePresentationReceiptAt": ("Group 6: Presentation/P21", ["pres_receipt_id_at"], "BOUND"),
    "QueryPresentationReceipt": ("Group 6: Presentation/P21", ["pres_receipt_exists", "pres_receipt_status", "pres_receipt_error", "pres_receipt_handle", "pres_receipt_handle_kind", "pres_receipt_handle_generation", "pres_receipt_play_gen"], "BOUND"),
    "AcknowledgePresentationReceipt": ("Group 6: Presentation/P21", ["pres_receipt_ack"], "BOUND"),
    "FirstErrorRecord": ("Group 6: Presentation/P21", ["first_error_code", "first_error_op_index"], "BOUND"),
    "LatchFirstError": ("Group 6: Presentation/P21", [], "HOST_PLUMBING"),
    "PresentationProtocolDigest": ("Group 6: Presentation/P21", ["presentation_protocol_digest"], "BOUND"),
    "ActiveProgramGeneration": ("Group 6: Presentation/P21", ["world_program_generation"], "BOUND"),
    "ValidateTicketGeneration": ("Group 6: Presentation/P21", ["pres_validate_ticket_generation"], "BOUND"),
    # Group 7: UI Component Read-Only Feedback (Non-virtual)
    "QueryUiStateFeedback": ("Group 7: UI Feedback", ["ui_state_theme_id", "ui_state_theme_generation", "ui_state_has_pending_theme_switch", "ui_state_queued_toast_count", "ui_state_has_active_confirm", "ui_state_active_confirm_armed", "ui_state_virtual_list_count"], "BOUND"),
    "ActiveUiToastCount": ("Group 7: UI Feedback", ["ui_active_toast_count"], "BOUND"),
    "LastUiConfirmResult": ("Group 7: UI Feedback", ["ui_last_confirm_has_result", "ui_last_confirm_outcome", "ui_last_confirm_guard_blocked", "ui_last_confirm_request_tag", "ui_last_confirm_window_id"], "BOUND"),
    "QueryUiVirtualListRange": ("Group 7: UI Feedback", ["ui_virtual_list_exists", "ui_virtual_list_total_count", "ui_virtual_list_first_visible", "ui_virtual_list_visible_count", "ui_virtual_list_selected_index", "ui_virtual_list_selected_key", "ui_virtual_list_scroll_offset", "ui_virtual_list_max_scroll_offset"], "BOUND"),
    # Group 8: Wave 10 Spatial Queries & Camera2D Feel (Non-virtual)
    "QueryEntitiesInRect": ("Group 8: Spatial/Camera2D", ["world_query_count_in_rect", "world_query_count_in_rect_filtered"], "BOUND"),
    "QueryEntitiesInRadius": ("Group 8: Spatial/Camera2D", ["world_query_count_in_radius", "world_query_count_in_radius_filtered"], "BOUND"),
    "FindNearestEntity": (
        "Group 8: Spatial/Camera2D",
        [
            "world_find_nearest_entity",
            "world_find_nearest_entity_uuid",
            "world_find_nearest_entity_filtered",
            "world_nearest_entity_hit",
            "world_nearest_entity_uuid_hi",
            "world_nearest_entity_uuid_lo",
            "world_nearest_entity_world_key",
            "world_nearest_entity_index",
            "world_nearest_entity_dist_sq",
        ],
        "BOUND",
    ),
    "AddCameraTrauma": ("Group 8: Spatial/Camera2D", ["camera_add_trauma"], "BOUND"),
    "ConfigureCameraShake": ("Group 8: Spatial/Camera2D", ["camera_configure_shake"], "BOUND"),
    "ConfigureCameraFollowDeadzone": ("Group 8: Spatial/Camera2D", ["camera_configure_follow_deadzone"], "BOUND"),
    "SetCameraWorldBounds": ("Group 8: Spatial/Camera2D", ["camera_set_world_bounds"], "BOUND"),
    "SetCameraPixelSnap": ("Group 8: Spatial/Camera2D", ["camera_set_pixel_snap"], "BOUND"),
    "ResetCameraShake": ("Group 8: Spatial/Camera2D", ["camera_reset_shake"], "BOUND"),
    "QueryCameraSnapshot": ("Group 8: Spatial/Camera2D", ["camera_snapshot_valid", "camera_snapshot_generation", "camera_snapshot_fixed_x", "camera_snapshot_fixed_y", "camera_snapshot_fixed_zoom", "camera_snapshot_fixed_rotation", "camera_snapshot_visual_x", "camera_snapshot_visual_y", "camera_snapshot_visual_zoom", "camera_snapshot_shake_offset_x", "camera_snapshot_shake_offset_y", "camera_snapshot_shake_trauma", "camera_snapshot_shake_intensity", "camera_snapshot_follow_enabled", "camera_snapshot_clamp_to_bounds", "camera_snapshot_pixel_snap", "camera_snapshot_reduced_motion"], "BOUND"),
    # Group 9: Wave 12 Hitstop, TimeScale, Haptics & Input Buffer/Combo (Non-virtual)
    "TriggerHitstop": ("Group 9: Wave 12 Feel/Input", ["gameplay_trigger_hitstop"], "BOUND"),
    "SetTimeScale": ("Group 9: Wave 12 Feel/Input", ["gameplay_set_time_scale"], "BOUND"),
    "TriggerHapticsPulse": ("Group 9: Wave 12 Feel/Input", ["haptics_pulse"], "BOUND"),
    "ConsumeBufferedAction": ("Group 9: Wave 12 Feel/Input", ["input_consume_buffered"], "BOUND"),
    "HasComboMatch": ("Group 9: Wave 12 Feel/Input", ["input_has_combo_match"], "BOUND"),
    "BufferedActionCount": ("Group 9: Wave 12 Feel/Input", ["input_buffered_action_count"], "BOUND"),
    "BufferedActionIdAt": ("Group 9: Wave 12 Feel/Input", ["input_buffered_action_id_at"], "BOUND"),
    "ActiveComboMatchCount": ("Group 9: Wave 12 Feel/Input", ["input_active_combo_match_count"], "BOUND"),
    "ActiveComboMatchIdAt": ("Group 9: Wave 12 Feel/Input", ["input_active_combo_match_id_at"], "BOUND"),
}

_UNBOUNDED_NEAREST_SYMS: list[str] = [
    "world_find_nearest_entity_filtered_uuid",
    "world_nearest_entity_hit",
    "world_nearest_entity_uuid_hi",
    "world_nearest_entity_uuid_lo",
    "world_nearest_entity_world_key",
    "world_nearest_entity_index",
    "world_nearest_entity_dist_sq",
]


def _normalize_locations(locations: list[str]) -> list[str]:
    out: list[str] = []
    seen: set[str] = set()
    for loc in locations:
        cleaned = loc[:-2] if loc.endswith(":0") else loc
        if cleaned and cleaned not in seen:
            seen.add(cleaned)
            out.append(cleaned)
    return sorted(out)


def audit_repository(repo_root: Path) -> dict[str, Any]:
    repo_root = _safe_existing_dir(repo_root, what="repo")
    api_rel = "engine/runtime_2d/script_world_api.hpp"
    bridge_rel = "engine/runtime_2d/script_bridge_das.cpp"
    nano_das_rel = "templates/web/runtime2d_nano_aot_module.das"
    nano_host_rel = "templates/web/runtime2d_nano_aot_host.cpp.tmpl"
    rsw_rel = "engine/runtime_2d/runtime_script_world.cpp"
    pres_cmd_rel = "engine/runtime_2d/runtime_presentation_commands.cpp"
    err_rel = "engine/foundation/sequence/error.hpp"
    tickets_rel = "engine/runtime_2d/presentation/contract/tickets.hpp"
    input_router_rel = "engine/input/input_router.hpp"
    action_map_rel = "tools/project_builder/nova_builder/action_map.py"
    gen_rel = "tools/binding_generator/generate.py"
    exp_rel = "tools/binding_generator/export_schema.py"
    pops_rel = "tools/binding_generator/presentation_ops.py"
    schema_exp_rel = "engine/reflection/registry/schema_export.cpp"
    schema_evol_rel = "engine/reflection/registry/schema_evolution.cpp"
    kernel_rel = "engine/kernel/core/kernel.cpp"

    api_txt = _read_text(repo_root, api_rel)
    bridge_txt = _read_text(repo_root, bridge_rel)
    nano_das_txt = _read_text(repo_root, nano_das_rel)
    nano_host_txt = _read_text(repo_root, nano_host_rel)
    rsw_txt = _read_text(repo_root, rsw_rel)
    pres_cmd_txt = _read_text(repo_root, pres_cmd_rel)
    err_txt = _read_text(repo_root, err_rel)
    tickets_txt = _read_text(repo_root, tickets_rel)
    input_router_txt = _read_text(repo_root, input_router_rel)
    action_map_txt = _read_text(repo_root, action_map_rel)
    gen_txt = _read_text(repo_root, gen_rel)
    exp_txt = _read_text(repo_root, exp_rel)
    pops_txt = _read_text(repo_root, pops_rel)
    schema_exp_txt = _read_text(repo_root, schema_exp_rel)
    schema_evol_txt = _read_text(repo_root, schema_evol_rel)
    kernel_txt = _read_text(repo_root, kernel_rel)

    interp_fns, interp_consts, interp_dup_fns, interp_dup_consts = _parse_interp_bridge_with_dups(bridge_txt)
    nano_fns, nano_consts, nano_dup_fns, nano_dup_consts = _parse_nano_module_with_dups(nano_das_txt)
    api_methods = parse_iscript_world_methods(api_txt)

    raw_findings: list[tuple[str, str, str, str, str, str, str, list[str], str]] = []

    def add_finding(
        prefix: str,
        category: str,
        severity: str,
        routed_core: str,
        symbol: str,
        expected: str,
        actual: str,
        locations: list[str],
        detail: str,
    ) -> None:
        raw_findings.append(
            (
                prefix,
                category,
                severity,
                routed_core,
                symbol,
                expected,
                actual,
                _normalize_locations(locations),
                detail,
            )
        )

    for dup_fn in interp_dup_fns:
        add_finding(
            "P",
            "BRIDGE_PARITY_DRIFT",
            "P0",
            "CORE-27/CORE-28",
            dup_fn,
            "unique das::addExtern registration in script_bridge_das.cpp",
            f"duplicate das::addExtern registration for '{dup_fn}'",
            [bridge_rel],
            f"Duplicate Interpreter registration for '{dup_fn}' can shadow or diverge bridge behavior.",
        )
    for dup_fn in nano_dup_fns:
        add_finding(
            "P",
            "BRIDGE_PARITY_DRIFT",
            "P0",
            "CORE-27/CORE-28",
            dup_fn,
            "unique def public export in runtime2d_nano_aot_module.das",
            f"duplicate def public definition for '{dup_fn}'",
            [nano_das_rel],
            f"Duplicate NanoAOT export for '{dup_fn}' can shadow or diverge bridge behavior.",
        )
    for dup_const in interp_dup_consts:
        add_finding(
            "P",
            "BRIDGE_PARITY_DRIFT",
            "P0",
            "CORE-27/CORE-28",
            dup_const,
            "unique SCRIPT_* constant in script_bridge_das.cpp",
            f"duplicate das::addConstant registration for '{dup_const}'",
            [bridge_rel],
            f"Duplicate Interpreter constant '{dup_const}' breaks deterministic constant table parity.",
        )
    for dup_const in nano_dup_consts:
        add_finding(
            "P",
            "BRIDGE_PARITY_DRIFT",
            "P0",
            "CORE-27/CORE-28",
            dup_const,
            "unique SCRIPT_* constant in runtime2d_nano_aot_module.das",
            f"duplicate let public definition for '{dup_const}'",
            [nano_das_rel],
            f"Duplicate NanoAOT constant '{dup_const}' breaks deterministic constant table parity.",
        )

    # ------------------------------------------------------------------
    # 1. Dual-bridge exact signature & constant parity check (all exported fns)
    # ------------------------------------------------------------------
    all_bridge_names = sorted(set(interp_fns) | set(nano_fns))
    for name in all_bridge_names:
        if name not in interp_fns:
            add_finding(
                "P",
                "BRIDGE_PARITY_DRIFT",
                "P0",
                "CORE-27/CORE-28",
                name,
                "present in both Interpreter and NanoAOT",
                "missing in script_bridge_das.cpp",
                [f"{nano_das_rel}:{nano_fns[name]['line']}"],
                f"NanoAOT exports '{name}' without Interpreter counterpart.",
            )
            continue
        if name not in nano_fns:
            add_finding(
                "P",
                "BRIDGE_PARITY_DRIFT",
                "P0",
                "CORE-27/CORE-28",
                name,
                "present in both Interpreter and NanoAOT",
                "missing in runtime2d_nano_aot_module.das",
                [f"{bridge_rel}:{interp_fns[name]['line']}"],
                f"Interpreter exports '{name}' without NanoAOT counterpart.",
            )
            continue
        ci = interp_fns[name]
        ni = nano_fns[name]
        if ci["returnRaw"] == "NOT_FOUND":
            add_finding(
                "P",
                "BRIDGE_PARITY_DRIFT",
                "P0",
                "CORE-27/CORE-28",
                name,
                f"resolvable C++ implementation for '{ci['cppFn']}'",
                f"das::addExtern binds '{name}' to unresolved C++ symbol '{ci['cppFn']}'",
                [bridge_rel, f"{nano_das_rel}:{ni['line']}"],
                f"Interpreter extern '{name}' references C++ symbol '{ci['cppFn']}' whose definition could not be parsed.",
            )
            continue
        if ci["returnDas"] != ni["returnDas"] or ci["paramDas"] != ni["paramDas"]:
            add_finding(
                "P",
                "BRIDGE_PARITY_DRIFT",
                "P0",
                "CORE-27/CORE-28",
                name,
                f"interp({', '.join(ci['paramDas'])}) -> {ci['returnDas']}",
                f"nano({', '.join(ni['paramDas'])}) -> {ni['returnDas']}",
                [f"{bridge_rel}:{ci['line']}", f"{nano_das_rel}:{ni['line']}"],
                f"Dual-bridge signature mismatch for '{name}'.",
            )

    if interp_consts != nano_consts:
        add_finding(
            "P",
            "BRIDGE_PARITY_DRIFT",
            "P0",
            "CORE-27/CORE-28",
            "SCRIPT_* constants",
            f"interp({len(interp_consts)}) == nano({len(nano_consts)})",
            f"diff={sorted(set(interp_consts.items()) ^ set(nano_consts.items()))}",
            [bridge_rel, nano_das_rel],
            "Dual-bridge exported constant table diverged.",
        )

    # ------------------------------------------------------------------
    # 2. Width truncation & narrowing checks
    # ------------------------------------------------------------------
    # W01: ComboId 64 -> 32 truncation
    combo_u64_core = bool(re.search(r"using\s+ComboId\s*=\s*uint64_t\s*;", input_router_txt))
    has_combo_api_u32 = bool(re.search(r"bool\s+HasComboMatch\s*\(\s*uint32_t\b", api_txt))
    has_combo_interp = interp_fns.get("input_has_combo_match", {})
    has_combo_nano = nano_fns.get("input_has_combo_match", {})
    rsw_combo_filter = _find_line(rsw_txt, r"m\.comboId\s*<=\s*UINT32_MAX")
    nano_combo_arr = _find_line(nano_das_txt, r"comboMatchIds\s*:\s*uint\s*\[")
    combo_truncated = combo_u64_core and (
        has_combo_api_u32
        or has_combo_interp.get("paramDas") == ["CTX", "uint"]
        or has_combo_nano.get("paramDas") == ["CTX", "uint"]
        or rsw_combo_filter is not None
        or nano_combo_arr is not None
    )
    if combo_truncated:
        locs = []
        ln = _find_line(input_router_txt, r"using\s+ComboId\s*=\s*uint64_t")
        if ln:
            locs.append(f"{input_router_rel}:{ln}")
        ln = _find_line(api_txt, r"bool\s+HasComboMatch\s*\(")
        if ln:
            locs.append(f"{api_rel}:{ln}")
        if rsw_combo_filter:
            locs.append(f"{rsw_rel}:{rsw_combo_filter}")
        if has_combo_interp.get("line"):
            locs.append(f"{bridge_rel}:{has_combo_interp['line']}")
        if has_combo_nano.get("line"):
            locs.append(f"{nano_das_rel}:{has_combo_nano['line']}")
        if nano_combo_arr:
            locs.append(f"{nano_das_rel}:{nano_combo_arr}")
        add_finding(
            "W",
            "WIDTH_TRUNCATION",
            "P0",
            "CORE-01",
            "HasComboMatch / ActiveComboMatchIdAt / input_has_combo_match",
            "uint64_t (64-bit ComboId; matches nova::input::ComboId and action_map.py SHA-256 IDs)",
            "uint32_t / daScript uint (32-bit); runtime_script_world.cpp silently drops m.comboId > UINT32_MAX",
            locs,
            "64->32 bit ComboId narrowing drops starter-2d 'dash_strike' (9337575035492887576 = 0x8195bb05ae1bec18) in both bridges.",
        )

    # W02: ActionId 64 -> 32 truncation in buffered input APIs
    action_u64_api = bool(re.search(r"ReadAction\s*\(\s*uint64_t\b", api_txt))
    buf_api_u32 = bool(re.search(r"bool\s+ConsumeBufferedAction\s*\(\s*uint32_t\b", api_txt))
    buf_interp = interp_fns.get("input_consume_buffered", {})
    buf_nano = nano_fns.get("input_consume_buffered", {})
    rsw_buf_filter = _find_line(rsw_txt, r"snap\.action\s*>\s*UINT32_MAX")
    nano_buf_arr = _find_line(nano_das_txt, r"bufferedActionIds\s*:\s*uint\s*\[")
    buffered_truncated = action_u64_api and (
        buf_api_u32
        or buf_interp.get("paramDas") == ["CTX", "uint"]
        or buf_nano.get("paramDas") == ["CTX", "uint"]
        or rsw_buf_filter is not None
        or nano_buf_arr is not None
    )
    if buffered_truncated:
        locs = []
        ln = _find_line(api_txt, r"bool\s+ConsumeBufferedAction\s*\(")
        if ln:
            locs.append(f"{api_rel}:{ln}")
        if rsw_buf_filter:
            locs.append(f"{rsw_rel}:{rsw_buf_filter}")
        if buf_interp.get("line"):
            locs.append(f"{bridge_rel}:{buf_interp['line']}")
        if buf_nano.get("line"):
            locs.append(f"{nano_das_rel}:{buf_nano['line']}")
        if nano_buf_arr:
            locs.append(f"{nano_das_rel}:{nano_buf_arr}")
        add_finding(
            "W",
            "WIDTH_TRUNCATION",
            "P0",
            "CORE-01",
            "ConsumeBufferedAction / BufferedActionIdAt / input_consume_buffered",
            "uint64_t (64-bit ActionId; matches ReadAction(uint64_t) and nova::input::ActionId)",
            "uint32_t / daScript uint (32-bit); runtime_script_world.cpp silently skips snap.action > UINT32_MAX",
            locs,
            "64->32 bit ActionId narrowing silently hides any buffered action with ID > UINT32_MAX.",
        )

    # W03 + O01: EntityUUID 128 -> 64 truncation & Optional<ScriptNearestEntityMatch> collapse
    near_interp = interp_fns.get("world_find_nearest_entity", {})
    near_nano = nano_fns.get("world_find_nearest_entity", {})
    full_nearest_specs = (
        ("world_find_nearest_entity_uuid", "bool"),
        ("world_nearest_entity_hit", "bool"),
        ("world_nearest_entity_uuid_hi", "uint64"),
        ("world_nearest_entity_uuid_lo", "uint64"),
        ("world_nearest_entity_world_key", "uint64"),
        ("world_nearest_entity_index", "int"),
        ("world_nearest_entity_dist_sq", "float"),
    )
    has_full_128bit_nearest = all(
        interp_fns.get(fn, {}).get("returnDas") == ret and nano_fns.get(fn, {}).get("returnDas") == ret
        for fn, ret in full_nearest_specs
    )
    if near_interp.get("returnDas") == "uint64" or near_nano.get("returnDas") == "uint64":
        locs = []
        ln = _find_line(api_txt, r"FindNearestEntity\s*\(")
        if ln:
            locs.append(f"{api_rel}:{ln}")
        if near_interp.get("line"):
            locs.append(f"{bridge_rel}:{near_interp['line']}")
        if near_nano.get("line"):
            locs.append(f"{nano_das_rel}:{near_nano['line']}")
        if has_full_128bit_nearest:
            add_finding(
                "W",
                "WIDTH_TRUNCATION",
                "P2",
                "CORE-05/CORE-27",
                "world_find_nearest_entity (legacy wrapper)",
                "128-bit EntityUUID (provided by world_find_nearest_entity_uuid + world_nearest_entity_*)",
                "legacy wrapper still returns uint64 uuid.low only (high 64 bits dropped for backwards compat)",
                locs,
                "CORE-05 closed P0 via world_find_nearest_entity_uuid + world_nearest_entity_uuid_hi/lo/hit/world_key; legacy world_find_nearest_entity remains 64-bit low-word only.",
            )
            add_finding(
                "O",
                "OPTIONAL_AMBIGUITY",
                "P2",
                "CORE-05/CORE-27",
                "world_find_nearest_entity (legacy wrapper)",
                "Explicit hit/miss/error separation (provided by world_find_nearest_entity_uuid / world_nearest_entity_hit)",
                "legacy wrapper returns 0ul sentinel for EntityUUID(1, 0), miss, and error latch",
                locs,
                "CORE-05 closed P0 via explicit bool hit in world_find_nearest_entity_uuid; legacy world_find_nearest_entity keeps 0ul sentinel for backwards compat.",
            )
        else:
            add_finding(
                "W",
                "WIDTH_TRUNCATION",
                "P0",
                "CORE-05",
                "world_find_nearest_entity",
                "128-bit EntityUUID (uuidHigh: uint64, uuidLow: uint64) + worldKey: uint64 + explicit hit: bool",
                "single uint64 (uuid.low only; high 64 bits dropped)",
                locs,
                "128->64 truncation collides entities (1, 7) and (2, 7) on low=7, causing scripts to mutate the wrong target.",
            )
            add_finding(
                "O",
                "OPTIONAL_AMBIGUITY",
                "P0",
                "CORE-05",
                "world_find_nearest_entity",
                "Result<Optional<ScriptNearestEntityMatch>> (3-way distinct: hit / miss / error)",
                "uint64 sentinel 0ul conflates valid hit EntityUUID(1, 0), normal miss, and error latch",
                locs,
                "Optional<T> absence collapses into valid entity UUID low-word 0 ((high=1, low=0) satisfies IsValid()).",
            )

    # W04: ScriptStepInfo::fixedDt double (f64) -> float (f32) truncation
    fixed_dt_f64 = bool(re.search(r"double\s+fixedDt\s*=", api_txt))
    fdt_interp = interp_fns.get("world_fixed_dt", {})
    fdt_nano = nano_fns.get("world_fixed_dt", {})
    fixed_dt_narrowed = fixed_dt_f64 and (fdt_interp.get("returnDas") == "float" or fdt_nano.get("returnDas") == "float")
    if fixed_dt_narrowed:
        locs = []
        ln = _find_line(api_txt, r"double\s+fixedDt\s*=")
        if ln:
            locs.append(f"{api_rel}:{ln}")
        if fdt_interp.get("line"):
            locs.append(f"{bridge_rel}:{fdt_interp['line']}")
        if fdt_nano.get("line"):
            locs.append(f"{nano_das_rel}:{fdt_nano['line']}")
        add_finding(
            "W",
            "WIDTH_TRUNCATION",
            "P1",
            "CORE-27/CORE-28",
            "world_fixed_dt",
            "double (64-bit IEEE-754; matches ScriptStepInfo::fixedDt and Runtime2DWorldCtx::fixedDt)",
            "float (32-bit IEEE-754; static_cast<float> / float(world.fixedDt))",
            locs,
            "64->32 float narrowing loses sub-microsecond step precision (1/60s: 0.016666666666666666 -> 0.01666666753590107f).",
        )

    # W05: PresSpine* 64-bit keys passed without > UINT32_MAX preflight check
    val_fn_m = re.search(r"ValidatePresentationCommand\b[\s\S]*", api_txt)
    val_fn_txt = val_fn_m.group(0) if val_fn_m else ""
    val_fn_off = val_fn_m.start() if val_fn_m else 0
    m_spine_merged = re.search(
        r"case\s+ScriptUnifiedOpCode::PresSpineSetSkin:\s*case\s+ScriptUnifiedOpCode::PresSpineBindSocket:",
        val_fn_txt,
    )
    val_spine_merged = _line_of_offset(api_txt, val_fn_off + m_spine_merged.start()) if m_spine_merged else None
    spine_u32_checked = bool(
        re.search(r"PresSpineSetSkin[\s\S]{0,220}UINT32_MAX", val_fn_txt)
    )
    spine_preflight_missing = val_spine_merged is not None and not spine_u32_checked
    if spine_preflight_missing:
        locs = [f"{api_rel}:{val_spine_merged}"]
        if interp_fns.get("pres_spine_set_skin", {}).get("line"):
            locs.append(f"{bridge_rel}:{interp_fns['pres_spine_set_skin']['line']}")
        if nano_fns.get("pres_spine_set_skin", {}).get("line"):
            locs.append(f"{nano_das_rel}:{nano_fns['pres_spine_set_skin']['line']}")
        add_finding(
            "W",
            "WIDTH_TRUNCATION",
            "P0",
            "CORE-08",
            "PresSpineSetSkin / PresSpinePlayTrack / PresSpineBindSocket / PresSpineSplitSlot",
            "Preflight rejects key > UINT32_MAX (and separates keyA vs keyB) before RuntimeSpine 32-bit key narrowing",
            "script_world_api.hpp merges PresSpineSetSkin+PresSpineBindSocket (only checks keyA==0 && keyB==0); bridges pass unchecked uint64",
            locs,
            "Out-of-range 64-bit Spine keys (> UINT32_MAX) bypass ValidatePresentationCommand and dual-bridge preflight instead of rolling back the fixed step.",
        )

    # W06: PresReceiptHandle returns 32-bit slot unless companion kind & generation accessors exist in both bridges
    rcpt_handle_interp = interp_fns.get("pres_receipt_handle", {})
    has_receipt_handle_identity = (
        interp_fns.get("pres_receipt_handle_kind", {}).get("returnDas") == "uint"
        and nano_fns.get("pres_receipt_handle_kind", {}).get("returnDas") == "uint"
        and interp_fns.get("pres_receipt_handle_generation", {}).get("returnDas") == "uint"
        and nano_fns.get("pres_receipt_handle_generation", {}).get("returnDas") == "uint"
    )
    if (
        rcpt_handle_interp
        and "resultHandle.slot" in rcpt_handle_interp.get("body", "")
        and not has_receipt_handle_identity
    ):
        add_finding(
            "W",
            "WIDTH_TRUNCATION",
            "P2",
            "CORE-27",
            "pres_receipt_handle",
            "Full PresentationHandle identity (pres_receipt_handle + pres_receipt_handle_kind + pres_receipt_handle_generation + pres_receipt_play_gen in both bridges)",
            "Returns uint64 containing only 32-bit resultHandle.slot without dual-bridge pres_receipt_handle_kind and pres_receipt_handle_generation accessors",
            [f"{bridge_rel}:{rcpt_handle_interp['line']}", f"{nano_das_rel}:{nano_fns.get('pres_receipt_handle', {}).get('line', 0)}"],
            "Widened uint64 return hides that only 32-bit slot is returned; both bridges must expose pres_receipt_handle_kind and pres_receipt_handle_generation.",
        )

    # W07: Legacy Runtime2DStepCtx signed/unsigned narrowing (P2)
    sim_tick_interp = interp_fns.get("sim_tick", {})
    if sim_tick_interp.get("returnDas") == "int64" and _find_line(nano_das_txt, r"simTick\s*:\s*uint64"):
        add_finding(
            "W",
            "WIDTH_TRUNCATION",
            "P2",
            "CORE-27",
            "Legacy Runtime2DStepCtx: sim_tick / level_id / get_field / set_field",
            "Unsigned uint64 simTick, uint32 levelId, uint64 fieldId (matching struct fields)",
            "Signed int64 sim_tick/fieldId and signed int32 level_id",
            [f"{bridge_rel}:{sim_tick_interp['line']}", f"{nano_das_rel}:{nano_fns.get('sim_tick', {}).get('line', 0)}"],
            "Legacy transition API narrows unsigned tick/level/field IDs to signed types; WorldCtx APIs use uint64/uint.",
        )

    # ------------------------------------------------------------------
    # 3. Optional ambiguity & dual-bridge behavioral drift checks
    # ------------------------------------------------------------------
    # O02: QueryPresentationReceipt NotFound collapsed to 0 unless pres_receipt_exists is bound in both bridges
    rcpt_status_interp = interp_fns.get("pres_receipt_status", {})
    has_receipt_exists = (
        interp_fns.get("pres_receipt_exists", {}).get("returnDas") == "bool"
        and nano_fns.get("pres_receipt_exists", {}).get("returnDas") == "bool"
    )
    if (
        rcpt_status_interp
        and "res.IsErr()" in rcpt_status_interp.get("body", "")
        and "return 0;" in rcpt_status_interp.get("body", "")
        and not has_receipt_exists
    ):
        add_finding(
            "O",
            "OPTIONAL_AMBIGUITY",
            "P2",
            "CORE-27",
            "pres_receipt_status / pres_receipt_error / pres_receipt_handle / pres_receipt_play_gen",
            "Distinguishable NotFound vs zero-valued receipt field via pres_receipt_exists(world, requestId) -> bool in both bridges",
            "Returns 0 on both NotFound and SCRIPT_RECEIPT_NONE(0) / ErrorCode::Ok(0) without dual-bridge pres_receipt_exists",
            [f"{bridge_rel}:{rcpt_status_interp['line']}", f"{nano_das_rel}:{nano_fns.get('pres_receipt_status', {}).get('line', 0)}"],
            "Scripts cannot distinguish a missing/acknowledged receipt from a zero error code via pres_receipt_error alone without pres_receipt_exists in both bridges.",
        )

    # P01: entity_custom out-of-range slot error-latch parity drift between Interpreter and NanoAOT!
    ec_interp = interp_fns.get("entity_custom", {})
    ec_nano = nano_fns.get("entity_custom", {})
    entity_custom_drift = False
    if ec_interp and ec_nano:
        interp_latches = "Latch" in ec_interp.get("body", "")
        nano_latches = "latch_world_fault" in ec_nano.get("body", "") or "latch_first_error" in ec_nano.get("body", "")
        if interp_latches != nano_latches:
            entity_custom_drift = True
            add_finding(
                "P",
                "BRIDGE_PARITY_DRIFT",
                "P1",
                "CORE-28",
                "entity_custom(world, index, slot >= 4)",
                "Identical error-latch behavior across Interpreter and NanoAOT",
                f"Interpreter latches={interp_latches} (silently returns 0) vs NanoAOT latches={nano_latches} (aborts step with faultCode=2)",
                [f"{bridge_rel}:{ec_interp['line']}", f"{nano_das_rel}:{ec_nano['line']}"],
                "Out-of-range custom slot (>= 4) silently returns 0 in Interpreter but latches an aborting fault in NanoAOT.",
            )

    # P02: NanoAOT spatial query missing active/layerMask filter (routed to CORE-06)
    wq_nano = nano_fns.get("world_query_count_in_rect", {})
    spatial_filter_drift = bool(
        wq_nano and "layerMask" not in nano_das_txt and "entities[i].alive == 0" in wq_nano.get("body", "")
    )
    if spatial_filter_drift:
        add_finding(
            "P",
            "BRIDGE_PARITY_DRIFT",
            "P0",
            "CORE-06",
            "world_query_count_in_rect / world_query_count_in_radius / world_find_nearest_entity",
            "Matches SceneWorld activeOnly=true & layerMask filtering",
            "NanoAOT WorldEntitySnapshot carries only `alive`, omitting `active` and `layerMask`",
            [f"{nano_das_rel}:{wq_nano['line']}", f"{nano_host_rel}:{_find_line(nano_host_txt, r'wctx\.entities\[eOut\]\.alive') or 0}"],
            "Inactive entities in SceneWorld are skipped by Interpreter but counted by NanoAOT.",
        )

    # ------------------------------------------------------------------
    # 4. Error-code alignment, visibility & runtime commit gaps
    # ------------------------------------------------------------------
    err_enum = parse_cpp_enum_values(err_txt, "ErrorCode")
    contract_err_enum = parse_cpp_enum_values(tickets_txt, "ContractError")
    # Filter pops_err_enum strictly from ERROR_MAPPING block (supports nested tuple parens)
    m_em = re.search(r"ERROR_MAPPING\b[^=]*=\s*\((.*?)\n\)", pops_txt, re.S)
    pops_err_enum = (
        [(k, int(v)) for k, v in re.findall(r'\("([A-Za-z0-9_]+)",\s*(\d+)\)', m_em.group(1))]
        if m_em
        else []
    )
    error_enum_aligned = (err_enum == contract_err_enum == pops_err_enum) and len(err_enum) == 29
    if not error_enum_aligned:
        add_finding(
            "E",
            "ERROR_CODE_GAP",
            "P0",
            "CORE-27",
            "ErrorCode / ContractError / presentation_ops.ERROR_MAPPING",
            "Exact 1:1 29-entry numeric alignment (0..28)",
            f"ErrorCode={len(err_enum)}, ContractError={len(contract_err_enum)}, presentation_ops={len(pops_err_enum)}",
            [err_rel, tickets_rel, pops_rel],
            "Core error-code enums drifted out of numeric alignment.",
        )

    # E01: Named SCRIPT_ERR_* constants exported to daScript/NanoAOT covering all ContractError codes (0..28)
    interp_err_consts = [k for k in interp_consts if k.startswith("SCRIPT_ERR_")]
    nano_err_consts = [k for k in nano_consts if k.startswith("SCRIPT_ERR_")]
    expected_err_const_count = len(err_enum) if err_enum else 29
    missing_err_consts = (
        len(interp_err_consts) < expected_err_const_count
        or len(nano_err_consts) < expected_err_const_count
    )
    if missing_err_consts:
        add_finding(
            "E",
            "ERROR_CODE_GAP",
            "P1",
            "CORE-27",
            "SCRIPT_ERR_* constants (first_error_code / pres_receipt_error)",
            f"Named SCRIPT_ERR_* constants covering all {expected_err_const_count} ContractError codes (0..{expected_err_const_count - 1}) in both bridges",
            f"interp SCRIPT_ERR_*={len(interp_err_consts)}, nano SCRIPT_ERR_*={len(nano_err_consts)} (expected {expected_err_const_count} in both bridges)",
            [bridge_rel, nano_das_rel],
            "first_error_code() and pres_receipt_error() return ContractError 0..28, so both bridges must export all named SCRIPT_ERR_* constants.",
        )

    # E02: NanoAOT lossy 7-value legacy faultCode mirror
    fault_fn_ln = _find_line(nano_das_txt, r"def\s+private\s+contract_err_to_legacy_fault")
    if fault_fn_ln is not None:
        add_finding(
            "E",
            "ERROR_CODE_GAP",
            "P2",
            "CORE-28",
            "Runtime2DWorldCtx::faultCode / contract_err_to_legacy_fault",
            "Direct 29-code ContractError (0..28) propagation without lossy legacy funnel",
            "Legacy faultCode collapses 29 ContractError codes into 7 buckets (0..6; unknown codes -> 4=InvalidState)",
            [f"{nano_das_rel}:{fault_fn_ln}", f"{nano_host_rel}:{_find_line(nano_host_txt, r'switch\s*\(wctx\.faultCode\)') or 0}"],
            "If firstErrorCode is ever omitted, legacy faultCode fallback loses distinct codes such as StaleLease(27) or CrossContext(22).",
        )

    # E03: PresEffectBurst / PresTimeSubscribe routed to UnsupportedPlatform (12) in commit (CORE-08)
    pres_commit_switch = re.search(r"CommitStagedPresentationCommands\b[\s\S]*", pres_cmd_txt)
    pres_unhandled_ops: list[str] = []
    if pres_commit_switch:
        commit_body = pres_commit_switch.group(0)
        pres_unhandled_ops = [
            op
            for op in ("PresEffectBurst", "PresTimeSubscribe")
            if f"ScriptUnifiedOpCode::{op}" not in commit_body
        ]
        if pres_unhandled_ops:
            add_finding(
                "E",
                "ERROR_CODE_GAP",
                "P0",
                "CORE-08",
                ", ".join(pres_unhandled_ops),
                "Committed execution handler in runtime_presentation_commands.cpp",
                f"Bound in both bridges & accepted by ValidatePresentationCommand, but missing in CommitStagedPresentationCommands (returns UnsupportedPlatform=12)",
                [pres_cmd_rel, api_rel],
                "Scripts can stage these bound ops cleanly only to receive Failed/UnsupportedPlatform(12) receipts at commit.",
            )

    # E04: haptics_pulse stages into unread counter, never calls TriggerGamepadHaptics (CORE-09)
    haptics_commit_ln = _find_line(rsw_txt, r"StagedWave12FeelOpKind::TriggerHapticsPulse")
    haptics_unforwarded = haptics_commit_ln is not None and "TriggerGamepadHaptics" not in rsw_txt
    if haptics_unforwarded:
        add_finding(
            "E",
            "ERROR_CODE_GAP",
            "P0",
            "CORE-09",
            "TriggerHapticsPulse / haptics_pulse",
            "Committed step forwards staged pulse to Runtime2DApp::TriggerGamepadHaptics / PalHapticsController",
            "runtime_script_world.cpp only increments unread committedHapticsCount without invoking TriggerGamepadHaptics",
            [f"{rsw_rel}:{haptics_commit_ln}", f"{bridge_rel}:{interp_fns.get('haptics_pulse', {}).get('line', 0)}"],
            "haptics_pulse returns true and commits cleanly, but zero pulses ever reach PAL/platform haptics.",
        )

    # ------------------------------------------------------------------
    # 5. Binding generator & struct layout gate gaps
    # ------------------------------------------------------------------
    # L01: generate.py value struct StringView missing static_assert (12B wasm32 vs 16B x64)
    sv_def_ln = _find_line(gen_txt, r"struct\s+StringView\s*\{")
    sv_assert_ln = _find_line(gen_txt, r"static_assert\s*\(\s*sizeof\s*\(\s*StringView\s*\)")
    if sv_def_ln is not None and sv_assert_ln is None:
        add_finding(
            "L",
            "LAYOUT_MISMATCH",
            "P1",
            "CORE-27",
            "nova::generated::das_bindings::StringView / NovaStringView",
            "Platform-verified layout assertion or fixed cross-ABI representation (all other 11 value structs have static_assert)",
            "No static_assert on StringView; pointer+uint32+uint32 is 12 bytes on wasm32 vs 16 bytes on x64",
            [f"{gen_rel}:{sv_def_ln}"],
            "generate.py emits static_assert(sizeof(...)) for 11 value structs but omits StringView because its size varies across 32-bit/64-bit targets.",
        )

    # L02: export_schema.py check_schema_compatibility ignores size/alignment/triviallyRelocatable drift
    chk_compat_m = re.search(r"def\s+check_schema_compatibility\b(.*?)(?=\ndef\s|\Z)", exp_txt, re.S)
    if chk_compat_m:
        body = chk_compat_m.group(1)
        if '"size"' not in body or '"alignment"' not in body or '"triviallyRelocatable"' not in body:
            add_finding(
                "L",
                "LAYOUT_MISMATCH",
                "P1",
                "CORE-27",
                "export_schema.check_schema_compatibility",
                "Rejects incompatible type layout (size / alignment / triviallyRelocatable) changes against baseline",
                "Does not inspect cur_type['size'], cur_type['alignment'], or cur_type['triviallyRelocatable']",
                [f"{exp_rel}:{_line_of_offset(exp_txt, chk_compat_m.start())}"],
                "A baseline->candidate layout mutation (e.g. size 64->72, align 8->16) passes export_schema.py compatibility gate silently unless caught by binding_gate.py / ClassDB audit.",
            )

    # L03: Reflection C++ registry & schema_evolution layout compatibility guards
    if schema_exp_txt:
        chk_db_m = re.search(
            r"ClassDB::CheckCompatibilityDetailed\b(.*?)(?=\nResult<void>\s+ClassDB::CheckCompatibilityWith|\Z)",
            schema_exp_txt,
            re.S,
        )
        if chk_db_m and (
            "TypeLayoutIncompatible" not in chk_db_m.group(1)
            or "curType->size % curType->alignment" not in chk_db_m.group(1)
        ):
            add_finding(
                "L",
                "LAYOUT_MISMATCH",
                "P1",
                "CORE-27",
                "ClassDB::CheckCompatibilityDetailed (type layout)",
                "Rejects incompatible type layout (size / alignment / size%alignment / isTriviallyRelocatable) changes",
                "CheckCompatibilityDetailed omits TypeLayoutIncompatible or size%alignment layout checks",
                [f"{schema_exp_rel}:{_line_of_offset(schema_exp_txt, chk_db_m.start())}"],
                "ClassDB compatibility gate misses concrete struct layout drift or non-multiple size%alignment.",
            )
        if "ClassDB::CheckLayoutCompatibilityWith" not in schema_exp_txt:
            add_finding(
                "L",
                "LAYOUT_MISMATCH",
                "P1",
                "CORE-27",
                "ClassDB::CheckLayoutCompatibilityWith",
                "Provides strict ABI layout compatibility gate across baseline types",
                "CheckLayoutCompatibilityWith is missing from engine/reflection/registry/schema_export.cpp",
                [schema_exp_rel],
                "ClassDB lacks a dedicated strict ABI layout gate matching binding_gate.py / export_schema.py.",
            )
    if schema_evol_txt:
        cmp_single_m = re.search(
            r"bool\s+CompareSingleType\b(.*?)(?=\nvoid\s+AppendQuotedJson|\Z)",
            schema_evol_txt,
            re.S,
        )
        if cmp_single_m and "TypeLayoutChanged" not in cmp_single_m.group(1):
            add_finding(
                "L",
                "LAYOUT_MISMATCH",
                "P1",
                "CORE-27",
                "CompareSchemas / CompareSingleType (type layout)",
                "Reports SchemaChangeKind::TypeLayoutChanged on incompatible layout drift",
                "CompareSingleType does not inspect TypeInfo size, alignment, or isTriviallyRelocatable",
                [f"{schema_evol_rel}:{_line_of_offset(schema_evol_txt, cmp_single_m.start())}"],
                "Schema evolution diff misses concrete type layout drift across schema versions.",
            )

    # G01: generate.py lacks NOVA_ERR_* error enum, EntityUUID(128-bit), Optional<T>, and distinct scalar C widths
    gen_has_err = "NOVA_ERR_" in gen_txt or "NovaErrorCode" in gen_txt
    gen_has_uuid = "EntityUuid" in gen_txt or "EntityUUID" in gen_txt
    gen_has_optional = "Optional" in gen_txt
    if not gen_has_err or not gen_has_uuid or not gen_has_optional:
        add_finding(
            "G",
            "GENERATOR_GAP",
            "P1",
            "CORE-27",
            "tools/binding_generator/generate.py (TYPE_MAP & engine_c_api.h)",
            "Generates ErrorCode enum (NOVA_ERR_*), 128-bit EntityUUID, Optional<T>, and covers script_world_api.hpp",
            "Missing one or more required C/C++ generated ABI types (NovaErrorCode/NOVA_ERR_*, EntityUuid/EntityUUID, Optional<T>)",
            [f"{gen_rel}:{_find_line(gen_txt, r'TYPE_MAP\s*=') or 1}"],
            "generate.py must emit NovaErrorCode/NOVA_ERR_*, 128-bit EntityUuid, and Optional<T> ABI types.",
        )

    # G02: presentation_ops.py --verify-repo only compares function names, not arg/return types
    vrp_m = re.search(r"def\s+verify_repo_parity\b(.*?)(?=\ndef\s|\Z)", pops_txt, re.S)
    if vrp_m and "param" not in vrp_m.group(1) and "return" not in vrp_m.group(1).replace("return errors", ""):
        add_finding(
            "G",
            "GENERATOR_GAP",
            "P1",
            "CORE-27",
            "tools/binding_generator/presentation_ops.py::verify_repo_parity",
            "Verifies parameter/return type widths, IScriptWorldContext coverage, and error-code parity",
            "Checks only function name set equality (190==190), protocol digest substring, and 32 SCRIPT_* constants",
            [f"{pops_rel}:{_line_of_offset(pops_txt, vrp_m.start())}"],
            "presentation_ops.py passes even when argument/return widths are truncated (comboId 64->32, EntityUUID 128->64, fixedDt f64->f32) or IScriptWorldContext methods are unbound.",
        )

    # ------------------------------------------------------------------
    # 6. Full formal scriptable API coverage matrix (IScriptWorldContext)
    # ------------------------------------------------------------------
    world_scale_missing = "ScriptTransform2D world" in api_txt and (
        "entity_world_scale_x" not in interp_fns
        or "entity_world_scale_y" not in interp_fns
        or "entity_world_scale_x" not in nano_fns
        or "entity_world_scale_y" not in nano_fns
    )
    coverage_rows: list[CoverageRow] = []
    missing_api_names: list[str] = []
    # Deduplicate overloaded FindNearestEntity in method listing by keeping overload signature distinct
    for idx, m in enumerate(api_methods):
        name = m["name"]
        group, expected_syms, kind = _METHOD_META.get(name, ("Unclassified", [], "UNMAPPED"))

        # Special handling for overloaded FindNearestEntity(origin, filter) (unbounded) vs (origin, maxRadius, filter)
        is_unbounded_nearest = name == "FindNearestEntity" and "maxRadius" not in m["params"]
        effective_syms = _UNBOUNDED_NEAREST_SYMS if is_unbounded_nearest else expected_syms

        present_interp = [s for s in effective_syms if s in interp_fns]
        present_nano = [s for s in effective_syms if s in nano_fns]
        missing_interp = [s for s in effective_syms if s not in interp_fns]
        missing_nano = [s for s in effective_syms if s not in nano_fns]
        interp_ok = bool(effective_syms) and not missing_interp
        nano_ok = bool(effective_syms) and not missing_nano

        if kind == "CPP_HANDLE_COUNTERPART":
            status = "CPP_HANDLE_COUNTERPART"
            routed = "—"
            notes = "C++ ScriptEntityRef overload; scripts use UUID/index counterpart by design."
        elif kind == "HOST_PLUMBING":
            status = "HOST_PLUMBING"
            routed = "—"
            notes = "Host-internal transaction/RNG synchronization primitive."
        elif not effective_syms or not interp_ok or not nano_ok:
            status = "MISSING"
            if is_unbounded_nearest:
                routed = "CORE-05/CORE-06"
                missing_api_names.append(f"{name}(origin, filter)")
            elif "Ui" in name:
                routed = "CORE-27/CORE-47"
                missing_api_names.append(name)
            elif "Camera" in name:
                routed = "CORE-27/CORE-36"
                missing_api_names.append(name)
            elif "Combo" in name or "Buffered" in name or "Action" in name:
                routed = "CORE-01/CORE-27"
                missing_api_names.append(name)
            else:
                routed = "CORE-27/CORE-28"
                missing_api_names.append(name)
            if not effective_syms:
                notes = "Formal public method on IScriptWorldContext has no expected dual-bridge binding mapping."
            else:
                notes = f"Missing bridge symbol(s): interp_missing={missing_interp} nano_missing={missing_nano}."
        else:
            # Dynamically evaluate whether this bound method has any active defect
            defect_routed = "—"
            defect_note = "Bound 1:1 across Interpreter and NanoAOT."
            if name == "StepInfo":
                if fixed_dt_narrowed:
                    defect_routed = "CORE-27/CORE-28"
                    defect_note = "world_fixed_dt truncates double -> float (f64->f32)."
            elif name == "ReadEntityAt":
                if entity_custom_drift or world_scale_missing:
                    defect_routed = "CORE-06/CORE-28"
                    defect_note = "Missing world.scaleX/world.scaleY or entity_custom slot>=4 parity drift."
            elif name in ("QueryEntitiesInRect", "QueryEntitiesInRadius"):
                if spatial_filter_drift:
                    defect_routed = "CORE-06"
                    defect_note = "NanoAOT spatial query omits active/layerMask filter."
            elif name == "FindNearestEntity":
                if is_unbounded_nearest:
                    if spatial_filter_drift:
                        defect_routed = "CORE-06"
                        defect_note = "Unbounded 128-bit nearest-entity bound, but NanoAOT omits active/layerMask (CORE-06)."
                    else:
                        defect_note = "Unbounded filtered 128-bit EntityUUID + explicit hit bound 1:1 across Interpreter and NanoAOT."
                elif has_full_128bit_nearest:
                    if spatial_filter_drift:
                        defect_routed = "CORE-06"
                        defect_note = "CORE-05 128-bit world_find_nearest_entity_uuid + world_nearest_entity_* bound 1:1 (legacy wrapper retained); NanoAOT spatial filter omits active/layerMask (CORE-06)."
                    else:
                        defect_note = "Full 128-bit EntityUUID + explicit hit bound 1:1 across Interpreter and NanoAOT."
                else:
                    defect_routed = "CORE-05"
                    defect_note = "128->64 EntityUUID truncation & Optional collapse to 0ul; drops filter/worldKey/distSq."
            elif name in ("TriggerHitstop", "SetTimeScale"):
                if kernel_txt and "prevTimeScale" in kernel_txt and "m_timeScale = prevTimeScale" in kernel_txt:
                    defect_note = "Bound 1:1 across Interpreter and NanoAOT; Kernel TimeScale/Hitstop PostUpdate rollback verified (CORE-07)."
                else:
                    defect_routed = "CORE-07"
                    defect_note = "Bound 1:1, but PostUpdate rollback leaks kernel timeScale/hitstop (CORE-07)."
            elif name == "TriggerHapticsPulse":
                if haptics_unforwarded:
                    defect_routed = "CORE-09"
                    defect_note = "Bound 1:1, but commit increments unread counter instead of forwarding to PAL haptics (CORE-09)."
            elif name == "ConsumeBufferedAction":
                if buffered_truncated:
                    defect_routed = "CORE-01"
                    defect_note = "64->32 bit ActionId truncation (uint32_t vs uint64_t)."
            elif name == "HasComboMatch":
                if combo_truncated:
                    defect_routed = "CORE-01"
                    defect_note = "64->32 bit ComboId truncation (uint32_t vs uint64_t)."
            elif name == "StagePresentationCommand":
                if spine_preflight_missing or pres_unhandled_ops:
                    defect_routed = "CORE-08"
                    defect_note = "PresSpine* lacks >UINT32_MAX preflight or PresEffectBurst/PresTimeSubscribe unhandled at commit."
            elif name == "QueryPresentationReceipt":
                if not has_receipt_exists or not has_receipt_handle_identity:
                    defect_routed = "CORE-27"
                    defect_note = "Missing pres_receipt_exists or pres_receipt_handle_kind/generation in one or both bridges."
            elif name == "FirstErrorRecord":
                if missing_err_consts:
                    defect_routed = "CORE-27"
                    defect_note = "Missing named SCRIPT_ERR_* constants covering all 29 ContractError codes."

            status = "BOUND_DEFECT" if defect_routed != "—" else "BOUND_OK"
            routed = defect_routed
            notes = defect_note

        coverage_rows.append(
            CoverageRow(
                group=group,
                cppMethod=name,
                cppReturn=m["return"],
                cppParams=m["params"],
                interpExposed=interp_ok,
                nanoExposed=nano_ok,
                bridgeSymbols=effective_syms,
                status=status,
                routedCore=routed,
                notes=notes,
            )
        )

    # Check sub-field omission: ScriptEntitySnapshot::world.scaleX / scaleY in EITHER bridge
    if world_scale_missing:
        missing_api_names.append("ScriptEntitySnapshot::world.scaleX/scaleY")

    # Emit consolidated missing-API findings grouped by domain so each gap is crisply pinpointable
    ui_fb_missing = sorted(set(n for n in missing_api_names if "Ui" in n))
    if ui_fb_missing:
        add_finding(
            "M",
            "MISSING_API",
            "P1",
            "CORE-27/CORE-47",
            ", ".join(ui_fb_missing),
            "Script-callable read-only UI feedback bindings matching IScriptWorldContext in both bridges",
            f"{len(ui_fb_missing)} UI feedback method(s) missing from script_bridge_das.cpp and/or runtime2d_nano_aot_module.das",
            [f"{api_rel}:{_find_line(api_txt, r'QueryUiStateFeedback\s*\(') or 0}"],
            "Scripts can stage UI commands via '__nova_ui' but cannot read back active theme, toast count, confirm outcome, or virtual list range.",
        )

    cam_missing = sorted(set(n for n in missing_api_names if "Camera" in n))
    if cam_missing:
        add_finding(
            "M",
            "MISSING_API",
            "P1",
            "CORE-27/CORE-36",
            ", ".join(cam_missing),
            "Script-callable Camera2D shake config, follow deadzone config, and snapshot readback in both bridges",
            f"{len(cam_missing)} Camera2D config/snapshot method(s) missing from script_bridge_das.cpp and/or runtime2d_nano_aot_module.das",
            [f"{api_rel}:{_find_line(api_txt, r'ConfigureCameraShake\s*\(') or 0}"],
            "Scripts cannot configure shake curve/reduced-motion, deadzone/lookahead, or read published Camera2D snapshot.",
        )

    input_enum_missing = sorted(
        set(
            n
            for n in missing_api_names
            if any(k in n for k in ("DeclaredAction", "ReadActionAt", "BufferedAction", "ActiveComboMatch"))
        )
    )
    if input_enum_missing:
        add_finding(
            "M",
            "MISSING_API",
            "P1",
            "CORE-01/CORE-27",
            ", ".join(input_enum_missing),
            "Script-callable enumeration of declared actions, buffered action IDs, and active combo match IDs in both bridges",
            f"{len(input_enum_missing)} input/combo enumeration method(s) missing from script_bridge_das.cpp and/or runtime2d_nano_aot_module.das",
            [f"{api_rel}:{_find_line(api_txt, r'BufferedActionCount\s*\(') or 0}"],
            "Scripts must hardcode action/combo IDs and cannot enumerate active buffered actions or combo matches.",
        )

    other_missing = sorted(
        set(
            n
            for n in missing_api_names
            if n not in ui_fb_missing and n not in cam_missing and n not in input_enum_missing
        )
    )
    if other_missing:
        add_finding(
            "M",
            "MISSING_API",
            "P1",
            "CORE-27/CORE-06",
            ", ".join(other_missing),
            "Full formal IScriptWorldContext scriptable surface in both bridges",
            f"{len(other_missing)} formal API/accessor item(s) missing from script_bridge_das.cpp and/or runtime2d_nano_aot_module.das",
            [api_rel, bridge_rel, nano_das_rel],
            "Missing receipt count query, async ticket generation validation, Spine mix/VFX/event bindings, unbounded FindNearestEntity, or world scale snapshot accessors.",
        )

    # Sort findings deterministically by (severity, category, symbol, routedCore, expected, actual)
    # and assign stable sequential IDs per category prefix.
    raw_findings.sort(
        key=lambda item: (
            _SEVERITY_RANK.get(item[2], 9),
            item[1],
            item[4],
            item[3],
            item[5],
            item[6],
            item[8],
        )
    )
    f_seq = {"W": 0, "L": 0, "O": 0, "E": 0, "M": 0, "P": 0, "G": 0}
    findings: list[Finding] = []
    for prefix, category, severity, routed_core, symbol, expected, actual, locations, detail in raw_findings:
        pfx = prefix or _CATEGORY_PREFIX.get(category, "G")
        f_seq[pfx] = f_seq.get(pfx, 0) + 1
        findings.append(
            Finding(
                findingId=f"CORE27-{pfx}{f_seq[pfx]:02d}",
                category=category,
                severity=severity,
                routedCore=routed_core,
                symbol=symbol,
                expected=expected,
                actual=actual,
                locations=locations,
                detail=detail,
            )
        )

    # Summary counts
    counts = {
        "iscriptWorldPublicMethods": len(api_methods),
        "interpAddExternCount": len(interp_fns),
        "nanoDefPublicCount": len(nano_fns),
        "interpConstantCount": len(interp_consts),
        "nanoConstantCount": len(nano_consts),
        "errorCodeEnumCount": len(err_enum),
        "contractErrorEnumCount": len(contract_err_enum),
        "presentationOpsErrorCount": len(pops_err_enum),
        "errorEnumsAligned": error_enum_aligned,
        "coverageBoundOk": sum(1 for r in coverage_rows if r.status == "BOUND_OK"),
        "coverageBoundDefect": sum(1 for r in coverage_rows if r.status == "BOUND_DEFECT"),
        "coverageMissing": sum(1 for r in coverage_rows if r.status == "MISSING"),
        "coverageCppHandleCounterpart": sum(1 for r in coverage_rows if r.status == "CPP_HANDLE_COUNTERPART"),
        "coverageHostPlumbing": sum(1 for r in coverage_rows if r.status == "HOST_PLUMBING"),
        "totalFindings": len(findings),
        "p0Findings": sum(1 for f in findings if f.severity == "P0"),
        "p1Findings": sum(1 for f in findings if f.severity == "P1"),
        "p2Findings": sum(1 for f in findings if f.severity == "P2"),
    }

    return {
        "suite": "CORE-27",
        "repoRoot": str(repo_root),
        "counts": counts,
        "findings": [asdict(f) for f in findings],
        "coverage": [asdict(r) for r in coverage_rows],
    }


def _write_clean_synthetic_repo(root: Path) -> None:
    """Create a minimal synthetic repo where all CORE-27 invariants pass (0 findings)."""
    script_err_entries = (
        ("SCRIPT_ERR_OK", 0),
        ("SCRIPT_ERR_INVALID_ARGUMENT", 1),
        ("SCRIPT_ERR_NOT_FOUND", 2),
        ("SCRIPT_ERR_ALREADY_EXISTS", 3),
        ("SCRIPT_ERR_OUT_OF_CAPACITY", 4),
        ("SCRIPT_ERR_CYCLIC_DEPENDENCY", 5),
        ("SCRIPT_ERR_MISSING_DEPENDENCY", 6),
        ("SCRIPT_ERR_INVALID_HANDLE", 7),
        ("SCRIPT_ERR_INVALID_STATE", 8),
        ("SCRIPT_ERR_VERSION_MISMATCH", 9),
        ("SCRIPT_ERR_COMPILE_FAILED", 10),
        ("SCRIPT_ERR_IO_ERROR", 11),
        ("SCRIPT_ERR_UNSUPPORTED_PLATFORM", 12),
        ("SCRIPT_ERR_DEVICE_LOST", 13),
        ("SCRIPT_ERR_SURFACE_LOST", 14),
        ("SCRIPT_ERR_INTERNAL_ERROR", 15),
        ("SCRIPT_ERR_CANCELED", 16),
        ("SCRIPT_ERR_QUOTA_EXCEEDED", 17),
        ("SCRIPT_ERR_INCOMPATIBLE_CONTENT", 18),
        ("SCRIPT_ERR_OUT_OF_MEMORY", 19),
        ("SCRIPT_ERR_SIZE_OVERFLOW", 20),
        ("SCRIPT_ERR_INVALID_ALIGNMENT", 21),
        ("SCRIPT_ERR_CROSS_CONTEXT", 22),
        ("SCRIPT_ERR_DUPLICATE_KEY", 23),
        ("SCRIPT_ERR_INVALID_ENCODING", 24),
        ("SCRIPT_ERR_OVERFLOW", 25),
        ("SCRIPT_ERR_SINGULAR_MATRIX", 26),
        ("SCRIPT_ERR_STALE_LEASE", 27),
        ("SCRIPT_ERR_BUFFER_TOO_SMALL", 28),
    )
    interp_err_consts_src = "".join(
        f'  das::addConstant<int32_t>(*this, "{name}", {val});\n' for name, val in script_err_entries
    )
    nano_err_consts_src = "".join(f"let public {name} = {val}\n" for name, val in script_err_entries)
    files: dict[str, str] = {
        "engine/foundation/sequence/error.hpp": (
            "enum class ErrorCode : uint16_t {\n"
            "  Ok = 0, InvalidArgument, NotFound, AlreadyExists, OutOfCapacity, CyclicDependency,\n"
            "  MissingDependency, InvalidHandle, InvalidState, VersionMismatch, CompileFailed,\n"
            "  IOError, UnsupportedPlatform, DeviceLost, SurfaceLost, InternalError, Canceled,\n"
            "  QuotaExceeded, IncompatibleContent, OutOfMemory, SizeOverflow, InvalidAlignment,\n"
            "  CrossContext, DuplicateKey, InvalidEncoding, Overflow, SingularMatrix, StaleLease, BufferTooSmall,\n"
            "};\n"
        ),
        "engine/runtime_2d/presentation/contract/tickets.hpp": (
            "enum class ContractError : uint16_t {\n"
            "  Ok = 0u, InvalidArgument = 1u, NotFound = 2u, AlreadyExists = 3u, OutOfCapacity = 4u,\n"
            "  CyclicDependency = 5u, MissingDependency = 6u, InvalidHandle = 7u, InvalidState = 8u,\n"
            "  VersionMismatch = 9u, CompileFailed = 10u, IOError = 11u, UnsupportedPlatform = 12u,\n"
            "  DeviceLost = 13u, SurfaceLost = 14u, InternalError = 15u, Canceled = 16u,\n"
            "  QuotaExceeded = 17u, IncompatibleContent = 18u, OutOfMemory = 19u, SizeOverflow = 20u,\n"
            "  InvalidAlignment = 21u, CrossContext = 22u, DuplicateKey = 23u, InvalidEncoding = 24u,\n"
            "  Overflow = 25u, SingularMatrix = 26u, StaleLease = 27u, BufferTooSmall = 28u,\n"
            "};\n"
        ),
        "tools/binding_generator/presentation_ops.py": (
            'ERROR_MAPPING = (\n'
            '  ("Ok", 0), ("InvalidArgument", 1), ("NotFound", 2), ("AlreadyExists", 3), ("OutOfCapacity", 4),\n'
            '  ("CyclicDependency", 5), ("MissingDependency", 6), ("InvalidHandle", 7), ("InvalidState", 8),\n'
            '  ("VersionMismatch", 9), ("CompileFailed", 10), ("IOError", 11), ("UnsupportedPlatform", 12),\n'
            '  ("DeviceLost", 13), ("SurfaceLost", 14), ("InternalError", 15), ("Canceled", 16),\n'
            '  ("QuotaExceeded", 17), ("IncompatibleContent", 18), ("OutOfMemory", 19), ("SizeOverflow", 20),\n'
            '  ("InvalidAlignment", 21), ("CrossContext", 22), ("DuplicateKey", 23), ("InvalidEncoding", 24),\n'
            '  ("Overflow", 25), ("SingularMatrix", 26), ("StaleLease", 27), ("BufferTooSmall", 28),\n'
            ')\n'
            'def verify_repo_parity(repo_root):\n'
            '    # checks param types and return widths\n'
            '    return []\n'
        ),
        "engine/input/input_router.hpp": "using ComboId = uint64_t;\n",
        "engine/runtime_2d/script_world_api.hpp": (
            "struct ScriptStepInfo { double fixedDt = 0.0; };\n"
            "class IScriptWorldContext {\n"
            "public:\n"
            "  virtual Result<ScriptActionState> ReadAction(uint64_t actionId) noexcept = 0;\n"
            "  bool ConsumeBufferedAction(uint64_t actionId) noexcept { return false; }\n"
            "  bool HasComboMatch(uint64_t comboId) const noexcept { return false; }\n"
            "protected:\n"
            "};\n"
        ),
        "engine/runtime_2d/script_bridge_das.cpp": (
            "double WorldFixedDtFn(const ScriptWorldBridgeCtx& ctx) { return ctx.stepInfo.fixedDt; }\n"
            "bool WorldFindNearestEntityFn(ScriptWorldBridgeCtx& ctx, float cx, float cy, float maxRadius) { return false; }\n"
            "bool InputConsumeBufferedFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) { return false; }\n"
            "bool InputHasComboMatchFn(const ScriptWorldBridgeCtx& ctx, uint64_t comboId) { return false; }\n"
            "float ReadActionXFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) { return 0.0f; }\n"
            "float ReadActionYFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) { return 0.0f; }\n"
            "bool ReadActionHeldFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) { return false; }\n"
            "bool ReadActionJustPressedFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) { return false; }\n"
            "bool ReadActionJustReleasedFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) { return false; }\n"
            "bool ReadActionBufferedFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) { return false; }\n"
            "void Reg() {\n"
            + interp_err_consts_src
            + '  das::addExtern<DAS_BIND_FUN(WorldFixedDtFn)>(*this, lib, "world_fixed_dt", rd, "WorldFixedDtFn");\n'
            + '  das::addExtern<DAS_BIND_FUN(WorldFindNearestEntityFn)>(*this, lib, "world_find_nearest_entity", mod, "WorldFindNearestEntityFn");\n'
            + '  das::addExtern<DAS_BIND_FUN(InputConsumeBufferedFn)>(*this, lib, "input_consume_buffered", mod, "InputConsumeBufferedFn");\n'
            + '  das::addExtern<DAS_BIND_FUN(InputHasComboMatchFn)>(*this, lib, "input_has_combo_match", rd, "InputHasComboMatchFn");\n'
            + '  das::addExtern<DAS_BIND_FUN(ReadActionXFn)>(*this, lib, "read_action_x", rd, "ReadActionXFn");\n'
            + '  das::addExtern<DAS_BIND_FUN(ReadActionYFn)>(*this, lib, "read_action_y", rd, "ReadActionYFn");\n'
            + '  das::addExtern<DAS_BIND_FUN(ReadActionHeldFn)>(*this, lib, "read_action_held", rd, "ReadActionHeldFn");\n'
            + '  das::addExtern<DAS_BIND_FUN(ReadActionJustPressedFn)>(*this, lib, "read_action_just_pressed", rd, "ReadActionJustPressedFn");\n'
            + '  das::addExtern<DAS_BIND_FUN(ReadActionJustReleasedFn)>(*this, lib, "read_action_just_released", rd, "ReadActionJustReleasedFn");\n'
            + '  das::addExtern<DAS_BIND_FUN(ReadActionBufferedFn)>(*this, lib, "read_action_buffered", rd, "ReadActionBufferedFn");\n'
            + "}\n"
        ),
        "templates/web/runtime2d_nano_aot_module.das": (
            nano_err_consts_src
            + "struct Runtime2DWorldCtx { fixedDt : double\n bufferedActionIds : uint64[64]\n comboMatchIds : uint64[16] }\n"
            + "def public world_fixed_dt(world : Runtime2DWorldCtx) : double { return world.fixedDt }\n"
            + "def public world_find_nearest_entity(var world : Runtime2DWorldCtx; cx : float; cy : float; maxRadius : float) : bool { return false }\n"
            + "def public input_consume_buffered(var world : Runtime2DWorldCtx; actionId : uint64) : bool { return false }\n"
            + "def public input_has_combo_match(world : Runtime2DWorldCtx; comboId : uint64) : bool { return false }\n"
            + "def public read_action_x(var world : Runtime2DWorldCtx; actionId : uint64) : float { return 0.0f }\n"
            + "def public read_action_y(var world : Runtime2DWorldCtx; actionId : uint64) : float { return 0.0f }\n"
            + "def public read_action_held(var world : Runtime2DWorldCtx; actionId : uint64) : bool { return false }\n"
            + "def public read_action_just_pressed(var world : Runtime2DWorldCtx; actionId : uint64) : bool { return false }\n"
            + "def public read_action_just_released(var world : Runtime2DWorldCtx; actionId : uint64) : bool { return false }\n"
            + "def public read_action_buffered(var world : Runtime2DWorldCtx; actionId : uint64) : bool { return false }\n"
        ),
        "templates/web/runtime2d_nano_aot_host.cpp.tmpl": "// clean host\n",
        "engine/runtime_2d/runtime_script_world.cpp": "// clean\n",
        "engine/runtime_2d/runtime_presentation_commands.cpp": "// clean\n",
        "tools/project_builder/nova_builder/action_map.py": "# clean\n",
        "tools/binding_generator/generate.py": (
            'TYPE_MAP = {"EntityUUID": {}, "Optional": {}}\n'
            'NOVA_ERR_OK = 0\n'
            'struct StringView { uint64_t data_addr; uint32_t length; uint32_t reserved; };\n'
            'static_assert(sizeof(StringView) == 16, "StringView layout");\n'
        ),
        "tools/binding_generator/export_schema.py": (
            'def check_schema_compatibility(b, c):\n'
            '    if c["size"] != b["size"] or c["alignment"] != b["alignment"] or c["triviallyRelocatable"] != b["triviallyRelocatable"]: return ["layout"]\n'
            '    return []\n'
        ),
        "engine/reflection/registry/schema_export.cpp": (
            "Result<void> ClassDB::CheckCompatibilityDetailed(const ClassDB& b, CompatibilityIssue& o) const noexcept {\n"
            "  if ((curType->size % curType->alignment) != 0) return fail(CompatibilityIssue::Kind::TypeLayoutIncompatible);\n"
            "  return Result<void>::Success();\n"
            "}\n"
            "Result<void> ClassDB::CheckCompatibilityWith(const ClassDB& b) const noexcept { return Result<void>::Success(); }\n"
            "Result<void> ClassDB::CheckLayoutCompatibilityWith(const ClassDB& b, CompatibilityIssue& o) const noexcept { return Result<void>::Success(); }\n"
        ),
        "engine/reflection/registry/schema_evolution.cpp": (
            "bool CompareSingleType() {\n"
            "  return SchemaChangeKind::TypeLayoutChanged != SchemaChangeKind::None;\n"
            "}\n"
            "void AppendQuotedJson() {}\n"
        ),
        "engine/kernel/core/kernel.cpp": (
            "const KernelTimeScaleController prevTimeScale = m_timeScale;\n"
            "m_timeScale = prevTimeScale;\n"
        ),
    }
    for rel, content in files.items():
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(content, encoding="utf-8", newline="\n")


def run_self_test() -> int:
    failures: list[str] = []

    def expect(cond: bool, msg: str) -> None:
        if not cond:
            failures.append(msg)

    with tempfile.TemporaryDirectory(prefix="core27_audit_selftest_") as tmp:
        base = Path(tmp)

        # Positive control: clean patched repo -> 0 findings!
        clean_dir = base / "clean"
        _write_clean_synthetic_repo(clean_dir)
        res_clean = audit_repository(clean_dir)
        expect(
            res_clean["counts"]["totalFindings"] == 0,
            f"positive clean repo should have 0 findings, got {res_clean['findings']}",
        )

        # Negative 1: Wrong layout (size/alignment drift) detected cleanly!
        base_schema = {
            "types": [{"guid": "1001", "name": "PlayerHudState", "size": 64, "alignment": 8, "triviallyRelocatable": True}]
        }
        bad_layout_schema = {
            "types": [{"guid": "1001", "name": "PlayerHudState", "size": 72, "alignment": 16, "triviallyRelocatable": True}]
        }
        layout_errs = check_layout_compatibility(base_schema, bad_layout_schema)
        expect(
            len(layout_errs) == 1 and "LAYOUT_MISMATCH" in layout_errs[0] and "size=64" in layout_errs[0] and "size=72" in layout_errs[0],
            f"wrong layout was not pinpointed: {layout_errs}",
        )

        # Negative 2: Width truncation (comboId 64->32 + fixedDt f64->f32 + EntityUUID 128->64)
        trunc_dir = base / "trunc"
        _write_clean_synthetic_repo(trunc_dir)
        p_bridge = trunc_dir / "engine/runtime_2d/script_bridge_das.cpp"
        p_bridge.write_text(
            p_bridge.read_text(encoding="utf-8")
            .replace("double WorldFixedDtFn", "float WorldFixedDtFn")
            .replace("bool WorldFindNearestEntityFn", "uint64_t WorldFindNearestEntityFn")
            .replace("InputHasComboMatchFn(const ScriptWorldBridgeCtx& ctx, uint64_t comboId)", "InputHasComboMatchFn(const ScriptWorldBridgeCtx& ctx, uint32_t comboId)"),
            encoding="utf-8",
        )
        res_trunc = audit_repository(trunc_dir)
        trunc_syms = {f["symbol"] for f in res_trunc["findings"] if f["category"] == "WIDTH_TRUNCATION"}
        opt_syms = {f["symbol"] for f in res_trunc["findings"] if f["category"] == "OPTIONAL_AMBIGUITY"}
        expect("world_fixed_dt" in trunc_syms, f"failed to pinpoint f64->f32 truncation: {trunc_syms}")
        expect("world_find_nearest_entity" in trunc_syms, f"failed to pinpoint 128->64 UUID truncation: {trunc_syms}")
        expect("world_find_nearest_entity" in opt_syms, f"failed to pinpoint Optional collapse: {opt_syms}")
        expect(any("HasComboMatch" in s for s in trunc_syms), f"failed to pinpoint 64->32 comboId truncation: {trunc_syms}")

        # Negative 3: Missing formal API (M01 BufferedActionCount + M03 QueryUiStateFeedback)
        miss_dir = base / "missing"
        _write_clean_synthetic_repo(miss_dir)
        p_api = miss_dir / "engine/runtime_2d/script_world_api.hpp"
        p_api.write_text(
            p_api.read_text(encoding="utf-8").replace(
                "protected:",
                "  ScriptUiStateFeedback QueryUiStateFeedback() const noexcept { return {}; }\n"
                "  uint32_t BufferedActionCount() const noexcept { return 0u; }\n"
                "protected:",
            ),
            encoding="utf-8",
        )
        res_miss = audit_repository(miss_dir)
        miss_findings = [f for f in res_miss["findings"] if f["category"] == "MISSING_API"]
        expect(
            any("QueryUiStateFeedback" in f["symbol"] for f in miss_findings),
            f"failed to pinpoint missing M03 formal API: {miss_findings}",
        )
        expect(
            any("BufferedActionCount" in f["symbol"] for f in miss_findings),
            f"failed to pinpoint missing M01 formal API: {miss_findings}",
        )

        # Negative 9: Dynamic O01 (pres_receipt_exists) and W05 (pres_receipt_handle_kind/generation)
        rcpt_dir = base / "rcpt_o01_w05"
        _write_clean_synthetic_repo(rcpt_dir)
        p_rcpt_bridge = rcpt_dir / "engine/runtime_2d/script_bridge_das.cpp"
        p_rcpt_bridge.write_text(
            p_rcpt_bridge.read_text(encoding="utf-8").replace(
                "void Reg() {",
                "int32_t PresReceiptStatusFn(const ScriptWorldBridgeCtx& ctx, uint64_t id) { if (res.IsErr()) return 0; return 1; }\n"
                "uint64_t PresReceiptHandleFn(const ScriptWorldBridgeCtx& ctx, uint64_t id) { return res.resultHandle.slot; }\n"
                "void Reg() {\n"
                '  das::addExtern<DAS_BIND_FUN(PresReceiptStatusFn)>(*this, lib, "pres_receipt_status", rd, "PresReceiptStatusFn");\n'
                '  das::addExtern<DAS_BIND_FUN(PresReceiptHandleFn)>(*this, lib, "pres_receipt_handle", rd, "PresReceiptHandleFn");',
            ),
            encoding="utf-8",
        )
        p_rcpt_nano = rcpt_dir / "templates/web/runtime2d_nano_aot_module.das"
        p_rcpt_nano.write_text(
            p_rcpt_nano.read_text(encoding="utf-8")
            + "def public pres_receipt_status(world : Runtime2DWorldCtx; id : uint64) : int { return 0 }\n"
            + "def public pres_receipt_handle(world : Runtime2DWorldCtx; id : uint64) : uint64 { return 0ul }\n",
            encoding="utf-8",
        )
        res_rcpt_miss = audit_repository(rcpt_dir)
        expect(
            any(f["category"] == "OPTIONAL_AMBIGUITY" and "pres_receipt_status" in f["symbol"] for f in res_rcpt_miss["findings"]),
            f"failed to pinpoint missing pres_receipt_exists (O01): {res_rcpt_miss['findings']}",
        )
        expect(
            any(f["category"] == "WIDTH_TRUNCATION" and f["symbol"] == "pres_receipt_handle" for f in res_rcpt_miss["findings"]),
            f"failed to pinpoint missing pres_receipt_handle_kind/generation (W05): {res_rcpt_miss['findings']}",
        )
        # Positive companion check: adding pres_receipt_exists + pres_receipt_handle_kind/generation in both bridges clears O01 & W05
        p_rcpt_bridge.write_text(
            p_rcpt_bridge.read_text(encoding="utf-8").replace(
                "void Reg() {",
                "bool PresReceiptExistsFn(const ScriptWorldBridgeCtx& ctx, uint64_t id) { return id != 0u; }\n"
                "uint32_t PresReceiptHandleKindFn(const ScriptWorldBridgeCtx& ctx, uint64_t id) { return 0u; }\n"
                "uint32_t PresReceiptHandleGenerationFn(const ScriptWorldBridgeCtx& ctx, uint64_t id) { return 0u; }\n"
                "void Reg() {\n"
                '  das::addExtern<DAS_BIND_FUN(PresReceiptExistsFn)>(*this, lib, "pres_receipt_exists", rd, "PresReceiptExistsFn");\n'
                '  das::addExtern<DAS_BIND_FUN(PresReceiptHandleKindFn)>(*this, lib, "pres_receipt_handle_kind", rd, "PresReceiptHandleKindFn");\n'
                '  das::addExtern<DAS_BIND_FUN(PresReceiptHandleGenerationFn)>(*this, lib, "pres_receipt_handle_generation", rd, "PresReceiptHandleGenerationFn");',
            ),
            encoding="utf-8",
        )
        p_rcpt_nano.write_text(
            p_rcpt_nano.read_text(encoding="utf-8")
            + "def public pres_receipt_exists(world : Runtime2DWorldCtx; id : uint64) : bool { return id != 0ul }\n"
            + "def public pres_receipt_handle_kind(world : Runtime2DWorldCtx; id : uint64) : uint { return 0u }\n"
            + "def public pres_receipt_handle_generation(world : Runtime2DWorldCtx; id : uint64) : uint { return 0u }\n",
            encoding="utf-8",
        )
        res_rcpt_ok = audit_repository(rcpt_dir)
        expect(
            res_rcpt_ok["counts"]["totalFindings"] == 0,
            f"receipt O01+W05 positive control should have 0 findings, got {res_rcpt_ok['findings']}",
        )

        # Negative 4: Error-code drift (ContractError missing BufferTooSmall) + missing SCRIPT_ERR_*
        err_dir = base / "errdrift"
        _write_clean_synthetic_repo(err_dir)
        p_tickets = err_dir / "engine/runtime_2d/presentation/contract/tickets.hpp"
        p_tickets.write_text(
            p_tickets.read_text(encoding="utf-8").replace("BufferTooSmall = 28u,", ""),
            encoding="utf-8",
        )
        p_nano = err_dir / "templates/web/runtime2d_nano_aot_module.das"
        p_nano.write_text(
            p_nano.read_text(encoding="utf-8").replace("let public SCRIPT_ERR_OK = 0\n", ""),
            encoding="utf-8",
        )
        res_err = audit_repository(err_dir)
        err_cats = [f for f in res_err["findings"] if f["category"] == "ERROR_CODE_GAP"]
        expect(len(err_cats) >= 2, f"failed to pinpoint error-code drift and missing SCRIPT_ERR_*: {err_cats}")

        # Negative 5: Strict JSON rejects NaN, Infinity, -Infinity, duplicate keys, NUL, lone surrogates
        for label_json, bad_raw in (
            ("NaN", b'{"a": NaN}'),
            ("Infinity", b'{"a": Infinity}'),
            ("-Infinity", b'{"a": -Infinity}'),
            ("dup_key", b'{"a": 1, "a": 2}'),
            ("nul_byte", b'{"a": "x\x00y"}'),
            ("surrogate", b'{"a": "\\uD800"}'),
        ):
            rejected = False
            try:
                decode_strict_json(bad_raw, what=label_json)
            except ValueError:
                rejected = True
            expect(rejected, f"strict JSON did not reject {label_json}")

        # Negative 6: Path traversal and NUL guards reject hostile paths fail-closed
        for label_path, bad_path in (
            ("nul_path", str(clean_dir) + "\x00bad"),
            ("dotdot_path", str(clean_dir / ".." / "escape")),
        ):
            rejected = False
            try:
                audit_repository(Path(bad_path))
            except ValueError:
                rejected = True
            expect(rejected, f"path guard did not reject {label_path}")

        # Negative 7: Duplicate layout GUID & bool-as-int layout metadata rejected deterministically
        dup_cand = {
            "types": [
                {"guid": "1001", "name": "PlayerHudState", "size": 64, "alignment": 8, "triviallyRelocatable": True},
                {"guid": "1001", "name": "PlayerHudState", "size": 64, "alignment": 8, "triviallyRelocatable": True},
            ]
        }
        dup_errs = check_layout_compatibility(base_schema, dup_cand)
        expect(len(dup_errs) == 1 and "duplicate" in dup_errs[0], f"duplicate guid not rejected: {dup_errs}")

        bool_size_cand = {
            "types": [{"guid": "1001", "name": "PlayerHudState", "size": True, "alignment": 8, "triviallyRelocatable": True}]
        }
        bool_errs = check_layout_compatibility(base_schema, bool_size_cand)
        expect(len(bool_errs) == 1 and "invalid layout metadata" in bool_errs[0], f"bool size not rejected: {bool_errs}")

        # Negative 8: Reflection C++ layout guard regression detected fail-closed
        refl_dir = base / "refl_layout_miss"
        _write_clean_synthetic_repo(refl_dir)
        p_se = refl_dir / "engine/reflection/registry/schema_export.cpp"
        p_se.write_text(
            p_se.read_text(encoding="utf-8").replace("TypeLayoutIncompatible", "None"),
            encoding="utf-8",
        )
        res_refl = audit_repository(refl_dir)
        refl_layout_syms = {f["symbol"] for f in res_refl["findings"] if f["category"] == "LAYOUT_MISMATCH"}
        expect(
            any("CheckCompatibilityDetailed" in s for s in refl_layout_syms),
            f"failed to pinpoint missing C++ ClassDB layout guard: {refl_layout_syms}",
        )

    if failures:
        for msg in sorted(failures):
            print(f"FAIL: {msg}", file=sys.stderr)
        return 1
    print("PASS audit_script_bindings --self-test (positive=2 negative_layout=4 negative_trunc=4 negative_missing=2 negative_err=2 negative_strict_json=6 negative_path=2)")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, default=DEFAULT_REPO, help="Repository root to audit")
    parser.add_argument("--json-out", type=Path, default=None, help="Optional JSON report output path")
    parser.add_argument("--strict", action="store_true", help="Exit non-zero if any finding is detected")
    parser.add_argument("--self-test", action="store_true", help="Run isolated negative and positive self-tests")
    args = parser.parse_args(argv)

    if args.self_test:
        return run_self_test()

    try:
        repo_path = _safe_existing_dir(args.repo, what="--repo")
        json_out_path = _safe_output_file(args.json_out, what="--json-out") if args.json_out is not None else None
        report = audit_repository(repo_path)
        if json_out_path is not None:
            payload = json.dumps(report, indent=2, ensure_ascii=False, allow_nan=False) + "\n"
            _atomic_write_text(json_out_path, payload, what="--json-out")
    except (ValueError, OSError) as exc:
        print(f"AUDIT_ERROR: {exc}", file=sys.stderr)
        return 2

    c = report["counts"]
    print(
        f"CORE-27 AUDIT | IScriptWorldContext={c['iscriptWorldPublicMethods']} methods | "
        f"interp={c['interpAddExternCount']} nano={c['nanoDefPublicCount']} | "
        f"consts={c['interpConstantCount']}/{c['nanoConstantCount']} | "
        f"errorEnumsAligned={c['errorEnumsAligned']} ({c['errorCodeEnumCount']}) | "
        f"coverage(ok={c['coverageBoundOk']}, defect={c['coverageBoundDefect']}, missing={c['coverageMissing']}, "
        f"cppHandle={c['coverageCppHandleCounterpart']}, plumbing={c['coverageHostPlumbing']}) | "
        f"findings={c['totalFindings']} (P0={c['p0Findings']}, P1={c['p1Findings']}, P2={c['p2Findings']})"
    )
    for f in report["findings"]:
        locs = ", ".join(f["locations"])
        print(f"  [{f['findingId']}][{f['severity']}][{f['category']}][{f['routedCore']}] {f['symbol']} @ {locs}")
        print(f"      expected: {f['expected']}")
        print(f"      actual:   {f['actual']}")

    if args.strict and c["totalFindings"] > 0:
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
