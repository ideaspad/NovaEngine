// Pure C++ NativeActivity entry point for no-VM Android packages (LBSHIP-04).
// Extracts the selected APK assets into internalDataPath and drives NovaAndroid*.
#include <android/asset_manager.h>
#include <android/choreographer.h>
#include <android/input.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <errno.h>
#include <new>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

extern "C" {
int NovaAndroidStart(void* entry, void* nativeWindow, const char* contentRoot, int width, int height) noexcept;
int NovaAndroidState(int flags, void* nativeWindow, int width, int height) noexcept;
int NovaAndroidInput(int kind, int code, int x, int y) noexcept;
int NovaAndroidTick() noexcept;
int NovaAndroidStop() noexcept;
}

namespace {

constexpr const char* kTag = "NovaAndroidNative";
constexpr int kFocus = 1;
constexpr int kVisible = 2;
constexpr int kLost = 4;
constexpr int kSized = 8;
constexpr int kCancel = 16;
constexpr int kCapture = 2;
constexpr int kUncapture = 3;
constexpr int kPending = 1;
constexpr int kCapacity = 6;
constexpr int kCancelled = 8;

struct NativeShell {
    ANativeActivity* activity = nullptr;
    ANativeWindow* window = nullptr;
    AInputQueue* queue = nullptr;
    ALooper* looper = nullptr;
    bool focused = false;
    bool visible = false;
    bool started = false;
    bool finishing = false;
    bool retryState = false;
    bool retryCancel = false;
    bool pointerDown = false;
    bool releasePending = false;
    int releaseX = 0;
    int releaseY = 0;
    int32_t pointerId = -1;
    int width = 0;
    int height = 0;
    char contentRoot[512]{};
};

// This singleTask host runs on the Activity looper. A posted NDK frame cannot be removed.
// Pass a non-repeating ticket to the looper, never a pointer to a possibly destroyed Activity.
struct FrameSlot {
    NativeShell* owner = nullptr;
    uintptr_t ticket = 0;
};
thread_local FrameSlot g_frame{};

// Stop owns the host's window reference independently of the destroyed Activity.
// Only the main looper advances it. An arriving replacement must not start early.
struct StopSlot {
    NativeShell* waiting = nullptr;
    bool pending = false;
    bool posted = false;
};
thread_local StopSlot g_stop{};

bool MakeDir(const char* path) noexcept {
    return mkdir(path, 0700) == 0 || errno == EEXIST;
}

constexpr bool Truncated(int written, size_t capacity) noexcept {
    return written <= 0 || static_cast<size_t>(written) >= capacity;
}

NativeShell* ShellFrom(ANativeActivity* activity) noexcept {
    return activity ? static_cast<NativeShell*>(activity->instance) : nullptr;
}

void ResetPointer(NativeShell& shell) noexcept {
    shell.pointerDown = false;
    shell.pointerId = -1;
    shell.releasePending = false;
}

void OnNativeWindowCreated(ANativeActivity* activity, ANativeWindow* window);

void PumpStop(int64_t, void*) {
    const int status = NovaAndroidStop();
    g_stop.pending = status == kPending;
    g_stop.posted = false;
    if (g_stop.pending) {
        if (AChoreographer* scheduler = AChoreographer_getInstance()) {
            g_stop.posted = true;
            AChoreographer_postFrameCallback64(scheduler, PumpStop, nullptr);
        } else {
            __android_log_print(ANDROID_LOG_ERROR, kTag, "Stop pending without Choreographer");
        }
        return;
    }
    if (status != 0) {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "NovaAndroidStop failed status=%d", status);
    }
    NativeShell* next = g_stop.waiting;
    g_stop.waiting = nullptr;
    if (next && next->window) {
        OnNativeWindowCreated(next->activity, next->window);
    }
}

bool ExtractAsset(AAssetManager* mgr, const char* assetRel, const char* dstPath) noexcept {
    AAsset* asset = AAssetManager_open(mgr, assetRel, AASSET_MODE_STREAMING);
    if (!asset) {
        return false;
    }
    FILE* out = fopen(dstPath, "wb");
    if (!out) {
        AAsset_close(asset);
        return false;
    }
    uint8_t buf[16384];
    bool ok = true;
    for (;;) {
        const int n = AAsset_read(asset, buf, sizeof(buf));
        if (n < 0) {
            ok = false;
            break;
        }
        if (n == 0) {
            break;
        }
        if (fwrite(buf, 1, static_cast<size_t>(n), out) != static_cast<size_t>(n)) {
            ok = false;
            break;
        }
    }
    if (fclose(out) != 0) {
        ok = false;
    }
    AAsset_close(asset);
    return ok;
}

bool ExtractContent(ANativeActivity* activity, char (&root)[512]) noexcept {
    if (!activity || !activity->internalDataPath || !activity->internalDataPath[0] || !activity->assetManager) {
        return false;
    }
    const int rootLen = snprintf(root, sizeof(root), "%s/nova_content", activity->internalDataPath);
    if (Truncated(rootLen, sizeof(root))) {
        root[0] = '\0';
        __android_log_print(ANDROID_LOG_ERROR, kTag, "content root path truncated");
        return false;
    }
    if (!MakeDir(root)) {
        return false;
    }
    struct Slot {
        const char* dir;
        bool demand;
    };
    constexpr Slot kSlots[] = {
#ifdef NOVA_ANDROID_NO_DEMAND_P
        {"p", false},
#else
        {"p", true},
#endif
#ifndef NOVA_ANDROID_NO_Q
#ifdef NOVA_ANDROID_NO_DEMAND_Q
        {"q", false},
#else
        {"q", true},
#endif
#endif
    };
    constexpr const char* kFiles[] = {"delivery.json", "catalog.json", "startup.pack", "onDemand.pack"};
    for (const Slot& slot : kSlots) {
        const char* dir = slot.dir;
        char sub[512]{};
        const int subLen = snprintf(sub, sizeof(sub), "%s/%s", root, dir);
        if (Truncated(subLen, sizeof(sub))) {
            __android_log_print(ANDROID_LOG_ERROR, kTag, "content subdir path truncated for %s", dir);
            return false;
        }
        if (!MakeDir(sub)) {
            return false;
        }
        const unsigned fileCount = slot.demand ? 4 : 3;
        for (unsigned i = 0; i < fileCount; ++i) {
            const char* file = kFiles[i];
            char rel[128]{};
            char dst[512]{};
            const int relLen = snprintf(rel, sizeof(rel), "%s/%s", dir, file);
            const int dstLen = snprintf(dst, sizeof(dst), "%s/%s/%s", root, dir, file);
            if (Truncated(relLen, sizeof(rel)) || Truncated(dstLen, sizeof(dst))) {
                __android_log_print(ANDROID_LOG_ERROR, kTag, "asset path truncated for %s/%s", dir, file);
                return false;
            }
            if (!ExtractAsset(activity->assetManager, rel, dst)) {
                __android_log_print(ANDROID_LOG_ERROR, kTag, "failed extracting asset %s", rel);
                return false;
            }
        }
    }
    return true;
}

bool Active(const NativeShell& shell) noexcept {
    return shell.started && !shell.finishing && shell.visible && shell.focused && shell.window &&
           shell.width > 0 && shell.height > 0;
}

void CancelFrame(NativeShell& shell) noexcept {
    if (g_frame.owner == &shell) {
        g_frame.owner = nullptr;
    }
}

void Fail(NativeShell& shell, const char* operation, int status) noexcept {
    if (!shell.finishing) {
        shell.finishing = true;
        CancelFrame(shell);
        __android_log_print(ANDROID_LOG_ERROR, kTag, "%s failed status=%d", operation, status);
        ANativeActivity_finish(shell.activity);
    }
}

void OnFrame(int64_t frameTimeNanos, void* data);

void Schedule(NativeShell& shell) noexcept {
    if (!Active(shell)) {
        CancelFrame(shell);
        return;
    }
    if (g_frame.owner == &shell) {
        return;
    }
    AChoreographer* choreographer = AChoreographer_getInstance();
    if (!choreographer || g_frame.owner || g_frame.ticket == UINTPTR_MAX) {
        Fail(shell, "AChoreographer", -1);
        return;
    }
    g_frame.owner = &shell;
    ++g_frame.ticket;
    AChoreographer_postFrameCallback64(choreographer, OnFrame, reinterpret_cast<void*>(g_frame.ticket));
}

void SyncState(NativeShell& shell, bool lost = false, bool cancel = false) noexcept {
    if (!shell.started || shell.finishing) {
        return;
    }
    cancel = cancel || shell.retryCancel;
    const int flags = (shell.focused ? kFocus : 0) | (shell.visible ? kVisible : 0) | (lost ? kLost : 0) |
                      (shell.window && shell.width > 0 && shell.height > 0 ? kSized : 0) | (cancel ? kCancel : 0);
    const int status = NovaAndroidState(flags, shell.window, shell.width, shell.height);
    shell.retryState = status == kPending;
    shell.retryCancel = cancel && shell.retryState;
    if (status != 0 && !shell.retryState) {
        Fail(shell, "NovaAndroidState", status);
    }
    Schedule(shell);
}

void ReleasePointer(NativeShell& shell, int x, int y) noexcept {
    ResetPointer(shell);
    const int status = NovaAndroidInput(kUncapture, 1, x, y);
    if (status == kCapacity) {
        // Do not cancel already accepted edges. Retry after Tick drains receipts.
        shell.releasePending = true;
        shell.releaseX = x;
        shell.releaseY = y;
    } else if (status != 0) {
        Fail(shell, "NovaAndroidInput", status);
    }
}

void OnFrame(int64_t /*frameTimeNanos*/, void* data) {
    if (!g_frame.owner || reinterpret_cast<uintptr_t>(data) != g_frame.ticket) {
        return;
    }
    NativeShell& shell = *g_frame.owner;
    g_frame.owner = nullptr;
    if (!Active(shell)) {
        return;
    }
    if (shell.retryState) {
        SyncState(shell);
        if (shell.retryState || !Active(shell)) {
            return;
        }
    }
    const int status = NovaAndroidTick();
    if (status == kPending || status == kCancelled) {
        // A lost device cancels the host capture before the next state sync.
        if (status == kCancelled) {
            ResetPointer(shell);
        }
        shell.retryState = true;
    } else if (status != 0) {
        Fail(shell, "NovaAndroidTick", status);
    } else if (shell.releasePending) {
        ReleasePointer(shell, shell.releaseX, shell.releaseY);
    }
    Schedule(shell);
}

int OnInputEvent(int /*fd*/, int /*events*/, void* data) {
    auto* shell = static_cast<NativeShell*>(data);
    if (!shell || !shell->queue) {
        return 1;
    }
    AInputEvent* event = nullptr;
    while (AInputQueue_getEvent(shell->queue, &event) >= 0) {
        if (AInputQueue_preDispatchEvent(shell->queue, event)) {
            continue;
        }
        int handled = 0;
        if (Active(*shell) && AInputEvent_getType(event) == AINPUT_EVENT_TYPE_MOTION) {
            const int32_t action = AMotionEvent_getAction(event);
            const int32_t masked = action & AMOTION_EVENT_ACTION_MASK;
            const int32_t index = (action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
            const int32_t pid = AMotionEvent_getPointerId(event, index);
            const int x = static_cast<int>(AMotionEvent_getX(event, index));
            const int y = static_cast<int>(AMotionEvent_getY(event, index));
            if (masked == AMOTION_EVENT_ACTION_DOWN && !shell->pointerDown && !shell->releasePending && !shell->retryState &&
                x >= 0 && y >= 0 && x < shell->width && y < shell->height) {
                const int status = NovaAndroidInput(kCapture, 1, x, y);
                if (status == 0) {
                    shell->pointerDown = true;
                    shell->pointerId = pid;
                    handled = 1;
                } else if (status != kCapacity) {
                    Fail(*shell, "NovaAndroidInput", status);
                }
            } else if ((masked == AMOTION_EVENT_ACTION_UP || masked == AMOTION_EVENT_ACTION_POINTER_UP) &&
                       shell->pointerDown && pid == shell->pointerId) {
                ReleasePointer(*shell, x, y);
                handled = 1;
            } else if (masked == AMOTION_EVENT_ACTION_CANCEL && (shell->pointerDown || shell->releasePending)) {
                ResetPointer(*shell);
                SyncState(*shell, false, true);
                handled = 1;
            }
        }
        AInputQueue_finishEvent(shell->queue, event, handled);
    }
    return 1;
}

void OnStart(ANativeActivity* activity) {
    NativeShell* shell = ShellFrom(activity);
    if (!shell) {
        return;
    }
    shell->visible = true;
    SyncState(*shell);
}

void OnResume(ANativeActivity* activity) {
    NativeShell* shell = ShellFrom(activity);
    if (!shell) {
        return;
    }
    shell->visible = true;
    SyncState(*shell);
}

void OnPause(ANativeActivity* activity) {
    NativeShell* shell = ShellFrom(activity);
    if (!shell) {
        return;
    }
    shell->visible = false;
    ResetPointer(*shell);
    SyncState(*shell, false, true);
}

void OnStop(ANativeActivity* activity) {
    NativeShell* shell = ShellFrom(activity);
    if (!shell) {
        return;
    }
    shell->visible = false;
    ResetPointer(*shell);
    SyncState(*shell);
}

void OnWindowFocusChanged(ANativeActivity* activity, int hasFocus) {
    NativeShell* shell = ShellFrom(activity);
    if (!shell) {
        return;
    }
    shell->focused = hasFocus != 0;
    if (!shell->focused) {
        ResetPointer(*shell);
    }
    SyncState(*shell, false, !shell->focused);
}

void OnNativeWindowCreated(ANativeActivity* activity, ANativeWindow* window) {
    NativeShell* shell = ShellFrom(activity);
    if (!shell || !window || shell->finishing) {
        return;
    }
    if (window != shell->window) {
        ResetPointer(*shell);
    }
    shell->window = window;
    shell->width = ANativeWindow_getWidth(window);
    shell->height = ANativeWindow_getHeight(window);
    if (!shell->started) {
        if (g_stop.pending) {
            g_stop.waiting = shell;
            if (!g_stop.posted) {
                PumpStop(0, nullptr);
                if (g_stop.pending && !g_stop.posted) {
                    Fail(*shell, "Stop scheduler", -1);
                }
            }
            return;
        }
        if (!ExtractContent(activity, shell->contentRoot)) {
            Fail(*shell, "ExtractContent", -1);
            return;
        }
        const int status = NovaAndroidStart(nullptr, window, shell->contentRoot, shell->width, shell->height);
        if (status != 0) {
            Fail(*shell, "NovaAndroidStart", status);
            return;
        }
        shell->started = true;
    }
    SyncState(*shell);
}

void OnNativeWindowResized(ANativeActivity* activity, ANativeWindow* window) {
    NativeShell* shell = ShellFrom(activity);
    if (!shell || !window || shell->window != window) {
        return;
    }
    const int width = ANativeWindow_getWidth(window);
    const int height = ANativeWindow_getHeight(window);
    if (width != shell->width || height != shell->height) {
        ResetPointer(*shell);
    }
    shell->width = width;
    shell->height = height;
    SyncState(*shell);
}

void OnNativeWindowDestroyed(ANativeActivity* activity, ANativeWindow* window) {
    NativeShell* shell = ShellFrom(activity);
    if (!shell || shell->window != window) {
        return;
    }
    shell->window = nullptr;
    shell->width = 0;
    shell->height = 0;
    ResetPointer(*shell);
    SyncState(*shell, true, true);
}

void DetachInput(NativeShell& shell) noexcept {
    if (shell.queue) {
        AInputQueue_detachLooper(shell.queue);
        shell.queue = nullptr;
        ResetPointer(shell);
        SyncState(shell, false, true);
    }
}

void OnInputQueueCreated(ANativeActivity* activity, AInputQueue* queue) {
    NativeShell* shell = ShellFrom(activity);
    if (!shell || !queue || shell->queue == queue || shell->finishing) {
        return;
    }
    DetachInput(*shell);
    if (shell->finishing) {
        return;
    }
    shell->looper = ALooper_forThread();
    if (!shell->looper) {
        Fail(*shell, "ALooper_forThread", -1);
        return;
    }
    shell->queue = queue;
    AInputQueue_attachLooper(queue, shell->looper, ALOOPER_POLL_CALLBACK, OnInputEvent, shell);
}

void OnInputQueueDestroyed(ANativeActivity* activity, AInputQueue* queue) {
    NativeShell* shell = ShellFrom(activity);
    if (!shell) {
        return;
    }
    if (!queue || shell->queue == queue) {
        DetachInput(*shell);
    }
}

void OnDestroy(ANativeActivity* activity) {
    NativeShell* shell = ShellFrom(activity);
    if (!shell) {
        return;
    }
    shell->finishing = true;
    CancelFrame(*shell);
    DetachInput(*shell);
    if (g_stop.waiting == shell) {
        g_stop.waiting = nullptr;
    }
    delete shell;
    activity->instance = nullptr;
    if (!g_stop.posted) {
        PumpStop(0, nullptr);
    }
}

} // namespace

extern "C" __attribute__((visibility("default"))) void ANativeActivity_onCreate(
    ANativeActivity* activity, void* /*savedState*/, size_t /*savedStateSize*/) {
    if (!activity || !activity->callbacks) {
        return;
    }
    auto* shell = new (std::nothrow) NativeShell{};
    if (!shell) {
        ANativeActivity_finish(activity);
        return;
    }
    shell->activity = activity;
    activity->instance = shell;
    activity->callbacks->onStart = OnStart;
    activity->callbacks->onResume = OnResume;
    activity->callbacks->onPause = OnPause;
    activity->callbacks->onStop = OnStop;
    activity->callbacks->onDestroy = OnDestroy;
    activity->callbacks->onWindowFocusChanged = OnWindowFocusChanged;
    activity->callbacks->onNativeWindowCreated = OnNativeWindowCreated;
    activity->callbacks->onNativeWindowResized = OnNativeWindowResized;
    activity->callbacks->onNativeWindowDestroyed = OnNativeWindowDestroyed;
    activity->callbacks->onInputQueueCreated = OnInputQueueCreated;
    activity->callbacks->onInputQueueDestroyed = OnInputQueueDestroyed;
}
