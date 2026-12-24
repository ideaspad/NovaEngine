#pragma once

#include <type_traits>

#include "binding/binding.hpp"
#include "commands/command_encoder.hpp"
#include "core/pipeline_cache.hpp"
#include "core/render_target.hpp"
#include "core/viewport.hpp"
#include "device/device.hpp"
#include "device/frame_preflight.hpp"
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
    MergePolicyChanged = 1u << 13,
    CullingPolicyChanged = 1u << 14,
    PlannedUploadsChanged = 1u << 15,
    DirectOutputPolicyChanged = 1u << 16,
    DiagnosticPolicyChanged = 1u << 17,
    AttachmentTargetDescChanged = 1u << 18,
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

enum class PassFlags : rhi::u32 {
    None = 0u,
    AllowCulling = 1u << 0,       // Pass has no hidden external side effects; eligible for dead-branch culling.
    HasSideEffect = 1u << 1,      // Explicitly pinned as a graph root (never culled).
    AllowPassMerge = 1u << 2,     // Draw-only pass: RenderPipeline owns physical BeginRenderPass/EndRenderPass.
    Readback = 1u << 3,           // Readback/screenshot consumer (side-effect root AND cuts physical pass merge).
    UsesStencil = 1u << 4,        // Pass reads/writes/clears stencil state (cuts merge across stencil boundaries).
    ForceSegmentBreak = 1u << 5,  // Explicit physical render pass boundary (cuts merge).
};

[[nodiscard]] constexpr PassFlags operator|(PassFlags a, PassFlags b) noexcept {
    return static_cast<PassFlags>(static_cast<rhi::u32>(a) | static_cast<rhi::u32>(b));
}
[[nodiscard]] constexpr PassFlags operator&(PassFlags a, PassFlags b) noexcept {
    return static_cast<PassFlags>(static_cast<rhi::u32>(a) & static_cast<rhi::u32>(b));
}
[[nodiscard]] constexpr bool HasPassFlag(PassFlags set, PassFlags flag) noexcept {
    return (static_cast<rhi::u32>(set) & static_cast<rhi::u32>(flag)) != 0u;
}

enum class PassMergeCutReason : rhi::u8 {
    None = 0,               // Merged into previous physical pass
    FirstPass,              // First live pass in graph
    MergingDisabled,        // RenderContext::enablePassMerging == false
    NotMergeablePass,       // Pass lacks PassFlags::AllowPassMerge or DescribeRenderPass
    SegmentBoundary,        // Passes belong to different FrameSegmentSpec segments
    ForceSegmentBreak,      // Pass sets PassFlags::ForceSegmentBreak
    TargetMismatch,         // Different color/depth attachment views, counts, subresources, extents, formats or sample counts
    SurfaceChanged,         // Direct FBO 0 vs offscreen switch or surface extent/generation change
    SubsequentClear,        // Following pass clears attachment (cannot fold second Clear into open pass)
    AttachmentDiscarded,    // Previous pass discarded attachment (StoreOp::Discard)
    SampledDependency,      // Following pass samples or non-attachment-reads an attachment written by current physical pass
    ReadbackBoundary,       // Pass has PassFlags::Readback or CopySrc/readback usage
    StencilBoundary,        // Stencil usage/attachment state mismatch or transition boundary
    IncompatibleBarrier,    // Required barrier cannot live inside a single physical pass
    ResolveTargetMismatch,  // MSAA resolve target differs
    PartialViewportClear,   // Different partial render area where clear could affect another viewport
};

[[nodiscard]] const char* PassMergeCutReasonName(PassMergeCutReason reason) noexcept;

struct PassUsage {
    rhi::ResourceUse use{};
    bool isAttachment = false;
    rhi::LoadOp loadOp = rhi::LoadOp::Load;
    rhi::StoreOp storeOp = rhi::StoreOp::Store;
    bool isTransient = false;
    bool isReadback = false;
    bool dynamicSize = false;

    [[nodiscard]] static PassUsage FromUse(const rhi::ResourceUse& use, bool isAttachment = false,
                                           rhi::LoadOp loadOp = rhi::LoadOp::Load,
                                           rhi::StoreOp storeOp = rhi::StoreOp::Store,
                                           bool isTransient = false, bool isReadback = false) noexcept;
    [[nodiscard]] static PassUsage BufferRead(u64 handle, rhi::PipelineStage stage, rhi::AccessFlags access,
                                              u64 offset = 0, u64 sizeBytes = 0) noexcept;
    [[nodiscard]] static PassUsage BufferWrite(u64 handle, rhi::PipelineStage stage, rhi::AccessFlags access,
                                               u64 offset = 0, u64 sizeBytes = 0) noexcept;
    [[nodiscard]] static PassUsage SampledTextureRead(u64 textureHandle,
                                                      rhi::PipelineStage stage = rhi::PipelineStage::FragmentShader,
                                                      u32 baseMip = 0, u32 mipCount = 1, u32 baseLayer = 0,
                                                      u32 layerCount = 1,
                                                      rhi::TextureAspect aspect = rhi::TextureAspect::Color) noexcept;
    [[nodiscard]] static PassUsage ReadbackTextureRead(u64 textureHandle, u32 baseMip = 0, u32 mipCount = 1,
                                                       u32 baseLayer = 0, u32 layerCount = 1,
                                                       rhi::TextureAspect aspect = rhi::TextureAspect::Color) noexcept;
    [[nodiscard]] static PassUsage ColorAttachmentClear(u64 textureHandle,
                                                        rhi::StoreOp storeOp = rhi::StoreOp::Store,
                                                        u32 baseMip = 0, u32 baseLayer = 0) noexcept;
    [[nodiscard]] static PassUsage ColorAttachmentLoad(u64 textureHandle,
                                                       rhi::StoreOp storeOp = rhi::StoreOp::Store,
                                                       u32 baseMip = 0, u32 baseLayer = 0) noexcept;
    [[nodiscard]] static PassUsage TransientColorAttachmentClear(u64 textureHandle,
                                                                 rhi::StoreOp storeOp = rhi::StoreOp::Store,
                                                                 u32 baseMip = 0, u32 baseLayer = 0) noexcept;
    [[nodiscard]] static PassUsage TransientColorAttachmentLoad(u64 textureHandle,
                                                                rhi::StoreOp storeOp = rhi::StoreOp::Store,
                                                                u32 baseMip = 0, u32 baseLayer = 0) noexcept;
    [[nodiscard]] static PassUsage DepthAttachmentClear(u64 textureHandle,
                                                        rhi::StoreOp storeOp = rhi::StoreOp::Store,
                                                        u32 baseMip = 0, u32 baseLayer = 0) noexcept;
    [[nodiscard]] static PassUsage DepthAttachmentLoad(u64 textureHandle,
                                                       rhi::StoreOp storeOp = rhi::StoreOp::Store,
                                                       u32 baseMip = 0, u32 baseLayer = 0) noexcept;
    [[nodiscard]] static PassUsage StencilAttachmentClear(u64 textureHandle,
                                                          rhi::StoreOp storeOp = rhi::StoreOp::Store,
                                                          u32 baseMip = 0, u32 baseLayer = 0) noexcept;
    [[nodiscard]] static PassUsage StencilAttachmentLoad(u64 textureHandle,
                                                         rhi::StoreOp storeOp = rhi::StoreOp::Store,
                                                         u32 baseMip = 0, u32 baseLayer = 0) noexcept;
    [[nodiscard]] static PassUsage DepthStencilAttachmentClear(u64 textureHandle,
                                                               rhi::StoreOp storeOp = rhi::StoreOp::Store,
                                                               u32 baseMip = 0, u32 baseLayer = 0) noexcept;
    [[nodiscard]] static PassUsage DepthStencilAttachmentLoad(u64 textureHandle,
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

struct PlannedBufferUpload {
    rhi::BufferHandle buffer{};
    rhi::u64 offset = 0;
    Span<const rhi::u8> bytes{};
    // Writes execute at segment entry, in nondecreasing segment order.
    u32 segmentIndex = 0;
    // Identifies the consumer for exclusive-upload culling, not a mid-segment write.
    u32 beforePassIndex = 0;
    bool exclusiveToPass = false;
    bool dynamicSize = false;
};

struct RenderPassAttachmentDesc {
    rhi::RenderPassColorAttachment colorAttachments[rhi::kMaxRenderPassColorAttachments]{};
    u32 colorAttachmentCount = 0;
    bool hasDepthStencil = false;
    rhi::RenderPassDepthStencilAttachment depthStencil{};
    bool targetsDefaultFramebuffer = false;
    rhi::Extent2D surfaceExtent{0, 0};
    rhi::Rect2D renderArea{0, 0, 0, 0};
    bool usesStencil = false;
    bool isEmptyClearOnly = false;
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
    // Ordered candidate buffer uploads pre-validated before any device write (RFC-0013 §07).
    // Only ExecuteSegmentedFrame can flush uploads. Render requires deferred submission
    // and caller-confirmed writes. External completed writes belong in the initial tracker.
    Span<const PlannedBufferUpload> plannedUploads{};
    bool autoFlushPlannedUploads = true;
    // Graph compilation toggles (preserving merge-disabled and diagnostic-disabled controls).
    bool enableDeadPassCulling = true;
    bool enablePassMerging = true;
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
    bool generateDiagnosticEdges = false;
#else
    bool generateDiagnosticEdges = true;
#endif
    // Optional non-virtual whole-frame preflight handle (DeviceBase::GetPreflightHandle()).
    // When valid, ExecuteSegmentedFrame validates all segments & planned uploads before any WriteBuffer/Submit.
    rhi::DevicePreflightHandle preflightHandle{};
    // Safe direct FBO 0 output route inputs (RFC-0013 sec.04 / sec.07).
    bool allowDirectDefaultFramebuffer = false;
    bool hasReadback = false;
    bool hasPostProcess = false;
    bool requiresRollbackIsolation = false;
    bool hostBlitActive = false;
    rhi::Extent2D defaultFramebufferExtent{0, 0};
    rhi::u32 surfaceGeneration = 0;
    // Already encoded candidate attachments. Their commands and uploads participate
    // in the same device preflight as the main segments. Only the callback submits
    // them, after preflight and before the first main upload. Views must stay live
    // until ExecuteSegmentedFrame returns.
    Span<const rhi::PlannedSegmentDesc> prefixSegments{};
    Span<const rhi::PlannedUploadDesc> prefixUploads{};
    Span<const rhi::TextureHandle> prefixColors{};
    Result<void> (*submitPrefix)(void*) noexcept = nullptr;
    void* prefixContext = nullptr;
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
    [[nodiscard]] virtual PassFlags Flags(const RenderContext& context) const {
        (void)context;
        return PassFlags::None;
    }
    [[nodiscard]] virtual bool DescribeRenderPass(const RenderContext& context,
                                                  RenderPassAttachmentDesc& outDesc) const {
        (void)context;
        (void)outDesc;
        return false;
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
    bool isTransient = false;
    rhi::u64 estimatedBytes = 0;
    rhi::u64 contentVersion = 0;
};

struct CompiledPassInfo {
    IRenderPass* pass = nullptr;
    PassSlot slot = PassSlot::PreWorld2D;
    u64 registrationSequence = 0;
    u32 usageStart = 0;
    u32 usageCount = 0;
    u32 barrierStart = 0;
    u32 barrierCount = 0;
    PassFlags flags = PassFlags::None;
    u32 physicalPassIndex = 0;
    u32 segmentIndex = 0;
    bool culled = false;
    bool graphOwnedRenderPass = false;
    PassMergeCutReason cutReasonFromPrevious = PassMergeCutReason::FirstPass;
};

struct PhysicalPassInfo {
    u32 firstLogicalPass = 0;
    u32 logicalPassCount = 0;
    u32 segmentIndex = 0;
    bool graphOwnedRenderPass = false;
    bool targetsDefaultFramebuffer = false;
    rhi::RenderPassColorAttachment colorAttachments[rhi::kMaxRenderPassColorAttachments]{};
    u32 colorAttachmentCount = 0;
    bool hasDepthStencil = false;
    rhi::RenderPassDepthStencilAttachment depthStencil{};
    u32 barrierStart = 0;
    u32 barrierCount = 0;
    PassMergeCutReason cutReasonFromPrevious = PassMergeCutReason::FirstPass;
};

struct FramePlanStats {
    rhi::u32 frameIndex = 0;
    rhi::u32 deviceEpoch = 0;
    u32 enabledPassCount = 0;
    u32 livePassCount = 0;
    u32 culledPassCount = 0;
    u32 physicalPassCount = 0;
    u32 mergedPassCount = 0;
    u32 declaredUseCount = 0;
    u32 edgeCount = 0;
    u32 rawBarrierCount = 0;
    u32 barrierCount = 0;
    u32 resourceCount = 0;
    u32 plannedUploadCount = 0;
    u32 skippedPlannedUploadCount = 0;
    rhi::u64 offscreenTexturePeakBytes = 0;
    rhi::u64 compileDurationNs = 0;
    bool compileDurationAvailable = false;
    bool diagnosticEdgesGenerated = false;
    bool cacheHit = false;
    PlanInvalidationReason invalidationReasons = PlanInvalidationReason::None;
    OutputTargetRoute outputRoute = OutputTargetRoute::ManagedOffscreenTarget;
    DirectOutputBlocker directOutputBlockers = DirectOutputBlocker::None;
    rhi::u64 cacheHitCount = 0;
    rhi::u64 cacheMissCount = 0;
    rhi::u64 recompileCount = 0;
    rhi::SubmissionToken lastSubmittedToken{};
};

inline constexpr u32 kPassMergeCutReasonCount = 16u;
static_assert(static_cast<u32>(PassMergeCutReason::PartialViewportClear) + 1u == kPassMergeCutReasonCount,
              "kPassMergeCutReasonCount must match PassMergeCutReason enumerator count");

// Per-logical-pass execution diagnostic entry populated during compile/execute
// with zero per-frame heap allocations.
struct RenderGraphPassTimingEntry {
    u32 passIndex = 0;
    PassSlot slot = PassSlot::PreWorld2D;
    u32 mergedPhysicalPassIndex = rhi::kInvalidIndex32;
    bool culled = false;
    PassMergeCutReason mergeCutReason = PassMergeCutReason::None;
    rhi::u64 lastCpuDurationUs = 0;
    u32 drawItemCount = 0;
};
static_assert(std::is_trivially_copyable_v<RenderGraphPassTimingEntry> &&
                      std::is_standard_layout_v<RenderGraphPassTimingEntry>,
              "RenderGraphPassTimingEntry must remain trivially copyable and standard layout");

// Frame-level transient attachment peak & merge/cut breakdown report.
struct RenderGraphTransientPeakReport {
    u32 livePassCount = 0;
    u32 culledPassCount = 0;
    u32 physicalPassCount = 0;
    u32 mergedPassCount = 0;
    u32 peakTransientAttachments = 0;
    rhi::u64 peakTransientBytes = 0;
    rhi::u64 compiledPlanEpoch = 0;
    rhi::u64 recompileCount = 0;
    PlanInvalidationReason lastInvalidationReason = PlanInvalidationReason::None;
    u32 cutReasonCounts[kPassMergeCutReasonCount]{};
};
static_assert(std::is_trivially_copyable_v<RenderGraphTransientPeakReport> &&
                      std::is_standard_layout_v<RenderGraphTransientPeakReport>,
              "RenderGraphTransientPeakReport must remain trivially copyable and standard layout");

// Zero-STL deterministic execution diagnostic snapshot returned by QueryExecutionDiagnostics().
struct RenderGraphExecutionDiagnostics {
    Span<const RenderGraphPassTimingEntry> passTimings{};
    RenderGraphTransientPeakReport transientPeak{};
    rhi::u64 deviceEpochRecoveryCount = 0;
    rhi::u64 activeDeviceEpoch = 0;
    bool valid = false;
};
static_assert(std::is_standard_layout_v<RenderGraphExecutionDiagnostics>,
              "RenderGraphExecutionDiagnostics must remain standard layout");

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
    u32 succeededPlannedUploads = 0;
    u32 failedPlannedUploadIndex = UINT32_MAX;
    rhi::SubmissionToken lastValidPrefixToken{};
    bool allSucceeded = false;
    bool presented = false;
    bool partialExecutionSuspected = false;
};

// Ordered PassSlot RenderGraph scheduler.
// 1. Freezes enabled passes in (PassSlot, registrationSequence) order, validates planned
//    write ranges (rejecting empty/OOB/overflow writes before any device write), and
//    collects DescribeUses exactly once per enabled pass.
// 2. Validates mandatory intra-pass conflicts/aliases on ALL enabled passes, then culls
//    provably dead transient-only branches (never culling side-effect outputs), tracks
//    first/last lifetimes, conditionally merges compatible AllowPassMerge raster passes
//    (preserving empty-frame clear and merge-disabled control), and compiles barriers.
// 3. Generates full RAW/WAR/WAW diagnostic edges on demand via generateDiagnosticEdges
//    or BuildDiagnosticEdges(), guaranteeing identical rejection when disabled.
// 4. Reuses structural plan on cache hit with zero steady-state allocations while ALWAYS
//    re-verifying live handle epochs/generations, actual bindings, and initial tracker state.
// 5. Updates committed content versions ONLY on successful submit prefix and invalidates
//    partially executed targets on segmented failure.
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

    // Generates full RAW/WAR/WAW diagnostic edges on demand for the last compiled frame plan.
    [[nodiscard]] Result<void> BuildDiagnosticEdges() noexcept;
    void InvalidatePlanCache() noexcept;

    // Invalidates cached compiled plans (PlanInvalidationReason::DeviceEpochChanged),
    // releases stale transient attachment & tracker refs cleanly (0 leaks), increments
    // the recovery counter, and guarantees deterministic recompile on the next frame.
    [[nodiscard]] Result<void> RecoverFromDeviceEpochReset(u64 newDeviceEpoch) noexcept;

    // Returns deterministic execution diagnostic snapshot populated during compile/execute
    // with zero per-frame heap allocations.
    [[nodiscard]] RenderGraphExecutionDiagnostics QueryExecutionDiagnostics() const noexcept;
    [[nodiscard]] rhi::u64 DeviceEpochRecoveryCount() const noexcept { return m_deviceEpochRecoveryCount; }

    // Seed real externally-written byte/region coverage into the internal tracker
    // (auto-registers the handle from device descriptors when not yet tracked).
    [[nodiscard]] Result<void> SeedExternalBufferRange(rhi::IDevice& device, rhi::BufferHandle buffer,
                                                       rhi::u64 offset, rhi::u64 sizeBytes,
                                                       bool commitImmediately = true) noexcept;
    [[nodiscard]] Result<void> SeedExternalTextureRegion(rhi::IDevice& device, rhi::TextureHandle texture,
                                                         rhi::u32 mipLevel, rhi::u32 arrayLayer,
                                                         rhi::TextureAspect aspect, rhi::Origin3D origin,
                                                         rhi::Extent3D extent, rhi::ResourceLayout layout,
                                                         bool commitImmediately = true) noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] bool HasPendingSubmission() const noexcept { return m_hasPendingSubmission; }
    [[nodiscard]] size_t PassCount() const noexcept { return m_passes.Size(); }
    [[nodiscard]] IRenderPass* PassAt(size_t index) const noexcept;
    [[nodiscard]] u32 LastExecutedPassCount() const noexcept { return static_cast<u32>(m_lastExecutedSlots.Size()); }
    [[nodiscard]] Span<const PassSlot> LastExecutedSlots() const noexcept { return m_lastExecutedSlots.AsSpan(); }
    [[nodiscard]] StringView LastFailedPassName() const noexcept { return m_lastFailedPassName; }
    [[nodiscard]] const RenderFailureInfo& LastFailure() const noexcept { return m_lastFailure; }
    [[nodiscard]] const FramePlanStats& LastPlanStats() const noexcept { return m_lastPlanStats; }
    [[nodiscard]] const OutputTargetDecision& LastOutputDecision() const noexcept { return m_lastOutputDecision; }
    [[nodiscard]] Span<const CompiledPassInfo> CompiledPasses() const noexcept { return m_cachedPasses.AsSpan(); }
    [[nodiscard]] Span<const PhysicalPassInfo> CompiledPhysicalPasses() const noexcept {
        return m_compiledPhysicalPasses.AsSpan();
    }
    [[nodiscard]] Span<const PassDependencyEdge> CompiledEdges() const noexcept { return m_cachedEdges.AsSpan(); }
    [[nodiscard]] Span<const ResourceLifetimeEntry> CompiledLifetimes() const noexcept {
        return m_cachedLifetimes.AsSpan();
    }
    [[nodiscard]] Span<const rhi::Barrier> CompiledBarriers() const noexcept { return m_compiledBarriers.AsSpan(); }
    [[nodiscard]] rhi::u64 ContentVersion(rhi::ResourceKind kind, rhi::u64 handle) const noexcept;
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

    struct FrozenUploadEntry {
        rhi::BufferHandle buffer{};
        rhi::u64 offset = 0;
        rhi::u64 sizeBytes = 0;
        u32 segmentIndex = 0;
        u32 beforePassIndex = 0;
        bool exclusiveToPass = false;
        bool dynamicSize = false;
        bool live = true;
    };

    struct FrozenPassAttachEntry {
        bool hasDesc = false;
        RenderPassAttachmentDesc desc{};
        rhi::u64 colorTextures[rhi::kMaxRenderPassColorAttachments]{};
        rhi::SubresourceRange colorRanges[rhi::kMaxRenderPassColorAttachments]{};
        rhi::Extent3D colorExtents[rhi::kMaxRenderPassColorAttachments]{};
        rhi::Format colorFormats[rhi::kMaxRenderPassColorAttachments]{};
        rhi::u32 colorSamples[rhi::kMaxRenderPassColorAttachments]{};
        rhi::u64 depthTexture = 0;
        rhi::SubresourceRange depthRange{};
        rhi::Format depthFormat = rhi::Format::Undefined;
        rhi::u32 depthSamples = 1;
    };

    struct ResourceVersionEntry {
        rhi::ResourceKind kind = rhi::ResourceKind::Texture;
        rhi::u64 handle = 0;
        rhi::u64 committedVersion = 0;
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
        u32 safeLeftBits = 0;
        u32 safeTopBits = 0;
        u32 safeRightBits = 0;
        u32 safeBottomBits = 0;
        bool enabled = true;

        [[nodiscard]] bool operator==(const ViewportSnapshot& other) const noexcept {
            return present == other.present && refWidth == other.refWidth && refHeight == other.refHeight &&
                   x == other.x && y == other.y && width == other.width && height == other.height &&
                   targetExtent.width == other.targetExtent.width &&
                   targetExtent.height == other.targetExtent.height && scaleBits == other.scaleBits &&
                   safeLeftBits == other.safeLeftBits && safeTopBits == other.safeTopBits &&
                   safeRightBits == other.safeRightBits && safeBottomBits == other.safeBottomBits &&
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
                                                       Span<const FrameSegmentSpec> segments,
                                                       ViewportSnapshot& outViewport,
                                                       OutputTargetDecision& outOutputDecision,
                                                       u32& outFailedPassOrdinal, IRenderPass*& outFailedPass,
                                                       rhi::ResourceKind& outFailedKind,
                                                       rhi::u64& outFailedHandle) noexcept;
    [[nodiscard]] Result<void> ValidateIntraPassConflicts(u32& outFailedPassOrdinal, IRenderPass*& outFailedPass,
                                                          rhi::ResourceKind& outFailedKind,
                                                          rhi::u64& outFailedHandle) const noexcept;
    [[nodiscard]] PlanInvalidationReason ClassifyCacheInvalidation(const RenderContext& context,
                                                                   const ViewportSnapshot& viewport) const noexcept;
    [[nodiscard]] Result<void> CompileCullingAndLifetimes(const RenderContext& context,
                                                          u32& outLivePassCount, u32& outCulledPassCount,
                                                          u32& outSkippedUploadCount,
                                                          rhi::u64& outOffscreenPeakBytes,
                                                          u32& outPeakTransientAttachments,
                                                          rhi::u64& outPeakTransientBytes) noexcept;
    [[nodiscard]] Result<void> MaterializeDiagnosticEdges(const rhi::detail::PodVec<CompiledPassInfo>& passes,
                                                          const rhi::detail::PodVec<FrozenUseEntry>& uses,
                                                          rhi::detail::PodVec<PassDependencyEdge>& outEdges) noexcept;
    [[nodiscard]] Result<void> CompileTrackersAndBarriers(const RenderContext& context,
                                                          rhi::ResourceStateTracker& tracker,
                                                          u32& outRawBarrierCount,
                                                          u32& outFailedPassOrdinal, IRenderPass*& outFailedPass,
                                                          rhi::ResourceKind& outFailedKind,
                                                          rhi::u64& outFailedHandle) noexcept;
    [[nodiscard]] Result<void> BuildPhysicalPasses(const RenderContext& context,
                                                   u32& outMergedPassCount) noexcept;
    [[nodiscard]] Result<void> CompileFrame(const RenderContext& context, rhi::ResourceStateTracker& tracker,
                                            Span<const FrameSegmentSpec> segments) noexcept;
    [[nodiscard]] Result<void> RecordPassRange(RenderContext& context, rhi::ResourceStateTracker& tracker,
                                               u32 firstPassIndex, u32 passCount) noexcept;
    struct ActiveBindGroupState {
        rhi::BindGroupHandle groups[rhi::kEncoderMaxBindGroups]{};
        bool valid[rhi::kEncoderMaxBindGroups]{};
        rhi::u64 dynamicOffsets[rhi::kEncoderMaxBindGroups][rhi::kMaxDynamicOffsets]{};
        rhi::u32 dynamicOffsetCount[rhi::kEncoderMaxBindGroups]{};
    };

    [[nodiscard]] Result<void> VerifyPassEncodedAccesses(const RenderContext& context, u32 passIndex,
                                                         size_t usageStart, size_t streamByteStart,
                                                         bool graphOwnedRenderPass,
                                                         ActiveBindGroupState& activeBindGroups,
                                                         u32& outDrawItemCount,
                                                         rhi::ResourceKind& outFailedKind,
                                                         rhi::u64& outFailedHandle) const noexcept;
    [[nodiscard]] bool EnsureResourceRegistered(const RenderContext& context, rhi::ResourceStateTracker& tracker,
                                                const FrozenUseEntry& entry) noexcept;
    void InvalidateTargetsInTracker(rhi::ResourceStateTracker& tracker,
                                    const rhi::CommandBuffer& failedCommandBuffer) noexcept;
    void AdvanceCommittedContentVersion(rhi::ResourceKind kind, rhi::u64 handle) noexcept;
    void CommitContentVersionsForPassRange(u32 firstPassIndex, u32 passCount) noexcept;
    void CommitContentVersionsForUploads(u32 uploadCount) noexcept;

    AllocatorContext m_allocator{};
    rhi::detail::PodVec<PassEntry> m_passes;
    rhi::detail::PodVec<PassSlot> m_lastExecutedSlots;
    rhi::ResourceStateTracker m_tracker;

    // Pre-reserved per-frame compilation scratch arrays (reused across frames -> 0 steady-state allocs).
    rhi::detail::PodVec<CompiledPassInfo> m_scratchPasses;
    PassUsageList m_scratchPassUses;
    rhi::detail::PodVec<FrozenUseEntry> m_scratchUses;
    rhi::detail::PodVec<FrozenUploadEntry> m_scratchUploads;
    rhi::detail::PodVec<FrozenPassAttachEntry> m_scratchAttachments;
    rhi::detail::PodVec<PassDependencyEdge> m_scratchEdges;
    rhi::detail::PodVec<ResourceLifetimeEntry> m_scratchLifetimes;
    rhi::detail::PodVec<rhi::Barrier> m_scratchMergedBarriers;
    rhi::detail::PodVec<rhi::Barrier> m_compiledBarriers;
    rhi::detail::PodVec<rhi::Barrier> m_physicalBarriers;
    rhi::detail::PodVec<PhysicalPassInfo> m_compiledPhysicalPasses;
    rhi::detail::PodVec<uint8_t> m_scratchLiveMask;
    rhi::detail::PodVec<rhi::PlannedSegmentDesc> m_scratchPreflightSegments;
    rhi::detail::PodVec<rhi::PlannedUploadDesc> m_scratchPreflightUploads;
    rhi::detail::PodVec<ResourceVersionEntry> m_committedVersions;
    rhi::detail::PodVec<RenderGraphPassTimingEntry> m_passTimings;

    // Cached structural plan (pass order, frozen declarations, culling, lifetimes, optional edges).
    rhi::detail::PodVec<CompiledPassInfo> m_cachedPasses;
    rhi::detail::PodVec<FrozenUseEntry> m_cachedUses;
    rhi::detail::PodVec<FrozenUploadEntry> m_cachedUploads;
    rhi::detail::PodVec<FrozenPassAttachEntry> m_cachedAttachments;
    rhi::detail::PodVec<PassDependencyEdge> m_cachedEdges;
    rhi::detail::PodVec<ResourceLifetimeEntry> m_cachedLifetimes;
    ViewportSnapshot m_cachedViewport{};
    rhi::TextureViewHandle m_cachedSceneColorView{};
    rhi::TextureViewHandle m_cachedSceneDepthView{};
    rhi::TextureViewHandle m_cachedSwapchainView{};
    rhi::u32 m_cachedDeviceEpoch = 0;
    rhi::u32 m_cachedResourceVersionHint = 0;
    rhi::u64 m_cachedRegistrationRevision = 0;
    rhi::u64 m_cachedOffscreenPeakBytes = 0;
    u32 m_cachedPeakTransientAttachments = 0;
    rhi::u64 m_cachedPeakTransientBytes = 0;
    u32 m_cachedLivePassCount = 0;
    u32 m_cachedCulledPassCount = 0;
    u32 m_cachedSkippedUploadCount = 0;
    bool m_cachedEnableDeadPassCulling = true;
    bool m_cachedEnablePassMerging = true;
    bool m_cachedGenerateDiagnosticEdges = false;
    bool m_cachedAllowDirectDefaultFramebuffer = false;
    bool m_cachedHasReadback = false;
    bool m_cachedHasPostProcess = false;
    bool m_cachedRequiresRollbackIsolation = false;
    bool m_cachedHostBlitActive = false;
    rhi::Extent2D m_cachedDefaultFramebufferExtent{0, 0};
    rhi::u32 m_cachedSurfaceGeneration = 0;
    bool m_hasValidCachedPlan = false;
    bool m_diagnosticEdgesValid = false;
    bool m_lastCompileFailed = false;
    bool m_pendingDeviceEpochReset = false;

    rhi::u64 m_registrationRevision = 0;
    rhi::u32 m_renderCount = 0;
    rhi::u32 m_abortedCount = 0;
    rhi::u64 m_nextSequence = 0;
    rhi::u64 m_scopeCounter = 0;
    rhi::u64 m_cacheHitCount = 0;
    rhi::u64 m_cacheMissCount = 0;
    rhi::u64 m_recompileCount = 0;
    rhi::u64 m_deviceEpochRecoveryCount = 0;
    rhi::u64 m_activeDeviceEpoch = 0;

    bool m_hasPendingSubmission = false;
    rhi::ResourceStateTracker* m_pendingTracker = nullptr;

    StringView m_lastFailedPassName{};
    RenderFailureInfo m_lastFailure{};
    FramePlanStats m_lastPlanStats{};
    RenderGraphTransientPeakReport m_lastTransientPeakReport{};
    OutputTargetDecision m_lastOutputDecision{};
    bool m_hasExecutionDiagnostics = false;
    bool m_initialized = false;
};

} // namespace nova::render
