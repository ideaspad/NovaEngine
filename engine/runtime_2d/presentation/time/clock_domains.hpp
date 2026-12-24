#pragma once

// P05 4-Domain World Clock Controller & Playback-Root Local Substep Accumulator.
// Implements time-events.md §2, §3.2, §3.3, §6 with exact integer time units and zero float drift.

#include "time_types.hpp"

namespace nova::presentation::time {

struct WorldClockConfig {
    uint64_t session = 1u;
    uint64_t worldKey = 1u;
    uint32_t worldCreationOrder = 0u;
    int64_t fixedStepUnits = kTimeUnitsPer60thSecond;
    int64_t maxFrameDeltaUnits = kTimeUnitsPerSecond / 4; // 0.25 s default
    uint32_t maxFixedSubstepsPerFrame = 4u;
};

// Manages one world's four clock domains:
//   1. FixedUpdate (authoritative committed fixed tick & realtime backlog accumulator)
//   2. Presentation (world visual frame delta; zero on pause, resume baseline reset, exact step, redraw)
//   3. UiUnscaled (unscaled foreground UI delta; continues during manual pause, zero on host block / exact step)
//   4. Instance (per-playback-root local substep accumulator & phase controller)
// Two independent WorldClockController instances isolate World A pause from World B seamlessly.
class WorldClockController {
public:
    WorldClockController() noexcept = default;

    [[nodiscard]] Result<void> Initialize(const WorldClockConfig& config) noexcept;
    void ResetForNewWorld(uint64_t newSession, uint64_t newWorldKey, uint32_t newCreationOrder) noexcept;

    // Lifecycle & pause controls.
    // Manual pause freezes FixedUpdate + Presentation while allowing independent UiUnscaled to advance.
    // Host blocked (background/suspended) freezes ALL foreground domains including UiUnscaled.
    void SetManualPaused(bool paused) noexcept;
    void SetHostBlocked(bool blocked) noexcept;
    void BumpLifecycleRevision() noexcept;

    // Begin a realtime frame (rawDeltaSeconds >= 0; NaN/Inf rejected, negative clamped to 0, > maxFrameDelta clamped).
    // Tick(0.0): adds 0 delta; if fixed-step backlog remains from an interrupted prior batch, schedules remaining
    // fixed steps while visualDeltaUnits == 0 and uiUnscaledDeltaUnits == 0.
    [[nodiscard]] Result<WorldTimeObservation> BeginRealtimeFrame(double rawDeltaSeconds) noexcept;

    // Begin a realtime frame using exact integer time units (preferred for deterministic tests & replays).
    [[nodiscard]] Result<WorldTimeObservation> BeginRealtimeFrameUnits(int64_t rawDeltaUnits) noexcept;

    // Begin an exact-step frame (StepFixedTicks): schedules exact count of fixed steps;
    // visualDeltaUnits == 0, uiUnscaledDeltaUnits == 0, interpolationAlpha == 1.0f.
    [[nodiscard]] Result<WorldTimeObservation> BeginExactStepFrame(uint32_t requestedSteps) noexcept;

    // Begin a zero-delta pure redraw (no Update, no fixed steps, preserves presentationUpdateSeq and remainders).
    [[nodiscard]] WorldTimeObservation BeginRedrawOnly() const noexcept;

    // Fixed-step commit/rollback hooks (called per step in the active batch).
    // Only CommitFixedStep() advances committedTick and deducts fixedStepUnits from the realtime accumulator.
    // RollbackFixedStep() leaves committedTick and accumulator intact so Tick(0) or exact retry can finish.
    [[nodiscard]] Result<uint64_t> CommitFixedStep() noexcept;
    void RollbackFixedStep() noexcept;

    // End the fixed-step batch. Drops excess realtime accumulator ONLY when batchSucceeded == true.
    // Allocates a fresh monotonic presentationUpdateSeq ONLY when entering Update (batchSucceeded == true).
    [[nodiscard]] WorldTimeObservation FinishFixedBatchAndEnterUpdate(bool batchSucceeded) noexcept;

    // Accessors
    [[nodiscard]] uint64_t Session() const noexcept { return m_config.session; }
    [[nodiscard]] uint64_t WorldKey() const noexcept { return m_config.worldKey; }
    [[nodiscard]] uint64_t CommittedTick() const noexcept { return m_committedTick; }
    [[nodiscard]] uint64_t PresentationUpdateSeq() const noexcept { return m_presentationUpdateSeq; }
    [[nodiscard]] int64_t FixedAccumulatorUnits() const noexcept { return m_fixedAccumulatorUnits; }
    [[nodiscard]] uint64_t DroppedOverflowUnits() const noexcept { return m_droppedOverflowUnits; }
    [[nodiscard]] bool ManualPaused() const noexcept { return m_manualPaused; }
    [[nodiscard]] bool HostBlocked() const noexcept { return m_hostBlocked; }
    [[nodiscard]] const WorldTimeObservation& CurrentObservation() const noexcept { return m_currentObservation; }

private:
    [[nodiscard]] float ComputeInterpolationAlpha() const noexcept;

    WorldClockConfig m_config{};
    bool m_initialized = false;
    uint64_t m_committedTick = 0u;
    uint64_t m_presentationUpdateSeq = 0u;
    uint64_t m_lifecycleRevision = 0u;
    uint64_t m_appliedLifecycleRevision = 0u;
    int64_t m_fixedAccumulatorUnits = 0;
    uint64_t m_droppedOverflowUnits = 0u;
    bool m_manualPaused = false;
    bool m_hostBlocked = false;
    bool m_wasPaused = false;
    bool m_wasHostBlocked = false;
    bool m_inRealtimeBatch = false;
    bool m_batchSuppressed = false;
    WorldTimeObservation m_currentObservation{};
};

// ============================================================================
// Playback-Root Local Clock & Substep Accumulator Operations (time-events.md §3.3)
// ============================================================================

[[nodiscard]] Result<void> ValidatePlaybackRoot(const PlaybackRootState& root) noexcept;

// Select the raw domain delta for a playback root from a WorldTimeObservation.
// World mirror instances read Presentation; independent UI instances read UiUnscaled.
[[nodiscard]] int64_t SelectDomainDeltaUnits(const WorldTimeObservation& obs, ClockDomain sourceDomain) noexcept;

// Compute a substep plan for one playback root on a given observation without mutating the root.
// If root.hasConsumedAnySeq && root.lastConsumedSeq == obs.presentationUpdateSeq:
//   returns alreadyConsumed = true, executedSteps = 0 (enables safe multi-extract & group retry).
// If obs.isRedrawOnly || domainDelta == 0 || root.localPaused || root.rateFixed == 0:
//   returns executedSteps = 0 and preserves remainder untouched (never digests backlog!).
[[nodiscard]] Result<SubstepPlan> ComputeSubstepPlan(const PlaybackRootState& root,
                                                     const WorldTimeObservation& obs) noexcept;

// Commit a previously computed SubstepPlan into the playback root (call ONLY after group preflight succeeds).
[[nodiscard]] Result<void> ApplySubstepPlan(PlaybackRootState& root, const SubstepPlan& plan) noexcept;

// Boundary control mutations (applied at turn boundary in stable acceptance order).
[[nodiscard]] Result<void> SetPlaybackRate(PlaybackRootState& root, uint32_t rateFixed) noexcept;
void SetPlaybackLocalPaused(PlaybackRootState& root, bool paused) noexcept;

// Direction change / seek enforce time-events.md §3.3 backlog rule:
// If substepRemainderUnits >= substepUnits (uncleared backlog), rejected with InvalidState unless
// clearBacklogFromCheckpoint == true (explicitly recomputing from verified checkpoint).
[[nodiscard]] Result<void> SetPlaybackDirection(PlaybackRootState& root, PlaybackDirection direction,
                                                bool clearBacklogFromCheckpoint = false) noexcept;
[[nodiscard]] Result<void> SeekPlayback(PlaybackRootState& root, int64_t targetTimeUnits, bool silent,
                                        bool clearBacklogFromCheckpoint = false) noexcept;

// Restart increments playGeneration, resets unwrappedTime/remainder/completedSubsteps to 0,
// and marks pendingBoundaryInit = true so the restart boundary publishes at phase 0 with zero delta.
[[nodiscard]] Result<void> RestartPlayback(PlaybackRootState& root) noexcept;

} // namespace nova::presentation::time
