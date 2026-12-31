// Strictly zero-STL C++20 host contract tests for shells/android/library/native_activity.cpp.
//
// Linked directly with shells/android/library/native_activity.cpp using deterministic
// zero-STL Android NDK & POSIX shims (-DNOVA_ANDROID_POSIX_SHIMS=1) driven by
// tests/library/platform/android/run_native_activity_contracts.py under MSVC
// (/std:c++20 /W4 /WX /permissive- /GR- /EHs-c-) or Clang/GCC (-std=c++20 -Wall -Wextra -Werror).
//
// Covers all Wave 2 (#75) Medium fixes:
//   1. Null-instance and null-activity/window/queue safety across all lifecycle callbacks.
//   2. snprintf truncation rejection in ExtractContent() (root, sub, dst boundary lengths).
//   3. Pointer capture/cancel/reset across OnNativeWindowDestroyed, OnPause, OnWindowFocusChanged, and ACTION_CANCEL.
//   4. OnDestroy() returns to the main looper while Stop is pending.
//   5. Full NativeActivity lifecycle, resize, window recreation, and clean teardown.

#include "native_activity_stubs.hpp"

#include <android/asset_manager.h>
#include <android/input.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern "C" {
void ANativeActivity_onCreate(ANativeActivity* activity, void* savedState, size_t savedStateSize);
}

namespace nova::native_activity_contracts {
namespace {

constexpr int kFocus = 1;
constexpr int kVisible = 2;
constexpr int kLost = 4;
constexpr int kSized = 8;
constexpr int kCancel = 16;
constexpr int kActive = kFocus | kVisible | kSized;
constexpr int kCapture = 2;
constexpr int kUncapture = 3;

static_assert(kFocus == 1 && kVisible == 2 && kLost == 4 && kSized == 8 && kCancel == 16);
static_assert(kActive == 11);

struct TestContext {
    uint32_t assertions = 0;
    uint32_t failures = 0;
};

TestContext g_ctx{};

void Check(bool cond, const char* expr, int line) noexcept {
    ++g_ctx.assertions;
    if (!cond) {
        ++g_ctx.failures;
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}

#define NOVA_CHECK(expr) Check((expr), #expr, __LINE__)

bool HasLogContaining(const char* needle) noexcept {
    const uint32_t count = nova::na_stubs::LogCount();
    for (uint32_t i = 0; i < count; ++i) {
        const char* line = nova::na_stubs::LogLine(i);
        if (line && strstr(line, needle) != nullptr) {
            return true;
        }
    }
    return false;
}

void FillPathOfLength(char* buf, size_t cap, size_t len) noexcept {
    if (len >= cap) {
        len = cap - 1;
    }
    if (len > 0) {
        buf[0] = '/';
        for (size_t i = 1; i < len; ++i) {
            buf[i] = (i % 16 == 0) ? '/' : 'a';
        }
    }
    buf[len] = '\0';
}

// Case 1: Null activity, null callbacks, null instance, null window/queue, double destroy.
void CaseNullInstanceSafety() noexcept {
    nova::na_stubs::Reset();

    // onCreate with nullptr activity or nullptr callbacks must be safe no-ops.
    ANativeActivity_onCreate(nullptr, nullptr, 0);

    ANativeActivity noCallbacks{};
    noCallbacks.callbacks = nullptr;
    ANativeActivity_onCreate(&noCallbacks, nullptr, 0);
    NOVA_CHECK(noCallbacks.instance == nullptr);

    // Register callbacks on a valid activity so we get all function pointers.
    ANativeActivityCallbacks cb{};
    ANativeActivity live{};
    live.callbacks = &cb;
    ANativeActivity_onCreate(&live, nullptr, 0);
    NOVA_CHECK(live.instance != nullptr);
    NOVA_CHECK(cb.onStart != nullptr);
    NOVA_CHECK(cb.onResume != nullptr);
    NOVA_CHECK(cb.onPause != nullptr);
    NOVA_CHECK(cb.onStop != nullptr);
    NOVA_CHECK(cb.onDestroy != nullptr);
    NOVA_CHECK(cb.onWindowFocusChanged != nullptr);
    NOVA_CHECK(cb.onNativeWindowCreated != nullptr);
    NOVA_CHECK(cb.onNativeWindowResized != nullptr);
    NOVA_CHECK(cb.onNativeWindowDestroyed != nullptr);
    NOVA_CHECK(cb.onInputQueueCreated != nullptr);
    NOVA_CHECK(cb.onInputQueueDestroyed != nullptr);

    ANativeWindow win{1080, 2400};
    AInputQueue queue{};

    // (a) Invoke every callback with nullptr activity.
    cb.onStart(nullptr);
    cb.onResume(nullptr);
    cb.onPause(nullptr);
    cb.onStop(nullptr);
    cb.onWindowFocusChanged(nullptr, 1);
    cb.onWindowFocusChanged(nullptr, 0);
    cb.onNativeWindowCreated(nullptr, &win);
    cb.onNativeWindowResized(nullptr, &win);
    cb.onNativeWindowDestroyed(nullptr, &win);
    cb.onInputQueueCreated(nullptr, &queue);
    cb.onInputQueueDestroyed(nullptr, &queue);
    cb.onDestroy(nullptr);

    // (b) Invoke every callback with activity->instance == nullptr.
    ANativeActivity nullInst{};
    nullInst.callbacks = &cb;
    nullInst.instance = nullptr;
    cb.onStart(&nullInst);
    cb.onResume(&nullInst);
    cb.onPause(&nullInst);
    cb.onStop(&nullInst);
    cb.onWindowFocusChanged(&nullInst, 1);
    cb.onWindowFocusChanged(&nullInst, 0);
    cb.onNativeWindowCreated(&nullInst, &win);
    cb.onNativeWindowResized(&nullInst, &win);
    cb.onNativeWindowDestroyed(&nullInst, &win);
    cb.onInputQueueCreated(&nullInst, &queue);
    cb.onInputQueueDestroyed(&nullInst, &queue);
    cb.onDestroy(&nullInst);

    // (c) Live shell with nullptr window / queue parameters.
    cb.onNativeWindowCreated(&live, nullptr);
    cb.onNativeWindowResized(&live, nullptr);
    cb.onInputQueueCreated(&live, nullptr);
    cb.onInputQueueDestroyed(&live, nullptr);

    NOVA_CHECK(nova::na_stubs::StartCount() == 0);
    NOVA_CHECK(nova::na_stubs::StateCount() == 0);
    NOVA_CHECK(nova::na_stubs::InputCount() == 0);
    NOVA_CHECK(nova::na_stubs::TickCount() == 0);
    NOVA_CHECK(nova::na_stubs::StopCount() == 0);

    // Destroy once, then call lifecycle callbacks + second destroy after instance is nulled.
    cb.onDestroy(&live);
    NOVA_CHECK(live.instance == nullptr);
    NOVA_CHECK(nova::na_stubs::StopCount() == 1);

    cb.onStart(&live);
    cb.onPause(&live);
    cb.onNativeWindowDestroyed(&live, &win);
    cb.onDestroy(&live);
    NOVA_CHECK(nova::na_stubs::StopCount() == 1);
    NOVA_CHECK(nova::na_stubs::StateCount() == 0);
}

// Case 2: ExtractContent() snprintf truncation rejection at exact buffer boundaries + clean restore.
void CaseTruncationRejection(const char* tempDir) noexcept {
    // 2a. Empty internalDataPath -> rejected before mkdir/open/start.
    {
        nova::na_stubs::Reset();
        ANativeActivityCallbacks cb{};
        AAssetManager mgr{};
        ANativeActivity act{};
        act.callbacks = &cb;
        act.assetManager = &mgr;
        act.internalDataPath = "";
        ANativeActivity_onCreate(&act, nullptr, 0);
        ANativeWindow win{640, 480};
        cb.onNativeWindowCreated(&act, &win);
        NOVA_CHECK(nova::na_stubs::MkdirCount() == 0);
        NOVA_CHECK(mgr.openedCount == 0);
        NOVA_CHECK(nova::na_stubs::FinishCount() == 1);
        NOVA_CHECK(nova::na_stubs::StartCount() == 0);
        cb.onDestroy(&act);
    }

    // 2b. Null internalDataPath & null assetManager -> rejected cleanly.
    {
        nova::na_stubs::Reset();
        ANativeActivityCallbacks cb{};
        AAssetManager mgr{};
        ANativeActivity act{};
        act.callbacks = &cb;
        act.assetManager = &mgr;
        act.internalDataPath = nullptr;
        ANativeActivity_onCreate(&act, nullptr, 0);
        ANativeWindow win{640, 480};
        cb.onNativeWindowCreated(&act, &win);
        NOVA_CHECK(nova::na_stubs::MkdirCount() == 0);
        NOVA_CHECK(nova::na_stubs::StartCount() == 0);

        act.internalDataPath = tempDir;
        act.assetManager = nullptr;
        cb.onNativeWindowCreated(&act, &win);
        NOVA_CHECK(nova::na_stubs::MkdirCount() == 0);
        NOVA_CHECK(nova::na_stubs::StartCount() == 0);
        cb.onDestroy(&act);
    }

    // 2c. root truncation: len=499 -> 499 + 13 ("/nova_content") = 512 >= 512 -> rejected before MakeDir(root).
    {
        nova::na_stubs::Reset();
        nova::na_stubs::SetVirtualMkdir(true);
        char longPath[600]{};
        FillPathOfLength(longPath, sizeof(longPath), 499);
        ANativeActivityCallbacks cb{};
        AAssetManager mgr{};
        ANativeActivity act{};
        act.callbacks = &cb;
        act.assetManager = &mgr;
        act.internalDataPath = longPath;
        ANativeActivity_onCreate(&act, nullptr, 0);
        ANativeWindow win{640, 480};
        cb.onNativeWindowCreated(&act, &win);
        NOVA_CHECK(nova::na_stubs::MkdirCount() == 0);
        NOVA_CHECK(mgr.openedCount == 0);
        NOVA_CHECK(nova::na_stubs::FinishCount() == 1);
        NOVA_CHECK(nova::na_stubs::StartCount() == 0);
        NOVA_CHECK(HasLogContaining("content root path truncated"));
        cb.onDestroy(&act);
    }

    // 2d. sub truncation: len=498 -> root=511 (<512), sub = 511 + 2 ("/p") = 513 >= 512 -> rejected before MakeDir(sub).
    {
        nova::na_stubs::Reset();
        nova::na_stubs::SetVirtualMkdir(true);
        char longPath[600]{};
        FillPathOfLength(longPath, sizeof(longPath), 498);
        ANativeActivityCallbacks cb{};
        AAssetManager mgr{};
        ANativeActivity act{};
        act.callbacks = &cb;
        act.assetManager = &mgr;
        act.internalDataPath = longPath;
        ANativeActivity_onCreate(&act, nullptr, 0);
        ANativeWindow win{640, 480};
        cb.onNativeWindowCreated(&act, &win);
        NOVA_CHECK(nova::na_stubs::MkdirCount() == 1); // root only; sub rejected before MakeDir
        NOVA_CHECK(mgr.openedCount == 0);
        NOVA_CHECK(nova::na_stubs::FinishCount() == 1);
        NOVA_CHECK(nova::na_stubs::StartCount() == 0);
        NOVA_CHECK(HasLogContaining("content subdir path truncated"));
        cb.onDestroy(&act);
    }

    // 2e. dst truncation exact off-by-one: len=483 -> root=496, sub=498, dst("p/delivery.json")=496+16=512 >= 512.
    {
        nova::na_stubs::Reset();
        nova::na_stubs::SetVirtualMkdir(true);
        char longPath[600]{};
        FillPathOfLength(longPath, sizeof(longPath), 483);
        ANativeActivityCallbacks cb{};
        AAssetManager mgr{};
        ANativeActivity act{};
        act.callbacks = &cb;
        act.assetManager = &mgr;
        act.internalDataPath = longPath;
        ANativeActivity_onCreate(&act, nullptr, 0);
        ANativeWindow win{640, 480};
        cb.onNativeWindowCreated(&act, &win);
        NOVA_CHECK(nova::na_stubs::MkdirCount() == 2); // root + sub("p")
        NOVA_CHECK(mgr.openedCount == 0);
        NOVA_CHECK(nova::na_stubs::FinishCount() == 1);              // rejected before ExtractAsset
        NOVA_CHECK(nova::na_stubs::StartCount() == 0);
        NOVA_CHECK(HasLogContaining("asset path truncated"));
        cb.onDestroy(&act);
    }

    // 2f. Exact max-fit boundary: len=482 -> root=495, sub=497, dst("p/delivery.json")=495+16=511 < 512 -> NOT truncated!
    //     Reaches AAssetManager_open (even though fopen on virtual path fails on host OS).
    {
        nova::na_stubs::Reset();
        nova::na_stubs::SetVirtualMkdir(true);
        char maxFitPath[600]{};
        FillPathOfLength(maxFitPath, sizeof(maxFitPath), 482);
        ANativeActivityCallbacks cb{};
        AAssetManager mgr{};
        ANativeActivity act{};
        act.callbacks = &cb;
        act.assetManager = &mgr;
        act.internalDataPath = maxFitPath;
        ANativeActivity_onCreate(&act, nullptr, 0);
        ANativeWindow win{640, 480};
        cb.onNativeWindowCreated(&act, &win);
        NOVA_CHECK(nova::na_stubs::MkdirCount() == 2);
        NOVA_CHECK(mgr.openedCount >= 1);
        NOVA_CHECK(!HasLogContaining("truncated"));
        cb.onDestroy(&act);
    }

    // 2g. Clean restore with real tempDir -> extracts all 8 assets and starts cleanly.
    {
        nova::na_stubs::Reset();
        ANativeActivityCallbacks cb{};
        AAssetManager mgr{};
        ANativeActivity act{};
        act.callbacks = &cb;
        act.assetManager = &mgr;
        act.internalDataPath = tempDir;
        ANativeActivity_onCreate(&act, nullptr, 0);
        ANativeWindow win{1080, 2400};
        cb.onNativeWindowCreated(&act, &win);
        NOVA_CHECK(mgr.openedCount == 8);
        NOVA_CHECK(nova::na_stubs::StartCount() == 1);
        NOVA_CHECK(nova::na_stubs::LastStartEntry() == nullptr);
        NOVA_CHECK(nova::na_stubs::LastStartWidth() == 1080);
        NOVA_CHECK(nova::na_stubs::LastStartHeight() == 2400);
        NOVA_CHECK(strstr(nova::na_stubs::LastStartContentRoot(), "nova_content") != nullptr);
        NOVA_CHECK(!HasLogContaining("truncated"));
        cb.onDestroy(&act);
    }
}

// Case 3: Pointer cancel & reset across OnNativeWindowDestroyed, OnPause, OnWindowFocusChanged, ACTION_CANCEL.
void CasePointerCancelAndReset(const char* tempDir) noexcept {
    nova::na_stubs::Reset();

    ANativeActivityCallbacks cb{};
    AAssetManager mgr{};
    ANativeActivity act{};
    act.callbacks = &cb;
    act.assetManager = &mgr;
    act.internalDataPath = tempDir;
    ANativeActivity_onCreate(&act, nullptr, 0);

    ANativeWindow win1{1080, 2400};
    ANativeWindow win2{1080, 2400};
    AInputQueue queue{};
    cb.onInputQueueCreated(&act, &queue);
    cb.onStart(&act);
    cb.onResume(&act);
    cb.onNativeWindowCreated(&act, &win1);
    cb.onWindowFocusChanged(&act, 1);

    // 3a. Hold pointer pid=42 down, then destroy native window (must reset pointerDown & pointerId!).
    nova::na_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_DOWN, 42, 300.0f, 500.0f);
    nova::na_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_DOWN, 99, 100.0f, 100.0f); // ignored while down
    queue.callback(0, 0, queue.callbackData);
    NOVA_CHECK(queue.finishedCount == 2);
    NOVA_CHECK(queue.handledFlags[0] == 1);
    NOVA_CHECK(queue.handledFlags[1] == 0);
    NOVA_CHECK(nova::na_stubs::InputCount() == 1);
    NOVA_CHECK(nova::na_stubs::LastInputKind() == kCapture);
    NOVA_CHECK(nova::na_stubs::LastInputCode() == 1);

    cb.onNativeWindowDestroyed(&act, &win1);
    NOVA_CHECK((nova::na_stubs::LastStateFlags() & (kLost | kCancel)) == (kLost | kCancel));
    NOVA_CHECK(nova::na_stubs::LastStateWindow() == nullptr);
    NOVA_CHECK(nova::na_stubs::LastStateWidth() == 0);
    NOVA_CHECK(nova::na_stubs::LastStateHeight() == 0);

    // Recreate window & send stale UP for pid=42 (must be ignored!) followed by fresh DOWN + UP for pid=42.
    cb.onNativeWindowCreated(&act, &win2);
    NOVA_CHECK(nova::na_stubs::StartCount() == 1); // already started; must NOT call NovaAndroidStart twice
    NOVA_CHECK(nova::na_stubs::LastStateWindow() == &win2);

    queue.finishedCount = 0;
    const uint32_t inputsBefore = nova::na_stubs::InputCount();
    nova::na_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_UP, 42, 300.0f, 500.0f); // stale UP -> ignored
    nova::na_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_DOWN, 42, 310.0f, 510.0f); // fresh DOWN -> handled
    nova::na_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_UP, 42, 310.0f, 510.0f);   // matching UP -> handled
    queue.callback(0, 0, queue.callbackData);

    NOVA_CHECK(queue.finishedCount == 3);
    NOVA_CHECK(queue.handledFlags[0] == 0);
    NOVA_CHECK(queue.handledFlags[1] == 1);
    NOVA_CHECK(queue.handledFlags[2] == 1);
    NOVA_CHECK(nova::na_stubs::InputCount() == inputsBefore + 2);
    NOVA_CHECK(nova::na_stubs::LastInputKind() == kUncapture);

    // 3b. Hold pointer pid=5 down, then OnPause -> must reset pointerDown & pointerId!
    queue.finishedCount = 0;
    nova::na_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_DOWN, 5, 100.0f, 200.0f);
    queue.callback(0, 0, queue.callbackData);
    NOVA_CHECK(queue.handledFlags[0] == 1);

    cb.onPause(&act);
    NOVA_CHECK((nova::na_stubs::LastStateFlags() & kCancel) == kCancel);
    NOVA_CHECK((nova::na_stubs::LastStateFlags() & kVisible) == 0);
    cb.onResume(&act);

    queue.finishedCount = 0;
    nova::na_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_UP, 5, 100.0f, 200.0f);   // stale UP -> ignored
    nova::na_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_DOWN, 5, 120.0f, 220.0f); // fresh DOWN -> handled
    nova::na_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_CANCEL, 5, 120.0f, 220.0f); // ACTION_CANCEL -> handled
    nova::na_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_CANCEL, 5, 120.0f, 220.0f); // duplicate CANCEL -> ignored
    queue.callback(0, 0, queue.callbackData);
    NOVA_CHECK(queue.finishedCount == 4);
    NOVA_CHECK(queue.handledFlags[0] == 0);
    NOVA_CHECK(queue.handledFlags[1] == 1);
    NOVA_CHECK(queue.handledFlags[2] == 1);
    NOVA_CHECK(queue.handledFlags[3] == 0);
    NOVA_CHECK(nova::na_stubs::LastStateFlags() == (kActive | kCancel));

    // 3c. Hold pointer pid=8 down, lose window focus -> must reset pointerDown & pointerId!
    queue.finishedCount = 0;
    nova::na_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_DOWN, 8, 50.0f, 60.0f);
    queue.callback(0, 0, queue.callbackData);
    NOVA_CHECK(queue.handledFlags[0] == 1);

    cb.onWindowFocusChanged(&act, 0);
    NOVA_CHECK((nova::na_stubs::LastStateFlags() & kCancel) == kCancel);
    NOVA_CHECK((nova::na_stubs::LastStateFlags() & kFocus) == 0);
    cb.onWindowFocusChanged(&act, 1);

    queue.finishedCount = 0;
    nova::na_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_UP, 8, 50.0f, 60.0f);   // stale UP -> ignored
    nova::na_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_DOWN, 8, 55.0f, 65.0f); // fresh DOWN -> handled
    nova::na_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_POINTER_UP, 9, 55.0f, 65.0f); // wrong pid -> ignored
    nova::na_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_POINTER_UP, 8, 55.0f, 65.0f); // right pid -> handled
    queue.callback(0, 0, queue.callbackData);
    NOVA_CHECK(queue.finishedCount == 4);
    NOVA_CHECK(queue.handledFlags[0] == 0);
    NOVA_CHECK(queue.handledFlags[1] == 1);
    NOVA_CHECK(queue.handledFlags[2] == 0);
    NOVA_CHECK(queue.handledFlags[3] == 1);

    cb.onInputQueueDestroyed(&act, &queue);
    NOVA_CHECK(queue.callback == nullptr);
    cb.onDestroy(&act);
    NOVA_CHECK(act.instance == nullptr);
}

// Case 4: Even if sched_yield would fail, there are no waits on this looper.
void CaseDestroyYieldAndFallback() noexcept {
    namespace st = nova::na_stubs;
    struct Sequence {
        unsigned pending;
        int terminal;
        int yieldResult;
    };
    constexpr Sequence sequences[] = {{0, 0, 0}, {5, 0, 0}, {4, 0, -1}, {2, 2, 0}};
    for (const Sequence& sequence : sequences) {
        st::Reset();
        ANativeActivityCallbacks cb{};
        ANativeActivity act{};
        act.callbacks = &cb;
        ANativeActivity_onCreate(&act, nullptr, 0);
        st::SetStopSequence(sequence.pending, sequence.terminal);
        st::SetSchedYieldReturn(sequence.yieldResult);
        cb.onDestroy(&act);
        NOVA_CHECK(act.instance == nullptr);
        for (unsigned i = 0; i < sequence.pending; ++i) {
            NOVA_CHECK(st::StopCount() == i + 1 && st::PendingFrames() == 1);
            st::Vsync();
        }
        NOVA_CHECK(st::StopCount() == sequence.pending + 1 && st::PendingFrames() == 0);
        NOVA_CHECK(st::SchedYieldCount() == 0 && st::NanosleepCount() == 0);
        NOVA_CHECK(st::LastNanosleepSec() == 0 && st::LastNanosleepNsec() == 0);
        NOVA_CHECK(HasLogContaining("NovaAndroidStop failed status=2") == (sequence.terminal != 0));
    }
}

// Case 5: Full lifecycle transitions, resize, and Start failure retry semantics.
void CaseLifecycleAndResize(const char* tempDir) noexcept {
    nova::na_stubs::Reset();

    ANativeActivityCallbacks cb{};
    AAssetManager mgr{};
    ANativeActivity act{};
    act.callbacks = &cb;
    act.assetManager = &mgr;
    act.internalDataPath = tempDir;
    ANativeActivity_onCreate(&act, nullptr, 0);

    // Pre-start callbacks must NOT call NovaAndroidState or NovaAndroidTick.
    cb.onStart(&act);
    cb.onResume(&act);
    cb.onWindowFocusChanged(&act, 1);
    NOVA_CHECK(nova::na_stubs::StateCount() == 0);
    NOVA_CHECK(nova::na_stubs::TickCount() == 0);

    // First NovaAndroidStart fails -> shell.started stays false, no state/tick emitted.
    nova::na_stubs::SetNextStartStatus(2);
    ANativeWindow win{1080, 2400};
    cb.onNativeWindowCreated(&act, &win);
    NOVA_CHECK(nova::na_stubs::StartCount() == 1);
    NOVA_CHECK(nova::na_stubs::StateCount() == 0);
    NOVA_CHECK(nova::na_stubs::TickCount() == 0);

    // A late callback cannot revive a failed Activity. The next one starts cleanly.
    cb.onNativeWindowCreated(&act, &win);
    NOVA_CHECK(nova::na_stubs::FinishCount() == 1);
    NOVA_CHECK(nova::na_stubs::StartCount() == 1);
    NOVA_CHECK(HasLogContaining("NovaAndroidStart failed status=2"));
    cb.onDestroy(&act);
    ANativeActivity_onCreate(&act, nullptr, 0);
    cb.onResume(&act);
    cb.onWindowFocusChanged(&act, 1);
    nova::na_stubs::SetNextStartStatus(0);
    cb.onNativeWindowCreated(&act, &win);
    NOVA_CHECK(nova::na_stubs::StartCount() == 2);
    NOVA_CHECK(nova::na_stubs::StateCount() == 1);
    NOVA_CHECK(nova::na_stubs::LastStateFlags() == kActive);
    NOVA_CHECK(nova::na_stubs::LastStateWidth() == 1080);
    NOVA_CHECK(nova::na_stubs::LastStateHeight() == 2400);
    NOVA_CHECK(nova::na_stubs::PendingFrames() == 1);
    NOVA_CHECK(nova::na_stubs::TickCount() == 0);
    nova::na_stubs::Vsync();
    NOVA_CHECK(nova::na_stubs::TickCount() == 1);

    // Orientation resize -> landscape 2400x1080.
    win.width = 2400;
    win.height = 1080;
    cb.onNativeWindowResized(&act, &win);
    NOVA_CHECK(nova::na_stubs::LastStateFlags() == kActive);
    NOVA_CHECK(nova::na_stubs::LastStateWidth() == 2400);
    NOVA_CHECK(nova::na_stubs::LastStateHeight() == 1080);
    nova::na_stubs::Vsync();
    NOVA_CHECK(nova::na_stubs::TickCount() == 2);

    // Pause -> Stop -> Destroy.
    cb.onPause(&act);
    NOVA_CHECK(nova::na_stubs::LastStateFlags() == (kFocus | kSized | kCancel));
    cb.onStop(&act);
    NOVA_CHECK(nova::na_stubs::LastStateFlags() == (kFocus | kSized));
    cb.onDestroy(&act);
    NOVA_CHECK(act.instance == nullptr);
}

void CaseInputCapacity(const char* tempDir) noexcept {
    namespace st = nova::na_stubs;
    st::Reset();
    ANativeActivityCallbacks cb{};
    AAssetManager assets{};
    ANativeActivity act{&cb, nullptr, tempDir, &assets};
    ANativeWindow win{480, 640};
    AInputQueue queue{};
    ANativeActivity_onCreate(&act, nullptr, 0);
    cb.onInputQueueCreated(&act, &queue);
    cb.onResume(&act);
    cb.onWindowFocusChanged(&act, 1);
    cb.onNativeWindowCreated(&act, &win);
    auto send = [](AInputQueue& target, int action) {
        st::PushMotionEvent(target, action, 7, 41.0f, 83.0f);
        target.callback(0, 0, target.callbackData);
        return target.handledFlags[target.finishedCount - 1];
    };

    st::SetNextInputStatus(6);
    NOVA_CHECK(send(queue, AMOTION_EVENT_ACTION_DOWN) == 0);
    NOVA_CHECK(send(queue, AMOTION_EVENT_ACTION_UP) == 0);
    NOVA_CHECK(st::InputCount() == 1 && st::FinishCount() == 0);
    NOVA_CHECK(send(queue, AMOTION_EVENT_ACTION_DOWN) == 1);
    st::SetNextInputStatus(6);
    NOVA_CHECK(send(queue, AMOTION_EVENT_ACTION_UP) == 1);
    NOVA_CHECK(send(queue, AMOTION_EVENT_ACTION_DOWN) == 0);
    st::SetNextTickStatus(1);
    st::Vsync();
    NOVA_CHECK(st::InputCount() == 3);
    st::SetNextInputStatus(6);
    st::Vsync();
    NOVA_CHECK(st::InputCount() == 4 && st::LastInputKind() == kUncapture);
    st::Vsync();
    NOVA_CHECK(st::InputCount() == 5 && st::LastInputX() == 41 && st::LastInputY() == 83);
    st::Vsync();
    NOVA_CHECK(st::InputCount() == 5 && st::FinishCount() == 0);
    NOVA_CHECK(send(queue, AMOTION_EVENT_ACTION_DOWN) == 1);
    st::SetNextInputStatus(6);
    NOVA_CHECK(send(queue, AMOTION_EVENT_ACTION_UP) == 1);
    cb.onWindowFocusChanged(&act, 0);
    cb.onWindowFocusChanged(&act, 1);
    st::Vsync();
    NOVA_CHECK(st::InputCount() == 7);

    NOVA_CHECK(send(queue, AMOTION_EVENT_ACTION_DOWN) == 1);
    AInputQueue replacement{};
    st::SetNextStateStatus(1);
    cb.onInputQueueCreated(&act, &replacement);
    NOVA_CHECK(queue.callback == nullptr && st::LastStateFlags() == (kActive | kCancel));
    cb.onInputQueueDestroyed(&act, &queue);
    NOVA_CHECK(replacement.callback != nullptr);
    st::Vsync();
    NOVA_CHECK(st::LastStateFlags() == (kActive | kCancel));
    NOVA_CHECK(send(replacement, AMOTION_EVENT_ACTION_UP) == 0);
    NOVA_CHECK(send(replacement, AMOTION_EVENT_ACTION_DOWN) == 1);
    cb.onInputQueueDestroyed(&act, &replacement);
    NOVA_CHECK(replacement.callback == nullptr && st::LastStateFlags() == (kActive | kCancel));
    cb.onInputQueueCreated(&act, &queue);
    NOVA_CHECK(send(queue, AMOTION_EVENT_ACTION_DOWN) == 1);
    st::SetNextInputStatus(9);
    NOVA_CHECK(send(queue, AMOTION_EVENT_ACTION_UP) == 1);
    NOVA_CHECK(st::FinishCount() == 1 && HasLogContaining("NovaAndroidInput failed status=9"));
    cb.onDestroy(&act);
}

void CasePendingRestart(const char* tempDir) noexcept {
    namespace st = nova::na_stubs;
    st::Reset();
    ANativeActivityCallbacks cb{};
    AAssetManager assets{};
    ANativeActivity act{&cb, nullptr, tempDir, &assets};
    ANativeWindow win{480, 640};
    ANativeActivity_onCreate(&act, nullptr, 0);
    st::SetNextStartStatus(9);
    cb.onNativeWindowCreated(&act, &win);
    st::SetStopSequence(0, 1); // Only an external event can unblock cleanup.
    cb.onDestroy(&act);
    NOVA_CHECK(st::StopCount() == 1 && act.instance == nullptr && st::FinishCount() == 1);
    ANativeActivity_onCreate(&act, nullptr, 0);
    cb.onNativeWindowCreated(&act, &win);
    cb.onDestroy(&act);
    NOVA_CHECK(st::StopCount() == 1);
    st::Vsync();
    NOVA_CHECK(st::StartCount() == 1 && st::StopCount() == 2);
    st::SetNextStartStatus(0);
    ANativeActivity_onCreate(&act, nullptr, 0);
    cb.onResume(&act);
    cb.onWindowFocusChanged(&act, 1);
    cb.onNativeWindowCreated(&act, &win);
    for (unsigned i = 0; i < 1025; ++i) {
        st::Vsync();
        NOVA_CHECK(st::StopCount() == i + 3 && st::PendingFrames() == 1);
        NOVA_CHECK(st::StartCount() == 1 && st::TickCount() == 0 && assets.openedCount == 8);
    }
    st::SetStopSequence(0, 0);
    st::Vsync();
    NOVA_CHECK(st::StartCount() == 2 && st::StopCount() == 1028 && assets.openedCount == 16);
    st::Vsync();
    NOVA_CHECK(st::TickCount() == 1 && st::FinishCount() == 1);
    cb.onDestroy(&act);
    st::Vsync();
    NOVA_CHECK(st::PendingFrames() == 0 && st::StopCount() == 1029);
}

void CaseFramePump(const char* tempDir) noexcept {
    namespace st = nova::na_stubs;
    st::Reset();
    ANativeActivityCallbacks cb{};
    ANativeActivity act{};
    AAssetManager assets{};
    act.callbacks = &cb;
    act.assetManager = &assets;
    act.internalDataPath = tempDir;
    ANativeWindow win{1080, 2400};
    AInputQueue queue{};
    ANativeActivity_onCreate(&act, nullptr, 0);
    cb.onInputQueueCreated(&act, &queue);
    cb.onStart(&act);
    cb.onResume(&act);
    cb.onNativeWindowCreated(&act, &win);
    NOVA_CHECK(st::PendingFrames() == 0);
    cb.onWindowFocusChanged(&act, 1);
    cb.onResume(&act);
    cb.onNativeWindowResized(&act, &win);
    NOVA_CHECK(st::PendingFrames() == 1);
    st::Vsync();
    NOVA_CHECK(st::TickCount() == 1);

    // A single tap can queue work which spans several later frames.
    st::PushMotionEvent(queue, AMOTION_EVENT_ACTION_DOWN, 1, 100.0f, 200.0f);
    st::PushMotionEvent(queue, AMOTION_EVENT_ACTION_UP, 1, 100.0f, 200.0f);
    queue.callback(0, 0, queue.callbackData);
    NOVA_CHECK(st::InputCount() == 2);
    NOVA_CHECK(st::TickCount() == 1);
    const uint32_t beforeIdle = st::StateCount();
    for (uint32_t n = 0; n < 60; ++n) {
        NOVA_CHECK(st::PendingFrames() == 1);
        st::Vsync();
        NOVA_CHECK(st::TickCount() == n + 2);
    }
    NOVA_CHECK(st::StateCount() == beforeIdle);

    // A pending resize is retried once per frame before another tick.
    st::SetNextStateStatus(1);
    win.width = 2400;
    win.height = 1080;
    cb.onNativeWindowResized(&act, &win);
    st::SetNextStateStatus(1);
    st::Vsync();
    NOVA_CHECK(st::StateCount() == beforeIdle + 2);
    NOVA_CHECK(st::TickCount() == 61);
    NOVA_CHECK(st::PendingFrames() == 1);
    st::Vsync();
    NOVA_CHECK(st::TickCount() == 62);
    NOVA_CHECK(st::StateCount() == beforeIdle + 3);
    NOVA_CHECK(st::LastStateWidth() == 2400);
    NOVA_CHECK(st::LastStateHeight() == 1080);

    // Pending keeps the active capture. A lost device cancels it inside
    // the host, so an UP before the next state sync must stay in the shell.
    st::PushMotionEvent(queue, AMOTION_EVENT_ACTION_DOWN, 2, 100.0f, 200.0f);
    queue.callback(0, 0, queue.callbackData);
    NOVA_CHECK(st::InputCount() == 3);
    st::SetNextTickStatus(1);
    st::Vsync();
    NOVA_CHECK(st::TickCount() == 63);
    st::PushMotionEvent(queue, AMOTION_EVENT_ACTION_UP, 2, 100.0f, 200.0f);
    queue.callback(0, 0, queue.callbackData);
    NOVA_CHECK(st::InputCount() == 4);
    cb.onResume(&act);
    st::PushMotionEvent(queue, AMOTION_EVENT_ACTION_DOWN, 3, 100.0f, 200.0f);
    queue.callback(0, 0, queue.callbackData);
    NOVA_CHECK(st::InputCount() == 5);
    st::SetNextTickStatus(8);
    st::Vsync();
    NOVA_CHECK(st::TickCount() == 64);
    NOVA_CHECK(st::StateCount() == beforeIdle + 4);
    st::PushMotionEvent(queue, AMOTION_EVENT_ACTION_UP, 3, 100.0f, 200.0f);
    queue.callback(0, 0, queue.callbackData);
    NOVA_CHECK(st::InputCount() == 5);
    st::Vsync();
    NOVA_CHECK(st::TickCount() == 65);
    NOVA_CHECK(st::StateCount() == beforeIdle + 5);
    st::PushMotionEvent(queue, AMOTION_EVENT_ACTION_DOWN, 4, 100.0f, 200.0f);
    st::PushMotionEvent(queue, AMOTION_EVENT_ACTION_UP, 4, 100.0f, 200.0f);
    queue.callback(0, 0, queue.callbackData);
    NOVA_CHECK(st::InputCount() == 7);

    // The NDK may deliver a posted callback after a pause, focus loss, or surface change.
    cb.onPause(&act);
    st::Vsync();
    NOVA_CHECK(st::TickCount() == 65 && st::PendingFrames() == 0);
    cb.onResume(&act);
    cb.onWindowFocusChanged(&act, 0);
    st::Vsync();
    NOVA_CHECK(st::TickCount() == 65 && st::PendingFrames() == 0);
    cb.onWindowFocusChanged(&act, 1);
    cb.onNativeWindowDestroyed(&act, &win);
    cb.onNativeWindowCreated(&act, &win);
    NOVA_CHECK(st::PendingFrames() == 2);
    st::Vsync();
    NOVA_CHECK(st::TickCount() == 66 && st::PendingFrames() == 1);

    // The next Activity may reuse the same memory. Old callbacks cannot tick it.
    cb.onDestroy(&act);
    NOVA_CHECK(queue.callback == nullptr);
    NOVA_CHECK(st::StopCount() == 1);
    ANativeActivity_onCreate(&act, nullptr, 0);
    cb.onResume(&act);
    cb.onWindowFocusChanged(&act, 1);
    cb.onNativeWindowCreated(&act, &win);
    NOVA_CHECK(st::PendingFrames() == 2);
    st::Vsync();
    NOVA_CHECK(st::TickCount() == 67 && st::PendingFrames() == 1);
    NOVA_CHECK(st::FinishCount() == 0);
    st::SetNextTickStatus(9);
    st::Vsync();
    NOVA_CHECK(st::FinishCount() == 1);
    NOVA_CHECK(HasLogContaining("NovaAndroidTick failed status=9"));
    cb.onResume(&act);
    st::Vsync();
    NOVA_CHECK(st::TickCount() == 68 && st::PendingFrames() == 0);
    cb.onDestroy(&act);
    NOVA_CHECK(st::StopCount() == 2);
}

} // namespace
} // namespace nova::native_activity_contracts

int main(int argc, char** argv) {
    using namespace nova::native_activity_contracts;

    const char* selected = (argc >= 2) ? argv[1] : "null_instance";
    const char* tempDir = (argc >= 3) ? argv[2] : ".";

    if (strcmp(selected, "null_instance") == 0) {
        CaseNullInstanceSafety();
    } else if (strcmp(selected, "truncation") == 0) {
        CaseTruncationRejection(tempDir);
    } else if (strcmp(selected, "pointer_reset") == 0) {
        CasePointerCancelAndReset(tempDir);
    } else if (strcmp(selected, "destroy_yield") == 0) {
        CaseDestroyYieldAndFallback();
    } else if (strcmp(selected, "lifecycle") == 0) {
        CaseLifecycleAndResize(tempDir);
    } else if (strcmp(selected, "frame_pump") == 0) {
        CaseFramePump(tempDir);
    } else if (strcmp(selected, "input_capacity") == 0) {
        CaseInputCapacity(tempDir);
    } else if (strcmp(selected, "pending_restart") == 0) {
        CasePendingRestart(tempDir);
    } else {
        fprintf(stderr, "Unknown NativeActivity contract test case: %s\n", selected);
        return 2;
    }

    printf("CASE %s: assertions=%u failures=%u\n", selected, g_ctx.assertions, g_ctx.failures);
    return g_ctx.failures == 0 ? 0 : 1;
}
