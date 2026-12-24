#include "game_device.hpp"
#include "android_display_haptics.hpp"
#include "android_font.hpp"
#include "native_package.hpp"
#include "internal/host_frame_wait.hpp"
#include "runtime_app.hpp"
#if defined(NOVA_ANDROID_VULKAN)
#include "presentation/vfx/live_vfx_backend.hpp"
#endif
#include <android/input.h>
#include <android/log.h>
#include <android/native_window_jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

namespace nova::runtime2d {
[[nodiscard]] Result<void> MountRuntimeUiThemeConfigJson(Runtime2DApp& app,
                                                         StringView themeConfigJsonUtf8) noexcept;
[[nodiscard]] Result<void> SwitchRuntimeUiTheme(Runtime2DApp& app, StringView themeId) noexcept;
} // namespace nova::runtime2d

namespace nova::android_game {
namespace {

using Code = runtime2d::RuntimeFrameResultCode;

constexpr size_t kMaxAndroidManifestBytes = 4u * 1024u * 1024u;

uint32_t QueryAndroidHardwareConcurrency() noexcept {
    const long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    return cpus > 0 ? static_cast<uint32_t>(cpus) : 1u;
}

bool ReadBoundedFile(const char* path, AllocatorContext allocator, Array<char>& out) noexcept {
    out.Clear();
    if (path == nullptr || path[0] == '\0' || !allocator.IsValid()) return false;
    FILE* f = fopen(path, "rb");
    if (f == nullptr) return false;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    const long sz = ftell(f);
    if (sz <= 0 || static_cast<size_t>(sz) > kMaxAndroidManifestBytes || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }
    const size_t total = static_cast<size_t>(sz);
    if (!out.Reserve(total + 1u)) {
        fclose(f);
        return false;
    }
    char chunk[4096]{};
    size_t remaining = total;
    while (remaining > 0u) {
        const size_t want = remaining < sizeof(chunk) ? remaining : sizeof(chunk);
        const size_t got = fread(chunk, 1u, want, f);
        if (got != want) {
            fclose(f);
            out.Clear();
            return false;
        }
        for (size_t i = 0u; i < got; ++i) {
            if (!out.TryPushBack(chunk[i])) {
                fclose(f);
                out.Clear();
                return false;
            }
        }
        remaining -= got;
    }
    fclose(f);
    return true;
}

void CopyCstr(char* dst, size_t cap, const char* src) noexcept {
    if (dst == nullptr || cap == 0u) return;
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    const size_t len = strlen(src);
    const size_t n = len < (cap - 1u) ? len : (cap - 1u);
    if (n > 0u) memcpy(dst, src, n);
    dst[n] = '\0';
}

uint64_t MonotonicNs(void*) noexcept {
    timespec time{};
    if (clock_gettime(CLOCK_MONOTONIC, &time) != 0) return 0;
    return static_cast<uint64_t>(time.tv_sec) * 1000000000ull + static_cast<uint64_t>(time.tv_nsec);
}

bool Check(const Result<void>& result) noexcept {
    return result.IsOk() || Report(result.GetError());
}

#if defined(NOVA_ANDROID_VULKAN)
rhi::VulkanVfxDesc Describe(const runtime2d::LiveVfxDispatch& input) noexcept {
    return {input.instanceId, input.worldKey, input.assetGuid, input.step, input.deviceGeneration,
            input.playGeneration, input.particleCount, input.lifetimeSteps, input.stepHz, input.textureSide,
            input.velocityX, input.velocityY, input.sizeX, input.sizeY, input.angularVelocity, input.speedLimit,
            input.firstStep, input.historyCapacity, input.historyLifetimeSteps, input.historySpacing,
            input.historyWidth, input.keepTail};
}

Result<void> PrepareEffect(void* context, const runtime2d::LiveVfxDispatch& input) noexcept {
    auto& graphics = *static_cast<GameDevice*>(context);
    return graphics.device->PrepareLiveVfx(Describe(input));
}

Result<runtime2d::LiveVfxImage> DrawEffect(void* context, const runtime2d::LiveVfxDispatch& input) noexcept {
    auto& graphics = *static_cast<GameDevice*>(context);
    const auto texture = graphics.device->DispatchLiveVfx(Describe(input));
    if (texture.IsErr()) return texture.GetError();
    if (graphics.reportedEffectGeneration != graphics.deviceGeneration) {
        graphics.reportedEffectGeneration = graphics.deviceGeneration;
        __android_log_print(ANDROID_LOG_INFO, "NovaGame",
                            "vfx_dispatch_draw generation=%u particles=%u side=%u step=%llu first=%u history=%u",
                            graphics.deviceGeneration, input.particleCount, input.textureSide,
                            static_cast<unsigned long long>(input.step), input.firstStep, input.historyCapacity);
    }
    return runtime2d::LiveVfxImage{texture.Value(), 1u, 1u, input.instanceId, input.step,
                                   input.deviceGeneration, input.playGeneration};
}

void RetireEffect(void* context, uint64_t id, uint32_t generation) noexcept {
    static_cast<GameDevice*>(context)->device->RetireLiveVfx(id, generation);
}
#endif

struct Session {
    jlong id = 0;
    jlong previous = 0;
    char build[64]{};
    rhi::GraphicsProfile profile = rhi::GraphicsProfile::Invalid;
    AndroidFont font;
    GameDevice graphics;
    runtime2d::Runtime2DApp app;
    AndroidHostManifest hostManifest{};
    AndroidHostManifestDiagnostics hostDiagnostics{};
    bool hostManifestApplied = false;
#if defined(NOVA_ANDROID_WITH_EXTENSION_LOADER) && NOVA_ANDROID_WITH_EXTENSION_LOADER
    AndroidPluginSession pluginSession{};
#endif
    bool interactive = false;
    bool retryRender = false;
    runtime2d::detail::HostFrameWait frameWait{};
    bool refreshSurface = false;
    AndroidVibratorHapticsSink hapticsSink{};
    AndroidDisplayHapticsBridge displayHaptics{};
    jlong lastHapticsTickNs = 0;

    void Detach() noexcept {
        interactive = false;
        // A pending render already consumed its simulation and input, even across rebind.
        frameWait.Reset();
        previous = 0;
        if (!graphics.device) return;
        if (!graphics.device->IsLost()) Check(graphics.device->WaitIdle());
        if (app.IsInitialized()) {
#if defined(NOVA_ANDROID_VULKAN)
            Check(app.SetPresentationVfxBackend({}));
#endif
            app.OnDeviceLost();
        }
        graphics.Close();
    }

    ~Session() {
        displayHaptics.Shutdown();
        hapticsSink.Shutdown();
        if (graphics.device && !graphics.device->IsLost()) Check(graphics.device->WaitIdle());
#if defined(NOVA_ANDROID_VULKAN)
        if (app.IsInitialized() && graphics.device) Check(app.SetPresentationVfxBackend({}));
#endif
        app.Shutdown();
        UnloadHostPlugins();
        native::Shutdown();
    }

    void LogDisplayHapticsDiagnostics(const char* event) noexcept {
        char diagBuf[256]{};
        if (FormatAndroidDisplayHapticsDiagnostics(diagBuf, sizeof(diagBuf),
                                                   displayHaptics.SnapshotDiagnostics()) > 0u) {
            __android_log_print(ANDROID_LOG_INFO, "NovaGame", "DisplayHaptics event=%s %s",
                                event != nullptr ? event : "sync", diagBuf);
        }
    }

    void TickDisplayHaptics(jlong now) noexcept {
        displayHaptics.ReconcileSinkDisconnects(hapticsSink);
        if (lastHapticsTickNs > 0 && now >= lastHapticsTickNs) {
            const double dtSeconds = static_cast<double>(now - lastHapticsTickNs) * 1e-9;
            (void)displayHaptics.TickHaptics(dtSeconds);
        }
        lastHapticsTickNs = now;
    }

    void UnloadHostPlugins() noexcept {
#if defined(NOVA_ANDROID_WITH_EXTENSION_LOADER) && NOVA_ANDROID_WITH_EXTENSION_LOADER
        if (pluginSession.loadedCount > 0u) {
            AndroidPluginUnloadReport report{};
            UnloadAndroidPluginSession(pluginSession, &report);
            hostDiagnostics.unloadedPluginCount += report.unloadedCount;
            hostDiagnostics.loadedPluginCount = 0u;
            graphics.lastHostManifest = hostDiagnostics;
            __android_log_print(ANDROID_LOG_INFO, "NovaGame",
                                "Android plugins unloaded (LIFO) count=%u failed=%u",
                                static_cast<unsigned>(report.unloadedCount),
                                static_cast<unsigned>(report.failedCount));
        }
#endif
        hostManifestApplied = false;
    }

    bool ApplyHostManifestPostStart(AllocatorContext allocator) noexcept {
        if (hostManifestApplied) return true;
        hostManifest = AndroidHostManifest{};
        hostDiagnostics = AndroidHostManifestDiagnostics{};

        const uint32_t hwConcurrency = QueryAndroidHardwareConcurrency();
        Array<char> manifestFileBytes(allocator);
        const char* manifestData = nullptr;
        size_t manifestLen = 0u;

#if defined(NOVA_ANDROID_MANIFEST_JSON)
        manifestData = NOVA_ANDROID_MANIFEST_JSON;
        manifestLen = strlen(manifestData);
#else
        const char* manifestPath = getenv("NOVA_ANDROID_MANIFEST_PATH");
        if (manifestPath != nullptr && manifestPath[0] != '\0') {
            if (!ReadBoundedFile(manifestPath, allocator, manifestFileBytes)) {
                hostDiagnostics.pluginLastStatus = 1;
                CopyCstr(hostDiagnostics.pluginDiagnostic, sizeof(hostDiagnostics.pluginDiagnostic),
                         "failed reading NOVA_ANDROID_MANIFEST_PATH");
                graphics.lastHostManifest = hostDiagnostics;
                LogHostManifestDiagnostics(hostDiagnostics);
                return false;
            }
            manifestData = manifestFileBytes.Data();
            manifestLen = manifestFileBytes.Size();
        }
#endif

        if (manifestData != nullptr && manifestLen > 0u) {
            const AndroidManifestParseResult parsed = ParseAndroidHostManifest(
                manifestData, manifestLen, hostManifest, kAndroidDefaultWorkerThreads, hwConcurrency);
            if (!parsed.IsOk()) {
                hostDiagnostics.manifestParsed = false;
                hostDiagnostics.pluginLastStatus = static_cast<int32_t>(parsed.status);
                CopyCstr(hostDiagnostics.pluginDiagnostic, sizeof(hostDiagnostics.pluginDiagnostic),
                         parsed.diagnostic);
                graphics.lastHostManifest = hostDiagnostics;
                __android_log_print(ANDROID_LOG_ERROR, "NovaGame", "Host manifest parse failed [%s]: %s",
                                    ManifestParseStatusName(parsed.status), parsed.diagnostic);
                LogHostManifestDiagnostics(hostDiagnostics);
                return false;
            }
            hostDiagnostics.manifestParsed = true;
            hostDiagnostics.workerFromManifest = hostManifest.workers.hasWorkerThreads;
            hostDiagnostics.requestedWorkerPolicy = hostManifest.workers.requestedPolicy;
            hostDiagnostics.workerClamped = hostManifest.workers.clampedForPlatform;

            if (hostManifest.workers.hasWorkerThreads) {
                runtime2d::WorkerThreadConfig workerCfg{};
                workerCfg.policy = hostManifest.workers.requestedPolicy;
                if (!Check(app.ReconfigureWorkerThreads(workerCfg))) {
                    graphics.lastHostManifest = hostDiagnostics;
                    LogHostManifestDiagnostics(hostDiagnostics);
                    return false;
                }
            }

            const bool uiThemeConfigured =
                hostManifest.uiTheme.hasDefaultTheme || hostManifest.uiTheme.hasInlineThemes;
            hostDiagnostics.uiThemeConfigured = uiThemeConfigured;
            if (hostManifest.uiTheme.hasDefaultTheme) {
                CopyCstr(hostDiagnostics.defaultTheme, sizeof(hostDiagnostics.defaultTheme),
                         hostManifest.uiTheme.defaultTheme);
            }
            if (uiThemeConfigured) {
                runtime2d::Runtime2DApp::UiGlyphStats uiProbe{};
                if (app.QueryUiGlyphStats(uiProbe)) {
                    const char* uiSlice = nullptr;
                    size_t uiSliceLen = 0u;
                    if (ExtractAndroidManifestUiObjectSlice(manifestData, manifestLen, uiSlice, uiSliceLen)) {
                        if (!Check(runtime2d::MountRuntimeUiThemeConfigJson(
                                app, StringView(uiSlice, uiSliceLen)))) {
                            graphics.lastHostManifest = hostDiagnostics;
                            LogHostManifestDiagnostics(hostDiagnostics);
                            return false;
                        }
                        hostDiagnostics.uiThemeMounted = true;
                    } else if (hostManifest.uiTheme.hasDefaultTheme) {
                        if (!Check(runtime2d::SwitchRuntimeUiTheme(
                                app, StringView(hostManifest.uiTheme.defaultTheme)))) {
                            graphics.lastHostManifest = hostDiagnostics;
                            LogHostManifestDiagnostics(hostDiagnostics);
                            return false;
                        }
                        hostDiagnostics.uiThemeMounted = true;
                    }
                }
            }

            hostDiagnostics.pluginManifestPresent = hostManifest.plugins.present;
            hostDiagnostics.declaredPluginCount = hostManifest.plugins.count;
            if (hostManifest.plugins.present && hostManifest.plugins.count > 0u) {
                const char* pluginRoot = getenv("NOVA_ANDROID_PLUGIN_DIR");
#if defined(NOVA_ANDROID_WITH_EXTENSION_LOADER) && NOVA_ANDROID_WITH_EXTENSION_LOADER
                const int32_t loadStatus = LoadAndroidPluginSession(
                    hostManifest.plugins, pluginRoot, pluginSession, hostDiagnostics.pluginDiagnostic,
                    sizeof(hostDiagnostics.pluginDiagnostic));
                hostDiagnostics.pluginLastStatus = loadStatus;
                hostDiagnostics.loadedPluginCount = pluginSession.loadedCount;
                if (loadStatus != NOVA_EXT_OK) {
                    graphics.lastHostManifest = hostDiagnostics;
                    __android_log_print(ANDROID_LOG_ERROR, "NovaGame",
                                        "Android .so plugin load failed status=%d diag=%s",
                                        static_cast<int>(loadStatus), hostDiagnostics.pluginDiagnostic);
                    LogHostManifestDiagnostics(hostDiagnostics);
                    return false;
                }
#else
                (void)pluginRoot;
                hostDiagnostics.pluginLastStatus = 23; // NOVA_EXT_ERR_UNSUPPORTED
                CopyCstr(hostDiagnostics.pluginDiagnostic, sizeof(hostDiagnostics.pluginDiagnostic),
                         "dynamic .so plugin loader not linked in this Android shell build");
                graphics.lastHostManifest = hostDiagnostics;
                LogHostManifestDiagnostics(hostDiagnostics);
                return false;
#endif
            }
        }

        const runtime2d::RuntimeJobDiagnostics jobDiag = app.QueryJobDiagnostics();
        hostDiagnostics.requestedWorkerPolicy = jobDiag.configuredPolicy;
        hostDiagnostics.activeWorkers = app.WorkerThreadCount();
        hostDiagnostics.hardwareConcurrency =
            jobDiag.hardwareConcurrency != 0u ? jobDiag.hardwareConcurrency : hwConcurrency;
        graphics.lastHostManifest = hostDiagnostics;
        LogHostManifestDiagnostics(hostDiagnostics);
        hostManifestApplied = true;
        return true;
    }

    Result<void> BindEffects() noexcept {
#if defined(NOVA_ANDROID_VULKAN)
        return app.SetPresentationVfxBackend({&graphics, PrepareEffect, DrawEffect, RetireEffect, true});
#else
        return {};
#endif
    }

    static Result<void> MountPackage(void* context, runtime2d::Runtime2DApp& runtime) noexcept {
        auto& self = *static_cast<Session*>(context);
        const auto effects = self.BindEffects();
        if (effects.IsErr()) return effects.GetError();
        if (native::Ready(runtime)) return {};
        const auto error = native::PackageError();
        if (!error.IsOk()) return error;
        return Error{ErrorCode::InvalidState, "NovaGame", "native::Ready rejected package"};
    }

    bool Start(AllocatorContext allocator, uint32_t w, uint32_t h, float density) noexcept {
        if (app.IsInitialized()) return Check(app.RebindDevice(graphics.device.Get())) && Check(BindEffects());
        runtime2d::ProjectConfig config{};
        config.allocator = allocator;
        config.device = graphics.device.Get();
        config.glyphRasterizer = &font;
        config.width = w;
        config.height = h;
        config.dpr = density;
        config.sessionId = static_cast<uint64_t>(id);
        config.monotonicClockNs = MonotonicNs;
        config.colorFormat = graphics.PreferredFormat();
        config.createOffscreenTarget = false;
        if (!native::Prepare(config) || config.buildId != StringView(build)) {
            const auto error = native::PackageError();
            if (!error.IsOk()) Report(error);
            __android_log_write(ANDROID_LOG_ERROR, "NovaGame", "package rejected or build ID mismatch");
            native::Shutdown();
            return false;
        }
        // Publish resources before the initial LoadLevel/on_reset. The runtime
        // rolls back first, while the package and GPU callbacks are still live.
        if (!Check(app.InitializeWithPackage(config, MountPackage, this))) {
            native::Shutdown();
            return false;
        }
        __android_log_write(ANDROID_LOG_INFO, "NovaGame", "Runtime2D initialized");
        return true;
    }

    Code Frame(jlong now) noexcept {
        refreshSurface = false;
        auto& device = *graphics.device;
        const auto ready = graphics.TryAcquire();
        if (ready.IsErr()) {
            if (OutOfDate(ready.GetError())) {
                interactive = false;
                refreshSurface = true;
                return Code::NoOutput;
            }
            Report(ready.GetError());
            return Code::Failed;
        }
        if (!ready.Value()) return Busy("acquire");
        // Keep a single acquire outstanding on Busy. Never step the simulation twice for one frame.
        const double dt = previous > 0 && now >= previous ? static_cast<double>(now - previous) * 1e-9 : 0.0;
        app.SetOverrideColorView(graphics.image.view);
        const Code result = retryRender ? app.RenderFrameWithResult(graphics.image.view)
                                        : app.AdvanceFrameWithResult(dt);
        if (!retryRender) previous = now;
        retryRender = result == Code::FrameSlotBusy;
        if (retryRender) return Busy("render");
        if (result == Code::Failed) {
            const auto frame = app.LastFrameResult();
            __android_log_print(ANDROID_LOG_ERROR, "NovaGame", "frame failed at stage %u", frame.firstErrorStage);
            if (!frame.firstError.IsOk()) Report(frame.firstError);
        }
        if (result != Code::Presented) return result;
        const auto shown = device.Present(graphics.chain, graphics.image, app.LastSubmissionToken());
        if (shown.IsErr() && !OutOfDate(shown.GetError())) {
            Report(shown.GetError());
            return Code::Failed;
        }
        frameWait.Reset();
        graphics.image = {};
        app.SetOverrideColorView({});
        if (shown.IsErr()) {
            // OUT_OF_DATE consumes this acquire, but the device remains valid.
            interactive = false;
            refreshSurface = true;
            return Code::NoOutput;
        }
        if (!interactive) __android_log_print(ANDROID_LOG_INFO, "NovaGame", "Presented %s", build);
        interactive = true;
        return result;
    }

    Code Busy(const char* stage) noexcept {
        if (!frameWait.ObserveBusy(MonotonicNs(nullptr))) return Code::FrameSlotBusy;
        __android_log_print(ANDROID_LOG_ERROR, "NovaGame", "frame wait timeout stage=%s count=%u elapsedNs=%llu",
                            stage, frameWait.Count(), static_cast<unsigned long long>(frameWait.ElapsedNs()));
        return Code::Failed;
    }

    int PendingResize() noexcept {
        // attachLatest consumes this callback without calling frame(). Release the
        // attachment before returning RETRY_SURFACE, as Java then clears attached.
        if (Busy("resize") == Code::FrameSlotBusy) return 4;
        Detach();
        return 2;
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
    state->displayHaptics.SetHapticsSink(&state->hapticsSink);
    current = std::move(state);
    __android_log_write(ANDROID_LOG_INFO, "NovaGame", "Native package SHA256=" NOVA_ANDROID_PACKAGE_SHA);
    return true;
}

// Private Java contract: 0 fatal, 1 attached, 2 transient surface change,
// 4 old submissions still pending (keep the existing attachment and poll next frame).
extern "C" JNIEXPORT jint JNICALL Java_com_novaengine_game_GameActivity_attachSurface(
    JNIEnv* env, jclass, jlong id, jobject surface, jint w, jint h, jfloat density,
    jint top, jint bottom, jint left, jint right) {
    if (!Live(id) || !surface || w <= 0 || h <= 0 || !(density > 0)) return 0;
    const AndroidSafeAreaInsetsPx cutoutPx{
        static_cast<float>(top), static_cast<float>(bottom),
        static_cast<float>(left), static_cast<float>(right)};
    const auto stagedMetrics = current->displayHaptics.StageAndroidPhysicalInsets(
        static_cast<uint32_t>(w), static_cast<uint32_t>(h), density, cutoutPx);
    if (!stagedMetrics) {
        Report(stagedMetrics.GetError());
        return 0;
    }
    const auto insets = camera::SafeAreaInsets{static_cast<float>(top), static_cast<float>(bottom),
                                               static_cast<float>(left), static_cast<float>(right)};
    ANativeWindow* window = ANativeWindow_fromSurface(env, surface);
    const auto resized = current->refreshSurface && current->graphics.image.valid
        ? GameDevice::ResizeResult::Rebuild
        : current->graphics.TryResize(window, w, h);
    if (resized != GameDevice::ResizeResult::Rebuild) {
        ANativeWindow_release(window);
        current->interactive = false;
        current->previous = 0;
        current->lastHapticsTickNs = 0;
        if (resized == GameDevice::ResizeResult::Pending) {
            (void)current->displayHaptics.RollbackDisplayMetrics();
            return current->PendingResize();
        }
        current->frameWait.SetExtent(w, h);
        if (Check(current->app.UpdateSurface(w, h, density, insets))) {
            (void)current->displayHaptics.CommitDisplayMetrics();
            current->displayHaptics.OnStop(false);
            current->displayHaptics.OnSurfaceAttached();
            current->LogDisplayHapticsDiagnostics("resize");
            return 1;
        }
        (void)current->displayHaptics.RollbackDisplayMetrics();
        current->displayHaptics.CancelAllHaptics();
        current->Detach();
        return 0;
    }
    current->lastHapticsTickNs = 0;
    current->displayHaptics.CancelAllHaptics();
    current->Detach();
    const auto result = current->graphics.Open(heap.Context(), current->profile, window, w, h,
                                               static_cast<uint64_t>(id));
    if (result == GameDevice::OpenResult::RetrySurface) {
        (void)current->displayHaptics.RollbackDisplayMetrics();
        return 2;
    }
    if (result != GameDevice::OpenResult::Ready) {
        (void)current->displayHaptics.RollbackDisplayMetrics();
        __android_log_write(ANDROID_LOG_ERROR, "NovaGame", "device or swapchain unavailable");
        return 0;
    }
    __android_log_print(ANDROID_LOG_INFO, "NovaGame", "swapchain %dx%d density %.2f", w, h, density);
    current->frameWait.SetExtent(w, h);
    if (!current->Start(heap.Context(), w, h, density)) {
        current->Detach();
        (void)current->displayHaptics.RollbackDisplayMetrics();
        return 0;
    }
    if (!Check(current->app.UpdateSurface(w, h, density, insets))) {
        current->Detach();
        (void)current->displayHaptics.RollbackDisplayMetrics();
        return 0;
    }
    (void)current->displayHaptics.CommitDisplayMetrics();
    current->displayHaptics.OnStop(false);
    current->displayHaptics.OnSurfaceAttached();
    if (!current->ApplyHostManifestPostStart(heap.Context())) {
        current->Detach();
        return 0;
    }
    current->LogDisplayHapticsDiagnostics("attach");
    return 1;
}

// Same live surface, new safe area. Avoid a swapchain reconfiguration,
// a new Presented marker and a gap in touch delivery.
extern "C" JNIEXPORT jint JNICALL Java_com_novaengine_game_GameActivity_updateInsets(
    JNIEnv*, jclass, jlong id, jint w, jint h, jfloat density,
    jint top, jint bottom, jint left, jint right) {
    if (!Live(id) || !current->graphics.device || w <= 0 || h <= 0 || !(density > 0)) return 0;
    const auto size = current->graphics.Extent();
    if (size.width != static_cast<uint32_t>(w) || size.height != static_cast<uint32_t>(h)) return 0;
    const AndroidSafeAreaInsetsPx cutoutPx{
        static_cast<float>(top), static_cast<float>(bottom),
        static_cast<float>(left), static_cast<float>(right)};
    const auto stagedMetrics = current->displayHaptics.StageAndroidPhysicalInsets(
        size.width, size.height, density, cutoutPx);
    if (!stagedMetrics) {
        Report(stagedMetrics.GetError());
        return 0;
    }
    const auto insets = camera::SafeAreaInsets{static_cast<float>(top), static_cast<float>(bottom),
                                               static_cast<float>(left), static_cast<float>(right)};
    const auto updated = current->app.UpdateSurface(size.width, size.height, density, insets);
    if (updated.IsOk()) {
        (void)current->displayHaptics.CommitDisplayMetrics();
        current->LogDisplayHapticsDiagnostics("insets");
        return 1;
    }
    (void)current->displayHaptics.RollbackDisplayMetrics();
    const auto code = updated.GetError().code;
    if (code == ErrorCode::OutOfCapacity || code == ErrorCode::InvalidState) return 4;
    Report(updated.GetError());
    return 0;
}

extern "C" JNIEXPORT void JNICALL Java_com_novaengine_game_GameActivity_detach(JNIEnv*, jclass, jlong id) {
    if (Live(id)) {
        current->lastHapticsTickNs = 0;
        current->displayHaptics.OnStop(true);
        current->displayHaptics.OnSurfaceDestroyed();
        current->Detach();
    }
}

extern "C" JNIEXPORT void JNICALL Java_com_novaengine_game_GameActivity_shutdown(JNIEnv*, jclass, jlong id) {
    if (Live(id)) {
        current->displayHaptics.Shutdown();
        current->hapticsSink.Shutdown();
        current.Reset();
    }
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_novaengine_game_GameActivity_lifecycle(
    JNIEnv*, jclass, jlong id, jboolean paused, jboolean focused) {
    if (!Live(id)) return false;
    if (paused || !focused) {
        current->frameWait.Reset();
        current->previous = 0;
        current->lastHapticsTickNs = 0;
    }
    if (!focused) {
        current->displayHaptics.OnWindowFocusLost(true);
        current->displayHaptics.OnPause(paused != JNI_FALSE);
    } else {
        current->displayHaptics.OnPause(paused != JNI_FALSE);
        current->displayHaptics.OnWindowFocusLost(false);
    }
    auto& app = current->app;
    using Reason = runtime2d::HostSuspendReason;
    const auto apply = [&app](Reason reason, bool entering) {
        const auto changed = app.SetSuspendReason(reason, entering);
        return app.CanDeferInputRelease(entering, changed) || Check(changed);
    };
    // Focus and pause are independent. Add a new blocker before clearing the old
    // one so switching from paused to blurred cannot briefly resume the world.
    if (!focused) return apply(Reason::Blur, true) && apply(Reason::HostSuspend, paused);
    return apply(Reason::HostSuspend, paused) && apply(Reason::Blur, false);
}

extern "C" JNIEXPORT jint JNICALL Java_com_novaengine_game_GameActivity_frame(JNIEnv*, jclass, jlong id, jlong now) {
    if (!Live(id) || !current->graphics.device) return 0;
    current->TickDisplayHaptics(now);
    const auto result = current->Frame(now);
    return current->refreshSurface ? 4 : static_cast<jint>(result);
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

extern "C" JNIEXPORT jlong JNICALL Java_com_novaengine_game_GameActivity_textGeneration(JNIEnv*, jclass, jlong id) {
    return Active(id) ? static_cast<jlong>(current->app.TextInputGeneration()) : 0;
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_novaengine_game_GameActivity_textCaret(
    JNIEnv* env, jclass, jlong id, jlong generation, jfloatArray bounds) {
    if (!Active(id) || !generation || !bounds || env->GetArrayLength(bounds) < 3) return false;
    auto& app = current->app;
    jfloat rect[3]{};
    if (app.TextInputGeneration() != static_cast<uint64_t>(generation) ||
        !app.QueryTextCaret(rect[0], rect[1], rect[2])) return false;
    env->SetFloatArrayRegion(bounds, 0, 3, rect);
    return !env->ExceptionCheck();
}

// Private JNI contract. Only Retry keeps the connection and its accepted preedit.
enum EditResult : jint { Retry = 0, Accepted = 1, Stale = 2 };

static jint EditStatus(const Result<void>& result) noexcept {
    if (result.IsOk()) return Accepted;
    const auto& error = result.GetError();
    switch (error.code) {
        case ErrorCode::InvalidArgument:
        case ErrorCode::OutOfCapacity: return Retry;
        case ErrorCode::InvalidState:
        case ErrorCode::StaleLease: return Stale;
        default: Report(error); return Stale;
    }
}

extern "C" JNIEXPORT jint JNICALL Java_com_novaengine_game_GameActivity_editOperation(
    JNIEnv* env, jclass, jlong id, jlong generation, jint operation, jbyteArray bytes) {
    if (!Live(id) || !generation) return Stale;
    auto& app = current->app;
    if (app.TextInputGeneration() != static_cast<uint64_t>(generation)) return Stale;
    if (operation == 0) return EditStatus(app.ImeCancelComposition());
    if (!Active(id) || operation < 1 || operation > 3 || !bytes) return Stale;
    const auto size = env->GetArrayLength(bytes);
    if (size <= 0) return Retry;
    auto data = env->GetByteArrayElements(bytes, nullptr);
    if (!data) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return Retry;
    }
    StringView value(reinterpret_cast<const char*>(data), static_cast<size_t>(size));
    const auto status = operation == 1 ? EditStatus(app.ImeSetComposition(value)) :
                        operation == 2 ? EditStatus(app.ImeCommitComposition(value)) :
                                         EditStatus(app.FeedTextInput(value));
    env->ReleaseByteArrayElements(bytes, data, JNI_ABORT);
    return status;
}

} // namespace nova::android_game
