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
    [[nodiscard]] u32 Dpi() const noexcept;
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
    bool liveAuditComplete = false;
    u64 fenceWaits = 0;
    u32 dredBreadcrumbs = 0;
    u64 faultAddress = 0;
    u32 vendorId = 0;
    u32 deviceId = 0;
    u64 dedicatedVideoMemory = 0;
    bool computeReady = false;
    bool indirectReady = false;
    u32 liveLeaks = 0;
    u32 dredNodeCount = 0;
    u32 dredTotalOps = 0;
    u32 dredCompletedOps = 0;
    u32 dredLastOp = 0;
    u32 dredExistingAllocNodes = 0;
    u32 dredFreedAllocNodes = 0;
    long dredAutoBreadcrumbsHr = 0;
    long dredPageFaultHr = 0;
    bool dredCaptured = false;
    char dredLastCommandList[128]{};
    u32 swapchainResizes = 0;
    u32 suppressedMessages = 0;
    u32 dpi = 96;
    u64 computeRootSigCacheHits = 0;
    u64 computeRootSigCacheMisses = 0;
    u64 computeRootSigCacheEvictions = 0;
    u64 computePsoCacheHits = 0;
    u64 computePsoCacheMisses = 0;
    u64 computePsoCacheEvictions = 0;
    u32 computeRootSigCacheEntries = 0;
    u32 computePsoCacheEntries = 0;
    u32 computeCacheFlushes = 0;
};

struct D3D12ComputeBinding {
    enum class Kind : u8 {
        Cbv = 0,
        RawSrv = 1,
        RawUav = 2,
        StructuredSrv = 3,
        StructuredUav = 4,
    };
    Kind kind = Kind::RawUav;
    u32 shaderRegister = 0;
    u32 registerSpace = 0;
    BufferHandle buffer{};
    u64 byteOffset = 0;
    u64 byteSize = 0;
    u32 structureByteStride = 0;
};

struct D3D12ComputePassDesc {
    Span<const u8> dxilBytecode{};
    Span<const D3D12ComputeBinding> bindings{};
    u32 groupCountX = 1;
    u32 groupCountY = 1;
    u32 groupCountZ = 1;
    bool emitUavBarriersAfter = true;
};

struct D3D12IndirectDrawDesc {
    RenderPipelineHandle pipeline{};
    TextureViewHandle colorTarget{};
    u32 targetWidth = 0;
    u32 targetHeight = 0;
    BufferHandle vertexBuffer{};
    u32 vertexStride = 0;
    BufferHandle indexBuffer{};
    IndexFormat indexFormat = IndexFormat::Uint16;
    BufferHandle indirectBuffer{};
    u64 indirectOffset = 0;
    Span<const D3D12ComputeBinding> graphicsBindings{};
    bool useDirectDrawInstead = false;
    u32 directIndexCount = 0;
    u32 directInstanceCount = 0;
    bool transparentClear = false;
};

// Single graphics queue. The borrowed window, surface and diagnostics outlive this object.
// Rebuild a fresh device on loss. No CPU fallback or implicit validation downgrade.
class D3D12Device final : public DeviceBase {
public:
    static constexpr u32 kComputeRootSigCacheCapacity = 64u;
    static constexpr u32 kComputePsoCacheCapacity = 64u;

    explicit D3D12Device(AllocatorContext allocator) noexcept;
    ~D3D12Device() override;
    [[nodiscard]] Result<void> Open(D3D12Surface& surface, D3D12Diagnostics& diagnostics, bool validation = false);
    [[nodiscard]] ShaderCacheIdentity GetShaderCacheIdentity() const noexcept override;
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
    [[nodiscard]] bool ConfirmRemoval() noexcept;
    // Exclusive terminal use after all submissions have stopped. Preserve the
    // same zero-initialized marker until teardown, even on a logical timeout.
    [[nodiscard]] bool PollShutdown(u64& marker) noexcept;
    [[nodiscard]] Result<void> Readback(TextureHandle source, Span<u8> rgba);
    [[nodiscard]] Result<void> ExecuteComputePasses(Span<const D3D12ComputePassDesc> passes);
    [[nodiscard]] Result<void> ReadbackBuffer(BufferHandle source, u64 offset, Span<u8> outBytes);
    [[nodiscard]] Result<void> ExecuteSingleIndirectOrDirectDraw(const D3D12IndirectDrawDesc& desc);
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    enum class TimestampStatus : u8 { Unsupported, Pending, Ready, Expired, Lost };
    [[nodiscard]] TimestampStatus PollTimestamps(SubmissionToken token, u64& begin, u64& end,
                                                 u64& frequency) const noexcept;
#endif
#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
    [[nodiscard]] Result<void> RemoveLocalTestDevice(bool injectShutdownWarning = false);
    [[nodiscard]] Result<void> InjectLocalTestDeviceReset();
    static bool SelfTestDredParser(D3D12Diagnostics& out) noexcept;
#endif

private:
    struct Impl;
    struct ComputeCache;
    Impl* m_impl = nullptr;
    ComputeCache* m_computeCache = nullptr;
    bool m_ready = false;
    enum class ShutdownFence : u8 { Idle, Pending, Drained };
    ShutdownFence m_shutdown = ShutdownFence::Idle;
    void FlushComputeCache() noexcept;
    void DestroyComputeCache() noexcept;
    [[nodiscard]] Result<void> OnBackendPreflightFrame(const FramePreflightRequest& request) const noexcept override;
    void OnBackendDestroy(ResourceKind kind, u64 raw, u64 backendId) noexcept override;
    void OnDeviceLostMarked(ErrorCode reason) noexcept override;
};

} // namespace nova::rhi
