#pragma once

#include <stddef.h>
#include <stdint.h>

#include "data/nef1_format.hpp"
#include "device/device.hpp"
#include "emitter.hpp"
#include "math/vec2.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"

namespace nova::vfx {

// ============================================================================
// P12.d Plan Selection Table (Auto / CpuOnly / ForceGpu)
// Unverified GPU paths stay CLOSED by default (effect-cook.md §3, vfx.md §2).
// ============================================================================

enum class VfxSelectedPath : uint8_t {
    None = 0u,
    Cpu = 1u,
    AnalyticGpu = 2u,
    ComputeGpu = 4u,
};

enum class VfxExclusionReason : uint8_t {
    None = 0u,
    SemanticExcluded = 1u,
    NotBundled = 2u,
    UnverifiedGpuPathClosed = 3u,
    ModeDisallowed = 4u,
    MissingVertexSampling = 5u,
    MissingIntVertexAttrib = 6u,
    MissingCurveSlot = 7u,
    MissingComputeFeature = 8u,
    MissingStorageBuffer = 9u,
    MissingEventQueue = 10u,
    MissingHistoryPage = 11u,
    MissingDrawSupport = 12u,
    MissingReadbackReceipt = 13u,
    MissingRecoveryHistory = 14u,
    BudgetExceeded = 15u,
};

[[nodiscard]] inline const char* VfxExclusionReasonName(VfxExclusionReason reason) noexcept {
    switch (reason) {
        case VfxExclusionReason::None: return "None";
        case VfxExclusionReason::SemanticExcluded: return "SemanticExcluded";
        case VfxExclusionReason::NotBundled: return "NotBundled";
        case VfxExclusionReason::UnverifiedGpuPathClosed: return "UnverifiedGpuPathClosed";
        case VfxExclusionReason::ModeDisallowed: return "ModeDisallowed";
        case VfxExclusionReason::MissingVertexSampling: return "MissingVertexSampling";
        case VfxExclusionReason::MissingIntVertexAttrib: return "MissingIntVertexAttrib";
        case VfxExclusionReason::MissingCurveSlot: return "MissingCurveSlot";
        case VfxExclusionReason::MissingComputeFeature: return "MissingComputeFeature";
        case VfxExclusionReason::MissingStorageBuffer: return "MissingStorageBuffer";
        case VfxExclusionReason::MissingEventQueue: return "MissingEventQueue";
        case VfxExclusionReason::MissingHistoryPage: return "MissingHistoryPage";
        case VfxExclusionReason::MissingDrawSupport: return "MissingDrawSupport";
        case VfxExclusionReason::MissingReadbackReceipt: return "MissingReadbackReceipt";
        case VfxExclusionReason::MissingRecoveryHistory: return "MissingRecoveryHistory";
        case VfxExclusionReason::BudgetExceeded: return "BudgetExceeded";
    }
    return "Unknown";
}

// Explicit injected capability snapshot for deterministic plan selection tests & runtime assembly.
// Unverified GPU paths remain CLOSED unless explicitly verified and enabled.
struct VfxInjectedCapabilities {
    rhi::DeviceCaps deviceCaps{};
    // Verified path gates: MUST remain false until real platform evidence passes (P17/P18/P19/P24).
    bool analyticPathVerified = false;
    bool computePathVerified = false;
    // Analytic GPU fine-grained capabilities
    bool analyticVertexSampling = false;
    bool analyticIntVertexAttrib = false;
    bool analyticCurveSlotAvailable = false;
    // Compute GPU fine-grained capabilities
    bool computeEventQueueAvailable = false;
    bool computeHistoryPageAvailable = false;
    bool computeDirectDrawAvailable = false;
    bool computeIndirectDrawAvailable = false;
    bool computeReadbackReceiptAvailable = false;
    // Continuous recovery input capability
    bool continuousRecoveryHistoryAvailable = true;
    // Optional instance budget caps (0 = unbounded)
    uint32_t maxLiveSlotsBudget = 0u;
    uint32_t maxHistoryPointsBudget = 0u;
    uint64_t maxCpuMemoryBytesBudget = 0u;
    uint64_t maxGpuMemoryBytesBudget = 0u;
};

struct VfxCandidateExclusion {
    uint8_t pathBit = 0u; // Nef1Path_Cpu / Analytic / Compute
    VfxExclusionReason reason = VfxExclusionReason::None;
    uint32_t offendingEmitterId = 0u;
    uint32_t offendingOutputRow = UINT32_MAX;
};

struct VfxGroupPlanDecision {
    uint32_t groupRow = 0u;
    uint32_t minEmitterId = 0u;
    Nef1SimMode requestedMode = Nef1SimMode::Auto;
    VfxSelectedPath selectedPath = VfxSelectedPath::None;
    uint8_t semanticCandidates = 0u;
    uint8_t bundledCandidates = 0u;
    uint8_t rejectedMask = 0u;
    FixedArray<VfxCandidateExclusion, 3u> exclusions{};
    uint32_t exclusionCount = 0u;
};

struct VfxPlanSelectionResult {
    bool supported = false;
    ErrorCode errorCode = ErrorCode::Ok;
    CapabilityDiagnosticCode diagnostic = CapabilityDiagnosticCode::Ok;
    Nef1SimMode requestedMode = Nef1SimMode::Auto;
    FixedArray<VfxGroupPlanDecision, kNef1MaxNodes> groups{};
    uint32_t groupCount = 0u;
    uint32_t firstFailedGroupRow = UINT32_MAX;
    uint64_t selectionDigest64 = 0u;
    uint64_t estimatedCpuMemoryBytes = 0u;
    uint64_t estimatedAnalyticMemoryBytes = 0u;
    uint64_t estimatedComputeMemoryBytes = 0u;
};

struct VfxPlanBudgetSummary {
    uint64_t cpuBytes = 0u;
    uint64_t analyticBytes = 0u;
    uint64_t computeBytes = 0u;
    uint64_t totalGpuBytes = 0u;
    uint64_t planBodyBytes = 0u;
    uint32_t cpuGroupCount = 0u;
    uint32_t analyticGroupCount = 0u;
    uint32_t computeGroupCount = 0u;
};

// Summarizes estimated peak memory bytes across selected paths for a resolved execution plan.
[[nodiscard]] VfxPlanBudgetSummary EstimateSelectedPlanBudget(const Nef1Plan& plan,
                                                              const VfxPlanSelectionResult& selection) noexcept;

// Pure deterministic plan selection across all dependency groups in `plan`.
// Auto: tries Analytic -> Compute -> CPU per group; fails whole instance if ANY group has no valid path.
// CpuOnly: only tries CPU per group.
// ForceGpu: excludes CPU; if ANY required group has no verified GPU path, fails whole instance with
//           ErrorCode::UnsupportedPlatform + CapabilityDiagnosticCode::UnsupportedCapability.
[[nodiscard]] VfxPlanSelectionResult SelectExecutionPlan(const Nef1Plan& plan, Nef1SimMode requestedMode,
                                                         const VfxInjectedCapabilities& caps) noexcept;

// ============================================================================
// Typed Output Extraction Views (particle-runtime.md §3: NO silent empty success!)
// ============================================================================

enum class VfxOutputViewKind : uint8_t {
    Empty = 0u,
    CpuQuad = 1u,
    CpuTrail = 2u,
    AnalyticBirthStream = 3u,
    ComputeDirect = 4u,
    ComputeIndirect = 5u,
};

enum class VfxEmptyViewReason : uint8_t {
    None = 0u,
    ZeroAliveParticles = 1u,
    ViewportCulled = 2u,
    TrailBelowTwoPoints = 3u,
    DeviceLost = 4u,
    InstanceDrained = 5u,
};

struct VfxOutputViewCommonKey {
    uint64_t worldKey = 0u;
    uint64_t instanceId = 0u;
    uint32_t playGeneration = 0u;
    uint16_t groupRow = 0u;
    uint16_t nodeRow = 0u;
    uint16_t outputRow = 0u;
    uint16_t viewportId = 1u;
    uint32_t targetVersion = 0u;
    int32_t localOrder = 0;
    uint64_t deviceEpoch = 1u;
    uint64_t leaseId = 0u;
    Sha256Digest layoutDigest{};
};

struct VfxQuadInstanceCpu {
    uint64_t birthSeq = 0u;
    Vec2 worldPos{0.0f, 0.0f};
    Vec2 size{8.0f, 8.0f};
    float rotationRad = 0.0f;
    float alphaMultiplier = 1.0f;
    float normalizedAge = 0.0f;
    uint32_t straightRgba = 0xFFFFFFFFu;
    int32_t localOrder = 0;
};

struct VfxTrailPointCpu {
    Vec2 worldPos{0.0f, 0.0f};
    float width = 2.0f;
    uint64_t birthStep = 0u;
    float normalizedAge = 0.0f;
};

struct VfxDirectDrawViewDesc {
    uint32_t maxInstances = 0u;
    uint32_t statePageOffsetBytes = 0u;
    uint32_t visibleListOffsetBytes = 0u;
};

struct VfxIndirectDrawViewDesc {
    VfxDirectDrawViewDesc direct{};
    uint32_t indirectArgsOffsetBytes = 0u;
    uint32_t indirectEntryStrideBytes = 20u;
    bool requiresReadBarrier = true;
};

struct VfxOutputExtractionView {
    VfxOutputViewCommonKey key{};
    VfxOutputViewKind kind = VfxOutputViewKind::Empty;
    VfxEmptyViewReason emptyReason = VfxEmptyViewReason::None;
    VfxSelectedPath sourcePath = VfxSelectedPath::Cpu;
    uint16_t materialDepRow = 0u;
    uint16_t textureDepRow = 0u;
    uint32_t firstElement = 0u; // Index into extracted quads or trail points array
    uint32_t elementCount = 0u; // Must be > 0 when kind != Empty
    float trailWidth = 0.0f;
    bool keepTail = false;
    Vec2 boundsMin{0.0f, 0.0f};
    Vec2 boundsMax{0.0f, 0.0f};
    bool hasBounds = false;
    VfxDirectDrawViewDesc directDesc{};
    VfxIndirectDrawViewDesc indirectDesc{};
};

// ============================================================================
// Drain Latch & Delayed Completion Receipt Protocol (particle-runtime.md §4)
// ============================================================================

struct VfxGroupDrainLatch {
    bool latched = false;
    uint64_t firstDrainStep = 0u;
    bool receiptSubmitted = false;
    bool receiptAcknowledged = false;
};

struct VfxCompletionSummary {
    uint64_t worldKey = 0u;
    uint64_t instanceId = 0u;
    uint32_t playGeneration = 0u;
    uint16_t groupRow = 0u;
    uint64_t advanceSeq = 0u;
    bool drained = false;
    uint64_t firstDrainStep = 0u;
    uint32_t errorBits = 0u;
};

struct VfxDrainLatchState {
    uint64_t worldKey = 0u;
    uint64_t instanceId = 0u;
    uint32_t playGeneration = 0u;
    uint32_t groupCount = 0u;
    FixedArray<VfxGroupDrainLatch, kNef1MaxNodes> groups{};
    bool canceled = false;
    bool completionDispatched = false;
    uint32_t completionDispatchCount = 0u;
    uint64_t instanceCompletionStep = 0u;
    // Bounded pending receipt ring (simulates async GPU summary ring / delayed delivery)
    static constexpr uint32_t kReceiptRingCap = 16u;
    FixedArray<VfxCompletionSummary, kReceiptRingCap> pendingReceipts{};
    uint32_t pendingReceiptCount = 0u;
    uint32_t deferredRingFullRounds = 0u;

    void Initialize(uint64_t wk, uint64_t instId, uint32_t playGen, uint32_t numGroups) noexcept;
    void LatchGroupDrained(uint32_t groupRow, uint64_t step) noexcept;
    [[nodiscard]] bool AllGroupsLatched() const noexcept;
    [[nodiscard]] uint64_t MaxLatchedStep() const noexcept;

    // Enqueues a completion summary into the bounded ring. Returns false if ring is full
    // (caller keeps latch set and retries on a later poll without waiting or losing the latch).
    [[nodiscard]] bool TryEnqueueReceipt(uint32_t groupRow, uint64_t advanceSeq, uint32_t ringBudgetLimit) noexcept;

    // Delivers a single completion summary (validates worldKey/instanceId/playGeneration).
    // Returns true ONLY on the exact single transition that dispatches the instance completion callback!
    [[nodiscard]] bool ConsumeReceipt(const VfxCompletionSummary& summary) noexcept;

    // Drains all queued receipts; returns true if completion dispatched during this poll.
    [[nodiscard]] bool PollQueuedReceipts() noexcept;

    // Cancels instance before completion arrival (masks future completion dispatches -> 0).
    void Cancel() noexcept;
};

// ============================================================================
// Bounded Continuous Recovery Input Log (effect-asset.md §4, particle-runtime.md §4)
// ============================================================================

struct VfxAnchorSample {
    uint64_t step = 0u;
    Vec2 position{0.0f, 0.0f};
    float rotation = 0.0f;
    Vec2 scale{1.0f, 1.0f};
    bool teleportReset = false;
};

class VfxRecoveryInputLog {
public:
    VfxRecoveryInputLog() noexcept = default;
    ~VfxRecoveryInputLog() = default;
    VfxRecoveryInputLog(const VfxRecoveryInputLog&) = delete;
    VfxRecoveryInputLog& operator=(const VfxRecoveryInputLog&) = delete;
    VfxRecoveryInputLog(VfxRecoveryInputLog&&) noexcept = default;
    VfxRecoveryInputLog& operator=(VfxRecoveryInputLog&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, uint32_t maxSamples, uint64_t seed,
                                          uint64_t bindingVersion) noexcept;
    void Reset() noexcept;
    [[nodiscard]] bool TryRecordSample(const VfxAnchorSample& sample) noexcept;
    void SetLastAcceptedCommit(uint64_t commitSeq, uint64_t committedStep) noexcept;

    [[nodiscard]] uint64_t Seed() const noexcept { return m_seed; }
    [[nodiscard]] uint64_t BindingVersion() const noexcept { return m_bindingVersion; }
    [[nodiscard]] uint64_t LastAcceptedCommitSeq() const noexcept { return m_lastAcceptedCommitSeq; }
    [[nodiscard]] uint64_t LastCommittedStep() const noexcept { return m_lastCommittedStep; }
    [[nodiscard]] uint32_t Capacity() const noexcept { return m_maxSamples; }
    [[nodiscard]] Span<const VfxAnchorSample> Samples() const noexcept { return m_samples.AsSpan(); }
    [[nodiscard]] bool IsOverflowed() const noexcept { return m_overflowed; }

private:
    Array<VfxAnchorSample> m_samples;
    uint32_t m_maxSamples = 0u;
    uint64_t m_seed = 0u;
    uint64_t m_bindingVersion = 0u;
    uint64_t m_lastAcceptedCommitSeq = 0u;
    uint64_t m_lastCommittedStep = 0u;
    bool m_overflowed = false;
};

} // namespace nova::vfx
