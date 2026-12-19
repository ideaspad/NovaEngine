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
    const char* path = selected && startup.enabledVersion ? (startup.enhanced ? "enhanced" : "classic") : "none";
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

static GameDevice::OpenResult OpenFailure(const Error& error) noexcept {
    Report(error);
    if (error.code == ErrorCode::SurfaceLost) return GameDevice::OpenResult::RetrySurface;
#if defined(NOVA_ANDROID_VULKAN)
    // Vulkan Status preserves VkResult in position. Other InvalidState errors are fatal.
    if (error.code == ErrorCode::InvalidState && error.position == static_cast<uint32_t>(VK_ERROR_OUT_OF_DATE_KHR))
        return GameDevice::OpenResult::RetrySurface;
#endif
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
}

} // namespace nova::android_game
