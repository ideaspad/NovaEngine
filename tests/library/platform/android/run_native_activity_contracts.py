"""Zero-STL C++20 contract test runner for shells/android/library/native_activity.cpp.

Audits shells/android/library/native_activity.cpp and
tests/library/platform/android/test_native_activity_contracts.cpp via
scripts/library/check_lib_stl.py, compiles them together on the host C++20
compiler (MSVC /std:c++20 /W4 /WX /permissive- /GR- /EHs-c- or Clang/GCC)
with deterministic zero-STL Android NDK + POSIX (<sched.h>/nanosleep) shims,
and executes all NativeActivity contract suites.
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

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]

NATIVE_ACTIVITY_SOURCE = ROOT / "shells/android/library/native_activity.cpp"
TEST_SOURCE = HERE / "test_native_activity_contracts.cpp"
STL_CHECKER = ROOT / "scripts/library/check_lib_stl.py"

CASES = (
    "null_instance",
    "truncation",
    "pointer_reset",
    "destroy_yield",
    "lifecycle",
    "frame_pump",
    "input_capacity",
    "pending_restart",
)


def _discover_msvc_env(work: Path) -> tuple[str, dict[str, str]] | None:
    if os.name != "nt":
        return None
    # Standalone Build Tools can be active in a developer prompt without vswhere.
    if os.environ.get("INCLUDE") and os.environ.get("LIB"):
        compiler = shutil.which("cl.exe")
        if compiler:
            return compiler, dict(os.environ, VSLANG="1033")
    pf86 = os.environ.get("ProgramFiles(x86)")
    if not pf86:
        return None
    vswhere = Path(pf86) / "Microsoft Visual Studio/Installer/vswhere.exe"
    if not vswhere.is_file():
        return None
    vs = subprocess.check_output(
        [
            str(vswhere), "-latest", "-products", "*", "-version", "[17,18)", "-utf8",
            "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
            "-property", "installationPath",
        ],
        encoding="utf-8",
    ).strip()
    if not vs:
        return None
    vcvars = Path(vs) / "VC/Auxiliary/Build/vcvars64.bat"
    if not vcvars.is_file():
        return None
    env = os.environ.copy()
    env["NOVA_VCVARS"] = str(vcvars)
    env["VSLANG"] = "1033"
    out = subprocess.check_output(
        f'"{env["COMSPEC"]}" /d /u /c call "%NOVA_VCVARS%" >nul && set',
        cwd=work, env=env, encoding="utf-16-le",
    )
    for line in out.splitlines():
        name, _, value = line.partition("=")
        if name.upper() in {"PATH", "INCLUDE", "LIB", "LIBPATH", "VCTOOLSVERSION", "WINDOWSSDKVERSION"}:
            env[name.upper()] = value
    cl = shutil.which("cl.exe", path=env.get("PATH"))
    if not cl:
        return None
    # Some standalone Build Tools installations find the compiler but omit the
    # Windows SDK from vcvars. Use an installed desktop kit for this child only.
    if not any((Path(d) / "time.h").is_file() for d in env.get("INCLUDE", "").split(";") if d):
        import winreg
        with winreg.OpenKey(
            winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\Microsoft\Windows Kits\Installed Roots",
            access=winreg.KEY_READ | winreg.KEY_WOW64_32KEY,
        ) as key:
            sdk = Path(winreg.QueryValueEx(key, "KitsRoot10")[0])
        for version in sorted((sdk / "Include").glob("10.*"), reverse=True):
            lib = sdk / "Lib" / version.name
            if (version / "ucrt/time.h").is_file() and (lib / "um/x64/kernel32.lib").is_file():
                env["INCLUDE"] += ";" + ";".join(str(version / d) for d in ("ucrt", "shared", "um"))
                env["LIB"] += f";{lib / 'ucrt/x64'};{lib / 'um/x64'}"
                env["PATH"] = str(sdk / "bin" / version.name / "x64") + ";" + env["PATH"]
                break
    return cl, env


def _discover_compiler(work: Path) -> tuple[str, str, dict[str, str]]:
    msvc = _discover_msvc_env(work)
    if msvc is not None:
        return "msvc", msvc[0], msvc[1]
    for candidate in ("clang++", "g++"):
        exe = shutil.which(candidate)
        if exe:
            return "posix", exe, os.environ.copy()
    raise RuntimeError("No supported C++20 host compiler found (VS 2022 cl.exe, clang++, or g++)")


def _audit_zero_stl() -> dict:
    if not STL_CHECKER.is_file():
        raise FileNotFoundError(f"missing zero-STL checker: {STL_CHECKER}")
    proc = subprocess.run(
        [
            sys.executable, "-B", str(STL_CHECKER), "--json",
            "--root", str(ROOT),
            "--target", NATIVE_ACTIVITY_SOURCE.relative_to(ROOT).as_posix(),
            "--target", TEST_SOURCE.relative_to(ROOT).as_posix(),
        ],
        capture_output=True, text=True, check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"check_lib_stl.py failed ({proc.returncode}):\n{proc.stdout}\n{proc.stderr}")
    report = json.loads(proc.stdout)
    if not report.get("ok") or report.get("violation_count", -1) != 0 or report.get("files_scanned", 0) != 2:
        raise RuntimeError(f"ADR-0012 STL audit failed: {report}")
    return {
        "filesChecked": report.get("files_scanned", 0),
        "violations": report.get("violation_count", 0),
    }


def _write_shims(shim_dir: Path) -> Path:
    """Write deterministic zero-STL Android NDK + POSIX shims for NativeActivity testing."""
    (shim_dir / "android").mkdir(parents=True, exist_ok=True)
    if os.name == "nt":
        (shim_dir / "sys").mkdir(parents=True, exist_ok=True)

    (shim_dir / "native_activity_stubs.hpp").write_text(
        """#pragma once

#include <stdint.h>
#include <time.h>

struct AInputQueue;

namespace nova::na_stubs {

void Reset() noexcept;
void SetVirtualMkdir(bool enabled) noexcept;
void SetNextStartStatus(int status) noexcept;
void SetNextTickStatus(int status) noexcept;
void SetNextStateStatus(int status) noexcept;
void SetNextInputStatus(int status) noexcept;
uint32_t PendingFrames() noexcept;
uint32_t FinishCount() noexcept;
void Vsync() noexcept;
void SetStopSequence(uint32_t pendingCalls, int terminalStatus) noexcept;
void SetSchedYieldReturn(int rc) noexcept;

uint32_t LogCount() noexcept;
const char* LogLine(uint32_t index) noexcept;

uint32_t MkdirCount() noexcept;
uint32_t StartCount() noexcept;
void* LastStartEntry() noexcept;
int LastStartWidth() noexcept;
int LastStartHeight() noexcept;
const char* LastStartContentRoot() noexcept;

uint32_t StateCount() noexcept;
int LastStateFlags() noexcept;
void* LastStateWindow() noexcept;
int LastStateWidth() noexcept;
int LastStateHeight() noexcept;

uint32_t InputCount() noexcept;
int LastInputKind() noexcept;
int LastInputCode() noexcept;
int LastInputX() noexcept;
int LastInputY() noexcept;

uint32_t TickCount() noexcept;
uint32_t StopCount() noexcept;

uint32_t SchedYieldCount() noexcept;
uint32_t NanosleepCount() noexcept;
time_t LastNanosleepSec() noexcept;
long LastNanosleepNsec() noexcept;

void PushMotionEvent(AInputQueue& queue, int32_t action, int32_t pointerId, float x, float y) noexcept;

} // namespace nova::na_stubs
""",
        encoding="utf-8",
    )

    (shim_dir / "sched.h").write_text(
        """#pragma once

#include <time.h>

extern "C" {
int sched_yield(void) noexcept;
int nanosleep(const struct timespec* req, struct timespec* rem) noexcept;
}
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

    (shim_dir / "android/choreographer.h").write_text(
        """#pragma once
#include <stdint.h>
struct AChoreographer {};
using AChoreographer_frameCallback64 = void (*)(int64_t, void*);
AChoreographer* AChoreographer_getInstance();
void AChoreographer_postFrameCallback64(AChoreographer*, AChoreographer_frameCallback64, void*);
""",
        encoding="utf-8",
    )

    (shim_dir / "android/native_window.h").write_text(
        """#pragma once

#include <stdint.h>

struct ANativeWindow {
    int32_t width = 0;
    int32_t height = 0;
};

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

    (shim_dir / "android/native_activity.h").write_text(
        """#pragma once

#include <android/asset_manager.h>
#include <android/input.h>
#include <android/native_window.h>

#if defined(_MSC_VER) && !defined(__attribute__)
#define __attribute__(x)
#endif

struct ANativeActivity;
void ANativeActivity_finish(ANativeActivity*);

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
};
""",
        encoding="utf-8",
    )

    if os.name == "nt":
        (shim_dir / "sys/stat.h").write_text(
            """#pragma once

#include <errno.h>

int nova_stub_mkdir(const char* path, int mode) noexcept;
#define mkdir nova_stub_mkdir
""",
            encoding="utf-8",
        )

    stubs_cpp = shim_dir / "native_activity_stubs.cpp"
    stubs_cpp.write_text(
        """#include "native_activity_stubs.hpp"

#include <android/asset_manager.h>
#include <android/choreographer.h>
#include <android/input.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <sched.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#if defined(_WIN32)
#include <direct.h>
#else
#include <sys/stat.h>
#endif

namespace {
constexpr uint32_t kMaxLogs = 128;
constexpr uint32_t kMaxLogLine = 512;

char g_logs[kMaxLogs][kMaxLogLine]{};
uint32_t g_logCount = 0;

bool g_virtualMkdir = false;
uint32_t g_mkdirCount = 0;

int g_nextStartStatus = 0;
uint32_t g_startCount = 0;
void* g_lastStartEntry = nullptr;
int g_lastStartWidth = 0;
int g_lastStartHeight = 0;
char g_lastStartContentRoot[512]{};

uint32_t g_stateCount = 0;
int g_lastStateFlags = 0;
void* g_lastStateWindow = nullptr;
int g_lastStateWidth = 0;
int g_lastStateHeight = 0;

uint32_t g_inputCount = 0;
int g_lastInputKind = 0;
int g_lastInputCode = 0;
int g_lastInputX = 0;
int g_lastInputY = 0;

uint32_t g_tickCount = 0;
int g_nextTickStatus = 0;
int g_nextStateStatus = 0;
int g_nextInputStatus = 0;
uint32_t g_finishCount = 0;
struct Posted {
    AChoreographer_frameCallback64 callback;
    void* data;
};
AChoreographer g_choreographer{};
Posted g_callbacks[32]{};
uint32_t g_pending = 0;
int64_t g_vsync = 0;
uint32_t g_stopCount = 0;
uint32_t g_stopPendingRemaining = 0;
int g_stopTerminalStatus = 0;

int g_schedYieldReturn = 0;
uint32_t g_schedYieldCount = 0;
uint32_t g_nanosleepCount = 0;
time_t g_lastNanosleepSec = 0;
long g_lastNanosleepNsec = 0;

ALooper g_looper{};
const uint8_t kStubPayload[] = "nova-native-activity-contract-asset";
} // namespace

int nova_stub_mkdir(const char* path, int mode) noexcept {
    ++g_mkdirCount;
    if (g_virtualMkdir) {
        return 0;
    }
#if defined(_WIN32)
    (void)mode;
    return _mkdir(path);
#else
    return mkdir(path, static_cast<mode_t>(mode));
#endif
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

ALooper* ALooper_forThread() noexcept {
    return &g_looper;
}

AChoreographer* AChoreographer_getInstance() {
    return &g_choreographer;
}

void AChoreographer_postFrameCallback64(AChoreographer*, AChoreographer_frameCallback64 callback, void* data) {
    if (g_pending < 32) {
        g_callbacks[g_pending++] = {callback, data};
    }
}

void ANativeActivity_finish(ANativeActivity*) {
    ++g_finishCount;
}

AAsset* AAssetManager_open(AAssetManager* mgr, const char* filename, int /*mode*/) noexcept {
    if (!mgr || !filename || !filename[0]) {
        return nullptr;
    }
    ++mgr->openedCount;
    mgr->slot.data = kStubPayload;
    mgr->slot.length = sizeof(kStubPayload) - 1;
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
    const size_t avail = asset->length - asset->offset;
    const size_t toCopy = avail < count ? avail : count;
    memcpy(buf, asset->data + asset->offset, toCopy);
    asset->offset += toCopy;
    return static_cast<int>(toCopy);
}

void AAsset_close(AAsset* /*asset*/) noexcept {}

extern "C" {

int sched_yield(void) noexcept {
    ++g_schedYieldCount;
    return g_schedYieldReturn;
}

int nanosleep(const struct timespec* req, struct timespec* /*rem*/) noexcept {
    ++g_nanosleepCount;
    if (req) {
        g_lastNanosleepSec = req->tv_sec;
        g_lastNanosleepNsec = req->tv_nsec;
    }
    return 0;
}

int NovaAndroidStart(void* entry, void* nativeWindow, const char* contentRoot, int width, int height) noexcept {
    (void)nativeWindow;
    ++g_startCount;
    g_lastStartEntry = entry;
    g_lastStartWidth = width;
    g_lastStartHeight = height;
    if (contentRoot) {
        snprintf(g_lastStartContentRoot, sizeof(g_lastStartContentRoot), "%s", contentRoot);
    } else {
        g_lastStartContentRoot[0] = '\\0';
    }
    return g_nextStartStatus;
}

int NovaAndroidState(int flags, void* nativeWindow, int width, int height) noexcept {
    ++g_stateCount;
    g_lastStateFlags = flags;
    g_lastStateWindow = nativeWindow;
    g_lastStateWidth = width;
    g_lastStateHeight = height;
    const int result = g_nextStateStatus;
    g_nextStateStatus = 0;
    return result;
}

int NovaAndroidInput(int kind, int code, int x, int y) noexcept {
    ++g_inputCount;
    g_lastInputKind = kind;
    g_lastInputCode = code;
    g_lastInputX = x;
    g_lastInputY = y;
    const int result = g_nextInputStatus;
    g_nextInputStatus = 0;
    return result;
}

int NovaAndroidTick() noexcept {
    ++g_tickCount;
    const int result = g_nextTickStatus;
    g_nextTickStatus = 0;
    return result;
}

int NovaAndroidStop() noexcept {
    ++g_stopCount;
    if (g_stopPendingRemaining > 0) {
        --g_stopPendingRemaining;
        return 1;
    }
    return g_stopTerminalStatus;
}

} // extern "C"

namespace nova::na_stubs {

void Reset() noexcept {
    g_logCount = 0;
    g_virtualMkdir = false;
    g_mkdirCount = 0;
    g_nextStartStatus = 0;
    g_startCount = 0;
    g_lastStartEntry = nullptr;
    g_lastStartWidth = 0;
    g_lastStartHeight = 0;
    g_lastStartContentRoot[0] = '\\0';
    g_stateCount = 0;
    g_lastStateFlags = 0;
    g_lastStateWindow = nullptr;
    g_lastStateWidth = 0;
    g_lastStateHeight = 0;
    g_inputCount = 0;
    g_lastInputKind = 0;
    g_lastInputCode = 0;
    g_lastInputX = 0;
    g_lastInputY = 0;
    g_tickCount = 0;
    g_nextTickStatus = 0;
    g_nextStateStatus = 0;
    g_nextInputStatus = 0;
    g_finishCount = 0;
    g_pending = 0;
    g_vsync = 0;
    g_stopCount = 0;
    g_stopPendingRemaining = 0;
    g_stopTerminalStatus = 0;
    g_schedYieldReturn = 0;
    g_schedYieldCount = 0;
    g_nanosleepCount = 0;
    g_lastNanosleepSec = 0;
    g_lastNanosleepNsec = 0;
}

void SetVirtualMkdir(bool enabled) noexcept { g_virtualMkdir = enabled; }
void SetNextTickStatus(int status) noexcept { g_nextTickStatus = status; }
void SetNextStateStatus(int status) noexcept { g_nextStateStatus = status; }
void SetNextInputStatus(int status) noexcept { g_nextInputStatus = status; }
uint32_t PendingFrames() noexcept { return g_pending; }
uint32_t FinishCount() noexcept { return g_finishCount; }

void Vsync() noexcept {
    // New posts from inside a callback belong to the next frame.
    Posted ready[32]{};
    const uint32_t count = g_pending;
    memcpy(ready, g_callbacks, count * sizeof(Posted));
    g_pending = 0;
    g_vsync += 16666667;
    for (uint32_t i = 0; i < count; ++i) {
        ready[i].callback(g_vsync, ready[i].data);
    }
}
void SetNextStartStatus(int status) noexcept { g_nextStartStatus = status; }
void SetStopSequence(uint32_t pendingCalls, int terminalStatus) noexcept {
    g_stopPendingRemaining = pendingCalls;
    g_stopTerminalStatus = terminalStatus;
}
void SetSchedYieldReturn(int rc) noexcept { g_schedYieldReturn = rc; }

uint32_t LogCount() noexcept { return g_logCount; }
const char* LogLine(uint32_t index) noexcept { return index < g_logCount ? g_logs[index] : nullptr; }
uint32_t MkdirCount() noexcept { return g_mkdirCount; }
uint32_t StartCount() noexcept { return g_startCount; }
void* LastStartEntry() noexcept { return g_lastStartEntry; }
int LastStartWidth() noexcept { return g_lastStartWidth; }
int LastStartHeight() noexcept { return g_lastStartHeight; }
const char* LastStartContentRoot() noexcept { return g_lastStartContentRoot; }
uint32_t StateCount() noexcept { return g_stateCount; }
int LastStateFlags() noexcept { return g_lastStateFlags; }
void* LastStateWindow() noexcept { return g_lastStateWindow; }
int LastStateWidth() noexcept { return g_lastStateWidth; }
int LastStateHeight() noexcept { return g_lastStateHeight; }
uint32_t InputCount() noexcept { return g_inputCount; }
int LastInputKind() noexcept { return g_lastInputKind; }
int LastInputCode() noexcept { return g_lastInputCode; }
int LastInputX() noexcept { return g_lastInputX; }
int LastInputY() noexcept { return g_lastInputY; }
uint32_t TickCount() noexcept { return g_tickCount; }
uint32_t StopCount() noexcept { return g_stopCount; }
uint32_t SchedYieldCount() noexcept { return g_schedYieldCount; }
uint32_t NanosleepCount() noexcept { return g_nanosleepCount; }
time_t LastNanosleepSec() noexcept { return g_lastNanosleepSec; }
long LastNanosleepNsec() noexcept { return g_lastNanosleepNsec; }

void PushMotionEvent(AInputQueue& queue, int32_t action, int32_t pointerId, float x, float y) noexcept {
    if (queue.tail < 32) {
        queue.events[queue.tail++] = {AINPUT_EVENT_TYPE_MOTION, action, pointerId, x, y};
    }
}

} // namespace nova::na_stubs
""",
        encoding="utf-8",
    )
    return stubs_cpp


def _compile(
    kind: str,
    compiler: str,
    env: dict[str, str],
    *,
    sources: list[Path],
    includes: list[Path],
    out_exe: Path,
    obj_dir: Path,
) -> None:
    obj_dir.mkdir(parents=True, exist_ok=True)
    if kind == "msvc":
        cmd = [
            compiler, "/nologo", "/std:c++20", "/W4", "/WX", "/permissive-",
            "/GR-", "/EHs-c-", "/utf-8", "/D_HAS_EXCEPTIONS=0", "/D_CRT_SECURE_NO_WARNINGS",
            "/DNOVA_ANDROID_POSIX_SHIMS=1",
            f"/Fo{obj_dir}\\", f"/Fe{out_exe}",
        ]
        for inc in includes:
            cmd.append(f"/I{inc}")
        cmd.extend(str(s) for s in sources)
    else:
        cmd = [
            compiler, "-std=c++20", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
            "-fno-exceptions", "-fno-rtti", "-DNOVA_ANDROID_POSIX_SHIMS=1",
            "-o", str(out_exe),
        ]
        for inc in includes:
            cmd.extend(["-I", str(inc)])
        cmd.extend(str(s) for s in sources)

    proc = subprocess.run(cmd, cwd=obj_dir, env=env, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(
            f"Compile failed ({out_exe.name}, exit {proc.returncode}):\n"
            f"CMD: {' '.join(cmd)}\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
        )


def run_all_contracts() -> dict:
    stl_report = _audit_zero_stl()

    with tempfile.TemporaryDirectory(prefix="nova_android_native_activity_") as tmp:
        work = Path(tmp)
        kind, compiler, env = _discover_compiler(work)
        shim_dir = work / "shims"
        stubs_cpp = _write_shims(shim_dir)

        exe_suffix = ".exe" if os.name == "nt" else ""
        exe = work / f"native_activity_contracts{exe_suffix}"
        _compile(
            kind, compiler, env,
            sources=[TEST_SOURCE, NATIVE_ACTIVITY_SOURCE, stubs_cpp],
            includes=[shim_dir],
            out_exe=exe,
            obj_dir=work / "obj",
        )

        results: list[dict] = []
        total_assertions = 0
        for case_name in CASES:
            case_dir = work / f"data_{case_name}"
            case_dir.mkdir()
            proc = subprocess.run(
                [str(exe), case_name, str(case_dir)],
                capture_output=True, text=True, check=False, timeout=30,
            )
            if proc.returncode != 0:
                raise RuntimeError(
                    f"Case {case_name} failed (exit {proc.returncode}):\n"
                    f"STDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
                )
            m = re.search(r"CASE\s+\S+:\s+assertions=(\d+)\s+failures=(\d+)", proc.stdout)
            if not m or int(m.group(2)) != 0:
                raise RuntimeError(f"Unexpected output for {case_name}: {proc.stdout!r}")
            count = int(m.group(1))
            total_assertions += count
            results.append({"case": case_name, "assertions": count, "failures": 0})

            if case_name in ("truncation", "pointer_reset", "lifecycle", "frame_pump"):
                for slot in ("p", "q"):
                    for fname in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                        extracted = case_dir / "nova_content" / slot / fname
                        if not extracted.is_file() or extracted.read_bytes() != b"nova-native-activity-contract-asset":
                            raise RuntimeError(f"{case_name}: missing or corrupt extracted asset {extracted}")

        return {
            "status": "PASSED",
            "compiler": {"kind": kind, "executable": compiler},
            "stlAudit": stl_report,
            "cases": results,
            "totalAssertions": total_assertions,
        }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true", help="Emit JSON report only")
    args = parser.parse_args(argv)
    try:
        report = run_all_contracts()
    except Exception as exc:
        print(f"Android NativeActivity contract check FAILED: {exc}", file=sys.stderr)
        return 1

    print(json.dumps(report, indent=2, sort_keys=True))
    if not args.json:
        print(
            f"OK Android NativeActivity contracts PASSED: {report['totalAssertions']} assertions "
            f"across {len(report['cases'])} cases, 0 STL violations."
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
