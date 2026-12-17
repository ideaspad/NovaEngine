#pragma once

#include "commands/command_encoder.hpp"
#include "device/device.hpp"
#include "device/resource_table.hpp"
#include "device/surface.hpp"
#include "memory/allocator.hpp"
#include "resources/deferred_deletion.hpp"
#include "resources/upload_ring.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::rhi {

// Shared concrete device front-end: resource tables, generational handles,
// upload ring, fence-gated deferred deletion, swapchain lifecycle and submit
// token publishing. Concrete backends derive and implement audit/hooks.
class DeviceBase : public IDevice {
public:
    DeviceBase(const DeviceBase&) = delete;
    DeviceBase& operator=(const DeviceBase&) = delete;
    ~DeviceBase() override;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }

    [[nodiscard]] BackendType GetBackendType() const noexcept override;
    [[nodiscard]] DeviceTier GetTier() const noexcept override;
    [[nodiscard]] Feature GetFeatures() const noexcept override;
    [[nodiscard]] const Limits& GetLimits() const noexcept override;
    [[nodiscard]] DeviceCaps GetCaps() const noexcept override;
    [[nodiscard]] FormatCapabilities GetFormatCapabilities(Format format) const noexcept override;
    [[nodiscard]] u32 GetEpoch() const noexcept override;
    [[nodiscard]] bool IsLost() const noexcept override;
    [[nodiscard]] ErrorCode LostReason() const noexcept override;

    [[nodiscard]] Result<BufferHandle> CreateBuffer(const BufferDesc& desc) override;
    [[nodiscard]] Result<TextureHandle> CreateTexture(const TextureDesc& desc) override;
    [[nodiscard]] Result<TextureViewHandle> CreateTextureView(TextureHandle texture,
                                                              const TextureViewDesc& desc) override;
    [[nodiscard]] Result<SamplerHandle> CreateSampler(const SamplerDesc& desc) override;
    [[nodiscard]] Result<ShaderModuleHandle> CreateShaderModule(const ShaderModuleDesc& desc) override;
    [[nodiscard]] Result<BindGroupLayoutHandle> CreateBindGroupLayout(const BindGroupLayoutDesc& desc) override;
    [[nodiscard]] Result<BindGroupHandle> CreateBindGroup(const BindGroupDesc& desc) override;
    [[nodiscard]] Result<PipelineLayoutHandle> CreatePipelineLayout(const PipelineLayoutDesc& desc) override;
    [[nodiscard]] Result<RenderPipelineHandle> CreateRenderPipeline(const RenderPipelineDesc& desc) override;
    [[nodiscard]] Result<FenceHandle> CreateFence(u64 initialValue = 0) override;
    [[nodiscard]] Result<SwapchainHandle> CreateSwapchain(const SwapchainDesc& desc) override;

    [[nodiscard]] Result<void> DestroyResource(ResourceKind kind, u64 handleRaw) override;
    [[nodiscard]] Result<void> DestroyBuffer(BufferHandle handle) override;
    [[nodiscard]] Result<void> DestroyTexture(TextureHandle handle) override;
    [[nodiscard]] Result<void> DestroyTextureView(TextureViewHandle handle) override;
    [[nodiscard]] Result<void> DestroySampler(SamplerHandle handle) override;
    [[nodiscard]] Result<void> DestroyShaderModule(ShaderModuleHandle handle) override;
    [[nodiscard]] Result<void> DestroyBindGroupLayout(BindGroupLayoutHandle handle) override;
    [[nodiscard]] Result<void> DestroyBindGroup(BindGroupHandle handle) override;
    [[nodiscard]] Result<void> DestroyPipelineLayout(PipelineLayoutHandle handle) override;
    [[nodiscard]] Result<void> DestroyRenderPipeline(RenderPipelineHandle handle) override;
    [[nodiscard]] Result<void> DestroyFence(FenceHandle handle) override;
    [[nodiscard]] Result<void> DestroySwapchain(SwapchainHandle handle) override;

    [[nodiscard]] Result<NormalizedBufferDesc> GetBufferDesc(BufferHandle handle) const override;
    [[nodiscard]] Result<NormalizedTextureDesc> GetTextureDesc(TextureHandle handle) const override;
    [[nodiscard]] Result<TextureHandle> GetTextureViewTexture(TextureViewHandle view) const override;
    [[nodiscard]] Result<NormalizedTextureViewDesc> GetTextureViewDesc(TextureViewHandle view) const override;
    [[nodiscard]] Result<ShaderStage> GetShaderStage(ShaderModuleHandle shader) const override;
    [[nodiscard]] Result<const RenderPipelineInfo*> GetRenderPipelineInfo(RenderPipelineHandle pipeline) const override;
    [[nodiscard]] Result<BindGroupLayoutHandle> GetBindGroupLayoutHandle(BindGroupHandle group) const override;
    [[nodiscard]] Result<u32> GetBindGroupGroup(BindGroupHandle group) const override;
    [[nodiscard]] Result<const Array<NormalizedBindGroupEntry>*> GetBindGroupEntries(BindGroupHandle group) const override;
    [[nodiscard]] Result<u32> GetPipelineLayoutGroupCount(PipelineLayoutHandle layout) const override;
    [[nodiscard]] Result<BindGroupLayoutHandle> GetPipelineLayoutGroup(PipelineLayoutHandle layout,
                                                                      u32 groupIndex) const override;
    [[nodiscard]] Result<u64> GetFenceValue(FenceHandle fence) const override;

    [[nodiscard]] Result<void> WriteBuffer(BufferHandle buffer, u64 offset, Span<const u8> data) override;
    [[nodiscard]] Result<SubmissionToken> Submit(const CommandBuffer& commandBuffer) override;
    [[nodiscard]] bool IsComplete(SubmissionToken token) const noexcept override;
    [[nodiscard]] Result<void> WaitIdle() override;
    void Poll() noexcept override;
    void CollectGarbage() noexcept override;

    [[nodiscard]] Result<SwapchainImage> AcquireNextImage(SwapchainHandle swapchain) override;
    [[nodiscard]] Result<void> Present(SwapchainHandle swapchain, const SwapchainImage& image,
                                       SubmissionToken token) override;
    [[nodiscard]] Result<void> ReconfigureSwapchain(SwapchainHandle swapchain, u32 width, u32 height) override;

    [[nodiscard]] UploadRing& GetUploadRing() noexcept override { return m_uploadRing; }
    [[nodiscard]] const UploadRing& GetUploadRing() const noexcept override { return m_uploadRing; }

    [[nodiscard]] size_t LiveBufferCount() const noexcept { return m_buffers.LiveCount(); }
    [[nodiscard]] size_t LiveTextureCount() const noexcept { return m_textures.LiveCount(); }
    [[nodiscard]] size_t LiveTextureViewCount() const noexcept { return m_textureViews.LiveCount(); }
    [[nodiscard]] size_t LiveSamplerCount() const noexcept { return m_samplers.LiveCount(); }
    [[nodiscard]] size_t LiveShaderCount() const noexcept { return m_shaders.LiveCount(); }
    [[nodiscard]] size_t LiveBindGroupLayoutCount() const noexcept { return m_bindGroupLayouts.LiveCount(); }
    [[nodiscard]] size_t LiveBindGroupCount() const noexcept { return m_bindGroups.LiveCount(); }
    [[nodiscard]] size_t LivePipelineLayoutCount() const noexcept { return m_pipelineLayouts.LiveCount(); }
    [[nodiscard]] size_t LiveRenderPipelineCount() const noexcept { return m_pipelines.LiveCount(); }
    [[nodiscard]] size_t LiveFenceCount() const noexcept { return m_fences.LiveCount(); }
    [[nodiscard]] size_t LiveSwapchainCount() const noexcept { return m_swapchains.LiveCount(); }
    [[nodiscard]] size_t PendingDeferredCount() const noexcept { return m_deferred.PendingCount(); }
    [[nodiscard]] size_t DeferredDestroyedCount() const noexcept { return m_deferred.DestroyedCount(); }
    [[nodiscard]] const DeferredDeletionQueue& GetDeferredDeletionQueue() const noexcept { return m_deferred; }
    [[nodiscard]] AllocatorContext GetAllocatorContext() const noexcept { return m_allocator; }
    [[nodiscard]] SubmissionToken LastSubmittedToken() const noexcept { return m_lastSubmittedToken; }
    [[nodiscard]] u64 CompletedSubmissionValue() const noexcept { return m_completedValue; }
    [[nodiscard]] bool IsResourceContentsInvalidated(ResourceKind kind, u64 handleRaw) const noexcept;
    [[nodiscard]] bool IsCommandBufferPartiallyExecuted(u64 commandBufferId) const noexcept;

protected:
    DeviceBase(AllocatorContext allocator, const DeviceCaps& caps, const DeviceDesc& desc) noexcept;

    void MarkDeviceLost(ErrorCode reason) noexcept;
    void SetCompletedSubmissionValue(u64 value) noexcept { m_completedValue = value; }
    void EnqueueAllDeferredForTeardown() noexcept;
    [[nodiscard]] static u32 AllocateNextDeviceEpoch() noexcept;

    // Two-phase submission helpers: PrepareSubmission validates the entire stream,
    // all transitive dependencies, token capacity and content validity before any
    // native command is issued. PublishSubmission advances the monotonic token and
    // publishes final state only after native submission succeeds.
    [[nodiscard]] Result<void> PrepareSubmission(const CommandBuffer& commandBuffer,
                                                 SubmissionToken& outCandidateToken) const noexcept;
    [[nodiscard]] SubmissionToken PublishSubmission(const CommandBuffer& commandBuffer,
                                                    SubmissionToken candidateToken) noexcept;
    void MarkPartialExecutionFailure(const CommandBuffer& commandBuffer, u32 executedCommandCount) noexcept;
    void ClearResourceContentsInvalidated(ResourceKind kind, u64 handleRaw) noexcept;
    void ResetPartialExecutionTracking() noexcept;
    [[nodiscard]] bool ValidateTextureViewLive(TextureViewHandle view, ErrorCode& outCode) const noexcept;
    [[nodiscard]] bool ValidateBindGroupLive(BindGroupHandle group, ErrorCode& outCode) const noexcept;
    [[nodiscard]] bool ValidatePipelineLayoutLive(PipelineLayoutHandle layout, ErrorCode& outCode) const noexcept;
    [[nodiscard]] bool ValidateRenderPipelineLive(RenderPipelineHandle pipeline, ErrorCode& outCode) const noexcept;

    virtual void OnBackendCreate(ResourceKind kind, u64 handleRaw, u64 backendId) noexcept;
    virtual void OnBackendDestroy(ResourceKind kind, u64 handleRaw, u64 backendId) noexcept;
    virtual void OnSubmissionPublished(SubmissionToken token, const CommandBuffer& commandBuffer) noexcept;
    virtual void OnBufferWrite(u64 handleRaw, u64 offset, u64 sizeBytes) noexcept;
    virtual void OnSwapchainPresented(u64 swapchainHandleRaw, u32 imageIndex, SubmissionToken token) noexcept;
    virtual void OnDeviceLostMarked(ErrorCode reason) noexcept;
    virtual void OnDeviceError(ErrorCode code, const char* operation) noexcept;

    [[nodiscard]] Result<void> EnsureOperational() const noexcept;
    [[nodiscard]] Result<void> EnsureInitialized() const noexcept;
    [[nodiscard]] static Error MakeError(ErrorCode code, const char* message, u32 position = 0) noexcept;

    struct BufferRecord {
        NormalizedBufferDesc desc{};
        bool contentsInvalidated = false;
    };
    struct TextureRecord {
        NormalizedTextureDesc desc{};
        u64 byteSize = 0;
        bool contentsInvalidated = false;
    };
    struct TextureViewRecord {
        TextureHandle texture{};
        NormalizedTextureViewDesc desc{};
    };
    struct SamplerRecord {
        NormalizedSamplerDesc desc{};
        u64 hash = 0;
    };
    struct ShaderRecord {
        NormalizedShaderModuleDesc desc;
    };
    struct BindGroupLayoutRecord {
        NormalizedBindGroupLayoutDesc desc;
        BackendBindingRemap remap;
    };
    struct BindGroupRecord {
        BindGroupLayoutHandle layout{};
        Array<NormalizedBindGroupEntry> entries;
        u32 group = 0;
    };
    struct PipelineLayoutRecord {
        Array<BindGroupLayoutHandle> layouts;
        u64 hash = 0;
    };
    struct RenderPipelineRecord {
        RenderPipelineInfo info;
    };
    struct FenceRecord {
        u64 value = 0;
    };
    struct SwapchainRecord {
        ISurface* surface = nullptr;
        Extent2D extent{};
        Format format = Format::Undefined;
        Array<TextureHandle> textures;
        Array<TextureViewHandle> views;
        u32 nextImage = 0;
        bool acquired = false;
        u32 acquiredIndex = 0;
    };

    template <typename Tag, typename Record>
    [[nodiscard]] Result<void> BeginDestroy(ResourceTable<Tag, Record>& table, Handle<Tag> handle,
                                            ResourceKind kind) noexcept;
    [[nodiscard]] Result<void> CreateSwapchainImages(Extent2D extent, Format format, u32 imageCount,
                                                     Array<TextureHandle>& outTextures,
                                                     Array<TextureViewHandle>& outViews) noexcept;
    [[nodiscard]] bool BufferReferencedByBindGroup(u64 handleRaw) const noexcept;
    [[nodiscard]] bool TextureViewReferencedByBindGroup(u64 handleRaw) const noexcept;
    [[nodiscard]] bool SamplerReferencedByBindGroup(u64 handleRaw) const noexcept;
    [[nodiscard]] bool LayoutReferenced(u64 layoutHandleRaw) const noexcept;
    [[nodiscard]] bool TextureReferencedByView(TextureHandle texture) const noexcept;
    [[nodiscard]] bool ShaderReferencedByPipeline(ShaderModuleHandle shader) const noexcept;
    [[nodiscard]] bool PipelineLayoutReferencedByPipeline(PipelineLayoutHandle layout) const noexcept;
    static void DeferredDestroyThunk(void* context, const DeletionRecord& record) noexcept;

    AllocatorContext m_allocator{};
    DeviceCaps m_caps{};
    u32 m_epoch = 0;
    u64 m_nextBackendId = 0;
    bool m_initialized = false;
    bool m_lost = false;
    ErrorCode m_lostReason = ErrorCode::Ok;
    u64 m_lastSubmittedValue = 0;
    u64 m_completedValue = 0;
    SubmissionToken m_lastSubmittedToken{};
    UploadRing m_uploadRing;
    DeferredDeletionQueue m_deferred;

    ResourceTable<BufferTag, BufferRecord> m_buffers;
    ResourceTable<TextureTag, TextureRecord> m_textures;
    ResourceTable<TextureViewTag, TextureViewRecord> m_textureViews;
    ResourceTable<SamplerTag, SamplerRecord> m_samplers;
    ResourceTable<ShaderModuleTag, ShaderRecord> m_shaders;
    ResourceTable<BindGroupLayoutTag, BindGroupLayoutRecord> m_bindGroupLayouts;
    ResourceTable<BindGroupTag, BindGroupRecord> m_bindGroups;
    ResourceTable<PipelineLayoutTag, PipelineLayoutRecord> m_pipelineLayouts;
    ResourceTable<RenderPipelineTag, RenderPipelineRecord> m_pipelines;
    ResourceTable<FenceTag, FenceRecord> m_fences;
    ResourceTable<SwapchainTag, SwapchainRecord> m_swapchains;
    FixedArray<u64, 64> m_partiallyExecutedCommandIds{};
    u32 m_partiallyExecutedCursor = 0;
};

} // namespace nova::rhi
