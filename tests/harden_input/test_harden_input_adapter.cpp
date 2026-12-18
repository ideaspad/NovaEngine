#include "input_system_2d.hpp"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

namespace {

using namespace nova;
using namespace nova::input;
using namespace nova::runtime2d;

uint64_t g_checks = 0;

void CheckImpl(bool condition, const char* expr, int line) {
    ++g_checks;
    if (!condition) {
        fprintf(stderr, "ADAPTER FAIL line %d: %s\n", line, expr);
        exit(1);
    }
}

#define R2D_IN_CHECK(x) CheckImpl(static_cast<bool>(x), #x, __LINE__)

camera::ScreenAdapter MakeScreen(uint64_t revision = 1u) {
    camera::ScreenAdapter screen;
    camera::ScreenAdapterConfig cfg{};
    cfg.designWidth = 400.0f;
    cfg.designHeight = 300.0f;
    cfg.scaleMode = camera::ScaleMode::Letterbox;
    R2D_IN_CHECK(screen.Configure(cfg).IsOk());
    camera::SurfaceMetrics m{};
    m.logicalWidth = 1000u;
    m.logicalHeight = 600u;
    m.rawDpr = 2.0f;
    m.revision = revision;
    R2D_IN_CHECK(screen.CommitMetrics(m).IsOk());
    return screen;
}

struct AdapterUiSink {
    uint64_t buttonId = 0xD00D0001ULL;
    uint32_t commandId = 8801u;
    uint32_t clicks = 0u;
    uint32_t cancels = 0u;
    uint32_t hits = 0u;

    static uint64_t Hit(void* ctx, Vec2 pos) {
        auto& s = *static_cast<AdapterUiSink*>(ctx);
        ++s.hits;
        return Rect2{{10.0f, 10.0f}, {80.0f, 60.0f}}.HasPoint(pos) ? s.buttonId : 0u;
    }

    static void OnPtr(void* ctx, const PointerEvent& ev) {
        auto& s = *static_cast<AdapterUiSink*>(ctx);
        if (ev.kind == EventKind::Cancel) {
            ++s.cancels;
        } else if (ev.kind == EventKind::Up && ev.target != 0u && ev.clickEligible) {
            ++s.clicks;
        }
    }

    static bool EmitUi(void* ctx, const PointerEvent& ev, UiCommandRecord& out) {
        auto& s = *static_cast<AdapterUiSink*>(ctx);
        if (ev.kind == EventKind::Up && ev.target == s.buttonId && ev.clickEligible) {
            out.target = ev.target;
            out.commandId = s.commandId;
            return true;
        }
        return false;
    }

    RouteHooks Hooks() { return {this, Hit, OnPtr, nullptr, EmitUi}; }
};

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
uint64_t TestMappingPolicies(AllocatorContext alloc) {
    uint64_t hash = UINT64_C(0xAD000001);

    const ActionDef customActs[2] = {
        {0x501u, ActionValueType::Button, AggregateMode::MaxMagnitude, 2u},
        {0x502u, ActionValueType::Button, AggregateMode::MaxMagnitude, 0u},
    };
    const InputBinding customBinds[2] = {
        {701u, 0x501u, DeviceKind::Keyboard, 'F'},
        {702u, 0x502u, DeviceKind::Keyboard, 'M'},
    };
    const InputBinding conflictingBinds[2] = {
        {701u, 0x501u, DeviceKind::Keyboard, 'F'},
        {702u, 0x502u, DeviceKind::Keyboard, 'F'},
    };

    // 1. Half-specified custom mapping (only actions OR only bindings) MUST be rejected in ALL modes!
    {
        InputSystem2D sys;
        InputSystemConfig cfg{};
        cfg.allocator = alloc;
        cfg.mappingPolicy = InputMappingPolicy::LegacyDefaultFallback;
        cfg.customActions = {customActs, 2};
        R2D_IN_CHECK(sys.Initialize(cfg).Code() == ErrorCode::InvalidArgument);
        R2D_IN_CHECK(!sys.IsInitialized() && sys.LastError().code == ErrorCode::InvalidArgument);

        cfg.customActions = {};
        cfg.customBindings = {customBinds, 2};
        R2D_IN_CHECK(sys.Initialize(cfg).Code() == ErrorCode::InvalidArgument);
        R2D_IN_CHECK(!sys.IsInitialized());

        // Conflicting bindings reject whole table!
        cfg.customActions = {customActs, 2};
        cfg.customBindings = {conflictingBinds, 2};
        R2D_IN_CHECK(sys.Initialize(cfg).Code() == ErrorCode::AlreadyExists);
        R2D_IN_CHECK(!sys.IsInitialized());
    }

    // 2. ExplicitRequired rejects empty spans, accepts valid typed spans, never auto-fills defaults!
    {
        InputSystem2D sys;
        InputSystemConfig cfg{};
        cfg.allocator = alloc;
        cfg.mappingPolicy = InputMappingPolicy::ExplicitRequired;
        R2D_IN_CHECK(sys.Initialize(cfg).Code() == ErrorCode::InvalidArgument);
        R2D_IN_CHECK(!sys.IsInitialized());

        cfg.customActions = {customActs, 2};
        cfg.customBindings = {customBinds, 2};
        R2D_IN_CHECK(sys.Initialize(cfg).IsOk());
        R2D_IN_CHECK(sys.Map().Actions().Size() == 2u && sys.Map().Bindings().Size() == 2u);
        R2D_IN_CHECK(sys.FeedKey('F', true, false, 100u).IsOk());
        auto stepped = sys.PumpAndStep(1u);
        R2D_IN_CHECK(stepped.IsOk() && stepped.Value()->Find(0x501u)->justPressed);
        R2D_IN_CHECK(stepped.Value()->Find(kActionMove) == nullptr);
        hash = Mix64(hash ^ stepped.Value()->Find(0x501u)->action);
        sys.Shutdown();
        R2D_IN_CHECK(!sys.IsInitialized());
    }

    // 3. ExplicitNoBindings rejects non-empty spans, accepts empty spans & preserves generic UI routing!
    {
        InputSystem2D sys;
        InputSystemConfig cfg{};
        cfg.allocator = alloc;
        cfg.mappingPolicy = InputMappingPolicy::ExplicitNoBindings;
        cfg.customActions = {customActs, 2};
        cfg.customBindings = {customBinds, 2};
        R2D_IN_CHECK(sys.Initialize(cfg).Code() == ErrorCode::InvalidArgument);

        cfg.customActions = {};
        cfg.customBindings = {};
        R2D_IN_CHECK(sys.Initialize(cfg).IsOk());
        AdapterUiSink ui{};
        R2D_IN_CHECK(sys.SetRouteHooks(ui.Hooks()).IsOk());
        R2D_IN_CHECK(sys.SetSurface(MakeScreen(1u)).IsOk());
        R2D_IN_CHECK(sys.Map().IsExplicitEmpty() && sys.Map().Actions().IsEmpty());

        R2D_IN_CHECK(sys.FeedPointerButton(MouseLeft, true, 160.0f, 60.0f, 1u, 10u).IsOk());
        R2D_IN_CHECK(sys.FeedPointerButton(MouseLeft, false, 160.0f, 60.0f, 1u, 20u).IsOk());
        auto stepped = sys.BeginStep(1u);
        R2D_IN_CHECK(stepped.IsOk() && stepped.Value()->Actions().IsEmpty() && stepped.Value()->Edges().IsEmpty());
        UiCommandRecord cmd{};
        R2D_IN_CHECK(sys.ConsumeNextUiCommand(cmd) && cmd.commandId == ui.commandId);
        R2D_IN_CHECK(sys.CommitStep(1u).IsOk());
        R2D_IN_CHECK(ui.clicks == 1u);
        hash = Mix64(hash ^ cmd.commandId);
        // Re-initialize after Shutdown must succeed cleanly (0 leaks).
        sys.Shutdown();
        R2D_IN_CHECK(sys.Initialize(cfg).IsOk());
        sys.Shutdown();
    }
    return hash;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
uint64_t TestHiLoRollbackErrorsAndDevices(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    uint64_t hash = UINT64_C(0xAD000002);

    // 1. Hi/Lo 64-bit hostUs crossing 2^32 + observable clock rollback + transactional Begin/Rollback/Retry/Commit.
    {
        AdapterUiSink ui{};
        InputSystem2D sys;
        InputSystemConfig cfg{};
        cfg.allocator = alloc;
        cfg.scope = {11u, 22u, 0u};
        cfg.queueCapacity = 64u;
        cfg.mappingPolicy = InputMappingPolicy::LegacyDefaultFallback;
        R2D_IN_CHECK(sys.Initialize(cfg).IsOk());
        R2D_IN_CHECK(sys.SetRouteHooks(ui.Hooks()).IsOk());
        R2D_IN_CHECK(sys.SetSurface(MakeScreen(1u)).IsOk());

        // Cross 2^32 boundary using HiLo APIs -> clockResets MUST remain 0!
        R2D_IN_CHECK(sys.FeedKeyHiLo(KeySpace, true, false, 0u, 0xFFFFFFF0u).IsOk());
        R2D_IN_CHECK(sys.FeedPointerButtonHiLo(MouseLeft, true, 160.0f, 60.0f, 1u, 0u, 0xFFFFFFFFu).IsOk());
        R2D_IN_CHECK(sys.FeedPointerButtonHiLo(MouseLeft, false, 160.0f, 60.0f, 1u, 1u, 0x00000010u).IsOk());
        R2D_IN_CHECK(sys.Stats().clockResets == 0u);

        // BeginStep(1) -> consume buffer + UI command -> RollbackStep(1) -> Retry BeginStep(1) -> CommitStep(1).
        auto cand1 = sys.BeginStep(1u);
        R2D_IN_CHECK(cand1.IsOk() && sys.StepPhase() == StepPhase::CandidateOpen);
        const SimulationInput sim1 = sys.BuildSimulationInput(1u, 1.0f / 60.0f, false);
        R2D_IN_CHECK(sim1.jumpJustPressed && sim1.jumpBuffered);
        R2D_IN_CHECK(sys.ConsumeBuffered(kActionJump) && !sys.ConsumeBuffered(kActionJump));
        UiCommandRecord cmd{};
        R2D_IN_CHECK(sys.ConsumeNextUiCommand(cmd) && cmd.commandId == ui.commandId);
        const uint32_t hitsBeforeRetry = ui.hits;

        R2D_IN_CHECK(sys.RollbackStep(1u).IsOk() && sys.StepPhase() == StepPhase::RollbackPendingRetry);
        R2D_IN_CHECK(sys.LastFrame() == nullptr);

        auto retry1 = sys.BeginStep(1u);
        R2D_IN_CHECK(retry1.IsOk() && ui.hits == hitsBeforeRetry);
        R2D_IN_CHECK(sys.ConsumeBuffered(kActionJump) && !sys.ConsumeBuffered(kActionJump));
        R2D_IN_CHECK(sys.ConsumeNextUiCommand(cmd) && cmd.commandId == ui.commandId);
        auto pub1 = sys.CommitStep(1u);
        R2D_IN_CHECK(pub1.IsOk() && pub1.Value()->Tick() == 1u);

        // Real clock rollback MUST be forwarded to RawQueue and observed in Stats().clockResets!
        R2D_IN_CHECK(sys.FeedKeyHiLo(KeySpace, false, false, 0u, 0x00000100u).IsOk());
        R2D_IN_CHECK(sys.Stats().clockResets == 1u);
        R2D_IN_CHECK(sys.PumpAndStep(2u).IsOk());

        // Touch, Gamepad, CancelTarget, OnHostSuspend with release latch, and steady-state 0 allocations!
        const uint64_t allocsBefore = heap.TotalAllocationCount();
        const uint64_t deallocsBefore = heap.TotalDeallocationCount();
        auto padRes = sys.ConnectGamepad(InputSystem2D::CombineHostUs(1u, 0x00000200u));
        R2D_IN_CHECK(padRes.IsOk());
        R2D_IN_CHECK(sys.FeedTouchHiLo(EventKind::Down, 160.0f, 60.0f, 77u, 1u, 0x00000300u).IsOk());
        R2D_IN_CHECK(sys.PumpOnly().IsOk());
        R2D_IN_CHECK(sys.CancelTarget(ui.buttonId).IsOk() && ui.cancels == 1u);
        R2D_IN_CHECK(sys.FeedKeyHiLo(KeyD, true, false, 1u, 0x00000400u).IsOk());
        R2D_IN_CHECK(sys.PumpAndStep(3u).IsOk());
        R2D_IN_CHECK(sys.OnHostSuspendHiLo(1u, 0x00000500u, true).IsOk());
        auto afterSuspend = sys.PumpAndStep(4u);
        R2D_IN_CHECK(afterSuspend.IsOk() && !sys.AnyActionHeld());
        R2D_IN_CHECK(sys.DisconnectGamepad(padRes.Value(), InputSystem2D::CombineHostUs(1u, 0x00000600u)).IsOk());
        R2D_IN_CHECK(heap.TotalAllocationCount() == allocsBefore && heap.TotalDeallocationCount() == deallocsBefore);
        hash = Mix64(hash ^ sys.Stats().clockResets ^ ui.cancels);
        sys.Shutdown();
    }

    // 2. PumpAndStep error propagation (never swallows errors!).
    {
        InputSystem2D sys;
        R2D_IN_CHECK(sys.PumpAndStep(1u).Code() == ErrorCode::InvalidState);
        R2D_IN_CHECK(sys.LastError().code == ErrorCode::InvalidState);

        InputSystemConfig cfg{};
        cfg.allocator = alloc;
        cfg.queueCapacity = 2u;
        R2D_IN_CHECK(sys.Initialize(cfg).IsOk());
        R2D_IN_CHECK(sys.FeedKey(KeyD, true, false, 10u).IsOk());
        R2D_IN_CHECK(sys.FeedKey(KeyA, true, false, 11u).IsOk());
        R2D_IN_CHECK(sys.FeedKey(KeyW, true, false, 12u).Code() == ErrorCode::OutOfCapacity);
        R2D_IN_CHECK(sys.LastError().code == ErrorCode::OutOfCapacity);
        R2D_IN_CHECK(sys.Stats().dropped == 3u && sys.Stats().resyncs == 1u);
        sys.Shutdown();
    }
    return hash;
}

void TestScriptInputSnapshot(AllocatorContext alloc) {
    AdapterUiSink ui{};
    InputSystem2D sys;
    InputSystemConfig config{};
    config.allocator = alloc;
    config.mappingPolicy = InputMappingPolicy::ExplicitNoBindings;
    config.routeHooks = ui.Hooks();
    R2D_IN_CHECK(sys.Initialize(config));
    R2D_IN_CHECK(sys.SetSurface(MakeScreen()));
    R2D_IN_CHECK(sys.FeedPointerButton(MouseLeft, true, 500, 300));
    R2D_IN_CHECK(sys.FeedPointerButton(MouseRight, true, 500, 300));
    R2D_IN_CHECK(sys.FeedTouch(EventKind::Down, 500, 350, 9));
    R2D_IN_CHECK(sys.FeedTouch(EventKind::Down, 520, 370, 7));
    R2D_IN_CHECK(sys.FeedWheel(10, -20, 600, 300));
    R2D_IN_CHECK(sys.FeedKey(KeyD, true));
    auto frame = sys.BeginStep(1);
    R2D_IN_CHECK(frame && sys.CurrentFrame() == frame.Value());
    R2D_IN_CHECK(sys.PrimaryMouseJustPressed() && sys.SecondaryMouseJustPressed());
    R2D_IN_CHECK(sys.StepWheelDelta().ApproxEquals({10, -20}) && sys.IsKeyCurrentlyHeld(KeyD));
    R2D_IN_CHECK(sys.ActiveTouchCount() == 2 && sys.GetActiveTouch(0).pointerId == 7);
    R2D_IN_CHECK(sys.GetActiveTouch(1).justPressed && sys.GetActiveTouch(1).logicalPos.ApproxEquals({500, 350}));
    R2D_IN_CHECK(sys.LastPointerLogical().ApproxEquals({600, 300}));
    R2D_IN_CHECK(sys.RollbackStep(1));
    R2D_IN_CHECK(sys.FeedKey(KeyD, false));
    R2D_IN_CHECK(sys.FeedPointerCancel(1, 600, 300, 0, false, MouseRight));
    R2D_IN_CHECK(sys.FeedPointerCancel(7, 520, 370, 0, true));
    R2D_IN_CHECK(sys.FeedWheel(0, 30, 160, 60)); // UI consumes the wheel on the next tick.
    R2D_IN_CHECK(sys.BeginStep(1));
    R2D_IN_CHECK(sys.IsKeyCurrentlyHeld(KeyD) && sys.SecondaryMouseJustPressed());
    R2D_IN_CHECK(sys.ActiveTouchCount() == 2 && sys.StepWheelDelta().ApproxEquals({10, -20}));
    R2D_IN_CHECK(sys.CommitStep(1));
    R2D_IN_CHECK(sys.BeginStep(2));
    R2D_IN_CHECK(!sys.IsKeyCurrentlyHeld(KeyD) && !sys.SecondaryMouseDown() && sys.PrimaryMouseDown());
    R2D_IN_CHECK(!sys.PrimaryMouseJustPressed() && !sys.SecondaryMouseJustPressed());
    R2D_IN_CHECK(sys.ActiveTouchCount() == 1 && !sys.GetActiveTouch(0).justPressed);
    R2D_IN_CHECK(sys.StepWheelDelta().ApproxEquals({0, 0}));
    R2D_IN_CHECK(sys.CommitStep(2));
    R2D_IN_CHECK(sys.OnHostSuspend());
    R2D_IN_CHECK(!sys.ActiveTouchCount() && !sys.PrimaryMouseDown());
    R2D_IN_CHECK(sys.FeedKeyWithModifiers(KeyD, true, false, 256).Code() == ErrorCode::InvalidArgument);
    R2D_IN_CHECK(sys.FeedKey(KeyD, true, true));
    R2D_IN_CHECK(sys.FeedTouch(EventKind::TouchMove, 500, 350, 9));
    R2D_IN_CHECK(sys.PumpAndStep(3));
    R2D_IN_CHECK(!sys.IsKeyCurrentlyHeld(KeyD) && !sys.ActiveTouchCount());
    R2D_IN_CHECK(sys.FeedKey(KeyD, true));
    R2D_IN_CHECK(sys.PumpAndStep(5).Code() == ErrorCode::InvalidArgument);
    R2D_IN_CHECK(sys.CurrentFrame()->Tick() == 3 && !sys.IsKeyCurrentlyHeld(KeyD));
    R2D_IN_CHECK(sys.PumpAndStep(4) && sys.IsKeyCurrentlyHeld(KeyD));
}

} // namespace

int main() {
    HeapAllocator heap;
    uint64_t overall = UINT64_C(0x4144415054455231);
    {
        overall = Mix64(overall ^ TestMappingPolicies(heap.Context()));
        overall = Mix64(overall ^ TestHiLoRollbackErrorsAndDevices(heap));
        TestScriptInputSnapshot(heap.Context());
    }
    R2D_IN_CHECK(heap.ActiveBytes() == 0u);
    R2D_IN_CHECK(heap.ActiveCount() == 0u);
    R2D_IN_CHECK(heap.InvalidDeallocationCount() == 0u);
    R2D_IN_CHECK(heap.CrossContextDeallocationCount() == 0u);
    printf("HARDEN_INPUT_ADAPTER_SUMMARY checks=%llu leaks=0 active_bytes=0 hot_allocs=0 overall_hash=%016llx\n",
           static_cast<unsigned long long>(g_checks), static_cast<unsigned long long>(overall));
    return 0;
}
