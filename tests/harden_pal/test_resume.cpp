// C05 + C14. A real InputRouter rejects suspend during an open candidate.
// Exercise both failure and retry, including the first click on the new surface.
#include "host.hpp"
#include "input.hpp"
#include <stdio.h>

namespace {
using namespace nova;
using namespace nova::input;
using pal::SuspendReason;

#define PAL_REQUIRE(condition)                                                                                         \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            fprintf(stderr, "PAL resume failure at %d: %s\n", __LINE__, #condition);                                    \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

struct Bridge final : pal::IInputBridge {
    InputRouter router;
    Result<void> release;
    uint32_t attempts = 0;
    uint32_t clicks = 0;
    uint32_t cancels = 0;

    void ReleaseKeys() override {
        ++attempts;
        release = router.OnHostSuspend(100u + attempts, false);
    }
    static uint64_t Hit(void*, Vec2 position) {
        return Rect2{{0, 0}, {80, 80}}.HasPoint(position) ? 1u : 0u;
    }
    static void Pointer(void* context, const PointerEvent& event) {
        auto& bridge = *static_cast<Bridge*>(context);
        if (event.kind == EventKind::Cancel) {
            ++bridge.cancels;
        } else if (event.kind == EventKind::Up && event.clickEligible && event.target != 0u) {
            ++bridge.clicks;
        }
    }
};

bool CheckResume(AllocatorContext allocator) {
    ActionMap map;
    const ActionDef jump{1u};
    const InputBinding binding{11u, 1u, DeviceKind::Keyboard, 32u};
    PAL_REQUIRE(map.Load(allocator, {&jump, 1}, {&binding, 1}));
    Bridge bridge;
    auto& router = bridge.router;
    RouteHooks hooks{&bridge, Bridge::Hit, Bridge::Pointer};
    PAL_REQUIRE(router.Initialize(allocator, {7, 19, 2}, map, InputSource::Live, 64, hooks));
    camera::ScreenAdapter screen;
    camera::ScreenAdapterConfig config{};
    config.designWidth = 400;
    config.designHeight = 300;
    config.scaleMode = camera::ScaleMode::Letterbox;
    PAL_REQUIRE(screen.Configure(config));
    camera::SurfaceMetrics metrics{};
    metrics.logicalWidth = 400;
    metrics.logicalHeight = 300;
    metrics.rawDpr = 1;
    metrics.revision = 1;
    PAL_REQUIRE(screen.CommitMetrics(metrics) && router.SetSurface(screen));
    const auto mouse = router.Connect(DeviceKind::Mouse, 1);
    PAL_REQUIRE(mouse);
    const auto down = [&](uint64_t us) {
        return router.Collect({mouse.Value(), EventKind::Down, 1, {30, 30}}, us);
    };
    const auto up = [&](uint64_t us) {
        return router.Collect({mouse.Value(), EventKind::Up, 1, {30, 30}}, us);
    };
    PAL_REQUIRE(down(10) && router.Pump() && router.CaptureCount() == 1);
    PAL_REQUIRE(router.BeginStep(1));
    pal::LifecycleCoordinator lifecycle;
    const auto notify = [&](SuspendReason reason, bool active) {
        return lifecycle.SetReason(reason, active, &bridge, &bridge.release);
    };
    PAL_REQUIRE(notify(SuspendReason::Blur, true).becameHostBlocked);
    PAL_REQUIRE(bridge.release.Code() == ErrorCode::InvalidState && lifecycle.InputReleasePending());
    PAL_REQUIRE(!notify(SuspendReason::Hidden, true).becameHostBlocked);
    PAL_REQUIRE(!notify(SuspendReason::Blur, false).becameHostUnblocked);
    PAL_REQUIRE(!notify(SuspendReason::Hidden, false).becameHostUnblocked);
    PAL_REQUIRE(!lifecycle.CanAcceptUiInput() && !lifecycle.CanStepSimulation());
    PAL_REQUIRE(lifecycle.ActiveReasons() == 0 && lifecycle.HostBlocked() && bridge.attempts == 4);
    PAL_REQUIRE(router.RollbackStep(1));
    lifecycle.BeginAwaitingFirstFrame();
    PAL_REQUIRE(notify(SuspendReason::Hidden, false).becameHostUnblocked);
    PAL_REQUIRE(bridge.release && bridge.cancels == 1 && router.CaptureCount() == 0);
    PAL_REQUIRE(!notify(SuspendReason::Hidden, false).shouldReleaseInput && bridge.attempts == 5);
    PAL_REQUIRE(lifecycle.InputReleaseTransitions() == 1 && lifecycle.HostResumeTransitions() == 1);

    lifecycle.BeginAwaitingFirstFrame(1);
    metrics.logicalWidth = 800;
    metrics.logicalHeight = 600;
    ++metrics.revision;
    PAL_REQUIRE(screen.CommitMetrics(metrics) && router.SetSurface(screen));
    const uint64_t surface = lifecycle.OnSurfaceChanged();
    PAL_REQUIRE(!lifecycle.ConfirmFirstFrame(1, 0, surface).becameRunning);
    lifecycle.BeginAwaitingFirstFrame(2);
    lifecycle.InvalidateFirstFrameAttempt();
    PAL_REQUIRE(!lifecycle.ConfirmFirstFrame(2, 0, surface).becameRunning);
    PAL_REQUIRE(!lifecycle.CanAcceptGameplayInput() && !lifecycle.CanAcceptUiInput());
    lifecycle.BeginAwaitingFirstFrame(3);
    PAL_REQUIRE(lifecycle.ConfirmFirstFrame(3, 0, surface).becameRunning);
    PAL_REQUIRE(lifecycle.CanAcceptUiInput() && lifecycle.CanAcceptGameplayInput());
    PAL_REQUIRE(up(200) && router.Pump() && bridge.clicks == 0);
    PAL_REQUIRE(down(201) && up(202) && router.Pump() && bridge.clicks == 1);
    PAL_REQUIRE(router.CaptureCount() == 0 && bridge.cancels == 1);
    return true;
}
} // namespace

int main() {
    nova::HeapAllocator heap;
    if (!CheckResume(heap.Context()) || heap.ActiveCount() != 0 || heap.InvalidDeallocationCount() != 0) {
        return 1;
    }
    puts("PAL_RESUME_PASS failed_cancellations=4 cancellations=1 stale_clicks=0 first_clicks=1");
    return 0;
}
