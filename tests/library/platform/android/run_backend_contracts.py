"""Zero-STL C++20 contract test runner for Android GLES3 & Vulkan backends.

Audits engine/rendering/library/src/{gles3.cpp,vulkan.cpp},
engine/rendering/rhi/backends/vulkan/vulkan_requirements.hpp,
engine/rendering/library/CMakeLists.txt, and
tests/library/platform/android/test_gles3_vulkan_backend_contracts.cpp for:
  1. ADR-0012 zero-STL compliance (+ synthetic negative detector self-tests)
  2. Strict compile/source isolation (zero silent Vulkan <-> GLES3 fallback)
  3. Live C++20 MSVC/Clang/GCC compilation & execution across 5 isolated binaries:
     - standalone (pure contracts, zero external headers)
     - vulkan_requirements (real vulkan_requirements.hpp admission policy)
     - gles3_live (real gles3.cpp with zero Vulkan headers in include path)
     - vulkan_live (real vulkan.cpp + vulkan_requirements.hpp with zero GLES3 headers)
     - vulkan_validation (same backend with validation explicitly enabled)
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

if __package__:
    from .run_native_activity_contracts import _discover_compiler
else:
    from run_native_activity_contracts import _discover_compiler

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]

TEST_SOURCE = HERE / "test_gles3_vulkan_backend_contracts.cpp"
GLES3_SOURCE = ROOT / "engine/rendering/library/src/gles3.cpp"
VULKAN_SOURCE = ROOT / "engine/rendering/library/src/vulkan.cpp"
VULKAN_REQ_DIR = ROOT / "engine/rendering/rhi/backends/vulkan"
VULKAN_REQ_HEADER = VULKAN_REQ_DIR / "vulkan_requirements.hpp"
RENDERING_CMAKE = ROOT / "engine/rendering/library/CMakeLists.txt"

FORBIDDEN_STL_HEADERS = frozenset({
    "algorithm", "any", "array", "bitset", "chrono", "codecvt", "complex",
    "deque", "exception", "expected", "filesystem", "flat_map", "flat_set",
    "format", "forward_list", "fstream", "functional", "future", "iomanip",
    "ios", "iosfwd", "iostream", "istream", "iterator", "list", "locale",
    "map", "mdspan", "memory", "multimap", "multiset", "numeric", "optional",
    "ostream", "print", "queue", "random", "ranges", "regex", "set",
    "shared_mutex", "span", "sstream", "stack", "stdexcept", "streambuf",
    "string", "string_view", "strstream", "system_error", "thread", "tuple",
    "typeinfo", "unordered_map", "unordered_set", "valarray", "variant",
    "vector",
})

ALLOWED_STD_PRIMITIVES = frozenset({
    "nothrow", "nothrow_t", "move", "forward", "swap", "exchange", "declval",
    "initializer_list", "numeric_limits", "atomic", "atomic_flag",
    "memory_order", "memory_order_relaxed", "memory_order_consume",
    "memory_order_acquire", "memory_order_release", "memory_order_acq_rel",
    "memory_order_seq_cst", "mutex", "recursive_mutex", "unique_lock",
    "lock_guard", "condition_variable", "size_t", "ptrdiff_t", "nullptr_t",
    "max_align_t", "byte", "int8_t", "int16_t", "int32_t", "int64_t",
    "uint8_t", "uint16_t", "uint32_t", "uint64_t", "intptr_t", "uintptr_t",
    "integral_constant", "true_type", "false_type", "void_t",
})

ALLOWED_STD_PREFIXES = (
    "is_", "enable_if", "conditional", "remove_", "add_", "decay",
    "underlying_type", "make_signed", "make_unsigned",
)


def _strip_comments_and_strings(code: str) -> str:
    out: list[str] = []
    i = 0
    n = len(code)
    while i < n:
        ch = code[i]
        nxt = code[i + 1] if i + 1 < n else ""
        if ch == "/" and nxt == "/":
            i += 2
            while i < n and code[i] != "\n":
                i += 1
        elif ch == "/" and nxt == "*":
            i += 2
            while i + 1 < n and not (code[i] == "*" and code[i + 1] == "/"):
                if code[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
        elif ch in ('"', "'"):
            quote = ch
            out.append(" ")
            i += 1
            while i < n and code[i] != quote:
                if code[i] == "\\" and i + 1 < n:
                    if code[i + 1] == "\n":
                        out.append("\n")
                    i += 2
                    continue
                if code[i] == "\n":
                    out.append("\n")
                i += 1
            i += 1
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def audit_zero_stl_text(label: str, text: str, *, allow_primitives: bool) -> list[str]:
    violations: list[str] = []
    for lineno, raw_line in enumerate(text.splitlines(), start=1):
        stripped = raw_line.strip()
        if stripped.startswith("//") or stripped.startswith("/*"):
            continue
        m = re.match(r'#\s*include\s*[<"]([^>"]+)[>"]', stripped)
        if m:
            hdr = m.group(1).strip()
            if hdr in FORBIDDEN_STL_HEADERS:
                violations.append(f"{label}:{lineno}: forbidden STL header <{hdr}>")

    joined = re.sub(r"\\\r?\n", "", text)
    cleaned = _strip_comments_and_strings(joined)
    for lineno, line in enumerate(cleaned.splitlines(), start=1):
        if re.search(r"\busing\s+namespace\s+std\b", line):
            violations.append(f"{label}:{lineno}: forbidden 'using namespace std'")
        if re.search(r"^\s*import\s+std(?:\.compat)?\s*;", line):
            violations.append(f"{label}:{lineno}: forbidden C++20 'import std'")
        for m in re.finditer(r"\bstd\s*::\s*([A-Za-z_][A-Za-z0-9_]*)", line):
            sym = m.group(1)
            if not allow_primitives:
                violations.append(f"{label}:{lineno}: forbidden std::{sym} in strict zero-STL test")
                continue
            if sym in ALLOWED_STD_PRIMITIVES or sym.startswith(ALLOWED_STD_PREFIXES):
                continue
            violations.append(f"{label}:{lineno}: forbidden STL symbol std::{sym}")
    return violations


def audit_zero_stl_files() -> dict:
    targets = [
        (TEST_SOURCE, False),
        (GLES3_SOURCE, True),
        (VULKAN_SOURCE, True),
        (VULKAN_REQ_HEADER, True),
    ]
    violations: list[str] = []
    checked: list[str] = []
    for path, allow_primitives in targets:
        if not path.is_file():
            raise FileNotFoundError(f"missing source file: {path}")
        rel = path.relative_to(ROOT).as_posix()
        checked.append(rel)
        violations.extend(audit_zero_stl_text(rel, path.read_text(encoding="utf-8"), allow_primitives=allow_primitives))

    negatives = [
        ("#include <vector>\n", True),
        ("#include <string>\n", True),
        ("std::unique_ptr<int> p;\n", True),
        ("using namespace std;\n", True),
        ("import std;\n", True),
        ("std/*x*/::map<int,int> m;\n", True),
        ("auto* p = new (std::nothrow) int;\n", False),
    ]
    for idx, (sample, allow_prim) in enumerate(negatives):
        if not audit_zero_stl_text(f"neg_{idx}", sample, allow_primitives=allow_prim):
            raise RuntimeError(f"STL detector missed negative sample #{idx}: {sample!r}")

    if violations:
        raise RuntimeError("ADR-0012 zero-STL violations detected:\n  " + "\n  ".join(violations))
    return {"checkedFiles": checked, "violations": 0, "negativeSelfTestsPassed": len(negatives)}


def audit_backend_isolation() -> dict:
    """Verify gles3.cpp, vulkan.cpp, and CMakeLists.txt enforce strict zero-fallback isolation."""
    gles_text = GLES3_SOURCE.read_text(encoding="utf-8")
    vk_text = VULKAN_SOURCE.read_text(encoding="utf-8")
    cmake_text = RENDERING_CMAKE.read_text(encoding="utf-8")

    gles_code = _strip_comments_and_strings(gles_text)
    vk_code = _strip_comments_and_strings(vk_text)

    if re.search(r'\b(vulkan|Vulkan|VkInstance|VkDevice|libvulkan)\b', gles_code):
        raise RuntimeError("gles3.cpp contains forbidden Vulkan symbol/reference")
    if re.search(r'#\s*include\s*[<"][^>"]*vulkan[^>"]*[>"]', gles_text, re.I):
        raise RuntimeError("gles3.cpp includes a Vulkan header")

    if re.search(r'\b(gles3|Gles3|EGL|eglGet|libGLESv3)\b', vk_code):
        raise RuntimeError("vulkan.cpp contains forbidden GLES3/EGL symbol/reference")
    if re.search(r'#\s*include\s*[<"][^>"]*(gles|egl)[^>"]*[>"]', vk_text, re.I):
        raise RuntimeError("vulkan.cpp includes a GLES/EGL header")

    if 'NOVA_ANDROID_BACKEND STREQUAL "gles3"' not in cmake_text or 'NOVA_ANDROID_BACKEND STREQUAL "vulkan"' not in cmake_text:
        raise RuntimeError("engine/rendering/library/CMakeLists.txt missing mutually exclusive Android backend branches")
    if 'NOVA_ANDROID_BACKEND must be gles3 or vulkan' not in cmake_text:
        raise RuntimeError("engine/rendering/library/CMakeLists.txt missing fail-closed Android backend check")

    return {
        "gles3HasVulkanRefs": False,
        "vulkanHasGles3Refs": False,
        "cmakeMutuallyExclusive": True,
    }


def _write_common_shims(shim_dir: Path) -> None:
    (shim_dir / "android").mkdir(parents=True, exist_ok=True)

    (shim_dir / "android/native_window.h").write_text(
        """#pragma once

#include <stdint.h>

struct ANativeWindow {
    int32_t width = 0;
    int32_t height = 0;
};
""",
        encoding="utf-8",
    )

    (shim_dir / "android/log.h").write_text(
        """#pragma once

#define ANDROID_LOG_INFO 4
#define ANDROID_LOG_ERROR 6

int __android_log_print(int prio, const char* tag, const char* fmt, ...) noexcept;
""",
        encoding="utf-8",
    )

    (shim_dir / "graphics_internal.hpp").write_text(
        """#pragma once

#include <new>
#include <stddef.h>
#include <stdint.h>
#include <utility>

namespace nova {

enum class Status : uint32_t {
    Ok, Pending, Unsupported, Unavailable, Invalid, Stale, Capacity, Conflict,
    Cancelled, Failed, Incompatible, WrongThread, Reentrant
};

enum class ErrorCode : uint32_t {
    None, UnsupportedPlatform, OutOfCapacity, OutOfMemory, DeviceLost, SurfaceLost,
    InvalidHandle, InvalidArgument, InvalidState, InternalError
};

struct Error {
    ErrorCode code = ErrorCode::None;
};

template <typename T>
class Result {
public:
    Result(T&& value) noexcept : m_ok(true), m_value(std::move(value)) {}
    Result(const T& value) noexcept : m_ok(true), m_value(value) {}
    Result(Error error) noexcept : m_ok(false), m_error(error) {}

    [[nodiscard]] bool IsOk() const noexcept { return m_ok; }
    [[nodiscard]] bool IsErr() const noexcept { return !m_ok; }
    [[nodiscard]] T& Value() noexcept { return m_value; }
    [[nodiscard]] const T& Value() const noexcept { return m_value; }
    [[nodiscard]] const Error& GetError() const noexcept { return m_error; }

private:
    bool m_ok = false;
    T m_value{};
    Error m_error{};
};

template <>
class Result<void> {
public:
    Result() noexcept : m_ok(true) {}
    Result(Error error) noexcept : m_ok(false), m_error(error) {}

    [[nodiscard]] bool IsOk() const noexcept { return m_ok; }
    [[nodiscard]] bool IsErr() const noexcept { return !m_ok; }
    [[nodiscard]] const Error& GetError() const noexcept { return m_error; }

private:
    bool m_ok = true;
    Error m_error{};
};

struct AllocatorContext {
    void* (*allocFn)(size_t bytes, size_t align) noexcept = nullptr;
    void (*freeFn)(void* ptr, size_t bytes, size_t align) noexcept = nullptr;

    [[nodiscard]] bool IsValid() const noexcept { return allocFn != nullptr && freeFn != nullptr; }
    [[nodiscard]] void* AllocateRaw(size_t bytes, size_t align) const noexcept {
        return allocFn ? allocFn(bytes, align) : nullptr;
    }
    bool DeallocateRaw(void* ptr, size_t bytes, size_t align) const noexcept {
        if (freeFn && ptr) {
            freeFn(ptr, bytes, align);
            return true;
        }
        return false;
    }
};

template <typename T>
class Unique {
public:
    Unique() noexcept = default;
    Unique(T* ptr, AllocatorContext alloc) noexcept : m_ptr(ptr), m_alloc(alloc) {}
    ~Unique() noexcept { Reset(); }

    Unique(const Unique&) = delete;
    Unique& operator=(const Unique&) = delete;

    Unique(Unique&& other) noexcept : m_ptr(other.m_ptr), m_alloc(other.m_alloc) {
        other.m_ptr = nullptr;
        other.m_alloc = {};
    }
    Unique& operator=(Unique&& other) noexcept {
        if (this != &other) {
            Reset();
            m_ptr = other.m_ptr;
            m_alloc = other.m_alloc;
            other.m_ptr = nullptr;
            other.m_alloc = {};
        }
        return *this;
    }

    void Reset() noexcept {
        if (m_ptr) {
            m_ptr->~T();
            (void)m_alloc.DeallocateRaw(m_ptr, sizeof(T), alignof(T));
            m_ptr = nullptr;
        }
    }

    [[nodiscard]] T* Release() noexcept {
        T* out = m_ptr;
        m_ptr = nullptr;
        return out;
    }
    [[nodiscard]] T* Get() const noexcept { return m_ptr; }
    [[nodiscard]] T* operator->() const noexcept { return m_ptr; }
    [[nodiscard]] explicit operator bool() const noexcept { return m_ptr != nullptr; }

private:
    T* m_ptr = nullptr;
    AllocatorContext m_alloc{};
};

template <typename T, typename... Args>
[[nodiscard]] Unique<T> MakeUnique(AllocatorContext alloc, Args&&... args) noexcept {
    void* mem = alloc.AllocateRaw(sizeof(T), alignof(T));
    if (!mem) {
        return {};
    }
    T* obj = ::new (mem) T(std::forward<Args>(args)...);
    return Unique<T>(obj, alloc);
}

template <typename T>
struct Span {
    T* data = nullptr;
    size_t size = 0;
};

namespace rhi {

struct Extent2D {
    uint32_t width = 0;
    uint32_t height = 0;
};

enum class SurfaceState : uint32_t { Active, Lost };
enum class Format : uint32_t { RGBA8Unorm };

class ISurface {
public:
    virtual ~ISurface() noexcept = default;
    [[nodiscard]] virtual Extent2D Extent() const noexcept = 0;
    [[nodiscard]] virtual SurfaceState State() const noexcept = 0;
    [[nodiscard]] virtual Format PreferredFormat() const noexcept = 0;
    virtual void Recover() noexcept = 0;
};

struct SwapchainHandle {
    uint64_t id = 0;
    [[nodiscard]] explicit operator bool() const noexcept { return id != 0; }
    constexpr bool operator==(const SwapchainHandle&) const noexcept = default;
};

struct TextureHandle {
    uint64_t id = 0;
    constexpr bool operator==(const TextureHandle&) const noexcept = default;
};

struct TextureViewHandle {
    uint64_t id = 0;
    constexpr bool operator==(const TextureViewHandle&) const noexcept = default;
};

struct SubmissionToken {
    uint64_t value = 0;
    uint32_t epoch = 0;
    [[nodiscard]] bool MatchesEpoch(uint32_t expected) const noexcept { return epoch == expected; }
};

struct SwapchainImage {
    bool valid = false;
    uint32_t epoch = 0;
    uint32_t imageIndex = 0;
    TextureHandle texture{};
    TextureViewHandle view{};
};

[[nodiscard]] inline bool IsValidSwapchainImage(const SwapchainImage& image, uint32_t epoch) noexcept {
    return image.valid && image.epoch == epoch;
}

struct SwapchainDesc {
    const char* label = nullptr;
    ISurface* surface = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    Format format = Format::RGBA8Unorm;
    uint32_t imageCount = 3;
    bool vsync = true;
};

class IDevice {
public:
    virtual ~IDevice() noexcept = default;
};

} // namespace rhi

namespace graphics {

struct Surface {
    void* window = nullptr;
    const char* canvas = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t target = 1;
    uint64_t generation = 1;
};

struct Pixels {
    uint8_t* rgba = nullptr;
    uint64_t bytes = 0;
};

namespace detail {

struct Backend {
    void* host = nullptr;
    rhi::IDevice* gpu = nullptr;
    rhi::SwapchainHandle chain{};
    bool (*pollShutdown)(Backend&) noexcept = nullptr;
    uint32_t adapterVendor = 0;
    uint32_t adapterDevice = 0;
};

Status OpenBackend(Backend&, AllocatorContext, const Surface&) noexcept;
void CloseBackend(Backend&) noexcept;
Status ResizeTarget(Backend&, const Surface&) noexcept;
Status AcquireTarget(Backend&, rhi::SwapchainImage&) noexcept;
Status PresentTarget(Backend&, const rhi::SwapchainImage&, rhi::SubmissionToken) noexcept;
Status ReadPixels(Backend&, const rhi::SwapchainImage&, Pixels) noexcept;
bool ConfirmLost(Backend&) noexcept;

} // namespace detail
} // namespace graphics
} // namespace nova
""",
        encoding="utf-8",
    )


def _write_gles3_shims(shim_dir: Path) -> Path:
    _write_common_shims(shim_dir)

    (shim_dir / "backend_contract_stubs.hpp").write_text(
        """#pragma once

#include "graphics_internal.hpp"
#include <stdint.h>

namespace nova::backend_stubs {

enum class GlesRollbackMode : uint32_t {
    RestoreOk,
    RestoreError,
    RestoreMismatchedExtent,
    ContextLostOnReconfigure,
};

void Reset() noexcept;
nova::AllocatorContext TestAllocator() noexcept;
uint32_t LiveAllocations() noexcept;

void SetGlesCreateError(nova::ErrorCode code) noexcept;
void SetGlesCreateSwapchainError(nova::ErrorCode code) noexcept;
void SetGlesResizeSurfaceError(nova::ErrorCode code) noexcept;
void SetGlesReconfigureError(nova::ErrorCode code) noexcept;
void SetGlesReportedExtent(uint32_t width, uint32_t height, uint32_t queries) noexcept;
void SetGlesResumeError(nova::ErrorCode code) noexcept;
void SetGlesBusy(bool busy) noexcept;
uint32_t GlesResumeCalls() noexcept;
void* GlesResumeWindow() noexcept;
const char* GlesSurfaceLog() noexcept;
const char* GlesContextLog() noexcept;
uint32_t GlesContextLogCount() noexcept;
void SetGlesRollbackBehavior(GlesRollbackMode mode) noexcept;

uint32_t GlesCreateSwapchainCalls() noexcept;
uint32_t GlesResizeSurfaceCalls() noexcept;
uint32_t GlesReconfigureCalls() noexcept;
uint32_t GlesCurrentSurfaceWidth() noexcept;
uint32_t GlesCurrentSurfaceHeight() noexcept;
uint32_t GlesSurfaceExtentWidth() noexcept;
uint32_t GlesSurfaceExtentHeight() noexcept;

} // namespace nova::backend_stubs
""",
        encoding="utf-8",
    )

    (shim_dir / "gles3_device.hpp").write_text(
        """#pragma once

#include "graphics_internal.hpp"

namespace nova::rhi::gles3 {

struct Gles3DeviceDesc {
    void* nativeWindow = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    bool depth = false;
    bool stencil = false;
};

struct Gles3ContextInfo {
    bool isRealAndroidEgl = true;
    bool isPbuffer = false;
    bool contextLost = false;
    uint32_t surfaceWidth = 0;
    uint32_t surfaceHeight = 0;
    char vendor[128] = "Test";
    char renderer[256] = {'G', 'P', 'U', 34, 92, static_cast<char>(0xc3), static_cast<char>(0xa9)};
    char version[128] = "OpenGL ES 3.2";
};

class Gles3Device final : public IDevice {
public:
    Gles3Device(uint32_t width, uint32_t height) noexcept;
    ~Gles3Device() noexcept override = default;

    [[nodiscard]] static Result<Unique<Gles3Device>> Create(AllocatorContext alloc,
                                                            const Gles3DeviceDesc& desc) noexcept;

    [[nodiscard]] bool IsLost() const noexcept;
    [[nodiscard]] const Gles3ContextInfo& GetContextInfo() const noexcept;
    void Poll() noexcept;
    [[nodiscard]] uint64_t CompletedSubmissionValue() const noexcept;
    [[nodiscard]] SubmissionToken LastSubmittedToken() const noexcept;
    [[nodiscard]] uint32_t GetEpoch() const noexcept;

    [[nodiscard]] Result<SwapchainHandle> CreateSwapchain(const SwapchainDesc& desc) noexcept;
    [[nodiscard]] Result<void> DestroySwapchain(SwapchainHandle chain) noexcept;
    [[nodiscard]] Result<void> ResumeSurface(void* window, uint32_t width, uint32_t height) noexcept;
    [[nodiscard]] Result<void> ResizeSurface(uint32_t width, uint32_t height) noexcept;
    [[nodiscard]] Result<void> ReconfigureSwapchain(SwapchainHandle chain, uint32_t width, uint32_t height) noexcept;
    [[nodiscard]] Result<SwapchainImage> AcquireNextImage(SwapchainHandle chain) noexcept;
    [[nodiscard]] Result<void> Present(SwapchainHandle chain, const SwapchainImage& image,
                                       SubmissionToken token) noexcept;
    [[nodiscard]] Result<void> ReadTextureRGBA8TopLeft(TextureHandle texture, uint32_t mip,
                                                       Span<uint8_t> out) noexcept;

private:
    Gles3ContextInfo m_info{};
    ISurface* m_surface = nullptr;
    bool m_lost = false;
    uint32_t m_epoch = 1;
    uint64_t m_submitted = 0;
    uint64_t m_completed = 0;
};

} // namespace nova::rhi::gles3
""",
        encoding="utf-8",
    )

    stubs_cpp = shim_dir / "gles3_contract_stubs.cpp"
    stubs_cpp.write_text(
        """#include "backend_contract_stubs.hpp"
#include "gles3_device.hpp"

#include <android/log.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
uint32_t g_liveAllocs = 0;

nova::ErrorCode g_createErr = nova::ErrorCode::None;
nova::ErrorCode g_createSwapchainErr = nova::ErrorCode::None;
nova::ErrorCode g_resizeSurfaceErr = nova::ErrorCode::None;
nova::ErrorCode g_reconfigureErr = nova::ErrorCode::None;
nova::backend_stubs::GlesRollbackMode g_rollbackMode = nova::backend_stubs::GlesRollbackMode::RestoreOk;

uint32_t g_createSwapchainCalls = 0;
uint32_t g_resizeSurfaceCalls = 0;
uint32_t g_reconfigureCalls = 0;
uint32_t g_surfaceW = 0;
uint32_t g_surfaceH = 0;
nova::rhi::Extent2D g_chain{};
nova::rhi::Extent2D g_stale{};
uint32_t g_staleQueries = 0;
uint32_t g_resumeCalls = 0;
void* g_resumeWindow = nullptr;
nova::ErrorCode g_resumeErr = nova::ErrorCode::None;
bool g_busy = false;
char g_surfaceLog[256]{};
char g_contextLog[2048]{};
uint32_t g_contextLogCount = 0;

void ReportExtent(nova::rhi::gles3::Gles3ContextInfo& info, uint32_t width, uint32_t height) noexcept {
    if (g_staleQueries) {
        --g_staleQueries;
        width = g_stale.width;
        height = g_stale.height;
    }
    info.surfaceWidth = width;
    info.surfaceHeight = height;
    g_surfaceW = width;
    g_surfaceH = height;
}

const nova::rhi::ISurface* g_boundSurface = nullptr;

void* StubAlloc(size_t bytes, size_t /*align*/) noexcept {
    void* ptr = malloc(bytes);
    if (ptr) {
        ++g_liveAllocs;
    }
    return ptr;
}

void StubFree(void* ptr, size_t /*bytes*/, size_t /*align*/) noexcept {
    if (ptr) {
        if (g_liveAllocs > 0) {
            --g_liveAllocs;
        }
        free(ptr);
    }
}
} // namespace

int __android_log_print(int priority, const char* tag, const char* fmt, ...) noexcept {
    const bool context = strncmp(fmt, "NOVA_GLES3 ", 11) == 0;
    va_list args;
    va_start(args, fmt);
    const int count = context ? vsnprintf(g_contextLog, sizeof(g_contextLog), fmt, args)
                              : vsnprintf(g_surfaceLog, sizeof(g_surfaceLog), fmt, args);
    va_end(args);
    if (context && priority == ANDROID_LOG_INFO && tag && strcmp(tag, "NovaGraphics") == 0) {
        ++g_contextLogCount;
    }
    return count;
}

namespace nova::rhi::gles3 {

Gles3Device::Gles3Device(uint32_t width, uint32_t height) noexcept {
    ReportExtent(m_info, width, height);
}

Result<Unique<Gles3Device>> Gles3Device::Create(AllocatorContext alloc, const Gles3DeviceDesc& desc) noexcept {
    if (g_createErr != ErrorCode::None) {
        const ErrorCode err = g_createErr;
        g_createErr = ErrorCode::None;
        return Error{err};
    }
    auto dev = MakeUnique<Gles3Device>(alloc, desc.width, desc.height);
    if (!dev) {
        return Error{ErrorCode::OutOfMemory};
    }
    return dev;
}

bool Gles3Device::IsLost() const noexcept { return m_lost; }
const Gles3ContextInfo& Gles3Device::GetContextInfo() const noexcept { return m_info; }
void Gles3Device::Poll() noexcept {
    if (!g_busy) {
        m_completed = m_submitted;
    }
}
uint64_t Gles3Device::CompletedSubmissionValue() const noexcept { return m_completed; }
SubmissionToken Gles3Device::LastSubmittedToken() const noexcept { return {m_submitted, m_epoch}; }
uint32_t Gles3Device::GetEpoch() const noexcept { return m_epoch; }

Result<SwapchainHandle> Gles3Device::CreateSwapchain(const SwapchainDesc& desc) noexcept {
    ++g_createSwapchainCalls;
    if (g_createSwapchainErr != ErrorCode::None) {
        const ErrorCode err = g_createSwapchainErr;
        g_createSwapchainErr = ErrorCode::None;
        return Error{err};
    }
    g_chain = {desc.width, desc.height};
    m_surface = desc.surface;
    g_boundSurface = desc.surface;
    return SwapchainHandle{1u};
}

Result<void> Gles3Device::DestroySwapchain(SwapchainHandle /*chain*/) noexcept {
    g_boundSurface = nullptr;
    return {};
}

Result<void> Gles3Device::ResumeSurface(void* window, uint32_t width, uint32_t height) noexcept {
    ++g_resumeCalls;
    g_resumeWindow = window;
    if (g_resumeErr != ErrorCode::None) {
        const ErrorCode err = g_resumeErr;
        g_resumeErr = ErrorCode::None;
        if (err == ErrorCode::DeviceLost) {
            m_info.contextLost = true;
            m_lost = true;
        }
        return Error{err};
    }
    ReportExtent(m_info, width, height);
    return {};
}

Result<void> Gles3Device::ResizeSurface(uint32_t width, uint32_t height) noexcept {
    ++g_resizeSurfaceCalls;
    if (g_resizeSurfaceErr != ErrorCode::None) {
        const ErrorCode err = g_resizeSurfaceErr;
        g_resizeSurfaceErr = ErrorCode::None;
        return Error{err};
    }
    // Second call during a failed ReconfigureSwapchain is the rollback call.
    if (g_resizeSurfaceCalls == 2u && g_reconfigureCalls > 0u) {
        if (g_rollbackMode == backend_stubs::GlesRollbackMode::RestoreError) {
            return Error{ErrorCode::SurfaceLost};
        }
        if (g_rollbackMode == backend_stubs::GlesRollbackMode::RestoreMismatchedExtent) {
            m_info.surfaceWidth = width + 16u;
            m_info.surfaceHeight = height;
            g_surfaceW = m_info.surfaceWidth;
            g_surfaceH = m_info.surfaceHeight;
            return {};
        }
    }
    ReportExtent(m_info, width, height);
    return {};
}

Result<void> Gles3Device::ReconfigureSwapchain(SwapchainHandle /*chain*/, uint32_t width, uint32_t height) noexcept {
    ++g_reconfigureCalls;
    if (g_reconfigureErr != ErrorCode::None) {
        const ErrorCode err = g_reconfigureErr;
        g_reconfigureErr = ErrorCode::None;
        if (g_rollbackMode == backend_stubs::GlesRollbackMode::ContextLostOnReconfigure) {
            m_info.contextLost = true;
            m_lost = true;
        }
        return Error{err};
    }
    g_chain = {width, height};
    return {};
}

Result<SwapchainImage> Gles3Device::AcquireNextImage(SwapchainHandle /*chain*/) noexcept {
    return SwapchainImage{true, m_epoch, 0u, TextureHandle{10u}, TextureViewHandle{20u}};
}

Result<void> Gles3Device::Present(SwapchainHandle /*chain*/, const SwapchainImage& /*image*/,
                                  SubmissionToken token) noexcept {
    // Mirror the live texture-vs-EGL extent guard in Gles3Device::Present.
    if (g_chain.width != m_info.surfaceWidth || g_chain.height != m_info.surfaceHeight) {
        return Error{ErrorCode::SurfaceLost};
    }
    m_submitted = token.value;
    return {};
}

Result<void> Gles3Device::ReadTextureRGBA8TopLeft(TextureHandle /*texture*/, uint32_t /*mip*/,
                                                  Span<uint8_t> /*out*/) noexcept {
    return {};
}

} // namespace nova::rhi::gles3

namespace nova::backend_stubs {

void Reset() noexcept {
    g_liveAllocs = 0;
    g_createErr = ErrorCode::None;
    g_createSwapchainErr = ErrorCode::None;
    g_resizeSurfaceErr = ErrorCode::None;
    g_reconfigureErr = ErrorCode::None;
    g_rollbackMode = GlesRollbackMode::RestoreOk;
    g_createSwapchainCalls = 0;
    g_resizeSurfaceCalls = 0;
    g_reconfigureCalls = 0;
    g_surfaceW = 0;
    g_surfaceH = 0;
    g_staleQueries = 0;
    g_resumeCalls = 0;
    g_resumeWindow = nullptr;
    g_resumeErr = ErrorCode::None;
    g_busy = false;
    g_surfaceLog[0] = 0;
    g_contextLog[0] = 0;
    g_contextLogCount = 0;
    g_chain = {};
    g_boundSurface = nullptr;
}

AllocatorContext TestAllocator() noexcept { return {StubAlloc, StubFree}; }
uint32_t LiveAllocations() noexcept { return g_liveAllocs; }
void SetGlesCreateError(ErrorCode code) noexcept { g_createErr = code; }
void SetGlesCreateSwapchainError(ErrorCode code) noexcept { g_createSwapchainErr = code; }
void SetGlesResizeSurfaceError(ErrorCode code) noexcept { g_resizeSurfaceErr = code; }
void SetGlesReconfigureError(ErrorCode code) noexcept { g_reconfigureErr = code; }
void SetGlesRollbackBehavior(GlesRollbackMode mode) noexcept { g_rollbackMode = mode; }
void SetGlesReportedExtent(uint32_t width, uint32_t height, uint32_t queries) noexcept {
    g_stale = {width, height};
    g_staleQueries = queries;
}
void SetGlesResumeError(ErrorCode code) noexcept { g_resumeErr = code; }
void SetGlesBusy(bool busy) noexcept { g_busy = busy; }
uint32_t GlesResumeCalls() noexcept { return g_resumeCalls; }
void* GlesResumeWindow() noexcept { return g_resumeWindow; }
const char* GlesSurfaceLog() noexcept { return g_surfaceLog; }
const char* GlesContextLog() noexcept { return g_contextLog; }
uint32_t GlesContextLogCount() noexcept { return g_contextLogCount; }
uint32_t GlesCreateSwapchainCalls() noexcept { return g_createSwapchainCalls; }
uint32_t GlesResizeSurfaceCalls() noexcept { return g_resizeSurfaceCalls; }
uint32_t GlesReconfigureCalls() noexcept { return g_reconfigureCalls; }
uint32_t GlesCurrentSurfaceWidth() noexcept { return g_surfaceW; }
uint32_t GlesCurrentSurfaceHeight() noexcept { return g_surfaceH; }
uint32_t GlesSurfaceExtentWidth() noexcept { return g_boundSurface ? g_boundSurface->Extent().width : 0u; }
uint32_t GlesSurfaceExtentHeight() noexcept { return g_boundSurface ? g_boundSurface->Extent().height : 0u; }

} // namespace nova::backend_stubs
""",
        encoding="utf-8",
    )
    return stubs_cpp


def _write_vulkan_shims(shim_dir: Path) -> Path:
    _write_common_shims(shim_dir)
    (shim_dir / "backends/vulkan").mkdir(parents=True, exist_ok=True)

    (shim_dir / "backend_contract_stubs.hpp").write_text(
        """#pragma once

#include "graphics_internal.hpp"
#include "vulkan_requirements.hpp"
#include <stdint.h>

namespace nova::backend_stubs {

void Reset() noexcept;
nova::AllocatorContext TestAllocator() noexcept;
uint32_t LiveAllocations() noexcept;

uint32_t LogCount() noexcept;
const char* LogLine(uint32_t index) noexcept;
uint32_t LogCountAtSwapchainCreate() noexcept;

bool VulkanLogChannel(uint32_t index, bool success) noexcept;
void SetVulkanProbe(uint32_t loaderApi, uint32_t instanceAvailable, const nova::rhi::vulkan::Adapter& adapter,
                    uint32_t imageCount, uint32_t surfaceTransform,
                    nova::rhi::vulkan::PathRequest request = nova::rhi::vulkan::PathRequest::Auto) noexcept;
void SetVulkanCreateSwapchainError(nova::ErrorCode code) noexcept;
void SetVulkanReconfigureError(nova::ErrorCode code) noexcept;
void SetVulkanBusy(bool busy, bool fenceBusy) noexcept;
uint32_t VulkanAcquireCalls() noexcept;

uint32_t VulkanCreateSwapchainCalls() noexcept;
uint32_t VulkanSurfaceExtentWidth() noexcept;
uint32_t VulkanSurfaceExtentHeight() noexcept;

} // namespace nova::backend_stubs
""",
        encoding="utf-8",
    )

    (shim_dir / "backends/vulkan/vulkan_device.hpp").write_text(
        """#pragma once

#include "graphics_internal.hpp"
#include "vulkan_requirements.hpp"

namespace nova::rhi {

struct VulkanDiagnostics {
    vulkan::Startup startup{};
    uint32_t imageCount = 0;
    uint32_t surfaceTransform = 0;
};

class VulkanDevice final : public IDevice {
public:
    explicit VulkanDevice(AllocatorContext alloc) noexcept;
    ~VulkanDevice() noexcept override = default;

    [[nodiscard]] Result<void> Open(void* window, ISurface& surface, VulkanDiagnostics& diagnostics,
                                    bool validation = true) noexcept;
    [[nodiscard]] bool IsLost() const noexcept;
    void Poll() noexcept;
    [[nodiscard]] uint64_t CompletedSubmissionValue() const noexcept;
    [[nodiscard]] SubmissionToken LastSubmittedToken() const noexcept;
    [[nodiscard]] uint32_t GetEpoch() const noexcept;

    [[nodiscard]] Result<SwapchainHandle> CreateSwapchain(const SwapchainDesc& desc) noexcept;
    [[nodiscard]] Result<void> DestroySwapchain(SwapchainHandle chain) noexcept;
    [[nodiscard]] Result<bool> TryReconfigureSwapchain(SwapchainHandle, uint32_t, uint32_t, SwapchainImage&) noexcept;
    [[nodiscard]] Result<bool> TryAcquireNextImage(SwapchainHandle, SwapchainImage&) noexcept;
    [[nodiscard]] Result<void> Present(SwapchainHandle chain, const SwapchainImage& image,
                                       SubmissionToken token) noexcept;
    [[nodiscard]] Result<void> Readback(TextureHandle source, Span<uint8_t> bytes) noexcept;

private:
    VulkanDiagnostics* m_diagnostics = nullptr;
    SwapchainImage m_current{};
    uint64_t m_generation = 0;
    bool m_drained = false;
    bool m_lost = false;
    uint32_t m_epoch = 1;
    uint64_t m_submitted = 0;
    uint64_t m_completed = 0;
};

} // namespace nova::rhi
""",
        encoding="utf-8",
    )

    stubs_cpp = shim_dir / "vulkan_contract_stubs.cpp"
    stubs_cpp.write_text(
        """#include "backend_contract_stubs.hpp"
#include "backends/vulkan/vulkan_device.hpp"

#include <android/log.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr uint32_t kMaxLogs = 64;
constexpr uint32_t kMaxLogLine = 1024;

char g_logs[kMaxLogs][kMaxLogLine]{};
int g_graphicsPriority[kMaxLogs]{};
uint32_t g_logCount = 0;
uint32_t g_logCountAtSwapchain = UINT32_MAX;
uint32_t g_liveAllocs = 0;

uint32_t g_loaderApi = 0;
uint32_t g_instanceAvailable = 0;
nova::rhi::vulkan::Adapter g_adapter{};
nova::rhi::vulkan::PathRequest g_request = nova::rhi::vulkan::PathRequest::Auto;
bool g_busy = false;
bool g_fenceBusy = false;
uint32_t g_acquireCalls = 0;
uint32_t g_imageCount = 0;
uint32_t g_transform = 0;

nova::ErrorCode g_createSwapchainErr = nova::ErrorCode::None;
nova::ErrorCode g_reconfigureErr = nova::ErrorCode::None;
uint32_t g_createSwapchainCalls = 0;
const nova::rhi::ISurface* g_boundSurface = nullptr;

void* StubAlloc(size_t bytes, size_t /*align*/) noexcept {
    void* ptr = malloc(bytes);
    if (ptr) {
        ++g_liveAllocs;
    }
    return ptr;
}

void StubFree(void* ptr, size_t /*bytes*/, size_t /*align*/) noexcept {
    if (ptr) {
        if (g_liveAllocs > 0) {
            --g_liveAllocs;
        }
        free(ptr);
    }
}
} // namespace

int __android_log_print(int priority, const char* tag, const char* fmt, ...) noexcept {
    if (g_logCount < kMaxLogs && fmt) {
        g_graphicsPriority[g_logCount] = tag && strcmp(tag, "NovaGraphics") == 0 ? priority : 0;
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(g_logs[g_logCount], kMaxLogLine, fmt, ap);
        va_end(ap);
        g_logs[g_logCount][kMaxLogLine - 1] = '\\0';
        ++g_logCount;
    }
    return 0;
}

namespace nova::rhi {

VulkanDevice::VulkanDevice(AllocatorContext /*alloc*/) noexcept {}

Result<void> VulkanDevice::Open(void* /*window*/, ISurface& /*surface*/, VulkanDiagnostics& diagnostics,
                                bool validation) noexcept {
    diagnostics = {};
    auto& s = diagnostics.startup;
    s.loaderVersion = g_loaderApi;
    s.requestedPath = g_request;
    s.CheckInstance(g_instanceAvailable, validation);
    if (s.hasFailure) {
        return Error{ErrorCode::UnsupportedPlatform};
    }
    s.enabledInstanceExtensions = s.InstanceExtensionsToEnable();
    s.stage = vulkan::Stage::Adapters;
    s.adapterCount = 2;
    // Keep adapter zero ineligible so indexing it instead of the selected GPU is observable.
    s.Record({});
    s.Record(g_adapter);
    if (!s.CanCreateDevice()) {
        s.FailAt(vulkan::Stage::Adapters);
        return Error{ErrorCode::UnsupportedPlatform};
    }
    s.enabledDeviceFeatures = s.DeviceFeaturesToEnable();
    s.MarkReady();
    m_diagnostics = &diagnostics;
    return {};
}

bool VulkanDevice::IsLost() const noexcept { return m_lost; }
void VulkanDevice::Poll() noexcept { m_completed = m_submitted; }
uint64_t VulkanDevice::CompletedSubmissionValue() const noexcept { return m_completed; }
SubmissionToken VulkanDevice::LastSubmittedToken() const noexcept { return {m_submitted, m_epoch}; }
uint32_t VulkanDevice::GetEpoch() const noexcept { return m_epoch; }

Result<SwapchainHandle> VulkanDevice::CreateSwapchain(const SwapchainDesc& desc) noexcept {
    g_logCountAtSwapchain = g_logCount;
    ++g_createSwapchainCalls;
    if (g_createSwapchainErr != ErrorCode::None) {
        const ErrorCode err = g_createSwapchainErr;
        g_createSwapchainErr = ErrorCode::None;
        return Error{err};
    }
    // The actual WSI image count can differ from the requested minimum.
    if (!m_diagnostics) {
        return Error{ErrorCode::InvalidState};
    }
    m_diagnostics->imageCount = g_imageCount;
    m_diagnostics->surfaceTransform = g_transform;
    g_boundSurface = desc.surface;
    return SwapchainHandle{1u};
}

Result<void> VulkanDevice::DestroySwapchain(SwapchainHandle /*chain*/) noexcept {
    g_boundSurface = nullptr;
    return {};
}

Result<bool> VulkanDevice::TryReconfigureSwapchain(SwapchainHandle, uint32_t, uint32_t, SwapchainImage& held) noexcept {
    if (held.valid != m_current.valid || (held.valid && held.texture != m_current.texture)) {
        return Error{ErrorCode::InvalidHandle};
    }
    if (g_busy) {
        return false;
    }
    if (held.valid && !m_drained) {
        m_drained = true;
        return false;
    }
    if (g_reconfigureErr != ErrorCode::None) {
        const ErrorCode err = g_reconfigureErr;
        g_reconfigureErr = ErrorCode::None;
        return Error{err};
    }
    held = m_current = {};
    m_drained = false;
    ++m_generation;
    return true;
}

Result<bool> VulkanDevice::TryAcquireNextImage(SwapchainHandle, SwapchainImage& held) noexcept {
    if (held.valid != m_current.valid || (held.valid && held.texture != m_current.texture)) {
        return Error{ErrorCode::InvalidHandle};
    }
    if (g_busy) {
        return false;
    }
    if (!held.valid) {
        ++g_acquireCalls;
        held = m_current = {true, m_epoch, 0u, TextureHandle{11u + m_generation}, TextureViewHandle{21u + m_generation}};
    }
    return !g_fenceBusy;
}

Result<void> VulkanDevice::Present(SwapchainHandle, const SwapchainImage& image, SubmissionToken token) noexcept {
    if (!m_current.valid || image.texture != m_current.texture || g_fenceBusy) {
        return Error{ErrorCode::InvalidHandle};
    }
    m_current = {};
    m_drained = false;
    m_submitted = token.value;
    return {};
}

Result<void> VulkanDevice::Readback(TextureHandle /*source*/, Span<uint8_t> /*bytes*/) noexcept {
    return {};
}

} // namespace nova::rhi

namespace nova::backend_stubs {

void Reset() noexcept {
    g_logCount = 0;
    g_logCountAtSwapchain = UINT32_MAX;
    g_liveAllocs = 0;
    g_loaderApi = 0;
    g_instanceAvailable = 0;
    g_adapter = {};
    g_request = rhi::vulkan::PathRequest::Auto;
    g_busy = false;
    g_fenceBusy = false;
    g_acquireCalls = 0;
    g_imageCount = 0;
    g_transform = 0;
    g_createSwapchainErr = ErrorCode::None;
    g_reconfigureErr = ErrorCode::None;
    g_createSwapchainCalls = 0;
    g_boundSurface = nullptr;
}

AllocatorContext TestAllocator() noexcept { return {StubAlloc, StubFree}; }
uint32_t LiveAllocations() noexcept { return g_liveAllocs; }
uint32_t LogCount() noexcept { return g_logCount; }
const char* LogLine(uint32_t index) noexcept { return index < g_logCount ? g_logs[index] : nullptr; }
uint32_t LogCountAtSwapchainCreate() noexcept { return g_logCountAtSwapchain; }

bool VulkanLogChannel(uint32_t index, bool success) noexcept {
    return index < g_logCount && g_graphicsPriority[index] == (success ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR);
}

void SetVulkanProbe(uint32_t loaderApi, uint32_t instanceAvailable, const rhi::vulkan::Adapter& adapter,
                    uint32_t imageCount, uint32_t surfaceTransform, rhi::vulkan::PathRequest request) noexcept {
    g_request = request;
    g_loaderApi = loaderApi;
    g_instanceAvailable = instanceAvailable;
    g_adapter = adapter;
    g_imageCount = imageCount;
    g_transform = surfaceTransform;
}

void SetVulkanCreateSwapchainError(ErrorCode code) noexcept { g_createSwapchainErr = code; }
void SetVulkanReconfigureError(ErrorCode code) noexcept { g_reconfigureErr = code; }
void SetVulkanBusy(bool busy, bool fenceBusy) noexcept { g_busy = busy; g_fenceBusy = fenceBusy; }
uint32_t VulkanAcquireCalls() noexcept { return g_acquireCalls; }
uint32_t VulkanCreateSwapchainCalls() noexcept { return g_createSwapchainCalls; }
uint32_t VulkanSurfaceExtentWidth() noexcept { return g_boundSurface ? g_boundSurface->Extent().width : 0u; }
uint32_t VulkanSurfaceExtentHeight() noexcept { return g_boundSurface ? g_boundSurface->Extent().height : 0u; }

} // namespace nova::backend_stubs
""",
        encoding="utf-8",
    )
    return stubs_cpp


def _compile(kind: str, compiler: str, env: dict[str, str], *,
             sources: list[Path], includes: list[Path], defines: list[str],
             out_exe: Path, obj_dir: Path) -> None:
    obj_dir.mkdir(parents=True, exist_ok=True)
    if kind == "msvc":
        cmd = [
            compiler, "/nologo", "/std:c++20", "/W4", "/WX", "/permissive-",
            "/GR-", "/EHs-c-", "/utf-8", "/D_HAS_EXCEPTIONS=0", "/D_CRT_SECURE_NO_WARNINGS",
            f"/Fo{obj_dir}\\", f"/Fe{out_exe}",
        ]
        for inc in includes:
            cmd.append(f"/I{inc}")
        for d in defines:
            cmd.append(f"/D{d}")
        cmd.extend(str(s) for s in sources)
    else:
        cmd = [
            compiler, "-std=c++20", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
            "-fno-exceptions", "-fno-rtti", "-o", str(out_exe),
        ]
        for inc in includes:
            cmd.extend(["-I", str(inc)])
        for d in defines:
            cmd.append(f"-D{d}")
        cmd.extend(str(s) for s in sources)

    proc = subprocess.run(cmd, cwd=obj_dir, env=env, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(
            f"Compile failed ({out_exe.name}, exit {proc.returncode}):\n"
            f"CMD: {' '.join(cmd)}\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
        )


def _run_suite(exe: Path, suite: str) -> dict:
    proc = subprocess.run([str(exe), suite], capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(
            f"Suite {exe.name}::{suite} failed (exit {proc.returncode}):\n"
            f"STDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
        )
    m = re.search(r"SUITE\s+\S+:\s+assertions=(\d+)\s+failures=(\d+)", proc.stdout)
    if not m or int(m.group(2)) != 0:
        raise RuntimeError(f"Unexpected output from {exe.name}::{suite}: {proc.stdout!r}")
    return {"suite": suite, "assertions": int(m.group(1)), "failures": int(m.group(2))}


def run_all_backend_contracts() -> dict:
    stl_report = audit_zero_stl_files()
    isolation_report = audit_backend_isolation()

    with tempfile.TemporaryDirectory(prefix="nova_android_backend_contracts_") as tmp:
        work = Path(tmp)
        kind, compiler, env = _discover_compiler(work)
        exe_suffix = ".exe" if os.name == "nt" else ""

        results: dict[str, list[dict]] = {}
        total_assertions = 0

        # 1. Standalone pure build (zero external headers).
        standalone_exe = work / f"standalone{exe_suffix}"
        _compile(
            kind, compiler, env,
            sources=[TEST_SOURCE],
            includes=[],
            defines=[],
            out_exe=standalone_exe,
            obj_dir=work / "obj-standalone",
        )
        res = _run_suite(standalone_exe, "pure")
        total_assertions += res["assertions"]
        results["standalone"] = [res]

        # 2. Real vulkan_requirements.hpp build (no mock stubs needed).
        vkreq_exe = work / f"vulkan_requirements{exe_suffix}"
        _compile(
            kind, compiler, env,
            sources=[TEST_SOURCE],
            includes=[VULKAN_REQ_DIR],
            defines=["NOVA_BACKEND_CONTRACT_VULKAN_REQ=1"],
            out_exe=vkreq_exe,
            obj_dir=work / "obj-vkreq",
        )
        vkreq_res: list[dict] = []
        for suite in ("pure", "vulkan_requirements"):
            r = _run_suite(vkreq_exe, suite)
            total_assertions += r["assertions"]
            vkreq_res.append(r)
        results["vulkan_requirements"] = vkreq_res

        # 3. Live GLES3 backend build: byte-for-byte copy of gles3.cpp with ZERO Vulkan headers in include path.
        gles_shims = work / "shims-gles3"
        gles_stubs_cpp = _write_gles3_shims(gles_shims)
        gles_copy = gles_shims / "gles3.cpp"
        shutil.copyfile(GLES3_SOURCE, gles_copy)
        if gles_copy.read_bytes() != GLES3_SOURCE.read_bytes():
            raise RuntimeError("gles3.cpp copy diverged from source")
        gles_exe = work / f"gles3_live{exe_suffix}"
        _compile(
            kind, compiler, env,
            sources=[TEST_SOURCE, gles_copy, gles_stubs_cpp],
            includes=[gles_shims],
            defines=["NOVA_BACKEND_CONTRACT_GLES3=1"],
            out_exe=gles_exe,
            obj_dir=work / "obj-gles3",
        )
        gles_res: list[dict] = []
        for suite in ("pure", "gles3_backend"):
            r = _run_suite(gles_exe, suite)
            total_assertions += r["assertions"]
            gles_res.append(r)
        results["gles3_live"] = gles_res

        # 4. Live Vulkan backend build: byte-for-byte copy of vulkan.cpp + real vulkan_requirements.hpp, ZERO GLES3 headers.
        vk_shims = work / "shims-vulkan"
        vk_stubs_cpp = _write_vulkan_shims(vk_shims)
        vk_copy = vk_shims / "vulkan.cpp"
        shutil.copyfile(VULKAN_SOURCE, vk_copy)
        if vk_copy.read_bytes() != VULKAN_SOURCE.read_bytes():
            raise RuntimeError("vulkan.cpp copy diverged from source")
        vk_exe = work / f"vulkan_live{exe_suffix}"
        _compile(
            kind, compiler, env,
            sources=[TEST_SOURCE, vk_copy, vk_stubs_cpp],
            includes=[vk_shims, VULKAN_REQ_DIR],
            defines=["NOVA_BACKEND_CONTRACT_VULKAN=1"],
            out_exe=vk_exe,
            obj_dir=work / "obj-vulkan",
        )
        vk_res: list[dict] = []
        for suite in ("pure", "vulkan_requirements", "vulkan_backend"):
            r = _run_suite(vk_exe, suite)
            total_assertions += r["assertions"]
            vk_res.append(r)
        results["vulkan_live"] = vk_res

        # 5. Let the adapter supply the actual validation flag in a separate binary.
        validation_exe = work / f"vulkan_validation{exe_suffix}"
        _compile(
            kind, compiler, env,
            sources=[TEST_SOURCE, vk_copy, vk_stubs_cpp],
            includes=[vk_shims, VULKAN_REQ_DIR],
            defines=["NOVA_BACKEND_CONTRACT_VULKAN=1", "NOVA_GRAPHICS_TESTS=1"],
            out_exe=validation_exe,
            obj_dir=work / "obj-vulkan-validation",
        )
        validation = _run_suite(validation_exe, "vulkan_validation")
        total_assertions += validation["assertions"]
        results["vulkan_validation"] = [validation]

        return {
            "status": "PASSED",
            "compiler": {"kind": kind, "executable": compiler},
            "stlAudit": stl_report,
            "isolationAudit": isolation_report,
            "targets": results,
            "totalAssertions": total_assertions,
        }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true", help="Emit JSON report only")
    args = parser.parse_args(argv)
    try:
        report = run_all_backend_contracts()
    except Exception as exc:
        print(f"Android backend contract check FAILED: {exc}", file=sys.stderr)
        return 1

    print(json.dumps(report, indent=2, sort_keys=True))
    if not args.json:
        print(
            f"OK Android GLES3/Vulkan backend contracts PASSED: {report['totalAssertions']} assertions, "
            f"0 STL violations across {len(report['stlAudit']['checkedFiles'])} files, "
            f"{len(report['targets'])} isolated targets verified."
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
