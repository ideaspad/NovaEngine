#pragma once

#include "commands/command_encoder.hpp"
#include "device/backend_index.hpp"
#include "device/device.hpp"
#include "device/frame_preflight.hpp"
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
    // One-way transfer of an owned resource, including deferred queue pressure.
    // On success the caller must forget the handle. A failed transfer leaves it
    // with the caller. Borrowed and reference-counted resources are excluded.
    [[nodiscard]] Result<void> RetireBuffer(BufferHandle handle) {
        return RetireOwnedResource(ResourceKind::Buffer, handle.value);
    }
    [[nodiscard]] Result<void> RetireRenderPipeline(RenderPipelineHandle handle) {
        return RetireOwnedResource(ResourceKind::RenderPipeline, handle.value);
    }
    [[nodiscard]] Result<void> RetirePipelineLayout(PipelineLayoutHandle handle) {
        return RetireOwnedResource(ResourceKind::PipelineLayout, handle.value);
    }
    [[nodiscard]] Result<void> RetireBindGroupLayout(BindGroupLayoutHandle handle) {
        return RetireOwnedResource(ResourceKind::BindGroupLayout, handle.value);
    }
    [[nodiscard]] Result<void> RetireShaderModule(ShaderModuleHandle handle) {
        return RetireOwnedResource(ResourceKind::ShaderModule, handle.value);
    }
    [[nodiscard]] Result<void> DestroyTexture(TextureHandle handle) override;
    [[nodiscard]] Result<void> RetireTexture(TextureHandle texture, TextureViewHandle ownedView = {}) override;
    [[nodiscard]] Result<void> RetireOffscreenTexture(TextureHandle texture, TextureViewHandle ownedView = {}) override;
    [[nodiscard]] TextureRetirementStats TextureRetirements() const noexcept override { return m_textureRetirements; }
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
#if defined(__EMSCRIPTEN__) && defined(NOVA_SHIPPING) && NOVA_SHIPPING
#define NOVA_RHI_ENABLE_SWAPCHAIN 0
#else
#define NOVA_RHI_ENABLE_SWAPCHAIN 1
#endif

    [[nodiscard]] size_t LiveFenceCount() const noexcept { return m_fences.LiveCount(); }
#if NOVA_RHI_ENABLE_SWAPCHAIN
    [[nodiscard]] size_t LiveSwapchainCount() const noexcept { return m_swapchains.LiveCount(); }
#else
    [[nodiscard]] size_t LiveSwapchainCount() const noexcept { return 0u; }
#endif
    [[nodiscard]] size_t PendingDeferredCount() const noexcept { return m_deferred.PendingCount(); }
    [[nodiscard]] size_t DeferredDestroyedCount() const noexcept { return m_deferred.DestroyedCount(); }
    [[nodiscard]] const DeferredDeletionQueue& GetDeferredDeletionQueue() const noexcept { return m_deferred; }
    [[nodiscard]] RhiResourceLedgerSnapshot QueryResourceLedger() const noexcept;
    [[nodiscard]] size_t FormatLeakSummary(char* outBuf, size_t cap) const noexcept;
    [[nodiscard]] size_t ForceDrainDeferredDeletions() noexcept;
    [[nodiscard]] size_t ForceDrainOldestDeferredDeletions(size_t maxCount) noexcept;
    [[nodiscard]] bool IsDeferredQueueBackpressured(u32 thresholdPercent = 75u) const noexcept {
        return m_deferred.IsBackpressured(thresholdPercent);
    }
    [[nodiscard]] AllocatorContext GetAllocatorContext() const noexcept { return m_allocator; }
    [[nodiscard]] SubmissionToken LastSubmittedToken() const noexcept { return m_lastSubmittedToken; }
    [[nodiscard]] u64 CompletedSubmissionValue() const noexcept { return m_completedValue; }
    [[nodiscard]] bool IsResourceContentsInvalidated(ResourceKind kind, u64 handleRaw) const noexcept;
    [[nodiscard]] bool IsCommandBufferPartiallyExecuted(u64 commandBufferId) const noexcept;
    [[nodiscard]] Result<u32> GetSamplerRefCount(SamplerHandle handle) const noexcept;
    [[nodiscard]] bool GetResourceBackendId(ResourceKind kind, u64 handleRaw, u64& outBackendId,
                                            ErrorCode& outError) const noexcept;
    [[nodiscard]] DevicePreflightHandle GetPreflightHandle() noexcept override;
    [[nodiscard]] bool IsBufferRangeWritten(BufferHandle buffer, u64 offset, u64 size) const noexcept override;
    [[nodiscard]] Result<void> GetBufferWrittenRanges(BufferHandle buffer,
                                                      Array<BufferValidRange>& outRanges) const override;
    [[nodiscard]] bool IsTextureSubresourceWritten(TextureHandle texture, u32 mipLevel, u32 arrayLayer,
                                                   TextureAspect aspect = TextureAspect::Color) const noexcept override;
    [[nodiscard]] bool IsTextureRegionWritten(TextureHandle texture, u32 mipLevel, u32 arrayLayer,
                                              TextureAspect aspect, Origin3D origin,
                                              Extent3D extent) const noexcept override;
    [[nodiscard]] Result<FramePreflightResult> PreflightFrame(const FramePreflightRequest& request) noexcept;
    void ReleasePreflightReservation(u64 reservationId) noexcept;

    static constexpr size_t kInitialBufferCapacity = 128u;
    static constexpr size_t kInitialTextureCapacity = 128u;
    static constexpr size_t kInitialTextureViewCapacity = 128u;
    static constexpr size_t kInitialSamplerCapacity = 128u;
    static constexpr size_t kInitialShaderCapacity = 64u;
    static constexpr size_t kInitialBindGroupLayoutCapacity = 64u;
    static constexpr size_t kInitialBindGroupCapacity = 128u;
    static constexpr size_t kInitialPipelineLayoutCapacity = 32u;
    static constexpr size_t kInitialPipelineCapacity = 64u;
    static constexpr size_t kInitialFenceCapacity = 64u;
    static constexpr size_t kInitialSwapchainCapacity = 16u;
    static constexpr size_t kDefaultResourceTableBudget = 4096u;

protected:
    DeviceBase(AllocatorContext allocator, const DeviceCaps& caps, const DeviceDesc& desc) noexcept;

    void MarkDeviceLost(ErrorCode reason) noexcept;
    void SetCompletedSubmissionValue(u64 value) noexcept { m_completedValue = value; }
    void EnqueueAllDeferredForTeardown() noexcept;
    void TrackExternalResourceCreated(RhiResourceCategory category, u64 byteSize = 0) noexcept;
    void TrackExternalResourceDestroyed(RhiResourceCategory category, u64 byteSize = 0) noexcept;
    [[nodiscard]] static u32 AllocateNextDeviceEpoch() noexcept;

    // Two-phase submission helpers: PrepareSubmission validates the entire stream,
    // all transitive dependencies, token capacity and content validity before any
    // native command is issued. PublishSubmission advances the monotonic token and
    // publishes final state only after native submission succeeds.
    struct RecoveryState;
    [[nodiscard]] Result<void> PrepareSubmission(const CommandBuffer& commandBuffer,
                                                 SubmissionToken& outCandidateToken,
                                                 FramePreflightError* outError = nullptr,
                                                 RecoveryState* frameRecovery = nullptr) const noexcept;
    [[nodiscard]] SubmissionToken PublishSubmission(const CommandBuffer& commandBuffer,
                                                    SubmissionToken candidateToken) noexcept;
    void MarkPartialExecutionFailure(const CommandBuffer& commandBuffer, u32 executedCommandCount) noexcept;
    void ClearResourceContentsInvalidated(ResourceKind kind, u64 handleRaw) noexcept;
    void ResetPartialExecutionTracking() noexcept;
    void RecordCommittedBufferWrite(BufferHandle buffer, u64 offset, u64 sizeBytes) noexcept;
    void RecordCommittedTextureWrite(TextureHandle texture, u32 mipLevel, u32 arrayLayer, TextureAspect aspect,
                                     Origin3D origin, Extent3D extent) noexcept;
    void EraseCommittedTextureRegion(TextureHandle texture, u32 mipLevel, u32 arrayLayer, TextureAspect aspect,
                                     Origin3D origin, Extent3D extent) noexcept;
    void MarkViewCommittedWritten(TextureViewHandle view, TextureAspect aspect, bool clearInvalidated) noexcept;
    void InvalidateTextureViewTarget(TextureViewHandle view) noexcept;
    // Direct buffer write validation/tracking for backends (e.g. WebGL2) that
    // upload directly via glBufferSubData without copying into CPU UploadRing.
    [[nodiscard]] Result<void> ValidateDirectBufferWrite(BufferHandle buffer, u64 offset, u64 sizeBytes) noexcept;
    void CommitDirectBufferWrite(BufferHandle buffer, u64 offset, u64 sizeBytes) noexcept;
    [[nodiscard]] Result<void> ValidateAndTrackDirectBufferWrite(BufferHandle buffer, u64 offset,
                                                                 u64 sizeBytes) noexcept;
    [[nodiscard]] bool ResetResourceTablesForNewEpoch(u32 newEpoch) noexcept;
    [[nodiscard]] bool ValidateTextureViewLive(TextureViewHandle view, ErrorCode& outCode) const noexcept;
    [[nodiscard]] bool ValidateBindGroupLive(BindGroupHandle group, ErrorCode& outCode) const noexcept;
    [[nodiscard]] bool ValidatePipelineLayoutLive(PipelineLayoutHandle layout, ErrorCode& outCode) const noexcept;
    [[nodiscard]] bool ValidateRenderPipelineLive(RenderPipelineHandle pipeline, ErrorCode& outCode) const noexcept;

    virtual void OnBackendCreate(ResourceKind kind, u64 handleRaw, u64 backendId) noexcept;
    // Invoked when BeginDestroy retires an in-flight resource and frees its
    // logical slot before GPU fence completion. Backends using O(1) slot
    // indices MUST detach the native object into retired storage keyed by
    // backendId here so slot reuse cannot overwrite or UAF the in-flight object.
    virtual void OnBackendRetire(ResourceKind kind, u64 handleRaw, u64 backendId,
                                 SubmissionToken retireAfter) noexcept;
    virtual void OnBackendDestroy(ResourceKind kind, u64 handleRaw, u64 backendId) noexcept;
    // Zero-write backend preflight hook invoked by PreflightFrame before any
    // segment executes or writes (preserves IDevice vtable).
    [[nodiscard]] virtual Result<void> OnBackendPreflightFrame(const FramePreflightRequest& request) const noexcept;
    virtual void OnSubmissionPublished(SubmissionToken token, const CommandBuffer& commandBuffer) noexcept;
    virtual void OnBufferWrite(u64 handleRaw, u64 offset, u64 sizeBytes) noexcept;
    virtual void OnSwapchainPresented(u64 swapchainHandleRaw, u32 imageIndex, SubmissionToken token) noexcept;
    virtual void OnDeviceLostMarked(ErrorCode reason) noexcept;
    virtual void OnDeviceError(ErrorCode code, const char* operation) noexcept;

    [[nodiscard]] Result<void> EnsureOperational() const noexcept;
    [[nodiscard]] Result<void> EnsureInitialized() const noexcept;
    [[nodiscard]] static Error MakeShippingError(ErrorCode code, u32 position = 0) noexcept;
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
    [[nodiscard]] static inline Error MakeError(ErrorCode code, const char*, u32 position = 0) noexcept {
        return MakeShippingError(code, position);
    }
#else
    [[nodiscard]] static Error MakeError(ErrorCode code, const char* message, u32 position = 0) noexcept;
#endif

    struct BufferRecord {
        NormalizedBufferDesc desc{};
        // Share one word on 32- and 64-bit targets. Count entries, including
        // multiple bindings of the same buffer within one group.
        u32 contentsInvalidated : 1 = 0;
        u32 bindingReferences : 31 = 0;
        detail::PodVec<BufferValidRange> writtenRanges;
    };
    struct TextureWrittenRegion {
        u32 mipLevel = 0;
        u32 arrayLayer = 0;
        TextureAspect aspect = TextureAspect::Color;
        u32 x0 = 0;
        u32 y0 = 0;
        u32 x1 = 0;
        u32 y1 = 0;
    };
    struct TextureRecord {
        NormalizedTextureDesc desc{};
        u64 byteSize = 0;
        bool contentsInvalidated = false;
        bool retiring = false;
        TextureViewHandle ownedView{};
        TextureHandle nextRetiring{};
        detail::PodVec<TextureWrittenRegion> writtenRegions;
    };
    struct TextureViewRecord {
        TextureHandle texture{};
        NormalizedTextureViewDesc desc{};
    };
    struct SamplerRecord {
        NormalizedSamplerDesc desc{};
        u64 hash = 0;
        u32 refCount = 1u;
    };
    struct ShaderRecord {
        NormalizedShaderModuleDesc desc;
    };
    struct BindGroupLayoutRecord {
        NormalizedBindGroupLayoutDesc desc;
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
#if NOVA_RHI_ENABLE_SWAPCHAIN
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
#endif

    // Creation failed before the handle escaped to any caller. Unlike public
    // destruction, this path must not depend on space in the GPU retirement
    // queue. Only the new slot is released. Never use it for published handles.
    template <typename Tag, typename Record>
    void DiscardUnpublishedSlot(ResourceTable<Tag, Record>& table, Handle<Tag> handle, ResourceKind kind) noexcept {
        // A loss callback may already have dropped the entire provisional epoch.
        if (handle.DeviceEpoch() != table.Epoch()) return;
        DiscardUnpublishedCommon(table.m_raw, handle.value, kind);
    }
    void DiscardUnpublished(BufferHandle h) noexcept {
        DiscardUnpublishedSlot(m_buffers, h, ResourceKind::Buffer);
    }
    void DiscardUnpublished(TextureHandle h) noexcept {
        DiscardUnpublishedSlot(m_textures, h, ResourceKind::Texture);
    }
    void DiscardUnpublished(TextureViewHandle h) noexcept {
        DiscardUnpublishedSlot(m_textureViews, h, ResourceKind::TextureView);
    }
    void DiscardUnpublished(SamplerHandle h) noexcept {
        ErrorCode code = ErrorCode::Ok;
        auto* rec = m_samplers.Find(h, code);
        if (rec && rec->refCount > 1u) {
            --rec->refCount;
            return;
        }
        DiscardUnpublishedSlot(m_samplers, h, ResourceKind::Sampler);
    }
    void DiscardUnpublished(ShaderModuleHandle h) noexcept {
        DiscardUnpublishedSlot(m_shaders, h, ResourceKind::ShaderModule);
    }
    void DiscardUnpublished(BindGroupLayoutHandle h) noexcept {
        DiscardUnpublishedSlot(m_bindGroupLayouts, h, ResourceKind::BindGroupLayout);
    }
    void DiscardUnpublished(BindGroupHandle h) noexcept {
        UpdateBufferReferences(h, false);
        DiscardUnpublishedSlot(m_bindGroups, h, ResourceKind::BindGroup);
    }
    void DiscardUnpublished(PipelineLayoutHandle h) noexcept {
        DiscardUnpublishedSlot(m_pipelineLayouts, h, ResourceKind::PipelineLayout);
    }
    void DiscardUnpublished(RenderPipelineHandle h) noexcept {
        DiscardUnpublishedSlot(m_pipelines, h, ResourceKind::RenderPipeline);
    }

private:
    [[nodiscard]] Result<u64> PublishRawResource(detail::RawResourceTable& table, void* record,
                                                  ResourceKind kind) noexcept;
    template <typename Tag, typename Record>
    [[nodiscard]] Result<Handle<Tag>> PublishResource(ResourceTable<Tag, Record>& table, Record&& record,
                                                       ResourceKind kind) noexcept;
    void DiscardUnpublishedCommon(detail::RawResourceTable& table, u64 handleRaw, ResourceKind kind) noexcept;

    [[nodiscard]] const TextureRecord* FindTextureForSubmission(TextureHandle texture, ErrorCode& outCode) const noexcept;
    [[nodiscard]] bool ReferencedByBindGroup(BindGroupResource::Kind kind, u64 handleRaw) const noexcept;

protected:
    [[nodiscard]] Result<void> BeginDestroyCommon(ResourceKind kind, u64 handleRaw, bool found, u64 backendId,
                                                  ErrorCode lookupCode,
                                                  bool (*removeFn)(void* table, u64 handleRaw,
                                                                   ErrorCode& outCode) noexcept,
                                                  void* tablePtr) noexcept;
    template <typename Tag, typename Record>
    [[nodiscard]] Result<void> BeginDestroy(ResourceTable<Tag, Record>& table, Handle<Tag> handle,
                                            ResourceKind kind) noexcept;
#if NOVA_RHI_ENABLE_SWAPCHAIN
    void DiscardSwapchainImages(Span<const TextureHandle> textures, Span<const TextureViewHandle> views) noexcept;
    [[nodiscard]] Result<void> PreflightSwapchainRetirement(const SwapchainRecord& record,
                                                             bool destroyChain) const noexcept;
    [[nodiscard]] Result<void> CreateSwapchainImages(Extent2D extent, Format format, u32 imageCount,
                                                     Array<TextureHandle>& outTextures,
                                                     Array<TextureViewHandle>& outViews) noexcept;
#endif
    [[nodiscard]] Result<void> ValidateAndCopyPipelineProgram(const RenderPipelineDesc& desc,
                                                              const PipelineLayoutRecord& layoutRecord,
                                                              OwnedPipelineProgramDesc& outOwned) const noexcept;
    void UpdateBufferReferences(BindGroupHandle group, bool acquire) noexcept;
    [[nodiscard]] bool TextureViewReferencedByBindGroup(u64 handleRaw) const noexcept;
    [[nodiscard]] bool SamplerReferencedByBindGroup(u64 handleRaw) const noexcept;
    [[nodiscard]] bool LayoutReferenced(u64 layoutHandleRaw) const noexcept;
    [[nodiscard]] bool TextureReferencedByView(TextureHandle texture) const noexcept;
    [[nodiscard]] bool ShaderReferencedByPipeline(ShaderModuleHandle shader) const noexcept;
    [[nodiscard]] bool PipelineLayoutReferencedByPipeline(PipelineLayoutHandle layout) const noexcept;
    static void DeferredDestroyThunk(void* context, const DeletionRecord& record) noexcept;
    static Result<FramePreflightResult> PreflightFrameThunk(void* context,
                                                            const FramePreflightRequest& request) noexcept;
    static void ReleasePreflightThunk(void* context, u64 reservationId) noexcept;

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
    TextureRetirementStats m_textureRetirements{};
    TextureHandle m_retiringHead{};
    [[nodiscard]] Result<void> BeginTextureRetirement(TextureHandle texture, TextureViewHandle ownedView, bool offscreen);
    [[nodiscard]] bool TryReclaimTexture(TextureHandle handle, TextureRecord& record) noexcept;
    void RetryTextureRetirements() noexcept;
    void AbandonTextureRetirements() noexcept;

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
#if NOVA_RHI_ENABLE_SWAPCHAIN
    ResourceTable<SwapchainTag, SwapchainRecord> m_swapchains;
#endif
    FixedArray<u64, 64> m_partiallyExecutedCommandIds{};
    u32 m_partiallyExecutedCursor = 0;
    u32 m_retiringKinds = 0;
    [[nodiscard]] Result<void> RetireOwnedResource(ResourceKind kind, u64 raw);
    [[nodiscard]] detail::ResourceSlotHeader* RetirementSlot(ResourceKind kind, u32 index) noexcept;
    void RetryOwnedRetirements() noexcept;
    u64 m_nextPreflightReservationId = 0;
    u64 m_activePreflightReservationId = 0;

private:
    struct LedgerCategoryState {
        u64 liveCount = 0;
        u64 liveBytes = 0;
        u64 peakCount = 0;
        u64 peakBytes = 0;
        u64 totalCreated = 0;
        u64 totalDestroyed = 0;
    };

    [[nodiscard]] u64 LookupResourceByteSize(ResourceKind kind, u64 handleRaw) const noexcept;
    void RecordLedgerCategoryCreate(RhiResourceCategory category, u64 byteSize) noexcept;
    void RecordLedgerCategoryImmediateDestroy(RhiResourceCategory category, u64 byteSize) noexcept;
    void RecordLedgerCreate(ResourceKind kind, u64 byteSize) noexcept;
    void RecordLedgerRetire(ResourceKind kind, u64 byteSize) noexcept;
    void RecordLedgerImmediateDestroy(ResourceKind kind, u64 byteSize) noexcept;
    void RecordLedgerDeferredComplete(ResourceKind kind) noexcept;
    [[nodiscard]] Result<void> ReserveSubmissionTracking(const CommandBuffer& commandBuffer) noexcept;

    [[nodiscard]] bool InitializeResourceTables() noexcept;

    FixedArray<LedgerCategoryState, kRhiResourceCategoryCount> m_ledger{};
    u64 m_peakDeferredQueueDepth = 0;
    u64 m_accumulatedForcedDrains = 0;
};

} // namespace nova::rhi
