#pragma once

#include <stddef.h>
#include <stdint.h>

#include "data/nef1_format.hpp"
#include "math/vec2.hpp"
#include "memory/allocator.hpp"
#include "memory/ownership.hpp"
#include "particle_buffer.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "vfx_plan.hpp"

namespace nova::vfx {

// ============================================================================
// Deterministic Channel RNG (docs/architecture/presentation/vfx.md §4.2)
// ============================================================================

inline constexpr uint32_t kVfxRngChanLifetime = 1u;
inline constexpr uint32_t kVfxRngChanShape0 = 2u;
inline constexpr uint32_t kVfxRngChanShape1 = 3u;
inline constexpr uint32_t kVfxRngChanShape2 = 4u;
inline constexpr uint32_t kVfxRngChanVelocity0 = 5u;
inline constexpr uint32_t kVfxRngChanVelocity1 = 6u;
inline constexpr uint32_t kVfxRngChanRadialSpeed = 7u;
inline constexpr uint32_t kVfxRngChanSizeX = 8u;
inline constexpr uint32_t kVfxRngChanSizeY = 9u;
inline constexpr uint32_t kVfxRngChanInitialAngle = 10u;
inline constexpr uint32_t kVfxRngChanCenterRadialDir = 11u;
inline constexpr uint32_t kVfxRngChanInitialAngVel = 12u;
inline constexpr uint32_t kVfxRngChanInitialColorR = 13u;
inline constexpr uint32_t kVfxRngChanInitialColorG = 14u;
inline constexpr uint32_t kVfxRngChanInitialColorB = 15u;
inline constexpr uint32_t kVfxRngChanInitialColorA = 16u;
inline constexpr uint32_t kVfxRngChanCurveVel0 = 32u;
inline constexpr uint32_t kVfxRngChanCurveSize0 = 34u;
inline constexpr uint32_t kVfxRngChanCurveAngVel = 36u;
inline constexpr uint32_t kVfxRngChanCurveColor0 = 37u;
inline constexpr uint32_t kVfxRngChanCurveCustom0 = 41u;

// Exact FNV-1a + Murmur3 finalizer over 7 u32 words:
// [seedLo, seedHi, emitterIdLo, emitterIdHi, birthSeqLo, birthSeqHi, channel].
// Test vector: [1, 0, 7, 0, 0, 0, 1] -> 0x937b451d.
[[nodiscard]] uint32_t VfxChannelRngWords(const uint32_t words[7]) noexcept;
[[nodiscard]] uint32_t VfxChannelRngWord(uint64_t instanceSeed, uint64_t emitterId, uint64_t birthSeq,
                                         uint32_t channel) noexcept;
[[nodiscard]] float VfxChannelRngFloat01(uint64_t instanceSeed, uint64_t emitterId, uint64_t birthSeq,
                                         uint32_t channel) noexcept;

// ============================================================================
// Bounded Script Command Batch (64 legal, 65th atomically fails step)
// ============================================================================

enum class VfxStepCmdKind : uint8_t {
    None = 0u,
    Spawn = 1u,
    SetAnchor = 2u,
    StopEmission = 3u,
    Cancel = 4u,
    ManualEmit = 5u,
};

struct VfxStepCommand {
    VfxStepCmdKind kind = VfxStepCmdKind::None;
    uint64_t worldKey = 1u;
    uint64_t instanceId = 0u;
    uint32_t playGeneration = 0u;
    uint32_t emitterId = 0u;
    uint32_t count = 0u;
    Vec2 position{0.0f, 0.0f};
    float rotation = 0.0f;
    Vec2 scale{1.0f, 1.0f};
    bool teleportReset = false;
};

struct VfxStepCommandBatchResult {
    bool ok = false;
    ErrorCode errorCode = ErrorCode::Ok;
    uint32_t firstErrorIndex = UINT32_MAX;
    uint32_t committedCount = 0u;
};

// ============================================================================
// Rate + Distance Integration Emitter (docs/architecture/presentation/vfx.md §3.1-3.2)
// ============================================================================

struct VfxRateDistBurst {
    uint64_t timeNs = 0u;
    uint32_t count = 0u;
    uint32_t authoredOrder = 0u;
    bool fired = false;
};

struct VfxRateDistParticle {
    uint64_t birthSeq = 0u;
    uint64_t birthStep = 0u;
    Vec2 pos{0.0f, 0.0f};
    Vec2 vel{0.0f, 0.0f};
    double ageSeconds = 0.0;
};

struct VfxRateDistConfig {
    uint16_t stepHz = 4u; // e.g. 4 Hz -> h = 0.25 s
    uint32_t capacity = 2u;
    uint64_t lifetimeNs = UINT64_C(500000000); // 0.5 s
    double ratePerSec = 0.0;
    double ratePerUnit = 0.0;
    uint32_t maxSubstepsPerCall = 4u;
    uint32_t maxBacklogSteps = 8u;
    FixedArray<VfxRateDistBurst, kNef1MaxBurstsPerNode> bursts{};
    uint32_t burstCount = 0u;
};

struct VfxAnchorKeyframe {
    double localTimeSeconds = 0.0;
    Vec2 position{0.0f, 0.0f};
    bool teleport = false;
};

class VfxRateDistanceSim {
public:
    VfxRateDistanceSim() noexcept = default;
    ~VfxRateDistanceSim() = default;
    VfxRateDistanceSim(const VfxRateDistanceSim&) = delete;
    VfxRateDistanceSim& operator=(const VfxRateDistanceSim&) = delete;
    VfxRateDistanceSim(VfxRateDistanceSim&&) noexcept = default;
    VfxRateDistanceSim& operator=(VfxRateDistanceSim&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, const VfxRateDistConfig& cfg,
                                          Vec2 initialAnchor) noexcept;

    // Advances with variable deltaTime and piecewise anchor polyline.
    // Respects maxSubstepsPerCall (M) and backlog cap; returns actual substeps executed.
    // Zero-delta redraw does NOT consume backlog or emit particles.
    [[nodiscard]] Result<uint32_t> AdvanceDt(double dtSeconds, Span<const VfxAnchorKeyframe> anchorCurve,
                                             bool isRedrawOnly = false) noexcept;

    // Resets distance anchor without emitting across jump (teleport / rebind / pause-resume).
    void ResetDistanceAnchor(Vec2 newAnchor) noexcept;

    [[nodiscard]] uint64_t CurrentStep() const noexcept { return m_currentStep; }
    [[nodiscard]] double TimeRemainder() const noexcept { return m_timeRateRem; }
    [[nodiscard]] double DistanceRemainder() const noexcept { return m_distRateRem; }
    [[nodiscard]] double SubstepRemainderSeconds() const noexcept { return m_dtRemainder; }
    [[nodiscard]] uint64_t AcceptedBirthCount() const noexcept { return m_nextBirthSeq; }
    [[nodiscard]] uint64_t DroppedSpawns() const noexcept { return m_droppedSpawns; }
    [[nodiscard]] Span<const VfxRateDistParticle> AliveParticles() const noexcept { return m_particles.AsSpan(); }
    [[nodiscard]] uint64_t ComputeFingerprint() const noexcept;

private:
    [[nodiscard]] Vec2 SampleAnchorAt(double t, Span<const VfxAnchorKeyframe> curve, bool& outTeleported) const noexcept;
    void ExecuteSingleStep(double stepStartT, double stepEndT, Span<const VfxAnchorKeyframe> curve) noexcept;

    VfxRateDistConfig m_cfg{};
    Array<VfxRateDistParticle> m_particles;
    Array<VfxRateDistParticle> m_scratch;
    uint64_t m_lifetimeSteps = 0u;
    uint64_t m_currentStep = 0u;
    double m_simTimeCursor = 0.0;
    double m_dtRemainder = 0.0;
    double m_timeRateRem = 0.0;
    double m_distRateRem = 0.0;
    Vec2 m_lastAnchor{0.0f, 0.0f};
    uint64_t m_nextBirthSeq = 0u;
    uint64_t m_droppedSpawns = 0u;
    bool m_initialized = false;
};

// ============================================================================
// NEF1 Deterministic CPU Reference Runtime (P12.c + P12.d)
// ============================================================================

struct VfxCpuParticle {
    uint64_t birthSeq = 0u;
    uint64_t birthStep = 0u;
    uint64_t lifetimeSteps = 0u;
    Vec2 pos{0.0f, 0.0f};
    Vec2 vel{0.0f, 0.0f};
    Vec2 size{8.0f, 8.0f};
    float rotationRad = 0.0f;
    float angularVelocity = 0.0f;
    float alphaMultiplier = 1.0f;
    uint8_t cascadeDepth = 0u;
};

struct VfxFrozenDeathSnapshot {
    uint64_t instanceId = 0u;
    uint32_t parentEmitterId = 0u;
    uint16_t parentNodeRow = 0u;
    uint64_t parentBirthSeq = 0u;
    uint32_t triggerOrder = 0u;
    Vec2 lastAlivePos{0.0f, 0.0f};
    Vec2 lastAliveVel{0.0f, 0.0f};
    uint32_t lastAliveColor = 0xFFFFFFFFu;
    uint8_t parentDepth = 0u;
};

struct VfxCpuCascadeStats {
    uint64_t deathEventsCaptured = 0u;
    uint64_t deathEventsConsumed = 0u;
    uint64_t droppedQueueCap = 0u;
    uint64_t droppedDepthCap = 0u;
};

struct VfxNodeRuntimeSnapshot {
    uint32_t emitterId = 0u;
    uint32_t aliveCount = 0u;
    uint64_t acceptedTotal = 0u;
    uint64_t droppedTotal = 0u;
    uint32_t trailPointCount = 0u;
};

// Dynamic per-instance runtime parameter overrides for VfxCpuEffectInstance (stage -> commit / rollback).
struct VfxCpuRuntimeOverrides {
    uint32_t tintColorRGBA = 0xFFFFFFFFu;
    float emissionRateScale = 1.0f;
    float uniformScale = 1.0f;
    uint32_t pendingBurstCount = 0u; // Total requested, counting each broadcast once.
    uint32_t burstNodeRow = UINT32_MAX; // Last target. UINT32_MAX broadcasts to non-cascade roots.
    // StageOverrides accepts a single target when these counters are zero.
    // Committed snapshots carry the full distribution for rollback and replay.
    FixedArray<uint32_t, kNef1MaxNodes> pendingBurstsByNode{};
    uint32_t pendingRootBursts = 0u;

    [[nodiscard]] constexpr bool IsDefault() const noexcept {
        return tintColorRGBA == 0xFFFFFFFFu && emissionRateScale == 1.0f && uniformScale == 1.0f &&
               pendingBurstCount == 0u;
    }
};

// Structured per-instance execution telemetry for VfxCpuEffectInstance (single- or multi-node NEF1 plan).
struct VfxCpuExecutionTelemetry {
    uint64_t worldKey = 0u;
    uint64_t instanceId = 0u;
    uint32_t playGeneration = 0u;
    uint64_t deviceEpoch = 0u;
    uint64_t currentStep = 0u;
    VfxSelectedPath actualPath = VfxSelectedPath::None;
    bool isHybridMultiGroup = false;
    uint32_t totalNodeCount = 0u;
    uint32_t activeEmitterCount = 0u;
    uint32_t cpuGroupCount = 0u;
    uint32_t analyticGroupCount = 0u;
    uint32_t computeGroupCount = 0u;
    uint32_t aliveParticles = 0u;
    uint32_t activeTrailPoints = 0u;
    uint64_t acceptedSpawns = 0u;
    uint64_t droppedSpawns = 0u;
    uint64_t estimatedCpuBytes = 0u;
    uint64_t estimatedGpuBytes = 0u;
    uint64_t overrideRevision = 0u;
    bool finished = false;
};

// Combined NEF1 budget + execution-plan eligibility report used by runtime preflight transactions.
struct VfxPlanTransactionReport {
    bool supported = false;
    ErrorCode errorCode = ErrorCode::Ok;
    CapabilityDiagnosticCode diagnostic = CapabilityDiagnosticCode::Ok;
    Nef1SimMode requestedMode = Nef1SimMode::Auto;
    bool isHybridMultiGroup = false;
    bool forceGpuRejected = false;
    uint32_t emitterCount = 0u;
    uint32_t groupCount = 0u;
    uint32_t firstFailedGroupRow = UINT32_MAX;
    VfxExclusionReason firstFailureReason = VfxExclusionReason::None;
    uint32_t totalMaxLiveSlots = 0u;
    uint32_t totalMaxHistoryPoints = 0u;
    VfxPlanBudgetSummary budgetSummary{};
    VfxPlanSelectionResult selection{};
};

struct VfxCpuExtractionOutput {
    Array<VfxOutputExtractionView> views;
    Array<VfxQuadInstanceCpu> quads;
    Array<VfxTrailPointCpu> trailPoints;
    uint32_t viewportId = 1u;
    uint64_t observedStep = 0u;

    void Clear() noexcept {
        views.Clear();
        quads.Clear();
        trailPoints.Clear();
    }
};

struct VfxViewportClipRect {
    bool enabled = false;
    Vec2 minPoint{0.0f, 0.0f};
    Vec2 maxPoint{0.0f, 0.0f};
};

// Parameters belong to one play, never the shared plan or its content digest.
// A zero count preserves the complete authored schedule.
struct VfxPlayOptions {
    float scale = 1.0f;
    uint32_t burstCount = 0u;

    [[nodiscard]] Result<void> Validate(const Nef1Plan& plan, Vec2 origin) const noexcept;
    [[nodiscard]] uint32_t Count(uint32_t authored) const noexcept {
        return burstCount ? burstCount : authored;
    }
};

// Time is measured in ns * plan.stepHz. One local step is exactly 10^9 units.
// Only attached plays own this bounded queue. Keep the unclipped start of a
// partially consumed segment to avoid rounding the same vertex every frame.
class VfxAnchorPath {
public:
    static constexpr uint64_t kStep = UINT64_C(1000000000);
    static constexpr uint32_t kMaxSegments = 128u;

    explicit VfxAnchorPath(Vec2 start) noexcept : m_start(start) {}
    [[nodiscard]] uint64_t Pending() const noexcept { return m_pending; }
    [[nodiscard]] Vec2 End() const noexcept { return m_count ? m_points[m_count - 1u].end : m_start; }
    [[nodiscard]] Result<void> Append(uint64_t duration, Vec2 end, uint64_t consuming = 0u) noexcept;
    [[nodiscard]] Vec2 Sample(uint64_t offset) const noexcept;
    void Consume(uint64_t duration) noexcept;

private:
    struct Segment {
        uint64_t duration = 0u;
        Vec2 end{};
    };
    Vec2 m_start{};
    uint64_t m_pending = 0u;
    uint64_t m_consumed = 0u;
    uint32_t m_count = 0u;
    // One extra staging slot is usable only when the oldest segment retires in the same update.
    FixedArray<Segment, kMaxSegments + 1u> m_points{};
};

// One deterministic CPU reference instance executing a validated Nef1Plan.
class VfxCpuEffectInstance {
public:
    VfxCpuEffectInstance() noexcept = default;
    ~VfxCpuEffectInstance() = default;
    VfxCpuEffectInstance(const VfxCpuEffectInstance&) = delete;
    VfxCpuEffectInstance& operator=(const VfxCpuEffectInstance&) = delete;
    VfxCpuEffectInstance(VfxCpuEffectInstance&& other) noexcept;
    VfxCpuEffectInstance& operator=(VfxCpuEffectInstance&& other) noexcept;

    // Initializes preallocated pools from `plan`, selects execution plan with `caps`,
    // and executes initial step-0 sample at `initialAnchor` (with optional prewarm steps).
    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, const Nef1Plan& plan, uint64_t worldKey,
                                          uint64_t instanceId, uint32_t playGeneration, Nef1SimMode requestedMode,
                                          const VfxInjectedCapabilities& caps, Vec2 initialAnchor = Vec2(0.0f, 0.0f),
                                          uint32_t recoveryLogCapacity = 256u) noexcept;
    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, const Nef1Plan& plan, uint64_t worldKey,
                                          uint64_t instanceId, uint32_t playGeneration, Nef1SimMode requestedMode,
                                          const VfxInjectedCapabilities& caps, Vec2 initialAnchor,
                                          uint32_t recoveryLogCapacity, VfxPlayOptions options) noexcept;

    // Versioned/leased overload (TD-024 / P0-01): pins a Shared<Nef1Plan> lease inside the instance so
    // catalog replacement or explicit-empty clear cannot dangle m_plan while the effect is still playing.
    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, Shared<Nef1Plan> plan, uint64_t worldKey,
                                          uint64_t instanceId, uint32_t playGeneration, Nef1SimMode requestedMode,
                                          const VfxInjectedCapabilities& caps, Vec2 initialAnchor = Vec2(0.0f, 0.0f),
                                          uint32_t recoveryLogCapacity = 256u) noexcept;
    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, Shared<Nef1Plan> plan, uint64_t worldKey,
                                          uint64_t instanceId, uint32_t playGeneration, Nef1SimMode requestedMode,
                                          const VfxInjectedCapabilities& caps, Vec2 initialAnchor,
                                          uint32_t recoveryLogCapacity, VfxPlayOptions options) noexcept;

    // Advances `substeps` discrete local steps (0, 1, 4, ...).
    // `stepAnchors` must have length `substeps` giving anchor at end of each step (step+1..step+substeps),
    // or be empty to keep the current anchor static.
    // `substeps == 0` is a strict no-op (no state mutation, no new emissions, no duplicate receipts).
    // `shardCount` (1..4) tests sharded aging/prefix-sum compaction equivalence against single-threaded order.
    // `injectFailLastGroup` tests atomic mixed-group failure -> zero partial publication!
    [[nodiscard]] Result<void> AdvanceSteps(uint32_t substeps, Span<const Vec2> stepAnchors,
                                            uint32_t shardCount = 1u, bool suppressNotifications = false,
                                            bool injectFailLastGroup = false) noexcept;

    // The caller commits consumption only after a successful update. Endpoint-only
    // replay logs cannot reproduce the bends inside one substep.
    [[nodiscard]] Result<void> AdvanceAlongPath(uint32_t substeps, const VfxAnchorPath& path) noexcept;

    // Prewarms `steps` using the exact same deterministic step loop while suppressing notifications.
    [[nodiscard]] Result<void> Prewarm(uint32_t steps, Span<const Vec2> stepAnchors,
                                       uint32_t maxPrewarmBudget = 1024u) noexcept;

    // Validates & applies a step script command batch (cap = 64).
    // On 65th command or any invalid command, fails atomically with firstErrorIndex and zero state mutation!
    [[nodiscard]] VfxStepCommandBatchResult ApplyCommandBatch(Span<const VfxStepCommand> commands) noexcept;

    // Pure READ-ONLY extraction for a viewport (physically `const`: never mutates sim state!).
    [[nodiscard]] Result<void> ExtractReadOnly(uint16_t viewportId, uint32_t targetVersion, uint64_t deviceEpoch,
                                               const VfxViewportClipRect& clip, bool deviceLost,
                                               VfxCpuExtractionOutput& out) const noexcept;

    // Device-lost & continuous recovery from bounded input log:
    // Replays from step 0 up to committedStep with notifications suppressed, preserving playGeneration.
    [[nodiscard]] Result<void> RecoverFromDeviceLost(const Nef1Plan& plan, const VfxInjectedCapabilities& caps,
                                                     uint64_t newDeviceEpoch) noexcept;
    // Recovers using the instance's own pinned plan (safe across catalog replace/clear).
    [[nodiscard]] Result<void> RecoverFromDeviceLost(const VfxInjectedCapabilities& caps,
                                                     uint64_t newDeviceEpoch) noexcept;

    // Live CPU plays keep all simulation pools, anchors, stop state and drain latches
    // across detach. Standalone instances still recover by replaying their input log.
    [[nodiscard]] Result<void> RebindLiveCpuDevice(const VfxInjectedCapabilities& caps,
                                                  uint64_t newDeviceEpoch) noexcept {
        if (!m_initialized || !m_ownedPlan.IsValid() || m_plan != m_ownedPlan.Get() ||
            m_requestedMode != Nef1SimMode::CpuOnly || m_recoveryLog.Capacity() != 0u ||
            newDeviceEpoch < m_deviceEpoch) {
            return Error{ErrorCode::InvalidState, "VFX.Recovery", "invalid retained CPU play or device epoch"};
        }
        const auto selected = SelectExecutionPlan(*m_plan, m_requestedMode, caps);
        if (!selected.supported) {
            return Error{selected.errorCode, "VFX.Recovery", "live CPU plan unavailable", selected.firstFailedGroupRow};
        }
        m_selection = selected;
        m_deviceEpoch = newDeviceEpoch;
        return {};
    }

    // Stops root emission while allowing existing particles, child cascades, and keepTail trails to drain.
    void StopEmission() noexcept { m_emitting = false; }
    void Cancel() noexcept {
        m_emitting = false;
        m_drain.Cancel();
    }

    // Transactional per-instance runtime parameter overrides (tint, rate scale, uniform scale, explicit burst).
    // Rolling back staged mutations never mutates live particles, playGeneration, or overrideRevision.
    [[nodiscard]] Result<void> StageOverrides(const VfxCpuRuntimeOverrides& overrides) noexcept;
    [[nodiscard]] Result<void> StageTint(uint32_t tintColorRGBA) noexcept;
    [[nodiscard]] Result<void> StageEmissionRateScale(float emissionRateScale) noexcept;
    [[nodiscard]] Result<void> StageUniformScale(float uniformScale) noexcept;
    [[nodiscard]] Result<void> StageExplicitBurst(uint32_t count, uint32_t nodeRow = UINT32_MAX) noexcept;
    [[nodiscard]] Result<void> CommitOverrides() noexcept;
    void RollbackOverrides() noexcept;
    [[nodiscard]] bool HasStagedOverrides() const noexcept { return m_hasStagedOverrides; }
    [[nodiscard]] const VfxCpuRuntimeOverrides& CommittedOverrides() const noexcept { return m_committedOverrides; }
    [[nodiscard]] uint64_t OverrideRevision() const noexcept { return m_overrideRevision; }

    // Structured per-instance execution telemetry across all nodes and dependency groups.
    [[nodiscard]] VfxCpuExecutionTelemetry QueryExecutionTelemetry() const noexcept;

    // World/identity & inspection accessors
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] bool IsFinished() const noexcept {
        return !m_initialized || m_drain.canceled || m_drain.AllGroupsLatched();
    }
    [[nodiscard]] const Shared<Nef1Plan>& OwnedPlan() const noexcept { return m_ownedPlan; }
    [[nodiscard]] uint64_t WorldKey() const noexcept { return m_worldKey; }
    [[nodiscard]] uint64_t InstanceId() const noexcept { return m_instanceId; }
    [[nodiscard]] uint32_t PlayGeneration() const noexcept { return m_playGeneration; }
    [[nodiscard]] uint64_t CurrentStep() const noexcept { return m_currentStep; }
    [[nodiscard]] uint64_t AdvanceSeq() const noexcept { return m_advanceSeq; }
    [[nodiscard]] uint64_t DeviceEpoch() const noexcept { return m_deviceEpoch; }
    [[nodiscard]] Vec2 CurrentAnchor() const noexcept { return m_currentAnchor; }
    [[nodiscard]] const VfxPlanSelectionResult& PlanSelection() const noexcept { return m_selection; }
    [[nodiscard]] const VfxDrainLatchState& DrainState() const noexcept { return m_drain; }
    [[nodiscard]] VfxDrainLatchState& MutableDrainState() noexcept { return m_drain; }
    [[nodiscard]] const VfxRecoveryInputLog& RecoveryLog() const noexcept { return m_recoveryLog; }
    [[nodiscard]] const VfxCpuCascadeStats& CascadeStats() const noexcept { return m_cascadeStats; }
    [[nodiscard]] Span<const VfxFrozenDeathSnapshot> LastStepDeathSnapshots() const noexcept {
        return m_lastDeathSnapshots.AsSpan();
    }

    [[nodiscard]] Span<const VfxCpuParticle> NodeParticles(uint32_t nodeRow) const noexcept;
    [[nodiscard]] Span<const VfxTrailPointCpu> NodeTrailPoints(uint32_t nodeRow) const noexcept;
    [[nodiscard]] VfxNodeRuntimeSnapshot GetNodeSnapshot(uint32_t nodeRow) const noexcept;
    [[nodiscard]] uint64_t ComputeStateFingerprint(uint64_t seed = 0u) const noexcept;

    // Helper for 65th death event drop verification: injects `count` synthetic deaths into a single step's
    // bounded death event queue (cap = kNef1MaxParentEventsPerStep = 64) and returns staged vs dropped counts.
    static void TestBoundedDeathQueueCap(uint32_t incomingDeaths, uint32_t& outStaged,
                                         uint32_t& outDropped) noexcept;

private:
    struct NodeState {
        VfxPlayOptions play{};
        Array<VfxCpuParticle> particles;
        Array<VfxCpuParticle> writeScratch;
        Array<VfxTrailPointCpu> trail;
        Array<VfxTrailPointCpu> trailScratch;
        FixedArray<bool, kNef1MaxBurstsPerNode> burstFired{};
        uint64_t lifetimeSteps = 0u;
        uint64_t historyLifetimeSteps = 0u;
        int32_t historyRow = -1;
        uint64_t nextBirthSeq = 0u;
        uint64_t acceptedTotal = 0u;
        uint64_t droppedTotal = 0u;

        NodeState() noexcept = default;
        ~NodeState() = default;
        NodeState(const NodeState&) = delete;
        NodeState& operator=(const NodeState&) = delete;
        NodeState(NodeState&&) noexcept = default;
        NodeState& operator=(NodeState&&) noexcept = default;
    };

    struct SimSnapshot {
        uint64_t currentStep = 0u;
        uint64_t advanceSeq = 0u;
        Vec2 prevAnchor{0.0f, 0.0f};
        Vec2 currentAnchor{0.0f, 0.0f};
        bool emitting = true;
        VfxCpuCascadeStats cascadeStats{};
        VfxDrainLatchState drain{};
        Array<NodeState> nodes;
        Array<VfxFrozenDeathSnapshot> lastDeaths;
    };

    [[nodiscard]] Result<void> ValidateOverrides(const VfxCpuRuntimeOverrides& overrides) const noexcept;
    void EnsureStagedOverridesInitialized() noexcept;
    [[nodiscard]] uint32_t PendingBurstsForNode(const Nef1Plan& plan, uint32_t nodeRow) const noexcept;
    [[nodiscard]] Result<void> CloneNodeStates(const Array<NodeState>& src, Array<NodeState>& dst) noexcept;
    void ExecuteInitialStep0(const Nef1Plan& plan, Vec2 anchor) noexcept;
    void ExecuteSingleSubstep(const Nef1Plan& plan, Vec2 prevAnchor, Vec2 nextAnchor, uint32_t shardCount,
                              bool suppressNotifications, const VfxAnchorPath* path = nullptr,
                              uint64_t pathOffset = 0u) noexcept;
    [[nodiscard]] bool IsGroupDrained(const Nef1Plan& plan, uint32_t groupRow) const noexcept;

    AllocatorContext m_allocator{};
    Shared<Nef1Plan> m_ownedPlan{};
    const Nef1Plan* m_plan = nullptr;
    bool m_initialized = false;
    uint64_t m_worldKey = 0u;
    uint64_t m_instanceId = 0u;
    uint32_t m_playGeneration = 0u;
    uint64_t m_deviceEpoch = 1u;
    Nef1SimMode m_requestedMode = Nef1SimMode::Auto;
    VfxPlanSelectionResult m_selection{};
    VfxDrainLatchState m_drain{};
    VfxRecoveryInputLog m_recoveryLog{};
    VfxCpuCascadeStats m_cascadeStats{};

    uint64_t m_currentStep = 0u;
    uint64_t m_advanceSeq = 0u;
    Vec2 m_prevAnchor{0.0f, 0.0f};
    Vec2 m_currentAnchor{0.0f, 0.0f};
    bool m_emitting = true;

    Array<NodeState> m_nodes;
    Array<VfxFrozenDeathSnapshot> m_lastDeathSnapshots;
    Array<VfxFrozenDeathSnapshot> m_stepDeathQueue;
    VfxCpuRuntimeOverrides m_committedOverrides{};
    VfxCpuRuntimeOverrides m_stagedOverrides{};
    bool m_hasStagedOverrides = false;
    uint64_t m_overrideRevision = 0u;
};

} // namespace nova::vfx
