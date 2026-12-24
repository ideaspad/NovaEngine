#pragma once

#include <stddef.h>
#include <stdint.h>

#include "compute_drain.hpp"
#include "compute_kernels.hpp"
#include "compute_plan.hpp"
#include "compute_state_layout.hpp"
#include "compute_trail.hpp"
#include "device/handles.hpp"
#include "emitter.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"

namespace nova::vfx::compute {

inline constexpr uint32_t kMaxAnchorHistorySamples = 512u;
inline constexpr uint32_t kMaxComputeBurstsPerEmitter = kMaxBurstsPerEmitter;

struct ComputeBurstSpec {
    float timeSeconds = 0.0f;
    uint32_t count = 1u;
    uint32_t cycles = 1u;
    float intervalSeconds = 0.0f;
};

struct ComputeEmitterRuntimeDesc {
    uint32_t emitterId = 1u;
    uint32_t maxParticles = 16u;
    uint32_t columnFlags = StateColumn_Base;
    uint32_t workgroupSize = kDefaultWorkgroupSize;
    bool localSpace = false;
    bool analyticEligible = false;
    bool requiresStatefulHistory = true;
    bool cpuEquivalentAvailable = true;

    // Emission sources (bursts, rate, or onDeath cascade).
    float spawnRate = 0.0f;
    FixedArray<ComputeBurstSpec, kMaxComputeBurstsPerEmitter> bursts{};
    uint32_t burstCount = 0u;
    bool looping = false;
    float durationSeconds = 0.0f;

    uint32_t deathParentEmitterId = 0u;
    uint32_t deathSpawnCount = 0u;
    float deathInheritVelocity = 0.0f;

    // Initial & update attributes.
    float lifetimeSeconds = 1.0f;
    Vec2 initialPositionOffset{0.0f, 0.0f};
    Vec2 initialVelocity{0.0f, 0.0f};
    Vec2 initialSize{8.0f, 8.0f};
    uint32_t initialColorRGBA = 0xFFFFFFFFu;
    float initialRotation = 0.0f;
    float angularVelocity = 0.0f;

    Vec2 gravity{0.0f, 0.0f};
    float drag = 0.0f;
    float speedLimit = 0.0f;
    SizeOverLifeConfig sizeOverLife{};
    ColorOverLifeConfig colorOverLife{};
    AlphaOverLifeConfig alphaOverLife{};

    // Optional resident trail/ribbon output.
    bool hasTrail = false;
    ComputeTrailConfig trailConfig{};
    int32_t outputOrder = 0;
};

struct ComputeEffectRuntimeDesc {
    uint64_t assetGuid = 1u;
    uint64_t worldKey = 1u;
    uint64_t instanceId = 1u;
    uint32_t playGeneration = 1u;
    uint64_t seed = 424242u;
    uint32_t stepHz = 120u;
    SimMode requestedMode = SimMode::Auto;
    ComputeRecoveryPolicy recoveryPolicy = ComputeRecoveryPolicy::Continuous;
    ComputeCascadeLimits cascadeLimits{};
    uint32_t asyncSummaryRingCapacity = kDefaultAsyncSummaryRingCapacity;
    Span<const ComputeEmitterRuntimeDesc> emitters{};
    ComputeEffectBudgetLimits budgetLimits{};
};

// Bounded input history sample for continuous recovery (particle-compute.md §6, effect-asset.md §4).
struct ComputeAnchorSample {
    uint64_t substepIndex = 0u;
    Vec2 position{0.0f, 0.0f};
};

// Per-viewport extraction request (supports multiple cameras & mirror UI read-only views).
struct ComputeViewportRequest {
    uint16_t viewportId = 1u;
    uint64_t targetVersion = 1u;
    bool isMirrorUi = false;
    ComputeViewportRect2D viewport{};
    ComputeVisibleSortMode sortMode = ComputeVisibleSortMode::None;
    bool preferIndirectDraw = true;
    uint32_t trailTriangleBudget = 65535u;
};

struct ComputeInstanceConfigSnapshot {
    ComputeDynamicOverrides dynamicOverrides{};
    ComputeStretchBillboardConfig stretchBillboard{};
    ComputeFlipbookConfig flipbook{};
    uint64_t configRevision = 0u;
};

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)
#endif

struct ComputeEmitterUniformSnapshot {
    ComputeSimUniformsGpu simUniforms{};
    ComputeDrawUniformsGpu drawUniforms{};
    uint32_t emitterId = 0u;
    uint32_t groupId = 0u;
    uint64_t substepIndex = 0u;
    uint64_t configRevision = 0u;
    bool hasCascadeLevelParams = false;
    ComputeCascadeLevelDispatchParams cascadeLevelParams{};
};

struct ComputeGroupUniformSnapshot {
    FixedArray<ComputeSimUniformsGpu, kMaxComputeEmittersPerEffect> simUniforms{};
    FixedArray<ComputeDrawUniformsGpu, kMaxComputeEmittersPerEffect> drawUniforms{};
    FixedArray<uint32_t, kMaxComputeEmittersPerEffect> emitterIds{};
    uint32_t groupId = 0u;
    uint32_t memberCount = 0u;
    uint64_t substepIndex = 0u;
    uint64_t configRevision = 0u;
};

struct ComputeEmitterViewportDraw {
    ComputeSimUniformsGpu simUniforms{};
    ComputeDrawUniformsGpu drawUniforms{};
    uint32_t emitterId = 0u;
    uint32_t groupId = 0u;
    ComputeExecutionPath executionPath = ComputeExecutionPath::None;
    ComputeDrawMode drawMode = ComputeDrawMode::None;
    ComputeDirectDrawDescriptor directDraw{};
    ComputeIndirectDrawDescriptor indirectDraw{};
    bool hasTrailStrip = false;
    ComputeTrailStripOutput trailStrip;
    ComputeVisibleListResult visibleList;

    ComputeEmitterViewportDraw() noexcept = default;
    ~ComputeEmitterViewportDraw() = default;
    ComputeEmitterViewportDraw(const ComputeEmitterViewportDraw&) = delete;
    ComputeEmitterViewportDraw& operator=(const ComputeEmitterViewportDraw&) = delete;
    ComputeEmitterViewportDraw(ComputeEmitterViewportDraw&&) noexcept = default;
    ComputeEmitterViewportDraw& operator=(ComputeEmitterViewportDraw&&) noexcept = default;
};

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

struct ComputeViewportOutput {
    uint16_t viewportId = 1u;
    uint64_t committedStep = 0u;
    uint64_t submitId = 0u;
    uint64_t deviceGeneration = 0u;
    bool isMirrorUi = false;
    Array<ComputeEmitterViewportDraw> emitterDraws;

    ComputeViewportOutput() noexcept = default;
    ~ComputeViewportOutput() = default;
    ComputeViewportOutput(const ComputeViewportOutput&) = delete;
    ComputeViewportOutput& operator=(const ComputeViewportOutput&) = delete;
    ComputeViewportOutput(ComputeViewportOutput&&) noexcept = default;
    ComputeViewportOutput& operator=(ComputeViewportOutput&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator) noexcept;
    void Clear() noexcept;
};

enum class ComputeRuntimeDeviceState : uint8_t {
    Uninitialized = 0u,
    Ready = 1u,
    PresentPending = 2u, // Simulation submitted & accepted; only presentation needs re-recording
    DeviceLost = 3u,
};

struct ComputeRoundFaultInjection {
    bool failBeforeSubmit = false;
    bool failPresentAfterSubmit = false;
    bool omitVsReadBarrier = false;
    bool omitIndirectBarrier = false;
};

struct ComputeRoundResult {
    uint64_t startStep = 0u;
    uint64_t endStep = 0u;
    uint64_t submitId = 0u;
    uint64_t advanceSeq = 0u;
    rhi::SubmissionToken submissionToken{};
    uint32_t substepsExecuted = 0u;
    bool simulationCommitted = false;
    bool presentationSucceeded = true;
};

// Bridge descriptor for Runtime2D vfx_canvas_output integration (zero coupling to Renderer2D).
struct ComputeCanvasBridgeDescriptor {
    uint64_t worldKey = 0u;
    uint64_t instanceId = 0u;
    uint32_t playGeneration = 0u;
    uint64_t deviceGeneration = 0u;
    uint64_t committedStep = 0u;
    uint64_t submitId = 0u;
    ComputeRuntimeDeviceState deviceState = ComputeRuntimeDeviceState::Uninitialized;
    const ComputeEffectPlanReport* planReport = nullptr;
};

// Stateful GPU Compute Particle Runtime (P19).
// Manages dependency-group-locked emitters, double-buffered StatePageBuffers, hierarchical prefix scan,
// stable compaction, bounded sub-emitter cascade, resident trail/ribbon history, drain latch + delayed
// async confirmation, direct & indirect draw descriptors, and continuous device-lost recovery.
class ComputeParticleRuntime {
public:
    ComputeParticleRuntime() noexcept = default;
    ~ComputeParticleRuntime() { Reset(); }
    ComputeParticleRuntime(const ComputeParticleRuntime&) = delete;
    ComputeParticleRuntime& operator=(const ComputeParticleRuntime&) = delete;
    ComputeParticleRuntime(ComputeParticleRuntime&&) noexcept = default;
    ComputeParticleRuntime& operator=(ComputeParticleRuntime&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, const ComputeEffectRuntimeDesc& desc,
                                          const ComputeDeviceCapabilities& caps) noexcept;
    void Reset() noexcept;

    // Executes step 0 initial burst/samples (idempotent; must be called once or implicitly on first Advance).
    [[nodiscard]] Result<ComputeRoundResult> InitializeStepZero(Vec2 initialAnchor = Vec2(0.0f, 0.0f)) noexcept;

    // Advances 0, 1, or N substeps as a SINGLE atomic submission unit.
    // - substepCount == 0: zero simulation mutation, still polls summaries & allows redraw.
    // - anchorAtTime: optional linear anchor trajectory (anchorSamples at step boundaries or fallback linear anchor).
    [[nodiscard]] Result<ComputeRoundResult> AdvanceSubsteps(
        uint32_t substepCount, Span<const ComputeAnchorSample> stepBoundaryAnchors,
        const ComputeRoundFaultInjection& fault = ComputeRoundFaultInjection{}) noexcept;

    // Re-records presentation after a post-submit Present failure WITHOUT re-simulating.
    [[nodiscard]] Result<void> RetryPresentationOnly() noexcept;

    // Pure read-only per-viewport extraction (never mutates simulation state, RNG, or sample counts!).
    [[nodiscard]] Result<void> ExtractForViewport(const ComputeViewportRequest& request,
                                                  ComputeViewportOutput& outOutput,
                                                  const ComputeRoundFaultInjection& fault = ComputeRoundFaultInjection{}) const noexcept;

    // Polls async drain summary completion (works on zero-step / hidden window).
    // Returns true ONLY on the exact single notification transition.
    [[nodiscard]] bool PollDrainCompletion(uint64_t completedFenceValue, uint64_t& outCompletedStep,
                                           bool retryPendingSummarySubmit = true) noexcept;

    // Cancels playback before drain confirmation arrives (0 completion notifications).
    void Cancel() noexcept;

    // Resets simulation & drain latches for a new playGeneration with optional quality-tier emission scaling
    // (0=Minimal 25%, 1=Low 50%, 2=Medium 75%, 3=High 100%). Rejects old-playGeneration late tickets cleanly
    // without emitting duplicate completion notifications. Refuses reuse while PresentPending or DeviceLost.
    [[nodiscard]] Result<void> ReplayWithNewPlayGeneration(uint32_t newPlayGeneration,
                                                           uint32_t qualityTier = 3u) noexcept;

    // Guarded slot reuse requiring completion/cancel, resolved presentation, and GPU fence retirement.
    // Prevents stale slot reuse on delayed completion or failed draw after compute dispatch.
    [[nodiscard]] SlotReuseSafetyReport CheckSlotReuseSafety(uint64_t completedFenceValue) const noexcept;
    [[nodiscard]] Result<void> TryReuseSlotWithFenceCheck(uint32_t newPlayGeneration, uint64_t completedFenceValue,
                                                          uint32_t qualityTier = 3u) noexcept;
    [[nodiscard]] uint32_t ActiveQualityTier() const noexcept { return m_qualityTier; }

    // Injects device loss (invalidates old-device tickets, preserves bounded input history).
    void MarkDeviceLost() noexcept;

    // Rebuilds capabilities/resources on new deviceGeneration and replays bounded history to committedStep
    // with external notifications suppressed. If failLastPipelineRebuild is true, stays DeviceLost & retryable.
    [[nodiscard]] Result<void> RebuildAndRecover(const ComputeDeviceCapabilities& newCaps,
                                                 bool failLastPipelineRebuild = false) noexcept;

    // Transactional per-instance dynamic override, stretch-billboard, and flipbook atlas configuration.
    // All SetInstance* APIs validate inputs immediately and stage without mutating committed state.
    // Staged changes stay invisible to committed snapshots and zero-step AdvanceSubsteps(0) until
    // CommitInstanceConfig() or a successful AdvanceSubsteps(N > 0); RollbackInstanceConfig() or a
    // pre-submit step failure leaves committed state and playGeneration completely untouched.
    [[nodiscard]] Result<void> SetInstanceDynamicOverrides(const ComputeDynamicOverrides& overrides) noexcept;
    [[nodiscard]] Result<void> SetInstanceStretchBillboard(const ComputeStretchBillboardConfig& config) noexcept;
    [[nodiscard]] Result<void> SetInstanceFlipbook(const ComputeFlipbookConfig& config) noexcept;
    [[nodiscard]] Result<void> CommitInstanceConfig() noexcept;
    void RollbackInstanceConfig() noexcept;

    [[nodiscard]] bool HasStagedInstanceConfig() const noexcept { return m_hasStagedConfig; }
    [[nodiscard]] uint64_t InstanceConfigRevision() const noexcept { return m_committedConfig.configRevision; }
    [[nodiscard]] const ComputeInstanceConfigSnapshot& CommittedInstanceConfig() const noexcept {
        return m_committedConfig;
    }
    [[nodiscard]] const ComputeInstanceConfigSnapshot& StagedInstanceConfig() const noexcept {
        return m_stagedConfig;
    }
    [[nodiscard]] const ComputeDynamicOverrides& CommittedDynamicOverrides() const noexcept {
        return m_committedConfig.dynamicOverrides;
    }
    [[nodiscard]] const ComputeStretchBillboardConfig& CommittedStretchBillboard() const noexcept {
        return m_committedConfig.stretchBillboard;
    }
    [[nodiscard]] const ComputeFlipbookConfig& CommittedFlipbook() const noexcept {
        return m_committedConfig.flipbook;
    }

    // 2-level death-cascade dispatch bounds configuration and inspection.
    [[nodiscard]] Result<void> SetCascadeDispatchLimits(const ComputeCascadeDispatchLimits& limits) noexcept;
    [[nodiscard]] const ComputeCascadeDispatchLimits& CascadeDispatchLimits() const noexcept {
        return m_cascadeDispatchLimits;
    }
    [[nodiscard]] const ComputeCascadeDispatchPlan& LastRoundCascadeDispatchPlan() const noexcept {
        return m_lastRoundCascadePlan;
    }
    [[nodiscard]] uint64_t LastRoundCascadeSubstep() const noexcept { return m_lastRoundCascadeSubstep; }

    // Packed 128B ComputeSimUniformsGpu and 96B ComputeDrawUniformsGpu snapshots per emitter and per group.
    [[nodiscard]] Span<const ComputeEmitterUniformSnapshot> EmitterUniformSnapshots() const noexcept {
        return m_emitterUniformSnapshots.AsSpan();
    }
    [[nodiscard]] Span<const ComputeGroupUniformSnapshot> GroupUniformSnapshots() const noexcept {
        return m_groupUniformSnapshots.AsSpan();
    }
    [[nodiscard]] const ComputeEmitterUniformSnapshot* TryGetEmitterUniformSnapshot(uint32_t emitterId) const noexcept;
    [[nodiscard]] const ComputeGroupUniformSnapshot* TryGetGroupUniformSnapshot(uint32_t groupId) const noexcept;
    [[nodiscard]] Result<void> PackGroupDrawUniformsForViewport(
        uint32_t groupId, const ComputeViewportRequest& request, ComputeGroupUniformSnapshot& outSnapshot) const noexcept;

    // Inspection & verification accessors.
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] ComputeRuntimeDeviceState DeviceState() const noexcept { return m_deviceState; }
    [[nodiscard]] uint64_t CommittedStep() const noexcept { return m_committedStep; }
    [[nodiscard]] uint64_t LastSubmitId() const noexcept { return m_submitId; }
    [[nodiscard]] uint64_t ActiveDeviceGeneration() const noexcept { return m_caps.deviceGeneration; }
    [[nodiscard]] const ComputeGroupGraphResult& GroupGraph() const noexcept { return m_groupGraph; }
    [[nodiscard]] const ComputeEffectPlanReport& PlanReport() const noexcept { return m_planReport; }
    [[nodiscard]] const ComputeHybridExecutionSchedule& ExecutionSchedule() const noexcept {
        return m_executionSchedule;
    }
    [[nodiscard]] const ComputeCascadeStats& CascadeStats() const noexcept { return m_cascadeStats; }
    [[nodiscard]] const DrainCompletionCoordinator& DrainCoordinator() const noexcept { return m_drainCoordinator; }
    [[nodiscard]] DrainCompletionCoordinator& MutableDrainCoordinator() noexcept { return m_drainCoordinator; }

    [[nodiscard]] uint32_t EmitterCount() const noexcept { return static_cast<uint32_t>(m_emitters.Size()); }
    [[nodiscard]] const StatePageBuffer* TryGetCommittedPage(uint32_t emitterId) const noexcept;
    [[nodiscard]] const ComputeTrailHistoryPage* TryGetCommittedTrail(uint32_t emitterId) const noexcept;
    [[nodiscard]] uint64_t TotalDroppedForEmitter(uint32_t emitterId) const noexcept;
    [[nodiscard]] uint64_t TotalAcceptedForEmitter(uint32_t emitterId) const noexcept;

    [[nodiscard]] Span<const ComputeDispatchRecord> LastRoundDispatches() const noexcept {
        return m_lastRoundDispatches.AsSpan();
    }
    [[nodiscard]] Span<const ComputeBarrierRecord> LastRoundBarriers() const noexcept {
        return m_lastRoundBarriers.AsSpan();
    }
    [[nodiscard]] uint64_t ComputeCommittedStateDigest(uint64_t seed = 0u) const noexcept;
    [[nodiscard]] ComputeCanvasBridgeDescriptor BuildCanvasBridgeDescriptor() const noexcept;

private:
    struct EmitterState {
        ComputeEmitterRuntimeDesc desc{};
        uint32_t groupId = 0u;
        uint32_t expireStepDelta = 1u;
        uint32_t deathChildCount = 0u;
        FixedArray<uint32_t, kMaxComputeEmittersPerEffect> deathChildEmitterIds{};
        FixedArray<uint32_t, kMaxComputeEmittersPerEffect> deathChildSpawnCounts{};
        FixedArray<float, kMaxComputeEmittersPerEffect> deathChildInheritVelocities{};
        uint8_t cascadeDepth = 0u;

        StatePageLayout layout{};
        StatePageBuffer committedPage;
        StatePageBuffer candidatePageA;
        StatePageBuffer candidatePageB;

        ComputeTrailHistoryPage committedTrail;
        ComputeTrailHistoryPage candidateTrail;

        rhi::BufferHandle stateBufferHandle{};
        rhi::BufferHandle visibleBufferHandle{};
        rhi::BufferHandle indirectBufferHandle{};

        uint64_t committedTotalDropped = 0u;
        uint64_t candidateTotalDropped = 0u;
        double committedRateResidual = 0.0;
        double candidateRateResidual = 0.0;
        uint32_t committedLastSpawnCount = 0u;
        uint32_t candidateLastSpawnCount = 0u;
        bool committedHasCascadeLevel = false;
        bool candidateHasCascadeLevel = false;
        ComputeCascadeLevelDispatchParams committedCascadeLevelParams{};
        ComputeCascadeLevelDispatchParams candidateCascadeLevelParams{};
        FixedArray<uint32_t, kMaxComputeBurstsPerEmitter> baseBurstCounts{};
        FixedArray<uint32_t, kMaxComputeBurstsPerEmitter> committedBurstCyclesFired{};
        FixedArray<uint32_t, kMaxComputeBurstsPerEmitter> candidateBurstCyclesFired{};

        EmitterState() noexcept = default;
        ~EmitterState() = default;
        EmitterState(const EmitterState&) = delete;
        EmitterState& operator=(const EmitterState&) = delete;
        EmitterState(EmitterState&&) noexcept = default;
        EmitterState& operator=(EmitterState&&) noexcept = default;
    };

    [[nodiscard]] Result<void> ExecuteSingleSubstepOnCandidates(
        uint64_t targetStep, Vec2 prevAnchor, Vec2 curAnchor, bool useCandidateAAsRead,
        bool recordDiagnostics, const ComputeDynamicOverrides& activeOverrides,
        Array<ComputeDispatchRecord>& dispatches, Array<ComputeBarrierRecord>& barriers,
        ComputeCascadeStats& cascadeStats, ComputeCascadeDispatchPlan& roundCascadePlan,
        uint64_t& roundCascadeSubstep, DrainCompletionCoordinator& drainCoord) noexcept;

    [[nodiscard]] Result<void> BuildUniformSnapshots(
        const ComputeInstanceConfigSnapshot& config, uint64_t substepIndex, bool useCandidateState,
        bool finalCandidateInA, Array<ComputeEmitterUniformSnapshot>& outEmitterSnapshots,
        Array<ComputeGroupUniformSnapshot>& outGroupSnapshots) const noexcept;

    [[nodiscard]] bool EmitterHasFutureEmission(const EmitterState& em, uint64_t currentStep) const noexcept;
    [[nodiscard]] Vec2 LookupAnchorForStep(uint64_t stepIndex) const noexcept;
    void AssignDeviceHandles(uint32_t deviceEpoch) noexcept;
    [[nodiscard]] int32_t FindEmitterIndexById(uint32_t emitterId) const noexcept;
    [[nodiscard]] ComputeEmitterSimParams BuildEmitterSimParams(uint32_t emitterIndex) const noexcept;

    AllocatorContext m_allocator{};
    ComputeDeviceCapabilities m_caps{};
    ComputeGroupGraphResult m_groupGraph{};
    ComputeEffectPlanReport m_planReport{};
    ComputeHybridExecutionSchedule m_executionSchedule{};
    ComputeEffectBudgetLimits m_budgetLimits{};

    uint64_t m_assetGuid = 0u;
    uint64_t m_worldKey = 0u;
    uint64_t m_instanceId = 0u;
    uint32_t m_playGeneration = 0u;
    uint32_t m_qualityTier = 3u;
    uint64_t m_seed = 0u;
    uint32_t m_stepHz = 120u;
    float m_stepDt = 1.0f / 120.0f;
    SimMode m_requestedMode = SimMode::Auto;
    ComputeRecoveryPolicy m_recoveryPolicy = ComputeRecoveryPolicy::Continuous;
    ComputeCascadeLimits m_cascadeLimits{};

    bool m_initialized = false;
    bool m_stepZeroExecuted = false;
    ComputeRuntimeDeviceState m_deviceState = ComputeRuntimeDeviceState::Uninitialized;

    uint64_t m_committedStep = 0u;
    uint64_t m_advanceSeq = 0u;
    uint64_t m_submitId = 0u;
    uint64_t m_contentVersion = 1u;
    Vec2 m_lastCommittedAnchor{0.0f, 0.0f};

    Array<EmitterState> m_emitters;
    Array<ComputeAnchorSample> m_anchorHistory;
    ComputeCascadeStats m_cascadeStats{};
    ComputeCascadeDispatchLimits m_cascadeDispatchLimits{};
    ComputeCascadeDispatchPlan m_lastRoundCascadePlan{};
    uint64_t m_lastRoundCascadeSubstep = 0u;
    DrainCompletionCoordinator m_drainCoordinator{};

    ComputeInstanceConfigSnapshot m_committedConfig{};
    ComputeInstanceConfigSnapshot m_stagedConfig{};
    bool m_hasStagedConfig = false;

    Array<ComputeEmitterUniformSnapshot> m_emitterUniformSnapshots;
    Array<ComputeGroupUniformSnapshot> m_groupUniformSnapshots;

    Array<ComputeDispatchRecord> m_lastRoundDispatches;
    Array<ComputeBarrierRecord> m_lastRoundBarriers;
};

// Convenience builder constructing the exact V01 4-node effect fixture (effect-asset.md §2):
// assetGuid = 0xab00000000000001, seed = 424242, 120 Hz, nodes 10 (halo), 20 (smoke), 30 (sparks), 40 (trail).
void FillCanonicalFourNodeEffectDescs(FixedArray<ComputeEmitterRuntimeDesc, 4>& outEmitters) noexcept;

} // namespace nova::vfx::compute
