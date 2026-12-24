#include "input_system_2d.hpp"

namespace nova::runtime2d {
namespace {

[[nodiscard]] Error MakeInputError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("Runtime2D.Input"), StringView(message), position};
}

void BuildDefaultActionMap(FixedArray<input::ActionDef, 6>& actions,
                           FixedArray<input::InputBinding, 10>& bindings) noexcept {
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

    // Pause (Escape only; KeyP hijack removed per RFC-0012 Pillar 5/6)
    bindings[8] = input::InputBinding{109u, kActionPause, input::DeviceKind::Keyboard, KeyEscape};

    // Pointer action (MouseLeft)
    bindings[9] = input::InputBinding{111u, kActionPointer, input::DeviceKind::Mouse, MouseLeft};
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

uint64_t InputSystem2D::ComputeStepTimestampNs(uint64_t tick) const noexcept {
    if (tick == 0u) {
        return 0u;
    }
    const uint64_t stepNs = m_stepDurationNs > 0u ? m_stepDurationNs : kDefaultStepDurationNs;
    if (tick > UINT64_MAX / stepNs) {
        return UINT64_MAX;
    }
    return tick * stepNs;
}

uint64_t InputSystem2D::CurrentBufferTick() const noexcept {
    if (!m_initialized) {
        return 0u;
    }
    if (StepPhase() == input::StepPhase::CandidateOpen) {
        if (const input::ActionFrame* cand = CandidateFrame()) {
            return cand->Tick();
        }
    }
    return m_lastCommittedTick;
}

bool InputSystem2D::IsGamepadAxis2DBinding(uint32_t code) const noexcept {
    if (!m_initialized || code == 0u) {
        return false;
    }
    const Span<const input::InputBinding> bindings = m_router.Bindings();
    const Span<const input::ActionDef> actions = m_actionMap.Actions();
    for (size_t i = 0u; i < bindings.Size(); ++i) {
        const input::InputBinding& b = bindings[i];
        if (b.device == input::DeviceKind::Gamepad && b.primaryCode == code && b.negativeCode == 0u) {
            const uint32_t actionIdx = m_actionMap.ActionIndex(b.actionId);
            if (actionIdx != UINT32_MAX && actionIdx < actions.Size() &&
                actions[actionIdx].type == input::ActionValueType::Axis2D) {
                return true;
            }
        }
    }
    return false;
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
    if (!input::IsValidAnalogStickConfig(config.analogStickConfig)) {
        const Error err = MakeInputError(ErrorCode::InvalidArgument, "invalid analog stick config", 6u);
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
                FixedArray<input::InputBinding, 10> defaultBindings{};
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
                                               config.queueCapacity, TrackingHooks(config.routeHooks));
    if (initRes.IsErr()) {
        RecordError(initRes.GetError());
        m_actionMap.Clear();
        return initRes;
    }

    m_lastHostUs = 0u;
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

    m_consumer = config.routeHooks;
    m_mappingPolicy = config.mappingPolicy;
    m_keyboardDevice = kb.Value();
    m_mouseDevice = mouse.Value();
    m_touchDevice = touch.Value();
    m_lastFrame = nullptr;
    m_lastPointerLogical = Vec2{};
    ClearTrackedPhysicalState();
    m_focusLostCount = 0u;
    m_synthesizedCancelEdges = 0u;
    m_analogStickConfig = config.analogStickConfig;
    m_analogStickShapingEnabled = true;
    m_actionBuffer = input::ActionInputBuffer(config.inputBufferConfig);
    m_actionBufferSnapshot = input::ActionInputBuffer(config.inputBufferConfig);
    m_hasActionBufferSnapshot = false;
    m_comboMatcher.Clear();
    m_lastComboMatchCount = 0u;
    m_stepDurationNs = config.stepDurationNs > 0u ? config.stepDurationNs : kDefaultStepDurationNs;
    m_lastCommittedTick = 0u;
    m_lastCommittedTimestampNs = 0u;
    m_initialized = true;
    return Result<void>::Success();
}

// Only the router knows whether a sample was accepted, consumed by UI, or queued
// for a later tick. Observe its callbacks so a retry sees exactly the same inputs.
input::RouteHooks InputSystem2D::TrackingHooks(input::RouteHooks consumer) noexcept {
    input::RouteHooks hooks{};
    hooks.context = this;
    if (consumer.hitTest) {
        hooks.hitTest = [](void* ctx, Vec2 pos) {
            auto& sink = static_cast<InputSystem2D*>(ctx)->m_consumer;
            return sink.hitTest(sink.context, pos);
        };
    }
    hooks.record = [](void* ctx, const input::RawEvent& raw) {
        auto& self = *static_cast<InputSystem2D*>(ctx);
        self.TrackRaw(raw);
        if (self.m_consumer.record) {
            self.m_consumer.record(self.m_consumer.context, raw);
        }
    };
    hooks.pointer = [](void* ctx, const input::PointerEvent& event) {
        auto& self = *static_cast<InputSystem2D*>(ctx);
        self.TrackPointer(event);
        if (self.m_consumer.pointer) {
            self.m_consumer.pointer(self.m_consumer.context, event);
        }
    };
    if (consumer.emitUiCommand) {
        hooks.emitUiCommand = [](void* ctx, const input::PointerEvent& event, input::UiCommandRecord& command) {
            auto& sink = static_cast<InputSystem2D*>(ctx)->m_consumer;
            return sink.emitUiCommand(sink.context, event, command);
        };
    }
    return hooks;
}

void InputSystem2D::TrackRaw(const input::RawEvent& raw) noexcept {
    const auto& e = raw.event;
    if (e.kind == input::EventKind::FocusLost || e.kind == input::EventKind::Resync) {
        ClearTrackedPhysicalState();
        ClearInputBuffer();
        ResetComboState();
        m_hasActionBufferSnapshot = false;
        if (e.kind == input::EventKind::FocusLost) {
            ++m_focusLostCount;
        }
    } else if (!m_modalKeyBarrier && e.device == m_keyboardDevice && !e.repeat && e.code < kMaxTrackedKeys) {
        const uint64_t bit = UINT64_C(1) << (e.code & 63u);
        if (e.kind == input::EventKind::Down && !m_router.KeyDown(e.device, e.code)) {
            m_heldKeysBitmap[e.code >> 6u] |= bit;
        } else if (e.kind == input::EventKind::Up || e.kind == input::EventKind::Cancel) {
            m_heldKeysBitmap[e.code >> 6u] &= ~bit;
        }
    } else if (e.device == m_mouseDevice || e.device == m_touchDevice) {
        m_rawPointerLogical = e.value;
        if (e.kind == input::EventKind::MouseMove) {
            m_mouseHovered = false;
        }
    }
}

void InputSystem2D::TrackPointer(const input::PointerEvent& event) noexcept {
    if (event.target || event.kind == input::EventKind::Wheel) {
        return;
    }
    const bool canceled = event.kind == input::EventKind::Cancel;
    if (event.device == m_touchDevice) {
        UpdateTrackedTouch(event.kind, event.pointer, m_rawPointerLogical);
    } else if (event.device == m_mouseDevice) {
        if (!canceled) {
            m_lastPointerLogical = m_rawPointerLogical;
            m_mouseHovered = true;
        }
        const bool down = event.kind == input::EventKind::Down;
        if (down || canceled || event.kind == input::EventKind::Up) {
            if (event.code == MouseLeft) {
                m_primaryPressed = !canceled && (m_primaryPressed || (down && !m_primaryMouseDown));
                m_primaryMouseDown = down;
            } else if (event.code == MouseRight) {
                m_secondaryPressed = !canceled && (m_secondaryPressed || (down && !m_secondaryMouseDown));
                m_secondaryMouseDown = down;
            } else if (event.code == input::ControlCode(input::PhysicalKey::MouseMiddle)) {
                m_middleMouseDown = down;
            }
        }
    }
    m_pointerDown = m_activeTouchCount > 0u || m_primaryMouseDown || m_secondaryMouseDown || m_middleMouseDown;
}

void InputSystem2D::EnterWorld(uint64_t world) noexcept {
    if (!m_initialized || !world || m_router.MemoryReport().scope.world == world) {
        return;
    }
    m_router.EnterWorld(world);
    ClearTrackedPhysicalState();
    ClearInputBuffer();
    ResetComboState();
    m_hasActionBufferSnapshot = false;
    m_lastPointerLogical = m_rawPointerLogical = {};
}
void InputSystem2D::ClearStepEdges() noexcept {
    m_primaryPressed = false;
    m_secondaryPressed = false;
    m_stepWheelDelta = {};
    for (uint32_t i = 0u; i < m_activeTouchCount; ++i) {
        m_activeTouches[i].justPressed = false;
    }
}

void InputSystem2D::ClearPointerDown() noexcept {
    ClearStepEdges();
    m_pointerDown = false;
    m_primaryMouseDown = false;
    m_secondaryMouseDown = false;
    m_middleMouseDown = false;
    m_activeTouchCount = 0u;
}

void InputSystem2D::ClearTrackedPhysicalState() noexcept {
    ClearPointerDown();
    m_mouseHovered = false;
    for (auto& bits : m_heldKeysBitmap) {
        bits = 0u;
    }
}

void InputSystem2D::UpdateTrackedTouch(input::EventKind kind, uint64_t pointerId, Vec2 pos) noexcept {
    uint32_t idx = m_activeTouchCount;
    for (uint32_t i = 0u; i < m_activeTouchCount; ++i) {
        if (m_activeTouches[i].pointerId == pointerId) {
            idx = i;
            break;
        }
    }
    if (kind == input::EventKind::Down || kind == input::EventKind::TouchMove) {
        if (idx < m_activeTouchCount) {
            m_activeTouches[idx].logicalPos = pos;
            m_activeTouches[idx].active = true;
        } else if (kind == input::EventKind::Down && m_activeTouchCount < kMaxTrackedTouches) {
            while (idx && m_activeTouches[idx - 1u].pointerId > pointerId) {
                m_activeTouches[idx] = m_activeTouches[idx - 1u];
                --idx;
            }
            m_activeTouches[idx] = TrackedTouch{pointerId, pos, true, true};
            ++m_activeTouchCount;
        }
    } else if (kind == input::EventKind::Up || kind == input::EventKind::Cancel) {
        if (idx < m_activeTouchCount) {
            for (uint32_t j = idx + 1u; j < m_activeTouchCount; ++j) {
                m_activeTouches[j - 1u] = m_activeTouches[j];
            }
            m_activeTouches[--m_activeTouchCount] = TrackedTouch{};
        }
    }
}

bool InputSystem2D::IsKeyCurrentlyHeld(uint32_t keyCode) const noexcept {
    if (keyCode >= kMaxTrackedKeys) {
        return false;
    }
    return ((m_heldKeysBitmap[keyCode >> 6u] >> (keyCode & 63u)) & UINT64_C(1)) != 0u;
}

void InputSystem2D::SetModalKeyBarrier(bool active) noexcept {
    m_modalKeyBarrier = active;
    for (auto& bits : m_heldKeysBitmap) {
        bits = 0u;
    }
    ClearInputBuffer();
    ResetComboState();
}

void InputSystem2D::Shutdown() noexcept {
    m_modalKeyBarrier = false;
    m_router.Shutdown();
    m_consumer = {};
    m_actionMap.Clear();
    m_lastFrame = nullptr;
    m_keyboardDevice = input::DeviceId{};
    m_mouseDevice = input::DeviceId{};
    m_touchDevice = input::DeviceId{};
    m_lastPointerLogical = Vec2{};
    ClearTrackedPhysicalState();
    m_lastHostUs = 0u;
    m_analogStickConfig = input::AnalogStickConfig{};
    m_analogStickShapingEnabled = true;
    m_actionBuffer.Clear();
    m_actionBufferSnapshot.Clear();
    m_hasActionBufferSnapshot = false;
    m_comboMatcher.Clear();
    m_lastComboMatchCount = 0u;
    m_stepDurationNs = kDefaultStepDurationNs;
    m_lastCommittedTick = 0u;
    m_lastCommittedTimestampNs = 0u;
    m_initialized = false;
}

Result<void> InputSystem2D::SetRouteHooks(input::RouteHooks hooks) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 10u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    Result<void> res = m_router.SetRouteHooks(TrackingHooks(hooks));
    if (res.IsOk()) {
        m_consumer = hooks;
    }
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
    return FeedKeyWithModifiers(keyCode, down, repeat, 0u, hostUs);
}

Result<void> InputSystem2D::FeedKeyHiLo(uint32_t keyCode, bool down, bool repeat, uint32_t hostUsHi,
                                        uint32_t hostUsLo) noexcept {
    return FeedKeyWithModifiers(keyCode, down, repeat, 0u, CombineHostUs(hostUsHi, hostUsLo));
}

Result<void> InputSystem2D::FeedKeyWithModifiers(uint32_t keyCode, bool down, bool repeat, uint32_t modifiers,
                                                 uint64_t hostUs) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 3u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    if ((modifiers & ~uint32_t(input::kModAll)) != 0u) {
        const Error err = MakeInputError(ErrorCode::InvalidArgument, "unknown keyboard modifier", 3u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    input::HostEvent ev{};
    ev.device = m_keyboardDevice;
    ev.kind = down ? input::EventKind::Down : input::EventKind::Up;
    ev.code = keyCode;
    // Only Down can be a repeat. Some hosts retain a repeat count on release.
    ev.repeat = down && repeat;
    ev.modifiers = static_cast<uint8_t>(modifiers & 0xFFu);
    Result<void> res = m_router.Collect(ev, ResolveHostUs(hostUs));
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::FeedKeyWithModifiersHiLo(uint32_t keyCode, bool down, bool repeat, uint32_t modifiers,
                                                     uint32_t hostUsHi, uint32_t hostUsLo) noexcept {
    return FeedKeyWithModifiers(keyCode, down, repeat, modifiers, CombineHostUs(hostUsHi, hostUsLo));
}

Result<void> InputSystem2D::FeedWheel(float deltaX, float deltaY, float logicalX, float logicalY,
                                      uint64_t hostUs) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 27u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    if (!isfinite(deltaX) || !isfinite(deltaY)) {
        const Error err = MakeInputError(ErrorCode::InvalidArgument, "invalid wheel delta", 27u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    // Wheel coordinates can differ from the previous hover, e.g. after a layout change.
    auto move = FeedPointerMove(logicalX, logicalY, 1u, hostUs);
    if (!move) {
        return move;
    }
    input::HostEvent ev{};
    ev.device = m_mouseDevice;
    ev.kind = input::EventKind::Wheel;
    ev.value = Vec2(deltaX, deltaY);
    ev.pointer = 1u;
    Result<void> res = m_router.Collect(ev, ResolveHostUs(hostUs));
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::FeedWheelHiLo(float deltaX, float deltaY, float logicalX, float logicalY,
                                          uint32_t hostUsHi, uint32_t hostUsLo) noexcept {
    return FeedWheel(deltaX, deltaY, logicalX, logicalY, CombineHostUs(hostUsHi, hostUsLo));
}

Result<void> InputSystem2D::FeedPointerMove(float logicalX, float logicalY, uint64_t pointerId,
                                            uint64_t hostUs) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 4u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    input::HostEvent ev{};
    ev.device = m_mouseDevice;
    ev.kind = input::EventKind::MouseMove;
    ev.value = Vec2(logicalX, logicalY);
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
    input::HostEvent ev{};
    ev.device = m_mouseDevice;
    ev.kind = down ? input::EventKind::Down : input::EventKind::Up;
    ev.code = buttonCode;
    ev.value = Vec2(logicalX, logicalY);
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
    input::HostEvent ev{};
    ev.device = m_touchDevice;
    ev.kind = kind;
    ev.code = code;
    ev.value = Vec2(logicalX, logicalY);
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
    if (!isfinite(x) || !isfinite(y)) {
        const Error err = MakeInputError(ErrorCode::InvalidArgument, "non-finite gamepad axis input", 17u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    Vec2 value(x, y);
    if (m_analogStickShapingEnabled && IsGamepadAxis2DBinding(code)) {
        const input::AnalogStickResult shaped = input::ShapeAnalogStick2D(value, m_analogStickConfig);
        if (!shaped.valid) {
            const Error err = MakeInputError(ErrorCode::InvalidArgument, "invalid gamepad stick shaping input", 17u);
            RecordError(err);
            return Result<void>::Failure(err);
        }
        value = shaped.value;
    }
    input::HostEvent ev{};
    ev.device = device;
    ev.kind = input::EventKind::Axis;
    ev.code = code;
    ev.value = value;
    Result<void> res = m_router.Collect(ev, ResolveHostUs(hostUs));
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::SetAnalogStickConfig(const input::AnalogStickConfig& config) noexcept {
    if (!input::IsValidAnalogStickConfig(config)) {
        const Error err = MakeInputError(ErrorCode::InvalidArgument, "invalid analog stick config", 28u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    m_analogStickConfig = config;
    return Result<void>::Success();
}

input::AnalogStickResult InputSystem2D::ShapeAnalogStick(Vec2 rawInput) const noexcept {
    return input::ShapeAnalogStick2D(rawInput, m_analogStickConfig);
}

input::AnalogStickResult InputSystem2D::ShapeAnalogStick(Vec2 rawInput,
                                                         const input::AnalogStickConfig& config) noexcept {
    return input::ShapeAnalogStick2D(rawInput, config);
}

Result<void> InputSystem2D::FeedGamepadStick(input::DeviceId device, uint32_t code, float rawX, float rawY,
                                             uint64_t hostUs) noexcept {
    return FeedGamepadStick(device, code, rawX, rawY, m_analogStickConfig, hostUs);
}

Result<void> InputSystem2D::FeedGamepadStick(input::DeviceId device, uint32_t code, float rawX, float rawY,
                                             const input::AnalogStickConfig& config, uint64_t hostUs) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 29u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    const input::AnalogStickResult shaped = input::ShapeAnalogStick2D(Vec2(rawX, rawY), config);
    if (!shaped.valid) {
        const Error err = MakeInputError(ErrorCode::InvalidArgument, "invalid analog stick input or config", 29u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    input::HostEvent ev{};
    ev.device = device;
    ev.kind = input::EventKind::Axis;
    ev.code = code;
    ev.value = shaped.value;
    Result<void> res = m_router.Collect(ev, ResolveHostUs(hostUs));
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::BeginRebind() noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 30u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    Result<void> res = m_router.BeginRebind();
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<input::RebindConflictInfo> InputSystem2D::StageRebind(const input::RebindChange& change,
                                                             input::RebindConflictPolicy policy) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 31u);
        RecordError(err);
        return Result<input::RebindConflictInfo>::Failure(err);
    }
    Result<input::RebindConflictInfo> res = m_router.StageRebind(change, policy);
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::CommitRebind() noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 32u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    Result<void> res = m_router.CommitRebind();
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

void InputSystem2D::RollbackRebind() noexcept {
    if (m_initialized) {
        m_router.RollbackRebind();
    }
}

bool InputSystem2D::IsRebindTransactionActive() const noexcept {
    return m_initialized && m_router.IsRebindTransactionActive();
}

Result<void> InputSystem2D::RegisterProfile(StringView name, Span<const input::InputBinding> bindings) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 33u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    Result<void> res = m_router.RegisterProfile(name, bindings);
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::UnregisterProfile(StringView name) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 34u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    Result<void> res = m_router.UnregisterProfile(name);
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<void> InputSystem2D::SwitchProfile(StringView name) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 35u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    Result<void> res = m_router.SwitchProfile(name);
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

StringView InputSystem2D::ActiveProfile() const noexcept {
    return m_initialized ? m_router.ActiveProfile() : StringView{};
}

bool InputSystem2D::HasProfile(StringView name) const noexcept {
    return m_initialized && m_router.HasProfile(name);
}

uint32_t InputSystem2D::ProfileCount() const noexcept {
    return m_initialized ? m_router.ProfileCount() : 0u;
}

Span<const input::InputBinding> InputSystem2D::ActiveBindings() const noexcept {
    return m_initialized ? m_router.Bindings() : Span<const input::InputBinding>{};
}

uint32_t InputSystem2D::BindingCode(input::BindingId id) const noexcept {
    return m_initialized ? m_router.BindingCode(id) : 0u;
}

void InputSystem2D::ConfigureInputBuffer(const input::ActionInputBufferConfig& config) noexcept {
    m_actionBuffer.SetDefaultWindowNs(config.defaultWindowNs);
    m_actionBuffer.SetDefaultWindowTicks(config.defaultWindowTicks);
    m_actionBufferSnapshot.SetDefaultWindowNs(config.defaultWindowNs);
    m_actionBufferSnapshot.SetDefaultWindowTicks(config.defaultWindowTicks);
}

void InputSystem2D::ClearInputBuffer() noexcept {
    m_actionBuffer.Clear();
    m_actionBufferSnapshot.Clear();
}

void InputSystem2D::ClearBufferedAction(input::ActionId action) noexcept {
    m_actionBuffer.ClearAction(action);
}

void InputSystem2D::SetStepDurationNs(uint64_t durationNs) noexcept {
    m_stepDurationNs = durationNs > 0u ? durationNs : kDefaultStepDurationNs;
}

bool InputSystem2D::HasBufferedAction(input::ActionId action) const noexcept {
    const uint64_t tick = CurrentBufferTick();
    if (tick == 0u) {
        return false;
    }
    return m_actionBuffer.HasBufferedActionAtTick(action, tick);
}

bool InputSystem2D::HasBufferedActionNs(input::ActionId action, uint64_t nowNs, uint64_t windowNs) const noexcept {
    return m_initialized && m_actionBuffer.HasBufferedAction(action, nowNs, windowNs);
}

bool InputSystem2D::HasBufferedActionAtTick(input::ActionId action, uint64_t currentTick,
                                            uint32_t windowTicks) const noexcept {
    return m_initialized && m_actionBuffer.HasBufferedActionAtTick(action, currentTick, windowTicks);
}

bool InputSystem2D::ConsumeBufferedAction(input::ActionId action, input::BufferedActionEntry* outEntry) noexcept {
    if (!m_initialized || StepPhase() == input::StepPhase::RollbackPendingRetry) {
        return false;
    }
    const uint64_t tick = CurrentBufferTick();
    if (tick == 0u) {
        return false;
    }
    return m_actionBuffer.ConsumeBufferedActionAtTick(action, tick, outEntry);
}

bool InputSystem2D::ConsumeBufferedActionNs(input::ActionId action, uint64_t nowNs, uint64_t windowNs,
                                            input::BufferedActionEntry* outEntry) noexcept {
    if (!m_initialized || StepPhase() == input::StepPhase::RollbackPendingRetry) {
        return false;
    }
    return m_actionBuffer.ConsumeBufferedAction(action, nowNs, windowNs, outEntry);
}

bool InputSystem2D::ConsumeBufferedActionAtTick(input::ActionId action, uint64_t currentTick, uint32_t windowTicks,
                                                input::BufferedActionEntry* outEntry) noexcept {
    if (!m_initialized || StepPhase() == input::StepPhase::RollbackPendingRetry) {
        return false;
    }
    return m_actionBuffer.ConsumeBufferedActionAtTick(action, currentTick, windowTicks, outEntry);
}

bool InputSystem2D::ConsumeWithCoyoteWindow(input::ActionId action, uint64_t nowNs, uint64_t bufferWindowNs,
                                            uint64_t lastEligibleNs, uint64_t coyoteWindowNs,
                                            input::BufferedActionEntry* outEntry) noexcept {
    if (!m_initialized || StepPhase() == input::StepPhase::RollbackPendingRetry) {
        return false;
    }
    return m_actionBuffer.ConsumeWithCoyoteWindow(action, nowNs, bufferWindowNs, lastEligibleNs, coyoteWindowNs,
                                                  outEntry);
}

Result<void> InputSystem2D::RegisterComboPattern(const input::ComboPattern& pattern) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 36u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
    Result<void> res = m_comboMatcher.RegisterPattern(pattern);
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

bool InputSystem2D::UnregisterComboPattern(input::ComboId comboId) noexcept {
    if (!m_initialized) {
        return false;
    }
    return m_comboMatcher.UnregisterPattern(comboId);
}

bool InputSystem2D::HasComboPattern(input::ComboId comboId) const noexcept {
    return m_initialized && m_comboMatcher.HasPattern(comboId);
}

uint32_t InputSystem2D::ComboPatternCount() const noexcept {
    return m_initialized ? m_comboMatcher.PatternCount() : 0u;
}

void InputSystem2D::ClearComboPatterns() noexcept {
    m_comboMatcher.Clear();
    m_lastComboMatchCount = 0u;
}

void InputSystem2D::ResetComboState() noexcept {
    m_comboMatcher.OnFocusLost();
    m_lastComboMatchCount = 0u;
}

bool InputSystem2D::HasComboMatch(input::ComboId comboId) const noexcept {
    if (comboId == 0u) {
        return false;
    }
    for (uint32_t i = 0u; i < m_lastComboMatchCount; ++i) {
        if (m_lastComboMatches[i].comboId == comboId) {
            return true;
        }
    }
    return false;
}

Result<void> InputSystem2D::OnFocusLost(uint64_t hostUs) noexcept {
    if (!m_initialized) {
        const Error err = MakeInputError(ErrorCode::InvalidState, "InputSystem2D not initialized", 6u);
        RecordError(err);
        return Result<void>::Failure(err);
    }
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
    const bool retrying = StepPhase() == input::StepPhase::RollbackPendingRetry;
    Result<const input::ActionFrame*> begun = m_router.BeginStep(simTick);
    if (begun.IsErr()) {
        RecordError(begun.GetError());
        if (begun.Code() == ErrorCode::OutOfCapacity) {
            ClearTrackedPhysicalState();
            ClearInputBuffer();
            ResetComboState();
            m_hasActionBufferSnapshot = false;
        }
    } else {
        m_stepWheelDelta = begun.Value()->WheelDelta();
        if (!retrying) {
            m_actionBufferSnapshot = m_actionBuffer;
            m_hasActionBufferSnapshot = true;
        }
        (void)m_comboMatcher.BeginStepTransaction(simTick);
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
    ClearStepEdges();
    m_hasActionBufferSnapshot = false;
    m_lastFrame = committed.Value();
    CountCancelEdges(m_lastFrame);
    m_lastComboMatchCount = 0u;
    if (m_lastFrame != nullptr) {
        m_lastCommittedTick = m_lastFrame->Tick();
        m_lastCommittedTimestampNs = ComputeStepTimestampNs(m_lastCommittedTick);
        if (m_modalKeyBarrier) {
            ClearInputBuffer();
            ResetComboState();
        } else {
            // Evaluate combos FIRST so consumeOnTrigger=true suppresses lower-priority
            // router buffer & ActionInputBuffer consumers for consumed step edges.
            m_lastComboMatchCount = m_comboMatcher.EvaluateFrame(
                *m_lastFrame, m_lastCommittedTimestampNs,
                Span<input::ComboMatch>(m_lastComboMatches, input::kMaxComboMatchesPerStep));
            (void)m_comboMatcher.CommitStepTransaction(simTick);
            const Span<const input::ActionId> consumed = m_comboMatcher.LastConsumedActions();
            for (size_t i = 0u; i < consumed.Size(); ++i) {
                (void)m_router.ConsumeBuffered(consumed[i]);
            }
            const Span<const input::Edge> edges = m_lastFrame->Edges();
            for (size_t i = 0u; i < edges.Size(); ++i) {
                if (edges[i].kind == input::EdgeKind::Press &&
                    !m_comboMatcher.WasEdgeConsumed(static_cast<uint32_t>(i))) {
                    (void)m_actionBuffer.RecordPress(edges[i].action, m_lastCommittedTimestampNs, m_lastCommittedTick);
                }
            }
        }
    } else {
        (void)m_comboMatcher.CommitStepTransaction(simTick);
    }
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
    } else {
        if (m_hasActionBufferSnapshot) {
            m_actionBuffer = m_actionBufferSnapshot;
        }
        (void)m_comboMatcher.RollbackStepTransaction(simTick);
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
    if (res) {
        ClearStepEdges();
        if (m_hasActionBufferSnapshot) {
            m_actionBuffer = m_actionBufferSnapshot;
            m_hasActionBufferSnapshot = false;
        }
        m_comboMatcher.DiscardStepTransaction();
    }
    if (res.IsErr()) {
        RecordError(res.GetError());
    }
    return res;
}

Result<const input::ActionFrame*> InputSystem2D::PumpAndStep(uint64_t simTick) noexcept {
    auto begun = BeginStep(simTick);
    if (!begun) {
        return begun.GetError();
    }
    return CommitStep(simTick);
}

SimulationInput InputSystem2D::BuildSimulationInput(uint64_t simTick, float fixedDt,
                                                    bool uiActionTriggered) const noexcept {
    SimulationInput out{};
    out.simTick = simTick;
    out.fixedDt = fixedDt;
    out.pointerLogical = m_lastPointerLogical;
    // Physical capture includes UI. Mapped actions and script mouse/touch
    // edges are still fed only by unconsumed game-surface events.
    out.pointerDown = m_pointerDown || m_router.CaptureCount() != 0u;
    out.uiActionTriggered = uiActionTriggered;
    const input::ActionFrame* frame = CurrentFrame();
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
    } else if (ctx.mode == input::ContextBlockMode::BlockLower && ctx.actions.IsEmpty() &&
               ctx.contextGroup == input::kGlobalContextGroup) {
        ClearInputBuffer();
        ResetComboState();
    }
    return res;
}

void InputSystem2D::PopContext(input::ContextToken& token) noexcept {
    if (m_initialized) {
        m_router.PopContext(token);
    }
}

bool InputSystem2D::AnyActionHeld() const noexcept {
    const input::ActionFrame* frame = CurrentFrame();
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
