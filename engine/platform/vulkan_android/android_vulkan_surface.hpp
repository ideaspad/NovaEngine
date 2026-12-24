#pragma once

#include "device/rhi_types.hpp"
#include "device/surface.hpp"
#include "memory/allocator.hpp"
#include "memory/ownership.hpp"
#include "sequence/error.hpp"
#include "text/string.hpp"
#include "text/string_view.hpp"

namespace nova::rhi {
class VulkanDevice;
struct VulkanDiagnostics;
}

namespace nova::platform::vulkan_android {

#if defined(NOVA_ANDROID_VULKAN_DRIVER)
// The caller keeps the window, logical surface and diagnostics alive until
// device destruction. The shared RHI owns the Vulkan instance and VkSurfaceKHR.
[[nodiscard]] Result<Unique<rhi::VulkanDevice>> OpenAndroidVulkanDevice(
        AllocatorContext allocator, void* nativeWindow, rhi::ISurface& surface,
        rhi::VulkanDiagnostics& diagnostics, bool validation = false) noexcept;
#endif

namespace detail {
struct Impl;
}

enum class PreTransform : rhi::u8 {
    Identity = 0,
    Rotate90,
    Rotate180,
    Rotate270,
};

struct AndroidVulkanConfig {
    // Opaque ANativeWindow* on Android.
    void* nativeWindow = nullptr;
    rhi::u32 width = 1080;
    rhi::u32 height = 2400;
    rhi::u32 minImageCount = 3;
    bool preferSrgb = true;
    bool mailboxPresent = false;
    bool enableValidation = false;
    bool enableMockDriverForTests = false;
};

struct AndroidVulkanInfo {
    bool isRealAndroidVulkan = false;
    bool surfaceCreated = false;
    bool swapchainActive = false;
    rhi::u32 apiVersion = 0;
    rhi::u32 imageCount = 0;
    rhi::u32 swapchainGeneration = 0;
    rhi::Extent2D extent{};
    rhi::Format format = rhi::Format::RGBA8Unorm;
    PreTransform preTransform = PreTransform::Identity;
    char deviceName[256] = {};
};

struct AndroidVulkanStats {
    rhi::u64 framesAcquired = 0;
    rhi::u64 framesPresented = 0;
    rhi::u64 swapchainRebuilds = 0;
    rhi::u64 outOfDateRecoveries = 0;
    rhi::u64 zeroAreaSkips = 0;
    rhi::u64 suspendCount = 0;
    rhi::u64 resumeCount = 0;
};

// Android native Vulkan surface & swapchain host (Tier 1).
// Public header is strictly STL-free and never leaks vulkan.h or android headers.
class AndroidVulkanSurface final : public rhi::ISurface {
public:
    ~AndroidVulkanSurface() override;
    AndroidVulkanSurface(const AndroidVulkanSurface&) = delete;
    AndroidVulkanSurface& operator=(const AndroidVulkanSurface&) = delete;

    [[nodiscard]] static bool IsAndroidVulkanAvailable() noexcept;
    [[nodiscard]] static Result<Unique<AndroidVulkanSurface>> Create(
            AllocatorContext allocator, const AndroidVulkanConfig& config,
            String* outDiagnostic = nullptr) noexcept;

    [[nodiscard]] rhi::Extent2D Extent() const noexcept override;
    [[nodiscard]] rhi::SurfaceState State() const noexcept override;
    [[nodiscard]] rhi::Format PreferredFormat() const noexcept override;
    void Recover() noexcept override;

    [[nodiscard]] const AndroidVulkanInfo& Info() const noexcept { return m_info; }
    [[nodiscard]] AndroidVulkanStats Stats() const noexcept;
    [[nodiscard]] StringView LastDiagnostic() const noexcept;
    [[nodiscard]] rhi::u32 SurfaceGeneration() const noexcept;
    [[nodiscard]] void* ActiveNativeWindow() const noexcept;
    [[nodiscard]] bool MatchesNativeWindow(const void* nativeWindow) const noexcept;
    [[nodiscard]] bool IsGenerationCurrent(rhi::u32 surfaceGeneration,
                                           rhi::u32 swapchainGeneration) const noexcept;

    [[nodiscard]] Result<void> Resize(rhi::u32 width, rhi::u32 height,
                                      PreTransform transform = PreTransform::Identity) noexcept;
    [[nodiscard]] Result<void> SuspendSurface() noexcept;
    [[nodiscard]] Result<void> SuspendSurface(const void* expectedNativeWindow) noexcept;
    [[nodiscard]] Result<void> ResumeSurface(void* nativeWindow, rhi::u32 width, rhi::u32 height) noexcept;
    [[nodiscard]] Result<rhi::u32> AcquireNextSwapchainImage() noexcept;
    [[nodiscard]] Result<void> PresentSwapchainImage(rhi::u32 imageIndex) noexcept;
    [[nodiscard]] Result<void> PresentSwapchainImage(rhi::u32 imageIndex,
                                                     rhi::u32 expectedSwapchainGeneration) noexcept;

    void NotifyOutOfDate() noexcept;
    void NotifyDeviceLost() noexcept;

private:
    template <typename U, typename... Args>
    friend Unique<U> nova::MakeUnique(AllocatorContext allocator, Args&&... args) noexcept;

    AndroidVulkanSurface(detail::Impl* impl, const AndroidVulkanInfo& info) noexcept;

    detail::Impl* m_impl = nullptr;
    AndroidVulkanInfo m_info{};
};

} // namespace nova::platform::vulkan_android
