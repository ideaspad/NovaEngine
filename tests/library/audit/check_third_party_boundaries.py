"""Read-only SPEC-010 ADR-0012 third-party boundary & license hygiene auditor.

Audits five pillars across `third_party/`, declared license/origin metadata, and
all `Nova*` LIB CMake targets, public headers, and bridges:

  1. Offline LIB CMake hygiene: rejects `FetchContent`, `ExternalProject`,
     `file(DOWNLOAD|UPLOAD ...)`, shell/network fetch commands (`curl`, `wget`,
     `Invoke-WebRequest`, `urllib.request`, active URL fetches), and enabling
     global CMake package registries.
  2. Third-party CMake scope isolation: verifies vendor include directories and
     links (`third_party/`, `NOVA_VMA_INCLUDE`, `HOSTFXR_INCLUDE`, `RmlUi`,
     `daScript`, `spine`, etc.) are strictly `PRIVATE` / `SYSTEM PRIVATE`, never
     exposed via `PUBLIC`/`INTERFACE` or installed via `FILE_SET HEADERS`, and
     offline shader tools (`slang`, `spirv-tools`, `spirv-cross`, `glslang`,
     `dxil`) are never linked into runtime LIB targets.
  3. ADR-0012 STL & vendor-type boundary isolation: scans public LIB headers and
     LIB bridges/adapters for forbidden STL container/stream/smart-pointer
     headers and symbols (while allowing ADR-0012 primitives like `<cstdint>`,
     `<type_traits>`, `<utility>`, `<atomic>`, `<new>`), and rejects vendor
     headers or C++ exceptions (`throw`/`try`/`catch`) in public LIB headers.
  4. `third_party/` vendored directory governance: when `third_party/` exists,
     requires every `<pkg>/` subdir to carry license and origin metadata,
     rejects loose source files directly in `third_party/`, and blocks smuggling
     Nova own code (`namespace nova`, `#include <nova/...>`) into `third_party/`.
  5. License & origin metadata integrity: verifies `THIRD_PARTY_NOTICES.md`
     exists with valid local links, strict JSON parsing (no duplicate keys or
     non-finite constants) on `sources.json` / `UPSTREAM.json`, and SHA-256
     integrity of local license copies and pinned third-party fixtures.

Pure Python 3.11+ standard library only; strictly read-only on the scanned repo.
"""
from __future__ import annotations

import argparse
from dataclasses import asdict, dataclass
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import sys
from typing import Any

SCHEMA_VERSION = "nova.library.audit.third_party_boundaries.v1"

LIB_CMAKE_ROOTS: tuple[str, ...] = (
    "cmake/library",
    "engine/library",
    "engine/asset/library",
    "engine/scene/library",
    "engine/rendering/library",
    "engine/scripting/language",
    "engine/extension/package",
    "engine/reflection/package",
    "engine/modules/coreclr",
    "engine/bridges/dev_session",
    "engine/bridges/registration",
    "engine/bridges/resources",
    "engine/bridges/scene",
    "engine/bridges/trace",
    "templates/library",
    "shells/windows_dx12/library",
    "shells/web/library",
    "shells/android/library",
    "shells/ios/library",
)

PUBLIC_LIB_HEADER_ROOTS: tuple[str, ...] = (
    "engine/library/public",
    "engine/asset/library/public",
    "engine/scene/library/public",
    "engine/rendering/library/public",
    "engine/scripting/language/public",
    "engine/extension/public",
    "engine/reflection/public",
    "engine/modules/coreclr/public",
    "engine/bridges/dev_session/public",
    "engine/bridges/registration/public",
    "engine/bridges/resources/public",
    "engine/bridges/scene/public",
    "engine/bridges/trace/public",
    "shells/windows_dx12/library",
    "shells/web/library",
    "shells/android/library",
    "shells/ios/library",
)

LIB_BRIDGE_ROOTS: tuple[str, ...] = (
    "engine/bridges/dev_session",
    "engine/bridges/registration",
    "engine/bridges/resources",
    "engine/bridges/scene",
    "engine/bridges/trace",
    "engine/modules/coreclr/src",
)

_SKIP_DIR_NAMES: frozenset[str] = frozenset({
    ".git",
    "__pycache__",
    ".pytest_cache",
    ".mypy_cache",
    "node_modules",
    "build",
    "out",
})

_CPP_HEADER_EXTS: frozenset[str] = frozenset({".h", ".hpp", ".hh", ".hxx"})
_CPP_SOURCE_EXTS: frozenset[str] = frozenset({".h", ".hpp", ".hh", ".hxx", ".c", ".cc", ".cpp", ".cxx", ".mm"})

# ADR-0012 forbidden STL headers (containers, strings, streams, smart pointers,
# general algorithms/iterators, exceptions, regex, filesystem, chrono, thread/future).
FORBIDDEN_STL_HEADERS: frozenset[str] = frozenset({
    "algorithm",
    "any",
    "array",
    "bitset",
    "chrono",
    "codecvt",
    "deque",
    "exception",
    "filesystem",
    "format",
    "forward_list",
    "fstream",
    "functional",
    "future",
    "iomanip",
    "ios",
    "iosfwd",
    "iostream",
    "istream",
    "iterator",
    "list",
    "locale",
    "map",
    "memory",
    "numeric",
    "optional",
    "ostream",
    "queue",
    "random",
    "ranges",
    "regex",
    "set",
    "span",
    "sstream",
    "stack",
    "stdexcept",
    "streambuf",
    "string",
    "string_view",
    "strstream",
    "thread",
    "tuple",
    "typeinfo",
    "unordered_map",
    "unordered_set",
    "valarray",
    "variant",
    "vector",
})

# ADR-0012 forbidden std:: container/stream/smart-pointer/exception symbols.
_FORBIDDEN_STD_SYMBOL_RE = re.compile(
    r"\bstd::("
    r"vector|string|u8string|u16string|u32string|wstring|basic_string|string_view|basic_string_view|"
    r"map|multimap|unordered_map|unordered_multimap|set|multiset|unordered_set|unordered_multiset|"
    r"list|forward_list|deque|queue|priority_queue|stack|array|span|bitset|valarray|"
    r"unique_ptr|shared_ptr|weak_ptr|make_unique|make_shared|enable_shared_from_this|"
    r"function|bind|optional|variant|any|tuple|pair|"
    r"iostream|istream|ostream|stringstream|istringstream|ostringstream|ifstream|ofstream|fstream|"
    r"cout|cerr|clog|cin|endl|getline|"
    r"exception|runtime_error|logic_error|invalid_argument|out_of_range|bad_alloc|bad_cast|"
    r"regex|smatch|cmatch|regex_match|regex_search|regex_replace|"
    r"filesystem|chrono|thread|jthread|future|promise|async|packaged_task|"
    r"sort|stable_sort|find|find_if|copy|transform|accumulate|for_each"
    r")\b"
)

# Vendor headers forbidden from ever appearing in PUBLIC LIB headers.
_VENDOR_HEADER_RE = re.compile(
    r"(?:^|[/\\])(?:"
    r"third_party[/\\]|"
    r"vk_mem_alloc\.h\b|"
    r"hostfxr\.h\b|"
    r"coreclr_delegates\.h\b|"
    r"nethost\.h\b|"
    r"RmlUi[/\\]|"
    r"daScript[/\\]|"
    r"spine[/\\]|"
    r"slang(?:-[a-z0-9_]+)?\.h\b|"
    r"spirv_cross[/\\]|"
    r"spirv-tools[/\\]|"
    r"glslang[/\\]|"
    r"dxcapi\.h\b"
    r")",
    re.I,
)

# CMake third-party tokens that must NEVER appear in PUBLIC/INTERFACE scope.
_CMAKE_VENDOR_TOKEN_RE = re.compile(
    r"(?:"
    r"third_party|"
    r"NOVA_VMA_INCLUDE|vk_mem_alloc|"
    r"HOSTFXR_INCLUDE|hostfxr|coreclr_delegates|nethost|"
    r"RMLUI|RmlUi|"
    r"DASCRIPT|daScript|libDaScript|"
    r"NOVA_SPINE_VENDOR_DIR|spine_vendor|spine-cpp|"
    r"\bslang\b|spirv[-_]tools|spirv[-_]cross|glslang|\bdxil\b"
    r")",
    re.I,
)

# Offline shader/build tools forbidden from ANY runtime LIB CMake link (even PRIVATE).
_CMAKE_OFFLINE_TOOL_LINK_RE = re.compile(
    r"\b(?:slang|slang-compiler|spirv-tools|SPIRV-Tools|spirv-cross|SPIRV-Cross|glslang|dxil)\b",
    re.I,
)

# Network / remote fetch directives forbidden in LIB CMake files.
_CMAKE_FETCH_CONTENT_RE = re.compile(
    r"\b(?:include\s*\(\s*FetchContent\s*\)|FetchContent_(?:Declare|MakeAvailable|Populate)\s*\()",
    re.I,
)
_CMAKE_EXTERNAL_PROJECT_RE = re.compile(
    r"\b(?:include\s*\(\s*ExternalProject\s*\)|ExternalProject_Add\s*\()",
    re.I,
)
_CMAKE_NETWORK_RE = re.compile(
    r"(?:"
    r"\bfile\s*\(\s*(?:DOWNLOAD|UPLOAD)\b|"
    r"\b(?:curl|wget|Invoke-WebRequest|Invoke-RestMethod|urllib\.request)\b|"
    r"https?://[^\s)\"']+"
    r")",
    re.I,
)
_CMAKE_REGISTRY_ON_RE = re.compile(
    r"\bset\s*\(\s*CMAKE_FIND_USE_(?:SYSTEM_)?PACKAGE_REGISTRY\s+(?:ON|TRUE|1)\b",
    re.I,
)

_CPP_INCLUDE_RE = re.compile(r"^\s*#\s*include\s*([<\"])([^>\"]+)[>\"]")
_CPP_EXCEPTION_RE = re.compile(r"\b(?:throw|catch)\b|\btry\s*\{")
_NOVA_SMUGGLE_RE = re.compile(
    r"\bnamespace\s+nova\b|#\s*include\s*[<\"](?:nova/|\.\./.*engine/)",
)

_LINK_RE = re.compile(r"(?<!\!)\[[^\]]*\]\(([^)]+)\)")
_LICENSE_FILE_NAMES: frozenset[str] = frozenset({
    "license",
    "license.txt",
    "license.md",
    "copying",
    "copying.txt",
    "copying.md",
    "notice",
    "notice.txt",
})
_ORIGIN_FILE_NAMES: frozenset[str] = frozenset({
    "upstream.json",
    "sources.json",
    "origin.json",
    "metadata.json",
    "baseline.lock.json",
    "migration.md",
})


class ThirdPartyBoundaryError(ValueError):
    """Raised on invalid CLI arguments or invalid repository root."""


@dataclass(frozen=True)
class Finding:
    code: str
    pillar: str
    path: str
    line: int
    detail: str


def _is_symlink_or_reparse(path: Path) -> bool:
    st = path.lstat()
    if stat.S_ISLNK(st.st_mode):
        return True
    attrs = getattr(st, "st_file_attributes", 0)
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    return bool(reparse_flag and (attrs & reparse_flag))


def _is_within_root(target: Path, root: Path) -> bool:
    try:
        target.resolve().relative_to(root.resolve())
        return True
    except ValueError:
        return False


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _text_sha256_matches(path: Path, expected_hex: str) -> tuple[bool, str]:
    """Check raw or LF-normalized SHA-256 for text license files (Windows autocrlf safe)."""
    raw = path.read_bytes()
    raw_hex = _sha256_bytes(raw)
    if raw_hex == expected_hex:
        return True, raw_hex
    lf_hex = _sha256_bytes(raw.replace(b"\r\n", b"\n"))
    if lf_hex == expected_hex:
        return True, lf_hex
    return False, raw_hex


def _load_strict_json(path: Path) -> tuple[dict[str, Any] | None, str | None]:
    """Load JSON rejecting duplicate keys and non-finite numeric constants."""
    def _unique(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
        obj: dict[str, Any] = {}
        for k, v in pairs:
            if k in obj:
                raise ValueError(f"duplicate JSON key: {k!r}")
            obj[k] = v
        return obj

    def _reject_const(tok: str) -> Any:
        raise ValueError(f"non-finite JSON constant: {tok}")

    try:
        parsed = json.loads(
            path.read_text(encoding="utf-8"),
            object_pairs_hook=_unique,
            parse_constant=_reject_const,
        )
    except (UnicodeDecodeError, ValueError, json.JSONDecodeError) as exc:
        return None, str(exc)
    if not isinstance(parsed, dict):
        return None, "top-level JSON value must be an object"
    return parsed, None


def _strip_cpp_comments_and_strings(text: str) -> list[str]:
    """Replace C/C++ comments and string literals with spaces while preserving line numbers."""
    out: list[str] = []
    i = 0
    n = len(text)
    in_block = False
    in_line = False
    in_str = False
    in_char = False

    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""

        if in_line:
            if ch == "\n":
                in_line = False
                out.append("\n")
            else:
                out.append(" ")
            i += 1
            continue

        if in_block:
            if ch == "*" and nxt == "/":
                in_block = False
                out.append("  ")
                i += 2
            elif ch == "\n":
                out.append("\n")
                i += 1
            else:
                out.append(" ")
                i += 1
            continue

        if in_str:
            if ch == "\\" and i + 1 < n:
                out.append("  " if nxt != "\n" else " \n")
                i += 2
            elif ch == '"':
                in_str = False
                out.append(" ")
                i += 1
            elif ch == "\n":
                in_str = False
                out.append("\n")
                i += 1
            else:
                out.append(" ")
                i += 1
            continue

        if in_char:
            if ch == "\\" and i + 1 < n:
                out.append("  " if nxt != "\n" else " \n")
                i += 2
            elif ch == "'":
                in_char = False
                out.append(" ")
                i += 1
            elif ch == "\n":
                in_char = False
                out.append("\n")
                i += 1
            else:
                out.append(" ")
                i += 1
            continue

        if ch == "/" and nxt == "/":
            in_line = True
            out.append("  ")
            i += 2
            continue
        if ch == "/" and nxt == "*":
            in_block = True
            out.append("  ")
            i += 2
            continue
        if ch == '"':
            in_str = True
            out.append(" ")
            i += 1
            continue
        if ch == "'":
            in_char = True
            out.append(" ")
            i += 1
            continue

        out.append(ch)
        i += 1

    return "".join(out).splitlines()


def _strip_cmake_comments(text: str) -> str:
    """Strip CMake `#` line comments outside quotes while preserving line numbers."""
    out_lines: list[str] = []
    for raw in text.splitlines():
        in_quote = False
        buf: list[str] = []
        i = 0
        while i < len(raw):
            ch = raw[i]
            if ch == "\\" and in_quote and i + 1 < len(raw):
                buf.append(ch)
                buf.append(raw[i + 1])
                i += 2
                continue
            if ch == '"':
                in_quote = not in_quote
                buf.append(ch)
                i += 1
                continue
            if ch == "#" and not in_quote:
                break
            buf.append(ch)
            i += 1
        out_lines.append("".join(buf))
    return "\n".join(out_lines)


def _iter_cmake_commands(cleaned_text: str) -> list[tuple[str, int, str]]:
    """Extract (command_name_lower, start_line, arg_body) tuples from comment-stripped CMake."""
    commands: list[tuple[str, int, str]] = []
    cmd_start_re = re.compile(r"\b([A-Za-z_][A-Za-z0-9_]*)\s*\(")
    pos = 0
    n = len(cleaned_text)

    while pos < n:
        m = cmd_start_re.search(cleaned_text, pos)
        if not m:
            break
        name = m.group(1).lower()
        start_line = cleaned_text.count("\n", 0, m.start()) + 1
        i = m.end()
        depth = 1
        in_quote = False
        while i < n and depth > 0:
            ch = cleaned_text[i]
            if ch == "\\" and in_quote and i + 1 < n:
                i += 2
                continue
            if ch == '"':
                in_quote = not in_quote
            elif not in_quote:
                if ch == "(":
                    depth += 1
                elif ch == ")":
                    depth -= 1
            i += 1
        body = cleaned_text[m.end() : i - 1]
        commands.append((name, start_line, body))
        pos = i

    return commands


def _split_cmake_scoped_args(body: str) -> dict[str, list[str]]:
    """Partition CMake target_* arguments into PUBLIC / INTERFACE / PRIVATE / UNSCOPED buckets."""
    tokens = re.findall(r'"[^"]*"|[^\s]+', body)
    buckets: dict[str, list[str]] = {
        "PUBLIC": [],
        "INTERFACE": [],
        "PRIVATE": [],
        "UNSCOPED": [],
    }
    scope = "UNSCOPED"
    for tok in tokens[1:]:  # skip target name
        upper = tok.upper()
        if upper in ("PUBLIC", "INTERFACE", "PRIVATE"):
            scope = upper
            continue
        if upper in ("SYSTEM", "BEFORE", "AFTER", "FILE_SET", "HEADERS", "BASE_DIRS", "FILES", "TYPE"):
            continue
        buckets[scope].append(tok.strip('"'))
    return buckets


def _collect_files(
    repo_root: Path,
    roots: tuple[str, ...],
    predicate: Any,
) -> tuple[list[tuple[str, Path]], list[str]]:
    """Deterministically collect non-symlink files matching predicate under given relative roots."""
    seen: dict[str, Path] = {}
    skipped_symlinks: list[str] = []

    for rel_root in roots:
        base = repo_root / rel_root
        if not base.exists():
            continue
        if _is_symlink_or_reparse(base):
            skipped_symlinks.append(rel_root)
            continue
        if base.is_file():
            if predicate(base):
                seen[base.relative_to(repo_root).as_posix()] = base
            continue
        for dirpath, dirnames, filenames in os.walk(base, followlinks=False):
            current = Path(dirpath)
            kept: list[str] = []
            for dname in sorted(dirnames):
                if dname in _SKIP_DIR_NAMES:
                    continue
                child = current / dname
                if _is_symlink_or_reparse(child):
                    skipped_symlinks.append(child.relative_to(repo_root).as_posix())
                    continue
                kept.append(dname)
            dirnames[:] = kept
            for fname in sorted(filenames):
                fpath = current / fname
                rel = fpath.relative_to(repo_root).as_posix()
                if _is_symlink_or_reparse(fpath):
                    skipped_symlinks.append(rel)
                    continue
                if fpath.is_file() and predicate(fpath):
                    seen[rel] = fpath

    return sorted(seen.items(), key=lambda kv: kv[0]), sorted(set(skipped_symlinks))


def _audit_lib_cmake(
    repo_root: Path,
    findings: list[Finding],
    counters: dict[str, int],
    skipped_symlinks: list[str],
) -> None:
    """Pillars 1 & 2: Offline fetch prohibition + CMake third-party scope isolation."""
    def _is_cmake(p: Path) -> bool:
        return p.name == "CMakeLists.txt" or p.name.endswith(".cmake") or p.name.endswith(".cmake.in")

    cmake_files, symlinks = _collect_files(repo_root, LIB_CMAKE_ROOTS, _is_cmake)
    skipped_symlinks.extend(symlinks)
    counters["lib_cmake_files_scanned"] = len(cmake_files)

    for rel, fpath in cmake_files:
        raw_text = fpath.read_text(encoding="utf-8", errors="replace")
        cleaned = _strip_cmake_comments(raw_text)

        # Pillar 1: Line-level remote fetch / FetchContent / registry checks.
        for line_no, line in enumerate(cleaned.splitlines(), start=1):
            if not line.strip():
                continue
            if _CMAKE_FETCH_CONTENT_RE.search(line):
                findings.append(
                    Finding(
                        code="forbidden_fetch_content",
                        pillar="offline_cmake",
                        path=rel,
                        line=line_no,
                        detail=f"FetchContent is forbidden in offline LIB builds: {line.strip()[:120]}",
                    )
                )
            if _CMAKE_EXTERNAL_PROJECT_RE.search(line):
                findings.append(
                    Finding(
                        code="forbidden_external_project",
                        pillar="offline_cmake",
                        path=rel,
                        line=line_no,
                        detail=f"ExternalProject is forbidden in offline LIB builds: {line.strip()[:120]}",
                    )
                )
            if _CMAKE_NETWORK_RE.search(line):
                findings.append(
                    Finding(
                        code="forbidden_network_download",
                        pillar="offline_cmake",
                        path=rel,
                        line=line_no,
                        detail=f"Network download/fetch command forbidden in LIB builds: {line.strip()[:120]}",
                    )
                )
            if _CMAKE_REGISTRY_ON_RE.search(line):
                findings.append(
                    Finding(
                        code="forbidden_package_registry",
                        pillar="offline_cmake",
                        path=rel,
                        line=line_no,
                        detail="Implicit CMake package registry must not be enabled in LIB packages",
                    )
                )

        # Pillar 2: Command-level scope isolation checks.
        for cmd, start_line, body in _iter_cmake_commands(cleaned):
            if cmd == "target_include_directories":
                counters["cmake_scope_directives_checked"] += 1
                scoped = _split_cmake_scoped_args(body)
                for pub_scope in ("PUBLIC", "INTERFACE"):
                    for tok in scoped[pub_scope]:
                        if _CMAKE_VENDOR_TOKEN_RE.search(tok):
                            findings.append(
                                Finding(
                                    code="public_third_party_include",
                                    pillar="cmake_isolation",
                                    path=rel,
                                    line=start_line,
                                    detail=(
                                        f"Third-party include {tok!r} exposed in {pub_scope} scope; "
                                        f"must be strictly PRIVATE / SYSTEM PRIVATE"
                                    ),
                                )
                            )
            elif cmd == "target_link_libraries":
                counters["cmake_scope_directives_checked"] += 1
                scoped = _split_cmake_scoped_args(body)
                for pub_scope in ("PUBLIC", "INTERFACE"):
                    for tok in scoped[pub_scope]:
                        if _CMAKE_VENDOR_TOKEN_RE.search(tok):
                            findings.append(
                                Finding(
                                    code="public_third_party_link",
                                    pillar="cmake_isolation",
                                    path=rel,
                                    line=start_line,
                                    detail=(
                                        f"Third-party dependency {tok!r} linked in {pub_scope} scope; "
                                        f"must be isolated behind PRIVATE implementation"
                                    ),
                                )
                            )
                for scope_name, toks in scoped.items():
                    for tok in toks:
                        if _CMAKE_OFFLINE_TOOL_LINK_RE.search(tok):
                            findings.append(
                                Finding(
                                    code="forbidden_offline_tool_link",
                                    pillar="cmake_isolation",
                                    path=rel,
                                    line=start_line,
                                    detail=(
                                        f"Offline shader/build tool {tok!r} linked ({scope_name}) "
                                        f"into runtime LIB target (forbidden by THIRD_PARTY_NOTICES.md §9.3)"
                                    ),
                                )
                            )
            elif cmd in ("target_sources", "install"):
                if "FILE_SET" in body and "HEADERS" in body or cmd == "install" and "FILES" in body:
                    counters["cmake_scope_directives_checked"] += 1
                    for tok in re.findall(r'"[^"]*"|[^\s]+', body):
                        cleaned_tok = tok.strip('"')
                        if _VENDOR_HEADER_RE.search(cleaned_tok):
                            findings.append(
                                Finding(
                                    code="public_installed_third_party_header",
                                    pillar="cmake_isolation",
                                    path=rel,
                                    line=start_line,
                                    detail=(
                                        f"Third-party header {cleaned_tok!r} must not be installed "
                                        f"or exported via public header set"
                                    ),
                                )
                            )


def _audit_cpp_boundaries(
    repo_root: Path,
    findings: list[Finding],
    counters: dict[str, int],
    skipped_symlinks: list[str],
) -> None:
    """Pillar 3: ADR-0012 zero STL & vendor-type leakage in public LIB headers & bridges."""
    pub_headers, symlinks1 = _collect_files(
        repo_root,
        PUBLIC_LIB_HEADER_ROOTS,
        lambda p: p.suffix.lower() in _CPP_HEADER_EXTS,
    )
    bridge_files, symlinks2 = _collect_files(
        repo_root,
        LIB_BRIDGE_ROOTS,
        lambda p: p.suffix.lower() in _CPP_SOURCE_EXTS,
    )
    skipped_symlinks.extend(symlinks1)
    skipped_symlinks.extend(symlinks2)

    public_set = {rel for rel, _ in pub_headers}
    combined: dict[str, Path] = dict(pub_headers)
    for rel, fp in bridge_files:
        combined.setdefault(rel, fp)

    counters["public_headers_scanned"] = len(pub_headers)
    counters["bridge_files_scanned"] = len([r for r, _ in bridge_files if r not in public_set])

    for rel, fpath in sorted(combined.items()):
        is_public = rel in public_set
        raw_text = fpath.read_text(encoding="utf-8", errors="replace")
        raw_lines = raw_text.splitlines()
        code_lines = _strip_cpp_comments_and_strings(raw_text)

        # 1. Inspect #include directives on raw lines (so `<...>` / `"..."` aren't stripped).
        for line_no, raw_line in enumerate(raw_lines, start=1):
            stripped = raw_line.strip()
            if stripped.startswith("//") or stripped.startswith("/*") or stripped.startswith("*"):
                continue
            m = _CPP_INCLUDE_RE.match(raw_line)
            if not m:
                continue
            delim, target = m.group(1), m.group(2).strip()
            header_name = target.lower()
            if delim == "<" and header_name in FORBIDDEN_STL_HEADERS:
                findings.append(
                    Finding(
                        code="forbidden_stl_header",
                        pillar="adr0012_cpp",
                        path=rel,
                        line=line_no,
                        detail=f"ADR-0012 forbids STL header <{target}> in own LIB {'public header' if is_public else 'bridge'}",
                    )
                )
            if is_public and _VENDOR_HEADER_RE.search(target):
                findings.append(
                    Finding(
                        code="public_vendor_header_leak",
                        pillar="adr0012_cpp",
                        path=rel,
                        line=line_no,
                        detail=f"Public LIB header must not include third-party vendor header {delim}{target}>",
                    )
                )

        # 2. Inspect comment/string-stripped code lines for forbidden std:: symbols & exceptions.
        for line_no, code_line in enumerate(code_lines, start=1):
            if not code_line.strip():
                continue
            for sm in _FORBIDDEN_STD_SYMBOL_RE.finditer(code_line):
                findings.append(
                    Finding(
                        code="forbidden_stl_symbol",
                        pillar="adr0012_cpp",
                        path=rel,
                        line=line_no,
                        detail=f"ADR-0012 forbids STL symbol std::{sm.group(1)} in own LIB {'public header' if is_public else 'bridge'}",
                    )
                )
            if is_public and _CPP_EXCEPTION_RE.search(code_line):
                findings.append(
                    Finding(
                        code="public_exception_leak",
                        pillar="adr0012_cpp",
                        path=rel,
                        line=line_no,
                        detail="Public LIB header must not use C++ exceptions (throw/try/catch)",
                    )
                )


def _audit_third_party_dir(
    repo_root: Path,
    notices_text: str,
    findings: list[Finding],
    counters: dict[str, int],
    skipped_symlinks: list[str],
) -> None:
    """Pillar 4: Audit vendored `third_party/` directory if present."""
    tp_root = repo_root / "third_party"
    if not tp_root.exists():
        counters["third_party_packages_scanned"] = 0
        return
    if _is_symlink_or_reparse(tp_root):
        skipped_symlinks.append("third_party")
        counters["third_party_packages_scanned"] = 0
        return

    notices_lower = notices_text.lower()
    pkg_count = 0

    for entry in sorted(tp_root.iterdir(), key=lambda p: p.name):
        rel = entry.relative_to(repo_root).as_posix()
        if _is_symlink_or_reparse(entry):
            skipped_symlinks.append(rel)
            continue
        if entry.is_file():
            if entry.suffix.lower() in _CPP_SOURCE_EXTS:
                findings.append(
                    Finding(
                        code="third_party_loose_source_file",
                        pillar="third_party_dir",
                        path=rel,
                        line=1,
                        detail="Vendored source files must live under third_party/<package>/, not directly in third_party/",
                    )
                )
            continue
        if not entry.is_dir() or entry.name in _SKIP_DIR_NAMES:
            continue

        pkg_count += 1
        top_names = {p.name.lower() for p in entry.iterdir() if p.is_file() and not _is_symlink_or_reparse(p)}
        has_license = any(
            name in _LICENSE_FILE_NAMES or name.startswith("license") or name.startswith("copying")
            for name in top_names
        )
        if not has_license:
            findings.append(
                Finding(
                    code="third_party_missing_license",
                    pillar="third_party_dir",
                    path=rel,
                    line=1,
                    detail=f"Vendored package third_party/{entry.name}/ is missing a LICENSE/COPYING file",
                )
            )

        has_origin_file = any(name in _ORIGIN_FILE_NAMES for name in top_names)
        mentioned_in_notices = entry.name.lower() in notices_lower
        if not has_origin_file and not mentioned_in_notices:
            findings.append(
                Finding(
                    code="third_party_missing_origin",
                    pillar="third_party_dir",
                    path=rel,
                    line=1,
                    detail=(
                        f"Vendored package third_party/{entry.name}/ lacks UPSTREAM.json/sources.json "
                        f"and is not declared in THIRD_PARTY_NOTICES.md"
                    ),
                )
            )

        # Check for Nova own source files smuggled into third_party/<pkg>/ to evade ADR-0012.
        for dirpath, dirnames, filenames in os.walk(entry, followlinks=False):
            dirnames[:] = sorted(d for d in dirnames if d not in _SKIP_DIR_NAMES)
            current = Path(dirpath)
            for fname in sorted(filenames):
                fpath = current / fname
                if fpath.suffix.lower() not in _CPP_SOURCE_EXTS or _is_symlink_or_reparse(fpath):
                    continue
                frel = fpath.relative_to(repo_root).as_posix()
                raw = fpath.read_text(encoding="utf-8", errors="replace")
                for ln_no, ln in enumerate(raw.splitlines(), start=1):
                    if _NOVA_SMUGGLE_RE.search(ln):
                        findings.append(
                            Finding(
                                code="third_party_nova_file_smuggling",
                                pillar="third_party_dir",
                                path=frel,
                                line=ln_no,
                                detail=(
                                    "Own NovaEngine namespace/header detected inside third_party/ "
                                    "(docs/third-party.md §1 forbids smuggling own code into exempt dir)"
                                ),
                            )
                        )
                        break

    counters["third_party_packages_scanned"] = pkg_count


def _audit_license_and_origin_metadata(
    repo_root: Path,
    findings: list[Finding],
    counters: dict[str, int],
) -> str:
    """Pillar 5: Audit THIRD_PARTY_NOTICES.md and declared upstream license/origin manifests."""
    notices_path = repo_root / "THIRD_PARTY_NOTICES.md"
    notices_text = ""
    if not notices_path.is_file() or _is_symlink_or_reparse(notices_path):
        findings.append(
            Finding(
                code="missing_third_party_notices",
                pillar="license_metadata",
                path="THIRD_PARTY_NOTICES.md",
                line=1,
                detail="Repository root THIRD_PARTY_NOTICES.md is missing",
            )
        )
    else:
        notices_text = notices_path.read_text(encoding="utf-8", errors="replace")
        if not notices_text.strip():
            findings.append(
                Finding(
                    code="missing_third_party_notices",
                    pillar="license_metadata",
                    path="THIRD_PARTY_NOTICES.md",
                    line=1,
                    detail="THIRD_PARTY_NOTICES.md is empty",
                )
            )
        else:
            counters["metadata_files_checked"] += 1
            for line_no, line in enumerate(notices_text.splitlines(), start=1):
                for m in _LINK_RE.finditer(line):
                    raw_target = m.group(1).strip()
                    if not raw_target or raw_target.startswith(("http://", "https://", "mailto:")):
                        continue
                    path_part = raw_target.partition("#")[0]
                    if not path_part:
                        continue
                    counters["notices_links_checked"] += 1
                    resolved = (notices_path.parent / path_part).resolve()
                    if not _is_within_root(resolved, repo_root) or not resolved.exists():
                        findings.append(
                            Finding(
                                code="notices_broken_local_link",
                                pillar="license_metadata",
                                path="THIRD_PARTY_NOTICES.md",
                                line=line_no,
                                detail=f"THIRD_PARTY_NOTICES.md link target does not exist: {raw_target}",
                            )
                        )

    # 1. Verify engine/foundation/upstream/sources.json + LICENSE-Godot.txt
    godot_sources = repo_root / "engine" / "foundation" / "upstream" / "sources.json"
    if godot_sources.is_file() and not _is_symlink_or_reparse(godot_sources):
        counters["metadata_files_checked"] += 1
        data, err = _load_strict_json(godot_sources)
        if err is not None or data is None:
            findings.append(
                Finding(
                    code="invalid_origin_metadata_json",
                    pillar="license_metadata",
                    path="engine/foundation/upstream/sources.json",
                    line=1,
                    detail=f"Invalid upstream metadata JSON: {err}",
                )
            )
        else:
            godot = data.get("godot")
            if not isinstance(godot, dict) or not godot.get("commit"):
                findings.append(
                    Finding(
                        code="incomplete_origin_metadata",
                        pillar="license_metadata",
                        path="engine/foundation/upstream/sources.json",
                        line=1,
                        detail="engine/foundation/upstream/sources.json missing godot.commit",
                    )
                )
            else:
                expected_lic = (godot.get("sha256") or {}).get("LICENSE.txt")
                lic_file = repo_root / "engine" / "foundation" / "upstream" / "LICENSE-Godot.txt"
                if expected_lic:
                    counters["license_digests_checked"] += 1
                    if not lic_file.is_file() or _is_symlink_or_reparse(lic_file):
                        findings.append(
                            Finding(
                                code="missing_license_copy",
                                pillar="license_metadata",
                                path="engine/foundation/upstream/LICENSE-Godot.txt",
                                line=1,
                                detail="Declared local Godot license copy is missing",
                            )
                        )
                    else:
                        ok, actual = _text_sha256_matches(lic_file, str(expected_lic))
                        if not ok:
                            findings.append(
                                Finding(
                                    code="license_sha256_mismatch",
                                    pillar="license_metadata",
                                    path="engine/foundation/upstream/LICENSE-Godot.txt",
                                    line=1,
                                    detail=(
                                        f"LICENSE-Godot.txt SHA-256 mismatch: expected {expected_lic}, "
                                        f"got {actual}"
                                    ),
                                )
                            )

    # 2. Verify tests/fixtures/pixijs/UPSTREAM.json + LICENSE + fixture bytes
    pixi_upstream = repo_root / "tests" / "fixtures" / "pixijs" / "UPSTREAM.json"
    if pixi_upstream.is_file() and not _is_symlink_or_reparse(pixi_upstream):
        counters["metadata_files_checked"] += 1
        data, err = _load_strict_json(pixi_upstream)
        if err is not None or data is None:
            findings.append(
                Finding(
                    code="invalid_origin_metadata_json",
                    pillar="license_metadata",
                    path="tests/fixtures/pixijs/UPSTREAM.json",
                    line=1,
                    detail=f"Invalid upstream metadata JSON: {err}",
                )
            )
        else:
            for item in data.get("upstreams", []):
                if not isinstance(item, dict):
                    continue
                lic_rel = item.get("licenseFile")
                lic_sha = item.get("licenseSha256")
                if not item.get("repo") or not item.get("commit") or not item.get("license"):
                    findings.append(
                        Finding(
                            code="incomplete_origin_metadata",
                            pillar="license_metadata",
                            path="tests/fixtures/pixijs/UPSTREAM.json",
                            line=1,
                            detail="Upstream entry missing required repo/commit/license fields",
                        )
                    )
                if isinstance(lic_rel, str) and isinstance(lic_sha, str):
                    counters["license_digests_checked"] += 1
                    lic_path = repo_root / lic_rel
                    if not lic_path.is_file() or _is_symlink_or_reparse(lic_path):
                        findings.append(
                            Finding(
                                code="missing_license_copy",
                                pillar="license_metadata",
                                path=lic_rel,
                                line=1,
                                detail=f"Declared license copy missing: {lic_rel}",
                            )
                        )
                    else:
                        ok, actual = _text_sha256_matches(lic_path, lic_sha)
                        if not ok:
                            findings.append(
                                Finding(
                                    code="license_sha256_mismatch",
                                    pillar="license_metadata",
                                    path=lic_rel,
                                    line=1,
                                    detail=f"{lic_rel} SHA-256 mismatch: expected {lic_sha}, got {actual}",
                                )
                            )
            for fentry in data.get("files", []):
                if not isinstance(fentry, dict):
                    continue
                rel_p = fentry.get("repoPath")
                exp_sha = fentry.get("sha256")
                exp_bytes = fentry.get("bytes")
                if isinstance(rel_p, str) and isinstance(exp_sha, str):
                    counters["license_digests_checked"] += 1
                    fpath = repo_root / rel_p
                    if not fpath.is_file() or _is_symlink_or_reparse(fpath):
                        findings.append(
                            Finding(
                                code="missing_pinned_fixture",
                                pillar="license_metadata",
                                path=rel_p,
                                line=1,
                                detail=f"Pinned third-party fixture missing: {rel_p}",
                            )
                        )
                    else:
                        raw = fpath.read_bytes()
                        actual_sha = _sha256_bytes(raw)
                        if actual_sha != exp_sha or (isinstance(exp_bytes, int) and len(raw) != exp_bytes):
                            findings.append(
                                Finding(
                                    code="fixture_sha256_mismatch",
                                    pillar="license_metadata",
                                    path=rel_p,
                                    line=1,
                                    detail=(
                                        f"Pinned fixture {rel_p} mismatch: expected sha256={exp_sha} "
                                        f"bytes={exp_bytes}, got sha256={actual_sha} bytes={len(raw)}"
                                    ),
                                )
                            )

    return notices_text


def scan_third_party_boundaries(repo_root: Path) -> dict[str, Any]:
    """Run all five third-party boundary & license hygiene pillars (read-only)."""
    root = Path(repo_root).resolve()
    if not root.exists() or not root.is_dir():
        raise ThirdPartyBoundaryError(f"repository root does not exist or is not a directory: {repo_root}")

    findings: list[Finding] = []
    skipped_symlinks: list[str] = []
    counters: dict[str, int] = {
        "lib_cmake_files_scanned": 0,
        "cmake_scope_directives_checked": 0,
        "public_headers_scanned": 0,
        "bridge_files_scanned": 0,
        "third_party_packages_scanned": 0,
        "metadata_files_checked": 0,
        "notices_links_checked": 0,
        "license_digests_checked": 0,
    }

    _audit_lib_cmake(root, findings, counters, skipped_symlinks)
    _audit_cpp_boundaries(root, findings, counters, skipped_symlinks)
    notices_text = _audit_license_and_origin_metadata(root, findings, counters)
    _audit_third_party_dir(root, notices_text, findings, counters, skipped_symlinks)

    unique_findings = sorted(
        set(findings), key=lambda f: (f.pillar, f.path, f.line, f.code, f.detail)
    )
    by_code: dict[str, int] = {}
    by_pillar: dict[str, int] = {}
    for f in unique_findings:
        by_code[f.code] = by_code.get(f.code, 0) + 1
        by_pillar[f.pillar] = by_pillar.get(f.pillar, 0) + 1

    payload: dict[str, Any] = {
        "schema": SCHEMA_VERSION,
        "third_party_dir_present": (root / "third_party").is_dir() and not _is_symlink_or_reparse(root / "third_party"),
        "skipped_symlinks": sorted(set(skipped_symlinks)),
        "summary": {
            **counters,
            "finding_count": len(unique_findings),
            "finding_counts_by_code": dict(sorted(by_code.items())),
            "finding_counts_by_pillar": dict(sorted(by_pillar.items())),
            "ok": len(unique_findings) == 0,
        },
        "findings": [asdict(f) for f in unique_findings],
    }
    canonical = json.dumps(
        payload, sort_keys=True, separators=(",", ":"), ensure_ascii=False
    ).encode("utf-8")
    payload["report_sha256"] = hashlib.sha256(canonical).hexdigest()
    return payload


def format_json(report: dict[str, Any]) -> str:
    return json.dumps(report, indent=2, sort_keys=True, ensure_ascii=False) + "\n"


def format_markdown(report: dict[str, Any]) -> str:
    s = report["summary"]
    lines = [
        "# SPEC-010 ADR-0012 Third-Party Boundary & License Hygiene Audit",
        "",
        f"- **Schema**: `{report['schema']}`",
        f"- **Report SHA-256**: `{report['report_sha256']}`",
        f"- **Status**: `{'PASS' if s['ok'] else 'FAIL'}` ({s['finding_count']} finding(s))",
        f"- **LIB CMake Files Scanned**: {s['lib_cmake_files_scanned']} "
        f"(scope directives checked: {s['cmake_scope_directives_checked']})",
        f"- **ADR-0012 C++ Scanned**: {s['public_headers_scanned']} public header(s), "
        f"{s['bridge_files_scanned']} bridge/adapter file(s)",
        f"- **Vendored `third_party/` Packages**: {s['third_party_packages_scanned']}",
        f"- **License/Origin Metadata**: {s['metadata_files_checked']} file(s), "
        f"{s['notices_links_checked']} notice link(s), {s['license_digests_checked']} digest(s)",
        "",
        "## Findings",
        "",
    ]
    if not report["findings"]:
        lines.append("- None (zero remote fetches, zero public vendor/STL leaks, all license & origin metadata verified).")
    else:
        lines.extend([
            "| Pillar | Path | Line | Code | Detail |",
            "| --- | --- | ---: | --- | --- |",
        ])
        for item in report["findings"]:
            detail = item["detail"].replace("|", "\\|")
            lines.append(
                f"| `{item['pillar']}` | `{item['path']}` | {item['line']} | `{item['code']}` | {detail} |"
            )
    lines.append("")
    return "\n".join(lines)


def format_summary(report: dict[str, Any]) -> str:
    s = report["summary"]
    status = "PASS" if s["ok"] else "FAIL"
    return (
        f"status={status} schema={report['schema']} sha256={report['report_sha256'][:16]} "
        f"cmake={s['lib_cmake_files_scanned']} scopes={s['cmake_scope_directives_checked']} "
        f"pub_hdrs={s['public_headers_scanned']} bridges={s['bridge_files_scanned']} "
        f"tp_pkgs={s['third_party_packages_scanned']} notices_links={s['notices_links_checked']} "
        f"digests={s['license_digests_checked']} findings={s['finding_count']}\n"
    )


def default_repo_root() -> Path:
    return Path(__file__).resolve().parents[3]


def _write_output(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8", newline="\n")


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=(
            "Read-only SPEC-010 ADR-0012 third-party boundary & license hygiene auditor "
            "scanning third_party/, THIRD_PARTY_NOTICES.md, upstream metadata, and all "
            "Nova* LIB CMake targets, public headers, and bridges."
        )
    )
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=default_repo_root(),
        help="Repository root directory to audit (default: auto-detected NovaEngine root).",
    )
    parser.add_argument(
        "--format",
        choices=("summary", "json", "markdown"),
        default="summary",
        help="Output format written to stdout (default: summary).",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        help="Shortcut for --format json.",
    )
    parser.add_argument(
        "--json-out",
        type=Path,
        default=None,
        help="Optional output file path for canonical JSON report.",
    )
    parser.add_argument(
        "--markdown-out",
        type=Path,
        default=None,
        help="Optional output file path for Markdown report.",
    )
    parser.add_argument(
        "--quiet",
        action="store_true",
        help="Suppress stdout output (exit code still indicates pass/fail).",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    if hasattr(sys.stdout, "reconfigure"):
        try:
            sys.stdout.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass

    parser = build_arg_parser()
    args = parser.parse_args(argv)

    try:
        report = scan_third_party_boundaries(args.repo_root)
    except ThirdPartyBoundaryError as exc:
        print(f"check_third_party_boundaries: error: {exc}", file=sys.stderr)
        return 1

    json_text = format_json(report)
    md_text = format_markdown(report)

    if args.json_out is not None:
        _write_output(args.json_out, json_text)
    if args.markdown_out is not None:
        _write_output(args.markdown_out, md_text)

    if not args.quiet:
        fmt = "json" if args.json else args.format
        if fmt == "json":
            sys.stdout.write(json_text)
        elif fmt == "markdown":
            sys.stdout.write(md_text)
        else:
            sys.stdout.write(format_summary(report))
            for item in report["findings"]:
                sys.stdout.write(
                    f"  [{item['pillar']}:{item['code']}] {item['path']}:L{item['line']} -- {item['detail']}\n"
                )

    return 0 if report["summary"]["ok"] else 2


if __name__ == "__main__":
    raise SystemExit(main())
