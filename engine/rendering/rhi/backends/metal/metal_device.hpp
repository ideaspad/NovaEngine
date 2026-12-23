#pragma once

#include "device/device_base.hpp"
#include "metal_epoch.hpp"

namespace nova::rhi {

namespace metal {
struct ComputeDraw;
}

struct MetalDiagnostics {
    // First presentation of the current swapchain configuration, in host seconds.
    double firstSubmittedAt = 0;
    double firstGpuEnd = 0;
    double firstDisplayedAt = 0;
    bool firstSkipped = false;
    u64 submitted = 0;
    u64 completed = 0;
    u64 presents = 0;
    u64 skippedDrawables = 0;
    u64 libraryLoads = 0;
    u64 libraryHits = 0;
    u64 computeDispatches = 0;
    u64 directDraws = 0;
    u64 indirectDraws = 0;
    i64 lastError = 0;
};

// Main-thread use inside the shell's autorelease pool. The surface and
// diagnostics are borrowed until teardown. A replacement layer needs a new device.
class MetalDevice final : public DeviceBase {
public:
    explicit MetalDevice(AllocatorContext allocator) noexcept;
    ~MetalDevice() override;

    [[nodiscard]] Result<void> Open(void* layer, ISurface& surface, MetalDiagnostics& diagnostics);
    // Before creating resources on an open device. Opt in only with a complete,
    // offline-validated NVSH program. A failure leaves baseline rendering intact.
    [[nodiscard]] Result<void> ConfigureComputeDraw(const ShaderModuleDesc& kernel, const ShaderModuleDesc& vertex,
                                                    const ShaderModuleDesc& fragment, bool allowIndirect);
    [[nodiscard]] Result<SubmissionToken> ExecuteComputeDraw(const metal::ComputeDraw& draw);
    [[nodiscard]] FormatCapabilities GetFormatCapabilities(Format format) const noexcept override;
    [[nodiscard]] Result<BufferHandle> CreateBuffer(const BufferDesc& desc) override;
    [[nodiscard]] Result<TextureHandle> CreateTexture(const TextureDesc& desc) override;
    [[nodiscard]] Result<TextureViewHandle> CreateTextureView(TextureHandle texture,
                                                              const TextureViewDesc& desc) override;
    [[nodiscard]] Result<SamplerHandle> CreateSampler(const SamplerDesc& desc) override;
    [[nodiscard]] Result<ShaderModuleHandle> CreateShaderModule(const ShaderModuleDesc& desc) override;
    [[nodiscard]] Result<RenderPipelineHandle> CreateRenderPipeline(const RenderPipelineDesc& desc) override;
    [[nodiscard]] Result<void> WriteBuffer(BufferHandle buffer, u64 offset, Span<const u8> data) override;
    [[nodiscard]] Result<SubmissionToken> Submit(const CommandBuffer& commands) override;
    void Poll() noexcept override;
    [[nodiscard]] Result<void> WaitIdle() override;
    [[nodiscard]] Result<SwapchainHandle> CreateSwapchain(const SwapchainDesc& desc) override;
    [[nodiscard]] Result<SwapchainImage> AcquireNextImage(SwapchainHandle swapchain) override;
    [[nodiscard]] Result<void> Present(SwapchainHandle swapchain, const SwapchainImage& image,
                                       SubmissionToken token) override;
    [[nodiscard]] Result<void> ReconfigureSwapchain(SwapchainHandle swapchain, u32 width, u32 height) override;
    [[nodiscard]] Result<void> DestroySwapchain(SwapchainHandle swapchain) override;

    // Explicit synchronous capture. Requires an offscreen CopySrc texture.
    [[nodiscard]] Result<void> Readback(TextureHandle source, Span<u8> rgba);

private:
    struct Impl;
    Impl* m_impl = nullptr;
    metal::EpochRestore m_epochRestore;
    void OnBackendRetire(ResourceKind kind, u64 raw, u64 id, SubmissionToken token) noexcept override;
    void OnBackendDestroy(ResourceKind kind, u64 raw, u64 id) noexcept override;
    [[nodiscard]] Result<void> OnBackendPreflightFrame(const FramePreflightRequest& request) const noexcept override;
    template <class H, class Build>
    [[nodiscard]] Result<H> Materialize(ResourceKind kind, Result<H> result, Build build);
};

} // namespace nova::rhi
