#include "android_shell.hpp"
#include "android_gles3_surface.hpp"
#include <android/asset_manager_jni.h>
#include <android/log.h>
#include <android/native_window_jni.h>
#include <atomic>
#include <math.h>
#include <stdio.h>
#include <thread>

namespace {
using namespace nova;
using namespace nova::mobile;

constexpr size_t kMaxAssetReadChunk = 65536u;
constexpr uint32_t kMaxSessions = 16u;
constexpr size_t kMaxDiagnosticsUtf8Bytes = 511u;

struct SpinGuard {
    std::atomic<bool>& flag;
    explicit SpinGuard(std::atomic<bool>& f) noexcept : flag(f) {
        while (flag.exchange(true, std::memory_order_acquire)) {
            std::this_thread::yield();
        }
    }
    ~SpinGuard() { flag.store(false, std::memory_order_release); }
    SpinGuard(const SpinGuard&) = delete;
    SpinGuard& operator=(const SpinGuard&) = delete;
};

// Validates that a NUL-terminated buffer is valid JNI modified UTF-8 (no bare 4-byte
// supplementary UTF-8 sequences, no overlong forms, no truncated multi-byte sequences).
bool IsValidModifiedUtf8(const char* text, size_t maxBytes) noexcept {
    if (!text) {
        return false;
    }
    size_t i = 0;
    while (i < maxBytes && text[i] != '\0') {
        const uint8_t b0 = static_cast<uint8_t>(text[i]);
        if (b0 < 0x80u) {
            ++i;
            continue;
        }
        if ((b0 & 0xE0u) == 0xC0u) {
            if (i + 1 >= maxBytes || text[i + 1] == '\0') {
                return false;
            }
            const uint8_t b1 = static_cast<uint8_t>(text[i + 1]);
            if ((b1 & 0xC0u) != 0x80u) {
                return false;
            }
            const uint32_t cp = (static_cast<uint32_t>(b0 & 0x1Fu) << 6) | static_cast<uint32_t>(b1 & 0x3Fu);
            // Modified UTF-8 allows 0xC0 0x80 for U+0000; other 2-byte values must be >= 0x80.
            if (cp != 0u && cp < 0x80u) {
                return false;
            }
            i += 2;
            continue;
        }
        if ((b0 & 0xF0u) == 0xE0u) {
            if (i + 2 >= maxBytes || text[i + 1] == '\0' || text[i + 2] == '\0') {
                return false;
            }
            const uint8_t b1 = static_cast<uint8_t>(text[i + 1]);
            const uint8_t b2 = static_cast<uint8_t>(text[i + 2]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) {
                return false;
            }
            const uint32_t cp = (static_cast<uint32_t>(b0 & 0x0Fu) << 12) |
                                (static_cast<uint32_t>(b1 & 0x3Fu) << 6) |
                                static_cast<uint32_t>(b2 & 0x3Fu);
            if (cp < 0x800u) {
                return false;
            }
            i += 3;
            continue;
        }
        // Raw 4-byte UTF-8 (0xF0..0xF7) and invalid lead/continuation bytes are rejected by JNI NewStringUTF.
        return false;
    }
    return i <= maxBytes && text[i] == '\0';
}

bool HasCleanJniEnv(JNIEnv* env) noexcept {
    return env != nullptr && !env->ExceptionCheck();
}

Result<size_t> ReadAsset(void* ctx, const char* name, Span<uint8_t> output) {
    if (!ctx || !name || name[0] == '\0') {
        return Error{ErrorCode::InvalidArgument, "APK", "asset"};
    }
    AAsset* file = AAssetManager_open(static_cast<AAssetManager*>(ctx), name, AASSET_MODE_STREAMING);
    if (!file) {
        return Error{ErrorCode::NotFound, "APK", "asset"};
    }
    const auto bytes = AAsset_getLength64(file);
    if (bytes < 0 || uint64_t(bytes) > output.Size()) {
        AAsset_close(file);
        return Error{ErrorCode::BufferTooSmall, "APK", "asset"};
    }
    if (bytes > 0 && !output.Data()) {
        AAsset_close(file);
        return Error{ErrorCode::InvalidArgument, "APK", "asset"};
    }
    size_t position = 0;
    const size_t total = static_cast<size_t>(bytes);
    while (position < total) {
        const size_t remaining = total - position;
        const size_t chunk = remaining > kMaxAssetReadChunk ? kMaxAssetReadChunk : remaining;
        const int n = AAsset_read(file, output.Data() + position, chunk);
        if (n <= 0) {
            break;
        }
        position += static_cast<size_t>(n);
    }
    AAsset_close(file);
    if (position != total) {
        return Error{ErrorCode::IOError, "APK", "short read"};
    }
    return position;
}

std::atomic<bool> ownerLock{false};
HeapAllocator owner;

struct SessionBody {
    AndroidShell shell;
    Gles3Surface presenter;
    explicit SessionBody(AllocatorContext alloc) : shell(alloc) {}
};

struct Session {
    HeapAllocator heap;
    Unique<SessionBody> body;
    std::thread::id ownerThread;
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

struct SessionSlot {
    Session* session = nullptr;
    uint64_t generation = 0u;
    bool busy = false;
};

std::atomic<bool> registryLock{false};
SessionSlot sessionSlots[kMaxSessions]{};
uint64_t nextSessionGeneration = 1u;

bool DecodeHandle(jlong handle, uint32_t& outIndex, uint64_t& outGeneration) noexcept {
    if (handle <= 0) {
        return false;
    }
    const uint64_t raw = static_cast<uint64_t>(handle);
    const uint32_t slotTag = static_cast<uint32_t>(raw & 0xFFu);
    const uint64_t gen = raw >> 8;
    if (slotTag == 0u || slotTag > kMaxSessions || gen == 0u) {
        return false;
    }
    outIndex = slotTag - 1u;
    outGeneration = gen;
    return true;
}

jlong RegisterSession(Session* session) noexcept {
    if (!session) {
        return 0;
    }
    SpinGuard guard(registryLock);
    for (uint32_t i = 0; i < kMaxSessions; ++i) {
        if (sessionSlots[i].session == nullptr && !sessionSlots[i].busy) {
            uint64_t gen = nextSessionGeneration++;
            if (gen == 0u || gen > (UINT64_C(0x007FFFFFFFFFFFFF))) {
                nextSessionGeneration = 1u;
                gen = nextSessionGeneration++;
            }
            sessionSlots[i].session = session;
            sessionSlots[i].generation = gen;
            sessionSlots[i].busy = false;
            return static_cast<jlong>((gen << 8) | static_cast<uint64_t>(i + 1u));
        }
    }
    return 0;
}

class SessionLease {
public:
    explicit SessionLease(jlong handle) noexcept {
        uint32_t index = 0u;
        uint64_t gen = 0u;
        if (!DecodeHandle(handle, index, gen)) {
            return;
        }
        SpinGuard guard(registryLock);
        SessionSlot& slot = sessionSlots[index];
        if (!slot.session || slot.generation != gen || slot.busy || !slot.session->body) {
            return;
        }
        if (slot.session->ownerThread != std::this_thread::get_id()) {
            __android_log_write(ANDROID_LOG_ERROR, "NovaShell", "jni session call from non-owner thread");
            return;
        }
        slot.busy = true;
        m_slotIndex = index;
        m_session = slot.session;
    }

    ~SessionLease() {
        if (m_session) {
            SpinGuard guard(registryLock);
            sessionSlots[m_slotIndex].busy = false;
        }
    }

    SessionLease(const SessionLease&) = delete;
    SessionLease& operator=(const SessionLease&) = delete;

    explicit operator bool() const noexcept { return m_session != nullptr; }
    Session& operator*() const noexcept { return *m_session; }
    Session* operator->() const noexcept { return m_session; }

private:
    uint32_t m_slotIndex = 0u;
    Session* m_session = nullptr;
};

Session* TakeSessionForDestroy(jlong handle) noexcept {
    uint32_t index = 0u;
    uint64_t gen = 0u;
    if (!DecodeHandle(handle, index, gen)) {
        return nullptr;
    }
    SpinGuard guard(registryLock);
    SessionSlot& slot = sessionSlots[index];
    if (!slot.session || slot.generation != gen || slot.busy) {
        return nullptr;
    }
    if (slot.session->ownerThread != std::this_thread::get_id()) {
        __android_log_write(ANDROID_LOG_ERROR, "NovaShell", "jni destroy from non-owner thread");
        return nullptr;
    }
    Session* session = slot.session;
    slot.session = nullptr;
    slot.generation = 0u;
    return session;
}

void DestroySessionObject(Session* session, size_t& outOwnerLeaks, size_t& outOwnerLeakBytes) noexcept {
    SpinGuard guard(ownerLock);
    if (session) {
        session->~Session();
        owner.Context().DeallocateRaw(session, sizeof(Session), alignof(Session));
    }
    outOwnerLeaks = owner.ActiveCount();
    outOwnerLeakBytes = owner.ActiveBytes();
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
    if (!HasCleanJniEnv(env) || !manager) {
        __android_log_print(ANDROID_LOG_ERROR, "NovaShell", "assets_ok=0");
        return JNI_FALSE;
    }
    HeapAllocator heap;
    auto* assets = AAssetManager_fromJava(env, manager);
    const Resources resources{assets, ReadAsset};
    const bool ok = assets && resources.VerifyAssets(heap.Context());
    __android_log_print(ok ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, "NovaShell", "assets_ok=%d", int(ok));
    return ok ? JNI_TRUE : JNI_FALSE;
}

NOVA_JNI(jlong, nativeCreate)(JNIEnv* env, jclass) {
    if (!HasCleanJniEnv(env)) {
        __android_log_write(ANDROID_LOG_ERROR, "NovaShell", "create failed");
        return 0;
    }
    Session* rawSession = nullptr;
    {
        SpinGuard guard(ownerLock);
        auto session = MakeUnique<Session>(owner.Context());
        rawSession = session.Release();
    }
    if (!rawSession) {
        __android_log_write(ANDROID_LOG_ERROR, "NovaShell", "create failed");
        return 0;
    }
    rawSession->ownerThread = std::this_thread::get_id();
    rawSession->body = MakeUnique<SessionBody>(rawSession->heap.Context(), rawSession->heap.Context());
    if (!rawSession->body || !rawSession->Shell().Create()) {
        rawSession->body.Reset();
        size_t ignoredLeaks = 0;
        size_t ignoredBytes = 0;
        DestroySessionObject(rawSession, ignoredLeaks, ignoredBytes);
        __android_log_write(ANDROID_LOG_ERROR, "NovaShell", "create failed");
        return 0;
    }
    const jlong handle = RegisterSession(rawSession);
    if (handle == 0) {
        rawSession->Detach("register_failed");
        rawSession->Shell().Destroy();
        rawSession->body.Reset();
        size_t ignoredLeaks = 0;
        size_t ignoredBytes = 0;
        DestroySessionObject(rawSession, ignoredLeaks, ignoredBytes);
        __android_log_write(ANDROID_LOG_ERROR, "NovaShell", "create failed");
        return 0;
    }
    const auto& snap = rawSession->Shell().Probe();
    rawSession->lastLoggedMotionSteps = snap.motionSteps;
    rawSession->lastLoggedResets = snap.resets;
    const auto gles = rawSession->Shell().Gles3Status();
    __android_log_print(ANDROID_LOG_INFO, "NovaShell",
                        "created gles3_init=%d real_egl=%d",
                        int(gles.initialized), int(gles.isRealAndroidEgl));
    return handle;
}

NOVA_JNI(void, nativeDestroy)(JNIEnv* env, jclass, jlong handle) {
    if (!env) {
        return;
    }
    Session* session = TakeSessionForDestroy(handle);
    if (!session) {
        return;
    }
    uint32_t totalSwaps = 0;
    uint32_t totalGlErrors = 0;
    if (session->body) {
        totalSwaps = session->Presenter().TotalSwaps();
        totalGlErrors = session->Presenter().TotalGlErrors();
        session->Detach("destroy");
        session->Shell().Destroy();
        session->body.Reset();
    }
    const size_t sessionLeaks = session->heap.ActiveCount();
    const size_t sessionLeakBytes = session->heap.ActiveBytes();
    const size_t invalidFree = session->heap.InvalidDeallocationCount();
    const size_t crossFree = session->heap.CrossContextDeallocationCount();
    size_t ownerLeaks = 0;
    size_t ownerLeakBytes = 0;
    DestroySessionObject(session, ownerLeaks, ownerLeakBytes);
    __android_log_print(ANDROID_LOG_INFO, "NovaShell",
                        "destroyed session_leaks=%zu session_leak_bytes=%zu invalid_free=%zu cross_free=%zu "
                        "owner_leaks=%zu owner_leak_bytes=%zu total_swaps=%u total_gl_errors=%u",
                        sessionLeaks, sessionLeakBytes, invalidFree, crossFree, ownerLeaks, ownerLeakBytes,
                        unsigned(totalSwaps), unsigned(totalGlErrors));
}

NOVA_JNI(jboolean, nativeStart)(JNIEnv* env, jclass, jlong handle) {
    if (!HasCleanJniEnv(env)) {
        return JNI_FALSE;
    }
    SessionLease session(handle);
    if (!session) {
        return JNI_FALSE;
    }
    const bool ok = session->Shell().Start();
    session->LogLifecycle("start");
    return ok ? JNI_TRUE : JNI_FALSE;
}

NOVA_JNI(jboolean, nativeResume)(JNIEnv* env, jclass, jlong handle) {
    if (!HasCleanJniEnv(env)) {
        return JNI_FALSE;
    }
    SessionLease session(handle);
    if (!session) {
        return JNI_FALSE;
    }
    const bool ok = session->Shell().Resume();
    session->LogLifecycle("resume");
    return ok ? JNI_TRUE : JNI_FALSE;
}

NOVA_JNI(jboolean, nativeStop)(JNIEnv* env, jclass, jlong handle) {
    if (!HasCleanJniEnv(env)) {
        return JNI_FALSE;
    }
    SessionLease session(handle);
    if (!session) {
        return JNI_FALSE;
    }
    const bool ok = session->Shell().Stop();
    session->LogLifecycle("stop");
    return ok ? JNI_TRUE : JNI_FALSE;
}

NOVA_JNI(jboolean, nativePause)(JNIEnv* env, jclass, jlong handle) {
    if (!HasCleanJniEnv(env)) {
        return JNI_FALSE;
    }
    SessionLease session(handle);
    if (!session) {
        return JNI_FALSE;
    }
    const bool ok = session->Shell().Pause();
    session->Detach("pause");
    session->LogLifecycle("pause");
    return ok ? JNI_TRUE : JNI_FALSE;
}

NOVA_JNI(void, nativeTrim)(JNIEnv* env, jclass, jlong handle) {
    if (!env) {
        return;
    }
    SessionLease session(handle);
    if (!session) {
        return;
    }
    session->Shell().TrimMemory();
}

NOVA_JNI(void, nativeFocus)(JNIEnv* env, jclass, jlong handle, jboolean focused) {
    if (!env) {
        return;
    }
    SessionLease session(handle);
    if (!session) {
        return;
    }
    const bool isFocused = (focused != JNI_FALSE);
    session->Shell().WindowFocus(isFocused);
    session->LogLifecycle(isFocused ? "focus_gained" : "focus_lost");
}

NOVA_JNI(jboolean, nativeSurface)(JNIEnv* env, jclass, jlong handle, jobject surface, jfloat density) {
    if (!env) {
        return JNI_FALSE;
    }
    SessionLease s(handle);
    if (!s) {
        return JNI_FALSE;
    }
    s->Detach(surface ? "reattach" : "surface_null");
    if (!surface) {
        return JNI_TRUE;
    }
    if (env->ExceptionCheck() || !isfinite(density) ||
        !(density >= AndroidShell::kMinSurfaceDensity && density <= AndroidShell::kMaxSurfaceDensity) ||
        s->Shell().State() == Phase::New || s->Shell().State() == Phase::Destroyed) {
        __android_log_write(ANDROID_LOG_ERROR, "NovaShell", "EGL surface unavailable");
        return JNI_FALSE;
    }
    ANativeWindow* window = ANativeWindow_fromSurface(env, surface);
    if (!window || !s->Presenter().Attach(s->heap.Context(), window) ||
        !s->Shell().SetSurface(s->Presenter().Width(), s->Presenter().Height(), density)) {
        s->Detach("attach_failed");
        __android_log_write(ANDROID_LOG_ERROR, "NovaShell", "EGL surface unavailable");
        return JNI_FALSE;
    }
    s->firstFrame = true;
    s->framesSinceAttach = 0;
    const auto info = s->Presenter().Info();
    const auto view = s->Shell().Viewport();
    __android_log_print(ANDROID_LOG_INFO, "NovaShell",
                        "gles3_ready gen=%u %ux%u viewport=%d,%d,%u,%u egl=%d.%d "
                        "egl_ver=\"%s\" gl_ver=\"%s\" gl_renderer=\"%s\" gl_errors=%u",
                        unsigned(info.generation), unsigned(info.width), unsigned(info.height),
                        int(view.x), int(view.y), unsigned(view.width), unsigned(view.height),
                        int(info.eglMajor), int(info.eglMinor), info.eglVersion, info.glVersion,
                        info.glRenderer, unsigned(info.glErrorCount));
    return JNI_TRUE;
}

NOVA_JNI(jboolean, nativeFrame)(JNIEnv* env, jclass, jlong handle, jlong timeNs) {
    if (!HasCleanJniEnv(env) || timeNs < 0) {
        return JNI_FALSE;
    }
    SessionLease s(handle);
    if (!s) {
        return JNI_FALSE;
    }
    if (!s->Shell().Running()) {
        return JNI_TRUE;
    }
    if (!s->Shell().Frame(static_cast<uint64_t>(timeNs)) || !s->Presenter().Present(s->Shell())) {
        s->Detach("frame_failed");
        __android_log_write(ANDROID_LOG_ERROR, "NovaShell", "frame failed");
        return JNI_FALSE;
    }
    ++s->framesSinceAttach;
    const auto info = s->Presenter().Info();
    const auto& snap = s->Shell().Probe();
    const auto in = s->Shell().InputStatus();
    if (s->firstFrame) {
        __android_log_print(ANDROID_LOG_INFO, "NovaShell",
                            "frame_presented gen=%u size=%ux%u instances=%u swaps=%u gl_errors=%u "
                            "tick=%llu resets=%u steps=%u move=%d,%d focus=%d,%d",
                            unsigned(info.generation), unsigned(info.width), unsigned(info.height),
                            unsigned(s->Shell().Instances().Size()), unsigned(info.swapCount),
                            unsigned(info.glErrorCount), static_cast<unsigned long long>(snap.tick),
                            unsigned(snap.resets), unsigned(snap.motionSteps),
                            int(snap.moveX), int(snap.moveY), int(snap.x), int(snap.y));
        s->firstFrame = false;
    } else if (s->framesSinceAttach == 4) {
        __android_log_print(ANDROID_LOG_INFO, "NovaShell",
                            "post_attach_steady gen=%u frames=%u swaps=%u gl_errors=%u tick=%llu resets=%u "
                            "steps=%u move=%d,%d focus=%d,%d press_cancels=%u post_resume_taps=%u",
                            unsigned(info.generation), unsigned(s->framesSinceAttach), unsigned(info.swapCount),
                            unsigned(info.glErrorCount), static_cast<unsigned long long>(snap.tick),
                            unsigned(snap.resets), unsigned(snap.motionSteps),
                            int(snap.moveX), int(snap.moveY), int(snap.x), int(snap.y),
                            unsigned(in.pressCancelCount), unsigned(in.postResumeTouchDownCount));
    }
    if (snap.motionSteps != s->lastLoggedMotionSteps || snap.resets != s->lastLoggedResets) {
        s->lastLoggedMotionSteps = snap.motionSteps;
        s->lastLoggedResets = snap.resets;
        __android_log_print(ANDROID_LOG_INFO, "NovaShell",
                            "probe_state gen=%u tick=%llu resets=%u steps=%u "
                            "focus=%d,%d move=%d,%d swaps=%u gl_errors=%u",
                            unsigned(info.generation), static_cast<unsigned long long>(snap.tick),
                            unsigned(snap.resets), unsigned(snap.motionSteps),
                            int(snap.x), int(snap.y), int(snap.moveX), int(snap.moveY),
                            unsigned(info.swapCount), unsigned(info.glErrorCount));
    }
    if (s->touchResultCountdown > 0 && --s->touchResultCountdown == 0) {
        __android_log_print(ANDROID_LOG_INFO, "NovaShell",
                            "touch_result gen=%u tick=%llu resets=%u steps=%u "
                            "focus=%d,%d move=%d,%d pressed=%d post_resume_taps=%u gl_errors=%u",
                            unsigned(info.generation), static_cast<unsigned long long>(snap.tick),
                            unsigned(snap.resets), unsigned(snap.motionSteps),
                            int(snap.x), int(snap.y), int(snap.moveX), int(snap.moveY), int(snap.pressed),
                            unsigned(in.postResumeTouchDownCount), unsigned(info.glErrorCount));
    }
    return JNI_TRUE;
}

NOVA_JNI(jboolean, nativeKey)(JNIEnv* env, jclass, jlong handle, jint key, jboolean down) {
    if (!HasCleanJniEnv(env) || key <= 0) {
        return JNI_FALSE;
    }
    SessionLease s(handle);
    if (!s) {
        return JNI_FALSE;
    }
    auto& shell = s->Shell();
    const bool isDown = (down != JNI_FALSE);
    const bool ok = key == 'R' ? (isDown && shell.Restart()) : shell.Key(static_cast<uint32_t>(key), isDown);
    return ok ? JNI_TRUE : JNI_FALSE;
}

NOVA_JNI(jboolean, nativeTouch)(JNIEnv* env, jclass, jlong handle, jint event, jint id, jfloat x, jfloat y) {
    if (!HasCleanJniEnv(env)) {
        return JNI_FALSE;
    }
    SessionLease s(handle);
    if (!s) {
        return JNI_FALSE;
    }
    const bool finiteCoords = (event == 2 || event == 3) || (isfinite(x) && isfinite(y));
    const bool ok = finiteCoords && event >= 0 && event <= 3 && s->Shell().Touch(Pointer(event), id, x, y);
    if (event != 1) {
        const auto& snap = s->Shell().Probe();
        const auto in = s->Shell().InputStatus();
        __android_log_print(ANDROID_LOG_INFO, "NovaShell",
                            "touch_event action=%s id=%d accepted=%d running=%d epoch=%u post_resume_taps=%u "
                            "press_cancels=%u stale_rejected=%u tick=%llu steps=%u focus=%d,%d",
                            TouchActionName(event), int(id), int(ok), int(s->Shell().Running()),
                            unsigned(in.resumeEpoch), unsigned(in.postResumeTouchDownCount),
                            unsigned(in.pressCancelCount), unsigned(in.rejectedStaleTouchCount),
                            static_cast<unsigned long long>(snap.tick), unsigned(snap.motionSteps),
                            int(snap.x), int(snap.y));
        if (event == 0 && ok) {
            s->touchResultCountdown = 2;
        }
    }
    return ok ? JNI_TRUE : JNI_FALSE;
}

NOVA_JNI(jstring, nativeDiagnostics)(JNIEnv* env, jclass, jlong handle) {
    if (!HasCleanJniEnv(env)) {
        return nullptr;
    }
    SessionLease s(handle);
    if (!s) {
        return nullptr;
    }
    auto& shell = s->Shell();
    const auto gles = shell.Gles3Status();
    const auto in = shell.InputStatus();
    char summary[512]{};
    const int written = snprintf(summary, sizeof(summary),
                                 "gles3=%d real_egl=%d gles3_susp=%d gles3_size=%ux%u gles3_ops=%u/%u/%u "
                                 "swaps=%u gl_errors=%u press_cancels=%u epoch=%u",
                                 int(gles.initialized), int(gles.isRealAndroidEgl), int(gles.surfaceSuspended),
                                 unsigned(gles.surfaceWidth), unsigned(gles.surfaceHeight),
                                 unsigned(gles.resumeCount), unsigned(gles.resizeCount), unsigned(gles.suspendCount),
                                 unsigned(s->Presenter().TotalSwaps()), unsigned(s->Presenter().TotalGlErrors()),
                                 unsigned(in.pressCancelCount), unsigned(in.resumeEpoch));
    if (written < 0 || !IsValidModifiedUtf8(summary, kMaxDiagnosticsUtf8Bytes)) {
        summary[0] = '\0';
    }
    __android_log_print(ANDROID_LOG_INFO, "NovaShell", "diagnostics %s", summary);
    return env->NewStringUTF(summary);
}
