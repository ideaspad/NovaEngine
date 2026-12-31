#include "graphics_internal.hpp"

#include "backends/vulkan/vulkan_device.hpp"

#include <android/log.h>
#include <android/native_window.h>

namespace nova::graphics::detail {
namespace {

#if defined(NOVA_GRAPHICS_TESTS)
constexpr bool kValidation = true;
#else
constexpr bool kValidation = false;
#endif

class AndroidVulkanSurface final : public rhi::ISurface {
public:
    AndroidVulkanSurface(ANativeWindow* nativeWindow, rhi::Extent2D size) noexcept
        : m_window(nativeWindow), m_extent(size) {}

    [[nodiscard]] rhi::Extent2D Extent() const noexcept override { return m_extent; }
    [[nodiscard]] rhi::SurfaceState State() const noexcept override {
        return m_window ? rhi::SurfaceState::Active : rhi::SurfaceState::Lost;
    }
    [[nodiscard]] rhi::Format PreferredFormat() const noexcept override { return rhi::Format::RGBA8Unorm; }
    void Recover() noexcept override {}

    void UpdateExtent(rhi::Extent2D size) noexcept { m_extent = size; }
    [[nodiscard]] ANativeWindow* Window() const noexcept { return m_window; }

private:
    ANativeWindow* m_window = nullptr;
    rhi::Extent2D m_extent{};
};

struct VulkanHost {
    VulkanHost(AllocatorContext alloc, ANativeWindow* window, rhi::Extent2D size) noexcept
        : allocator(alloc), surface(window, size), extent(size) {}

    ~VulkanHost() noexcept { device.Reset(); }

    AllocatorContext allocator;
    AndroidVulkanSurface surface;
    rhi::Extent2D extent;
    rhi::VulkanDiagnostics log{};
    rhi::SwapchainImage acquired{};
    bool drawable = false;
    Unique<rhi::VulkanDevice> device{};
    bool shutdownDrained = false;
};

Status Failure(const Error& error) noexcept {
    switch (error.code) {
        case ErrorCode::UnsupportedPlatform:
            return Status::Unsupported;
        case ErrorCode::OutOfCapacity:
        case ErrorCode::OutOfMemory:
            return Status::Capacity;
        case ErrorCode::DeviceLost:
        case ErrorCode::SurfaceLost:
            return Status::Unavailable;
        case ErrorCode::InvalidHandle:
            return Status::Stale;
        case ErrorCode::InvalidArgument:
            return Status::Invalid;
        default:
            return Status::Failed;
    }
}

void LogVulkanNegotiation(const rhi::VulkanDiagnostics& diagnostics, bool ready) noexcept {
    const auto& startup = diagnostics.startup;
    const auto* selected = (startup.selected < startup.examined && startup.selected < startup.kMaxAdapters)
                               ? &startup.adapters[startup.selected]
                               : nullptr;
    const char* policy =
        (ready && selected && startup.enabledVersion) ? rhi::vulkan::PathName(startup.finalPolicy) : "none";
    __android_log_print(ready ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, "NovaGraphics",
                        "NOVA_VULKAN {\"ready\":%s,\"stage\":%u,\"loaderApi\":\"0x%x\",\"instanceApi\":\"0x%x\","
                        "\"deviceApi\":\"0x%x\",\"enabledApi\":\"0x%x\",\"policy\":\"%s\",\"vendor\":\"0x%x\","
                        "\"device\":\"0x%x\",\"driver\":\"0x%x\"}",
                        ready ? "true" : "false", static_cast<unsigned>(startup.stage), startup.loaderVersion,
                        startup.instanceVersion, selected ? selected->apiVersion : 0u, startup.enabledVersion, policy,
                        selected ? selected->vendorId : 0u, selected ? selected->deviceId : 0u,
                        selected ? selected->driverVersion : 0u);
}

void LogVulkanCapabilities(const rhi::VulkanDiagnostics& diagnostics, const rhi::vulkan::Adapter& selected,
                           const rhi::SwapchainDesc& chain) noexcept {
    const auto& startup = diagnostics.startup;
    constexpr auto deviceExtensions = rhi::vulkan::Swapchain | rhi::vulkan::SwapchainMaintenance;
    // MakeChain accepts the exact format and extent, requires nonlinear sRGB and
    // uses FIFO for vsync. The image count and current transform come from WSI.
    const char* format = chain.format == rhi::Format::RGBA8Unorm ? "RGBA8Unorm" : "unknown";
    const char* colorSpace = (selected.available & rhi::vulkan::SurfaceColor) ? "SRGB_NONLINEAR" : "unknown";
    __android_log_print(
        ANDROID_LOG_INFO, "NovaGraphics",
        "NOVA_VK_CAPS {\"schema\":1,\"policy\":\"%s\",\"vendor\":\"0x%x\",\"device\":\"0x%x\",\"driver\":\"0x%x\","
        "\"queueFamily\":%u,\"queueQuery\":%u,\"surfaceQuery\":%u,\"width\":%u,\"height\":%u,"
        "\"imageCount\":%u,\"surfaceTransform\":%u,\"format\":\"%s\",\"colorSpace\":\"%s\",\"presentMode\":\"%s\","
        "\"instanceAvailable\":\"0x%x\",\"deviceAvailable\":\"0x%x\",\"instanceExtensions\":\"0x%x\","
        "\"deviceExtensions\":\"0x%x\",\"enabledFeatures\":\"0x%x\",\"unqueriedFeatures\":\"0x%x\","
        "\"failedFeatures\":\"0x%x\",\"restrictions\":\"0x%x\"}",
        rhi::vulkan::PathName(startup.finalPolicy), selected.vendorId, selected.deviceId, selected.driverVersion,
        selected.family, static_cast<unsigned>(selected.queueQuery), static_cast<unsigned>(selected.surfaceQuery),
        chain.width, chain.height, diagnostics.imageCount, diagnostics.surfaceTransform, format, colorSpace,
        chain.vsync ? "FIFO" : "unknown", startup.availableInstance, selected.available,
        startup.enabledInstanceExtensions, startup.enabledDeviceFeatures & deviceExtensions,
        startup.enabledDeviceFeatures, selected.UnqueriedFeaturesMask(), selected.FailedQueryFeaturesMask(),
        selected.restrictionReasons);
}

bool PollShutdown(Backend& backend) noexcept {
    auto* host = static_cast<VulkanHost*>(backend.host);
    if (!host || !host->device) {
        return true;
    }
    if (host->shutdownDrained || host->device->IsLost()) {
        return true;
    }
    host->device->Poll();
    if (host->device->IsLost() ||
        host->device->CompletedSubmissionValue() >= host->device->LastSubmittedToken().value) {
        host->shutdownDrained = true;
        return true;
    }
    return false;
}

bool OwnsImage(const VulkanHost& host, const rhi::SwapchainImage& image) noexcept {
    const auto& held = host.acquired;
    return held.valid && rhi::IsValidSwapchainImage(image, host.device->GetEpoch()) && held.epoch == image.epoch &&
           held.imageIndex == image.imageIndex && held.texture == image.texture && held.view == image.view;
}

} // namespace

Status OpenBackend(Backend& backend, AllocatorContext allocator, const Surface& target) noexcept {
    if (backend.host || backend.gpu || backend.chain) {
        return Status::Conflict;
    }
    if (target.canvas) {
        return Status::Unsupported;
    }
    if (!target.window || !target.width || !target.height || !allocator.IsValid()) {
        return Status::Invalid;
    }
    auto* nativeWindow = static_cast<ANativeWindow*>(target.window);
    auto host = MakeUnique<VulkanHost>(allocator, allocator, nativeWindow, rhi::Extent2D{target.width, target.height});
    if (!host) {
        return Status::Capacity;
    }
    host->device = MakeUnique<rhi::VulkanDevice>(allocator, allocator);
    if (!host->device) {
        return Status::Capacity;
    }
    const auto opened = host->device->Open(target.window, host->surface, host->log, kValidation);
    if (opened.IsErr()) {
        LogVulkanNegotiation(host->log, false);
        // Explicit capability rejection; never silently substitute GLES3.
        return Failure(opened.GetError());
    }
    rhi::SwapchainDesc chainDesc{};
    chainDesc.label = "NovaGraphicsVulkan";
    chainDesc.surface = &host->surface;
    chainDesc.width = target.width;
    chainDesc.height = target.height;
    chainDesc.format = rhi::Format::RGBA8Unorm;
    chainDesc.imageCount = 3;
    chainDesc.vsync = true;
    const auto chain = host->device->CreateSwapchain(chainDesc);
    if (chain.IsErr()) {
        host->log.startup.FailAt(rhi::vulkan::Stage::Allocator);
        LogVulkanNegotiation(host->log, false);
        return Failure(chain.GetError());
    }
    LogVulkanNegotiation(host->log, true);
    const auto& startup = host->log.startup;
    const auto* selected = (startup.selected < startup.examined && startup.selected < startup.kMaxAdapters)
                               ? &startup.adapters[startup.selected]
                               : nullptr;
    if (selected) {
        LogVulkanCapabilities(host->log, *selected, chainDesc);
    }
    backend.chain = chain.Value();
    backend.gpu = host->device.Get();
    backend.pollShutdown = PollShutdown;
    backend.adapterVendor = selected ? selected->vendorId : 0u;
    backend.adapterDevice = selected ? selected->deviceId : 0u;
    backend.host = host.Release();
    return Status::Ok;
}

void CloseBackend(Backend& backend) noexcept {
    auto* host = static_cast<VulkanHost*>(backend.host);
    if (host) {
        if (backend.chain && !host->acquired.valid && !host->device->IsLost()) {
            (void)host->device->DestroySwapchain(backend.chain);
        }
        const AllocatorContext allocator = host->allocator;
        host->~VulkanHost();
        (void)allocator.DeallocateRaw(host, sizeof(VulkanHost), alignof(VulkanHost));
    }
    backend = {};
}

Status ResizeTarget(Backend& backend, const Surface& target) noexcept {
    auto* host = static_cast<VulkanHost*>(backend.host);
    if (!host || !backend.chain || host->device->IsLost() || !target.window ||
        target.window != host->surface.Window() || !target.width || !target.height) {
        return Status::Unavailable;
    }
    // A pending resize may submit work to consume the acquire semaphore.
    // Recheck queue readiness if the host cancels that resize.
    host->drawable = false;
    const auto resized =
        host->device->TryReconfigureSwapchain(backend.chain, target.width, target.height, host->acquired);
    if (resized.IsErr()) {
        // A failed creation may already have retired the old swapchain. Keep
        // the held identity for a resize retry, but stop issuing frames.
        host->extent = {};
        return Failure(resized.GetError());
    }
    if (!resized.Value()) {
        return Status::Pending;
    }
    host->extent = {target.width, target.height};
    host->surface.UpdateExtent(host->extent);
    return Status::Ok;
}

Status AcquireTarget(Backend& backend, rhi::SwapchainImage& image) noexcept {
    auto* host = static_cast<VulkanHost*>(backend.host);
    if (!host || host->device->IsLost() || !host->extent.width || !host->extent.height) {
        return Status::Unavailable;
    }
    // A successful preflight has already checked the present fence. Uploads
    // between BeginFrame and Draw may make the queue busy again, but cannot
    // revoke this image. Never ask for a second one in the same frame.
    if (host->drawable && host->acquired.valid) {
        image = host->acquired;
        return Status::Ok;
    }
    // A pending acquire can already own an image while its old presentation
    // fence is busy. Poll the same image until the RHI allows drawing.
    const auto next = host->device->TryAcquireNextImage(backend.chain, host->acquired);
    if (next.IsErr()) {
        return Failure(next.GetError());
    }
    if (!next.Value()) {
        return Status::Pending;
    }
    host->drawable = true;
    image = host->acquired;
    return Status::Ok;
}

Status PresentTarget(Backend& backend, const rhi::SwapchainImage& image, rhi::SubmissionToken token) noexcept {
    auto* host = static_cast<VulkanHost*>(backend.host);
    if (!host || host->device->IsLost() || !host->extent.width || !host->extent.height) {
        return Status::Unavailable;
    }
    if (!OwnsImage(*host, image) || !token.MatchesEpoch(image.epoch)) {
        return Status::Stale;
    }
    host->drawable = false;
    const auto presented = host->device->Present(backend.chain, image, token);
    if (presented.IsErr()) {
        const Error& error = presented.GetError();
        if (error.code != ErrorCode::InvalidState && error.code != ErrorCode::InvalidArgument &&
            error.code != ErrorCode::InvalidHandle) {
            host->acquired = {};
        }
        return Failure(error);
    }
    host->acquired = {};
    return Status::Ok;
}

Status ReadPixels(Backend& backend, const rhi::SwapchainImage& image, Pixels pixels) noexcept {
    auto* host = static_cast<VulkanHost*>(backend.host);
    if (!host || host->device->IsLost() || !host->extent.width || !host->extent.height) {
        return Status::Unavailable;
    }
    if (!OwnsImage(*host, image)) {
        return Status::Stale;
    }
    if (!pixels.rgba) {
        return pixels.bytes ? Status::Invalid : Status::Unavailable;
    }
    const uint64_t bytes = uint64_t(host->extent.width) * host->extent.height * 4;
    if (pixels.bytes < bytes) {
        return Status::Capacity;
    }
    const auto read = host->device->Readback(image.texture, {pixels.rgba, static_cast<size_t>(bytes)});
    return read.IsOk() ? Status::Ok : Failure(read.GetError());
}

bool ConfirmLost(Backend& backend) noexcept {
    const auto* host = static_cast<const VulkanHost*>(backend.host);
    return host && host->device && host->device->IsLost();
}

} // namespace nova::graphics::detail
