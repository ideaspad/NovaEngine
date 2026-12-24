// Wave 12+ MSVC tests for Windows DX12 PAL DisplayMetricsTransaction (DPI/Safe-Area),
// Auto-Mute Haptics integration, and Runtime2DApp adapter hardening (strictly zero-STL per ADR-0012):
//   1. DPI change transaction staging, coalescing, atomic commit, and explicit rollback
//   2. Invalid DPI / viewport / safe-area fail-closed rejection preserving committed state
//   3. Atomic commit & rollback integration with Runtime2DApp surface/camera queries + WindowsColdStartState
//   4. Haptics pulse clamping, invalid/stale-generation fail-closed rejection, and deterministic dt expiry
//   5. Automatic haptics mute & zero-motor sink writes on WM_KILLFOCUS, WM_ACTIVATE(WA_INACTIVE),
//      minimized/occluded, gamepad disconnect (explicit + XInput ERROR_DEVICE_NOT_CONNECTED), and shutdown
//   6. Logical-vs-physical DPI conversion parity and rejection of NaN/Inf/zero/extreme scale, overflow,
//      out-of-range orientation (B6a), and float-precision safe-viewport collapse (B6b)
//   7. BindRuntime2DApp / SyncCommittedDisplayMetricsToSurface / WM_DPICHANGED + invalid resize rollback +
//      WM_DISPLAYCHANGE / WM_SIZE recovery (resolving CORE-09 B5 split-brain)
//   8. Stale-generation controller reconnect rejection across bridge & bound Runtime2DApp + XInput disconnect
//      generation reconciliation without spurious drop of reconnected controller
//   9. Rapid focus-flicker, WM_ACTIVATEAPP, WM_SIZE(SIZE_MINIMIZED), and destructor guaranteed XInput zero-mute
//  10. CORE-09 end-to-end script -> Runtime2DApp -> WindowsDisplayHapticsBridge -> Win32XInputHapticsSink
//      (software test backend): script failure rollback -> 0 pulses, PostUpdate failure rollback -> 0 pulses,
//      commit -> 1 pulse {0.5, 0.25}, focus-loss auto-mute, unscaled dt expiry, direct UpdateSurface ->
//      QueryDisplayMetrics atomic sync (B5), and Runtime2DApp FeedGamepad* input ingestion (CORE-46 GAP-46-01)
//  11. Zero heap/GPU resource leaks.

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
    uint32_t zeroCalls = 0u;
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
        if (vibration->leftMotorSpeed == 0u && vibration->rightMotorSpeed == 0u) {
            ++g_fakeXInput.zeroCalls;
        }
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

[[nodiscard]] bool InitTestRuntimeApp(AllocatorContext allocator, Unique<rhi::NullDevice>& outGpu,
                                      Runtime2DApp& app, DummyScript& script,
                                      WindowsColdStartState& cold) noexcept {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    auto gpu = rhi::NullDevice::Create(allocator, desc);
    CHECK(gpu);
    outGpu = static_cast<Unique<rhi::NullDevice>&&>(gpu.Value());

    auto config = MakeUnique<ProjectConfig>(allocator);
    CHECK(config);
    config->allocator = allocator;
    config->device = outGpu.Get();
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

    const auto startup = InitializeWindowsPackage(
        app, *config, package, cold,
        [](Runtime2DApp& live) noexcept -> Result<void> { return live.SetPresentationVfxBackend({}); });
    CHECK(startup.exitCode == 0);
    return true;
}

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
    Unique<rhi::NullDevice> gpu;
    auto cold = MakeUnique<WindowsColdStartState>(allocator);
    CHECK(cold);
    DummyScript script{};
    Runtime2DApp app;
    CHECK(InitTestRuntimeApp(allocator, gpu, app, script, *cold));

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
    CHECK(gpu->WaitIdle() && !gpu->Stats().liveResources);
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

bool TestLogicalPhysicalDpiParityAndExtremeRejections() noexcept {
    struct ParityCase {
        uint32_t dpi;
        uint32_t logicalW;
        uint32_t logicalH;
        uint32_t physicalW;
        uint32_t physicalH;
    };
    const ParityCase cases[] = {
        {96u, 1280u, 720u, 1280u, 720u},
        {120u, 1280u, 720u, 1600u, 900u},
        {144u, 1280u, 720u, 1920u, 1080u},
        {168u, 1280u, 720u, 2240u, 1260u},
        {192u, 1280u, 720u, 2560u, 1440u},
        {240u, 1280u, 720u, 3200u, 1800u},
        {288u, 1280u, 720u, 3840u, 2160u},
        {384u, 960u, 540u, 3840u, 2160u},
    };
    for (const ParityCase& c : cases) {
        const auto scale = ConvertWin32DpiToScale(c.dpi, c.dpi);
        CHECK(scale);
        const auto logFromPhys = ConvertWin32PhysicalToLogicalExtent(c.physicalW, c.physicalH, scale.Value());
        CHECK(logFromPhys && logFromPhys.Value().width == c.logicalW && logFromPhys.Value().height == c.logicalH);
        const auto physFromLog = ConvertWin32LogicalToPhysicalExtent(c.logicalW, c.logicalH, scale.Value());
        CHECK(physFromLog && physFromLog.Value().width == c.physicalW && physFromLog.Value().height == c.physicalH);

        const DisplaySafeAreaInsets logicalSafe{24.0f, 16.0f, 12.0f, 12.0f};
        const auto fromPhys = BuildWin32DisplayMetricsSnapshot(
            c.physicalW, c.physicalH, scale.Value(), logicalSafe, 7u, DisplayOrientation::LandscapeLeft);
        const auto fromLog = BuildWin32DisplayMetricsFromLogical(
            c.logicalW, c.logicalH, scale.Value(), logicalSafe, 7u, DisplayOrientation::LandscapeLeft);
        CHECK(fromPhys && fromLog);
        CHECK(fromPhys.Value() == fromLog.Value());
    }

    // Physical safe-area to logical safe-area conversion parity & rejection.
    const auto convertedSafe = ConvertWin32PhysicalSafeAreaToLogical({36.0f, 24.0f, 18.0f, 18.0f}, 1.5f);
    CHECK(convertedSafe);
    CHECK(ApproxEq(convertedSafe.Value().top, 24.0f) && ApproxEq(convertedSafe.Value().bottom, 16.0f));
    CHECK(ApproxEq(convertedSafe.Value().left, 12.0f) && ApproxEq(convertedSafe.Value().right, 12.0f));
    CHECK(!ConvertWin32PhysicalSafeAreaToLogical({-1.0f, 0.0f, 0.0f, 0.0f}, 1.5f));
    CHECK(!ConvertWin32PhysicalSafeAreaToLogical({NAN, 0.0f, 0.0f, 0.0f}, 1.5f));
    CHECK(!ConvertWin32PhysicalSafeAreaToLogical({0.0f, INFINITY, 0.0f, 0.0f}, 1.5f));
    CHECK(!ConvertWin32PhysicalSafeAreaToLogical({12.0f, 0.0f, 0.0f, 0.0f}, 0.0f));

    // Extreme / anisotropic / out-of-range DPI & scale rejections.
    CHECK(!ConvertWin32DpiToScale(0u, 96u));
    CHECK(!ConvertWin32DpiToScale(96u, 0u));
    CHECK(!ConvertWin32DpiToScale(96u, 144u));   // Anisotropic X/Y mismatch
    CHECK(!ConvertWin32DpiToScale(12u, 12u));    // Below kWin32MinDpi
    CHECK(!ConvertWin32DpiToScale(2048u, 2048u));// Above kWin32MaxDpi

    const float badScales[] = {
        0.0f, -0.0f, -1.0f, NAN, INFINITY, -INFINITY, 0.1f, 1e-20f, 16.5f, 1000.0f, FLT_MAX};
    for (const float s : badScales) {
        const auto p2l = ConvertWin32PhysicalToLogicalExtent(1920u, 1080u, s);
        CHECK(!p2l && p2l.GetError().code == ErrorCode::InvalidArgument);
        const auto l2p = ConvertWin32LogicalToPhysicalExtent(1280u, 720u, s);
        CHECK(!l2p && l2p.GetError().code == ErrorCode::InvalidArgument);
        const auto snap = BuildWin32DisplayMetricsSnapshot(1920u, 1080u, s);
        CHECK(!snap && snap.GetError().code == ErrorCode::InvalidArgument);
    }

    // Sub-1px collapse under high DPI fails closed (no silent clamp to 1u).
    const auto subPixelCollapse = ConvertWin32PhysicalToLogicalExtent(1u, 1u, 4.0f);
    CHECK(!subPixelCollapse && subPixelCollapse.GetError().code == ErrorCode::InvalidArgument);
    const auto subPixelLogCollapse = ConvertWin32LogicalToPhysicalExtent(1u, 1u, 0.25f);
    CHECK(!subPixelLogCollapse && subPixelLogCollapse.GetError().code == ErrorCode::InvalidArgument);

    // uint32 overflow fails closed with ErrorCode::Overflow.
    const auto physOverflow = ConvertWin32PhysicalToLogicalExtent(UINT32_MAX, 1080u, 0.5f);
    CHECK(!physOverflow && physOverflow.GetError().code == ErrorCode::Overflow);
    const auto logOverflow = ConvertWin32LogicalToPhysicalExtent(UINT32_MAX, 720u, 2.0f);
    CHECK(!logOverflow && logOverflow.GetError().code == ErrorCode::Overflow);

    // Out-of-range DisplayOrientation (CORE-09 B6a) fails closed.
    const auto badOrient = BuildWin32DisplayMetricsSnapshot(
        1920u, 1080u, 1.5f, {}, 0u, static_cast<DisplayOrientation>(99));
    CHECK(!badOrient && badOrient.GetError().code == ErrorCode::InvalidArgument);
    const auto badOrientLog = BuildWin32DisplayMetricsFromLogical(
        1280u, 720u, 1.5f, {}, 0u, static_cast<DisplayOrientation>(99));
    CHECK(!badOrientLog && badOrientLog.GetError().code == ErrorCode::InvalidArgument);

    // Extreme safe-area insets + float-precision safe-viewport collapse (CORE-09 B6b) fail closed.
    const auto extremeInset = BuildWin32DisplayMetricsSnapshot(
        1920u, 1080u, 1.5f, {FLT_MAX, 0.0f, 0.0f, 0.0f});
    CHECK(!extremeInset && extremeInset.GetError().code == ErrorCode::InvalidArgument);
    const auto floatCollapse = BuildWin32DisplayMetricsSnapshot(
        16777217u, 720u, 1.0f, {0.0f, 0.0f, 16777216.0f, 0.0f});
    CHECK(!floatCollapse && floatCollapse.GetError().code == ErrorCode::InvalidArgument);
    return true;
}

bool TestBindRuntime2DAppAndDpiRollbackRecovery(AllocatorContext allocator) noexcept {
    // Uninitialized Runtime2DApp must be rejected fail-closed.
    {
        Runtime2DApp uninitApp;
        WindowsDisplayHapticsBridge bridge{};
        const auto bindErr = bridge.BindRuntime2DApp(uninitApp);
        CHECK(!bindErr && bindErr.GetError().code == ErrorCode::InvalidState);
        CHECK(!bridge.HasBoundRuntime2DApp());
    }

    Unique<rhi::NullDevice> gpu;
    auto cold = MakeUnique<WindowsColdStartState>(allocator);
    CHECK(cold);
    DummyScript script{};
    Runtime2DApp app;
    CHECK(InitTestRuntimeApp(allocator, gpu, app, script, *cold));

    g_fakeXInput = {};
    Win32XInputHapticsSink xinputSink{};
    xinputSink.SetBackendForTest(&FakeXInputSetState);
    WindowsDisplayHapticsBridge bridge(&xinputSink);

    // Sync before commit fails closed.
    CHECK(bridge.BindRuntime2DApp(app, false));
    CHECK(bridge.HasBoundRuntime2DApp());
    CHECK(!bridge.SyncCommittedDisplayMetricsToSurface(true));

    // Initial commit (1280x720 @ 96 DPI) + sync to bound Runtime2DApp.
    CHECK(bridge.StageWin32DpiMetrics(1280u, 720u, 96u, 96u, {}, 1u));
    CHECK(bridge.CommitDisplayMetrics());
    const auto initSync = bridge.SyncCommittedDisplayMetricsToSurface(true);
    CHECK(initSync && initSync.Value() == 2u);
    CHECK(bridge.LastSyncedRuntimeMetricsGeneration() == 2u);
    CHECK(bridge.SnapshotDiagnostics().runtimeAppBound);
    CHECK(bridge.SnapshotDiagnostics().syncedRuntimeMetricsGeneration == 2u);

    const RuntimeDisplayMetricsSnapshot dmAfterInit = app.QueryDisplayMetrics();
    CHECK(dmAfterInit.logicalWidth == 1280u && dmAfterInit.logicalHeight == 720u);
    CHECK(dmAfterInit.physicalWidth == 1280u && dmAfterInit.physicalHeight == 720u);
    CHECK(ApproxEq(dmAfterInit.dpiScale, 1.0f));
    const uint64_t svBeforeDpi = app.SurfaceVersion();

    // WM_DPICHANGED stages 144 DPI (1.5x, physical 1920x1080 -> logical 1280x720) without mutating committed state.
    const auto dpiStage = bridge.OnWin32DpiChanged(144u, 144u, 1920u, 1080u, {24.0f, 16.0f, 12.0f, 12.0f}, 2u);
    CHECK(dpiStage && bridge.PendingDpiX() == 144u && bridge.PendingDpiY() == 144u);
    CHECK(bridge.MetricsGeneration() == 1u);
    CHECK(app.QueryDisplayMetrics().metricsGeneration == 2u);

    // Invalid WM_SIZE & invalid WM_DPICHANGED during pending transaction fail closed without corrupting committed state.
    const auto badZeroResize = bridge.OnWin32SizeTransaction(kWin32SizeRestored, 0u, 0u, 144u, 144u);
    CHECK(!badZeroResize && badZeroResize.GetError().code == ErrorCode::InvalidArgument);
    const auto badDpi = bridge.OnWin32DpiChanged(96u, 144u, 1920u, 1080u);
    CHECK(!badDpi && badDpi.GetError().code == ErrorCode::InvalidArgument);
    const auto badInsetResize = bridge.OnWin32SizeTransaction(
        kWin32SizeRestored, 1920u, 1080u, 144u, 144u, {400.0f, 400.0f, 0.0f, 0.0f});
    CHECK(!badInsetResize && badInsetResize.GetError().code == ErrorCode::InvalidArgument);
    CHECK(bridge.MetricsGeneration() == 1u);
    CHECK(app.SurfaceVersion() == svBeforeDpi);

    // Simulated swapchain resize failure rolls back the staged WM_DPICHANGED atomically.
    const auto failedCommit = bridge.CommitDisplayMetricsToBoundRuntime(
        [](const DisplayMetricsSnapshot&) noexcept -> Result<void> {
            return Error{ErrorCode::SurfaceLost, "Test", "swapchain resize failed"};
        },
        true);
    CHECK(!failedCommit && failedCommit.GetError().code == ErrorCode::SurfaceLost);
    CHECK(!bridge.HasStagedDisplayMetrics());
    CHECK(bridge.PendingDpiX() == 0u && bridge.PendingDpiY() == 0u);
    CHECK(bridge.MetricsGeneration() == 1u);
    CHECK(app.SurfaceVersion() == svBeforeDpi);
    CHECK(app.QueryDisplayMetrics() == dmAfterInit);

    // Recovery: WM_DISPLAYCHANGE (192 DPI = 2.0x, physical 2560x1440 -> logical 1280x720) commits atomically to bridge + Runtime2DApp!
    const auto dispStage = bridge.OnWin32DisplayChange(2560u, 1440u, 192u, 192u, {20.0f, 16.0f, 8.0f, 8.0f}, 3u);
    CHECK(dispStage);
    bool resizeSawPhysical = false;
    const auto recovered = bridge.CommitDisplayMetricsToBoundRuntime(
        [&](const DisplayMetricsSnapshot& pending) noexcept -> Result<void> {
            resizeSawPhysical = (pending.physicalWidth == 2560u && pending.physicalHeight == 1440u &&
                                 pending.logicalWidth == 1280u && pending.logicalHeight == 720u);
            return {};
        },
        true);
    CHECK(recovered && resizeSawPhysical);
    CHECK(recovered.Value().metricsGeneration == 2u);
    CHECK(app.SurfaceVersion() > svBeforeDpi);

    // Verify ZERO split-brain between Runtime2DApp::QueryDisplayMetrics() and CurrentScreenLayout() (CORE-09 B5).
    const RuntimeDisplayMetricsSnapshot dmRecovered = app.QueryDisplayMetrics();
    CHECK(dmRecovered.metricsGeneration == 3u);
    CHECK(dmRecovered.logicalWidth == 1280u && dmRecovered.logicalHeight == 720u);
    CHECK(dmRecovered.physicalWidth == 2560u && dmRecovered.physicalHeight == 1440u);
    CHECK(ApproxEq(dmRecovered.dpiScale, 2.0f));
    CHECK(ApproxEq(dmRecovered.safeArea.top, 20.0f) && ApproxEq(dmRecovered.safeArea.bottom, 16.0f));
    CHECK(ApproxEq(dmRecovered.safeArea.left, 8.0f) && ApproxEq(dmRecovered.safeArea.right, 8.0f));

    const camera::ScreenLayout layout = app.CurrentScreenLayout();
    CHECK(ApproxEq(layout.surfaceLogicalSize.x, 1280.0f) && ApproxEq(layout.surfaceLogicalSize.y, 720.0f));
    CHECK(ApproxEq(layout.rawDpr, 2.0f));
    CHECK(ApproxEq(layout.safeAreaLogical.position.x, 8.0f) && ApproxEq(layout.safeAreaLogical.position.y, 20.0f));
    const auto worldPt = app.ScreenToWorld({640.0f, 360.0f});
    const auto uiPt = app.HostToUiDesign({640.0f, 360.0f});
    CHECK(worldPt && isfinite(worldPt.Value().x) && isfinite(worldPt.Value().y));
    CHECK(uiPt && isfinite(uiPt.Value().x) && isfinite(uiPt.Value().y));

    // Valid WM_SIZE transaction (SIZE_RESTORED 1600x900 @ 120 DPI -> logical 1280x720) + SyncCommittedDisplayMetricsToSurface.
    CHECK(bridge.OnWin32SizeTransaction(kWin32SizeRestored, 1600u, 900u, 120u, 120u, {10.0f, 10.0f, 5.0f, 5.0f}, 3u));
    CHECK(bridge.CommitDisplayMetrics());
    CHECK(bridge.SyncCommittedDisplayMetricsToSurface(true));
    CHECK(app.QueryDisplayMetrics().physicalWidth == 1600u);
    CHECK(app.QueryDisplayMetrics().logicalWidth == 1280u);
    CHECK(ApproxEq(app.QueryDisplayMetrics().dpiScale, 1.25f));

    // DeviceLost on bound Runtime2DApp rolls back CommitDisplayMetricsToBoundRuntime cleanly.
    const uint64_t genBeforeLost = bridge.MetricsGeneration();
    app.OnDeviceLost();
    CHECK(bridge.OnWin32DpiChanged(192u, 192u, 2560u, 1440u));
    const auto lostRes = bridge.CommitDisplayMetricsToBoundRuntime(true);
    CHECK(!lostRes && lostRes.GetError().code == ErrorCode::DeviceLost);
    CHECK(bridge.MetricsGeneration() == genBeforeLost);
    CHECK(!bridge.HasStagedDisplayMetrics());

    bridge.Shutdown();
    CHECK(!bridge.HasBoundRuntime2DApp());
    app.Shutdown();
    xinputSink.Shutdown();
    CHECK(gpu->WaitIdle() && !gpu->Stats().liveResources);
    return true;
}

bool TestStaleGenerationReconnectAndBoundRuntimeHaptics(AllocatorContext allocator) noexcept {
    Unique<rhi::NullDevice> gpu;
    auto cold = MakeUnique<WindowsColdStartState>(allocator);
    CHECK(cold);
    DummyScript script{};
    Runtime2DApp app;
    CHECK(InitTestRuntimeApp(allocator, gpu, app, script, *cold));

    g_fakeXInput = {};
    Win32XInputHapticsSink xinputSink{};
    xinputSink.SetBackendForTest(&FakeXInputSetState);
    WindowsDisplayHapticsBridge bridge(&xinputSink);
    CHECK(bridge.BindRuntime2DApp(app, false));

    // Connect slot 0 -> syncs both bridge and bound Runtime2DApp.
    const auto gen1 = bridge.ConnectGamepad(0u, 0x5555u, true);
    CHECK(gen1 && gen1.Value() == 1u);

    // Trigger rumble via bound Runtime2DApp -> flows through adapter to Win32XInputHapticsSink!
    CHECK(bridge.TriggerBoundRuntimeHaptics({0u, 0.5f, 0.25f, 800u, gen1.Value()}));
    CHECK(app.ActiveGamepadRumbleCount() == 1u);
    CHECK(g_fakeXInput.calls == 1u);
    CHECK(g_fakeXInput.lastVibration.leftMotorSpeed == 32768u);
    CHECK(g_fakeXInput.lastVibration.rightMotorSpeed == 16384u);

    // ReconnectGamepad on the SAME slot & SAME hostDeviceId MUST mute motors with {0, 0} and bump generation.
    const uint32_t zeroCallsBeforeReconnect = g_fakeXInput.zeroCalls;
    const auto gen3 = bridge.ReconnectGamepad(0u, 0x5555u, true);
    CHECK(gen3 && gen3.Value() >= gen1.Value() + 2u);
    CHECK(g_fakeXInput.zeroCalls > zeroCallsBeforeReconnect);
    CHECK(g_fakeXInput.slotVibrations[0u].leftMotorSpeed == 0u);
    CHECK(g_fakeXInput.slotVibrations[0u].rightMotorSpeed == 0u);
    CHECK(app.ActiveGamepadRumbleCount() == 0u);

    // Stale generations (gen1 and intermediate disconnect generation gen1+1) MUST fail closed with StaleLease and 0 XInput writes!
    const uint32_t callsBeforeStale = g_fakeXInput.calls;
    const auto staleBridge1 = bridge.RequestPulse({0u, 0.8f, 0.8f, 400u, gen1.Value()});
    const auto staleBridge2 = bridge.RequestPulse({0u, 0.8f, 0.8f, 400u, gen1.Value() + 1u});
    const auto staleRuntime1 = bridge.TriggerBoundRuntimeHaptics({0u, 0.8f, 0.8f, 400u, gen1.Value()});
    const auto staleRuntime2 = app.TriggerGamepadHaptics(0u, 0.8f, 0.8f, 400u, gen1.Value() + 1u);
    CHECK(!staleBridge1 && staleBridge1.GetError().code == ErrorCode::StaleLease);
    CHECK(!staleBridge2 && staleBridge2.GetError().code == ErrorCode::StaleLease);
    CHECK(!staleRuntime1 && staleRuntime1.GetError().code == ErrorCode::StaleLease);
    CHECK(!staleRuntime2 && staleRuntime2.GetError().code == ErrorCode::StaleLease);
    CHECK(g_fakeXInput.calls == callsBeforeStale);

    // Fresh pulse with gen3 succeeds and drives XInput.
    CHECK(bridge.TriggerBoundRuntimeHaptics({0u, 0.75f, 0.5f, 500u, gen3.Value()}));
    CHECK(g_fakeXInput.calls == callsBeforeStale + 1u);
    CHECK(g_fakeXInput.slotVibrations[0u].leftMotorSpeed == ConvertMotorIntensityToXInputWord(0.75f));
    CHECK(g_fakeXInput.slotVibrations[0u].rightMotorSpeed == ConvertMotorIntensityToXInputWord(0.5f));

    // Simulate XInput ERROR_DEVICE_NOT_CONNECTED while rumbling -> ReconcileSinkDisconnects -> reconnect healthy controller.
    g_fakeXInput.returnCode = kWin32ErrorDeviceNotConnected;
    CHECK(bridge.TriggerBoundRuntimeHaptics({0u, 0.6f, 0.4f, 400u, gen3.Value()}));
    CHECK(xinputSink.DisconnectErrorCount() >= 1u);
    bridge.ReconcileSinkDisconnects(xinputSink);
    CHECK(bridge.Haptics().ConnectedCount() == 0u);
    CHECK(app.ActiveGamepadRumbleCount() == 0u);

    // Plug in healthy new controller on slot 0 -> subsequent ReconcileSinkDisconnects MUST NOT spuriously drop it!
    g_fakeXInput.returnCode = kWin32ErrorSuccess;
    const auto gen5 = bridge.ConnectGamepad(0u, 0x7777u, true);
    CHECK(gen5 && gen5.Value() > gen3.Value());
    bridge.ReconcileSinkDisconnects(xinputSink);
    CHECK(bridge.Haptics().ConnectedCount() == 1u);
    CHECK(bridge.TriggerBoundRuntimeHaptics({0u, 0.4f, 0.2f, 300u, gen5.Value()}));
    CHECK(app.ActiveGamepadRumbleCount() == 1u);

    // OnWin32Destroy guarantees zero-motor XInput mute and clean Runtime2DApp unbind.
    const uint32_t zeroCallsBeforeDestroy = g_fakeXInput.zeroCalls;
    bridge.OnWin32Destroy();
    CHECK(bridge.IsShutDown());
    CHECK(!bridge.HasBoundRuntime2DApp());
    CHECK(g_fakeXInput.zeroCalls > zeroCallsBeforeDestroy);
    CHECK(g_fakeXInput.slotVibrations[0u].leftMotorSpeed == 0u);
    CHECK(g_fakeXInput.slotVibrations[0u].rightMotorSpeed == 0u);

    app.Shutdown();
    xinputSink.Shutdown();
    CHECK(gpu->WaitIdle() && !gpu->Stats().liveResources);
    return true;
}

bool TestRapidFocusFlickerActivateAppMinimizeAndDestroyAutoMute() noexcept {
    g_fakeXInput = {};
    Win32XInputHapticsSink xinputSink{};
    xinputSink.SetBackendForTest(&FakeXInputSetState);

    {
        WindowsDisplayHapticsBridge bridge(&xinputSink);
        CHECK(bridge.StageWin32DpiMetrics(1920u, 1080u, 144u, 144u, {16.0f, 16.0f, 8.0f, 8.0f}, 1u));
        CHECK(bridge.CommitDisplayMetrics());
        const DisplayMetricsSnapshot preserved = bridge.CommittedDisplayMetrics();

        const auto g0 = bridge.ConnectGamepad(0u, 0x1001u, true);
        const auto g1 = bridge.ConnectGamepad(1u, 0x1002u, true);
        CHECK(g0 && g1);

        // 1. Rapid focus-flicker (32 cycles): every WM_KILLFOCUS zeroes both active slots;
        // muted pulses fail closed with 0 XInput writes; WM_SETFOCUS never resurrects old rumble.
        for (uint32_t iter = 0u; iter < 32u; ++iter) {
            CHECK(bridge.RequestPulse({0u, 0.9f, 0.3f, 600u, g0.Value()}));
            CHECK(bridge.RequestPulse({1u, 0.2f, 0.8f, 600u, g1.Value()}));
            CHECK(bridge.Haptics().ActiveRumbleCount() == 2u);
            CHECK(g_fakeXInput.slotVibrations[0u].leftMotorSpeed > 0u);
            CHECK(g_fakeXInput.slotVibrations[1u].rightMotorSpeed > 0u);

            const uint32_t zeroBeforeKill = g_fakeXInput.zeroCalls;
            bridge.OnWin32KillFocus();
            CHECK(bridge.IsHapticsMuted());
            CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
            CHECK(g_fakeXInput.zeroCalls >= zeroBeforeKill + 2u);
            CHECK(g_fakeXInput.slotVibrations[0u] == Win32XInputVibration{});
            CHECK(g_fakeXInput.slotVibrations[1u] == Win32XInputVibration{});

            const uint32_t callsWhileMuted = g_fakeXInput.calls;
            const auto rej = bridge.RequestPulse({0u, 0.5f, 0.5f, 200u, g0.Value()});
            CHECK(!rej && rej.GetError().code == ErrorCode::InvalidState);
            CHECK(g_fakeXInput.calls == callsWhileMuted);

            bridge.OnWin32SetFocus();
            CHECK(!bridge.IsHapticsMuted());
            CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
            CHECK(g_fakeXInput.calls == callsWhileMuted);
        }

        // 2. WM_ACTIVATEAPP(false) immediately zeroes XInput motors & overlaps cleanly with WM_ACTIVATE.
        CHECK(bridge.RequestPulse({0u, 0.85f, 0.55f, 1000u, g0.Value()}));
        const uint32_t zeroBeforeAppDeact = g_fakeXInput.zeroCalls;
        bridge.OnWin32ActivateApp(false);
        CHECK(bridge.IsHapticsMuted() && bridge.HasHapticsMuteReason(HapticsMuteReason::Background));
        CHECK(g_fakeXInput.zeroCalls > zeroBeforeAppDeact);
        CHECK(g_fakeXInput.slotVibrations[0u] == Win32XInputVibration{});

        // Window WA_ACTIVE while app is still deactivated MUST keep haptics muted.
        bridge.OnWin32Activate(kWin32ActivateActive, false);
        CHECK(bridge.IsHapticsMuted());
        CHECK(!bridge.RequestPulse({0u, 0.5f, 0.5f, 100u, g0.Value()}));

        bridge.OnWin32ActivateApp(true);
        CHECK(!bridge.IsHapticsMuted());

        // 3. WM_SIZE(SIZE_MINIMIZED) immediately zeroes XInput motors and preserves committed display metrics.
        CHECK(bridge.RequestPulse({0u, 0.7f, 0.7f, 1000u, g0.Value()}));
        const uint32_t zeroBeforeMin = g_fakeXInput.zeroCalls;
        const auto minRes = bridge.OnWin32SizeTransaction(kWin32SizeMinimized, 0u, 0u, 144u, 144u);
        CHECK(!minRes && minRes.GetError().code == ErrorCode::InvalidState);
        CHECK(bridge.IsHapticsMuted() && bridge.HasHapticsMuteReason(HapticsMuteReason::Occluded));
        CHECK(g_fakeXInput.zeroCalls > zeroBeforeMin);
        CHECK(g_fakeXInput.slotVibrations[0u] == Win32XInputVibration{});
        CHECK(bridge.CommittedDisplayMetrics() == preserved);

        // Restore unmutes cleanly.
        CHECK(bridge.OnWin32SizeTransaction(kWin32SizeRestored, 1920u, 1080u, 144u, 144u));
        CHECK(!bridge.IsHapticsMuted());

        // 4. Leave both slots actively rumbling when bridge leaves scope -> destructor guarantees XInput {0, 0} mute!
        CHECK(bridge.RequestPulse({0u, 1.0f, 0.5f, 1000u, g0.Value()}));
        CHECK(bridge.RequestPulse({1u, 0.5f, 1.0f, 1000u, g1.Value()}));
        CHECK(g_fakeXInput.slotVibrations[0u].leftMotorSpeed == 65535u);
        CHECK(g_fakeXInput.slotVibrations[1u].rightMotorSpeed == 65535u);
    }
    // Bridge destructor must have guaranteed {0, 0} on all active XInput slots.
    CHECK(g_fakeXInput.slotVibrations[0u] == Win32XInputVibration{});
    CHECK(g_fakeXInput.slotVibrations[1u] == Win32XInputVibration{});

    // 5. Explicit Win32XInputHapticsSink::MuteAllSlotsNow(true) forces zero-writes on all 4 slots.
    const uint32_t zeroBeforeForce = g_fakeXInput.zeroCalls;
    xinputSink.MuteAllSlotsNow(true);
    CHECK(g_fakeXInput.zeroCalls == zeroBeforeForce + kMaxGamepadSlots);

    xinputSink.Shutdown();
    return true;
}

struct Core09ScriptHapticsHost final : IScriptHost2D {
    bool emitPulse = true;
    bool failScriptStep = false;
    uint32_t padIndex = 0u;
    float lowFreq = 0.5f;
    float highFreq = 0.25f;
    uint32_t durationMs = 80u;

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
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x434F524530395343); }
    bool SupportsWorldContext() const noexcept override { return true; }
    Result<void> ResetWorld(IScriptWorldContext&) noexcept override { return {}; }
    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        if (emitPulse) {
            const Result<void> pulseRes = world.TriggerHapticsPulse(padIndex, lowFreq, highFreq, durationMs);
            if (pulseRes.IsErr()) {
                return pulseRes;
            }
        }
        if (failScriptStep) {
            return Error{ErrorCode::InvalidState, "Test.Core09Script", "injected script step failure"};
        }
        return {};
    }
};

struct Core09PostUpdateFault {
    bool failNext = false;
};

Result<void> Core09PostUpdateFaultHook(void* rawCtx, uint64_t) noexcept {
    auto* fault = static_cast<Core09PostUpdateFault*>(rawCtx);
    if (fault != nullptr && fault->failNext) {
        fault->failNext = false;
        return Error{ErrorCode::InvalidState, "Test.Core09PostUpdate", "injected PostUpdate rollback fault"};
    }
    return {};
}

bool TestCore09ScriptCommitRollbackFocusMuteDisplaySyncAndGamepadInput(AllocatorContext allocator) noexcept {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    auto gpuRes = rhi::NullDevice::Create(allocator, desc);
    CHECK(gpuRes);
    Unique<rhi::NullDevice> gpu = static_cast<Unique<rhi::NullDevice>&&>(gpuRes.Value());

    Core09ScriptHapticsHost script{};
    Core09PostUpdateFault postUpdateFault{};
    auto config = MakeUnique<ProjectConfig>(allocator);
    CHECK(config);
    config->allocator = allocator;
    config->device = gpu.Get();
    config->scriptHost = &script;
    config->gameId = "win32_core09_e2e";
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
    config->postUpdatePluginContext = &postUpdateFault;
    config->postUpdatePluginHook = &Core09PostUpdateFaultHook;

    Runtime2DApp app;
    CHECK(app.Initialize(*config));

    g_fakeXInput = {};
    Win32XInputHapticsSink xinputSink{};
    CHECK(strcmp(xinputSink.BackendKind(), "unavailable") == 0);
    xinputSink.SetBackendForTest(&FakeXInputSetState);
    CHECK(xinputSink.IsTestBackend());
    CHECK(strcmp(xinputSink.BackendKind(), "software_test_backend") == 0);

    WindowsDisplayHapticsBridge bridge(&xinputSink);
    CHECK(bridge.BindRuntime2DApp(app, false));

    const auto gen1 = bridge.ConnectGamepad(0u, UINT64_C(0xC09001), true);
    CHECK(gen1 && gen1.Value() == 1u);

    // A1: Script triggers pulse (0, 0.5, 0.25, 80) then fails -> rollback -> 0 sink writes, 0 active rumbles!
    script.emitPulse = true;
    script.failScriptStep = true;
    CHECK(app.StepFixedTicks(1u).IsErr());
    CHECK(app.CommittedStepCount() == 0u);
    CHECK(app.ActiveGamepadRumbleCount() == 0u);
    CHECK(g_fakeXInput.calls == 0u);

    // A2: Script triggers pulse, succeeds, then Stage::PostUpdate fails -> rollback -> 0 sink writes!
    script.failScriptStep = false;
    postUpdateFault.failNext = true;
    CHECK(app.StepFixedTicks(1u).IsErr());
    CHECK(app.CommittedStepCount() == 0u);
    CHECK(app.ActiveGamepadRumbleCount() == 0u);
    CHECK(g_fakeXInput.calls == 0u);

    // A3: Script triggers pulse and commits -> EXACTLY 1 pulse {0.5, 0.25} reaches Win32XInputHapticsSink!
    CHECK(app.StepFixedTicks(1u).IsOk());
    CHECK(app.CommittedStepCount() == 1u);
    CHECK(app.ActiveGamepadRumbleCount() == 1u);
    CHECK(g_fakeXInput.calls == 1u);
    CHECK(g_fakeXInput.slotVibrations[0u].leftMotorSpeed == ConvertMotorIntensityToXInputWord(0.5f));
    CHECK(g_fakeXInput.slotVibrations[0u].rightMotorSpeed == ConvertMotorIntensityToXInputWord(0.25f));

    // Focus-loss auto-mute immediately writes {0, 0} and suppresses script pulses while muted.
    const uint32_t zerosBeforeFocusLoss = g_fakeXInput.zeroCalls;
    CHECK(app.OnFocusLost().IsOk());
    CHECK(app.IsGamepadHapticsMuted());
    CHECK(app.ActiveGamepadRumbleCount() == 0u);
    CHECK(g_fakeXInput.zeroCalls == zerosBeforeFocusLoss + 1u);
    CHECK(g_fakeXInput.slotVibrations[0u] == Win32XInputVibration{});

    // Regain focus -> no resurrection of canceled pulse; next committed script pulse delivers once and expires via unscaled dt!
    const uint32_t callsBeforeFocusGain = g_fakeXInput.calls;
    CHECK(app.OnFocusGained().IsOk());
    CHECK(!app.IsGamepadHapticsMuted());
    CHECK(app.ActiveGamepadRumbleCount() == 0u);
    CHECK(g_fakeXInput.calls == callsBeforeFocusGain);

    script.emitPulse = true;
    CHECK(app.StepFixedTicks(1u).IsOk());
    CHECK(app.CommittedStepCount() == 2u);
    CHECK(app.ActiveGamepadRumbleCount() == 1u);
    CHECK(g_fakeXInput.calls == callsBeforeFocusGain + 1u);

    // Disable further script pulses and advance 100ms (> 80ms duration) -> expires and writes {0, 0}.
    script.emitPulse = false;
    const uint32_t zerosBeforeExpire = g_fakeXInput.zeroCalls;
    CHECK(gpu->WaitIdle());
    CHECK(app.AdvanceFrame(0.05).IsOk());
    CHECK(gpu->WaitIdle());
    CHECK(app.ActiveGamepadRumbleCount() == 1u);
    CHECK(app.AdvanceFrame(0.05).IsOk());
    CHECK(gpu->WaitIdle());
    CHECK(app.ActiveGamepadRumbleCount() == 0u);
    CHECK(g_fakeXInput.zeroCalls == zerosBeforeExpire + 1u);
    CHECK(g_fakeXInput.slotVibrations[0u] == Win32XInputVibration{});

    // Bridge-side focus loss also suppresses any runtime pulse with 0 spurious hardware writes when inactive.
    bridge.OnWin32KillFocus();
    CHECK(bridge.IsHapticsMuted());
    const uint32_t callsWhileBridgeMuted = g_fakeXInput.calls;
    script.emitPulse = true;
    CHECK(app.StepFixedTicks(1u).IsOk());
    CHECK(g_fakeXInput.calls == callsWhileBridgeMuted);
    CHECK(g_fakeXInput.slotVibrations[0u] == Win32XInputVibration{});
    bridge.OnWin32SetFocus();
    CHECK(!bridge.IsHapticsMuted());
    app.CancelAllGamepadHaptics();

    // B5: Direct UpdateSurface(1920, 1080, 1.5f) keeps QueryDisplayMetrics() atomically in sync (ZERO split-brain!).
    const RuntimeDisplayMetricsSnapshot dmBefore = app.QueryDisplayMetrics();
    const uint64_t svBefore = app.SurfaceVersion();
    CHECK(app.UpdateSurface(1920u, 1080u, 1.5f, camera::SafeAreaInsets{24.0f, 16.0f, 12.0f, 12.0f}).IsOk());
    CHECK(app.SurfaceVersion() > svBefore);
    const RuntimeDisplayMetricsSnapshot dmAfter = app.QueryDisplayMetrics();
    CHECK(dmAfter.metricsGeneration > dmBefore.metricsGeneration);
    CHECK(dmAfter.logicalWidth == 1920u && dmAfter.logicalHeight == 1080u);
    CHECK(dmAfter.physicalWidth == 2880u && dmAfter.physicalHeight == 1620u);
    CHECK(ApproxEq(dmAfter.dpiScale, 1.5f));
    CHECK(ApproxEq(dmAfter.safeArea.top, 24.0f) && ApproxEq(dmAfter.safeArea.right, 12.0f));
    const camera::ScreenLayout layout = app.CurrentScreenLayout();
    CHECK(ApproxEq(layout.surfaceLogicalSize.x, 1920.0f) && ApproxEq(layout.surfaceLogicalSize.y, 1080.0f));

    // CORE-46 GAP-46-01: Verify additive Runtime2DApp FeedGamepadButton / FeedGamepadAxis / FeedGamepadStick.
    const auto padDev = app.ConnectGamepadInput(1000u);
    CHECK(padDev.IsOk());
    CHECK(app.FeedGamepadButton(padDev.Value(), 1u, true, 1100u).IsOk());
    CHECK(app.FeedGamepadButton(padDev.Value(), 1u, false, 1200u).IsOk());
    CHECK(app.FeedGamepadAxis(padDev.Value(), 2u, 0.5f, -0.25f, 1300u).IsOk());
    CHECK(app.FeedGamepadStick(padDev.Value(), 3u, 0.75f, 0.0f, 1400u).IsOk());
    // Fail-closed rejection on non-finite axis/stick inputs.
    CHECK(app.FeedGamepadAxis(padDev.Value(), 2u, NAN, 0.0f, 1500u).Code() == ErrorCode::InvalidArgument);
    CHECK(app.FeedGamepadStick(padDev.Value(), 3u, INFINITY, 0.0f, 1600u).Code() == ErrorCode::InvalidArgument);
    CHECK(app.DisconnectGamepadInput(padDev.Value(), 1700u).IsOk());

    bridge.Shutdown();
    app.Shutdown();
    xinputSink.Shutdown();
    CHECK(gpu->WaitIdle() && !gpu->Stats().liveResources);
    return true;
}

} // namespace

int main() {
    nova::HeapAllocator allocator;
    if (!TestDisplayMetricsCommitCoalesceRollback() ||
        !TestDisplayMetricsInvalidFailClosed() ||
        !TestRuntime2DAtomicCommitAndColdStartDiagnostics(allocator.Context()) ||
        !TestHapticsClampingAndXInputSink() ||
        !TestHapticsAutoMuteLifecycleAndShutdown() ||
        !TestLogicalPhysicalDpiParityAndExtremeRejections() ||
        !TestBindRuntime2DAppAndDpiRollbackRecovery(allocator.Context()) ||
        !TestStaleGenerationReconnectAndBoundRuntimeHaptics(allocator.Context()) ||
        !TestRapidFocusFlickerActivateAppMinimizeAndDestroyAutoMute() ||
        !TestCore09ScriptCommitRollbackFocusMuteDisplaySyncAndGamepadInput(allocator.Context())) {
        return 1;
    }
    if (allocator.ActiveBytes() != 0u || allocator.ActiveCount() != 0u) {
        fprintf(stderr, "FAIL memory leak detected: activeBytes=%llu activeCount=%llu\n",
                static_cast<unsigned long long>(allocator.ActiveBytes()),
                static_cast<unsigned long long>(allocator.ActiveCount()));
        return 2;
    }
    printf("Windows DX12 DisplayMetricsTransaction & Auto-Mute Haptics tests passed (10 suites, 0 leaks)\n");
    return 0;
}
