#include "game_device.hpp"
#include "android_font.hpp"
#include "native_package.hpp"
#include "runtime_app.hpp"
#include <android/input.h>
#include <android/log.h>
#include <android/native_window_jni.h>

namespace nova::android_game {
namespace {

using Code = runtime2d::RuntimeFrameResultCode;

bool Check(const Result<void>& result) noexcept {
    return result.IsOk() || Report(result.GetError());
}

struct Session {
    jlong id = 0;
    jlong previous = 0;
    char build[64]{};
    rhi::GraphicsProfile profile = rhi::GraphicsProfile::Invalid;
    AndroidFont font;
    GameDevice graphics;
    runtime2d::Runtime2DApp app;
    bool interactive = false;
    bool retryRender = false;

    void Detach() noexcept {
        interactive = false;
        retryRender = false;
        previous = 0;
        if (!graphics.device) return;
        if (!graphics.device->IsLost()) Check(graphics.device->WaitIdle());
        if (app.IsInitialized()) app.OnDeviceLost();
        graphics.Close();
    }

    ~Session() {
        if (graphics.device && !graphics.device->IsLost()) Check(graphics.device->WaitIdle());
        app.Shutdown();
        native::Shutdown();
    }

    bool Start(AllocatorContext allocator, uint32_t w, uint32_t h, float density) noexcept {
        if (app.IsInitialized()) return Check(app.RebindDevice(graphics.device.Get()));
        runtime2d::ProjectConfig config{};
        config.allocator = allocator;
        config.device = graphics.device.Get();
        config.glyphRasterizer = &font;
        config.width = w;
        config.height = h;
        config.dpr = density;
        config.sessionId = static_cast<uint64_t>(id);
        config.colorFormat = graphics.PreferredFormat();
        config.createOffscreenTarget = false;
        if (!native::Prepare(config) || config.buildId != StringView(build)) {
            const auto error = native::PackageError();
            if (!error.IsOk()) Report(error);
            __android_log_write(ANDROID_LOG_ERROR, "NovaGame", "package rejected or build ID mismatch");
            return false;
        }
        if (!Check(app.Initialize(config))) return false;
        if (!native::Ready(app)) {
            const auto error = native::PackageError();
            if (!error.IsOk()) Report(error);
            __android_log_write(ANDROID_LOG_ERROR, "NovaGame", "native::Ready rejected initialized package");
            return false;
        }
        __android_log_write(ANDROID_LOG_INFO, "NovaGame", "Runtime2D initialized");
        return true;
    }

    Code Frame(jlong now) noexcept {
        auto& device = *graphics.device;
        device.Poll();
        if (device.IsLost()) return Code::Failed;
        if (!graphics.image.valid) {
            auto acquired = device.AcquireNextImage(graphics.chain);
            if (acquired.IsErr()) {
                Report(acquired.GetError());
                return Code::Failed;
            }
            graphics.image = acquired.Value();
        }
        // Keep a single acquire outstanding on Busy. Never step the simulation twice for one frame.
        const double dt = previous > 0 && now >= previous ? static_cast<double>(now - previous) * 1e-9 : 0.0;
        app.SetOverrideColorView(graphics.image.view);
        const Code result = retryRender ? app.RenderFrameWithResult(graphics.image.view)
                                        : app.AdvanceFrameWithResult(dt);
        if (!retryRender) previous = now;
        retryRender = result == Code::FrameSlotBusy;
        if (result == Code::Failed) {
            const auto frame = app.LastFrameResult();
            __android_log_print(ANDROID_LOG_ERROR, "NovaGame", "frame failed at stage %u", frame.firstErrorStage);
            if (!frame.firstError.IsOk()) Report(frame.firstError);
        }
        if (result != Code::Presented) return result;
        if (!Check(device.Present(graphics.chain, graphics.image, app.LastSubmissionToken()))) return Code::Failed;
        graphics.image = {};
        app.SetOverrideColorView({});
        if (!interactive) __android_log_print(ANDROID_LOG_INFO, "NovaGame", "Presented %s", build);
        interactive = true;
        return result;
    }
};

// No pointer crosses the JNI boundary. Late callbacks from an old Activity are ignored.
HeapAllocator heap;
Unique<Session> current;

bool Live(jlong id) noexcept { return current && current->id == id; }
bool Active(jlong id) noexcept { return Live(id) && current->interactive && !current->app.IsHostBlocked(); }

template <size_t N>
bool Identity(JNIEnv* env, jstring value, char (&dest)[N]) noexcept {
    if (!value) return false;
    const auto size = env->GetStringUTFLength(value);
    if (size <= 0 || static_cast<size_t>(size) >= N) return false;
    env->GetStringUTFRegion(value, 0, env->GetStringLength(value), dest);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        dest[0] = 0;
        return false;
    }
    dest[size] = 0;
    return true;
}

} // namespace

extern "C" JNIEXPORT jboolean JNICALL Java_com_novaengine_game_GameActivity_boot(
    JNIEnv* env, jclass owner, jlong id, jstring backend, jstring build) {
    if (id <= 0 || current) return false;
    char name[32]{};
    if (!Identity(env, backend, name) || native::Target() != StringView("android") ||
        native::Backend() != StringView(name)) return false;
    auto state = MakeUnique<Session>(heap.Context());
    if (!state || !Identity(env, build, state->build) || native::BuildId() != StringView(state->build) ||
        !state->font.Bind(env, owner)) return false;
    state->profile = rhi::ResolveGraphicsProfile(native::Target(), native::Backend());
    state->id = id;
    current = std::move(state);
    __android_log_write(ANDROID_LOG_INFO, "NovaGame", "Native package SHA256=" NOVA_ANDROID_PACKAGE_SHA);
    return true;
}

// Private Java contract: 0 fatal, 1 attached, 2 transient surface change.
extern "C" JNIEXPORT jint JNICALL Java_com_novaengine_game_GameActivity_attachSurface(
    JNIEnv* env, jclass, jlong id, jobject surface, jint w, jint h, jfloat density,
    jint top, jint bottom, jint left, jint right) {
    if (!Live(id) || !surface || w <= 0 || h <= 0 || !(density > 0)) return 0;
    current->Detach();
    const auto insets = camera::SafeAreaInsets{static_cast<float>(top), static_cast<float>(bottom),
                                               static_cast<float>(left), static_cast<float>(right)};
    const auto result = current->graphics.Open(heap.Context(), current->profile,
                                               ANativeWindow_fromSurface(env, surface), w, h,
                                               static_cast<uint64_t>(id));
    if (result == GameDevice::OpenResult::RetrySurface) return 2;
    if (result != GameDevice::OpenResult::Ready) {
        __android_log_write(ANDROID_LOG_ERROR, "NovaGame", "device or swapchain unavailable");
        return 0;
    }
    __android_log_print(ANDROID_LOG_INFO, "NovaGame", "swapchain %dx%d density %.2f", w, h, density);
    if (!current->Start(heap.Context(), w, h, density)) {
        current->Detach();
        return 0;
    }
    if (!Check(current->app.UpdateSurface(w, h, density, insets))) {
        current->Detach();
        return 0;
    }
    return 1;
}

extern "C" JNIEXPORT void JNICALL Java_com_novaengine_game_GameActivity_detach(JNIEnv*, jclass, jlong id) {
    if (Live(id)) current->Detach();
}

extern "C" JNIEXPORT void JNICALL Java_com_novaengine_game_GameActivity_shutdown(JNIEnv*, jclass, jlong id) {
    if (Live(id)) current.Reset();
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_novaengine_game_GameActivity_lifecycle(
    JNIEnv*, jclass, jlong id, jboolean paused, jboolean focused) {
    if (!Live(id)) return false;
    if (paused || !focused) current->previous = 0;
    auto& app = current->app;
    if (!Check(app.SetSuspendReason(runtime2d::HostSuspendReason::HostSuspend, paused))) return false;
    return app.IsFocused() == static_cast<bool>(focused) || Check(focused ? app.OnFocusGained() : app.OnFocusLost());
}

extern "C" JNIEXPORT jint JNICALL Java_com_novaengine_game_GameActivity_frame(JNIEnv*, jclass, jlong id, jlong now) {
    return Live(id) && current->graphics.device ? static_cast<jint>(current->Frame(now)) : 0;
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_novaengine_game_GameActivity_touch(
    JNIEnv*, jclass, jlong id, jint kind, jint pointer, jfloat x, jfloat y, jlong micros) {
    if (!Active(id) || pointer < 1) return false;
    using Kind = input::EventKind;
    Kind event;
    switch (kind) {
        case AMOTION_EVENT_ACTION_DOWN:
        case AMOTION_EVENT_ACTION_POINTER_DOWN: event = Kind::Down; break;
        case AMOTION_EVENT_ACTION_UP:
        case AMOTION_EVENT_ACTION_POINTER_UP: event = Kind::Up; break;
        case AMOTION_EVENT_ACTION_MOVE: event = Kind::TouchMove; break;
        case AMOTION_EVENT_ACTION_CANCEL: event = Kind::Cancel; break;
        default: return false;
    }
    return Check(current->app.FeedTouch(event, x, y, pointer, micros));
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_novaengine_game_GameActivity_key(
    JNIEnv*, jclass, jlong id, jint code, jboolean down, jboolean repeat, jint modifiers, jlong micros) {
    return Active(id) && Check(current->app.FeedKeyWithModifiers(code, down, repeat, modifiers, micros));
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_novaengine_game_GameActivity_back(JNIEnv*, jclass, jlong id) {
    if (!Active(id)) return false;
    auto handled = current->app.ProcessBackAction();
    return handled.IsOk() && handled.Value();
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_novaengine_game_GameActivity_editing(JNIEnv*, jclass, jlong id) {
    return Active(id) && current->app.WantsTextInput();
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_novaengine_game_GameActivity_text(
    JNIEnv* env, jclass, jlong id, jint operation, jbyteArray bytes) {
    if (!Live(id)) return false;
    auto& app = current->app;
    if (operation == 0) return Check(app.ImeCancelComposition());
    if (!Active(id) || !bytes || !app.WantsTextInput()) return false;
    const auto size = env->GetArrayLength(bytes);
    if (size < 0) return false;
    auto data = env->GetByteArrayElements(bytes, nullptr);
    if (!data) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return false;
    }
    StringView value(reinterpret_cast<const char*>(data), static_cast<size_t>(size));
    const bool accepted = operation == 1 ? Check(app.ImeSetComposition(value)) :
                          operation == 2 ? Check(app.ImeCommitComposition(value)) :
                          operation == 3 && Check(app.FeedTextInput(value));
    env->ReleaseByteArrayElements(bytes, data, JNI_ABORT);
    return accepted;
}

} // namespace nova::android_game
