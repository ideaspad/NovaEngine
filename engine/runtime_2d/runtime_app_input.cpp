#include "runtime_app_internal.hpp"

namespace nova::runtime2d {
namespace {

using namespace internal;

// A browser may first report touch on pointercancel. Keep that compatibility
// path separate from HUD hit-testing and from the delayed fixed-step pump.
using PrimaryOrigin = Runtime2DAppImpl::PrimaryOrigin;

[[nodiscard]] PrimaryOrigin* FindPrimaryOrigin(Runtime2DAppImpl& app, uint64_t pointer, bool reserve = false) noexcept {
    const auto metrics = app.input.Metrics();
    const auto resets = metrics.captureOverflowResyncs + metrics.edgeOverflowResyncs;
    if (resets != app.primaryOriginResyncs) {
        app.primaryOrigins = {};
        app.primaryOriginResyncs = resets;
    }
    PrimaryOrigin* vacant = nullptr;
    for (auto& origin : app.primaryOrigins) {
        if (origin.device == input::DeviceId{}) {
            if (reserve && vacant == nullptr) vacant = &origin;
        } else if (origin.pointer == pointer) {
            return &origin;
        }
    }
    return vacant;
}

void ReleasePrimaryOrigin(Runtime2DAppImpl& app, uint64_t pointer, input::DeviceId device) noexcept {
    if (auto* origin = FindPrimaryOrigin(app, pointer); origin && origin->device == device) {
        *origin = {};
    }
}

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
void SetRuntimeUiModality(Runtime2DAppImpl& app, ui::UiInputModality modality) noexcept {
    if (!app.uiEnabled) {
        return;
    }
    if (app.uiWindowStack.IsInitialized()) {
        (void)app.uiWindowStack.SetInputModality(modality);
    } else if (app.uiCtx.IsValid()) {
        (void)app.uiSystem.SetInputModality(app.uiCtx, modality);
    }
}

[[nodiscard]] ui::UiPointerId UiPointer(input::DeviceId device, uint64_t pointer) noexcept {
    return {pointer, device.index, device.generation};
}

[[nodiscard]] ui::UiPointerButton ToUiPointerButton(uint32_t buttonCode) noexcept {
    if (buttonCode == MouseLeft) {
        return ui::UiPointerButton::Primary;
    }
    if (buttonCode == input::ControlCode(input::PhysicalKey::MouseMiddle)) {
        return ui::UiPointerButton::Middle;
    }
    return ui::UiPointerButton::Secondary;
}

// The stack dispatches the UI command. The input router owns the matching
// device capture, so suspend, stale releases and cancellation use the same ID.
[[nodiscard]] Result<void> RouteUiCapture(Runtime2DAppImpl& app, const ui::UiInputRouteResult& route,
                                          input::EventKind kind, bool touch, uint32_t code, float x, float y,
                                          uint64_t pointer, uint64_t hostUs) noexcept {
    const bool starting = kind == input::EventKind::Down && route.captureStarted && !route.hitBackdrop;
    const bool ending = kind == input::EventKind::Up && app.hudPressActive && app.hudPressPointerId == pointer &&
                        app.hudPressIsTouch == touch && (touch || code == MouseLeft);
    if (!starting && !ending) {
        return {};
    }
    auto result = touch ? app.input.FeedTouch(kind, x, y, pointer, hostUs, code)
                        : app.input.FeedPointerButton(code, starting, x, y, pointer, hostUs);
    if (result && app.input.StepPhase() == input::StepPhase::RollbackPendingRetry) {
        // The router cannot pump late events into a frozen candidate. Remember
        // the pair until both edges can be routed together on the next tick.
        if (starting) {
            app.hudPressActive = true;
            app.hudPressPointerId = pointer;
            app.hudPressIsTouch = touch;
        } else {
            app.CancelHudPress();
        }
    } else if (result) {
        result = app.input.PumpOnly();
    }
    if (!result && starting) {
        app.uiWindowStack.CancelPointerCapture();
    }
    return result;
}
#endif

} // namespace

bool Runtime2DApp::WantsTextInput() const noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    return IsInitialized() && CanAcceptUiInput() && IsFocused() && m_impl->uiEnabled &&
           m_impl->uiSystem.WantsTextInput(m_impl->uiCtx);
#else
    return false;
#endif
}

uint64_t Runtime2DApp::TextInputGeneration() const noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (WantsTextInput()) return m_impl->uiSystem.TextInputGeneration(m_impl->uiCtx);
#endif
    return 0u;
}

bool Runtime2DApp::QueryTextCaret(float& x, float& y, float& height) const noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    return IsInitialized() && CanAcceptUiInput() && IsFocused() && m_impl->uiEnabled &&
           m_impl->uiSystem.QueryTextCaret(m_impl->uiCtx, x, y, height);
#else
    (void)x;
    (void)y;
    (void)height;
    return false;
#endif
}

Result<void> Runtime2DApp::FeedTextInput(StringView utf8) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (WantsTextInput()) {
        if (utf8.IsEmpty() || utf8.ContainsEmbeddedNul() || !utf8.CheckUtf8().IsValid()) {
            return internal::MakeRuntimeError(ErrorCode::InvalidArgument, "invalid text input");
        }
        auto result = m_impl->uiSystem.ProcessTextInput(m_impl->uiCtx, utf8);
        if (result.IsErr()) {
            return result.GetError();
        }
        return {};
    }
#else
    (void)utf8;
#endif
    return internal::MakeRuntimeError(ErrorCode::InvalidState, "no editable focus");
}

Result<void> Runtime2DApp::ImeSetComposition(StringView preeditUtf8) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (WantsTextInput()) {
        if (preeditUtf8.ContainsEmbeddedNul() || !preeditUtf8.CheckUtf8().IsValid()) {
            return internal::MakeRuntimeError(ErrorCode::InvalidArgument, "invalid preedit text");
        }
        return m_impl->uiSystem.ImeSetComposition(m_impl->uiCtx, preeditUtf8);
    }
#else
    (void)preeditUtf8;
#endif
    return internal::MakeRuntimeError(ErrorCode::InvalidState, "no editable focus");
}

Result<void> Runtime2DApp::ImeCommitComposition(StringView commitUtf8) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (WantsTextInput()) {
        if (commitUtf8.IsEmpty() || commitUtf8.ContainsEmbeddedNul() || !commitUtf8.CheckUtf8().IsValid()) {
            return internal::MakeRuntimeError(ErrorCode::InvalidArgument, "invalid committed text");
        }
        return m_impl->uiSystem.ImeCommitComposition(m_impl->uiCtx, commitUtf8);
    }
#else
    (void)commitUtf8;
#endif
    return internal::MakeRuntimeError(ErrorCode::InvalidState, "no editable focus");
}

Result<void> Runtime2DApp::ImeCancelComposition() noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (IsInitialized() && m_impl->uiEnabled) {
        return m_impl->uiSystem.ImeCancelComposition(m_impl->uiCtx);
    }
#endif
    return internal::MakeRuntimeError(ErrorCode::InvalidState, "no active UI");
}

void Runtime2DAppImpl::CancelHudPress() noexcept {
    hudPressActive = false;
    hudPressClickEligible = false;
    hudPressPointerId = 0u;
    hudPressIsTouch = false;
    hudPressStartDesign = Vec2{};
    hudPressSurfaceVersion = 0u;
    hudPressLocaleGen = 0u;
    hudPressWindowDepth = 0u;
    hudPressWorldKey = 0u;
}

void Runtime2DAppImpl::DrainPausedHudActions() noexcept {
    ClearBufferedUiActions();
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (!uiEnabled || !uiWindowStack.IsInitialized()) {
        return;
    }
    if (!legacyHudFixtureEnabled) {
        if (uiWindowStack.PendingActionEvents().IsEmpty()) {
            return;
        }
        // SetPaused(false) also drains the queue. Never dispatch a stale click on that path.
        if (hostServices && hostServices->lifecycle.ManualPaused() &&
            !hostServices->lifecycle.HostBlocked() && driverBinding.driverKind == ResolvedDriverKind::ScriptDriven &&
            !hasStepError && !worldQuarantined && !stepActive) {
            const Result<void> result = DispatchPausedScriptUi();
            if (result.IsErr()) {
                hasStepError = true;
                lastStepError = result.GetError();
                CopyUtf8(lastFatalError, sizeof(lastFatalError), lastStepError.message);
                LogEvent(diag::LogLevel::Error, StringView("Runtime2D.UI"), StringView("rt.paused_ui_error"),
                         StringView(lastFatalError), lastStepError.code);
            }
        } else {
            DiscardPausedUiActions();
        }
        return;
    }
    const size_t n = uiWindowStack.DrainActionEvents({uiActionScratch, kMaxBufferedUiActions});
    for (size_t i = 0u; i < n; ++i) {
        if (uiActionScratch[i].actionId == kUiActionToggleLocale && loc && registeredLocales.Size() >= 2u) {
            const StringView cur(meta.activeLocale);
            StringView next = StringView(registeredLocales.Data()[0].localeTag);
            for (size_t li = 0u; li < registeredLocales.Size(); ++li) {
                if (StringView(registeredLocales.Data()[li].localeTag) == cur) {
                    const size_t nextIdx = (li + 1u) % registeredLocales.Size();
                    next = StringView(registeredLocales.Data()[nextIdx].localeTag);
                    break;
                }
            }
            if (SwitchLocaleTransactional(next).IsOk()) {
                CopyUtf8(meta.activeLocale, sizeof(meta.activeLocale), next);
                (void)RecomputeCanonicalHash();
            }
        }
    }
#endif
}

void Runtime2DAppImpl::OnModalBarrierChanged(bool modalActive, int32_t /*barrierIndex*/) noexcept {
    ++modalBarrierChangeCount;
    if (!input.IsInitialized()) {
        return;
    }
    if (modalActive) {
        DiscardRolledBackInputCandidate();
        CancelHudPress();
    }
    // Drain under the previous routing policy. A script can commit a window
    // while BeginStep still owns a frozen candidate, so never pump that step.
    if (input.StepPhase() == input::StepPhase::Idle) (void)input.PumpOnly();
    input.SetModalKeyBarrier(modalActive);
    input.ClearInputBuffer();
    input.ResetComboState();
    input.Router().SetModalBarrier(modalActive, modalInputGroup);
    if (modalActive) input.ClearPointerDown();
}

void Runtime2DAppImpl::OnWindowStackCancelTarget(void* userData, uint64_t targetId) noexcept {
    auto* self = static_cast<Runtime2DAppImpl*>(userData);
    if (self != nullptr && self->input.IsInitialized() && targetId != 0u) {
        (void)self->input.CancelTarget(targetId);
    }
}

void Runtime2DAppImpl::OnWindowStackCancelAllCaptures(void* userData, bool uiOnly) noexcept {
    auto* self = static_cast<Runtime2DAppImpl*>(userData);
    if (self != nullptr && self->input.IsInitialized()) {
        if (!uiOnly) self->primaryOrigins = {};
        (void)self->input.CancelAllCaptures(uiOnly);
    }
}

void Runtime2DAppImpl::OnWindowStackModalBarrierChanged(void* userData, bool modalActive,
                                                        int32_t barrierIndex) noexcept {
    auto* self = static_cast<Runtime2DAppImpl*>(userData);
    if (self != nullptr) {
        self->OnModalBarrierChanged(modalActive, barrierIndex);
    }
}

uint64_t Runtime2DAppImpl::RouteHitTestCallback(void* userData, Vec2 designPos) noexcept {
    auto* self = static_cast<Runtime2DAppImpl*>(userData);
    if (self == nullptr) {
        return 0u;
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    // Router hooks receive design coordinates. RmlUi owns a viewport in
    // full-target pixels, just like the direct pointer and touch paths.
    const auto host = self->screenAdapter.DesignToHost(designPos);
    if (!host || host.Value().x < 0.0f || host.Value().y < 0.0f ||
        host.Value().x >= static_cast<float>(self->width) || host.Value().y >= static_cast<float>(self->height)) {
        return 0u;
    }
    const int32_t ix = static_cast<int32_t>(floorf(host.Value().x));
    const int32_t iy = static_cast<int32_t>(floorf(host.Value().y));
    if (self->uiEnabled && self->uiWindowStack.IsInitialized() && self->uiWindowStack.GetStackDepth() > 0u) {
        return self->uiWindowStack.HitTestTargetId(ix, iy);
    }
#else
    (void)designPos;
#endif
    return 0u;
}

void Runtime2DAppImpl::RoutePointerCallback(void* userData, const input::PointerEvent& ev) noexcept {
    auto* self = static_cast<Runtime2DAppImpl*>(userData);
    if (self == nullptr) {
        return;
    }
    if (ev.kind == input::EventKind::Down && ev.target != 0u) {
        self->hudPressActive = true;
        self->hudPressPointerId = ev.pointer;
        self->hudPressIsTouch = ev.device == self->input.TouchDevice();
    } else if ((ev.kind == input::EventKind::Cancel || ev.kind == input::EventKind::Up) && self->hudPressActive &&
               self->hudPressPointerId == ev.pointer && self->hudPressIsTouch == (ev.device == self->input.TouchDevice())) {
        self->CancelHudPress();
    }
}

Result<void> Runtime2DApp::FeedKey(uint32_t keyCode, bool down, bool repeat, uint64_t hostUs) noexcept {
    return FeedKeyWithModifiers(keyCode, down, repeat, 0u, hostUs);
}

Result<void> Runtime2DApp::FeedKeyHiLo(uint32_t keyCode, bool down, bool repeat, uint32_t hostUsHi,
                                       uint32_t hostUsLo) noexcept {
    return FeedKeyWithModifiers(keyCode, down, repeat, 0u, CombineHostUsHiLo(hostUsHi, hostUsLo));
}

Result<void> Runtime2DApp::FeedKeyWithModifiers(uint32_t keyCode, bool down, bool repeat, uint32_t modifiers,
                                                uint64_t hostUs) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 25u));
    }
    if (IsDeviceLost()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost; key input rejected until RebindDevice", 25u));
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    ui::UiGamepadNavAction navAction = ui::UiGamepadNavAction::Up;
    if (ui::UiWindowStack::TryDecodeGamepadNavKeyCode(keyCode, navAction)) {
        if (IsHostBlocked()) {
            return Result<void>::Success();
        }
        if (repeat &&
            (navAction == ui::UiGamepadNavAction::Confirm || navAction == ui::UiGamepadNavAction::Cancel)) {
            return Result<void>::Success();
        }
        if (m_impl->uiWindowStack.IsInitialized()) {
            const uint32_t depthBefore = m_impl->uiWindowStack.GetStackDepth();
            Result<ui::UiKeyRouteResult> navRes =
                m_impl->uiWindowStack.ProcessGamepadNavigation(navAction, down, ++m_impl->uiRouteSeq);
            if (!navRes) {
                return navRes.GetError();
            }
            if (m_impl->uiWindowStack.GetStackDepth() != depthBefore) {
                m_impl->renderer.InvalidateAllExternalTextureViews();
                const auto updated = m_impl->uiWindowStack.Update(0.0);
                if (!updated) {
                    return updated.GetError();
                }
            }
            if (IsPaused() && m_impl->legacyHudFixtureEnabled) {
                m_impl->DrainPausedHudActions();
            }
            return Result<void>::Success();
        }
        if (m_impl->uiEnabled && m_impl->uiCtx.IsValid()) {
            (void)m_impl->uiSystem.SetInputModality(m_impl->uiCtx, ui::UiInputModality::Gamepad);
            (void)m_impl->uiSystem.ProcessGamepadNavigation(m_impl->uiCtx, navAction, down, ++m_impl->uiRouteSeq);
        }
        return Result<void>::Success();
    }
    auto& consumed = m_impl->uiConsumedKeys;
    const uint64_t bit = UINT64_C(1) << (keyCode & 63u);
    auto* word = keyCode < sizeof(consumed) * 8u ? &consumed[keyCode >> 6u] : nullptr;
    if (word && !down) *word &= ~bit;
#endif
    if (IsHostBlocked()) {
        if (!down) {
            m_impl->DiscardRolledBackInputCandidate();
            Result<void> r = m_impl->input.FeedKeyWithModifiers(keyCode, false, repeat, modifiers, hostUs);
            return r ? m_impl->input.PumpOnly() : r;
        }
        return Result<void>::Success();
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    SetRuntimeUiModality(*m_impl, ui::UiInputModality::KeyboardMouse);
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        const uint32_t depthBefore = m_impl->uiWindowStack.GetStackDepth();
        Result<ui::UiKeyRouteResult> uiKey =
            m_impl->uiWindowStack.ProcessKeyEventWithModifiers(keyCode, down, modifiers, ++m_impl->uiRouteSeq, repeat);
        if (!uiKey) {
            return uiKey.GetError();
        }
        if (m_impl->uiWindowStack.GetStackDepth() != depthBefore) {
            m_impl->renderer.InvalidateAllExternalTextureViews();
            const auto updated = m_impl->uiWindowStack.Update(0.0);
            if (!updated) {
                return updated.GetError();
            }
        }
        const bool modalDelivery = uiKey.Value().blockedByModal && !uiKey.Value().consumedByControl &&
                                   m_impl->modalInputGroup != 0u;
        if (!modalDelivery && (uiKey.Value().blockedByModal || uiKey.Value().consumedByUi)) {
            if (down) {
                if (word && !repeat) *word |= bit;
                return Result<void>::Success();
            }
            // UI focus may change between the down and the up.
            auto release = m_impl->input.FeedKeyWithModifiers(keyCode, false, repeat, modifiers, hostUs);
            return release && m_impl->input.StepPhase() == input::StepPhase::Idle
                       ? m_impl->input.PumpOnly() : release;
        }
    }
    // A window can be gone before Up. Neither duplicate Down nor another
    // key's host snapshot may restore a key consumed by the old UI.
    if (word && down && (*word & bit)) return Result<void>::Success();
    constexpr uint32_t first = input::ControlCode(input::PhysicalKey::ShiftLeft);
    constexpr uint32_t last = input::ControlCode(input::PhysicalKey::MetaRight);
    if (modifiers != 0u) {
        for (uint32_t code = first; code <= last; ++code) {
            if (consumed[code >> 6u] & (UINT64_C(1) << (code & 63u))) {
                modifiers &= ~uint32_t(input::ModifierBitForCode(code));
            }
        }
    }
#endif
    Result<void> r = m_impl->input.FeedKeyWithModifiers(keyCode, down, repeat, modifiers, hostUs);
    return r && IsPaused() && m_impl->input.StepPhase() == input::StepPhase::Idle
               ? m_impl->input.PumpOnly() : r;
}

Result<void> Runtime2DApp::FeedKeyWithModifiersHiLo(uint32_t keyCode, bool down, bool repeat, uint32_t modifiers,
                                                    uint32_t hostUsHi, uint32_t hostUsLo) noexcept {
    return FeedKeyWithModifiers(keyCode, down, repeat, modifiers, CombineHostUsHiLo(hostUsHi, hostUsLo));
}

Result<void> Runtime2DApp::FeedWheel(float deltaX, float deltaY, float logicalX, float logicalY,
                                     uint64_t hostUs) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 26u));
    }
    if (IsDeviceLost()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost; wheel input rejected until RebindDevice", 26u));
    }
    if (IsHostBlocked()) {
        return Result<void>::Success();
    }
    const camera::HostToDesignResult mapped = m_impl->screenAdapter.HostToDesign(Vec2(logicalX, logicalY));
    const int32_t ix = mapped.IsInside() ? static_cast<int32_t>(floorf(logicalX)) : -1;
    const int32_t iy = mapped.IsInside() ? static_cast<int32_t>(floorf(logicalY)) : -1;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    SetRuntimeUiModality(*m_impl, ui::UiInputModality::KeyboardMouse);
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        Result<ui::UiInputRouteResult> route =
            m_impl->uiWindowStack.ProcessPointerWheel(ix, iy, deltaX, deltaY, 0u, ++m_impl->uiRouteSeq);
        if (!route) {
            return route.GetError();
        }
        if (route.Value().blockedByModal || route.Value().consumed) {
            return Result<void>::Success();
        }
    }
#else
    (void)ix;
    (void)iy;
#endif
    if (IsPaused()) {
        return Result<void>::Success();
    }
    return m_impl->input.FeedWheel(deltaX, deltaY, logicalX, logicalY, hostUs);
}

Result<void> Runtime2DApp::FeedWheelHiLo(float deltaX, float deltaY, float logicalX, float logicalY,
                                         uint32_t hostUsHi, uint32_t hostUsLo) noexcept {
    return FeedWheel(deltaX, deltaY, logicalX, logicalY, CombineHostUsHiLo(hostUsHi, hostUsLo));
}

Result<void> Runtime2DApp::FeedPointerMove(float logicalX, float logicalY, uint64_t pointerId,
                                           uint64_t hostUs) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 26u));
    }
    if (IsDeviceLost()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost; pointer move rejected until RebindDevice", 26u));
    }
    if (IsHostBlocked()) {
        return Result<void>::Success();
    }
    const camera::HostToDesignResult mapped = m_impl->screenAdapter.HostToDesign(Vec2(logicalX, logicalY));
    const int32_t ix = mapped.IsInside() ? static_cast<int32_t>(floorf(logicalX)) : -1;
    const int32_t iy = mapped.IsInside() ? static_cast<int32_t>(floorf(logicalY)) : -1;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    SetRuntimeUiModality(*m_impl, ui::UiInputModality::KeyboardMouse);
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        Result<ui::UiInputRouteResult> route = m_impl->uiWindowStack.ProcessPointerMove(
            UiPointer(m_impl->input.MouseDevice(), pointerId), ix, iy, ++m_impl->uiRouteSeq);
        if (!route) {
            return route.GetError();
        }
        if (route.Value().blockedByModal || route.Value().consumed) {
            return Result<void>::Success();
        }
    }
#else
    (void)ix;
    (void)iy;
#endif
    if (IsPaused()) {
        return Result<void>::Success();
    }
    return m_impl->input.FeedPointerMove(logicalX, logicalY, pointerId, hostUs);
}

Result<void> Runtime2DApp::FeedPointerMoveHiLo(float logicalX, float logicalY, uint64_t pointerId, uint32_t hostUsHi,
                                               uint32_t hostUsLo) noexcept {
    return FeedPointerMove(logicalX, logicalY, pointerId, CombineHostUsHiLo(hostUsHi, hostUsLo));
}

Result<void> Runtime2DApp::FeedPointerButton(uint32_t buttonCode, bool down, float logicalX, float logicalY,
                                             uint64_t pointerId, uint64_t hostUs) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 27u));
    }
    if (IsDeviceLost()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost; pointer button rejected until RebindDevice", 27u));
    }
    if (IsHostBlocked()) {
        return Result<void>::Success();
    }
    const auto finish = [&](Result<void> result) {
        if (result && buttonCode == MouseLeft) {
            ReleasePrimaryOrigin(*m_impl, pointerId, m_impl->input.MouseDevice());
        }
        return result;
    };
    const camera::HostToDesignResult mapped = m_impl->screenAdapter.HostToDesign(Vec2(logicalX, logicalY));
    const int32_t ix = mapped.IsInside() ? static_cast<int32_t>(floorf(logicalX)) : -1;
    const int32_t iy = mapped.IsInside() ? static_cast<int32_t>(floorf(logicalY)) : -1;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    SetRuntimeUiModality(*m_impl, ui::UiInputModality::KeyboardMouse);
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        const uint32_t depthBefore = m_impl->uiWindowStack.GetStackDepth();
        const ui::UiPointerButton uiBtn = ToUiPointerButton(buttonCode);
        Result<ui::UiInputRouteResult> route =
            down ? m_impl->uiWindowStack.ProcessPointerDown(UiPointer(m_impl->input.MouseDevice(), pointerId), uiBtn, ix, iy,
                                                            ++m_impl->uiRouteSeq)
                 : m_impl->uiWindowStack.ProcessPointerUp(UiPointer(m_impl->input.MouseDevice(), pointerId), uiBtn, ix, iy,
                                                          ++m_impl->uiRouteSeq);
        if (route.IsErr()) {
            return route.GetError();
        }
        if (route.Value().backdropClosedWindow || m_impl->uiWindowStack.GetStackDepth() != depthBefore) {
            m_impl->renderer.InvalidateAllExternalTextureViews();
            const auto updated = m_impl->uiWindowStack.Update(0.0);
            if (!updated) {
                return updated.GetError();
            }
        }
        if (IsPaused() && m_impl->legacyHudFixtureEnabled) {
            m_impl->DrainPausedHudActions();
        }
        if (route.Value().blockedByModal || route.Value().consumed) {
            return finish(RouteUiCapture(*m_impl, route.Value(), down ? input::EventKind::Down : input::EventKind::Up,
                                         false, buttonCode, logicalX, logicalY, pointerId, hostUs));
        }
    }
#else
    (void)ix;
    (void)iy;
#endif
    if (IsPaused()) {
        m_impl->input.ClearPointerDown();
        return finish(Result<void>::Success());
    }
    return finish(m_impl->input.FeedPointerButton(buttonCode, down, logicalX, logicalY, pointerId, hostUs));
}

Result<void> Runtime2DApp::FeedPointerButtonHiLo(uint32_t buttonCode, bool down, float logicalX, float logicalY,
                                                 uint64_t pointerId, uint32_t hostUsHi, uint32_t hostUsLo) noexcept {
    PrimaryOrigin* origin = nullptr;
    if (down && buttonCode == MouseLeft && IsInitialized() && !IsDeviceLost() && !IsHostBlocked()) {
        origin = FindPrimaryOrigin(*m_impl, pointerId, true);
        if (!origin) return MakeRuntimeError(ErrorCode::OutOfCapacity, "primary pointer sources full");
    }
    const auto result =
        FeedPointerButton(buttonCode, down, logicalX, logicalY, pointerId, CombineHostUsHiLo(hostUsHi, hostUsLo));
    // A typed touch owns its number, irrespective of Down ordering. Its
    // termination must never promote a coexisting mouse press to an alias.
    if (result && origin && origin->device != m_impl->input.TouchDevice()) {
        *origin = {pointerId, m_impl->input.MouseDevice()};
    }
    return result;
}

Result<void> Runtime2DApp::FeedTouch(input::EventKind kind, float logicalX, float logicalY, uint64_t pointerId,
                                     uint64_t hostUs, uint32_t code) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 27u));
    }
    if (IsDeviceLost()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost; touch input rejected until RebindDevice", 27u));
    }
    if (kind == input::EventKind::Cancel) {
        return FeedPointerCancel(pointerId, logicalX, logicalY, hostUs, true, code);
    }
    if (IsHostBlocked()) {
        return Result<void>::Success();
    }
    PrimaryOrigin* origin = nullptr;
    if (kind == input::EventKind::Down) {
        origin = FindPrimaryOrigin(*m_impl, pointerId, true);
        if (!origin) return MakeRuntimeError(ErrorCode::OutOfCapacity, "primary pointer sources full");
    }
    const auto finish = [&](Result<void> result) {
        if (result && origin) {
            *origin = {pointerId, m_impl->input.TouchDevice()};
        } else if (result && kind == input::EventKind::Up) {
            ReleasePrimaryOrigin(*m_impl, pointerId, m_impl->input.TouchDevice());
        }
        return result;
    };
    const camera::HostToDesignResult mapped = m_impl->screenAdapter.HostToDesign(Vec2(logicalX, logicalY));
    const int32_t ix = mapped.IsInside() ? static_cast<int32_t>(floorf(logicalX)) : -1;
    const int32_t iy = mapped.IsInside() ? static_cast<int32_t>(floorf(logicalY)) : -1;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    SetRuntimeUiModality(*m_impl, ui::UiInputModality::Touch);
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        const uint32_t depthBefore = m_impl->uiWindowStack.GetStackDepth();
        Result<ui::UiInputRouteResult> route = Result<ui::UiInputRouteResult>::Success(ui::UiInputRouteResult{});
        if (kind == input::EventKind::Down) {
            route = m_impl->uiWindowStack.ProcessPointerDown(UiPointer(m_impl->input.TouchDevice(), pointerId),
                                                             ui::UiPointerButton::Primary, ix, iy,
                                                             ++m_impl->uiRouteSeq);
        } else if (kind == input::EventKind::TouchMove) {
            route = m_impl->uiWindowStack.ProcessPointerMove(UiPointer(m_impl->input.TouchDevice(), pointerId), ix, iy,
                                                             ++m_impl->uiRouteSeq);
        } else if (kind == input::EventKind::Up) {
            route = m_impl->uiWindowStack.ProcessPointerUp(UiPointer(m_impl->input.TouchDevice(), pointerId),
                                                           ui::UiPointerButton::Primary, ix, iy,
                                                           ++m_impl->uiRouteSeq);
        }
        if (route.IsErr()) {
            return route.GetError();
        }
        if (route.Value().backdropClosedWindow || m_impl->uiWindowStack.GetStackDepth() != depthBefore) {
            m_impl->renderer.InvalidateAllExternalTextureViews();
            const auto updated = m_impl->uiWindowStack.Update(0.0);
            if (!updated) {
                return updated.GetError();
            }
        }
        if (IsPaused() && m_impl->legacyHudFixtureEnabled) {
            m_impl->DrainPausedHudActions();
        }
        if (route.Value().blockedByModal || route.Value().consumed) {
            return finish(RouteUiCapture(*m_impl, route.Value(), kind, true, code, logicalX, logicalY, pointerId, hostUs));
        }
    }
#else
    (void)ix;
    (void)iy;
#endif
    if (IsPaused()) {
        m_impl->input.ClearPointerDown();
        return finish(Result<void>::Success());
    }
    return finish(m_impl->input.FeedTouch(kind, logicalX, logicalY, pointerId, hostUs, code));
}

Result<void> Runtime2DApp::FeedTouchHiLo(input::EventKind kind, float logicalX, float logicalY, uint64_t pointerId,
                                         uint32_t hostUsHi, uint32_t hostUsLo, uint32_t code) noexcept {
    return FeedTouch(kind, logicalX, logicalY, pointerId, CombineHostUsHiLo(hostUsHi, hostUsLo), code);
}

Result<void> Runtime2DApp::FeedPointerCancel(uint64_t pointerId, float logicalX, float logicalY, uint64_t hostUs,
                                             bool isTouch, uint32_t code) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 27u));
    }
    if (IsDeviceLost()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost; pointer cancel rejected until RebindDevice", 27u));
    }
    const bool primary = isTouch || code == 0u || code == MouseLeft;
    if (primary && m_impl->hudPressActive && m_impl->hudPressPointerId == pointerId &&
        m_impl->hudPressIsTouch == isTouch) {
        m_impl->CancelHudPress();
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (primary && m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        const auto device = isTouch ? m_impl->input.TouchDevice() : m_impl->input.MouseDevice();
        auto cancel = m_impl->uiWindowStack.ProcessPointerCancel(UiPointer(device, pointerId), ++m_impl->uiRouteSeq);
        if (!cancel) {
            return cancel.GetError();
        }
    }
#endif
    // A single device/pointer cancellation is an ordered input event.
    // Only lifecycle barriers may revoke an unrelated frozen tick.
    auto result = m_impl->input.FeedPointerCancel(pointerId, logicalX, logicalY, hostUs, isTouch, code);
    if (result && primary) {
        ReleasePrimaryOrigin(*m_impl, pointerId, isTouch ? m_impl->input.TouchDevice() : m_impl->input.MouseDevice());
    }
    return result;
}

Result<void> Runtime2DApp::FeedPointerCancelHiLo(uint64_t pointerId, float logicalX, float logicalY, uint32_t hostUsHi,
                                                 uint32_t hostUsLo, bool isTouch, uint32_t code) noexcept {
    if (isTouch && code == 0u && IsInitialized()) {
        const auto* origin = FindPrimaryOrigin(*m_impl, pointerId);
        if (origin && origin->device == m_impl->input.MouseDevice()) isTouch = false;
    }
    return FeedPointerCancel(pointerId, logicalX, logicalY, CombineHostUsHiLo(hostUsHi, hostUsLo), isTouch, code);
}

Result<bool> Runtime2DApp::ClickPointer(int32_t x, int32_t y, uint64_t sequence, uint64_t hostUs) noexcept {
    if (!IsInitialized()) {
        return Result<bool>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 28u));
    }
    if (IsDeviceLost()) {
        return Result<bool>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost; pointer click rejected until RebindDevice", 28u));
    }
    if (IsHostBlocked()) {
        return Result<bool>::Success(false);
    }
    const camera::HostToDesignResult mapped =
        m_impl->screenAdapter.HostToDesign(Vec2(static_cast<float>(x), static_cast<float>(y)));
    if (!mapped.IsInside()) {
        return Result<bool>::Success(false);
    }
    const uint64_t clickSeq = sequence != 0u ? sequence : ++m_impl->uiRouteSeq;
    if (clickSeq > m_impl->uiRouteSeq) {
        m_impl->uiRouteSeq = clickSeq;
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    SetRuntimeUiModality(*m_impl, ui::UiInputModality::KeyboardMouse);
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        const uint32_t depthBefore = m_impl->uiWindowStack.GetStackDepth();
        Result<ui::UiInputRouteResult> route = m_impl->uiWindowStack.ProcessPointerClick(x, y, clickSeq);
        if (route.IsErr()) {
            return route.GetError();
        }
        if (route.Value().backdropClosedWindow || m_impl->uiWindowStack.GetStackDepth() != depthBefore) {
            m_impl->renderer.InvalidateAllExternalTextureViews();
            const auto updated = m_impl->uiWindowStack.Update(0.0);
            if (!updated) {
                return updated.GetError();
            }
        }
        if (IsPaused() && m_impl->legacyHudFixtureEnabled) {
            m_impl->DrainPausedHudActions();
        }
        if (route.Value().blockedByModal || route.Value().consumed) {
            return Result<bool>::Success(route.Value().triggeredClick || route.Value().consumed);
        }
    }
#endif
    if (!IsPaused()) {
        const auto press = m_impl->input.FeedPointerButton(MouseLeft, true, float(x), float(y), 1u, hostUs);
        if (!press) {
            return press.GetError();
        }
        const uint64_t upUs = hostUs == 0u ? 0u : (hostUs > UINT64_MAX - 10u ? UINT64_MAX : hostUs + 10u);
        const auto release = m_impl->input.FeedPointerButton(MouseLeft, false, float(x), float(y), 1u, upUs);
        if (!release) {
            return release.GetError();
        }
    }
    return Result<bool>::Success(false);
}

Result<bool> Runtime2DApp::ProcessBackAction(uint64_t sequence) noexcept {
    if (!IsInitialized()) {
        return Result<bool>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 29u));
    }
    if (IsHostBlocked()) {
        return Result<bool>::Success(false);
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        const uint64_t seq = sequence != 0u ? sequence : ++m_impl->uiRouteSeq;
        Result<ui::UiBackActionResult> res = m_impl->uiWindowStack.ProcessBackAction(seq);
        if (res.IsErr()) {
            return res.GetError();
        }
        if (res.Value().closedWindow) {
            m_impl->renderer.InvalidateAllExternalTextureViews();
            const auto updated = m_impl->uiWindowStack.Update(0.0);
            if (!updated) {
                return updated.GetError();
            }
        }
        return Result<bool>::Success(res.Value().handled || res.Value().blockedByModal);
    }
#else
    (void)sequence;
#endif
    return Result<bool>::Success(false);
}

} // namespace nova::runtime2d
