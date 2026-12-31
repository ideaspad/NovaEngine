#pragma once

#include "device/device_base.hpp"
#include "vulkan_requirements.hpp"
#include "vulkan_vfx.hpp"

namespace nova::rhi {

// Diagnostics storage and borrowed Android native window (ANativeWindow*) / surface must outlive the device.
// Use one render thread. ShaderModuleDesc::source is trusted offline SPIR-V bytes.
struct VulkanDiagnostics {
    u32 errors = 0;
    u32 warnings = 0;
    u32 hazards = 0;
    u32 rejectedFamilies = 0;
    u32 imageCount = 0;
    u32 surfaceTransform = 0;
    u32 views = 0;
    u32 pipelines = 0;
    u32 imageBarriers = 0;
    u32 bufferBarriers = 0;
    u32 allocations = 0;
    u32 memoryBlocks = 0;
    u32 timelineWaits = 0;
    u32 presents = 0;
    u64 atom = 0;
    u64 flushOffset = 0;
    u64 flushBytes = 0;
    bool coherent = false;
    char adapter[256]{};
    vulkan::Startup startup{};
};

class VulkanDevice final : public DeviceBase {
public:
    explicit VulkanDevice(AllocatorContext allocator) noexcept;
    ~VulkanDevice() override;
    // One window per device. Failure leaves the device unusable. Construct anew to recover.
    [[nodiscard]] Result<void> Open(void* window, ISurface& surface, VulkanDiagnostics& diagnostics,
                                    bool validation = true, u32 descriptorCapacity = 64);
    [[nodiscard]] ShaderCacheIdentity GetShaderCacheIdentity() const noexcept override {
        return IsLost() ? ShaderCacheIdentity{} : m_shaderIdentity;
    }
    [[nodiscard]] Result<BufferHandle> CreateBuffer(const BufferDesc& desc) override;
    [[nodiscard]] Result<TextureHandle> CreateTexture(const TextureDesc& desc) override;
    [[nodiscard]] Result<SamplerHandle> CreateSampler(const SamplerDesc& desc) override;
    [[nodiscard]] Result<ShaderModuleHandle> CreateShaderModule(const ShaderModuleDesc& desc) override;
    [[nodiscard]] Result<BindGroupLayoutHandle> CreateBindGroupLayout(const BindGroupLayoutDesc& desc) override;
    [[nodiscard]] Result<BindGroupHandle> CreateBindGroup(const BindGroupDesc& desc) override;
    [[nodiscard]] Result<PipelineLayoutHandle> CreatePipelineLayout(const PipelineLayoutDesc& desc) override;
    [[nodiscard]] Result<RenderPipelineHandle> CreateRenderPipeline(const RenderPipelineDesc& desc) override;
    [[nodiscard]] Result<SwapchainHandle> CreateSwapchain(const SwapchainDesc& desc) override;
    [[nodiscard]] Result<TextureViewHandle> CreateTextureView(TextureHandle texture,
                                                              const TextureViewDesc& desc) override;
    [[nodiscard]] Result<void> DestroyTextureView(TextureViewHandle view) override;
    [[nodiscard]] Result<void> WriteBuffer(BufferHandle buffer, u64 offset, Span<const u8> data) override;
    [[nodiscard]] Result<SwapchainImage> AcquireNextImage(SwapchainHandle swapchain) override;
    // Android event loop only. False means poll again on the next callback.
    // Keep image unchanged between retries, including a held image waiting for its present fence.
    [[nodiscard]] Result<bool> TryAcquireNextImage(SwapchainHandle swapchain, SwapchainImage& image);
    [[nodiscard]] Result<bool> TryReconfigureSwapchain(SwapchainHandle swapchain, u32 width, u32 height);
    // The suspended Android renderer cannot present an unfinished frame. Retain
    // its image on pending/error, consuming it only on successful replacement.
    [[nodiscard]] Result<bool> TryReconfigureSwapchain(SwapchainHandle swapchain, u32 width, u32 height,
                                                        SwapchainImage& held);
    // A successful prepare leases a same-device output through RetireLiveVfx.
    [[nodiscard]] Result<void> PrepareLiveVfx(const VulkanVfxDesc& desc) noexcept;
    [[nodiscard]] Result<TextureHandle> DispatchLiveVfx(const VulkanVfxDesc& desc) noexcept;
    void RetireLiveVfx(u64 instanceId, u32 playGeneration) noexcept;
#if defined(NOVA_LIVE_VFX_PROBE)
    [[nodiscard]] Result<void> ReadLiveVfxHistory(const VulkanVfxDesc&, VulkanTrailPage&) noexcept;
    void RejectNextHistorySubmit() noexcept;
#endif
    [[nodiscard]] Result<void> Present(SwapchainHandle swapchain, const SwapchainImage& image,
                                       SubmissionToken token) override;
    [[nodiscard]] Result<void> ReconfigureSwapchain(SwapchainHandle swapchain, u32 width, u32 height) override;
    [[nodiscard]] Result<void> DestroySwapchain(SwapchainHandle swapchain) override;
    [[nodiscard]] Result<SubmissionToken> Submit(const CommandBuffer& commands) override;
    [[nodiscard]] Result<void> WaitIdle() override;
    void Poll() noexcept override;
    // Synchronous debug capture, tightly packed RGBA8, row zero at top.
    [[nodiscard]] Result<void> Readback(TextureHandle source, Span<u8> bytes);

private:
    friend struct VulkanProbe;
    struct Impl;
    bool m_frontEndReady = false;
    char m_driverVersion[11]{};
    ShaderCacheIdentity m_shaderIdentity{};
    Impl* m_impl = nullptr;
    [[nodiscard]] Result<SwapchainImage> AcquireWithTimeout(SwapchainHandle swapchain, u64 timeoutNs);
    [[nodiscard]] Result<void> ReconfigureReady(SwapchainHandle swapchain, u32 width, u32 height, bool wait,
                                                bool replaceHeld = false);
    void OnDeviceLostMarked(ErrorCode reason) noexcept override;
    void OnBackendDestroy(ResourceKind kind, u64 raw, u64 id) noexcept override;
    template <class HandleType, class Build>
    [[nodiscard]] Result<HandleType> Materialize(ResourceKind kind, Result<HandleType> result, Build build);
    void FailNextAllocation() noexcept;
    void OmitNextTransferDependency() noexcept;
    void SimulateDeviceLost() noexcept;
    void FailNextAcquire() noexcept;
};
} // namespace nova::rhi
