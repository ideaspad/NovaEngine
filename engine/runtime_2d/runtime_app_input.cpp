#include "runtime_app_internal.hpp"

namespace nova::runtime2d {
namespace {

using namespace internal;

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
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
    app.DiscardRolledBackInputCandidate();
    auto result = touch ? app.input.FeedTouch(kind, x, y, pointer, hostUs, code)
                        : app.input.FeedPointerButton(code, starting, x, y, pointer, hostUs);
    if (result) {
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
        if (!modalUiContextToken.Active()) {
            input::InputContext ctx{};
            ctx.priority = 900;
            ctx.mode = input::ContextBlockMode::BlockLower;
            Result<input::ContextToken> tok = input.PushContext(ctx);
            if (tok.IsOk()) {
                modalUiContextToken = std::move(tok.Value());
            }
        }
        input.ClearPointerDown();
        (void)input.PumpOnly();
    } else if (modalUiContextToken.Active()) {
        input.PopContext(modalUiContextToken);
    }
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
    // InputRouter has already removed the viewport offset and scale.
    const int32_t ix = static_cast<int32_t>(floorf(designPos.x));
    const int32_t iy = static_cast<int32_t>(floorf(designPos.y));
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
    if (IsHostBlocked()) {
        if (!down) {
            m_impl->DiscardRolledBackInputCandidate();
            Result<void> r = m_impl->input.FeedKeyWithModifiers(keyCode, false, repeat, modifiers, hostUs);
            return r ? m_impl->input.PumpOnly() : r;
        }
        return Result<void>::Success();
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        Result<ui::UiKeyRouteResult> uiKey =
            m_impl->uiWindowStack.ProcessKeyEvent(keyCode, down, ++m_impl->uiRouteSeq);
        if (!uiKey) {
            return uiKey.GetError();
        }
        if (uiKey.Value().blockedByModal || uiKey.Value().consumedByUi) {
            if (down) {
                return Result<void>::Success();
            }
            // UI focus may change between the down and the up.
            m_impl->DiscardRolledBackInputCandidate();
            auto release = m_impl->input.FeedKeyWithModifiers(keyCode, false, repeat, modifiers, hostUs);
            return release ? m_impl->input.PumpOnly() : release;
        }
    }
#endif
    m_impl->DiscardRolledBackInputCandidate();
    Result<void> r = m_impl->input.FeedKeyWithModifiers(keyCode, down, repeat, modifiers, hostUs);
    return r && IsPaused() ? m_impl->input.PumpOnly() : r;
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
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.HasActiveModalBarrier()) {
        return Result<void>::Success();
    }
#endif
    if (IsPaused()) {
        return Result<void>::Success();
    }
    m_impl->DiscardRolledBackInputCandidate();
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
    const int32_t ix = mapped.IsInside() ? static_cast<int32_t>(floorf(mapped.designPos.x)) : -1;
    const int32_t iy = mapped.IsInside() ? static_cast<int32_t>(floorf(mapped.designPos.y)) : -1;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        Result<ui::UiInputRouteResult> route = m_impl->uiWindowStack.ProcessPointerMove(
            static_cast<uint32_t>(pointerId), ix, iy, ++m_impl->uiRouteSeq);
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
    m_impl->DiscardRolledBackInputCandidate();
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
    const camera::HostToDesignResult mapped = m_impl->screenAdapter.HostToDesign(Vec2(logicalX, logicalY));
    const int32_t ix = mapped.IsInside() ? static_cast<int32_t>(floorf(mapped.designPos.x)) : -1;
    const int32_t iy = mapped.IsInside() ? static_cast<int32_t>(floorf(mapped.designPos.y)) : -1;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        const ui::UiPointerButton uiBtn = ToUiPointerButton(buttonCode);
        Result<ui::UiInputRouteResult> route =
            down ? m_impl->uiWindowStack.ProcessPointerDown(static_cast<uint32_t>(pointerId), uiBtn, ix, iy,
                                                            ++m_impl->uiRouteSeq)
                 : m_impl->uiWindowStack.ProcessPointerUp(static_cast<uint32_t>(pointerId), uiBtn, ix, iy,
                                                          ++m_impl->uiRouteSeq);
        if (route.IsErr()) {
            return route.GetError();
        }
        if (route.Value().backdropClosedWindow) {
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
            return RouteUiCapture(*m_impl, route.Value(), down ? input::EventKind::Down : input::EventKind::Up,
                                  false, buttonCode, logicalX, logicalY, pointerId, hostUs);
        }
    }
#else
    (void)ix;
    (void)iy;
#endif
    if (IsPaused()) {
        m_impl->input.ClearPointerDown();
        return Result<void>::Success();
    }
    m_impl->DiscardRolledBackInputCandidate();
    return m_impl->input.FeedPointerButton(buttonCode, down, logicalX, logicalY, pointerId, hostUs);
}

Result<void> Runtime2DApp::FeedPointerButtonHiLo(uint32_t buttonCode, bool down, float logicalX, float logicalY,
                                                 uint64_t pointerId, uint32_t hostUsHi, uint32_t hostUsLo) noexcept {
    return FeedPointerButton(buttonCode, down, logicalX, logicalY, pointerId, CombineHostUsHiLo(hostUsHi, hostUsLo));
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
    const camera::HostToDesignResult mapped = m_impl->screenAdapter.HostToDesign(Vec2(logicalX, logicalY));
    const int32_t ix = mapped.IsInside() ? static_cast<int32_t>(floorf(mapped.designPos.x)) : -1;
    const int32_t iy = mapped.IsInside() ? static_cast<int32_t>(floorf(mapped.designPos.y)) : -1;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        Result<ui::UiInputRouteResult> route = Result<ui::UiInputRouteResult>::Success(ui::UiInputRouteResult{});
        if (kind == input::EventKind::Down) {
            route = m_impl->uiWindowStack.ProcessPointerDown(static_cast<uint32_t>(pointerId),
                                                             ui::UiPointerButton::Primary, ix, iy,
                                                             ++m_impl->uiRouteSeq);
        } else if (kind == input::EventKind::TouchMove) {
            route = m_impl->uiWindowStack.ProcessPointerMove(static_cast<uint32_t>(pointerId), ix, iy,
                                                             ++m_impl->uiRouteSeq);
        } else if (kind == input::EventKind::Up) {
            route = m_impl->uiWindowStack.ProcessPointerUp(static_cast<uint32_t>(pointerId),
                                                           ui::UiPointerButton::Primary, ix, iy,
                                                           ++m_impl->uiRouteSeq);
        }
        if (route.IsErr()) {
            return route.GetError();
        }
        if (route.Value().backdropClosedWindow) {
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
            return RouteUiCapture(*m_impl, route.Value(), kind, true, code, logicalX, logicalY, pointerId, hostUs);
        }
    }
#else
    (void)ix;
    (void)iy;
#endif
    if (IsPaused()) {
        m_impl->input.ClearPointerDown();
        return Result<void>::Success();
    }
    m_impl->DiscardRolledBackInputCandidate();
    return m_impl->input.FeedTouch(kind, logicalX, logicalY, pointerId, hostUs, code);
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
    if (m_impl->hudPressActive && (pointerId == 0u || m_impl->hudPressPointerId == pointerId)) {
        if (pointerId == m_impl->hudPressPointerId) {
            isTouch = m_impl->hudPressIsTouch;
        }
        m_impl->CancelHudPress();
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        auto cancel = m_impl->uiWindowStack.ProcessPointerCancel(static_cast<uint32_t>(pointerId), ++m_impl->uiRouteSeq);
        if (!cancel) {
            return cancel.GetError();
        }
    }
#endif
    m_impl->DiscardRolledBackInputCandidate();
    return m_impl->input.FeedPointerCancel(pointerId, logicalX, logicalY, hostUs, isTouch, code);
}

Result<void> Runtime2DApp::FeedPointerCancelHiLo(uint64_t pointerId, float logicalX, float logicalY, uint32_t hostUsHi,
                                                 uint32_t hostUsLo, bool isTouch, uint32_t code) noexcept {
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
    const int32_t dx = static_cast<int32_t>(floorf(mapped.designPos.x));
    const int32_t dy = static_cast<int32_t>(floorf(mapped.designPos.y));
    const uint64_t clickSeq = sequence != 0u ? sequence : ++m_impl->uiRouteSeq;
    if (clickSeq > m_impl->uiRouteSeq) {
        m_impl->uiRouteSeq = clickSeq;
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        Result<ui::UiInputRouteResult> route = m_impl->uiWindowStack.ProcessPointerClick(dx, dy, clickSeq);
        if (route.IsErr()) {
            return route.GetError();
        }
        if (route.Value().backdropClosedWindow) {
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
#else
    (void)dx;
    (void)dy;
#endif
    if (!IsPaused()) {
        m_impl->DiscardRolledBackInputCandidate();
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
