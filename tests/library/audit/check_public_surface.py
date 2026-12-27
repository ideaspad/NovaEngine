"""SPEC-010 LBAUDIT-01 public header surface auditor for NovaEngine LIB.

Scans all LIB public header directories to verify:
1. Zero ADR-0012 STL leaks (forbidden STL headers, containers/streams/smart
   pointers/exceptions/sync-ABI types, and ``using namespace std``), while
   allowing approved low-level primitives (<stdint.h>, <stddef.h>, <type_traits>,
   <utility> move/forward/swap, <initializer_list>, <limits>, <new>, <atomic>).
2. Zero platform OS / graphics backend / host SDK header or native type leaks
   (Windows/Win32/D3D12, Vulkan/VMA, Emscripten/WebGL, GLES3/EGL/GL,
   Apple/Metal/Cocoa/UIKit, Android NDK/JNI, POSIX/X11/Wayland, HostFXR).
3. Zero legacy runtime_2d / dascript / rmlui / spine leaks (includes or symbols).
4. Strict separation of dev-only / test-only headers from shipping public
   headers (direct & transitive include isolation, dev symbol/macro exclusion,
   and CMake NOVA_SHIPPING gating verification when CMakeLists.txt is present).
5. Public surface hygiene (no private/relative header escapes, no duplicate
   public header paths across roots, no unresolved <nova/...> headers, no
   include cycles, and required header guards).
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

SCHEMA_VERSION = "nova.library.audit.public_surface.v1"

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

HEADER_EXTENSIONS: frozenset[str] = frozenset({
    ".h",
    ".hpp",
    ".hh",
    ".hxx",
    ".inl",
    ".inc",
})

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

KNOWN_GENERATED_PUBLIC_HEADERS: frozenset[str] = frozenset({
    "nova/language.h",
})

# Low-level C / C++ language support headers permitted by ADR-0012 and CPP_STYLE.
ADR0012_ALLOWED_STD_HEADERS: frozenset[str] = frozenset({
    "stdint.h",
    "cstdint",
    "stddef.h",
    "cstddef",
    "stdbool.h",
    "limits.h",
    "climits",
    "float.h",
    "cfloat",
    "limits",
    "inttypes.h",
    "cinttypes",
    "stdarg.h",
    "cstdarg",
    "type_traits",
    "initializer_list",
    "utility",
    "new",
    "compare",
    "version",
    "bit",
    "concepts",
    "atomic",
})

# Forbidden C++ STL / runtime / ABI-unstable standard headers in LIB public surface.
FORBIDDEN_STL_HEADERS: frozenset[str] = frozenset({
    # Containers & views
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
    # Smart pointers, vocabulary & functional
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
    # Streams, formatting & C/C++ stdio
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
    # Algorithms, ranges, iterators, numeric, regex, locale, chrono, fs, random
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
    # Exceptions, RTTI, diagnostics
    "exception",
    "stdexcept",
    "system_error",
    "typeinfo",
    "typeindex",
    "source_location",
    "stacktrace",
    # Platform-ABI-dependent threading/sync objects (forbidden in public ABI headers)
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
    # Vendor-internal STL headers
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

# Forbidden std:: identifiers (ADR-0012 containers/streams/smart pointers/etc.).
FORBIDDEN_STL_SYMBOLS: frozenset[str] = frozenset({
    # Containers & strings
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
    # Smart pointers, allocators, functional & vocabulary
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
    # Streams & formatting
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
    # Filesystem, regex, chrono, locale, random
    "filesystem",
    "regex",
    "smatch",
    "chrono",
    "locale",
    "mt19937",
    "mt19937_64",
    "random_device",
    # Threading / sync ABI types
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
    # Exceptions & RTTI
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
    # Generic STL algorithms / ranges / iterators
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

# Platform OS / GPU backend / windowing / managed host SDK headers.
FORBIDDEN_PLATFORM_HEADERS: frozenset[str] = frozenset({
    # Windows / Win32 / COM / DirectX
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
    # Vulkan / VMA
    "vulkan.h",
    "vk_platform.h",
    "vk_mem_alloc.h",
    # Emscripten / WebAssembly
    "emscripten.h",
    # OpenGL / GLES / EGL
    "gl.h",
    "gl3.h",
    "gl31.h",
    "gl32.h",
    "egl.h",
    "glew.h",
    # Apple / Metal
    "metal.h",
    "targetconditionals.h",
    # Android NDK / JNI
    "android_native_app_glue.h",
    "jni.h",
    # POSIX / Linux / Wayland / X11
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
    # Third-party windowing
    "sdl.h",
    "glfw3.h",
    # Managed host native SDK headers (must stay private in .cpp)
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
    "foundation/",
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

FORBIDDEN_PLATFORM_SYMBOLS: tuple[tuple[str, re.Pattern[str]], ...] = (
    (
        "win32_d3d_symbol",
        re.compile(
            r"\b(?:HWND|HMODULE|HINSTANCE|HANDLE|DWORD|HRESULT|LRESULT|WPARAM|LPARAM|"
            r"LPCWSTR|LPWSTR|LPCSTR|LPSTR|WINAPI|APIENTRY|CALLBACK|"
            r"ID3D12Device|ID3D12CommandList|ID3D12GraphicsCommandList|ID3D12Resource|"
            r"ID3D12CommandQueue|IDXGISwapChain|IDXGIAdapter)\b"
        ),
    ),
    (
        "vulkan_symbol",
        re.compile(
            r"\b(?:VkInstance|VkDevice|VkPhysicalDevice|VkQueue|VkCommandBuffer|"
            r"VkImage|VkBuffer|VkSwapchainKHR|VkSurfaceKHR|VkResult|VK_DEFINE_HANDLE)\b"
        ),
    ),
    (
        "gles_egl_symbol",
        re.compile(
            r"\b(?:GLuint|GLenum|GLint|GLsizei|GLbitfield|GLfloat|"
            r"EGLDisplay|EGLSurface|EGLContext|EGLConfig)\b"
        ),
    ),
    (
        "emscripten_symbol",
        re.compile(
            r"\b(?:EMSCRIPTEN_KEEPALIVE|EMSCRIPTEN_WEBGL_CONTEXT_HANDLE|"
            r"EM_JS|EM_ASM|EM_BOOL)\b"
        ),
    ),
    (
        "metal_objc_symbol",
        re.compile(
            r"(?:@(?:interface|protocol|import)\b|"
            r"\b(?:MTLDevice|MTLCommandQueue|MTLCommandBuffer|MTLTexture|"
            r"MTLRenderPipelineState|CAMetalLayer|NSString|UIView|NSWindow)\b)"
        ),
    ),
    (
        "android_jni_symbol",
        re.compile(
            r"\b(?:ANativeWindow|ANativeActivity|AAssetManager|JNIEnv|jobject|jclass|android_app)\b"
        ),
    ),
    (
        "posix_symbol",
        re.compile(r"\b(?:pthread_t|pthread_mutex_t|pthread_cond_t)\b"),
    ),
    (
        "hostfxr_symbol",
        re.compile(
            r"\b(?:hostfxr_handle|hostfxr_initialize_for_runtime_config_fn|"
            r"load_assembly_and_get_function_pointer_fn)\b"
        ),
    ),
)

# Legacy subsystems forbidden in SPEC-010 LIB public headers.
FORBIDDEN_LEGACY_INCLUDE_PATTERNS: tuple[tuple[str, re.Pattern[str]], ...] = (
    ("legacy_runtime_2d", re.compile(r"(?:^|/)(?:runtime_2d|runtime2d|runtime_app)(?:/|[._]|$)", re.IGNORECASE)),
    ("legacy_dascript", re.compile(r"(?:^|/)(?:dascript|das|script_bridge_das|das_context|das_program)(?:/|[._]|$)", re.IGNORECASE)),
    ("legacy_rmlui", re.compile(r"(?:^|/)(?:rmlui|rml|ui_presentation)(?:/|[._]|$)", re.IGNORECASE)),
    ("legacy_spine", re.compile(r"(?:^|/)(?:spine|spine_2d|spine-c|spine-cpp)(?:/|[._]|$)", re.IGNORECASE)),
)

FORBIDDEN_LEGACY_CODE_PATTERNS: tuple[tuple[str, re.Pattern[str]], ...] = (
    ("legacy_runtime_2d", re.compile(r"\b(?:runtime_2d|runtime2d|Runtime2D|RuntimeApp)\b")),
    (
        "legacy_dascript",
        re.compile(r"\b(?:dascript|daScript|DasScript|das_context|das_program|script_bridge_das)\b"),
    ),
    (
        "legacy_rmlui",
        re.compile(r"(?:\bRml::|\b(?:rmlui|RmlUi|RmlContext|ui_presentation_rmlui)\b)"),
    ),
    (
        "legacy_spine",
        re.compile(r"(?:\bspine::|\b(?:spine_2d|Spine2D|spSkeleton|spAnimationState|spAtlas|spTrackEntry|spine)\b)"),
    ),
)

# Private / internal engine include prefixes that must never appear in public headers.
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

# Dev-only namespaces, macros, and API symbols forbidden inside shipping headers.
FORBIDDEN_DEV_IN_SHIPPING_PATTERNS: tuple[tuple[str, re.Pattern[str]], ...] = (
    (
        "shipping_dev_namespace",
        re.compile(r"\bnova::(?:trace|graphics::test|dev_session|dev)\b|::trace::"),
    ),
    (
        "shipping_dev_macro",
        re.compile(
            r"\b(?:NOVA_GRAPHICS_TRACE|NOVA_GRAPHICS_TESTS|NOVA_WORLD_UPDATES|"
            r"NOVA_DEV_SESSION|NOVA_INSPECT|NOVA_RHI_ENABLE_TEST_HOOKS|"
            r"NOVA_D3D12_LOCAL_RECOVERY_TEST)\b"
        ),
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
class HeaderRecord:
    rel_path: str
    root: str
    include_name: str
    classification: str  # "shipping" or "dev_only"
    includes: tuple[str, ...]

    def to_dict(self) -> dict[str, object]:
        return {
            "rel_path": self.rel_path,
            "root": self.root,
            "include_name": self.include_name,
            "classification": self.classification,
            "includes": list(self.includes),
        }


@dataclass(frozen=True)
class AuditReport:
    schema: str
    repo_root: str
    roots_scanned: tuple[str, ...]
    headers: tuple[HeaderRecord, ...]
    findings: tuple[Finding, ...]

    @property
    def passed(self) -> bool:
        return len(self.findings) == 0

    def to_dict(self) -> dict[str, object]:
        shipping_count = sum(1 for h in self.headers if h.classification == "shipping")
        dev_count = sum(1 for h in self.headers if h.classification == "dev_only")
        by_category: dict[str, int] = {}
        for item in self.findings:
            by_category[item.category] = by_category.get(item.category, 0) + 1
        return {
            "schema": self.schema,
            "passed": self.passed,
            "repo_root": self.repo_root,
            "roots_scanned": list(self.roots_scanned),
            "summary": {
                "total_headers": len(self.headers),
                "shipping_headers": shipping_count,
                "dev_only_headers": dev_count,
                "total_findings": len(self.findings),
                "findings_by_category": dict(sorted(by_category.items())),
            },
            "headers": [h.to_dict() for h in self.headers],
            "findings": [f.to_dict() for f in self.findings],
        }

    def to_text(self) -> str:
        shipping_count = sum(1 for h in self.headers if h.classification == "shipping")
        dev_count = sum(1 for h in self.headers if h.classification == "dev_only")
        lines = [
            f"Public Surface Audit ({self.schema})",
            f"  Roots scanned : {len(self.roots_scanned)}",
            f"  Headers       : {len(self.headers)} ({shipping_count} shipping, {dev_count} dev-only)",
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


def classify_header(root: str, include_name: str) -> str:
    """Classify a public header as 'shipping' or 'dev_only'."""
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


def _is_dev_only_include_target(include_target: str) -> bool:
    norm = _norm_rel(include_target).lower()
    if norm in DEV_ONLY_HEADERS:
        return True
    for pattern in DEV_ONLY_HEADER_PATTERNS:
        if pattern.search(norm):
            return True
    return False


def _match_raw_string_start(source: str, idx: int) -> tuple[int, str] | None:
    """If a C++ raw string literal starts at idx, return (body_start, delimiter)."""
    n = len(source)
    # Match optional encoding prefix: u8, u, U, L followed by R"
    prefix_len = 0
    if source.startswith("u8R\"", idx):
        prefix_len = 4
    elif idx + 2 < n and source[idx] in ("u", "U", "L") and source[idx + 1] == "R" and source[idx + 2] == '"':
        prefix_len = 3
    elif idx + 1 < n and source[idx] == "R" and source[idx + 1] == '"':
        prefix_len = 2
    else:
        return None
    # Make sure prefix wasn't part of a longer identifier.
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
    """Return True if the single quote at idx is a C++14 numeric digit separator."""
    if idx <= 0 or idx + 1 >= len(source):
        return False
    prev_ch = source[idx - 1]
    next_ch = source[idx + 1]
    if not (prev_ch in "0123456789abcdefABCDEF" and next_ch in "0123456789abcdefABCDEF"):
        return False
    # Exclude u8'...' character literals where '8' is preceded by standalone 'u'.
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
            if end == -1:
                out.append(source[i:])
                break
            end_pos = end + len(closing)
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
            # Line comment (respecting trailing backslash continuation).
            out.append("  ")
            i += 2
            while i < n:
                c = source[i]
                if c == "\n":
                    # Check if preceded by backslash (ignoring optional \r).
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


def strip_literals(no_comments: str) -> str:
    """Blank out string/char literals and #include lines while preserving line numbers."""
    # First blank raw string literals so embedded #include lines are not mistaken for directives.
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
        raw = _match_raw_string_start(text, i)
        if raw is not None:
            body_start, delim = raw
            closing = f"){delim}\""
            end = text.find(closing, body_start)
            end_pos = n if end == -1 else end + len(closing)
            for c in text[i:end_pos]:
                out.append("\n" if c == "\n" else " ")
            i = end_pos
            continue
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


def _strip_raw_strings(no_comments: str) -> str:
    """Replace C++ raw string literal bodies with spaces (preserving newlines)."""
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


def _is_plain_regular_file(path: Path) -> bool:
    st = path.lstat()
    if stat.S_ISLNK(st.st_mode):
        return False
    if getattr(st, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0):
        return False
    return stat.S_ISREG(st.st_mode)


def _has_header_guard(no_comments: str) -> bool:
    if _PRAGMA_ONCE_RE.search(no_comments):
        return True
    m = _IFNDEF_GUARD_RE.search(no_comments)
    if not m:
        return False
    macro = m.group(1) or m.group(2)
    return bool(re.search(rf"^\s*#\s*define\s+{re.escape(macro)}\b", no_comments, re.MULTILINE))


def _check_include_target(
    rel_file: str,
    classification: str,
    directive: IncludeDirective,
) -> list[Finding]:
    findings: list[Finding] = []
    if directive.is_import:
        findings.append(
            Finding(
                category="platform_leak",
                rule="objc_import_directive",
                file=rel_file,
                line=directive.line,
                detail="Objective-C '#import' directive is non-portable and forbidden in public headers",
                evidence=directive.raw_target,
            )
        )
    if directive.is_computed:
        findings.append(
            Finding(
                category="surface_hygiene",
                rule="computed_include",
                file=rel_file,
                line=directive.line,
                detail="Computed or macro-expanded #include is forbidden in public headers",
                evidence=directive.raw_target,
            )
        )
        return findings

    raw = directive.raw_target
    if "\\" in raw:
        findings.append(
            Finding(
                category="surface_hygiene",
                rule="backslash_include",
                file=rel_file,
                line=directive.line,
                detail="Backslash path separator in #include is non-portable",
                evidence=raw,
            )
        )
    norm = raw.replace("\\", "/").strip()
    lower = norm.lower()

    # Absolute path check (POSIX /..., Windows C:/..., UNC //...)
    if norm.startswith("/") or re.match(r"^[A-Za-z]:/", norm):
        findings.append(
            Finding(
                category="private_leak",
                rule="absolute_include_path",
                file=rel_file,
                line=directive.line,
                detail="Absolute filesystem path in #include leaks build environment",
                evidence=raw,
            )
        )

    # Path traversal check (..)
    parts = [p for p in norm.split("/") if p]
    if ".." in parts:
        findings.append(
            Finding(
                category="private_leak",
                rule="relative_parent_include",
                file=rel_file,
                line=directive.line,
                detail="Parent-directory traversal (..) in #include escapes public surface",
                evidence=raw,
            )
        )

    # 1. ADR-0012 STL header check
    stl_hit = lower in FORBIDDEN_STL_HEADERS or any(lower.startswith(p) for p in FORBIDDEN_STL_HEADER_PREFIXES)
    if stl_hit:
        findings.append(
            Finding(
                category="stl_leak",
                rule="forbidden_stl_header",
                file=rel_file,
                line=directive.line,
                detail=f"ADR-0012 forbids STL header <{norm}> in LIB public headers",
                evidence=raw,
            )
        )

    # 2. Platform OS / graphics backend / host SDK header check
    platform_hit = lower in FORBIDDEN_PLATFORM_HEADERS or any(
        lower.startswith(p) for p in FORBIDDEN_PLATFORM_HEADER_PREFIXES
    )
    if platform_hit:
        findings.append(
            Finding(
                category="platform_leak",
                rule="forbidden_platform_header",
                file=rel_file,
                line=directive.line,
                detail=f"Platform OS/backend/SDK header '{norm}' must not leak into public headers",
                evidence=raw,
            )
        )

    # 3. Legacy subsystem include check
    for rule_name, pattern in FORBIDDEN_LEGACY_INCLUDE_PATTERNS:
        if pattern.search(lower):
            findings.append(
                Finding(
                    category="legacy_leak",
                    rule=rule_name,
                    file=rel_file,
                    line=directive.line,
                    detail=f"Legacy subsystem header '{norm}' must not be included by LIB public headers",
                    evidence=raw,
                )
            )

    # 4. Internal / private engine directory include check
    if not stl_hit and not platform_hit:
        for prefix in FORBIDDEN_PRIVATE_INCLUDE_PREFIXES:
            if lower.startswith(prefix) or f"/{prefix}" in lower:
                findings.append(
                    Finding(
                        category="private_leak",
                        rule="forbidden_private_header",
                        file=rel_file,
                        line=directive.line,
                        detail=f"Private/internal header '{norm}' must not be included by public headers",
                        evidence=raw,
                    )
                )
                break

    # 5. Direct shipping -> dev-only include check
    if classification == "shipping" and _is_dev_only_include_target(norm):
        findings.append(
            Finding(
                category="dev_separation",
                rule="shipping_includes_dev_header",
                file=rel_file,
                line=directive.line,
                detail=f"Shipping public header must not include dev/test header '{norm}'",
                evidence=raw,
            )
        )

    return findings


def _check_code_body(
    rel_file: str,
    classification: str,
    code_only: str,
) -> list[Finding]:
    findings: list[Finding] = []

    # 1. ADR-0012 STL symbols, using namespace std, and std namespace aliases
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
                    detail=f"ADR-0012 forbids STL symbol 'std::{ident}' in LIB public headers",
                    evidence=m.group(0),
                )
            )

    # 2. Platform OS / GPU native types & macros
    for rule_name, pattern in FORBIDDEN_PLATFORM_SYMBOLS:
        for m in pattern.finditer(code_only):
            findings.append(
                Finding(
                    category="platform_leak",
                    rule=rule_name,
                    file=rel_file,
                    line=_line_number_at(code_only, m.start()),
                    detail=f"Platform-specific native type/macro '{m.group(0)}' leaks OS/backend ABI",
                    evidence=m.group(0),
                )
            )

    # 3. Legacy runtime_2d / dascript / rmlui / spine references
    for rule_name, pattern in FORBIDDEN_LEGACY_CODE_PATTERNS:
        for m in pattern.finditer(code_only):
            findings.append(
                Finding(
                    category="legacy_leak",
                    rule=rule_name,
                    file=rel_file,
                    line=_line_number_at(code_only, m.start()),
                    detail=f"Legacy subsystem identifier '{m.group(0)}' is forbidden in LIB public headers",
                    evidence=m.group(0),
                )
            )

    # 4. Dev-only namespaces, macros, and API symbols inside shipping headers
    if classification == "shipping":
        for rule_name, pattern in FORBIDDEN_DEV_IN_SHIPPING_PATTERNS:
            for m in pattern.finditer(code_only):
                findings.append(
                    Finding(
                        category="dev_separation",
                        rule=rule_name,
                        file=rel_file,
                        line=_line_number_at(code_only, m.start()),
                        detail=f"Dev/test-only identifier '{m.group(0)}' must not appear in shipping public header",
                        evidence=m.group(0),
                    )
                )

    return findings


def _strip_cmake_comments_and_brackets(text: str) -> str:
    """Strip CMake # comments and bracket arguments [=[...]=] preserving line numbers."""
    out: list[str] = []
    i = 0
    n = len(text)
    while i < n:
        # Bracket comment #[=[...]=] or bracket argument [=[...]=]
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


_CMAKE_CMD_RE = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)\s*\(([^)]*)\)", re.DOTALL)


def _check_cmake_dev_gating(
    repo_root: Path,
    root_rel: str,
    dev_headers: Sequence[HeaderRecord],
) -> list[Finding]:
    """Verify sibling CMakeLists.txt guards dev-only headers with NOVA_SHIPPING."""
    if not dev_headers:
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
                category="dev_separation",
                rule="dev_root_missing_shipping_guard" if is_dev_root else "dev_header_missing_shipping_guard",
                file=cmake_rel,
                line=1,
                detail=(
                    "CMakeLists.txt exposing dev/test public headers must enforce a "
                    "NOVA_SHIPPING FATAL_ERROR guard"
                ),
                evidence=", ".join(h.include_name for h in dev_headers),
            )
        )

    if is_dev_root:
        # The entire package is dev-only and guarded at configure time above.
        return findings

    # For mixed roots, dev-only headers must NEVER be exposed unconditionally
    # (outside an if(...) block) in target_sources / set / list(APPEND) / install.
    dev_names = {h.include_name.lower(): h.include_name for h in dev_headers}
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
            for lower_inc, orig_inc in dev_names.items():
                if lower_inc in body_norm:
                    findings.append(
                        Finding(
                            category="dev_separation",
                            rule="dev_header_unconditional_in_cmake",
                            file=cmake_rel,
                            line=_line_number_at(stripped, m.start()),
                            detail=(
                                f"Dev/test header '{orig_inc}' is referenced unconditionally in "
                                f"'{cmd}(...)' outside an if(...) guard"
                            ),
                            evidence=orig_inc,
                        )
                    )

    return findings


def _check_include_graph(
    headers_by_inc: dict[str, HeaderRecord],
    edges: dict[str, list[tuple[str, int]]],
) -> list[Finding]:
    """Validate <nova/...> resolution, transitive shipping->dev isolation, and acyclicity."""
    findings: list[Finding] = []

    # 1. Check that all <nova/...> includes resolve to a known public or generated header.
    for inc_name, record in sorted(headers_by_inc.items()):
        for target, line in edges.get(inc_name, []):
            target_lower = target.lower()
            if target_lower.startswith("nova/"):
                if target_lower not in headers_by_inc and target_lower not in KNOWN_GENERATED_PUBLIC_HEADERS:
                    findings.append(
                        Finding(
                            category="surface_hygiene",
                            rule="unresolved_public_include",
                            file=record.rel_path,
                            line=line,
                            detail=f"Included public header '<{target}>' was not found in LIB public roots",
                            evidence=target,
                        )
                    )

    # 2. Transitive shipping -> dev-only include check.
    for inc_name, record in sorted(headers_by_inc.items()):
        if record.classification != "shipping":
            continue
        visited: set[str] = {inc_name}
        # Queue of (current_inc, chain, root_line)
        stack: list[tuple[str, list[str], int]] = []
        for target, line in edges.get(inc_name, []):
            tl = target.lower()
            if tl in headers_by_inc:
                stack.append((tl, [inc_name, tl], line))
        reported_targets: set[str] = set()
        while stack:
            curr, chain, root_line = stack.pop()
            curr_rec = headers_by_inc[curr]
            if curr_rec.classification == "dev_only":
                if len(chain) == 2:
                    if not _is_dev_only_include_target(curr) and curr not in reported_targets:
                        reported_targets.add(curr)
                        findings.append(
                            Finding(
                                category="dev_separation",
                                rule="shipping_includes_dev_header",
                                file=record.rel_path,
                                line=root_line,
                                detail=(
                                    f"Shipping public header must not include dev/test header "
                                    f"'{curr_rec.include_name}'"
                                ),
                                evidence=curr_rec.include_name,
                            )
                        )
                elif curr not in reported_targets:
                    reported_targets.add(curr)
                    findings.append(
                        Finding(
                            category="dev_separation",
                            rule="shipping_transitive_dev_include",
                            file=record.rel_path,
                            line=root_line,
                            detail=(
                                f"Shipping public header transitively includes dev/test header "
                                f"'{curr_rec.include_name}'"
                            ),
                            evidence=" -> ".join(chain),
                        )
                    )
                continue
            if curr in visited:
                continue
            visited.add(curr)
            for nxt, _ in edges.get(curr, []):
                nl = nxt.lower()
                if nl in headers_by_inc and nl not in visited:
                    stack.append((nl, chain + [nl], root_line))

    # 3. Include cycle detection across public headers.
    color: dict[str, int] = {}  # 0=unvisited, 1=visiting, 2=done
    reported_cycles: set[tuple[str, ...]] = set()

    def dfs(node: str, path: list[str], line_map: list[int]) -> None:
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
                            category="surface_hygiene",
                            rule="public_include_cycle",
                            file=rec.rel_path,
                            line=line,
                            detail="Cyclic #include detected among LIB public headers",
                            evidence=" -> ".join(cycle),
                        )
                    )
            elif state == 0:
                dfs(tl, path + [tl], line_map + [line])
        color[node] = 2

    for inc_name in sorted(headers_by_inc):
        if color.get(inc_name, 0) == 0:
            dfs(inc_name, [inc_name], [0])

    return findings


def audit_public_surface(
    repo_root: Path,
    roots: Sequence[str] = PUBLIC_HEADER_ROOTS,
    *,
    check_cmake_gating: bool = True,
    require_all_roots: bool = True,
) -> AuditReport:
    """Scan all configured LIB public header roots and return an AuditReport."""
    resolved_root = Path(repo_root).resolve()
    norm_roots = tuple(_norm_rel(r) for r in roots)
    findings: list[Finding] = []
    headers: list[HeaderRecord] = []
    headers_by_inc: dict[str, HeaderRecord] = {}
    edges: dict[str, list[tuple[str, int]]] = {}
    dev_by_root: dict[str, list[HeaderRecord]] = {r: [] for r in norm_roots}

    for root_rel in norm_roots:
        root_dir = resolved_root / root_rel
        if not root_dir.exists() or not root_dir.is_dir():
            if require_all_roots:
                findings.append(
                    Finding(
                        category="surface_hygiene",
                        rule="missing_public_root",
                        file=root_rel,
                        line=0,
                        detail=f"Configured LIB public header root does not exist: {root_rel}",
                        evidence=root_rel,
                    )
                )
            continue

        discovered = sorted(
            p for p in root_dir.rglob("*")
            if p.suffix.lower() in HEADER_EXTENSIONS
        )
        if not discovered and require_all_roots:
            findings.append(
                Finding(
                    category="surface_hygiene",
                    rule="empty_public_root",
                    file=root_rel,
                    line=0,
                    detail=f"Configured LIB public header root contains no headers: {root_rel}",
                    evidence=root_rel,
                )
            )
            continue

        for path in discovered:
            rel_file = _norm_rel(str(path.relative_to(resolved_root)))
            if not _is_plain_regular_file(path):
                findings.append(
                    Finding(
                        category="surface_hygiene",
                        rule="non_regular_header",
                        file=rel_file,
                        line=0,
                        detail="Symlinked or non-regular file is forbidden in LIB public roots",
                        evidence=rel_file,
                    )
                )
                continue

            include_name = _norm_rel(str(path.relative_to(root_dir)))
            classification = classify_header(root_rel, include_name)

            try:
                raw_text = path.read_bytes().decode("utf-8")
            except UnicodeDecodeError as exc:
                findings.append(
                    Finding(
                        category="surface_hygiene",
                        rule="invalid_utf8",
                        file=rel_file,
                        line=0,
                        detail=f"Public header is not valid UTF-8: {exc}",
                        evidence=rel_file,
                    )
                )
                continue

            no_comments = strip_comments(raw_text)
            directives = extract_includes(no_comments)
            code_only = strip_literals(no_comments)

            if not _has_header_guard(no_comments):
                findings.append(
                    Finding(
                        category="surface_hygiene",
                        rule="missing_header_guard",
                        file=rel_file,
                        line=1,
                        detail="Public header must declare '#pragma once' or an #ifndef/#define include guard",
                        evidence=include_name,
                    )
                )

            norm_includes: list[str] = []
            edge_list: list[tuple[str, int]] = []
            for directive in directives:
                findings.extend(_check_include_target(rel_file, classification, directive))
                if not directive.is_computed:
                    norm_target = directive.raw_target.replace("\\", "/").strip()
                    norm_includes.append(norm_target)
                    edge_list.append((norm_target, directive.line))

            findings.extend(_check_code_body(rel_file, classification, code_only))

            record = HeaderRecord(
                rel_path=rel_file,
                root=root_rel,
                include_name=include_name,
                classification=classification,
                includes=tuple(norm_includes),
            )
            headers.append(record)
            if classification == "dev_only":
                dev_by_root[root_rel].append(record)

            inc_key = include_name.lower()
            if inc_key in headers_by_inc:
                existing = headers_by_inc[inc_key]
                findings.append(
                    Finding(
                        category="surface_hygiene",
                        rule="duplicate_public_header_path",
                        file=rel_file,
                        line=0,
                        detail=(
                            f"Duplicate public include path '{include_name}' collides with "
                            f"'{existing.rel_path}'"
                        ),
                        evidence=include_name,
                    )
                )
            else:
                headers_by_inc[inc_key] = record
                edges[inc_key] = edge_list

    findings.extend(_check_include_graph(headers_by_inc, edges))

    if check_cmake_gating:
        for root_rel in norm_roots:
            findings.extend(_check_cmake_dev_gating(resolved_root, root_rel, dev_by_root[root_rel]))

    sorted_headers = tuple(sorted(headers, key=lambda h: h.rel_path))
    sorted_findings = tuple(
        sorted(findings, key=lambda f: (f.file, f.line, f.category, f.rule, f.evidence))
    )
    return AuditReport(
        schema=SCHEMA_VERSION,
        repo_root=_norm_rel(str(resolved_root)),
        roots_scanned=norm_roots,
        headers=sorted_headers,
        findings=sorted_findings,
    )


def default_repo_root() -> Path:
    return Path(__file__).resolve().parents[3]


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Audit NovaEngine SPEC-010 LIB public headers for STL, platform, legacy, and dev-only leaks."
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
        help="Do not fail if one of the configured roots is absent or empty.",
    )
    args = parser.parse_args(argv)

    roots: Iterable[str] = args.roots if args.roots else PUBLIC_HEADER_ROOTS
    report = audit_public_surface(
        args.repo_root,
        tuple(roots),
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
