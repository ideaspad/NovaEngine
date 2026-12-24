#include "game_device.hpp"

#include <android/log.h>
#if defined(NOVA_ANDROID_VULKAN)
#include "android_vulkan_surface.hpp"
#include <vulkan/vulkan_core.h>
#endif

namespace nova::android_game {

#if defined(NOVA_ANDROID_VULKAN)
namespace {

void LogVulkanStartup(const rhi::VulkanDiagnostics& diagnostics, bool ready) noexcept {
    const auto& startup = diagnostics.startup;
    const int priority = ready ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR;
    const auto* selected = startup.selected < startup.examined && startup.selected < startup.kMaxAdapters
        ? &startup.adapters[startup.selected] : nullptr;
    // Loader and device versions are independent. A 1.3 device can still negotiate the classic path.
    // This describes the ready device. Swapchain readiness is reported separately.
    const char* path =
        ready && selected && startup.enabledVersion ? rhi::vulkan::PathName(startup.finalPolicy) : "none";
    __android_log_print(priority, "NovaGame",
        "Vulkan stage=%u loader=%x instanceMissing=%x instance=%x selected=%u deviceAPI=%x enabled=%x path=%s "
        "driver=%x vendor=%x device=%x gpu=%.*s",
        static_cast<unsigned>(startup.stage), startup.loaderVersion, startup.missingInstance,
        startup.instanceVersion, startup.selected, selected ? selected->apiVersion : 0u, startup.enabledVersion, path,
        selected ? selected->driverVersion : 0u, selected ? selected->vendorId : 0u, selected ? selected->deviceId : 0u,
        static_cast<int>(sizeof(diagnostics.adapter)), selected ? diagnostics.adapter : "none");
    for (uint32_t i = 0; i < startup.examined && i < startup.kMaxAdapters; ++i) {
        const auto& adapter = startup.adapters[i];
        __android_log_print(priority, "NovaGame",
            "Vulkan adapter=%u missing=%llx missingEnhanced=%x deviceAPI=%x driver=%x vendor=%x device=%x family=%u",
            i, static_cast<unsigned long long>(adapter.Missing()), static_cast<unsigned>(adapter.MissingEnhanced()),
            adapter.apiVersion, adapter.driverVersion, adapter.vendorId, adapter.deviceId, adapter.family);
    }
}

} // namespace
#endif

bool Report(const Error& error) noexcept {
    __android_log_print(ANDROID_LOG_ERROR, "NovaGame", "%.*s [%u] %.*s at %u",
        static_cast<int>(error.sourceTag.Size()), error.sourceTag.Data(), static_cast<unsigned>(error.code),
        static_cast<int>(error.message.Size()), error.message.Data(), error.position);
    return false;
}

bool OutOfDate(const Error& error) noexcept {
#if defined(NOVA_ANDROID_VULKAN)
    return error.code == ErrorCode::InvalidState && error.position == static_cast<uint32_t>(VK_ERROR_OUT_OF_DATE_KHR);
#else
    (void)error;
    return false;
#endif
}

static GameDevice::OpenResult OpenFailure(const Error& error) noexcept {
    Report(error);
    if (error.code == ErrorCode::SurfaceLost || OutOfDate(error)) return GameDevice::OpenResult::RetrySurface;
    return GameDevice::OpenResult::Failed;
}

static StartupOutcome MapOutcome(GameDevice::OpenResult result) noexcept {
    switch (result) {
        case GameDevice::OpenResult::Ready: return StartupOutcome::Ready;
        case GameDevice::OpenResult::RetrySurface: return StartupOutcome::RetrySurface;
        case GameDevice::OpenResult::Failed:
        default: return StartupOutcome::Failed;
    }
}

static void LogStructuredStartup(const StartupDiagnosticRecord& record) noexcept {
    char line[640]{};
    (void)FormatStartupDiagnosticLine(record, line, sizeof(line));
    const int priority = record.outcome == StartupOutcome::Ready
                             ? ANDROID_LOG_INFO
                             : (record.outcome == StartupOutcome::RetrySurface ? ANDROID_LOG_WARN : ANDROID_LOG_ERROR);
    __android_log_write(priority, "NovaGame", line);
}

void LogHostManifestDiagnostics(const AndroidHostManifestDiagnostics& diag) noexcept {
    char line[512]{};
    (void)FormatHostManifestDiagnosticLine(diag, line, sizeof(line));
    const int priority = (diag.pluginLastStatus == 0) ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR;
    __android_log_write(priority, "NovaGame", line);
}

GameDevice::OpenResult GameDevice::Open(AllocatorContext allocator, rhi::GraphicsProfile profile,
                                        ANativeWindow* acquired, uint32_t width, uint32_t height,
                                        uint64_t runId) noexcept {
    Close();
    ++deviceGeneration;
    window = acquired;
    extent = {width, height};
    const bool windowValid = window != nullptr;
    auto recordAndLog = [&](bool profileMismatch, bool deviceCreated, bool swapchainCreated,
                            OpenResult outcome) noexcept {
#if defined(NOVA_ANDROID_VULKAN)
        const auto in = MakeVulkanStartupInput(runId, deviceGeneration, width, height, windowValid,
                                               profileMismatch, deviceCreated, swapchainCreated,
                                               MapOutcome(outcome), diagnostics.startup);
        lastStartup = BuildVulkanStartupRecord(in);
#else
        Gles3StartupInput in{};
        in.runId = runId;
        in.deviceGeneration = deviceGeneration;
        in.width = width;
        in.height = height;
        in.windowValid = windowValid;
        in.profileMismatch = profileMismatch;
        in.deviceCreated = deviceCreated;
        in.swapchainCreated = swapchainCreated;
        in.outcome = MapOutcome(outcome);
        lastStartup = BuildGles3StartupRecord(in);
#endif
        LogStructuredStartup(lastStartup);
    };
    if (!window || width == 0 || height == 0) {
        recordAndLog(false, false, false, OpenResult::RetrySurface);
        Close();
        return OpenResult::RetrySurface;
    }
    rhi::DeviceDesc request{};
#if defined(NOVA_ANDROID_VULKAN)
    constexpr auto compiled = rhi::GraphicsProfile::AndroidVulkan;
    diagnostics = {};
    auto create = [&](const rhi::DeviceDesc&) noexcept {
        return platform::vulkan_android::OpenAndroidVulkanDevice(allocator, window, *this, diagnostics, false);
    };
#else
    constexpr auto compiled = rhi::GraphicsProfile::AndroidGLES3;
    auto create = [&](const rhi::DeviceDesc&) noexcept {
        rhi::gles3::Gles3DeviceDesc desc{};
        desc.nativeWindow = window;
        desc.width = width;
        desc.height = height;
        return rhi::gles3::Gles3Device::Create(allocator, desc);
    };
#endif
    const bool profileMismatch = profile != compiled;
    request.backend = rhi::GraphicsBackend(compiled);
    auto created = rhi::CreateGraphicsDevice<compiled>(profile, request, create);
#if defined(NOVA_ANDROID_VULKAN)
    if (!profileMismatch) {
        LogVulkanStartup(diagnostics, created.IsOk());
    }
#endif
    if (created.IsErr()) {
        const auto failure = OpenFailure(created.GetError());
        recordAndLog(profileMismatch, false, false, failure);
        Close();
        return failure;
    }
    device = std::move(created.Value());
    const auto result = device->CreateSwapchain({"NovaGame", this, width, height, 3, PreferredFormat(), true});
    if (result.IsErr()) {
        const auto failure = OpenFailure(result.GetError());
        recordAndLog(false, true, false, failure);
        Close();
        return failure;
    }
    chain = result.Value();
    recordAndLog(false, true, true, OpenResult::Ready);
    return OpenResult::Ready;
}

GameDevice::ResizeResult GameDevice::TryResize(ANativeWindow* borrowed, uint32_t width, uint32_t height) noexcept {
    if (!borrowed || window != borrowed || !device || device->IsLost() || !chain ||
        width == 0 || height == 0) {
        return ResizeResult::Rebuild;
    }
    // A duplicate notification must not abandon a busy acquire. A real resize still
    // requires a new device because the current image cannot be released separately.
    if (image.valid) {
        return extent.width == width && extent.height == height ? ResizeResult::Ready : ResizeResult::Rebuild;
    }
#if defined(NOVA_ANDROID_VULKAN)
    const auto resized = device->TryReconfigureSwapchain(chain, width, height);
    if (resized.IsOk() && !resized.Value()) return ResizeResult::Pending;
#else
    // Poll with zero timeout. Once retirement stalls, do not touch EGL or
    // allocate another image until the old submission has actually retired.
    device->Poll();
    if (device->IsLost()) {
        if (resizeWaitFrames != 0) Report(resizeError);
        return ResizeResult::Rebuild;
    }
    if (resizeWaitFrames != 0) {
        if (device->CompletedSubmissionValue() < device->LastSubmittedToken().value) {
            if (--resizeWaitFrames != 0) return ResizeResult::Pending;
            Report(resizeError);
            return ResizeResult::Rebuild;
        }
        resizeWaitFrames = 0;
        resizeError = {};
    }
    const auto surface = device->ResizeSurface(width, height);
    if (surface.IsErr()) {
        Report(surface.GetError());
        return ResizeResult::Rebuild;
    }
    const auto resized = device->ReconfigureSwapchain(chain, width, height);
    if (resized.IsErr() && resized.GetError().code == ErrorCode::OutOfCapacity && !device->IsLost() &&
        device->CompletedSubmissionValue() < device->LastSubmittedToken().value) {
        // Bound this wait in foreground callbacks. DeviceBase errors have
        // static text, so a timeout can report the original failure.
        resizeError = resized.GetError();
        resizeWaitFrames = 60;
        return ResizeResult::Pending;
    }
#endif
    if (resized.IsErr()) {
        Report(resized.GetError());
        return ResizeResult::Rebuild;
    }
    extent = {width, height};
    __android_log_print(ANDROID_LOG_INFO, "NovaGame", "surface_resize generation=%u size=%ux%u",
                        deviceGeneration, width, height);
    return ResizeResult::Ready;
}

Result<bool> GameDevice::TryAcquire() noexcept {
#if defined(NOVA_ANDROID_VULKAN)
    return device->TryAcquireNextImage(chain, image);
#else
    device->Poll();
    if (device->IsLost()) return Error{ErrorCode::DeviceLost, "NovaGame", "device lost"};
    if (!image.valid) {
        const auto acquired = device->AcquireNextImage(chain);
        if (acquired.IsErr()) return acquired.GetError();
        image = acquired.Value();
    }
    return true;
#endif
}

void GameDevice::Close() noexcept {
    // DeviceBase cannot release a still-acquired image separately. A full
    // teardown abandons that acquire with its device (e.g. rotation on Busy).
    if (device && chain && !image.valid && !device->IsLost()) {
        const auto destroyed = device->DestroySwapchain(chain);
        if (destroyed.IsErr()) Report(destroyed.GetError());
    }
    image = {};
    chain = {};
    device.Reset();
    if (window) ANativeWindow_release(window);
    window = nullptr;
    extent = {};
#if !defined(NOVA_ANDROID_VULKAN)
    resizeWaitFrames = 0;
    resizeError = {};
#endif
}

} // namespace nova::android_game
