"""Pure-Python 3.11+ ABI & enum parity verifier for NovaEngine SPEC-010 (LBAUDIT-01).

Cross-checks the authoritative ABI / enum / target sources across C++, C#, and Python tools:
  1. sdk/csharp/abi.json
  2. sdk/csharp/Nova.Language.cs
  3. engine/library/public/nova/runtime.hpp            (kRuntimeVersion, Status, RuntimeState)
  4. engine/asset/library/public/nova/resources.hpp    (Target, Profile, Kind, Fault)
  5. engine/asset/library/src/pack.cpp                 (ReadPackage target guard, ReadHeader NPK1 target byte)
  6. tools/asset_baker/nova_baker/library_catalog.py   (_TARGET, _TYPE, _RESOURCE)
  7. tools/project_builder/nova_builder/library_project.py (target & profile whitelists)
  8. tools/project_builder/nova_builder/platform.py    (_ABI, _ENTRY, _SOURCES, _language)

Dynamically verifies N-target parity (both 3-target Windows/Web/Android on 12dd10f
and 4-target Windows/Web/Android/Ios once Target::Ios = 4 lands) and fails closed
on any cross-file drift. Zero third-party dependencies; read-only static inspection.
"""
from __future__ import annotations

import argparse
import ast
from dataclasses import dataclass
import json
from pathlib import Path
import re
import sys
from typing import Any


REQUIRED_FILES: dict[str, str] = {
    "abi_json": "sdk/csharp/abi.json",
    "csharp_wrapper": "sdk/csharp/Nova.Language.cs",
    "runtime_hpp": "engine/library/public/nova/runtime.hpp",
    "resources_hpp": "engine/asset/library/public/nova/resources.hpp",
    "pack_cpp": "engine/asset/library/src/pack.cpp",
    "library_catalog_py": "tools/asset_baker/nova_baker/library_catalog.py",
    "library_project_py": "tools/project_builder/nova_builder/library_project.py",
    "platform_py": "tools/project_builder/nova_builder/platform.py",
}

ABI_PRIMITIVE_TYPES = frozenset({"void", "u8", "u32", "u64", "f32"})
EXPECTED_RUNTIME_STATES = ("Created", "Starting", "Ready", "InFrame", "Stopping", "Stopped")
EXPECTED_CALL_CONVENTION = "cdecl"
EXPECTED_FUNCTION_TABLES = frozenset({"Api", "Game"})
REQUIRED_CORE_FAULTS = frozenset({
    "None",
    "Argument",
    "Version",
    "Source",
    "Missing",
    "Truncated",
    "Trailing",
    "Digest",
    "Json",
    "Catalog",
    "Graph",
    "Pack",
    "Block",
    "Type",
    "Key",
    "LocalId",
    "Variant",
    "NotResident",
    "PayloadBudget",
    "ScratchBudget",
    "FixedBudget",
    "ReaderLimit",
    "WorkLimit",
    "ReceiptLimit",
    "Memory",
    "Held",
    "Expired",
    "Cancelled",
})

_UPPER_CAMEL = re.compile(r"^[A-Z][A-Za-z0-9]*$")
_LOWER_CAMEL = re.compile(r"^[a-z][A-Za-z0-9]*$")
_CPP_ENUM_RE = re.compile(
    r"\benum\s+class\s+([A-Za-z_][A-Za-z0-9_]*)\s*(?::\s*([A-Za-z_][A-Za-z0-9_:]*)\s*)?\{([^}]*)\}\s*;",
    re.MULTILINE,
)
_CPP_CONSTEXPR_RE = re.compile(
    r"\b(?:inline\s+)?constexpr\s+([A-Za-z_][A-Za-z0-9_:]*)\s+([A-Za-z_][A-Za-z0-9_]*)\s*=\s*([^;]+);",
    re.MULTILINE,
)


class ParityParseError(ValueError):
    """Raised when an input artifact cannot be parsed strictly."""


@dataclass(frozen=True)
class Finding:
    code: str
    check: str
    files: tuple[str, ...]
    message: str

    def to_dict(self) -> dict[str, Any]:
        return {
            "code": self.code,
            "check": self.check,
            "files": list(self.files),
            "message": self.message,
        }


@dataclass(frozen=True)
class CppEnum:
    name: str
    underlying_type: str | None
    entries: tuple[tuple[str, int], ...]

    @property
    def names(self) -> tuple[str, ...]:
        return tuple(name for name, _ in self.entries)

    @property
    def values(self) -> tuple[int, ...]:
        return tuple(val for _, val in self.entries)

    def as_dict(self) -> dict[str, int]:
        return dict(self.entries)

    def duplicate_names(self) -> list[str]:
        seen: set[str] = set()
        dupes: list[str] = []
        for name, _ in self.entries:
            if name in seen and name not in dupes:
                dupes.append(name)
            seen.add(name)
        return dupes

    def duplicate_values(self) -> list[int]:
        seen: set[int] = set()
        dupes: list[int] = []
        for _, value in self.entries:
            if value in seen and value not in dupes:
                dupes.append(value)
            seen.add(value)
        return dupes


@dataclass(frozen=True)
class ParityReport:
    repo_root: str
    ok: bool
    checked_files: tuple[str, ...]
    checks_passed: int
    checks_total: int
    matrix: dict[str, Any]
    findings: tuple[Finding, ...]
    warnings: tuple[Finding, ...] = ()

    def to_dict(self) -> dict[str, Any]:
        return {
            "repo_root": self.repo_root,
            "ok": self.ok,
            "checked_files": list(self.checked_files),
            "checks_passed": self.checks_passed,
            "checks_total": self.checks_total,
            "matrix": self.matrix,
            "findings": [f.to_dict() for f in self.findings],
            "warnings": [w.to_dict() for w in self.warnings],
        }


def _is_strict_int(value: object) -> bool:
    return type(value) is int


def _strip_c_style_comments_and_strings(text: str, *, strip_strings: bool = False) -> str:
    """Strip // and /* ... */ comments (and optionally string/char literals) while preserving newlines."""
    out: list[str] = []
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if ch == "/" and nxt == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
            continue
        if ch == "/" and nxt == "*":
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                if text[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
            out.append(" ")
            continue
        if strip_strings and ch == "@" and nxt == '"':
            out.append('""')
            i += 2
            while i < n:
                if text[i] == '"':
                    if i + 1 < n and text[i + 1] == '"':
                        i += 2
                        continue
                    i += 1
                    break
                if text[i] == "\n":
                    out.append("\n")
                i += 1
            continue
        if ch in ('"', "'"):
            quote = ch
            if not strip_strings:
                out.append(ch)
            else:
                out.append(quote + quote)
            i += 1
            while i < n:
                c = text[i]
                if c == "\\" and i + 1 < n:
                    if not strip_strings:
                        out.append(text[i : i + 2])
                    i += 2
                    continue
                if c == quote:
                    if not strip_strings:
                        out.append(c)
                    i += 1
                    break
                if c == "\n":
                    out.append("\n")
                elif not strip_strings:
                    out.append(c)
                i += 1
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def _eval_cpp_int_expr(expr: str) -> int:
    """Evaluate a restricted C++ integer constant expression safely."""
    cleaned = expr.strip()
    cleaned = re.sub(r"\b(0[xX][0-9a-fA-F]+|0[bB][01]+|\d+)[uUlL]+\b", r"\1", cleaned)
    cleaned = re.sub(r"(?<=[0-9a-fA-F])'(?=[0-9a-fA-F])", "", cleaned)
    try:
        node = ast.parse(cleaned, mode="eval").body
    except SyntaxError as exc:
        raise ParityParseError(f"unsupported C++ integer expression: {expr!r}") from exc

    def _eval(n: ast.AST) -> int:
        if isinstance(n, ast.Constant) and type(n.value) is int:
            return n.value
        if isinstance(n, ast.UnaryOp) and isinstance(n.op, (ast.UAdd, ast.USub, ast.Invert)):
            val = _eval(n.operand)
            if isinstance(n.op, ast.UAdd):
                return +val
            if isinstance(n.op, ast.USub):
                return -val
            return ~val
        if isinstance(n, ast.BinOp) and isinstance(
            n.op, (ast.Add, ast.Sub, ast.Mult, ast.LShift, ast.RShift, ast.BitOr, ast.BitAnd, ast.BitXor)
        ):
            left, right = _eval(n.left), _eval(n.right)
            if isinstance(n.op, ast.Add):
                return left + right
            if isinstance(n.op, ast.Sub):
                return left - right
            if isinstance(n.op, ast.Mult):
                return left * right
            if isinstance(n.op, ast.LShift):
                return left << right
            if isinstance(n.op, ast.RShift):
                return left >> right
            if isinstance(n.op, ast.BitOr):
                return left | right
            if isinstance(n.op, ast.BitAnd):
                return left & right
            return left ^ right
        raise ParityParseError(f"unsupported C++ integer expression AST: {expr!r}")

    return _eval(node)


def parse_abi_json(path: Path) -> dict[str, Any]:
    """Parse sdk/csharp/abi.json strictly (rejecting duplicate keys and non-finite constants)."""
    raw = path.read_text(encoding="utf-8")

    def _unique_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
        result: dict[str, Any] = {}
        for key, value in pairs:
            if key in result:
                raise ParityParseError(f"duplicate JSON key {key!r} in {path.name}")
            result[key] = value
        return result

    def _reject_constant(token: str) -> Any:
        raise ParityParseError(f"invalid JSON constant {token!r} in {path.name}")

    try:
        parsed = json.loads(raw, object_pairs_hook=_unique_pairs, parse_constant=_reject_constant)
    except json.JSONDecodeError as exc:
        raise ParityParseError(f"malformed JSON in {path.name}: {exc}") from exc
    if not isinstance(parsed, dict):
        raise ParityParseError(f"expected top-level JSON object in {path.name}")
    return parsed


def parse_cpp_header(path: Path) -> tuple[dict[str, CppEnum], dict[str, tuple[str, int]]]:
    """Extract enum class definitions and scalar integer constexpr constants from a C++ header."""
    raw = path.read_text(encoding="utf-8")
    cleaned = _strip_c_style_comments_and_strings(raw, strip_strings=False)

    enums: dict[str, CppEnum] = {}
    for match in _CPP_ENUM_RE.finditer(cleaned):
        enum_name = match.group(1)
        underlying = match.group(2)
        body = match.group(3)
        if enum_name in enums:
            raise ParityParseError(f"duplicate enum class {enum_name!r} in {path.name}")
        entries: list[tuple[str, int]] = []
        next_value = 0
        for item in body.split(","):
            token = item.strip()
            if not token:
                continue
            if "=" in token:
                name_part, expr_part = token.split("=", 1)
                entry_name = name_part.strip()
                if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", entry_name):
                    raise ParityParseError(f"invalid enumerator {entry_name!r} in {enum_name}")
                value = _eval_cpp_int_expr(expr_part)
            else:
                entry_name = token
                if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", entry_name):
                    raise ParityParseError(f"invalid enumerator {entry_name!r} in {enum_name}")
                value = next_value
            entries.append((entry_name, value))
            next_value = value + 1
        enums[enum_name] = CppEnum(enum_name, underlying, tuple(entries))

    constants: dict[str, tuple[str, int]] = {}
    for match in _CPP_CONSTEXPR_RE.finditer(cleaned):
        ctype, cname, expr = match.group(1), match.group(2), match.group(3).strip()
        try:
            value = _eval_cpp_int_expr(expr)
        except ParityParseError:
            continue
        constants[cname] = (ctype, value)

    return enums, constants


def _split_top_level_args(arg_text: str) -> list[str]:
    """Split a C# argument list on top-level commas, respecting nested (), [], {}."""
    stripped = arg_text.strip()
    if not stripped:
        return []
    args: list[str] = []
    depth_paren = 0
    depth_bracket = 0
    depth_brace = 0
    current: list[str] = []
    for ch in stripped:
        if ch == "(":
            depth_paren += 1
        elif ch == ")":
            depth_paren -= 1
        elif ch == "[":
            depth_bracket += 1
        elif ch == "]":
            depth_bracket -= 1
        elif ch == "{":
            depth_brace += 1
        elif ch == "}":
            depth_brace -= 1
        elif ch == "," and depth_paren == 0 and depth_bracket == 0 and depth_brace == 0:
            args.append("".join(current).strip())
            current = []
            continue
        current.append(ch)
    args.append("".join(current).strip())
    return args


def _extract_balanced(text: str, open_pos: int, open_ch: str, close_ch: str) -> tuple[str, int]:
    """Return content inside balanced delimiters starting at open_pos and the index after close_ch."""
    depth = 0
    for idx in range(open_pos, len(text)):
        c = text[idx]
        if c == open_ch:
            depth += 1
        elif c == close_ch:
            depth -= 1
            if depth == 0:
                return text[open_pos + 1 : idx], idx + 1
    raise ParityParseError(f"unbalanced {open_ch!r} at offset {open_pos}")


def _extract_initializer_fields(body: str) -> tuple[str, ...]:
    """Extract LHS field names from a C# object initializer body `{ a = 1, b = 2 }`."""
    fields: list[str] = []
    for item in _split_top_level_args(body):
        if not item:
            continue
        m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)\s*=", item)
        if m:
            fields.append(m.group(1))
    return tuple(fields)


def parse_csharp_language(path: Path) -> dict[str, Any]:
    """Extract ABI references, API table calls, initializers, and member accesses from Nova.Language.cs."""
    raw = path.read_text(encoding="utf-8")
    code = _strip_c_style_comments_and_strings(raw, strip_strings=True)

    status_refs = sorted(set(re.findall(r"\bNovaLangStatus\.([A-Za-z_][A-Za-z0-9_]*)\b", code)))
    record_refs = sorted(
        {
            name
            for name in re.findall(r"\bNovaLang([A-Z][A-Za-z0-9_]*)\b", code)
            if name != "Status"
        }
    )

    api_calls: list[tuple[str, int]] = []
    for match in re.finditer(r"\bapi\s*->\s*([A-Za-z_][A-Za-z0-9_]*)\s*\(", code):
        func_name = match.group(1)
        paren_pos = match.end() - 1
        inner, _ = _extract_balanced(code, paren_pos, "(", ")")
        args = _split_top_level_args(inner)
        api_calls.append((func_name, len(args)))

    initializers: list[tuple[str, tuple[str, ...]]] = []
    seen_brace_positions: set[int] = set()

    for pattern in (
        re.compile(r"\bNovaLang([A-Z][A-Za-z0-9_]*)\s+[A-Za-z_][A-Za-z0-9_]*\s*=\s*new\s*(?:NovaLang[A-Za-z0-9_]*\s*)?(?:\(\s*\))?\s*\{"),
        re.compile(r"\bnew\s+NovaLang([A-Z][A-Za-z0-9_]*)\s*(?:\(\s*\))?\s*\{"),
    ):
        for match in pattern.finditer(code):
            record_name = match.group(1)
            if record_name == "Status":
                continue
            brace_pos = match.end() - 1
            if brace_pos in seen_brace_positions:
                continue
            seen_brace_positions.add(brace_pos)
            body, _ = _extract_balanced(code, brace_pos, "{", "}")
            initializers.append((record_name, _extract_initializer_fields(body)))

    method_re = re.compile(
        r"\b(?:public|private|internal|protected)\s+(?:static\s+)?NovaLang([A-Z][A-Za-z0-9_]*)\s+[A-Za-z_][A-Za-z0-9_]*\s*\("
    )
    for match in method_re.finditer(code):
        record_name = match.group(1)
        if record_name == "Status":
            continue
        _, after_params = _extract_balanced(code, match.end() - 1, "(", ")")
        brace_idx = code.find("{", after_params)
        semi_idx = code.find(";", after_params)
        if brace_idx == -1 or (semi_idx != -1 and semi_idx < brace_idx):
            continue
        method_body, _ = _extract_balanced(code, brace_idx, "{", "}")
        for ret_match in re.finditer(r"\breturn\s+new\s*\(\s*\)\s*\{", method_body):
            rel_brace = ret_match.end() - 1
            abs_brace = brace_idx + 1 + rel_brace
            if abs_brace in seen_brace_positions:
                continue
            seen_brace_positions.add(abs_brace)
            init_body, _ = _extract_balanced(method_body, rel_brace, "{", "}")
            initializers.append((record_name, _extract_initializer_fields(init_body)))

    decl_re = re.compile(r"\bNovaLang([A-Z][A-Za-z0-9_]*)\s+(?!\*)([A-Za-z_][A-Za-z0-9_]*)\b")
    member_accesses: list[tuple[str, str]] = []
    prop_types: dict[str, str] = {}
    for m in re.finditer(r"\bNovaLang([A-Z][A-Za-z0-9_]*)\s+([A-Z][A-Za-z0-9_]*)\s*\{\s*get\s*;", code):
        if m.group(1) != "Status":
            prop_types[m.group(2)] = m.group(1)

    for prop_name, rec_name in prop_types.items():
        for m in re.finditer(rf"\b{re.escape(prop_name)}\.([A-Za-z_][A-Za-z0-9_]*)(?!\s*\()", code):
            member_accesses.append((rec_name, m.group(1)))

    any_method_re = re.compile(
        r"\b(?:public|private|internal|protected)\s+(?:static\s+)?[A-Za-z_][A-Za-z0-9_<>,\s\?\*]*?\s+([A-Za-z_][A-Za-z0-9_]*)\s*\("
    )
    for m in any_method_re.finditer(code):
        params_text, after_params = _extract_balanced(code, m.end() - 1, "(", ")")
        rest = code[after_params:].lstrip()
        if rest.startswith("=>"):
            semi = code.find(";", after_params)
            if semi == -1:
                continue
            body_text = code[after_params:semi]
        elif rest.startswith("{"):
            brace_idx = code.find("{", after_params)
            body_text, _ = _extract_balanced(code, brace_idx, "{", "}")
        else:
            continue

        local_vars: dict[str, str] = {}
        for dm in decl_re.finditer(params_text + "\n" + body_text):
            rec, vname = dm.group(1), dm.group(2)
            if rec != "Status" and vname not in prop_types:
                local_vars[vname] = rec
        for vname, rec in local_vars.items():
            for am in re.finditer(rf"\b{re.escape(vname)}\.([A-Za-z_][A-Za-z0-9_]*)(?!\s*\()", body_text):
                member_accesses.append((rec, am.group(1)))

    sizeof_refs = sorted(
        {
            name
            for name in re.findall(r"\bsizeof\s*\(\s*NovaLang([A-Z][A-Za-z0-9_]*)\s*\)", code)
            if name != "Status"
        }
    )

    return {
        "status_refs": status_refs,
        "record_refs": record_refs,
        "api_calls": api_calls,
        "initializers": initializers,
        "member_accesses": sorted(set(member_accesses)),
        "sizeof_refs": sizeof_refs,
    }


def _extract_cpp_function_body(code: str, func_name: str) -> str | None:
    pattern = re.compile(rf"\b{re.escape(func_name)}\s*\(")
    for match in pattern.finditer(code):
        _, after_params = _extract_balanced(code, match.end() - 1, "(", ")")
        tail = code[after_params:]
        m_brace = re.match(r"^\s*(?:const\s+)?(?:noexcept(?:\([^)]*\))?\s*)?\{", tail)
        if m_brace:
            brace_pos = after_params + m_brace.end() - 1
            body, _ = _extract_balanced(code, brace_pos, "{", "}")
            return body
    return None


def parse_pack_cpp(path: Path) -> dict[str, Any]:
    """Parse target guard and NPK1 header byte[6] mapping from engine/asset/library/src/pack.cpp."""
    raw = path.read_text(encoding="utf-8")
    code = _strip_c_style_comments_and_strings(raw, strip_strings=False)

    read_package_body = _extract_cpp_function_body(code, "ReadPackage")
    read_header_body = _extract_cpp_function_body(code, "ReadHeader")
    if read_package_body is None or read_header_body is None:
        raise ParityParseError(f"ReadPackage or ReadHeader not found in {path.name}")

    all_targets = sorted(
        {m.group(1) for m in re.finditer(r"\bTarget::([A-Za-z_][A-Za-z0-9_]*)\b", code) if m.group(1) != "None"}
    )
    rp_targets = sorted(
        {
            m.group(1)
            for m in re.finditer(r"\bTarget::([A-Za-z_][A-Za-z0-9_]*)\b", read_package_body)
            if m.group(1) != "None"
        }
    )
    # If ReadPackage delegates target validation to a helper in pack.cpp, fall back to all handled Target:: refs.
    guard_targets = rp_targets if rp_targets else all_targets

    # Extract explicit Target::X -> byte mappings from switch/case, if/else, or ternary chains in pack.cpp.
    header_map: dict[str, int] = {}
    duplicate_targets: list[str] = []

    def _record_mapping(name: str, expr: str) -> None:
        if name == "None":
            return
        val = _eval_cpp_int_expr(expr)
        key = name.lower()
        if key in header_map and header_map[key] != val:
            duplicate_targets.append(key)
        header_map[key] = val

    # 1. Switch cases: `case Target::Windows: return 1;` or `case Target::Windows: expected[6] = 1;`
    for m in re.finditer(
        r"\bcase\s+Target::([A-Za-z_][A-Za-z0-9_]*)\s*:\s*(?:return|[\w\[\]]+\s*=)\s*"
        r"(?:static_cast<[^>]+>\s*\(\s*)?(0[xX][0-9a-fA-F]+|\d+)[uUlL]*\s*\)?\s*;",
        code,
    ):
        _record_mapping(m.group(1), m.group(2))

    # 2. If statements: `if (target == Target::Windows) { return 1; }` or `expected[6] = 1;`
    for m in re.finditer(
        r"\bif\s*\(\s*(?:[\w.->]+\s*==\s*Target::([A-Za-z_][A-Za-z0-9_]*)|"
        r"Target::([A-Za-z_][A-Za-z0-9_]*)\s*==\s*[\w.->]+)\s*\)\s*\{?\s*"
        r"(?:return|[\w\[\]]+\s*=)\s*(?:static_cast<[^>]+>\s*\(\s*)?(0[xX][0-9a-fA-F]+|\d+)[uUlL]*\s*\)?\s*;",
        code,
    ):
        _record_mapping(m.group(1) or m.group(2), m.group(3))

    # 3. Ternary branches in expected[6] = ... or TargetByte helper return ...
    for m in re.finditer(
        r"(?:[\w.->]+\s*==\s*Target::([A-Za-z_][A-Za-z0-9_]*)|"
        r"Target::([A-Za-z_][A-Za-z0-9_]*)\s*==\s*[\w.->]+)\s*\?\s*"
        r"(?:static_cast<[^>]+>\s*\(\s*)?(0[xX][0-9a-fA-F]+|\d+)[uUlL]*\s*\)?",
        code,
    ):
        _record_mapping(m.group(1) or m.group(2), m.group(3))

    # Detect exact baseline 12dd10f 2-way ternary defect:
    #   expected[6] = directory.info.target == Target::Windows ? 1 : 2;
    legacy_ternary_re = re.compile(
        r"\bexpected\s*\[\s*6\s*\]\s*=\s*[\w.->]+\s*==\s*Target::Windows\s*\?\s*1[uUlL]*\s*:\s*2[uUlL]*\s*;"
    )
    is_legacy_ternary = bool(legacy_ternary_re.search(read_header_body)) and set(header_map.keys()) == {"windows"}

    # Detect malformed 2-way ternary like `expected[6] = directory.info.target == Target::Windows ? 1 : 9;`
    any_two_way_re = re.compile(
        r"\bexpected\s*\[\s*6\s*\]\s*=\s*[\w.->]+\s*==\s*Target::([A-Za-z_][A-Za-z0-9_]*)\s*\?\s*"
        r"(0[xX][0-9a-fA-F]+|\d+)[uUlL]*\s*:\s*(0[xX][0-9a-fA-F]+|\d+)[uUlL]*\s*;"
    )
    two_way_match = any_two_way_re.search(read_header_body)

    # Detect direct static_cast<uint8_t>(...target...) encoding.
    uses_static_cast = bool(
        re.search(r"static_cast\s*<\s*uint8_t\s*>\s*\(\s*[\w.->]*target\b", code, re.IGNORECASE)
    )

    return {
        "guard_targets": sorted(t.lower() for t in guard_targets),
        "all_targets": sorted(t.lower() for t in all_targets),
        "header_map": header_map,
        "duplicate_targets": duplicate_targets,
        "is_legacy_ternary": is_legacy_ternary,
        "has_nonlegacy_two_way_ternary": bool(two_way_match) and not is_legacy_ternary,
        "uses_static_cast": uses_static_cast,
    }


def _eval_dict_node_strict(
    node: ast.AST,
    var_name: str,
    source_name: str,
    *,
    keys_only: bool = False,
) -> dict[Any, Any]:
    """Evaluate a Python dict AST node strictly, rejecting duplicate keys."""
    if not isinstance(node, ast.Dict):
        raise ParityParseError(f"{var_name} in {source_name} is not a dict literal")
    result: dict[Any, Any] = {}
    for k_node, v_node in zip(node.keys, node.values):
        if k_node is None:
            raise ParityParseError(f"dict unpacking not allowed in {var_name} ({source_name})")
        try:
            key = ast.literal_eval(k_node)
        except (ValueError, SyntaxError) as exc:
            raise ParityParseError(f"non-literal key in {var_name} ({source_name}): {exc}") from exc
        if key in result:
            raise ParityParseError(f"duplicate key {key!r} in {var_name} ({source_name})")
        if keys_only:
            result[key] = True
        else:
            try:
                val = ast.literal_eval(v_node)
            except (ValueError, SyntaxError) as exc:
                raise ParityParseError(f"non-literal value in {var_name} ({source_name}): {exc}") from exc
            result[key] = val
    return result


def parse_python_module_dicts(
    path: Path,
    names: tuple[str, ...],
    *,
    keys_only_names: frozenset[str] = frozenset(),
) -> tuple[ast.Module, dict[str, dict[Any, Any]]]:
    """Parse a Python source file with AST and extract requested top-level dict literals strictly."""
    try:
        tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
    except SyntaxError as exc:
        raise ParityParseError(f"Python syntax error in {path.name}: {exc}") from exc

    found: dict[str, dict[Any, Any]] = {}
    for stmt in tree.body:
        target_name: str | None = None
        value_node: ast.AST | None = None
        if isinstance(stmt, ast.Assign) and len(stmt.targets) == 1 and isinstance(stmt.targets[0], ast.Name):
            target_name = stmt.targets[0].id
            value_node = stmt.value
        elif isinstance(stmt, ast.AnnAssign) and isinstance(stmt.target, ast.Name) and stmt.value is not None:
            target_name = stmt.target.id
            value_node = stmt.value
        if target_name in names and value_node is not None:
            if target_name in found:
                raise ParityParseError(f"duplicate top-level definition of {target_name} in {path.name}")
            found[target_name] = _eval_dict_node_strict(
                value_node,
                target_name,
                path.name,
                keys_only=(target_name in keys_only_names),
            )
    return tree, found


def _eval_string_collection(node: ast.AST, env: dict[str, tuple[str, ...]]) -> tuple[str, ...] | None:
    """Resolve a tuple/list/set/frozenset/dict of string literals or a top-level constant name."""
    if isinstance(node, ast.Name):
        return env.get(node.id)
    if isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and node.func.id in ("set", "frozenset", "tuple", "list"):
        if len(node.args) == 1:
            return _eval_string_collection(node.args[0], env)
        return None
    if isinstance(node, (ast.Tuple, ast.List, ast.Set)):
        items: list[str] = []
        for elt in node.elts:
            if isinstance(elt, ast.Constant) and isinstance(elt.value, str):
                items.append(elt.value)
            else:
                return None
        return tuple(items)
    if isinstance(node, ast.Dict):
        keys: list[str] = []
        for k in node.keys:
            if isinstance(k, ast.Constant) and isinstance(k.value, str):
                keys.append(k.value)
            else:
                return None
        return tuple(keys)
    return None


def _is_field_expr(node: ast.AST, field_name: str) -> bool:
    """Return True if node represents `<field_name>`, `obj.get('<field_name>')`, or `obj['<field_name>']`."""
    if isinstance(node, ast.Name) and node.id == field_name:
        return True
    if (
        isinstance(node, ast.Call)
        and isinstance(node.func, ast.Attribute)
        and node.func.attr == "get"
        and len(node.args) >= 1
        and isinstance(node.args[0], ast.Constant)
        and node.args[0].value == field_name
    ):
        return True
    if (
        isinstance(node, ast.Subscript)
        and isinstance(node.slice, ast.Constant)
        and node.slice.value == field_name
    ):
        return True
    return False


def parse_library_project(path: Path) -> dict[str, Any]:
    """Parse target and profile membership whitelists from tools/project_builder/nova_builder/library_project.py."""
    try:
        tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
    except SyntaxError as exc:
        raise ParityParseError(f"Python syntax error in {path.name}: {exc}") from exc

    const_collections: dict[str, tuple[str, ...]] = {}
    for stmt in tree.body:
        name: str | None = None
        val_node: ast.AST | None = None
        if isinstance(stmt, ast.Assign) and len(stmt.targets) == 1 and isinstance(stmt.targets[0], ast.Name):
            name, val_node = stmt.targets[0].id, stmt.value
        elif isinstance(stmt, ast.AnnAssign) and isinstance(stmt.target, ast.Name) and stmt.value is not None:
            name, val_node = stmt.target.id, stmt.value
        if name and val_node is not None:
            resolved = _eval_string_collection(val_node, const_collections)
            if resolved is not None:
                const_collections[name] = resolved

    target_sets: list[tuple[int, tuple[str, ...]]] = []
    profile_sets: list[tuple[int, tuple[str, ...]]] = []
    for node in ast.walk(tree):
        if isinstance(node, ast.Compare) and len(node.ops) == 1 and isinstance(node.ops[0], (ast.In, ast.NotIn)):
            rhs = _eval_string_collection(node.comparators[0], const_collections)
            if rhs is None or not rhs:
                continue
            if _is_field_expr(node.left, "target"):
                target_sets.append((getattr(node, "lineno", 0), rhs))
            elif _is_field_expr(node.left, "profile"):
                profile_sets.append((getattr(node, "lineno", 0), rhs))

    return {
        "target_checks": sorted(target_sets),
        "profile_checks": sorted(profile_sets),
    }


def parse_library_catalog(path: Path) -> dict[str, Any]:
    """Parse _TARGET, _TYPE, _GROUP, and _RESOURCE from tools/asset_baker/nova_baker/library_catalog.py."""
    _, dicts = parse_python_module_dicts(path, ("_TARGET", "_TYPE", "_GROUP", "_RESOURCE"))
    missing = [name for name in ("_TARGET", "_TYPE") if name not in dicts]
    if missing:
        raise ParityParseError(f"missing {', '.join(missing)} in {path.name}")
    return dicts


def _extract_platform_language_checks(tree: ast.Module) -> dict[str, Any]:
    """Inspect platform.py::_language() for equality checks on meta['abiVersion'] and meta['callConvention']."""
    checks: dict[str, Any] = {}
    for stmt in tree.body:
        if isinstance(stmt, ast.FunctionDef) and stmt.name == "_language":
            for node in ast.walk(stmt):
                if isinstance(node, ast.Compare) and len(node.ops) == 1 and isinstance(node.ops[0], ast.Eq):
                    left, right = node.left, node.comparators[0]
                    for sub, lit in ((left, right), (right, left)):
                        if (
                            isinstance(sub, ast.Subscript)
                            and isinstance(sub.value, ast.Name)
                            and sub.value.id == "meta"
                            and isinstance(sub.slice, ast.Constant)
                            and isinstance(sub.slice.value, str)
                            and isinstance(lit, ast.Constant)
                        ):
                            key = sub.slice.value
                            if key in ("abiVersion", "callConvention"):
                                checks[key] = lit.value
    return checks


def parse_platform_py(path: Path) -> dict[str, Any]:
    """Parse _ABI, _ENTRY, _SOURCES, and _language() checks from tools/project_builder/nova_builder/platform.py."""
    tree, dicts = parse_python_module_dicts(
        path,
        ("_ABI", "_ENTRY", "_SOURCES"),
        keys_only_names=frozenset({"_ENTRY", "_SOURCES"}),
    )
    missing = [name for name in ("_ABI", "_ENTRY", "_SOURCES") if name not in dicts]
    if missing:
        raise ParityParseError(f"missing {', '.join(missing)} in {path.name}")
    return {
        **dicts,
        "language_checks": _extract_platform_language_checks(tree),
    }


def _valid_abi_type(spec: object, records: dict[str, Any], *, allow_bare_void: bool) -> bool:
    if not isinstance(spec, str) or not spec:
        return False
    base = spec.removeprefix("const ").removesuffix("*")
    if base not in ABI_PRIMITIVE_TYPES and base not in records:
        return False
    if spec not in (base, base + "*", "const " + base + "*"):
        return False
    if spec == "void" and not allow_bare_void:
        return False
    return True


def _check_abi_json_schema(abi: dict[str, Any], findings: list[Finding]) -> bool:
    before = len(findings)
    f_abi = (REQUIRED_FILES["abi_json"],)

    for field in ("abiVersion", "runtimeVersion"):
        val = abi.get(field)
        if not _is_strict_int(val) or val <= 0:
            findings.append(Finding("abi_invalid_version", "abi_json_schema", f_abi, f"{field} must be a positive int, got {val!r}"))

    if abi.get("callConvention") != EXPECTED_CALL_CONVENTION:
        findings.append(
            Finding(
                "abi_invalid_call_convention",
                "abi_json_schema",
                f_abi,
                f"callConvention must be {EXPECTED_CALL_CONVENTION!r}, got {abi.get('callConvention')!r}",
            )
        )

    statuses = abi.get("statusCodes")
    if not isinstance(statuses, dict) or not statuses:
        findings.append(Finding("abi_missing_status_codes", "abi_json_schema", f_abi, "statusCodes must be a non-empty object"))
    else:
        for name, code in statuses.items():
            if not isinstance(name, str) or not _UPPER_CAMEL.fullmatch(name):
                findings.append(Finding("abi_invalid_status_name", "abi_json_schema", f_abi, f"invalid status name {name!r}"))
            if not _is_strict_int(code):
                findings.append(Finding("abi_invalid_status_value", "abi_json_schema", f_abi, f"status {name!r} has non-int value {code!r}"))
        if statuses.get("Ok") != 0:
            findings.append(Finding("abi_ok_not_zero", "abi_json_schema", f_abi, f"statusCodes.Ok must be 0, got {statuses.get('Ok')!r}"))
        values = [v for v in statuses.values() if _is_strict_int(v)]
        if len(values) == len(statuses) and values != list(range(len(statuses))):
            findings.append(
                Finding(
                    "abi_noncontiguous_statuses",
                    "abi_json_schema",
                    f_abi,
                    f"statusCodes values must be contiguous 0..{len(statuses) - 1}, got {values}",
                )
            )

    records = abi.get("records")
    functions = abi.get("functions")
    if not isinstance(records, dict) or not records:
        findings.append(Finding("abi_missing_records", "abi_json_schema", f_abi, "records must be a non-empty object"))
        return False
    if not isinstance(functions, dict):
        findings.append(Finding("abi_missing_functions", "abi_json_schema", f_abi, "functions must be an object"))
        return False

    if set(functions.keys()) != EXPECTED_FUNCTION_TABLES:
        findings.append(
            Finding(
                "abi_function_tables_mismatch",
                "abi_json_schema",
                f_abi,
                f"functions tables must be {sorted(EXPECTED_FUNCTION_TABLES)}, got {sorted(functions.keys())}",
            )
        )
    for table_name in EXPECTED_FUNCTION_TABLES:
        if table_name not in records:
            findings.append(Finding("abi_missing_table_record", "abi_json_schema", f_abi, f"missing record for function table {table_name!r}"))

    for rec_name, fields in records.items():
        if not isinstance(rec_name, str) or not _UPPER_CAMEL.fullmatch(rec_name):
            findings.append(Finding("abi_invalid_record_name", "abi_json_schema", f_abi, f"invalid record name {rec_name!r}"))
        if not isinstance(fields, dict):
            findings.append(Finding("abi_invalid_record_fields", "abi_json_schema", f_abi, f"record {rec_name!r} fields must be an object"))
            continue
        table_funcs = functions.get(rec_name, {})
        if isinstance(table_funcs, dict):
            overlap = sorted(set(fields.keys()) & set(table_funcs.keys()))
            if overlap:
                findings.append(
                    Finding(
                        "abi_field_function_overlap",
                        "abi_json_schema",
                        f_abi,
                        f"record {rec_name!r} shares field/function names: {overlap}",
                    )
                )
        for field_name, field_type in fields.items():
            if not isinstance(field_name, str) or not _LOWER_CAMEL.fullmatch(field_name):
                findings.append(
                    Finding("abi_invalid_field_name", "abi_json_schema", f_abi, f"invalid field {rec_name}.{field_name!r}")
                )
            if not _valid_abi_type(field_type, records, allow_bare_void=False):
                findings.append(
                    Finding("abi_invalid_field_type", "abi_json_schema", f_abi, f"invalid type {field_type!r} on {rec_name}.{field_name}")
                )

    for table_name, funcs in functions.items():
        if not isinstance(funcs, dict) or not funcs:
            findings.append(Finding("abi_invalid_function_table", "abi_json_schema", f_abi, f"function table {table_name!r} must be a non-empty object"))
            continue
        for fn_name, sig in funcs.items():
            if not isinstance(fn_name, str) or not _LOWER_CAMEL.fullmatch(fn_name):
                findings.append(Finding("abi_invalid_function_name", "abi_json_schema", f_abi, f"invalid function {table_name}.{fn_name!r}"))
            if not isinstance(sig, list) or not sig:
                findings.append(Finding("abi_invalid_signature", "abi_json_schema", f_abi, f"signature for {table_name}.{fn_name} must be a non-empty list"))
                continue
            if not _valid_abi_type(sig[0], records, allow_bare_void=True):
                findings.append(
                    Finding("abi_invalid_return_type", "abi_json_schema", f_abi, f"invalid return type {sig[0]!r} on {table_name}.{fn_name}")
                )
            for idx, param_type in enumerate(sig[1:], start=1):
                if not _valid_abi_type(param_type, records, allow_bare_void=False):
                    findings.append(
                        Finding(
                            "abi_invalid_param_type",
                            "abi_json_schema",
                            f_abi,
                            f"invalid param #{idx} type {param_type!r} on {table_name}.{fn_name}",
                        )
                    )

    api_rec = records.get("Api")
    if isinstance(api_rec, dict) and (api_rec.get("version") != "u32" or api_rec.get("bytes") != "u32"):
        findings.append(Finding("abi_api_header_mismatch", "abi_json_schema", f_abi, "Api record must contain version: u32 and bytes: u32"))
    game_rec = records.get("Game")
    if isinstance(game_rec, dict) and (
        game_rec.get("version") != "u32" or game_rec.get("bytes") != "u32" or game_rec.get("api") != "const Api*"
    ):
        findings.append(
            Finding("abi_game_header_mismatch", "abi_json_schema", f_abi, "Game record must contain version: u32, bytes: u32, api: const Api*")
        )

    return len(findings) == before


def _check_cpp_enum_basics(
    enum: CppEnum | None,
    expected_name: str,
    check_name: str,
    file_rel: str,
    findings: list[Finding],
    *,
    require_first_zero_name: str | None = None,
) -> bool:
    before = len(findings)
    files = (file_rel,)
    if enum is None:
        findings.append(Finding("cpp_enum_missing", check_name, files, f"missing enum class {expected_name} in {file_rel}"))
        return False
    if enum.underlying_type != "uint32_t":
        findings.append(
            Finding(
                "cpp_enum_underlying_type",
                check_name,
                files,
                f"{expected_name} underlying type must be uint32_t, got {enum.underlying_type!r}",
            )
        )
    if not enum.entries:
        findings.append(Finding("cpp_enum_empty", check_name, files, f"enum class {expected_name} has no enumerators"))
        return False
    dup_names = enum.duplicate_names()
    if dup_names:
        findings.append(Finding("cpp_enum_duplicate_name", check_name, files, f"{expected_name} has duplicate names: {dup_names}"))
    dup_vals = enum.duplicate_values()
    if dup_vals:
        findings.append(Finding("cpp_enum_duplicate_value", check_name, files, f"{expected_name} has duplicate numeric values: {dup_vals}"))
    if list(enum.values) != list(range(len(enum.entries))):
        findings.append(
            Finding(
                "cpp_enum_noncontiguous",
                check_name,
                files,
                f"{expected_name} values must be contiguous 0..{len(enum.entries) - 1}, got {list(enum.values)}",
            )
        )
    if require_first_zero_name is not None:
        first_name, first_val = enum.entries[0]
        if first_name != require_first_zero_name or first_val != 0:
            findings.append(
                Finding(
                    "cpp_enum_zero_sentinel",
                    check_name,
                    files,
                    f"{expected_name} must start with {require_first_zero_name} = 0, got {first_name} = {first_val}",
                )
            )
    return len(findings) == before


def _check_runtime_version_parity(
    abi: dict[str, Any],
    runtime_consts: dict[str, tuple[str, int]],
    findings: list[Finding],
) -> bool:
    before = len(findings)
    files = (REQUIRED_FILES["abi_json"], REQUIRED_FILES["runtime_hpp"])
    entry = runtime_consts.get("kRuntimeVersion")
    if entry is None:
        findings.append(Finding("runtime_version_missing", "runtime_version_parity", files, "kRuntimeVersion not found in runtime.hpp"))
        return False
    ctype, cval = entry
    if ctype != "uint32_t":
        findings.append(Finding("runtime_version_type", "runtime_version_parity", files, f"kRuntimeVersion type must be uint32_t, got {ctype!r}"))
    abi_rv = abi.get("runtimeVersion")
    if cval != abi_rv:
        findings.append(
            Finding(
                "runtime_version_mismatch",
                "runtime_version_parity",
                files,
                f"runtime.hpp kRuntimeVersion ({cval}) != abi.json runtimeVersion ({abi_rv!r})",
            )
        )
    return len(findings) == before


def _check_runtime_status_parity(
    abi: dict[str, Any],
    runtime_enums: dict[str, CppEnum],
    findings: list[Finding],
) -> bool:
    before = len(findings)
    files = (REQUIRED_FILES["runtime_hpp"], REQUIRED_FILES["abi_json"])
    status_enum = runtime_enums.get("Status")
    _check_cpp_enum_basics(
        status_enum,
        "Status",
        "runtime_status_parity",
        REQUIRED_FILES["runtime_hpp"],
        findings,
        require_first_zero_name="Ok",
    )
    abi_statuses = abi.get("statusCodes")
    if status_enum is not None and isinstance(abi_statuses, dict):
        rt_map = status_enum.as_dict()
        missing_in_abi = sorted(set(rt_map.keys()) - set(abi_statuses.keys()))
        if missing_in_abi:
            findings.append(
                Finding(
                    "status_missing_in_abi",
                    "runtime_status_parity",
                    files,
                    f"runtime.hpp Status enumerators missing from abi.json statusCodes: {missing_in_abi}",
                )
            )
        if rt_map.get("Ok") != abi_statuses.get("Ok"):
            findings.append(
                Finding(
                    "status_ok_mismatch",
                    "runtime_status_parity",
                    files,
                    f"Status::Ok ({rt_map.get('Ok')!r}) != abi.json statusCodes.Ok ({abi_statuses.get('Ok')!r})",
                )
            )
    return len(findings) == before


def _check_runtime_state_integrity(
    runtime_enums: dict[str, CppEnum],
    findings: list[Finding],
) -> bool:
    before = len(findings)
    file_rel = REQUIRED_FILES["runtime_hpp"]
    state_enum = runtime_enums.get("RuntimeState")
    _check_cpp_enum_basics(
        state_enum,
        "RuntimeState",
        "runtime_state_integrity",
        file_rel,
        findings,
        require_first_zero_name="Created",
    )
    if state_enum is not None and state_enum.names != EXPECTED_RUNTIME_STATES:
        findings.append(
            Finding(
                "runtime_state_sequence_drift",
                "runtime_state_integrity",
                (file_rel,),
                f"RuntimeState sequence must be {list(EXPECTED_RUNTIME_STATES)}, got {list(state_enum.names)}",
            )
        )
    return len(findings) == before


def _check_csharp_abi_parity(
    abi: dict[str, Any],
    cs_info: dict[str, Any],
    findings: list[Finding],
) -> bool:
    before = len(findings)
    files = (REQUIRED_FILES["csharp_wrapper"], REQUIRED_FILES["abi_json"])
    statuses = abi.get("statusCodes") if isinstance(abi.get("statusCodes"), dict) else {}
    records = abi.get("records") if isinstance(abi.get("records"), dict) else {}
    api_funcs = abi.get("functions", {}).get("Api") if isinstance(abi.get("functions"), dict) else {}
    if not isinstance(api_funcs, dict):
        api_funcs = {}

    if not cs_info["status_refs"]:
        findings.append(Finding("csharp_no_status_refs", "csharp_abi_parity", files, "Nova.Language.cs has no NovaLangStatus references"))
    unknown_statuses = sorted(set(cs_info["status_refs"]) - set(statuses.keys()))
    if unknown_statuses:
        findings.append(
            Finding(
                "csharp_unknown_status",
                "csharp_abi_parity",
                files,
                f"Nova.Language.cs references undefined NovaLangStatus members: {unknown_statuses}",
            )
        )

    unknown_records = sorted(set(cs_info["record_refs"]) - set(records.keys()))
    if unknown_records:
        findings.append(
            Finding(
                "csharp_unknown_record",
                "csharp_abi_parity",
                files,
                f"Nova.Language.cs references undefined NovaLang records: {unknown_records}",
            )
        )

    called_funcs: set[str] = set()
    for fn_name, arg_count in cs_info["api_calls"]:
        called_funcs.add(fn_name)
        if fn_name not in api_funcs:
            findings.append(
                Finding(
                    "csharp_unknown_api_function",
                    "csharp_abi_parity",
                    files,
                    f"Nova.Language.cs calls api->{fn_name}() which is not in abi.json functions.Api",
                )
            )
            continue
        sig = api_funcs[fn_name]
        if isinstance(sig, list) and sig:
            expected_arity = len(sig) - 1
            if arg_count != expected_arity:
                findings.append(
                    Finding(
                        "csharp_api_arity_mismatch",
                        "csharp_abi_parity",
                        files,
                        f"api->{fn_name} called with {arg_count} args in Nova.Language.cs, abi.json expects {expected_arity}",
                    )
                )

    uncalled_funcs = sorted(set(api_funcs.keys()) - called_funcs)
    if uncalled_funcs:
        findings.append(
            Finding(
                "csharp_uncalled_api_function",
                "csharp_abi_parity",
                files,
                f"abi.json functions.Api entries not wired in Nova.Language.cs: {uncalled_funcs}",
            )
        )

    initialized_by_record: dict[str, set[str]] = {}
    for rec_name, init_fields in cs_info["initializers"]:
        if rec_name not in records or not isinstance(records[rec_name], dict):
            findings.append(
                Finding("csharp_initializer_unknown_record", "csharp_abi_parity", files, f"initializer targets unknown record NovaLang{rec_name}")
            )
            continue
        declared = set(records[rec_name].keys())
        initialized_by_record.setdefault(rec_name, set()).update(init_fields)
        unknown_fields = sorted(set(init_fields) - declared)
        if unknown_fields:
            findings.append(
                Finding(
                    "csharp_unknown_initializer_field",
                    "csharp_abi_parity",
                    files,
                    f"NovaLang{rec_name} initializer assigns unknown fields not in abi.json: {unknown_fields}",
                )
            )

    for versioned_rec in ("Batch", "Text"):
        if versioned_rec in initialized_by_record:
            missing_hdr = sorted({"version", "bytes"} - initialized_by_record[versioned_rec])
            if missing_hdr:
                findings.append(
                    Finding(
                        "csharp_missing_version_header",
                        "csharp_abi_parity",
                        files,
                        f"NovaLang{versioned_rec} initializer in Nova.Language.cs omits required header fields: {missing_hdr}",
                    )
                )

    for rec_name, field_name in cs_info["member_accesses"]:
        if rec_name not in records or not isinstance(records[rec_name], dict):
            continue
        if field_name not in records[rec_name]:
            findings.append(
                Finding(
                    "csharp_unknown_member_access",
                    "csharp_abi_parity",
                    files,
                    f"Nova.Language.cs accesses unknown field {field_name!r} on NovaLang{rec_name}",
                )
            )

    return len(findings) == before


def _check_resources_enum_integrity(
    res_enums: dict[str, CppEnum],
    findings: list[Finding],
) -> bool:
    before = len(findings)
    file_rel = REQUIRED_FILES["resources_hpp"]
    for enum_name in ("Target", "Profile", "Kind", "Fault"):
        _check_cpp_enum_basics(
            res_enums.get(enum_name),
            enum_name,
            "resources_enum_integrity",
            file_rel,
            findings,
            require_first_zero_name="None",
        )
    fault_enum = res_enums.get("Fault")
    if fault_enum is not None:
        missing_faults = sorted(REQUIRED_CORE_FAULTS - set(fault_enum.names))
        if missing_faults:
            findings.append(
                Finding(
                    "resources_fault_missing_core",
                    "resources_enum_integrity",
                    (file_rel,),
                    f"resources.hpp Fault is missing required core enumerators: {missing_faults}",
                )
            )
    return len(findings) == before


def _check_target_parity(
    res_enums: dict[str, CppEnum],
    catalog_info: dict[str, Any],
    project_info: dict[str, Any],
    platform_info: dict[str, Any],
    findings: list[Finding],
) -> bool:
    before = len(findings)
    files = (
        REQUIRED_FILES["resources_hpp"],
        REQUIRED_FILES["library_catalog_py"],
        REQUIRED_FILES["library_project_py"],
        REQUIRED_FILES["platform_py"],
    )
    target_enum = res_enums.get("Target")
    py_target = catalog_info["_TARGET"]

    for key, val in py_target.items():
        if not isinstance(key, str) or not key or key != key.lower():
            findings.append(
                Finding("catalog_target_key_format", "target_parity", (REQUIRED_FILES["library_catalog_py"],), f"_TARGET key must be lowercase str, got {key!r}")
            )
        if not _is_strict_int(val) or val <= 0:
            findings.append(
                Finding("catalog_target_value_invalid", "target_parity", (REQUIRED_FILES["library_catalog_py"],), f"_TARGET[{key!r}] must be a positive int, got {val!r}")
            )
    if len(set(py_target.values())) != len(py_target):
        findings.append(
            Finding("catalog_target_duplicate_value", "target_parity", (REQUIRED_FILES["library_catalog_py"],), f"_TARGET has duplicate numeric values: {py_target}")
        )

    if target_enum is not None:
        cpp_targets = {name.lower(): val for name, val in target_enum.entries if name != "None"}
        if cpp_targets != py_target:
            findings.append(
                Finding(
                    "target_enum_drift",
                    "target_parity",
                    (REQUIRED_FILES["resources_hpp"], REQUIRED_FILES["library_catalog_py"]),
                    f"resources.hpp Target {cpp_targets} != library_catalog.py _TARGET {py_target}",
                )
            )
        expected_target_keys = set(cpp_targets.keys())
    else:
        expected_target_keys = set(py_target.keys())

    # Cross-check tools/project_builder/nova_builder/library_project.py target whitelists.
    project_target_checks = project_info["target_checks"]
    if not project_target_checks:
        findings.append(
            Finding(
                "library_project_targets_missing",
                "target_parity",
                (REQUIRED_FILES["library_project_py"],),
                "no target whitelist check found in library_project.py",
            )
        )
    else:
        for lineno, items in project_target_checks:
            if set(items) != expected_target_keys:
                findings.append(
                    Finding(
                        "library_project_targets_drift",
                        "target_parity",
                        (REQUIRED_FILES["resources_hpp"], REQUIRED_FILES["library_project_py"]),
                        f"library_project.py:{lineno} target whitelist {sorted(set(items))} != expected {sorted(expected_target_keys)}",
                    )
                )

    entry_keys = set(platform_info["_ENTRY"].keys())
    source_keys = set(platform_info["_SOURCES"].keys())
    if entry_keys != expected_target_keys:
        findings.append(
            Finding(
                "platform_entry_targets_drift",
                "target_parity",
                files,
                f"platform.py _ENTRY targets {sorted(entry_keys)} != expected {sorted(expected_target_keys)}",
            )
        )
    if source_keys != expected_target_keys:
        findings.append(
            Finding(
                "platform_sources_targets_drift",
                "target_parity",
                files,
                f"platform.py _SOURCES targets {sorted(source_keys)} != expected {sorted(expected_target_keys)}",
            )
        )
    return len(findings) == before


def _check_pack_cpp_target_parity(
    res_enums: dict[str, CppEnum],
    pack_info: dict[str, Any],
    findings: list[Finding],
    warnings: list[Finding],
    *,
    strict_pack_header: bool = False,
) -> bool:
    before = len(findings)
    files = (REQUIRED_FILES["resources_hpp"], REQUIRED_FILES["pack_cpp"])
    target_enum = res_enums.get("Target")
    if target_enum is None:
        return False

    cpp_targets = {name.lower(): val for name, val in target_enum.entries if name != "None"}
    expected_keys = sorted(cpp_targets.keys())

    if pack_info["guard_targets"] != expected_keys:
        findings.append(
            Finding(
                "pack_target_guard_drift",
                "pack_cpp_target_parity",
                files,
                f"pack.cpp ReadPackage target guard {pack_info['guard_targets']} != resources.hpp Target {expected_keys}",
            )
        )

    if pack_info["duplicate_targets"]:
        findings.append(
            Finding(
                "pack_header_conflicting_mapping",
                "pack_cpp_target_parity",
                files,
                f"pack.cpp maps the same Target to conflicting header bytes: {pack_info['duplicate_targets']}",
            )
        )

    if pack_info["has_nonlegacy_two_way_ternary"]:
        findings.append(
            Finding(
                "pack_header_target_mismatch",
                "pack_cpp_target_parity",
                files,
                "pack.cpp ReadHeader uses an invalid 2-way ternary for NPK1 byte[6] target encoding",
            )
        )
        return False

    if pack_info["is_legacy_ternary"]:
        if not strict_pack_header and cpp_targets == {"windows": 1, "web": 2, "android": 3}:
            warnings.append(
                Finding(
                    "pack_header_legacy_ternary",
                    "pack_cpp_target_parity",
                    files,
                    "pack.cpp ReadHeader uses baseline 12dd10f ternary (Target::Windows ? 1 : 2) missing Android=3; "
                    "pass --strict-pack-header or upgrade to 4-target/switch mapping to enforce error.",
                )
            )
        else:
            findings.append(
                Finding(
                    "pack_header_target_mismatch",
                    "pack_cpp_target_parity",
                    files,
                    f"pack.cpp ReadHeader legacy ternary (Windows?1:2) does not encode all targets {cpp_targets}",
                )
            )
        return len(findings) == before

    if pack_info["uses_static_cast"]:
        out_of_byte = {k: v for k, v in cpp_targets.items() if not (1 <= v <= 255)}
        if out_of_byte:
            findings.append(
                Finding(
                    "pack_header_target_overflow",
                    "pack_cpp_target_parity",
                    files,
                    f"pack.cpp static_cast<uint8_t> cannot encode out-of-range Target values: {out_of_byte}",
                )
            )
        if pack_info["header_map"] and pack_info["header_map"] != cpp_targets:
            findings.append(
                Finding(
                    "pack_header_target_mismatch",
                    "pack_cpp_target_parity",
                    files,
                    f"pack.cpp explicit target map {pack_info['header_map']} != resources.hpp Target {cpp_targets}",
                )
            )
        return len(findings) == before

    if not pack_info["header_map"]:
        findings.append(
            Finding(
                "pack_header_target_missing",
                "pack_cpp_target_parity",
                files,
                "pack.cpp ReadHeader has no recognizable Target -> NPK1 byte[6] mapping",
            )
        )
    elif pack_info["header_map"] != cpp_targets:
        findings.append(
            Finding(
                "pack_header_target_mismatch",
                "pack_cpp_target_parity",
                files,
                f"pack.cpp ReadHeader target bytes {pack_info['header_map']} != resources.hpp Target {cpp_targets}",
            )
        )
    return len(findings) == before


def _check_kind_type_parity(
    res_enums: dict[str, CppEnum],
    catalog_info: dict[str, Any],
    findings: list[Finding],
) -> bool:
    before = len(findings)
    files = (REQUIRED_FILES["resources_hpp"], REQUIRED_FILES["library_catalog_py"])
    kind_enum = res_enums.get("Kind")
    py_type = catalog_info["_TYPE"]

    for key, val in py_type.items():
        if not isinstance(key, str) or not key:
            findings.append(
                Finding("catalog_type_key_invalid", "kind_type_parity", (REQUIRED_FILES["library_catalog_py"],), f"_TYPE key must be non-empty str, got {key!r}")
            )
        if not _is_strict_int(val) or val <= 0:
            findings.append(
                Finding("catalog_type_value_invalid", "kind_type_parity", (REQUIRED_FILES["library_catalog_py"],), f"_TYPE[{key!r}] must be a positive int, got {val!r}")
            )
    if len(set(py_type.values())) != len(py_type):
        findings.append(
            Finding("catalog_type_duplicate_value", "kind_type_parity", (REQUIRED_FILES["library_catalog_py"],), f"_TYPE has duplicate numeric values: {py_type}")
        )

    py_type_folded: dict[str, int] = {}
    for key, val in py_type.items():
        if isinstance(key, str):
            folded = key.lower()
            if folded in py_type_folded:
                findings.append(
                    Finding("catalog_type_case_collision", "kind_type_parity", (REQUIRED_FILES["library_catalog_py"],), f"_TYPE has case-colliding keys for {folded!r}")
                )
            py_type_folded[folded] = val

    if kind_enum is not None:
        cpp_kinds = {name.lower(): val for name, val in kind_enum.entries if name != "None"}
        if cpp_kinds != py_type_folded:
            findings.append(
                Finding(
                    "kind_type_enum_drift",
                    "kind_type_parity",
                    files,
                    f"resources.hpp Kind {cpp_kinds} != library_catalog.py _TYPE (folded) {py_type_folded}",
                )
            )

    py_resource = catalog_info.get("_RESOURCE")
    if isinstance(py_resource, dict):
        unknown_res = sorted(set(py_resource.keys()) - set(py_type.keys()))
        if unknown_res:
            findings.append(
                Finding(
                    "catalog_resource_not_in_type",
                    "kind_type_parity",
                    (REQUIRED_FILES["library_catalog_py"],),
                    f"library_catalog.py _RESOURCE keys not in _TYPE: {unknown_res}",
                )
            )
    return len(findings) == before


def _check_profile_abi_parity(
    res_enums: dict[str, CppEnum],
    project_info: dict[str, Any],
    platform_info: dict[str, Any],
    findings: list[Finding],
) -> bool:
    before = len(findings)
    files = (
        REQUIRED_FILES["resources_hpp"],
        REQUIRED_FILES["library_project_py"],
        REQUIRED_FILES["platform_py"],
    )
    profile_enum = res_enums.get("Profile")
    py_abi = platform_info["_ABI"]

    if not py_abi:
        findings.append(Finding("platform_abi_empty", "profile_abi_parity", (REQUIRED_FILES["platform_py"],), "platform.py _ABI is empty"))
    for key, val in py_abi.items():
        if not isinstance(key, str) or not key or key != key.lower():
            findings.append(
                Finding("platform_abi_key_format", "profile_abi_parity", (REQUIRED_FILES["platform_py"],), f"_ABI key must be lowercase str, got {key!r}")
            )
        if not _is_strict_int(val) or not (0 < val < 2**32):
            findings.append(
                Finding(
                    "platform_abi_value_range",
                    "profile_abi_parity",
                    (REQUIRED_FILES["platform_py"],),
                    f"_ABI[{key!r}] must be a non-zero uint32, got {val!r}",
                )
            )
    if len(set(py_abi.values())) != len(py_abi):
        findings.append(
            Finding(
                "platform_abi_collision",
                "profile_abi_parity",
                (REQUIRED_FILES["platform_py"],),
                f"platform.py _ABI must assign distinct ABI tags per profile to enforce isolation, got {py_abi}",
            )
        )

    if profile_enum is not None:
        cpp_profiles = {name.lower() for name, _ in profile_enum.entries if name != "None"}
        py_profiles = set(py_abi.keys())
        if cpp_profiles != py_profiles:
            findings.append(
                Finding(
                    "profile_abi_keys_drift",
                    "profile_abi_parity",
                    (REQUIRED_FILES["resources_hpp"], REQUIRED_FILES["platform_py"]),
                    f"resources.hpp Profile {sorted(cpp_profiles)} != platform.py _ABI profiles {sorted(py_profiles)}",
                )
            )
        for lineno, items in project_info["profile_checks"]:
            if set(items) != cpp_profiles:
                findings.append(
                    Finding(
                        "library_project_profiles_drift",
                        "profile_abi_parity",
                        files,
                        f"library_project.py:{lineno} profile whitelist {sorted(set(items))} != expected {sorted(cpp_profiles)}",
                    )
                )
    return len(findings) == before


def _check_platform_language_abi_parity(
    abi: dict[str, Any],
    platform_info: dict[str, Any],
    findings: list[Finding],
) -> bool:
    before = len(findings)
    files = (REQUIRED_FILES["platform_py"], REQUIRED_FILES["abi_json"])
    lang_checks = platform_info.get("language_checks", {})
    for field in ("abiVersion", "callConvention"):
        if field not in lang_checks:
            findings.append(
                Finding(
                    "platform_language_check_missing",
                    "platform_language_abi_parity",
                    files,
                    f"platform.py _language() does not verify meta[{field!r}]",
                )
            )
        elif lang_checks[field] != abi.get(field):
            findings.append(
                Finding(
                    "platform_language_abi_mismatch",
                    "platform_language_abi_parity",
                    files,
                    f"platform.py _language() checks {field}=={lang_checks[field]!r}, abi.json has {abi.get(field)!r}",
                )
            )
    return len(findings) == before


def verify_abi_parity(repo_root: Path, *, strict_pack_header: bool = False) -> ParityReport:
    """Run all ABI & enum parity checks against the given repository root."""
    root = Path(repo_root).resolve()
    checked_files = tuple(REQUIRED_FILES.values())
    findings: list[Finding] = []
    warnings: list[Finding] = []
    total_checks = 11

    missing_files = [rel for rel in checked_files if not (root / rel).is_file()]
    if missing_files:
        for rel in missing_files:
            findings.append(Finding("missing_file", "inputs", (rel,), f"required file not found: {rel}"))
        return ParityReport(
            repo_root=root.as_posix(),
            ok=False,
            checked_files=checked_files,
            checks_passed=0,
            checks_total=total_checks,
            matrix={},
            findings=tuple(findings),
            warnings=(),
        )

    try:
        abi = parse_abi_json(root / REQUIRED_FILES["abi_json"])
    except (OSError, ParityParseError) as exc:
        findings.append(Finding("parse_error", "inputs", (REQUIRED_FILES["abi_json"],), str(exc)))
        abi = None

    try:
        cs_info = parse_csharp_language(root / REQUIRED_FILES["csharp_wrapper"])
    except (OSError, ParityParseError) as exc:
        findings.append(Finding("parse_error", "inputs", (REQUIRED_FILES["csharp_wrapper"],), str(exc)))
        cs_info = None

    try:
        runtime_enums, runtime_consts = parse_cpp_header(root / REQUIRED_FILES["runtime_hpp"])
    except (OSError, ParityParseError) as exc:
        findings.append(Finding("parse_error", "inputs", (REQUIRED_FILES["runtime_hpp"],), str(exc)))
        runtime_enums, runtime_consts = None, None

    try:
        resources_enums, _ = parse_cpp_header(root / REQUIRED_FILES["resources_hpp"])
    except (OSError, ParityParseError) as exc:
        findings.append(Finding("parse_error", "inputs", (REQUIRED_FILES["resources_hpp"],), str(exc)))
        resources_enums = None

    try:
        pack_info = parse_pack_cpp(root / REQUIRED_FILES["pack_cpp"])
    except (OSError, ParityParseError) as exc:
        findings.append(Finding("parse_error", "inputs", (REQUIRED_FILES["pack_cpp"],), str(exc)))
        pack_info = None

    try:
        catalog_info = parse_library_catalog(root / REQUIRED_FILES["library_catalog_py"])
    except (OSError, ParityParseError) as exc:
        findings.append(Finding("parse_error", "inputs", (REQUIRED_FILES["library_catalog_py"],), str(exc)))
        catalog_info = None

    try:
        project_info = parse_library_project(root / REQUIRED_FILES["library_project_py"])
    except (OSError, ParityParseError) as exc:
        findings.append(Finding("parse_error", "inputs", (REQUIRED_FILES["library_project_py"],), str(exc)))
        project_info = None

    try:
        platform_info = parse_platform_py(root / REQUIRED_FILES["platform_py"])
    except (OSError, ParityParseError) as exc:
        findings.append(Finding("parse_error", "inputs", (REQUIRED_FILES["platform_py"],), str(exc)))
        platform_info = None

    if findings:
        return ParityReport(
            repo_root=root.as_posix(),
            ok=False,
            checked_files=checked_files,
            checks_passed=0,
            checks_total=total_checks,
            matrix={},
            findings=tuple(findings),
            warnings=(),
        )

    assert abi is not None and cs_info is not None and runtime_enums is not None
    assert runtime_consts is not None and resources_enums is not None and pack_info is not None
    assert catalog_info is not None and project_info is not None and platform_info is not None

    results = [
        _check_abi_json_schema(abi, findings),
        _check_runtime_version_parity(abi, runtime_consts, findings),
        _check_runtime_status_parity(abi, runtime_enums, findings),
        _check_runtime_state_integrity(runtime_enums, findings),
        _check_csharp_abi_parity(abi, cs_info, findings),
        _check_resources_enum_integrity(resources_enums, findings),
        _check_target_parity(resources_enums, catalog_info, project_info, platform_info, findings),
        _check_pack_cpp_target_parity(
            resources_enums,
            pack_info,
            findings,
            warnings,
            strict_pack_header=strict_pack_header,
        ),
        _check_kind_type_parity(resources_enums, catalog_info, findings),
        _check_profile_abi_parity(resources_enums, project_info, platform_info, findings),
        _check_platform_language_abi_parity(abi, platform_info, findings),
    ]

    status_enum = runtime_enums.get("Status")
    state_enum = runtime_enums.get("RuntimeState")
    target_enum = resources_enums.get("Target")
    profile_enum = resources_enums.get("Profile")
    kind_enum = resources_enums.get("Kind")
    fault_enum = resources_enums.get("Fault")

    abi_status_keys = set(abi["statusCodes"].keys()) if isinstance(abi.get("statusCodes"), dict) else set()
    rt_status_keys = set(status_enum.names) if status_enum else set()

    matrix: dict[str, Any] = {
        "abiVersion": abi.get("abiVersion"),
        "runtimeVersion": abi.get("runtimeVersion"),
        "callConvention": abi.get("callConvention"),
        "abiStatusCount": len(abi_status_keys),
        "runtimeStatusCount": len(rt_status_keys),
        "languageOnlyStatuses": sorted(abi_status_keys - rt_status_keys),
        "runtimeStates": list(state_enum.names) if state_enum else [],
        "apiFunctions": sorted(abi.get("functions", {}).get("Api", {}).keys())
        if isinstance(abi.get("functions"), dict) and isinstance(abi["functions"].get("Api"), dict)
        else [],
        "targets": target_enum.as_dict() if target_enum else {},
        "catalogTargets": catalog_info["_TARGET"],
        "packGuardTargets": pack_info["guard_targets"],
        "packHeaderMap": pack_info["header_map"],
        "packUsesStaticCast": pack_info["uses_static_cast"],
        "projectTargets": sorted({t for _, items in project_info["target_checks"] for t in items}),
        "platformTargets": sorted(platform_info["_ENTRY"].keys()),
        "profiles": profile_enum.as_dict() if profile_enum else {},
        "platformAbiTags": platform_info["_ABI"],
        "kinds": kind_enum.as_dict() if kind_enum else {},
        "catalogTypes": catalog_info["_TYPE"],
        "faultCount": len(fault_enum.entries) if fault_enum else 0,
    }

    checks_passed = sum(1 for ok in results if ok)
    return ParityReport(
        repo_root=root.as_posix(),
        ok=(len(findings) == 0),
        checked_files=checked_files,
        checks_passed=checks_passed,
        checks_total=total_checks,
        matrix=matrix,
        findings=tuple(findings),
        warnings=tuple(warnings),
    )


def default_repo_root() -> Path:
    return Path(__file__).resolve().parents[3]


def _format_human(report: ParityReport) -> str:
    lines = [
        f"ABI & Enum Parity Audit: {'PASS' if report.ok else 'FAIL'} "
        f"({report.checks_passed}/{report.checks_total} checks passed)",
        f"Repo root: {report.repo_root}",
    ]
    if report.matrix:
        m = report.matrix
        lines.append(
            f"Summary: abiVersion={m.get('abiVersion')}, runtimeVersion={m.get('runtimeVersion')}, "
            f"callConvention={m.get('callConvention')}, statuses={m.get('runtimeStatusCount')}/{m.get('abiStatusCount')}, "
            f"apiFunctions={len(m.get('apiFunctions', []))}, targets={len(m.get('catalogTargets', {}))}, "
            f"kinds={len(m.get('catalogTypes', {}))}, profiles={len(m.get('platformAbiTags', {}))}, "
            f"faults={m.get('faultCount')}"
        )
    if report.warnings:
        lines.append(f"Warnings ({len(report.warnings)}):")
        for w in report.warnings:
            files = ", ".join(w.files)
            lines.append(f"  - [{w.check}:{w.code}] ({files}) {w.message}")
    if report.findings:
        lines.append(f"Findings ({len(report.findings)}):")
        for f in report.findings:
            files = ", ".join(f.files)
            lines.append(f"  - [{f.check}:{f.code}] ({files}) {f.message}")
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Verify ABI and enum parity across C++, C#, and Python tools (SPEC-010 LBAUDIT-01)."
    )
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=default_repo_root(),
        help="Path to NovaEngine repository root (default: auto-detected).",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        help="Emit deterministic JSON report.",
    )
    parser.add_argument(
        "--quiet",
        action="store_true",
        help="Suppress output on success (exit code still indicates pass/fail).",
    )
    parser.add_argument(
        "--strict-pack-header",
        action="store_true",
        help="Fail even on the baseline 12dd10f pack.cpp:46 2-way ternary defect.",
    )
    args = parser.parse_args(argv)
    report = verify_abi_parity(args.repo_root, strict_pack_header=args.strict_pack_header)
    if args.json:
        print(json.dumps(report.to_dict(), indent=2, sort_keys=True))
    elif not (args.quiet and report.ok):
        print(_format_human(report))
    return 0 if report.ok else 1


if __name__ == "__main__":
    sys.exit(main())
