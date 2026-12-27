"""Pure-Python 3.11+ deterministic & shipping build hygiene auditor (SPEC-010 LBAUDIT-01).

Audits all four NovaEngine Library platform CMake templates, managed project
templates (.csproj), and project builder scripts (Windows, Web, Android, iOS)
for reproducible and shipping build hygiene:

  1. Prefix-map & deterministic build configuration:
     - Compiler/linker path remapping (-ffile-prefix-map, -fdebug-prefix-map,
       MSVC /pathmap + /experimental:deterministic, MSBuild PathMap,
       Deterministic / DeterministicSourcePaths / ContinuousIntegrationBuild)
     - Disabled non-deterministic/leaky CMake options (UNITY_BUILD OFF,
       DISABLE_PRECOMPILE_HEADERS ON, CXX_EXTENSIONS OFF, package registry /
       NO_DEFAULT_PATH isolation, Android -Wl,--build-id=none, builder env
       scrubbing)
  2. Debug stripping in Shipping:
     - Windows: no /Zi /ZI /Z7 /DEBUG in CMake; Game.csproj <DebugType>none</DebugType>
     - Web: no -g/-gsource-map/-gseparate-dwarf in CMake; NovaBrowser.csproj
       <WasmNativeDebugSymbols>false</WasmNativeDebugSymbols>
     - Android: if(NOVA_SHIPPING) -Wl,--strip-debug; no -g/-gdwarf flags
     - iOS: if(NOVA_SHIPPING) -g0, -Wl,-S, -Wl,-dead_strip,
       XCODE_ATTRIBUTE_GCC_GENERATE_DEBUGGING_SYMBOLS NO,
       XCODE_ATTRIBUTE_STRIP_INSTALLED_PRODUCT YES; NovaIos.csproj shipping
       DebugSymbols=false, DebugType=none, MtouchDebug=false, MtouchNoSymbolStrip=false
  3. Zero hardcoded absolute workspace paths in active CMake, Python AST
     string literals, XML/MSBuild attributes & text, and template sources
     (comments, docstrings, and path-detector regexes are cleanly excluded).
  4. Zero development flags leaking into Shipping:
     - NOVA_LIBRARY_DEVELOPMENT defaults OFF; NOVA_WORLD_UPDATES,
       NOVA_GRAPHICS_TESTS, NOVA_GRAPHICS_TRACE forced OFF; NOVA_SHIPPING ON
       when non-development; NovaGraphics_SHIPPING verified; no NovaTrace
       links; Release-only CMake & dotnet configurations; no unconditional dev
       DefineConstants; shipping sourceMap rejection in platform.py.

Pure Python standard library only. Read-only static audit.
"""
from __future__ import annotations

import argparse
import ast
from dataclasses import asdict, dataclass
import json
from pathlib import Path
import re
import stat
import sys
import xml.etree.ElementTree as ET

SCHEMA_VERSION = "nova.library.audit.deterministic_builds.v1"

PLATFORMS: tuple[str, ...] = ("windows", "web", "android", "ios")

PLATFORM_CMAKE_FILES: dict[str, str] = {
    "windows": "templates/library/windows/CMakeLists.txt",
    "web": "templates/library/web/CMakeLists.txt",
    "android": "templates/library/android/CMakeLists.txt",
    "ios": "templates/library/ios/CMakeLists.txt",
}

HOST_CMAKE_FILE = "templates/library/host/CMakeLists.txt"

PLATFORM_CSPROJ_FILES: dict[str, str] = {
    "windows": "templates/library/windows/Game.csproj",
    "web": "engine/modules/managed/web/NovaBrowser.csproj",
    "android": "engine/modules/managed/android/NovaAndroid.csproj",
    "ios": "engine/modules/managed/ios/NovaIos.csproj",
}

PLATFORM_BUILDER_FILES: dict[str, str] = {
    "windows": "tools/project_builder/nova_builder/platform_windows.py",
    "web": "tools/project_builder/nova_builder/platform_web.py",
    "android": "tools/project_builder/nova_builder/platform_android.py",
    "ios": "tools/project_builder/nova_builder/platform_ios.py",
}

SHARED_BUILDER_FILES: tuple[str, ...] = (
    "tools/project_builder/nova_builder/platform.py",
    "tools/project_builder/nova_builder/library_runtime.cmake",
)

# ---------------------------------------------------------------------------
# Exceptions & data model
# ---------------------------------------------------------------------------


class AuditInputError(ValueError):
    """Raised when the repo root or required build files are missing or corrupt."""


@dataclass(frozen=True)
class Finding:
    ruleId: str
    category: str
    platform: str
    file: str
    line: int
    message: str
    snippet: str = ""

    def to_dict(self) -> dict[str, object]:
        return asdict(self)


class _Collector:
    def __init__(self) -> None:
        self._items: list[Finding] = []
        self._seen: set[tuple[str, str, int, str]] = set()

    @property
    def findings(self) -> list[Finding]:
        return list(self._items)

    def add(
        self,
        rule_id: str,
        category: str,
        platform: str,
        rel_file: str,
        line: int,
        message: str,
        snippet: str = "",
    ) -> None:
        key = (rule_id, rel_file, line, message)
        if key in self._seen:
            return
        self._seen.add(key)
        self._items.append(
            Finding(
                ruleId=rule_id,
                category=category,
                platform=platform,
                file=rel_file,
                line=line,
                message=message,
                snippet=snippet[:160],
            )
        )


# ---------------------------------------------------------------------------
# Regex patterns
# ---------------------------------------------------------------------------

# Hardcoded local workspace paths (applied to normalized slash text, never on
# comments/docstrings/regex-detector strings).
_EXPLICIT_WORKSPACE_RE = re.compile(
    r"(?i:"
    r"(?<![A-Za-z0-9_\[])f:/novaengine(?:/[A-Za-z0-9_. -]*)*|"
    r"(?<![A-Za-z0-9_\[])c:/users/(?:[A-Za-z0-9_. -]+(?:/[A-Za-z0-9_. -]*)*)?"
    r")"
)

_GENERIC_WIN_ABS_PATH_RE = re.compile(
    r"(?i:"
    r"(?<![A-Za-z0-9_\[])[a-z]:/(?!/)"
    r"(?:"
    r"(?:users|program files(?: \(x86\))?|windows|novaengine|novaruns|novabuild|"
    r"worktrees|workspace|projects|builds?|sdk|src|dev|temp|tmp|repos?)/|"
    r"[A-Za-z0-9_. -]+/[A-Za-z0-9_. -]+"
    r"))"
)

_POSIX_HOME_ABS_PATH_RE = re.compile(
    r"(?<![A-Za-z0-9_(\|])/(?:Users|home|Volumes)/[A-Za-z0-9._-]+/"
)

# Forbidden debug compile/link flags in shipping CMake templates
_MSVC_DEBUG_FLAG_RE = re.compile(r"(?<!\S)/(?:Z[iI7]|DEBUG(?::\w+)?)(?=\s|$|\"|\))")
_GCC_CLANG_DEBUG_FLAG_RE = re.compile(
    r"(?<!\S)(?:-g(?:[1-4]|gdb|dwarf(?:-\d+)?|source-map|separate-dwarf)|-g)(?=\s|$|\"|\))"
)

# Forbidden dev/trace flags enabled unconditionally
_FORBIDDEN_TRACE_LINK_RE = re.compile(
    r"(?i)(?:\bfind_package\s*\(\s*NovaTrace\b|\bNova::Trace\b|\b(?:lib)?nova_trace\.(?:a|lib|so|dylib)\b)"
)
_FORBIDDEN_DEV_DEFINE_RE = re.compile(
    r"(?:^|\s)(?:[-/]D)?(NOVA_GRAPHICS_TRACE\s*=\s*1|NOVA_GRAPHICS_TESTS\s*=\s*1|"
    r"NOVA_WORLD_UPDATES\s*=\s*1|NOVA_LIBRARY_DEVELOPMENT\s*=\s*(?:1|ON|TRUE)\b|"
    r"NOVA_SHIPPING\s*=\s*0\b)(?=\s|$|\"|\))"
)
_CMAKE_SET_DEV_ON_RE = re.compile(
    r"\bset\s*\(\s*(NOVA_WORLD_UPDATES|NOVA_GRAPHICS_TESTS|NOVA_GRAPHICS_TRACE)\s+(ON|1|TRUE)\b",
    re.IGNORECASE,
)


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------


def _reject_symlink(path: Path) -> None:
    try:
        info = path.lstat()
    except OSError as exc:
        raise AuditInputError(f"cannot stat {path}: {exc}") from exc
    if path.is_symlink() or bool(getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
        raise AuditInputError(f"symlink or reparse point rejected: {path}")


def _read_text(root: Path, rel: str) -> str:
    path = root / rel
    if not path.exists():
        raise AuditInputError(f"missing required build file: {rel}")
    _reject_symlink(path)
    if not path.is_file():
        raise AuditInputError(f"expected regular file: {rel}")
    try:
        return path.read_text(encoding="utf-8-sig")
    except (OSError, UnicodeDecodeError) as exc:
        raise AuditInputError(f"cannot read UTF-8 file {rel}: {exc}") from exc


def _normalize_slashes(text: str) -> str:
    return text.replace("\\\\", "/").replace("\\/", "/").replace("\\", "/")


def _strip_cmake_comments(text: str) -> list[tuple[int, str]]:
    """Return (1-based line_no, code_without_comments) for a CMake file."""
    result: list[tuple[int, str]] = []
    in_bracket_comment = False
    for line_no, raw in enumerate(text.splitlines(), start=1):
        if in_bracket_comment:
            end = raw.find("]]")
            if end != -1:
                in_bracket_comment = False
                raw = raw[end + 2 :]
            else:
                result.append((line_no, ""))
                continue

        out: list[str] = []
        in_quote = False
        escaped = False
        i = 0
        n = len(raw)
        while i < n:
            ch = raw[i]
            if in_quote:
                out.append(ch)
                if escaped:
                    escaped = False
                elif ch == "\\":
                    escaped = True
                elif ch == '"':
                    in_quote = False
                i += 1
                continue
            if ch == '"':
                in_quote = True
                out.append(ch)
                i += 1
                continue
            if ch == "#":
                if raw[i : i + 3] == "#[[":
                    end = raw.find("]]", i + 3)
                    if end == -1:
                        in_bracket_comment = True
                        break
                    i = end + 2
                    continue
                break
            out.append(ch)
            i += 1
        result.append((line_no, "".join(out)))
    return result


def _extract_cmake_if_block(lines: list[tuple[int, str]], condition_re: re.Pattern[str]) -> str:
    """Extract concatenated body of all CMake `if(<cond>) ... endif()` blocks matching condition_re."""
    bodies: list[str] = []
    depth = 0
    capturing_depth: int | None = None
    in_else = False
    for _line_no, code in lines:
        stripped = code.strip()
        if not stripped:
            continue
        low = stripped.lower()
        if re.match(r"^if\s*\(", low):
            depth += 1
            if capturing_depth is None and condition_re.match(stripped):
                capturing_depth = depth
                in_else = False
                continue
        elif re.match(r"^(?:else|elseif)\s*\(", low):
            if capturing_depth == depth:
                in_else = True
            continue
        elif re.match(r"^endif\s*\(", low):
            if capturing_depth == depth:
                capturing_depth = None
                in_else = False
            depth = max(0, depth - 1)
            continue
        if capturing_depth is not None and not in_else:
            bodies.append(code)
    return "\n".join(bodies)


def _check_hardcoded_paths_in_text(
    text: str,
    *,
    platform: str,
    rel_file: str,
    line: int,
    collector: _Collector,
) -> None:
    norm = _normalize_slashes(text)
    for pattern, label in (
        (_EXPLICIT_WORKSPACE_RE, "hardcoded workspace/user path"),
        (_GENERIC_WIN_ABS_PATH_RE, "hardcoded Windows absolute build path"),
        (_POSIX_HOME_ABS_PATH_RE, "hardcoded POSIX home directory path"),
    ):
        for match in pattern.finditer(norm):
            collector.add(
                "HARDCODED_WORKSPACE_PATH",
                "hardcoded_workspace_path",
                platform,
                rel_file,
                line,
                f"{label}: {match.group(0)!r}",
                match.group(0),
            )
            return  # One finding per line/literal is clearest


def _strip_c_js_comments(text: str) -> list[tuple[int, str]]:
    """Strip // and /* */ comments while preserving line numbers."""
    lines: list[tuple[int, str]] = []
    in_block = False
    for line_no, raw in enumerate(text.splitlines(), start=1):
        out: list[str] = []
        i = 0
        n = len(raw)
        in_str: str | None = None
        escaped = False
        while i < n:
            if in_block:
                end = raw.find("*/", i)
                if end == -1:
                    break
                in_block = False
                i = end + 2
                continue
            ch = raw[i]
            if in_str is not None:
                out.append(ch)
                if escaped:
                    escaped = False
                elif ch == "\\":
                    escaped = True
                elif ch == in_str:
                    in_str = None
                i += 1
                continue
            if ch in ('"', "'"):
                in_str = ch
                out.append(ch)
                i += 1
                continue
            if raw[i : i + 2] == "//":
                break
            if raw[i : i + 2] == "/*":
                in_block = True
                i += 2
                continue
            out.append(ch)
            i += 1
        lines.append((line_no, "".join(out)))
    return lines


def _extract_python_non_docstring_literals(tree: ast.AST) -> list[tuple[int, str]]:
    """Return (line_no, value) for all Python string constants excluding docstrings."""
    docstring_ids: set[int] = set()
    for node in ast.walk(tree):
        if isinstance(node, (ast.Module, ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
            if (
                node.body
                and isinstance(node.body[0], ast.Expr)
                and isinstance(node.body[0].value, ast.Constant)
                and isinstance(node.body[0].value.value, str)
            ):
                docstring_ids.add(id(node.body[0].value))

    literals: list[tuple[int, str]] = []
    for node in ast.walk(tree):
        if isinstance(node, ast.Constant) and isinstance(node.value, str) and id(node) not in docstring_ids:
            literals.append((getattr(node, "lineno", 1), node.value))
    return literals


# ---------------------------------------------------------------------------
# CMake Template Auditors (Windows, Web, Android, iOS, Host, library_runtime)
# ---------------------------------------------------------------------------


def _audit_platform_cmake(platform: str, rel: str, text: str, collector: _Collector) -> dict[str, object]:
    lines = _strip_cmake_comments(text)
    code_only = "\n".join(code for _, code in lines)

    # 1. Hardcoded absolute workspace paths on non-comment lines
    for line_no, code in lines:
        if code.strip():
            _check_hardcoded_paths_in_text(code, platform=platform, rel_file=rel, line=line_no, collector=collector)

    # 2. Dev/trace flags must never be enabled or linked in shipping templates
    for line_no, code in lines:
        if _FORBIDDEN_TRACE_LINK_RE.search(code):
            collector.add(
                "FORBIDDEN_TRACE_IN_TEMPLATE",
                "dev_flags_in_shipping",
                platform,
                rel,
                line_no,
                "platform CMake template must not find or link NovaTrace",
                code.strip(),
            )
        if _FORBIDDEN_DEV_DEFINE_RE.search(code):
            collector.add(
                "DEV_FLAG_ENABLED_IN_CMAKE",
                "dev_flags_in_shipping",
                platform,
                rel,
                line_no,
                "forbidden development/trace/test compile definition enabled in CMake template",
                code.strip(),
            )
        m_set = _CMAKE_SET_DEV_ON_RE.search(code)
        if m_set:
            collector.add(
                "DEV_OPTION_FORCED_ON",
                "dev_flags_in_shipping",
                platform,
                rel,
                line_no,
                f"{m_set.group(1)} must be forced OFF in platform template, not {m_set.group(2)}",
                code.strip(),
            )

    # NOVA_LIBRARY_DEVELOPMENT option must default OFF
    if not re.search(r'option\s*\(\s*NOVA_LIBRARY_DEVELOPMENT\s+"[^"]*"\s+OFF\s*\)', code_only):
        collector.add(
            "DEV_OPTION_DEFAULT_NOT_OFF",
            "dev_flags_in_shipping",
            platform,
            rel,
            1,
            "NOVA_LIBRARY_DEVELOPMENT option must default to OFF",
        )

    # NOVA_WORLD_UPDATES, NOVA_GRAPHICS_TESTS, NOVA_GRAPHICS_TRACE must be forced OFF
    for flag in ("NOVA_WORLD_UPDATES", "NOVA_GRAPHICS_TESTS", "NOVA_GRAPHICS_TRACE"):
        if not re.search(rf"\bset\s*\(\s*{flag}\s+OFF\s*\)", code_only):
            collector.add(
                "MISSING_DEV_FLAG_OFF",
                "dev_flags_in_shipping",
                platform,
                rel,
                1,
                f"template must explicitly set({flag} OFF)",
            )

    # NOVA_SHIPPING gating & NovaGraphics_SHIPPING / TRACE / TESTS verification
    dev_block = _extract_cmake_if_block(lines, re.compile(r"^if\s*\(\s*NOVA_LIBRARY_DEVELOPMENT\s*\)$"))
    if not re.search(r"\bset\s*\(\s*NOVA_SHIPPING\s+ON\s*\)", code_only):
        collector.add(
            "MISSING_SHIPPING_MODE",
            "dev_flags_in_shipping",
            platform,
            rel,
            1,
            "template must set(NOVA_SHIPPING ON) for shipping builds",
        )
    if not re.search(r"\bset\s*\(\s*NOVA_SHIPPING\s+OFF\s*\)", dev_block) or re.search(
        r"\bset\s*\(\s*NOVA_SHIPPING\s+ON\s*\)", dev_block
    ):
        collector.add(
            "INVERTED_SHIPPING_BRANCH",
            "dev_flags_in_shipping",
            platform,
            rel,
            1,
            "if(NOVA_LIBRARY_DEVELOPMENT) must set(NOVA_SHIPPING OFF) and never ON",
        )
    if "NovaGraphics_SHIPPING" not in code_only or "NovaGraphics_TRACE" not in code_only or "NovaGraphics_TESTS" not in code_only:
        collector.add(
            "MISSING_GRAPHICS_SDK_GUARD",
            "dev_flags_in_shipping",
            platform,
            rel,
            1,
            "template must validate NovaGraphics_SHIPPING, NovaGraphics_TRACE, and NovaGraphics_TESTS",
        )

    # 3. Reproducible CMake settings (no PCH, no Unity build, no CXX extensions, packages.txt)
    if not re.search(r"(?:CMAKE_DISABLE_PRECOMPILE_HEADERS\s+ON|DISABLE_PRECOMPILE_HEADERS\s+ON)", code_only):
        collector.add(
            "PCH_NOT_DISABLED",
            "prefix_map_and_reproducibility",
            platform,
            rel,
            1,
            "precompiled headers must be disabled for deterministic builds",
        )
    if not re.search(r"(?:CMAKE_UNITY_BUILD\s+OFF|UNITY_BUILD\s+OFF)", code_only):
        collector.add(
            "UNITY_BUILD_NOT_DISABLED",
            "prefix_map_and_reproducibility",
            platform,
            rel,
            1,
            "UNITY_BUILD must be disabled for deterministic builds",
        )
    if not re.search(r"(?:CMAKE_CXX_EXTENSIONS\s+OFF|CXX_EXTENSIONS\s+(?:OFF|NO))", code_only):
        collector.add(
            "CXX_EXTENSIONS_NOT_DISABLED",
            "prefix_map_and_reproducibility",
            platform,
            rel,
            1,
            "CXX_EXTENSIONS must be disabled",
        )
    if "packages.txt" not in code_only:
        collector.add(
            "MISSING_PACKAGES_MANIFEST",
            "prefix_map_and_reproducibility",
            platform,
            rel,
            1,
            "template must generate packages.txt recording exact linked SDK archives",
        )

    # SDK lookup isolation from host machine registries/defaults
    if platform == "windows":
        if "CMAKE_FIND_USE_PACKAGE_REGISTRY OFF" not in code_only or "CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF" not in code_only:
            collector.add(
                "PACKAGE_REGISTRY_NOT_DISABLED",
                "prefix_map_and_reproducibility",
                platform,
                rel,
                1,
                "Windows template must disable CMake package registries",
            )
        if 'NOT CMAKE_BUILD_TYPE STREQUAL "Release"' not in code_only:
            collector.add(
                "RELEASE_BUILD_NOT_ENFORCED",
                "dev_flags_in_shipping",
                platform,
                rel,
                1,
                'Windows template must enforce CMAKE_BUILD_TYPE STREQUAL "Release"',
            )
    else:
        if "NO_DEFAULT_PATH" not in code_only:
            collector.add(
                "SDK_SEARCH_NOT_ISOLATED",
                "prefix_map_and_reproducibility",
                platform,
                rel,
                1,
                f"{platform} template must pass NO_DEFAULT_PATH to find_package(Nova...)",
            )

    # 4. Platform-specific prefix-map & debug stripping in Shipping
    shipping_block = _extract_cmake_if_block(lines, re.compile(r"^if\s*\(\s*NOVA_SHIPPING\s*\)$"))

    if platform == "windows":
        for line_no, code in lines:
            m_dbg = _MSVC_DEBUG_FLAG_RE.search(code)
            if m_dbg:
                collector.add(
                    "SHIPPING_DEBUG_FLAG_PRESENT",
                    "shipping_debug_strip",
                    platform,
                    rel,
                    line_no,
                    f"Windows shipping template must not pass MSVC debug flag {m_dbg.group(0)!r}",
                    code.strip(),
                )

    elif platform == "web":
        for line_no, code in lines:
            m_dbg = _GCC_CLANG_DEBUG_FLAG_RE.search(code)
            if m_dbg:
                collector.add(
                    "SHIPPING_DEBUG_FLAG_PRESENT",
                    "shipping_debug_strip",
                    platform,
                    rel,
                    line_no,
                    f"Web template must not pass debug symbol/source-map flag {m_dbg.group(0)!r}",
                    code.strip(),
                )

    elif platform == "android":
        for line_no, code in lines:
            m_dbg = _GCC_CLANG_DEBUG_FLAG_RE.search(code)
            if m_dbg:
                collector.add(
                    "SHIPPING_DEBUG_FLAG_PRESENT",
                    "shipping_debug_strip",
                    platform,
                    rel,
                    line_no,
                    f"Android template must not pass debug symbol flag {m_dbg.group(0)!r}",
                    code.strip(),
                )
        for prefix_flag in (
            "-ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=",
            "-ffile-prefix-map=${CMAKE_CURRENT_BINARY_DIR}=",
        ):
            if prefix_flag not in code_only:
                collector.add(
                    "MISSING_PREFIX_MAP",
                    "prefix_map_and_reproducibility",
                    platform,
                    rel,
                    1,
                    f"Android template missing {prefix_flag}",
                )
        if "-Wl,--build-id=none" not in code_only:
            collector.add(
                "MISSING_BUILD_ID_NONE",
                "prefix_map_and_reproducibility",
                platform,
                rel,
                1,
                "Android template must pass -Wl,--build-id=none for reproducible ELF linking",
            )
        if "-Wl,--strip-debug" not in shipping_block:
            collector.add(
                "MISSING_SHIPPING_STRIP_DEBUG",
                "shipping_debug_strip",
                platform,
                rel,
                1,
                "Android template must pass -Wl,--strip-debug inside if(NOVA_SHIPPING)",
            )

    elif platform == "ios":
        for line_no, code in lines:
            m_dbg = _GCC_CLANG_DEBUG_FLAG_RE.search(code)
            if m_dbg:
                collector.add(
                    "SHIPPING_DEBUG_FLAG_PRESENT",
                    "shipping_debug_strip",
                    platform,
                    rel,
                    line_no,
                    f"iOS template must not pass debug symbol flag {m_dbg.group(0)!r}",
                    code.strip(),
                )
        for prefix_flag in (
            "-ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=",
            "-ffile-prefix-map=${CMAKE_CURRENT_BINARY_DIR}=",
            "-ffile-prefix-map=${NOVA_LIBRARY_SDK}=",
            "-fdebug-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=",
            "-fdebug-prefix-map=${CMAKE_CURRENT_BINARY_DIR}=",
            "-fdebug-prefix-map=${NOVA_LIBRARY_SDK}=",
        ):
            if prefix_flag not in code_only:
                collector.add(
                    "MISSING_PREFIX_MAP",
                    "prefix_map_and_reproducibility",
                    platform,
                    rel,
                    1,
                    f"iOS template missing {prefix_flag}",
                )
        for req_token, rule_id, desc in (
            ("-g0", "MISSING_SHIPPING_G0", "iOS shipping block must pass -g0"),
            ("-Wl,-S", "MISSING_SHIPPING_STRIP_DEBUG", "iOS shipping block must pass -Wl,-S"),
            ("-Wl,-dead_strip", "MISSING_SHIPPING_DEAD_STRIP", "iOS shipping block must pass -Wl,-dead_strip"),
            (
                "XCODE_ATTRIBUTE_GCC_GENERATE_DEBUGGING_SYMBOLS NO",
                "MISSING_XCODE_NO_DEBUG_SYMBOLS",
                "iOS shipping block must set XCODE_ATTRIBUTE_GCC_GENERATE_DEBUGGING_SYMBOLS NO",
            ),
            (
                "XCODE_ATTRIBUTE_STRIP_INSTALLED_PRODUCT YES",
                "MISSING_XCODE_STRIP_PRODUCT",
                "iOS shipping block must set XCODE_ATTRIBUTE_STRIP_INSTALLED_PRODUCT YES",
            ),
        ):
            if req_token not in shipping_block:
                collector.add(rule_id, "shipping_debug_strip", platform, rel, 1, desc)
        if "XCODE_ATTRIBUTE_ENABLE_BITCODE NO" not in code_only:
            collector.add(
                "BITCODE_NOT_DISABLED",
                "prefix_map_and_reproducibility",
                platform,
                rel,
                1,
                "iOS template must set XCODE_ATTRIBUTE_ENABLE_BITCODE NO",
            )
        if "NOVA_ENABLE_DYNAMIC_PLUGINS=0" not in code_only:
            collector.add(
                "IOS_DYNAMIC_PLUGINS_NOT_DISABLED",
                "dev_flags_in_shipping",
                platform,
                rel,
                1,
                "iOS template must enforce NOVA_ENABLE_DYNAMIC_PLUGINS=0",
            )

    return {
        "file": rel,
        "hasPrefixMap": "-ffile-prefix-map=" in code_only or "/pathmap:" in code_only,
        "hasShippingStripBlock": bool(shipping_block),
    }


def _audit_library_runtime_cmake(rel: str, text: str, collector: _Collector) -> dict[str, object]:
    lines = _strip_cmake_comments(text)
    code_only = "\n".join(code for _, code in lines)

    for line_no, code in lines:
        if code.strip():
            _check_hardcoded_paths_in_text(code, platform="windows", rel_file=rel, line=line_no, collector=collector)

    for token, rule_id, desc in (
        ("/experimental:deterministic", "MISSING_MSVC_DETERMINISTIC", "Windows runtime producer must pass /experimental:deterministic"),
        ("/pathmap:", "MISSING_MSVC_PATHMAP", "Windows runtime producer must pass MSVC /pathmap: remapping"),
        ('CMAKE_BUILD_TYPE STREQUAL "Release"', "RELEASE_BUILD_NOT_ENFORCED", "Windows runtime producer must require Release"),
    ):
        if token not in code_only:
            collector.add(rule_id, "prefix_map_and_reproducibility", "windows", rel, 1, desc)

    return {
        "file": rel,
        "msvcDeterministic": "/experimental:deterministic" in code_only,
        "msvcPathmap": "/pathmap:" in code_only,
    }


def _audit_host_cmake(rel: str, text: str, collector: _Collector) -> None:
    lines = _strip_cmake_comments(text)
    code_only = "\n".join(code for _, code in lines)
    for line_no, code in lines:
        if code.strip():
            _check_hardcoded_paths_in_text(code, platform="shared", rel_file=rel, line=line_no, collector=collector)
        if _FORBIDDEN_TRACE_LINK_RE.search(code):
            collector.add(
                "FORBIDDEN_TRACE_IN_TEMPLATE",
                "dev_flags_in_shipping",
                "shared",
                rel,
                line_no,
                "host CMake template must not link NovaTrace",
                code.strip(),
            )
    if "CMAKE_FIND_USE_PACKAGE_REGISTRY OFF" not in code_only or "NO_DEFAULT_PATH" not in code_only:
        collector.add(
            "HOST_SDK_SEARCH_NOT_ISOLATED",
            "prefix_map_and_reproducibility",
            "shared",
            rel,
            1,
            "host CMake template must disable package registries and use NO_DEFAULT_PATH",
        )


# ---------------------------------------------------------------------------
# Managed .csproj Auditor (Windows, Web, Android, iOS)
# ---------------------------------------------------------------------------


def _local_tag(tag: str) -> str:
    return tag.rsplit("}", 1)[-1]


def _audit_csproj(platform: str, rel: str, text: str, collector: _Collector) -> dict[str, object]:
    try:
        root_elem = ET.fromstring(text)
    except ET.ParseError as exc:
        raise AuditInputError(f"invalid XML in {rel}: {exc}") from exc

    # Scan all XML text & attributes for hardcoded local paths (ET skips comments automatically)
    for elem in root_elem.iter():
        if elem.text and elem.text.strip():
            _check_hardcoded_paths_in_text(elem.text, platform=platform, rel_file=rel, line=1, collector=collector)
        for attr_name, attr_val in elem.attrib.items():
            if not attr_name.startswith("xmlns") and attr_val.strip():
                _check_hardcoded_paths_in_text(attr_val, platform=platform, rel_file=rel, line=1, collector=collector)

    unconditional_props: dict[str, str] = {}
    shipping_props: dict[str, str] = {}
    dev_only_props: dict[str, str] = {}

    for child in root_elem:
        if _local_tag(child.tag) != "PropertyGroup":
            continue
        cond = (child.attrib.get("Condition") or "").strip()
        is_dev_cond = "NovaDevelopment" in cond and "==" in cond and "true" in cond.lower()
        is_ship_cond = "NovaDevelopment" in cond and "!=" in cond and "true" in cond.lower()
        for prop in child:
            pname = _local_tag(prop.tag)
            pval = (prop.text or "").strip()
            if is_dev_cond:
                dev_only_props[pname] = pval
            elif is_ship_cond:
                shipping_props[pname] = pval
            else:
                unconditional_props[pname] = pval

    effective_shipping = {**unconditional_props, **shipping_props}

    # Unconditional DefineConstants must NEVER enable dev/trace/debug symbols
    dc = unconditional_props.get("DefineConstants", "")
    for bad_const in ("NOVA_LIBRARY_DEVELOPMENT", "NOVA_GRAPHICS_TRACE", "NOVA_GRAPHICS_TESTS", "DEBUG"):
        if re.search(rf"(?<![A-Za-z0-9_]){bad_const}(?![A-Za-z0-9_])", dc):
            collector.add(
                "UNCONDITIONAL_DEV_DEFINE_CSPROJ",
                "dev_flags_in_shipping",
                platform,
                rel,
                1,
                f"unconditional <DefineConstants> must not define {bad_const}",
                dc,
            )

    # DebugSymbols must never be true in shipping
    if effective_shipping.get("DebugSymbols", "").lower() == "true":
        collector.add(
            "CSPROJ_DEBUG_SYMBOLS_ENABLED",
            "shipping_debug_strip",
            platform,
            rel,
            1,
            "<DebugSymbols>true</DebugSymbols> forbidden in shipping profile",
        )
    dbg_type = effective_shipping.get("DebugType", "").lower()
    if dbg_type in ("full", "portable", "embedded", "pdbonly"):
        collector.add(
            "CSPROJ_DEBUG_TYPE_LEAK",
            "shipping_debug_strip",
            platform,
            rel,
            1,
            f"<DebugType>{dbg_type}</DebugType> leaks debug info in shipping profile",
        )

    # Platform-specific .csproj deterministic & debug-strip requirements
    if platform == "windows":
        if effective_shipping.get("Deterministic", "").lower() != "true":
            collector.add(
                "CSPROJ_MISSING_DETERMINISTIC",
                "prefix_map_and_reproducibility",
                platform,
                rel,
                1,
                "Windows Game.csproj must set <Deterministic>true</Deterministic>",
            )
        if effective_shipping.get("DebugType", "").lower() != "none":
            collector.add(
                "CSPROJ_MISSING_DEBUGTYPE_NONE",
                "shipping_debug_strip",
                platform,
                rel,
                1,
                "Windows Game.csproj must set <DebugType>none</DebugType>",
            )
        if effective_shipping.get("RollForward", "") != "Disable":
            collector.add(
                "CSPROJ_ROLLFORWARD_NOT_DISABLED",
                "prefix_map_and_reproducibility",
                platform,
                rel,
                1,
                "Windows Game.csproj must pin runtime with <RollForward>Disable</RollForward>",
            )

    elif platform == "web":
        if effective_shipping.get("DeterministicSourcePaths", "").lower() != "true":
            collector.add(
                "CSPROJ_MISSING_DETERMINISTIC_SOURCE_PATHS",
                "prefix_map_and_reproducibility",
                platform,
                rel,
                1,
                "Web NovaBrowser.csproj must set <DeterministicSourcePaths>true</DeterministicSourcePaths>",
            )
        if effective_shipping.get("WasmNativeDebugSymbols", "").lower() != "false":
            collector.add(
                "CSPROJ_WASM_DEBUG_SYMBOLS_NOT_DISABLED",
                "shipping_debug_strip",
                platform,
                rel,
                1,
                "Web NovaBrowser.csproj must set <WasmNativeDebugSymbols>false</WasmNativeDebugSymbols>",
            )
        if "-ffile-prefix-map=" not in effective_shipping.get("EmccExtraCFlags", ""):
            collector.add(
                "CSPROJ_MISSING_EMCC_PREFIX_MAP",
                "prefix_map_and_reproducibility",
                platform,
                rel,
                1,
                "Web NovaBrowser.csproj must include -ffile-prefix-map= in <EmccExtraCFlags>",
            )

    elif platform == "android":
        if effective_shipping.get("Deterministic", "").lower() != "true":
            collector.add(
                "CSPROJ_MISSING_DETERMINISTIC",
                "prefix_map_and_reproducibility",
                platform,
                rel,
                1,
                "Android NovaAndroid.csproj must set <Deterministic>true</Deterministic>",
            )
        if effective_shipping.get("ContinuousIntegrationBuild", "").lower() != "true":
            collector.add(
                "CSPROJ_MISSING_CI_BUILD",
                "prefix_map_and_reproducibility",
                platform,
                rel,
                1,
                "Android NovaAndroid.csproj must set <ContinuousIntegrationBuild>true</ContinuousIntegrationBuild>",
            )

    elif platform == "ios":
        for prop, expected, cat, rule_id in (
            ("Deterministic", "true", "prefix_map_and_reproducibility", "CSPROJ_MISSING_DETERMINISTIC"),
            ("ContinuousIntegrationBuild", "true", "prefix_map_and_reproducibility", "CSPROJ_MISSING_CI_BUILD"),
            ("DeterministicSourcePaths", "true", "prefix_map_and_reproducibility", "CSPROJ_MISSING_DETERMINISTIC_SOURCE_PATHS"),
            ("DebugSymbols", "false", "shipping_debug_strip", "CSPROJ_MISSING_DEBUG_SYMBOLS_FALSE"),
            ("DebugType", "none", "shipping_debug_strip", "CSPROJ_MISSING_DEBUGTYPE_NONE"),
            ("MtouchDebug", "false", "shipping_debug_strip", "CSPROJ_MISSING_MTOUCH_DEBUG_FALSE"),
            ("MtouchNoSymbolStrip", "false", "shipping_debug_strip", "CSPROJ_MISSING_MTOUCH_STRIP"),
        ):
            if effective_shipping.get(prop, "").lower() != expected:
                collector.add(
                    rule_id,
                    cat,
                    platform,
                    rel,
                    1,
                    f"iOS NovaIos.csproj shipping profile must set <{prop}>{expected}</{prop}>",
                )
        if not effective_shipping.get("PathMap", ""):
            collector.add(
                "CSPROJ_MISSING_PATHMAP",
                "prefix_map_and_reproducibility",
                platform,
                rel,
                1,
                "iOS NovaIos.csproj shipping profile must configure <PathMap>",
            )

    return {
        "file": rel,
        "deterministic": effective_shipping.get("Deterministic", "").lower() == "true"
        or effective_shipping.get("DeterministicSourcePaths", "").lower() == "true",
        "shippingDebugStripped": effective_shipping.get("DebugType", "").lower() == "none"
        or effective_shipping.get("WasmNativeDebugSymbols", "").lower() == "false"
        or platform == "android",
    }


# ---------------------------------------------------------------------------
# Python Builder Script Auditor (platform.py & platform_<target>.py)
# ---------------------------------------------------------------------------


def _audit_builder_python(platform: str, rel: str, text: str, collector: _Collector) -> dict[str, object]:
    try:
        tree = ast.parse(text, filename=rel)
    except SyntaxError as exc:
        raise AuditInputError(f"invalid Python syntax in {rel}: {exc}") from exc

    literals = _extract_python_non_docstring_literals(tree)
    all_literal_values = [val for _, val in literals]

    # 1. Hardcoded absolute workspace paths in non-docstring string literals
    for line_no, val in literals:
        _check_hardcoded_paths_in_text(val, platform=platform, rel_file=rel, line=line_no, collector=collector)

    # 2. Must never pass CMAKE_BUILD_TYPE=Debug / RelWithDebInfo or link NovaTrace
    for line_no, val in literals:
        if re.search(r"-DCMAKE_BUILD_TYPE=(?:Debug|RelWithDebInfo)\b", val):
            collector.add(
                "DEBUG_BUILD_TYPE_IN_BUILDER",
                "dev_flags_in_shipping",
                platform,
                rel,
                line_no,
                f"builder must not configure Debug/RelWithDebInfo build: {val!r}",
                val,
            )
        if re.search(r"-DNOVA_(?:GRAPHICS_TRACE|GRAPHICS_TESTS|WORLD_UPDATES)=(?:1|ON|TRUE)\b", val, re.IGNORECASE):
            collector.add(
                "DEV_FLAG_IN_BUILDER",
                "dev_flags_in_shipping",
                platform,
                rel,
                line_no,
                f"builder must not enable dev/trace/test flag: {val!r}",
                val,
            )
        if re.search(r"-DNOVA_LIBRARY_DEVELOPMENT=(?:1|ON|TRUE)\b", val, re.IGNORECASE):
            collector.add(
                "HARDCODED_DEV_PROFILE_IN_BUILDER",
                "dev_flags_in_shipping",
                platform,
                rel,
                line_no,
                f"builder must not hardcode NOVA_LIBRARY_DEVELOPMENT enabled: {val!r}",
                val,
            )
        if re.search(r"\b(?:lib)?nova_trace\.(?:a|lib|so|dylib)\b", val, re.IGNORECASE):
            collector.add(
                "FORBIDDEN_TRACE_ARCHIVE_IN_BUILDER",
                "dev_flags_in_shipping",
                platform,
                rel,
                line_no,
                f"builder must not reference trace archive {val!r}",
                val,
            )
        if re.search(r"(?:^|\s)(?:-c|--configuration)[=:]Debug\b", val):
            collector.add(
                "DEBUG_DOTNET_CONFIG_IN_BUILDER",
                "dev_flags_in_shipping",
                platform,
                rel,
                line_no,
                f"builder must not pass Debug configuration to dotnet: {val!r}",
                val,
            )

    # Check adjacent ("-c", "Debug") / ("--configuration", "Debug") pairs in argument lists/calls
    for node in ast.walk(tree):
        seq: list[ast.expr] | None = None
        if isinstance(node, (ast.List, ast.Tuple)):
            seq = node.elts
        elif isinstance(node, ast.Call):
            seq = node.args
        if not seq:
            continue
        for idx in range(len(seq) - 1):
            a, b = seq[idx], seq[idx + 1]
            if (
                isinstance(a, ast.Constant)
                and isinstance(b, ast.Constant)
                and a.value in ("-c", "--configuration")
                and b.value == "Debug"
            ):
                collector.add(
                    "DEBUG_DOTNET_CONFIG_IN_BUILDER",
                    "dev_flags_in_shipping",
                    platform,
                    rel,
                    getattr(a, "lineno", 1),
                    f"builder must not pass {a.value} Debug to dotnet",
                    f"{a.value} Debug",
                )

    if platform == "shared":
        # platform.py invariants
        if '"sourceMap" not in delivery' not in text and "'sourceMap' not in delivery" not in text:
            collector.add(
                "MISSING_SHIPPING_SOURCEMAP_REJECTION",
                "dev_flags_in_shipping",
                "shared",
                rel,
                1,
                "platform.py must explicitly reject sourceMap in shipping delivery manifests",
            )
        if '"development": 1' not in text or '"shipping": 3' not in text:
            collector.add(
                "MISSING_ABI_PROFILE_SEPARATION",
                "dev_flags_in_shipping",
                "shared",
                rel,
                1,
                "platform.py must keep distinct ABI versions for development (1) and shipping (3)",
            )
        return {"file": rel, "role": "driver"}

    # Per-platform builder checks
    if not any("-DCMAKE_BUILD_TYPE=Release" in val for val in all_literal_values):
        collector.add(
            "MISSING_RELEASE_CMAKE_FLAG",
            "dev_flags_in_shipping",
            platform,
            rel,
            1,
            f"{platform} builder must pass -DCMAKE_BUILD_TYPE=Release to CMake",
        )

    if "NOVA_LIBRARY_DEVELOPMENT" not in text:
        collector.add(
            "MISSING_DEV_FLAG_PROPAGATION",
            "dev_flags_in_shipping",
            platform,
            rel,
            1,
            f"{platform} builder must propagate NOVA_LIBRARY_DEVELOPMENT from profile",
        )

    # Must select ship graphics SDK when development=False
    if "ship" not in all_literal_values and not any("/ship" in v or "ship/" in v for v in all_literal_values):
        collector.add(
            "MISSING_SHIP_GRAPHICS_SDK",
            "dev_flags_in_shipping",
            platform,
            rel,
            1,
            f"{platform} builder must select shipping graphics SDK when development=False",
        )

    # MSBuild node reuse must be disabled for clean/reproducible managed builds
    if "MSBUILDDISABLENODEREUSE" not in text:
        collector.add(
            "MISSING_MSBUILD_ISOLATION",
            "prefix_map_and_reproducibility",
            platform,
            rel,
            1,
            f"{platform} builder must set MSBUILDDISABLENODEREUSE=1",
        )

    # Environment scrubbing & platform-specific reproducibility checks
    if platform in ("web", "android", "ios"):
        for env_var in ("CMAKE_PREFIX_PATH", "CXXFLAGS", "LDFLAGS"):
            if env_var not in all_literal_values:
                collector.add(
                    "MISSING_ENV_SCRUB",
                    "prefix_map_and_reproducibility",
                    platform,
                    rel,
                    1,
                    f"{platform} builder must scrub ambient {env_var} from build environment",
                )
    if platform == "windows":
        for prop in ("UseSharedCompilation=false", "ImportDirectoryBuildProps=false", "ImportDirectoryBuildTargets=false"):
            if not any(prop in val for val in all_literal_values):
                collector.add(
                    "MISSING_WINDOWS_MSBUILD_ISOLATION",
                    "prefix_map_and_reproducibility",
                    platform,
                    rel,
                    1,
                    f"Windows builder must pass -p:{prop}",
                )
    if platform == "web":
        if "def _check_paths(" not in text:
            collector.add(
                "MISSING_WEB_LOCAL_PATH_GATE",
                "prefix_map_and_reproducibility",
                platform,
                rel,
                1,
                "Web builder must enforce _check_paths() local-path scan before publication",
            )
        if not any("-DNDEBUG" in val for val in all_literal_values):
            collector.add(
                "MISSING_WEB_NDEBUG",
                "dev_flags_in_shipping",
                platform,
                rel,
                1,
                "Web builder must pass -DNDEBUG in Release CXX flags",
            )
    if platform == "ios":
        if "def check_shipping_isolation(" not in text:
            collector.add(
                "MISSING_IOS_ISOLATION_GATE",
                "dev_flags_in_shipping",
                platform,
                rel,
                1,
                "iOS builder must enforce check_shipping_isolation() before packaging IPA",
            )

    return {
        "file": rel,
        "releaseBuildEnforced": any("-DCMAKE_BUILD_TYPE=Release" in val for val in all_literal_values),
        "msbuildIsolated": "MSBUILDDISABLENODEREUSE" in text,
    }


# ---------------------------------------------------------------------------
# Additional templates/library/ scan (hardcoded local paths across all files)
# ---------------------------------------------------------------------------


def _audit_remaining_templates(root: Path, already_checked: set[str], collector: _Collector) -> list[str]:
    templates_root = root / "templates/library"
    if not templates_root.exists():
        raise AuditInputError("missing directory: templates/library")
    _reject_symlink(templates_root)
    extra_checked: list[str] = []

    stack = [templates_root]
    files: list[tuple[str, Path]] = []
    while stack:
        cur = stack.pop()
        for child in sorted(cur.iterdir(), key=lambda p: p.name):
            _reject_symlink(child)
            if child.is_dir():
                stack.append(child)
            elif child.is_file():
                rel = child.relative_to(root).as_posix()
                if rel not in already_checked:
                    files.append((rel, child))
    files.sort(key=lambda item: item[0])

    for rel, path in files:
        extra_checked.append(rel)
        parts = Path(rel).parts
        plat = parts[2] if len(parts) >= 3 and parts[2] in PLATFORMS else "shared"
        text = path.read_text(encoding="utf-8-sig", errors="replace")
        suffix = path.suffix.lower()
        if suffix in (".xml", ".in"):
            cleaned = re.sub(r"<!--.*?-->", "", text, flags=re.DOTALL)
            if rel.endswith("AndroidManifest.xml") and re.search(
                r'android:debuggable\s*=\s*"true"', cleaned, re.IGNORECASE
            ):
                collector.add(
                    "ANDROID_MANIFEST_DEBUGGABLE",
                    "dev_flags_in_shipping",
                    "android",
                    rel,
                    1,
                    'AndroidManifest.xml template must not hardcode android:debuggable="true"',
                )
            if rel.endswith("Info.plist.in") and re.search(
                r"<key>\s*get-task-allow\s*</key>\s*<true\s*/>", cleaned, re.IGNORECASE
            ):
                collector.add(
                    "IOS_PLIST_GET_TASK_ALLOW",
                    "dev_flags_in_shipping",
                    "ios",
                    rel,
                    1,
                    "Info.plist.in template must not enable get-task-allow",
                )
            for line_no, line in enumerate(cleaned.splitlines(), start=1):
                _check_hardcoded_paths_in_text(line, platform=plat, rel_file=rel, line=line_no, collector=collector)
        elif suffix in (".cpp", ".hpp", ".h", ".c", ".mm", ".js", ".mjs"):
            for line_no, code in _strip_c_js_comments(text):
                if code.strip():
                    _check_hardcoded_paths_in_text(code, platform=plat, rel_file=rel, line=line_no, collector=collector)
        else:
            cleaned = re.sub(r"<!--.*?-->", "", text, flags=re.DOTALL)
            for line_no, line in enumerate(cleaned.splitlines(), start=1):
                _check_hardcoded_paths_in_text(line, platform=plat, rel_file=rel, line=line_no, collector=collector)
    return extra_checked


# ---------------------------------------------------------------------------
# Main audit orchestrator
# ---------------------------------------------------------------------------


def audit_repo(repo_root: Path) -> dict[str, object]:
    """Run deterministic & shipping build hygiene audit across all 4 platforms."""
    root = Path(repo_root)
    if not root.exists():
        raise AuditInputError(f"missing repo root: {root}")
    _reject_symlink(root)
    if not root.is_dir():
        raise AuditInputError(f"expected directory for repo root: {root}")
    root = root.resolve()

    collector = _Collector()
    checked_files: list[str] = []
    platform_summary: dict[str, dict[str, object]] = {p: {} for p in PLATFORMS}

    # 1. Platform CMake templates
    for plat, rel in PLATFORM_CMAKE_FILES.items():
        text = _read_text(root, rel)
        checked_files.append(rel)
        platform_summary[plat]["cmake"] = _audit_platform_cmake(plat, rel, text, collector)

    # Host CMake template
    host_text = _read_text(root, HOST_CMAKE_FILE)
    checked_files.append(HOST_CMAKE_FILE)
    _audit_host_cmake(HOST_CMAKE_FILE, host_text, collector)

    # 2. Managed .csproj templates
    for plat, rel in PLATFORM_CSPROJ_FILES.items():
        text = _read_text(root, rel)
        checked_files.append(rel)
        platform_summary[plat]["csproj"] = _audit_csproj(plat, rel, text, collector)

    # 3. Platform Python builders
    for plat, rel in PLATFORM_BUILDER_FILES.items():
        text = _read_text(root, rel)
        checked_files.append(rel)
        platform_summary[plat]["builder"] = _audit_builder_python(plat, rel, text, collector)

    # 4. Shared platform driver & Windows deterministic runtime CMake hook
    platform_py_rel, runtime_cmake_rel = SHARED_BUILDER_FILES
    platform_py_text = _read_text(root, platform_py_rel)
    checked_files.append(platform_py_rel)
    driver_meta = _audit_builder_python("shared", platform_py_rel, platform_py_text, collector)

    runtime_cmake_text = _read_text(root, runtime_cmake_rel)
    checked_files.append(runtime_cmake_rel)
    platform_summary["windows"]["runtimeProducer"] = _audit_library_runtime_cmake(
        runtime_cmake_rel, runtime_cmake_text, collector
    )

    # 5. Remaining files under templates/library/
    extra = _audit_remaining_templates(root, set(checked_files), collector)
    checked_files.extend(extra)
    checked_files.sort()

    findings = collector.findings
    by_category: dict[str, int] = {}
    by_platform: dict[str, int] = {}
    for f in findings:
        by_category[f.category] = by_category.get(f.category, 0) + 1
        by_platform[f.platform] = by_platform.get(f.platform, 0) + 1

    return {
        "schema": SCHEMA_VERSION,
        "repoRoot": str(root),
        "status": "PASSED" if not findings else "FAILED",
        "platforms": list(PLATFORMS),
        "checkedFileCount": len(checked_files),
        "checkedFiles": checked_files,
        "platformSummary": platform_summary,
        "driver": driver_meta,
        "findingCount": len(findings),
        "summaryByCategory": dict(sorted(by_category.items())),
        "summaryByPlatform": dict(sorted(by_platform.items())),
        "findings": [f.to_dict() for f in findings],
    }


def _default_repo_root() -> Path:
    return Path(__file__).resolve().parents[3]


def _format_text(report: dict[str, object]) -> str:
    lines = [
        f"deterministic_builds={report['status']} "
        f"platforms={','.join(report['platforms'])} "
        f"files={report['checkedFileCount']} "
        f"findings={report['findingCount']}",
    ]
    for finding in report["findings"]:
        lines.append(
            f"  [{finding['platform']}] {finding['ruleId']} "
            f"{finding['file']}:{finding['line']}: {finding['message']}"
        )
    return "\n".join(lines) + "\n"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=_default_repo_root(),
        help="repository root to audit (default: inferred from script location)",
    )
    parser.add_argument("--json", action="store_true", help="emit full JSON report to stdout")
    parser.add_argument("--out", type=Path, help="optional path to write JSON report")
    parser.add_argument("--quiet", action="store_true", help="suppress stdout output")
    args = parser.parse_args(argv)

    try:
        report = audit_repo(args.repo_root)
    except AuditInputError as exc:
        print(f"deterministic_builds error: {exc}", file=sys.stderr)
        return 2

    rendered_json = json.dumps(report, indent=2, sort_keys=True) + "\n"
    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(rendered_json, encoding="utf-8")

    if not args.quiet:
        sys.stdout.write(rendered_json if args.json else _format_text(report))

    return 0 if report["status"] == "PASSED" else 1


if __name__ == "__main__":
    raise SystemExit(main())
