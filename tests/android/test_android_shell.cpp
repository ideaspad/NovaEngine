#include "android_shell.hpp"
#include "display_metrics.hpp"
#include "haptics.hpp"
#include "host.hpp"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
using namespace nova;
using namespace nova::mobile;
unsigned checks = 0;
void Check(bool ok, const char* expr, int line) {
    ++checks;
    if (!ok) {
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        exit(1);
    }
}
#define CHECK(x) Check(bool(x), #x, __LINE__)

void Files(AllocatorContext alloc) {
    const Resources memory = Resources::Embedded();
    uint8_t buffer[4096];
    CHECK(memory.VerifyAssets(alloc));
    CHECK(memory.Read(alloc, "res://probe.txt", {buffer, sizeof(buffer)}));
    CHECK(memcmp(buffer, "NOVA-ANDROID-PROBE/1", 20) == 0);
    CHECK(memory.Read(alloc, "res://probe.txt", {buffer, 1}).Code() == ErrorCode::BufferTooSmall);
    CHECK(memory.Read(alloc, "res://missing", {buffer, sizeof(buffer)}).Code() == ErrorCode::NotFound);
    const StringView invalid[] = {"res://../probe.txt", "res:///absolute", "res://a//b", "user://save",
                                  "res://a/./b", "res://C:/file", "res://a\\b", {"res://a\0b", 9}};
    for (auto path : invalid) {
        CHECK(memory.Read(alloc, path, {buffer, sizeof(buffer)}).Code() == ErrorCode::InvalidArgument);
    }
    Resources corrupt{nullptr, [](void*, const char*, Span<uint8_t> out) -> Result<size_t> {
                          out[0] = 1;
                          return size_t(1);
                      }};
    CHECK(corrupt.VerifyAssets(alloc).Code() == ErrorCode::IncompatibleContent);
}

void Open(AndroidShell& app) {
    CHECK(!app.Resume() && !app.Start() && !app.Pause());
    CHECK(app.Create() && !app.Create());
    const auto glesInit = app.Gles3Status();
    CHECK(glesInit.initialized && !glesInit.isRealAndroidEgl && glesInit.surfaceSuspended);
    CHECK(glesInit.contextGeneration == 1 && glesInit.suspendCount == 1 && glesInit.resumeCount == 0);
    CHECK(app.Gles3() != nullptr);
    CHECK(app.Start() && app.Resume());
    CHECK(!app.Running());
    app.WindowFocus(true);
    CHECK(!app.Frame(100));
    CHECK(app.SetSurface(960, 576, 3));
    CHECK(app.Running());
    const auto glesReady = app.Gles3Status();
    CHECK(!glesReady.surfaceSuspended && glesReady.surfaceWidth == 960 && glesReady.surfaceHeight == 576);
    CHECK(glesReady.resumeCount == 1 && glesReady.resizeCount == 0);
}

void Lifecycle(HeapAllocator& heap) {
    AndroidShell app(heap.Context());
    Open(app);
    CHECK(!app.SetSurface(0, 576, 3) && !app.SetSurface(960, 576, 0));
    CHECK(app.Frame(100) && app.Instances().Size() == 26);
    CHECK(app.Instances()[0].sx == 320 && app.Instances()[25].x == 160);
    CHECK(app.Touch(Pointer::Down, 3, 600, 288));
    CHECK(!app.Touch(Pointer::Down, 4, 100, 288));
    CHECK(!app.Touch(Pointer::Up, 4, 100, 288));
    CHECK(app.Frame(16666767) && app.Probe().x == 168 && app.Probe().phase == 5 && app.Probe().pressed);
    CHECK(app.Touch(Pointer::Move, 3, 504, 480));
    CHECK(app.Frame(33333434) && app.Probe().y == 104);
    CHECK(app.Touch(Pointer::Cancel, 3, 0, 0));
    CHECK(app.Key('A', true) && !app.Key('Z', true));
    CHECK(app.Frame(50000100) && app.Probe().x == 160 && !app.Probe().pressed);
    app.WindowFocus(false);
    CHECK(!app.Running() && !app.Key('D', true) && !app.Frame(50000200));
    app.WindowFocus(true);
    CHECK(app.Frame(9000000000) && app.Probe().tick == 3);
    CHECK(app.Frame(9016666667) && app.Probe().moveX == 0);
    CHECK(!app.Frame(1));
    const auto bytes = heap.ActiveBytes();
    app.TrimMemory();
    CHECK(!app.HasFrameStorage() && heap.ActiveBytes() < bytes);
    CHECK(app.Frame(9016666667) && app.HasFrameStorage());
    CHECK(app.SetSurface(576, 960, 3));
    const auto glesResized = app.Gles3Status();
    CHECK(!glesResized.surfaceSuspended && glesResized.surfaceWidth == 576 && glesResized.surfaceHeight == 960);
    CHECK(glesResized.resizeCount == 1 && glesResized.resumeCount == 1);
    CHECK(app.Viewport().y > 0 && !app.Touch(Pointer::Down, 5, 5, 5));
    CHECK(app.Touch(Pointer::Down, 5, 432, 480));
    CHECK(app.Frame(10000000000) && app.Frame(10016666667));
    CHECK(app.Probe().moveX > 0);
    const auto cancelsBeforeDoubleBg = app.InputStatus().pressCancelCount;
    app.WindowFocus(false);
    CHECK(app.Pause() && !app.Pause());
    app.LoseSurface();
    CHECK(app.InputStatus().pressCancelCount == cancelsBeforeDoubleBg + 1);
    CHECK(!app.Running() && !app.Touch(Pointer::Up, 5, 0, 0));
    const auto glesLost = app.Gles3Status();
    CHECK(glesLost.surfaceSuspended && glesLost.surfaceWidth == 0 && glesLost.surfaceHeight == 0);
    CHECK(glesLost.suspendCount == 2);
    CHECK(app.Stop() && !app.Resume() && app.Start() && app.Resume());
    app.WindowFocus(true);
    CHECK(app.SetSurface(960, 576, 3));
    const auto glesReattached = app.Gles3Status();
    CHECK(!glesReattached.surfaceSuspended && glesReattached.surfaceWidth == 960 && glesReattached.surfaceHeight == 576);
    CHECK(glesReattached.resumeCount == 2);
    const auto staleBefore = app.InputStatus().rejectedStaleTouchCount;
    CHECK(!app.Touch(Pointer::Up, 5, 432, 480));
    CHECK(app.InputStatus().rejectedStaleTouchCount == staleBefore + 1);
    CHECK(app.InputStatus().postResumeTouchDownCount == 0);
    CHECK(app.Frame(20000000000) && app.Frame(20016666667));
    CHECK(app.Probe().moveX == 0 && app.Probe().tick == 6);
    CHECK(app.Touch(Pointer::Down, 6, 600, 288) && app.Touch(Pointer::Up, 6, 600, 288));
    CHECK(app.InputStatus().postResumeTouchDownCount == 1);
    CHECK(app.Key('A', true));
    CHECK(app.Pause() && !app.Pause() && !app.Running() && !app.Key('A', false));
    CHECK(app.Stop() && !app.Resume() && app.Start() && app.Resume());
    CHECK(app.Running());
    CHECK(app.Frame(30000000000) && app.Frame(30016666667));
    CHECK(app.Probe().moveX == 0 && app.Probe().tick == 7);
    CHECK(app.Frame(30216666667) && app.Probe().tick == 15);
    CHECK(app.Frame(30216666667) && app.Probe().tick == 19);
    app.Destroy();
    CHECK(!app.Resume() && !app.SetSurface(960, 576, 3) && !app.Frame(30216666667));
    CHECK(app.Gles3() == nullptr && !app.Gles3Status().initialized);
}

void Replay(AllocatorContext allocator, bool late) {
    AndroidShell app(allocator);
    Open(app);
    for (unsigned round = 1; round <= 2; ++round) {
        if (round == 2) {
            CHECK(app.Restart());
        }
        uint64_t origin = uint64_t(round) * 10000000000;
        CHECK(app.Frame(origin));
        for (unsigned tick = 1; tick <= 70; ++tick) {
            const unsigned down = late ? 11 : 10;
            if (tick == down || tick == 12) {
                CHECK(app.Key('D', tick == down));
            }
            if (tick == 61) {
                CHECK(app.Pause());
                for (unsigned i = 0; i < 120; ++i) {
                    CHECK(!app.Frame(origin + 1000000000 + i));
                }
                CHECK(app.Resume());
                origin += 5000000000;
                CHECK(app.Frame(origin + 1000000000));
                CHECK(app.Key(round == 1 ? 'D' : 'S', true));
            }
            CHECK(app.Frame(origin + (uint64_t(tick) * 1000000000 + 59) / 60));
            const auto& sample = app.Probe();
            CHECK(sample.tick == tick && app.Instances().Size() == 26);
            CHECK(app.Instances()[25].x == sample.x && app.Instances()[25].y == sample.y);
            CHECK(app.Instances()[1].sx > 0 && app.Instances()[1].sy > 0);
            printf("T %u %u %d %d %u %u\n", round, tick, int(sample.x), int(sample.y),
                   unsigned(sample.motionSteps), unsigned(sample.phase));
        }
        CHECK(app.Probe().resets == round - 1);
    }
    CHECK(app.Restart() && app.Probe().resets == 2 && app.Probe().tick == 0);
    CHECK(app.Probe().x == 160 && app.Probe().y == 96 && app.Probe().motionSteps == 0);
    app.Destroy();
}

void Round7ShellAndSurfaceHardening(HeapAllocator& heap) {
    // 1. Resources::Read boundary guards (null callback, null/empty buffer, bare prefix, oversized read return).
    {
        uint8_t buf[64]{};
        Resources nullReader{nullptr, nullptr};
        CHECK(nullReader.Read(heap.Context(), "res://probe.txt", {buf, sizeof(buf)}).Code() ==
              ErrorCode::InvalidArgument);
        const Resources memory = Resources::Embedded();
        CHECK(memory.Read(heap.Context(), "res://probe.txt", {nullptr, 16}).Code() == ErrorCode::InvalidArgument);
        CHECK(memory.Read(heap.Context(), "res://probe.txt", {buf, 0}).Code() == ErrorCode::InvalidArgument);
        CHECK(memory.Read(heap.Context(), "res://", {buf, sizeof(buf)}).Code() == ErrorCode::InvalidArgument);
        Resources oversizedReturn{nullptr, [](void*, const char*, Span<uint8_t> out) -> Result<size_t> {
                                      return out.Size() + 1u;
                                  }};
        CHECK(oversizedReturn.Read(heap.Context(), "res://probe.txt", {buf, 16}).Code() ==
              ErrorCode::BufferTooSmall);
    }

    // 2. Invalid AllocatorContext rejected in AndroidShell::Create.
    {
        AndroidShell badShell(AllocatorContext{});
        const auto cr = badShell.Create();
        CHECK(!cr && cr.Code() == ErrorCode::InvalidArgument);
        CHECK(badShell.State() == Phase::New && !badShell.Running());
    }

    // 3. Round 7 SetSurface bounds (0, > kMaxSurfaceDimension, NaN/Inf/out-of-range density, collapsed logical size),
    // Touch bounds (invalid Pointer enum, negative id, NaN/Inf coords, OutsideViewport move),
    // Frame uint64 overflow guard, and WindowFocus after Destroy.
    {
        AndroidShell app(heap.Context());
        Open(app);

        CHECK(!app.SetSurface(0, 576, 3.0f));
        CHECK(!app.SetSurface(960, 0, 3.0f));
        CHECK(!app.SetSurface(AndroidShell::kMaxSurfaceDimension + 1u, 576, 3.0f));
        CHECK(!app.SetSurface(960, AndroidShell::kMaxSurfaceDimension + 1u, 3.0f));
        CHECK(!app.SetSurface(960, 576, AndroidShell::kMinSurfaceDensity - 0.01f));
        CHECK(!app.SetSurface(960, 576, AndroidShell::kMaxSurfaceDensity + 0.01f));
        CHECK(!app.SetSurface(960, 576, -1.0f));
        CHECK(!app.SetSurface(960, 576, NAN));
        CHECK(!app.SetSurface(960, 576, INFINITY));
        CHECK(!app.SetSurface(960, 576, -INFINITY));
        // 1px / 16.0f + 0.5f truncates to logical 0 -> rejected.
        CHECK(!app.SetSurface(1, 576, 16.0f));
        CHECK(!app.SetSurface(960, 1, 16.0f));
        // Existing valid surface remains intact after all rejected SetSurface calls.
        CHECK(app.Running());
        CHECK(app.Gles3Status().surfaceWidth == 960 && app.Gles3Status().surfaceHeight == 576);

        // Invalid Pointer enum fails closed without bumping stale touch counter.
        const auto stale0 = app.InputStatus().rejectedStaleTouchCount;
        CHECK(!app.Touch(static_cast<Pointer>(99), 1, 100.0f, 100.0f));
        CHECK(app.InputStatus().rejectedStaleTouchCount == stale0);
        // Negative pointer ID & non-finite coordinates rejected.
        CHECK(!app.Touch(Pointer::Down, -1, 480.0f, 288.0f));
        CHECK(!app.Touch(Pointer::Down, 1, NAN, 288.0f));
        CHECK(!app.Touch(Pointer::Down, 1, 480.0f, INFINITY));
        CHECK(!app.Touch(Pointer::Down, 1, -INFINITY, 288.0f));

        // Capture a touch, verify Move with NaN/Inf fails, then rotate surface and verify
        // captured gesture is cancelled cleanly (pressCancelCount increments).
        CHECK(app.Touch(Pointer::Down, 7, 600.0f, 288.0f));
        CHECK(!app.Touch(Pointer::Move, 7, NAN, 288.0f));
        CHECK(!app.Touch(Pointer::Move, 7, 600.0f, INFINITY));
        const auto cancelsBeforeRot = app.InputStatus().pressCancelCount;
        CHECK(app.SetSurface(576, 960, 3.0f));
        CHECK(app.InputStatus().pressCancelCount == cancelsBeforeRot + 1u);
        // After rotation, stale Move/Up for pointer 7 is rejected.
        CHECK(!app.Touch(Pointer::Move, 7, 288.0f, 480.0f));
        // Capture new pointer in letterboxed portrait viewport, move into letterbox margin -> OutsideViewport returns true.
        CHECK(app.Touch(Pointer::Down, 8, 432.0f, 480.0f));
        CHECK(app.Touch(Pointer::Move, 8, 5.0f, 5.0f));
        CHECK(app.Frame(1000000000ull) && app.Frame(1016666667ull));
        CHECK(app.Probe().moveX == 0 && app.Probe().moveY == 0 && app.Probe().pressed);
        CHECK(app.Touch(Pointer::Up, 8, 432.0f, 480.0f));

        // Frame uint64 elapsed*60 overflow guard fails closed without corrupting clock or ticks.
        const uint64_t tickBeforeOverflow = app.Probe().tick;
        CHECK(!app.Frame(UINT64_MAX));
        CHECK(app.Probe().tick == tickBeforeOverflow);
        // Subsequent normal monotonic frame still succeeds.
        CHECK(app.Frame(1033333334ull) && app.Probe().tick == tickBeforeOverflow + 1u);

        // Destroy + WindowFocus(true) must never resurrect running state.
        app.Destroy();
        app.WindowFocus(true);
        CHECK(app.State() == Phase::Destroyed && !app.Running());
        CHECK(!app.Restart() && !app.Key('D', true) && !app.Touch(Pointer::Down, 9, 100.0f, 100.0f));
    }
}

void Round8HapticsAndDisplayMetricsHardening() {
    using namespace nova::pal;

    // 1. Round 8 PalHapticsController re-entrancy during hot-swap & disconnect + clamping/zero-duration order.
    struct ReentrantHapticsSink final : public IHapticsSink {
        PalHapticsController* ctrl = nullptr;
        uint32_t writes = 0u;
        uint32_t lastSlot = 0u;
        uint64_t lastGen = 0u;
        HapticsMotorState lastMotors{};
        bool attemptHotSwapReentry = false;
        bool attemptDisconnectReentry = false;
        bool reentryObservedNewSlot = false;
        bool reentryOldGenRejected = false;
        bool reentryDisconnectIdempotent = false;

        void ApplyMotorState(uint32_t slotIndex, uint64_t deviceGeneration, HapticsMotorState motors) override {
            ++writes;
            lastSlot = slotIndex;
            lastGen = deviceGeneration;
            lastMotors = motors;
            if (attemptHotSwapReentry && ctrl != nullptr) {
                attemptHotSwapReentry = false;
                const GamepadSlotState* s = ctrl->Slot(slotIndex);
                reentryObservedNewSlot =
                    (s != nullptr && s->connected && s->hostDeviceId == 200u && s->deviceGeneration == deviceGeneration + 2u);
                HapticsPulseRequest staleReq{};
                staleReq.slotIndex = slotIndex;
                staleReq.lowFreqMotor = 0.5f;
                staleReq.durationMs = 100u;
                staleReq.expectedGeneration = deviceGeneration;
                const auto staleRes = ctrl->RequestPulse(staleReq);
                reentryOldGenRejected = (!staleRes && staleRes.Code() == ErrorCode::StaleLease);
            }
            if (attemptDisconnectReentry && ctrl != nullptr) {
                attemptDisconnectReentry = false;
                const GamepadSlotState* s = ctrl->Slot(slotIndex);
                const uint64_t expectedNextGen = deviceGeneration + 1u;
                const auto dupDisc = ctrl->DisconnectGamepad(slotIndex);
                reentryDisconnectIdempotent =
                    (s != nullptr && !s->connected && s->deviceGeneration == expectedNextGen &&
                     dupDisc && dupDisc.Value() == expectedNextGen);
            }
        }
    };

    ReentrantHapticsSink sink;
    PalHapticsController haptics(&sink);
    sink.ctrl = &haptics;

    // Invalid slot / NaN / Inf / negative motor / disconnected / unsupported fail-closed.
    CHECK(!haptics.ConnectGamepad(kMaxGamepadSlots, 1u, true));
    CHECK(!haptics.DisconnectGamepad(kMaxGamepadSlots));
    CHECK(!haptics.RequestPulse({kMaxGamepadSlots, 0.5f, 0.5f, 100u, 0u}));
    CHECK(!haptics.RequestPulse({0u, NAN, 0.5f, 100u, 0u}));
    CHECK(!haptics.RequestPulse({0u, 0.5f, INFINITY, 100u, 0u}));
    CHECK(!haptics.RequestPulse({0u, -0.1f, 0.0f, 100u, 0u}));
    CHECK(haptics.RequestPulse({0u, 0.5f, 0.5f, 100u, 0u}).Code() == ErrorCode::InvalidState);

    // Unsupported haptics slot rejects pulse cleanly.
    const auto unsupGen = haptics.ConnectGamepad(1u, 10u, false);
    CHECK(unsupGen && unsupGen.Value() == 1u);
    CHECK(haptics.RequestPulse({1u, 0.5f, 0.5f, 100u, unsupGen.Value()}).Code() == ErrorCode::UnsupportedPlatform);

    // Connect slot 0, verify clamping & Round 8 zero-duration / zero-motor non-clamping cancellation order.
    const auto g1 = haptics.ConnectGamepad(0u, 100u, true);
    CHECK(g1 && g1.Value() == 1u && haptics.ConnectedCount() == 2u);
    CHECK(haptics.RequestPulse({0u, 2.5f, 1.5f, 9999u, g1.Value()}));
    CHECK(haptics.Metrics().pulsesClamped == 1u && haptics.Metrics().pulsesAccepted == 1u);
    CHECK(haptics.CurrentMotors(0u).lowFreqMotor == 1.0f && haptics.CurrentMotors(0u).highFreqMotor == 1.0f);
    CHECK(haptics.Slot(0u)->activeDurationMs == kMaxHapticsDurationMs);

    // Zero duration with >1.0 motors cancels active rumble WITHOUT incrementing pulsesClamped.
    CHECK(haptics.RequestPulse({0u, 3.0f, 4.0f, 0u, g1.Value()}));
    CHECK(haptics.Metrics().pulsesClamped == 1u && haptics.ActiveRumbleCount() == 0u);
    CHECK(sink.lastMotors == HapticsMotorState{});

    // Zero motors with >kMaxHapticsDurationMs cancels active rumble WITHOUT incrementing pulsesClamped.
    CHECK(haptics.RequestPulse({0u, 0.4f, 0.2f, 500u, g1.Value()}));
    CHECK(haptics.RequestPulse({0u, -0.0f, 0.0f, 99999u, g1.Value()}));
    CHECK(haptics.Metrics().pulsesClamped == 1u && haptics.ActiveRumbleCount() == 0u);

    // Re-entrant hot-swap on occupied slot 0: state updates BEFORE sink zero-write for old generation.
    CHECK(haptics.RequestPulse({0u, 0.6f, 0.3f, 500u, g1.Value()}));
    sink.attemptHotSwapReentry = true;
    const auto g2 = haptics.ConnectGamepad(0u, 200u, true);
    CHECK(g2 && g2.Value() == g1.Value() + 2u);
    CHECK(sink.reentryObservedNewSlot && sink.reentryOldGenRejected);
    CHECK(sink.lastGen == g1.Value() && sink.lastMotors == HapticsMotorState{});
    CHECK(haptics.ActiveRumbleCount() == 0u);

    // Re-entrant disconnect on slot 0: slot already disconnected & generation bumped before sink callback.
    CHECK(haptics.RequestPulse({0u, 0.7f, 0.7f, 400u, g2.Value()}));
    sink.attemptDisconnectReentry = true;
    const auto g3 = haptics.DisconnectGamepad(0u);
    CHECK(g3 && g3.Value() == g2.Value() + 1u);
    CHECK(sink.reentryDisconnectIdempotent);
    CHECK(!haptics.Slot(0u)->connected && haptics.ActiveRumbleCount() == 0u);

    // Tick bounds & expiration + SyncHapticsWithLifecycle mute/unmute contract.
    const auto g4 = haptics.ConnectGamepad(0u, 300u, true);
    CHECK(g4.IsOk());
    CHECK(!haptics.Tick(-0.01) && !haptics.Tick(NAN) && !haptics.Tick(INFINITY));
    CHECK(haptics.RequestPulse({0u, 0.5f, 0.5f, 200u, g4.Value()}));
    CHECK(haptics.Tick(0.1) && haptics.ActiveRumbleCount() == 1u);
    CHECK(haptics.Tick(1e6) && haptics.ActiveRumbleCount() == 0u && haptics.Metrics().pulsesExpired == 1u);

    CHECK(!haptics.SetMuteReason(HapticsMuteReason::None, true));
    CHECK(!haptics.SetMuteReason(static_cast<HapticsMuteReason>(1u << 16u), true));
    LifecycleCoordinator lifecycle;
    CHECK(haptics.RequestPulse({0u, 0.8f, 0.8f, 1000u, g4.Value()}));
    (void)lifecycle.SetReason(SuspendReason::SurfaceLost, true);
    SyncHapticsWithLifecycle(haptics, lifecycle);
    CHECK(haptics.IsMuted() && haptics.HasMuteReason(HapticsMuteReason::Background) && haptics.ActiveRumbleCount() == 0u);
    CHECK(haptics.RequestPulse({0u, 0.5f, 0.5f, 100u, g4.Value()}).Code() == ErrorCode::InvalidState);
    (void)lifecycle.SetReason(SuspendReason::SurfaceLost, false);
    SyncHapticsWithLifecycle(haptics, lifecycle);
    CHECK(!haptics.IsMuted() && haptics.RequestPulse({0u, 0.5f, 0.5f, 100u, g4.Value()}).IsOk());
    haptics.CancelAll();

    // 2. Round 8 ValidateDisplayMetrics physical consistency, subnormal dpiScale, collapse < 1px, and overflow.
    {
        DisplayMetricsSnapshot valid{};
        valid.logicalWidth = 360u;
        valid.logicalHeight = 800u;
        valid.dpiScale = 2.625f;
        valid.orientation = DisplayOrientation::Portrait;
        const auto derived = ValidateDisplayMetrics(valid);
        CHECK(derived && derived.Value().physicalWidth == 945u && derived.Value().physicalHeight == 2100u);

        // Matching explicit physical dimensions accepted.
        DisplayMetricsSnapshot consistent = valid;
        consistent.physicalWidth = 945u;
        consistent.physicalHeight = 2100u;
        CHECK(ValidateDisplayMetrics(consistent).IsOk());

        // Inconsistent explicit physical dimensions rejected (Round 8).
        DisplayMetricsSnapshot mismatch = valid;
        mismatch.physicalWidth = 360u;
        mismatch.physicalHeight = 800u;
        CHECK(ValidateDisplayMetrics(mismatch).Code() == ErrorCode::InvalidArgument);

        // Subnormal dpiScale whose reciprocal overflows to Inf rejected (Round 8).
        DisplayMetricsSnapshot subnormal = valid;
        subnormal.dpiScale = 1e-40f;
        CHECK(ValidateDisplayMetrics(subnormal).Code() == ErrorCode::InvalidArgument);

        // Scaled physical dimensions collapsing below 1 pixel rejected (Round 8).
        DisplayMetricsSnapshot collapsed{};
        collapsed.logicalWidth = 1u;
        collapsed.logicalHeight = 1u;
        collapsed.dpiScale = 0.1f;
        CHECK(ValidateDisplayMetrics(collapsed).Code() == ErrorCode::InvalidArgument);

        // Physical dimension overflow rejected.
        DisplayMetricsSnapshot overflow{};
        overflow.logicalWidth = UINT32_MAX;
        overflow.logicalHeight = 100u;
        overflow.dpiScale = 2.0f;
        CHECK(ValidateDisplayMetrics(overflow).Code() == ErrorCode::Overflow);

        // Transaction stage/commit/rollback preserves monotonic generation and rejects invalid candidates.
        DisplayMetricsTransaction tx;
        CHECK(!tx.StageDisplayMetrics(mismatch));
        CHECK(tx.Stats().rejectedInvalidCount == 1u && !tx.HasStagedDisplayMetrics());
        CHECK(tx.StageDisplayMetrics(consistent).IsOk());
        CHECK(tx.RollbackDisplayMetrics() && tx.MetricsGeneration() == 0u && !tx.HasCommittedDisplayMetrics());
        CHECK(tx.StageDisplayMetrics(consistent).IsOk());
        const auto committed = tx.CommitDisplayMetrics();
        CHECK(committed && committed.Value().metricsGeneration == 1u && tx.MetricsGeneration() == 1u);
    }
}
} // namespace

int main(int argc, char** argv) {
    const bool late = argc == 2 && strcmp(argv[1], "late") == 0;
    CHECK(argc == 1 || late);
    HeapAllocator heap;
    Files(heap.Context());
    Lifecycle(heap);
    Round7ShellAndSurfaceHardening(heap);
    Round8HapticsAndDisplayMetricsHardening();
    Replay(heap.Context(), late);
    CHECK(heap.ActiveCount() == 0 && heap.ActiveBytes() == 0);
    CHECK(heap.InvalidDeallocationCount() == 0 && heap.CrossContextDeallocationCount() == 0);
    printf("ANDROID_HOST PASS checks=%u ticks=140 leaks=0\n", checks);
    return 0;
}
