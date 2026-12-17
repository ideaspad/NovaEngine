#include "android_shell.hpp"
#include "android_gles3_surface.hpp"
#include <android/asset_manager_jni.h>
#include <android/log.h>
#include <android/native_window_jni.h>
#include <stdio.h>

namespace {
using namespace nova;
using namespace nova::mobile;

Result<size_t> ReadAsset(void* ctx, const char* name, Span<uint8_t> output) {
    AAsset* file = AAssetManager_open(static_cast<AAssetManager*>(ctx), name, AASSET_MODE_STREAMING);
    if (!file) {
        return Error{ErrorCode::NotFound, "APK", "asset"};
    }
    const auto bytes = AAsset_getLength64(file);
    if (bytes < 0 || uint64_t(bytes) > output.Size()) {
        AAsset_close(file);
        return Error{ErrorCode::BufferTooSmall, "APK", "asset"};
    }
    size_t position = 0;
    while (position < size_t(bytes)) {
        const int n = AAsset_read(file, output.Data() + position, size_t(bytes) - position);
        if (n <= 0) {
            break;
        }
        position += size_t(n);
    }
    AAsset_close(file);
    if (position != size_t(bytes)) {
        return Error{ErrorCode::IOError, "APK", "short read"};
    }
    return position;
}

HeapAllocator owner;
struct SessionBody {
    AndroidShell shell;
    Gles3Surface presenter;
    explicit SessionBody(AllocatorContext alloc) : shell(alloc) {}
};

struct Session {
    HeapAllocator heap;
    Unique<SessionBody> body;
    bool firstFrame = true;
    uint32_t framesSinceAttach = 0;
    uint32_t lastLoggedMotionSteps = 0;
    uint32_t lastLoggedResets = 0;
    uint32_t touchResultCountdown = 0;

    AndroidShell& Shell() { return body->shell; }
    Gles3Surface& Presenter() { return body->presenter; }

    void LogLifecycle(const char* event) {
        if (!body) {
            return;
        }
        const auto& shell = body->shell;
        const auto& snap = shell.Probe();
        const auto in = shell.InputStatus();
        __android_log_print(ANDROID_LOG_INFO, "NovaShell",
                            "lifecycle event=%s phase=%u running=%d epoch=%u tick=%llu resets=%u steps=%u "
                            "focus=%d,%d press_cancels=%u post_resume_taps=%u",
                            event, unsigned(shell.State()), int(shell.Running()), unsigned(in.resumeEpoch),
                            static_cast<unsigned long long>(snap.tick), unsigned(snap.resets), unsigned(snap.motionSteps),
                            int(snap.x), int(snap.y), unsigned(in.pressCancelCount),
                            unsigned(in.postResumeTouchDownCount));
    }

    void Detach(const char* reason) {
        if (!body) {
            return;
        }
        const bool wasAttached = body->presenter.IsAttached();
        const auto info = body->presenter.Info();
        body->shell.LoseSurface();
        body->presenter.Detach();
        if (wasAttached) {
            __android_log_print(ANDROID_LOG_INFO, "NovaShell",
                                "surface_detached gen=%u size=%ux%u swaps=%u gl_errors=%u reason=%s",
                                unsigned(info.generation), unsigned(info.width), unsigned(info.height),
                                unsigned(info.swapCount), unsigned(info.glErrorCount), reason);
        }
    }
};

Session& Get(jlong handle) {
    return *reinterpret_cast<Session*>(uintptr_t(handle));
}

const char* TouchActionName(jint event) {
    switch (event) {
        case 0: return "down";
        case 1: return "move";
        case 2: return "up";
        case 3: return "cancel";
        default: return "invalid";
    }
}
} // namespace

#define NOVA_JNI(ret, name) extern "C" JNIEXPORT ret JNICALL Java_com_novaengine_android_NovaActivity_##name

NOVA_JNI(jboolean, nativeAssets)(JNIEnv* env, jclass, jobject manager) {
    HeapAllocator heap;
    auto* assets = AAssetManager_fromJava(env, manager);
    const Resources resources{assets, ReadAsset};
    const bool ok = assets && resources.VerifyAssets(heap.Context());
    __android_log_print(ok ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, "NovaShell", "assets_ok=%d", int(ok));
    return ok;
}

NOVA_JNI(jlong, nativeCreate)(JNIEnv*, jclass) {
    auto session = MakeUnique<Session>(owner.Context());
    if (!session) {
        __android_log_write(ANDROID_LOG_ERROR, "NovaShell", "create failed");
        return 0;
    }
    session->body = MakeUnique<SessionBody>(session->heap.Context(), session->heap.Context());
    if (!session->body || !session->Shell().Create()) {
        __android_log_write(ANDROID_LOG_ERROR, "NovaShell", "create failed");
        return 0;
    }
    const auto& snap = session->Shell().Probe();
    session->lastLoggedMotionSteps = snap.motionSteps;
    session->lastLoggedResets = snap.resets;
    const auto gles = session->Shell().Gles3Status();
    __android_log_print(ANDROID_LOG_INFO, "NovaShell",
                        "created gles3_init=%d real_egl=%d",
                        int(gles.initialized), int(gles.isRealAndroidEgl));
    return jlong(reinterpret_cast<uintptr_t>(session.Release()));
}

NOVA_JNI(void, nativeDestroy)(JNIEnv*, jclass, jlong handle) {
    auto& session = Get(handle);
    uint32_t totalSwaps = 0;
    uint32_t totalGlErrors = 0;
    if (session.body) {
        totalSwaps = session.Presenter().TotalSwaps();
        totalGlErrors = session.Presenter().TotalGlErrors();
        session.Detach("destroy");
        session.Shell().Destroy();
        session.body.Reset();
    }
    const size_t sessionLeaks = session.heap.ActiveCount();
    const size_t sessionLeakBytes = session.heap.ActiveBytes();
    const size_t invalidFree = session.heap.InvalidDeallocationCount();
    const size_t crossFree = session.heap.CrossContextDeallocationCount();
    session.~Session();
    owner.Context().DeallocateRaw(&session, sizeof(Session), alignof(Session));
    const size_t ownerLeaks = owner.ActiveCount();
    const size_t ownerLeakBytes = owner.ActiveBytes();
    __android_log_print(ANDROID_LOG_INFO, "NovaShell",
                        "destroyed session_leaks=%zu session_leak_bytes=%zu invalid_free=%zu cross_free=%zu "
                        "owner_leaks=%zu owner_leak_bytes=%zu total_swaps=%u total_gl_errors=%u",
                        sessionLeaks, sessionLeakBytes, invalidFree, crossFree, ownerLeaks, ownerLeakBytes,
                        unsigned(totalSwaps), unsigned(totalGlErrors));
}

NOVA_JNI(jboolean, nativeStart)(JNIEnv*, jclass, jlong handle) {
    auto& session = Get(handle);
    const bool ok = session.Shell().Start();
    session.LogLifecycle("start");
    return ok;
}

NOVA_JNI(jboolean, nativeResume)(JNIEnv*, jclass, jlong handle) {
    auto& session = Get(handle);
    const bool ok = session.Shell().Resume();
    session.LogLifecycle("resume");
    return ok;
}

NOVA_JNI(jboolean, nativeStop)(JNIEnv*, jclass, jlong handle) {
    auto& session = Get(handle);
    const bool ok = session.Shell().Stop();
    session.LogLifecycle("stop");
    return ok;
}

NOVA_JNI(jboolean, nativePause)(JNIEnv*, jclass, jlong handle) {
    auto& session = Get(handle);
    const bool ok = session.Shell().Pause();
    session.Detach("pause");
    session.LogLifecycle("pause");
    return ok;
}

NOVA_JNI(void, nativeTrim)(JNIEnv*, jclass, jlong handle) { Get(handle).Shell().TrimMemory(); }

NOVA_JNI(void, nativeFocus)(JNIEnv*, jclass, jlong handle, jboolean focused) {
    auto& session = Get(handle);
    session.Shell().WindowFocus(focused);
    session.LogLifecycle(focused ? "focus_gained" : "focus_lost");
}

NOVA_JNI(jboolean, nativeSurface)(JNIEnv* env, jclass, jlong handle, jobject surface, jfloat density) {
    auto& s = Get(handle);
    s.Detach(surface ? "reattach" : "surface_null");
    if (!surface) {
        return true;
    }
    if (!s.Presenter().Attach(s.heap.Context(), ANativeWindow_fromSurface(env, surface)) ||
        !s.Shell().SetSurface(s.Presenter().Width(), s.Presenter().Height(), density)) {
        s.Detach("attach_failed");
        __android_log_write(ANDROID_LOG_ERROR, "NovaShell", "EGL surface unavailable");
        return false;
    }
    s.firstFrame = true;
    s.framesSinceAttach = 0;
    const auto info = s.Presenter().Info();
    const auto view = s.Shell().Viewport();
    __android_log_print(ANDROID_LOG_INFO, "NovaShell",
                        "gles3_ready gen=%u %ux%u viewport=%d,%d,%u,%u egl=%d.%d "
                        "egl_ver=\"%s\" gl_ver=\"%s\" gl_renderer=\"%s\" gl_errors=%u",
                        unsigned(info.generation), unsigned(info.width), unsigned(info.height),
                        int(view.x), int(view.y), unsigned(view.width), unsigned(view.height),
                        int(info.eglMajor), int(info.eglMinor), info.eglVersion, info.glVersion,
                        info.glRenderer, unsigned(info.glErrorCount));
    return true;
}

NOVA_JNI(jboolean, nativeFrame)(JNIEnv*, jclass, jlong handle, jlong timeNs) {
    auto& s = Get(handle);
    if (!s.Shell().Running()) {
        return true;
    }
    if (!s.Shell().Frame(uint64_t(timeNs)) || !s.Presenter().Present(s.Shell())) {
        s.Detach("frame_failed");
        __android_log_write(ANDROID_LOG_ERROR, "NovaShell", "frame failed");
        return false;
    }
    ++s.framesSinceAttach;
    const auto info = s.Presenter().Info();
    const auto& snap = s.Shell().Probe();
    const auto in = s.Shell().InputStatus();
    if (s.firstFrame) {
        __android_log_print(ANDROID_LOG_INFO, "NovaShell",
                            "frame_presented gen=%u size=%ux%u instances=%u swaps=%u gl_errors=%u "
                            "tick=%llu resets=%u steps=%u move=%d,%d focus=%d,%d",
                            unsigned(info.generation), unsigned(info.width), unsigned(info.height),
                            unsigned(s.Shell().Instances().Size()), unsigned(info.swapCount),
                            unsigned(info.glErrorCount), static_cast<unsigned long long>(snap.tick),
                            unsigned(snap.resets), unsigned(snap.motionSteps),
                            int(snap.moveX), int(snap.moveY), int(snap.x), int(snap.y));
        s.firstFrame = false;
    } else if (s.framesSinceAttach == 4) {
        __android_log_print(ANDROID_LOG_INFO, "NovaShell",
                            "post_attach_steady gen=%u frames=%u swaps=%u gl_errors=%u tick=%llu resets=%u "
                            "steps=%u move=%d,%d focus=%d,%d press_cancels=%u post_resume_taps=%u",
                            unsigned(info.generation), unsigned(s.framesSinceAttach), unsigned(info.swapCount),
                            unsigned(info.glErrorCount), static_cast<unsigned long long>(snap.tick),
                            unsigned(snap.resets), unsigned(snap.motionSteps),
                            int(snap.moveX), int(snap.moveY), int(snap.x), int(snap.y),
                            unsigned(in.pressCancelCount), unsigned(in.postResumeTouchDownCount));
    }
    if (snap.motionSteps != s.lastLoggedMotionSteps || snap.resets != s.lastLoggedResets) {
        s.lastLoggedMotionSteps = snap.motionSteps;
        s.lastLoggedResets = snap.resets;
        __android_log_print(ANDROID_LOG_INFO, "NovaShell",
                            "probe_state gen=%u tick=%llu resets=%u steps=%u "
                            "focus=%d,%d move=%d,%d swaps=%u gl_errors=%u",
                            unsigned(info.generation), static_cast<unsigned long long>(snap.tick),
                            unsigned(snap.resets), unsigned(snap.motionSteps),
                            int(snap.x), int(snap.y), int(snap.moveX), int(snap.moveY),
                            unsigned(info.swapCount), unsigned(info.glErrorCount));
    }
    if (s.touchResultCountdown > 0 && --s.touchResultCountdown == 0) {
        __android_log_print(ANDROID_LOG_INFO, "NovaShell",
                            "touch_result gen=%u tick=%llu resets=%u steps=%u "
                            "focus=%d,%d move=%d,%d pressed=%d post_resume_taps=%u gl_errors=%u",
                            unsigned(info.generation), static_cast<unsigned long long>(snap.tick),
                            unsigned(snap.resets), unsigned(snap.motionSteps),
                            int(snap.x), int(snap.y), int(snap.moveX), int(snap.moveY), int(snap.pressed),
                            unsigned(in.postResumeTouchDownCount), unsigned(info.glErrorCount));
    }
    return true;
}

NOVA_JNI(jboolean, nativeKey)(JNIEnv*, jclass, jlong handle, jint key, jboolean down) {
    auto& shell = Get(handle).Shell();
    return key == 'R' ? down && shell.Restart() : shell.Key(uint32_t(key), down);
}

NOVA_JNI(jboolean, nativeTouch)(JNIEnv*, jclass, jlong handle, jint event, jint id, jfloat x, jfloat y) {
    auto& s = Get(handle);
    const bool ok = event >= 0 && event <= 3 && s.Shell().Touch(Pointer(event), id, x, y);
    if (event != 1) {
        const auto& snap = s.Shell().Probe();
        const auto in = s.Shell().InputStatus();
        __android_log_print(ANDROID_LOG_INFO, "NovaShell",
                            "touch_event action=%s id=%d accepted=%d running=%d epoch=%u post_resume_taps=%u "
                            "press_cancels=%u stale_rejected=%u tick=%llu steps=%u focus=%d,%d",
                            TouchActionName(event), int(id), int(ok), int(s.Shell().Running()),
                            unsigned(in.resumeEpoch), unsigned(in.postResumeTouchDownCount),
                            unsigned(in.pressCancelCount), unsigned(in.rejectedStaleTouchCount),
                            static_cast<unsigned long long>(snap.tick), unsigned(snap.motionSteps),
                            int(snap.x), int(snap.y));
        if (event == 0 && ok) {
            s.touchResultCountdown = 2;
        }
    }
    return ok;
}

NOVA_JNI(jstring, nativeDiagnostics)(JNIEnv* env, jclass, jlong handle) {
    auto& s = Get(handle);
    auto& shell = s.Shell();
    const auto gles = shell.Gles3Status();
    const auto in = shell.InputStatus();
    char summary[512]{};
    snprintf(summary, sizeof(summary),
             "gles3=%d real_egl=%d gles3_susp=%d gles3_size=%ux%u gles3_ops=%u/%u/%u "
             "swaps=%u gl_errors=%u press_cancels=%u epoch=%u",
             int(gles.initialized), int(gles.isRealAndroidEgl), int(gles.surfaceSuspended),
             unsigned(gles.surfaceWidth), unsigned(gles.surfaceHeight),
             unsigned(gles.resumeCount), unsigned(gles.resizeCount), unsigned(gles.suspendCount),
             unsigned(s.Presenter().TotalSwaps()), unsigned(s.Presenter().TotalGlErrors()),
             unsigned(in.pressCancelCount), unsigned(in.resumeEpoch));
    __android_log_print(ANDROID_LOG_INFO, "NovaShell", "diagnostics %s", summary);
    return env->NewStringUTF(summary);
}
