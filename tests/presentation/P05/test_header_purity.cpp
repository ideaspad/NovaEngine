// Standalone public header purity probe for P05 (ADR-0012 / CPP_STYLE §7).
// Verifies that all P05 headers compile cleanly with zero STL containers, -fno-exceptions, -fno-rtti,
// strict ABI/layout/enum invariants, overflow-safe counters, and boundary/negative fail-closed behavior.

#include "presentation_time.hpp"

#include <limits>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <type_traits>

namespace {

using namespace nova;
using namespace nova::presentation::time;

// -----------------------------------------------------------------------------
// Compile-time ABI, Layout, Enum, Overflow & Contract Interop Invariants
// -----------------------------------------------------------------------------

static_assert(sizeof(ClockDomain) == 1u && std::is_same_v<std::underlying_type_t<ClockDomain>, uint8_t>);
static_assert(static_cast<uint8_t>(ClockDomain::FixedUpdate) == 0u &&
              static_cast<uint8_t>(ClockDomain::Presentation) == 1u &&
              static_cast<uint8_t>(ClockDomain::UiUnscaled) == 2u &&
              static_cast<uint8_t>(ClockDomain::Instance) == 3u &&
              static_cast<uint8_t>(ClockDomain::MonotonicWall) == 4u);

static_assert(sizeof(PlaybackDirection) == 1u && std::is_same_v<std::underlying_type_t<PlaybackDirection>, int8_t>);
static_assert(static_cast<int8_t>(PlaybackDirection::Reverse) == -1 &&
              static_cast<int8_t>(PlaybackDirection::Forward) == 1);

static_assert(sizeof(QueueId) == 1u && std::is_same_v<std::underlying_type_t<QueueId>, uint8_t>);
static_assert(static_cast<uint8_t>(QueueId::None) == 0u && static_cast<uint8_t>(QueueId::DrainTracker) == 11u);

static_assert(std::is_trivially_copyable_v<Uint128> && std::is_standard_layout_v<Uint128> && sizeof(Uint128) == 16u &&
              alignof(Uint128) == 8u);
static_assert(std::is_trivially_copyable_v<FactKey> && std::is_standard_layout_v<FactKey> && sizeof(FactKey) == 48u &&
              alignof(FactKey) == 8u && !FactKey{}.IsValid());
static_assert(std::is_trivially_copyable_v<PlaybackRootId> && std::is_standard_layout_v<PlaybackRootId> &&
              sizeof(PlaybackRootId) == 32u && alignof(PlaybackRootId) == 8u && !PlaybackRootId{}.IsValid());
static_assert(std::is_trivially_copyable_v<QueueOverflowDetail> && std::is_standard_layout_v<QueueOverflowDetail>);
static_assert(std::is_trivially_copyable_v<WorldTimeObservation> && std::is_standard_layout_v<WorldTimeObservation>);
static_assert(std::is_trivially_copyable_v<PlaybackRootState> && std::is_standard_layout_v<PlaybackRootState>);
static_assert(std::is_trivially_copyable_v<SubstepPlan> && std::is_standard_layout_v<SubstepPlan>);
static_assert(std::is_trivially_copyable_v<TimeTraceRecord> && std::is_standard_layout_v<TimeTraceRecord>);
static_assert(std::is_trivially_copyable_v<WorldClockConfig> && std::is_standard_layout_v<WorldClockConfig>);
static_assert(std::is_nothrow_default_constructible_v<WorldClockController> &&
              std::is_nothrow_destructible_v<WorldClockController>);

// Checked arithmetic & queue capacity overflow/underflow proofs.
constexpr bool VerifyP05PurityConstexprInvariants() noexcept {
    uint64_t out = 0u;
    if (CheckedAddU64(UINT64_MAX, 1u, out) || !CheckedAddU64(UINT64_MAX - 5u, 5u, out) || out != UINT64_MAX) {
        return false;
    }
    if (CheckedMulU64(UINT64_MAX, 2u, out) || !CheckedMulU64(0u, UINT64_MAX, out) || out != 0u) {
        return false;
    }
    if (!CheckQueueCapacity(256u, 0u, 0u, 256u) || CheckQueueCapacity(256u, 0u, 0u, 257u) ||
        CheckQueueCapacity(256u, 100u, 200u, 1u) || CheckQueueCapacity(256u, 1u, 0u, SIZE_MAX) ||
        AvailableQueueCapacity(256u, 100u, 200u) != 0u || AvailableQueueCapacity(256u, 50u, 6u) != 200u) {
        return false;
    }
    const Uint128 big = MulU64To128(UINT64_MAX, UINT64_MAX);
    if (big.hi != UINT64_MAX - 1u || big.lo != 1u) {
        return false;
    }
    if (CompareFractions(1u, 0u, 0u, 1u) != 0 || CompareFractions(UINT64_MAX, 2u, UINT64_MAX, 3u) != 1) {
        return false;
    }
    const FactKey fkA{1u, 2u, 3u, 0u, 0u, 10u, 0u, 0u, 0u};
    const FactKey fkB{1u, 2u, 3u, 0u, 0u, 10u, 0u, 0u, 1u};
    if (!fkA.IsValid() || fkA.Compare(fkB) != -1 || fkB.Compare(fkA) != 1 || fkA.Compare(fkA) != 0) {
        return false;
    }
    return true;
}
static_assert(VerifyP05PurityConstexprInvariants());

uint64_t gChecks = 0u;
uint64_t gFailures = 0u;

void Check(bool condition, const char* label) noexcept {
    if (gChecks < UINT64_MAX) {
        ++gChecks;
    }
    if (!condition) {
        if (gFailures < UINT64_MAX) {
            ++gFailures;
        }
        printf("FAIL: P05 purity: %s\n", label);
    }
}

} // namespace

int main() {
    // 1. Original baseline initialization probe (preserved).
    WorldClockController clock;
    WorldClockConfig cfg{};
    cfg.session = 1u;
    cfg.worldKey = nova::presentation::contract::WorldKey::Pack(1u, 1u).raw;
    const Result<void> init = clock.Initialize(cfg);
    Check(init.IsOk(), "WorldClockController::Initialize valid config");

    // 2. Negative config boundaries fail closed.
    {
        WorldClockController badClock;
        WorldClockConfig zeroSession = cfg;
        zeroSession.session = 0u;
        Check(badClock.Initialize(zeroSession).IsErr(), "zero session rejected");

        WorldClockConfig zeroWorld = cfg;
        zeroWorld.worldKey = 0u;
        Check(badClock.Initialize(zeroWorld).IsErr(), "zero worldKey rejected");

        WorldClockConfig zeroFixedStep = cfg;
        zeroFixedStep.fixedStepUnits = 0;
        Check(badClock.Initialize(zeroFixedStep).IsErr(), "zero fixedStepUnits rejected");

        WorldClockConfig negFixedStep = cfg;
        negFixedStep.fixedStepUnits = -1;
        Check(badClock.Initialize(negFixedStep).IsErr(), "negative fixedStepUnits rejected");

        WorldClockConfig zeroSubsteps = cfg;
        zeroSubsteps.maxFixedSubstepsPerFrame = 0u;
        Check(badClock.Initialize(zeroSubsteps).IsErr(), "zero maxFixedSubstepsPerFrame rejected");
    }

    // 3. Realtime frame boundary & negative tests (NaN/Inf rejected, redraw-only preserves seq, pause isolates UI).
    {
        const double kNaN = std::numeric_limits<double>::quiet_NaN();
        const double kInf = std::numeric_limits<double>::infinity();
        Check(clock.BeginRealtimeFrame(kNaN).IsErr(), "BeginRealtimeFrame(NaN) rejected");
        Check(clock.BeginRealtimeFrame(kInf).IsErr(), "BeginRealtimeFrame(+Inf) rejected");
        Check(clock.BeginRealtimeFrame(-kInf).IsErr(), "BeginRealtimeFrame(-Inf) rejected");

        const WorldTimeObservation redraw = clock.BeginRedrawOnly();
        Check(redraw.isRedrawOnly && redraw.visualDeltaUnits == 0 && redraw.uiUnscaledDeltaUnits == 0 &&
                  redraw.scheduledFixedSteps == 0u,
              "BeginRedrawOnly emits zero deltas and zero fixed steps");

        clock.SetManualPaused(true);
        const Result<WorldTimeObservation> pausedObs = clock.BeginRealtimeFrameUnits(kTimeUnitsPer60thSecond);
        Check(pausedObs.IsOk() && pausedObs.Value().worldPaused && pausedObs.Value().visualDeltaUnits == 0 &&
                  pausedObs.Value().uiUnscaledDeltaUnits == kTimeUnitsPer60thSecond &&
                  pausedObs.Value().scheduledFixedSteps == 0u,
              "manual pause freezes visual/fixed while preserving UiUnscaled delta");
        (void)clock.FinishFixedBatchAndEnterUpdate(true);

        clock.SetHostBlocked(true);
        const Result<WorldTimeObservation> blockedObs = clock.BeginRealtimeFrameUnits(kTimeUnitsPer60thSecond);
        Check(blockedObs.IsOk() && blockedObs.Value().hostBlocked && blockedObs.Value().visualDeltaUnits == 0 &&
                  blockedObs.Value().uiUnscaledDeltaUnits == 0 && blockedObs.Value().scheduledFixedSteps == 0u,
              "host block freezes all foreground domains including UiUnscaled");
        (void)clock.FinishFixedBatchAndEnterUpdate(true);
        clock.SetHostBlocked(false);
        clock.SetManualPaused(false);
    }

    // 4. Time/rate conversion & checked 128-bit scaling negative/boundary tests.
    {
        const double kNaN = std::numeric_limits<double>::quiet_NaN();
        const double kInf = std::numeric_limits<double>::infinity();
        Check(SecondsToTimeUnits(0.0).IsOk() && SecondsToTimeUnits(0.0).Value() == 0, "SecondsToTimeUnits(0.0)");
        Check(SecondsToTimeUnits(1.0).IsOk() && SecondsToTimeUnits(1.0).Value() == kTimeUnitsPerSecond,
              "SecondsToTimeUnits(1.0)");
        Check(SecondsToTimeUnits(-0.1).IsErr(), "SecondsToTimeUnits negative rejected");
        Check(SecondsToTimeUnits(kNaN).IsErr(), "SecondsToTimeUnits NaN rejected");
        Check(SecondsToTimeUnits(kInf).IsErr(), "SecondsToTimeUnits Inf rejected");
        Check(SecondsToTimeUnits(1e15).IsErr(), "SecondsToTimeUnits overflow rejected");

        Check(RateFromDouble(1.0).IsOk() && RateFromDouble(1.0).Value() == kRateOne, "RateFromDouble(1.0)");
        Check(RateFromDouble(-1.0).IsErr(), "RateFromDouble negative rejected");
        Check(RateFromDouble(kNaN).IsErr(), "RateFromDouble NaN rejected");
        Check(RateFromDouble(1000.0).IsErr(), "RateFromDouble > 64x rejected");

        uint32_t rem = 0u;
        Check(ScaleDeltaUnitsWithRemainderChecked(-1, kRateOne, 0u, rem).IsErr(), "negative delta scaling rejected");
        Check(ScaleDeltaUnitsWithRemainderChecked(100, kRateOne, kRateScale, rem).IsErr(),
              "out-of-range remainder rejected");
        Check(ScaleDeltaUnitsChecked(INT64_MAX, kRateDouble).IsErr(), "int64 overflow scaling rejected");
        const Result<int64_t> halfStep = ScaleDeltaUnitsWithRemainderChecked(1, kRateHalf, 0u, rem);
        Check(halfStep.IsOk() && halfStep.Value() == 0 && rem == kRateHalf, "0.5x remainder carry exact");
    }

    // 5. FactKey Digest determinism & uniqueness.
    {
        const FactKey k1{1u, cfg.worldKey, 10u, 1u, 2u, 100u, 0u, 1u, 0u};
        const FactKey k2{1u, cfg.worldKey, 10u, 1u, 2u, 100u, 0u, 1u, 1u};
        Check(k1.Digest() == k1.Digest() && k1.Digest() != k2.Digest(), "FactKey Digest deterministic and distinct");
    }

    if (gFailures != 0u) {
        printf("FAIL: P05 public header purity probe (%llu/%llu checks passed, %llu failures)\n",
               static_cast<unsigned long long>(gChecks - gFailures), static_cast<unsigned long long>(gChecks),
               static_cast<unsigned long long>(gFailures));
        return 1;
    }
    printf("PASS: P05 public header purity probe (%llu/%llu checks, 0 failures)\n",
           static_cast<unsigned long long>(gChecks), static_cast<unsigned long long>(gChecks));
    return 0;
}
