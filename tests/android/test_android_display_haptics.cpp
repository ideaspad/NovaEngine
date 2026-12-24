// Wave 13 Windows-portable C++20 contract tests for Android DisplayMetricsTransaction
// (density/DPI scale, display cutout + gesture navigation safe-area insets, orientation &
// foldable resize commit/rollback) and PalHapticsController (VibratorManager / InputDevice
// dual-motor rumble sink contract with mandatory auto-mute on OnPause, OnWindowFocusLost,
// OnStop, OnControllerDisconnected, and Shutdown).
//
// Strictly zero-STL (ADR-0012): compiles with /std:c++20 /W4 /WX /EHs-c- /GR- on MSVC
// and -std=c++20 -Wall -Wextra -Werror -fno-exceptions -fno-rtti on Clang/GCC.
//
// Honest boundary: Windows-host contract verification only (no physical Android device /
// Android NDK APK hardware VibratorManager or SurfaceView execution).

#include "android_display_haptics.hpp"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {

using namespace nova;
using namespace nova::pal;
using namespace nova::android_game;

int gChecks = 0;
int gFailures = 0;

void Expect(bool cond, const char* expr, int line) noexcept {
    ++gChecks;
    if (!cond) {
        ++gFailures;
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(expr) Expect(static_cast<bool>(expr), #expr, __LINE__)

[[nodiscard]] bool ApproxEq(float a, float b, float eps = 1e-4f) noexcept {
    return fabsf(a - b) <= eps;
}

struct MockSinkRecord {
    uint32_t slotIndex = 0u;
    uint64_t generation = 0u;
    HapticsMotorState motors{};
};

class MockPalHapticsSink final : public IHapticsSink {
public:
    static constexpr size_t kCapacity = 64u;

    void ApplyMotorState(uint32_t slotIndex, uint64_t deviceGeneration, HapticsMotorState motors) override {
        ++totalWrites;
        if (!motors.IsActive()) {
            ++zeroWrites;
        }
        if (slotIndex < kMaxGamepadSlots) {
            lastMotors[slotIndex] = motors;
            lastGeneration[slotIndex] = deviceGeneration;
        }
        if (recordCount < kCapacity) {
            records[recordCount++] = {slotIndex, deviceGeneration, motors};
        }
    }

    uint64_t totalWrites = 0u;
    uint64_t zeroWrites = 0u;
    size_t recordCount = 0u;
    FixedArray<MockSinkRecord, kCapacity> records{};
    FixedArray<HapticsMotorState, kMaxGamepadSlots> lastMotors{};
    FixedArray<uint64_t, kMaxGamepadSlots> lastGeneration{};
};

struct FakeAndroidVibratorState {
    uint32_t calls = 0u;
    uint32_t cancelCalls = 0u;
    int32_t returnStatus = kAndroidStatusOk;
    uint32_t lastSlot = 0u;
    uint64_t lastGeneration = 0u;
    AndroidVibratorCommand lastCommand{};
    FixedArray<AndroidVibratorCommand, kMaxGamepadSlots> slotCommands{};
};

int32_t FakeAndroidVibratorDispatch(void* userContext, uint32_t slotIndex, uint64_t deviceGeneration,
                                    const AndroidVibratorCommand* command) noexcept {
    auto* state = static_cast<FakeAndroidVibratorState*>(userContext);
    if (state == nullptr || command == nullptr) {
        return -22;
    }
    ++state->calls;
    if (command->cancel) {
        ++state->cancelCalls;
    }
    state->lastSlot = slotIndex;
    state->lastGeneration = deviceGeneration;
    state->lastCommand = *command;
    if (slotIndex < kMaxGamepadSlots) {
        state->slotCommands[slotIndex] = *command;
    }
    return state->returnStatus;
}

void TestDisplayMetricsDensityCutoutFoldableCommitRollback() noexcept {
    AndroidDisplayHapticsBridge bridge{};
    CHECK(!bridge.HasCommittedDisplayMetrics());
    CHECK(bridge.MetricsGeneration() == 0u);
    CHECK(ApproxEq(bridge.ActiveDensity(), 1.0f));
    CHECK(ApproxEq(bridge.ActiveDpiScale(), 1.0f));
    CHECK(!bridge.IsFolded());

    // Safe-area update before any commit must fail closed.
    const auto preSafe = bridge.StageSafeAreaUpdate({24.0f, 16.0f, 0.0f, 0.0f});
    CHECK(!preSafe && preSafe.GetError().code == ErrorCode::InvalidState);

    // 1. Initial portrait commit: 1080x2400 @ 480 DPI (xxhdpi = 3.0x -> logical 360x800).
    // Cutout top=108px (36dp), gesture nav bottom=72px (24dp) and left/right edge swipe 36px (12dp).
    AndroidDisplayConfig portraitCfg{};
    portraitCfg.physicalWidth = 1080u;
    portraitCfg.physicalHeight = 2400u;
    portraitCfg.density = 3.0f;
    portraitCfg.displayCutoutPx = {108.0f, 0.0f, 0.0f, 0.0f};
    portraitCfg.gestureNavInsetsPx = {72.0f, 72.0f, 36.0f, 36.0f};
    portraitCfg.orientation = DisplayOrientation::Portrait;
    portraitCfg.displayId = 0u;
    portraitCfg.folded = true;

    const auto s1 = bridge.StageAndroidDisplayConfig(portraitCfg);
    CHECK(s1 && s1.Value() == 1u);
    CHECK(bridge.HasStagedDisplayMetrics() && bridge.StagedDisplayMetricsCount() == 1u);
    // Staging must never mutate committed state or folded posture.
    CHECK(!bridge.HasCommittedDisplayMetrics() && bridge.MetricsGeneration() == 0u);
    CHECK(!bridge.IsFolded());

    const auto c1 = bridge.CommitDisplayMetrics();
    CHECK(c1);
    CHECK(c1.Value().metricsGeneration == 1u);
    CHECK(c1.Value().logicalWidth == 360u && c1.Value().logicalHeight == 800u);
    CHECK(c1.Value().physicalWidth == 1080u && c1.Value().physicalHeight == 2400u);
    CHECK(ApproxEq(c1.Value().dpiScale, 3.0f));
    CHECK(c1.Value().orientation == DisplayOrientation::Portrait);
    // Combined per-edge max(cutout, gesture) / 3.0f: top=max(108,72)/3=36, bottom=72/3=24, left=12, right=12.
    CHECK(ApproxEq(c1.Value().safeArea.top, 36.0f));
    CHECK(ApproxEq(c1.Value().safeArea.bottom, 24.0f));
    CHECK(ApproxEq(c1.Value().safeArea.left, 12.0f));
    CHECK(ApproxEq(c1.Value().safeArea.right, 12.0f));
    CHECK(ApproxEq(c1.Value().SafeViewportWidth(), 336.0f));
    CHECK(ApproxEq(c1.Value().SafeViewportHeight(), 740.0f));
    CHECK(bridge.IsFolded());
    CHECK(bridge.MetricsGeneration() == 1u);
    CHECK(!bridge.HasStagedDisplayMetrics());

    // 2. Rapid foldable unfold + rotation sequence coalesced into a single atomic commit.
    // Intermediate 1: rotated landscape cover screen (2400x1080 @ 3.0x, punch-hole on left).
    CHECK(bridge.StageAndroidPhysicalInsets(
        2400u, 1080u, 3.0f,
        {0.0f, 0.0f, 108.0f, 0.0f},
        {72.0f, 48.0f, 36.0f, 36.0f},
        0u, DisplayOrientation::LandscapeLeft, true));
    // Intermediate 2: hinge opening transition (1768x2208 @ 2.5x).
    CHECK(bridge.StageAndroidDpiMetrics(
        1768u, 2208u, 400u, {20.0f, 20.0f, 0.0f, 0.0f}, 1u, DisplayOrientation::Portrait));
    // Final: unfolded tablet landscape (2208x1768 @ 2.5x -> logical 883x707, inner cutout top=60px, gesture bottom=50px).
    AndroidDisplayConfig unfoldedCfg{};
    unfoldedCfg.physicalWidth = 2208u;
    unfoldedCfg.physicalHeight = 1768u;
    unfoldedCfg.density = 2.5f;
    unfoldedCfg.displayCutoutPx = {60.0f, 0.0f, 0.0f, 0.0f};
    unfoldedCfg.gestureNavInsetsPx = {40.0f, 50.0f, 25.0f, 25.0f};
    unfoldedCfg.orientation = DisplayOrientation::LandscapeRight;
    unfoldedCfg.displayId = 1u;
    unfoldedCfg.folded = false;
    CHECK(bridge.StageAndroidDisplayConfig(unfoldedCfg));

    CHECK(bridge.StagedDisplayMetricsCount() == 3u);
    // Committed metrics stay untouched until atomic CommitDisplayMetrics().
    CHECK(bridge.MetricsGeneration() == 1u);
    CHECK(bridge.IsFolded());
    CHECK(ApproxEq(bridge.ActiveDensity(), 3.0f));

    const auto c2 = bridge.CommitDisplayMetrics();
    CHECK(c2);
    CHECK(c2.Value().metricsGeneration == 2u);
    CHECK(c2.Value().logicalWidth == 883u && c2.Value().logicalHeight == 707u);
    CHECK(c2.Value().physicalWidth == 2208u && c2.Value().physicalHeight == 1768u);
    CHECK(ApproxEq(c2.Value().dpiScale, 2.5f));
    CHECK(c2.Value().orientation == DisplayOrientation::LandscapeRight);
    CHECK(ApproxEq(c2.Value().safeArea.top, 24.0f));
    CHECK(ApproxEq(c2.Value().safeArea.bottom, 20.0f));
    CHECK(ApproxEq(c2.Value().safeArea.left, 10.0f));
    CHECK(ApproxEq(c2.Value().safeArea.right, 10.0f));
    CHECK(!bridge.IsFolded());
    CHECK(bridge.DisplayStats().coalescedCount == 2u);

    // 3. Explicit rollback discards staged foldable resize without advancing generation or folded state.
    CHECK(bridge.StageAndroidPhysicalInsets(
        1080u, 2400u, 3.0f, {108.0f, 0.0f, 0.0f, 0.0f}, {}, 0u, DisplayOrientation::Portrait, true));
    CHECK(bridge.HasStagedDisplayMetrics());
    CHECK(bridge.RollbackDisplayMetrics());
    CHECK(!bridge.HasStagedDisplayMetrics());
    CHECK(!bridge.RollbackDisplayMetrics()); // Idempotent when empty.
    CHECK(bridge.MetricsGeneration() == 2u);
    CHECK(!bridge.IsFolded());
    CHECK(bridge.CommittedDisplayMetrics().physicalWidth == 2208u);
    CHECK(bridge.DisplayStats().rollbackCount == 1u);

    // 4. Atomic ApplyAndCommitDisplayMetrics: verifies no partial publish before applyFn returns,
    // and automatic rollback when applyFn fails (e.g., SurfaceLost during swapchain reconfigure).
    const auto candidateOk = BuildAndroidDisplayMetricsSnapshot(
        1440u, 3120u, 4.0f, {30.0f, 20.0f, 0.0f, 0.0f}, 2u, DisplayOrientation::Portrait);
    CHECK(candidateOk);
    const auto appliedOk = bridge.ApplyAndCommitDisplayMetrics(
        candidateOk.Value(), [&](const DisplayMetricsSnapshot& pending) noexcept -> Result<void> {
            if (bridge.MetricsGeneration() != 2u) {
                return Error{ErrorCode::InvalidState, "Test", "generation advanced before apply finished"};
            }
            if (pending.logicalWidth != 360u || pending.logicalHeight != 780u) {
                return Error{ErrorCode::InvalidArgument, "Test", "unexpected logical size"};
            }
            return {};
        });
    CHECK(appliedOk && appliedOk.Value().metricsGeneration == 3u);
    CHECK(ApproxEq(bridge.ActiveDensity(), 4.0f));
    CHECK(bridge.ActiveOrientation() == DisplayOrientation::Portrait);

    const auto candidateFail = BuildAndroidDisplayMetricsSnapshot(
        1920u, 1080u, 2.0f, {0.0f, 16.0f, 0.0f, 0.0f}, 3u, DisplayOrientation::LandscapeLeft);
    CHECK(candidateFail);
    const auto appliedFail = bridge.ApplyAndCommitDisplayMetrics(
        candidateFail.Value(), [](const DisplayMetricsSnapshot&) noexcept -> Result<void> {
            return Error{ErrorCode::SurfaceLost, "Test", "simulated VK_ERROR_OUT_OF_DATE_KHR"};
        });
    CHECK(!appliedFail && appliedFail.GetError().code == ErrorCode::SurfaceLost);
    CHECK(bridge.MetricsGeneration() == 3u);
    CHECK(ApproxEq(bridge.ActiveDensity(), 4.0f));
    CHECK(!bridge.HasStagedDisplayMetrics());
    CHECK(bridge.DisplayStats().rollbackCount == 2u);

    // 5. Safe-area-only update after commit (e.g., gesture bar appears/hides without resize).
    CHECK(bridge.StageSafeAreaUpdate({32.0f, 28.0f, 8.0f, 8.0f}));
    const auto c4 = bridge.CommitDisplayMetrics();
    CHECK(c4 && c4.Value().metricsGeneration == 4u);
    CHECK(ApproxEq(bridge.ActiveSafeArea().top, 32.0f));
    CHECK(ApproxEq(bridge.ActiveSafeArea().bottom, 28.0f));

    // 6. Queue capacity bound (kMaxStagedDisplayMetrics == 8) fails closed on 9th stage.
    for (size_t i = 0u; i < kMaxStagedDisplayMetrics; ++i) {
        CHECK(bridge.StageSafeAreaUpdate({static_cast<float>(i), 0.0f, 0.0f, 0.0f}));
    }
    const auto overflowStage = bridge.StageSafeAreaUpdate({20.0f, 0.0f, 0.0f, 0.0f});
    CHECK(!overflowStage && overflowStage.GetError().code == ErrorCode::OutOfCapacity);
    CHECK(bridge.StagedDisplayMetricsCount() == kMaxStagedDisplayMetrics);
    CHECK(bridge.RollbackDisplayMetrics());
    CHECK(bridge.MetricsGeneration() == 4u);
}

void TestDisplayMetricsInvalidFailClosed() noexcept {
    AndroidDisplayHapticsBridge bridge{};
    // Baseline: 1080x2160 @ 3.0x -> logical 360x720.
    CHECK(bridge.StageAndroidPhysicalInsets(
        1080u, 2160u, 3.0f, {90.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 60.0f, 0.0f, 0.0f},
        0u, DisplayOrientation::Portrait, true));
    const auto baseCommit = bridge.CommitDisplayMetrics();
    CHECK(baseCommit && baseCommit.Value().metricsGeneration == 1u);
    const DisplayMetricsSnapshot preserved = bridge.CommittedDisplayMetrics();

    // Zero physical dimensions fail closed.
    CHECK(!bridge.StageAndroidMetrics(0u, 2160u, 3.0f));
    CHECK(!bridge.StageAndroidMetrics(1080u, 0u, 3.0f));

    // Zero integer densityDpi fails closed.
    const auto zeroDpi = bridge.StageAndroidDpiMetrics(1080u, 2160u, 0u);
    CHECK(!zeroDpi && zeroDpi.GetError().code == ErrorCode::InvalidArgument);

    // Non-positive, NaN, and +/-Inf densities fail closed.
    const float badDensities[] = {0.0f, -1.0f, -2.5f, NAN, INFINITY, -INFINITY};
    for (const float badDensity : badDensities) {
        const auto res = bridge.StageAndroidMetrics(1080u, 2160u, badDensity);
        CHECK(!res && res.GetError().code == ErrorCode::InvalidArgument);
        const auto physRes = bridge.StageAndroidPhysicalInsets(
            1080u, 2160u, badDensity, {30.0f, 0.0f, 0.0f, 0.0f}, {}, 0u, DisplayOrientation::Portrait, false);
        CHECK(!physRes && physRes.GetError().code == ErrorCode::InvalidArgument);
    }

    // NaN, +/-Inf, negative, and excessive safe-area insets (logical viewport is 360x720).
    const DisplaySafeAreaInsets badLogicalInsets[] = {
        {-1.0f, 0.0f, 0.0f, 0.0f},
        {0.0f, -0.5f, 0.0f, 0.0f},
        {0.0f, 0.0f, -2.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, -3.0f},
        {NAN, 0.0f, 0.0f, 0.0f},
        {0.0f, INFINITY, 0.0f, 0.0f},
        {0.0f, 0.0f, -INFINITY, 0.0f},
        {360.0f, 360.0f, 0.0f, 0.0f},  // top + bottom == logicalHeight (0 usable height)
        {400.0f, 350.0f, 0.0f, 0.0f},  // top + bottom > logicalHeight
        {0.0f, 0.0f, 180.0f, 180.0f},  // left + right == logicalWidth (0 usable width)
        {0.0f, 0.0f, 200.0f, 200.0f},  // left + right > logicalWidth
    };
    for (const DisplaySafeAreaInsets& bad : badLogicalInsets) {
        const auto direct = bridge.StageAndroidMetrics(1080u, 2160u, 3.0f, bad);
        CHECK(!direct && direct.GetError().code == ErrorCode::InvalidArgument);
        const auto safeOnly = bridge.StageSafeAreaUpdate(bad);
        CHECK(!safeOnly && safeOnly.GetError().code == ErrorCode::InvalidArgument);
    }

    // Negative/NaN/Inf in cutoutPx MUST NOT be masked by a valid gestureNavInsetsPx (and vice versa).
    const AndroidSafeAreaInsetsPx badCutout = {-10.0f, 0.0f, 0.0f, 0.0f};
    const AndroidSafeAreaInsetsPx validGesture = {48.0f, 48.0f, 0.0f, 0.0f};
    const auto maskedNeg = bridge.StageAndroidPhysicalInsets(
        1080u, 2160u, 3.0f, badCutout, validGesture, 0u, DisplayOrientation::Portrait, false);
    CHECK(!maskedNeg && maskedNeg.GetError().code == ErrorCode::InvalidArgument);

    const AndroidSafeAreaInsetsPx nanGesture = {0.0f, NAN, 0.0f, 0.0f};
    const auto maskedNan = bridge.StageAndroidPhysicalInsets(
        1080u, 2160u, 3.0f, {60.0f, 0.0f, 0.0f, 0.0f}, nanGesture, 0u, DisplayOrientation::Portrait, false);
    CHECK(!maskedNan && maskedNan.GetError().code == ErrorCode::InvalidArgument);

    // Excessive physical cutout insets (1080px + 1080px == 2160px height -> 0 usable height).
    const auto excessivePx = bridge.StageAndroidPhysicalInsets(
        1080u, 2160u, 3.0f, {1080.0f, 1080.0f, 0.0f, 0.0f}, {}, 0u, DisplayOrientation::Portrait, false);
    CHECK(!excessivePx && excessivePx.GetError().code == ErrorCode::InvalidArgument);

    // Verify ZERO mutation to committed snapshot, generation, or folded posture, and nothing staged.
    CHECK(!bridge.HasStagedDisplayMetrics());
    CHECK(bridge.MetricsGeneration() == 1u);
    CHECK(bridge.CommittedDisplayMetrics() == preserved);
    CHECK(bridge.IsFolded());
    CHECK(bridge.DisplayStats().rejectedInvalidCount >= 20u);

    // Verify invalid stage while a valid entry IS already staged does NOT drop the valid staged entry.
    CHECK(bridge.StageSafeAreaUpdate({20.0f, 20.0f, 0.0f, 0.0f}));
    CHECK(bridge.StagedDisplayMetricsCount() == 1u);
    CHECK(!bridge.StageAndroidMetrics(0u, 2160u, 3.0f));
    CHECK(!bridge.StageAndroidPhysicalInsets(1080u, 2160u, 3.0f, {-5.0f, 0.0f, 0.0f, 0.0f}));
    CHECK(bridge.StagedDisplayMetricsCount() == 1u);
    CHECK(bridge.RollbackDisplayMetrics());
}

void TestHapticsClampingAndVibratorManagerSink() noexcept {
    FakeAndroidVibratorState fakeVib{};
    AndroidVibratorHapticsSink vibSink{};
    vibSink.SetBackendForTest(&FakeAndroidVibratorDispatch, &fakeVib);
    CHECK(vibSink.IsAvailable());

    // Direct float-to-Android-amplitude [0..255] conversion checks.
    CHECK(ConvertMotorIntensityToAndroidAmplitude(-1.0f) == 0u);
    CHECK(ConvertMotorIntensityToAndroidAmplitude(NAN) == 0u);
    CHECK(ConvertMotorIntensityToAndroidAmplitude(INFINITY) == 0u);
    CHECK(ConvertMotorIntensityToAndroidAmplitude(-INFINITY) == 0u);
    CHECK(ConvertMotorIntensityToAndroidAmplitude(0.0f) == 0u);
    CHECK(ConvertMotorIntensityToAndroidAmplitude(0.5f) == 128u);
    CHECK(ConvertMotorIntensityToAndroidAmplitude(1.0f) == 255u);
    CHECK(ConvertMotorIntensityToAndroidAmplitude(3.5f) == 255u);

    AndroidDisplayHapticsBridge bridge(&vibSink);
    const auto g0 = bridge.ConnectController(0u, 0xA100u, true);
    const auto g3 = bridge.ConnectController(3u, 0xA103u, true);
    const auto gUnsupported = bridge.ConnectController(2u, 0xA102u, false);
    CHECK(g0 && g0.Value() == 1u);
    CHECK(g3 && g3.Value() == 1u);
    CHECK(gUnsupported && gUnsupported.Value() == 1u);

    // Pad index >= 4 fails closed.
    const auto badSlotConnect = bridge.ConnectController(kMaxGamepadSlots, 0xA104u, true);
    CHECK(!badSlotConnect && badSlotConnect.GetError().code == ErrorCode::InvalidArgument);

    // Invalid pulse requests fail closed without writing to VibratorManager sink.
    const auto negMotor = bridge.RequestPulse({0u, -0.1f, 0.5f, 200u, g0.Value()});
    CHECK(!negMotor && negMotor.GetError().code == ErrorCode::InvalidArgument);
    const auto nanMotor = bridge.RequestPulse({0u, NAN, 0.5f, 200u, g0.Value()});
    CHECK(!nanMotor && nanMotor.GetError().code == ErrorCode::InvalidArgument);
    const auto infMotor = bridge.RequestPulse({0u, 0.5f, INFINITY, 200u, g0.Value()});
    CHECK(!infMotor && infMotor.GetError().code == ErrorCode::InvalidArgument);
    const auto badSlotPulse = bridge.RequestPulse({kMaxGamepadSlots, 0.5f, 0.5f, 200u, 0u});
    CHECK(!badSlotPulse && badSlotPulse.GetError().code == ErrorCode::InvalidArgument);
    const auto staleGen = bridge.RequestPulse({0u, 0.5f, 0.5f, 200u, g0.Value() + 1u});
    CHECK(!staleGen && staleGen.GetError().code == ErrorCode::StaleLease);
    const auto disconnectedSlot = bridge.RequestPulse({1u, 0.5f, 0.5f, 200u, 0u});
    CHECK(!disconnectedSlot && disconnectedSlot.GetError().code == ErrorCode::InvalidState);
    const auto unsupportedSlot = bridge.RequestPulse({2u, 0.5f, 0.5f, 200u, gUnsupported.Value()});
    CHECK(!unsupportedSlot && unsupportedSlot.GetError().code == ErrorCode::UnsupportedPlatform);
    CHECK(fakeVib.calls == 0u);

    // Pulse clamping: motors > 1.0f clamp to 1.0f (amplitude 255) and duration > 5000ms clamps to 5000ms.
    CHECK(bridge.RequestPulse({0u, 2.5f, 1.25f, 15000u, g0.Value()}));
    const GamepadSlotState* slot0 = bridge.Haptics().Slot(0u);
    CHECK(slot0 != nullptr && slot0->IsRumbleActive());
    CHECK(ApproxEq(slot0->activeMotors.lowFreqMotor, 1.0f));
    CHECK(ApproxEq(slot0->activeMotors.highFreqMotor, 1.0f));
    CHECK(slot0->activeDurationMs == kMaxHapticsDurationMs);
    CHECK(bridge.Haptics().Metrics().pulsesClamped == 1u);
    CHECK(fakeVib.calls == 1u);
    CHECK(fakeVib.lastSlot == 0u);
    CHECK(fakeVib.lastCommand.lowFreqAmplitude == 255u);
    CHECK(fakeVib.lastCommand.highFreqAmplitude == 255u);
    CHECK(!fakeVib.lastCommand.cancel);

    // Slot 3 independent dual-motor rumble (0.5 / 0.25 -> 128 / 64).
    CHECK(bridge.RequestPulse({3u, 0.5f, 0.25f, 1000u, g3.Value()}));
    CHECK(fakeVib.calls == 2u);
    CHECK(fakeVib.lastSlot == 3u);
    CHECK(fakeVib.lastCommand.lowFreqAmplitude == 128u);
    CHECK(fakeVib.lastCommand.highFreqAmplitude == 64u);
    CHECK(!fakeVib.lastCommand.cancel);
    CHECK(bridge.Haptics().ActiveRumbleCount() == 2u);

    // Invalid dt fails closed.
    CHECK(!bridge.TickHaptics(-0.016));
    CHECK(!bridge.TickHaptics(NAN));
    CHECK(!bridge.TickHaptics(INFINITY));

    // Deterministic unscaled-dt expiration: 1.0s expires slot 3 only; next 4.0s expires slot 0.
    CHECK(bridge.TickHaptics(1.0));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 1u);
    CHECK(fakeVib.slotCommands[3u].cancel && fakeVib.slotCommands[3u].lowFreqAmplitude == 0u &&
          fakeVib.slotCommands[3u].highFreqAmplitude == 0u);
    CHECK(!fakeVib.slotCommands[0u].cancel);

    CHECK(bridge.TickHaptics(4.0));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
    CHECK(bridge.Haptics().Metrics().pulsesExpired == 2u);
    CHECK(fakeVib.slotCommands[0u].cancel && fakeVib.slotCommands[0u].lowFreqAmplitude == 0u &&
          fakeVib.slotCommands[0u].highFreqAmplitude == 0u);

    // Sink reporting -ENODEV (InputDevice disconnected) reconciles via ReconcileSinkDisconnects.
    fakeVib.returnStatus = kAndroidStatusDeviceDisconnected;
    CHECK(bridge.RequestPulse({0u, 0.6f, 0.4f, 600u, g0.Value()}));
    CHECK(vibSink.DisconnectErrorCount() == 1u);
    CHECK(vibSink.LastStatus(0u) == kAndroidStatusDeviceDisconnected);
    bridge.ReconcileSinkDisconnects(vibSink);
    CHECK(bridge.Haptics().ConnectedCount() == 2u); // Slots 2 & 3 remain connected; slot 0 disconnected.
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
    CHECK(bridge.Haptics().Metrics().pulsesCanceledByDisconnect == 1u);

    // Sink shutdown zeroes any active motor and detaches callback.
    fakeVib.returnStatus = kAndroidStatusOk;
    CHECK(bridge.RequestPulse({3u, 0.8f, 0.8f, 500u, g3.Value()}));
    const uint64_t zeroWritesBefore = vibSink.ZeroWriteCount();
    vibSink.Shutdown();
    CHECK(!vibSink.IsAvailable());
    CHECK(vibSink.ZeroWriteCount() == zeroWritesBefore + 1u);
    CHECK(fakeVib.slotCommands[3u].cancel);
}

void TestHapticsAutoMuteAndroidLifecycleAndShutdown() noexcept {
    MockPalHapticsSink sink{};
    AndroidDisplayHapticsBridge bridge(&sink);

    const auto g0 = bridge.ConnectController(0u, 0x10u, true);
    const auto g1 = bridge.ConnectController(1u, 0x20u, true);
    CHECK(g0 && g1);

    // 1. OnPause auto-mutes all active controllers and emits {0, 0}.
    CHECK(bridge.RequestPulse({0u, 0.8f, 0.4f, 1000u, g0.Value()}));
    CHECK(bridge.RequestPulse({1u, 0.3f, 0.9f, 1000u, g1.Value()}));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 2u);

    bridge.OnPause();
    CHECK(bridge.IsHapticsMuted());
    CHECK(bridge.HasHapticsMuteReason(HapticsMuteReason::Paused));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
    CHECK(!sink.lastMotors[0u].IsActive() && !sink.lastMotors[1u].IsActive());
    CHECK(bridge.Haptics().Metrics().pulsesCanceledByMute == 2u);

    // Pulse while paused must fail closed.
    const auto mutedPulse = bridge.RequestPulse({0u, 0.5f, 0.5f, 250u, g0.Value()});
    CHECK(!mutedPulse && mutedPulse.GetError().code == ErrorCode::InvalidState);
    CHECK(bridge.Haptics().Metrics().pulsesRejectedMuted == 1u);

    // 2. Overlapping mute reasons: OnPause + OnWindowFocusLost + OnStop + OnSurfaceDestroyed.
    // Clearing a subset MUST keep haptics muted until ALL reasons are cleared.
    bridge.OnWindowFocusLost();
    bridge.OnStop();
    bridge.OnSurfaceDestroyed();
    CHECK(bridge.HasHapticsMuteReason(HapticsMuteReason::Paused));
    CHECK(bridge.HasHapticsMuteReason(HapticsMuteReason::FocusLost));
    CHECK(bridge.HasHapticsMuteReason(HapticsMuteReason::Background));
    CHECK(bridge.HasHapticsMuteReason(HapticsMuteReason::Occluded));

    bridge.OnResume();
    CHECK(bridge.IsHapticsMuted());
    CHECK(!bridge.HasHapticsMuteReason(HapticsMuteReason::Paused));
    CHECK(!bridge.RequestPulse({0u, 0.5f, 0.5f, 250u, g0.Value()}));

    bridge.OnWindowFocusGained();
    CHECK(bridge.IsHapticsMuted());
    CHECK(!bridge.HasHapticsMuteReason(HapticsMuteReason::FocusLost));

    bridge.OnStart();
    CHECK(bridge.IsHapticsMuted());
    CHECK(!bridge.HasHapticsMuteReason(HapticsMuteReason::Background));

    bridge.OnSurfaceAttached();
    CHECK(!bridge.IsHapticsMuted());
    CHECK(bridge.ActiveHapticsMuteReasons() == 0u);

    // 3. OnWindowFocusLost alone auto-mutes active rumble.
    CHECK(bridge.RequestPulse({0u, 0.7f, 0.2f, 800u, g0.Value()}));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 1u);
    bridge.OnWindowFocusLost(true);
    CHECK(bridge.IsHapticsMuted() && bridge.HasHapticsMuteReason(HapticsMuteReason::FocusLost));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
    CHECK(!sink.lastMotors[0u].IsActive());
    bridge.OnWindowFocusLost(false);
    CHECK(!bridge.IsHapticsMuted());

    // 4. OnStop alone auto-mutes active rumble.
    CHECK(bridge.RequestPulse({0u, 0.6f, 0.6f, 800u, g0.Value()}));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 1u);
    bridge.OnStop(true);
    CHECK(bridge.IsHapticsMuted() && bridge.HasHapticsMuteReason(HapticsMuteReason::Background));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
    CHECK(!sink.lastMotors[0u].IsActive());
    bridge.OnStop(false);
    CHECK(!bridge.IsHapticsMuted());

    // 5. OnControllerDisconnected cancels active rumble on that slot only and bumps generation.
    CHECK(bridge.RequestPulse({0u, 0.5f, 0.5f, 1000u, g0.Value()}));
    CHECK(bridge.RequestPulse({1u, 0.9f, 0.1f, 1000u, g1.Value()}));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 2u);

    const auto disc1 = bridge.OnControllerDisconnected(1u);
    CHECK(disc1 && disc1.Value() > g1.Value());
    CHECK(bridge.Haptics().ActiveRumbleCount() == 1u);
    CHECK(!sink.lastMotors[1u].IsActive());
    CHECK(sink.lastMotors[0u].IsActive());
    CHECK(bridge.Haptics().Metrics().pulsesCanceledByDisconnect == 1u);

    // Reconnecting slot 1 yields a higher generation; old generation pulse is rejected as stale.
    const auto g1Reconn = bridge.ConnectController(1u, 0x20u, true);
    CHECK(g1Reconn && g1Reconn.Value() > disc1.Value());
    const auto staleAfterReconn = bridge.RequestPulse({1u, 0.4f, 0.4f, 200u, g1.Value()});
    CHECK(!staleAfterReconn && staleAfterReconn.GetError().code == ErrorCode::StaleLease);

    // 6. Shutdown immediately mutes, zeroes all motors, disconnects all slots, and stays fail-closed.
    CHECK(bridge.RequestPulse({1u, 1.0f, 1.0f, 2000u, g1Reconn.Value()}));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 2u);
    const uint64_t zeroWritesBeforeShutdown = sink.zeroWrites;
    bridge.Shutdown();
    CHECK(bridge.IsShutDown());
    CHECK(bridge.IsHapticsMuted());
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
    CHECK(bridge.Haptics().ConnectedCount() == 0u);
    CHECK(!sink.lastMotors[0u].IsActive() && !sink.lastMotors[1u].IsActive());
    CHECK(sink.zeroWrites >= zeroWritesBeforeShutdown + 2u);

    // Late lifecycle resumes / connects / pulses after Shutdown MUST stay muted and rejected.
    bridge.OnResume();
    bridge.OnWindowFocusGained();
    bridge.OnStart();
    bridge.OnSurfaceAttached();
    bridge.SyncAndroidLifecycle(false, true, false, false);
    CHECK(bridge.IsHapticsMuted());
    CHECK(!bridge.ConnectController(0u, 0x99u, true));
    CHECK(!bridge.RequestPulse({0u, 0.5f, 0.5f, 100u, 0u}));

    // Diagnostics snapshot and formatting.
    CHECK(bridge.StageAndroidPhysicalInsets(
        1080u, 2400u, 3.0f, {108.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 72.0f, 0.0f, 0.0f},
        0u, DisplayOrientation::Portrait, false));
    CHECK(bridge.CommitDisplayMetrics());

    const AndroidDisplayHapticsDiagnostics diag = bridge.SnapshotDiagnostics();
    CHECK(ApproxEq(diag.density, 3.0f));
    CHECK(diag.metricsGeneration == 1u);
    CHECK(diag.logicalWidth == 360u && diag.logicalHeight == 800u);
    CHECK(diag.physicalWidth == 1080u && diag.physicalHeight == 2400u);
    CHECK(diag.hapticsMuted && diag.shutDown);
    CHECK(diag.connectedControllers == 0u && diag.activeRumbles == 0u);
    CHECK(diag.pulsesCanceledByMute >= 6u);
    CHECK(diag.pulsesCanceledByDisconnect == 1u);

    CHECK(FormatAndroidDisplayHapticsDiagnostics(nullptr, 16u, diag) == 0u);
    char diagBuf[256]{};
    CHECK(FormatAndroidDisplayHapticsDiagnostics(diagBuf, 0u, diag) == 0u);
    const size_t diagLen = FormatAndroidDisplayHapticsDiagnostics(diagBuf, sizeof(diagBuf), diag);
    CHECK(diagLen > 0u && diagLen < sizeof(diagBuf));
    CHECK(strstr(diagBuf, "density=3.000") != nullptr);
    CHECK(strstr(diagBuf, "metricsGen=1") != nullptr);
    CHECK(strstr(diagBuf, "logical=360x800") != nullptr);
    CHECK(strstr(diagBuf, "physical=1080x2400") != nullptr);
    CHECK(strstr(diagBuf, "hapticsMuted=1") != nullptr);
    printf("LOG_ANDROID_DISPLAY_HAPTICS: %s\n", diagBuf);
}

} // namespace

int main() {
    TestDisplayMetricsDensityCutoutFoldableCommitRollback();
    TestDisplayMetricsInvalidFailClosed();
    TestHapticsClampingAndVibratorManagerSink();
    TestHapticsAutoMuteAndroidLifecycleAndShutdown();

    if (gFailures != 0) {
        fprintf(stderr, "ANDROID_DISPLAY_HAPTICS FAIL checks=%d failures=%d\n", gChecks, gFailures);
        return 1;
    }
    printf("ANDROID_DISPLAY_HAPTICS PASS checks=%d failures=0\n", gChecks);
    return 0;
}
