#pragma once

#include <stddef.h>
#include <stdint.h>
#include <limits>

#include "diag_profile.hpp"
#include "math/rect2.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "telemetry.hpp"
#include "text/string_view.hpp"

namespace nova::diag {

// Separated telemetry collection profiles (docs/engineering/VFX_ACCEPTANCE.md §2,
// docs/architecture/presentation/quality.md §3.2).
// - DevelopmentCorrectness: command/binding capture, test readback, fault injection, capability masking.
// - DevelopmentCost: bounded sampling without fault injection, frame grab, per-particle trace, or test readback.
// - Shipping: low-cost bounded counters only; heavy trace / fault injection / readback compile-time or policy stripped.
enum class TelemetryMode : uint8_t {
    DevelopmentCorrectness = 0,
    DevelopmentCost = 1,
    Shipping = 2,
};

[[nodiscard]] constexpr const char* TelemetryModeName(TelemetryMode mode) noexcept {
    switch (mode) {
        case TelemetryMode::DevelopmentCorrectness:
            return "DevelopmentCorrectness";
        case TelemetryMode::DevelopmentCost:
            return "DevelopmentCost";
        case TelemetryMode::Shipping:
            return "Shipping";
    }
    return "Unknown";
}

struct TelemetryModeCapabilities {
    bool allowCommandCapture = false;
    bool allowTestReadback = false;
    bool allowFaultInjection = false;
    bool allowCapabilityMasking = false;
    bool allowPerParticleTrace = false;
    bool allowBoundedCostSampling = false;
    bool allowHeavyTrace = false;
    bool allowLowCostCounters = true;
};

[[nodiscard]] constexpr bool IsValidTelemetryMode(TelemetryMode mode) noexcept {
    return mode == TelemetryMode::DevelopmentCorrectness || mode == TelemetryMode::DevelopmentCost ||
           mode == TelemetryMode::Shipping;
}

[[nodiscard]] constexpr bool IsTelemetryModeAllowedInCurrentBuild(TelemetryMode mode) noexcept {
#if NOVA_DIAG_IS_SHIPPING
    return mode == TelemetryMode::Shipping;
#else
    return IsValidTelemetryMode(mode);
#endif
}

[[nodiscard]] constexpr TelemetryMode EffectiveTelemetryMode(TelemetryMode requested) noexcept {
#if NOVA_DIAG_IS_SHIPPING
    (void)requested;
    return TelemetryMode::Shipping;
#else
    return IsValidTelemetryMode(requested) ? requested : TelemetryMode::DevelopmentCost;
#endif
}

[[nodiscard]] constexpr TelemetryModeCapabilities CapabilitiesForTelemetryMode(TelemetryMode mode) noexcept {
    TelemetryModeCapabilities caps{};
    caps.allowLowCostCounters = true;
#if NOVA_DIAG_IS_SHIPPING
    (void)mode;
    return caps;
#else
    if (mode == TelemetryMode::DevelopmentCorrectness) {
        caps.allowCommandCapture = true;
        caps.allowTestReadback = true;
        caps.allowFaultInjection = true;
        caps.allowCapabilityMasking = true;
        caps.allowPerParticleTrace = true;
        caps.allowBoundedCostSampling = true;
        caps.allowHeavyTrace = (NOVA_DIAG_ENABLE_HEAVY_TRACE != 0);
        return caps;
    }
    if (mode == TelemetryMode::DevelopmentCost) {
        caps.allowBoundedCostSampling = true;
        caps.allowHeavyTrace = (NOVA_DIAG_ENABLE_HEAVY_TRACE != 0);
        return caps;
    }
    return caps;
#endif
}

// Per-target clipped axis-aligned quad area estimator (quality.md §3.2, §4.1; VFX_ACCEPTANCE.md §4 Exp C).
// Overlapping quads are accumulated additively; rotated/masked/transparent quads may overestimate true fragments.
struct TargetOverdrawSummary {
    uint32_t targetId = 0u;
    uint32_t widthPx = 0u;
    uint32_t heightPx = 0u;
    double clippedAreaPx = 0.0;
    uint64_t quadCount = 0u;
    uint64_t culledQuadCount = 0u;
    uint64_t unestimableCount = 0u;
    bool active = false;

    [[nodiscard]] MetricValue OverdrawRatio() const noexcept {
        if (!active || widthPx == 0u || heightPx == 0u) {
            return MetricValue::Unavailable(UnavailableReason::MissingMetric, 0u);
        }
        const double maxFinite = std::numeric_limits<double>::max();
        if (!(clippedAreaPx >= 0.0) || !(clippedAreaPx <= maxFinite)) {
            return MetricValue::Unavailable(UnavailableReason::MissingMetric, 0u);
        }
        const double targetAreaPx = static_cast<double>(widthPx) * static_cast<double>(heightPx);
        if (!(targetAreaPx > 0.0) || !(targetAreaPx <= maxFinite)) {
            return MetricValue::Unavailable(UnavailableReason::MissingMetric, 0u);
        }
        const double ratio = clippedAreaPx / targetAreaPx;
        if (!(ratio >= 0.0) || !(ratio <= maxFinite)) {
            return MetricValue::Unavailable(UnavailableReason::MissingMetric, 0u);
        }
        return MetricValue::Available((ratio == 0.0) ? 0.0 : ratio, quadCount);
    }
};

struct PresentationObservationCounters {
    uint64_t unestimableQuadCount = 0u;
    uint64_t skeletonEvalCount = 0u;
    uint64_t geometryRebuildCount = 0u;
    uint64_t targetBytes = 0u;
    uint64_t pendingReleaseLeases = 0u;
};

class OverdrawAreaEstimator {
public:
    static constexpr size_t kMaxTrackedTargets = 8u;

    OverdrawAreaEstimator() noexcept = default;

    void Reset() noexcept;
    void BeginFrame() noexcept;

    [[nodiscard]] ErrorCode RegisterTarget(uint32_t targetId, uint32_t widthPx, uint32_t heightPx) noexcept;
    [[nodiscard]] ErrorCode AccumulateQuad(uint32_t targetId, const Rect2& quadBoundsPx) noexcept;
    void RecordUnestimable(uint32_t targetId) noexcept;

    [[nodiscard]] const TargetOverdrawSummary* FindTarget(uint32_t targetId) const noexcept;
    [[nodiscard]] size_t TargetCount() const noexcept { return m_targetCount; }
    [[nodiscard]] const TargetOverdrawSummary* TargetAt(size_t index) const noexcept {
        return index < m_targetCount ? &m_targets[index] : nullptr;
    }
    [[nodiscard]] uint64_t TotalUnestimableCount() const noexcept { return m_totalUnestimableCount; }

private:
    TargetOverdrawSummary* FindTargetMutable(uint32_t targetId) noexcept;

    FixedArray<TargetOverdrawSummary, kMaxTrackedTargets> m_targets{};
    size_t m_targetCount = 0u;
    uint64_t m_totalUnestimableCount = 0u;
};

// Presentation batch-break reasons (quality.md §3.2; aligns with Renderer2D BatchBreakReason + presentation extensions).
// FirstBatch is tracked separately from actual draw-order state breaks.
enum class PresentationBreakReason : uint8_t {
    None = 0,
    FirstBatch,
    RenderTarget,
    Pipeline,
    Shader,
    Material,
    ParamPage,
    BlendMode,
    Clip,
    Mask,
    VertexLayout,
    Texture,
    TextureSlotsFull,
    VertexCapacity,
    IndexCapacity,
    UploadChunk,
    Count,
};

[[nodiscard]] constexpr const char* PresentationBreakReasonName(PresentationBreakReason reason) noexcept {
    switch (reason) {
        case PresentationBreakReason::None:
            return "None";
        case PresentationBreakReason::FirstBatch:
            return "FirstBatch";
        case PresentationBreakReason::RenderTarget:
            return "RenderTarget";
        case PresentationBreakReason::Pipeline:
            return "Pipeline";
        case PresentationBreakReason::Shader:
            return "Shader";
        case PresentationBreakReason::Material:
            return "Material";
        case PresentationBreakReason::ParamPage:
            return "ParamPage";
        case PresentationBreakReason::BlendMode:
            return "BlendMode";
        case PresentationBreakReason::Clip:
            return "Clip";
        case PresentationBreakReason::Mask:
            return "Mask";
        case PresentationBreakReason::VertexLayout:
            return "VertexLayout";
        case PresentationBreakReason::Texture:
            return "Texture";
        case PresentationBreakReason::TextureSlotsFull:
            return "TextureSlotsFull";
        case PresentationBreakReason::VertexCapacity:
            return "VertexCapacity";
        case PresentationBreakReason::IndexCapacity:
            return "IndexCapacity";
        case PresentationBreakReason::UploadChunk:
            return "UploadChunk";
        case PresentationBreakReason::Count:
            return "Count";
    }
    return "Unknown";
}

[[nodiscard]] constexpr uint32_t PresentationBreakBit(PresentationBreakReason reason) noexcept {
    return (static_cast<uint32_t>(reason) < 32u) ? (1u << static_cast<uint32_t>(reason)) : 0u;
}

enum class PresentationStageKind : uint8_t {
    Extract = 0,
    Sort = 1,
    Plan = 2,
    Fill = 3,
    EncodeUpload = 4,
    Gpu = 5,
    PresentInterval = 6,
    Count = 7,
};

struct FirstBreakRecord {
    bool hasBreak = false;
    uint32_t batchIndex = 0u;
    uint32_t sortedItemIndex = 0u;
    PresentationBreakReason primaryReason = PresentationBreakReason::None;
    uint32_t stateDiffMask = 0u;
};

struct PresentationStageTimings {
    MetricValue extractMs = MetricValue::Unavailable(UnavailableReason::NoSamples, 0u);
    MetricValue sortMs = MetricValue::Unavailable(UnavailableReason::NoSamples, 0u);
    MetricValue planMs = MetricValue::Unavailable(UnavailableReason::NoSamples, 0u);
    MetricValue fillMs = MetricValue::Unavailable(UnavailableReason::NoSamples, 0u);
    MetricValue encodeUploadMs = MetricValue::Unavailable(UnavailableReason::NoSamples, 0u);
    MetricValue gpuMs = MetricValue::Unavailable(UnavailableReason::NoSamples, 0u);
    MetricValue presentIntervalMs = MetricValue::Unavailable(UnavailableReason::NoSamples, 0u);
};

class PresentationBatchBreakTracker {
public:
    static constexpr size_t kReasonCount = static_cast<size_t>(PresentationBreakReason::Count);

    PresentationBatchBreakTracker() noexcept = default;

    void Reset() noexcept;
    void RecordBatchBreak(uint32_t batchIndex, uint32_t sortedItemIndex, PresentationBreakReason primaryReason,
                          uint32_t stateDiffMask = 0u) noexcept;
    void SetDrawCounts(uint32_t plannedDrawCalls, uint32_t rhiSubmittedDrawCalls) noexcept;
    void SetGeometryTotals(uint32_t instanceCount, uint32_t vertexCount, uint32_t indexCount, uint64_t uploadBytes,
                           uint64_t cpuCopyBytes) noexcept;
    void SetStageTiming(PresentationStageKind stage, const MetricValue& durationMs) noexcept;
    void MarkStageUnavailable(PresentationStageKind stage, UnavailableReason reason) noexcept;

    [[nodiscard]] uint32_t BreakCount(PresentationBreakReason reason) const noexcept;
    [[nodiscard]] uint32_t FirstBatchCount() const noexcept { return BreakCount(PresentationBreakReason::FirstBatch); }
    [[nodiscard]] uint32_t TotalBreaksExcludingFirst() const noexcept;
    [[nodiscard]] const FirstBreakRecord& FirstBatchRecord() const noexcept { return m_firstBatchRecord; }
    [[nodiscard]] const FirstBreakRecord& FirstNonTrivialBreak() const noexcept { return m_firstBreak; }
    [[nodiscard]] FirstBreakRecord FirstBreakForReason(PresentationBreakReason reason) const noexcept;
    [[nodiscard]] const FixedArray<uint32_t, kReasonCount>& Histogram() const noexcept { return m_histogram; }

    [[nodiscard]] uint32_t PlannedDrawCalls() const noexcept { return m_plannedDrawCalls; }
    [[nodiscard]] uint32_t RhiSubmittedDrawCalls() const noexcept { return m_rhiSubmittedDrawCalls; }
    [[nodiscard]] uint32_t InstanceCount() const noexcept { return m_instanceCount; }
    [[nodiscard]] uint32_t VertexCount() const noexcept { return m_vertexCount; }
    [[nodiscard]] uint32_t IndexCount() const noexcept { return m_indexCount; }
    [[nodiscard]] uint64_t UploadBytes() const noexcept { return m_uploadBytes; }
    [[nodiscard]] uint64_t CpuCopyBytes() const noexcept { return m_cpuCopyBytes; }
    [[nodiscard]] const PresentationStageTimings& Timings() const noexcept { return m_timings; }

private:
    MetricValue* MutableStageTiming(PresentationStageKind stage) noexcept;

    FixedArray<uint32_t, kReasonCount> m_histogram{};
    FixedArray<FirstBreakRecord, kReasonCount> m_firstBreakByReason{};
    FirstBreakRecord m_firstBatchRecord{};
    FirstBreakRecord m_firstBreak{};
    uint32_t m_plannedDrawCalls = 0u;
    uint32_t m_rhiSubmittedDrawCalls = 0u;
    uint32_t m_instanceCount = 0u;
    uint32_t m_vertexCount = 0u;
    uint32_t m_indexCount = 0u;
    uint64_t m_uploadBytes = 0u;
    uint64_t m_cpuCopyBytes = 0u;
    PresentationStageTimings m_timings{};
};

// Requested vs actual VFX execution path & candidate rejection counters
// (specs/vfx-plan.md P22, docs/engineering/VFX_ACCEPTANCE.md §3 & §4).
enum class VfxExecRequestMode : uint8_t {
    Auto = 0,
    CpuOnly = 1,
    ForceGpu = 2,
};

enum class VfxExecPath : uint8_t {
    None = 0,
    Cpu = 1,
    VertexAnalytic = 2,
    ComputeDirect = 3,
    ComputeIndirect = 4,
};

[[nodiscard]] constexpr bool IsGpuVfxExecPath(VfxExecPath path) noexcept {
    return path == VfxExecPath::VertexAnalytic || path == VfxExecPath::ComputeDirect ||
           path == VfxExecPath::ComputeIndirect;
}

[[nodiscard]] constexpr const char* VfxExecPathName(VfxExecPath path) noexcept {
    switch (path) {
        case VfxExecPath::None:
            return "None";
        case VfxExecPath::Cpu:
            return "Cpu";
        case VfxExecPath::VertexAnalytic:
            return "VertexAnalytic";
        case VfxExecPath::ComputeDirect:
            return "ComputeDirect";
        case VfxExecPath::ComputeIndirect:
            return "ComputeIndirect";
    }
    return "Unknown";
}

enum class VfxRejectReason : uint8_t {
    None = 0,
    MissingComputeSupport,
    MissingVertexTextureFetch,
    MissingShaderVariant,
    MissingEventQueue,
    CrossBackendDependency,
    BudgetExceeded,
    CapabilityMasked,
    DeviceLost,
    ForceGpuUnsatisfied,
    NoEquivalentFallback,
    PoolCapacityExceeded,
    Count,
};

[[nodiscard]] constexpr uint32_t VfxRejectBit(VfxRejectReason reason) noexcept {
    return (static_cast<uint32_t>(reason) < 32u) ? (1u << static_cast<uint32_t>(reason)) : 0u;
}

struct VfxGroupDiagnostics {
    uint32_t dependencyGroupId = 0u;
    VfxExecRequestMode requestedMode = VfxExecRequestMode::Auto;
    VfxExecPath requestedPath = VfxExecPath::Cpu;
    VfxExecPath actualPath = VfxExecPath::None;
    uint32_t rejectReasonMask = 0u;
    VfxRejectReason primaryRejectReason = VfxRejectReason::None;
    bool fallbackApplied = false;
    bool candidateRejected = false;

    // VfxStepCostStats + analytic/compute upload & empty-draw visibility metrics.
    uint32_t slotsScanned = 0u;
    uint64_t particlesStepped = 0u;
    uint64_t trailPointsStepped = 0u;
    uint64_t spawnRequests = 0u;
    uint64_t spawnInitialized = 0u;
    uint64_t spawnDropped = 0u;
    uint64_t activeColumnBytes = 0u;
    uint64_t activeTrailBytes = 0u;
    uint64_t birthUploadBytes = 0u;
    uint64_t paramUploadBytes = 0u;
    uint64_t residentStateBytes = 0u;
    uint32_t visibleParticles = 0u;
    uint32_t directDrawCapacity = 0u;
    uint32_t emptyDrawInstances = 0u;
};

class VfxPathTracker {
public:
    static constexpr size_t kMaxGroups = 64u;
    static constexpr size_t kRejectReasonCount = static_cast<size_t>(VfxRejectReason::Count);

    VfxPathTracker() noexcept = default;

    void Reset() noexcept;
    [[nodiscard]] ErrorCode RecordGroup(const VfxGroupDiagnostics& record) noexcept;
    [[nodiscard]] const VfxGroupDiagnostics* FindGroup(uint32_t dependencyGroupId) const noexcept;
    [[nodiscard]] size_t GroupCount() const noexcept { return m_groupCount; }
    [[nodiscard]] const VfxGroupDiagnostics* GroupAt(size_t index) const noexcept {
        return index < m_groupCount ? &m_groups[index] : nullptr;
    }

    [[nodiscard]] uint64_t RejectionCount(VfxRejectReason reason) const noexcept;
    [[nodiscard]] uint64_t TotalRejectedCandidates() const noexcept { return m_totalRejectedCandidates; }
    [[nodiscard]] uint32_t RequestedGpuGroupCount() const noexcept;
    [[nodiscard]] uint32_t ActualGpuGroupCount() const noexcept;
    [[nodiscard]] uint32_t ActualCpuGroupCount() const noexcept;
    [[nodiscard]] uint32_t FallbackGroupCount() const noexcept;
    // Returns true ONLY if at least one active non-rejected group exists and EVERY active group executes on GPU.
    // Prevents claiming an entire multi-group effect runs on GPU when one group fell back to CPU.
    [[nodiscard]] bool AreAllActiveGroupsOnGpu() const noexcept;

    [[nodiscard]] uint64_t TotalSlotsScanned() const noexcept;
    [[nodiscard]] uint64_t TotalSpawnDropped() const noexcept;
    [[nodiscard]] uint64_t TotalBirthUploadBytes() const noexcept;
    [[nodiscard]] uint64_t TotalParamUploadBytes() const noexcept;
    [[nodiscard]] uint64_t TotalResidentStateBytes() const noexcept;
    [[nodiscard]] uint64_t TotalEmptyDrawInstances() const noexcept;

private:
    FixedArray<VfxGroupDiagnostics, kMaxGroups> m_groups{};
    size_t m_groupCount = 0u;
    FixedArray<uint64_t, kRejectReasonCount> m_rejectionHistogram{};
    uint64_t m_totalRejectedCandidates = 0u;
};

// Device-generation-guarded asynchronous GPU timing correlator (quality.md §3.2, diagnostics.md §3.1).
// Bounded 64 pending queries / 64 completed samples / 4 queues.
// - Never fills missing/disjoint/lost/timed-out GPU timing with Available(0).
// - Rejects stale deviceGeneration readbacks so old-generation completions never pollute a new device generation.
// - Separates multi-queue intervals and refuses to sum overlapping concurrent queues as total GPU frame time.
enum class GpuSampleStatus : uint8_t {
    Available = 0,
    UnsupportedBackend = 1,
    GpuDisjoint = 2,
    DeviceLost = 3,
    Timeout = 4,
    StaleDeviceGeneration = 5,
    InvalidPeriod = 6,
};

struct GpuTimingSubmission {
    uint64_t deviceGeneration = 1u;
    uint64_t submissionFrameId = 0u;
    uint32_t queryId = 0u;
    uint32_t queueIndex = 0u;
    StringView passName{};
};

struct GpuTimingReadback {
    uint64_t deviceGeneration = 1u;
    uint32_t queryId = 0u;
    uint64_t readbackFrameId = 0u;
    uint64_t startTicks = 0u;
    uint64_t endTicks = 0u;
    double timestampPeriodNs = 1.0;
    uint64_t tickWrapMask = UINT64_MAX;
    bool timestampSupported = true;
    bool disjoint = false;
    bool deviceLost = false;
};

struct PresentationGpuSample {
    char passName[32]{};
    uint64_t deviceGeneration = 0u;
    uint32_t queryId = 0u;
    uint32_t queueIndex = 0u;
    uint64_t submissionFrameId = 0u;
    uint64_t readbackFrameId = 0u;
    uint64_t readbackLatencyFrames = 0u;
    GpuSampleStatus status = GpuSampleStatus::UnsupportedBackend;
    MetricValue durationMs = MetricValue::Unavailable(UnavailableReason::NoSamples, 0u);
};

struct FrameGpuSummary {
    static constexpr size_t kMaxQueues = 4u;

    uint64_t deviceGeneration = 0u;
    uint64_t submissionFrameId = 0u;
    uint32_t sampleCount = 0u;
    uint32_t activeQueueCount = 0u;
    bool overlappingMultiQueue = false;
    FixedArray<MetricValue, kMaxQueues> perQueueDurationMs{
            MetricValue::Unavailable(UnavailableReason::NoSamples, 0u),
            MetricValue::Unavailable(UnavailableReason::NoSamples, 0u),
            MetricValue::Unavailable(UnavailableReason::NoSamples, 0u),
            MetricValue::Unavailable(UnavailableReason::NoSamples, 0u),
    };
    MetricValue aggregateDurationMs = MetricValue::Unavailable(UnavailableReason::NoSamples, 0u);
};

class GenerationGuardedGpuTimer {
public:
    static constexpr size_t kMaxPendingQueries = 64u;
    static constexpr size_t kMaxCompletedSamples = 64u;
    static constexpr size_t kMaxQueues = 4u;

    GenerationGuardedGpuTimer() noexcept = default;

    void Reset(uint64_t initialDeviceGeneration = 1u) noexcept;
    void OnDeviceGenerationChanged(uint64_t newDeviceGeneration, uint64_t atFrameId) noexcept;

    [[nodiscard]] ErrorCode SubmitQuery(const GpuTimingSubmission& sub) noexcept;
    [[nodiscard]] ErrorCode CompleteReadback(const GpuTimingReadback& rb, PresentationGpuSample& outSample) noexcept;
    uint32_t ExpireTimedOut(uint64_t currentSubmissionFrameId, uint32_t maxAsyncWaitFrames) noexcept;

    [[nodiscard]] FrameGpuSummary QueryFrameSummary(uint64_t submissionFrameId) const noexcept;
    [[nodiscard]] bool FindCompletedSample(uint64_t deviceGeneration, uint64_t submissionFrameId, uint32_t queryId,
                                           PresentationGpuSample& outSample) const noexcept;

    [[nodiscard]] uint64_t CurrentDeviceGeneration() const noexcept { return m_currentDeviceGeneration; }
    [[nodiscard]] size_t PendingCount() const noexcept { return m_pendingCount; }
    [[nodiscard]] uint64_t DroppedQueueFullCount() const noexcept { return m_droppedQueueFull; }
    [[nodiscard]] uint64_t CompletedOverwriteCount() const noexcept { return m_completed.OverwrittenCount(); }
    [[nodiscard]] uint64_t StaleGenerationCount() const noexcept { return m_staleGenerationRejects; }
    [[nodiscard]] uint64_t TimeoutCount() const noexcept { return m_timeoutCount; }
    [[nodiscard]] uint64_t UnsupportedCount() const noexcept { return m_unsupportedCount; }
    [[nodiscard]] uint64_t DisjointCount() const noexcept { return m_disjointCount; }
    [[nodiscard]] uint64_t DeviceLostCount() const noexcept { return m_deviceLostCount; }
    [[nodiscard]] const TelemetryRingBuffer<PresentationGpuSample, kMaxCompletedSamples>& CompletedSamples()
            const noexcept {
        return m_completed;
    }

private:
    struct PendingQuery {
        char passName[32]{};
        uint64_t deviceGeneration = 0u;
        uint64_t submissionFrameId = 0u;
        uint32_t queryId = 0u;
        uint32_t queueIndex = 0u;
        bool active = false;
    };

    uint64_t m_currentDeviceGeneration = 1u;
    PendingQuery m_pending[kMaxPendingQueries]{};
    size_t m_pendingCount = 0u;
    uint64_t m_droppedQueueFull = 0u;
    uint64_t m_staleGenerationRejects = 0u;
    uint64_t m_timeoutCount = 0u;
    uint64_t m_unsupportedCount = 0u;
    uint64_t m_disjointCount = 0u;
    uint64_t m_deviceLostCount = 0u;
    TelemetryRingBuffer<PresentationGpuSample, kMaxCompletedSamples> m_completed{RingOverflowPolicy::OverwriteOldest};
};

// Bounded per-frame presentation telemetry record (quality.md §3.2).
// Fixed-field layout: carries correlation metadata without unbounded per-instance string labels.
struct PresentationFrameTelemetry {
    uint64_t snapshotDigest = 0u;
    uint64_t runId = 0u;
    uint64_t worldGeneration = 0u;
    uint64_t deviceGeneration = 0u;
    uint64_t submissionFrameId = 0u;
    uint64_t inputSeq = 0u;
    uint64_t simStepBegin = 0u;
    uint64_t simStepEnd = 0u;
    uint32_t viewportOrTargetId = 0u;
    uint32_t policyVersion = 0u;
    uint8_t requestedTier = 0u;
    uint8_t actualTier = 0u;
    VfxExecPath simBackend = VfxExecPath::Cpu;
    ErrorCode resultStatus = ErrorCode::Ok;
    TelemetryMode mode = TelemetryMode::DevelopmentCost;
    bool mixedLoad = false;

    // Separate CPU work, CPU wait, GPU execute, present interval, and correctness readback stall.
    MetricValue cpuPrepareMs = MetricValue::Unavailable(UnavailableReason::NoSamples, 0u);
    MetricValue cpuQueueWaitMs = MetricValue::Unavailable(UnavailableReason::NoSamples, 0u);
    MetricValue gpuExecuteMs = MetricValue::Unavailable(UnavailableReason::NoSamples, 0u);
    MetricValue presentIntervalMs = MetricValue::Unavailable(UnavailableReason::NoSamples, 0u);
    MetricValue readbackStallMs = MetricValue::Unavailable(UnavailableReason::NoSamples, 0u);

    // Overdraw & batch/draw summaries.
    MetricValue overdrawRatio = MetricValue::Unavailable(UnavailableReason::NoSamples, 0u);
    double clippedQuadAreaPx = 0.0;
    uint64_t unestimableQuads = 0u;
    uint32_t plannedDrawCalls = 0u;
    uint32_t rhiSubmittedDrawCalls = 0u;
    uint32_t batchBreakCount = 0u;
    PresentationBreakReason firstBreakReason = PresentationBreakReason::None;

    // VFX path & rejection counters.
    uint32_t vfxRequestedGpuGroups = 0u;
    uint32_t vfxActualGpuGroups = 0u;
    uint64_t vfxRejectedCandidates = 0u;
    uint64_t vfxBirthUploadBytes = 0u;
    uint64_t vfxResidentStateBytes = 0u;
    uint64_t vfxEmptyDrawInstances = 0u;

    // Additional P22 observation counters.
    PresentationObservationCounters observation{};
};

class PresentationTelemetryRecorder {
public:
    static constexpr size_t kFrameRingCapacity = 128u;

    explicit PresentationTelemetryRecorder(TelemetryMode mode = TelemetryMode::DevelopmentCost,
                                           RingOverflowPolicy overflowPolicy = RingOverflowPolicy::DropNewest) noexcept;

    void Reset() noexcept;
    [[nodiscard]] ErrorCode SetMode(TelemetryMode mode) noexcept;
    [[nodiscard]] TelemetryMode Mode() const noexcept { return m_mode; }
    [[nodiscard]] TelemetryModeCapabilities Capabilities() const noexcept {
        return CapabilitiesForTelemetryMode(m_mode);
    }

    void SetObservationEnabled(bool enabled) noexcept { m_observationEnabled = enabled; }
    [[nodiscard]] bool IsObservationEnabled() const noexcept { return m_observationEnabled; }
    void SetOverflowPolicy(RingOverflowPolicy policy) noexcept { m_ring.SetPolicy(policy); }

    [[nodiscard]] bool CanInjectFaults() const noexcept { return Capabilities().allowFaultInjection; }
    [[nodiscard]] bool CanCaptureTestReadback() const noexcept { return Capabilities().allowTestReadback; }
    [[nodiscard]] bool CanMaskCapabilities() const noexcept { return Capabilities().allowCapabilityMasking; }
    [[nodiscard]] bool CanEmitHeavyTrace() const noexcept { return Capabilities().allowHeavyTrace; }

    // Sanitizes mode-disallowed fields (e.g. strips readbackStallMs outside DevelopmentCorrectness)
    // and enforces bounded ring capacity. When observation is disabled, returns Ok without recording.
    [[nodiscard]] ErrorCode RecordFrame(const PresentationFrameTelemetry& sample) noexcept;

    [[nodiscard]] size_t RecordedCount() const noexcept { return m_ring.Size(); }
    [[nodiscard]] uint64_t TotalRecordedCount() const noexcept { return m_ring.TotalPushed(); }
    [[nodiscard]] uint64_t DroppedCount() const noexcept { return m_ring.DroppedCount(); }
    [[nodiscard]] uint64_t OverwrittenCount() const noexcept { return m_ring.OverwrittenCount(); }
    [[nodiscard]] uint64_t SuppressedByObservationOffCount() const noexcept { return m_suppressedByObservationOff; }
    [[nodiscard]] uint64_t RejectedModeViolations() const noexcept { return m_rejectedModeViolations; }
    [[nodiscard]] const PresentationFrameTelemetry* PeekFrame(size_t index) const noexcept {
        return m_ring.PeekAt(index);
    }

private:
    TelemetryMode m_mode = TelemetryMode::DevelopmentCost;
    bool m_observationEnabled = true;
    TelemetryRingBuffer<PresentationFrameTelemetry, kFrameRingCapacity> m_ring{RingOverflowPolicy::DropNewest};
    uint64_t m_suppressedByObservationOff = 0u;
    uint64_t m_rejectedModeViolations = 0u;
};

} // namespace nova::diag
