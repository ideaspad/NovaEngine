#pragma once

#include <android/native_window.h>
#include "device/device_factory.hpp"
#include "startup_diagnostics.hpp"
#if defined(NOVA_ANDROID_VULKAN)
#include "vulkan_device.hpp"
#else
#include "gles3_device.hpp"
#endif

namespace nova::android_game {

bool Report(const Error& error) noexcept;

class GameDevice final : public rhi::ISurface {
public:
    ~GameDevice() override { Close(); }
    [[nodiscard]] rhi::Extent2D Extent() const noexcept override { return extent; }
    [[nodiscard]] rhi::SurfaceState State() const noexcept override {
        return window ? rhi::SurfaceState::Active : rhi::SurfaceState::Lost;
    }
    [[nodiscard]] rhi::Format PreferredFormat() const noexcept override { return rhi::Format::RGBA8Unorm; }
    void Recover() noexcept override {}

    // Takes ownership of one ANativeWindow reference, including on failure.
    enum class OpenResult { Failed, Ready, RetrySurface };
    [[nodiscard]] OpenResult Open(AllocatorContext allocator, rhi::GraphicsProfile profile,
                                  ANativeWindow* acquired, uint32_t width, uint32_t height,
                                  uint64_t runId = 0) noexcept;
    void Close() noexcept;

#if defined(NOVA_ANDROID_VULKAN)
    rhi::VulkanDiagnostics diagnostics{};
    Unique<rhi::VulkanDevice> device{};
#else
    Unique<rhi::gles3::Gles3Device> device{};
#endif
    rhi::SwapchainHandle chain{};
    rhi::SwapchainImage image{};
    uint32_t deviceGeneration = 0;
    StartupDiagnosticRecord lastStartup{};

private:
    ANativeWindow* window = nullptr;
    rhi::Extent2D extent{};
};

} // namespace nova::android_game
