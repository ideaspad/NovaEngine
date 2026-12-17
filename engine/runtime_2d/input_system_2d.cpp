#include "input_system_2d.hpp"

namespace nova::runtime2d {
namespace {

[[nodiscard]] Error MakeInputError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("Runtime2D.Input"), StringView(message), position};
}

void BuildDefaultActionMap(FixedArray<input::ActionDef, 6>& actions,
                           FixedArray<input::InputBinding, 11>& bindings) noexcept {
    actions[0] = input::ActionDef{kActionMove, input::ActionValueType::Axis2D, input::AggregateMode::SumClamp, 0u};
    actions[1] = input::ActionDef{kActionJump, input::ActionValueType::Button, input::AggregateMode::MaxMagnitude, 4u};
    actions[2] =
        input::ActionDef{kActionPrimary, input::ActionValueType::Button, input::AggregateMode::MaxMagnitude, 2u};
    actions[3] =
        input::ActionDef{kActionSecondary, input::ActionValueType::Button, input::AggregateMode::MaxMagnitude, 2u};
    actions[4] = input::ActionDef{kActionPause, input::ActionValueType::Button, input::AggregateMode::MaxMagnitude, 0u};
    actions[5] =
        input::ActionDef{kActionPointer, input::ActionValueType::Pointer, input::AggregateMode::LastChanged, 0u};

    // WASD + Arrow keys for 2D movement (+X right, -X left, -Y up, +Y down)
    bindings[0] = input::InputBinding{101u, kActionMove, input::DeviceKind::Keyboard, KeyD, KeyA, KeyW, KeyS};
    bindings[1] =
        input::InputBinding{102u, kActionMove, input::DeviceKind::Keyboard, KeyRight, KeyLeft, KeyUp, KeyDown};

    // Jump (Space)
    bindings[2] = input::InputBinding{103u, kActionJump, input::DeviceKind::Keyboard, KeySpace};

    // Primary action (J, Z, Enter)
    bindings[3] = input::InputBinding{104u, kActionPrimary, input::DeviceKind::Keyboard, KeyJ};
    bindings[4] = input::InputBinding{105u, kActionPrimary, input::DeviceKind::Keyboard, KeyZ};
    bindings[5] = input::InputBinding{106u, kActionPrimary, input::DeviceKind::Keyboard, KeyEnter};

    // Secondary action (K, X)
    bindings[6] = input::InputBinding{107u, kActionSecondary, input::DeviceKind::Keyboard, KeyK};
    bindings[7] = input::InputBinding{108u, kActionSecondary, input::DeviceKind::Keyboard, KeyX};

    // Pause (Escape, P)
    bindings[8] = input::InputBinding{109u, kActionPause, input::DeviceKind::Keyboard, KeyEscape};
    bindings[9] = input::InputBinding{110u, kActionPause, input::DeviceKind::Keyboard, KeyP};

    // Pointer action (MouseLeft)
    bindings[10] = input::InputBinding{111u, kActionPointer, input::DeviceKind::Mouse, MouseLeft};
}

} // namespace

uint64_t InputSystem2D::ResolveHostUs(uint64_t hostUs) noexcept {
    if (hostUs == 0u) {
        m_lastHostUs = (m_lastHostUs <= UINT64_MAX - 100u) ? (m_lastHostUs + 100u) : UINT64_MAX;
        return m_lastHostUs;
    }
    // Forward real caller timestamps (including rollbacks) unmodified so RawQueue
    // observes clockResets and preserves monotonic relative time across 2^32 wraps.
    m_lastHostUs = hostUs;
    return hostUs;
}

void InputSystem2D::RecordError(Error err) noexcept {
    if (!err.IsOk()) {
        m_lastError = err;
    }
}

void InputSystem2D::CountCancelEdges(const input::ActionFrame* frame) noexcept {
    if (frame == nullptr) {
        return;
    }
    const Span<const input::Edge> edges = frame->Edges();
    for (size_t i = 0u; i < edges.Size(); ++i) {
        if (edges[i].kind == input::EdgeKind::Cancel) {
            ++m_synthesizedCancelEdges;
        }
    }
}

Result<void> InputSystem2D::Initialize(const InputSystemConfig& config) noexcept {
    Shutdown();
    m_lastError = Error{};
    if (!config.allocator.IsValid()) {
        const Error err = MakeInputError(ErrorCode::InvalidArgument, "invalid allocator", 1u);
        RecordError(err);
        return Result<void>::Failure(err);
    }

    const bool hasActions = !config.customActions.IsEmpty();
    const bool hasBindings = !config.customBindings.IsEmpty();
    if (hasActions != hasBindings) {
        const Error err = MakeInputError(ErrorCode::InvalidArgument,
                                         "incomplete custom mapping: actions and bindings must both be provided", 2u);
        RecordError(err);
        return Result<void>::Failure(err);
    }

    Result<void> mapRes{};
    switch (config.mappingPolicy) {
        case InputMappingPolicy::LegacyDefaultFallback:
            if (hasActions && hasBindings) {
                mapRes = m_actionMap.Load(config.allocator, config.customActions, config.customBindings);
            } else {
                FixedArray<input::ActionDef, 6> defaultActions{};
                FixedArray<input::InputBinding, 11> defaultBindings{};
                BuildDefaultActionMap(defaultActions, defaultBindings);
                mapRes = m_actionMap.Load(config.allocator, defaultActions.AsSpan(), defaultBindings.AsSpan());
            }
            break;
        case InputMappingPolicy::ExplicitRequired:
            if (!hasActions || !hasBindings) {
                const Error err = MakeInputError(ErrorCode::InvalidArgument,
                                                 "explicit mapping required; use ExplicitNoBindings for generic routing",
                                                 3u);
                RecordError(err);
                return Result<void>::Failure(err);
            }
            mapRes = m_actionMap.Load(config.allocator, config.customActions, config.customBindings);
            break;
        case InputMappingPolicy::ExplicitNoBindings:
            if (hasActions || hasBindings) {
                const Error err = MakeInputError(ErrorCode::InvalidArgument,
                                                 "ExplicitNoBindings forbids non-empty custom actions/bindings", 4u);
                RecordError(err);
                return Result<void>::Failure(err);
            }
            mapRes = m_actionMap.LoadEmpty(config.allocator);
            break;
        default: {
            const Error err = MakeInputError(ErrorCode::InvalidArgument, "unknown InputMappingPolicy", 5u);
            RecordError(err);
            return Result<void>::Failure(err);
        }
    }
    if (mapRes.IsErr()) {
        RecordError(mapRes.GetError());
        m_actionMap.Clear();
        return mapRes;
    }

    Result<void> initRes = m_router.Initialize(config.allocator, config.scope, m_actionMap, input::InputSource::Live,
                                               config.queueCapacity, config.routeHooks);
    if (initRes.IsErr()) {
        RecordError(initRes.GetError());
        m_actionMap.Clear();
        return initRes;
    }

    m_lastHostUs = 0u;
    m_routerTick = 0u;
    Result<input::DeviceId> kb = m_router.Connect(input::DeviceKind::Keyboard, 0u);
    if (kb.IsErr()) {
        RecordError(kb.GetError());
        Shutdown();
        return kb.GetError();
    }
    Result<input::DeviceId> mouse = m_router.Connect(input::DeviceKind::Mouse, 0u);
    if (mouse.IsErr()) {
        RecordError(mouse.GetError());
        Shutdown();
        return mouse.GetError();
    }
    Result<input::DeviceId> touch = m_router.Connect(input::DeviceKind::Touch, 0u);
    if (touch.IsErr()) {
        RecordError(touch.GetError());
        Shutdown();
        return touch.GetError();
    }

    m_mappingPolicy = config.mappingPolicy;
    m_keyboardDevice = kb.Value();
    m_mouseDevice = mouse.Value();
    m_touchDevice = touch.Value();
    m_lastFrame = nullptr;
    m_lastPointerLogical = Vec2{};
    m_pointerDown = false;
    m_focusLostCount = 0u;
    m_synthesizedCancelEdges = 0u;
    m_initialized = true;
    return Result<void>::Success();
}

void InputSystem2D::Shutdown() noexcept {
    m_router.Shutdown();
    m_actionMap.Clear();
    m_lastFrame = nullptr;
    m_keyboardDevice = input::DeviceId{};
    m_mouseDevice = input::DeviceId{};
    m_touchDevice = input::DeviceId{};
    m_lastPointerLogical = Vec2{};
    m_pointerDown = false;
    m_lastHostUs = 0u;
    m_routerTick = 0u;
    m_initialized = false;
}

Result<void> InputSystem2D::SetRouteHooks(input::RouteHooks hooks) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 10u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    Result<void> res = m_router.SetRouteHooks(hooks);
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::SetSurface(const camera::ScreenAdapter& adapter) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 2u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    Result<void> res = m_router.SetSurface(adapter);
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::FeedKey(uint32_t keyCode, bool down, bool repeat, uint64_t hostUs) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 3u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    input::HostEvent ev{};
    ev.device = m_keyboardDevice;
    ev.kind = down ? input::EventKind::Down : input::EventKind::Up;
    ev.code = keyCode;
    ev.repeat = repeat;
    Result<void> res = m_router.Collect(ev, ResolveHostUs(hostUs));
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::FeedKeyHiLo(uint32_t keyCode, bool down, bool repeat, uint32_t hostUsHi,
                                        uint32_t hostUsLo) noexcept {
    return FeedKey(keyCode, down, repeat, CombineHostUs(hostUsHi, hostUsLo));
}

Result<void> InputSystem2D::FeedPointerMove(float logicalX, float logicalY, uint64_t pointerId,
                                            uint64_t hostUs) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 4u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    m_lastPointerLogical = Vec2(logicalX, logicalY);
    input::HostEvent ev{};
    ev.device = m_mouseDevice;
    ev.kind = input::EventKind::MouseMove;
    ev.value = m_lastPointerLogical;
    ev.pointer = pointerId;
    Result<void> res = m_router.Collect(ev, ResolveHostUs(hostUs));
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::FeedPointerMoveHiLo(float logicalX, float logicalY, uint64_t pointerId,
                                                uint32_t hostUsHi, uint32_t hostUsLo) noexcept {
    return FeedPointerMove(logicalX, logicalY, pointerId, CombineHostUs(hostUsHi, hostUsLo));
}

Result<void> InputSystem2D::FeedPointerButton(uint32_t buttonCode, bool down, float logicalX, float logicalY,
                                              uint64_t pointerId, uint64_t hostUs) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 5u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    m_lastPointerLogical = Vec2(logicalX, logicalY);
    m_pointerDown = down;
    input::HostEvent ev{};
    ev.device = m_mouseDevice;
    ev.kind = down ? input::EventKind::Down : input::EventKind::Up;
    ev.code = buttonCode;
    ev.value = m_lastPointerLogical;
    ev.pointer = pointerId;
    Result<void> res = m_router.Collect(ev, ResolveHostUs(hostUs));
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::FeedPointerButtonHiLo(uint32_t buttonCode, bool down, float logicalX, float logicalY,
                                                  uint64_t pointerId, uint32_t hostUsHi,
                                                  uint32_t hostUsLo) noexcept {
    return FeedPointerButton(buttonCode, down, logicalX, logicalY, pointerId, CombineHostUs(hostUsHi, hostUsLo));
}

Result<void> InputSystem2D::FeedTouch(input::EventKind kind, float logicalX, float logicalY, uint64_t pointerId,
                                      uint64_t hostUs, uint32_t code) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 11u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    if (kind != input::EventKind::Down && kind != input::EventKind::TouchMove && kind != input::EventKind::Up &&
        kind != input::EventKind::Cancel) {
        const Error err = MakeInputError(ErrorCode::InvalidArgument, "invalid touch event kind", 12u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    m_lastPointerLogical = Vec2(logicalX, logicalY);
    if (kind == input::EventKind::Down) {
        m_pointerDown = true;
    } else if (kind == input::EventKind::Up || kind == input::EventKind::Cancel) {
        m_pointerDown = false;
    }
    input::HostEvent ev{};
    ev.device = m_touchDevice;
    ev.kind = kind;
    ev.code = code;
    ev.value = m_lastPointerLogical;
    ev.pointer = pointerId;
    Result<void> res = m_router.Collect(ev, ResolveHostUs(hostUs));
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::FeedTouchHiLo(input::EventKind kind, float logicalX, float logicalY, uint64_t pointerId,
                                          uint32_t hostUsHi, uint32_t hostUsLo, uint32_t code) noexcept {
    return FeedTouch(kind, logicalX, logicalY, pointerId, CombineHostUs(hostUsHi, hostUsLo), code);
}

Result<void> InputSystem2D::FeedPointerCancel(uint64_t pointerId, float logicalX, float logicalY, uint64_t hostUs,
                                              bool isTouch, uint32_t code) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 13u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    m_pointerDown = false;
    input::HostEvent ev{};
    ev.device = isTouch ? m_touchDevice : m_mouseDevice;
    ev.kind = input::EventKind::Cancel;
    ev.code = code;
    ev.value = Vec2(logicalX, logicalY);
    ev.pointer = pointerId;
    Result<void> res = m_router.Collect(ev, ResolveHostUs(hostUs));
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::FeedPointerCancelHiLo(uint64_t pointerId, float logicalX, float logicalY,
                                                  uint32_t hostUsHi, uint32_t hostUsLo, bool isTouch,
                                                  uint32_t code) noexcept {
    return FeedPointerCancel(pointerId, logicalX, logicalY, CombineHostUs(hostUsHi, hostUsLo), isTouch, code);
}

Result<input::DeviceId> InputSystem2D::ConnectGamepad(uint64_t hostUs) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 14u);
        RecordError(err);
        return err;
    }
    Result<input::DeviceId> res = m_router.Connect(input::DeviceKind::Gamepad, ResolveHostUs(hostUs));
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::DisconnectGamepad(input::DeviceId device, uint64_t hostUs) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 15u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    input::HostEvent ev{};
    ev.device = device;
    ev.kind = input::EventKind::Disconnect;
    Result<void> res = m_router.Collect(ev, ResolveHostUs(hostUs));
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::FeedGamepadButton(input::DeviceId device, uint32_t code, bool down,
                                              uint64_t hostUs) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 16u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    input::HostEvent ev{};
    ev.device = device;
    ev.kind = down ? input::EventKind::Down : input::EventKind::Up;
    ev.code = code;
    Result<void> res = m_router.Collect(ev, ResolveHostUs(hostUs));
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::FeedGamepadAxis(input::DeviceId device, uint32_t code, float x, float y,
                                            uint64_t hostUs) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 17u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    input::HostEvent ev{};
    ev.device = device;
    ev.kind = input::EventKind::Axis;
    ev.code = code;
    ev.value = Vec2(x, y);
    Result<void> res = m_router.Collect(ev, ResolveHostUs(hostUs));
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::OnFocusLost(uint64_t hostUs) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 6u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    m_pointerDown = false;
    ++m_focusLostCount;
    Result<void> res = m_router.OnFocusLost(ResolveHostUs(hostUs));
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::OnFocusLostHiLo(uint32_t hostUsHi, uint32_t hostUsLo) noexcept {
    return OnFocusLost(CombineHostUs(hostUsHi, hostUsLo));
}

Result<void> InputSystem2D::OnHostSuspend(uint64_t hostUs, bool latchHeldControls) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 18u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    m_pointerDown = false;
    ++m_focusLostCount;
    Result<void> res = m_router.OnHostSuspend(ResolveHostUs(hostUs), latchHeldControls);
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::OnHostSuspendHiLo(uint32_t hostUsHi, uint32_t hostUsLo, bool latchHeldControls) noexcept {
    return OnHostSuspend(CombineHostUs(hostUsHi, hostUsLo), latchHeldControls);
}

Result<void> InputSystem2D::CancelTarget(uint64_t target) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 19u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    Result<void> res = m_router.CancelTarget(target);
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::CancelCapture(input::DeviceId device, uint64_t pointerId) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 20u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    Result<void> res = m_router.CancelCapture(device, pointerId);
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::CancelAllCaptures(bool uiOnly) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 21u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    if (!uiOnly) {
        m_pointerDown = false;
    }
    Result<void> res = m_router.CancelAllCaptures(uiOnly);
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::PumpOnly() noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 9u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    Result<void> res = m_router.Pump();
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::StageUiCommand(const input::UiCommandRecord& command) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 22u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    Result<void> res = m_router.StageUiCommand(command);
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<const input::ActionFrame*> InputSystem2D::BeginStep(uint64_t simTick) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 23u);
        RecordError(err);
        return Result<const input::ActionFrame*>::Failure(err);
    }
    Result<const input::ActionFrame*> begun = m_router.BeginStep(simTick);
    if (begun.IsErr()) {
        RecordError(begun.GetError());
    }
    return begun;
}

Result<const input::ActionFrame*> InputSystem2D::CommitStep(uint64_t simTick) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 24u);
        RecordError(err);
        return Result<const input::ActionFrame*>::Failure(err);
    }
    Result<const input::ActionFrame*> committed = m_router.CommitStep(simTick);
    if (committed.IsErr()) {
        RecordError(committed.GetError());
        return committed;
    }
    m_routerTick = m_router.Tick();
    m_lastFrame = committed.Value();
    CountCancelEdges(m_lastFrame);
    return committed;
}

Result<void> InputSystem2D::RollbackStep(uint64_t simTick) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 25u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    Result<void> res = m_router.RollbackStep(simTick);
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::DiscardCandidate() noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 26u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    Result<void> res = m_router.DiscardCandidate();
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<const input::ActionFrame*> InputSystem2D::PumpAndStep(uint64_t /*simTick*/) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 7u);
        RecordError(err);
        return Result<const input::ActionFrame*>::Failure(err);
    }
    const uint64_t routerTick = m_router.Tick() + 1u;
    Result<const input::ActionFrame*> stepped = m_router.Step(routerTick);
    if (stepped.IsErr()) {
        RecordError(stepped.GetError());
        return stepped.GetError();
    }
    m_routerTick = m_router.Tick();
    m_lastFrame = stepped.Value();
    CountCancelEdges(m_lastFrame);
    return stepped;
}

SimulationInput InputSystem2D::BuildSimulationInput(uint64_t simTick, float fixedDt,
                                                    bool uiActionTriggered) const noexcept {
    SimulationInput out{};
    out.simTick = simTick;
    out.fixedDt = fixedDt;
    out.pointerLogical = m_lastPointerLogical;
    out.pointerDown = m_pointerDown;
    out.uiActionTriggered = uiActionTriggered;
    const input::ActionFrame* frame =
        (m_router.Phase() == input::StepPhase::CandidateOpen) ? m_router.CandidateFrame() : m_lastFrame;
    if (frame == nullptr) {
        return out;
    }

    if (const input::ActionSnapshot* mv = frame->Find(kActionMove)) {
        out.move = mv->Value();
    }
    if (const input::ActionSnapshot* jp = frame->Find(kActionJump)) {
        out.jumpHeld = jp->held;
        out.jumpJustPressed = jp->justPressed;
        out.jumpBuffered = jp->buffered;
    }
    if (const input::ActionSnapshot* pri = frame->Find(kActionPrimary)) {
        out.primaryHeld = pri->held;
        out.primaryJustPressed = pri->justPressed;
    }
    if (const input::ActionSnapshot* sec = frame->Find(kActionSecondary)) {
        out.secondaryHeld = sec->held;
        out.secondaryJustPressed = sec->justPressed;
    }
    if (const input::ActionSnapshot* ptr = frame->Find(kActionPointer)) {
        if (ptr->held) {
            out.pointerLogical = ptr->Value();
            out.pointerDown = true;
        }
    }
    return out;
}

bool InputSystem2D::ConsumeBuffered(input::ActionId action) noexcept {
    return m_initialized && m_router.ConsumeBuffered(action);
}

bool InputSystem2D::ConsumeNextUiCommand(input::UiCommandRecord& outCommand) noexcept {
    return m_initialized && m_router.ConsumeNextUiCommand(outCommand);
}

Result<input::ContextToken> InputSystem2D::PushContext(input::InputContext ctx) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 8u);
        RecordError(err);
        return Result<input::ContextToken>::Failure(err);
    }
    Result<input::ContextToken> res = m_router.PushContext(ctx);
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

void InputSystem2D::PopContext(input::ContextToken& token) noexcept {
    if (m_initialized) {
        m_router.PopContext(token);
    }
}

bool InputSystem2D::AnyActionHeld() const noexcept {
    const input::ActionFrame* frame =
        (m_router.Phase() == input::StepPhase::CandidateOpen) ? m_router.CandidateFrame() : m_lastFrame;
    if (frame == nullptr) {
        return false;
    }
    const Span<const input::ActionSnapshot> actions = frame->Actions();
    for (size_t i = 0u; i < actions.Size(); ++i) {
        if (actions[i].held) {
            return true;
        }
    }
    return false;
}

} // namespace nova::runtime2d
