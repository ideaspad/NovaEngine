#pragma once

#include "binding/binding.hpp"
#include "binding/pipeline.hpp"
#include "device/frame_preflight.hpp"
#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "device/surface.hpp"
#include "resources/descriptors.hpp"
#include "resources/format.hpp"
#include "resources/upload_ring.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "text/string.hpp"

namespace nova::rhi {

class CommandBuffer;

// Device-owner-thread transfers only. "Reclaimed" includes resources handed
// to the ordinary token-gated deletion queue, not necessarily GPU completion.
struct TextureRetirementStats {
    u64 pendingTextures = 0;
    u64 pendingViews = 0;
    u64 reclaimedTextures = 0;
    u64 reclaimedViews = 0;
    u64 queueFullRetries = 0;
    u64 abandonedTextures = 0;
    u64 abandonedViews = 0;
};

struct DeviceCaps {
    BackendType backend = BackendType::Null;
    DeviceTier tier = DeviceTier::Tier1;
    Feature features = Feature::None;
    Limits limits{};
};

struct DeviceDesc {
    BackendType backend = BackendType::Auto;
    Feature requiredFeatures = Feature::None;
    Feature optionalFeatures = Feature::None;
    Limits requestedLimits{};
    bool enableValidation = true;
    size_t uploadRingBytes = kDefaultUploadRingBytes;
    u32 maxFramesInFlight = kMaxFramesInFlight;
    u32 textureViewCacheSize = 64;
};

[[nodiscard]] RequirementReport CheckDeviceRequirements(const DeviceCaps& caps,
                                                        const DeviceRequirements& requirements) noexcept;
[[nodiscard]] Result<void> FormatRequirementMismatch(const RequirementMismatch& mismatch, AllocatorContext allocator,
                                                     String& outDiagnostic) noexcept;
class IDevice;
[[nodiscard]] GraphicsCapabilityReport QueryGraphicsCapabilities(const IDevice& device) noexcept;

struct RenderPipelineInfo {
    PipelineLayoutHandle layout{};
    ShaderModuleHandle vertexShader{};
    ShaderModuleHandle fragmentShader{};
    Array<NormalizedVertexBuffer> vertexBuffers;
    Array<NormalizedVertexAttribute> vertexAttributes;
    u64 vertexLayoutHash = 0;
    FixedArray<Format, 4> colorFormats{};
    u32 colorTargetCount = 0;
    Format depthFormat = Format::Undefined;
    u32 sampleCount = 1;
    PipelineKey128 key{};
    PrimitiveState primitive{};
    DepthStencilState depthStencil{};
    FixedArray<ColorTargetState, 4> colorTargets{};
    bool hasProgramDesc = false;
    OwnedPipelineProgramDesc programDesc{};
};

// Full canonical descriptor comparison (never relies on 128-bit hash alone).
[[nodiscard]] bool RenderPipelineDescMatchesInfo(const RenderPipelineDesc& desc,
                                                 const RenderPipelineInfo& info) noexcept;

class IDevice {
public:
    virtual ~IDevice() = default;

    [[nodiscard]] virtual BackendType GetBackendType() const noexcept = 0;
    [[nodiscard]] virtual ShaderCacheIdentity GetShaderCacheIdentity() const noexcept { return {}; }
    [[nodiscard]] virtual DeviceTier GetTier() const noexcept = 0;
    [[nodiscard]] virtual Feature GetFeatures() const noexcept = 0;
    [[nodiscard]] virtual const Limits& GetLimits() const noexcept = 0;
    [[nodiscard]] virtual DeviceCaps GetCaps() const noexcept = 0;
    [[nodiscard]] virtual FormatCapabilities GetFormatCapabilities(Format format) const noexcept = 0;
    [[nodiscard]] virtual u32 GetEpoch() const noexcept = 0;
    [[nodiscard]] virtual bool IsLost() const noexcept = 0;
    [[nodiscard]] virtual ErrorCode LostReason() const noexcept = 0;

    [[nodiscard]] virtual Result<BufferHandle> CreateBuffer(const BufferDesc& desc) = 0;
    [[nodiscard]] virtual Result<TextureHandle> CreateTexture(const TextureDesc& desc) = 0;
    [[nodiscard]] virtual Result<TextureViewHandle> CreateTextureView(TextureHandle texture,
                                                                      const TextureViewDesc& desc) = 0;
    [[nodiscard]] virtual Result<SamplerHandle> CreateSampler(const SamplerDesc& desc) = 0;
    [[nodiscard]] virtual Result<ShaderModuleHandle> CreateShaderModule(const ShaderModuleDesc& desc) = 0;
    [[nodiscard]] virtual Result<BindGroupLayoutHandle> CreateBindGroupLayout(const BindGroupLayoutDesc& desc) = 0;
    [[nodiscard]] virtual Result<BindGroupHandle> CreateBindGroup(const BindGroupDesc& desc) = 0;
    [[nodiscard]] virtual Result<PipelineLayoutHandle> CreatePipelineLayout(const PipelineLayoutDesc& desc) = 0;
    [[nodiscard]] virtual Result<RenderPipelineHandle> CreateRenderPipeline(const RenderPipelineDesc& desc) = 0;
    [[nodiscard]] virtual Result<FenceHandle> CreateFence(u64 initialValue = 0) = 0;
    [[nodiscard]] virtual Result<SwapchainHandle> CreateSwapchain(const SwapchainDesc& desc) = 0;

    [[nodiscard]] virtual Result<void> DestroyResource(ResourceKind kind, u64 handleRaw) = 0;
    [[nodiscard]] virtual Result<void> DestroyBuffer(BufferHandle handle) = 0;
    [[nodiscard]] virtual Result<void> DestroyTexture(TextureHandle handle) = 0;
    [[nodiscard]] virtual Result<void> DestroyTextureView(TextureViewHandle handle) = 0;
    [[nodiscard]] virtual Result<void> DestroySampler(SamplerHandle handle) = 0;
    [[nodiscard]] virtual Result<void> DestroyShaderModule(ShaderModuleHandle handle) = 0;
    [[nodiscard]] virtual Result<void> DestroyBindGroupLayout(BindGroupLayoutHandle handle) = 0;
    [[nodiscard]] virtual Result<void> DestroyBindGroup(BindGroupHandle handle) = 0;
    [[nodiscard]] virtual Result<void> DestroyPipelineLayout(PipelineLayoutHandle handle) = 0;
    [[nodiscard]] virtual Result<void> DestroyRenderPipeline(RenderPipelineHandle handle) = 0;
    [[nodiscard]] virtual Result<void> DestroyFence(FenceHandle handle) = 0;
    [[nodiscard]] virtual Result<void> DestroySwapchain(SwapchainHandle handle) = 0;

    [[nodiscard]] virtual Result<NormalizedBufferDesc> GetBufferDesc(BufferHandle handle) const = 0;
    [[nodiscard]] virtual Result<NormalizedTextureDesc> GetTextureDesc(TextureHandle handle) const = 0;
    [[nodiscard]] virtual Result<TextureHandle> GetTextureViewTexture(TextureViewHandle view) const = 0;
    [[nodiscard]] virtual Result<NormalizedTextureViewDesc> GetTextureViewDesc(TextureViewHandle view) const = 0;
    [[nodiscard]] virtual Result<ShaderStage> GetShaderStage(ShaderModuleHandle shader) const = 0;
    [[nodiscard]] virtual Result<const RenderPipelineInfo*> GetRenderPipelineInfo(RenderPipelineHandle pipeline) const = 0;
    [[nodiscard]] virtual Result<BindGroupLayoutHandle> GetBindGroupLayoutHandle(BindGroupHandle group) const = 0;
    [[nodiscard]] virtual Result<u32> GetBindGroupGroup(BindGroupHandle group) const = 0;
    [[nodiscard]] virtual Result<const Array<NormalizedBindGroupEntry>*> GetBindGroupEntries(
            BindGroupHandle group) const = 0;
    [[nodiscard]] virtual Result<u32> GetPipelineLayoutGroupCount(PipelineLayoutHandle layout) const = 0;
    [[nodiscard]] virtual Result<BindGroupLayoutHandle> GetPipelineLayoutGroup(PipelineLayoutHandle layout,
                                                                              u32 groupIndex) const = 0;
    [[nodiscard]] virtual Result<u64> GetFenceValue(FenceHandle fence) const = 0;

    [[nodiscard]] virtual Result<void> WriteBuffer(BufferHandle buffer, u64 offset, Span<const u8> data) = 0;
    [[nodiscard]] virtual Result<SubmissionToken> Submit(const CommandBuffer& commandBuffer) = 0;
    [[nodiscard]] virtual bool IsComplete(SubmissionToken token) const noexcept = 0;
    [[nodiscard]] virtual Result<void> WaitIdle() = 0;
    virtual void Poll() noexcept = 0;
    virtual void CollectGarbage() noexcept = 0;

    [[nodiscard]] virtual Result<SwapchainImage> AcquireNextImage(SwapchainHandle swapchain) = 0;
    [[nodiscard]] virtual Result<void> Present(SwapchainHandle swapchain, const SwapchainImage& image,
                                               SubmissionToken token) = 0;
    [[nodiscard]] virtual Result<void> ReconfigureSwapchain(SwapchainHandle swapchain, u32 width, u32 height) = 0;

    [[nodiscard]] virtual UploadRing& GetUploadRing() noexcept = 0;
    [[nodiscard]] virtual const UploadRing& GetUploadRing() const noexcept = 0;

    // Defaulted virtual hooks (preserve compatibility with non-DeviceBase proxies):
    // whole-frame preflight handle and ground-truth committed written-range queries.
    [[nodiscard]] virtual DevicePreflightHandle GetPreflightHandle() noexcept { return {}; }
    [[nodiscard]] virtual bool IsBufferRangeWritten(BufferHandle /*buffer*/, u64 /*offset*/,
                                                    u64 /*size*/) const noexcept {
        return false;
    }
    [[nodiscard]] virtual Result<void> GetBufferWrittenRanges(BufferHandle /*buffer*/,
                                                              Array<BufferValidRange>& outRanges) const {
        outRanges.Clear();
        return Result<void>::Success();
    }
    [[nodiscard]] virtual bool IsTextureSubresourceWritten(TextureHandle /*texture*/, u32 /*mipLevel*/,
                                                           u32 /*arrayLayer*/,
                                                           TextureAspect /*aspect*/ = TextureAspect::Color) const noexcept {
        return false;
    }
    [[nodiscard]] virtual bool IsTextureRegionWritten(TextureHandle /*texture*/, u32 /*mipLevel*/, u32 /*arrayLayer*/,
                                                      TextureAspect /*aspect*/, Origin3D /*origin*/,
                                                      Extent3D /*extent*/) const noexcept {
        return false;
    }

    // Transfer a sampled non-attachment texture and its optional owned view together. The device
    // releases the view first, then the parent after outstanding external views
    // are returned. No new views or bind groups may be made after transfer.
    // Both retirement paths reject new submissions and planned uploads, even
    // for commands encoded before transfer. Existing GPU work completes normally.
    // External views can still be inspected and returned by their owners.
    // A failed call leaves both objects owned by the caller.
    [[nodiscard]] virtual Result<void> RetireTexture(TextureHandle texture, TextureViewHandle ownedView = {}) = 0;
    [[nodiscard]] virtual TextureRetirementStats TextureRetirements() const noexcept = 0;

    // Transfer an owned sampled color attachment and optionally its owned view.
    // Presentable images and borrowed swapchain resources are never eligible.
    [[nodiscard]] virtual Result<void> RetireOffscreenTexture(TextureHandle texture,
                                                               TextureViewHandle ownedView = {}) = 0;
};

} // namespace nova::rhi
