// Live Android Vulkan Surface & Swapchain Lifecycle Probe Entrypoint.
// Strict zero-STL C++20 (ADR-0012). Host-portable surface API; requires Android runtime for real Vulkan.

#include "android_vulkan_surface.hpp"

#include "memory/allocator.hpp"

#include <stdint.h>

namespace {

constexpr nova::rhi::u32 kMaxProbeExtent = 65535u;
constexpr nova::rhi::u32 kMinVulkanApiVersion = (1u << 22u) | (3u << 12u);

[[nodiscard]] bool RenderProbeFrame(nova::platform::vulkan_android::AndroidVulkanSurface& surface) noexcept {
    if (surface.State() != nova::rhi::SurfaceState::Active) {
        return false;
    }
    const nova::rhi::Extent2D extent = surface.Extent();
    if (extent.width == 0u || extent.height == 0u) {
        return false;
    }
    const nova::rhi::u32 expectedGeneration = surface.Info().swapchainGeneration;
    if (expectedGeneration == 0u) {
        return false;
    }
    auto image = surface.AcquireNextSwapchainImage();
    if (!image.IsOk()) {
        return false;
    }
    return surface.PresentSwapchainImage(image.Value(), expectedGeneration).IsOk();
}

} // namespace

extern "C" int nova_vulkan_android_probe_entry(void* nativeWindow, unsigned int width, unsigned int height) noexcept {
    if (nativeWindow == nullptr || width == 0u || height == 0u || width > kMaxProbeExtent ||
        height > kMaxProbeExtent) {
        return -1;
    }

    nova::HeapAllocator heap;
    nova::AllocatorContext alloc = nova::MakeAllocatorContext(heap);
    if (!alloc.IsValid()) {
        return -1;
    }

    int status = 0;
    {
        nova::platform::vulkan_android::AndroidVulkanConfig cfg{};
        cfg.nativeWindow = nativeWindow;
        cfg.width = static_cast<nova::rhi::u32>(width);
        cfg.height = static_cast<nova::rhi::u32>(height);
        cfg.minImageCount = 3u;
        cfg.preferSrgb = false;
        cfg.enableMockDriverForTests = false;

        auto res = nova::platform::vulkan_android::AndroidVulkanSurface::Create(alloc, cfg);
        if (!res.IsOk() || !res.Value()) {
            status = -1;
        } else {
            auto& surface = *res.Value();
            const nova::platform::vulkan_android::AndroidVulkanInfo& info = surface.Info();
            if (!info.isRealAndroidVulkan || !info.surfaceCreated || !info.swapchainActive ||
                info.apiVersion < kMinVulkanApiVersion || info.swapchainGeneration != 1u ||
                !surface.MatchesNativeWindow(nativeWindow)) {
                status = -2;
            } else if (!RenderProbeFrame(surface)) {
                status = -3;
            } else if (!surface.SuspendSurface(nativeWindow).IsOk() || surface.Info().surfaceCreated ||
                       !surface.ResumeSurface(nativeWindow, cfg.width, cfg.height).IsOk() ||
                       !surface.Info().surfaceCreated || !surface.MatchesNativeWindow(nativeWindow)) {
                status = -4;
            } else if (!RenderProbeFrame(surface)) {
                status = -5;
            } else {
                const nova::platform::vulkan_android::AndroidVulkanStats stats = surface.Stats();
                if (stats.framesAcquired != 2u || stats.framesPresented != 2u || stats.suspendCount != 1u ||
                    stats.resumeCount != 1u || surface.Info().swapchainGeneration != 2u) {
                    status = -5;
                }
            }
        }
    }

    if (heap.ActiveCount() != 0u) {
        return status != 0 ? status : -6;
    }
    return status;
}
