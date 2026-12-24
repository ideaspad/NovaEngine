#include "clock_domains.hpp"

namespace nova::presentation::time {

Result<void> WorldClockController::Initialize(const WorldClockConfig& config) noexcept {
    if (config.session == 0u || config.worldKey == 0u) {
        return MakeTimeError(ErrorCode::InvalidArgument, "session and worldKey must be non-zero");
    }
    if (config.fixedStepUnits <= 0 || config.maxFrameDeltaUnits <= 0 || config.maxFixedSubstepsPerFrame == 0u) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid clock step or clamp configuration");
    }
    m_config = config;
    m_initialized = true;
    m_committedTick = 0u;
    m_presentationUpdateSeq = 0u;
    m_lifecycleRevision = 0u;
    m_appliedLifecycleRevision = 0u;
    m_fixedAccumulatorUnits = 0;
    m_droppedOverflowUnits = 0u;
    m_manualPaused = false;
    m_hostBlocked = false;
    m_wasPaused = false;
    m_wasHostBlocked = false;
    m_inRealtimeBatch = false;
    m_batchSuppressed = false;
    m_currentObservation = {};
    m_currentObservation.session = config.session;
    m_currentObservation.worldKey = config.worldKey;
    m_currentObservation.worldCreationOrder = config.worldCreationOrder;
    m_currentObservation.fixedStepUnits = config.fixedStepUnits;
    return Result<void>::Success();
}

void WorldClockController::ResetForNewWorld(uint64_t newSession, uint64_t newWorldKey,
                                            uint32_t newCreationOrder) noexcept {
    m_config.session = newSession;
    m_config.worldKey = newWorldKey;
    m_config.worldCreationOrder = newCreationOrder;
    m_committedTick = 0u;
    m_presentationUpdateSeq = 0u;
    m_lifecycleRevision = 0u;
    m_appliedLifecycleRevision = 0u;
    m_fixedAccumulatorUnits = 0;
    m_droppedOverflowUnits = 0u;
    m_manualPaused = false;
    m_hostBlocked = false;
    m_wasPaused = false;
    m_wasHostBlocked = false;
    m_inRealtimeBatch = false;
    m_batchSuppressed = false;
    m_currentObservation = {};
    m_currentObservation.session = newSession;
    m_currentObservation.worldKey = newWorldKey;
    m_currentObservation.worldCreationOrder = newCreationOrder;
    m_currentObservation.fixedStepUnits = m_config.fixedStepUnits;
}

void WorldClockController::SetManualPaused(bool paused) noexcept {
    if (m_manualPaused != paused) {
        m_manualPaused = paused;
        ++m_lifecycleRevision;
    }
}

void WorldClockController::SetHostBlocked(bool blocked) noexcept {
    if (m_hostBlocked != blocked) {
        m_hostBlocked = blocked;
        if (blocked) {
            m_wasHostBlocked = true;
        }
        ++m_lifecycleRevision;
    }
}

void WorldClockController::BumpLifecycleRevision() noexcept {
    ++m_lifecycleRevision;
}

float WorldClockController::ComputeInterpolationAlpha() const noexcept {
    if (m_config.fixedStepUnits <= 0 || m_fixedAccumulatorUnits <= 0) {
        return 0.0f;
    }
    const double ratio =
        static_cast<double>(m_fixedAccumulatorUnits) / static_cast<double>(m_config.fixedStepUnits);
    if (ratio <= 0.0) {
        return 0.0f;
    }
    if (ratio >= 1.0) {
        return 1.0f;
    }
    return static_cast<float>(ratio);
}

Result<WorldTimeObservation> WorldClockController::BeginRealtimeFrame(double rawDeltaSeconds) noexcept {
    if (!m_initialized) {
        return MakeTimeError(ErrorCode::InvalidState, "WorldClockController not initialized");
    }
    if (!isfinite(rawDeltaSeconds)) {
        return MakeTimeError(ErrorCode::InvalidArgument, "non-finite frame delta");
    }
    if (rawDeltaSeconds < 0.0) {
        rawDeltaSeconds = 0.0;
    }
    // Clamp extremely large finite deltas before integer conversion to avoid overflow.
    const double maxSec = TimeUnitsToSeconds(m_config.maxFrameDeltaUnits);
    int64_t rawUnits = 0;
    uint64_t overflowDrop = 0u;
    if (rawDeltaSeconds > maxSec) {
        const Result<int64_t> fullUnits = SecondsToTimeUnits(rawDeltaSeconds);
        if (fullUnits.IsOk()) {
            rawUnits = fullUnits.Value();
        } else {
            rawUnits = m_config.maxFrameDeltaUnits;
            overflowDrop = static_cast<uint64_t>(m_config.maxFrameDeltaUnits);
        }
    } else {
        const Result<int64_t> converted = SecondsToTimeUnits(rawDeltaSeconds);
        if (converted.IsErr()) {
            return converted.GetError();
        }
        rawUnits = converted.Value();
    }
    Result<WorldTimeObservation> obs = BeginRealtimeFrameUnits(rawUnits);
    if (obs.IsOk() && overflowDrop > 0u && !m_batchSuppressed) {
        uint64_t nextDrop = 0u;
        if (CheckedAddU64(m_droppedOverflowUnits, overflowDrop, nextDrop)) {
            m_droppedOverflowUnits = nextDrop;
            m_currentObservation.droppedOverflowUnits = nextDrop;
            obs.Value().droppedOverflowUnits = nextDrop;
        }
    }
    return obs;
}

Result<WorldTimeObservation> WorldClockController::BeginRealtimeFrameUnits(int64_t rawDeltaUnits) noexcept {
    if (!m_initialized) {
        return MakeTimeError(ErrorCode::InvalidState, "WorldClockController not initialized");
    }
    const int64_t nonNegDelta = rawDeltaUnits < 0 ? 0 : rawDeltaUnits;
    int64_t clampedDelta = nonNegDelta;
    int64_t clampDropped = 0;
    if (clampedDelta > m_config.maxFrameDeltaUnits) {
        clampDropped = clampedDelta - m_config.maxFrameDeltaUnits;
        clampedDelta = m_config.maxFrameDeltaUnits;
    }

    const bool paused = m_manualPaused || m_hostBlocked;
    bool suppressed = false;
    bool baselineReset = false;
    bool suppressUiForHostResume = false;

    if (paused) {
        suppressed = true;
        m_fixedAccumulatorUnits = 0;
        m_wasPaused = true;
        if (m_hostBlocked) {
            m_wasHostBlocked = true;
        } else if (m_wasHostBlocked) {
            // First foreground frame returning from host block while still manually paused:
            // suppress background dt from UI/wall here and consume m_wasHostBlocked so later
            // manual pause frames and manual unpause keep foreground UI flowing cleanly.
            suppressUiForHostResume = true;
            baselineReset = true;
            m_wasHostBlocked = false;
        }
        m_appliedLifecycleRevision = m_lifecycleRevision;
    } else if (m_wasPaused || m_wasHostBlocked || m_appliedLifecycleRevision != m_lifecycleRevision) {
        // First realtime frame after resume / lifecycle revision change resets baseline (time-events.md §2 & §6).
        suppressed = true;
        baselineReset = true;
        suppressUiForHostResume = m_wasHostBlocked;
        m_fixedAccumulatorUnits = 0;
        m_wasPaused = false;
        m_wasHostBlocked = false;
        m_appliedLifecycleRevision = m_lifecycleRevision;
    }

    // UI unscaled time continues during manual pause & manual-resume baseline-reset frame,
    // but is zero while host-blocked and on the first baseline-reset frame returning from host block
    // so background intervals never feed foreground UI or wall clocks (time-events.md §2).
    const bool suppressForegroundWall = m_hostBlocked || suppressUiForHostResume;
    const int64_t uiDelta = suppressForegroundWall ? 0 : clampedDelta;
    const int64_t visualDelta = suppressed ? 0 : clampedDelta;

    uint32_t scheduledSteps = 0u;
    if (!suppressed) {
        int64_t candidateAcc = 0;
        if (!CheckedAdd(m_fixedAccumulatorUnits, visualDelta, candidateAcc)) {
            return MakeTimeError(ErrorCode::Overflow, "fixed accumulator overflow");
        }
        const int64_t availableSteps = candidateAcc / m_config.fixedStepUnits;
        const uint64_t maxSub = static_cast<uint64_t>(m_config.maxFixedSubstepsPerFrame);
        const uint64_t cappedSteps =
            static_cast<uint64_t>(availableSteps) < maxSub ? static_cast<uint64_t>(availableSteps) : maxSub;
        if (cappedSteps > UINT64_MAX - m_committedTick) {
            return MakeTimeError(ErrorCode::Overflow, "committed tick overflow");
        }
        scheduledSteps = static_cast<uint32_t>(cappedSteps);
        m_fixedAccumulatorUnits = candidateAcc;
        if (clampDropped > 0) {
            uint64_t nextDrop = 0u;
            if (CheckedAddU64(m_droppedOverflowUnits, static_cast<uint64_t>(clampDropped), nextDrop)) {
                m_droppedOverflowUnits = nextDrop;
            }
        }
    }

    m_inRealtimeBatch = true;
    m_batchSuppressed = suppressed;

    WorldTimeObservation obs{};
    obs.session = m_config.session;
    obs.worldKey = m_config.worldKey;
    obs.worldCreationOrder = m_config.worldCreationOrder;
    obs.lastCommittedTick = m_committedTick;
    obs.lifecycleGeneration = m_lifecycleRevision;
    obs.presentationUpdateSeq = m_presentationUpdateSeq;
    obs.fixedStepUnits = m_config.fixedStepUnits;
    obs.visualDeltaUnits = visualDelta;
    obs.uiUnscaledDeltaUnits = uiDelta;
    obs.wallDeltaUnits = suppressForegroundWall ? 0 : clampedDelta;
    obs.interpolationAlpha = ComputeInterpolationAlpha();
    obs.worldPaused = m_manualPaused;
    obs.hostBlocked = m_hostBlocked;
    obs.exactStepMode = false;
    obs.baselineResetFrame = baselineReset;
    obs.isRedrawOnly = false;
    obs.droppedOverflowUnits = m_droppedOverflowUnits;
    obs.scheduledFixedSteps = scheduledSteps;

    m_currentObservation = obs;
    return Result<WorldTimeObservation>::Success(obs);
}

Result<WorldTimeObservation> WorldClockController::BeginExactStepFrame(uint32_t requestedSteps) noexcept {
    if (!m_initialized) {
        return MakeTimeError(ErrorCode::InvalidState, "WorldClockController not initialized");
    }
    const bool paused = m_manualPaused || m_hostBlocked;
    const uint32_t effectiveSteps = paused ? 0u : requestedSteps;
    if (static_cast<uint64_t>(effectiveSteps) > UINT64_MAX - m_committedTick) {
        return MakeTimeError(ErrorCode::Overflow, "exact step tick overflow");
    }

    m_inRealtimeBatch = false;
    m_batchSuppressed = paused;

    WorldTimeObservation obs{};
    obs.session = m_config.session;
    obs.worldKey = m_config.worldKey;
    obs.worldCreationOrder = m_config.worldCreationOrder;
    obs.lastCommittedTick = m_committedTick;
    obs.lifecycleGeneration = m_lifecycleRevision;
    obs.presentationUpdateSeq = m_presentationUpdateSeq;
    obs.fixedStepUnits = m_config.fixedStepUnits;
    obs.visualDeltaUnits = 0;      // Exact stepping: zero Visual delta
    obs.uiUnscaledDeltaUnits = 0;  // Exact stepping: zero UI delta
    obs.wallDeltaUnits = 0;
    obs.interpolationAlpha = 1.0f; // Exact committed tick presentation
    obs.worldPaused = m_manualPaused;
    obs.hostBlocked = m_hostBlocked;
    obs.exactStepMode = true;
    obs.baselineResetFrame = false;
    obs.isRedrawOnly = false;
    obs.droppedOverflowUnits = m_droppedOverflowUnits;
    obs.scheduledFixedSteps = effectiveSteps;

    m_currentObservation = obs;
    return Result<WorldTimeObservation>::Success(obs);
}

WorldTimeObservation WorldClockController::BeginRedrawOnly() const noexcept {
    WorldTimeObservation obs = m_currentObservation;
    obs.lastCommittedTick = m_committedTick;
    obs.presentationUpdateSeq = m_presentationUpdateSeq;
    obs.visualDeltaUnits = 0;
    obs.uiUnscaledDeltaUnits = 0;
    obs.wallDeltaUnits = 0;
    obs.worldPaused = m_manualPaused;
    obs.hostBlocked = m_hostBlocked;
    obs.baselineResetFrame = false;
    obs.scheduledFixedSteps = 0u;
    obs.isRedrawOnly = true;
    return obs;
}

Result<uint64_t> WorldClockController::CommitFixedStep() noexcept {
    if (!m_initialized) {
        return MakeTimeError(ErrorCode::InvalidState, "WorldClockController not initialized");
    }
    if (m_committedTick == UINT64_MAX) {
        return MakeTimeError(ErrorCode::Overflow, "committed tick overflow");
    }
    if (m_inRealtimeBatch && !m_batchSuppressed) {
        if (m_fixedAccumulatorUnits >= m_config.fixedStepUnits) {
            m_fixedAccumulatorUnits -= m_config.fixedStepUnits;
        }
    }
    ++m_committedTick;
    m_currentObservation.lastCommittedTick = m_committedTick;
    m_currentObservation.interpolationAlpha =
        m_currentObservation.exactStepMode ? 1.0f : ComputeInterpolationAlpha();
    return Result<uint64_t>::Success(m_committedTick);
}

void WorldClockController::RollbackFixedStep() noexcept {
    // Intentionally preserves m_committedTick and m_fixedAccumulatorUnits so Tick(0) or exact retry can finish.
    m_currentObservation.lastCommittedTick = m_committedTick;
    m_currentObservation.interpolationAlpha =
        m_currentObservation.exactStepMode ? 1.0f : ComputeInterpolationAlpha();
}

WorldTimeObservation WorldClockController::FinishFixedBatchAndEnterUpdate(bool batchSucceeded) noexcept {
    if (batchSucceeded && m_inRealtimeBatch && !m_batchSuppressed &&
        m_fixedAccumulatorUnits >= m_config.fixedStepUnits) {
        const int64_t remainder = m_fixedAccumulatorUnits % m_config.fixedStepUnits;
        const int64_t dropped = m_fixedAccumulatorUnits - remainder;
        uint64_t nextDrop = 0u;
        if (dropped > 0 && CheckedAddU64(m_droppedOverflowUnits, static_cast<uint64_t>(dropped), nextDrop)) {
            m_droppedOverflowUnits = nextDrop;
        }
        m_fixedAccumulatorUnits = remainder;
    }

    if (batchSucceeded) {
        // Assign a monotonic presentation update sequence number only when entering Update.
        ++m_presentationUpdateSeq;
    }

    m_currentObservation.lastCommittedTick = m_committedTick;
    m_currentObservation.presentationUpdateSeq = m_presentationUpdateSeq;
    m_currentObservation.droppedOverflowUnits = m_droppedOverflowUnits;
    m_currentObservation.interpolationAlpha =
        m_currentObservation.exactStepMode ? 1.0f : ComputeInterpolationAlpha();
    return m_currentObservation;
}

// ============================================================================
// Playback-Root Local Clock & Substep Accumulator
// ============================================================================

Result<void> ValidatePlaybackRoot(const PlaybackRootState& root) noexcept {
    if (!root.id.IsValid()) {
        return MakeTimeError(ErrorCode::InvalidHandle, "invalid PlaybackRootId");
    }
    if (root.sourceDomain != ClockDomain::Presentation && root.sourceDomain != ClockDomain::UiUnscaled) {
        return MakeTimeError(ErrorCode::InvalidArgument, "playback root domain must be Presentation or UiUnscaled");
    }
    if (root.substepUnits <= 0) {
        return MakeTimeError(ErrorCode::InvalidArgument, "substepUnits must be positive");
    }
    if (root.maxSubstepsPerTurn == 0u) {
        return MakeTimeError(ErrorCode::InvalidArgument, "maxSubstepsPerTurn must be >= 1");
    }
    if (root.rateFixed > kMaxPlaybackRateFixed) {
        return MakeTimeError(ErrorCode::InvalidArgument, "rateFixed exceeds max");
    }
    if (root.substepRemainderUnits < 0) {
        return MakeTimeError(ErrorCode::InvalidState, "negative substep remainder");
    }
    if (root.maxBacklogUnits < 0) {
        return MakeTimeError(ErrorCode::InvalidArgument, "negative maxBacklogUnits");
    }
    if (root.scaleFractionRemainder >= kRateScale) {
        return MakeTimeError(ErrorCode::InvalidState, "invalid scaleFractionRemainder");
    }
    return Result<void>::Success();
}

int64_t SelectDomainDeltaUnits(const WorldTimeObservation& obs, ClockDomain sourceDomain) noexcept {
    if (obs.isRedrawOnly) {
        return 0;
    }
    if (sourceDomain == ClockDomain::Presentation) {
        return obs.visualDeltaUnits;
    }
    if (sourceDomain == ClockDomain::UiUnscaled) {
        return obs.uiUnscaledDeltaUnits;
    }
    return 0;
}

Result<SubstepPlan> ComputeSubstepPlan(const PlaybackRootState& root, const WorldTimeObservation& obs) noexcept {
    const Result<void> valid = ValidatePlaybackRoot(root);
    if (valid.IsErr()) {
        return valid.GetError();
    }
    if (obs.session != root.id.session || obs.worldKey != root.id.worldKey) {
        return MakeTimeError(ErrorCode::CrossContext, "world observation does not match playback root");
    }

    SubstepPlan plan{};
    plan.updateSeq = obs.presentationUpdateSeq;
    plan.newRemainderUnits = root.substepRemainderUnits;
    plan.newScaleFractionRemainder = root.scaleFractionRemainder;
    plan.analyticInterpolationRemainderUnits =
        root.substepRemainderUnits < root.substepUnits ? root.substepRemainderUnits : (root.substepUnits - 1);
    plan.hasBacklog = root.substepRemainderUnits >= root.substepUnits;

    // Pure redraw is strictly read-only: never mutates root state or marks presentationUpdateSeq consumed.
    if (obs.isRedrawOnly) {
        plan.alreadyConsumed = true;
        return Result<SubstepPlan>::Success(plan);
    }

    // Already consumed this presentationUpdateSeq -> reuse published output without advancing again.
    if (root.hasConsumedAnySeq && root.lastConsumedSeq == obs.presentationUpdateSeq) {
        plan.alreadyConsumed = true;
        return Result<SubstepPlan>::Success(plan);
    }

    // Inactive, newly created/restarted/seeked boundary, local pause, zero rate, or zero delta:
    // NEVER digest pending backlog!
    const int64_t domainDelta = SelectDomainDeltaUnits(obs, root.sourceDomain);
    if (!root.active || root.pendingBoundaryInit || root.localPaused || root.rateFixed == kRateZero ||
        domainDelta <= 0) {
        return Result<SubstepPlan>::Success(plan);
    }

    uint32_t nextScaleRem = root.scaleFractionRemainder;
    const Result<int64_t> scaled =
        ScaleDeltaUnitsWithRemainderChecked(domainDelta, root.rateFixed, root.scaleFractionRemainder, nextScaleRem);
    if (scaled.IsErr()) {
        return scaled.GetError();
    }
    plan.scaledDeltaUnits = scaled.Value();
    plan.newScaleFractionRemainder = nextScaleRem;

    int64_t totalUnits = 0;
    if (!CheckedAdd(root.substepRemainderUnits, plan.scaledDeltaUnits, totalUnits)) {
        return MakeTimeError(ErrorCode::Overflow, "substep accumulator overflow");
    }

    // Enforce asset-declared backlog ceiling without silently dropping events (time-events.md §3.3).
    if (root.maxBacklogUnits > 0 && totalUnits > root.maxBacklogUnits) {
        return MakeTimeError(ErrorCode::QuotaExceeded, "substep backlog exceeds asset ceiling");
    }

    const int64_t desiredI64 = totalUnits / root.substepUnits;
    if (desiredI64 < 0 || static_cast<uint64_t>(desiredI64) > UINT32_MAX) {
        return MakeTimeError(ErrorCode::Overflow, "desired substep count overflow");
    }
    plan.desiredSteps = static_cast<uint32_t>(desiredI64);
    plan.executedSteps =
        plan.desiredSteps < root.maxSubstepsPerTurn ? plan.desiredSteps : root.maxSubstepsPerTurn;

    int64_t consumedUnits = 0;
    if (!CheckedMul(static_cast<int64_t>(plan.executedSteps), root.substepUnits, consumedUnits)) {
        return MakeTimeError(ErrorCode::Overflow, "consumed substep units overflow");
    }
    plan.newRemainderUnits = totalUnits - consumedUnits;
    plan.hasBacklog = plan.newRemainderUnits >= root.substepUnits;
    plan.analyticInterpolationRemainderUnits =
        plan.newRemainderUnits < root.substepUnits ? plan.newRemainderUnits : (root.substepUnits - 1);

    if (plan.executedSteps > 0u) {
        if (static_cast<uint64_t>(plan.executedSteps) > UINT64_MAX - root.completedSubsteps) {
            return MakeTimeError(ErrorCode::Overflow, "completedSubsteps overflow");
        }
        plan.firstStep = root.completedSubsteps + 1u;
        plan.lastStep = root.completedSubsteps + static_cast<uint64_t>(plan.executedSteps);
    }

    return Result<SubstepPlan>::Success(plan);
}

Result<void> ApplySubstepPlan(PlaybackRootState& root, const SubstepPlan& plan) noexcept {
    if (plan.alreadyConsumed) {
        return Result<void>::Success();
    }
    int64_t nextUnwrapped = root.unwrappedTimeUnits;
    if (plan.scaledDeltaUnits > 0) {
        const int64_t signedDelta =
            root.direction == PlaybackDirection::Forward ? plan.scaledDeltaUnits : -plan.scaledDeltaUnits;
        if (!CheckedAdd(root.unwrappedTimeUnits, signedDelta, nextUnwrapped)) {
            return MakeTimeError(ErrorCode::Overflow, "unwrappedTimeUnits overflow");
        }
    }
    if (static_cast<uint64_t>(plan.executedSteps) > UINT64_MAX - root.completedSubsteps) {
        return MakeTimeError(ErrorCode::Overflow, "completedSubsteps overflow");
    }
    root.unwrappedTimeUnits = nextUnwrapped;
    root.substepRemainderUnits = plan.newRemainderUnits;
    root.scaleFractionRemainder = plan.newScaleFractionRemainder;
    root.completedSubsteps += static_cast<uint64_t>(plan.executedSteps);
    root.lastConsumedSeq = plan.updateSeq;
    root.hasConsumedAnySeq = true;
    if (root.active) {
        root.pendingBoundaryInit = false;
        root.silentSeekPending = false;
    }
    return Result<void>::Success();
}

Result<void> SetPlaybackRate(PlaybackRootState& root, uint32_t rateFixed) noexcept {
    if (rateFixed > kMaxPlaybackRateFixed) {
        return MakeTimeError(ErrorCode::InvalidArgument, "rateFixed exceeds max");
    }
    root.rateFixed = rateFixed;
    return Result<void>::Success();
}

void SetPlaybackLocalPaused(PlaybackRootState& root, bool paused) noexcept {
    root.localPaused = paused;
}

Result<void> SetPlaybackDirection(PlaybackRootState& root, PlaybackDirection direction,
                                  bool clearBacklogFromCheckpoint) noexcept {
    const Result<void> valid = ValidatePlaybackRoot(root);
    if (valid.IsErr()) {
        return valid;
    }
    if (root.direction != direction && root.substepRemainderUnits >= root.substepUnits) {
        if (!clearBacklogFromCheckpoint) {
            return MakeTimeError(ErrorCode::InvalidState,
                                 "cannot change direction with uncleared substep backlog");
        }
        root.substepRemainderUnits = 0;
        root.scaleFractionRemainder = 0u;
    }
    root.direction = direction;
    return Result<void>::Success();
}

Result<void> SeekPlayback(PlaybackRootState& root, int64_t targetTimeUnits, bool silent,
                          bool clearBacklogFromCheckpoint) noexcept {
    const Result<void> valid = ValidatePlaybackRoot(root);
    if (valid.IsErr()) {
        return valid;
    }
    if (root.substepRemainderUnits >= root.substepUnits) {
        if (!clearBacklogFromCheckpoint) {
            return MakeTimeError(ErrorCode::InvalidState, "cannot seek with uncleared substep backlog");
        }
    }
    root.unwrappedTimeUnits = targetTimeUnits;
    root.substepRemainderUnits = 0;
    root.scaleFractionRemainder = 0u;
    root.pendingBoundaryInit = true;
    root.silentSeekPending = silent;
    return Result<void>::Success();
}

Result<void> RestartPlayback(PlaybackRootState& root) noexcept {
    const Result<void> valid = ValidatePlaybackRoot(root);
    if (valid.IsErr()) {
        return valid;
    }
    if (root.id.playGeneration == UINT64_MAX) {
        return MakeTimeError(ErrorCode::Overflow, "playGeneration exhausted");
    }
    ++root.id.playGeneration;
    root.unwrappedTimeUnits = 0;
    root.substepRemainderUnits = 0;
    root.scaleFractionRemainder = 0u;
    root.completedSubsteps = 0u;
    root.pendingBoundaryInit = true;
    root.silentSeekPending = false;
    return Result<void>::Success();
}

} // namespace nova::presentation::time
