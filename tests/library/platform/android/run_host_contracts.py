"""Zero-STL C++20 contract test runner & ADR-0012 auditor for the Android host.

Audits tests/library/platform/android/test_host_state_machine.cpp,
shells/android/library/host.cpp, and shells/android/library/native_activity.cpp
for ADR-0012 zero-STL compliance and flag-bitmask consistency, then compiles
and executes both:
  1. Standalone zero-STL build of test_host_state_machine.cpp
  2. Full live integration builds linking test_host_state_machine.cpp with
     shells/android/library/host.cpp, shells/android/library/native_activity.cpp
     (native builds), and engine/library/src/runtime.cpp across all 4 variants:
       gles3/native, vulkan/native, gles3/managed, vulkan/managed.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

if __package__:
    from .run_native_activity_contracts import _discover_compiler
else:
    from run_native_activity_contracts import _discover_compiler

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]

TEST_SOURCE = HERE / "test_host_state_machine.cpp"
HOST_SOURCE = ROOT / "shells/android/library/host.cpp"
NATIVE_ACTIVITY_SOURCE = ROOT / "shells/android/library/native_activity.cpp"
RUNTIME_SOURCE = ROOT / "engine/library/src/runtime.cpp"
RUNTIME_INCLUDE = ROOT / "engine/library/public"

# Forbidden STL container, string, algorithm, stream, smart-pointer, and utility headers per ADR-0012.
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

# ADR-0012 explicitly permitted std:: language-support and sync primitives.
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

EXPECTED_FLAG_CONSTANTS = {
    "kFocus": 1,
    "kVisible": 2,
    "kLost": 4,
    "kSized": 8,
    "kCancel": 16,
}


def _strip_comments_and_strings(code: str) -> str:
    """Strip C/C++ comments and string/char literals while preserving line count."""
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
    """Return a list of ADR-0012 zero-STL violations found in C++ source text."""
    violations: list[str] = []

    # 1. Inspect #include directives directly (ignoring commented-out lines).
    for lineno, raw_line in enumerate(text.splitlines(), start=1):
        stripped = raw_line.strip()
        if stripped.startswith("//") or stripped.startswith("/*"):
            continue
        m = re.match(r'#\s*include\s*[<"]([^>"]+)[>"]', stripped)
        if m:
            hdr = m.group(1).strip()
            if hdr in FORBIDDEN_STL_HEADERS:
                violations.append(f"{label}:{lineno}: forbidden STL header <{hdr}>")

    # 2. Inspect code tokens after joining line continuations and stripping comments/strings.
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
    """Audit test and Android host C++ files for ADR-0012 zero-STL compliance."""
    targets = [
        (TEST_SOURCE, False),
        (HOST_SOURCE, True),
        (NATIVE_ACTIVITY_SOURCE, True),
    ]
    all_violations: list[str] = []
    checked: list[str] = []
    for path, allow_primitives in targets:
        if not path.is_file():
            raise FileNotFoundError(f"missing source file for STL audit: {path}")
        rel = path.relative_to(ROOT).as_posix()
        checked.append(rel)
        text = path.read_text(encoding="utf-8")
        all_violations.extend(audit_zero_stl_text(rel, text, allow_primitives=allow_primitives))

    # Self-test the STL detector against synthetic negative/positive samples.
    negative_samples = [
        ("#include <vector>\nint x = 0;\n", True),
        ("#include <string>\nint x = 0;\n", True),
        ("std::unique_ptr<int> p;\n", True),
        ("using namespace std;\n", True),
        ("import std;\n", True),
        ("std/*split*/::vector<int> v;\n", True),
        ("int f() { return std::max(1, 2); }\n", True),
        ("auto* p = new (std::nothrow) int;\n", False),
    ]
    for idx, (sample, allow_prim) in enumerate(negative_samples):
        hits = audit_zero_stl_text(f"neg_sample_{idx}", sample, allow_primitives=allow_prim)
        if not hits:
            raise RuntimeError(f"zero-STL auditor failed to catch negative sample #{idx}: {sample!r}")

    if audit_zero_stl_text("pos_sample", "#include <new>\nauto* p = new (std::nothrow) int;\n", allow_primitives=True):
        raise RuntimeError("zero-STL auditor falsely flagged ADR-0012 allowed std::nothrow")

    if all_violations:
        raise RuntimeError("ADR-0012 zero-STL violations detected:\n  " + "\n  ".join(all_violations))

    return {
        "checkedFiles": checked,
        "violations": 0,
        "negativeSelfTestsPassed": len(negative_samples),
    }


def audit_flag_constant_sync() -> dict:
    """Verify kFocus/kVisible/kLost/kSized/kCancel/kActive match across host, native_activity, and test."""
    files = (HOST_SOURCE, NATIVE_ACTIVITY_SOURCE, TEST_SOURCE)
    extracted: dict[str, dict[str, int]] = {}
    for path in files:
        rel = path.relative_to(ROOT).as_posix()
        text = path.read_text(encoding="utf-8")
        found: dict[str, int] = {}
        for name, expected in EXPECTED_FLAG_CONSTANTS.items():
            m = re.search(rf"\bconstexpr\s+int\s+{name}\s*=\s*(\d+)\s*;", text)
            if not m:
                raise RuntimeError(f"{rel}: missing constexpr int {name} = {expected};")
            val = int(m.group(1))
            if val != expected:
                raise RuntimeError(f"{rel}: {name} mismatch (got {val}, expected {expected})")
            found[name] = val
        if path in (HOST_SOURCE, TEST_SOURCE):
            if not re.search(r"\bconstexpr\s+int\s+kActive\s*=\s*kFocus\s*\|\s*kVisible\s*\|\s*kSized\s*;", text):
                raise RuntimeError(f"{rel}: missing canonical kActive = kFocus | kVisible | kSized")
        extracted[rel] = found
    return extracted


def _write_shims(shim_dir: Path) -> Path:
    """Write zero-STL deterministic Android NDK + nova::app stubs into shim_dir."""
    (shim_dir / "android").mkdir(parents=True, exist_ok=True)
    if os.name == "nt":
        (shim_dir / "sys").mkdir(parents=True, exist_ok=True)

    (shim_dir / "android_contract_stubs.hpp").write_text(
        """#pragma once

#include <nova/frame.hpp>
#include <stdint.h>

struct AInputQueue;

namespace nova::test_stubs {

void Reset() noexcept;
uint32_t LogCount() noexcept;
bool RunFrameCallback() noexcept;
uint32_t FrameCallbacks() noexcept;
const char* LogLine(uint32_t index) noexcept;

nova::RuntimeToken CurrentRuntime() noexcept;
nova::InputEdge RoutedEdge(uint32_t index) noexcept;
uint32_t ResizeCount() noexcept;
uint32_t RecoverCount() noexcept;
uint32_t StopCount() noexcept;
uint64_t LastSurfaceGeneration() noexcept;

void SetNextOpenStatus(nova::Status status) noexcept;
void FailNextAttach() noexcept;
void SetNextRecoverStatus(nova::Status status) noexcept;
void SetNextTickLoss(bool closedReport) noexcept;
enum class TickFault { None, Before, Game, Submit, Present, Readback, Both, Report, Pixels };
void SetNextTickFault(TickFault fault) noexcept;
void SetNextTickPending() noexcept;
void SetStopPendingCalls(uint32_t count) noexcept;
void FailNextRelease() noexcept;

void PushMotionEvent(AInputQueue& queue, int32_t action, int32_t pointerId, float x, float y) noexcept;

} // namespace nova::test_stubs
""",
        encoding="utf-8",
    )

    (shim_dir / "android/log.h").write_text(
        """#pragma once

#include <stdarg.h>
#include <time.h>

#define ANDROID_LOG_INFO 4
#define ANDROID_LOG_ERROR 6

#if defined(_WIN32)
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 1
#endif
inline int clock_gettime(int /*clk_id*/, struct timespec* ts) noexcept {
    static unsigned long long s_ticksNs = 1000000ull;
    s_ticksNs += 16666667ull;
    if (!ts) {
        return -1;
    }
    ts->tv_sec = static_cast<time_t>(s_ticksNs / 1000000000ull);
    ts->tv_nsec = static_cast<long>(s_ticksNs % 1000000000ull);
    return 0;
}
#endif

int __android_log_print(int prio, const char* tag, const char* fmt, ...) noexcept;
""",
        encoding="utf-8",
    )

    (shim_dir / "android/native_window.h").write_text(
        """#pragma once

#include <stdint.h>

struct ANativeWindow {
    int32_t width = 0;
    int32_t height = 0;
    int32_t refCount = 0;
};

inline void ANativeWindow_acquire(ANativeWindow* window) noexcept {
    if (window) {
        ++window->refCount;
    }
}

inline void ANativeWindow_release(ANativeWindow* window) noexcept {
    if (window) {
        --window->refCount;
    }
}

inline int32_t ANativeWindow_getWidth(ANativeWindow* window) noexcept {
    return window ? window->width : 0;
}

inline int32_t ANativeWindow_getHeight(ANativeWindow* window) noexcept {
    return window ? window->height : 0;
}
""",
        encoding="utf-8",
    )

    (shim_dir / "android/asset_manager.h").write_text(
        """#pragma once

#include <stddef.h>
#include <stdint.h>

#define AASSET_MODE_STREAMING 2

struct AAsset {
    const uint8_t* data = nullptr;
    size_t length = 0;
    size_t offset = 0;
};

struct AAssetManager {
    uint32_t openedCount = 0;
    AAsset slot{};
};

AAsset* AAssetManager_open(AAssetManager* mgr, const char* filename, int mode) noexcept;
int AAsset_read(AAsset* asset, void* buf, size_t count) noexcept;
void AAsset_close(AAsset* asset) noexcept;
""",
        encoding="utf-8",
    )

    (shim_dir / "android/looper.h").write_text(
        """#pragma once

#define ALOOPER_POLL_CALLBACK (-2)

using ALooper_callbackFunc = int (*)(int fd, int events, void* data);

struct ALooper {
    int dummy = 1;
};

ALooper* ALooper_forThread() noexcept;
""",
        encoding="utf-8",
    )

    (shim_dir / "android/input.h").write_text(
        """#pragma once

#include <android/looper.h>
#include <stdint.h>

#define AINPUT_EVENT_TYPE_MOTION 2
#define AMOTION_EVENT_ACTION_MASK 0xff
#define AMOTION_EVENT_ACTION_POINTER_INDEX_MASK 0xff00
#define AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT 8
#define AMOTION_EVENT_ACTION_DOWN 0
#define AMOTION_EVENT_ACTION_UP 1
#define AMOTION_EVENT_ACTION_CANCEL 3
#define AMOTION_EVENT_ACTION_POINTER_UP 6

struct AInputEvent {
    int32_t type = AINPUT_EVENT_TYPE_MOTION;
    int32_t action = 0;
    int32_t pointerId = 0;
    float x = 0.0f;
    float y = 0.0f;
};

struct AInputQueue {
    AInputEvent events[32]{};
    uint32_t head = 0;
    uint32_t tail = 0;
    uint32_t finishedCount = 0;
    int handledFlags[32]{};
    ALooper_callbackFunc callback = nullptr;
    void* callbackData = nullptr;
};

inline int32_t AInputQueue_getEvent(AInputQueue* queue, AInputEvent** outEvent) noexcept {
    if (!queue || !outEvent || queue->head >= queue->tail) {
        return -1;
    }
    *outEvent = &queue->events[queue->head++];
    return 0;
}

inline int32_t AInputQueue_preDispatchEvent(AInputQueue* /*queue*/, AInputEvent* /*event*/) noexcept {
    return 0;
}

inline void AInputQueue_finishEvent(AInputQueue* queue, AInputEvent* /*event*/, int handled) noexcept {
    if (queue && queue->finishedCount < 32) {
        queue->handledFlags[queue->finishedCount++] = handled;
    }
}

inline void AInputQueue_attachLooper(AInputQueue* queue, ALooper* /*looper*/, int /*ident*/,
                                     ALooper_callbackFunc callback, void* data) noexcept {
    if (queue) {
        queue->callback = callback;
        queue->callbackData = data;
    }
}

inline void AInputQueue_detachLooper(AInputQueue* queue) noexcept {
    if (queue) {
        queue->callback = nullptr;
        queue->callbackData = nullptr;
    }
}

inline int32_t AInputEvent_getType(const AInputEvent* event) noexcept {
    return event ? event->type : 0;
}

inline int32_t AMotionEvent_getAction(const AInputEvent* event) noexcept {
    return event ? event->action : 0;
}

inline int32_t AMotionEvent_getPointerId(const AInputEvent* event, size_t /*index*/) noexcept {
    return event ? event->pointerId : -1;
}

inline float AMotionEvent_getX(const AInputEvent* event, size_t /*index*/) noexcept {
    return event ? event->x : 0.0f;
}

inline float AMotionEvent_getY(const AInputEvent* event, size_t /*index*/) noexcept {
    return event ? event->y : 0.0f;
}
""",
        encoding="utf-8",
    )

    (shim_dir / "android/choreographer.h").write_text(
        """#pragma once

#include <stdint.h>
struct AChoreographer {};
using AChoreographer_frameCallback64 = void (*)(int64_t, void*);
AChoreographer* AChoreographer_getInstance() noexcept;
void AChoreographer_postFrameCallback64(AChoreographer*, AChoreographer_frameCallback64, void*) noexcept;
""",
        encoding="utf-8",
    )

    (shim_dir / "android/native_activity.h").write_text(
        """#pragma once

#include <android/asset_manager.h>
#include <android/input.h>
#include <android/native_window.h>

#if defined(_MSC_VER) && !defined(__attribute__)
#define __attribute__(x)
#endif

struct ANativeActivity;

struct ANativeActivityCallbacks {
    void (*onStart)(ANativeActivity*) = nullptr;
    void (*onResume)(ANativeActivity*) = nullptr;
    void (*onPause)(ANativeActivity*) = nullptr;
    void (*onStop)(ANativeActivity*) = nullptr;
    void (*onDestroy)(ANativeActivity*) = nullptr;
    void (*onWindowFocusChanged)(ANativeActivity*, int hasFocus) = nullptr;
    void (*onNativeWindowCreated)(ANativeActivity*, ANativeWindow* window) = nullptr;
    void (*onNativeWindowResized)(ANativeActivity*, ANativeWindow* window) = nullptr;
    void (*onNativeWindowDestroyed)(ANativeActivity*, ANativeWindow* window) = nullptr;
    void (*onInputQueueCreated)(ANativeActivity*, AInputQueue* queue) = nullptr;
    void (*onInputQueueDestroyed)(ANativeActivity*, AInputQueue* queue) = nullptr;
};

struct ANativeActivity {
    ANativeActivityCallbacks* callbacks = nullptr;
    void* instance = nullptr;
    const char* internalDataPath = nullptr;
    AAssetManager* assetManager = nullptr;
    uint32_t finished = 0;
};

inline void ANativeActivity_finish(ANativeActivity* activity) noexcept {
    ++activity->finished;
}
""",
        encoding="utf-8",
    )

    if os.name == "nt":
        (shim_dir / "sys/stat.h").write_text(
            """#pragma once

#include <direct.h>
#include <errno.h>

inline int mkdir(const char* path, int /*mode*/) noexcept {
    return _mkdir(path);
}
""",
            encoding="utf-8",
        )

    (shim_dir / "application.hpp").write_text(
        """#pragma once

#include <nova/frame.hpp>
#include <stdint.h>

constexpr uint32_t NOVA_LANG_OK = 0;

struct NovaLangGame {
    uint32_t bound = 0;
};

uint32_t NovaLangBind() noexcept;
using NovaLangEntryFn = uint32_t (*)(decltype(&NovaLangBind), NovaLangGame*) noexcept;

namespace nova::resources {
struct Digest {
    uint8_t bytes[32]{};
};
struct Version {
    RuntimeToken runtime{};
    uint64_t mount = 0;
    uint64_t device = 0;
    Digest revision{};
};
struct MountInfo {
    Version version{};
    Digest buildId{};
};
enum class Target : uint32_t { None, Windows, Web, Android };
enum class Profile : uint32_t { None, Development, Shipping };
enum class Phase : uint32_t { Idle, Staged, Published, Rejected, Cancelled };
struct Revision {
    Phase phase = Phase::Idle;
};
} // namespace nova::resources

namespace nova::graphics {
struct Display {
    uint32_t id = 1;
};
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
struct Token {
    RuntimeToken runtime{};
    uint64_t device = 0;
    uint64_t epoch = 0;
    uint64_t value = 0;
};
struct Receipt {
    FrameToken frame{};
    resources::MountInfo mount{};
    uint64_t submission = 0;
    uint64_t target = 0;
    uint64_t targetGeneration = 0;
    Token token{};
    uint32_t width = 0;
    uint32_t height = 0;
    Status readback = Status::Unavailable;
    Status present = Status::Unavailable;
};
enum class State : uint32_t { Offline, Ready, Lost, Quarantined, Stopping };
struct Stats {
    State state = State::Offline;
    uint64_t device = 0;
    uint64_t presented = 0;
    uint32_t adapterVendor = 0;
    uint32_t adapterDevice = 0;
    uint64_t submitted = 0;
    Status lastError = Status::Ok;
};
[[nodiscard]] Status Inspect(Display&, Stats&) noexcept;
} // namespace nova::graphics

namespace nova::project {
struct Game {
    uint64_t callbacks = 0;
    uint64_t settled = 0;
    uint64_t cancelled = 0;
    uint64_t frames = 0;
    uint64_t sdkCalls = 0;
    uint64_t copiedBytes = 0;
    uint64_t managedBytes = 0;
    uint64_t batched = 0;
    uint32_t gc[3]{};
    bool managed = false;
};
[[nodiscard]] bool BindNative(NovaLangGame&) noexcept;
} // namespace nova::project

namespace nova::app {
struct Package {
    const char* directory = nullptr;
    const char* compatibility = nullptr;
    const char* delivery = nullptr;
};
struct Config {
    graphics::Surface surface{};
    NovaLangGame game{};
    resources::Target target = resources::Target::None;
    resources::Profile profile = resources::Profile::None;
    uint32_t abi = 0;
    Package packages[2]{};
};
struct State {
    uint32_t marker = 0x4e4f5641u;
};
struct Application {
    RuntimeToken runtime{};
    graphics::Display* display = nullptr;
    graphics::Surface surface{};
    State* state = nullptr;
    project::Game finalGame{};
    uint64_t sourceReferences = 0;
};
struct Frame {
    FrameReport report{};
    graphics::Receipt receipt{};
    graphics::Stats gpu{};
    resources::Revision change{};
    uint32_t outfit = 0;
    uint32_t desired = 0;
    uint64_t elapsedNs = 0;
    project::Game game{};
};

[[nodiscard]] Status Open(Application&, const Config&) noexcept;
[[nodiscard]] Status Tick(Application&, uint64_t monotonicNs, graphics::Pixels, Frame&) noexcept;
[[nodiscard]] Status Resize(Application&, const graphics::Surface&) noexcept;
[[nodiscard]] Status Recover(Application&, const graphics::Surface&) noexcept;
[[nodiscard]] Status Stop(Application&) noexcept;
} // namespace nova::app
""",
        encoding="utf-8",
    )

    (shim_dir / "packages.hpp").write_text(
        """#pragma once

#include "application.hpp"

#ifndef NOVA_LIBRARY_BUILD_ID
#define NOVA_LIBRARY_BUILD_ID "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
#endif
#ifndef NOVA_LIBRARY_MANAGED
#define NOVA_LIBRARY_MANAGED 0
#endif
#ifndef NOVA_LIBRARY_DEVELOPMENT
#define NOVA_LIBRARY_DEVELOPMENT 0
#endif

namespace nova::app {
inline constexpr uint32_t kAbi = 1;
inline constexpr Package kPackages[2] = {
    {"p", "compat-v1", "delivery-p"},
    {"q", "compat-v1", "delivery-q"},
};
} // namespace nova::app
""",
        encoding="utf-8",
    )

    stubs_cpp = shim_dir / "android_contract_stubs.cpp"
    stubs_cpp.write_text(
        """#include "android_contract_stubs.hpp"
#include "application.hpp"

#include <android/asset_manager.h>
#include <android/choreographer.h>
#include <android/input.h>
#include <android/log.h>
#include <android/looper.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

namespace {
constexpr uint32_t kMaxLogs = 512;
constexpr uint32_t kMaxLogLine = 1024;

char g_logs[kMaxLogs][kMaxLogLine]{};
uint32_t g_logCount = 0;

nova::graphics::Display g_display{};
nova::app::State g_state{};
nova::graphics::Stats g_gpu{};
nova::RuntimeToken g_runtime{};
nova::InputEdge g_edges[nova::kInputCapacity]{};
uint32_t g_edgeCount = 0;
uint64_t g_lastSurfaceGen = 0;
uint64_t g_submission = 0;
uint32_t g_resizeCount = 0;
uint32_t g_recoverCount = 0;
uint32_t g_stopCount = 0;

nova::Status g_nextOpenStatus = nova::Status::Ok;
bool g_failAttach = false;
nova::Status g_nextRecoverStatus = nova::Status::Ok;
using nova::test_stubs::TickFault;
TickFault g_nextTickFault = TickFault::None;
bool g_nextTickPending = false;
bool g_nextTickLossArmed = false;
bool g_nextTickLossClosed = false;
uint32_t g_stopPendingCalls = 0;
bool g_failRelease = false;

ALooper g_looper{};
AChoreographer g_scheduler{};
struct PostedFrame {
    AChoreographer_frameCallback64 callback = nullptr;
    void* data = nullptr;
};
constexpr uint32_t kFrameSlots = 16;
PostedFrame g_posted[kFrameSlots]{};
uint32_t g_head = 0;
uint32_t g_queued = 0;
int64_t g_timeNs = 0;

const uint8_t kStubAssetPayload[] = "nova-android-stub-asset";

void RouteGameEdge(void* /*ctx*/, const nova::InputEdge& edge) noexcept {
    if (g_edgeCount < nova::kInputCapacity) {
        g_edges[g_edgeCount++] = edge;
    }
}

nova::Status StubGameCallback(void* context, const nova::FrameView& view) noexcept {
    if (*static_cast<TickFault*>(context) == TickFault::Game) {
        return nova::Status::Failed;
    }
    g_edgeCount = 0;
    return nova::RouteInput(view.token, {nullptr, nullptr, RouteGameEdge});
}

nova::Status StubSubmitCallback(void* context, nova::FrameToken /*token*/) noexcept {
    return *static_cast<TickFault*>(context) == TickFault::Submit ? nova::Status::Failed : nova::Status::Ok;
}
} // namespace

uint32_t NovaLangBind() noexcept {
    return NOVA_LANG_OK;
}

int __android_log_print(int /*prio*/, const char* /*tag*/, const char* fmt, ...) noexcept {
    if (g_logCount < kMaxLogs && fmt) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(g_logs[g_logCount], kMaxLogLine, fmt, ap);
        va_end(ap);
        g_logs[g_logCount][kMaxLogLine - 1] = '\\0';
        ++g_logCount;
    }
    return 0;
}

AChoreographer* AChoreographer_getInstance() noexcept {
    return &g_scheduler;
}

void AChoreographer_postFrameCallback64(AChoreographer* scheduler, AChoreographer_frameCallback64 callback,
                                        void* data) noexcept {
    if (scheduler == &g_scheduler && callback && g_queued < kFrameSlots) {
        g_posted[(g_head + g_queued) % kFrameSlots] = {callback, data};
        ++g_queued;
    }
}

ALooper* ALooper_forThread() noexcept {
    return &g_looper;
}

AAsset* AAssetManager_open(AAssetManager* mgr, const char* filename, int /*mode*/) noexcept {
    if (!mgr || !filename || !filename[0]) {
        return nullptr;
    }
    ++mgr->openedCount;
    mgr->slot.data = kStubAssetPayload;
    mgr->slot.length = sizeof(kStubAssetPayload) - 1;
    mgr->slot.offset = 0;
    return &mgr->slot;
}

int AAsset_read(AAsset* asset, void* buf, size_t count) noexcept {
    if (!asset || !buf) {
        return -1;
    }
    if (asset->offset >= asset->length) {
        return 0;
    }
    size_t avail = asset->length - asset->offset;
    size_t toCopy = avail < count ? avail : count;
    memcpy(buf, asset->data + asset->offset, toCopy);
    asset->offset += toCopy;
    return static_cast<int>(toCopy);
}

void AAsset_close(AAsset* /*asset*/) noexcept {}

namespace nova::project {
bool BindNative(NovaLangGame& out) noexcept {
    out.bound = 1;
    return true;
}
} // namespace nova::project

namespace nova::graphics {
Status Inspect(Display& /*display*/, Stats& out) noexcept {
    out = g_gpu;
    return Status::Ok;
}
} // namespace nova::graphics

namespace nova::app {
Status Open(Application& app, const Config& config) noexcept {
    if (g_nextOpenStatus != Status::Ok) {
        const Status err = g_nextOpenStatus;
        g_nextOpenStatus = Status::Ok;
        return err;
    }
    RuntimeConfig rc{};
    const Status created = CreateRuntime(kRuntimeVersion, sizeof(rc), &rc, app.runtime);
    if (created != Status::Ok) {
        return created;
    }
    const Status started = Start(app.runtime);
    if (started != Status::Ok) {
        return started;
    }
    g_runtime = app.runtime;
    app.display = &g_display;
    app.state = &g_state;
    app.surface = config.surface;
    app.sourceReferences = 0;
    g_lastSurfaceGen = config.surface.generation;
    g_gpu = {graphics::State::Ready, 1, 0, 0x13b5u, 0x9090u};
    if (g_failAttach) {
        g_failAttach = false;
        return Status::Failed;
    }
    return Status::Ok;
}

Status Tick(Application& app, uint64_t monotonicNs, graphics::Pixels pixels, Frame& out) noexcept {
    out = {};
    TickFault fault = g_nextTickFault;
    g_nextTickFault = TickFault::None;
    out.gpu = g_gpu;
    if (fault == TickFault::Before) {
        return Status::Failed;
    }
    if (g_nextTickPending) {
        g_nextTickPending = false;
        return Status::Pending;
    }
    if (g_nextTickLossArmed && !g_nextTickLossClosed) {
        g_nextTickLossArmed = false;
        g_gpu.state = graphics::State::Lost;
        return Status::Unavailable;
    }
    FrameToken token{};
    const Status begun = BeginFrame(app.runtime, {monotonicNs, true}, token);
    if (begun != Status::Ok) {
        return begun;
    }
    const Status dispatched = DispatchFrame(app.runtime, token, {&fault, StubGameCallback, StubSubmitCallback});
    const Status ended = EndFrame(app.runtime, token, out.report);
    if (dispatched != Status::Ok) {
        return dispatched;
    }
    if (ended != Status::Ok) {
        return ended;
    }
    if (g_nextTickLossArmed) {
        g_nextTickLossArmed = false;
        g_gpu.state = graphics::State::Lost;
        return Status::Unavailable;
    }
    const bool presentFailed = fault == TickFault::Present || fault == TickFault::Both;
    if (!presentFailed) {
        ++g_gpu.presented;
    }
    ++g_gpu.submitted;
    ++g_submission;
    out.gpu = g_gpu;
    out.receipt.frame = token;
    out.receipt.mount.version.mount = 1;
    out.receipt.submission = g_submission;
    out.receipt.target = app.surface.target;
    out.receipt.targetGeneration = app.surface.generation;
    out.receipt.token = {app.runtime, g_gpu.device, 1, g_submission};
    out.receipt.width = app.surface.width;
    out.receipt.height = app.surface.height;
    out.receipt.present = presentFailed ? Status::Failed : Status::Ok;
    if (pixels.rgba && pixels.bytes >= uint64_t{app.surface.width} * app.surface.height * 4) {
        const size_t center = (size_t{app.surface.height / 2} * app.surface.width + app.surface.width / 2) * 4;
        pixels.rgba[center + 0] = 0x22;
        pixels.rgba[center + 1] = 0x88;
        pixels.rgba[center + 2] = 0xcc;
        pixels.rgba[center + 3] = 0xff;
        out.receipt.readback = Status::Ok;
    } else {
        out.receipt.readback = Status::Unavailable;
    }
    if (fault == TickFault::Pixels) {
        ++out.receipt.targetGeneration;
    }
    if (fault == TickFault::Report) {
        out.report.submitted = false;
    }
    if (fault == TickFault::Readback || fault == TickFault::Both) {
        out.receipt.readback = Status::Failed;
    }
    if (presentFailed || out.receipt.readback == Status::Failed) {
        return Status::Failed;
    }
    out.elapsedNs = 16666667ull;
    out.game.managed = (NOVA_LIBRARY_MANAGED != 0);
    return Status::Ok;
}

Status Resize(Application& app, const graphics::Surface& surface) noexcept {
    ++g_resizeCount;
    app.surface = surface;
    g_lastSurfaceGen = surface.generation;
    return Status::Ok;
}

Status Recover(Application& app, const graphics::Surface& surface) noexcept {
    ++g_recoverCount;
    InputState input{};
    if (QueryInput(app.runtime, input) != Status::Ok || !input.suspended || input.focused ||
        surface.generation <= app.surface.generation || surface.target != app.surface.target) {
        return Status::Stale;
    }
    if (g_nextRecoverStatus != Status::Ok) {
        const Status err = g_nextRecoverStatus;
        g_nextRecoverStatus = Status::Ok;
        return err;
    }
    app.surface = surface;
    g_lastSurfaceGen = surface.generation;
    ++g_gpu.device;
    g_gpu.state = graphics::State::Ready;
    return Status::Ok;
}

Status Stop(Application& app) noexcept {
    ++g_stopCount;
    if (g_stopPendingCalls > 0) {
        --g_stopPendingCalls;
        return Status::Pending;
    }
    if (g_failRelease) {
        g_failRelease = false;
        return Status::Conflict;
    }
    if (app.runtime != RuntimeToken{}) {
        (void)RequestStop(app.runtime);
        RuntimeInfo info{};
        for (uint32_t i = 0; i < 8; ++i) {
            if (QueryRuntime(app.runtime, info) == Status::Ok && info.state == RuntimeState::Stopped) {
                break;
            }
            (void)Pump(app.runtime);
        }
        (void)Release(app.runtime);
    }
    app.runtime = {};
    app.display = nullptr;
    app.state = nullptr;
    app.surface = {};
    app.sourceReferences = 0;
    g_runtime = {};
    g_gpu.state = graphics::State::Offline;
    return Status::Ok;
}
} // namespace nova::app

namespace nova::test_stubs {
void Reset() noexcept {
    g_logCount = 0;
    g_queued = 0;
    g_head = 0;
    g_timeNs = 0;
    g_gpu = {};
    g_runtime = {};
    g_lastSurfaceGen = 0;
    g_submission = 0;
    g_resizeCount = 0;
    g_recoverCount = 0;
    g_stopCount = 0;
    g_nextOpenStatus = Status::Ok;
    g_failAttach = false;
    g_nextRecoverStatus = Status::Ok;
    g_nextTickLossArmed = false;
    g_nextTickPending = false;
    g_nextTickFault = TickFault::None;
    g_nextTickLossClosed = false;
    g_stopPendingCalls = 0;
    g_failRelease = false;
    g_edgeCount = 0;
}

InputEdge RoutedEdge(uint32_t index) noexcept {
    return index < g_edgeCount ? g_edges[index] : InputEdge{};
}

bool RunFrameCallback() noexcept {
    if (!g_queued) {
        return false;
    }
    const auto posted = g_posted[g_head];
    g_head = (g_head + 1) % kFrameSlots;
    --g_queued;
    g_timeNs += 16666667;
    posted.callback(g_timeNs, posted.data);
    return true;
}

uint32_t FrameCallbacks() noexcept {
    return g_queued;
}

uint32_t LogCount() noexcept {
    return g_logCount;
}

const char* LogLine(uint32_t index) noexcept {
    return index < g_logCount ? g_logs[index] : nullptr;
}

RuntimeToken CurrentRuntime() noexcept {
    return g_runtime;
}

uint32_t ResizeCount() noexcept {
    return g_resizeCount;
}

uint32_t RecoverCount() noexcept {
    return g_recoverCount;
}

uint32_t StopCount() noexcept {
    return g_stopCount;
}

uint64_t LastSurfaceGeneration() noexcept {
    return g_lastSurfaceGen;
}

void SetNextOpenStatus(Status status) noexcept {
    g_nextOpenStatus = status;
}

void FailNextAttach() noexcept {
    g_failAttach = true;
}

void SetNextRecoverStatus(Status status) noexcept {
    g_nextRecoverStatus = status;
}

void SetNextTickFault(TickFault fault) noexcept {
    g_nextTickFault = fault;
}

void SetNextTickPending() noexcept {
    g_nextTickPending = true;
}

void SetNextTickLoss(bool closedReport) noexcept {
    g_nextTickLossArmed = true;
    g_nextTickLossClosed = closedReport;
}

void SetStopPendingCalls(uint32_t count) noexcept {
    g_stopPendingCalls = count;
}

void FailNextRelease() noexcept {
    g_failRelease = true;
}

void PushMotionEvent(AInputQueue& queue, int32_t action, int32_t pointerId, float x, float y) noexcept {
    if (queue.tail < 32) {
        queue.events[queue.tail++] = {AINPUT_EVENT_TYPE_MOTION, action, pointerId, x, y};
    }
}
} // namespace nova::test_stubs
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


def _run_case(exe: Path, case_name: str, extra_args: list[str] | None = None) -> dict:
    cmd = [str(exe), case_name, *(extra_args or [])]
    proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(
            f"Test case {exe.name}::{case_name} failed (exit {proc.returncode}):\n"
            f"STDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
        )
    m = re.search(r"CASE\s+\S+:\s+assertions=(\d+)\s+failures=(\d+)", proc.stdout)
    if not m or int(m.group(2)) != 0:
        raise RuntimeError(f"Unexpected output from {exe.name}::{case_name}: {proc.stdout!r}")
    return {
        "case": case_name,
        "assertions": int(m.group(1)),
        "failures": int(m.group(2)),
    }


def run_all_contracts() -> dict:
    stl_report = audit_zero_stl_files()
    flags_report = audit_flag_constant_sync()

    with tempfile.TemporaryDirectory(prefix="nova_android_host_contracts_") as tmp:
        work = Path(tmp)
        kind, compiler, env = _discover_compiler(work)
        shim_dir = work / "shims"
        stubs_cpp = _write_shims(shim_dir)

        exe_suffix = ".exe" if os.name == "nt" else ""

        # 1. Standalone pure zero-STL build (zero project/stub headers).
        standalone_exe = work / f"standalone{exe_suffix}"
        _compile(
            kind, compiler, env,
            sources=[TEST_SOURCE],
            includes=[],
            defines=[],
            out_exe=standalone_exe,
            obj_dir=work / "obj-standalone",
        )
        standalone_res = _run_case(standalone_exe, "pure")

        # 2. Full live integration builds across all 4 (backend x language) variants.
        variants = [
            ("gles3-native", "gles3", False),
            ("vulkan-native", "vulkan", False),
            ("gles3-managed", "gles3", True),
            ("vulkan-managed", "vulkan", True),
        ]
        variant_results: dict[str, list[dict]] = {}
        total_assertions = standalone_res["assertions"]

        for label, backend, managed in variants:
            sources = [TEST_SOURCE, HOST_SOURCE, RUNTIME_SOURCE, stubs_cpp]
            if not managed:
                sources.append(NATIVE_ACTIVITY_SOURCE)
            defines = [
                "NOVA_ANDROID_CONTRACT_HARNESS=1",
                f"NOVA_LIBRARY_MANAGED={1 if managed else 0}",
                "NOVA_LIBRARY_DEVELOPMENT=0",
            ]
            if backend == "vulkan":
                defines.append("NOVA_ANDROID_BACKEND_VULKAN=1")

            exe = work / f"host_{label}{exe_suffix}"
            _compile(
                kind, compiler, env,
                sources=sources,
                includes=[shim_dir, RUNTIME_INCLUDE],
                defines=defines,
                out_exe=exe,
                obj_dir=work / f"obj-{label}",
            )

            cases = [
                "pure",
                "bitmask_matrix",
                "pointer_capture_cancel",
                "viewport_bounds",
                "tick_failure",
                "stop_release_pending",
                "stop_already_stopping",
                "start_failure_cleanup",
            ]
            results: list[dict] = []
            for case_name in cases:
                res = _run_case(exe, case_name)
                total_assertions += res["assertions"]
                results.append(res)

            if not managed:
                na_tmp = work / f"internal_data_{label}"
                na_tmp.mkdir()
                res = _run_case(exe, "native_activity", [str(na_tmp)])
                total_assertions += res["assertions"]
                results.append(res)
                # Verify NativeActivity actually extracted all 8 asset files cleanly.
                for slot in ("p", "q"):
                    for fname in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                        extracted = na_tmp / "nova_content" / slot / fname
                        if not extracted.is_file() or extracted.read_bytes() != b"nova-android-stub-asset":
                            raise RuntimeError(f"{label}: missing/corrupt extracted asset {extracted}")

            variant_results[label] = results

        return {
            "status": "PASSED",
            "compiler": {"kind": kind, "executable": compiler},
            "stlAudit": stl_report,
            "flagSync": flags_report,
            "standalone": standalone_res,
            "variants": variant_results,
            "totalAssertions": total_assertions,
        }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true", help="Emit JSON report only")
    args = parser.parse_args(argv)
    try:
        report = run_all_contracts()
    except Exception as exc:
        print(f"Android host contract check FAILED: {exc}", file=sys.stderr)
        return 1

    if args.json:
        print(json.dumps(report, indent=2, sort_keys=True))
    else:
        print(json.dumps(report, indent=2, sort_keys=True))
        print(
            f"OK Android host contracts PASSED: {report['totalAssertions']} assertions, "
            f"0 STL violations across {len(report['stlAudit']['checkedFiles'])} files, "
            f"{len(report['variants'])} variants verified."
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
