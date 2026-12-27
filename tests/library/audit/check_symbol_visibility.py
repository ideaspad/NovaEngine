"""SPEC-010 Wave 2 symbol visibility & C ABI hygiene auditor for NovaEngine LIB.

Audits all LIB public headers (engine/**/public/) and platform shell C ABI
surfaces (shells/*/library/) for:
1. Consistent ``extern "C"`` and export macro hygiene:
   - Balanced ``extern "C"`` blocks and ``#ifdef __cplusplus`` guards in C/dual headers
   - Strict C ABI signatures (no C++ references, namespaces, templates, or ``bool``)
   - Mandatory ``noexcept`` on ``Nova*`` C ABI entry points in C++ files
   - No raw ``__declspec(dllexport/dllimport)`` or ``__attribute__((visibility(...)))``
     in static LIB public headers, and no C++-mangled exports in shells
   - Consistent platform C ABI prefixes (``NovaAndroid*``, ``NovaIos*``, ``NovaWeb*``,
     ``NovaWin*``) and shell header <-> implementation declaration/definition parity
2. Shipping vs development symbol gating:
   - Real preprocessor ``#if``/``#ifdef``/``#ifndef``/``#elif``/``#else``/``#endif``
     stack evaluation tracking active dev-only vs shipping branches
   - Dev/observation/inspect/trace hooks in shells (``Nova*Observation*``,
     ``NovaWebObserve``/``novaInspect``, ``WM_APP + 0x113``, etc.) must be strictly
     guarded by an active dev macro (e.g. ``NOVA_LIBRARY_DEVELOPMENT``)
   - Shipping LIB public headers must not expose dev-only symbols/namespaces or
     conditionally mutate their ABI via ``#if NOVA_GRAPHICS_TRACE`` /
     ``NOVA_GRAPHICS_TESTS`` / ``NOVA_WORLD_UPDATES`` / ``NOVA_LIBRARY_DEVELOPMENT``
   - Sibling ``CMakeLists.txt`` files exposing dev-only headers must enforce a
     ``NOVA_SHIPPING`` ``FATAL_ERROR`` guard and never add dev headers unconditionally
3. Absence of unguarded internal symbols:
   - No ``namespace { ... }`` or ``using namespace`` in public headers
   - No global-namespace free functions/variables or non-inline/non-constexpr
     definitions in public headers
   - No unguarded external-linkage free functions or public non-inline member
     functions inside ``namespace detail`` / ``internal`` / ``impl`` in public headers
     (friend-gated private exchange classes and ``constexpr`` helpers are allowed)
   - No unguarded non-``static`` free functions or mutable globals outside
     ``namespace { ... }`` and ``extern "C"`` in ``shells/*/library/*.{cpp,mm}``
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
from pathlib import Path
import re
import stat
import sys
from typing import Iterable, Sequence

SCHEMA_VERSION = "nova.library.audit.symbol_visibility.v1"

PUBLIC_HEADER_ROOTS: tuple[str, ...] = (
    "engine/library/public",
    "engine/asset/library/public",
    "engine/scene/library/public",
    "engine/rendering/library/public",
    "engine/scripting/language/public",
    "engine/extension/public",
    "engine/reflection/public",
    "engine/modules/coreclr/public",
    "engine/bridges/trace/public",
)

SHELL_LIBRARY_ROOTS: tuple[str, ...] = (
    "shells/android/library",
    "shells/ios/library",
    "shells/web/library",
    "shells/windows_dx12/library",
)

HEADER_EXTENSIONS: frozenset[str] = frozenset({".h", ".hpp", ".hh", ".hxx"})
SOURCE_EXTENSIONS: frozenset[str] = frozenset({".c", ".cpp", ".cc", ".cxx", ".mm"})

DEV_ONLY_ROOTS: frozenset[str] = frozenset({
    "engine/bridges/trace/public",
})

DEV_ONLY_HEADERS: frozenset[str] = frozenset({
    "nova/trace.hpp",
    "nova/trace_session.hpp",
    "nova/graphics_trace.hpp",
    "nova/graphics_test.hpp",
    "nova/world_update.hpp",
    "nova/world_update_bridge.hpp",
})

DEV_ONLY_HEADER_PATTERNS: tuple[re.Pattern[str], ...] = (
    re.compile(r"(?:^|/)(?:trace|dev|debug|inspect)(?:_[^/]+)?\.h(?:pp|h|xx)?$", re.IGNORECASE),
    re.compile(
        r"(?:_trace|_test|_tests|_dev|_debug|_inspect|_update|_update_bridge)\.h(?:pp|h|xx)?$",
        re.IGNORECASE,
    ),
)

# Expected C ABI export prefix per platform shell directory.
SHELL_PLATFORM_PREFIXES: dict[str, tuple[str, ...]] = {
    "android": ("NovaAndroid", "ANativeActivity_onCreate", "JNI_OnLoad", "JNI_OnUnload"),
    "ios": ("NovaIos",),
    "web": ("NovaWeb",),
    "windows_dx12": ("NovaWin", "NovaWindows"),
}

EXECUTABLE_ENTRY_POINTS: frozenset[str] = frozenset({
    "main",
    "wmain",
    "WinMain",
    "wWinMain",
    "DllMain",
    "ANativeActivity_onCreate",
    "JNI_OnLoad",
    "JNI_OnUnload",
})

DEV_ONLY_MACROS: frozenset[str] = frozenset({
    "NOVA_LIBRARY_DEVELOPMENT",
    "NOVA_GRAPHICS_TRACE",
    "NOVA_GRAPHICS_TESTS",
    "NOVA_WORLD_UPDATES",
    "NOVA_DEV_SESSION",
    "NOVA_INSPECT",
    "NOVA_RHI_ENABLE_TEST_HOOKS",
    "NOVA_D3D12_LOCAL_RECOVERY_TEST",
})

DEV_SYMBOL_NAME_RE = re.compile(
    r"(?:Observation|Observe|Inspect|Trace|Debug|Fault|DevSnapshot|DrawObserved|"
    r"QueueUpdate|CollectUpdate|RejectUpload|QuarantineForStop|RemoveLocal|novaInspect)",
    re.IGNORECASE,
)

FORBIDDEN_DEV_IN_SHIPPING_HEADER_PATTERNS: tuple[tuple[str, re.Pattern[str]], ...] = (
    (
        "shipping_dev_namespace",
        re.compile(r"\bnova::(?:trace|graphics::test|dev_session|dev)\b|::trace::"),
    ),
    (
        "shipping_dev_symbol",
        re.compile(
            r"\b(?:DrawObserved|QueueUpdate|CollectUpdate|TextureUpdate|UpdateGate|"
            r"UpdateSpec|UpdateTicket|FieldExchange|RejectUpload|QuarantineForStop|"
            r"RemoveLocal|novaInspect|NovaTrace|ExchangeProject)\b"
        ),
    ),
)

INTERNAL_NAMESPACE_NAMES: frozenset[str] = frozenset({
    "detail",
    "internal",
    "impl",
    "private_",
    "priv",
})

FORBIDDEN_INTERNAL_MACRO_RE = re.compile(
    r"\b(?:NOVA_INTERNAL_[A-Z0-9_]+|NOVA_PRIVATE_[A-Z0-9_]+|NOVA_RUNTIME_TESTS)\b"
)

RAW_EXPORT_ATTR_RE = re.compile(
    r"__declspec\s*\(\s*(?:dllexport|dllimport)\s*\)"
    r"|__attribute__\s*\(\s*\(\s*visibility\s*\([^)]*\)\s*\)\s*\)"
    r"|\bEMSCRIPTEN_KEEPALIVE\b"
)

SHELL_EXPORT_ATTR_RE = re.compile(
    r"__declspec\s*\(\s*dllexport\s*\)"
    r"|__attribute__\s*\(\s*\(\s*visibility\s*\(\s*\"default\"\s*\)\s*\)\s*\)"
    r"|\bEMSCRIPTEN_KEEPALIVE\b"
)

SHELL_HEADER_EXPORT_ATTR_RE = re.compile(
    r"__declspec\s*\(\s*dllexport\s*\)|\bEMSCRIPTEN_KEEPALIVE\b"
)

_EM_JS_RE = re.compile(r"\bEM_JS\s*\(\s*[^,]+,\s*([A-Za-z_][A-Za-z0-9_]*)\s*,")
_WM_APP_RE = re.compile(r"\bWM_APP\b")
_USING_NAMESPACE_RE = re.compile(r"\busing\s+namespace\s+[A-Za-z_:][A-Za-z0-9_:]*\s*;")
_NOEXCEPT_RE = re.compile(r"\b(?:noexcept|NOVA_[A-Z0-9_]*NOEXCEPT)\b")
_EXTERN_C_RE = re.compile(r'\bextern\s+"C"')
_EXTERN_C_BLOCK_RE = re.compile(r'\bextern\s+"C"\s*\{')
_CLASS_OR_TEMPLATE_RE = re.compile(r"\b(?:class|template)\b")
_CPP_REF_RE = re.compile(r"(?<!&)&&?(?!=)")
_CPP_QUALIFIED_RE = re.compile(r"\b[A-Za-z_][A-Za-z0-9_]*\s*::\s*[A-Za-z_][A-Za-z0-9_]*")
_CPP_BOOL_RE = re.compile(r"\bbool\b")
_CMAKE_CMD_RE = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)\s*\(([^)]*)\)", re.DOTALL)


@dataclass(frozen=True)
class Finding:
    category: str
    rule: str
    file: str
    line: int
    detail: str
    evidence: str = ""
    severity: str = "error"

    def to_dict(self) -> dict[str, object]:
        return {
            "category": self.category,
            "rule": self.rule,
            "severity": self.severity,
            "file": self.file,
            "line": self.line,
            "detail": self.detail,
            "evidence": self.evidence,
        }


@dataclass(frozen=True)
class ExportedSymbol:
    name: str
    file: str
    line: int
    linkage: str  # "extern_c" | "em_js"
    is_definition: bool
    dev_gated: bool
    has_noexcept: bool

    def to_dict(self) -> dict[str, object]:
        return {
            "name": self.name,
            "file": self.file,
            "line": self.line,
            "linkage": self.linkage,
            "is_definition": self.is_definition,
            "dev_gated": self.dev_gated,
            "has_noexcept": self.has_noexcept,
        }


@dataclass(frozen=True)
class FileRecord:
    rel_path: str
    surface: str  # "public_header" | "shell_header" | "shell_source"
    classification: str  # "shipping" | "dev_only" | "shell"
    exports: tuple[ExportedSymbol, ...]

    def to_dict(self) -> dict[str, object]:
        return {
            "rel_path": self.rel_path,
            "surface": self.surface,
            "classification": self.classification,
            "exports": [e.to_dict() for e in self.exports],
        }


@dataclass(frozen=True)
class VisibilityReport:
    schema: str
    repo_root: str
    public_roots: tuple[str, ...]
    shell_roots: tuple[str, ...]
    files: tuple[FileRecord, ...]
    findings: tuple[Finding, ...]

    @property
    def passed(self) -> bool:
        return len(self.findings) == 0

    def to_dict(self) -> dict[str, object]:
        by_category: dict[str, int] = {}
        for item in self.findings:
            by_category[item.category] = by_category.get(item.category, 0) + 1
        public_files = sum(1 for f in self.files if f.surface == "public_header")
        shell_files = sum(1 for f in self.files if f.surface != "public_header")
        total_exports = sum(len(f.exports) for f in self.files)
        return {
            "schema": self.schema,
            "passed": self.passed,
            "repo_root": self.repo_root,
            "public_roots": list(self.public_roots),
            "shell_roots": list(self.shell_roots),
            "summary": {
                "total_files": len(self.files),
                "public_headers": public_files,
                "shell_files": shell_files,
                "extern_c_records": total_exports,
                "total_findings": len(self.findings),
                "findings_by_category": dict(sorted(by_category.items())),
            },
            "files": [f.to_dict() for f in self.files],
            "findings": [f.to_dict() for f in self.findings],
        }

    def to_text(self) -> str:
        public_files = sum(1 for f in self.files if f.surface == "public_header")
        shell_files = sum(1 for f in self.files if f.surface != "public_header")
        total_exports = sum(len(f.exports) for f in self.files)
        lines = [
            f"Symbol Visibility & C ABI Audit ({self.schema})",
            f"  Public roots  : {len(self.public_roots)} ({public_files} headers)",
            f"  Shell roots   : {len(self.shell_roots)} ({shell_files} files)",
            f"  C ABI symbols : {total_exports}",
            f"  Findings      : {len(self.findings)}",
            f"  Status        : {'PASS' if self.passed else 'FAIL'}",
        ]
        for finding in self.findings:
            loc = f"{finding.file}:{finding.line}" if finding.line > 0 else finding.file
            ev = f" [{finding.evidence}]" if finding.evidence else ""
            lines.append(f"  - [{finding.category}/{finding.rule}] {loc}: {finding.detail}{ev}")
        return "\n".join(lines)


def _norm_rel(path: str) -> str:
    return path.replace("\\", "/").strip("/")


def _is_plain_regular_file(path: Path) -> bool:
    st = path.lstat()
    if stat.S_ISLNK(st.st_mode):
        return False
    if getattr(st, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0):
        return False
    return stat.S_ISREG(st.st_mode)


def classify_public_header(root: str, include_name: str) -> str:
    """Classify a LIB public header as 'shipping' or 'dev_only'."""
    norm_root = _norm_rel(root).lower()
    norm_inc = _norm_rel(include_name).lower()
    if norm_root in DEV_ONLY_ROOTS:
        return "dev_only"
    if norm_inc in DEV_ONLY_HEADERS:
        return "dev_only"
    for pattern in DEV_ONLY_HEADER_PATTERNS:
        if pattern.search(norm_inc):
            return "dev_only"
    return "shipping"


def _match_raw_string_start(source: str, idx: int) -> tuple[int, str] | None:
    n = len(source)
    prefix_len = 0
    if source.startswith("u8R\"", idx):
        prefix_len = 4
    elif idx + 2 < n and source[idx] in ("u", "U", "L") and source[idx + 1] == "R" and source[idx + 2] == '"':
        prefix_len = 3
    elif idx + 1 < n and source[idx] == "R" and source[idx + 1] == '"':
        prefix_len = 2
    else:
        return None
    if idx > 0 and (source[idx - 1].isalnum() or source[idx - 1] == "_"):
        return None
    delim_start = idx + prefix_len
    paren = source.find("(", delim_start)
    if paren == -1 or paren - delim_start > 16:
        return None
    delim = source[delim_start:paren]
    if any(ch in delim for ch in (" ", "\t", "\r", "\n", "\\", ")")):
        return None
    return paren + 1, delim


def _is_cpp_digit_separator(source: str, idx: int) -> bool:
    if idx <= 0 or idx + 1 >= len(source):
        return False
    prev_ch = source[idx - 1]
    next_ch = source[idx + 1]
    if not (prev_ch in "0123456789abcdefABCDEF" and next_ch in "0123456789abcdefABCDEF"):
        return False
    if prev_ch == "8" and idx >= 2 and source[idx - 2] == "u":
        if idx == 2 or not (source[idx - 3].isalnum() or source[idx - 3] == "_"):
            return False
    return True


def strip_comments(source: str) -> str:
    """Remove C/C++ line and block comments while preserving exact line numbers."""
    out: list[str] = []
    i = 0
    n = len(source)
    while i < n:
        raw = _match_raw_string_start(source, i)
        if raw is not None:
            body_start, delim = raw
            closing = f"){delim}\""
            end = source.find(closing, body_start)
            end_pos = n if end == -1 else end + len(closing)
            out.append(source[i:end_pos])
            i = end_pos
            continue
        ch = source[i]
        if ch == "'" and _is_cpp_digit_separator(source, i):
            out.append(ch)
            i += 1
            continue
        if ch in ('"', "'"):
            quote = ch
            out.append(ch)
            i += 1
            while i < n:
                c = source[i]
                out.append(c)
                i += 1
                if c == "\\" and i < n:
                    out.append(source[i])
                    i += 1
                elif c == quote:
                    break
            continue
        if ch == "/" and i + 1 < n and source[i + 1] == "/":
            out.append("  ")
            i += 2
            while i < n:
                c = source[i]
                if c == "\n":
                    prev = i - 1
                    if prev >= 0 and source[prev] == "\r":
                        prev -= 1
                    continued = prev >= 0 and source[prev] == "\\"
                    out.append("\n")
                    i += 1
                    if not continued:
                        break
                else:
                    out.append(" ")
                    i += 1
            continue
        if ch == "/" and i + 1 < n and source[i + 1] == "*":
            out.append("  ")
            i += 2
            while i < n:
                if source[i] == "*" and i + 1 < n and source[i + 1] == "/":
                    out.append("  ")
                    i += 2
                    break
                out.append("\n" if source[i] == "\n" else " ")
                i += 1
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def _blank_literals_except_extern_c(code: str) -> str:
    """Blank string/char literals except the exact `"C"` in `extern "C"`, preserving newlines."""
    out: list[str] = []
    i = 0
    n = len(code)
    while i < n:
        raw = _match_raw_string_start(code, i)
        if raw is not None:
            body_start, delim = raw
            closing = f"){delim}\""
            end = code.find(closing, body_start)
            end_pos = n if end == -1 else end + len(closing)
            for c in code[i:end_pos]:
                out.append("\n" if c == "\n" else " ")
            i = end_pos
            continue
        ch = code[i]
        if ch == "'" and _is_cpp_digit_separator(code, i):
            out.append(ch)
            i += 1
            continue
        if ch == '"' and code.startswith('"C"', i):
            # Keep "C" verbatim when preceded by `extern` keyword so linkage specs stay parseable.
            prefix = "".join(out).rstrip()
            if re.search(r"\bextern$", prefix):
                out.append('"C"')
                i += 3
                continue
        if ch == '"' and code.startswith('"default"', i):
            # Keep "default" inside visibility("default") so export attributes stay distinguishable from "hidden".
            prefix = "".join(out).rstrip()
            if re.search(r"\bvisibility\s*\($", prefix):
                out.append('"default"')
                i += 9
                continue
        if ch in ('"', "'"):
            quote = ch
            out.append(" ")
            i += 1
            while i < n:
                c = code[i]
                i += 1
                if c == "\\" and i < n:
                    out.append(" ")
                    out.append("\n" if code[i] == "\n" else " ")
                    i += 1
                elif c == quote:
                    out.append(" ")
                    break
                else:
                    out.append("\n" if c == "\n" else " ")
            continue
        out.append(ch)
        i += 1
    return "".join(out)


@dataclass(frozen=True)
class LineGuard:
    in_cplusplus: bool
    dev_state: str  # "unconditional" | "dev_only" | "shipping_only"


@dataclass(frozen=True)
class PreprocessorMap:
    guards: tuple[LineGuard, ...]  # 0-indexed for 1-based line (line - 1)
    dev_directives: tuple[tuple[int, str], ...]
    code_without_pp: str

    def at(self, line: int) -> LineGuard:
        if 1 <= line <= len(self.guards):
            return self.guards[line - 1]
        return LineGuard(in_cplusplus=False, dev_state="unconditional")


def _classify_pp_condition(kind: str, expr: str) -> tuple[str | None, str | None]:
    """Classify a preprocessor #if/#ifdef/#ifndef/#elif condition.

    Returns (cplusplus_role, dev_role) where each is None, "positive", or "negative".
    """
    text = expr.strip()
    cpp_role: str | None = None
    dev_role: str | None = None

    if kind == "ifdef":
        if text == "__cplusplus":
            cpp_role = "positive"
        elif text in DEV_ONLY_MACROS:
            dev_role = "positive"
        elif text == "NOVA_SHIPPING":
            dev_role = "negative"
        return cpp_role, dev_role

    if kind == "ifndef":
        if text == "__cplusplus":
            cpp_role = "negative"
        elif text in DEV_ONLY_MACROS:
            dev_role = "negative"
        elif text == "NOVA_SHIPPING":
            dev_role = "positive"
        return cpp_role, dev_role

    # #if / #elif expression analysis
    if re.search(r"\b__cplusplus\b", text):
        if re.search(r"!\s*(?:defined\s*\(?\s*__cplusplus\s*\)?|__cplusplus\b)", text):
            cpp_role = "negative"
        else:
            cpp_role = "positive"

    has_dev_macro = any(re.search(rf"\b{m}\b", text) for m in DEV_ONLY_MACROS)
    has_shipping_macro = bool(re.search(r"\bNOVA_SHIPPING\b", text))

    if has_dev_macro:
        negated_dev = bool(
            re.search(
                r"!\s*(?:defined\s*\(?\s*(?:" + "|".join(DEV_ONLY_MACROS) + r")\s*\)?|(?:" + "|".join(DEV_ONLY_MACROS) + r")\b)"
                r"|(?:" + "|".join(DEV_ONLY_MACROS) + r")\s*==\s*0\b",
                text,
            )
        )
        # Disjunction with an unrelated condition (||) is not a strict dev-only gate.
        has_or = "||" in text
        if negated_dev:
            dev_role = "negative"
        elif not has_or:
            dev_role = "positive"
    elif has_shipping_macro:
        negated_ship = bool(
            re.search(
                r"!\s*(?:defined\s*\(?\s*NOVA_SHIPPING\s*\)?|NOVA_SHIPPING\b)|NOVA_SHIPPING\s*==\s*0\b",
                text,
            )
        )
        has_or = "||" in text
        if negated_ship and not has_or:
            dev_role = "positive"
        elif not negated_ship:
            dev_role = "negative"

    return cpp_role, dev_role


def parse_preprocessor(no_comments: str) -> PreprocessorMap:
    """Track preprocessor conditionals line-by-line and produce code with # directives blanked."""
    raw_lines = no_comments.splitlines(keepends=True)
    guards: list[LineGuard] = []
    dev_directives: list[tuple[int, str]] = []
    code_lines: list[str] = []

    # Stack entries: [cpp_role, dev_role] where role is None | "positive" | "negative"
    stack: list[list[str | None]] = []

    def current_guard() -> LineGuard:
        in_cpp = any(frame[0] == "positive" for frame in stack) and not any(
            frame[0] == "negative" for frame in stack
        )
        has_dev = any(frame[1] == "positive" for frame in stack)
        has_ship = any(frame[1] == "negative" for frame in stack)
        if has_ship:
            dev_state = "shipping_only"
        elif has_dev:
            dev_state = "dev_only"
        else:
            dev_state = "unconditional"
        return LineGuard(in_cplusplus=in_cpp, dev_state=dev_state)

    i = 0
    total = len(raw_lines)
    while i < total:
        line_no = i + 1
        line = raw_lines[i]
        stripped = line.lstrip()
        if stripped.startswith("#"):
            # Collect backslash-continued directive lines.
            start_i = i
            combined = line.rstrip("\r\n")
            while combined.endswith("\\") and i + 1 < total:
                combined = combined[:-1] + raw_lines[i + 1].rstrip("\r\n")
                i += 1
            span = i - start_i + 1
            m = re.match(r"^\s*#\s*([A-Za-z_][A-Za-z0-9_]*)\b(.*)$", combined)
            if m:
                directive = m.group(1)
                rest = m.group(2).strip()
                if directive in ("if", "ifdef", "ifndef"):
                    cpp_r, dev_r = _classify_pp_condition(directive, rest)
                    stack.append([cpp_r, dev_r])
                    if any(re.search(rf"\b{dm}\b", rest) for dm in DEV_ONLY_MACROS) or re.search(
                        r"\bNOVA_SHIPPING\b", rest
                    ):
                        dev_directives.append((line_no, f"#{directive} {rest}"))
                elif directive == "elif":
                    cpp_r, dev_r = _classify_pp_condition("if", rest)
                    if stack:
                        stack[-1] = [cpp_r, dev_r]
                    if any(re.search(rf"\b{dm}\b", rest) for dm in DEV_ONLY_MACROS) or re.search(
                        r"\bNOVA_SHIPPING\b", rest
                    ):
                        dev_directives.append((line_no, f"#elif {rest}"))
                elif directive == "else":
                    if stack:
                        prev_cpp, prev_dev = stack[-1]
                        flip = {"positive": "negative", "negative": "positive", None: None}
                        stack[-1] = [flip[prev_cpp], flip[prev_dev]]
                elif directive == "endif":
                    if stack:
                        stack.pop()
                elif directive == "define":
                    if any(re.search(rf"\b{dm}\b", rest) for dm in DEV_ONLY_MACROS):
                        dev_directives.append((line_no, f"#define {rest}"))

            g = current_guard()
            for k in range(span):
                guards.append(g)
                ends_nl = raw_lines[start_i + k].endswith("\n")
                code_lines.append("\n" if ends_nl else "")
            i += 1
            continue

        guards.append(current_guard())
        code_lines.append(line)
        i += 1

    return PreprocessorMap(
        guards=tuple(guards),
        dev_directives=tuple(dev_directives),
        code_without_pp="".join(code_lines),
    )


def _line_number_at(text: str, offset: int) -> int:
    return text.count("\n", 0, offset) + 1


def _find_matching_delim(text: str, start: int, open_ch: str, close_ch: str) -> int:
    """Given text[start] == open_ch, return index of matching close_ch or -1."""
    depth = 0
    i = start
    n = len(text)
    while i < n:
        c = text[i]
        if c == open_ch:
            depth += 1
        elif c == close_ch:
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return -1


@dataclass(frozen=True)
class ParsedFunction:
    name: str
    qualified_name: str
    return_prefix: str
    params: str
    qualifiers: str
    line: int
    is_definition: bool
    is_static: bool
    is_inline: bool
    is_constexpr: bool
    is_extern: bool
    is_template: bool
    has_export_attr: bool


def _try_parse_function_statement(
    stmt_text: str,
    stmt_line: int,
    *,
    is_definition: bool,
) -> ParsedFunction | None:
    """Parse a declaration/definition header before ';' or '{' as a function if applicable."""
    text = stmt_text.strip()
    if not text:
        return None
    # Strip leading [[...]] attributes.
    clean = re.sub(r"\[\[[^\]]*\]\]", " ", text)
    # Strip leading template<...> clauses (note if templated).
    is_template = False
    while True:
        tm = re.match(r"^\s*template\s*<", clean)
        if not tm:
            break
        is_template = True
        depth = 0
        pos = tm.end() - 1
        while pos < len(clean):
            if clean[pos] == "<":
                depth += 1
            elif clean[pos] == ">":
                depth -= 1
                if depth == 0:
                    clean = clean[pos + 1 :].lstrip()
                    break
            pos += 1
        else:
            break

    # Skip non-function statements.
    first_word_m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)\b", clean)
    first_word = first_word_m.group(1) if first_word_m else ""
    if first_word in (
        "using",
        "typedef",
        "static_assert",
        "friend",
        "namespace",
        "class",
        "struct",
        "union",
        "enum",
        "return",
        "if",
        "for",
        "while",
        "switch",
        "case",
        "default",
        "public",
        "private",
        "protected",
        "EM_JS",
        "EM_ASM",
        "EM_ASM_INT",
        "EM_ASM_PTR",
    ):
        return None

    has_export_attr = bool(SHELL_EXPORT_ATTR_RE.search(clean))
    # Strip __attribute__((...)) and __declspec(...) for signature parsing.
    sig = re.sub(r"__attribute__\s*\(\s*\([^)]*\)\s*\)", " ", clean)
    sig = re.sub(r"__declspec\s*\([^)]*\)", " ", sig)
    sig = re.sub(r"\bEMSCRIPTEN_KEEPALIVE\b", " ", sig)
    sig = re.sub(r'\bextern\s+"C"\s*', " ", sig)
    sig = sig.strip()

    # Reject variable initializations like `int x = foo();` or `int x(1);` where '=' precedes '('.
    eq_pos = sig.find("=")
    paren_pos = sig.find("(")
    if paren_pos == -1:
        return None
    if eq_pos != -1 and eq_pos < paren_pos:
        return None

    close_paren = _find_matching_delim(sig, paren_pos, "(", ")")
    if close_paren == -1:
        return None

    before_paren = sig[:paren_pos].strip()
    params = sig[paren_pos + 1 : close_paren].strip()
    after_paren = sig[close_paren + 1 :].strip()

    # Handle constructor initializer lists `Foo::Foo(...) : m_x(0)` — skip if operator or ctor.
    if ":" in after_paren:
        after_paren = after_paren.split(":", 1)[0].strip()

    # Function pointer variable like `void (*fn)(int)` has empty/pointer-only before_paren or starts with `(` in params.
    if not before_paren or before_paren.endswith("("):
        return None

    # Extract function name (possibly qualified `Class::Method` or `operator==`).
    op_m = re.search(r"((?:[A-Za-z_][A-Za-z0-9_]*::)*operator\s*[^\s(]+)$", before_paren)
    if op_m:
        qualified_name = op_m.group(1)
        ret_prefix = before_paren[: op_m.start()].strip()
    else:
        name_m = re.search(r"((?:[A-Za-z_][A-Za-z0-9_]*::)*~?[A-Za-z_][A-Za-z0-9_]*)$", before_paren)
        if not name_m:
            return None
        qualified_name = name_m.group(1)
        ret_prefix = before_paren[: name_m.start()].strip()

    # Must have a return type (unless ctor/dtor).
    if not ret_prefix and "::" not in qualified_name:
        return None

    # Exclude deleted/defaulted functions with `= delete` or `= default` from definition checks
    # only if they are declarations.
    simple_name = qualified_name.rsplit("::", 1)[-1]
    prefix_tokens = set(re.findall(r"\b[A-Za-z_][A-Za-z0-9_]*\b", ret_prefix))
    return ParsedFunction(
        name=simple_name,
        qualified_name=qualified_name,
        return_prefix=ret_prefix,
        params=params,
        qualifiers=after_paren,
        line=stmt_line,
        is_definition=is_definition,
        is_static="static" in prefix_tokens,
        is_inline="inline" in prefix_tokens,
        is_constexpr=("constexpr" in prefix_tokens or "consteval" in prefix_tokens),
        is_extern="extern" in prefix_tokens,
        is_template=is_template,
        has_export_attr=has_export_attr,
    )


def _try_parse_global_variable(stmt_text: str) -> tuple[str, set[str]] | None:
    """If stmt_text (before ';') declares/defines a variable, return (name, storage_specifiers)."""
    text = re.sub(r"\[\[[^\]]*\]\]", " ", stmt_text).strip()
    if not text:
        return None
    first_m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)\b", text)
    if not first_m:
        return None
    first = first_m.group(1)
    if first in (
        "using",
        "typedef",
        "static_assert",
        "friend",
        "namespace",
        "class",
        "struct",
        "union",
        "enum",
        "template",
        "EM_JS",
        "EM_ASM",
    ):
        return None
    # Strip initializer `= ...` or `{ ... }`.
    head = text.split("=", 1)[0]
    head = head.split("{", 1)[0].strip()
    # Strip array brackets `[...]`.
    head = re.sub(r"\[[^\]]*\]", "", head).strip()
    if "(" in head:
        return None
    name_m = re.search(r"([A-Za-z_][A-Za-z0-9_]*)$", head)
    if not name_m:
        return None
    var_name = name_m.group(1)
    before = head[: name_m.start()].strip()
    if not before:
        return None
    specs = set(re.findall(r"\b[A-Za-z_][A-Za-z0-9_]*\b", before))
    return var_name, specs


def _check_extern_c_signature(
    rel_file: str,
    fn: ParsedFunction,
    *,
    is_cpp_file: bool,
    shell_platform: str | None,
    dev_state: str,
) -> tuple[list[Finding], ExportedSymbol]:
    findings: list[Finding] = []
    combined_sig = f"{fn.return_prefix} ({fn.params})"

    # 1. C ABI type hygiene
    if _CPP_REF_RE.search(combined_sig):
        findings.append(
            Finding(
                category="extern_c_export_hygiene",
                rule="extern_c_cpp_reference",
                file=rel_file,
                line=fn.line,
                detail=f"extern \"C\" symbol '{fn.name}' must not use C++ reference types (&/&&)",
                evidence=combined_sig.strip(),
            )
        )
    if _CPP_QUALIFIED_RE.search(combined_sig):
        findings.append(
            Finding(
                category="extern_c_export_hygiene",
                rule="extern_c_cpp_namespace_type",
                file=rel_file,
                line=fn.line,
                detail=f"extern \"C\" symbol '{fn.name}' must not expose C++ namespace-qualified types",
                evidence=combined_sig.strip(),
            )
        )
    if _CPP_BOOL_RE.search(combined_sig):
        findings.append(
            Finding(
                category="extern_c_export_hygiene",
                rule="extern_c_cpp_bool",
                file=rel_file,
                line=fn.line,
                detail=f"extern \"C\" symbol '{fn.name}' must not pass C++ 'bool' across C ABI (use fixed-width int)",
                evidence=combined_sig.strip(),
            )
        )
    if fn.is_template:
        findings.append(
            Finding(
                category="extern_c_export_hygiene",
                rule="extern_c_template",
                file=rel_file,
                line=fn.line,
                detail=f"extern \"C\" symbol '{fn.name}' must not be a C++ template",
                evidence=fn.name,
            )
        )

    # 2. noexcept hygiene on Nova* C ABI entry points in C++ files
    has_noexcept = bool(_NOEXCEPT_RE.search(fn.qualifiers))
    if is_cpp_file and fn.name.startswith("Nova") and not has_noexcept:
        findings.append(
            Finding(
                category="extern_c_export_hygiene",
                rule="extern_c_missing_noexcept",
                file=rel_file,
                line=fn.line,
                detail=f"extern \"C\" C ABI entry '{fn.name}' must be marked noexcept (or NOVA_*_NOEXCEPT)",
                evidence=fn.name,
            )
        )

    # 3. Shell platform naming convention
    if shell_platform is not None and fn.is_definition:
        allowed_prefixes = SHELL_PLATFORM_PREFIXES.get(shell_platform, ("Nova",))
        if not any(fn.name.startswith(p) for p in allowed_prefixes):
            findings.append(
                Finding(
                    category="extern_c_export_hygiene",
                    rule="extern_c_unexpected_shell_symbol",
                    file=rel_file,
                    line=fn.line,
                    detail=(
                        f"extern \"C\" definition '{fn.name}' in '{shell_platform}' shell does not match "
                        f"expected C ABI prefixes {allowed_prefixes}"
                    ),
                    evidence=fn.name,
                )
            )

    # 4. Dev-only symbol gating inside extern "C"
    if DEV_SYMBOL_NAME_RE.search(fn.name) and dev_state != "dev_only":
        findings.append(
            Finding(
                category="dev_symbol_gating",
                rule="unguarded_dev_extern_c_symbol",
                file=rel_file,
                line=fn.line,
                detail=(
                    f"Development/diagnostic extern \"C\" symbol '{fn.name}' must be strictly gated "
                    f"under a development preprocessor guard (found state: {dev_state})"
                ),
                evidence=fn.name,
            )
        )

    export = ExportedSymbol(
        name=fn.name,
        file=rel_file,
        line=fn.line,
        linkage="extern_c",
        is_definition=fn.is_definition,
        dev_gated=(dev_state == "dev_only"),
        has_noexcept=has_noexcept,
    )
    return findings, export


def _audit_detail_record_body(
    rel_file: str,
    record_kind: str,  # "class" or "struct"
    record_name: str,
    body_text: str,
    body_start_line: int,
) -> list[Finding]:
    """Ensure classes/structs inside `namespace detail` do not expose public non-inline APIs."""
    findings: list[Finding] = []
    access = "private" if record_kind == "class" else "public"
    i = 0
    n = len(body_text)
    stmt_start = 0

    while i < n:
        ch = body_text[i]
        if ch == "{":
            close = _find_matching_delim(body_text, i, "{", "}")
            header = body_text[stmt_start:i]
            stmt_line = body_start_line + body_text.count("\n", 0, stmt_start)
            fn = _try_parse_function_statement(header, stmt_line, is_definition=True)
            if fn is not None and access == "public" and not (fn.is_inline or fn.is_constexpr or fn.is_template):
                # In-class defined functions are implicitly inline in C++, so only non-inline declarations
                # create external linkage; out-of-line declarations end with ';'.
                pass
            if close == -1:
                break
            i = close + 1
            stmt_start = i
            continue
        if ch == ":":
            # Check for access specifier `public:`, `private:`, `protected:`
            prefix = body_text[stmt_start:i].strip()
            if prefix in ("public", "private", "protected"):
                access = prefix
                i += 1
                stmt_start = i
                continue
        if ch == ";":
            stmt = body_text[stmt_start:i]
            stmt_line = body_start_line + body_text.count("\n", 0, stmt_start)
            fn = _try_parse_function_statement(stmt, stmt_line, is_definition=False)
            if (
                fn is not None
                and access == "public"
                and not (fn.is_inline or fn.is_constexpr or fn.is_template)
                and not re.search(r"=\s*(?:default|delete|0)\s*$", fn.qualifiers)
            ):
                findings.append(
                    Finding(
                        category="internal_symbol_leak",
                        rule="unguarded_detail_external_symbol",
                        file=rel_file,
                        line=fn.line,
                        detail=(
                            f"Public non-inline member '{record_name}::{fn.name}' inside internal/detail "
                            f"namespace exposes unguarded external linkage (restrict with private + friend or constexpr)"
                        ),
                        evidence=f"{record_name}::{fn.name}",
                    )
                )
            i += 1
            stmt_start = i
            continue
        i += 1
    return findings


def _audit_cpp_file(
    rel_file: str,
    raw_text: str,
    *,
    surface: str,  # "public_header" | "shell_header" | "shell_source"
    classification: str,  # "shipping" | "dev_only" | "shell"
    is_cpp_file: bool,
    shell_platform: str | None,
) -> tuple[FileRecord, list[Finding]]:
    findings: list[Finding] = []
    exports: list[ExportedSymbol] = []

    no_comments = strip_comments(raw_text)
    pp = parse_preprocessor(no_comments)
    code = _blank_literals_except_extern_c(pp.code_without_pp)

    # 1. File-level raw export attribute & macro checks
    if surface == "public_header":
        for m in RAW_EXPORT_ATTR_RE.finditer(code):
            findings.append(
                Finding(
                    category="extern_c_export_hygiene",
                    rule="raw_export_attribute_in_public_header",
                    file=rel_file,
                    line=_line_number_at(code, m.start()),
                    detail="Static LIB public header must not hardcode raw compiler export/visibility attributes",
                    evidence=m.group(0),
                )
            )
        for m in _USING_NAMESPACE_RE.finditer(code):
            findings.append(
                Finding(
                    category="internal_symbol_leak",
                    rule="using_namespace_in_header",
                    file=rel_file,
                    line=_line_number_at(code, m.start()),
                    detail="'using namespace' directive is forbidden in public headers",
                    evidence=m.group(0),
                )
            )
        for m in FORBIDDEN_INTERNAL_MACRO_RE.finditer(no_comments):
            findings.append(
                Finding(
                    category="internal_symbol_leak",
                    rule="internal_macro_in_public_header",
                    file=rel_file,
                    line=_line_number_at(no_comments, m.start()),
                    detail=f"Internal/private macro '{m.group(0)}' must not appear in public headers",
                    evidence=m.group(0),
                )
            )
        if classification == "shipping":
            for line_no, directive_text in pp.dev_directives:
                findings.append(
                    Finding(
                        category="dev_symbol_gating",
                        rule="shipping_header_conditional_dev_abi",
                        file=rel_file,
                        line=line_no,
                        detail=(
                            "Shipping public header must not conditionally alter ABI via dev/test macros; "
                            "place dev-only APIs in a separate dev-only header"
                        ),
                        evidence=directive_text,
                    )
                )
            for rule_name, pattern in FORBIDDEN_DEV_IN_SHIPPING_HEADER_PATTERNS:
                for m in pattern.finditer(code):
                    findings.append(
                        Finding(
                            category="dev_symbol_gating",
                            rule=rule_name,
                            file=rel_file,
                            line=_line_number_at(code, m.start()),
                            detail=f"Dev-only identifier '{m.group(0)}' must not appear in shipping public header",
                            evidence=m.group(0),
                        )
                    )
    elif surface == "shell_header":
        for m in SHELL_HEADER_EXPORT_ATTR_RE.finditer(code):
            findings.append(
                Finding(
                    category="extern_c_export_hygiene",
                    rule="raw_export_attribute_in_shell_header",
                    file=rel_file,
                    line=_line_number_at(code, m.start()),
                    detail="Shell C ABI header must not hardcode raw dllexport/EMSCRIPTEN_KEEPALIVE attributes",
                    evidence=m.group(0),
                )
            )
        for m in _USING_NAMESPACE_RE.finditer(code):
            findings.append(
                Finding(
                    category="internal_symbol_leak",
                    rule="using_namespace_in_header",
                    file=rel_file,
                    line=_line_number_at(code, m.start()),
                    detail="'using namespace' directive is forbidden in shell headers",
                    evidence=m.group(0),
                )
            )

    # 2. Check shell-specific EM_JS and WM_APP dev hooks
    if surface == "shell_source":
        for m in _EM_JS_RE.finditer(no_comments):
            js_name = m.group(1)
            line_no = _line_number_at(no_comments, m.start())
            open_p = no_comments.find("(", m.start())
            close_p = _find_matching_delim(no_comments, open_p, "(", ")") if open_p != -1 else -1
            snippet = no_comments[m.start() : close_p + 1] if close_p != -1 else js_name
            guard = pp.at(line_no)
            is_dev_hook = bool(DEV_SYMBOL_NAME_RE.search(js_name) or "novaInspect" in snippet)
            if is_dev_hook and guard.dev_state != "dev_only":
                findings.append(
                    Finding(
                        category="dev_symbol_gating",
                        rule="unguarded_dev_em_js_hook",
                        file=rel_file,
                        line=line_no,
                        detail=(
                            f"Development EM_JS hook '{js_name}' must be gated under "
                            f"NOVA_LIBRARY_DEVELOPMENT (found state: {guard.dev_state})"
                        ),
                        evidence=js_name,
                    )
                )
            exports.append(
                ExportedSymbol(
                    name=js_name,
                    file=rel_file,
                    line=line_no,
                    linkage="em_js",
                    is_definition=True,
                    dev_gated=(guard.dev_state == "dev_only"),
                    has_noexcept=True,
                )
            )
        for m in _WM_APP_RE.finditer(code):
            line_no = _line_number_at(code, m.start())
            guard = pp.at(line_no)
            if guard.dev_state != "dev_only":
                findings.append(
                    Finding(
                        category="dev_symbol_gating",
                        rule="unguarded_dev_wm_app_hook",
                        file=rel_file,
                        line=line_no,
                        detail=(
                            "Win32 WM_APP diagnostic message handler must be strictly gated under "
                            f"NOVA_LIBRARY_DEVELOPMENT (found state: {guard.dev_state})"
                        ),
                        evidence="WM_APP",
                    )
                )

    # 3. Check C header / dual-header extern "C" __cplusplus guard hygiene
    is_c_compatible_header = (
        (surface in ("public_header", "shell_header"))
        and (rel_file.lower().endswith(".h") or bool(re.search(r"\b__cplusplus\b", no_comments)))
    )

    # 4. Walk brace-structured scopes cleanly
    # Scope stack entries: (kind, name, start_line)
    # kind in {"anon_ns", "ns", "extern_c"}
    scope_stack: list[tuple[str, str, int]] = []
    n = len(code)
    i = 0
    stmt_start = 0

    def in_anon_ns() -> bool:
        return any(kind == "anon_ns" for kind, _, _ in scope_stack)

    def in_extern_c_block() -> bool:
        return any(kind == "extern_c" for kind, _, _ in scope_stack)

    def in_detail_ns() -> bool:
        for kind, ns_name, _ in scope_stack:
            if kind == "ns":
                parts = [p.strip() for p in ns_name.split("::") if p.strip()]
                if any(p in INTERNAL_NAMESPACE_NAMES for p in parts):
                    return True
        return False

    def in_nova_ns() -> bool:
        for kind, ns_name, _ in scope_stack:
            if kind == "ns":
                parts = [p.strip() for p in ns_name.split("::") if p.strip()]
                if parts and parts[0] == "nova":
                    return True
        return False

    while i < n:
        ch = code[i]

        # Skip balanced parens at top level so EM_JS(... { ... } ...) does not confuse brace tracking.
        if ch == "(":
            close_p = _find_matching_delim(code, i, "(", ")")
            if close_p == -1:
                break
            i = close_p + 1
            continue

        if ch == "}":
            if scope_stack:
                popped_kind, _, _ = scope_stack.pop()
                if popped_kind == "extern_c" and is_c_compatible_header:
                    close_line = _line_number_at(code, i)
                    if not pp.at(close_line).in_cplusplus:
                        findings.append(
                            Finding(
                                category="extern_c_export_hygiene",
                                rule="unguarded_extern_c_in_c_header",
                                file=rel_file,
                                line=close_line,
                                detail="Closing '}' of extern \"C\" in a C/dual header must be guarded by #ifdef __cplusplus",
                                evidence='} // extern "C"',
                            )
                        )
            i += 1
            stmt_start = i
            continue

        if ch == "{":
            header_raw = code[stmt_start:i]
            header = header_raw.strip()
            # Advance offset to the first non-whitespace char of header for exact line reporting.
            ws_lead = len(header_raw) - len(header_raw.lstrip())
            stmt_line = _line_number_at(code, stmt_start + ws_lead)
            guard = pp.at(stmt_line)

            # Case A: extern "C" { ... }
            if re.fullmatch(r'extern\s+"C"', header):
                if is_c_compatible_header and not guard.in_cplusplus:
                    findings.append(
                        Finding(
                            category="extern_c_export_hygiene",
                            rule="unguarded_extern_c_in_c_header",
                            file=rel_file,
                            line=stmt_line,
                            detail="extern \"C\" block in a C/dual header must be guarded by #ifdef __cplusplus",
                            evidence='extern "C" {',
                        )
                    )
                scope_stack.append(("extern_c", "", stmt_line))
                i += 1
                stmt_start = i
                continue

            # Case B: namespace { ... } or namespace foo::bar { ... }
            ns_m = re.fullmatch(r"(?:inline\s+)?namespace(?:\s+([A-Za-z_][A-Za-z0-9_:]*))?", header)
            if ns_m:
                ns_name = ns_m.group(1) or ""
                if not ns_name:
                    if surface in ("public_header", "shell_header"):
                        findings.append(
                            Finding(
                                category="internal_symbol_leak",
                                rule="anonymous_namespace_in_header",
                                file=rel_file,
                                line=stmt_line,
                                detail="Anonymous namespace in a header duplicates internal-linkage symbols per TU",
                                evidence="namespace {",
                            )
                        )
                    scope_stack.append(("anon_ns", "", stmt_line))
                else:
                    if surface == "public_header":
                        parts = [p for p in ns_name.split("::") if p]
                        if any(p in ("internal", "impl", "private_", "priv") for p in parts):
                            findings.append(
                                Finding(
                                    category="internal_symbol_leak",
                                    rule="internal_namespace_in_public_header",
                                    file=rel_file,
                                    line=stmt_line,
                                    detail=f"Internal namespace '{ns_name}' must not be exposed in public headers",
                                    evidence=ns_name,
                                )
                            )
                    scope_stack.append(("ns", ns_name, stmt_line))
                i += 1
                stmt_start = i
                continue

            # Case C: class / struct / union / enum { ... }
            rec_m = re.match(
                r"^(?:typedef\s+)?(?:template\s*<[^>]*>\s*)?(class|struct|union|enum(?:\s+class)?)\s+([A-Za-z_][A-Za-z0-9_:]*)?",
                re.sub(r"\[\[[^\]]*\]\]", " ", header).strip(),
            )
            if rec_m:
                rec_kind = rec_m.group(1)
                rec_name = rec_m.group(2) or "<anonymous>"
                close_b = _find_matching_delim(code, i, "{", "}")
                if close_b == -1:
                    break
                if in_extern_c_block() and rec_kind == "class":
                    findings.append(
                        Finding(
                            category="extern_c_export_hygiene",
                            rule="extern_c_cpp_class",
                            file=rel_file,
                            line=stmt_line,
                            detail=f"C++ class '{rec_name}' must not be declared inside extern \"C\"",
                            evidence=f"class {rec_name}",
                        )
                    )
                if surface == "public_header" and in_detail_ns() and rec_kind in ("class", "struct"):
                    body_text = code[i + 1 : close_b]
                    body_line = _line_number_at(code, i + 1)
                    findings.extend(
                        _audit_detail_record_body(rel_file, rec_kind, rec_name, body_text, body_line)
                    )
                if surface in ("shell_header", "shell_source") and DEV_SYMBOL_NAME_RE.search(rec_name):
                    if guard.dev_state != "dev_only" and not in_anon_ns():
                        findings.append(
                            Finding(
                                category="dev_symbol_gating",
                                rule="unguarded_dev_type_in_shell",
                                file=rel_file,
                                line=stmt_line,
                                detail=(
                                    f"Development type '{rec_name}' must be gated under "
                                    f"NOVA_LIBRARY_DEVELOPMENT (found state: {guard.dev_state})"
                                ),
                                evidence=rec_name,
                            )
                        )
                i = close_b + 1
                # Consume trailing typedef name / ';' if present.
                semi = code.find(";", i)
                if semi != -1:
                    i = semi + 1
                stmt_start = i
                continue

            # Case D: Function definition (or variable brace-init; distinguish via parser)
            close_b = _find_matching_delim(code, i, "{", "}")
            if close_b == -1:
                break
            fn = _try_parse_function_statement(header, stmt_line, is_definition=True)
            if fn is not None:
                is_inline_extern_c = bool(_EXTERN_C_RE.search(header))
                is_ext_c = in_extern_c_block() or is_inline_extern_c
                if is_ext_c:
                    if is_inline_extern_c and is_c_compatible_header and not guard.in_cplusplus:
                        findings.append(
                            Finding(
                                category="extern_c_export_hygiene",
                                rule="unguarded_extern_c_in_c_header",
                                file=rel_file,
                                line=stmt_line,
                                detail=f"extern \"C\" function '{fn.name}' in a C/dual header must be guarded by #ifdef __cplusplus",
                                evidence=fn.name,
                            )
                        )
                    ext_findings, sym = _check_extern_c_signature(
                        rel_file,
                        fn,
                        is_cpp_file=is_cpp_file,
                        shell_platform=shell_platform,
                        dev_state=guard.dev_state,
                    )
                    findings.extend(ext_findings)
                    exports.append(sym)
                else:
                    if fn.has_export_attr:
                        findings.append(
                            Finding(
                                category="extern_c_export_hygiene",
                                rule="cpp_mangled_export",
                                file=rel_file,
                                line=fn.line,
                                detail=(
                                    f"Export attribute on non-extern-\"C\" function '{fn.qualified_name}' "
                                    "leaks a C++-mangled symbol"
                                ),
                                evidence=fn.qualified_name,
                            )
                        )
                    if surface == "public_header":
                        if not in_nova_ns():
                            findings.append(
                                Finding(
                                    category="internal_symbol_leak",
                                    rule="global_scope_symbol_in_public_header",
                                    file=rel_file,
                                    line=fn.line,
                                    detail=f"Function '{fn.qualified_name}' must be declared inside namespace nova",
                                    evidence=fn.qualified_name,
                                )
                            )
                        if not (fn.is_inline or fn.is_constexpr or fn.is_template):
                            findings.append(
                                Finding(
                                    category="internal_symbol_leak",
                                    rule="non_inline_function_def_in_header",
                                    file=rel_file,
                                    line=fn.line,
                                    detail=(
                                        f"Non-inline function definition '{fn.qualified_name}' in public header "
                                        "causes ODR / external symbol leakage or TU duplication"
                                    ),
                                    evidence=fn.qualified_name,
                                )
                            )
                        elif in_detail_ns() and not (fn.is_constexpr or fn.is_template):
                            findings.append(
                                Finding(
                                    category="internal_symbol_leak",
                                    rule="unguarded_detail_external_symbol",
                                    file=rel_file,
                                    line=fn.line,
                                    detail=(
                                        f"Non-constexpr helper '{fn.qualified_name}' inside detail namespace "
                                        "must not be exposed in public headers"
                                    ),
                                    evidence=fn.qualified_name,
                                )
                            )
                    elif surface == "shell_source":
                        is_member_def = "::" in fn.qualified_name
                        is_entry = fn.name in EXECUTABLE_ENTRY_POINTS
                        if (
                            not in_anon_ns()
                            and not fn.is_static
                            and not fn.is_inline
                            and not fn.is_constexpr
                            and not is_member_def
                            and not is_entry
                        ):
                            findings.append(
                                Finding(
                                    category="internal_symbol_leak",
                                    rule="unguarded_shell_internal_symbol",
                                    file=rel_file,
                                    line=fn.line,
                                    detail=(
                                        f"Internal shell function '{fn.qualified_name}' has external linkage; "
                                        "move it into an anonymous namespace or mark it static"
                                    ),
                                    evidence=fn.qualified_name,
                                )
                            )
                        if DEV_SYMBOL_NAME_RE.search(fn.name) and guard.dev_state != "dev_only":
                            # Allow class method Window::Observe (non-dev counter tracking) in window.hpp/cpp
                            # only when not an extern "C" or global dev observation API.
                            if not is_member_def:
                                findings.append(
                                    Finding(
                                        category="dev_symbol_gating",
                                        rule="unguarded_dev_helper_in_shell",
                                        file=rel_file,
                                        line=fn.line,
                                        detail=(
                                            f"Development helper '{fn.name}' must be gated under "
                                            f"NOVA_LIBRARY_DEVELOPMENT (found state: {guard.dev_state})"
                                        ),
                                        evidence=fn.name,
                                    )
                                )
            else:
                # Could be a brace-initialized global variable like `AndroidHost g_host{};`
                if surface == "shell_source" and not in_anon_ns() and not in_extern_c_block():
                    var_info = _try_parse_global_variable(header)
                    if var_info is not None:
                        var_name, specs = var_info
                        if not specs.intersection({"static", "constexpr", "const", "extern", "inline"}):
                            findings.append(
                                Finding(
                                    category="internal_symbol_leak",
                                    rule="unguarded_shell_internal_symbol",
                                    file=rel_file,
                                    line=stmt_line,
                                    detail=(
                                        f"Global variable '{var_name}' in shell source has external linkage; "
                                        "move it into an anonymous namespace or mark it static"
                                    ),
                                    evidence=var_name,
                                )
                            )
                elif surface == "public_header" and not in_extern_c_block():
                    var_info = _try_parse_global_variable(header)
                    if var_info is not None:
                        var_name, specs = var_info
                        if not in_nova_ns():
                            findings.append(
                                Finding(
                                    category="internal_symbol_leak",
                                    rule="global_scope_symbol_in_public_header",
                                    file=rel_file,
                                    line=stmt_line,
                                    detail=f"Global variable '{var_name}' must be inside namespace nova",
                                    evidence=var_name,
                                )
                            )
                        if not specs.intersection({"inline", "constexpr", "extern"}):
                            findings.append(
                                Finding(
                                    category="internal_symbol_leak",
                                    rule="non_inline_global_var_in_header",
                                    file=rel_file,
                                    line=stmt_line,
                                    detail=(
                                        f"Non-inline/non-constexpr variable '{var_name}' in public header "
                                        "causes ODR / external symbol leakage"
                                    ),
                                    evidence=var_name,
                                )
                            )

            i = close_b + 1
            stmt_start = i
            continue

        if ch == ";":
            stmt_raw = code[stmt_start:i]
            stmt = stmt_raw.strip()
            ws_lead = len(stmt_raw) - len(stmt_raw.lstrip())
            stmt_line = _line_number_at(code, stmt_start + ws_lead)
            guard = pp.at(stmt_line)

            fn = _try_parse_function_statement(stmt, stmt_line, is_definition=False)
            if fn is not None:
                is_inline_extern_c = bool(_EXTERN_C_RE.search(stmt))
                is_ext_c = in_extern_c_block() or is_inline_extern_c
                if is_ext_c:
                    if is_inline_extern_c and is_c_compatible_header and not guard.in_cplusplus:
                        findings.append(
                            Finding(
                                category="extern_c_export_hygiene",
                                rule="unguarded_extern_c_in_c_header",
                                file=rel_file,
                                line=stmt_line,
                                detail=f"extern \"C\" declaration '{fn.name}' in a C/dual header must be guarded by #ifdef __cplusplus",
                                evidence=fn.name,
                            )
                        )
                    ext_findings, sym = _check_extern_c_signature(
                        rel_file,
                        fn,
                        is_cpp_file=is_cpp_file,
                        shell_platform=shell_platform,
                        dev_state=guard.dev_state,
                    )
                    findings.extend(ext_findings)
                    exports.append(sym)
                else:
                    if fn.has_export_attr:
                        findings.append(
                            Finding(
                                category="extern_c_export_hygiene",
                                rule="cpp_mangled_export",
                                file=rel_file,
                                line=fn.line,
                                detail=(
                                    f"Export attribute on non-extern-\"C\" declaration '{fn.qualified_name}' "
                                    "leaks a C++-mangled symbol"
                                ),
                                evidence=fn.qualified_name,
                            )
                        )
                    if surface == "public_header":
                        if not in_nova_ns():
                            findings.append(
                                Finding(
                                    category="internal_symbol_leak",
                                    rule="global_scope_symbol_in_public_header",
                                    file=rel_file,
                                    line=fn.line,
                                    detail=f"Function declaration '{fn.qualified_name}' must be inside namespace nova",
                                    evidence=fn.qualified_name,
                                )
                            )
                        if in_detail_ns() and not (fn.is_inline or fn.is_constexpr or fn.is_template):
                            findings.append(
                                Finding(
                                    category="internal_symbol_leak",
                                    rule="unguarded_detail_external_symbol",
                                    file=rel_file,
                                    line=fn.line,
                                    detail=(
                                        f"External-linkage free function '{fn.qualified_name}' inside detail "
                                        "namespace leaks internal symbol in public header"
                                    ),
                                    evidence=fn.qualified_name,
                                )
                            )
            else:
                var_info = _try_parse_global_variable(stmt)
                if var_info is not None:
                    var_name, specs = var_info
                    if surface == "public_header" and not in_extern_c_block():
                        if not in_nova_ns():
                            findings.append(
                                Finding(
                                    category="internal_symbol_leak",
                                    rule="global_scope_symbol_in_public_header",
                                    file=rel_file,
                                    line=stmt_line,
                                    detail=f"Global variable '{var_name}' must be inside namespace nova",
                                    evidence=var_name,
                                )
                            )
                        if not specs.intersection({"inline", "constexpr", "extern"}):
                            findings.append(
                                Finding(
                                    category="internal_symbol_leak",
                                    rule="non_inline_global_var_in_header",
                                    file=rel_file,
                                    line=stmt_line,
                                    detail=(
                                        f"Non-inline/non-constexpr variable '{var_name}' in public header "
                                        "causes ODR / external symbol leakage"
                                    ),
                                    evidence=var_name,
                                )
                            )
                    elif surface == "shell_source" and not in_anon_ns() and not in_extern_c_block():
                        if not specs.intersection({"static", "constexpr", "const", "extern", "inline"}):
                            findings.append(
                                Finding(
                                    category="internal_symbol_leak",
                                    rule="unguarded_shell_internal_symbol",
                                    file=rel_file,
                                    line=stmt_line,
                                    detail=(
                                        f"Global variable '{var_name}' in shell source has external linkage; "
                                        "move it into an anonymous namespace or mark it static"
                                    ),
                                    evidence=var_name,
                                )
                            )

            i += 1
            stmt_start = i
            continue

        i += 1

    # Unclosed extern "C" block check
    for kind, _, start_line in scope_stack:
        if kind == "extern_c":
            findings.append(
                Finding(
                    category="extern_c_export_hygiene",
                    rule="unbalanced_extern_c_block",
                    file=rel_file,
                    line=start_line,
                    detail="Unclosed extern \"C\" { block",
                    evidence='extern "C" {',
                )
            )

    record = FileRecord(
        rel_path=rel_file,
        surface=surface,
        classification=classification,
        exports=tuple(exports),
    )
    return record, findings


def _strip_cmake_comments_and_brackets(text: str) -> str:
    out: list[str] = []
    i = 0
    n = len(text)
    while i < n:
        if text[i] == "#" and i + 1 < n and text[i + 1] == "[":
            eq = i + 2
            while eq < n and text[eq] == "=":
                eq += 1
            if eq < n and text[eq] == "[":
                closing = "]" + ("=" * (eq - (i + 2))) + "]"
                end = text.find(closing, eq + 1)
                end_pos = n if end == -1 else end + len(closing)
                for c in text[i:end_pos]:
                    out.append("\n" if c == "\n" else " ")
                i = end_pos
                continue
        if text[i] == "[":
            eq = i + 1
            while eq < n and text[eq] == "=":
                eq += 1
            if eq < n and text[eq] == "[":
                closing = "]" + ("=" * (eq - (i + 1))) + "]"
                end = text.find(closing, eq + 1)
                end_pos = n if end == -1 else end + len(closing)
                for c in text[i:end_pos]:
                    out.append("\n" if c == "\n" else " ")
                i = end_pos
                continue
        if text[i] == "#":
            while i < n and text[i] != "\n":
                out.append(" ")
                i += 1
            continue
        out.append(text[i])
        i += 1
    return "".join(out)


def _check_cmake_dev_gating(
    repo_root: Path,
    root_rel: str,
    dev_includes: Sequence[str],
) -> list[Finding]:
    if not dev_includes:
        return []
    cmake_candidates = (
        repo_root / Path(root_rel).parent / "CMakeLists.txt",
        repo_root / Path(root_rel).parent / "package" / "CMakeLists.txt",
    )
    cmake_path = next((p for p in cmake_candidates if p.is_file() and _is_plain_regular_file(p)), None)
    if cmake_path is None:
        return []

    raw = cmake_path.read_text(encoding="utf-8", errors="replace")
    stripped = _strip_cmake_comments_and_brackets(raw)
    cmake_rel = _norm_rel(str(cmake_path.relative_to(repo_root)))
    findings: list[Finding] = []

    has_shipping_guard = bool(
        re.search(r"\bNOVA_SHIPPING\b", stripped) and re.search(r"\bFATAL_ERROR\b", stripped)
    )
    is_dev_root = _norm_rel(root_rel).lower() in DEV_ONLY_ROOTS
    if not has_shipping_guard:
        findings.append(
            Finding(
                category="dev_symbol_gating",
                rule="dev_cmake_missing_shipping_guard",
                file=cmake_rel,
                line=1,
                detail="CMakeLists.txt exposing dev-only headers must enforce a NOVA_SHIPPING FATAL_ERROR guard",
                evidence=", ".join(dev_includes),
            )
        )
    if is_dev_root:
        return findings

    dev_map = {inc.lower(): inc for inc in dev_includes}
    if_depth = 0
    for m in _CMAKE_CMD_RE.finditer(stripped):
        cmd = m.group(1).lower()
        body = m.group(2)
        if cmd == "if":
            if_depth += 1
            continue
        if cmd == "endif":
            if_depth = max(0, if_depth - 1)
            continue
        if if_depth == 0 and cmd in ("target_sources", "set", "list", "install"):
            body_norm = body.replace("\\", "/").lower()
            for lower_inc, orig_inc in dev_map.items():
                if lower_inc in body_norm:
                    findings.append(
                        Finding(
                            category="dev_symbol_gating",
                            rule="dev_header_unconditional_in_cmake",
                            file=cmake_rel,
                            line=_line_number_at(stripped, m.start()),
                            detail=(
                                f"Dev-only header '{orig_inc}' is referenced unconditionally in "
                                f"'{cmd}(...)' outside an if(...) guard"
                            ),
                            evidence=orig_inc,
                        )
                    )
    return findings


def _check_shell_parity(
    shell_root: str,
    shell_records: Sequence[FileRecord],
) -> list[Finding]:
    """Verify declaration/definition parity and dev-gating alignment within each shell directory."""
    findings: list[Finding] = []
    header_decls: dict[str, ExportedSymbol] = {}
    source_decls: dict[str, list[ExportedSymbol]] = {}
    defs_by_name: dict[str, list[ExportedSymbol]] = {}

    has_c_abi_header = False
    for rec in shell_records:
        for sym in rec.exports:
            if sym.linkage != "extern_c":
                continue
            if sym.is_definition:
                defs_by_name.setdefault(sym.name, []).append(sym)
            elif rec.surface == "shell_header":
                has_c_abi_header = True
                header_decls[sym.name] = sym
            else:
                source_decls.setdefault(sym.name, []).append(sym)

    # 1. Duplicate extern "C" definitions in the same shell
    for name, defs in sorted(defs_by_name.items()):
        if len(defs) > 1:
            dup = defs[1]
            findings.append(
                Finding(
                    category="extern_c_export_hygiene",
                    rule="duplicate_extern_c_definition",
                    file=dup.file,
                    line=dup.line,
                    detail=f"Duplicate extern \"C\" definition of '{name}' (first defined at {defs[0].file}:{defs[0].line})",
                    evidence=name,
                )
            )

    # 2. Header declaration <-> source definition parity & gating match
    for name, decl in sorted(header_decls.items()):
        defs = defs_by_name.get(name, [])
        if not defs:
            findings.append(
                Finding(
                    category="extern_c_export_hygiene",
                    rule="shell_extern_c_missing_definition",
                    file=decl.file,
                    line=decl.line,
                    detail=f"extern \"C\" symbol '{name}' declared in shell header has no definition in {shell_root}",
                    evidence=name,
                )
            )
            continue
        defn = defs[0]
        if decl.dev_gated != defn.dev_gated:
            findings.append(
                Finding(
                    category="dev_symbol_gating",
                    rule="shell_dev_gating_mismatch",
                    file=defn.file,
                    line=defn.line,
                    detail=(
                        f"Dev-gating mismatch for extern \"C\" symbol '{name}': "
                        f"header ({decl.file}:{decl.line}) dev_gated={decl.dev_gated} vs "
                        f"definition dev_gated={defn.dev_gated}"
                    ),
                    evidence=name,
                )
            )

    if has_c_abi_header:
        for name, defs in sorted(defs_by_name.items()):
            if name.startswith("Nova") and name not in header_decls:
                defn = defs[0]
                findings.append(
                    Finding(
                        category="extern_c_export_hygiene",
                        rule="shell_extern_c_missing_declaration",
                        file=defn.file,
                        line=defn.line,
                        detail=(
                            f"extern \"C\" symbol '{name}' defined in {shell_root} is not declared "
                            "in the shell's C ABI header"
                        ),
                        evidence=name,
                    )
                )

    # 3. Cross-TU extern "C" forward declarations in shell sources (e.g. native_activity.cpp -> host.cpp)
    for name, decls in sorted(source_decls.items()):
        if not name.startswith("Nova"):
            continue
        defs = defs_by_name.get(name, [])
        for decl in decls:
            if not defs:
                findings.append(
                    Finding(
                        category="extern_c_export_hygiene",
                        rule="shell_extern_c_missing_definition",
                        file=decl.file,
                        line=decl.line,
                        detail=(
                            f"Forward-declared extern \"C\" symbol '{name}' has no definition in {shell_root}"
                        ),
                        evidence=name,
                    )
                )
            elif decl.dev_gated != defs[0].dev_gated:
                findings.append(
                    Finding(
                        category="dev_symbol_gating",
                        rule="shell_dev_gating_mismatch",
                        file=decl.file,
                        line=decl.line,
                        detail=(
                            f"Dev-gating mismatch for forward-declared '{name}': "
                            f"decl dev_gated={decl.dev_gated} vs def dev_gated={defs[0].dev_gated}"
                        ),
                        evidence=name,
                    )
                )

    return findings


def _shell_platform_from_root(shell_root: str) -> str:
    parts = [p for p in _norm_rel(shell_root).split("/") if p]
    if len(parts) >= 2 and parts[0] == "shells":
        return parts[1].lower()
    return parts[-1].lower() if parts else "unknown"


def audit_symbol_visibility(
    repo_root: Path,
    public_roots: Sequence[str] = PUBLIC_HEADER_ROOTS,
    shell_roots: Sequence[str] = SHELL_LIBRARY_ROOTS,
    *,
    check_cmake_gating: bool = True,
    require_all_roots: bool = True,
) -> VisibilityReport:
    """Audit public headers & shell C ABI surfaces and return a VisibilityReport."""
    resolved_root = Path(repo_root).resolve()
    norm_public = tuple(_norm_rel(r) for r in public_roots)
    norm_shells = tuple(_norm_rel(r) for r in shell_roots)
    findings: list[Finding] = []
    files: list[FileRecord] = []

    # 1. Audit LIB public headers
    for root_rel in norm_public:
        root_dir = resolved_root / root_rel
        if not root_dir.exists() or not root_dir.is_dir():
            if require_all_roots:
                findings.append(
                    Finding(
                        category="extern_c_export_hygiene",
                        rule="missing_public_root",
                        file=root_rel,
                        line=0,
                        detail=f"Configured LIB public root does not exist: {root_rel}",
                        evidence=root_rel,
                    )
                )
            continue

        dev_includes: list[str] = []
        discovered = sorted(p for p in root_dir.rglob("*") if p.suffix.lower() in HEADER_EXTENSIONS)
        for path in discovered:
            rel_file = _norm_rel(str(path.relative_to(resolved_root)))
            if not _is_plain_regular_file(path):
                findings.append(
                    Finding(
                        category="internal_symbol_leak",
                        rule="non_regular_file",
                        file=rel_file,
                        line=0,
                        detail="Symlinked or non-regular file is forbidden in LIB public roots",
                        evidence=rel_file,
                    )
                )
                continue
            inc_name = _norm_rel(str(path.relative_to(root_dir)))
            classification = classify_public_header(root_rel, inc_name)
            if classification == "dev_only":
                dev_includes.append(inc_name)
            raw_text = path.read_bytes().decode("utf-8")
            rec, file_findings = _audit_cpp_file(
                rel_file,
                raw_text,
                surface="public_header",
                classification=classification,
                is_cpp_file=path.suffix.lower() != ".h",
                shell_platform=None,
            )
            files.append(rec)
            findings.extend(file_findings)

        if check_cmake_gating and dev_includes:
            findings.extend(_check_cmake_dev_gating(resolved_root, root_rel, dev_includes))

    # 2. Audit platform shell LIB C ABI surfaces
    for shell_rel in norm_shells:
        shell_dir = resolved_root / shell_rel
        if not shell_dir.exists() or not shell_dir.is_dir():
            if require_all_roots:
                findings.append(
                    Finding(
                        category="extern_c_export_hygiene",
                        rule="missing_shell_root",
                        file=shell_rel,
                        line=0,
                        detail=f"Configured shell library root does not exist: {shell_rel}",
                        evidence=shell_rel,
                    )
                )
            continue

        platform = _shell_platform_from_root(shell_rel)
        shell_records: list[FileRecord] = []
        discovered = sorted(
            p for p in shell_dir.rglob("*")
            if p.suffix.lower() in (HEADER_EXTENSIONS | SOURCE_EXTENSIONS)
        )
        for path in discovered:
            rel_file = _norm_rel(str(path.relative_to(resolved_root)))
            if not _is_plain_regular_file(path):
                findings.append(
                    Finding(
                        category="internal_symbol_leak",
                        rule="non_regular_file",
                        file=rel_file,
                        line=0,
                        detail="Symlinked or non-regular file is forbidden in shell library roots",
                        evidence=rel_file,
                    )
                )
                continue
            ext = path.suffix.lower()
            is_header = ext in HEADER_EXTENSIONS
            raw_text = path.read_bytes().decode("utf-8")
            rec, file_findings = _audit_cpp_file(
                rel_file,
                raw_text,
                surface="shell_header" if is_header else "shell_source",
                classification="shell",
                is_cpp_file=ext != ".c" and ext != ".h",
                shell_platform=platform,
            )
            files.append(rec)
            shell_records.append(rec)
            findings.extend(file_findings)

        findings.extend(_check_shell_parity(shell_rel, shell_records))

    sorted_files = tuple(sorted(files, key=lambda f: f.rel_path))
    sorted_findings = tuple(
        sorted(findings, key=lambda f: (f.file, f.line, f.category, f.rule, f.evidence))
    )
    return VisibilityReport(
        schema=SCHEMA_VERSION,
        repo_root=_norm_rel(str(resolved_root)),
        public_roots=norm_public,
        shell_roots=norm_shells,
        files=sorted_files,
        findings=sorted_findings,
    )


def default_repo_root() -> Path:
    return Path(__file__).resolve().parents[3]


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description=(
            "Audit NovaEngine LIB public headers and shells/*/library/ C ABI surfaces "
            "for extern \"C\"/export macro hygiene, shipping vs dev gating, and internal symbol isolation."
        )
    )
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=default_repo_root(),
        help="Repository root directory (defaults to auto-detected NovaEngine root).",
    )
    parser.add_argument(
        "--public-root",
        action="append",
        dest="public_roots",
        help="Relative LIB public header root (repeatable; defaults to all 9 LIB public roots).",
    )
    parser.add_argument(
        "--shell-root",
        action="append",
        dest="shell_roots",
        help="Relative shell library root (repeatable; defaults to all 4 platform shells/*/library roots).",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        help="Emit deterministic JSON report to stdout.",
    )
    parser.add_argument(
        "--out",
        type=Path,
        default=None,
        help="Optional path to write the deterministic JSON report.",
    )
    parser.add_argument(
        "--no-cmake-gating",
        action="store_true",
        help="Skip CMakeLists.txt NOVA_SHIPPING gating verification for dev-only headers.",
    )
    parser.add_argument(
        "--allow-missing-roots",
        action="store_true",
        help="Do not fail if one of the configured roots is absent.",
    )
    args = parser.parse_args(argv)

    pub_roots: Iterable[str] = args.public_roots if args.public_roots else PUBLIC_HEADER_ROOTS
    sh_roots: Iterable[str] = args.shell_roots if args.shell_roots else SHELL_LIBRARY_ROOTS
    report = audit_symbol_visibility(
        args.repo_root,
        tuple(pub_roots),
        tuple(sh_roots),
        check_cmake_gating=not args.no_cmake_gating,
        require_all_roots=not args.allow_missing_roots,
    )

    serialized = json.dumps(report.to_dict(), indent=2, sort_keys=True) + "\n"
    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(serialized, encoding="utf-8", newline="\n")

    if args.json:
        sys.stdout.write(serialized)
    else:
        print(report.to_text())

    return 0 if report.passed else 1


if __name__ == "__main__":
    sys.exit(main())
