#include <stdio.h>
#include <type_traits>

#include "diagnostics.hpp"
#include "memory/allocator.hpp"

namespace {

using namespace nova;
using namespace nova::diag;

// ---- Compile-time profile & Shipping compile-out invariants (R7-DIAG-PROFILE) ----
static_assert(NOVA_DIAG_IS_DEBUG + NOVA_DIAG_IS_DEVELOPMENT + NOVA_DIAG_IS_SHIPPING == 1);
#if NOVA_DIAG_IS_SHIPPING
static_assert(CurrentBuildProfile() == BuildProfile::Shipping);
static_assert(NOVA_DIAG_ENABLE_DEBUG_DRAW == 0);
static_assert(NOVA_DIAG_ENABLE_HEAVY_TRACE == 0);
#elif NOVA_DIAG_IS_DEBUG
static_assert(CurrentBuildProfile() == BuildProfile::Debug);
static_assert(NOVA_DIAG_ENABLE_DEBUG_DRAW == 1);
static_assert(NOVA_DIAG_ENABLE_HEAVY_TRACE == 1);
#else
static_assert(CurrentBuildProfile() == BuildProfile::Development);
static_assert(NOVA_DIAG_ENABLE_DEBUG_DRAW == 1);
static_assert(NOVA_DIAG_ENABLE_HEAVY_TRACE == 1);
#endif

static_assert(!IsValidSessionId(0u));
static_assert(IsValidSessionId(UINT64_C(0x0123456789ABCDEF)));
static_assert(CombineSessionId64(SplitSessionId64(UINT64_C(0xFEDCBA9876543210)).low,
                                 SplitSessionId64(UINT64_C(0xFEDCBA9876543210)).high) ==
              UINT64_C(0xFEDCBA9876543210));
static_assert(nova::diag::detail::PassThroughVerify(ErrorCode::Ok) == ErrorCode::Ok);
static_assert(nova::diag::detail::PassThroughVerify(ErrorCode::InvalidState) == ErrorCode::InvalidState);

// ---- Compile-time memory_pressure hysteresis constexpr invariants (R7-DIAG-PROFILE) ----
static_assert(std::is_trivially_copyable_v<MemoryPressureHysteresisConfig>);
static_assert(std::is_trivially_copyable_v<MemoryPressureHysteresis>);
static_assert(std::is_trivially_copyable_v<AssertEvent>);
static_assert(std::is_trivially_copyable_v<AssertStats>);

static_assert(IsValidPressureLevel(PressureLevel::Normal));
static_assert(IsValidPressureLevel(PressureLevel::Soft));
static_assert(IsValidPressureLevel(PressureLevel::Hard));
static_assert(!IsValidPressureLevel(static_cast<PressureLevel>(99u)));

constexpr MemoryPressureHysteresisConfig kValidHystCfg{800u, 600u, 1200u, 1000u};
constexpr MemoryPressureHysteresisConfig kZeroHystCfg{0u, 0u, 0u, 0u};
constexpr MemoryPressureHysteresisConfig kZeroSoftExitCfg{800u, 0u, 1200u, 1000u};
constexpr MemoryPressureHysteresisConfig kInvertedSoftCfg{600u, 800u, 1200u, 1000u};
constexpr MemoryPressureHysteresisConfig kInvertedHardCfg{800u, 600u, 1000u, 1200u};
constexpr MemoryPressureHysteresisConfig kSoftAboveHardCfg{1300u, 600u, 1200u, 1000u};
constexpr MemoryPressureHysteresisConfig kSoftExitAboveHardExitCfg{800u, 700u, 1200u, 650u};

static_assert(IsValidPressureHysteresisConfig(kValidHystCfg));
static_assert(!IsValidPressureHysteresisConfig(kZeroHystCfg));
static_assert(!IsValidPressureHysteresisConfig(kZeroSoftExitCfg));
static_assert(!IsValidPressureHysteresisConfig(kInvertedSoftCfg));
static_assert(!IsValidPressureHysteresisConfig(kInvertedHardCfg));
static_assert(!IsValidPressureHysteresisConfig(kSoftAboveHardCfg));
static_assert(!IsValidPressureHysteresisConfig(kSoftExitAboveHardExitCfg));

// Invalid config fails closed to Normal even from Hard with huge occupancy.
static_assert(ClassifyPressureWithHysteresis(PressureLevel::Hard, UINT64_C(999999), kInvertedSoftCfg) ==
              PressureLevel::Normal);

// Hysteresis dead-band and transition boundaries.
static_assert(ClassifyPressureWithHysteresis(PressureLevel::Normal, 799u, kValidHystCfg) == PressureLevel::Normal);
static_assert(ClassifyPressureWithHysteresis(PressureLevel::Normal, 800u, kValidHystCfg) == PressureLevel::Soft);
static_assert(ClassifyPressureWithHysteresis(PressureLevel::Normal, 1200u, kValidHystCfg) == PressureLevel::Hard);

static_assert(ClassifyPressureWithHysteresis(PressureLevel::Soft, 600u, kValidHystCfg) == PressureLevel::Soft);
static_assert(ClassifyPressureWithHysteresis(PressureLevel::Soft, 1199u, kValidHystCfg) == PressureLevel::Soft);
static_assert(ClassifyPressureWithHysteresis(PressureLevel::Soft, 599u, kValidHystCfg) == PressureLevel::Normal);
static_assert(ClassifyPressureWithHysteresis(PressureLevel::Soft, 1200u, kValidHystCfg) == PressureLevel::Hard);

static_assert(ClassifyPressureWithHysteresis(PressureLevel::Hard, 1000u, kValidHystCfg) == PressureLevel::Hard);
static_assert(ClassifyPressureWithHysteresis(PressureLevel::Hard, 999u, kValidHystCfg) == PressureLevel::Soft);
static_assert(ClassifyPressureWithHysteresis(PressureLevel::Hard, 600u, kValidHystCfg) == PressureLevel::Soft);
static_assert(ClassifyPressureWithHysteresis(PressureLevel::Hard, 599u, kValidHystCfg) == PressureLevel::Normal);

// Out-of-range currentLevel falls back cleanly to enter thresholds without UB.
static_assert(ClassifyPressureWithHysteresis(static_cast<PressureLevel>(99u), 799u, kValidHystCfg) ==
              PressureLevel::Normal);
static_assert(ClassifyPressureWithHysteresis(static_cast<PressureLevel>(99u), 800u, kValidHystCfg) ==
              PressureLevel::Soft);
static_assert(ClassifyPressureWithHysteresis(static_cast<PressureLevel>(99u), 1200u, kValidHystCfg) ==
              PressureLevel::Hard);

constexpr bool VerifyHysteresisTrackerConstexpr() noexcept {
    MemoryPressureHysteresis tracker{};
    if (tracker.IsConfigured() || tracker.CurrentLevel() != PressureLevel::Normal || tracker.TransitionCount() != 0u) {
        return false;
    }
    if (tracker.Update(999999u) != PressureLevel::Normal || tracker.TransitionCount() != 0u) {
        return false;
    }
    if (tracker.Configure(kInvertedHardCfg) != ErrorCode::InvalidArgument || tracker.IsConfigured()) {
        return false;
    }
    if (tracker.Configure(kValidHystCfg) != ErrorCode::Ok || !tracker.IsConfigured()) {
        return false;
    }
    if (tracker.Update(799u) != PressureLevel::Normal || tracker.TransitionCount() != 0u) {
        return false;
    }
    if (tracker.Update(800u) != PressureLevel::Soft || tracker.TransitionCount() != 1u) {
        return false;
    }
    if (tracker.Update(650u) != PressureLevel::Soft || tracker.TransitionCount() != 1u) {
        return false;
    }
    if (tracker.Update(1200u) != PressureLevel::Hard || tracker.TransitionCount() != 2u) {
        return false;
    }
    if (tracker.Update(1050u) != PressureLevel::Hard || tracker.TransitionCount() != 2u) {
        return false;
    }
    if (tracker.Update(950u) != PressureLevel::Soft || tracker.TransitionCount() != 3u) {
        return false;
    }
    if (tracker.Update(599u) != PressureLevel::Normal || tracker.TransitionCount() != 4u) {
        return false;
    }
    tracker.Reset();
    if (!tracker.IsConfigured() || tracker.CurrentLevel() != PressureLevel::Normal || tracker.TransitionCount() != 0u) {
        return false;
    }
    if (tracker.Update(1200u) != PressureLevel::Hard || tracker.TransitionCount() != 1u) {
        return false;
    }
    if (tracker.Update(599u) != PressureLevel::Normal || tracker.TransitionCount() != 2u) {
        return false;
    }
    return true;
}

static_assert(VerifyHysteresisTrackerConstexpr());

struct AssertCaptureState {
    uint32_t calls = 0;
    AssertEvent lastEvent{};
    AssertAction actionToReturn = AssertAction::Continue;
};

AssertAction PurityAssertHandler(void* userData, const AssertEvent& event) noexcept {
    auto* state = static_cast<AssertCaptureState*>(userData);
    ++state->calls;
    state->lastEvent = event;
    return state->actionToReturn;
}

[[maybe_unused]] const char* EvalMsgSideEffect(int* counter) noexcept {
    ++(*counter);
    return "purity-assert-msg";
}

[[maybe_unused]] ErrorCode EvalErrSideEffect(int* counter) noexcept {
    ++(*counter);
    return ErrorCode::InvalidState;
}

[[maybe_unused]] uint64_t MockClockNs(void* state) noexcept {
    uint64_t* counter = static_cast<uint64_t*>(state);
    *counter += 1000u;
    return *counter;
}

bool VerifyMacroShortCircuitAndShippingRedaction() noexcept {
    AssertCaptureState capture{};
    ResetAssertStats();
    SetAssertHandler(&PurityAssertHandler, &capture);

    // 1. Passing conditions MUST short-circuit error/message arguments in ALL profiles.
    int assertTrueMsgEval = 0;
    int verifyTrueCondEval = 0;
    int verifyTrueErrEval = 0;
    int verifyTrueMsgEval = 0;
    int debugAssertTrueCondEval = 0;
    int debugAssertTrueMsgEval = 0;

    NOVA_ASSERT(true, EvalMsgSideEffect(&assertTrueMsgEval));
    const ErrorCode okVerify = NOVA_VERIFY((++verifyTrueCondEval, true), EvalErrSideEffect(&verifyTrueErrEval),
                                           EvalMsgSideEffect(&verifyTrueMsgEval));
    NOVA_DEBUG_ASSERT((++debugAssertTrueCondEval, true), EvalMsgSideEffect(&debugAssertTrueMsgEval));

    if (assertTrueMsgEval != 0 || okVerify != ErrorCode::Ok || verifyTrueCondEval != 1 || verifyTrueErrEval != 0 ||
        verifyTrueMsgEval != 0 || debugAssertTrueMsgEval != 0 || capture.calls != 0u) {
        SetAssertHandler(nullptr, nullptr);
        ResetAssertStats();
        return false;
    }
#if NOVA_DIAG_IS_DEBUG
    if (debugAssertTrueCondEval != 1) {
        SetAssertHandler(nullptr, nullptr);
        ResetAssertStats();
        return false;
    }
#else
    if (debugAssertTrueCondEval != 0) {
        SetAssertHandler(nullptr, nullptr);
        ResetAssertStats();
        return false;
    }
#endif

    // 2. Failing NOVA_ASSERT: Shipping redacts all fields and skips message evaluation.
    int assertFailMsgEval = 0;
    NOVA_ASSERT(false, EvalMsgSideEffect(&assertFailMsgEval));
    if (capture.calls != 1u || capture.lastEvent.tier != AssertTier::Assert) {
        SetAssertHandler(nullptr, nullptr);
        ResetAssertStats();
        return false;
    }
#if NOVA_DIAG_IS_SHIPPING
    if (assertFailMsgEval != 0 || !capture.lastEvent.redacted || capture.lastEvent.expression != nullptr ||
        capture.lastEvent.file != nullptr || capture.lastEvent.line != 0u || capture.lastEvent.message != nullptr) {
        SetAssertHandler(nullptr, nullptr);
        ResetAssertStats();
        return false;
    }
#else
    if (assertFailMsgEval != 1 || capture.lastEvent.redacted || capture.lastEvent.expression == nullptr ||
        capture.lastEvent.file == nullptr || capture.lastEvent.line == 0u || capture.lastEvent.message == nullptr) {
        SetAssertHandler(nullptr, nullptr);
        ResetAssertStats();
        return false;
    }
#endif

    // 3. Failing NOVA_VERIFY: condition & errCode evaluate in all profiles; message stripped & redacted in Shipping.
    int verifyFailCondEval = 0;
    int verifyFailErrEval = 0;
    int verifyFailMsgEval = 0;
    const ErrorCode failVerify = NOVA_VERIFY((++verifyFailCondEval, false), EvalErrSideEffect(&verifyFailErrEval),
                                             EvalMsgSideEffect(&verifyFailMsgEval));
    if (failVerify != ErrorCode::InvalidState || verifyFailCondEval != 1 || verifyFailErrEval != 1 ||
        capture.calls != 2u || capture.lastEvent.tier != AssertTier::Verify ||
        capture.lastEvent.errorCode != ErrorCode::InvalidState) {
        SetAssertHandler(nullptr, nullptr);
        ResetAssertStats();
        return false;
    }
#if NOVA_DIAG_IS_SHIPPING
    if (verifyFailMsgEval != 0 || !capture.lastEvent.redacted || capture.lastEvent.expression != nullptr ||
        capture.lastEvent.file != nullptr || capture.lastEvent.line != 0u || capture.lastEvent.message != nullptr) {
        SetAssertHandler(nullptr, nullptr);
        ResetAssertStats();
        return false;
    }
#else
    if (verifyFailMsgEval != 1 || capture.lastEvent.redacted || capture.lastEvent.expression == nullptr ||
        capture.lastEvent.file == nullptr || capture.lastEvent.line == 0u || capture.lastEvent.message == nullptr) {
        SetAssertHandler(nullptr, nullptr);
        ResetAssertStats();
        return false;
    }
#endif

    // 4. NOVA_VERIFY(false, ErrorCode::Ok, ...) normalizes to InternalError in all profiles.
    const ErrorCode normalized = NOVA_VERIFY(false, ErrorCode::Ok, "normalize-ok");
    if (normalized != ErrorCode::InternalError || capture.calls != 3u) {
        SetAssertHandler(nullptr, nullptr);
        ResetAssertStats();
        return false;
    }

    // 5. Out-of-range AssertAction from handler falls back safely to profile default.
    capture.actionToReturn = static_cast<AssertAction>(99u);
    const AssertStats statsBefore = GetAssertStats();
    NOVA_ASSERT(false, "invalid-action");
    const AssertStats statsAfter = GetAssertStats();
    if (statsAfter.assertFailures != statsBefore.assertFailures + 1u) {
        SetAssertHandler(nullptr, nullptr);
        ResetAssertStats();
        return false;
    }
#if NOVA_DIAG_IS_DEBUG
    if (statsAfter.breakRequests != statsBefore.breakRequests + 1u) {
        SetAssertHandler(nullptr, nullptr);
        ResetAssertStats();
        return false;
    }
#elif NOVA_DIAG_IS_SHIPPING
    if (statsAfter.degradeEvents != statsBefore.degradeEvents + 1u) {
        SetAssertHandler(nullptr, nullptr);
        ResetAssertStats();
        return false;
    }
#else
    if (statsAfter.breakRequests != statsBefore.breakRequests ||
        statsAfter.degradeEvents != statsBefore.degradeEvents) {
        SetAssertHandler(nullptr, nullptr);
        ResetAssertStats();
        return false;
    }
#endif

    SetAssertHandler(nullptr, &capture);
    ResetAssertStats();
    return true;
}

} // namespace

int main() {
    using namespace nova;
    using namespace nova::diag;

    int debugDrawSideEffect = 0;
    int debugDrawRawSideEffect = 0;
    int profileFrameSideEffect = 0;
    int profileScopeSideEffect = 0;
    int telemetrySideEffect = 0;
    int verifySideEffect = 0;
    uint64_t clockCounter = 0;

    HeapAllocator allocator;
    static MemoryTagRegistry memoryRegistry;
    static DiagnosticsServer server;
    static CpuProfiler cpuProfiler;
    static FailureCaptureBuffer failureBuffer;
    static StructuredLogger logger;
    memoryRegistry.Reset();
    server.Reset();
    cpuProfiler.Reset();
    failureBuffer.Reset();
    logger.Reset();

    if (!VerifyMacroShortCircuitAndShippingRedaction()) {
        return 7;
    }

    // Runtime MemoryPressureHysteresis with MemoryTagRegistry: GPU estimate bytes never trigger CPU pressure.
    {
        MemoryPressureHysteresis runtimeHyst{};
        if (runtimeHyst.Configure(kValidHystCfg) != ErrorCode::Ok) {
            return 8;
        }
        if (memoryRegistry.RecordAlloc(MemoryTag::RHI_GPU_Est, 4096u) != ErrorCode::Ok) {
            return 8;
        }
        if (runtimeHyst.Update(memoryRegistry) != PressureLevel::Normal || runtimeHyst.TransitionCount() != 0u) {
            return 8;
        }
        if (memoryRegistry.RecordAlloc(MemoryTag::Asset, 900u) != ErrorCode::Ok ||
            runtimeHyst.Update(memoryRegistry) != PressureLevel::Soft) {
            return 8;
        }
        if (memoryRegistry.RecordFree(MemoryTag::Asset, 200u) != ErrorCode::Ok ||
            runtimeHyst.Update(memoryRegistry) != PressureLevel::Soft) {
            return 8;
        }
        if (memoryRegistry.RecordFree(MemoryTag::Asset, 700u) != ErrorCode::Ok ||
            runtimeHyst.Update(memoryRegistry) != PressureLevel::Normal) {
            return 8;
        }
        if (memoryRegistry.RecordFree(MemoryTag::RHI_GPU_Est, 4096u) != ErrorCode::Ok) {
            return 8;
        }
    }

#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    static TelemetryCollector telemetryCollector;
    telemetryCollector.Reset();
#endif

#if NOVA_DIAG_ENABLE_DEBUG_DRAW
    DebugDrawCollector collector;
    DebugDrawBudget budget{};
    budget.maxLines2D = 64;
    budget.maxRects2D = 16;
    budget.maxCircles2D = 16;
    budget.maxMarkers2D = 16;
    if (collector.Initialize(allocator.Context(), budget, &memoryRegistry) != ErrorCode::Ok) {
        return 1;
    }
#endif

    NOVA_DEBUG_DRAW(++debugDrawRawSideEffect);
    NOVA_DEBUG_DRAW_BEGIN_FRAME(collector, 1u, 0.016f);
    NOVA_DEBUG_DRAW_LINE_2D(collector, Vec2(static_cast<float>(++debugDrawSideEffect), 0.0f), Vec2(10.0f, 10.0f),
                            ColorRGBA8(255, 0, 0, 255), DebugDrawSpace::World, 1u, 0u, 0.0f);
    NOVA_DEBUG_DRAW_END_FRAME(collector);

    NOVA_PROFILE_FRAME(cpuProfiler, (++profileFrameSideEffect, 1u), 16.0);
    {
        NOVA_PROFILE_SCOPE(cpuProfiler, "PurityScope", (++profileScopeSideEffect, 1u), 1u, &MockClockNs, &clockCounter);
    }

    NOVA_TELEMETRY_UPDATE_JOBS(telemetryCollector, (++telemetrySideEffect, JobPoolTelemetry{}));
    NOVA_TELEMETRY_UPDATE_UI(telemetryCollector, (++telemetrySideEffect, UiSubsystemTelemetry{}));
    NOVA_TELEMETRY_UPDATE_VFX(telemetryCollector, (++telemetrySideEffect, VfxSubsystemTelemetry{}));
    NOVA_TELEMETRY_UPDATE_SCRIPTING(telemetryCollector, (++telemetrySideEffect, ScriptHotReloadTelemetry{}));
    NOVA_TELEMETRY_UPDATE_MEMORY_RESIDENCY(telemetryCollector, (++telemetrySideEffect, MemoryResidencyTelemetry{}));
    NOVA_TELEMETRY_UPDATE_FRAME_TIMING(telemetryCollector, (++telemetrySideEffect, FrameTimingTelemetry{}));
    NOVA_TELEMETRY_UPDATE_RENDER_BATCH_SHADER(telemetryCollector,
                                              (++telemetrySideEffect, RenderBatchShaderTelemetry{}));

    const ErrorCode verifyResult = NOVA_VERIFY((++verifySideEffect, true), ErrorCode::InvalidState, "purity verify");
    if (verifyResult != ErrorCode::Ok || verifySideEffect != 1) {
        return 2;
    }

    const MetricValue missing = server.QueryMetric(9999u);
    if (missing.state != MetricState::Unavailable) {
        return 3;
    }

    logger.SetWebConsoleSinkEnabled(true);
#if NOVA_DIAG_IS_SHIPPING
    if (logger.IsWebConsoleSinkEnabled()) {
        return 9;
    }
#else
    if (!logger.IsWebConsoleSinkEnabled()) {
        return 9;
    }
    logger.SetWebConsoleSinkEnabled(false);
#endif

#if NOVA_DIAG_ENABLE_DEBUG_DRAW
    if (debugDrawSideEffect != 1 || debugDrawRawSideEffect != 1 || profileFrameSideEffect != 1 ||
        profileScopeSideEffect != 1 || clockCounter != 2000u || telemetrySideEffect != 7) {
        return 4;
    }
    collector.Shutdown();
#else
    if (debugDrawSideEffect != 0 || debugDrawRawSideEffect != 0 || profileFrameSideEffect != 0 ||
        profileScopeSideEffect != 0 || clockCounter != 0u || telemetrySideEffect != 0) {
        return 5;
    }
#endif

    if (allocator.ActiveCount() != 0 || allocator.ActiveBytes() != 0 || !memoryRegistry.VerifyAllBalances()) {
        return 6;
    }

    (void)failureBuffer.HasCapturedFailure();
    printf("NOVA_DIAG_PURITY profile=%s tag=%s draw_eval=%d verify_eval=%d leaks=0 ok\n",
           BuildProfileName(CurrentBuildProfile()), DiagnosticsVersionTag(), debugDrawSideEffect, verifySideEffect);
    return 0;
}
