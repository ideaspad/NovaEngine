// Wave 12 MSVC tests for Windows DX12 PAL DisplayMetricsTransaction (DPI/Safe-Area)
// and Auto-Mute Haptics integration (strictly zero-STL per ADR-0012):
//   1. DPI change transaction staging, coalescing, atomic commit, and explicit rollback
//   2. Invalid DPI / viewport / safe-area fail-closed rejection preserving committed state
//   3. Atomic commit & rollback integration with Runtime2DApp surface/camera queries + WindowsColdStartState
//   4. Haptics pulse clamping, invalid/stale-generation fail-closed rejection, and deterministic dt expiry
//   5. Automatic haptics mute & zero-motor sink writes on WM_KILLFOCUS, WM_ACTIVATE(WA_INACTIVE),
//      minimized/occluded, gamepad disconnect (explicit + XInput ERROR_DEVICE_NOT_CONNECTED), and shutdown
//   6. Zero heap/GPU resource leaks.

#include "../windows_display_haptics.hpp"
#include "../windows_manifest_wiring.hpp"
#include "../windows_startup.hpp"

#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "script_world_api.hpp"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {

using namespace nova;
using namespace nova::pal;
using namespace nova::runtime2d;
using namespace nova::windows;

#define CHECK(expr)                                                              \
    do {                                                                         \
        if (!(expr)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);      \
            return false;                                                        \
        }                                                                        \
    } while (false)

[[nodiscard]] bool ApproxEq(float a, float b, float eps = 1e-4f) noexcept {
    return fabsf(a - b) <= eps;
}

struct MockSinkRecord {
    uint32_t slotIndex = 0u;
    uint64_t generation = 0u;
    HapticsMotorState motors{};
};

class MockHapticsSink final : public IHapticsSink {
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

struct FakeXInputState {
    uint32_t calls = 0u;
    uint32_t returnCode = kWin32ErrorSuccess;
    uint32_t lastSlot = 0u;
    Win32XInputVibration lastVibration{};
    FixedArray<Win32XInputVibration, kMaxGamepadSlots> slotVibrations{};
};

FakeXInputState g_fakeXInput{};

uint32_t __stdcall FakeXInputSetState(uint32_t userIndex, Win32XInputVibration* vibration) {
    ++g_fakeXInput.calls;
    g_fakeXInput.lastSlot = userIndex;
    if (vibration != nullptr) {
        g_fakeXInput.lastVibration = *vibration;
        if (userIndex < kMaxGamepadSlots) {
            g_fakeXInput.slotVibrations[userIndex] = *vibration;
        }
    }
    return g_fakeXInput.returnCode;
}

struct DummyScript final : IScriptHost2D {
    Result<void> LoadSource(StringView, StringView) noexcept override { return {}; }
    Result<void> TryReload(StringView, StringView) noexcept override { return {}; }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return {}; }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& count) const noexcept override {
        count = 0u;
        return {};
    }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return {}; }
    Result<void> Reset() noexcept override { return {}; }
    uint32_t CurrentVersion() const noexcept override { return 1u; }
    uint32_t BindingFailureCount() const noexcept override { return 0u; }
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x573132445049); }
    bool SupportsWorldContext() const noexcept override { return true; }
    Result<void> ResetWorld(IScriptWorldContext&) noexcept override { return {}; }
    Result<void> StepWorld(IScriptWorldContext&) noexcept override { return {}; }
};

bool TestDisplayMetricsCommitCoalesceRollback() noexcept {
    WindowsDisplayHapticsBridge bridge{};
    CHECK(!bridge.HasCommittedDisplayMetrics());
    CHECK(bridge.MetricsGeneration() == 0u);
    CHECK(ApproxEq(bridge.ActiveDpiScale(), 1.0f));

    // Safe-area update before any commit must fail closed.
    const auto preSafe = bridge.StageSafeAreaUpdate({10.0f, 10.0f, 0.0f, 0.0f});
    CHECK(!preSafe && preSafe.GetError().code == ErrorCode::InvalidState);

    // Stage initial 96 DPI (1.0x), 1280x720.
    const auto s1 = bridge.StageWin32DpiMetrics(1280u, 720u, 96u, 96u, {0.0f, 0.0f, 0.0f, 0.0f}, 1u);
    CHECK(s1 && s1.Value() == 1u);
    CHECK(bridge.HasStagedDisplayMetrics() && bridge.StagedDisplayMetricsCount() == 1u);
    // Staging must not mutate committed metrics.
    CHECK(!bridge.HasCommittedDisplayMetrics() && bridge.MetricsGeneration() == 0u);

    const auto c1 = bridge.CommitDisplayMetrics();
    CHECK(c1);
    CHECK(c1.Value().metricsGeneration == 1u);
    CHECK(c1.Value().logicalWidth == 1280u && c1.Value().logicalHeight == 720u);
    CHECK(c1.Value().physicalWidth == 1280u && c1.Value().physicalHeight == 720u);
    CHECK(ApproxEq(c1.Value().dpiScale, 1.0f));
    CHECK(c1.Value().orientation == DisplayOrientation::LandscapeLeft);
    CHECK(bridge.MetricsGeneration() == 1u);
    CHECK(!bridge.HasStagedDisplayMetrics());

    // Simulate rapid multi-monitor DPI drag (120 DPI -> 144 DPI -> 192 DPI) coalesced into one commit.
    CHECK(bridge.StageWin32DpiMetrics(1600u, 900u, 120u, 120u, {8.0f, 8.0f, 4.0f, 4.0f}, 1u));
    CHECK(bridge.StageWin32DpiMetrics(1920u, 1080u, 144u, 144u, {16.0f, 12.0f, 8.0f, 8.0f}, 2u));
    CHECK(bridge.StageWin32DpiMetrics(2560u, 1440u, 192u, 192u, {24.0f, 16.0f, 12.0f, 12.0f}, 2u));
    CHECK(bridge.StagedDisplayMetricsCount() == 3u);
    // Committed generation stays at 1 until atomic CommitDisplayMetrics().
    CHECK(bridge.MetricsGeneration() == 1u);
    CHECK(ApproxEq(bridge.ActiveDpiScale(), 1.0f));

    const auto c2 = bridge.CommitDisplayMetrics();
    CHECK(c2);
    CHECK(c2.Value().metricsGeneration == 2u);
    CHECK(c2.Value().logicalWidth == 1280u && c2.Value().logicalHeight == 720u);
    CHECK(c2.Value().physicalWidth == 2560u && c2.Value().physicalHeight == 1440u);
    CHECK(ApproxEq(c2.Value().dpiScale, 2.0f));
    CHECK(ApproxEq(c2.Value().safeArea.top, 24.0f) && ApproxEq(c2.Value().safeArea.bottom, 16.0f));
    CHECK(ApproxEq(c2.Value().safeArea.left, 12.0f) && ApproxEq(c2.Value().safeArea.right, 12.0f));
    CHECK(bridge.DisplayStats().coalescedCount == 2u);

    // Stage a portrait resize + safe-area change, then explicitly roll back.
    CHECK(bridge.StageWin32DpiMetrics(1080u, 1920u, 144u, 144u, {40.0f, 20.0f, 0.0f, 0.0f}, 3u));
    CHECK(bridge.HasStagedDisplayMetrics());
    CHECK(bridge.RollbackDisplayMetrics());
    CHECK(!bridge.HasStagedDisplayMetrics());
    CHECK(!bridge.RollbackDisplayMetrics()); // Idempotent when empty.
    CHECK(bridge.MetricsGeneration() == 2u);
    CHECK(ApproxEq(bridge.ActiveDpiScale(), 2.0f));
    CHECK(bridge.CommittedDisplayMetrics().physicalWidth == 2560u);
    CHECK(bridge.DisplayStats().rollbackCount == 1u);

    // Safe-area-only update after commit advances generation cleanly.
    CHECK(bridge.StageSafeAreaUpdate({32.0f, 28.0f, 16.0f, 16.0f}));
    const auto c3 = bridge.CommitDisplayMetrics();
    CHECK(c3 && c3.Value().metricsGeneration == 3u);
    CHECK(ApproxEq(bridge.ActiveSafeArea().top, 32.0f));
    CHECK(ApproxEq(bridge.ActiveSafeArea().bottom, 28.0f));
    return true;
}

bool TestDisplayMetricsInvalidFailClosed() noexcept {
    WindowsDisplayHapticsBridge bridge{};
    CHECK(bridge.StageWin32DpiMetrics(1920u, 1080u, 144u, 144u, {10.0f, 10.0f, 10.0f, 10.0f}, 1u));
    const auto baseCommit = bridge.CommitDisplayMetrics();
    CHECK(baseCommit && baseCommit.Value().metricsGeneration == 1u);
    const DisplayMetricsSnapshot preserved = bridge.CommittedDisplayMetrics();

    // Zero DPI fails closed.
    const auto zeroDpiX = bridge.StageWin32DpiMetrics(1920u, 1080u, 0u, 96u);
    CHECK(!zeroDpiX && zeroDpiX.GetError().code == ErrorCode::InvalidArgument);
    const auto zeroDpiY = bridge.StageWin32DpiMetrics(1920u, 1080u, 96u, 0u);
    CHECK(!zeroDpiY && zeroDpiY.GetError().code == ErrorCode::InvalidArgument);

    // Non-positive, NaN, and +/-Inf DPI scale fail closed.
    const float badScales[] = {0.0f, -1.0f, -0.25f, NAN, INFINITY, -INFINITY};
    for (const float badScale : badScales) {
        const auto res = bridge.StageWin32Metrics(1920u, 1080u, badScale);
        CHECK(!res && res.GetError().code == ErrorCode::InvalidArgument);
    }

    // Zero client dimensions fail closed.
    CHECK(!bridge.StageWin32Metrics(0u, 720u, 1.0f));
    CHECK(!bridge.StageWin32Metrics(1280u, 0u, 1.0f));

    // Negative, NaN, Inf, and out-of-bounds safe-area insets fail closed.
    // Committed logical viewport is 1280x720.
    const DisplaySafeAreaInsets badInsets[] = {
        {-1.0f, 0.0f, 0.0f, 0.0f},
        {0.0f, -0.5f, 0.0f, 0.0f},
        {0.0f, 0.0f, -2.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, -3.0f},
        {NAN, 0.0f, 0.0f, 0.0f},
        {0.0f, INFINITY, 0.0f, 0.0f},
        {360.0f, 360.0f, 0.0f, 0.0f},  // top + bottom == logicalHeight (0 usable height)
        {400.0f, 350.0f, 0.0f, 0.0f},  // top + bottom > logicalHeight
        {0.0f, 0.0f, 640.0f, 640.0f},  // left + right == logicalWidth (0 usable width)
        {0.0f, 0.0f, 900.0f, 500.0f},  // left + right > logicalWidth
    };
    for (const DisplaySafeAreaInsets& bad : badInsets) {
        const auto direct = bridge.StageWin32Metrics(1920u, 1080u, 1.5f, bad);
        CHECK(!direct && direct.GetError().code == ErrorCode::InvalidArgument);
        const auto safeOnly = bridge.StageSafeAreaUpdate(bad);
        CHECK(!safeOnly && safeOnly.GetError().code == ErrorCode::InvalidArgument);
    }

    // Verify zero mutation to committed state or generation and nothing staged.
    CHECK(!bridge.HasStagedDisplayMetrics());
    CHECK(bridge.MetricsGeneration() == 1u);
    CHECK(bridge.CommittedDisplayMetrics() == preserved);
    CHECK(bridge.DisplayStats().rejectedInvalidCount >= 10u);
    return true;
}

bool TestRuntime2DAtomicCommitAndColdStartDiagnostics(AllocatorContext allocator) noexcept {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    auto gpu = rhi::NullDevice::Create(allocator, desc);
    CHECK(gpu);

    auto config = MakeUnique<ProjectConfig>(allocator);
    auto cold = MakeUnique<WindowsColdStartState>(allocator);
    CHECK(config && cold);

    DummyScript script{};
    Runtime2DApp app;
    config->allocator = allocator;
    config->device = gpu.Value().Get();
    config->scriptHost = &script;
    config->gameId = "win32_display_haptics";
    config->initialSceneName = "arena";
    config->initialLocale = "en-US";
    config->width = 1280u;
    config->height = 720u;
    config->dpr = 1.0f;
    config->enableUi = false;
    config->headless = false;
    config->workerThreadCount = 0u;
    config->simulationMode = SimulationMode::ScriptDriven;
    config->simulationModeExplicit = true;
    config->driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    config->inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;

    GamePackage package{};
    package.ready = [](Runtime2DApp& live) noexcept { return live.IsInitialized(); };
    package.error = []() noexcept { return Error{ErrorCode::InvalidState, "Test", "ready failed"}; };

    const auto startup = InitializeWindowsPackage(app, *config, package, *cold,
        [](Runtime2DApp& live) noexcept -> Result<void> { return live.SetPresentationVfxBackend({}); });
    CHECK(startup.exitCode == 0);

    MockHapticsSink sink{};
    WindowsDisplayHapticsBridge bridge(&sink);

    // Commit initial display metrics (1280x720 @ 96 DPI).
    CHECK(bridge.StageWin32DpiMetrics(1280u, 720u, 96u, 96u, {}));
    CHECK(bridge.CommitDisplayMetrics());
    CHECK(bridge.MetricsGeneration() == 1u);
    const uint64_t initialSurfaceVersion = app.SurfaceVersion();

    // Atomic DPI + safe-area transition applied to Runtime2DApp before camera/input queries.
    const auto candidate = BuildWin32DisplayMetricsSnapshot(1920u, 1080u, 1.5f, {24.0f, 16.0f, 12.0f, 12.0f}, 2u);
    CHECK(candidate);
    const auto committed = bridge.ApplyAndCommitDisplayMetrics(
        candidate.Value(), [&](const DisplayMetricsSnapshot& pending) noexcept -> Result<void> {
            // While applying, committed generation must still be 1 (no partial publish).
            if (bridge.MetricsGeneration() != 1u) {
                return Error{ErrorCode::InvalidState, "Test", "generation advanced before apply"};
            }
            const camera::SafeAreaInsets camSafe{
                pending.safeArea.top, pending.safeArea.bottom, pending.safeArea.left, pending.safeArea.right};
            return app.UpdateSurface(pending.physicalWidth, pending.physicalHeight, pending.dpiScale, camSafe);
        });
    CHECK(committed && committed.Value().metricsGeneration == 2u);
    CHECK(app.SurfaceVersion() > initialSurfaceVersion);

    const camera::ScreenLayout layout = app.CurrentScreenLayout();
    CHECK(ApproxEq(layout.surfaceLogicalSize.x, 1920.0f) && ApproxEq(layout.surfaceLogicalSize.y, 1080.0f));
    CHECK(ApproxEq(layout.rawDpr, 1.5f));
    CHECK(ApproxEq(layout.safeAreaLogical.position.x, 12.0f) && ApproxEq(layout.safeAreaLogical.position.y, 24.0f));
    const auto worldPos = app.ScreenToWorld({960.0f, 540.0f});
    CHECK(worldPos && isfinite(worldPos.Value().x) && isfinite(worldPos.Value().y));

    // Apply failure rolls back cleanly without advancing metricsGeneration.
    const auto failCandidate = BuildWin32DisplayMetricsSnapshot(2560u, 1440u, 2.0f, {0.0f, 0.0f, 0.0f, 0.0f}, 3u);
    CHECK(failCandidate);
    const auto rolledBack = bridge.ApplyAndCommitDisplayMetrics(
        failCandidate.Value(), [](const DisplayMetricsSnapshot&) noexcept -> Result<void> {
            return Error{ErrorCode::SurfaceLost, "Test", "simulated swapchain resize failure"};
        });
    CHECK(!rolledBack && rolledBack.GetError().code == ErrorCode::SurfaceLost);
    CHECK(bridge.MetricsGeneration() == 2u);
    CHECK(ApproxEq(bridge.ActiveDpiScale(), 1.5f));
    CHECK(!bridge.HasStagedDisplayMetrics());
    CHECK(bridge.DisplayStats().rollbackCount == 1u);

    // Record active display metrics + haptics telemetry in WindowsColdStartState & format startup diagnostics.
    const auto gen = bridge.ConnectGamepad(0u, 0x101u, true);
    CHECK(gen && gen.Value() == 1u);
    CHECK(bridge.RequestPulse({0u, 1.5f, 0.5f, 9000u, gen.Value()})); // Clamped
    RecordWindowsDisplayHapticsDiagnostics(*cold, bridge);
    CHECK(ApproxEq(cold->dpiScale, 1.5f));
    CHECK(cold->displayMetricsGeneration == 2u);
    CHECK(cold->displayLogicalWidth == 1280u && cold->displayLogicalHeight == 720u);
    CHECK(cold->displayPhysicalWidth == 1920u && cold->displayPhysicalHeight == 1080u);
    CHECK(ApproxEq(cold->safeAreaTop, 24.0f) && ApproxEq(cold->safeAreaRight, 12.0f));
    CHECK(!cold->hapticsMuted && cold->hapticsMuteReasons == 0u);
    CHECK(cold->hapticsConnectedGamepads == 1u && cold->hapticsActiveRumbles == 1u);
    CHECK(cold->hapticsPulsesAccepted == 1u && cold->hapticsPulsesClamped == 1u);

    char diagBuf[256]{};
    const size_t diagLen = FormatDisplayHapticsDiagnostics(diagBuf, sizeof(diagBuf), bridge.SnapshotDiagnostics());
    CHECK(diagLen > 0u);
    CHECK(strstr(diagBuf, "dpiScale=1.500") != nullptr);
    CHECK(strstr(diagBuf, "metricsGen=2") != nullptr);
    CHECK(strstr(diagBuf, "hapticsMuted=0") != nullptr);
    CHECK(strstr(diagBuf, "pulses=1") != nullptr);
    CHECK(strstr(diagBuf, "clamped=1") != nullptr);

    cold->Reset();
    CHECK(ApproxEq(cold->dpiScale, 1.0f));
    CHECK(cold->displayMetricsGeneration == 0u);
    CHECK(!cold->hapticsMuted && cold->hapticsPulsesAccepted == 0u);

    bridge.Shutdown();
    app.Shutdown();
    CHECK(gpu.Value()->WaitIdle() && !gpu.Value()->Stats().liveResources);
    return true;
}

bool TestHapticsClampingAndXInputSink() noexcept {
    g_fakeXInput = {};
    Win32XInputHapticsSink xinputSink{};
    xinputSink.SetBackendForTest(&FakeXInputSetState);
    CHECK(xinputSink.IsAvailable());
    CHECK(!xinputSink.OwnsLoadedLibrary());

    // Direct float-to-WORD conversion checks.
    CHECK(ConvertMotorIntensityToXInputWord(-1.0f) == 0u);
    CHECK(ConvertMotorIntensityToXInputWord(NAN) == 0u);
    CHECK(ConvertMotorIntensityToXInputWord(INFINITY) == 0u);
    CHECK(ConvertMotorIntensityToXInputWord(0.0f) == 0u);
    CHECK(ConvertMotorIntensityToXInputWord(0.5f) == 32768u);
    CHECK(ConvertMotorIntensityToXInputWord(1.0f) == 65535u);
    CHECK(ConvertMotorIntensityToXInputWord(3.5f) == 65535u);

    WindowsDisplayHapticsBridge bridge(&xinputSink);
    const auto g0 = bridge.ConnectGamepad(0u, 0xAA01u, true);
    CHECK(g0 && g0.Value() == 1u);

    // Invalid requests fail closed without writing to sink.
    const auto negMotor = bridge.RequestPulse({0u, -0.1f, 0.5f, 200u, g0.Value()});
    CHECK(!negMotor && negMotor.GetError().code == ErrorCode::InvalidArgument);
    const auto nanMotor = bridge.RequestPulse({0u, NAN, 0.5f, 200u, g0.Value()});
    CHECK(!nanMotor && nanMotor.GetError().code == ErrorCode::InvalidArgument);
    const auto infMotor = bridge.RequestPulse({0u, 0.5f, INFINITY, 200u, g0.Value()});
    CHECK(!infMotor && infMotor.GetError().code == ErrorCode::InvalidArgument);
    const auto badSlot = bridge.RequestPulse({kMaxGamepadSlots, 0.5f, 0.5f, 200u, 0u});
    CHECK(!badSlot && badSlot.GetError().code == ErrorCode::InvalidArgument);
    const auto staleGen = bridge.RequestPulse({0u, 0.5f, 0.5f, 200u, g0.Value() + 1u});
    CHECK(!staleGen && staleGen.GetError().code == ErrorCode::StaleLease);
    CHECK(g_fakeXInput.calls == 0u);

    // Pulse clamping: motors > 1.0f clamp to 1.0f (65535) and duration > 5000ms clamps to 5000ms.
    CHECK(bridge.RequestPulse({0u, 2.25f, 1.5f, 12000u, g0.Value()}));
    const GamepadSlotState* slot0 = bridge.Haptics().Slot(0u);
    CHECK(slot0 != nullptr && slot0->IsRumbleActive());
    CHECK(ApproxEq(slot0->activeMotors.lowFreqMotor, 1.0f));
    CHECK(ApproxEq(slot0->activeMotors.highFreqMotor, 1.0f));
    CHECK(slot0->activeDurationMs == kMaxHapticsDurationMs);
    CHECK(bridge.Haptics().Metrics().pulsesClamped == 1u);
    CHECK(g_fakeXInput.calls == 1u);
    CHECK(g_fakeXInput.lastVibration.leftMotorSpeed == 65535u);
    CHECK(g_fakeXInput.lastVibration.rightMotorSpeed == 65535u);

    // Deterministic unscaled-dt expiration: 2.5s leaves active, next 2.5s expires & zeroes hardware motors.
    CHECK(bridge.TickHaptics(2.5));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 1u);
    CHECK(g_fakeXInput.calls == 1u);

    CHECK(bridge.TickHaptics(2.5));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
    CHECK(bridge.Haptics().Metrics().pulsesExpired == 1u);
    CHECK(g_fakeXInput.calls == 2u);
    CHECK(g_fakeXInput.lastVibration.leftMotorSpeed == 0u);
    CHECK(g_fakeXInput.lastVibration.rightMotorSpeed == 0u);

    // XInput ERROR_DEVICE_NOT_CONNECTED signals disconnect cleanly via ReconcileSinkDisconnects.
    g_fakeXInput.returnCode = kWin32ErrorDeviceNotConnected;
    CHECK(bridge.RequestPulse({0u, 0.5f, 0.25f, 500u, g0.Value()}));
    CHECK(xinputSink.DisconnectErrorCount() == 1u);
    CHECK(xinputSink.LastError(0u) == kWin32ErrorDeviceNotConnected);
    bridge.ReconcileSinkDisconnects(xinputSink);
    CHECK(bridge.Haptics().ConnectedCount() == 0u);
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
    CHECK(bridge.Haptics().Metrics().pulsesCanceledByDisconnect == 1u);

    xinputSink.Shutdown();
    CHECK(!xinputSink.IsAvailable());
    return true;
}

bool TestHapticsAutoMuteLifecycleAndShutdown() noexcept {
    MockHapticsSink sink{};
    WindowsDisplayHapticsBridge bridge(&sink);

    const auto g0 = bridge.ConnectGamepad(0u, 0x10u, true);
    const auto g1 = bridge.ConnectGamepad(1u, 0x20u, true);
    CHECK(g0 && g1);

    // 1. WM_KILLFOCUS auto-mutes all active slots and writes {0, 0}.
    CHECK(bridge.RequestPulse({0u, 0.8f, 0.4f, 1000u, g0.Value()}));
    CHECK(bridge.RequestPulse({1u, 0.3f, 0.9f, 1000u, g1.Value()}));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 2u);

    bridge.OnFocusLost(true);
    CHECK(bridge.IsHapticsMuted());
    CHECK(bridge.HasHapticsMuteReason(HapticsMuteReason::FocusLost));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
    CHECK(!sink.lastMotors[0u].IsActive() && !sink.lastMotors[1u].IsActive());
    CHECK(bridge.Haptics().Metrics().pulsesCanceledByMute == 2u);

    // Pulse while muted must fail closed.
    const auto mutedPulse = bridge.RequestPulse({0u, 0.5f, 0.5f, 250u, g0.Value()});
    CHECK(!mutedPulse && mutedPulse.GetError().code == ErrorCode::InvalidState);
    CHECK(bridge.Haptics().Metrics().pulsesRejectedMuted == 1u);

    // 2. Overlapping mute reasons: WM_ACTIVATE(WA_INACTIVE) + WM_SIZE(SIZE_MINIMIZED).
    // Regaining focus while still inactive/minimized MUST keep haptics muted.
    bridge.OnWin32Activate(kWin32ActivateInactive, false);
    bridge.OnWin32Size(kWin32SizeMinimized, 0u, 0u);
    CHECK(bridge.HasHapticsMuteReason(HapticsMuteReason::FocusLost));
    CHECK(bridge.HasHapticsMuteReason(HapticsMuteReason::Background));
    CHECK(bridge.HasHapticsMuteReason(HapticsMuteReason::Occluded));

    bridge.OnFocusLost(false);
    CHECK(bridge.IsHapticsMuted());
    CHECK(!bridge.HasHapticsMuteReason(HapticsMuteReason::FocusLost));
    CHECK(!bridge.RequestPulse({0u, 0.5f, 0.5f, 250u, g0.Value()}));

    bridge.OnWin32Activate(kWin32ActivateActive, false);
    // Still minimized/occluded? Note: OnWin32Activate(active, minimized=false) clears minimized;
    // explicitly test OnOccluded(true) independently below.
    CHECK(!bridge.IsHapticsMuted());

    // 3. WM_ACTIVATE(WA_INACTIVE) alone auto-mutes active rumble.
    CHECK(bridge.RequestPulse({0u, 0.7f, 0.2f, 800u, g0.Value()}));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 1u);
    bridge.OnWin32Activate(kWin32ActivateInactive, false);
    CHECK(bridge.IsHapticsMuted());
    CHECK(bridge.HasHapticsMuteReason(HapticsMuteReason::Background));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
    CHECK(!sink.lastMotors[0u].IsActive());

    // Activating while minimized keeps Occluded mute set.
    bridge.OnWin32Activate(kWin32ActivateActive, true);
    CHECK(bridge.IsHapticsMuted());
    CHECK(bridge.HasHapticsMuteReason(HapticsMuteReason::Occluded));
    CHECK(!bridge.HasHapticsMuteReason(HapticsMuteReason::Background));

    bridge.OnWin32Size(kWin32SizeRestored, 1280u, 720u);
    CHECK(!bridge.IsHapticsMuted());

    // 4. Occluded / hidden auto-mutes active rumble.
    CHECK(bridge.RequestPulse({0u, 0.6f, 0.6f, 500u, g0.Value()}));
    bridge.OnOccluded(true);
    CHECK(bridge.IsHapticsMuted() && bridge.HasHapticsMuteReason(HapticsMuteReason::Occluded));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
    CHECK(!sink.lastMotors[0u].IsActive());
    bridge.OnOccluded(false);
    CHECK(!bridge.IsHapticsMuted());

    // 5. Explicit gamepad disconnect auto-cancels active rumble and bumps deviceGeneration.
    CHECK(bridge.RequestPulse({1u, 0.9f, 0.1f, 1000u, g1.Value()}));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 1u);
    const auto disc1 = bridge.DisconnectGamepad(1u);
    CHECK(disc1 && disc1.Value() > g1.Value());
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
    CHECK(!sink.lastMotors[1u].IsActive());
    CHECK(bridge.Haptics().Metrics().pulsesCanceledByDisconnect == 1u);

    // 6. Shutdown immediately mutes, zeroes all motors, disconnects all slots, and stays fail-closed.
    CHECK(bridge.RequestPulse({0u, 1.0f, 1.0f, 2000u, g0.Value()}));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 1u);
    const uint64_t zeroWritesBeforeShutdown = sink.zeroWrites;
    bridge.Shutdown();
    CHECK(bridge.IsShutDown());
    CHECK(bridge.IsHapticsMuted());
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
    CHECK(bridge.Haptics().ConnectedCount() == 0u);
    CHECK(!sink.lastMotors[0u].IsActive());
    CHECK(sink.zeroWrites > zeroWritesBeforeShutdown);

    // Late focus gain / activate / connect / pulse after Shutdown must stay muted and rejected.
    bridge.OnFocusLost(false);
    bridge.OnWin32Activate(kWin32ActivateActive, false);
    bridge.OnOccluded(false);
    CHECK(bridge.IsHapticsMuted());
    CHECK(!bridge.ConnectGamepad(0u, 0x99u, true));
    CHECK(!bridge.RequestPulse({0u, 0.5f, 0.5f, 100u, 0u}));

    // Diagnostics reflect final shutdown state cleanly.
    WindowsColdStartState cold{};
    RecordWindowsDisplayHapticsDiagnostics(cold, bridge);
    CHECK(cold.hapticsMuted);
    CHECK(cold.hapticsConnectedGamepads == 0u);
    CHECK(cold.hapticsActiveRumbles == 0u);
    CHECK(cold.hapticsPulsesCanceledByMute >= 5u);
    CHECK(cold.hapticsPulsesCanceledByDisconnect == 1u);
    return true;
}

} // namespace

int main() {
    nova::HeapAllocator allocator;
    if (!TestDisplayMetricsCommitCoalesceRollback() ||
        !TestDisplayMetricsInvalidFailClosed() ||
        !TestRuntime2DAtomicCommitAndColdStartDiagnostics(allocator.Context()) ||
        !TestHapticsClampingAndXInputSink() ||
        !TestHapticsAutoMuteLifecycleAndShutdown()) {
        return 1;
    }
    if (allocator.ActiveBytes() != 0u || allocator.ActiveCount() != 0u) {
        fprintf(stderr, "FAIL memory leak detected: activeBytes=%llu activeCount=%llu\n",
                static_cast<unsigned long long>(allocator.ActiveBytes()),
                static_cast<unsigned long long>(allocator.ActiveCount()));
        return 2;
    }
    printf("Windows DX12 DisplayMetricsTransaction & Auto-Mute Haptics tests passed (0 leaks)\n");
    return 0;
}
