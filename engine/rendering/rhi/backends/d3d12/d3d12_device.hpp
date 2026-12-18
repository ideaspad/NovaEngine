#pragma once

#include "device/device_base.hpp"

namespace nova::rhi {

class D3D12Surface final : public ISurface {
public:
    explicit D3D12Surface(void* window) noexcept : m_window(window) {}
    [[nodiscard]] Extent2D Extent() const noexcept override;
    [[nodiscard]] SurfaceState State() const noexcept override;
    [[nodiscard]] Format PreferredFormat() const noexcept override {
        return Format::RGBA8Unorm;
    }
    void Recover() noexcept override {}
    [[nodiscard]] void* Window() const noexcept {
        return m_window;
    }

private:
    void* m_window;
};

struct D3D12Diagnostics {
    char adapter[256]{};
    u32 errors = 0;
    u32 warnings = 0;
    u32 presents = 0;
    u32 imageCount = 0;
    u32 bindingTier = 0;
    u32 allocations = 0;
    u32 memoryBlocks = 0;
    long removedReason = 0;
    bool validation = false;
    u64 fenceWaits = 0;
    u32 dredBreadcrumbs = 0;
    u64 faultAddress = 0;
};

// Single graphics queue. The borrowed window, surface and diagnostics outlive this object.
// Rebuild a fresh device on loss. No CPU fallback or implicit validation downgrade.
class D3D12Device final : public DeviceBase {
public:
    explicit D3D12Device(AllocatorContext allocator) noexcept;
    ~D3D12Device() override;
    [[nodiscard]] Result<void> Open(D3D12Surface& surface, D3D12Diagnostics& diagnostics, bool validation = false);
    [[nodiscard]] FormatCapabilities GetFormatCapabilities(Format format) const noexcept override;
    [[nodiscard]] Result<BufferHandle> CreateBuffer(const BufferDesc& desc) override;
    [[nodiscard]] Result<TextureHandle> CreateTexture(const TextureDesc& desc) override;
    [[nodiscard]] Result<TextureViewHandle> CreateTextureView(TextureHandle texture,
                                                              const TextureViewDesc& desc) override;
    [[nodiscard]] Result<void> DestroyTextureView(TextureViewHandle view) override;
    [[nodiscard]] Result<ShaderModuleHandle> CreateShaderModule(const ShaderModuleDesc& desc) override;
    [[nodiscard]] Result<PipelineLayoutHandle> CreatePipelineLayout(const PipelineLayoutDesc& desc) override;
    [[nodiscard]] Result<RenderPipelineHandle> CreateRenderPipeline(const RenderPipelineDesc& desc) override;
    [[nodiscard]] Result<SwapchainHandle> CreateSwapchain(const SwapchainDesc& desc) override;
    [[nodiscard]] Result<SwapchainImage> AcquireNextImage(SwapchainHandle swapchain) override;
    [[nodiscard]] Result<void> Present(SwapchainHandle swapchain, const SwapchainImage& image,
                                       SubmissionToken token) override;
    [[nodiscard]] Result<void> ReconfigureSwapchain(SwapchainHandle swapchain, u32 width, u32 height) override;
    [[nodiscard]] Result<void> DestroySwapchain(SwapchainHandle swapchain) override;
    [[nodiscard]] Result<void> WriteBuffer(BufferHandle buffer, u64 offset, Span<const u8> data) override;
    [[nodiscard]] Result<SubmissionToken> Submit(const CommandBuffer& commands) override;
    [[nodiscard]] Result<void> WaitIdle() override;
    void Poll() noexcept override;
    [[nodiscard]] Result<void> Readback(TextureHandle source, Span<u8> rgba);
#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
    [[nodiscard]] Result<void> RemoveLocalTestDevice();
#endif

private:
    struct Impl;
    Impl* m_impl = nullptr;
    bool m_ready = false;
    [[nodiscard]] Result<void> OnBackendPreflightFrame(const FramePreflightRequest& request) const noexcept override;
    void OnBackendDestroy(ResourceKind kind, u64 raw, u64 backendId) noexcept override;
    void OnDeviceLostMarked(ErrorCode reason) noexcept override;
};

} // namespace nova::rhi
