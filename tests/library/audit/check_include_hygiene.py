"""SPEC-010 Wave 3 header include hygiene & standalone MSVC self-containment auditor.

Audits all LIB public headers (engine/**/public/nova/*.hpp and
shells/ios/library/host.hpp) across two complementary layers:
1. Pure-Python static include hygiene (comment/string/raw-string/C++14
   digit-separator aware):
   - Required include guards (``#pragma once`` or matched ``#ifndef``/``#define``)
   - Zero ADR-0012 STL header/symbol leaks
   - Zero private/internal/relative (``..``)/absolute/backslash/computed includes
   - Zero legacy subsystem leaks (``runtime_2d``, ``dascript``, ``rmlui``, ``spine``)
   - Zero platform OS / GPU / host SDK includes (``windows.h``, ``vulkan.h``,
     ``emscripten.h``, ``GLES3``, ``Metal``, ``#import``, ``hostfxr.h``, etc.)
   - Zero duplicate includes, self-includes, unresolved ``<nova/...>`` includes,
     duplicate public header paths across roots, or include cycles
2. Live Windows MSVC standalone self-containment compilation:
   - Compiles each header independently (included twice to prove idempotent
     include guards!) via ``cl.exe /nologo /std:c++20 /W4 /WX /permissive-
     /GR- /EHs-c- /D_HAS_EXCEPTIONS=0 /utf-8 /Zs`` with ONLY public include
     roots (plus generated ``nova/language.h`` from ``sdk/csharp/generate.py``
     when present) and zero private/internal include paths.
   - Compiles ``shells/ios/library/host.hpp`` in both Shipping
     (``NOVA_LIBRARY_DEVELOPMENT=0``) and Development
     (``NOVA_LIBRARY_DEVELOPMENT=1``) modes so all ``static_assert`` contracts
     are verified live.
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import threading
from typing import Iterable, Sequence

SCHEMA_VERSION = "nova.library.audit.include_hygiene.v1"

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

EXTRA_STANDALONE_HEADERS: tuple[str, ...] = (
    "shells/ios/library/host.hpp",
)

HEADER_EXTENSIONS: frozenset[str] = frozenset({
    ".h",
    ".hpp",
    ".hh",
    ".hxx",
})

KNOWN_GENERATED_PUBLIC_HEADERS: frozenset[str] = frozenset({
    "nova/language.h",
})

MSVC_COMPILE_FLAGS: tuple[str, ...] = (
    "/nologo",
    "/std:c++20",
    "/W4",
    "/WX",
    "/permissive-",
    "/GR-",
    "/EHs-c-",
    "/D_HAS_EXCEPTIONS=0",
    "/utf-8",
    "/Zs",
)

# ADR-0012 forbidden C++ STL / ABI-unstable standard headers.
FORBIDDEN_STL_HEADERS: frozenset[str] = frozenset({
    "vector",
    "string",
    "string_view",
    "array",
    "deque",
    "list",
    "forward_list",
    "set",
    "unordered_set",
    "map",
    "unordered_map",
    "flat_map",
    "flat_set",
    "stack",
    "queue",
    "span",
    "mdspan",
    "valarray",
    "bitset",
    "memory",
    "memory_resource",
    "scoped_allocator",
    "functional",
    "optional",
    "variant",
    "any",
    "tuple",
    "expected",
    "generator",
    "coroutine",
    "iostream",
    "istream",
    "ostream",
    "fstream",
    "sstream",
    "strstream",
    "iomanip",
    "ios",
    "iosfwd",
    "streambuf",
    "syncstream",
    "spanstream",
    "format",
    "print",
    "cstdio",
    "stdio.h",
    "algorithm",
    "ranges",
    "iterator",
    "numeric",
    "regex",
    "locale",
    "codecvt",
    "chrono",
    "filesystem",
    "random",
    "ratio",
    "complex",
    "execution",
    "charconv",
    "text_encoding",
    "exception",
    "stdexcept",
    "system_error",
    "typeinfo",
    "typeindex",
    "source_location",
    "stacktrace",
    "thread",
    "jthread",
    "future",
    "mutex",
    "shared_mutex",
    "condition_variable",
    "semaphore",
    "latch",
    "barrier",
    "stop_token",
    "xstring",
    "xmemory",
    "xutility",
})

FORBIDDEN_STL_HEADER_PREFIXES: tuple[str, ...] = (
    "bits/",
    "ext/",
    "tr1/",
    "experimental/",
)

FORBIDDEN_STL_SYMBOLS: frozenset[str] = frozenset({
    "vector",
    "basic_string",
    "string",
    "wstring",
    "u8string",
    "u16string",
    "u32string",
    "basic_string_view",
    "string_view",
    "wstring_view",
    "u8string_view",
    "u16string_view",
    "u32string_view",
    "array",
    "deque",
    "list",
    "forward_list",
    "set",
    "multiset",
    "unordered_set",
    "unordered_multiset",
    "map",
    "multimap",
    "unordered_map",
    "unordered_multimap",
    "flat_map",
    "flat_set",
    "stack",
    "queue",
    "priority_queue",
    "span",
    "mdspan",
    "bitset",
    "valarray",
    "unique_ptr",
    "shared_ptr",
    "weak_ptr",
    "enable_shared_from_this",
    "make_unique",
    "make_shared",
    "allocator",
    "allocator_traits",
    "pmr",
    "function",
    "move_only_function",
    "bind",
    "optional",
    "variant",
    "any",
    "tuple",
    "pair",
    "expected",
    "iostream",
    "istream",
    "ostream",
    "fstream",
    "ifstream",
    "ofstream",
    "stringstream",
    "istringstream",
    "ostringstream",
    "cout",
    "cerr",
    "clog",
    "cin",
    "format",
    "print",
    "filesystem",
    "regex",
    "smatch",
    "chrono",
    "locale",
    "mt19937",
    "mt19937_64",
    "random_device",
    "thread",
    "jthread",
    "mutex",
    "recursive_mutex",
    "timed_mutex",
    "shared_mutex",
    "lock_guard",
    "unique_lock",
    "scoped_lock",
    "condition_variable",
    "condition_variable_any",
    "future",
    "promise",
    "packaged_task",
    "async",
    "exception",
    "runtime_error",
    "logic_error",
    "invalid_argument",
    "out_of_range",
    "bad_alloc",
    "error_code",
    "error_condition",
    "system_error",
    "type_info",
    "type_index",
    "sort",
    "stable_sort",
    "find",
    "find_if",
    "transform",
    "accumulate",
    "ranges",
    "views",
    "back_inserter",
    "istream_iterator",
    "ostream_iterator",
})

FORBIDDEN_PLATFORM_HEADERS: frozenset[str] = frozenset({
    "windows.h",
    "winsock.h",
    "winsock2.h",
    "ws2tcpip.h",
    "winbase.h",
    "windef.h",
    "winnt.h",
    "winuser.h",
    "wingdi.h",
    "wtypes.h",
    "unknwn.h",
    "objbase.h",
    "combaseapi.h",
    "wrl.h",
    "shlobj.h",
    "shellapi.h",
    "synchapi.h",
    "processthreadsapi.h",
    "libloaderapi.h",
    "fileapi.h",
    "handleapi.h",
    "errhandlingapi.h",
    "debugapi.h",
    "tchar.h",
    "intrin.h",
    "direct.h",
    "io.h",
    "process.h",
    "d3d12.h",
    "d3d12sdklayers.h",
    "d3d11.h",
    "d3dcommon.h",
    "d3dcompiler.h",
    "d3dx12.h",
    "dxgi.h",
    "dxgi1_2.h",
    "dxgi1_3.h",
    "dxgi1_4.h",
    "dxgi1_5.h",
    "dxgi1_6.h",
    "dxgiformat.h",
    "dxgidebug.h",
    "dxcapi.h",
    "vulkan.h",
    "vk_platform.h",
    "vk_mem_alloc.h",
    "emscripten.h",
    "gl.h",
    "gl3.h",
    "gl31.h",
    "gl32.h",
    "egl.h",
    "glew.h",
    "metal.h",
    "foundation/foundation.h",
    "targetconditionals.h",
    "android_native_app_glue.h",
    "jni.h",
    "unistd.h",
    "pthread.h",
    "dlfcn.h",
    "fcntl.h",
    "poll.h",
    "epoll.h",
    "dirent.h",
    "signal.h",
    "wayland-client.h",
    "wayland-egl.h",
    "sdl.h",
    "glfw3.h",
    "hostfxr.h",
    "coreclr_delegates.h",
    "nethost.h",
})

FORBIDDEN_PLATFORM_HEADER_PREFIXES: tuple[str, ...] = (
    "vulkan/",
    "emscripten/",
    "gles3/",
    "gles2/",
    "gles/",
    "egl/",
    "gl/",
    "opengl/",
    "opengles/",
    "glad/",
    "metal/",
    "metalkit/",
    "quartzcore/",
    "uikit/",
    "appkit/",
    "cocoa/",
    "corefoundation/",
    "coregraphics/",
    "corevideo/",
    "coreaudio/",
    "audiotoolbox/",
    "objc/",
    "dispatch/",
    "mach/",
    "android/",
    "aaudio/",
    "sles/",
    "sys/",
    "x11/",
    "xcb/",
    "linux/",
    "arpa/",
    "netinet/",
    "wrl/",
    "sdl2/",
    "sdl3/",
    "glfw/",
    "mono/",
)

FORBIDDEN_LEGACY_INCLUDE_PATTERNS: tuple[tuple[str, re.Pattern[str]], ...] = (
    ("legacy_runtime_2d", re.compile(r"(?:^|/)(?:runtime_2d|runtime2d|runtime_app)(?:/|[._]|$)", re.IGNORECASE)),
    ("legacy_dascript", re.compile(r"(?:^|/)(?:dascript|das|script_bridge_das|das_context|das_program)(?:/|[._]|$)", re.IGNORECASE)),
    ("legacy_rmlui", re.compile(r"(?:^|/)(?:rmlui|rml|ui_presentation)(?:/|[._]|$)", re.IGNORECASE)),
    ("legacy_spine", re.compile(r"(?:^|/)(?:spine|spine_2d|spine-c|spine-cpp)(?:/|[._]|$)", re.IGNORECASE)),
)

FORBIDDEN_PRIVATE_INCLUDE_PREFIXES: tuple[str, ...] = (
    "engine/",
    "foundation/",
    "rhi/",
    "kernel/",
    "platform/",
    "dev_session/",
    "src/",
    "private/",
    "internal/",
    "detail/",
)

_STD_QUALIFIED_RE = re.compile(r"(?<!\w)(?:::)?std\s*::\s*([A-Za-z_][A-Za-z0-9_]*)")
_USING_NS_STD_RE = re.compile(r"\busing\s+namespace\s+(?:::)?std\b")
_NS_ALIAS_STD_RE = re.compile(r"\bnamespace\s+[A-Za-z_][A-Za-z0-9_]*\s*=\s*(?:::)?std\b")
_INCLUDE_DIRECTIVE_RE = re.compile(r"^\s*#\s*(include|import)\b(.*)$")
_INCLUDE_TARGET_RE = re.compile(r'^\s*(?:<([^>\r\n]+)>|"([^"\r\n]+)")')
_PRAGMA_ONCE_RE = re.compile(r"^\s*#\s*pragma\s+once\b", re.MULTILINE)
_IFNDEF_GUARD_RE = re.compile(
    r"^\s*#\s*(?:ifndef\s+([A-Za-z_][A-Za-z0-9_]*)|if\s+!\s*defined\s*\(?\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)?)",
    re.MULTILINE,
)

_MSVC_ENV_LOCK = threading.Lock()
_MSVC_ENV_CACHE: dict[str, str] | None = None


@dataclass(frozen=True)
class IncludeDirective:
    line: int
    raw_target: str
    is_angled: bool
    is_computed: bool = False
    is_import: bool = False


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
class CompileResult:
    rel_path: str
    mode: str  # "default" | "shipping" | "development"
    passed: bool
    command: tuple[str, ...]
    output: str = ""

    def to_dict(self) -> dict[str, object]:
        return {
            "rel_path": self.rel_path,
            "mode": self.mode,
            "passed": self.passed,
            "command": list(self.command),
            "output": self.output,
        }


@dataclass(frozen=True)
class HeaderHygieneRecord:
    rel_path: str
    root: str
    include_name: str
    guard_kind: str  # "pragma_once" | "ifndef" | "both" | "none"
    includes: tuple[str, ...]

    def to_dict(self) -> dict[str, object]:
        return {
            "rel_path": self.rel_path,
            "root": self.root,
            "include_name": self.include_name,
            "guard_kind": self.guard_kind,
            "includes": list(self.includes),
        }


@dataclass(frozen=True)
class IncludeHygieneReport:
    schema: str
    repo_root: str
    roots_scanned: tuple[str, ...]
    extra_headers: tuple[str, ...]
    headers: tuple[HeaderHygieneRecord, ...]
    compile_mode: str  # "msvc" | "skipped"
    msvc_version: str
    compile_results: tuple[CompileResult, ...]
    findings: tuple[Finding, ...]

    @property
    def passed(self) -> bool:
        return len(self.findings) == 0

    def to_dict(self) -> dict[str, object]:
        by_category: dict[str, int] = {}
        for item in self.findings:
            by_category[item.category] = by_category.get(item.category, 0) + 1
        compiled_passed = sum(1 for r in self.compile_results if r.passed)
        return {
            "schema": self.schema,
            "passed": self.passed,
            "repo_root": self.repo_root,
            "roots_scanned": list(self.roots_scanned),
            "extra_headers": list(self.extra_headers),
            "msvc_check": {
                "mode": self.compile_mode,
                "flags": list(MSVC_COMPILE_FLAGS),
                "version": self.msvc_version,
                "total_units": len(self.compile_results),
                "passed_units": compiled_passed,
                "results": [r.to_dict() for r in self.compile_results],
            },
            "summary": {
                "total_headers": len(self.headers),
                "compiled_units": len(self.compile_results),
                "compiled_passed": compiled_passed,
                "total_findings": len(self.findings),
                "findings_by_category": dict(sorted(by_category.items())),
            },
            "headers": [h.to_dict() for h in self.headers],
            "findings": [f.to_dict() for f in self.findings],
        }

    def to_text(self) -> str:
        compiled_passed = sum(1 for r in self.compile_results if r.passed)
        lines = [
            f"Include Hygiene & Self-Containment Audit ({self.schema})",
            f"  Roots scanned : {len(self.roots_scanned)} (+{len(self.extra_headers)} standalone)",
            f"  Headers       : {len(self.headers)}",
            f"  MSVC /Zs      : {self.compile_mode} ({compiled_passed}/{len(self.compile_results)} units passed)",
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


def _strip_raw_strings(no_comments: str) -> str:
    out: list[str] = []
    i = 0
    n = len(no_comments)
    while i < n:
        raw = _match_raw_string_start(no_comments, i)
        if raw is not None:
            body_start, delim = raw
            closing = f"){delim}\""
            end = no_comments.find(closing, body_start)
            end_pos = n if end == -1 else end + len(closing)
            for c in no_comments[i:end_pos]:
                out.append("\n" if c == "\n" else " ")
            i = end_pos
            continue
        ch = no_comments[i]
        if ch == "'" and _is_cpp_digit_separator(no_comments, i):
            out.append(ch)
            i += 1
            continue
        if ch in ('"', "'"):
            quote = ch
            out.append(ch)
            i += 1
            while i < n:
                c = no_comments[i]
                out.append(c)
                i += 1
                if c == "\\" and i < n:
                    out.append(no_comments[i])
                    i += 1
                elif c == quote:
                    break
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def strip_literals(no_comments: str) -> str:
    """Blank out string/char literals and #include lines while preserving line numbers."""
    no_raw = _strip_raw_strings(no_comments)
    lines = no_raw.splitlines(keepends=True)
    cleaned_lines: list[str] = []
    skip_cont = False
    for line in lines:
        ends_nl = line.endswith("\n")
        body = line[:-1] if ends_nl else line
        has_cont = body.rstrip("\r").endswith("\\")
        if skip_cont:
            cleaned_lines.append("\n" if ends_nl else "")
            skip_cont = has_cont
            continue
        if _INCLUDE_DIRECTIVE_RE.match(body):
            cleaned_lines.append("\n" if ends_nl else "")
            skip_cont = has_cont
            continue
        cleaned_lines.append(line)
    text = "".join(cleaned_lines)

    out: list[str] = []
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        if ch == "'" and _is_cpp_digit_separator(text, i):
            out.append(ch)
            i += 1
            continue
        if ch in ('"', "'"):
            quote = ch
            out.append(" ")
            i += 1
            while i < n:
                c = text[i]
                i += 1
                if c == "\\" and i < n:
                    out.append(" ")
                    out.append("\n" if text[i] == "\n" else " ")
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


def extract_includes(no_comments: str) -> list[IncludeDirective]:
    """Extract all #include/#import directives with exact 1-based starting line numbers."""
    directives: list[IncludeDirective] = []
    lines = _strip_raw_strings(no_comments).splitlines()
    idx = 0
    total = len(lines)
    while idx < total:
        start_line = idx + 1
        combined = lines[idx]
        while combined.rstrip("\r").endswith("\\") and idx + 1 < total:
            combined = combined.rstrip("\r")[:-1] + lines[idx + 1]
            idx += 1
        idx += 1
        m = _INCLUDE_DIRECTIVE_RE.match(combined)
        if not m:
            continue
        is_import = m.group(1) == "import"
        rest = m.group(2)
        tm = _INCLUDE_TARGET_RE.match(rest)
        if tm:
            angled = tm.group(1)
            quoted = tm.group(2)
            if angled is not None:
                directives.append(
                    IncludeDirective(start_line, angled.strip(), is_angled=True, is_import=is_import)
                )
            else:
                directives.append(
                    IncludeDirective(start_line, quoted.strip(), is_angled=False, is_import=is_import)
                )
        else:
            directives.append(
                IncludeDirective(
                    start_line,
                    rest.strip(),
                    is_angled=False,
                    is_computed=True,
                    is_import=is_import,
                )
            )
    return directives


def _line_number_at(text: str, offset: int) -> int:
    return text.count("\n", 0, offset) + 1


def detect_include_guard(no_comments: str) -> str:
    """Detect include guard style: 'both', 'pragma_once', 'ifndef', or 'none'."""
    has_pragma = bool(_PRAGMA_ONCE_RE.search(no_comments))
    has_ifndef = False
    m = _IFNDEF_GUARD_RE.search(no_comments)
    if m:
        macro = m.group(1) or m.group(2)
        if re.search(rf"^\s*#\s*define\s+{re.escape(macro)}\b", no_comments, re.MULTILINE):
            has_ifndef = True
    if has_pragma and has_ifndef:
        return "both"
    if has_pragma:
        return "pragma_once"
    if has_ifndef:
        return "ifndef"
    return "none"


def _check_header_static(
    rel_file: str,
    include_name: str,
    raw_text: str,
) -> tuple[str, list[IncludeDirective], list[Finding]]:
    findings: list[Finding] = []
    no_comments = strip_comments(raw_text)
    guard_kind = detect_include_guard(no_comments)
    if guard_kind == "none":
        findings.append(
            Finding(
                category="include_guard",
                rule="missing_include_guard",
                file=rel_file,
                line=1,
                detail="Public header must declare '#pragma once' or a matched #ifndef/#define include guard",
                evidence=include_name,
            )
        )

    directives = extract_includes(no_comments)
    seen_targets: dict[str, int] = {}
    self_lower = _norm_rel(include_name).lower()
    self_basename = self_lower.rsplit("/", 1)[-1]

    for directive in directives:
        if directive.is_import:
            findings.append(
                Finding(
                    category="platform_include",
                    rule="objc_import_directive",
                    file=rel_file,
                    line=directive.line,
                    detail="Objective-C '#import' directive is forbidden in public headers",
                    evidence=directive.raw_target,
                )
            )
        if directive.is_computed:
            findings.append(
                Finding(
                    category="private_include",
                    rule="computed_include",
                    file=rel_file,
                    line=directive.line,
                    detail="Computed or macro-expanded #include is forbidden in public headers",
                    evidence=directive.raw_target,
                )
            )
            continue

        raw = directive.raw_target
        if "\\" in raw:
            findings.append(
                Finding(
                    category="private_include",
                    rule="backslash_include",
                    file=rel_file,
                    line=directive.line,
                    detail="Backslash path separator in #include is non-portable",
                    evidence=raw,
                )
            )
        norm = raw.replace("\\", "/").strip()
        lower = norm.lower()

        if lower == self_lower or (not directive.is_angled and lower == self_basename):
            findings.append(
                Finding(
                    category="include_hygiene",
                    rule="self_include",
                    file=rel_file,
                    line=directive.line,
                    detail=f"Header includes itself ('{norm}')",
                    evidence=raw,
                )
            )
        elif lower in seen_targets:
            findings.append(
                Finding(
                    category="include_hygiene",
                    rule="duplicate_include",
                    file=rel_file,
                    line=directive.line,
                    detail=f"Duplicate #include '{norm}' (first included at line {seen_targets[lower]})",
                    evidence=raw,
                )
            )
        else:
            seen_targets[lower] = directive.line

        if norm.startswith("/") or re.match(r"^[A-Za-z]:/", norm):
            findings.append(
                Finding(
                    category="private_include",
                    rule="absolute_include_path",
                    file=rel_file,
                    line=directive.line,
                    detail="Absolute path in #include leaks local build environment",
                    evidence=raw,
                )
            )

        parts = [p for p in norm.split("/") if p]
        if ".." in parts:
            findings.append(
                Finding(
                    category="private_include",
                    rule="relative_parent_include",
                    file=rel_file,
                    line=directive.line,
                    detail="Parent traversal (..) in #include escapes public surface",
                    evidence=raw,
                )
            )

        stl_hit = lower in FORBIDDEN_STL_HEADERS or any(
            lower.startswith(p) for p in FORBIDDEN_STL_HEADER_PREFIXES
        )
        if stl_hit:
            findings.append(
                Finding(
                    category="stl_leak",
                    rule="forbidden_stl_header",
                    file=rel_file,
                    line=directive.line,
                    detail=f"ADR-0012 forbids STL header <{norm}> in public headers",
                    evidence=raw,
                )
            )

        plat_hit = (
            lower in FORBIDDEN_PLATFORM_HEADERS
            or any(lower.startswith(p) for p in FORBIDDEN_PLATFORM_HEADER_PREFIXES)
            or bool(re.match(r"^Foundation/NS[A-Za-z0-9_]*\.h$", norm))
        )
        if plat_hit:
            findings.append(
                Finding(
                    category="platform_include",
                    rule="forbidden_platform_header",
                    file=rel_file,
                    line=directive.line,
                    detail=f"Platform OS/backend/SDK header '{norm}' must not leak into public headers",
                    evidence=raw,
                )
            )

        for rule_name, pattern in FORBIDDEN_LEGACY_INCLUDE_PATTERNS:
            if pattern.search(lower):
                findings.append(
                    Finding(
                        category="legacy_include",
                        rule=rule_name,
                        file=rel_file,
                        line=directive.line,
                        detail=f"Legacy subsystem header '{norm}' is forbidden in public headers",
                        evidence=raw,
                    )
                )

        if not stl_hit and not plat_hit:
            for prefix in FORBIDDEN_PRIVATE_INCLUDE_PREFIXES:
                if lower.startswith(prefix) or f"/{prefix}" in lower:
                    findings.append(
                        Finding(
                            category="private_include",
                            rule="forbidden_private_header",
                            file=rel_file,
                            line=directive.line,
                            detail=f"Private/internal header '{norm}' must not be included by public headers",
                            evidence=raw,
                        )
                    )
                    break

    code_only = strip_literals(no_comments)
    for m in _USING_NS_STD_RE.finditer(code_only):
        findings.append(
            Finding(
                category="stl_leak",
                rule="using_namespace_std",
                file=rel_file,
                line=_line_number_at(code_only, m.start()),
                detail="'using namespace std' is forbidden in public headers",
                evidence=m.group(0),
            )
        )
    for m in _NS_ALIAS_STD_RE.finditer(code_only):
        findings.append(
            Finding(
                category="stl_leak",
                rule="namespace_alias_std",
                file=rel_file,
                line=_line_number_at(code_only, m.start()),
                detail="Aliasing namespace 'std' is forbidden in public headers",
                evidence=m.group(0),
            )
        )
    for m in _STD_QUALIFIED_RE.finditer(code_only):
        ident = m.group(1)
        if ident in FORBIDDEN_STL_SYMBOLS:
            findings.append(
                Finding(
                    category="stl_leak",
                    rule="forbidden_stl_symbol",
                    file=rel_file,
                    line=_line_number_at(code_only, m.start()),
                    detail=f"ADR-0012 forbids STL symbol 'std::{ident}' in public headers",
                    evidence=m.group(0),
                )
            )

    return guard_kind, directives, findings


def _check_include_graph(
    headers_by_inc: dict[str, HeaderHygieneRecord],
    edges: dict[str, list[tuple[str, int]]],
) -> list[Finding]:
    findings: list[Finding] = []
    for inc_name, record in sorted(headers_by_inc.items()):
        for target, line in edges.get(inc_name, []):
            tl = target.lower()
            if tl.startswith("nova/"):
                if tl not in headers_by_inc and tl not in KNOWN_GENERATED_PUBLIC_HEADERS:
                    findings.append(
                        Finding(
                            category="private_include",
                            rule="unresolved_public_include",
                            file=record.rel_path,
                            line=line,
                            detail=f"Included public header '<{target}>' was not found in LIB public roots",
                            evidence=target,
                        )
                    )

    color: dict[str, int] = {}
    reported_cycles: set[tuple[str, ...]] = set()

    def dfs(node: str, path: list[str]) -> None:
        color[node] = 1
        for target, line in edges.get(node, []):
            tl = target.lower()
            if tl not in headers_by_inc:
                continue
            state = color.get(tl, 0)
            if state == 1:
                idx = path.index(tl)
                cycle = path[idx:] + [tl]
                canon = tuple(sorted(set(cycle)))
                if canon not in reported_cycles:
                    reported_cycles.add(canon)
                    rec = headers_by_inc[node]
                    findings.append(
                        Finding(
                            category="include_hygiene",
                            rule="public_include_cycle",
                            file=rec.rel_path,
                            line=line,
                            detail="Cyclic #include detected among public headers",
                            evidence=" -> ".join(cycle),
                        )
                    )
            elif state == 0:
                dfs(tl, path + [tl])
        color[node] = 2

    for inc_name in sorted(headers_by_inc):
        if color.get(inc_name, 0) == 0:
            dfs(inc_name, [inc_name])

    return findings


def discover_msvc_env() -> dict[str, str]:
    """Initialize and cache an x64 MSVC toolchain environment via PATH or vswhere + vcvars64.bat."""
    global _MSVC_ENV_CACHE
    with _MSVC_ENV_LOCK:
        if _MSVC_ENV_CACHE is not None:
            return dict(_MSVC_ENV_CACHE)

        if os.name != "nt":
            raise RuntimeError("MSVC standalone compilation requires Windows")

        if shutil.which("cl") and os.environ.get("INCLUDE"):
            _MSVC_ENV_CACHE = dict(os.environ)
            return dict(_MSVC_ENV_CACHE)

        locator = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / (
            "Microsoft Visual Studio/Installer/vswhere.exe"
        )
        if not locator.is_file():
            raise RuntimeError(f"vswhere.exe not found at {locator}")

        vs = subprocess.check_output(
            [
                str(locator),
                "-latest",
                "-products",
                "*",
                "-utf8",
                "-requires",
                "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                "-property",
                "installationPath",
            ],
            encoding="utf-8",
        ).strip()
        vcvars = Path(vs) / "VC/Auxiliary/Build/vcvars64.bat"
        if not vs or not vcvars.is_file():
            raise RuntimeError(f"vcvars64.bat unavailable under {vs!r}")

        env = {
            k: os.environ[k]
            for k in (
                "SYSTEMROOT",
                "COMSPEC",
                "WINDIR",
                "PROGRAMDATA",
                "PROGRAMFILES",
                "PROGRAMFILES(X86)",
                "PROGRAMW6432",
                "PATHEXT",
                "SYSTEMDRIVE",
                "PROCESSOR_ARCHITECTURE",
            )
            if k in os.environ
        }
        system = Path(env["SYSTEMROOT"])
        base_paths = [system / "System32", system, system / "System32/Wbem"]
        with tempfile.TemporaryDirectory(prefix="nova-vcvars-") as vtmp:
            env.update(
                PATH=os.pathsep.join(map(str, base_paths)),
                TEMP=vtmp,
                TMP=vtmp,
                VSLANG="1033",
                VSCMD_SKIP_SENDTELEMETRY="1",
                NOVA_VCVARS=str(vcvars),
            )
            setup = subprocess.check_output(
                f'"{env["COMSPEC"]}" /d /u /c call "%NOVA_VCVARS%" >nul && set',
                env=env,
                encoding="utf-16-le",
            )
        for line in setup.splitlines():
            name, _, value = line.partition("=")
            if name.upper() in {"PATH", "INCLUDE", "LIB", "LIBPATH", "VCTOOLSVERSION", "WINDOWSSDKVERSION"}:
                env[name.upper()] = value
        env.pop("NOVA_VCVARS", None)
        if not env.get("INCLUDE"):
            raise RuntimeError("vcvars64.bat failed to populate INCLUDE")

        _MSVC_ENV_CACHE = env
        return dict(_MSVC_ENV_CACHE)


def _generate_language_header(repo_root: Path, gen_inc_dir: Path) -> bool:
    """Generate a real C99 nova/language.h from sdk/csharp/{abi.json,generate.py} into gen_inc_dir."""
    abi_path = repo_root / "sdk/csharp/abi.json"
    gen_path = repo_root / "sdk/csharp/generate.py"
    if not (abi_path.is_file() and gen_path.is_file()):
        return False
    spec = importlib.util.spec_from_file_location("_nova_include_hygiene_lang_gen", gen_path)
    if spec is None or spec.loader is None:
        return False
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    abi = json.loads(abi_path.read_text(encoding="utf-8"))
    manifest = {
        "haloVersion": 1,
        "haloSignature": "0123456789abcdef",
        "haloDigest": "00" * 32,
        "abiDigest": "00" * 32,
        "buildId": "00" * 32,
    }
    text = mod.c_header(abi, manifest)
    out = gen_inc_dir / "nova/language.h"
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(text, encoding="utf-8", newline="\n")
    return True


def _compile_single_tu(
    cl_exe: str,
    env: dict[str, str],
    repo_root: Path,
    scratch_dir: Path,
    idx: int,
    rel_path: str,
    include_directive: str,
    include_dirs: Sequence[Path],
    extra_defines: Sequence[str],
    mode: str,
) -> CompileResult:
    tu_name = f"check_{idx:03d}_{mode}.cpp"
    tu_path = scratch_dir / tu_name
    # Include the header TWICE to prove include-guard / #pragma once idempotency under real MSVC.
    tu_path.write_text(
        f"#include {include_directive}\n"
        f"#include {include_directive}\n",
        encoding="utf-8",
        newline="\n",
    )
    cmd = [cl_exe, *MSVC_COMPILE_FLAGS]
    display_cmd = ["cl.exe", *MSVC_COMPILE_FLAGS]
    for d in extra_defines:
        cmd.append(f"/D{d}")
        display_cmd.append(f"/D{d}")
    for inc in include_dirs:
        cmd.append(f"/I{inc}")
        try:
            rel_inc = _norm_rel(str(inc.relative_to(repo_root)))
            display_cmd.append(f"/I{rel_inc}")
        except ValueError:
            display_cmd.append(f"/I<scratch>/{inc.name}")
    cmd.append(str(tu_path))
    display_cmd.append(f"<scratch>/{tu_name}")

    run_env = dict(env)
    run_env["TEMP"] = str(scratch_dir)
    run_env["TMP"] = str(scratch_dir)
    proc = subprocess.run(
        cmd,
        cwd=str(scratch_dir),
        env=run_env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=60,
    )
    output = proc.stdout.strip()
    return CompileResult(
        rel_path=rel_path,
        mode=mode,
        passed=(proc.returncode == 0),
        command=tuple(display_cmd),
        output=output,
    )


def audit_include_hygiene(
    repo_root: Path,
    roots: Sequence[str] = PUBLIC_HEADER_ROOTS,
    extra_headers: Sequence[str] = EXTRA_STANDALONE_HEADERS,
    *,
    run_msvc: bool = True,
    require_all_roots: bool = True,
    jobs: int = 8,
) -> IncludeHygieneReport:
    """Run static include hygiene + live MSVC standalone self-containment checks."""
    resolved_root = Path(repo_root).resolve()
    norm_roots = tuple(_norm_rel(r) for r in roots)
    norm_extras = tuple(_norm_rel(e) for e in extra_headers)
    findings: list[Finding] = []
    headers: list[HeaderHygieneRecord] = []
    headers_by_inc: dict[str, HeaderHygieneRecord] = {}
    edges: dict[str, list[tuple[str, int]]] = {}
    compile_targets: list[tuple[str, str, tuple[Path, ...], tuple[tuple[str, tuple[str, ...]], ...]]] = []

    public_inc_dirs: list[Path] = []

    # 1. Discover & statically analyze LIB public header roots
    for root_rel in norm_roots:
        root_dir = resolved_root / root_rel
        if not root_dir.exists() or not root_dir.is_dir():
            if require_all_roots:
                findings.append(
                    Finding(
                        category="include_hygiene",
                        rule="missing_public_root",
                        file=root_rel,
                        line=0,
                        detail=f"Configured LIB public root does not exist: {root_rel}",
                        evidence=root_rel,
                    )
                )
            continue
        public_inc_dirs.append(root_dir)
        discovered = sorted(p for p in root_dir.rglob("*") if p.suffix.lower() in HEADER_EXTENSIONS)
        if not discovered and require_all_roots:
            findings.append(
                Finding(
                    category="include_hygiene",
                    rule="empty_public_root",
                    file=root_rel,
                    line=0,
                    detail=f"Configured LIB public root contains no headers: {root_rel}",
                    evidence=root_rel,
                )
            )
            continue

        for path in discovered:
            rel_file = _norm_rel(str(path.relative_to(resolved_root)))
            if not _is_plain_regular_file(path):
                findings.append(
                    Finding(
                        category="include_hygiene",
                        rule="non_regular_header",
                        file=rel_file,
                        line=0,
                        detail="Symlinked or non-regular file is forbidden in public roots",
                        evidence=rel_file,
                    )
                )
                continue
            include_name = _norm_rel(str(path.relative_to(root_dir)))
            raw_text = path.read_bytes().decode("utf-8")
            guard_kind, directives, static_findings = _check_header_static(rel_file, include_name, raw_text)
            findings.extend(static_findings)

            norm_incs: list[str] = []
            edge_list: list[tuple[str, int]] = []
            for d in directives:
                if not d.is_computed:
                    nt = d.raw_target.replace("\\", "/").strip()
                    norm_incs.append(nt)
                    edge_list.append((nt, d.line))

            rec = HeaderHygieneRecord(
                rel_path=rel_file,
                root=root_rel,
                include_name=include_name,
                guard_kind=guard_kind,
                includes=tuple(norm_incs),
            )
            headers.append(rec)

            inc_key = include_name.lower()
            if inc_key in headers_by_inc:
                existing = headers_by_inc[inc_key]
                findings.append(
                    Finding(
                        category="include_hygiene",
                        rule="duplicate_public_header_path",
                        file=rel_file,
                        line=0,
                        detail=f"Duplicate public include path '{include_name}' collides with '{existing.rel_path}'",
                        evidence=include_name,
                    )
                )
            else:
                headers_by_inc[inc_key] = rec
                edges[inc_key] = edge_list

            compile_targets.append((rel_file, f"<{include_name}>", (), (("default", ()),)))

    # 2. Discover & statically analyze extra standalone headers (e.g. shells/ios/library/host.hpp)
    for extra_rel in norm_extras:
        extra_path = resolved_root / extra_rel
        if not extra_path.exists() or not _is_plain_regular_file(extra_path):
            if require_all_roots:
                findings.append(
                    Finding(
                        category="include_hygiene",
                        rule="missing_standalone_header",
                        file=extra_rel,
                        line=0,
                        detail=f"Configured standalone public header does not exist: {extra_rel}",
                        evidence=extra_rel,
                    )
                )
            continue
        raw_text = extra_path.read_bytes().decode("utf-8")
        include_name = extra_path.name
        guard_kind, directives, static_findings = _check_header_static(extra_rel, include_name, raw_text)
        findings.extend(static_findings)
        norm_incs = [d.raw_target.replace("\\", "/").strip() for d in directives if not d.is_computed]
        headers.append(
            HeaderHygieneRecord(
                rel_path=extra_rel,
                root=_norm_rel(str(extra_path.parent.relative_to(resolved_root))),
                include_name=include_name,
                guard_kind=guard_kind,
                includes=tuple(norm_incs),
            )
        )
        # Verify shells/ios/library/host.hpp compiles cleanly in both shipping and development modes.
        modes: tuple[tuple[str, tuple[str, ...]], ...] = (
            ("shipping", ("NOVA_LIBRARY_DEVELOPMENT=0",)),
            ("development", ("NOVA_LIBRARY_DEVELOPMENT=1",)),
        )
        compile_targets.append((extra_rel, f'"{include_name}"', (extra_path.parent,), modes))

    # 3. Cross-header include graph check
    findings.extend(_check_include_graph(headers_by_inc, edges))

    # 4. Live MSVC standalone /Zs self-containment compilation
    compile_results: list[CompileResult] = []
    compile_mode = "skipped"
    msvc_version = ""

    if run_msvc:
        compile_mode = "msvc"
        try:
            env = discover_msvc_env()
            cl_exe = shutil.which("cl", path=env.get("PATH"))
            if not cl_exe:
                raise RuntimeError("cl.exe not found in initialized MSVC PATH")
            msvc_version = env.get("VCTOOLSVERSION", "unknown")
        except Exception as exc:  # noqa: BLE001
            findings.append(
                Finding(
                    category="msvc_self_containment",
                    rule="msvc_toolchain_unavailable",
                    file=str(resolved_root),
                    line=0,
                    detail=f"Failed to initialize MSVC toolchain for standalone /Zs check: {exc}",
                    evidence=str(exc),
                )
            )
            env = {}
            cl_exe = ""

        if cl_exe:
            with tempfile.TemporaryDirectory(prefix="nova-inc-hygiene-") as tmp:
                scratch = Path(tmp)
                gen_inc = scratch / "generated_include"
                has_gen_lang = _generate_language_header(resolved_root, gen_inc)
                base_inc_dirs = list(public_inc_dirs)
                if has_gen_lang:
                    base_inc_dirs.append(gen_inc)

                work_items: list[tuple[int, str, str, list[Path], tuple[str, ...], str]] = []
                seq = 0
                for rel_path, inc_dir_expr, extra_dirs, modes in compile_targets:
                    inc_dirs = list(base_inc_dirs) + list(extra_dirs)
                    for mode_name, extra_defs in modes:
                        work_items.append((seq, rel_path, inc_dir_expr, inc_dirs, extra_defs, mode_name))
                        seq += 1

                max_workers = max(1, min(jobs, len(work_items) or 1))
                with ThreadPoolExecutor(max_workers=max_workers) as pool:
                    futures = [
                        pool.submit(
                            _compile_single_tu,
                            cl_exe,
                            env,
                            resolved_root,
                            scratch,
                            item_idx,
                            rel_path,
                            inc_expr,
                            inc_dirs,
                            extra_defs,
                            mode_name,
                        )
                        for item_idx, rel_path, inc_expr, inc_dirs, extra_defs, mode_name in work_items
                    ]
                    for fut in futures:
                        res = fut.result()
                        compile_results.append(res)
                        if not res.passed:
                            first_err = next(
                                (ln.strip() for ln in res.output.splitlines() if ln.strip()),
                                "MSVC standalone compilation failed",
                            )
                            findings.append(
                                Finding(
                                    category="msvc_self_containment",
                                    rule="msvc_standalone_compile_failed",
                                    file=res.rel_path,
                                    line=0,
                                    detail=(
                                        f"Header failed standalone MSVC /std:c++20 /W4 /WX /GR- /EHs-c- /Zs "
                                        f"(mode={res.mode}): {first_err}"
                                    ),
                                    evidence=res.output[:500],
                                )
                            )

    sorted_headers = tuple(sorted(headers, key=lambda h: h.rel_path))
    sorted_results = tuple(sorted(compile_results, key=lambda r: (r.rel_path, r.mode)))
    sorted_findings = tuple(
        sorted(findings, key=lambda f: (f.file, f.line, f.category, f.rule, f.evidence))
    )
    return IncludeHygieneReport(
        schema=SCHEMA_VERSION,
        repo_root=_norm_rel(str(resolved_root)),
        roots_scanned=norm_roots,
        extra_headers=norm_extras,
        headers=sorted_headers,
        compile_mode=compile_mode,
        msvc_version=msvc_version,
        compile_results=sorted_results,
        findings=sorted_findings,
    )


def default_repo_root() -> Path:
    return Path(__file__).resolve().parents[3]


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description=(
            "Audit NovaEngine LIB public headers and shells/ios/library/host.hpp for include hygiene "
            "and standalone MSVC /std:c++20 /W4 /WX /GR- /EHs-c- /Zs self-containment."
        )
    )
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=default_repo_root(),
        help="Repository root directory (defaults to auto-detected NovaEngine root).",
    )
    parser.add_argument(
        "--root",
        action="append",
        dest="roots",
        help="Relative public header root to scan (repeatable; defaults to all 9 LIB public roots).",
    )
    parser.add_argument(
        "--extra-header",
        action="append",
        dest="extra_headers",
        help="Relative standalone public header (repeatable; defaults to shells/ios/library/host.hpp).",
    )
    parser.add_argument(
        "--no-extra-headers",
        action="store_true",
        help="Do not include default extra standalone headers.",
    )
    parser.add_argument(
        "--static-only",
        action="store_true",
        help="Run pure-Python static include hygiene only (skip live MSVC /Zs compilation).",
    )
    parser.add_argument(
        "--jobs",
        type=int,
        default=8,
        help="Parallel worker count for MSVC standalone /Zs checks (default: 8).",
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
        "--allow-missing-roots",
        action="store_true",
        help="Do not fail if one of the configured roots is absent or empty.",
    )
    args = parser.parse_args(argv)

    roots: Iterable[str] = args.roots if args.roots else PUBLIC_HEADER_ROOTS
    if args.no_extra_headers:
        extras: tuple[str, ...] = ()
    elif args.extra_headers:
        extras = tuple(args.extra_headers)
    else:
        extras = EXTRA_STANDALONE_HEADERS

    report = audit_include_hygiene(
        args.repo_root,
        tuple(roots),
        extras,
        run_msvc=not args.static_only,
        require_all_roots=not args.allow_missing_roots,
        jobs=max(1, args.jobs),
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
