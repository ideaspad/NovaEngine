// Pure C++ NativeActivity entry point for no-VM Android packages (LBSHIP-04).
// Extracts p/ and q/ from APK assets into internalDataPath and drives NovaAndroid*.
#include <android/asset_manager.h>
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

struct NativeShell {
    ANativeActivity* activity = nullptr;
    ANativeWindow* window = nullptr;
    AInputQueue* queue = nullptr;
    ALooper* looper = nullptr;
    bool focused = false;
    bool visible = false;
    bool started = false;
    bool pointerDown = false;
    int32_t pointerId = -1;
    int width = 0;
    int height = 0;
    char contentRoot[512]{};
};

bool MakeDir(const char* path) noexcept {
    return mkdir(path, 0700) == 0 || errno == EEXIST;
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
    if (!activity || !activity->internalDataPath || !activity->assetManager) {
        return false;
    }
    if (snprintf(root, sizeof(root), "%s/nova_content", activity->internalDataPath) <= 0) {
        return false;
    }
    if (!MakeDir(root)) {
        return false;
    }
    constexpr const char* kDirs[] = {"p", "q"};
    constexpr const char* kFiles[] = {"delivery.json", "catalog.json", "startup.pack", "onDemand.pack"};
    for (const char* dir : kDirs) {
        char sub[512]{};
        snprintf(sub, sizeof(sub), "%s/%s", root, dir);
        if (!MakeDir(sub)) {
            return false;
        }
        for (const char* file : kFiles) {
            char rel[128]{};
            char dst[512]{};
            snprintf(rel, sizeof(rel), "%s/%s", dir, file);
            snprintf(dst, sizeof(dst), "%s/%s/%s", root, dir, file);
            if (!ExtractAsset(activity->assetManager, rel, dst)) {
                __android_log_print(ANDROID_LOG_ERROR, kTag, "failed extracting asset %s", rel);
                return false;
            }
        }
    }
    return true;
}

void SyncState(NativeShell& shell, bool lost = false, bool cancel = false) noexcept {
    if (!shell.started) {
        return;
    }
    const int flags = (shell.focused ? kFocus : 0) | (shell.visible ? kVisible : 0) | (lost ? kLost : 0) |
                      (shell.window && shell.width > 0 && shell.height > 0 ? kSized : 0) | (cancel ? kCancel : 0);
    (void)NovaAndroidState(flags, shell.window, shell.width, shell.height);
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
        if (shell->started && AInputEvent_getType(event) == AINPUT_EVENT_TYPE_MOTION) {
            const int32_t action = AMotionEvent_getAction(event);
            const int32_t masked = action & AMOTION_EVENT_ACTION_MASK;
            const int32_t index = (action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
            const int32_t pid = AMotionEvent_getPointerId(event, index);
            const int x = static_cast<int>(AMotionEvent_getX(event, index));
            const int y = static_cast<int>(AMotionEvent_getY(event, index));
            if (masked == AMOTION_EVENT_ACTION_DOWN && !shell->pointerDown) {
                shell->pointerDown = true;
                shell->pointerId = pid;
                (void)NovaAndroidInput(kCapture, 1, x, y);
                (void)NovaAndroidTick();
                handled = 1;
            } else if ((masked == AMOTION_EVENT_ACTION_UP || masked == AMOTION_EVENT_ACTION_POINTER_UP) &&
                       shell->pointerDown && pid == shell->pointerId) {
                shell->pointerDown = false;
                shell->pointerId = -1;
                (void)NovaAndroidInput(kUncapture, 1, x, y);
                (void)NovaAndroidTick();
                handled = 1;
            } else if (masked == AMOTION_EVENT_ACTION_CANCEL && shell->pointerDown) {
                shell->pointerDown = false;
                shell->pointerId = -1;
                SyncState(*shell, false, true);
                handled = 1;
            }
        }
        AInputQueue_finishEvent(shell->queue, event, handled);
    }
    return 1;
}

void OnStart(ANativeActivity* activity) {
    auto* shell = static_cast<NativeShell*>(activity->instance);
    shell->visible = true;
    SyncState(*shell);
}

void OnResume(ANativeActivity* activity) {
    auto* shell = static_cast<NativeShell*>(activity->instance);
    shell->visible = true;
    SyncState(*shell);
    if (shell->started) {
        (void)NovaAndroidTick();
    }
}

void OnPause(ANativeActivity* activity) {
    auto* shell = static_cast<NativeShell*>(activity->instance);
    shell->visible = false;
    shell->pointerDown = false;
    SyncState(*shell, false, true);
}

void OnStop(ANativeActivity* activity) {
    auto* shell = static_cast<NativeShell*>(activity->instance);
    shell->visible = false;
    SyncState(*shell);
}

void OnWindowFocusChanged(ANativeActivity* activity, int hasFocus) {
    auto* shell = static_cast<NativeShell*>(activity->instance);
    shell->focused = hasFocus != 0;
    SyncState(*shell, false, !shell->focused);
    if (shell->started && shell->focused && shell->visible) {
        (void)NovaAndroidTick();
    }
}

void OnNativeWindowCreated(ANativeActivity* activity, ANativeWindow* window) {
    auto* shell = static_cast<NativeShell*>(activity->instance);
    shell->window = window;
    shell->width = ANativeWindow_getWidth(window);
    shell->height = ANativeWindow_getHeight(window);
    if (!shell->started) {
        if (ExtractContent(activity, shell->contentRoot) &&
            NovaAndroidStart(nullptr, window, shell->contentRoot, shell->width, shell->height) == 0) {
            shell->started = true;
        }
    }
    SyncState(*shell);
    if (shell->started) {
        (void)NovaAndroidTick();
    }
}

void OnNativeWindowResized(ANativeActivity* activity, ANativeWindow* window) {
    auto* shell = static_cast<NativeShell*>(activity->instance);
    shell->window = window;
    shell->width = ANativeWindow_getWidth(window);
    shell->height = ANativeWindow_getHeight(window);
    SyncState(*shell);
    if (shell->started) {
        (void)NovaAndroidTick();
    }
}

void OnNativeWindowDestroyed(ANativeActivity* activity, ANativeWindow* /*window*/) {
    auto* shell = static_cast<NativeShell*>(activity->instance);
    shell->window = nullptr;
    shell->width = 0;
    shell->height = 0;
    SyncState(*shell, true, true);
}

void OnInputQueueCreated(ANativeActivity* activity, AInputQueue* queue) {
    auto* shell = static_cast<NativeShell*>(activity->instance);
    shell->queue = queue;
    shell->looper = ALooper_forThread();
    if (shell->looper) {
        AInputQueue_attachLooper(queue, shell->looper, ALOOPER_POLL_CALLBACK, OnInputEvent, shell);
    }
}

void OnInputQueueDestroyed(ANativeActivity* activity, AInputQueue* queue) {
    auto* shell = static_cast<NativeShell*>(activity->instance);
    AInputQueue_detachLooper(queue);
    shell->queue = nullptr;
}

void OnDestroy(ANativeActivity* activity) {
    auto* shell = static_cast<NativeShell*>(activity->instance);
    if (shell) {
        while (NovaAndroidStop() == 1) {
        }
        delete shell;
        activity->instance = nullptr;
    }
}

} // namespace

extern "C" __attribute__((visibility("default"))) void ANativeActivity_onCreate(
    ANativeActivity* activity, void* /*savedState*/, size_t /*savedStateSize*/) {
    auto* shell = new (std::nothrow) NativeShell{};
    if (!shell) {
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
