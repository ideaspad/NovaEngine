#pragma once

#include "binding/binding.hpp"
#include "commands/command_encoder.hpp"
#include "core/pipeline_cache.hpp"
#include "core/viewport.hpp"
#include "device/device.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "sync/tracker.hpp"
#include "text/string.hpp"

namespace nova::render {

class Material;

// Lightweight core-owned render snapshot; never references Scene/UI types.
class RenderWorld {
public:
    struct Item {
        u64 objectId = 0;
        const Material* material = nullptr;
        u32 layer = 0;
    };

    RenderWorld() noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t capacity = 64) noexcept;
    [[nodiscard]] Result<void> AddItem(u64 objectId, const Material* material, u32 layer = 0) noexcept;
    void Clear() noexcept { m_items.Clear(); }
    void SetFrameIndex(u64 frameIndex) noexcept { m_frameIndex = frameIndex; }

    [[nodiscard]] size_t ItemCount() const noexcept { return m_items.Size(); }
    [[nodiscard]] Span<const Item> Items() const noexcept { return m_items.AsSpan(); }
    [[nodiscard]] const Item* TryItem(size_t index) const noexcept { return m_items.TryGet(index); }
    [[nodiscard]] u64 FrameIndex() const noexcept { return m_frameIndex; }

private:
    Array<Item> m_items;
    u64 m_frameIndex = 0;
};

class Material {
public:
    Material() noexcept = default;
    Material(const Material&) = delete;
    Material& operator=(const Material&) = delete;
    Material(Material&&) noexcept = default;
    Material& operator=(Material&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, StringView name, ShaderDomain domain,
                                          rhi::RenderPipelineHandle pipeline,
                                          rhi::BindGroupLayoutHandle layout,
                                          Span<const rhi::BindGroupHandle> bindGroups) noexcept;
    [[nodiscard]] Result<rhi::BindGroupHandle> BindGroup(u32 group) const noexcept;

    [[nodiscard]] bool IsValid() const noexcept { return m_valid; }
    [[nodiscard]] StringView Name() const noexcept { return m_name.View(); }
    [[nodiscard]] ShaderDomain Domain() const noexcept { return m_domain; }
    [[nodiscard]] rhi::RenderPipelineHandle Pipeline() const noexcept { return m_pipeline; }
    [[nodiscard]] rhi::BindGroupLayoutHandle Layout() const noexcept { return m_layout; }
    [[nodiscard]] u32 BindGroupCount() const noexcept { return static_cast<u32>(m_groups.Size()); }

private:
    String m_name;
    Array<rhi::BindGroupHandle> m_groups;
    ShaderDomain m_domain = ShaderDomain::Canvas2D;
    rhi::RenderPipelineHandle m_pipeline{};
    rhi::BindGroupLayoutHandle m_layout{};
    bool m_valid = false;
};

enum class PassSlot : rhi::u8 {
    PreWorld2D = 0,
    // Slot 1 is retired. Preserve the remaining slot IDs.
    World2DOpaque = 2,
    World2DTransparent = 3,
    World2D = World2DTransparent,
    PostProcess = 4,
    ScreenCanvasUI = 5,
    ScreenUI = ScreenCanvasUI,
    Overlay = 6,
    PresentBlit = 7,
};

[[nodiscard]] const char* PassSlotName(PassSlot slot) noexcept;

enum class DependencyKind : rhi::u8 {
    ReadAfterWrite = 0,
    WriteAfterRead = 1,
    WriteAfterWrite = 2,
};

[[nodiscard]] const char* DependencyKindName(DependencyKind kind) noexcept;

enum class PlanInvalidationReason : rhi::u32 {
    None = 0u,
    InitialCompile = 1u << 0,
    PassRegistrationChanged = 1u << 1,
    EnabledPassesChanged = 1u << 2,
    DeviceEpochChanged = 1u << 3,
    ViewportChanged = 1u << 4,
    TargetsChanged = 1u << 5,
    SampleCountChanged = 1u << 6,
    AttachmentPolicyChanged = 1u << 7,
    ResourceHandleChanged = 1u << 8,
    ResourceVersionChanged = 1u << 9,
    AccessRangeChanged = 1u << 10,
    UsageFlagsChanged = 1u << 11,
    PreviousCompileFailed = 1u << 12,
};

[[nodiscard]] constexpr PlanInvalidationReason operator|(PlanInvalidationReason a,
                                                         PlanInvalidationReason b) noexcept {
    return static_cast<PlanInvalidationReason>(static_cast<rhi::u32>(a) | static_cast<rhi::u32>(b));
}
[[nodiscard]] constexpr PlanInvalidationReason operator&(PlanInvalidationReason a,
                                                         PlanInvalidationReason b) noexcept {
    return static_cast<PlanInvalidationReason>(static_cast<rhi::u32>(a) & static_cast<rhi::u32>(b));
}
[[nodiscard]] constexpr bool HasInvalidation(PlanInvalidationReason set, PlanInvalidationReason flag) noexcept {
    return (static_cast<rhi::u32>(set) & static_cast<rhi::u32>(flag)) != 0u;
}
[[nodiscard]] const char* PrimaryInvalidationReasonName(PlanInvalidationReason reasons) noexcept;

struct PassUsage {
    rhi::ResourceUse use{};
    bool isAttachment = false;
    rhi::LoadOp loadOp = rhi::LoadOp::Load;
    rhi::StoreOp storeOp = rhi::StoreOp::Store;

    [[nodiscard]] static PassUsage FromUse(const rhi::ResourceUse& use, bool isAttachment = false,
                                           rhi::LoadOp loadOp = rhi::LoadOp::Load,
                                           rhi::StoreOp storeOp = rhi::StoreOp::Store) noexcept;
    [[nodiscard]] static PassUsage BufferRead(u64 handle, rhi::PipelineStage stage, rhi::AccessFlags access,
                                              u64 offset = 0, u64 sizeBytes = 0) noexcept;
    [[nodiscard]] static PassUsage BufferWrite(u64 handle, rhi::PipelineStage stage, rhi::AccessFlags access,
                                               u64 offset = 0, u64 sizeBytes = 0) noexcept;
    [[nodiscard]] static PassUsage SampledTextureRead(u64 textureHandle,
                                                      rhi::PipelineStage stage = rhi::PipelineStage::FragmentShader,
                                                      u32 baseMip = 0, u32 mipCount = 1, u32 baseLayer = 0,
                                                      u32 layerCount = 1,
                                                      rhi::TextureAspect aspect = rhi::TextureAspect::Color) noexcept;
    [[nodiscard]] static PassUsage ColorAttachmentClear(u64 textureHandle,
                                                        rhi::StoreOp storeOp = rhi::StoreOp::Store,
                                                        u32 baseMip = 0, u32 baseLayer = 0) noexcept;
    [[nodiscard]] static PassUsage ColorAttachmentLoad(u64 textureHandle,
                                                       rhi::StoreOp storeOp = rhi::StoreOp::Store,
                                                       u32 baseMip = 0, u32 baseLayer = 0) noexcept;
    [[nodiscard]] static PassUsage DepthAttachmentClear(u64 textureHandle,
                                                        rhi::StoreOp storeOp = rhi::StoreOp::Store,
                                                        u32 baseMip = 0, u32 baseLayer = 0) noexcept;
    [[nodiscard]] static PassUsage DepthAttachmentLoad(u64 textureHandle,
                                                       rhi::StoreOp storeOp = rhi::StoreOp::Store,
                                                       u32 baseMip = 0, u32 baseLayer = 0) noexcept;
};

class PassUsageList {
public:
    PassUsageList() noexcept = default;
    explicit PassUsageList(AllocatorContext allocator, size_t capacity = 16) noexcept;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t capacity = 16) noexcept;
    [[nodiscard]] Result<void> Add(const PassUsage& usage) noexcept;
    void Clear() noexcept { m_entries.Clear(); }

    [[nodiscard]] size_t Size() const noexcept { return m_entries.Size(); }
    [[nodiscard]] const PassUsage* TryGet(size_t index) const noexcept { return m_entries.TryGet(index); }
    [[nodiscard]] Span<const PassUsage> AsSpan() const noexcept { return m_entries.AsSpan(); }
    [[nodiscard]] AllocatorContext GetAllocator() const noexcept { return m_entries.GetAllocator(); }

private:
    Array<PassUsage> m_entries;
};

using RenderClockNowNsFn = rhi::u64 (*)(void* userData) noexcept;

struct RenderContext {
    rhi::IDevice* device = nullptr;
    rhi::CommandEncoder* encoder = nullptr;
    const RenderWorld* renderWorld = nullptr;
    const Viewport* activeViewport = nullptr;
    rhi::TextureViewHandle sceneColorView{};
    rhi::TextureViewHandle sceneDepthView{};
    rhi::TextureViewHandle swapchainView{};
    rhi::u32 frameIndex = 0;
    rhi::ResourceStateTracker* stateTracker = nullptr;
    // Optional monotonic clock callback (nanoseconds) for honest compile timing.
    RenderClockNowNsFn clockNowNs = nullptr;
    void* clockUserData = nullptr;
    // When true, Render() validates and records without calling tracker.CommitSubmission();
    // caller commits only after device->Submit() succeeds via CommitFrameSubmission(), or rolls
    // back via AbortFrameSubmission() / HandlePartialSubmissionFailure().
    bool deferStateCommit = false;
    // Optional caller-managed resource version stamp; changes trigger plan recompilation.
    rhi::u32 resourceVersionHint = 0;
};

class IRenderPass {
public:
    virtual ~IRenderPass() = default;
    [[nodiscard]] virtual StringView Name() const = 0;
    [[nodiscard]] virtual PassSlot Slot() const = 0;
    [[nodiscard]] virtual bool IsEnabled(const RenderContext& context) const {
        (void)context;
        return true;
    }
    [[nodiscard]] virtual Result<void> DescribeUses(const RenderContext& context, PassUsageList& out) const = 0;
    [[nodiscard]] virtual Result<void> Execute(RenderContext& context) = 0;
};

struct PassDependencyEdge {
    u32 fromPassIndex = 0;
    u32 toPassIndex = 0;
    DependencyKind kind = DependencyKind::ReadAfterWrite;
    rhi::ResourceKind resourceKind = rhi::ResourceKind::Texture;
    rhi::u64 resourceHandle = 0;
    rhi::u64 bufferOffset = 0;
    rhi::u64 bufferSize = 0;
    rhi::u32 baseMipLevel = 0;
    rhi::u32 mipLevelCount = 1;
    rhi::u32 baseArrayLayer = 0;
    rhi::u32 layerCount = 1;
    rhi::TextureAspect aspect = rhi::TextureAspect::Color;
};

struct ResourceLifetimeEntry {
    rhi::ResourceKind kind = rhi::ResourceKind::Texture;
    rhi::u64 handle = 0;
    u32 firstPassIndex = 0;
    u32 lastPassIndex = 0;
    bool written = false;
    bool read = false;
    bool isOffscreenAttachment = false;
    rhi::u64 estimatedBytes = 0;
};

struct CompiledPassInfo {
    IRenderPass* pass = nullptr;
    PassSlot slot = PassSlot::PreWorld2D;
    u64 registrationSequence = 0;
    u32 usageStart = 0;
    u32 usageCount = 0;
    u32 barrierStart = 0;
    u32 barrierCount = 0;
};

struct FramePlanStats {
    rhi::u32 frameIndex = 0;
    rhi::u32 deviceEpoch = 0;
    u32 enabledPassCount = 0;
    u32 declaredUseCount = 0;
    u32 edgeCount = 0;
    u32 rawBarrierCount = 0;
    u32 barrierCount = 0;
    u32 resourceCount = 0;
    rhi::u64 offscreenTexturePeakBytes = 0;
    rhi::u64 compileDurationNs = 0;
    bool compileDurationAvailable = false;
    bool cacheHit = false;
    PlanInvalidationReason invalidationReasons = PlanInvalidationReason::None;
    rhi::u64 cacheHitCount = 0;
    rhi::u64 cacheMissCount = 0;
    rhi::u64 recompileCount = 0;
    rhi::SubmissionToken lastSubmittedToken{};
};

struct RenderFailureInfo {
    ErrorCode code = ErrorCode::Ok;
    u32 passOrdinal = 0;
    StringView passName{};
    rhi::ResourceKind resourceKind = rhi::ResourceKind::Buffer;
    rhi::u64 resourceHandle = 0;
    StringView reason{};
};

struct FrameSegmentSpec {
    u32 firstPassIndex = 0;
    u32 passCount = 0;
    rhi::CommandEncoder* encoder = nullptr;
    rhi::CommandBuffer* outCommandBuffer = nullptr;
};

using SegmentPreSubmitFn = Result<void> (*)(u32 segmentIndex, void* userData) noexcept;

struct SegmentedSubmitResult {
    u32 totalSegments = 0;
    u32 succeededSegments = 0;
    u32 failedSegmentIndex = UINT32_MAX;
    rhi::SubmissionToken lastValidPrefixToken{};
    bool allSucceeded = false;
    bool presented = false;
    bool partialExecutionSuspected = false;
};

// Ordered PassSlot RenderGraph scheduler.
// 1. Freezes enabled passes in (PassSlot, registrationSequence) order and collects
//    DescribeUses exactly once per enabled pass.
// 2. Compiles intersecting subresource/byte-range dependency edges (RAW/WAR/WAW),
//    first/last resource lifetimes, content validity, and merged barriers for ALL
//    passes before any pass executes or writes to the device.
// 3. Reuses pass order, dependency graph, and pre-reserved scratch arrays when
//    structural inputs match, while always re-verifying live handle generations/epochs
//    and recomputing barriers from the tracker's actual committed state.
// 4. Reverse-checks actual encoded views, subresources, buffer ranges, dynamic
//    offsets, and attachment Load/Store ops against declarations.
// 5. Supports separated compile/record/submit and segmented submission with
//    prefix-token retention and C07-01 partial-execution target invalidation.
class RenderPipeline {
public:
    RenderPipeline() noexcept = default;
    RenderPipeline(const RenderPipeline&) = delete;
    RenderPipeline& operator=(const RenderPipeline&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t passCapacity = 32,
                                          size_t pendingUseCapacity = 64) noexcept;
    [[nodiscard]] Result<void> RegisterPass(IRenderPass* pass) noexcept;
    [[nodiscard]] Result<void> UnregisterPass(IRenderPass* pass) noexcept;
    [[nodiscard]] Result<void> Render(RenderContext& context) noexcept;

    // Deferred post-Submit state publishing (used when RenderContext::deferStateCommit == true).
    [[nodiscard]] Result<void> CommitFrameSubmission(rhi::SubmissionToken token) noexcept;
    void AbortFrameSubmission() noexcept;
    void HandlePartialSubmissionFailure(const rhi::CommandBuffer& failedCommandBuffer) noexcept;

    // Whole-frame compile + multi-segment record/verify before first Submit + per-segment Submit.
    [[nodiscard]] Result<void> ExecuteSegmentedFrame(RenderContext& context, Span<const FrameSegmentSpec> segments,
                                                     SegmentPreSubmitFn preSubmit, void* preSubmitUserData,
                                                     SegmentedSubmitResult& outResult) noexcept;

    void InvalidatePlanCache() noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] bool HasPendingSubmission() const noexcept { return m_hasPendingSubmission; }
    [[nodiscard]] size_t PassCount() const noexcept { return m_passes.Size(); }
    [[nodiscard]] IRenderPass* PassAt(size_t index) const noexcept;
    [[nodiscard]] u32 LastExecutedPassCount() const noexcept { return static_cast<u32>(m_lastExecutedSlots.Size()); }
    [[nodiscard]] Span<const PassSlot> LastExecutedSlots() const noexcept { return m_lastExecutedSlots.AsSpan(); }
    [[nodiscard]] StringView LastFailedPassName() const noexcept { return m_lastFailedPassName; }
    [[nodiscard]] const RenderFailureInfo& LastFailure() const noexcept { return m_lastFailure; }
    [[nodiscard]] const FramePlanStats& LastPlanStats() const noexcept { return m_lastPlanStats; }
    [[nodiscard]] Span<const CompiledPassInfo> CompiledPasses() const noexcept { return m_cachedPasses.AsSpan(); }
    [[nodiscard]] Span<const PassDependencyEdge> CompiledEdges() const noexcept { return m_cachedEdges.AsSpan(); }
    [[nodiscard]] Span<const ResourceLifetimeEntry> CompiledLifetimes() const noexcept {
        return m_cachedLifetimes.AsSpan();
    }
    [[nodiscard]] Span<const rhi::Barrier> CompiledBarriers() const noexcept { return m_compiledBarriers.AsSpan(); }
    [[nodiscard]] rhi::u32 RenderCount() const noexcept { return m_renderCount; }
    [[nodiscard]] rhi::u32 AbortedCount() const noexcept { return m_abortedCount; }
    [[nodiscard]] rhi::ResourceStateTracker& StateTracker() noexcept { return m_tracker; }
    [[nodiscard]] const rhi::ResourceStateTracker& StateTracker() const noexcept { return m_tracker; }

private:
    struct PassEntry {
        IRenderPass* pass = nullptr;
        PassSlot slot = PassSlot::PreWorld2D;
        u64 sequence = 0;
    };

    struct FrozenUseEntry {
        PassUsage usage{};
        rhi::u64 bufferSize = 0;
        rhi::Extent3D textureExtent{};
        rhi::Format textureFormat = rhi::Format::Undefined;
        rhi::u32 textureMipLevels = 1;
        rhi::u32 textureArrayLayers = 1;
        rhi::u32 sampleCount = 1;
    };

    struct ViewportSnapshot {
        bool present = false;
        u32 refWidth = 0;
        u32 refHeight = 0;
        i32 x = 0;
        i32 y = 0;
        u32 width = 0;
        u32 height = 0;
        rhi::Extent2D targetExtent{0, 0};
        u32 scaleBits = 0;
        bool enabled = true;

        [[nodiscard]] bool operator==(const ViewportSnapshot& other) const noexcept {
            return present == other.present && refWidth == other.refWidth && refHeight == other.refHeight &&
                   x == other.x && y == other.y && width == other.width && height == other.height &&
                   targetExtent.width == other.targetExtent.width &&
                   targetExtent.height == other.targetExtent.height && scaleBits == other.scaleBits &&
                   enabled == other.enabled;
        }
        [[nodiscard]] bool operator!=(const ViewportSnapshot& other) const noexcept { return !(*this == other); }
    };

    [[nodiscard]] Result<void> FailPass(RenderContext& context, rhi::ResourceStateTracker& tracker,
                                        IRenderPass* pass, ErrorCode code, const char* message,
                                        u32 passOrdinal, rhi::ResourceKind resourceKind,
                                        rhi::u64 resourceHandle) noexcept;
    [[nodiscard]] Result<void> FreezeAndValidateInputs(const RenderContext& context,
                                                       rhi::ResourceStateTracker& tracker,
                                                       ViewportSnapshot& outViewport,
                                                       u32& outFailedPassOrdinal, IRenderPass*& outFailedPass,
                                                       rhi::ResourceKind& outFailedKind,
                                                       rhi::u64& outFailedHandle) noexcept;
    [[nodiscard]] PlanInvalidationReason ClassifyCacheInvalidation(const RenderContext& context,
                                                                   const ViewportSnapshot& viewport) const noexcept;
    [[nodiscard]] Result<void> BuildDependencyGraph(u32& outFailedPassOrdinal, IRenderPass*& outFailedPass,
                                                    rhi::ResourceKind& outFailedKind,
                                                    rhi::u64& outFailedHandle,
                                                    rhi::u64& outOffscreenPeakBytes) noexcept;
    [[nodiscard]] Result<void> CompileTrackersAndBarriers(const RenderContext& context,
                                                          rhi::ResourceStateTracker& tracker,
                                                          u32& outRawBarrierCount,
                                                          u32& outFailedPassOrdinal, IRenderPass*& outFailedPass,
                                                          rhi::ResourceKind& outFailedKind,
                                                          rhi::u64& outFailedHandle) noexcept;
    [[nodiscard]] Result<void> CompileFrame(const RenderContext& context,
                                            rhi::ResourceStateTracker& tracker) noexcept;
    [[nodiscard]] Result<void> RecordPassRange(RenderContext& context, rhi::ResourceStateTracker& tracker,
                                               u32 firstPassIndex, u32 passCount) noexcept;
    [[nodiscard]] Result<void> VerifyPassEncodedAccesses(const RenderContext& context, u32 passIndex,
                                                         size_t usageStart, size_t streamByteStart,
                                                         rhi::ResourceKind& outFailedKind,
                                                         rhi::u64& outFailedHandle) const noexcept;
    [[nodiscard]] bool EnsureResourceRegistered(const RenderContext& context, rhi::ResourceStateTracker& tracker,
                                                const FrozenUseEntry& entry) noexcept;
    void InvalidateTargetsInTracker(rhi::ResourceStateTracker& tracker,
                                    const rhi::CommandBuffer& failedCommandBuffer) noexcept;

    AllocatorContext m_allocator{};
    Array<PassEntry> m_passes;
    Array<PassSlot> m_lastExecutedSlots;
    rhi::ResourceStateTracker m_tracker;

    // Pre-reserved per-frame compilation scratch arrays (reused across frames -> 0 steady-state allocs).
    Array<CompiledPassInfo> m_scratchPasses;
    PassUsageList m_scratchPassUses;
    Array<FrozenUseEntry> m_scratchUses;
    Array<PassDependencyEdge> m_scratchEdges;
    Array<ResourceLifetimeEntry> m_scratchLifetimes;
    Array<rhi::Barrier> m_scratchMergedBarriers;
    Array<rhi::Barrier> m_compiledBarriers;

    // Cached structural plan (pass order, frozen declarations, dependency graph, lifetimes).
    Array<CompiledPassInfo> m_cachedPasses;
    Array<FrozenUseEntry> m_cachedUses;
    Array<PassDependencyEdge> m_cachedEdges;
    Array<ResourceLifetimeEntry> m_cachedLifetimes;
    ViewportSnapshot m_cachedViewport{};
    rhi::TextureViewHandle m_cachedSceneColorView{};
    rhi::TextureViewHandle m_cachedSceneDepthView{};
    rhi::TextureViewHandle m_cachedSwapchainView{};
    rhi::u32 m_cachedDeviceEpoch = 0;
    rhi::u32 m_cachedResourceVersionHint = 0;
    rhi::u64 m_cachedRegistrationRevision = 0;
    rhi::u64 m_cachedOffscreenPeakBytes = 0;
    bool m_hasValidCachedPlan = false;
    bool m_lastCompileFailed = false;

    rhi::u64 m_registrationRevision = 0;
    rhi::u32 m_renderCount = 0;
    rhi::u32 m_abortedCount = 0;
    rhi::u64 m_nextSequence = 0;
    rhi::u64 m_scopeCounter = 0;
    rhi::u64 m_cacheHitCount = 0;
    rhi::u64 m_cacheMissCount = 0;
    rhi::u64 m_recompileCount = 0;

    bool m_hasPendingSubmission = false;
    rhi::ResourceStateTracker* m_pendingTracker = nullptr;

    StringView m_lastFailedPassName{};
    RenderFailureInfo m_lastFailure{};
    FramePlanStats m_lastPlanStats{};
    bool m_initialized = false;
};

} // namespace nova::render

