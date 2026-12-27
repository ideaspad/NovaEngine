"""ADR-0012 zero-STL enforcement scanner for NovaEngine SPEC-010 LIB C++ targets.

Pure Python 3.11+ static scanner covering all SPEC-010 LIB C/C++ target trees:
  - engine/library/
  - engine/asset/library/
  - engine/scene/library/
  - engine/rendering/library/
  - engine/scripting/language/
  - engine/extension/
  - engine/bridges/{dev_session,resources,scene,trace}/
  - shells/*/library/
  - templates/library/
  - tests/library/

Policy references:
  - docs/adr/0012-stl-boundary.md
  - docs/engineering/CPP_STYLE.md

Distinguishes forbidden STL containers, strings, streams, smart pointers,
allocators, vocabulary/functional wrappers, algorithms, iterators, ranges,
internal STL headers, and whole-namespace `std` imports/aliases from allowed
low-level C/C++ language and synchronization primitives (<new>, <utility>,
<type_traits>, <initializer_list>, <limits>, <atomic>, <mutex>, <thread>,
<stdint.h>, <stddef.h>, etc.).
"""

from __future__ import annotations

import argparse
from collections import Counter
from collections.abc import Iterable, Sequence
from dataclasses import asdict, dataclass
import json
import os
from pathlib import Path
import re
import sys

sys.dont_write_bytecode = True

REPO_ROOT = Path(__file__).resolve().parents[2]

FIXED_LIB_TARGETS: tuple[str, ...] = (
    "engine/library",
    "engine/asset/library",
    "engine/scene/library",
    "engine/rendering/library",
    "engine/scripting/language",
    "engine/extension",
    "engine/bridges/dev_session",
    "engine/bridges/resources",
    "engine/bridges/scene",
    "engine/bridges/trace",
    "templates/library",
    "tests/library",
)

SHELL_LIBRARY_GLOB = "shells/*/library"

CPP_SUFFIXES: frozenset[str] = frozenset({
    ".h",
    ".hh",
    ".hpp",
    ".hxx",
    ".c",
    ".cc",
    ".cpp",
    ".cxx",
    ".ipp",
    ".inl",
    ".inc",
    ".tpp",
    ".m",
    ".mm",
    ".cppm",
    ".ixx",
    ".cuh",
    ".cu",
})

TEMPLATE_WRAPPER_SUFFIXES: frozenset[str] = frozenset({".in", ".tmpl"})

# Allowed low-level language, C-compatibility, and synchronization headers per
# ADR-0012 and docs/engineering/CPP_STYLE.md.
# Note: Allowing a header (e.g. <utility>) does NOT permit forbidden STL types
# declared inside it (e.g. std::pair / std::make_pair).
ALLOWED_LOW_LEVEL_HEADERS: frozenset[str] = frozenset({
    # C++ language & numeric support
    "new",
    "utility",
    "type_traits",
    "initializer_list",
    "limits",
    "bit",
    "compare",
    "concepts",
    "source_location",
    "version",
    # Synchronization & thread primitives (ADR-0012 / CPP_STYLE.md)
    "atomic",
    "mutex",
    "shared_mutex",
    "condition_variable",
    "thread",
    "semaphore",
    "latch",
    "barrier",
    "stop_token",
    # C compatibility headers (both <c*> and <*.h>)
    "cassert",
    "assert.h",
    "cctype",
    "ctype.h",
    "cerrno",
    "errno.h",
    "cfloat",
    "float.h",
    "cinttypes",
    "inttypes.h",
    "climits",
    "limits.h",
    "cmath",
    "math.h",
    "cstdarg",
    "stdarg.h",
    "cstdbool",
    "stdbool.h",
    "cstddef",
    "stddef.h",
    "cstdint",
    "stdint.h",
    "cstdio",
    "stdio.h",
    "cstdlib",
    "stdlib.h",
    "cstring",
    "string.h",
    "ctime",
    "time.h",
    "cwchar",
    "wchar.h",
})

# Forbidden STL headers grouped by semantic category for clear diagnostics.
FORBIDDEN_HEADER_CATEGORIES: dict[str, frozenset[str]] = {
    "forbidden_container_header": frozenset({
        "array",
        "bitset",
        "deque",
        "flat_map",
        "flat_set",
        "forward_list",
        "hive",
        "inplace_vector",
        "list",
        "map",
        "mdspan",
        "queue",
        "set",
        "span",
        "stack",
        "unordered_map",
        "unordered_set",
        "valarray",
        "vector",
    }),
    "forbidden_string_header": frozenset({
        "codecvt",
        "format",
        "locale",
        "regex",
        "string",
        "string_view",
    }),
    "forbidden_stream_header": frozenset({
        "filesystem",
        "fstream",
        "iomanip",
        "ios",
        "iosfwd",
        "iostream",
        "istream",
        "ostream",
        "print",
        "spanstream",
        "sstream",
        "streambuf",
        "strstream",
        "syncstream",
    }),
    "forbidden_memory_header": frozenset({
        "memory",
        "memory_resource",
        "scoped_allocator",
    }),
    "forbidden_vocabulary_header": frozenset({
        "any",
        "chrono",
        "exception",
        "expected",
        "functional",
        "future",
        "optional",
        "stdexcept",
        "system_error",
        "tuple",
        "typeindex",
        "typeinfo",
        "variant",
    }),
    "forbidden_algorithm_header": frozenset({
        "algorithm",
        "execution",
        "generator",
        "iterator",
        "numeric",
        "random",
        "ranges",
        "ratio",
        "stacktrace",
    }),
}

FORBIDDEN_HEADER_TO_CATEGORY: dict[str, str] = {
    header: category
    for category, headers in FORBIDDEN_HEADER_CATEGORIES.items()
    for header in headers
}

# Vendor/stdlib internal implementation header bypasses (libstdc++, libc++, MSVC STL).
INTERNAL_STL_HEADER_RE = re.compile(
    r"(?:^|/)(?:"
    r"bits/(?:stdc\+\+\.h|stl_\w+\.h|"
    r"(?:basic_string|vector|shared_ptr|unique_ptr|alloc\w*|hashtable|"
    r"unordered_\w+|deque|list|map|set|string\w*)\.(?:h|tcc))"
    r"|ext/(?:hash_map|hash_set|slist|rope)"
    r"|experimental/"
    r"|c\+\+/"
    r"|__\w+/"
    r"|(?:xmemory|xstring|xtree|xhash|xiosbase|xlocnum|xlocmon|xlocale)$"
    r")"
)

# Forbidden std:: symbols grouped by category (catches transitive includes,
# qualified aliases, and disallowed types inside allowed headers like std::pair).
FORBIDDEN_SYMBOL_CATEGORIES: dict[str, frozenset[str]] = {
    "forbidden_container_symbol": frozenset({
        "array",
        "bitset",
        "deque",
        "flat_map",
        "flat_multimap",
        "flat_multiset",
        "flat_set",
        "forward_list",
        "hive",
        "inplace_vector",
        "list",
        "map",
        "mdspan",
        "multimap",
        "multiset",
        "priority_queue",
        "queue",
        "set",
        "span",
        "stack",
        "unordered_map",
        "unordered_multimap",
        "unordered_multiset",
        "unordered_set",
        "valarray",
        "vector",
    }),
    "forbidden_string_symbol": frozenset({
        "basic_string",
        "basic_string_view",
        "literals",
        "regex",
        "regex_match",
        "regex_replace",
        "regex_search",
        "smatch",
        "cmatch",
        "stod",
        "stof",
        "stoi",
        "stol",
        "stold",
        "stoll",
        "stoul",
        "stoull",
        "string",
        "string_literals",
        "string_view",
        "string_view_literals",
        "to_string",
        "to_wstring",
        "u16string",
        "u16string_view",
        "u32string",
        "u32string_view",
        "u8string",
        "u8string_view",
        "wstring",
        "wstring_view",
    }),
    "forbidden_stream_symbol": frozenset({
        "cerr",
        "cin",
        "clog",
        "cout",
        "endl",
        "filebuf",
        "flush",
        "format",
        "format_to",
        "formatted_size",
        "fstream",
        "ifstream",
        "ios",
        "ios_base",
        "iostream",
        "ispanstream",
        "istream",
        "istringstream",
        "ofstream",
        "ospanstream",
        "ostream",
        "ostringstream",
        "osyncstream",
        "print",
        "println",
        "spanstream",
        "sstream",
        "streambuf",
        "stringbuf",
        "stringstream",
        "syncstream",
        "vformat",
        "wcerr",
        "wcin",
        "wclog",
        "wcout",
    }),
    "forbidden_smart_pointer_symbol": frozenset({
        "allocate_shared",
        "allocator",
        "allocator_arg",
        "allocator_traits",
        "bad_weak_ptr",
        "default_delete",
        "enable_shared_from_this",
        "make_shared",
        "make_shared_for_overwrite",
        "make_unique",
        "make_unique_for_overwrite",
        "memory_resource",
        "owner_less",
        "pmr",
        "pointer_traits",
        "polymorphic_allocator",
        "scoped_allocator_adaptor",
        "shared_ptr",
        "unique_ptr",
        "weak_ptr",
    }),
    "forbidden_vocabulary_symbol": frozenset({
        "any",
        "any_cast",
        "async",
        "bad_any_cast",
        "bad_cast",
        "bad_expected_access",
        "bad_function_call",
        "bad_optional_access",
        "bad_typeid",
        "bad_variant_access",
        "bind",
        "bind_back",
        "bind_front",
        "chrono",
        "current_exception",
        "domain_error",
        "error_category",
        "error_code",
        "error_condition",
        "exception",
        "exception_ptr",
        "expected",
        "forward_as_tuple",
        "function",
        "future",
        "get",
        "get_if",
        "holds_alternative",
        "invalid_argument",
        "length_error",
        "logic_error",
        "make_optional",
        "make_pair",
        "make_tuple",
        "mem_fn",
        "monostate",
        "move_only_function",
        "nested_exception",
        "nullopt",
        "optional",
        "out_of_range",
        "overflow_error",
        "packaged_task",
        "pair",
        "promise",
        "range_error",
        "reference_wrapper",
        "rethrow_exception",
        "runtime_error",
        "shared_future",
        "system_error",
        "tie",
        "tuple",
        "tuple_cat",
        "type_index",
        "type_info",
        "underflow_error",
        "unexpected",
        "variant",
        "visit",
    }),
    "forbidden_algorithm_symbol": frozenset({
        "accumulate",
        "all_of",
        "any_of",
        "back_inserter",
        "begin",
        "binary_search",
        "cbegin",
        "cend",
        "clamp",
        "copy",
        "copy_if",
        "count",
        "count_if",
        "default_random_engine",
        "end",
        "equal",
        "equal_range",
        "equal_to",
        "experimental",
        "filesystem",
        "fill",
        "find",
        "find_if",
        "find_if_not",
        "for_each",
        "front_inserter",
        "generator",
        "greater",
        "hash",
        "inserter",
        "iterator",
        "iterator_traits",
        "less",
        "lower_bound",
        "max",
        "max_element",
        "merge",
        "min",
        "min_element",
        "mt19937",
        "mt19937_64",
        "none_of",
        "nth_element",
        "partial_sort",
        "random_device",
        "ranges",
        "ratio",
        "reduce",
        "remove",
        "remove_if",
        "reverse",
        "reverse_iterator",
        "rotate",
        "shuffle",
        "sort",
        "stable_sort",
        "stacktrace",
        "stacktrace_entry",
        "transform",
        "uniform_int_distribution",
        "uniform_real_distribution",
        "unique",
        "upper_bound",
        "views",
    }),
}

FORBIDDEN_SYMBOL_TO_CATEGORY: dict[str, str] = {
    symbol: category
    for category, symbols in FORBIDDEN_SYMBOL_CATEGORIES.items()
    for symbol in symbols
}

FORBIDDEN_STL_SPELLING_RE = re.compile(
    r"(?:basic_|[wu]|u8|u16|u32)?(?:string(?:_view)?|regex|[io]*f?stream|[io]*stringstream)"
    r"|to_(?:w?string)"
    r"|[a-z_]*iterator"
)

# Single-pass C/C++ lexical tokenizer:
# 1. Skips line comments, block comments, raw string literals, normal strings, char literals.
# 2. Captures preprocessor #include / #include_next / C++20 header-unit import <...> / "...".
# 3. Captures C++20 module import std / std.compat / std.core.
# 4. Captures std / __gnu_cxx / stdext namespace references (qualified or bare).
CPP_TOKEN_RE = re.compile(
    r"//[^\n]*"
    r"|/\*.*?\*/"
    r'|(?:u8|[uUL])?R"([^()\s\\]{0,16})\(.*?\)\1"'
    r'|(?:u8|[uUL])?"(?:\\.|[^"\\\n])*"'
    r"|(?:u8|[uUL])?'(?:\\.|[^'\\\n])*'"
    r"|(?:#(?:[ \t]|/\*.*?\*/)*(?:include(?:_next)?|import)\b|\bimport\b)"
    r'(?:[ \t]|/\*.*?\*/)*(?P<header>[<"][^">\n]+[>"])'
    r"|\b(?P<std_module>(?:export(?:[ \t]|/\*.*?\*/)+)?import(?:[ \t]|/\*.*?\*/)+std(?:\.[A-Za-z_][A-Za-z0-9_]*)?)\b"
    r"|(?P<namespace>\b(?:std|__gnu_cxx|stdext)\b)"
    r"(?:(?:\s|/\*.*?\*/|//[^\n]*\n)*::(?:\s|/\*.*?\*/|//[^\n]*\n)*(?P<symbol>[A-Za-z_][A-Za-z0-9_]*))?",
    re.S | re.M,
)


@dataclass(frozen=True)
class Violation:
    path: str
    line: int
    surface: str
    category: str
    token: str
    message: str

    def format(self) -> str:
        return f"{self.path}:{self.line}: [{self.category}] {self.message} ({self.token})"

    def to_dict(self) -> dict[str, object]:
        return asdict(self)


@dataclass(frozen=True)
class FileReport:
    path: str
    target_root: str
    surface: str
    violations: tuple[Violation, ...]
    allowed_headers: tuple[str, ...]
    allowed_std_symbols: tuple[str, ...]


@dataclass(frozen=True)
class ScanReport:
    root: str
    targets: tuple[str, ...]
    missing_targets: tuple[str, ...]
    files_scanned: int
    surface_counts: dict[str, int]
    target_counts: dict[str, int]
    allowed_headers_observed: dict[str, int]
    allowed_std_symbols_observed: dict[str, int]
    violations: tuple[Violation, ...]

    @property
    def ok(self) -> bool:
        return not self.violations and not self.missing_targets

    def to_dict(self) -> dict[str, object]:
        return {
            "ok": self.ok,
            "root": self.root,
            "targets": list(self.targets),
            "missing_targets": list(self.missing_targets),
            "files_scanned": self.files_scanned,
            "surface_counts": dict(sorted(self.surface_counts.items())),
            "target_counts": dict(sorted(self.target_counts.items())),
            "allowed_headers_observed": dict(sorted(self.allowed_headers_observed.items())),
            "allowed_std_symbols_observed": dict(sorted(self.allowed_std_symbols_observed.items())),
            "violation_count": len(self.violations),
            "violations": [v.to_dict() for v in self.violations],
        }


def is_cpp_source_path(path: Path) -> bool:
    """Return True if path is a C/C++/ObjC++ source, header, or C++ template."""
    candidate = path.with_suffix("") if path.suffix.lower() in TEMPLATE_WRAPPER_SUFFIXES else path
    return candidate.suffix.lower() in CPP_SUFFIXES


def classify_surface(rel_posix: str) -> str:
    """Classify a LIB file into ADR-0012 / CPP_STYLE §7 audit surfaces."""
    parts = rel_posix.split("/")
    if "public" in parts or rel_posix == "engine/extension/nova_extension_api.h":
        return "public_header"
    if rel_posix.startswith("tests/library/") or "tests" in parts:
        return "test"
    if rel_posix.startswith("engine/bridges/") or "private" in parts:
        return "private_bridge"
    if rel_posix.startswith("shells/"):
        return "shell"
    if rel_posix.startswith("templates/library/"):
        return "template"
    return "owned_source"


def discover_target_roots(root: Path) -> tuple[list[str], list[str]]:
    """Discover all SPEC-010 LIB target directories under root.

    Returns (found_targets, missing_fixed_targets) as sorted relative POSIX paths.
    """
    found: list[str] = []
    missing: list[str] = []

    for rel in FIXED_LIB_TARGETS:
        if (root / rel).is_dir():
            found.append(rel)
        else:
            missing.append(rel)

    shells_dir = root / "shells"
    if shells_dir.is_dir():
        for child in sorted(shells_dir.iterdir(), key=lambda p: p.name):
            lib_dir = child / "library"
            if child.is_dir() and lib_dir.is_dir():
                found.append(f"shells/{child.name}/library")

    return found, missing


def _splice_continued_lines(body: str, start_line: int) -> tuple[str, list[int]]:
    """Normalize line endings and splice backslash continuations while preserving line numbers."""
    normalized = body.replace("\r\n", "\n").replace("\r", "\n")
    lines = normalized.splitlines(keepends=True)
    origins: list[int] = []
    for idx, line in enumerate(lines):
        if idx == 0 or not lines[idx - 1].endswith("\\\n"):
            origins.append(start_line + idx)
    if not origins:
        return "", []
    return normalized.replace("\\\n", ""), origins


def _line_for_offset(spliced: str, origins: list[int], pos: int) -> int:
    idx = spliced.count("\n", 0, pos)
    return origins[idx] if idx < len(origins) else origins[-1]


def _classify_header(raw_header: str) -> tuple[str | None, str]:
    """Classify an #include / import header path.

    Returns (violation_category_or_None, normalized_header_path).
    """
    normalized = raw_header[1:-1].strip().replace("\\", "/").lower()
    if INTERNAL_STL_HEADER_RE.search(normalized):
        return "forbidden_internal_stl_header", normalized
    basename = normalized.split("/")[-1]
    if basename in FORBIDDEN_HEADER_TO_CATEGORY:
        return FORBIDDEN_HEADER_TO_CATEGORY[basename], normalized
    return None, normalized


def _classify_std_symbol(namespace: str, symbol: str | None) -> tuple[str | None, str]:
    """Classify a `std` / `__gnu_cxx` / `stdext` namespace token."""
    if namespace != "std":
        return "forbidden_std_namespace", f"non-standard STL namespace '{namespace}' forbidden by ADR-0012"
    if symbol is None:
        return (
            "forbidden_std_namespace",
            "unqualified 'std' namespace import, alias, or macro forbidden by ADR-0012",
        )
    if symbol in FORBIDDEN_SYMBOL_TO_CATEGORY:
        return (
            FORBIDDEN_SYMBOL_TO_CATEGORY[symbol],
            f"STL symbol 'std::{symbol}' forbidden by ADR-0012",
        )
    if FORBIDDEN_STL_SPELLING_RE.fullmatch(symbol):
        return (
            "forbidden_stl_spelling",
            f"STL container/stream/string/iterator symbol 'std::{symbol}' forbidden by ADR-0012",
        )
    if symbol.startswith("__"):
        return (
            "forbidden_internal_stl_symbol",
            f"internal STL symbol 'std::{symbol}' forbidden by ADR-0012",
        )
    return None, ""


def scan_text(
    rel_path: str,
    body: str,
    *,
    surface: str = "owned_source",
    start_line: int = 1,
) -> tuple[list[Violation], list[str], list[str]]:
    """Scan C/C++ source text for ADR-0012 zero-STL violations.

    Returns (violations, allowed_headers_seen, allowed_std_symbols_seen).
    """
    spliced, origins = _splice_continued_lines(body, start_line)
    if not origins:
        return [], [], []

    violations: list[Violation] = []
    allowed_headers: list[str] = []
    allowed_symbols: list[str] = []

    for match in CPP_TOKEN_RE.finditer(spliced):
        raw_header = match.group("header")
        if raw_header is not None:
            category, normalized = _classify_header(raw_header)
            if category is not None:
                line = _line_for_offset(spliced, origins, match.start("header"))
                violations.append(
                    Violation(
                        path=rel_path,
                        line=line,
                        surface=surface,
                        category=category,
                        token=match.group(0).strip(),
                        message=f"STL header '{normalized}' forbidden by ADR-0012",
                    )
                )
            elif raw_header.startswith("<") and normalized in ALLOWED_LOW_LEVEL_HEADERS:
                allowed_headers.append(f"<{normalized}>")
            continue

        std_module = match.group("std_module")
        if std_module is not None:
            line = _line_for_offset(spliced, origins, match.start("std_module"))
            violations.append(
                Violation(
                    path=rel_path,
                    line=line,
                    surface=surface,
                    category="forbidden_std_module",
                    token=std_module.strip(),
                    message="C++ standard library module import forbidden by ADR-0012",
                )
            )
            continue

        namespace = match.group("namespace")
        if namespace is not None:
            symbol = match.group("symbol")
            category, message = _classify_std_symbol(namespace, symbol)
            if category is not None:
                line = _line_for_offset(spliced, origins, match.start())
                violations.append(
                    Violation(
                        path=rel_path,
                        line=line,
                        surface=surface,
                        category=category,
                        token=match.group(0).strip(),
                        message=message,
                    )
                )
            elif namespace == "std" and symbol is not None:
                allowed_symbols.append(f"std::{symbol}")

    return violations, allowed_headers, allowed_symbols


def scan_file(root: Path, path: Path, target_root: str) -> FileReport:
    """Scan a single C/C++ file under root, failing closed on escape or decode errors."""
    rel = path.relative_to(root).as_posix()
    surface = classify_surface(rel)

    try:
        path.resolve().relative_to(root.resolve())
    except (ValueError, OSError):
        return FileReport(
            path=rel,
            target_root=target_root,
            surface=surface,
            violations=(
                Violation(
                    path=rel,
                    line=1,
                    surface=surface,
                    category="path_escape",
                    token=rel,
                    message="C++ source path escapes repository root",
                ),
            ),
            allowed_headers=(),
            allowed_std_symbols=(),
        )

    try:
        text = path.read_text(encoding="utf-8-sig")
    except (UnicodeError, OSError) as exc:
        return FileReport(
            path=rel,
            target_root=target_root,
            surface=surface,
            violations=(
                Violation(
                    path=rel,
                    line=1,
                    surface=surface,
                    category="unreadable_source",
                    token=type(exc).__name__,
                    message=f"unreadable C++ source file ({type(exc).__name__})",
                ),
            ),
            allowed_headers=(),
            allowed_std_symbols=(),
        )

    violations, allowed_headers, allowed_symbols = scan_text(rel, text, surface=surface)
    return FileReport(
        path=rel,
        target_root=target_root,
        surface=surface,
        violations=tuple(violations),
        allowed_headers=tuple(allowed_headers),
        allowed_std_symbols=tuple(allowed_symbols),
    )


def _iter_cpp_files(target_dir: Path) -> Iterable[Path]:
    for directory, subdirs, files in os.walk(target_dir):
        subdirs[:] = sorted(d for d in subdirs if d != ".git")
        folder = Path(directory)
        for filename in sorted(files):
            candidate = folder / filename
            if is_cpp_source_path(candidate):
                yield candidate


def scan_repo(
    root: Path,
    *,
    targets: Sequence[str] | None = None,
    require_all_targets: bool = True,
) -> ScanReport:
    """Scan all SPEC-010 LIB C++ targets under root."""
    resolved_root = root.resolve()
    missing_targets: list[str] = []

    if targets is None:
        found_targets, missing_fixed = discover_target_roots(resolved_root)
        if require_all_targets:
            missing_targets.extend(missing_fixed)
        target_list = found_targets
    else:
        target_list = []
        for raw in targets:
            norm = raw.replace("\\", "/").strip("/")
            target_dir = resolved_root / norm
            try:
                target_dir.resolve().relative_to(resolved_root)
            except (ValueError, OSError):
                missing_targets.append(norm)
                continue
            if target_dir.is_dir() or target_dir.is_file():
                target_list.append(norm)
            else:
                missing_targets.append(norm)

    surface_counts: Counter[str] = Counter()
    target_counts: Counter[str] = Counter()
    allowed_headers: Counter[str] = Counter()
    allowed_symbols: Counter[str] = Counter()
    violations: list[Violation] = []
    seen_files: set[str] = set()

    for target_rel in target_list:
        target_path = resolved_root / target_rel
        if target_path.is_file():
            candidates: Iterable[Path] = (target_path,) if is_cpp_source_path(target_path) else ()
        else:
            candidates = _iter_cpp_files(target_path)

        for file_path in candidates:
            rel = file_path.relative_to(resolved_root).as_posix()
            if rel in seen_files:
                continue
            seen_files.add(rel)
            report = scan_file(resolved_root, file_path, target_rel)
            surface_counts[report.surface] += 1
            target_counts[target_rel] += 1
            allowed_headers.update(report.allowed_headers)
            allowed_symbols.update(report.allowed_std_symbols)
            violations.extend(report.violations)

    violations.sort(key=lambda v: (v.path, v.line, v.category, v.token))

    return ScanReport(
        root=resolved_root.as_posix(),
        targets=tuple(target_list),
        missing_targets=tuple(sorted(missing_targets)),
        files_scanned=len(seen_files),
        surface_counts=dict(sorted(surface_counts.items())),
        target_counts=dict(sorted(target_counts.items())),
        allowed_headers_observed=dict(sorted(allowed_headers.items())),
        allowed_std_symbols_observed=dict(sorted(allowed_symbols.items())),
        violations=tuple(violations),
    )


def _safe_print(text: str, *, stream=None) -> None:
    target = sys.stdout if stream is None else stream
    try:
        print(text, file=target)
    except UnicodeEncodeError:
        encoding = getattr(target, "encoding", None) or "utf-8"
        print(text.encode(encoding, "backslashreplace").decode(encoding), file=target)


def _build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="ADR-0012 zero-STL enforcement scanner for SPEC-010 LIB C++ targets."
    )
    parser.add_argument(
        "--root",
        type=Path,
        default=REPO_ROOT,
        help="Repository root to scan (defaults to NovaEngine repo root).",
    )
    parser.add_argument(
        "--target",
        action="append",
        dest="targets",
        help="Optional relative target directory or file to scan (repeatable).",
    )
    parser.add_argument(
        "--allow-missing-targets",
        action="store_true",
        help="Do not fail if one of the default SPEC-010 LIB target roots is absent.",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        dest="as_json",
        help="Emit deterministic JSON report to stdout.",
    )
    parser.add_argument(
        "--verbose",
        action="store_true",
        help="Print per-target file counts and observed allowed low-level primitives.",
    )
    return parser


def main(argv: Sequence[str] | None = None) -> int:
    parser = _build_arg_parser()
    args = parser.parse_args(argv)
    report = scan_repo(
        args.root,
        targets=args.targets,
        require_all_targets=not args.allow_missing_targets,
    )

    if args.as_json:
        _safe_print(json.dumps(report.to_dict(), indent=2, sort_keys=True))
    else:
        for missing in report.missing_targets:
            _safe_print(f"MISSING TARGET: {missing}", stream=sys.stderr)
        for violation in report.violations:
            _safe_print(violation.format(), stream=sys.stderr)
        if args.verbose:
            _safe_print("Targets scanned:")
            for target in report.targets:
                _safe_print(f"  {target}: {report.target_counts.get(target, 0)} files")
            _safe_print("Surfaces:")
            for surface, count in sorted(report.surface_counts.items()):
                _safe_print(f"  {surface}: {count} files")
            _safe_print("Allowed low-level headers observed:")
            for header, count in sorted(report.allowed_headers_observed.items()):
                _safe_print(f"  {header}: {count}")
            _safe_print("Allowed std:: primitives observed:")
            for sym, count in sorted(report.allowed_std_symbols_observed.items()):
                _safe_print(f"  {sym}: {count}")
        status = "OK" if report.ok else "FAILED"
        _safe_print(
            f"{status} ADR-0012 LIB zero-STL scan: "
            f"{report.files_scanned} C++ files across {len(report.targets)} targets, "
            f"{len(report.violations)} violations, {len(report.missing_targets)} missing targets"
        )

    return 0 if report.ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
