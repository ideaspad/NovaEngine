// P05 Presentation 4-Domain Time & Event Confirmation Queue Verification Suite.
// Covers V11, P05.a, time-events.md §1-§6, particle-runtime.md §1-§4, and P01 contract interop.
// Strictly STL-free (ADR-0012).

#include <limits>
#include <stdio.h>

#include "presentation_time.hpp"
#include "tests/test_harness.hpp"

namespace {

using namespace nova;
using namespace nova::presentation::time;
namespace contract = nova::presentation::contract;

constexpr int64_t kUnitU = kTimeUnitsPer128thSecond; // u = 1/128 s = 11,250,000 exact time units

[[nodiscard]] FactKey MakeFactKey(uint64_t session, uint64_t worldKey, uint64_t tick, uint32_t ordinal,
                                  uint64_t sourceKey = UINT64_C(0xAB00000000000001)) noexcept {
    FactKey key{};
    key.session = session;
    key.worldKey = worldKey;
    key.tick = tick;
    key.phase = 1u;
    key.producerOrder = 0u;
    key.sourceKey = sourceKey;
    key.ordinal = ordinal;
    key.channel = 0u;
    key.subIndex = 0u;
    return key;
}

[[nodiscard]] PlaybackRootState MakeRoot(uint64_t session, uint64_t worldKey, uint32_t slot, uint32_t slotGen,
                                         uint64_t playGen, uint32_t creationOrder, ClockDomain domain,
                                         uint32_t rateFixed, int64_t substepUnits, uint32_t maxSubsteps) noexcept {
    PlaybackRootState r{};
    r.id.session = session;
    r.id.worldKey = worldKey;
    r.id.slot = slot;
    r.id.slotGeneration = slotGen;
    r.id.playGeneration = playGen;
    r.stableCreationOrder = creationOrder;
    r.sourceDomain = domain;
    r.rateFixed = rateFixed;
    r.substepUnits = substepUnits;
    r.maxSubstepsPerTurn = maxSubsteps;
    r.active = true;
    return r;
}

// ============================================================================
// Case 1: Exact 4-Domain Numerical Trajectory Table (time-events.md §6)
// ============================================================================

void TestFourDomainTable_TimeEventsSection6(nova::test::TestContext& ctx) {
    const uint64_t session = 100u;
    const uint64_t worldAKey = contract::WorldKey::Pack(1u, 1u).raw;
    const uint64_t worldBKey = contract::WorldKey::Pack(2u, 1u).raw;

    WorldClockConfig cfgA{};
    cfgA.session = session;
    cfgA.worldKey = worldAKey;
    cfgA.worldCreationOrder = 0u;
    cfgA.fixedStepUnits = 2 * kUnitU;
    cfgA.maxFrameDeltaUnits = 16 * kUnitU;
    cfgA.maxFixedSubstepsPerFrame = 4u;

    WorldClockConfig cfgB = cfgA;
    cfgB.worldKey = worldBKey;
    cfgB.worldCreationOrder = 1u;

    WorldClockController clockA;
    WorldClockController clockB;
    NOVA_CHECK(ctx, clockA.Initialize(cfgA).IsOk());
    NOVA_CHECK(ctx, clockB.Initialize(cfgB).IsOk());

    // World A visual root (h=2u, rate=1.0), World B visual root (h=2u, rate=0.5),
    // World A independent UI root (h=1u, rate=1.0), and UI mirror of World A (reads A's published tick/visual).
    PlaybackRootState rootA = MakeRoot(session, worldAKey, 0u, 1u, 1u, 0u, ClockDomain::Presentation, kRateOne,
                                       2 * kUnitU, 4u);
    PlaybackRootState rootB = MakeRoot(session, worldBKey, 0u, 1u, 1u, 0u, ClockDomain::Presentation, kRateHalf,
                                       2 * kUnitU, 4u);
    PlaybackRootState rootUi = MakeRoot(session, worldAKey, 1u, 1u, 1u, 1u, ClockDomain::UiUnscaled, kRateOne,
                                        kUnitU, 4u);

    auto runFrame = [&](int64_t deltaUnits, uint64_t expTickA, uint64_t expTickB, uint64_t expVisStepsA,
                        int64_t expVisRemA, uint64_t expVisStepsB, int64_t expVisRemB, uint64_t expUiSteps,
                        int64_t expUiRem, bool multiExtractCheck = false) {
        Result<WorldTimeObservation> beginA = clockA.BeginRealtimeFrameUnits(deltaUnits);
        Result<WorldTimeObservation> beginB = clockB.BeginRealtimeFrameUnits(deltaUnits);
        NOVA_CHECK(ctx, beginA.IsOk());
        NOVA_CHECK(ctx, beginB.IsOk());

        for (uint32_t s = 0u; s < beginA.Value().scheduledFixedSteps; ++s) {
            NOVA_CHECK(ctx, clockA.CommitFixedStep().IsOk());
        }
        for (uint32_t s = 0u; s < beginB.Value().scheduledFixedSteps; ++s) {
            NOVA_CHECK(ctx, clockB.CommitFixedStep().IsOk());
        }
        const WorldTimeObservation obsA = clockA.FinishFixedBatchAndEnterUpdate(true);
        const WorldTimeObservation obsB = clockB.FinishFixedBatchAndEnterUpdate(true);

        const Result<SubstepPlan> planA = ComputeSubstepPlan(rootA, obsA);
        const Result<SubstepPlan> planB = ComputeSubstepPlan(rootB, obsB);
        const Result<SubstepPlan> planUi = ComputeSubstepPlan(rootUi, obsA);
        NOVA_CHECK(ctx, planA.IsOk() && planB.IsOk() && planUi.IsOk());
        NOVA_CHECK(ctx, ApplySubstepPlan(rootA, planA.Value()).IsOk());
        NOVA_CHECK(ctx, ApplySubstepPlan(rootB, planB.Value()).IsOk());
        NOVA_CHECK(ctx, ApplySubstepPlan(rootUi, planUi.Value()).IsOk());

        if (multiExtractCheck) {
            // Dual camera + offscreen = 3 extracts on the SAME presentationUpdateSeq -> 0 extra advances!
            for (int extractIdx = 0; extractIdx < 2; ++extractIdx) {
                const Result<SubstepPlan> reA = ComputeSubstepPlan(rootA, obsA);
                NOVA_CHECK(ctx, reA.IsOk());
                NOVA_CHECK(ctx, reA.Value().alreadyConsumed);
                NOVA_CHECK(ctx, reA.Value().executedSteps == 0u);
                NOVA_CHECK(ctx, ApplySubstepPlan(rootA, reA.Value()).IsOk());
            }
        }

        NOVA_CHECK(ctx, clockA.CommittedTick() == expTickA);
        NOVA_CHECK(ctx, clockB.CommittedTick() == expTickB);
        NOVA_CHECK(ctx, rootA.completedSubsteps == expVisStepsA);
        NOVA_CHECK(ctx, rootA.substepRemainderUnits == expVisRemA);
        NOVA_CHECK(ctx, rootB.completedSubsteps == expVisStepsB);
        NOVA_CHECK(ctx, rootB.substepRemainderUnits == expVisRemB);
        NOVA_CHECK(ctx, rootUi.completedSubsteps == expUiSteps);
        NOVA_CHECK(ctx, rootUi.substepRemainderUnits == expUiRem);
    };

    // Frame 1: 1u -> A/B 0/0; A 0+1u; B 0+0.5u; UI 1+0
    runFrame(1 * kUnitU, 0u, 0u, 0u, 1 * kUnitU, 0u, kUnitU / 2, 1u, 0);
    // Frame 2: 3u -> A/B 2/2; A 2+0; B 1+0; UI 4+0
    runFrame(3 * kUnitU, 2u, 2u, 2u, 0, 1u, 0, 4u, 0);

    // Frame 3: 4u, manual pause A before frame -> A/B 2/4; A 2+0; B 2+0; UI 8+0
    // Mirror of World A inside UI stays at tick 2 and never advances on UI time!
    clockA.SetManualPaused(true);
    runFrame(4 * kUnitU, 2u, 4u, 2u, 0, 2u, 0, 8u, 0);
    NOVA_CHECK(ctx, clockA.CurrentObservation().lastCommittedTick == 2u);
    NOVA_CHECK(ctx, clockA.CurrentObservation().visualDeltaUnits == 0);
    NOVA_CHECK(ctx, clockA.CurrentObservation().uiUnscaledDeltaUnits == 4 * kUnitU);

    // Frame 4: 2u, A resumes (baseline reset frame -> A suppressed!) -> A/B 2/5; A 2+0; B 2+1u; UI 10+0
    clockA.SetManualPaused(false);
    runFrame(2 * kUnitU, 2u, 5u, 2u, 0, 2u, 1 * kUnitU, 10u, 0);
    NOVA_CHECK(ctx, clockA.CurrentObservation().baselineResetFrame);

    // Frame 5: 2u, both normal -> A/B 3/6; A 3+0; B 3+0; UI 12+0
    runFrame(2 * kUnitU, 3u, 6u, 3u, 0, 3u, 0, 12u, 0);

    // Frame 6: 8u, dual camera + offscreen -> A/B 7/10; A 7+0 (1 advance, 3 extracts); B 5+0; UI 16+4u
    runFrame(8 * kUnitU, 7u, 10u, 7u, 0, 5u, 0, 16u, 4 * kUnitU, true);

    // Frame 6 Redraw (no Update): zero advance and UI backlog (4u) MUST NOT be digested!
    const WorldTimeObservation redrawA = clockA.BeginRedrawOnly();
    const Result<SubstepPlan> redrawPlanA = ComputeSubstepPlan(rootA, redrawA);
    const Result<SubstepPlan> redrawPlanUi = ComputeSubstepPlan(rootUi, redrawA);
    NOVA_CHECK(ctx, redrawPlanA.IsOk() && redrawPlanA.Value().executedSteps == 0u);
    NOVA_CHECK(ctx, redrawPlanUi.IsOk() && redrawPlanUi.Value().executedSteps == 0u);
    NOVA_CHECK(ctx, rootUi.completedSubsteps == 16u && rootUi.substepRemainderUnits == 4 * kUnitU);

    // Frame 7: 1u -> A/B 7/10; A 7+1u; B 5+0.5u; UI 20+1u (digests 4 backlog steps, leaves 1u)
    runFrame(1 * kUnitU, 7u, 10u, 7u, 1 * kUnitU, 5u, kUnitU / 2, 20u, 1 * kUnitU);

    // HostBlocked (background suspension): UI delta must also be 0 and background time never feeds foreground!
    clockA.SetHostBlocked(true);
    const Result<WorldTimeObservation> bgObs = clockA.BeginRealtimeFrame(5.0);
    NOVA_CHECK(ctx, bgObs.IsOk());
    NOVA_CHECK(ctx, bgObs.Value().visualDeltaUnits == 0);
    NOVA_CHECK(ctx, bgObs.Value().uiUnscaledDeltaUnits == 0);
    NOVA_CHECK(ctx, bgObs.Value().scheduledFixedSteps == 0u);

    // Non-finite input rejection (NaN, +Inf, -Inf)
    clockA.SetHostBlocked(false);
    NOVA_CHECK(ctx, clockA.BeginRealtimeFrame(std::numeric_limits<double>::quiet_NaN()).Code() ==
                        ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, clockA.BeginRealtimeFrame(std::numeric_limits<double>::infinity()).Code() ==
                        ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, clockA.BeginRealtimeFrame(-std::numeric_limits<double>::infinity()).Code() ==
                        ErrorCode::InvalidArgument);
}

// ============================================================================
// Case 2: Marker Crossings, Loop/Reverse/PingPong/SilentSeek/Prewarm (§4.1)
// ============================================================================

void TestMarkerCrossings_LoopReverseSeekPrewarm(nova::test::TestContext& ctx) {
    const int64_t D = 100 * kTimeUnitsPerMillisecond;
    const MarkerSpec markers[2] = {
        {1u, 20 * kTimeUnitsPerMillisecond},
        {2u, 80 * kTimeUnitsPerMillisecond},
    };

    FixedArray<MarkerCrossingEvent, 32> events{};
    size_t count = 0u;
    size_t required = 0u;

    // Forward 70 -> 220 ms: crosses 80, 100(LapBoundary), 120, 180, 200(LapBoundary), 220.
    MarkerEvalRequest fwd{};
    fwd.durationUnits = D;
    fwd.loopMode = LoopMode::Loop;
    fwd.maxLaps = 0u; // infinite
    fwd.markers = Span<const MarkerSpec>(markers, 2u);
    fwd.oldTimeUnits = 70 * kTimeUnitsPerMillisecond;
    fwd.newTimeUnits = 220 * kTimeUnitsPerMillisecond;
    NOVA_CHECK(ctx, EvaluateMarkerCrossings(fwd, events.AsSpan(), count, required).IsOk());
    NOVA_CHECK(ctx, count == 6u && required == 6u);
    NOVA_CHECK(ctx, events[0].unwrappedTimeUnits == 80 * kTimeUnitsPerMillisecond && events[0].markerId == 2u);
    NOVA_CHECK(ctx, events[1].unwrappedTimeUnits == 100 * kTimeUnitsPerMillisecond &&
                        events[1].kind == MarkerEventKind::LapBoundary);
    NOVA_CHECK(ctx, events[2].unwrappedTimeUnits == 120 * kTimeUnitsPerMillisecond && events[2].markerId == 1u);
    NOVA_CHECK(ctx, events[3].unwrappedTimeUnits == 180 * kTimeUnitsPerMillisecond && events[3].markerId == 2u);
    NOVA_CHECK(ctx, events[4].unwrappedTimeUnits == 200 * kTimeUnitsPerMillisecond &&
                        events[4].kind == MarkerEventKind::LapBoundary);
    NOVA_CHECK(ctx, events[5].unwrappedTimeUnits == 220 * kTimeUnitsPerMillisecond && events[5].markerId == 1u);

    // Reverse 220 -> 70 ms: crosses 200(LapBoundary), 180, 120, 100(LapBoundary), 80; 220 MUST NOT repeat!
    MarkerEvalRequest rev = fwd;
    rev.oldTimeUnits = 220 * kTimeUnitsPerMillisecond;
    rev.newTimeUnits = 70 * kTimeUnitsPerMillisecond;
    NOVA_CHECK(ctx, EvaluateMarkerCrossings(rev, events.AsSpan(), count, required).IsOk());
    NOVA_CHECK(ctx, count == 5u && required == 5u);
    NOVA_CHECK(ctx, events[0].unwrappedTimeUnits == 200 * kTimeUnitsPerMillisecond &&
                        events[0].kind == MarkerEventKind::LapBoundary);
    NOVA_CHECK(ctx, events[1].unwrappedTimeUnits == 180 * kTimeUnitsPerMillisecond && events[1].markerId == 2u);
    NOVA_CHECK(ctx, events[2].unwrappedTimeUnits == 120 * kTimeUnitsPerMillisecond && events[2].markerId == 1u);
    NOVA_CHECK(ctx, events[3].unwrappedTimeUnits == 100 * kTimeUnitsPerMillisecond &&
                        events[3].kind == MarkerEventKind::LapBoundary);
    NOVA_CHECK(ctx, events[4].unwrappedTimeUnits == 80 * kTimeUnitsPerMillisecond && events[4].markerId == 2u);

    // Silent seek to 80 ms, then advance 80 -> 81 ms: 80 MUST NOT fire!
    MarkerEvalRequest afterSeek = fwd;
    afterSeek.oldTimeUnits = 80 * kTimeUnitsPerMillisecond;
    afterSeek.newTimeUnits = 81 * kTimeUnitsPerMillisecond;
    NOVA_CHECK(ctx, EvaluateMarkerCrossings(afterSeek, events.AsSpan(), count, required).IsOk());
    NOVA_CHECK(ctx, count == 0u && required == 0u);

    // Boundary markers m=0 and m=D ordering: endMarker -> LapBoundary -> nextLapStartMarker; finite final lap has no next start!
    const MarkerSpec edgeMarkers[2] = {{10u, 0}, {20u, D}};
    MarkerEvalRequest finiteLoop{};
    finiteLoop.durationUnits = D;
    finiteLoop.loopMode = LoopMode::Loop;
    finiteLoop.maxLaps = 2u;
    finiteLoop.markers = Span<const MarkerSpec>(edgeMarkers, 2u);
    finiteLoop.oldTimeUnits = 50 * kTimeUnitsPerMillisecond;
    finiteLoop.newTimeUnits = 250 * kTimeUnitsPerMillisecond;
    NOVA_CHECK(ctx, EvaluateMarkerCrossings(finiteLoop, events.AsSpan(), count, required).IsOk());
    NOVA_CHECK(ctx, count == 5u);
    NOVA_CHECK(ctx, events[0].kind == MarkerEventKind::LapEndMarker && events[0].lapIndex == 0);
    NOVA_CHECK(ctx, events[1].kind == MarkerEventKind::LapBoundary && events[1].lapIndex == 0);
    NOVA_CHECK(ctx, events[2].kind == MarkerEventKind::LapStartMarker && events[2].lapIndex == 1);
    NOVA_CHECK(ctx, events[3].kind == MarkerEventKind::LapEndMarker && events[3].lapIndex == 1);
    NOVA_CHECK(ctx, events[4].kind == MarkerEventKind::OneShotComplete && events[4].lapIndex == 1);

    // Prewarm suppresses all external callbacks.
    MarkerEvalRequest prewarm = fwd;
    prewarm.prewarming = true;
    NOVA_CHECK(ctx, EvaluateMarkerCrossings(prewarm, events.AsSpan(), count, required).IsOk());
    NOVA_CHECK(ctx, count == 0u && required == 0u);

    // Zero-duration one-shot settles once; infinite zero-duration loop rejected.
    MarkerEvalRequest zeroOnce{};
    zeroOnce.durationUnits = 0;
    zeroOnce.loopMode = LoopMode::OneShot;
    NOVA_CHECK(ctx, EvaluateMarkerCrossings(zeroOnce, events.AsSpan(), count, required).IsOk());
    NOVA_CHECK(ctx, count == 1u && events[0].kind == MarkerEventKind::OneShotComplete);
    zeroOnce.zeroDurationAlreadySettled = true;
    NOVA_CHECK(ctx, EvaluateMarkerCrossings(zeroOnce, events.AsSpan(), count, required).IsOk());
    NOVA_CHECK(ctx, count == 0u);

    MarkerEvalRequest zeroInf{};
    zeroInf.durationUnits = 0;
    zeroInf.loopMode = LoopMode::Loop;
    zeroInf.maxLaps = 0u;
    NOVA_CHECK(ctx, EvaluateMarkerCrossings(zeroInf, events.AsSpan(), count, required).Code() ==
                        ErrorCode::InvalidArgument);

    // Huge jump preflight rejects atomically without writing partial events!
    MarkerEvalRequest hugeJump = fwd;
    hugeJump.oldTimeUnits = 0;
    hugeJump.newTimeUnits = 100000 * D;
    NOVA_CHECK(ctx, EvaluateMarkerCrossings(hugeJump, events.AsSpan(), count, required).Code() ==
                        ErrorCode::OutOfCapacity);
    NOVA_CHECK(ctx, count == 0u && required > events.Size());
}

// ============================================================================
// Case 3: P05.a — 4 Steps Filling 256 Events, Step 2 PostUpdate Fail & Exact Retry
// ============================================================================

void TestP05a_FourSteps256Events_Step2RollbackAndExactRetry(nova::test::TestContext& ctx) {
    const uint64_t session = 42u;
    const uint64_t worldKey = contract::WorldKey::Pack(3u, 7u).raw;

    ConfirmationQueueConfig qCfg{};
    qCfg.session = session;
    qCfg.worldKey = worldKey;
    qCfg.maxScriptFactsPerStep = 64u;
    qCfg.recordCapacity = 256u; // Exactly 4 * 64
    qCfg.stepMarkerCapacity = 8u;
    qCfg.payloadCapacityBytes = 8192u;

    auto populateStep = [&](ScriptStepStaging& staging, uint64_t tick) {
        staging.Clear();
        for (uint32_t i = 0u; i < 64u; ++i) {
            ScriptStagedVfxInput in{};
            in.key = MakeFactKey(session, worldKey, tick, i);
            in.assetGuid = UINT64_C(0xAB00000000000001);
            in.x = static_cast<float>(tick) * 10.0f + static_cast<float>(i);
            in.y = static_cast<float>(i) * 0.5f;
            in.dirX = 1.0f;
            in.dirY = 0.0f;
            in.scale = 1.0f;
            in.count = 1u;
            NOVA_CHECK(ctx, staging.Stage(in).IsOk());
        }
    };

    // Baseline uninterrupted 4-step run (256 events).
    static FactConfirmationQueue refQueue;
    NOVA_CHECK(ctx, refQueue.Initialize(qCfg).IsOk());
    static ScriptStepStaging staging;
    NOVA_CHECK(ctx, staging.Configure(64u).IsOk());

    for (uint64_t tick = 1u; tick <= 4u; ++tick) {
        populateStep(staging, tick);
        NOVA_CHECK(ctx, refQueue.PrepareStep(tick).IsOk());
        NOVA_CHECK(ctx, refQueue.StageFromScriptBuffer(staging, tick).IsOk());
        refQueue.CommitStep();
    }
    NOVA_CHECK(ctx, refQueue.ConfirmedRecordCount() == 256u);
    NOVA_CHECK(ctx, refQueue.ConfirmedStepCount() == 4u);

    static ZeroDeltaTransferBatch refBatch;
    refBatch.Clear();
    const Result<size_t> refXfer = refQueue.ZeroDeltaTransfer(refBatch);
    NOVA_CHECK(ctx, refXfer.IsOk() && refXfer.Value() == 256u);
    const uint64_t refDigest = refBatch.ComputeTrajectoryDigest();

    // Fault-injected run: Step 1 commits (64), Step 2 fails in PostUpdate -> RollbackStep() -> retry Steps 2, 3, 4.
    static FactConfirmationQueue retryQueue;
    NOVA_CHECK(ctx, retryQueue.Initialize(qCfg).IsOk());

    // Step 1 succeeds.
    populateStep(staging, 1u);
    NOVA_CHECK(ctx, retryQueue.PrepareStep(1u).IsOk());
    NOVA_CHECK(ctx, retryQueue.StageFromScriptBuffer(staging, 1u).IsOk());
    retryQueue.CommitStep();
    NOVA_CHECK(ctx, retryQueue.ConfirmedRecordCount() == 64u);
    NOVA_CHECK(ctx, retryQueue.ConfirmedStepCount() == 1u);
    NOVA_CHECK(ctx, retryQueue.LastCommittedTick() == 1u);

    // Step 2 stages all 64 events, then PostUpdate fails -> rollback!
    populateStep(staging, 2u);
    NOVA_CHECK(ctx, retryQueue.PrepareStep(2u).IsOk());
    NOVA_CHECK(ctx, retryQueue.StageFromScriptBuffer(staging, 2u).IsOk());
    NOVA_CHECK(ctx, retryQueue.CandidateRecordCount() == 64u);
    retryQueue.RollbackStep();

    // Verify zero step-2 leakage & intact step-1 prefix!
    NOVA_CHECK(ctx, retryQueue.ConfirmedRecordCount() == 64u);
    NOVA_CHECK(ctx, retryQueue.ConfirmedStepCount() == 1u);
    NOVA_CHECK(ctx, retryQueue.LastCommittedTick() == 1u);
    NOVA_CHECK(ctx, !retryQueue.HasActiveCandidate());

    // Exact retry of Steps 2, 3, 4 -> fills all 256 slots identically!
    for (uint64_t tick = 2u; tick <= 4u; ++tick) {
        populateStep(staging, tick);
        NOVA_CHECK(ctx, retryQueue.PrepareStep(tick).IsOk());
        NOVA_CHECK(ctx, retryQueue.StageFromScriptBuffer(staging, tick).IsOk());
        retryQueue.CommitStep();
    }
    NOVA_CHECK(ctx, retryQueue.ConfirmedRecordCount() == 256u);
    NOVA_CHECK(ctx, retryQueue.ConfirmedStepCount() == 4u);
    NOVA_CHECK(ctx, retryQueue.LastCommittedTick() == 4u);

    static ZeroDeltaTransferBatch retryBatch;
    retryBatch.Clear();
    const Result<size_t> retryXfer = retryQueue.ZeroDeltaTransfer(retryBatch);
    NOVA_CHECK(ctx, retryXfer.IsOk() && retryXfer.Value() == 256u);
    NOVA_CHECK(ctx, retryBatch.stepCount == 4u && retryBatch.recordCount == 256u);
    NOVA_CHECK(ctx, retryBatch.ComputeTrajectoryDigest() == refDigest);
}

// ============================================================================
// Case 4: V11 — Exact 3 Steps Fail Step 2 + Realtime Tick(0) Backlog & Redraw
// ============================================================================

void TestV11_ExactRetry_RealtimeTick0Backlog_AndZeroDeltaTransfer(nova::test::TestContext& ctx) {
    const uint64_t session = 77u;
    const uint64_t worldKey = contract::WorldKey::Pack(4u, 2u).raw;

    WorldClockConfig cCfg{};
    cCfg.session = session;
    cCfg.worldKey = worldKey;
    cCfg.fixedStepUnits = 2 * kUnitU;
    cCfg.maxFrameDeltaUnits = 16 * kUnitU;
    cCfg.maxFixedSubstepsPerFrame = 4u;

    WorldClockController clock;
    NOVA_CHECK(ctx, clock.Initialize(cCfg).IsOk());

    ConfirmationQueueConfig qCfg{};
    qCfg.session = session;
    qCfg.worldKey = worldKey;
    qCfg.recordCapacity = 256u;
    qCfg.stepMarkerCapacity = 8u;
    qCfg.payloadCapacityBytes = 4096u;

    static FactConfirmationQueue queue;
    NOVA_CHECK(ctx, queue.Initialize(qCfg).IsOk());

    // Part A: Request exact 3 steps from tick 0; inject PostUpdate failure on step 2.
    Result<WorldTimeObservation> exact1 = clock.BeginExactStepFrame(3u);
    NOVA_CHECK(ctx, exact1.IsOk());
    NOVA_CHECK(ctx, exact1.Value().scheduledFixedSteps == 3u);
    NOVA_CHECK(ctx, exact1.Value().visualDeltaUnits == 0 && exact1.Value().uiUnscaledDeltaUnits == 0);

    uint32_t committedInBatch = 0u;
    for (uint32_t i = 0u; i < exact1.Value().scheduledFixedSteps; ++i) {
        const uint64_t attemptTick = clock.CommittedTick() + 1u;
        NOVA_CHECK(ctx, queue.PrepareStep(attemptTick).IsOk());
        FactRecord rec{};
        rec.key = MakeFactKey(session, worldKey, attemptTick, 0u);
        rec.assetGuid = UINT64_C(0xAB00000000000001);
        rec.payloadDigest = 1000u + attemptTick;
        NOVA_CHECK(ctx, queue.StageFact(rec).IsOk());

        if (attemptTick == 2u) {
            // Injected PostUpdate failure on step 2!
            queue.RollbackStep();
            clock.RollbackFixedStep();
            break;
        }
        NOVA_CHECK(ctx, clock.CommitFixedStep().IsOk());
        queue.CommitStep();
        ++committedInBatch;
    }
    const WorldTimeObservation afterFail = clock.FinishFixedBatchAndEnterUpdate(false);
    NOVA_CHECK(ctx, committedInBatch == 1u);
    NOVA_CHECK(ctx, clock.CommittedTick() == 1u);
    NOVA_CHECK(ctx, afterFail.presentationUpdateSeq == 0u); // Did NOT enter Update!
    NOVA_CHECK(ctx, queue.ConfirmedStepCount() == 1u && queue.ConfirmedRecordCount() == 1u);

    // Exact retry remaining 2 steps -> first consumable complete sequence is ticks 1, 2, 3 (no duplicate step 1!).
    Result<WorldTimeObservation> exact2 = clock.BeginExactStepFrame(2u);
    NOVA_CHECK(ctx, exact2.IsOk() && exact2.Value().scheduledFixedSteps == 2u);
    NOVA_CHECK(ctx, exact2.Value().visualDeltaUnits == 0 && exact2.Value().uiUnscaledDeltaUnits == 0);
    for (uint32_t i = 0u; i < exact2.Value().scheduledFixedSteps; ++i) {
        const uint64_t attemptTick = clock.CommittedTick() + 1u;
        NOVA_CHECK(ctx, queue.PrepareStep(attemptTick).IsOk());
        FactRecord rec{};
        rec.key = MakeFactKey(session, worldKey, attemptTick, 0u);
        rec.assetGuid = UINT64_C(0xAB000000000001);
        rec.payloadDigest = 1000u + attemptTick;
        NOVA_CHECK(ctx, queue.StageFact(rec).IsOk());
        NOVA_CHECK(ctx, clock.CommitFixedStep().IsOk());
        queue.CommitStep();
    }
    const WorldTimeObservation afterExactOk = clock.FinishFixedBatchAndEnterUpdate(true);
    NOVA_CHECK(ctx, clock.CommittedTick() == 3u);
    NOVA_CHECK(ctx, afterExactOk.presentationUpdateSeq == 1u);
    NOVA_CHECK(ctx, queue.ConfirmedStepCount() == 3u && queue.ConfirmedRecordCount() == 3u);

    for (size_t i = 0u; i < 3u; ++i) {
        ConfirmedStepMarker m{};
        NOVA_CHECK(ctx, queue.TryPeekConfirmedStep(i, m));
        NOVA_CHECK(ctx, m.tick == static_cast<uint64_t>(i + 1u));
    }
    for (size_t i = 0u; i < 3u; ++i) {
        ConfirmedStepMarker front{};
        NOVA_CHECK(ctx, queue.TryPeekConfirmedStep(0u, front));
        NOVA_CHECK(ctx, front.tick == static_cast<uint64_t>(i + 1u));
        const Result<ConfirmedStepMarker> consumed = queue.ConsumeOldestStep();
        NOVA_CHECK(ctx, consumed.IsOk() && consumed.Value().tick == static_cast<uint64_t>(i + 1u));
    }
    NOVA_CHECK(ctx, queue.ConfirmedStepCount() == 0u && queue.ConfirmedRecordCount() == 0u);

    // Part B: Realtime Frame 6 (8u = 4 fixed steps); fail step 2 (tick 5) -> Tick(0) finishes ticks 5, 6, 7!
    Result<WorldTimeObservation> rtBatch = clock.BeginRealtimeFrameUnits(8 * kUnitU);
    NOVA_CHECK(ctx, rtBatch.IsOk() && rtBatch.Value().scheduledFixedSteps == 4u);
    // Step 1 (tick 4) commits
    NOVA_CHECK(ctx, queue.PrepareStep(4u).IsOk());
    NOVA_CHECK(ctx, clock.CommitFixedStep().IsOk());
    queue.CommitStep();
    // Step 2 (tick 5) fails in PostUpdate
    NOVA_CHECK(ctx, queue.PrepareStep(5u).IsOk());
    queue.RollbackStep();
    clock.RollbackFixedStep();
    (void)clock.FinishFixedBatchAndEnterUpdate(false);
    NOVA_CHECK(ctx, clock.CommittedTick() == 4u);
    NOVA_CHECK(ctx, clock.FixedAccumulatorUnits() == 6 * kUnitU); // 3 steps remain in backlog

    // Tick(0.0) resumes remaining 3 fixed steps without inventing visual/UI delta!
    Result<WorldTimeObservation> tick0Resume = clock.BeginRealtimeFrame(0.0);
    NOVA_CHECK(ctx, tick0Resume.IsOk());
    NOVA_CHECK(ctx, tick0Resume.Value().scheduledFixedSteps == 3u);
    NOVA_CHECK(ctx, tick0Resume.Value().visualDeltaUnits == 0);
    NOVA_CHECK(ctx, tick0Resume.Value().uiUnscaledDeltaUnits == 0);
    for (uint32_t s = 0u; s < tick0Resume.Value().scheduledFixedSteps; ++s) {
        const uint64_t nextTick = clock.CommittedTick() + 1u;
        NOVA_CHECK(ctx, queue.PrepareStep(nextTick).IsOk());
        NOVA_CHECK(ctx, clock.CommitFixedStep().IsOk());
        queue.CommitStep();
    }
    (void)clock.FinishFixedBatchAndEnterUpdate(true);
    NOVA_CHECK(ctx, clock.CommittedTick() == 7u);
    NOVA_CHECK(ctx, clock.FixedAccumulatorUnits() == 0);
    NOVA_CHECK(ctx, queue.ConfirmedStepCount() == 4u); // ticks 4, 5, 6, 7

    // Part C: Tick(0.0) with NO remaining backlog produces 0 fixed steps and 0 duplicate emissions!
    Result<WorldTimeObservation> tick0Idle = clock.BeginRealtimeFrame(0.0);
    NOVA_CHECK(ctx, tick0Idle.IsOk());
    NOVA_CHECK(ctx, tick0Idle.Value().scheduledFixedSteps == 0u);
    NOVA_CHECK(ctx, tick0Idle.Value().visualDeltaUnits == 0);
    NOVA_CHECK(ctx, tick0Idle.Value().uiUnscaledDeltaUnits == 0);
    (void)clock.FinishFixedBatchAndEnterUpdate(true);
    NOVA_CHECK(ctx, clock.CommittedTick() == 7u);
    NOVA_CHECK(ctx, queue.ConfirmedStepCount() == 4u); // No duplicates!

    // Part D: World switch clears old world's unconsumed pages so nothing bleeds into new world.
    const uint64_t newWorldKey = contract::WorldKey::Pack(5u, 1u).raw;
    queue.ResetForNewWorld(session, newWorldKey);
    NOVA_CHECK(ctx, queue.ConfirmedStepCount() == 0u && queue.ConfirmedRecordCount() == 0u);
    NOVA_CHECK(ctx, queue.WorldKey() == newWorldKey);
}

// ============================================================================
// Case 5: Capacity Boundaries (cap-1, exact cap, cap+1) & Negative Vectors
// ============================================================================

void TestCapacityBoundaries_AndNegativeVectors(nova::test::TestContext& ctx) {
    const uint64_t session = 9u;
    const uint64_t worldKey = contract::WorldKey::Pack(2u, 3u).raw;
    QueueOverflowDetail overflow{};

    // 1. ScriptStepStaging: 63, 64 ok, 65 fails with firstFailingKey & opIndex == 65.
    static ScriptStepStaging script;
    NOVA_CHECK(ctx, script.Configure(64u).IsOk());
    for (uint32_t i = 0u; i < 64u; ++i) {
        ScriptStagedVfxInput in{};
        in.key = MakeFactKey(session, worldKey, 1u, i);
        in.assetGuid = 100u + i;
        NOVA_CHECK(ctx, script.Stage(in, &overflow).IsOk());
    }
    NOVA_CHECK(ctx, script.Count() == 64u);
    ScriptStagedVfxInput extra{};
    extra.key = MakeFactKey(session, worldKey, 1u, 64u);
    extra.assetGuid = 999u;
    NOVA_CHECK(ctx, script.Stage(extra, &overflow).Code() == ErrorCode::OutOfCapacity);
    NOVA_CHECK(ctx, overflow.queueId == QueueId::ScriptStaging);
    NOVA_CHECK(ctx, overflow.firstFailingOpIndex == 65u);
    NOVA_CHECK(ctx, overflow.firstFailingKey == extra.key);
    NOVA_CHECK(ctx, script.Count() == 64u);

    // Duplicate key in script staging rejected cleanly.
    script.Clear();
    ScriptStagedVfxInput dup{};
    dup.key = MakeFactKey(session, worldKey, 1u, 0u);
    dup.assetGuid = 1u;
    NOVA_CHECK(ctx, script.Stage(dup).IsOk());
    NOVA_CHECK(ctx, script.Stage(dup).Code() == ErrorCode::DuplicateKey);

    // Zero assetGuid and NaN coordinate rejected.
    script.Clear();
    ScriptStagedVfxInput bad = dup;
    bad.assetGuid = 0u;
    NOVA_CHECK(ctx, script.Stage(bad).Code() == ErrorCode::InvalidArgument);
    bad.assetGuid = 1u;
    bad.x = std::numeric_limits<float>::quiet_NaN();
    NOVA_CHECK(ctx, script.Stage(bad).Code() == ErrorCode::InvalidArgument);

    // 2. FactConfirmationQueue records & payload bytes (cap-1, cap, cap+1) + ZeroDeltaTransfer recovery.
    ConfirmationQueueConfig qCfg{};
    qCfg.session = session;
    qCfg.worldKey = worldKey;
    qCfg.recordCapacity = 4u;
    qCfg.stepMarkerCapacity = 2u;
    qCfg.payloadCapacityBytes = 16u;
    static FactConfirmationQueue q;
    NOVA_CHECK(ctx, q.Initialize(qCfg).IsOk());
    NOVA_CHECK(ctx, q.PrepareStep(1u).IsOk());
    const uint8_t fourBytes[4] = {1u, 2u, 3u, 4u};
    for (uint32_t i = 0u; i < 4u; ++i) {
        FactRecord f{};
        f.key = MakeFactKey(session, worldKey, 1u, i);
        NOVA_CHECK(ctx, q.StageFact(f, Span<const uint8_t>(fourBytes, 4u), &overflow).IsOk());
    }
    // 5th record hits record capacity (4/4).
    FactRecord f5{};
    f5.key = MakeFactKey(session, worldKey, 1u, 4u);
    NOVA_CHECK(ctx, q.StageFact(f5, {}, &overflow).Code() == ErrorCode::OutOfCapacity);
    NOVA_CHECK(ctx, overflow.queueId == QueueId::ConfirmedFacts);
    q.CommitStep();
    NOVA_CHECK(ctx, q.ConfirmedRecordCount() == 4u && q.ConfirmedPayloadBytes() == 16u);

    // Step 2 commits empty step (fills stepMarkerCapacity 2/2).
    NOVA_CHECK(ctx, q.PrepareStep(2u).IsOk());
    q.CommitStep();
    // Step 3 blocked by step marker capacity -> ZeroDeltaTransfer frees slots without callbacks!
    NOVA_CHECK(ctx, q.PrepareStep(3u, &overflow).Code() == ErrorCode::OutOfCapacity);
    NOVA_CHECK(ctx, overflow.queueId == QueueId::ConfirmedStepMarkers);
    static ZeroDeltaTransferBatch sink;
    sink.Clear();
    const Result<size_t> xfer = q.ZeroDeltaTransfer(sink);
    NOVA_CHECK(ctx, xfer.IsOk() && xfer.Value() == 4u);
    NOVA_CHECK(ctx, q.ConfirmedRecordCount() == 0u && q.ConfirmedStepCount() == 0u);
    NOVA_CHECK(ctx, q.PrepareStep(3u).IsOk());
    q.RollbackStep();

    // 3. Payload overflow must NOT advance record count (CPP_STYLE §6.1 review counterexample).
    ConfirmationQueueConfig payloadCfg = qCfg;
    payloadCfg.recordCapacity = 8u;
    payloadCfg.payloadCapacityBytes = 5u;
    NOVA_CHECK(ctx, q.Initialize(payloadCfg).IsOk());
    NOVA_CHECK(ctx, q.PrepareStep(1u).IsOk());
    FactRecord p1{};
    p1.key = MakeFactKey(session, worldKey, 1u, 0u);
    NOVA_CHECK(ctx, q.StageFact(p1, Span<const uint8_t>(fourBytes, 4u)).IsOk()); // 4/5 bytes
    FactRecord p2{};
    p2.key = MakeFactKey(session, worldKey, 1u, 1u);
    const uint8_t twoBytes[2] = {5u, 6u};
    NOVA_CHECK(ctx, q.StageFact(p2, Span<const uint8_t>(twoBytes, 2u), &overflow).Code() == ErrorCode::OutOfCapacity);
    NOVA_CHECK(ctx, overflow.queueId == QueueId::ConfirmedPayload);
    NOVA_CHECK(ctx, q.CandidateRecordCount() == 1u); // Zero partial write!
    const uint8_t oneByte[1] = {7u};
    NOVA_CHECK(ctx, q.StageFact(p2, Span<const uint8_t>(oneByte, 1u)).IsOk()); // Exact 5/5 bytes ok!
    q.CommitStep();

    // 3b. StageFromScriptBuffer atomicity: valid item[0] + invalid item[1] (tick mismatch / CrossContext)
    // must roll back candidate records completely with zero partial writes.
    script.Clear();
    ScriptStagedVfxInput okItem{};
    okItem.key = MakeFactKey(session, worldKey, 2u, 0u);
    okItem.assetGuid = 10u;
    ScriptStagedVfxInput badTickItem{};
    badTickItem.key = MakeFactKey(session, worldKey, 99u, 1u);
    badTickItem.assetGuid = 11u;
    NOVA_CHECK(ctx, script.Stage(okItem).IsOk());
    NOVA_CHECK(ctx, script.Stage(badTickItem).IsOk());
    NOVA_CHECK(ctx, q.PrepareStep(2u).IsOk());
    NOVA_CHECK(ctx, q.StageFromScriptBuffer(script, 2u).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, q.CandidateRecordCount() == 0u);

    script.Clear();
    NOVA_CHECK(ctx, script.Stage(okItem).IsOk());
    ScriptStagedVfxInput foreignWorldItem{};
    foreignWorldItem.key = MakeFactKey(session, contract::WorldKey::Pack(99u, 99u).raw, 2u, 1u);
    foreignWorldItem.assetGuid = 12u;
    NOVA_CHECK(ctx, script.Stage(foreignWorldItem).IsOk());
    NOVA_CHECK(ctx, q.StageFromScriptBuffer(script, 2u).Code() == ErrorCode::CrossContext);
    NOVA_CHECK(ctx, q.CandidateRecordCount() == 0u);
    q.RollbackStep();

    // 4. Notification & Control queues (cap-1, cap, cap+1).
    static PresentationTurnCoordinator coord;
    PresentationTurnConfig tCfg{};
    tCfg.notificationCapacity = 2u;
    tCfg.notificationPayloadBytes = 8u;
    tCfg.controlConfig.commandCapacityPerPage = 2u;
    tCfg.controlConfig.payloadCapacityBytesPerPage = 8u;
    NOVA_CHECK(ctx, coord.Initialize(tCfg).IsOk());
    WorldTimeObservation obs{};
    obs.session = session;
    obs.worldKey = worldKey;
    obs.presentationUpdateSeq = 1u;
    NOVA_CHECK(ctx, coord.BeginUpdateTurn(obs).IsOk());

    NotificationRecord n1{};
    n1.target = PlaybackRootId{session, worldKey, 0u, 1u, 1u};
    NOVA_CHECK(ctx, coord.StageNotification(n1, Span<const uint8_t>(fourBytes, 4u)).IsOk());
    NOVA_CHECK(ctx, coord.StageNotification(n1, Span<const uint8_t>(fourBytes, 4u)).IsOk()); // Exact 2/2, 8/8
    NOVA_CHECK(ctx, coord.StageNotification(n1, {}, &overflow).Code() == ErrorCode::OutOfCapacity);
    NOVA_CHECK(ctx, overflow.queueId == QueueId::PresentationNotifications);
    coord.AbortUpdateTurn();

    ControlCommand c1{};
    c1.requestId = 1u;
    c1.target = n1.target;
    c1.kind = ControlCommandKind::Restart;
    NOVA_CHECK(ctx, coord.EnqueueControlForNextTurn(c1, Span<const uint8_t>(fourBytes, 4u)).IsOk());
    c1.requestId = 2u;
    NOVA_CHECK(ctx, coord.EnqueueControlForNextTurn(c1, Span<const uint8_t>(fourBytes, 4u)).IsOk()); // Exact 2/2, 8/8
    c1.requestId = 3u;
    NOVA_CHECK(ctx, coord.EnqueueControlForNextTurn(c1, {}, &overflow).Code() == ErrorCode::OutOfCapacity);
    NOVA_CHECK(ctx, overflow.queueId == QueueId::NextTurnControlCommands);

    // 5. Backlog ceiling & uncleared-backlog direction/seek rejection.
    PlaybackRootState backlogRoot =
        MakeRoot(session, worldKey, 0u, 1u, 1u, 0u, ClockDomain::Presentation, kRateOne, kUnitU, 4u);
    backlogRoot.maxBacklogUnits = 6 * kUnitU;
    obs.visualDeltaUnits = 7 * kUnitU;
    NOVA_CHECK(ctx, ComputeSubstepPlan(backlogRoot, obs).Code() == ErrorCode::QuotaExceeded);
    obs.visualDeltaUnits = 6 * kUnitU;
    Result<SubstepPlan> okPlan = ComputeSubstepPlan(backlogRoot, obs);
    NOVA_CHECK(ctx, okPlan.IsOk() && okPlan.Value().executedSteps == 4u &&
                        okPlan.Value().newRemainderUnits == 2 * kUnitU);
    NOVA_CHECK(ctx, ApplySubstepPlan(backlogRoot, okPlan.Value()).IsOk());
    // Direction change & seek rejected while backlog >= h unless checkpoint reset is explicit.
    NOVA_CHECK(ctx, SetPlaybackDirection(backlogRoot, PlaybackDirection::Reverse, false).Code() ==
                        ErrorCode::InvalidState);
    NOVA_CHECK(ctx, SeekPlayback(backlogRoot, 0, true, false).Code() == ErrorCode::InvalidState);
    NOVA_CHECK(ctx, SetPlaybackDirection(backlogRoot, PlaybackDirection::Reverse, true).IsOk());
}

// ============================================================================
// Case 6: Callback Re-entrancy Boundary, Deferred Writes, Slot Reuse & Faults
// ============================================================================

struct CallbackHarnessState {
    PlaybackRootState liveRoot{};
    uint32_t liveSlotGen = 1u;
    uint64_t livePlayGen = 1u;
    uint32_t seenOrder[8]{};
    size_t seenCount = 0u;
    bool reentrantBeginRejected = false;
    bool reentrantDispatchRejected = false;
    bool sawPublishedDuringCallback = false;
    bool injectFaultOnMarker2 = false;
};

bool ValidateLiveRoot(const NotificationRecord& rec, void* userData) noexcept {
    const CallbackHarnessState* st = static_cast<const CallbackHarnessState*>(userData);
    return rec.target.slotGeneration == st->liveSlotGen && rec.target.playGeneration == st->livePlayGen;
}

Result<void> OnNotificationCallback(const NotificationRecord& rec, Span<const uint8_t> /*payload*/,
                                    PresentationTurnCoordinator& coord, void* userData) noexcept {
    CallbackHarnessState* st = static_cast<CallbackHarnessState*>(userData);
    if (st->seenCount < 8u) {
        st->seenOrder[st->seenCount++] = rec.markerId;
    }
    st->sawPublishedDuringCallback = coord.IsPublished();

    // Attempt forbidden recursive re-entry -> MUST fail with InvalidState!
    const Result<void> reBegin = coord.BeginUpdateTurn(coord.ActiveObservation());
    if (reBegin.Code() == ErrorCode::InvalidState) {
        st->reentrantBeginRejected = true;
    }
    const Result<DispatchSummary> reDisp = coord.DispatchPublishedNotifications(ValidateLiveRoot, nullptr, userData);
    if (reDisp.Code() == ErrorCode::InvalidState) {
        st->reentrantDispatchRejected = true;
    }

    // Write a control command inside callback -> MUST go strictly to NEXT turn page!
    ControlCommand cmd{};
    cmd.requestId = 100u + rec.markerId;
    cmd.target = rec.target;
    cmd.kind = ControlCommandKind::Restart;
    const Result<void> enq = coord.EnqueueControlForNextTurn(cmd);
    if (enq.IsErr()) {
        return enq;
    }

    if (st->injectFaultOnMarker2 && rec.markerId == 2u) {
        // Return callback fault -> cmd(102) MUST be rolled back, earlier cmd(101) intact, no re-emit!
        return MakeTimeError(ErrorCode::InternalError, "injected callback fault");
    }
    return Result<void>::Success();
}

void TestCallbackReentrancy_DeferredNextTurn_SlotReuse_AndFaults(nova::test::TestContext& ctx) {
    const uint64_t session = 55u;
    const uint64_t worldKey = contract::WorldKey::Pack(1u, 9u).raw;

    static PresentationTurnCoordinator coord;
    NOVA_CHECK(ctx, coord.Initialize().IsOk());

    CallbackHarnessState harness{};
    harness.liveRoot = MakeRoot(session, worldKey, 7u, 1u, 1u, 0u, ClockDomain::Presentation, kRateOne, kUnitU, 4u);
    harness.liveSlotGen = 1u;
    harness.livePlayGen = 1u;
    harness.injectFaultOnMarker2 = true;

    WorldTimeObservation obs1{};
    obs1.session = session;
    obs1.worldKey = worldKey;
    obs1.presentationUpdateSeq = 1u;

    NOVA_CHECK(ctx, coord.BeginUpdateTurn(obs1).IsOk());

    // Stage notifications out of order to verify deterministic sort:
    // UI (domainOrder=1) staged before World (domainOrder=0), fraction 3/4 staged before 1/2!
    NotificationRecord nUi{};
    nUi.sortKey = {0u, 1u, 1u, 4u, 0u, 0u, 0u}; // Independent UI -> MUST sort AFTER World!
    nUi.target = harness.liveRoot.id;
    nUi.markerId = 3u;

    NotificationRecord nWorldLate{};
    nWorldLate.sortKey = {0u, 0u, 3u, 4u, 0u, 0u, 0u};
    nWorldLate.target = harness.liveRoot.id;
    nWorldLate.markerId = 2u; // Will fault!

    NotificationRecord nWorldEarly{};
    nWorldEarly.sortKey = {0u, 0u, 1u, 2u, 0u, 0u, 0u};
    nWorldEarly.target = harness.liveRoot.id;
    nWorldEarly.markerId = 1u;

    NotificationRecord nStaleSlot{};
    nStaleSlot.sortKey = {0u, 0u, 1u, 4u, 0u, 0u, 0u};
    nStaleSlot.target = harness.liveRoot.id;
    nStaleSlot.target.slotGeneration = 99u; // Stale slot generation -> skipped!
    nStaleSlot.markerId = 99u;

    NOVA_CHECK(ctx, coord.StageNotification(nUi).IsOk());
    NOVA_CHECK(ctx, coord.StageNotification(nWorldLate).IsOk());
    NOVA_CHECK(ctx, coord.StageNotification(nWorldEarly).IsOk());
    NOVA_CHECK(ctx, coord.StageNotification(nStaleSlot).IsOk());

    // Dispatching BEFORE PublishTurn must fail!
    NOVA_CHECK(ctx, coord.DispatchPublishedNotifications(ValidateLiveRoot, OnNotificationCallback, &harness).Code() ==
                        ErrorCode::InvalidState);

    NOVA_CHECK(ctx, coord.PublishTurn().IsOk());
    const Result<DispatchSummary> disp =
        coord.DispatchPublishedNotifications(ValidateLiveRoot, OnNotificationCallback, &harness);
    NOVA_CHECK(ctx, disp.IsOk());
    NOVA_CHECK(ctx, disp.Value().publishedCount == 4u);
    NOVA_CHECK(ctx, disp.Value().skippedStaleCount == 1u);
    NOVA_CHECK(ctx, disp.Value().attemptedCount == 3u);
    NOVA_CHECK(ctx, disp.Value().deliveredCount == 2u);
    NOVA_CHECK(ctx, disp.Value().faultedCount == 1u);
    // Callback #2's command was rolled back; callbacks #1 and #3 succeeded -> 2 deferred commands!
    NOVA_CHECK(ctx, disp.Value().deferredCommandsEnqueued == 2u);
    NOVA_CHECK(ctx, coord.NextTurnControlCount() == 2u);
    NOVA_CHECK(ctx, coord.ActiveTurnControls().IsEmpty()); // Current turn NOT mutated!
    NOVA_CHECK(ctx, harness.reentrantBeginRejected);
    NOVA_CHECK(ctx, harness.reentrantDispatchRejected);
    NOVA_CHECK(ctx, harness.sawPublishedDuringCallback);

    // Verify deterministic dispatch order: marker 1 (World 1/2), marker 2 (World 3/4), marker 3 (UI 1/4).
    NOVA_CHECK(ctx, harness.seenCount == 3u);
    NOVA_CHECK(ctx, harness.seenOrder[0] == 1u && harness.seenOrder[1] == 2u && harness.seenOrder[2] == 3u);

    // Next turn flips the double buffer: deferred Restart commands now become frozen ActiveTurnControls!
    WorldTimeObservation obs2 = obs1;
    obs2.presentationUpdateSeq = 2u;
    NOVA_CHECK(ctx, coord.BeginUpdateTurn(obs2).IsOk());
    const Span<const ControlCommand> activeCtrls = coord.ActiveTurnControls();
    NOVA_CHECK(ctx, activeCtrls.Size() == 2u);
    NOVA_CHECK(ctx, activeCtrls[0].requestId == 101u && activeCtrls[0].kind == ControlCommandKind::Restart);
    NOVA_CHECK(ctx, activeCtrls[1].requestId == 103u && activeCtrls[1].kind == ControlCommandKind::Restart);

    // Apply deferred Restart -> increments playGeneration and marks boundary init (zero delta on restart turn).
    NOVA_CHECK(ctx, RestartPlayback(harness.liveRoot).IsOk());
    NOVA_CHECK(ctx, harness.liveRoot.id.playGeneration == 2u);
    NOVA_CHECK(ctx, harness.liveRoot.pendingBoundaryInit);
    harness.livePlayGen = 2u;
    coord.AbortUpdateTurn();
}

// ============================================================================
// Case 7: Recovery Dedup — FactReconciler, DeviceAdvanceLedger & DrainLatch
// ============================================================================

void TestRecoveryDedup_Reconciler_DeviceLedger_AndDrainLatch(nova::test::TestContext& ctx) {
    const uint64_t session = 88u;
    const uint64_t worldKey = contract::WorldKey::Pack(6u, 1u).raw;

    // 7A. FactReconciler: zero-tick rejection, dedup, tick gap, digest conflict, correction batch, out-of-window.
    static FactReconciler rec;
    NOVA_CHECK(ctx, rec.Initialize(session, worldKey, 4u).IsOk()); // Window W = 4 ticks

    // Reject tick == 0 on fresh reconciler (AcceptNormalFact and AdvanceStepEnd).
    FactRecord zeroTickFact{};
    zeroTickFact.key = MakeFactKey(session, worldKey, 0u, 0u);
    zeroTickFact.payloadDigest = 1u;
    NOVA_CHECK(ctx, rec.AcceptNormalFact(zeroTickFact).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, rec.AdvanceStepEnd(0u).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, rec.RetainedCount() == 0u && rec.DeduplicatedCount() == 0u);

    for (uint64_t tick = 1u; tick <= 3u; ++tick) {
        FactRecord f{};
        f.key = MakeFactKey(session, worldKey, tick, 0u);
        f.payloadDigest = 500u + tick;
        const Result<ReconcileAction> act = rec.AcceptNormalFact(f);
        NOVA_CHECK(ctx, act.IsOk() && act.Value() == ReconcileAction::Accepted);
        NOVA_CHECK(ctx, rec.AdvanceStepEnd(tick).IsOk());
    }

    // Reject tick == 0 AFTER ticks have been accepted too (must NOT return DeduplicatedStale or Success).
    NOVA_CHECK(ctx, rec.AcceptNormalFact(zeroTickFact).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, rec.AdvanceStepEnd(0u).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, rec.DeduplicatedCount() == 0u);

    // Tick gap (tick 5 while highWater is 3) rejected!
    FactRecord gapFact{};
    gapFact.key = MakeFactKey(session, worldKey, 5u, 0u);
    gapFact.payloadDigest = 505u;
    NOVA_CHECK(ctx, rec.AcceptNormalFact(gapFact).Code() == ErrorCode::InvalidState);

    // Normal redelivery of tick 2 with identical digest -> Deduplicated!
    FactRecord redeliv{};
    redeliv.key = MakeFactKey(session, worldKey, 2u, 0u);
    redeliv.payloadDigest = 502u;
    const Result<ReconcileAction> dupAct = rec.AcceptNormalFact(redeliv);
    NOVA_CHECK(ctx, dupAct.IsOk() && dupAct.Value() == ReconcileAction::Deduplicated);

    // Normal redelivery with DIFFERENT digest -> rejected (requires explicit correction batch).
    FactRecord conflict = redeliv;
    conflict.payloadDigest = 9999u;
    NOVA_CHECK(ctx, rec.AcceptNormalFact(conflict).Code() == ErrorCode::DuplicateKey);

    // Mark tick 2 fact already dispatched; run explicit correction batch on [2, 3]:
    // tick 2 kept (notificationSuppressed == true), tick 3 canceled, tick 3 new ordinal created.
    NOVA_CHECK(ctx, rec.MarkNotificationDispatched(redeliv.key));
    FactRecord corrInputs[2]{};
    corrInputs[0] = redeliv; // Keep
    corrInputs[1].key = MakeFactKey(session, worldKey, 3u, 1u);
    corrInputs[1].payloadDigest = 777u; // Create (ordinal 0 on tick 3 is missing -> Cancel!)

    FixedArray<CorrectionDiff, 8> diffs{};
    size_t diffCount = 0u;
    NOVA_CHECK(ctx, rec.ApplyCorrectionBatch(2u, 3u, Span<const FactRecord>(corrInputs, 2u), diffs.AsSpan(), diffCount)
                        .IsOk());
    NOVA_CHECK(ctx, diffCount == 3u);
    bool sawKeepSuppressed = false;
    bool sawCancel = false;
    bool sawCreate = false;
    for (size_t i = 0u; i < diffCount; ++i) {
        if (diffs[i].kind == CorrectionDiffKind::Keep && diffs[i].notificationSuppressed) {
            sawKeepSuppressed = true;
        }
        if (diffs[i].kind == CorrectionDiffKind::Cancel) {
            sawCancel = true;
        }
        if (diffs[i].kind == CorrectionDiffKind::Create) {
            sawCreate = true;
        }
    }
    NOVA_CHECK(ctx, sawKeepSuppressed && sawCancel && sawCreate);

    // Advance past window W=4 to tick 8 -> correction starting at tick 2 is out-of-window (InvalidArgument)!
    for (uint64_t tick = 4u; tick <= 8u; ++tick) {
        NOVA_CHECK(ctx, rec.AdvanceStepEnd(tick).IsOk());
    }
    NOVA_CHECK(ctx, rec.ApplyCorrectionBatch(2u, 3u, Span<const FactRecord>(corrInputs, 2u), diffs.AsSpan(), diffCount)
                        .Code() == ErrorCode::InvalidArgument);
    // Stale normal redelivery older than window -> DeduplicatedStale.
    const Result<ReconcileAction> staleAct = rec.AcceptNormalFact(redeliv);
    NOVA_CHECK(ctx, staleAct.IsOk() && staleAct.Value() == ReconcileAction::DeduplicatedStale);

    // 7B. DeviceAdvanceLedger: 3 recovery signals (time-events.md §5 & §6).
    DeviceAdvanceLedger ledger;
    DeviceGroupKey grp{};
    grp.worldKey = worldKey;
    grp.instanceSlot = 1u;
    grp.instanceGeneration = 1u;
    grp.playGeneration = 1u;
    grp.emitterGroupId = 20u;

    DeviceAdvanceKey adv1{};
    adv1.deviceEpoch = 1u;
    adv1.group = grp;
    adv1.firstStep = 30u;
    adv1.lastStep = 33u;
    const uint64_t digest1 = UINT64_C(0x1122334455667788);

    // Signal 1: Rejected before submit -> exact retry allowed -> accepted once!
    NOVA_CHECK(ctx, ledger.RecordPreflightRejected(adv1, digest1).IsOk());
    const Result<SubmitDecision> d1 = ledger.EvaluateSubmission(adv1, digest1);
    NOVA_CHECK(ctx, d1.IsOk() && d1.Value() == SubmitDecision::AllowRecord);
    NOVA_CHECK(ctx, ledger.RecordAccepted(adv1, digest1, 10u, 500u).IsOk());
    NOVA_CHECK(ctx, ledger.EffectiveAcceptCount() == 1u);

    // Signal 2: Accepted, Present fails -> redraw returns ReuseAcceptedOutput (0 extra dispatches!).
    NOVA_CHECK(ctx, ledger.RecordPresentFailed(adv1).IsOk());
    const Result<SubmitDecision> d2 = ledger.EvaluateSubmission(adv1, digest1);
    NOVA_CHECK(ctx, d2.IsOk() && d2.Value() == SubmitDecision::ReuseAcceptedOutput);
    NOVA_CHECK(ctx, ledger.EffectiveAcceptCount() == 1u);
    // Same key with DIFFERENT digest -> conflict error!
    NOVA_CHECK(ctx, ledger.EvaluateSubmission(adv1, digest1 ^ 1u).Code() == ErrorCode::DuplicateKey);

    // Signal 3: Unknown acceptance / DeviceLost -> isolates group; 1st rebuild fails (stays isolated); 2nd rebuild succeeds!
    NOVA_CHECK(ctx, ledger.RecordUnknownOrDeviceLost(grp, 1u).IsOk());
    NOVA_CHECK(ctx, ledger.IsGroupIsolated(grp));
    DeviceAdvanceKey adv2 = adv1;
    adv2.deviceEpoch = 2u;
    const Result<SubmitDecision> dIso = ledger.EvaluateSubmission(adv2, digest1);
    NOVA_CHECK(ctx, dIso.IsOk() && dIso.Value() == SubmitDecision::BlockedIsolated);

    NOVA_CHECK(ctx, ledger.TryRebuildGroup(grp, 2u, false).Code() == ErrorCode::DeviceLost);
    NOVA_CHECK(ctx, ledger.IsGroupIsolated(grp)); // Still isolated after failed rebuild!
    NOVA_CHECK(ctx, ledger.TryRebuildGroup(grp, 2u, true).IsOk());
    NOVA_CHECK(ctx, !ledger.IsGroupIsolated(grp));
    NOVA_CHECK(ctx, ledger.ActiveGroupEpoch(grp) == 2u);
    // Old epoch 1 rejected; new epoch 2 allowed!
    NOVA_CHECK(ctx, ledger.EvaluateSubmission(adv1, digest1).Code() == ErrorCode::VersionMismatch);
    const Result<SubmitDecision> dAfterRebuild = ledger.EvaluateSubmission(adv2, digest1);
    NOVA_CHECK(ctx, dAfterRebuild.IsOk() && dAfterRebuild.Value() == SubmitDecision::AllowRecord);

    // 7C. DrainCompletionTracker (particle-runtime.md §4 step 92 anti-example).
    DrainCompletionTracker drain;
    const PlaybackRootId fxId{session, worldKey, 10u, 1u, 1u};
    NOVA_CHECK(ctx, drain.RegisterInstance(fxId).IsOk());
    NOVA_CHECK(ctx, drain.LatchDrainStep(fxId, 92u).IsOk());
    NOVA_CHECK(ctx, drain.LatchDrainStep(fxId, 93u).IsOk()); // Duplicate/later summary keeps first step 92!
    NOVA_CHECK(ctx, drain.FirstDrainStep(fxId) == 92u);

    uint64_t completedStep = 0u;
    NOVA_CHECK(ctx, drain.TryConsumeCompletion(fxId, 1u, 1u, completedStep));
    NOVA_CHECK(ctx, completedStep == 92u && drain.TotalDispatchedCount() == 1u);
    // Duplicate summary, redraw, and device rebuild MUST NOT emit a second completion!
    drain.NotifyDeviceRebuilt(worldKey);
    NOVA_CHECK(ctx, !drain.TryConsumeCompletion(fxId, 1u, 1u, completedStep));
    NOVA_CHECK(ctx, drain.TotalDispatchedCount() == 1u);

    // Late summary arriving after slot reuse (liveSlotGen == 2 != 1) -> rejected!
    const PlaybackRootId staleFxId{session, worldKey, 11u, 1u, 1u};
    NOVA_CHECK(ctx, drain.LatchDrainStep(staleFxId, 92u).IsOk());
    NOVA_CHECK(ctx, !drain.TryConsumeCompletion(staleFxId, 2u, 1u, completedStep));
    NOVA_CHECK(ctx, drain.TotalDispatchedCount() == 1u);

    // Cancel before drain merge -> suppresses Complete (0 dispatches).
    const PlaybackRootId cancelFxId{session, worldKey, 12u, 1u, 1u};
    NOVA_CHECK(ctx, drain.RegisterInstance(cancelFxId).IsOk());
    drain.CancelInstance(cancelFxId);
    NOVA_CHECK(ctx, drain.LatchDrainStep(cancelFxId, 92u).IsOk());
    NOVA_CHECK(ctx, !drain.TryConsumeCompletion(cancelFxId, 1u, 1u, completedStep));
    NOVA_CHECK(ctx, drain.TotalDispatchedCount() == 1u);
}

// ============================================================================
// Case 8: P01 Contract Interop & Exact Timebase Alignment
// ============================================================================

void TestP01ContractInterop(nova::test::TestContext& ctx) {
    const uint64_t session = 123u;
    const contract::WorldKey wk = contract::WorldKey::Pack(3u, 11u);
    const FactKey fk = MakeFactKey(session, wk.raw, 42u, 5u, UINT64_C(0xAB00000000000001));

    const contract::FactKey cfk = ToContractFactKey(fk);
    NOVA_CHECK(ctx, cfk.IsValid());
    NOVA_CHECK(ctx, FromContractFactKey(cfk) == fk);

    WorldTimeObservation obs{};
    obs.session = session;
    obs.worldKey = wk.raw;
    obs.lastCommittedTick = 42u;
    obs.lifecycleGeneration = 3u;
    obs.presentationUpdateSeq = 17u;
    obs.fixedStepUnits = 2 * kUnitU;
    obs.visualDeltaUnits = kUnitU;
    obs.uiUnscaledDeltaUnits = kUnitU;
    obs.wallDeltaUnits = kUnitU;
    obs.worldPaused = true;
    obs.exactStepMode = false;

    const contract::WorldObservation cObs = ToContractWorldObservation(obs);
    NOVA_CHECK(ctx, cObs.session == session && cObs.world == wk);
    NOVA_CHECK(ctx, cObs.visualDtNs == UINT64_C(7812500));
    NOVA_CHECK(ctx, cObs.fixedDtNs == UINT64_C(15625000));
    NOVA_CHECK(ctx, (cObs.flags & 0x1u) != 0u);

    const Result<int64_t> roundTripU = NsToTimeUnits(cObs.visualDtNs);
    NOVA_CHECK(ctx, roundTripU.IsOk() && roundTripU.Value() == kUnitU);

    const PlaybackRootId pid{session, wk.raw, 5u, 2u, 9u};
    const contract::PresentationHandle ph = ToContractPresentationHandle(pid, contract::ObjectKind::EffectInstance);
    NOVA_CHECK(ctx, ph.IsValid());
    NOVA_CHECK(ctx, FromContractPresentationHandle(ph) == pid);

    DeviceAdvanceKey dak{};
    dak.deviceEpoch = 4u;
    dak.group = DeviceGroupKey{wk.raw, 5u, 2u, 9u, 20u};
    dak.firstStep = 31u;
    dak.lastStep = 33u;
    const contract::DeviceAdvanceKey cdak = ToContractDeviceAdvanceKey(dak);
    NOVA_CHECK(ctx, cdak.IsValid());
    NOVA_CHECK(ctx, FromContractDeviceAdvanceKey(cdak) == dak);

    QueueOverflowDetail ov{};
    ov.queueId = QueueId::ScriptStaging;
    ov.requiredCount = 1u;
    ov.availableCount = 0u;
    ov.firstFailingKey = fk;
    ov.firstFailingOpIndex = 65u;
    contract::FirstErrorLatch latch;
    const contract::FirstError fe = ToContractFirstError(ov, contract::ErrorStage::FixedStepPreflight);
    NOVA_CHECK(ctx, latch.TryLatch(fe));
    NOVA_CHECK(ctx, latch.First().code == contract::ContractError::OutOfCapacity);
    NOVA_CHECK(ctx, latch.First().opIndex == 65u);
    NOVA_CHECK(ctx, latch.First().assetGuid == fk.sourceKey);
}

// ============================================================================
// Case 9: Round 7 Hardening — MarkerCrossing, ConfirmationQueue, Scheduler & Interop
// ============================================================================

struct ReentrantInitResetHarness {
    bool reentrantInitRejected = false;
    bool sawInDispatchAfterReset = false;
    uint32_t deliveredCount = 0u;
};

bool AlwaysLiveValidator(const NotificationRecord&, void*) noexcept {
    return true;
}

Result<void> ReentrantInitResetCallback(const NotificationRecord&, Span<const uint8_t>,
                                        PresentationTurnCoordinator& coord, void* userData) noexcept {
    auto* st = static_cast<ReentrantInitResetHarness*>(userData);
    ++st->deliveredCount;
    if (coord.Initialize().Code() == ErrorCode::InvalidState) {
        st->reentrantInitRejected = true;
    }
    // Reset() during active dispatch MUST be a safe no-op!
    coord.Reset();
    if (coord.InDispatch()) {
        st->sawInDispatchAfterReset = true;
    }
    return Result<void>::Success();
}

void TestR7EdgeCases_MarkerCrossing_ConfirmationQueue_Scheduler_Contract(nova::test::TestContext& ctx) {
    const uint64_t session = 314u;
    const uint64_t worldKey = contract::WorldKey::Pack(7u, 5u).raw;

    // ------------------------------------------------------------------------
    // 9A. marker_crossing: signed overflow safety, INT64_MAX cap, exact O(M) preflight (Loop & PingPong)
    // ------------------------------------------------------------------------
    {
        FixedArray<MarkerCrossingEvent, 32> events{};
        size_t count = 0u;
        size_t required = 0u;

        // 1) Extreme span oldT=-100 -> newT=INT64_MAX (previously signed int64 overflow UB in ComputeCrossingFraction)
        const MarkerSpec midMarker[1] = {{7u, 50}};
        MarkerEvalRequest extremeFwd{};
        extremeFwd.durationUnits = 100;
        extremeFwd.loopMode = LoopMode::Loop;
        extremeFwd.maxLaps = 1u;
        extremeFwd.markers = Span<const MarkerSpec>(midMarker, 1u);
        extremeFwd.oldTimeUnits = -100;
        extremeFwd.newTimeUnits = std::numeric_limits<int64_t>::max();
        NOVA_CHECK(ctx, EvaluateMarkerCrossings(extremeFwd, events.AsSpan(), count, required).IsOk());
        NOVA_CHECK(ctx, count == 2u && required == 2u);
        NOVA_CHECK(ctx, events[0].markerId == 7u && events[0].unwrappedTimeUnits == 50);
        NOVA_CHECK(ctx, events[0].fractionDen > 0u && events[0].fractionNum <= events[0].fractionDen);
        NOVA_CHECK(ctx, events[1].kind == MarkerEventKind::OneShotComplete && events[1].unwrappedTimeUnits == 100);

        // 2) Valid 1-event crossing over wide lapSpan > 2 into a 1-slot buffer (must NOT falsely fail preflight!)
        FixedArray<MarkerCrossingEvent, 1> oneBuf{};
        MarkerEvalRequest wideOne{};
        wideOne.durationUnits = 100;
        wideOne.loopMode = LoopMode::Loop;
        wideOne.maxLaps = 1u;
        wideOne.oldTimeUnits = -500;
        wideOne.newTimeUnits = 500;
        NOVA_CHECK(ctx, EvaluateMarkerCrossings(wideOne, oneBuf.AsSpan(), count, required).IsOk());
        NOVA_CHECK(ctx, count == 1u && required == 1u);
        NOVA_CHECK(ctx, oneBuf[0].kind == MarkerEventKind::OneShotComplete && oneBuf[0].unwrappedTimeUnits == 100);

        // 3) Reverse near INT64_MAX where final lapEnd = lapBase + D > INT64_MAX (skips uncrossable > INT64_MAX)
        const int64_t kDur = 1000;
        const int64_t maxLap = std::numeric_limits<int64_t>::max() / kDur;
        const int64_t maxLapBase = maxLap * kDur;
        const MarkerSpec hiMarker[1] = {{42u, 200}};
        MarkerEvalRequest nearMaxRev{};
        nearMaxRev.durationUnits = kDur;
        nearMaxRev.loopMode = LoopMode::Loop;
        nearMaxRev.maxLaps = 0u;
        nearMaxRev.markers = Span<const MarkerSpec>(hiMarker, 1u);
        nearMaxRev.oldTimeUnits = std::numeric_limits<int64_t>::max();
        nearMaxRev.newTimeUnits = maxLapBase - 500;
        NOVA_CHECK(ctx, EvaluateMarkerCrossings(nearMaxRev, events.AsSpan(), count, required).IsOk());
        NOVA_CHECK(ctx, count == 2u && required == 2u);
        NOVA_CHECK(ctx, events[0].markerId == 42u && events[0].unwrappedTimeUnits == maxLapBase + 200);
        NOVA_CHECK(ctx, events[1].kind == MarkerEventKind::LapBoundary && events[1].unwrappedTimeUnits == maxLapBase);

        // 4) Exact closed-form outRequiredCount for Loop & PingPong on OutOfCapacity (zero partial writes!)
        const MarkerSpec threeMarkers[3] = {{1u, 0}, {2u, 50}, {3u, 100}};
        FixedArray<MarkerCrossingEvent, 4> sentinelBuf{};
        for (size_t i = 0u; i < sentinelBuf.Size(); ++i) {
            sentinelBuf[i].markerId = 0xDEADBEEFu;
        }

        // Loop: 0 -> 1000 (10 laps, D=100, markers at 0, 50, 100):
        // Each lap k=0..9 crosses internal(50), end(100), LapBoundary(100), nextStart(0) for k<9 (start of lap 10 at 1000).
        // Wait: (0, 1000] crosses at 50, [100: end, bnd, start], 150, ..., [1000: end, bnd, start] = 10 * 4 = 40 events!
        MarkerEvalRequest loopExact{};
        loopExact.durationUnits = 100;
        loopExact.loopMode = LoopMode::Loop;
        loopExact.maxLaps = 0u;
        loopExact.markers = Span<const MarkerSpec>(threeMarkers, 3u);
        loopExact.oldTimeUnits = 0;
        loopExact.newTimeUnits = 1000;
        NOVA_CHECK(ctx, EvaluateMarkerCrossings(loopExact, sentinelBuf.AsSpan(), count, required).Code() ==
                            ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, count == 0u && required == 40u);
        NOVA_CHECK(ctx, sentinelBuf[0].markerId == 0xDEADBEEFu && sentinelBuf[3].markerId == 0xDEADBEEFu);

        // Confirm exact match by enumerating into a 48-slot buffer!
        FixedArray<MarkerCrossingEvent, 48> fullLoopBuf{};
        size_t fullLoopCount = 0u;
        size_t fullLoopReq = 0u;
        NOVA_CHECK(ctx, EvaluateMarkerCrossings(loopExact, fullLoopBuf.AsSpan(), fullLoopCount, fullLoopReq).IsOk());
        NOVA_CHECK(ctx, fullLoopCount == required && fullLoopReq == required);

        // PingPong: 0 -> 1000 (10 laps: 5 even + 5 odd, markers 0, 50, 100 -> 3 events per lap = 30 exact events!)
        MarkerEvalRequest ppExact = loopExact;
        ppExact.loopMode = LoopMode::PingPong;
        NOVA_CHECK(ctx, EvaluateMarkerCrossings(ppExact, sentinelBuf.AsSpan(), count, required).Code() ==
                            ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, count == 0u && required == 30u);
        NOVA_CHECK(ctx, sentinelBuf[0].markerId == 0xDEADBEEFu);

        size_t fullPpCount = 0u;
        size_t fullPpReq = 0u;
        NOVA_CHECK(ctx, EvaluateMarkerCrossings(ppExact, fullLoopBuf.AsSpan(), fullPpCount, fullPpReq).IsOk());
        NOVA_CHECK(ctx, fullPpCount == required && fullPpReq == required);
    }

    // ------------------------------------------------------------------------
    // 9B. confirmation_queue: payload ring window bounds, ResetForNewWorld invalidation, -0.0f & high-tick requestId
    // ------------------------------------------------------------------------
    {
        ConfirmationQueueConfig qCfg{};
        qCfg.session = session;
        qCfg.worldKey = worldKey;
        qCfg.recordCapacity = 4u;
        qCfg.stepMarkerCapacity = 4u;
        qCfg.payloadCapacityBytes = 16u;

        static FactConfirmationQueue q;
        NOVA_CHECK(ctx, q.Initialize(qCfg).IsOk());

        const uint8_t p1[8] = {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u};
        const uint8_t p2[8] = {11u, 12u, 13u, 14u, 15u, 16u, 17u, 18u};
        const uint8_t p3[8] = {21u, 22u, 23u, 24u, 25u, 26u, 27u, 28u};

        // Step 1 (offset 0, 8B) and Step 2 (offset 8, 8B)
        NOVA_CHECK(ctx, q.PrepareStep(1u).IsOk());
        FactRecord f1{};
        f1.key = MakeFactKey(session, worldKey, 1u, 0u);
        NOVA_CHECK(ctx, q.StageFact(f1, Span<const uint8_t>(p1, 8u)).IsOk());
        q.CommitStep();

        NOVA_CHECK(ctx, q.PrepareStep(2u).IsOk());
        FactRecord f2{};
        f2.key = MakeFactKey(session, worldKey, 2u, 0u);
        NOVA_CHECK(ctx, q.StageFact(f2, Span<const uint8_t>(p2, 8u)).IsOk());
        q.CommitStep();

        FactRecord peek1{};
        FactRecord peek2{};
        NOVA_CHECK(ctx, q.TryPeekConfirmedRecord(0u, peek1));
        NOVA_CHECK(ctx, q.TryPeekConfirmedRecord(1u, peek2));

        uint8_t readBuf[16]{};
        NOVA_CHECK(ctx, q.TryReadConfirmedPayload(peek1, Span<uint8_t>(readBuf, 8u)));
        NOVA_CHECK(ctx, readBuf[0] == 1u && readBuf[7] == 8u);

        // Consume Step 1 -> peek1's payload window [0..8) is now stale/consumed and MUST be rejected!
        NOVA_CHECK(ctx, q.ConsumeOldestStep().IsOk());
        NOVA_CHECK(ctx, !q.TryReadConfirmedPayload(peek1, Span<uint8_t>(readBuf, 8u)));
        // Over-sized read (> m_confirmedPayloadBytes) MUST also be rejected!
        FactRecord oversized = peek2;
        oversized.payloadSize = 12u;
        NOVA_CHECK(ctx, !q.TryReadConfirmedPayload(oversized, Span<uint8_t>(readBuf, 12u)));
        // Step 2 remains readable!
        NOVA_CHECK(ctx, q.TryReadConfirmedPayload(peek2, Span<uint8_t>(readBuf, 8u)));
        NOVA_CHECK(ctx, readBuf[0] == 11u && readBuf[7] == 18u);

        // Commit Step 3 wrapping around ring buffer -> both Step 2 & Step 3 readable!
        NOVA_CHECK(ctx, q.PrepareStep(3u).IsOk());
        FactRecord f3{};
        f3.key = MakeFactKey(session, worldKey, 3u, 0u);
        NOVA_CHECK(ctx, q.StageFact(f3, Span<const uint8_t>(p3, 8u)).IsOk());
        q.CommitStep();
        FactRecord peek3{};
        NOVA_CHECK(ctx, q.TryPeekConfirmedRecord(1u, peek3));
        NOVA_CHECK(ctx, q.TryReadConfirmedPayload(peek3, Span<uint8_t>(readBuf, 8u)));
        NOVA_CHECK(ctx, readBuf[0] == 21u && readBuf[7] == 28u);

        // -0.0f vs +0.0f canonicalization & high-tick requestId non-collision in StageFromScriptBuffer
        q.ResetForNewWorld(session, worldKey);
        static ScriptStepStaging stPos;
        static ScriptStepStaging stNeg;
        NOVA_CHECK(ctx, stPos.Configure(4u).IsOk() && stNeg.Configure(4u).IsOk());
        const uint64_t hiTick = (UINT64_MAX >> 16u) + 7u;
        ScriptStagedVfxInput vPos{};
        vPos.key = MakeFactKey(session, worldKey, 7u, 0u);
        vPos.assetGuid = UINT64_C(0xAB00000000000009);
        vPos.x = 0.0f;
        vPos.y = 0.0f;
        ScriptStagedVfxInput vNeg = vPos;
        vNeg.x = -0.0f;
        vNeg.y = -0.0f;

        NOVA_CHECK(ctx, stPos.Stage(vPos).IsOk());
        NOVA_CHECK(ctx, stNeg.Stage(vNeg).IsOk());

        NOVA_CHECK(ctx, q.PrepareStep(7u).IsOk());
        NOVA_CHECK(ctx, q.StageFromScriptBuffer(stPos, 7u).IsOk());
        q.CommitStep();
        FactRecord lowTickRec{};
        NOVA_CHECK(ctx, q.TryPeekConfirmedRecord(0u, lowTickRec));

        q.ResetForNewWorld(session, worldKey);
        NOVA_CHECK(ctx, q.PrepareStep(7u).IsOk());
        NOVA_CHECK(ctx, q.StageFromScriptBuffer(stNeg, 7u).IsOk());
        q.CommitStep();
        FactRecord negZeroRec{};
        NOVA_CHECK(ctx, q.TryPeekConfirmedRecord(0u, negZeroRec));
        NOVA_CHECK(ctx, lowTickRec.payloadDigest == negZeroRec.payloadDigest);

        // High tick (> UINT64_MAX >> 16) requestId must be non-zero and distinct from low tick 7!
        stPos.Clear();
        vPos.key = MakeFactKey(session, worldKey, hiTick, 0u);
        NOVA_CHECK(ctx, stPos.Stage(vPos).IsOk());
        q.ResetForNewWorld(session, worldKey);
        NOVA_CHECK(ctx, q.PrepareStep(hiTick).IsOk());
        NOVA_CHECK(ctx, q.StageFromScriptBuffer(stPos, hiTick).IsOk());
        q.CommitStep();
        FactRecord hiTickRec{};
        NOVA_CHECK(ctx, q.TryPeekConfirmedRecord(0u, hiTickRec));
        NOVA_CHECK(ctx, hiTickRec.requestId != 0u && hiTickRec.requestId != lowTickRec.requestId);

        // ResetForNewWorld(0, ...) or (..., 0) invalidates initialization on both queue & reconciler!
        q.ResetForNewWorld(0u, worldKey);
        NOVA_CHECK(ctx, q.PrepareStep(1u).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(ctx, q.Initialize(qCfg).IsOk());
        q.ResetForNewWorld(session, 0u);
        NOVA_CHECK(ctx, q.PrepareStep(1u).Code() == ErrorCode::InvalidState);

        static FactReconciler rec;
        NOVA_CHECK(ctx, rec.Initialize(session, worldKey, 4u, 2u).IsOk());
        FactRecord rf{};
        rf.key = MakeFactKey(session, worldKey, 1u, 0u);
        rf.payloadDigest = 10u;
        NOVA_CHECK(ctx, rec.AcceptNormalFact(rf).IsOk());
        NOVA_CHECK(ctx, rec.AdvanceStepEnd(1u).IsOk());
        // Correction batch exceeding maxRecords=2 fails atomically without mutating retained entries
        FactRecord overCorr[3]{};
        for (uint32_t i = 0u; i < 3u; ++i) {
            overCorr[i].key = MakeFactKey(session, worldKey, 1u, i + 1u);
            overCorr[i].payloadDigest = 100u + i;
        }
        FixedArray<CorrectionDiff, 8> cDiffs{};
        size_t cCount = 0u;
        NOVA_CHECK(ctx, rec.ApplyCorrectionBatch(1u, 1u, Span<const FactRecord>(overCorr, 3u), cDiffs.AsSpan(), cCount)
                            .Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, rec.RetainedCount() == 1u);

        rec.ResetForNewWorld(0u, worldKey);
        NOVA_CHECK(ctx, rec.AcceptNormalFact(rf).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(ctx, rec.AdvanceStepEnd(1u).Code() == ErrorCode::InvalidState);
    }

    // ------------------------------------------------------------------------
    // 9C. presentation_scheduler: re-entrant Init/Reset, invalid ControlCommandKind, Ledger & Drain edges
    // ------------------------------------------------------------------------
    {
        static PresentationTurnCoordinator coord;
        PresentationTurnConfig tCfg{};
        tCfg.notificationCapacity = 4u;
        tCfg.notificationPayloadBytes = 64u;
        tCfg.controlConfig.commandCapacityPerPage = 1u;
        tCfg.controlConfig.payloadCapacityBytesPerPage = 4u;
        NOVA_CHECK(ctx, coord.Initialize(tCfg).IsOk());

        WorldTimeObservation obs{};
        obs.session = session;
        obs.worldKey = worldKey;
        obs.presentationUpdateSeq = 1u;
        NOVA_CHECK(ctx, coord.BeginUpdateTurn(obs).IsOk());
        // Re-entrant Initialize() during active Update turn MUST fail!
        NOVA_CHECK(ctx, coord.Initialize(tCfg).Code() == ErrorCode::InvalidState);

        NotificationRecord n1{};
        n1.target = PlaybackRootId{session, worldKey, 0u, 1u, 1u};
        n1.markerId = 1u;
        NotificationRecord n2 = n1;
        n2.markerId = 2u;
        NOVA_CHECK(ctx, coord.StageNotification(n1).IsOk());
        NOVA_CHECK(ctx, coord.StageNotification(n2).IsOk());
        NOVA_CHECK(ctx, coord.PublishTurn().IsOk());

        ReentrantInitResetHarness reHarness{};
        const Result<DispatchSummary> dRes =
            coord.DispatchPublishedNotifications(AlwaysLiveValidator, ReentrantInitResetCallback, &reHarness);
        NOVA_CHECK(ctx, dRes.IsOk() && dRes.Value().deliveredCount == 2u);
        NOVA_CHECK(ctx, reHarness.deliveredCount == 2u);
        NOVA_CHECK(ctx, reHarness.reentrantInitRejected);
        NOVA_CHECK(ctx, reHarness.sawInDispatchAfterReset);

        // Invalid ControlCommandKind enum rejected; overflow clears stale firstFailingKey!
        ControlCommand badCmd{};
        badCmd.requestId = 1u;
        badCmd.target = n1.target;
        badCmd.kind = static_cast<ControlCommandKind>(99u);
        NOVA_CHECK(ctx, coord.EnqueueControlForNextTurn(badCmd).Code() == ErrorCode::InvalidArgument);

        ControlCommand okCmd = badCmd;
        okCmd.kind = ControlCommandKind::Restart;
        QueueOverflowDetail ov{};
        ov.firstFailingKey = MakeFactKey(session, worldKey, 99u, 99u);
        const uint8_t fiveBytes[5] = {1u, 2u, 3u, 4u, 5u};
        NOVA_CHECK(ctx, coord.EnqueueControlForNextTurn(okCmd, Span<const uint8_t>(fiveBytes, 5u), &ov).Code() ==
                            ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, ov.queueId == QueueId::ControlPayload && ov.firstFailingKey.session == 0u);

        NOVA_CHECK(ctx, coord.EnqueueControlForNextTurn(okCmd).IsOk());
        ov.firstFailingKey = MakeFactKey(session, worldKey, 88u, 88u);
        NOVA_CHECK(ctx, coord.EnqueueControlForNextTurn(okCmd, {}, &ov).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, ov.queueId == QueueId::NextTurnControlCommands && ov.firstFailingKey.session == 0u);

        // DeviceAdvanceLedger: stale epoch, InvalidatedByLoss, invalid rebuild args, capacity preflight zero-leak
        static DeviceAdvanceLedger ledger;
        ledger.Reset();
        const DeviceGroupKey grp{worldKey, 1u, 1u, 1u, 10u};
        const DeviceAdvanceKey kE1{1u, grp, 1u, 1u};
        const DeviceAdvanceKey kE2{2u, grp, 2u, 2u};
        NOVA_CHECK(ctx, ledger.RecordAccepted(kE1, 0x111u, 1u, 10u).IsOk());
        NOVA_CHECK(ctx, ledger.RecordUnknownOrDeviceLost(grp, 1u).IsOk());
        // InvalidatedByLoss rejected in both RecordPreflightRejected and RecordAccepted
        NOVA_CHECK(ctx, ledger.RecordPreflightRejected(kE1, 0x111u).Code() == ErrorCode::DeviceLost);
        NOVA_CHECK(ctx, ledger.RecordAccepted(kE1, 0x111u, 2u, 20u).Code() == ErrorCode::DeviceLost);
        // Invalid TryRebuildGroup args rejected
        const DeviceGroupKey badGrp{0u, 0u, 0u, 0u, 0u};
        NOVA_CHECK(ctx, ledger.TryRebuildGroup(badGrp, 2u, true).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ledger.TryRebuildGroup(grp, 0u, true).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ledger.TryRebuildGroup(grp, 1u, true).Code() == ErrorCode::VersionMismatch);
        NOVA_CHECK(ctx, ledger.TryRebuildGroup(grp, 2u, true).IsOk());
        // Stale epoch 1 rejected in RecordPreflightRejected and RecordAccepted after rebuild to epoch 2!
        const DeviceAdvanceKey kStaleNew{1u, grp, 9u, 9u};
        NOVA_CHECK(ctx, ledger.RecordPreflightRejected(kStaleNew, 0x222u).Code() == ErrorCode::VersionMismatch);
        NOVA_CHECK(ctx, ledger.RecordAccepted(kStaleNew, 0x222u, 3u, 30u).Code() == ErrorCode::VersionMismatch);
        NOVA_CHECK(ctx, ledger.RecordAccepted(kE2, 0x222u, 3u, 30u).IsOk());

        // Fill kMaxEntries, then verify failed call for a brand-new group does NOT leak a group slot!
        ledger.Reset();
        for (size_t i = 0u; i < DeviceAdvanceLedger::kMaxEntries; ++i) {
            DeviceAdvanceKey fillKey{1u, grp, static_cast<uint64_t>(i + 1u), static_cast<uint64_t>(i + 1u)};
            NOVA_CHECK(ctx, ledger.RecordPreflightRejected(fillKey, 0x1000u + i).IsOk());
        }
        const DeviceGroupKey freshGrp{worldKey, 99u, 1u, 1u, 77u};
        const DeviceAdvanceKey overflowKey{1u, freshGrp, 1u, 1u};
        NOVA_CHECK(ctx, ledger.RecordPreflightRejected(overflowKey, 0x555u).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, ledger.ActiveGroupEpoch(freshGrp) == 0u);
        NOVA_CHECK(ctx, ledger.RecordAccepted(overflowKey, 0x555u, 1u, 1u).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, ledger.ActiveGroupEpoch(freshGrp) == 0u);

        // DrainCompletionTracker: pre-register CancelInstance tombstone, outFirstDrainStep zeroing, freeze post-dispatch
        DrainCompletionTracker drain;
        const PlaybackRootId earlyCancelId{session, worldKey, 30u, 1u, 1u};
        drain.CancelInstance(earlyCancelId); // Before RegisterInstance / LatchDrainStep!
        NOVA_CHECK(ctx, drain.LatchDrainStep(earlyCancelId, 50u).IsOk());
        uint64_t outStep = 9999u;
        NOVA_CHECK(ctx, !drain.TryConsumeCompletion(earlyCancelId, 1u, 1u, outStep));
        NOVA_CHECK(ctx, outStep == 0u); // Zeroed on failure!

        const PlaybackRootId freezeId{session, worldKey, 31u, 1u, 1u};
        NOVA_CHECK(ctx, drain.RegisterInstance(freezeId).IsOk());
        NOVA_CHECK(ctx, drain.LatchDrainStep(freezeId, 92u).IsOk());
        outStep = 0u;
        NOVA_CHECK(ctx, drain.TryConsumeCompletion(freezeId, 1u, 1u, outStep));
        NOVA_CHECK(ctx, outStep == 92u);
        // Earlier step arriving AFTER dispatch MUST NOT mutate frozen firstDrainStep!
        NOVA_CHECK(ctx, drain.LatchDrainStep(freezeId, 40u).IsOk());
        NOVA_CHECK(ctx, drain.FirstDrainStep(freezeId) == 92u);
    }

    // ------------------------------------------------------------------------
    // 9D. contract_interop: fail-closed narrowing overflow guards
    // ------------------------------------------------------------------------
    {
        FactKey widePhase = MakeFactKey(session, worldKey, 1u, 0u);
        widePhase.phase = UINT32_C(0x10000); // > UINT16_MAX
        NOVA_CHECK(ctx, !ToContractFactKey(widePhase).IsValid());

        contract::FactKey wideSub = ToContractFactKey(MakeFactKey(session, worldKey, 1u, 0u));
        wideSub.subIndex = UINT32_C(0x10000); // > UINT16_MAX
        NOVA_CHECK(ctx, FromContractFactKey(wideSub).session == 0u);

        const PlaybackRootId widePlayGen{session, worldKey, 1u, 1u, UINT64_C(0x100000000)}; // > UINT32_MAX
        NOVA_CHECK(ctx, !ToContractPresentationHandle(widePlayGen, contract::ObjectKind::EffectInstance).IsValid());

        DeviceAdvanceKey wideAdv{};
        wideAdv.deviceEpoch = 1u;
        wideAdv.group = DeviceGroupKey{worldKey, 1u, 1u, UINT64_C(0x100000000), 1u};
        wideAdv.firstStep = 1u;
        wideAdv.lastStep = 1u;
        NOVA_CHECK(ctx, !ToContractDeviceAdvanceKey(wideAdv).IsValid());
    }
}

} // namespace

int main() {
    nova::test::TestContext ctx{};
    nova::test::RunCase(ctx, "FourDomainTable_TimeEventsSection6", TestFourDomainTable_TimeEventsSection6);
    nova::test::RunCase(ctx, "MarkerCrossings_LoopReverseSeekPrewarm", TestMarkerCrossings_LoopReverseSeekPrewarm);
    nova::test::RunCase(ctx, "P05a_FourSteps256Events_Step2RollbackAndExactRetry",
                        TestP05a_FourSteps256Events_Step2RollbackAndExactRetry);
    nova::test::RunCase(ctx, "V11_ExactRetry_RealtimeTick0Backlog_AndZeroDeltaTransfer",
                        TestV11_ExactRetry_RealtimeTick0Backlog_AndZeroDeltaTransfer);
    nova::test::RunCase(ctx, "CapacityBoundaries_AndNegativeVectors", TestCapacityBoundaries_AndNegativeVectors);
    nova::test::RunCase(ctx, "CallbackReentrancy_DeferredNextTurn_SlotReuse_AndFaults",
                        TestCallbackReentrancy_DeferredNextTurn_SlotReuse_AndFaults);
    nova::test::RunCase(ctx, "RecoveryDedup_Reconciler_DeviceLedger_AndDrainLatch",
                        TestRecoveryDedup_Reconciler_DeviceLedger_AndDrainLatch);
    nova::test::RunCase(ctx, "P01ContractInterop", TestP01ContractInterop);
    nova::test::RunCase(ctx, "R7EdgeCases_MarkerCrossing_ConfirmationQueue_Scheduler_Contract",
                        TestR7EdgeCases_MarkerCrossing_ConfirmationQueue_Scheduler_Contract);

    printf("P05 summary: %llu/%llu cases passed (%llu checks, %llu failures)\n",
           static_cast<unsigned long long>(ctx.cases - ctx.failedCases), static_cast<unsigned long long>(ctx.cases),
           static_cast<unsigned long long>(ctx.checks), static_cast<unsigned long long>(ctx.failures));
    return ctx.failures == 0u ? 0 : 1;
}
