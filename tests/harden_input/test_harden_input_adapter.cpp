#include "input_system_2d.hpp"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

// Round 10 compile-time zero-STL & zero-platform-header leak guards (ADR-0012).
#if defined(_VECTOR_) || defined(_GLIBCXX_VECTOR) || defined(_LIBCPP_VECTOR) || defined(_STRING_) || \
    defined(_GLIBCXX_STRING) || defined(_LIBCPP_STRING) || defined(_MAP_) || defined(_GLIBCXX_MAP) || \
    defined(_LIBCPP_MAP) || defined(_UNORDERED_MAP_) || defined(_GLIBCXX_UNORDERED_MAP) || \
    defined(_LIBCPP_UNORDERED_MAP) || defined(_ALGORITHM_) || defined(_GLIBCXX_ALGORITHM) || \
    defined(_LIBCPP_ALGORITHM) || defined(_FUNCTIONAL_) || defined(_GLIBCXX_FUNCTIONAL) || \
    defined(_LIBCPP_FUNCTIONAL) || defined(_IOSTREAM_) || defined(_GLIBCXX_IOSTREAM) || defined(_LIBCPP_IOSTREAM)
#error "ADR-0012 violation: competing STL header leaked through input_system_2d.hpp"
#endif

#if defined(_WINDOWS_) || defined(WIN32_LEAN_AND_MEAN) || defined(VK_VERSION_1_0) || defined(__egl_h_) || \
    defined(__gl3_h_) || defined(RMLUI_CORE_CORE_H)
#error "Platform or vendor header leaked through input_system_2d.hpp"
#endif

namespace {

using namespace nova;
using namespace nova::input;
using namespace nova::runtime2d;

// Round 10 header ABI version, layout, ownership, and constexpr validator guards.
template <typename T>
concept CopyConstructible = requires(const T& v) { T(v); };

template <typename T>
concept CopyAssignable = requires(T& a, const T& b) { a = b; };

constexpr bool VerifyCombineSplitHostUs(uint64_t value) noexcept {
    uint32_t hi = 0u;
    uint32_t lo = 0u;
    SplitHostUs(value, hi, lo);
    return InputSystem2D::CombineHostUs(hi, lo) == value && ComposeHostUs(hi, lo) == value;
}

static_assert(kInputHeaderAbiVersion == 1u && kKeyCodesHeaderAbiVersion == 1u && kRawEventsHeaderAbiVersion == 1u,
              "Input header ABI versions must remain aligned");
static_assert(!CopyConstructible<InputSystem2D> && !CopyAssignable<InputSystem2D>,
              "InputSystem2D must remain non-copyable");
static_assert(VerifyCombineSplitHostUs(0u) && VerifyCombineSplitHostUs(1u) &&
                  VerifyCombineSplitHostUs(UINT64_C(0x00000000FFFFFFFF)) &&
                  VerifyCombineSplitHostUs(UINT64_C(0x0000000100000000)) &&
                  VerifyCombineSplitHostUs(UINT64_C(0x123456789ABCDEF0)) && VerifyCombineSplitHostUs(UINT64_MAX),
              "InputSystem2D::CombineHostUs must match ComposeHostUs/SplitHostUs across full 64-bit range");
static_assert(sizeof(DeviceId) == 8u && sizeof(InputScope) == 24u && sizeof(RouteStamp) == 56u &&
                  sizeof(HostEvent) == 40u && sizeof(RawEvent) == 120u && sizeof(QueueStats) == 48u,
              "Raw input wire record sizes must remain ABI-stable");
static_assert(IsValidModifierMask(kModNone) && IsValidModifierMask(kModAll) && !IsValidModifierMask(0x40u) &&
                  !IsValidModifierMask(0x80u) && !IsValidModifierMask(0xFFu) &&
                  SanitizeModifierMask(static_cast<uint8_t>(kModCtrl | 0xC0u)) == kModCtrl,
              "Modifier mask validators must enforce kModAll");
static_assert(IsKnownPhysicalKey(PhysicalKey::Backspace) && IsKnownPhysicalKey(PhysicalKey::TouchPrimary) &&
                  !IsKnownPhysicalKey(PhysicalKey::None) && !IsKnownPhysicalKey(108u) && !IsKnownPhysicalKey(263u) &&
                  IsKeyboardPhysicalKey(ControlCode(PhysicalKey::F24)) &&
                  !IsKeyboardPhysicalKey(ControlCode(PhysicalKey::MouseLeft)) &&
                  IsMouseControlCode(ControlCode(PhysicalKey::MouseWheel)) &&
                  !IsMouseControlCode(ControlCode(PhysicalKey::TouchPrimary)),
              "PhysicalKey constexpr range validators must remain accurate");
static_assert(IsValidDeviceKind(DeviceKind::Keyboard) && IsValidDeviceKind(DeviceKind::Virtual) &&
                  !IsValidDeviceKind(static_cast<DeviceKind>(5u)) && IsValidEventKind(EventKind::Wheel) &&
                  !IsValidEventKind(static_cast<EventKind>(11u)) && !IsHostPushableEventKind(EventKind::Connect) &&
                  !IsHostPushableEventKind(EventKind::Resync) && IsHostPushableEventKind(EventKind::Wheel) &&
                  IsPointerMoveEventKind(EventKind::MouseMove) && IsPointerMoveEventKind(EventKind::TouchMove) &&
                  !IsPointerMoveEventKind(EventKind::Down) && IsValidDeviceId(DeviceId{0u, 1u}) &&
                  !IsValidDeviceId(DeviceId{kDeviceLimit, 1u}) && !IsValidDeviceId(DeviceId{0u, 0u}) &&
                  IsValidPadSlot(0u) && IsValidPadSlot(kPadLimit - 1u) && !IsValidPadSlot(kPadLimit) &&
                  !IsValidRawQueueCapacity(0u) && IsValidRawQueueCapacity(kMaxRawQueueCapacity) &&
                  !IsValidRawQueueCapacity(kMaxRawQueueCapacity + 1u) && IsFiniteHostSample(Vec2{-FLT_MAX, FLT_MAX}),
              "RawQueue constexpr boundary validators must remain accurate");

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

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
uint64_t TestRound6KeyCodesAndAdapterBinding(AllocatorContext alloc) {
    uint64_t hash = UINT64_C(0xAD000003);

    // 1. Exhaustive canonical W3C table scan: exact 129 codes, binary-search & reverse lookup bijection.
    uint32_t knownCount = 0u;
    uint32_t keyboardCount = 0u;
    uint32_t mouseCount = 0u;
    uint32_t touchCount = 0u;
    uint32_t modifierCount = 0u;
    for (uint32_t code = 0u; code <= 300u; ++code) {
        const PhysicalKey key = static_cast<PhysicalKey>(code);
        const StringView name = W3cCodeFromPhysicalKey(key);
        const bool known = IsKnownPhysicalKey(code);
        if (known) {
            ++knownCount;
            R2D_IN_CHECK(!name.IsEmpty());
            R2D_IN_CHECK(PhysicalKeyFromW3cCode(name) == key);
            R2D_IN_CHECK(ControlCodeFromW3cCode(name) == code);
            const bool isKb = IsKeyboardPhysicalKey(code);
            const bool isMouse = IsMouseControlCode(code);
            const bool isTouch = (key == PhysicalKey::TouchPrimary);
            R2D_IN_CHECK(static_cast<uint32_t>(isKb) + static_cast<uint32_t>(isMouse) +
                             static_cast<uint32_t>(isTouch) ==
                         1u);
            if (isKb) ++keyboardCount;
            if (isMouse) ++mouseCount;
            if (isTouch) ++touchCount;
            if (IsModifierCode(code)) {
                ++modifierCount;
                R2D_IN_CHECK(IsValidModifierMask(ModifierBitForCode(code)));
            }
            hash = Mix64(hash ^ (static_cast<uint64_t>(code) << 16u) ^ static_cast<uint64_t>(name.Size()));
        } else {
            R2D_IN_CHECK(name.IsEmpty());
            R2D_IN_CHECK(!IsKeyboardPhysicalKey(code));
            R2D_IN_CHECK(!IsMouseControlCode(code));
            R2D_IN_CHECK(!IsModifierCode(code) && ModifierBitForCode(code) == kModNone);
        }
    }
    R2D_IN_CHECK(knownCount == kCanonicalPhysicalKeyCount);
    R2D_IN_CHECK(mouseCount == 7u && touchCount == 1u && keyboardCount == kCanonicalPhysicalKeyCount - 8u);
    R2D_IN_CHECK(modifierCount == 10u);

    // Out-of-range numeric codes must fail closed cleanly in binary search.
    R2D_IN_CHECK(W3cCodeFromPhysicalKey(PhysicalKey::None).IsEmpty());
    R2D_IN_CHECK(W3cCodeFromPhysicalKey(static_cast<PhysicalKey>(108u)).IsEmpty());
    R2D_IN_CHECK(W3cCodeFromPhysicalKey(static_cast<PhysicalKey>(0xFFFFu)).IsEmpty());
    R2D_IN_CHECK(W3cCodeFromPhysicalKey(static_cast<PhysicalKey>(UINT32_MAX)).IsEmpty());

    // 2. Round 6 PhysicalKeyFromW3cCode length-bound, null-data, case-sensitivity, and embedded-NUL rejections.
    R2D_IN_CHECK(PhysicalKeyFromW3cCode(StringView{}) == PhysicalKey::None);
    R2D_IN_CHECK(PhysicalKeyFromW3cCode(StringView("", 0u)) == PhysicalKey::None);
    R2D_IN_CHECK(PhysicalKeyFromW3cCode(StringView("A")) == PhysicalKey::None);
    R2D_IN_CHECK(PhysicalKeyFromW3cCode(StringView("F")) == PhysicalKey::None);
    R2D_IN_CHECK(PhysicalKeyFromW3cCode(StringView("ZZ")) == PhysicalKey::None);
    R2D_IN_CHECK(PhysicalKeyFromW3cCode(StringView("F1")) == PhysicalKey::F1);
    R2D_IN_CHECK(PhysicalKeyFromW3cCode(StringView("NumpadSubtract")) == PhysicalKey::NumpadSubtract);
    R2D_IN_CHECK(PhysicalKeyFromW3cCode(StringView("NumpadMultiply")) == PhysicalKey::NumpadMultiply);
    R2D_IN_CHECK(PhysicalKeyFromW3cCode(StringView("NumpadSubtractX")) == PhysicalKey::None);
    R2D_IN_CHECK(PhysicalKeyFromW3cCode(StringView("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA")) ==
                 PhysicalKey::None);
    R2D_IN_CHECK(PhysicalKeyFromW3cCode(StringView("keya")) == PhysicalKey::None);
    R2D_IN_CHECK(PhysicalKeyFromW3cCode(StringView("KEYA")) == PhysicalKey::None);
    R2D_IN_CHECK(PhysicalKeyFromW3cCode(StringView("space")) == PhysicalKey::None);
    R2D_IN_CHECK(PhysicalKeyFromW3cCode(StringView("mouseleft")) == PhysicalKey::None);
    R2D_IN_CHECK(PhysicalKeyFromW3cCode(StringView(" KeyA")) == PhysicalKey::None);
    R2D_IN_CHECK(PhysicalKeyFromW3cCode(StringView("KeyA ")) == PhysicalKey::None);
    const char embeddedNul[6] = {'K', 'e', 'y', 'A', '\0', 'X'};
    R2D_IN_CHECK(PhysicalKeyFromW3cCode(StringView(embeddedNul, 6u)) == PhysicalKey::None);
    R2D_IN_CHECK(ControlCodeFromW3cCode(StringView("UnknownCode")) == 0u);

    // 3. Canonical W3C codes & modifier validation through InputSystem2D.
    {
        const uint32_t kCodeF = ControlCodeFromW3cCode(StringView("KeyF"));
        const uint32_t kCodeNumEnter = ControlCodeFromW3cCode(StringView("NumpadEnter"));
        const uint32_t kCodeIntlYen = ControlCodeFromW3cCode(StringView("IntlYen"));
        R2D_IN_CHECK(kCodeF == ControlCode(PhysicalKey::KeyF));
        R2D_IN_CHECK(kCodeNumEnter == ControlCode(PhysicalKey::NumpadEnter));
        R2D_IN_CHECK(kCodeIntlYen == ControlCode(PhysicalKey::IntlYen));

        const ActionDef acts[3] = {
            {0x601u, ActionValueType::Button, AggregateMode::MaxMagnitude, 0u},
            {0x602u, ActionValueType::Button, AggregateMode::MaxMagnitude, 0u},
            {0x603u, ActionValueType::Button, AggregateMode::MaxMagnitude, 0u},
        };
        InputBinding b0{801u, 0x601u, DeviceKind::Keyboard, kCodeF};
        b0.requiredModifiers = kModShift;
        const InputBinding binds[3] = {
            b0,
            {802u, 0x602u, DeviceKind::Keyboard, kCodeNumEnter},
            {803u, 0x603u, DeviceKind::Keyboard, kCodeIntlYen},
        };

        InputSystem2D sys;
        InputSystemConfig cfg{};
        cfg.allocator = alloc;
        cfg.mappingPolicy = InputMappingPolicy::ExplicitRequired;
        cfg.customActions = {acts, 3u};
        cfg.customBindings = {binds, 3u};
        R2D_IN_CHECK(sys.Initialize(cfg).IsOk());

        // Reject reserved modifier bits above kModAll (0x40, 0x80, 0xFF, 0x100).
        R2D_IN_CHECK(sys.FeedKeyWithModifiers(kCodeF, true, false, 0x40u, 100u).Code() == ErrorCode::InvalidArgument);
        R2D_IN_CHECK(sys.FeedKeyWithModifiers(kCodeF, true, false, 0x80u, 101u).Code() == ErrorCode::InvalidArgument);
        R2D_IN_CHECK(sys.FeedKeyWithModifiers(kCodeF, true, false, 0xFFu, 102u).Code() == ErrorCode::InvalidArgument);
        R2D_IN_CHECK(sys.FeedKeyWithModifiers(0u, true, false, kModNone, 103u).Code() == ErrorCode::InvalidArgument);

        // Feed with exact valid modifiers including HiLo path & kModAll.
        R2D_IN_CHECK(sys.FeedKeyWithModifiersHiLo(kCodeF, true, false, kModShift, 0u, 0xFFFFFFF8u).IsOk());
        R2D_IN_CHECK(sys.FeedKeyWithModifiersHiLo(kCodeNumEnter, true, false, kModAll, 1u, 0x00000010u).IsOk());
        R2D_IN_CHECK(sys.FeedKeyWithModifiersHiLo(kCodeIntlYen, true, false, kModNone, 1u, 0x00000020u).IsOk());
        auto f1 = sys.PumpAndStep(1u);
        R2D_IN_CHECK(f1.IsOk() && f1.Value()->Find(0x601u)->justPressed && f1.Value()->Find(0x602u)->justPressed &&
                     f1.Value()->Find(0x603u)->justPressed);
        R2D_IN_CHECK(sys.IsKeyCurrentlyHeld(kCodeF) && sys.IsKeyCurrentlyHeld(kCodeNumEnter) &&
                     sys.IsKeyCurrentlyHeld(kCodeIntlYen));
        R2D_IN_CHECK(sys.Stats().clockResets == 0u);

        // Host release carrying repeat=true MUST be normalized to repeat=false and accepted cleanly.
        R2D_IN_CHECK(sys.FeedKeyWithModifiers(kCodeF, false, true, kModShift, InputSystem2D::CombineHostUs(1u, 0x30u)).IsOk());
        R2D_IN_CHECK(sys.FeedKey(kCodeNumEnter, false, true, InputSystem2D::CombineHostUs(1u, 0x40u)).IsOk());
        R2D_IN_CHECK(sys.FeedKey(kCodeIntlYen, false, false, InputSystem2D::CombineHostUs(1u, 0x50u)).IsOk());
        auto f2 = sys.PumpAndStep(2u);
        R2D_IN_CHECK(f2.IsOk() && !sys.IsKeyCurrentlyHeld(kCodeF) && !sys.IsKeyCurrentlyHeld(kCodeNumEnter) &&
                     !sys.IsKeyCurrentlyHeld(kCodeIntlYen) && !sys.AnyActionHeld());
        hash = Mix64(hash ^ f2.Value()->Tick());
        sys.Shutdown();
    }
    return hash;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
uint64_t TestRound6RawEventsValidationAndOverflow(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    uint64_t hash = UINT64_C(0xAD000004);
    const float kNan = nanf("");
    const float kPosInf = INFINITY;
    const float kNegInf = -INFINITY;

    // 1. RawQueue::Initialize capacity boundaries & double-init rejection.
    {
        RawQueue q;
        R2D_IN_CHECK(q.Initialize(AllocatorContext{}, 8u).Code() == ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.Initialize(alloc, 0u).Code() == ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.Initialize(alloc, kMaxRawQueueCapacity + 1u).Code() == ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.Capacity() == 0u);

        // Uninitialized Connect / ValidateHostEvent / Push / Replay / Pop fail closed.
        R2D_IN_CHECK(q.Connect(DeviceKind::Keyboard, 1u, RouteStamp{}).Code() == ErrorCode::InvalidState);
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{}).Code() == ErrorCode::InvalidState);
        R2D_IN_CHECK(q.Push(HostEvent{}, 1u, RouteStamp{}).Code() == ErrorCode::InvalidState);
        R2D_IN_CHECK(q.Replay(RawEvent{}).Code() == ErrorCode::InvalidState);
        RawEvent popped{};
        R2D_IN_CHECK(!q.Pop(popped));

        R2D_IN_CHECK(q.Initialize(alloc, 8u).IsOk() && q.Capacity() == 8u);
        R2D_IN_CHECK(q.Initialize(alloc, 8u).Code() == ErrorCode::InvalidArgument);
    }

    // 2. Connect limits (invalid DeviceKind, 4 gamepads, slot reuse, 16 devices, full-ring rollback).
    {
        RawQueue q;
        R2D_IN_CHECK(q.Initialize(alloc, 32u).IsOk());
        R2D_IN_CHECK(q.Connect(static_cast<DeviceKind>(5u), 10u, RouteStamp{}).Code() == ErrorCode::InvalidArgument);

        DeviceId pads[kPadLimit]{};
        for (uint32_t i = 0u; i < kPadLimit; ++i) {
            auto r = q.Connect(DeviceKind::Gamepad, 20u + i, RouteStamp{});
            R2D_IN_CHECK(r.IsOk() && q.Connected(r.Value()));
            auto slot = q.PadSlot(r.Value());
            R2D_IN_CHECK(slot.IsOk() && slot.Value() == i);
            pads[i] = r.Value();
        }
        // 5th gamepad hits OutOfCapacity.
        R2D_IN_CHECK(q.Connect(DeviceKind::Gamepad, 30u, RouteStamp{}).Code() == ErrorCode::OutOfCapacity);

        // Disconnect pad 1 -> stale checks + pad slot 1 is reused on next connect with incremented generation!
        R2D_IN_CHECK(q.Push(HostEvent{pads[1], EventKind::Disconnect}, 31u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(!q.Connected(pads[1]));
        R2D_IN_CHECK(q.PadSlot(pads[1]).Code() == ErrorCode::InvalidHandle);
        const uint64_t staleBefore = q.Stats().stale;
        R2D_IN_CHECK(q.Push(HostEvent{pads[1], EventKind::Down, 1u}, 32u, RouteStamp{}).Code() ==
                     ErrorCode::InvalidHandle);
        R2D_IN_CHECK(q.Stats().stale == staleBefore + 1u);

        auto padReused = q.Connect(DeviceKind::Gamepad, 33u, RouteStamp{});
        R2D_IN_CHECK(padReused.IsOk() && padReused.Value().index == pads[1].index &&
                     padReused.Value().generation == pads[1].generation + 1u);
        R2D_IN_CHECK(q.PadSlot(padReused.Value()).Value() == 1u);

        // Fill remaining device slots up to kDeviceLimit (16), 17th fails OutOfCapacity.
        for (uint32_t i = kPadLimit; i < kDeviceLimit; ++i) {
            auto d = q.Connect(DeviceKind::Virtual, 40u + i, RouteStamp{});
            R2D_IN_CHECK(d.IsOk() && q.PadSlot(d.Value()).Code() == ErrorCode::InvalidHandle);
        }
        R2D_IN_CHECK(q.Connect(DeviceKind::Keyboard, 99u, RouteStamp{}).Code() == ErrorCode::OutOfCapacity);
        hash = Mix64(hash ^ q.Sequence());
    }

    // 3. Round 6 full-ring Connect rollback & overflow Resync metadata clearing.
    {
        RawQueue q;
        R2D_IN_CHECK(q.Initialize(alloc, 1u).IsOk());
        auto kbd = q.Connect(DeviceKind::Keyboard, 10u, RouteStamp{});
        R2D_IN_CHECK(kbd.IsOk() && q.Count() == 1u);

        // Ring is full (cap=1): connecting a Gamepad MUST fail OutOfCapacity AND roll back active & padSlot!
        R2D_IN_CHECK(q.Connect(DeviceKind::Gamepad, 11u, RouteStamp{}).Code() == ErrorCode::OutOfCapacity);
        R2D_IN_CHECK(q.Stats().overflows == 1u && q.Stats().dropped == 2u && q.Stats().resyncs == 1u);
        // The rolled-back gamepad slot must NOT appear connected.
        R2D_IN_CHECK(!q.Connected(DeviceId{1u, 1u}));

        RawEvent resyncEv{};
        R2D_IN_CHECK(q.Pop(resyncEv));
        R2D_IN_CHECK(resyncEv.event.kind == EventKind::Resync && resyncEv.event.device == DeviceId{} &&
                     resyncEv.source == DeviceKind::Keyboard && resyncEv.padSlot == kNoSlot);

        // Now ring is empty: connecting a Gamepad succeeds and claims padSlot 0 (not leaked!).
        auto pad0 = q.Connect(DeviceKind::Gamepad, 12u, RouteStamp{});
        R2D_IN_CHECK(pad0.IsOk() && q.PadSlot(pad0.Value()).Value() == 0u);
        hash = Mix64(hash ^ resyncEv.sequence ^ q.Stats().dropped);
    }

    // 4. Exhaustive ValidateHostEvent / Push validation + timestamp saturation + FocusLost + pointer coalescing.
    {
        RawQueue q;
        R2D_IN_CHECK(q.Initialize(alloc, 64u).IsOk());
        auto kbd = q.Connect(DeviceKind::Keyboard, 100u, RouteStamp{}).Value();
        auto mouse = q.Connect(DeviceKind::Mouse, 101u, RouteStamp{}).Value();
        auto touch = q.Connect(DeviceKind::Touch, 102u, RouteStamp{}).Value();
        auto pad = q.Connect(DeviceKind::Gamepad, 103u, RouteStamp{}).Value();
        auto virt = q.Connect(DeviceKind::Virtual, 104u, RouteStamp{}).Value();

        // Reserved / out-of-range EventKinds.
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{kbd, EventKind::Connect}).Code() == ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{kbd, EventKind::Resync}).Code() == ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{kbd, static_cast<EventKind>(11u)}).Code() ==
                     ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.Push(HostEvent{kbd, EventKind::Connect}, 105u, RouteStamp{}).Code() ==
                     ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.Push(HostEvent{kbd, EventKind::Resync}, 105u, RouteStamp{}).Code() ==
                     ErrorCode::InvalidArgument);

        // Invalid modifiers & non-finite samples.
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{kbd, EventKind::Down, KeyA, {}, 0u, false, 0x40u}).Code() ==
                     ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{mouse, EventKind::MouseMove, 0u, {kNan, 0.0f}}).Code() ==
                     ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{mouse, EventKind::MouseMove, 0u, {0.0f, kPosInf}}).Code() ==
                     ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{mouse, EventKind::Wheel, 0u, {kNegInf, 1.0f}}).Code() ==
                     ErrorCode::InvalidArgument);

        // Repeat rules: only Keyboard Down may repeat.
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{kbd, EventKind::Down, KeyA, {}, 0u, true, kModNone}).IsOk());
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{kbd, EventKind::Up, KeyA, {}, 0u, true, kModNone}).Code() ==
                     ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{mouse, EventKind::Down, MouseLeft, {}, 1u, true, kModNone}).Code() ==
                     ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{pad, EventKind::Down, 1u, {}, 0u, true, kModNone}).Code() ==
                     ErrorCode::InvalidArgument);

        // Axis bounds, Down/Up code!=0, and device-specific event kinds.
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{pad, EventKind::Axis, 0u, {0.5f, 0.0f}}).Code() ==
                     ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{pad, EventKind::Axis, 1u, {1.001f, 0.0f}}).Code() ==
                     ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{pad, EventKind::Axis, 1u, {0.0f, -1.001f}}).Code() ==
                     ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{pad, EventKind::Axis, 1u, {-1.0f, 1.0f}}).IsOk());
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{kbd, EventKind::Down, 0u}).Code() == ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{kbd, EventKind::Up, 0u}).Code() == ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{touch, EventKind::MouseMove, 0u, {1.0f, 2.0f}}).Code() ==
                     ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{mouse, EventKind::TouchMove, 0u, {1.0f, 2.0f}}).Code() ==
                     ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{kbd, EventKind::Wheel, 0u, {0.0f, 1.0f}}).Code() ==
                     ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{touch, EventKind::Wheel, 0u, {0.0f, 1.0f}}).Code() ==
                     ErrorCode::InvalidArgument);
        R2D_IN_CHECK(q.ValidateHostEvent(HostEvent{virt, EventKind::Wheel, 0u, {0.0f, -2.0f}}).IsOk());

        // Pointer move coalescing vs held-pointer inhibition & mouse Cancel(code) vs Cancel(0).
        RawEvent drain{};
        while (q.Pop(drain)) {
        }
        R2D_IN_CHECK(q.Push(HostEvent{mouse, EventKind::MouseMove, 0u, {10.0f, 20.0f}, 1u}, 200u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Push(HostEvent{mouse, EventKind::MouseMove, 0u, {30.0f, 40.0f}, 1u}, 201u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Count() == 1u && q.Stats().coalesced == 1u);

        // Press two mouse buttons on pointer 1 -> move coalescing MUST be inhibited.
        R2D_IN_CHECK(q.Push(HostEvent{mouse, EventKind::Down, MouseLeft, {30.0f, 40.0f}, 1u}, 202u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Push(HostEvent{mouse, EventKind::Down, MouseRight, {30.0f, 40.0f}, 1u}, 203u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Push(HostEvent{mouse, EventKind::MouseMove, 0u, {35.0f, 45.0f}, 1u}, 204u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Push(HostEvent{mouse, EventKind::MouseMove, 0u, {40.0f, 50.0f}, 1u}, 205u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Stats().coalesced == 1u);

        // Coded mouse Cancel decrements depth from 2->1 (still held -> still inhibited).
        R2D_IN_CHECK(q.Push(HostEvent{mouse, EventKind::Cancel, MouseRight, {40.0f, 50.0f}, 1u}, 206u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Push(HostEvent{mouse, EventKind::MouseMove, 0u, {41.0f, 51.0f}, 1u}, 207u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Push(HostEvent{mouse, EventKind::MouseMove, 0u, {42.0f, 52.0f}, 1u}, 208u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Stats().coalesced == 1u);

        // Code-less mouse Cancel clears remaining pointer depth -> coalescing resumes!
        R2D_IN_CHECK(q.Push(HostEvent{mouse, EventKind::Cancel, 0u, {42.0f, 52.0f}, 1u}, 209u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Push(HostEvent{mouse, EventKind::MouseMove, 0u, {50.0f, 60.0f}, 1u}, 210u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Push(HostEvent{mouse, EventKind::MouseMove, 0u, {55.0f, 65.0f}, 1u}, 211u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Stats().coalesced == 2u);

        // Overflow kPressedPointerLimit (32) with distinct touch pointers -> inhibits coalescing until FocusLost.
        while (q.Pop(drain)) {
        }
        for (uint64_t p = 1u; p <= kPressedPointerLimit + 1u; ++p) {
            R2D_IN_CHECK(q.Push(HostEvent{touch, EventKind::Down, 1u, {10.0f, 10.0f}, p}, 300u + p, RouteStamp{}).IsOk());
        }
        while (q.Pop(drain)) {
        }
        R2D_IN_CHECK(q.Push(HostEvent{mouse, EventKind::MouseMove, 0u, {1.0f, 1.0f}, 99u}, 400u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Push(HostEvent{mouse, EventKind::MouseMove, 0u, {2.0f, 2.0f}, 99u}, 401u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Stats().coalesced == 2u); // Still inhibited due to pressed overflow!

        // FocusLost clears pressed pointers + overflow latch AND resets clockStarted (next lower hostUs != reset).
        R2D_IN_CHECK(q.Push(HostEvent{{}, EventKind::FocusLost}, 402u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Push(HostEvent{mouse, EventKind::MouseMove, 0u, {3.0f, 3.0f}, 99u}, 10u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Push(HostEvent{mouse, EventKind::MouseMove, 0u, {4.0f, 4.0f}, 99u}, 11u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Stats().coalesced == 3u && q.Stats().clockResets == 0u);

        // Timestamp saturation near UINT64_MAX without unsigned wrap, followed by real rollback.
        while (q.Pop(drain)) {
        }
        R2D_IN_CHECK(q.Push(HostEvent{kbd, EventKind::Down, KeyD}, UINT64_MAX - 5u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Push(HostEvent{kbd, EventKind::Up, KeyD}, UINT64_MAX, RouteStamp{}).IsOk());
        RawEvent sat1{};
        RawEvent sat2{};
        R2D_IN_CHECK(q.Pop(sat1) && q.Pop(sat2) && sat2.timestampUs >= sat1.timestampUs);
        R2D_IN_CHECK(q.Push(HostEvent{kbd, EventKind::Down, KeyA}, 50u, RouteStamp{}).IsOk());
        R2D_IN_CHECK(q.Stats().clockResets == 1u);
        hash = Mix64(hash ^ q.Stats().coalesced ^ q.Stats().clockResets ^ sat2.timestampUs);
    }

    // 5. Round 6 RawQueue::Replay validation & rollback boundaries.
    {
        RawQueue q;
        R2D_IN_CHECK(q.Initialize(alloc, 2u).IsOk());

        // Reject invalid global event metadata (non-empty device or non-kNoSlot padSlot on FocusLost/Resync).
        RawEvent badGlobal{};
        badGlobal.sequence = 1u;
        badGlobal.timestampUs = 10u;
        badGlobal.source = DeviceKind::Keyboard;
        badGlobal.padSlot = kNoSlot;
        badGlobal.event.kind = EventKind::FocusLost;
        badGlobal.event.device = DeviceId{0u, 1u};
        R2D_IN_CHECK(q.Replay(badGlobal).Code() == ErrorCode::InvalidArgument);

        badGlobal.event.device = DeviceId{};
        badGlobal.padSlot = 0u;
        badGlobal.event.kind = EventKind::Resync;
        R2D_IN_CHECK(q.Replay(badGlobal).Code() == ErrorCode::InvalidArgument);

        // Reject invalid Connect records (bad index, bad padSlot on gamepad, non-kNoSlot on keyboard).
        RawEvent badConn{};
        badConn.sequence = 1u;
        badConn.timestampUs = 10u;
        badConn.source = DeviceKind::Gamepad;
        badConn.padSlot = kPadLimit;
        badConn.event = HostEvent{DeviceId{0u, 1u}, EventKind::Connect};
        R2D_IN_CHECK(q.Replay(badConn).Code() == ErrorCode::InvalidArgument);

        badConn.source = DeviceKind::Keyboard;
        badConn.padSlot = 0u;
        R2D_IN_CHECK(q.Replay(badConn).Code() == ErrorCode::InvalidArgument);

        badConn.padSlot = kNoSlot;
        badConn.event.device = DeviceId{kDeviceLimit, 1u};
        R2D_IN_CHECK(q.Replay(badConn).Code() == ErrorCode::InvalidHandle);

        // Valid gamepad connect at slot 0, then duplicate padSlot 0 rejected with DuplicateKey.
        RawEvent connPad0{};
        connPad0.sequence = 1u;
        connPad0.timestampUs = 10u;
        connPad0.source = DeviceKind::Gamepad;
        connPad0.padSlot = 0u;
        connPad0.event = HostEvent{DeviceId{0u, 1u}, EventKind::Connect};
        R2D_IN_CHECK(q.Replay(connPad0).IsOk() && q.Connected(DeviceId{0u, 1u}));

        RawEvent dupPad0 = connPad0;
        dupPad0.sequence = 2u;
        dupPad0.event.device = DeviceId{1u, 1u};
        R2D_IN_CHECK(q.Replay(dupPad0).Code() == ErrorCode::DuplicateKey);

        // Non-monotonic sequence & decreasing timestamp rejected.
        RawEvent badSeq = connPad0;
        badSeq.sequence = 1u;
        badSeq.event.kind = EventKind::Down;
        badSeq.event.code = 1u;
        R2D_IN_CHECK(q.Replay(badSeq).Code() == ErrorCode::InvalidArgument);
        badSeq.sequence = 2u;
        badSeq.timestampUs = 9u;
        R2D_IN_CHECK(q.Replay(badSeq).Code() == ErrorCode::InvalidArgument);

        // Fill slot 2 with valid FocusLost, then Replay Connect on full ring MUST roll back device activation!
        RawEvent okFocus{};
        okFocus.sequence = 2u;
        okFocus.timestampUs = 20u;
        okFocus.source = DeviceKind::Keyboard;
        okFocus.padSlot = kNoSlot;
        okFocus.event = HostEvent{DeviceId{}, EventKind::FocusLost};
        R2D_IN_CHECK(q.Replay(okFocus).IsOk());

        RawEvent fullConn{};
        fullConn.sequence = 3u;
        fullConn.timestampUs = 30u;
        fullConn.source = DeviceKind::Gamepad;
        fullConn.padSlot = 1u;
        fullConn.event = HostEvent{DeviceId{2u, 1u}, EventKind::Connect};
        R2D_IN_CHECK(q.Replay(fullConn).Code() == ErrorCode::OutOfCapacity);
        R2D_IN_CHECK(!q.Connected(DeviceId{2u, 1u}));

        // Replay Disconnect on pad0 clears active & slot so subsequent event fails with InvalidHandle.
        RawEvent tmp{};
        while (q.Pop(tmp)) {
        }
        RawEvent discPad0{};
        discPad0.sequence = 4u;
        discPad0.timestampUs = 40u;
        discPad0.source = DeviceKind::Gamepad;
        discPad0.padSlot = 0u;
        discPad0.event = HostEvent{DeviceId{0u, 1u}, EventKind::Disconnect};
        R2D_IN_CHECK(q.Replay(discPad0).IsOk() && !q.Connected(DeviceId{0u, 1u}));

        RawEvent afterDisc = discPad0;
        afterDisc.sequence = 5u;
        afterDisc.event.kind = EventKind::Down;
        afterDisc.event.code = 1u;
        R2D_IN_CHECK(q.Replay(afterDisc).Code() == ErrorCode::InvalidHandle);
        hash = Mix64(hash ^ q.Sequence() ^ q.Stats().overflows);
    }

    return hash;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
class ProfileAllocator final : public IAllocator {
public:
    explicit ProfileAllocator(HeapAllocator& heap) noexcept : m_heap(heap) {}
    void* Allocate(size_t bytes, size_t alignment) noexcept override {
        return failAfter > 0u && --failAfter == 0u ? nullptr : m_heap.Allocate(bytes, alignment);
    }
    bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
        return m_heap.Deallocate(ptr, bytes, alignment);
    }
    uint64_t InstanceId() const noexcept override { return m_heap.InstanceId(); }
    uint32_t failAfter = 0u;

private:
    HeapAllocator& m_heap;
};

void TestProfileCalibrationAndReplacement(HeapAllocator& heap) {
    ProfileAllocator allocator(heap);
    InputSystemConfig cfg{};
    cfg.allocator = MakeAllocatorContext(allocator);
    cfg.scope = {1u, 10u, 0u};
    const ActionDef move{kActionMove, ActionValueType::Axis2D, AggregateMode::SumClamp};
    const InputBinding plain{101u, kActionMove, DeviceKind::Gamepad, 201u};
    InputBinding a = plain;
    a.calibration.inner = 0.12f;
    InputBinding b = plain;
    b.calibration.inner = 0.32f;
    cfg.customActions = {&move, 1u};
    cfg.customBindings = {&a, 1u};
    InputSystem2D sys;
    R2D_IN_CHECK(sys.Initialize(cfg));
    R2D_IN_CHECK(sys.RegisterProfile("A", {&a, 1u}) && sys.SwitchProfile("A"));
    R2D_IN_CHECK(sys.RegisterProfile("B", {&b, 1u}));
    auto pad = sys.ConnectGamepad(100u);
    R2D_IN_CHECK(pad && sys.FeedGamepadAxis(pad.Value(), 201u, 0.2f, 0.0f, 200u));
    auto frame = sys.PumpAndStep(1u);
    R2D_IN_CHECK(frame && frame.Value()->Find(kActionMove) && frame.Value()->Find(kActionMove)->Value().x > 0.0f);
    R2D_IN_CHECK(sys.SwitchProfile("B"));
    R2D_IN_CHECK(sys.FeedGamepadStick(pad.Value(), 201u, 0.2f, 0.0f, 300u));
    frame = sys.PumpAndStep(2u);
    R2D_IN_CHECK(frame && frame.Value()->Find(kActionMove) && frame.Value()->Find(kActionMove)->Value().x == 0.0f);
    R2D_IN_CHECK(sys.RegisterProfile("plain", {&plain, 1u}) && sys.SwitchProfile("plain"));
    R2D_IN_CHECK(sys.EffectiveAnalogStickConfigForAction(kActionMove).innerDeadzone ==
                 cfg.analogStickConfig.innerDeadzone);
    R2D_IN_CHECK(sys.UnregisterProfile(sys.ActiveProfile()) && sys.SwitchProfile("A"));
    R2D_IN_CHECK(sys.SwitchProfile("missing").Code() == ErrorCode::NotFound);
    R2D_IN_CHECK(sys.EffectiveAnalogStickConfigForAction(kActionMove).innerDeadzone == 0.12f);

    const RuntimeInputProfileDef replacements[] = {{"C", {&b, 1u}}, {"D", {&a, 1u}}};
    AnalogStickConfig global{};
    global.innerDeadzone = 0.4f;
    // Capture-based rebinding is separate from an ActionMap edit transaction. The
    // adapter may pass its initial checks but the router must still reject a switch.
    const ComboPattern original{42u, ComboKind::Sequence, 2u, {kActionMove, kActionMove}};
    const ComboPattern changed{43u, ComboKind::Sequence, 2u, {kActionMove, kActionMove}};
    R2D_IN_CHECK(sys.RegisterComboPattern(original) && sys.Router().BeginRebind(101u));
    R2D_IN_CHECK(sys.ApplyExtendedInputConfig(true, global, {}, {replacements, 2u}, {&changed, 1u}, "C").Code() ==
                 ErrorCode::InvalidState);
    R2D_IN_CHECK(sys.ApplyExtendedInputConfig(true, global, {}, {}, {&changed, 1u}, "B").Code() ==
                 ErrorCode::InvalidState);
    R2D_IN_CHECK(sys.ActiveProfile() == "A" && sys.HasProfile("B") && !sys.HasProfile("C"));
    R2D_IN_CHECK(!sys.HasExplicitGlobalAnalogCalibration() && sys.HasComboPattern(42u) && !sys.HasComboPattern(43u));
    R2D_IN_CHECK(sys.Router().OnHostSuspend(400u));
    // Fail each allocation in turn, including those after a valid first candidate.
    bool replaced = false;
    for (uint32_t fail = 1u; fail <= 64u; ++fail) {
        allocator.failAfter = fail;
        const auto result = sys.ApplyExtendedInputConfig(true, global, {}, {replacements, 2u}, {&changed, 1u}, "C");
        allocator.failAfter = 0u;
        if (result) {
            replaced = true;
            break;
        }
        R2D_IN_CHECK(result.Code() == ErrorCode::OutOfMemory);
        R2D_IN_CHECK(sys.ProfileCount() == 2u && sys.ActiveProfile() == "A" && sys.HasProfile("B"));
        R2D_IN_CHECK(sys.HasComboPattern(42u) && !sys.HasComboPattern(43u));
        R2D_IN_CHECK(!sys.HasExplicitGlobalAnalogCalibration() && sys.SwitchProfile("B"));
        R2D_IN_CHECK(sys.EffectiveAnalogStickConfigForAction(kActionMove).innerDeadzone == 0.32f);
        R2D_IN_CHECK(sys.SwitchProfile("A"));
        R2D_IN_CHECK(sys.EffectiveAnalogStickConfigForAction(kActionMove).innerDeadzone == 0.12f);
    }
    R2D_IN_CHECK(replaced && sys.ProfileCount() == 2u && sys.ActiveProfile() == "C" && sys.HasProfile("D"));
    R2D_IN_CHECK(!sys.HasComboPattern(42u) && sys.HasComboPattern(43u));
    R2D_IN_CHECK(!sys.HasProfile("A") && !sys.HasProfile("B") && sys.SwitchProfile("D"));
    R2D_IN_CHECK(sys.EffectiveAnalogStickConfigForAction(kActionMove).innerDeadzone == 0.4f);
    sys.Shutdown();

    cfg.inputProfiles = {replacements, 2u};
    cfg.initialInputProfile = "C";
    R2D_IN_CHECK(sys.Initialize(cfg));
    R2D_IN_CHECK(!sys.ShapeAnalogStickForAction(kActionMove, {0.2f, 0.0f}).active);
    const uint64_t allocsBefore = heap.TotalAllocationCount();
    R2D_IN_CHECK(sys.SwitchProfile("D") && sys.ShapeAnalogStickForAction(kActionMove, {0.2f, 0.0f}).active);
    R2D_IN_CHECK(sys.SwitchProfile("C") && !sys.ShapeAnalogStickForAction(kActionMove, {0.2f, 0.0f}).active);
    R2D_IN_CHECK(heap.TotalAllocationCount() == allocsBefore);
    R2D_IN_CHECK(sys.UnregisterProfile(sys.ActiveProfile()) && sys.ActiveProfile().IsEmpty());
    R2D_IN_CHECK(sys.RegisterProfile("C", {&a, 1u}));
    R2D_IN_CHECK(!sys.ShapeAnalogStickForAction(kActionMove, {0.2f, 0.0f}).active);
    R2D_IN_CHECK(sys.SwitchProfile("C") && sys.ShapeAnalogStickForAction(kActionMove, {0.2f, 0.0f}).active);
    sys.Shutdown();
}

uint64_t TestAdapterHardeningAndWave10Controls(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    uint64_t hash = UINT64_C(0xAD000005);
    const float kNan = nanf("");
    const float kPosInf = INFINITY;

    InputSystem2D sys;
    InputSystemConfig cfg{};
    cfg.allocator = alloc;
    cfg.scope = {1u, 10u, 0u};
    cfg.mappingPolicy = InputMappingPolicy::LegacyDefaultFallback;
    cfg.inputBufferConfig.defaultWindowTicks = 4u;
    cfg.inputBufferConfig.defaultWindowNs = UINT64_C(100000000);
    R2D_IN_CHECK(sys.Initialize(cfg).IsOk());
    R2D_IN_CHECK(sys.SetSurface(MakeScreen(1u)).IsOk());

    // 1. Fail-closed validation on adapter Feed* and AnalogStickConfig boundaries.
    R2D_IN_CHECK(sys.FeedWheel(kNan, 0.0f, 100.0f, 100.0f, 10u).Code() == ErrorCode::InvalidArgument);
    R2D_IN_CHECK(sys.FeedWheel(0.0f, kPosInf, 100.0f, 100.0f, 11u).Code() == ErrorCode::InvalidArgument);
    R2D_IN_CHECK(sys.FeedTouch(EventKind::MouseMove, 10.0f, 10.0f, 1u, 12u).Code() == ErrorCode::InvalidArgument);
    R2D_IN_CHECK(sys.FeedPointerMove(kNan, 10.0f, 1u, 13u).Code() == ErrorCode::InvalidArgument);
    R2D_IN_CHECK(sys.FeedPointerButton(0u, true, 10.0f, 10.0f, 1u, 14u).Code() == ErrorCode::InvalidArgument);

    auto pad = sys.ConnectGamepad(20u);
    R2D_IN_CHECK(pad.IsOk());
    R2D_IN_CHECK(sys.FeedGamepadAxis(pad.Value(), 1u, kNan, 0.0f, 21u).Code() == ErrorCode::InvalidArgument);
    R2D_IN_CHECK(sys.FeedGamepadAxis(pad.Value(), 1u, 1.5f, 0.0f, 22u).Code() == ErrorCode::InvalidArgument);
    AnalogStickConfig badStick{};
    badStick.innerDeadzone = 0.9f;
    badStick.outerThreshold = 0.5f;
    R2D_IN_CHECK(sys.SetAnalogStickConfig(badStick).Code() == ErrorCode::InvalidArgument);
    R2D_IN_CHECK(sys.FeedGamepadStick(pad.Value(), 1u, 0.5f, 0.0f, badStick, 23u).Code() ==
                 ErrorCode::InvalidArgument);

    // Valid analog stick shaping & steady-state 0 allocations for rebind/buffer/combo/modal/world switch.
    AnalogStickConfig goodStick{};
    goodStick.innerDeadzone = 0.15f;
    goodStick.outerThreshold = 0.95f;
    goodStick.responseGamma = 2.0f;
    R2D_IN_CHECK(sys.SetAnalogStickConfig(goodStick).IsOk());
    const AnalogStickResult deadSample = sys.ShapeAnalogStick(Vec2{0.05f, 0.05f});
    const AnalogStickResult liveSample = sys.ShapeAnalogStick(Vec2{0.8f, 0.0f});
    R2D_IN_CHECK(deadSample.valid && deadSample.value.ApproxEquals({0.0f, 0.0f}));
    R2D_IN_CHECK(liveSample.valid && liveSample.value.x > 0.0f && liveSample.value.x <= 1.0f);
    R2D_IN_CHECK(sys.FeedGamepadStick(pad.Value(), 1u, 0.8f, 0.0f, 24u).IsOk());

    // Register combo pattern (2-step Jump -> Primary sequence) before measuring hot-path allocations.
    ComboPattern combo{};
    combo.comboId = 42u;
    combo.kind = ComboKind::Sequence;
    combo.stepCount = 2u;
    combo.steps[0] = kActionJump;
    combo.steps[1] = kActionPrimary;
    combo.maxTotalWindowNs = UINT64_C(500000000);
    R2D_IN_CHECK(sys.RegisterComboPattern(combo).IsOk() && sys.HasComboPattern(42u) && sys.ComboPatternCount() == 1u);

    // Transactional rebind rollback & commit (rebind Jump 103u from KeySpace to PhysicalKey::KeyQ, then back to KeySpace).
    const uint32_t kKeyQ = ControlCode(PhysicalKey::KeyQ);
    R2D_IN_CHECK(sys.BeginRebind().IsOk() && sys.IsRebindTransactionActive());
    RebindChange toQ{};
    toQ.stableBindingId = 103u;
    toQ.device = DeviceKind::Keyboard;
    toQ.primaryCode = kKeyQ;
    R2D_IN_CHECK(sys.StageRebind(toQ, RebindConflictPolicy::Reject).IsOk());
    sys.RollbackRebind();
    R2D_IN_CHECK(!sys.IsRebindTransactionActive() && sys.BindingCode(103u) == KeySpace);

    R2D_IN_CHECK(sys.BeginRebind().IsOk());
    R2D_IN_CHECK(sys.StageRebind(toQ, RebindConflictPolicy::Reject).IsOk());
    R2D_IN_CHECK(sys.CommitRebind().IsOk() && sys.BindingCode(103u) == kKeyQ);

    // Steady-state hot path: 0 heap allocations across HiLo feeds, combo, buffer/coyote, modal barrier, EnterWorld.
    const uint64_t allocsBefore = heap.TotalAllocationCount();
    const uint64_t deallocsBefore = heap.TotalDeallocationCount();

    // Tick 1: Jump press (now rebound to KeyQ!) -> recorded in ActionInputBuffer on CommitStep.
    R2D_IN_CHECK(sys.FeedKeyHiLo(kKeyQ, true, false, 0u, 0xFFFFFFF0u).IsOk());
    R2D_IN_CHECK(sys.PumpAndStep(1u).IsOk());
    R2D_IN_CHECK(sys.HasBufferedAction(kActionJump));

    // Tick 2: Primary press -> triggers combo 42! Also test coyote window consumption of Jump.
    R2D_IN_CHECK(sys.FeedKeyHiLo(kKeyQ, false, false, 1u, 0x00000010u).IsOk());
    R2D_IN_CHECK(sys.FeedKeyHiLo(KeyJ, true, false, 1u, 0x00000020u).IsOk());
    R2D_IN_CHECK(sys.PumpAndStep(2u).IsOk());
    R2D_IN_CHECK(sys.HasComboMatch(42u));
    BufferedActionEntry entry{};
    const uint64_t nowNs = sys.LastCommittedStepTimestampNs();
    R2D_IN_CHECK(sys.ConsumeWithCoyoteWindow(kActionJump, nowNs, UINT64_C(100000000), nowNs, UINT64_C(80000000),
                                             &entry) &&
                 entry.actionId == kActionJump);
    R2D_IN_CHECK(!sys.ConsumeBufferedAction(kActionJump));

    // DiscardCandidate restores buffered state cleanly.
    R2D_IN_CHECK(sys.FeedKey(kKeyQ, true, false, InputSystem2D::CombineHostUs(1u, 0x30u)).IsOk());
    R2D_IN_CHECK(sys.BeginStep(3u).IsOk());
    R2D_IN_CHECK(sys.DiscardCandidate().IsOk() && sys.StepPhase() == StepPhase::Idle);

    // Modal key barrier clears held keys and blocks IsKeyCurrentlyHeld while active.
    R2D_IN_CHECK(sys.FeedKey(KeyD, true, false, InputSystem2D::CombineHostUs(1u, 0x40u)).IsOk());
    R2D_IN_CHECK(sys.PumpAndStep(3u).IsOk() && sys.IsKeyCurrentlyHeld(KeyD));
    sys.SetModalKeyBarrier(true);
    R2D_IN_CHECK(!sys.IsKeyCurrentlyHeld(KeyD));
    R2D_IN_CHECK(sys.FeedKey(KeyA, true, false, InputSystem2D::CombineHostUs(1u, 0x50u)).IsOk());
    R2D_IN_CHECK(sys.PumpAndStep(4u).IsOk() && !sys.IsKeyCurrentlyHeld(KeyA));
    sys.SetModalKeyBarrier(false);

    // OnFocusLostHiLo + EnterWorld clears physical state, buffer, and combo matches cleanly.
    R2D_IN_CHECK(sys.OnFocusLostHiLo(1u, 0x60u).IsOk());
    R2D_IN_CHECK(sys.PumpAndStep(5u).IsOk() && sys.FocusLostCount() >= 1u);
    sys.EnterWorld(20u);
    R2D_IN_CHECK(!sys.AnyActionHeld() && !sys.HasBufferedAction(kActionPrimary));
    R2D_IN_CHECK(sys.DisconnectGamepad(pad.Value(), InputSystem2D::CombineHostUs(1u, 0x70u)).IsOk());

    R2D_IN_CHECK(heap.TotalAllocationCount() == allocsBefore && heap.TotalDeallocationCount() == deallocsBefore);
    hash = Mix64(hash ^ sys.BindingCode(103u) ^ sys.FocusLostCount() ^ entry.actionId);
    sys.Shutdown();
    return hash;
}

} // namespace

int main() {
    HeapAllocator heap;
    uint64_t overall = UINT64_C(0x4144415054455231);
    {
        overall = Mix64(overall ^ TestMappingPolicies(heap.Context()));
        overall = Mix64(overall ^ TestHiLoRollbackErrorsAndDevices(heap));
        TestScriptInputSnapshot(heap.Context());
        overall = Mix64(overall ^ TestRound6KeyCodesAndAdapterBinding(heap.Context()));
        overall = Mix64(overall ^ TestRound6RawEventsValidationAndOverflow(heap));
        overall = Mix64(overall ^ TestAdapterHardeningAndWave10Controls(heap));
        TestProfileCalibrationAndReplacement(heap);
    }
    R2D_IN_CHECK(heap.ActiveBytes() == 0u);
    R2D_IN_CHECK(heap.ActiveCount() == 0u);
    R2D_IN_CHECK(heap.InvalidDeallocationCount() == 0u);
    R2D_IN_CHECK(heap.CrossContextDeallocationCount() == 0u);
    printf("HARDEN_INPUT_ADAPTER_SUMMARY checks=%llu leaks=0 active_bytes=0 hot_allocs=0 overall_hash=%016llx\n",
           static_cast<unsigned long long>(g_checks), static_cast<unsigned long long>(overall));
    return 0;
}
