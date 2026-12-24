#pragma once

// C16-01 dedicated verification suites (WSTACK-10..13):
// - WSTACK-10: Formal 5-transition lifecycle state machine (Idle -> Preparing -> Active -> Closing -> Idle),
//              async prepare/close/reopen queueing, 4-tuple stale callback rejection, middle-layer async close,
//              and stack/pending queue capacity exhaustion.
// - WSTACK-11: C14-01 input contract (background press before modal, secondary button isolation, single-capture
//              second-pointer anti-takeover, drag-out permanent click revocation, blur/surface/world/same-depth
//              stale Up, absolute-positioned clip right-boundary zero-pixel/zero-hit, top-down Back routing).
// - WSTACK-12: Real C13 LocalizationServer + C15 UiLocaleConsumer + C16 UiWindowStackLocaleConsumer 3-consumer
//              checked transaction with reverse rollback, IsHitTarget hidden/occluded candidate rejection,
//              scroll & IME preservation, and mid-refresh close/blur invalidation.
// - WSTACK-13: Shallow (depth 4) vs Full (depth 32) stack routing/open/close/focus cost comparison,
//              steady-state zero document rebuild / zero full-tree scan / zero barrier recompute / zero heap alloc,
//              and drain back to warmup baseline.
//
// Zero-STL and zero-RmlUi per ADR-0012.

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#include <emscripten/stack.h>
#endif

namespace nova_c16_tests {

using namespace nova;
using namespace nova::ui;
using namespace nova::i18n;

[[nodiscard]] inline double NowMs() noexcept {
#if defined(__EMSCRIPTEN__)
    return emscripten_get_now();
#else
    return 0.0;
#endif
}

[[nodiscard]] inline uint32_t QueryWasmStackBytes() noexcept {
#if defined(__EMSCRIPTEN__)
    const uintptr_t base = emscripten_stack_get_base();
    const uintptr_t end = emscripten_stack_get_end();
    return base >= end ? static_cast<uint32_t>(base - end) : 0u;
#else
    return 0u;
#endif
}

struct BridgeCallbackLog {
    uint32_t cancelTargetCalls = 0u;
    uint64_t lastCanceledTargetId = 0u;
    uint32_t cancelAllCalls = 0u;
    uint32_t barrierChangedCalls = 0u;
    bool lastModalActive = false;
    int32_t lastBarrierIndex = -1;
};

inline void OnBridgeCancelTarget(void* ud, uint64_t targetId) noexcept {
    BridgeCallbackLog* log = static_cast<BridgeCallbackLog*>(ud);
    ++log->cancelTargetCalls;
    log->lastCanceledTargetId = targetId;
}

inline void OnBridgeCancelAll(void* ud, bool /*uiOnly*/) noexcept {
    BridgeCallbackLog* log = static_cast<BridgeCallbackLog*>(ud);
    ++log->cancelAllCalls;
}

inline void OnBridgeBarrierChanged(void* ud, bool modalActive, int32_t barrierIndex) noexcept {
    BridgeCallbackLog* log = static_cast<BridgeCallbackLog*>(ud);
    ++log->barrierChangedCalls;
    log->lastModalActive = modalActive;
    log->lastBarrierIndex = barrierIndex;
}

inline UiWindowStackCallbacks MakeBridgeCallbacks(BridgeCallbackLog& log) noexcept {
    UiWindowStackCallbacks cb{};
    cb.userData = &log;
    cb.onCancelTarget = &OnBridgeCancelTarget;
    cb.onCancelAllCaptures = &OnBridgeCancelAll;
    cb.onModalBarrierChanged = &OnBridgeBarrierChanged;
    return cb;
}

// ---- WSTACK-10: Formal 5-transition lifecycle state machine, async prepare/close, queued reopen & capacity ----
inline uint64_t RunSuite10() noexcept {
    const char* kSuite = "WSTACK-10";
    const uint64_t failBefore = g_failures;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap{};
    {
        const AllocatorContext alloc = MakeAllocatorContext(heap);
        RhiFixture fx;
        CHECK(kSuite, fx.Init(alloc));

        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.allocator = alloc;
        uiCfg.device = fx.device.Get();
        uiCfg.graphics2D = &fx.g2d;
        uiCfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
        CHECK(kSuite, ui.Initialize(uiCfg).IsOk());
        RegisterBaseVirtualFiles(kSuite, ui);

        const UiContextHandle ctx = ui.CreateContext(StringView("ws10_ctx"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);
        CHECK(kSuite, ui.SetDispatchContext(ctx, 1u, 1u, 100u).IsOk());

        BridgeCallbackLog cbLog{};
        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = alloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        sCfg.callbacks = MakeBridgeCallbacks(cbLog);
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        // Keyboard actions belong to the real RML focus. A consumed overlay
        // shortcut has no gameplay edge, and the modal must not bubble into
        // that overlay, including late Up from a closed or blurred document.
        {
            CHECK(kSuite, stack.BindModelAction("keys", "on_down", 101u).IsOk());
            CHECK(kSuite, stack.BindModelAction("keys", "on_up", 102u).IsOk());
            UiWindowDesc keyWindow{};
            keyWindow.windowId = "key_overlay";
            keyWindow.mode = UiWindowMode::Overlay;
            keyWindow.isInlineRml = true;
            keyWindow.defaultFocusElementId = "listener";
            keyWindow.rmlContent = "<rml><head><title>Keys</title></head><body data-model='keys'>"
                "<button id='listener' style='display:block;width:100px;height:28px;' "
                "data-event-keydown='on_down(ev.shift_key)' data-event-keyup='on_up(ev.ctrl_key)'>Key</button>"
                "</body></rml>";
            const auto emptyLayout = ui.GetContextStats(ctx);
            CHECK(kSuite, emptyLayout.layoutCount == 0u && emptyLayout.layoutVersion == 0u);
            const auto abandoned = stack.BeginPushWindow(keyWindow, true);
            CHECK(kSuite, abandoned.IsOk());
            if (abandoned) CHECK(kSuite, stack.CancelPreparingWindow(abandoned.Value()).IsOk());
            CHECK(kSuite, ui.GetContextStats(ctx).layoutVersion == 0u);
            const auto prepared = stack.BeginPushWindow(keyWindow, true);
            CHECK(kSuite, prepared.IsOk() && ui.GetContextStats(ctx).layoutCount == 0u);
            if (prepared) CHECK(kSuite, stack.CompletePushWindow(prepared.Value(), nullptr).IsOk());
            const auto firstLayout = ui.GetContextStats(ctx);
            CHECK(kSuite, firstLayout.layoutCount > 0u && firstLayout.layoutVersion == firstLayout.layoutCount);
            CHECK(kSuite, stack.Update(0.0).IsOk());
            const auto settled = ui.GetContextStats(ctx);
            CHECK(kSuite, stack.Update(0.0).IsOk());
            CHECK(kSuite, ui.GetContextStats(ctx).layoutVersion == settled.layoutVersion);
            constexpr uint32_t shift = static_cast<uint32_t>(UiKeyModifier::Shift);
            constexpr uint32_t ctrl = static_cast<uint32_t>(UiKeyModifier::Ctrl);
            constexpr uint32_t escape = 27u;
            FixedArray<UiActionEvent, 4> events{};
            stack.BeginStep(1u);
            const auto shortcut = stack.ProcessKeyEventWithModifiers(escape, true, shift, 10u);
            CHECK(kSuite, shortcut && shortcut.Value().consumedByUi && !shortcut.Value().gameplayKeyEdge);
            CHECK(kSuite, shortcut && !shortcut.Value().blockedByModal);
            CHECK(kSuite, stack.ProcessKeyEventWithModifiers(escape, false, ctrl, 11u).IsOk());
            CHECK(kSuite, stack.DrainActionEvents(events.AsSpan()) == 2u);
            CHECK(kSuite, events[0].windowId.Equals("key_overlay") && events[0].actionId == 101u);
            CHECK(kSuite, events[1].windowId.Equals("key_overlay") && events[1].actionId == 102u);
            CHECK(kSuite, events[0].arg.type == UiActionArgType::Int64 && events[0].arg.intValue == 1);
            CHECK(kSuite, events[1].arg.type == UiActionArgType::Int64 && events[1].arg.intValue == 1);
            keyWindow.windowId = "key_modal";
            keyWindow.mode = UiWindowMode::Modal;
            CHECK(kSuite, stack.PushWindow(keyWindow).IsOk());
            CHECK(kSuite, stack.Update(0.0).IsOk());
            CHECK(kSuite, ui.GetContextStats(ctx).layoutVersion > settled.layoutVersion);
            stack.BeginStep(2u);
            const auto modalKey = stack.ProcessKeyEventWithModifiers(escape, true, ctrl, 12u);
            CHECK(kSuite, modalKey && modalKey.Value().blockedByModal && !modalKey.Value().gameplayKeyEdge);
            CHECK(kSuite, stack.DrainActionEvents(events.AsSpan()) == 1u);
            CHECK(kSuite, events[0].windowId.Equals("key_modal") && events[0].arg.intValue == 0);
            CHECK(kSuite, events[0].sourceElementId.Equals("listener"));
            stack.BeginStep(3u);
            CHECK(kSuite, stack.ProcessKeyEvent(escape, true, 13u).IsOk());
            CHECK(kSuite, stack.PendingActionEvents().IsEmpty());
            stack.OnWindowFocusLost();
            CHECK(kSuite, stack.ProcessKeyEvent(escape, false, 14u).IsOk());
            CHECK(kSuite, stack.PendingActionEvents().IsEmpty());
            CHECK(kSuite, stack.ProcessKeyEvent(escape, true, 15u).IsOk());
            CHECK(kSuite, stack.DrainActionEvents(events.AsSpan()) == 1u);
            CHECK(kSuite, stack.PopWindow().IsOk());
            stack.BeginStep(4u);
            CHECK(kSuite, stack.ProcessKeyEventWithModifiers(escape, true, shift, 16u, true).IsOk());
            CHECK(kSuite, stack.ProcessKeyEvent(escape, false, 17u).IsOk());
            CHECK(kSuite, stack.PendingActionEvents().IsEmpty());
            CHECK(kSuite, stack.PopWindow().IsOk());
            keyWindow.windowId = "physical_keys";
            keyWindow.rmlContent = "<rml><head><title>Keys</title></head><body data-model='keys'>"
                "<button id='listener' data-event-keydown='on_down(ev.key_identifier)'>Key</button></body></rml>";
            CHECK(kSuite, stack.PushWindow(keyWindow).IsOk());
            CHECK(kSuite, stack.Update(0.0).IsOk());
            const auto identifier = [&](uint32_t code, uint64_t tick) {
                stack.BeginStep(tick);
                CHECK(kSuite, stack.ProcessKeyEvent(code, true, tick * 2u).IsOk());
                CHECK(kSuite, stack.ProcessKeyEvent(code, false, tick * 2u + 1u).IsOk());
                CHECK(kSuite, stack.DrainActionEvents(events.AsSpan()) == 1u);
                CHECK(kSuite, events[0].arg.type == UiActionArgType::Int64);
                return events[0].arg.intValue;
            };
            // Platform input uses physical key identifiers, not lower-case
            // text. 97 is Numpad1 and 112 is F1, never A and P respectively.
            const auto numpadOne = identifier(97u, 11u);
            const auto f1 = identifier(112u, 12u);
            CHECK(kSuite, numpadOne != identifier('A', 13u));
            CHECK(kSuite, f1 != identifier('P', 14u));
            // ev.key_identifier exposes RML identifiers to scripts. Preserve
            // the observable values across host or middleware updates.
            CHECK(kSuite, numpadOne == 52 && f1 == 107);
            CHECK(kSuite, identifier(escape, 15u) == 81);
            CHECK(kSuite, stack.PopWindow().IsOk());
            const auto closedLayout = ui.GetContextStats(ctx);
            keyWindow.windowId = "key_overlay";
            const auto reopened = stack.BeginPushWindow(keyWindow, true);
            CHECK(kSuite, reopened.IsOk() && ui.GetContextStats(ctx).layoutVersion == closedLayout.layoutVersion);
            if (reopened) CHECK(kSuite, stack.CompletePushWindow(reopened.Value(), nullptr).IsOk());
            const auto reopenedLayout = ui.GetContextStats(ctx);
            CHECK(kSuite, reopenedLayout.layoutVersion > closedLayout.layoutVersion);
            CHECK(kSuite, reopenedLayout.layoutVersion == reopenedLayout.layoutCount);
            CHECK(kSuite, stack.PopWindow().IsOk());
            stack.Shutdown();
            CHECK(kSuite, stack.Initialize(sCfg).IsOk());
            cbLog = {};
        }

        // Push HUD -> Inventory -> ItemDetail synchronously (walks same Idle->Preparing->Active machine).
        CHECK(kSuite, stack.PushWindow(MakeHudDesc()).IsOk());
        CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
        CHECK(kSuite, stack.PushWindow(MakeDetailDesc()).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, stack.GetStackDepth() == 3u);
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("item_detail"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_delete"));
        CHECK(kSuite, stack.GetWindowState(StringView("item_detail")) == UiWindowState::Active);

        // 1. Idle -> Preparing (preloaded candidate): candidate receives ZERO input, old window retains focus & barrier!
        const Result<UiWindowPrepareTicket> prepCancelRes = stack.BeginPushWindow(MakeConfirmDesc(true, false), true);
        CHECK(kSuite, prepCancelRes.IsOk() && prepCancelRes.Value().IsValid());
        const UiWindowPrepareTicket ticket1 = prepCancelRes.Value();
        CHECK(kSuite, stack.GetWindowState(StringView("confirm_dialog")) == UiWindowState::Preparing);
        CHECK(kSuite, stack.GetWindowState(ticket1.handle) == UiWindowState::Preparing);
        CHECK(kSuite, stack.GetStackDepth() == 3u);
        CHECK(kSuite, !stack.HasActiveModalBarrier());
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("item_detail"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_delete"));
        CHECK(kSuite, stack.GetStats().inFlightCandidateDocs == 1u);
        CHECK(kSuite, stack.GetStats().pendingRequests == 1u);

        // Clicking where confirm_dialog's button will be MUST NOT hit the Preparing candidate!
        const UiRectI delRect = stack.GetWindowElementRect(StringView("item_detail"), StringView("btn_delete")).Value();
        CHECK(kSuite, ui.BeginStep(ctx, 1u).IsOk());
        const Result<UiInputRouteResult> clickWhilePrep =
            stack.ProcessPointerClick(delRect.CenterX(), delRect.CenterY(), 1u);
        CHECK(kSuite, clickWhilePrep.IsOk() && clickWhilePrep.Value().triggeredClick &&
                          clickWhilePrep.Value().hitWindowId.Equals(StringView("item_detail")));
        FixedArray<UiActionEvent, 8> drained{};
        CHECK(kSuite, ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size())) == 1u);
        CHECK(kSuite, drained[0].actionId == 103u);

        // Cancel preparing window -> Preparing -> Idle (only releases candidate; active stack untouched).
        CHECK(kSuite, stack.CancelPreparingWindow(ticket1).IsOk());
        CHECK(kSuite, stack.GetWindowState(StringView("confirm_dialog")) == UiWindowState::Idle);
        CHECK(kSuite, stack.GetStats().inFlightCandidateDocs == 0u);
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 3u);

        // Late completion for canceled ticket1 MUST fail with StaleLease!
        CHECK(kSuite, stack.CompletePushWindow(ticket1).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, stack.GetStats().staleAsyncCompletionsRejected == 1u);

        // 2. Async Idle -> Preparing -> Active with 4-tuple check (tampered requestSeq / docVersion rejected!).
        const Result<UiWindowPrepareTicket> prep2Res = stack.BeginPushWindow(MakeConfirmDesc(true, false), true);
        CHECK(kSuite, prep2Res.IsOk());
        const UiWindowPrepareTicket ticket2 = prep2Res.Value();

        UiWindowPrepareTicket badReqTicket = ticket2;
        badReqTicket.requestSeq += 99u;
        CHECK(kSuite, stack.CompletePushWindow(badReqTicket).Code() == ErrorCode::StaleLease);

        UiWindowPrepareTicket badDocVerTicket = ticket2;
        badDocVerTicket.documentVersion += 99u;
        CHECK(kSuite, stack.CompletePushWindow(badDocVerTicket).Code() == ErrorCode::StaleLease);

        UiWindowPrepareTicket badStackGenTicket = ticket2;
        badStackGenTicket.handle.stackGeneration += 1u;
        CHECK(kSuite, stack.CompletePushWindow(badStackGenTicket).Code() == ErrorCode::StaleLease);

        const Result<UiWindowHandle> activeConfRes = stack.CompletePushWindow(ticket2);
        CHECK(kSuite, activeConfRes.IsOk() && activeConfRes.Value() == ticket2.handle);
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, stack.GetStackDepth() == 4u);
        CHECK(kSuite, stack.HasActiveModalBarrier());
        CHECK(kSuite, cbLog.barrierChangedCalls >= 1u && cbLog.lastModalActive);
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("confirm_dialog"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_confirm"));

        // 3. Active -> Closing: stops actions, revokes capture, notifies onCancelTarget, PRESERVES modal barrier!
        const UiRectI confRect =
            stack.GetWindowElementRect(StringView("confirm_dialog"), StringView("btn_confirm")).Value();
        CHECK(kSuite, stack.ProcessPointerDown(0u, confRect.CenterX(), confRect.CenterY(), 2u).Value().captureStarted);
        CHECK(kSuite, stack.IsPointerCaptureActive());

        const uint32_t cancelCallsBefore = cbLog.cancelTargetCalls;
        const Result<UiWindowCloseTicket> closeRes = stack.BeginCloseWindow(StringView("confirm_dialog"));
        CHECK(kSuite, closeRes.IsOk() && closeRes.Value().IsValid());
        const UiWindowCloseTicket closeTicket = closeRes.Value();
        CHECK(kSuite, stack.GetWindowState(StringView("confirm_dialog")) == UiWindowState::Closing);
        CHECK(kSuite, !stack.IsPointerCaptureActive());
        CHECK(kSuite, cbLog.cancelTargetCalls == cancelCallsBefore + 1u);
        CHECK(kSuite, stack.HasActiveModalBarrier()); // Modal barrier preserved until exit completes!

        UiWindowInfo closingInfo{};
        CHECK(kSuite, stack.GetWindowInfo(StringView("confirm_dialog"), closingInfo).IsOk());
        CHECK(kSuite, closingInfo.state == UiWindowState::Closing && !closingInfo.acceptingActions &&
                          !closingInfo.subscriptionsActive);

        // Clicking confirm button or underlying HUD while Closing: blocked & ZERO actions!
        CHECK(kSuite, ui.BeginStep(ctx, 3u).IsOk());
        const Result<UiInputRouteResult> clickClosing =
            stack.ProcessPointerClick(confRect.CenterX(), confRect.CenterY(), 3u);
        CHECK(kSuite, clickClosing.IsOk() && clickClosing.Value().blockedByModal && !clickClosing.Value().triggeredClick);
        CHECK(kSuite, ui.PendingActionEvents(ctx).Size() == 0u);

        // Repeated Back while Closing: consumed ONCE per press, NEVER penetrates to item_detail!
        const Result<UiBackActionResult> backClosing1 = stack.ProcessBackAction(4u);
        const Result<UiBackActionResult> backClosing2 = stack.ProcessBackAction(5u);
        CHECK(kSuite, backClosing1.IsOk() && backClosing1.Value().handled && backClosing1.Value().consumedWhileClosing &&
                          !backClosing1.Value().closedWindow);
        CHECK(kSuite, backClosing2.IsOk() && backClosing2.Value().handled && backClosing2.Value().consumedWhileClosing &&
                          !backClosing2.Value().closedWindow);
        CHECK(kSuite, stack.GetStackDepth() == 4u);
        CHECK(kSuite, stack.IsWindowAlive(StringView("item_detail")));

        // Repeated BeginCloseWindow while Closing: idempotent, returns same closeRequestSeq!
        const Result<UiWindowCloseTicket> dupCloseRes = stack.BeginCloseWindow(StringView("confirm_dialog"));
        CHECK(kSuite, dupCloseRes.IsOk() && dupCloseRes.Value().closeRequestSeq == closeTicket.closeRequestSeq);

        // 4. Same-ID reopen while Closing: queues behind old instance and activates once old exits!
        const Result<UiWindowHandle> queuedReopenRes = stack.PushWindow(MakeConfirmDesc(true, false));
        CHECK(kSuite, queuedReopenRes.IsOk() && queuedReopenRes.Value().IsValid() &&
                          queuedReopenRes.Value() != closeTicket.handle);
        CHECK(kSuite, stack.GetStats().reopenQueuedCount == 1u);
        CHECK(kSuite, stack.GetWindowState(queuedReopenRes.Value()) == UiWindowState::Preparing);

        // Complete old close -> old instance cleans up once & queued reopen immediately activates at depth 4!
        CHECK(kSuite, stack.CompleteCloseWindow(closeTicket, UiWindowCloseReason::Completed).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, stack.GetStackDepth() == 4u);
        CHECK(kSuite, stack.GetWindowState(queuedReopenRes.Value()) == UiWindowState::Active);
        CHECK(kSuite, stack.GetTopWindowId() == StringView("confirm_dialog"));
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("confirm_dialog"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_confirm"));

        // Duplicate / timeout / cancel completions for old closeTicket MUST fail with StaleLease (exactly-once cleanup)!
        CHECK(kSuite, stack.CompleteCloseWindow(closeTicket, UiWindowCloseReason::TimedOut).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, stack.CompleteCloseWindow(closeTicket, UiWindowCloseReason::Canceled).Code() == ErrorCode::StaleLease);
        // Late old prepare ticket2 at same ID & same depth MUST fail with StaleLease and not disturb reopened window!
        CHECK(kSuite, stack.CompletePushWindow(ticket2).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, stack.GetWindowState(queuedReopenRes.Value()) == UiWindowState::Active);

        // First valid gesture on reopened confirm_dialog delivers action 104 EXACTLY ONCE!
        CHECK(kSuite, ui.BeginStep(ctx, 6u).IsOk());
        const Result<UiInputRouteResult> clickReopened =
            stack.ProcessPointerClick(confRect.CenterX(), confRect.CenterY(), 6u);
        CHECK(kSuite, clickReopened.IsOk() && clickReopened.Value().triggeredClick);
        CHECK(kSuite, ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size())) == 1u);
        CHECK(kSuite, drained[0].actionId == 104u);

        // 5. Middle-layer async close: repairs focus chain WITHOUT stealing top focus!
        const Result<UiWindowCloseTicket> invCloseRes = stack.BeginCloseWindow(StringView("inventory"));
        CHECK(kSuite, invCloseRes.IsOk());
        CHECK(kSuite, stack.CompleteCloseWindow(invCloseRes.Value(), UiWindowCloseReason::Completed).IsOk());
        CHECK(kSuite, stack.GetStackDepth() == 3u);
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("confirm_dialog"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_confirm"));

        // 6. Capacity exhaustion: fill stack to 32 -> 33rd Push fails OutOfCapacity leaving stack intact!
        stack.ClearAll();
        char nameBuf[32]{};
        for (uint32_t i = 0; i < UiWindowStack::kMaxWindowStackDepth; ++i) {
            (void)snprintf(nameBuf, sizeof(nameBuf), "cap_win_%u", i);
            UiWindowDesc d = MakeHudDesc();
            d.windowId = StringView(nameBuf, strlen(nameBuf));
            CHECK(kSuite, stack.PushWindow(d).IsOk());
        }
        CHECK(kSuite, stack.GetStackDepth() == UiWindowStack::kMaxWindowStackDepth);
        {
            UiWindowDesc overflowDesc = MakeHudDesc();
            overflowDesc.windowId = StringView("cap_overflow");
            CHECK(kSuite, stack.PushWindow(overflowDesc).Code() == ErrorCode::OutOfCapacity);
            CHECK(kSuite, stack.GetStackDepth() == UiWindowStack::kMaxWindowStackDepth);
        }

        // Pending reopen queue exhaustion: 16 Closing + 16 queued reopens (32 slots total) -> 17th fails OutOfCapacity!
        stack.ClearAll();
        FixedArray<UiWindowCloseTicket, 16> closingTickets{};
        for (uint32_t i = 0; i < 16u; ++i) {
            (void)snprintf(nameBuf, sizeof(nameBuf), "reopen_w_%u", i);
            UiWindowDesc d = MakeHudDesc();
            d.windowId = StringView(nameBuf, strlen(nameBuf));
            CHECK(kSuite, stack.PushWindow(d).IsOk());
            Result<UiWindowCloseTicket> ct = stack.BeginCloseWindow(d.windowId);
            CHECK(kSuite, ct.IsOk());
            closingTickets[i] = ct.Value();
            CHECK(kSuite, stack.BeginPushWindow(d, false).IsOk());
        }
        CHECK(kSuite, stack.GetStats().pendingRequests == 32u);
        {
            UiWindowDesc extra = MakeHudDesc();
            extra.windowId = StringView("reopen_w_0");
            const Result<UiWindowPrepareTicket> qFail = stack.BeginPushWindow(extra, false);
            CHECK(kSuite, qFail.IsErr() && (qFail.Code() == ErrorCode::AlreadyExists || qFail.Code() == ErrorCode::OutOfCapacity));
            // Try a fresh 17th window when all 32 slots are occupied -> OutOfCapacity, stack preserved!
            extra.windowId = StringView("reopen_extra_17");
            CHECK(kSuite, stack.BeginPushWindow(extra, false).Code() == ErrorCode::OutOfCapacity);
        }
        for (uint32_t i = 0; i < 16u; ++i) {
            CHECK(kSuite, stack.CompleteCloseWindow(closingTickets[i], UiWindowCloseReason::Completed).IsOk());
        }
        stack.ClearAll();
        CHECK(kSuite, stack.GetStackDepth() == 0u);
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 0u);
        CHECK(kSuite, stack.GetStats().activeDocuments == 0u);
        CHECK(kSuite, stack.GetStats().pendingRequests == 0u);
        CHECK(kSuite, stack.GetStats().inFlightCandidateDocs == 0u);

        const UiWindowStackStats st = stack.GetStats();
        fp = FoldU64(fp, st.prepareStartedCount);
        fp = FoldU64(fp, st.prepareCompletedCount);
        fp = FoldU64(fp, st.prepareCanceledCount);
        fp = FoldU64(fp, st.closeStartedCount);
        fp = FoldU64(fp, st.closeCompletedCount);
        fp = FoldU64(fp, st.duplicateCloseConsumed);
        fp = FoldU64(fp, st.reopenQueuedCount);
        fp = FoldU64(fp, st.staleAsyncCompletionsRejected);
        fp = FoldU64(fp, st.staleCloseCompletionsRejected);

        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s state_machine=5 async_reopen=1 stale_reject=1 cap_guard=1 fp=%016" PRIx64 "\n", kSuite, fp);
    }
    return fp;
}

// ---- WSTACK-11: C14-01 input contract, multi-pointer/secondary button, clip right-boundary & Back routing ----
inline uint64_t RunSuite11() noexcept {
    const char* kSuite = "WSTACK-11";
    const uint64_t failBefore = g_failures;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap{};
    {
        const AllocatorContext alloc = MakeAllocatorContext(heap);
        RhiFixture fx;
        CHECK(kSuite, fx.Init(alloc));

        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.allocator = alloc;
        uiCfg.device = fx.device.Get();
        uiCfg.graphics2D = &fx.g2d;
        uiCfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
        CHECK(kSuite, ui.Initialize(uiCfg).IsOk());
        RegisterBaseVirtualFiles(kSuite, ui);

        const UiContextHandle ctx = ui.CreateContext(StringView("ws11_ctx"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);
        CHECK(kSuite, ui.SetDispatchContext(ctx, 1u, 1u, 100u).IsOk());

        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = alloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        CHECK(kSuite, stack.PushWindow(MakeHudDesc()).IsOk());
        CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());

        // HitTestTargetId: UI button -> non-zero targetId; empty space -> 0 (game surface).
        const UiRectI swordRect = stack.GetWindowElementRect(StringView("inventory"), StringView("slot_sword")).Value();
        CHECK(kSuite, stack.HitTestTargetId(swordRect.CenterX(), swordRect.CenterY()) != 0u);
        CHECK(kSuite, stack.HitTestTargetId(1150, 650) == 0u);

        // 1. Background press BEFORE Modal (closeOnBackdropClick=true) pops -> Up on backdrop MUST NOT close modal!
        const Result<UiInputRouteResult> bgDown =
            stack.ProcessPointerDown(1u, UiPointerButton::Primary, 1150, 650, 1u);
        CHECK(kSuite, bgDown.IsOk() && !bgDown.Value().consumed && !bgDown.Value().captureStarted);
        CHECK(kSuite, stack.PushWindow(MakeConfirmDesc(true, true)).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());

        const Result<UiInputRouteResult> bgUpOnModal =
            stack.ProcessPointerUp(1u, UiPointerButton::Primary, 1150, 650, 2u);
        CHECK(kSuite, bgUpOnModal.IsOk() && bgUpOnModal.Value().captureCanceled &&
                          !bgUpOnModal.Value().backdropClosedWindow && !bgUpOnModal.Value().triggeredClick);
        CHECK(kSuite, stack.GetStackDepth() == 3u); // Modal still open!

        // 2. Secondary button MUST NOT close backdrop AND MUST NOT break active primary capture!
        const Result<UiInputRouteResult> secDown =
            stack.ProcessPointerDown(1u, UiPointerButton::Secondary, 1150, 650, 3u);
        const Result<UiInputRouteResult> secUp =
            stack.ProcessPointerUp(1u, UiPointerButton::Secondary, 1150, 650, 4u);
        CHECK(kSuite, secDown.IsOk() && secDown.Value().secondaryButtonIgnored && !secDown.Value().captureStarted);
        CHECK(kSuite, secUp.IsOk() && secUp.Value().secondaryButtonIgnored && !secUp.Value().backdropClosedWindow);
        CHECK(kSuite, stack.GetStackDepth() == 3u);

        const UiRectI confRect =
            stack.GetWindowElementRect(StringView("confirm_dialog"), StringView("btn_confirm")).Value();
        const UiRectI cancelRect =
            stack.GetWindowElementRect(StringView("confirm_dialog"), StringView("btn_cancel")).Value();

        // Primary Down on #btn_confirm -> Secondary Down/Up -> Primary capture MUST remain active -> Primary Up fires 104!
        CHECK(kSuite, ui.BeginStep(ctx, 5u).IsOk());
        CHECK(kSuite, stack.ProcessPointerDown(1u, UiPointerButton::Primary, confRect.CenterX(), confRect.CenterY(), 5u)
                          .Value()
                          .captureStarted);
        CHECK(kSuite, stack.ProcessPointerDown(1u, UiPointerButton::Secondary, cancelRect.CenterX(), cancelRect.CenterY(), 6u)
                          .Value()
                          .secondaryButtonIgnored);
        CHECK(kSuite, stack.ProcessPointerUp(1u, UiPointerButton::Secondary, cancelRect.CenterX(), cancelRect.CenterY(), 7u)
                          .Value()
                          .secondaryButtonIgnored);
        CHECK(kSuite, stack.IsPointerCaptureActive() && stack.GetCapturedPointerId() == 1u);

        // 3. Single-capture anti-takeover: Pointer 2 Down/Up MUST NOT take over or cancel Pointer 1's capture!
        const Result<UiInputRouteResult> ptr2Down =
            stack.ProcessPointerDown(2u, UiPointerButton::Primary, cancelRect.CenterX(), cancelRect.CenterY(), 8u);
        CHECK(kSuite, ptr2Down.IsOk() && ptr2Down.Value().secondPointerBlocked && !ptr2Down.Value().captureStarted);
        CHECK(kSuite, stack.IsPointerCaptureActive() && stack.GetCapturedPointerId() == 1u &&
                          stack.GetCapturedElementId() == StringView("btn_confirm"));
        const Result<UiInputRouteResult> ptr2Up =
            stack.ProcessPointerUp(2u, UiPointerButton::Primary, cancelRect.CenterX(), cancelRect.CenterY(), 9u);
        CHECK(kSuite, ptr2Up.IsOk() && ptr2Up.Value().secondPointerBlocked && !ptr2Up.Value().triggeredClick);
        CHECK(kSuite, stack.IsPointerCaptureActive() && stack.GetCapturedPointerId() == 1u);

        // Anonymous, device and generation identities must never alias. An
        // unrelated cancel, move or release cannot disturb a live press.
        const UiPointerId unrelated[] = {{UINT64_C(0x100000001)}, {1u, 2u, 1u}};
        for (const UiPointerId other : unrelated) {
            CHECK(kSuite, stack.ProcessPointerCancel(other, 9u).IsOk());
            CHECK(kSuite, stack.ProcessPointerMove(other, 1150, 650, 9u).IsOk());
            CHECK(kSuite, stack.ProcessPointerUp(other, confRect.CenterX(), confRect.CenterY(), 9u)
                              .Value().secondPointerBlocked);
            CHECK(kSuite, stack.IsPointerCaptureClickEligible());
        }

        // Now release Pointer 1 on #btn_confirm -> delivers action 104 EXACTLY ONCE!
        const Result<UiInputRouteResult> ptr1Up =
            stack.ProcessPointerUp(1u, UiPointerButton::Primary, confRect.CenterX(), confRect.CenterY(), 10u);
        CHECK(kSuite, ptr1Up.IsOk() && ptr1Up.Value().triggeredClick &&
                          ptr1Up.Value().hitElementId.Equals(StringView("btn_confirm")));
        FixedArray<UiActionEvent, 8> drained{};
        CHECK(kSuite, ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size())) == 1u);
        CHECK(kSuite, drained[0].actionId == 104u);

        CHECK(kSuite, ui.BeginStep(ctx, 6u).IsOk());
        const UiPointerId owner{UINT64_C(0x100000001), 2u, 4u};
        CHECK(kSuite, stack.ProcessPointerDown(owner, confRect.CenterX(), confRect.CenterY(), 101u).Value().captureStarted);
        CHECK(kSuite, stack.GetCapturedPointerId() == owner);
        CHECK(kSuite, !stack.ProcessPointerCancel({owner.number, 2u, 3u}, 102u).Value().captureCanceled);
        CHECK(kSuite, !stack.ProcessPointerCancel({owner.number, 1u, 4u}, 103u).Value().captureCanceled);
        CHECK(kSuite, !stack.ProcessPointerCancel({1u, 2u, 4u}, 104u).Value().captureCanceled);
        CHECK(kSuite, stack.ProcessPointerCancel(owner, 105u).Value().captureCanceled);
        CHECK(kSuite, !stack.ProcessPointerUp(owner, confRect.CenterX(), confRect.CenterY(), 106u).Value().triggeredClick);
        CHECK(kSuite, ui.PendingActionEvents(ctx).IsEmpty());
        CHECK(kSuite, stack.ProcessPointerDown(owner, confRect.CenterX(), confRect.CenterY(), 107u).Value().captureStarted);
        CHECK(kSuite, stack.ProcessPointerUp(owner, confRect.CenterX(), confRect.CenterY(), 108u).Value().triggeredClick);
        CHECK(kSuite, ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size())) == 1u);
        CHECK(kSuite, drained[0].actionId == 104u);

        // 4. Drag-out + move-back permanently revokes clickEligible (C14-01 contract)!
        CHECK(kSuite, ui.BeginStep(ctx, 11u).IsOk());
        CHECK(kSuite, stack.ProcessPointerDown(1u, UiPointerButton::Primary, confRect.CenterX(), confRect.CenterY(), 11u)
                          .Value()
                          .captureStarted);
        CHECK(kSuite, stack.IsPointerCaptureClickEligible());
        CHECK(kSuite, stack.ProcessPointerMove(1u, 1150, 650, 12u).IsOk());
        CHECK(kSuite, !stack.IsPointerCaptureClickEligible());
        CHECK(kSuite, stack.ProcessPointerMove(1u, confRect.CenterX(), confRect.CenterY(), 13u).IsOk());
        CHECK(kSuite, !stack.IsPointerCaptureClickEligible()); // Moving back NEVER restores click eligibility!
        const Result<UiInputRouteResult> upAfterDragBack =
            stack.ProcessPointerUp(1u, UiPointerButton::Primary, confRect.CenterX(), confRect.CenterY(), 14u);
        CHECK(kSuite, upAfterDragBack.IsOk() && !upAfterDragBack.Value().triggeredClick);
        CHECK(kSuite, ui.PendingActionEvents(ctx).Size() == 0u);

        // 5. Same-depth close & reopen: old Up rejected, next fresh press delivers ONCE!
        CHECK(kSuite, ui.BeginStep(ctx, 15u).IsOk());
        CHECK(kSuite, stack.ProcessPointerDown(1u, UiPointerButton::Primary, confRect.CenterX(), confRect.CenterY(), 15u)
                          .Value()
                          .captureStarted);
        CHECK(kSuite, stack.CloseWindow(StringView("confirm_dialog")).IsOk());
        CHECK(kSuite, stack.PushWindow(MakeConfirmDesc(true, true)).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, stack.GetStackDepth() == 3u); // Same depth!
        const Result<UiInputRouteResult> staleSameDepthUp =
            stack.ProcessPointerUp(1u, UiPointerButton::Primary, confRect.CenterX(), confRect.CenterY(), 16u);
        CHECK(kSuite, staleSameDepthUp.IsOk() && staleSameDepthUp.Value().captureCanceled &&
                          !staleSameDepthUp.Value().triggeredClick);
        CHECK(kSuite, ui.PendingActionEvents(ctx).Size() == 0u);

        // 6. Rotation (OnSurfaceChanged) & World switch (OnWorldChanged): stale Up ends gesture, next fresh click works once!
        CHECK(kSuite, stack.ProcessPointerDown(1u, UiPointerButton::Primary, confRect.CenterX(), confRect.CenterY(), 17u)
                          .Value()
                          .captureStarted);
        stack.OnSurfaceChanged(2u);
        CHECK(kSuite, !stack.IsPointerCaptureActive() && stack.GetSurfaceVersion() == 2u);
        const Result<UiInputRouteResult> upAfterRot =
            stack.ProcessPointerUp(1u, UiPointerButton::Primary, confRect.CenterX(), confRect.CenterY(), 18u);
        CHECK(kSuite, upAfterRot.IsOk() && upAfterRot.Value().captureCanceled && !upAfterRot.Value().triggeredClick);

        CHECK(kSuite, stack.ProcessPointerDown(1u, UiPointerButton::Primary, confRect.CenterX(), confRect.CenterY(), 19u)
                          .Value()
                          .captureStarted);
        stack.OnWorldChanged(99u);
        CHECK(kSuite, !stack.IsPointerCaptureActive() && stack.GetWorldKey() == 99u);
        const Result<UiInputRouteResult> upAfterWorld =
            stack.ProcessPointerUp(1u, UiPointerButton::Primary, confRect.CenterX(), confRect.CenterY(), 20u);
        CHECK(kSuite, upAfterWorld.IsOk() && upAfterWorld.Value().captureCanceled && !upAfterWorld.Value().triggeredClick);
        CHECK(kSuite, ui.PendingActionEvents(ctx).Size() == 0u);

        // Next fresh valid click on confirm_dialog succeeds EXACTLY ONCE!
        CHECK(kSuite, ui.BeginStep(ctx, 21u).IsOk());
        const Result<UiInputRouteResult> freshOk =
            stack.ProcessPointerClick(confRect.CenterX(), confRect.CenterY(), 21u);
        CHECK(kSuite, freshOk.IsOk() && freshOk.Value().triggeredClick);
        CHECK(kSuite, ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size())) == 1u);
        CHECK(kSuite, drained[0].actionId == 104u);

        // Fresh primary press+release on backdrop closes modal cleanly!
        const Result<UiInputRouteResult> freshBackdrop = stack.ProcessPointerClick(1150, 650, 22u);
        CHECK(kSuite, freshBackdrop.IsOk() && freshBackdrop.Value().backdropClosedWindow);
        CHECK(kSuite, stack.GetStackDepth() == 2u);

        // 7. Absolute-positioned element extending beyond clip right boundary: NEITHER pixels NOR hit outside clip!
        //    Container: left=40, top=100, width=200 (right clip edge = 240), height=120, position:relative; overflow:hidden.
        //    Child button: position:absolute; left=150 (abs x=190..330), top=20 (abs y=120..164), width=140, height=44.
        static const char* kClipOverflowRml =
            "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
            "<body><div id=\"clip_box\" style=\"display: block; position: relative; left: 40px; top: 100px; width: 200px; "
            "height: 120px; overflow: hidden; clip: always; background-color: #203040;\" data-model=\"game_ui\">"
            "<button id=\"btn_abs_clip\" style=\"position: absolute; left: 150px; top: 20px; width: 140px; height: 44px; "
            "margin-top: 0px;\" data-event-click=\"detail_equip(103)\">ClippedBtn</button>"
            "</div></body></rml>";
        UiWindowDesc clipDesc{};
        clipDesc.windowId = StringView("clip_win");
        clipDesc.mode = UiWindowMode::Overlay;
        clipDesc.isInlineRml = true;
        clipDesc.rmlContent = StringView(kClipOverflowRml);
        clipDesc.rmlPath = StringView("clip_win.rml");
        clipDesc.defaultFocusElementId = StringView("btn_abs_clip");
        CHECK(kSuite, stack.PushWindow(clipDesc).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());

        const UiRectI clipBoxRect = stack.GetWindowElementRect(StringView("clip_win"), StringView("clip_box")).Value();
        const UiRectI absBtnRect = stack.GetWindowElementRect(StringView("clip_win"), StringView("btn_abs_clip")).Value();
        const int32_t clipRight = clipBoxRect.x + clipBoxRect.width;
        CHECK(kSuite, clipRight == 240 && absBtnRect.x < clipRight && (absBtnRect.x + absBtnRect.width) > clipRight);

        // Render and verify GPU scissor strictly clips draws at clipRight (zero pixels outside right boundary)!
        fx.g2d.BeginFrame();
        ui.BeginFrame();
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, ui.RenderContext(ctx).IsOk());
        {
            const Span<const UiDrawRecord> draws = ui.LastFrameDraws();
            bool sawClippedScissor = false;
            for (size_t i = 0; i < draws.Size(); ++i) {
                if (draws[i].scissorEnabled) {
                    const int32_t scRight =
                        static_cast<int32_t>(draws[i].scissorRect.x) + static_cast<int32_t>(draws[i].scissorRect.width);
                    if (scRight <= clipRight && draws[i].scissorRect.width <= static_cast<uint32_t>(clipBoxRect.width)) {
                        sawClippedScissor = true;
                    }
                }
            }
            CHECK(kSuite, sawClippedScissor);
        }
        // Submit frame so deferred fences stay balanced.
        {
            rhi::CommandEncoder enc;
            CHECK(kSuite, enc.Initialize(*fx.device, alloc).IsOk());
            const rhi::SubmissionToken tok = fx.device->Submit(enc.Finish().Value()).Value();
            ui.NotifyFrameSubmitted(tok);
            fx.device->CompleteSubmissionsUpTo(tok.value);
            (void)ui.CollectDeferredDeletions(tok);
        }

        // Click OUTSIDE clip right boundary (x=280, inside button's 190..330, outside clip's 40..240) -> ZERO hit!
        CHECK(kSuite, ui.BeginStep(ctx, 23u).IsOk());
        const Result<UiInputRouteResult> clickOutsideClip = stack.ProcessPointerClick(280, absBtnRect.CenterY(), 23u);
        CHECK(kSuite, clickOutsideClip.IsOk() && !clickOutsideClip.Value().triggeredClick &&
                          !clickOutsideClip.Value().hitElementId.Equals(StringView("btn_abs_clip")));
        CHECK(kSuite, ui.PendingActionEvents(ctx).Size() == 0u);

        // Click INSIDE clipped visible portion (x=215, inside [190, 240)) -> HIT & fires action 103 EXACTLY ONCE!
        CHECK(kSuite, ui.BeginStep(ctx, 24u).IsOk());
        const Result<UiInputRouteResult> clickInsideClip = stack.ProcessPointerClick(215, absBtnRect.CenterY(), 24u);
        CHECK(kSuite, clickInsideClip.IsOk() && clickInsideClip.Value().triggeredClick &&
                          clickInsideClip.Value().hitElementId.Equals(StringView("btn_abs_clip")));
        CHECK(kSuite, ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size())) == 1u);
        CHECK(kSuite, drained[0].actionId == 103u);

        // 8. Back top-down routing: single Back closes AT MOST ONE layer; skips handleBackAction=false Overlay!
        CHECK(kSuite, stack.PopWindow().IsOk()); // remove clip_win
        UiWindowDesc noBackOverlay = MakeDetailDesc();
        noBackOverlay.handleBackAction = false;
        CHECK(kSuite, stack.PushWindow(noBackOverlay).IsOk());
        // Stack: hud(noBack) -> inventory(back=true) -> item_detail(noBack Overlay)
        const Result<UiBackActionResult> skipOverlayBack = stack.ProcessBackAction(25u);
        CHECK(kSuite, skipOverlayBack.IsOk() && skipOverlayBack.Value().handled && skipOverlayBack.Value().closedWindow &&
                          skipOverlayBack.Value().closedWindowId.Equals(StringView("inventory")) &&
                          stack.GetStackDepth() == 2u); // Closed ONLY inventory (single layer), item_detail still on top!

        const UiWindowStackStats st = stack.GetStats();
        CHECK(kSuite, st.secondaryButtonIgnoredCount >= 4u);
        CHECK(kSuite, st.secondPointerTakeoverBlockedCount >= 2u);
        fp = FoldU64(fp, st.secondaryButtonIgnoredCount);
        fp = FoldU64(fp, st.secondPointerTakeoverBlockedCount);
        fp = FoldU64(fp, st.canceledPointerReleases);
        fp = FoldU64(fp, st.backActionsHandled);

        stack.ClearAll();
        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s bg_modal=1 sec_btn=1 ptr2_block=1 drag_revoke=1 clip_right=1 fp=%016" PRIx64 "\n", kSuite, fp);
    }
    return fp;
}

// Helper C15 HUD checked consumer for WSTACK-12 3-consumer transaction.
class C15HudCheckedConsumer final : public UiLocaleConsumer<ICheckedLocaleConsumer, LocaleSnapshot> {
public:
    C15HudCheckedConsumer(UiSystem& ui, LocalizationServer& server, uint32_t* orderLog, uint32_t* orderCount) noexcept
        : UiLocaleConsumer<ICheckedLocaleConsumer, LocaleSnapshot>(ui),
          m_server(server),
          m_orderLog(orderLog),
          m_orderCount(orderCount) {}

protected:
    Result<void> BuildLocale(UiSystem& ui, const LocaleSnapshot& candidate, UiLocaleView& out) noexcept override {
        char ctxName[32]{};
        (void)snprintf(ctxName, sizeof(ctxName), "c15_hud_g%" PRIu64, candidate.generation);
        Result<UiContextHandle> cRes = ui.CreateContext(StringView(ctxName, strlen(ctxName)), 1280, 720, 1.0f);
        if (cRes.IsErr()) {
            return Result<void>::Failure(cRes.GetError());
        }
        out.context = cRes.Value();
        const StringView title = m_server.Get(StringView("ui.hud.title"), &candidate);
        Result<void> reqRes = RequireText(title, 20, 1.0f);
        if (reqRes.IsErr()) {
            return reqRes;
        }
        char rml[512]{};
        const int n = snprintf(rml, sizeof(rml),
                               "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
                               "<body><div class=\"hud-bar\"><div id=\"c15_title\" class=\"title\">%.*s</div>"
                               "<button id=\"c15_btn\">OK</button></div></body></rml>",
                               static_cast<int>(title.Size()), title.Data());
        if (n <= 0 || static_cast<size_t>(n) >= sizeof(rml)) {
            return Result<void>::Failure(Error{ErrorCode::BufferTooSmall, StringView("C15Test"), StringView("rml buf"), 1});
        }
        Result<UiDocumentHandle> dRes =
            ui.LoadDocumentFromMemory(out.context, StringView(rml, static_cast<size_t>(n)), StringView("c15_hud.rml"));
        if (dRes.IsErr()) {
            return Result<void>::Failure(dRes.GetError());
        }
        out.document = dRes.Value();
        if (Result<void> upd = ui.UpdateContext(out.context); upd.IsErr()) {
            return upd;
        }
        Result<UiElementHandle> aRes = ui.FindElementById(out.context, out.document, StringView("c15_btn"));
        if (aRes.IsErr()) {
            return Result<void>::Failure(aRes.GetError());
        }
        out.anchor = aRes.Value();
        return Result<void>::Success();
    }

    Result<void> ValidateOwner(const LocaleSnapshot& /*candidate*/, const UiLocaleView& /*view*/) noexcept override {
        return Result<void>::Success();
    }

public:
    void RecordRollbackMarker() noexcept {
        if (m_orderLog != nullptr && m_orderCount != nullptr && *m_orderCount < 16u) {
            m_orderLog[(*m_orderCount)++] = 1u;
        }
    }

private:
    LocalizationServer& m_server;
    uint32_t* m_orderLog = nullptr;
    uint32_t* m_orderCount = nullptr;
};

// Wrapper around C15HudCheckedConsumer to record exact rollback ordering in WSTACK-12.
class TrackedC15ProxyConsumer final : public ICheckedLocaleConsumer {
public:
    TrackedC15ProxyConsumer(C15HudCheckedConsumer& inner, uint32_t id, uint32_t* log, uint32_t* count) noexcept
        : m_inner(inner), m_id(id), m_log(log), m_count(count) {}

    Result<void> PrepareLocale(const LocaleSnapshot& candidate, const LocaleSnapshot& current) override {
        return m_inner.PrepareLocale(candidate, current);
    }
    Result<void> ValidateBeforeCommit(const LocaleSnapshot& candidate) noexcept override {
        return m_inner.ValidateBeforeCommit(candidate);
    }
    void CommitLocale(const LocaleSnapshot& candidate) noexcept override { m_inner.CommitLocale(candidate); }
    void RollbackLocale(const LocaleSnapshot& previous) noexcept override {
        if (*m_count < 16u) {
            m_log[(*m_count)++] = m_id;
        }
        m_inner.RollbackLocale(previous);
    }
    uint64_t AppliedGeneration() const noexcept override { return m_inner.AppliedGeneration(); }
    Error RecoveryError() const noexcept override { return m_inner.RecoveryError(); }

private:
    C15HudCheckedConsumer& m_inner;
    uint32_t m_id = 0u;
    uint32_t* m_log = nullptr;
    uint32_t* m_count = nullptr;
};

// Real C16 checked window stack consumer built on UiWindowStackLocaleConsumer!
class CheckedStackLocaleConsumer final : public UiWindowStackLocaleConsumer<ICheckedLocaleConsumer, LocaleSnapshot> {
public:
    CheckedStackLocaleConsumer(AllocatorContext alloc, LocalizationServer& server, UiWindowStack& stack,
                               uint32_t* rollbackLog, uint32_t* rollbackCount) noexcept
        : UiWindowStackLocaleConsumer<ICheckedLocaleConsumer, LocaleSnapshot>(stack),
          m_server(server),
          m_bufHud(alloc),
          m_bufInv(alloc),
          m_bufDetail(alloc),
          m_bufConfirm(alloc),
          m_rollbackLog(rollbackLog),
          m_rollbackCount(rollbackCount) {}

    bool missingLabel = false;
    bool optionalLabel = false;
    void SetHideConfirmButton(bool hide) noexcept { m_hideConfirmButton = hide; }
    void SetOccludeConfirmButton(bool occlude) noexcept { m_occludeConfirmButton = occlude; }
    void SetRollbackOrderId(uint32_t id) noexcept { m_id = id; }

protected:
    Result<void> BuildRefreshRequest(const LocaleSnapshot& candidate, const LocaleSnapshot& /*current*/,
                                     UiLocaleRefreshRequest& outRequest) noexcept override {
        const StringView tag = candidate.uiLocale.Tag();
        const bool isZh = (tag == StringView("zh-CN"));
        const StringView cssHref = isZh ? StringView("theme_zh.rcss") : StringView("theme_en.rcss");

        const StringView hudTitle = m_server.Get(StringView("ui.hud.title"), &candidate);
        const StringView invTitle = m_server.Get(StringView("ui.inv.title"), &candidate);
        const StringView detailTitle = m_server.Get(StringView("ui.detail.title"), &candidate);
        const StringView confirmTitle = m_server.Get(StringView("ui.confirm.title"), &candidate);

        if (!BuildLocalizedRml(m_bufHud, cssHref, StringView("hud-bar"), StringView("hud_title"), hudTitle,
                               StringView("btn_bag"), StringView("open_bag(100)"), StringView("Bag"), false) ||
            !BuildLocalizedRml(m_bufDetail, cssHref, StringView("detail-panel"), StringView("detail_title"),
                               detailTitle, StringView("btn_delete"), StringView("detail_delete(103)"),
                               StringView("Delete"), false)) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("C16Test"), StringView("RML OOM"), 1});
        }

        // Scrollable inventory panel to verify scroll preservation across locale switch!
        m_bufInv.Clear();
        if (!m_bufInv.TryAppend(StringView("<rml><head><link type=\"text/rcss\" href=\"")) ||
            !m_bufInv.TryAppend(cssHref) ||
            !m_bufInv.TryAppend(StringView("\"/><style>scrollbarvertical { width: 12px; }</style></head><body>"
                                           "<div class=\"inv-panel\" data-model=\"game_ui\">"
                                           "<div id=\"inv_title\" class=\"title\">")) ||
            !m_bufInv.TryAppend(invTitle) ||
            !m_bufInv.TryAppend(
                StringView("</div><div id=\"inv_scroll\" style=\"display: block; width: 320px; height: 120px; "
                           "overflow-y: scroll;\">"
                           "<button id=\"slot_sword\" data-event-click=\"inv_use(102)\">Sword</button>"
                           "<div style=\"display: block; height: 320px;\">Spacer</div>"
                           "</div></div></body></rml>"))) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("C16Test"), StringView("Inv OOM"), 2});
        }

        // Confirm dialog with optional hidden (non-empty rect!) or occluded button fault injection!
        m_bufConfirm.Clear();
        if (!m_bufConfirm.TryAppend(StringView("<rml><head><link type=\"text/rcss\" href=\"")) ||
            !m_bufConfirm.TryAppend(cssHref) ||
            !m_bufConfirm.TryAppend(StringView("\"/></head><body><div id=\"modal_backdrop\" class=\"modal-backdrop\">"
                                               "<div class=\"modal-box\" data-model=\"game_ui\">"
                                               "<div id=\"confirm_title\" class=\"title\">")) ||
            !m_bufConfirm.TryAppend(confirmTitle) ||
            !m_bufConfirm.TryAppend(StringView("</div><button id=\"btn_confirm\""))) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("C16Test"), StringView("Conf OOM"), 3});
        }
        if (m_hideConfirmButton) {
            // visibility: hidden retains a NON-EMPTY layout box — only IsHitTarget catches it!
            if (!m_bufConfirm.TryAppend(StringView(" style=\"visibility: hidden;\""))) {
                return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("C16Test"), StringView("OOM"), 4});
            }
        }
        if (!m_bufConfirm.TryAppend(StringView(" data-event-click=\"confirm_ok(104)\">")) ||
            !m_bufConfirm.TryAppend(StringView(missingLabel ? "<span>~</span>" : "OK")) ||
            !m_bufConfirm.TryAppend(StringView(optionalLabel ? "</button><span>~</span>" : "</button>"))) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("C16Test"), StringView("OOM"), 5});
        }
        if (m_occludeConfirmButton) {
            // Sibling blocker covering the entire modal-box!
            if (!m_bufConfirm.TryAppend(
                    StringView("<div id=\"occluder\" style=\"position: absolute; left: 0px; top: 0px; "
                               "width: 440px; height: 240px; background-color: #000000cc;\"></div>"))) {
                return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("C16Test"), StringView("OOM"), 6});
            }
        }
        if (!m_bufConfirm.TryAppend(StringView("</div></div></body></rml>"))) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("C16Test"), StringView("OOM"), 7});
        }

        m_reqBtn[0] = StringView("btn_confirm");
        uint32_t ovCount = 0u;
        if (m_stack.IsWindowAlive(StringView("hud"))) {
            m_overrides[ovCount] = UiWindowReloadSpec{};
            m_overrides[ovCount].windowId = StringView("hud");
            m_overrides[ovCount].reloadDocument = true;
            m_overrides[ovCount].isInlineRml = true;
            m_overrides[ovCount].rmlContent = m_bufHud.View();
            m_overrides[ovCount].rmlPath = StringView("hud_c16.rml");
            ++ovCount;
        }
        if (m_stack.IsWindowAlive(StringView("inventory"))) {
            m_overrides[ovCount] = UiWindowReloadSpec{};
            m_overrides[ovCount].windowId = StringView("inventory");
            m_overrides[ovCount].reloadDocument = true;
            m_overrides[ovCount].isInlineRml = true;
            m_overrides[ovCount].rmlContent = m_bufInv.View();
            m_overrides[ovCount].rmlPath = StringView("inv_c16.rml");
            ++ovCount;
        }
        if (m_stack.IsWindowAlive(StringView("item_detail"))) {
            m_overrides[ovCount] = UiWindowReloadSpec{};
            m_overrides[ovCount].windowId = StringView("item_detail");
            m_overrides[ovCount].reloadDocument = true;
            m_overrides[ovCount].isInlineRml = true;
            m_overrides[ovCount].rmlContent = m_bufDetail.View();
            m_overrides[ovCount].rmlPath = StringView("det_c16.rml");
            ++ovCount;
        }
        if (m_stack.IsWindowAlive(StringView("confirm_dialog"))) {
            m_overrides[ovCount] = UiWindowReloadSpec{};
            m_overrides[ovCount].windowId = StringView("confirm_dialog");
            m_overrides[ovCount].reloadDocument = true;
            m_overrides[ovCount].isInlineRml = true;
            m_overrides[ovCount].rmlContent = m_bufConfirm.View();
            m_overrides[ovCount].rmlPath = StringView("conf_c16.rml");
            m_overrides[ovCount].requiredHitElementIds = Span<const StringView>(m_reqBtn.Data(), 1u);
            ++ovCount;
        }

        outRequest = UiLocaleRefreshRequest{};
        outRequest.localeTag = tag;
        outRequest.localeGeneration = candidate.generation;
        outRequest.globalStylePathOrContent = cssHref;
        outRequest.applyGlobalStyle = true;
        outRequest.isInlineGlobalStyle = false;
        outRequest.overrides = Span<const UiWindowReloadSpec>(m_overrides.Data(), ovCount);
        outRequest.verifyCriticalHitTargets = true;
        return Result<void>::Success();
    }

    Result<void> ValidateOwner(const LocaleSnapshot& /*candidate*/) noexcept override {
        return Result<void>::Success();
    }

public:
    void NoteRollback() noexcept {
        if (m_rollbackLog != nullptr && m_rollbackCount != nullptr && *m_rollbackCount < 16u) {
            m_rollbackLog[(*m_rollbackCount)++] = m_id;
        }
    }

private:
    LocalizationServer& m_server;
    String m_bufHud;
    String m_bufInv;
    String m_bufDetail;
    String m_bufConfirm;
    FixedArray<UiWindowReloadSpec, 4> m_overrides{};
    FixedArray<StringView, 1> m_reqBtn{};
    bool m_hideConfirmButton = false;
    bool m_occludeConfirmButton = false;
    uint32_t m_id = 2u;
    uint32_t* m_rollbackLog = nullptr;
    uint32_t* m_rollbackCount = nullptr;
};

class TrackedC16ProxyConsumer final : public ICheckedLocaleConsumer {
public:
    TrackedC16ProxyConsumer(CheckedStackLocaleConsumer& inner, uint32_t id, uint32_t* log, uint32_t* count) noexcept
        : m_inner(inner), m_id(id), m_log(log), m_count(count) {}

    Result<void> PrepareLocale(const LocaleSnapshot& candidate, const LocaleSnapshot& current) override {
        return m_inner.PrepareLocale(candidate, current);
    }
    Result<void> ValidateBeforeCommit(const LocaleSnapshot& candidate) noexcept override {
        return m_inner.ValidateBeforeCommit(candidate);
    }
    void CommitLocale(const LocaleSnapshot& candidate) noexcept override { m_inner.CommitLocale(candidate); }
    void RollbackLocale(const LocaleSnapshot& previous) noexcept override {
        if (*m_count < 16u) {
            m_log[(*m_count)++] = m_id;
        }
        m_inner.RollbackLocale(previous);
    }
    uint64_t AppliedGeneration() const noexcept override { return m_inner.AppliedGeneration(); }
    Error RecoveryError() const noexcept override { return m_inner.RecoveryError(); }

private:
    CheckedStackLocaleConsumer& m_inner;
    uint32_t m_id = 0u;
    uint32_t* m_log = nullptr;
    uint32_t* m_count = nullptr;
};

class ThirdCheckedRejectorConsumer final : public ICheckedLocaleConsumer {
public:
    ThirdCheckedRejectorConsumer(uint32_t id, uint32_t* log, uint32_t* count) noexcept
        : m_id(id), m_log(log), m_count(count) {}

    bool rejectAtValidate = false;

    Result<void> PrepareLocale(const LocaleSnapshot& /*candidate*/, const LocaleSnapshot& /*current*/) override {
        return Result<void>::Success();
    }
    Result<void> ValidateBeforeCommit(const LocaleSnapshot& /*candidate*/) noexcept override {
        if (rejectAtValidate) {
            return Result<void>::Failure(Error{ErrorCode::StaleLease, StringView("C13Third"), StringView("reject"), 1});
        }
        return Result<void>::Success();
    }
    void CommitLocale(const LocaleSnapshot& candidate) noexcept override { m_gen = candidate.generation; }
    void RollbackLocale(const LocaleSnapshot& /*previous*/) noexcept override {
        if (*m_count < 16u) {
            m_log[(*m_count)++] = m_id;
        }
    }
    uint64_t AppliedGeneration() const noexcept override { return m_gen; }
    Error RecoveryError() const noexcept override { return Error{}; }

private:
    uint32_t m_id = 3u;
    uint32_t* m_log = nullptr;
    uint32_t* m_count = nullptr;
    uint64_t m_gen = 0u;
};

// ---- WSTACK-12: Real C13/C15/C16 3-consumer checked transaction, IsHitTarget, scroll/IME & mid-close ----
inline uint64_t RunSuite12() noexcept {
    const char* kSuite = "WSTACK-12";
    const uint64_t failBefore = g_failures;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap{};
    {
        const AllocatorContext alloc = MakeAllocatorContext(heap);
        RhiFixture fx;
        CHECK(kSuite, fx.Init(alloc));

        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.allocator = alloc;
        uiCfg.device = fx.device.Get();
        uiCfg.graphics2D = &fx.g2d;
        uiCfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
        CHECK(kSuite, ui.Initialize(uiCfg).IsOk());
        RegisterBaseVirtualFiles(kSuite, ui);

        const UiContextHandle ctx = ui.CreateContext(StringView("ws12_ctx"), 1280, 720, 1.0f).Value();
        CHECK(kSuite, ui.SetContextViewport(ctx, 1280, 720, 1.0f, UiRectI{16, 24, 1220, 670}).IsOk());
        CHECK(kSuite, ui.UpdateViewportLayout(ctx).IsOk());
        RegisterGameDataModel(kSuite, ui, ctx);
        CHECK(kSuite, ui.SetDispatchContext(ctx, 1u, 1u, 100u).IsOk());

        LocalizationServer locServer(alloc);
        CHECK(kSuite, locServer.AddLocaleNode(StringView("en-US")).IsOk());
        CHECK(kSuite, locServer.AddLocaleNode(StringView("zh-CN")).IsOk());
        CHECK(kSuite, locServer.AddLocaleNode(StringView("ja-JP")).IsOk());
        CHECK(kSuite, locServer.AddFallbackEdge(StringView("zh-CN"), StringView("en-US")).IsOk());
        CHECK(kSuite, locServer.AddFallbackEdge(StringView("ja-JP"), StringView("en-US")).IsOk());
        CHECK(kSuite, locServer.BuildFallbackGraph().IsOk());
        CHECK(kSuite, locServer.LoadStringTable(StringView("en-US"), StringView(kCsvEnUs), StringTableFormat::Csv).IsOk());
        CHECK(kSuite, locServer.LoadStringTable(StringView("zh-CN"), StringView(kCsvZhCn), StringTableFormat::Csv).IsOk());
        CHECK(kSuite, locServer.LoadStringTable(StringView("ja-JP"), StringView(kCsvJaJp), StringTableFormat::Csv).IsOk());

        // Scrollable inventory document for scroll-position preservation testing!
        static const char* kInvScrollEn =
            "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/>"
            "<style>scrollbarvertical { width: 12px; }</style></head>"
            "<body><div class=\"inv-panel\" data-model=\"game_ui\">"
            "<div id=\"inv_title\" class=\"title\">Inventory</div>"
            "<div id=\"inv_scroll\" style=\"display: block; width: 320px; height: 120px; overflow-y: scroll;\">"
            "<button id=\"slot_sword\" data-event-click=\"inv_use(102)\">Iron Sword</button>"
            "<div style=\"display: block; height: 320px;\">Spacer</div>"
            "</div></div></body></rml>";
        CHECK(kSuite, ui.SetMemoryFile(StringView("inv_scroll_en.rml"), StringView(kInvScrollEn)).IsOk());

        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = alloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        sCfg.initialLocaleTag = StringView("en-US");
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        CHECK(kSuite, stack.PushWindow(MakeHudDesc()).IsOk());
        UiWindowDesc invScrollDesc = MakeInventoryDesc();
        invScrollDesc.rmlPath = StringView("inv_scroll_en.rml");
        CHECK(kSuite, stack.PushWindow(invScrollDesc).IsOk());
        CHECK(kSuite, stack.PushWindow(MakeDetailDesc()).IsOk());
        CHECK(kSuite, stack.PushWindow(MakeConfirmDesc()).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());

        // A failed label measurement in a hidden menu must leave the live
        // stack unchanged, including when the same slot is prepared again.
        CanvasGlyphRasterizer interrupted;
        interrupted.SetCodepointHostFailure(0x58F0u, true);
        UiWindowDesc pendingMenu{};
        pendingMenu.windowId = StringView("retry_menu");
        pendingMenu.mode = UiWindowMode::Modal;
        pendingMenu.isInlineRml = true;
        pendingMenu.rmlContent = StringView(
            "<rml><head><style>body{font-family:NovaCJK;font-size:29px;}"
            "button{display:inline-block;}</style></head><body><button id='go'>声</button></body></rml>");
        ui.SetRasterizer(&interrupted);
        const auto menuBefore = ui.GetAtlas()->Stats().hostRasterizeFailureCount;
        const auto rejectedMenu = stack.BeginPushWindow(pendingMenu, true);
        CHECK(kSuite, rejectedMenu.IsErr());
        CHECK(kSuite, ui.GetAtlas()->Stats().hostRasterizeFailureCount > menuBefore);
        CHECK(kSuite, stack.GetStackDepth() == 4u && stack.GetTopWindowId() == StringView("confirm_dialog"));
        ui.SetRasterizer(nullptr);
        const auto retriedMenu = stack.PushWindow(pendingMenu);
        CHECK(kSuite, retriedMenu.IsOk() && stack.GetTopWindowId() == pendingMenu.windowId);
        CHECK(kSuite, stack.PopWindow().IsOk());
        CHECK(kSuite, stack.GetStackDepth() == 4u && stack.GetTopWindowId() == StringView("confirm_dialog"));

        FixedArray<uint32_t, 16> rbOrder{};
        uint32_t rbCount = 0u;
        C15HudCheckedConsumer c15Inner(ui, locServer, rbOrder.Data(), &rbCount);
        TrackedC15ProxyConsumer c15Consumer(c15Inner, 1u, rbOrder.Data(), &rbCount);
        CheckedStackLocaleConsumer c16Inner(alloc, locServer, stack, rbOrder.Data(), &rbCount);
        TrackedC16ProxyConsumer c16Consumer(c16Inner, 2u, rbOrder.Data(), &rbCount);
        ThirdCheckedRejectorConsumer c3Consumer(3u, rbOrder.Data(), &rbCount);

        CHECK(kSuite, locServer.AttachCheckedConsumer(1u, &c15Consumer).IsOk());
        CHECK(kSuite, locServer.AttachCheckedConsumer(2u, &c16Consumer).IsOk());
        CHECK(kSuite, locServer.AttachCheckedConsumer(3u, &c3Consumer).IsOk());

        // Publish initial en-US across all 3 checked consumers (gen 1).
        CHECK(kSuite, locServer.SetActiveLocale(StringView("en-US")).IsOk());
        CHECK(kSuite, c15Consumer.AppliedGeneration() == 1u && c16Consumer.AppliedGeneration() == 1u &&
                          c3Consumer.AppliedGeneration() == 1u);
        CHECK(kSuite, c15Inner.CollectRetired(*fx.device));

        // Set scroll offset on #inv_scroll and active IME composition on focused #btn_confirm, plus active press!
        CHECK(kSuite, stack.SetWindowElementScroll(StringView("inventory"), StringView("inv_scroll"), 0.0f, 60.0f).IsOk());
        float sLeft = 0.0f;
        float sTop = 0.0f;
        CHECK(kSuite, stack.GetWindowElementScroll(StringView("inventory"), StringView("inv_scroll"), sLeft, sTop).IsOk());
        CHECK(kSuite, sTop >= 59.0f);
        CHECK(kSuite, ui.ImeSetComposition(ctx, StringView("ni")).IsOk());
        CHECK(kSuite, ui.GetImeState(ctx).composing && ui.GetImeState(ctx).preeditText.Equals(StringView("ni")));

        // 1. Hidden candidate button (visibility: hidden, non-empty rect!) MUST be rejected by IsHitTarget!
        c16Inner.SetHideConfirmButton(true);
        const Result<void> hiddenRes = locServer.SetActiveLocale(StringView("zh-CN"));
        CHECK(kSuite, hiddenRes.IsErr() && hiddenRes.Code() == ErrorCode::IncompatibleContent);
        CHECK(kSuite, stack.GetStats().hiddenCandidateHitRejections >= 1u);
        CHECK(kSuite, stack.GetActiveLocaleTag() == StringView("en-US"));
        CHECK(kSuite, !locServer.IsQuarantined());
        CHECK(kSuite, ui.GetImeState(ctx).composing && ui.GetImeState(ctx).preeditText.Equals(StringView("ni")));
        c16Inner.SetHideConfirmButton(false);

        // 2. Occluded candidate button (covered by sibling div) MUST be rejected by IsHitTarget!
        c16Inner.SetOccludeConfirmButton(true);
        const Result<void> occlRes = locServer.SetActiveLocale(StringView("zh-CN"));
        CHECK(kSuite, occlRes.IsErr() && occlRes.Code() == ErrorCode::IncompatibleContent);
        CHECK(kSuite, stack.GetStats().hiddenCandidateHitRejections >= 2u);
        CHECK(kSuite, stack.GetActiveLocaleTag() == StringView("en-US"));
        c16Inner.SetOccludeConfirmButton(false);

        // 3. Real 3-consumer ValidateBeforeCommit failure in Consumer 3 -> reverse rollback 3 -> 2 -> 1!
        rbCount = 0u;
        c3Consumer.rejectAtValidate = true;
        const Result<void> thirdFail = locServer.SetActiveLocale(StringView("zh-CN"));
        CHECK(kSuite, thirdFail.IsErr() && thirdFail.Code() == ErrorCode::StaleLease);
        CHECK(kSuite, rbCount == 3u && rbOrder[0] == 3u && rbOrder[1] == 2u && rbOrder[2] == 1u);
        CHECK(kSuite, !locServer.IsQuarantined());
        CHECK(kSuite, locServer.Generation() == 1u && c15Consumer.AppliedGeneration() == 1u &&
                          c16Consumer.AppliedGeneration() == 1u && c3Consumer.AppliedGeneration() == 1u);
        CHECK(kSuite, stack.GetActiveLocaleTag() == StringView("en-US"));
        CHECK(kSuite, !stack.HasPendingLocaleRefresh());
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 4u);
        c3Consumer.rejectAtValidate = false;

#if NOVA_UI_ENABLE_DESKTOP_RASTERIZER
        // A required label may be missing while the button itself still has a hit rectangle.
        const auto previous = stack.GetWindowElementRect("confirm_dialog", "btn_confirm").Value();
        auto* desktop = ui.GetDesktopRasterizer();
        CHECK(kSuite, desktop != nullptr);
        desktop->SetCodepointBlocked('~', true);
        (void)ui.GetAtlas()->InvalidateCodepoint('~');
        c16Inner.missingLabel = true;
        const auto failedText = locServer.SetActiveLocale("zh-CN");
        CHECK(kSuite, failedText.Code() == ErrorCode::IncompatibleContent);
        CHECK(kSuite, locServer.Generation() == 1 && c16Consumer.AppliedGeneration() == 1);
        CHECK(kSuite, stack.GetActiveLocaleTag() == StringView("en-US") && !stack.HasPendingLocaleRefresh());
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_confirm"));
        CHECK(kSuite, ui.GetImeState(ctx).composing && ui.GetImeState(ctx).preeditText.Equals("ni"));
        const auto preserved = stack.GetWindowElementRect("confirm_dialog", "btn_confirm").Value();
        CHECK(kSuite, previous.x == preserved.x && previous.y == preserved.y &&
                      previous.width == preserved.width && previous.height == preserved.height);
        c16Inner.missingLabel = false;
        c16Inner.optionalLabel = true; // Still blocked, now outside the required target.
#endif

        // 4. Retry zh-CN succeeds across all 3 consumers: cancels old press, preserves focus, scroll & IME!
        const UiRectI confRect =
            stack.GetWindowElementRect(StringView("confirm_dialog"), StringView("btn_confirm")).Value();
        CHECK(kSuite, stack.ProcessPointerDown(0u, confRect.CenterX(), confRect.CenterY(), 1u).Value().captureStarted);
        CHECK(kSuite, locServer.SetActiveLocale(StringView("zh-CN")).IsOk());
#if NOVA_UI_ENABLE_DESKTOP_RASTERIZER
        desktop->SetCodepointBlocked('~', false);
        c16Inner.optionalLabel = false;
#endif
        CHECK(kSuite, locServer.Generation() == 2u && c15Consumer.AppliedGeneration() == 2u &&
                          c16Consumer.AppliedGeneration() == 2u && c3Consumer.AppliedGeneration() == 2u);
        CHECK(kSuite, stack.GetActiveLocaleTag() == StringView("zh-CN"));
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("confirm_dialog"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_confirm"));
        CHECK(kSuite, !stack.IsPointerCaptureActive());
        CHECK(kSuite, stack.GetWindowElementScroll(StringView("inventory"), StringView("inv_scroll"), sLeft, sTop).IsOk());
        CHECK(kSuite, sTop >= 59.0f);
        CHECK(kSuite, ui.GetImeState(ctx).composing && ui.GetImeState(ctx).preeditText.Equals(StringView("ni")));
        CHECK(kSuite, stack.IsWindowElementHitTarget(StringView("confirm_dialog"), StringView("btn_confirm")));

        // Stale Up from pre-switch press MUST NOT click new Chinese button!
        CHECK(kSuite, ui.BeginStep(ctx, 2u).IsOk());
        const Result<UiInputRouteResult> staleUp =
            stack.ProcessPointerUp(0u, confRect.CenterX(), confRect.CenterY(), 2u);
        CHECK(kSuite, staleUp.IsOk() && staleUp.Value().captureCanceled && !staleUp.Value().triggeredClick);
        CHECK(kSuite, ui.PendingActionEvents(ctx).Size() == 0u);

        // Next valid click on new Chinese #btn_confirm delivers action 104 EXACTLY ONCE!
        const UiRectI zhConfRect =
            stack.GetWindowElementRect(StringView("confirm_dialog"), StringView("btn_confirm")).Value();
        // A same-size safe viewport may move independently of the canvas.
        // Moving after replacement must preserve the live document's origin.
        CHECK(kSuite, ui.SetContextViewport(ctx, 1280, 720, 1.0f, UiRectI{23, 35, 1220, 670}).IsOk());
        CHECK(kSuite, ui.UpdateViewportLayout(ctx).IsOk());
        const auto moved = stack.GetWindowElementRect("confirm_dialog", "btn_confirm").Value();
        CHECK(kSuite, moved.x == zhConfRect.x + 7 && moved.y == zhConfRect.y + 11);
        CHECK(kSuite, stack.IsWindowElementHitTarget("confirm_dialog", "btn_confirm"));
        CHECK(kSuite, ui.SetContextViewport(ctx, 1280, 720, 1.0f, UiRectI{16, 24, 1220, 670}).IsOk());
        CHECK(kSuite, ui.UpdateViewportLayout(ctx).IsOk());
        const Result<UiInputRouteResult> zhClick =
            stack.ProcessPointerClick(zhConfRect.CenterX(), zhConfRect.CenterY(), 3u);
        CHECK(kSuite, zhClick.IsOk() && zhClick.Value().triggeredClick);
        FixedArray<UiActionEvent, 8> drained{};
        CHECK(kSuite, ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size())) == 1u);
        CHECK(kSuite, drained[0].actionId == 104u);
        CHECK(kSuite, c15Inner.CollectRetired(*fx.device));

        // 5. Mid-refresh window close invalidates candidate FIRST, then closes cleanly; late commit rejected StaleLease!
        UiLocaleRefreshRequest midReq{};
        midReq.localeTag = StringView("ja-JP");
        midReq.localeGeneration = 3u;
        midReq.globalStylePathOrContent = StringView("theme_en.rcss");
        midReq.applyGlobalStyle = true;
        midReq.reloadAllDocuments = true;
        CHECK(kSuite, stack.BeginLocaleRefresh(midReq).IsOk());
        CHECK(kSuite, stack.HasPendingLocaleRefresh() && !stack.IsPendingLocaleRefreshInvalidated());

        CHECK(kSuite, stack.CloseWindow(StringView("confirm_dialog")).IsOk());
        CHECK(kSuite, stack.IsPendingLocaleRefreshInvalidated());
        CHECK(kSuite, stack.GetStats().localeMidCloseInvalidations >= 1u);
        CHECK(kSuite, stack.GetStackDepth() == 3u);
        CHECK(kSuite, stack.GetTopWindowId() == StringView("item_detail"));
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("item_detail"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_delete"));
        // Late ValidateBeforeCommit / CommitLocaleRefresh MUST fail StaleLease (never overwrite new layout)!
        CHECK(kSuite, stack.ValidateBeforeCommitLocaleRefresh(3u, stack.GetSurfaceVersion()).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, stack.CommitLocaleRefresh().Code() == ErrorCode::StaleLease);
        CHECK(kSuite, stack.GetActiveLocaleTag() == StringView("zh-CN"));
        stack.RollbackLocaleRefresh();
        CHECK(kSuite, !stack.HasPendingLocaleRefresh());

        // Recovery after mid-refresh close: next click on item_detail #btn_delete delivers action 103 ONCE!
        const UiRectI detRect = stack.GetWindowElementRect(StringView("item_detail"), StringView("btn_delete")).Value();
        CHECK(kSuite, ui.BeginStep(ctx, 4u).IsOk());
        const Result<UiInputRouteResult> detClick = stack.ProcessPointerClick(detRect.CenterX(), detRect.CenterY(), 4u);
        CHECK(kSuite, detClick.IsOk() && detClick.Value().triggeredClick);
        CHECK(kSuite, ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size())) == 1u);
        CHECK(kSuite, drained[0].actionId == 103u);

        // 6. Mid-refresh OnWindowFocusLost also invalidates candidate FIRST!
        CHECK(kSuite, stack.BeginLocaleRefresh(midReq).IsOk());
        stack.OnWindowFocusLost();
        CHECK(kSuite, stack.IsPendingLocaleRefreshInvalidated());
        CHECK(kSuite, stack.ValidateBeforeCommitLocaleRefresh(3u, stack.GetSurfaceVersion()).Code() == ErrorCode::StaleLease);
        stack.RollbackLocaleRefresh();

        const UiWindowStackStats st = stack.GetStats();
        fp = FoldU64(fp, st.hiddenCandidateHitRejections);
        fp = FoldU64(fp, st.localeMidCloseInvalidations);
        fp = FoldU64(fp, st.localeRefreshSuccesses);
        fp = FoldU64(fp, st.localeRollbacks);

        locServer.DetachConsumer(3u);
        locServer.DetachConsumer(2u);
        locServer.DetachConsumer(1u);
        stack.ClearAll();
        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s checked_3consumer=1 rollback_321=1 hit_reject=2 scroll_ime=1 mid_close_blur=1 fp=%016" PRIx64 "\n",
               kSuite, fp);
    }
    return fp;
}

// ---- WSTACK-13: Shallow (4) vs Full (32) stack cost benchmark, steady-state 0-rebuild/0-scan & drain baseline ----
inline uint64_t RunSuite13() noexcept {
    const char* kSuite = "WSTACK-13";
    const uint64_t failBefore = g_failures;
    uint64_t fp = kFnvOffset;

    double shallowPushUs = 0.0;
    double shallowRouteUs = 0.0;
    double shallowCloseUs = 0.0;
    double fullPushUs = 0.0;
    double fullRouteUs = 0.0;
    double fullCloseUs = 0.0;
    uint64_t shallowRouteAllocs = 0u;
    uint64_t fullRouteAllocs = 0u;
    uint32_t shallowPeakDocs = 0u;
    uint32_t fullPeakDocs = 0u;
    uint32_t fullPeakSubs = 0u;
    uint32_t fullPeakPending = 0u;
    uint32_t fullPeakInFlight = 0u;
    uint64_t warmupBytes = 0u;
    uint64_t drainedBytes = 0u;

    HeapAllocator heap{};
    HeapAllocator stackHeap{};
    {
        const AllocatorContext alloc = MakeAllocatorContext(heap);
        const AllocatorContext stackAlloc = MakeAllocatorContext(stackHeap);
        RhiFixture fx;
        CHECK(kSuite, fx.Init(alloc));
        // Full 32-layer stack render needs larger Graphics2D test vertex/draw capacity than default 256/2048.
        CHECK(kSuite, fx.g2d.Initialize(alloc, 2048u, 32768u, 65536u).IsOk());

        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.allocator = alloc;
        uiCfg.device = fx.device.Get();
        uiCfg.graphics2D = &fx.g2d;
        uiCfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
        CHECK(kSuite, ui.Initialize(uiCfg).IsOk());
        RegisterBaseVirtualFiles(kSuite, ui);

        const UiContextHandle ctx = ui.CreateContext(StringView("ws13_ctx"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);

        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = stackAlloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        // Warmup round to establish steady-state allocator baseline.
        for (uint32_t w = 0; w < 2u; ++w) {
            CHECK(kSuite, stack.PushWindow(MakeHudDesc()).IsOk());
            CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
            CHECK(kSuite, stack.PushWindow(MakeDetailDesc()).IsOk());
            CHECK(kSuite, stack.PushWindow(MakeConfirmDesc()).IsOk());
            fx.g2d.BeginFrame();
            ui.BeginFrame();
            CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
            CHECK(kSuite, ui.RenderContext(ctx).IsOk());
            rhi::CommandEncoder enc;
            CHECK(kSuite, enc.Initialize(*fx.device, alloc).IsOk());
            const rhi::SubmissionToken tok = fx.device->Submit(enc.Finish().Value()).Value();
            ui.NotifyFrameSubmitted(tok);
            stack.ClearAll();
            fx.device->CompleteSubmissionsUpTo(tok.value);
            (void)ui.CollectDeferredDeletions(tok);
        }
        warmupBytes = stackHeap.ActiveBytes();

        constexpr uint32_t kSteadyFrames = 200u;

        // ---- Phase A: Shallow stack (depth = 4) ----
        const double t0 = NowMs();
        CHECK(kSuite, stack.PushWindow(MakeHudDesc()).IsOk());
        CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
        CHECK(kSuite, stack.PushWindow(MakeDetailDesc()).IsOk());
        CHECK(kSuite, stack.PushWindow(MakeConfirmDesc()).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        shallowPushUs = (NowMs() - t0) * 1000.0;
        shallowPeakDocs = stack.GetStats().activeDocuments;
        CHECK(kSuite, shallowPeakDocs == 4u);

        const UiWindowStackStats sBeforeRoute = stack.GetStats();
        const uint64_t allocBeforeShallowRoute = stackHeap.TotalAllocationCount() + heap.TotalAllocationCount();
        const double t1 = NowMs();
        for (uint32_t f = 0; f < kSteadyFrames; ++f) {
            const int32_t px = 450 + static_cast<int32_t>(f % 40u);
            const int32_t py = 280 + static_cast<int32_t>(f % 20u);
            CHECK(kSuite, stack.ProcessPointerMove(px, py, f + 1u).IsOk());
            CHECK(kSuite, stack.ProcessKeyEvent(32u, (f & 1u) == 0u, f + 1u).IsOk());
            (void)stack.HitTestTargetId(px, py);
        }
        shallowRouteUs = (NowMs() - t1) * 1000.0 / static_cast<double>(kSteadyFrames);
        shallowRouteAllocs = (stackHeap.TotalAllocationCount() + heap.TotalAllocationCount()) - allocBeforeShallowRoute;
        const UiWindowStackStats sAfterRoute = stack.GetStats();
        // Steady-state stack: ZERO document rebuilds, ZERO full-tree scans, ZERO barrier recomputes, ZERO Nova allocs!
        CHECK(kSuite, sAfterRoute.documentRebuildCount == sBeforeRoute.documentRebuildCount);
        CHECK(kSuite, sAfterRoute.fullTreeScanCount == sBeforeRoute.fullTreeScanCount);
        CHECK(kSuite, sAfterRoute.barrierRecomputeCount == sBeforeRoute.barrierRecomputeCount);
        CHECK(kSuite, shallowRouteAllocs == 0u);

        const double t2 = NowMs();
        for (uint32_t i = 0; i < 4u; ++i) {
            CHECK(kSuite, stack.PopWindow().IsOk());
        }
        shallowCloseUs = (NowMs() - t2) * 1000.0;

        // ---- Phase B: Full stack (depth = 32) ----
        char winIdBuf[32]{};
        const double t3 = NowMs();
        for (uint32_t i = 0; i < UiWindowStack::kMaxWindowStackDepth; ++i) {
            (void)snprintf(winIdBuf, sizeof(winIdBuf), "full_win_%u", i);
            UiWindowDesc d = (i == 31u) ? MakeConfirmDesc() : MakeHudDesc();
            d.windowId = StringView(winIdBuf, strlen(winIdBuf));
            if (i == 15u) {
                d.mode = UiWindowMode::Exclusive;
                d.rmlPath = StringView("exclusive.rml");
                d.defaultFocusElementId = StringView("btn_excl_close");
            }
            CHECK(kSuite, stack.PushWindow(d).IsOk());
        }
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        fullPushUs = (NowMs() - t3) * 1000.0;
        CHECK(kSuite, stack.GetStackDepth() == UiWindowStack::kMaxWindowStackDepth);
        CHECK(kSuite, stack.GetStats().activeDocuments == 32u);
        CHECK(kSuite, stack.GetStats().activeSubscriptions == 32u);

        const UiWindowStackStats fBeforeRoute = stack.GetStats();
        const uint64_t allocBeforeFullRoute = stackHeap.TotalAllocationCount() + heap.TotalAllocationCount();
        const double t4 = NowMs();
        for (uint32_t f = 0; f < kSteadyFrames; ++f) {
            const int32_t px = 450 + static_cast<int32_t>(f % 40u);
            const int32_t py = 280 + static_cast<int32_t>(f % 20u);
            CHECK(kSuite, stack.ProcessPointerMove(px, py, f + 1000u).IsOk());
            CHECK(kSuite, stack.ProcessKeyEvent(32u, (f & 1u) == 0u, f + 1000u).IsOk());
            (void)stack.HitTestTargetId(px, py);
        }
        fullRouteUs = (NowMs() - t4) * 1000.0 / static_cast<double>(kSteadyFrames);
        fullRouteAllocs = (stackHeap.TotalAllocationCount() + heap.TotalAllocationCount()) - allocBeforeFullRoute;
        const UiWindowStackStats fAfterRoute = stack.GetStats();
        CHECK(kSuite, fAfterRoute.documentRebuildCount == fBeforeRoute.documentRebuildCount);
        CHECK(kSuite, fAfterRoute.fullTreeScanCount == fBeforeRoute.fullTreeScanCount);
        CHECK(kSuite, fAfterRoute.barrierRecomputeCount == fBeforeRoute.barrierRecomputeCount);
        CHECK(kSuite, fullRouteAllocs == 0u);

        // Render full stack once, submit GPU fence, then pop all 32 layers measuring focus restoration.
        fx.g2d.BeginFrame();
        ui.BeginFrame();
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, ui.RenderContext(ctx).IsOk());
        rhi::CommandEncoder encFull;
        CHECK(kSuite, encFull.Initialize(*fx.device, alloc).IsOk());
        const rhi::SubmissionToken tokFull = fx.device->Submit(encFull.Finish().Value()).Value();
        ui.NotifyFrameSubmitted(tokFull);

        const double t5 = NowMs();
        for (uint32_t i = 0; i < UiWindowStack::kMaxWindowStackDepth; ++i) {
            CHECK(kSuite, stack.PopWindow().IsOk());
        }
        fullCloseUs = (NowMs() - t5) * 1000.0;

        fx.device->CompleteSubmissionsUpTo(tokFull.value);
        (void)ui.CollectDeferredDeletions(tokFull);

        const UiWindowStackStats finalSt = stack.GetStats();
        fullPeakDocs = finalSt.peakActiveDocuments;
        fullPeakSubs = finalSt.peakActiveSubscriptions;
        fullPeakPending = finalSt.peakPendingRequests;
        fullPeakInFlight = finalSt.peakInFlightCandidateDocs;
        drainedBytes = stackHeap.ActiveBytes();

        // Drain-to-warmup-baseline checks: all active/pending counts 0 and stack heap returns to warmup baseline!
        CHECK(kSuite, finalSt.activeDocuments == 0u);
        CHECK(kSuite, finalSt.activeSubscriptions == 0u);
        CHECK(kSuite, finalSt.pendingRequests == 0u);
        CHECK(kSuite, finalSt.inFlightCandidateDocs == 0u);
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 0u);
        CHECK(kSuite, ui.GetRenderStats().activeGeometries == 0u);
        CHECK(kSuite, ui.GetRenderStats().deferredPendingGeometries == 0u);
        CHECK(kSuite, drainedBytes == warmupBytes);

        fp = FoldU64(fp, shallowPeakDocs);
        fp = FoldU64(fp, fullPeakDocs);
        fp = FoldU64(fp, fullPeakSubs);
        fp = FoldU64(fp, shallowRouteAllocs);
        fp = FoldU64(fp, fullRouteAllocs);

        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, stackHeap);
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PERF_METRIC shallow_push_us=%.2f shallow_route_us=%.2f shallow_close_us=%.2f "
               "full_push_us=%.2f full_route_us=%.2f full_close_us=%.2f "
               "warmup_bytes=%" PRIu64 " drained_bytes=%" PRIu64 " stack_bytes=%u\n",
               shallowPushUs, shallowRouteUs, shallowCloseUs, fullPushUs, fullRouteUs, fullCloseUs, warmupBytes,
               drainedBytes, QueryWasmStackBytes());
        printf("PASS %s steady_rebuilds=0 steady_scans=0 steady_allocs=0 peak_docs=%u peak_subs=%u "
               "peak_pending=%u peak_inflight=%u drain_baseline=1 fp=%016" PRIx64 "\n",
               kSuite, fullPeakDocs, fullPeakSubs, fullPeakPending, fullPeakInFlight, fp);
    }
    return fp;
}

// ---- WSTACK-22: Cross-Scene Window Lifecycle Policies & Stale Epoch Ticket Invalidation ----
inline uint64_t RunSuite22() noexcept {
    const char* kSuite = "WSTACK-22";
    const uint64_t failBefore = g_failures;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap{};
    {
        const AllocatorContext alloc = MakeAllocatorContext(heap);
        RhiFixture fx;
        CHECK(kSuite, fx.Init(alloc));

        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.allocator = alloc;
        uiCfg.device = fx.device.Get();
        uiCfg.graphics2D = &fx.g2d;
        uiCfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
        CHECK(kSuite, ui.Initialize(uiCfg).IsOk());
        RegisterBaseVirtualFiles(kSuite, ui);

        const UiContextHandle ctx = ui.CreateContext(StringView("ws22_ctx"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);
        CHECK(kSuite, ui.SetDispatchContext(ctx, 1u, 1u, 100u).IsOk());

        BridgeCallbackLog cbLog{};
        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = alloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        sCfg.callbacks = MakeBridgeCallbacks(cbLog);
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        // Initial scene state & negative argument guards.
        CHECK(kSuite, !stack.IsInSceneTransition());
        CHECK(kSuite, stack.CurrentSceneEpoch() == 0u);
        CHECK(kSuite, stack.OnSceneTransitionBegin(0u).Code() == ErrorCode::InvalidArgument);
        CHECK(kSuite, stack.OnSceneTransitionComplete(1u).Code() == ErrorCode::InvalidState);

        // Layer 0: Persistent HUD across scenes.
        UiWindowDesc hudDesc = MakeHudDesc();
        hudDesc.isHudLayer = true;
        hudDesc.sceneTransitionPolicy = UiSceneTransitionPolicy::PersistAcrossScene;
        CHECK(kSuite, stack.PushWindow(hudDesc).IsOk());

        // Layer 1: HideAndRestoreOnScene Inventory (with custom saved focus & scroll).
        static const char* kScrollInvRml =
            "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
            "<body><div class=\"inv-panel\" style=\"overflow-y: auto;\" data-model=\"game_ui\">"
            "<div id=\"inv_title\" class=\"title\">Inventory</div>"
            "<div id=\"inv_scroll\" style=\"display: block; width: 320px; height: 120px; overflow-y: auto;\">"
            "<button id=\"slot_sword\" data-event-click=\"inv_use(102)\">Iron Sword</button>"
            "<button id=\"slot_potion\" data-event-click=\"inv_use(202)\">Health Potion</button>"
            "<button id=\"slot_shield\" data-event-click=\"inv_use(302)\">Oak Shield</button>"
            "<div style=\"display: block; height: 260px;\">Spacer</div>"
            "</div></div></body></rml>";
        UiWindowDesc invDesc = MakeInventoryDesc();
        invDesc.isInlineRml = true;
        invDesc.rmlContent = StringView(kScrollInvRml);
        invDesc.sceneTransitionPolicy = UiSceneTransitionPolicy::HideAndRestoreOnScene;
        CHECK(kSuite, stack.PushWindow(invDesc).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, stack.FocusWindowElement(StringView("inventory"), StringView("slot_potion")).IsOk());
        CHECK(kSuite, stack.SetWindowElementScroll(StringView("inventory"), StringView("inv_scroll"), 0.0f, 36.0f).IsOk());

        // Layer 2: CloseOnSceneChange ItemDetail.
        UiWindowDesc detailDesc = MakeDetailDesc();
        detailDesc.sceneTransitionPolicy = UiSceneTransitionPolicy::CloseOnSceneChange;
        CHECK(kSuite, stack.PushWindow(detailDesc).IsOk());

        // Layer 3: CloseOnSceneChange Closing window (async close ticket from epoch 0).
        UiWindowDesc closingWinDesc = MakeDetailDesc();
        closingWinDesc.windowId = StringView("scene_closing_win");
        closingWinDesc.sceneTransitionPolicy = UiSceneTransitionPolicy::CloseOnSceneChange;
        CHECK(kSuite, stack.PushWindow(closingWinDesc).IsOk());
        const Result<UiWindowCloseTicket> staleCloseRes = stack.BeginCloseWindow(StringView("scene_closing_win"));
        CHECK(kSuite, staleCloseRes.IsOk() && staleCloseRes.Value().sceneEpoch == 0u);
        const UiWindowCloseTicket staleCloseTicket = staleCloseRes.Value();

        // Layer 4: HideAndRestoreOnScene Modal ConfirmDialog.
        UiWindowDesc confirmDesc = MakeConfirmDesc(true, false);
        confirmDesc.sceneTransitionPolicy = UiSceneTransitionPolicy::HideAndRestoreOnScene;
        CHECK(kSuite, stack.PushWindow(confirmDesc).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, stack.HasActiveModalBarrier());
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("confirm_dialog"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_confirm"));

        // Async Preparing tickets created in epoch 0: one CloseOnSceneChange, one PersistAcrossScene.
        UiWindowDesc prepCloseDesc = MakeDetailDesc();
        prepCloseDesc.windowId = StringView("prep_close_win");
        prepCloseDesc.sceneTransitionPolicy = UiSceneTransitionPolicy::CloseOnSceneChange;
        const Result<UiWindowPrepareTicket> prepCloseRes = stack.BeginPushWindow(prepCloseDesc, true);
        CHECK(kSuite, prepCloseRes.IsOk() && prepCloseRes.Value().sceneEpoch == 0u);
        const UiWindowPrepareTicket prepCloseTicket = prepCloseRes.Value();

        UiWindowDesc prepPersistDesc = MakeDetailDesc();
        prepPersistDesc.windowId = StringView("prep_persist_win");
        prepPersistDesc.sceneTransitionPolicy = UiSceneTransitionPolicy::PersistAcrossScene;
        const Result<UiWindowPrepareTicket> prepPersistRes = stack.BeginPushWindow(prepPersistDesc, true);
        CHECK(kSuite, prepPersistRes.IsOk() && prepPersistRes.Value().sceneEpoch == 0u);
        const UiWindowPrepareTicket prepPersistTicket = prepPersistRes.Value();

        // Start active press capture on confirm_dialog before scene transition.
        const UiRectI confRect =
            stack.GetWindowElementRect(StringView("confirm_dialog"), StringView("btn_confirm")).Value();
        CHECK(kSuite, stack.ProcessPointerDown(1u, confRect.CenterX(), confRect.CenterY(), 1u).Value().captureStarted);
        CHECK(kSuite, stack.IsPointerCaptureActive());
        const uint32_t cancelAllBefore = cbLog.cancelAllCalls;

        // Drain earlier invalidations so we can observe WindowClosed invalidations from scene transition.
        FixedArray<UiTextureInvalidationEvent, 8> invEvents{};
        (void)stack.DrainTextureInvalidations(invEvents.AsSpan());

        // ---- Begin Scene Transition to Epoch 1 ----
        CHECK(kSuite, stack.OnSceneTransitionBegin(1u).IsOk());
        CHECK(kSuite, stack.IsInSceneTransition());
        CHECK(kSuite, stack.CurrentSceneEpoch() == 0u);
        CHECK(kSuite, !stack.IsPointerCaptureActive());
        CHECK(kSuite, cbLog.cancelAllCalls == cancelAllBefore + 1u);

        // CloseOnSceneChange windows closed cleanly & emitted WindowClosed texture invalidations.
        CHECK(kSuite, !stack.IsWindowAlive(StringView("item_detail")));
        CHECK(kSuite, !stack.IsWindowAlive(StringView("scene_closing_win")));
        CHECK(kSuite, stack.GetWindowState(StringView("prep_close_win")) == UiWindowState::Idle);
        const size_t closedInvCount = stack.DrainTextureInvalidations(invEvents.AsSpan());
        CHECK(kSuite, closedInvCount == 2u);
        CHECK(kSuite, invEvents[0].reason == UiTextureInvalidationReason::WindowClosed);
        CHECK(kSuite, invEvents[1].reason == UiTextureInvalidationReason::WindowClosed);

        // HideAndRestoreOnScene windows hidden during transition, modal barrier lifted!
        CHECK(kSuite, stack.IsWindowAlive(StringView("inventory")));
        CHECK(kSuite, !stack.IsWindowVisible(StringView("inventory")));
        CHECK(kSuite, stack.IsWindowAlive(StringView("confirm_dialog")));
        CHECK(kSuite, !stack.IsWindowVisible(StringView("confirm_dialog")));
        CHECK(kSuite, !stack.HasActiveModalBarrier());
        UiWindowInfo invInfo{};
        UiWindowInfo confInfo{};
        CHECK(kSuite, stack.GetWindowInfo(StringView("inventory"), invInfo).IsOk());
        CHECK(kSuite, stack.GetWindowInfo(StringView("confirm_dialog"), confInfo).IsOk());
        CHECK(kSuite, invInfo.hiddenBySceneTransition && !invInfo.acceptingActions &&
                          invInfo.sceneTransitionPolicy == UiSceneTransitionPolicy::HideAndRestoreOnScene);
        CHECK(kSuite, confInfo.hiddenBySceneTransition && !confInfo.acceptingActions);
        CHECK(kSuite, stack.FocusWindowElement(StringView("confirm_dialog"), StringView("btn_confirm")).Code() ==
                          ErrorCode::InvalidState);

        // PersistAcrossScene HUD stays visible, active, and receives clicks during transition!
        CHECK(kSuite, stack.IsWindowAlive(StringView("hud")));
        CHECK(kSuite, stack.IsWindowVisible(StringView("hud")));
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("hud"));
        const UiRectI skillRect = stack.GetWindowElementRect(StringView("hud"), StringView("btn_skill")).Value();
        CHECK(kSuite, ui.BeginStep(ctx, 2u).IsOk());
        const Result<UiInputRouteResult> hudClick =
            stack.ProcessPointerClick(skillRect.CenterX(), skillRect.CenterY(), 2u);
        CHECK(kSuite, hudClick.IsOk() && hudClick.Value().triggeredClick &&
                          hudClick.Value().hitWindowId.Equals(StringView("hud")));
        FixedArray<UiActionEvent, 8> drained{};
        CHECK(kSuite, ui.DrainActionEvents(ctx, drained.AsSpan()) == 1u);
        CHECK(kSuite, drained[0].actionId == 101u);

        // Stale async prepare & close tickets from old scene epoch rejected with StaleLease!
        CHECK(kSuite, stack.CompletePushWindow(prepCloseTicket).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, stack.CancelPreparingWindow(prepCloseTicket).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, stack.CompleteCloseWindow(staleCloseTicket).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, stack.GetStats().sceneStaleTicketsRejected >= 3u);

        // PersistAcrossScene preparing window completes cleanly across scene transition!
        CHECK(kSuite, stack.CompletePushWindow(prepPersistTicket).IsOk());
        CHECK(kSuite, stack.IsWindowAlive(StringView("prep_persist_win")));
        CHECK(kSuite, stack.IsWindowVisible(StringView("prep_persist_win")));
        CHECK(kSuite, stack.CloseWindow(StringView("prep_persist_win")).IsOk());

        // Idempotent repeat OnSceneTransitionBegin(1u) & wrong complete epoch guard.
        const uint64_t beginsBeforeRepeat = stack.GetStats().sceneTransitionBegins;
        CHECK(kSuite, stack.OnSceneTransitionBegin(1u).IsOk());
        CHECK(kSuite, stack.GetStats().sceneTransitionBegins == beginsBeforeRepeat);
        CHECK(kSuite, stack.OnSceneTransitionComplete(99u).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, stack.IsInSceneTransition());

        // ---- Complete Scene Transition to Epoch 1 ----
        CHECK(kSuite, stack.OnSceneTransitionComplete(1u).IsOk());
        CHECK(kSuite, !stack.IsInSceneTransition());
        CHECK(kSuite, stack.CurrentSceneEpoch() == 1u);

        // HideAndRestoreOnScene windows restored with modal barrier & deterministic focus stack!
        CHECK(kSuite, stack.IsWindowVisible(StringView("inventory")));
        CHECK(kSuite, stack.IsWindowVisible(StringView("confirm_dialog")));
        CHECK(kSuite, stack.HasActiveModalBarrier());
        CHECK(kSuite, cbLog.lastModalActive);
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("confirm_dialog"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_confirm"));
        CHECK(kSuite, stack.GetWindowInfo(StringView("confirm_dialog"), confInfo).IsOk());
        CHECK(kSuite, !confInfo.hiddenBySceneTransition && confInfo.acceptingActions);

        // Modal barrier blocks clicks on HUD again after restore!
        CHECK(kSuite, ui.BeginStep(ctx, 3u).IsOk());
        const Result<UiInputRouteResult> blockedHud =
            stack.ProcessPointerClick(skillRect.CenterX(), skillRect.CenterY(), 3u);
        CHECK(kSuite, blockedHud.IsOk() && blockedHud.Value().blockedByModal && !blockedHud.Value().triggeredClick);
        CHECK(kSuite, ui.PendingActionEvents(ctx).IsEmpty());

        // Pop confirm_dialog -> focus stack deterministically restores inventory #slot_potion & scroll!
        CHECK(kSuite, stack.PopWindow().IsOk());
        CHECK(kSuite, !stack.HasActiveModalBarrier());
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("inventory"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("slot_potion"));
        float sl = 0.0f;
        float st = 0.0f;
        CHECK(kSuite, stack.GetWindowElementScroll(StringView("inventory"), StringView("inv_scroll"), sl, st).IsOk());
        CHECK(kSuite, st >= 1.0f);

        // Backward epoch rejected; superseded transition epoch 2 -> 3 commits cleanly!
        CHECK(kSuite, stack.OnSceneTransitionBegin(1u).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, stack.OnSceneTransitionBegin(2u).IsOk());
        CHECK(kSuite, stack.OnSceneTransitionBegin(3u).IsOk());
        CHECK(kSuite, stack.OnSceneTransitionComplete(2u).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, stack.OnSceneTransitionComplete(3u).IsOk());
        CHECK(kSuite, stack.CurrentSceneEpoch() == 3u && !stack.IsInSceneTransition());

        const UiWindowStackStats stats = stack.GetStats();
        CHECK(kSuite, stats.sceneTransitionBegins == 3u);
        CHECK(kSuite, stats.sceneTransitionCompletes == 2u);
        CHECK(kSuite, stats.sceneClosedWindowCount >= 3u);
        CHECK(kSuite, stats.sceneHiddenWindowCount >= 2u);
        CHECK(kSuite, stats.sceneRestoredWindowCount >= 2u);
        fp = FoldU64(fp, stats.sceneTransitionBegins);
        fp = FoldU64(fp, stats.sceneTransitionCompletes);
        fp = FoldU64(fp, stats.sceneClosedWindowCount);
        fp = FoldU64(fp, stats.sceneHiddenWindowCount);
        fp = FoldU64(fp, stats.sceneRestoredWindowCount);
        fp = FoldU64(fp, stats.sceneStaleTicketsRejected);

        stack.ClearAll();
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 0u);
        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s scene_close=1 scene_hide_restore=1 scene_persist=1 stale_epoch_reject=1 fp=%016" PRIx64 "\n",
               kSuite, fp);
    }
    return fp;
}

// ---- WSTACK-23: OS/System Interruption Recovery, Capture Cancel, Policy Enforcement & Nested Idempotency ----
inline uint64_t RunSuite23() noexcept {
    const char* kSuite = "WSTACK-23";
    const uint64_t failBefore = g_failures;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap{};
    {
        const AllocatorContext alloc = MakeAllocatorContext(heap);
        RhiFixture fx;
        CHECK(kSuite, fx.Init(alloc));

        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.allocator = alloc;
        uiCfg.device = fx.device.Get();
        uiCfg.graphics2D = &fx.g2d;
        uiCfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
        CHECK(kSuite, ui.Initialize(uiCfg).IsOk());
        RegisterBaseVirtualFiles(kSuite, ui);

        const UiContextHandle ctx = ui.CreateContext(StringView("ws23_ctx"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);
        CHECK(kSuite, ui.SetDispatchContext(ctx, 1u, 1u, 100u).IsOk());

        BridgeCallbackLog cbLog{};
        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = alloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        sCfg.callbacks = MakeBridgeCallbacks(cbLog);
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        // Initial state & idempotent End when not interrupted.
        CHECK(kSuite, !stack.IsInterrupted());
        CHECK(kSuite, stack.GetInterruptionDepth() == 0u);
        CHECK(kSuite, stack.OnSystemInterruptionEnd().IsOk());
        CHECK(kSuite, !stack.IsInterrupted() && stack.GetStats().interruptionEnds == 0u);

        // Build mixed interruption-policy stack:
        //   0: hud (PreserveState)
        //   1: inventory (PauseAndCancelCaptures, focused #slot_potion)
        //   2: confirm_dialog (Modal, PauseAndCancelCaptures, focused #btn_confirm)
        //   3: item_detail (Overlay, CloseOnInterruption, focused #btn_delete)
        UiWindowDesc hudDesc = MakeHudDesc();
        hudDesc.interruptionPolicy = UiInterruptionPolicy::PreserveState;
        CHECK(kSuite, stack.PushWindow(hudDesc).IsOk());

        UiWindowDesc invDesc = MakeInventoryDesc();
        invDesc.interruptionPolicy = UiInterruptionPolicy::PauseAndCancelCaptures;
        CHECK(kSuite, stack.PushWindow(invDesc).IsOk());
        CHECK(kSuite, stack.FocusWindowElement(StringView("inventory"), StringView("slot_potion")).IsOk());

        UiWindowDesc confDesc = MakeConfirmDesc(true, false);
        confDesc.interruptionPolicy = UiInterruptionPolicy::PauseAndCancelCaptures;
        CHECK(kSuite, stack.PushWindow(confDesc).IsOk());

        UiWindowDesc tipDesc = MakeDetailDesc();
        tipDesc.interruptionPolicy = UiInterruptionPolicy::CloseOnInterruption;
        CHECK(kSuite, stack.PushWindow(tipDesc).IsOk());

        // Also start an async Preparing CloseOnInterruption window.
        UiWindowDesc prepIntDesc = MakeDetailDesc();
        prepIntDesc.windowId = StringView("prep_int_close");
        prepIntDesc.interruptionPolicy = UiInterruptionPolicy::CloseOnInterruption;
        const Result<UiWindowPrepareTicket> prepIntRes = stack.BeginPushWindow(prepIntDesc, true);
        CHECK(kSuite, prepIntRes.IsOk());
        const UiWindowPrepareTicket prepIntTicket = prepIntRes.Value();

        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("item_detail"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_delete"));

        // Start active drag/pointer capture on item_detail #btn_delete.
        const UiRectI delRect = stack.GetWindowElementRect(StringView("item_detail"), StringView("btn_delete")).Value();
        const UiRectI confRect =
            stack.GetWindowElementRect(StringView("confirm_dialog"), StringView("btn_confirm")).Value();
        CHECK(kSuite, stack.ProcessPointerDown(7u, delRect.CenterX(), delRect.CenterY(), 1u).Value().captureStarted);
        CHECK(kSuite, stack.IsPointerCaptureActive());
        const uint32_t cancelAllBefore = cbLog.cancelAllCalls;

        // ---- Interruption Begin (AppBackground) ----
        CHECK(kSuite, stack.OnSystemInterruptionBegin(UiInterruptionReason::AppBackground).IsOk());
        CHECK(kSuite, stack.IsInterrupted() && stack.GetInterruptionDepth() == 1u);
        CHECK(kSuite, !stack.IsPointerCaptureActive());
        CHECK(kSuite, cbLog.cancelAllCalls == cancelAllBefore + 1u);

        // Stale pointer release after interruption MUST cancel with zero clicks!
        CHECK(kSuite, ui.BeginStep(ctx, 2u).IsOk());
        const Result<UiInputRouteResult> staleUp =
            stack.ProcessPointerUp(7u, delRect.CenterX(), delRect.CenterY(), 2u);
        CHECK(kSuite, staleUp.IsOk() && staleUp.Value().captureCanceled && !staleUp.Value().triggeredClick);
        CHECK(kSuite, ui.PendingActionEvents(ctx).IsEmpty());

        // CloseOnInterruption windows closed cleanly; stale prepare ticket rejected!
        CHECK(kSuite, !stack.IsWindowAlive(StringView("item_detail")));
        CHECK(kSuite, stack.GetWindowState(StringView("prep_int_close")) == UiWindowState::Idle);
        CHECK(kSuite, stack.CompletePushWindow(prepIntTicket).Code() == ErrorCode::StaleLease);

        // PauseAndCancelCaptures windows suspended; PreserveState HUD untouched!
        UiWindowInfo hudInfo{};
        UiWindowInfo invInfo{};
        UiWindowInfo confInfo{};
        CHECK(kSuite, stack.GetWindowInfo(StringView("hud"), hudInfo).IsOk());
        CHECK(kSuite, stack.GetWindowInfo(StringView("inventory"), invInfo).IsOk());
        CHECK(kSuite, stack.GetWindowInfo(StringView("confirm_dialog"), confInfo).IsOk());
        CHECK(kSuite, !hudInfo.pausedByInterruption && hudInfo.interruptionPolicy == UiInterruptionPolicy::PreserveState);
        CHECK(kSuite, invInfo.pausedByInterruption && !invInfo.acceptingActions);
        CHECK(kSuite, confInfo.pausedByInterruption && !confInfo.acceptingActions);

        // Modal barrier at confirm_dialog stays intact during interruption & blocks clicks/keys/Back!
        CHECK(kSuite, stack.HasActiveModalBarrier());
        const Result<UiInputRouteResult> clickPausedModal =
            stack.ProcessPointerClick(confRect.CenterX(), confRect.CenterY(), 3u);
        CHECK(kSuite, clickPausedModal.IsOk() && clickPausedModal.Value().blockedByModal &&
                          !clickPausedModal.Value().triggeredClick);
        const Result<UiBackActionResult> backPausedModal = stack.ProcessBackAction(4u);
        CHECK(kSuite, backPausedModal.IsOk() && backPausedModal.Value().handled &&
                          backPausedModal.Value().blockedByModal && !backPausedModal.Value().closedWindow);
        CHECK(kSuite, stack.IsWindowAlive(StringView("confirm_dialog")));
        CHECK(kSuite, ui.PendingActionEvents(ctx).IsEmpty());

        // ---- Nested / Repeated Interruptions across all 4 reasons ----
        const uint64_t pausedCountAfterFirst = stack.GetStats().interruptionPausedWindowCount;
        CHECK(kSuite, stack.OnSystemInterruptionBegin(UiInterruptionReason::FocusLost).IsOk());
        CHECK(kSuite, stack.OnSystemInterruptionBegin(UiInterruptionReason::SystemOverlay).IsOk());
        CHECK(kSuite, stack.OnSystemInterruptionBegin(UiInterruptionReason::AudioOrCall).IsOk());
        CHECK(kSuite, stack.GetInterruptionDepth() == 4u && stack.IsInterrupted());
        // Already-paused windows MUST NOT be double-counted!
        CHECK(kSuite, stack.GetStats().interruptionPausedWindowCount == pausedCountAfterFirst);

        // Partial unwinds stay interrupted until outermost End!
        CHECK(kSuite, stack.OnSystemInterruptionEnd().IsOk());
        CHECK(kSuite, stack.IsInterrupted() && stack.GetInterruptionDepth() == 3u);
        CHECK(kSuite, stack.OnSystemInterruptionEnd().IsOk());
        CHECK(kSuite, stack.OnSystemInterruptionEnd().IsOk());
        CHECK(kSuite, stack.IsInterrupted() && stack.GetInterruptionDepth() == 1u);
        CHECK(kSuite, stack.GetWindowInfo(StringView("confirm_dialog"), confInfo).IsOk() &&
                          confInfo.pausedByInterruption);

        // Final End resumes deterministically!
        CHECK(kSuite, stack.OnSystemInterruptionEnd().IsOk());
        CHECK(kSuite, !stack.IsInterrupted() && stack.GetInterruptionDepth() == 0u);
        // Extra End is an idempotent no-op!
        const uint64_t endsBeforeExtra = stack.GetStats().interruptionEnds;
        CHECK(kSuite, stack.OnSystemInterruptionEnd().IsOk());
        CHECK(kSuite, stack.GetStats().interruptionEnds == endsBeforeExtra);

        // Verify confirm_dialog & inventory unpaused, barrier intact, focus deterministically restored!
        CHECK(kSuite, stack.GetWindowInfo(StringView("confirm_dialog"), confInfo).IsOk());
        CHECK(kSuite, !confInfo.pausedByInterruption && confInfo.acceptingActions);
        CHECK(kSuite, stack.HasActiveModalBarrier());
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("confirm_dialog"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_confirm"));

        // Fresh click on resumed confirm_dialog delivers action 104 EXACTLY ONCE!
        CHECK(kSuite, ui.BeginStep(ctx, 5u).IsOk());
        const Result<UiInputRouteResult> freshClick =
            stack.ProcessPointerClick(confRect.CenterX(), confRect.CenterY(), 5u);
        CHECK(kSuite, freshClick.IsOk() && freshClick.Value().triggeredClick);
        FixedArray<UiActionEvent, 8> drained{};
        CHECK(kSuite, ui.DrainActionEvents(ctx, drained.AsSpan()) == 1u && drained[0].actionId == 104u);

        // Pop confirm_dialog -> focus restores to inventory #slot_potion!
        CHECK(kSuite, stack.PopWindow().IsOk());
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("inventory"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("slot_potion"));

        // Modal window with CloseOnInterruption: closes cleanly & drops barrier on FocusLost!
        UiWindowDesc closeModalDesc = MakeConfirmDesc(true, false);
        closeModalDesc.interruptionPolicy = UiInterruptionPolicy::CloseOnInterruption;
        CHECK(kSuite, stack.PushWindow(closeModalDesc).IsOk());
        CHECK(kSuite, stack.HasActiveModalBarrier());
        CHECK(kSuite, stack.OnSystemInterruptionBegin(UiInterruptionReason::FocusLost).IsOk());
        CHECK(kSuite, !stack.IsWindowAlive(StringView("confirm_dialog")));
        CHECK(kSuite, !stack.HasActiveModalBarrier());
        CHECK(kSuite, !cbLog.lastModalActive);
        CHECK(kSuite, stack.OnSystemInterruptionEnd().IsOk());
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("inventory"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("slot_potion"));

        const UiWindowStackStats stats = stack.GetStats();
        CHECK(kSuite, stats.interruptionBegins == 5u);
        CHECK(kSuite, stats.interruptionEnds == 5u);
        CHECK(kSuite, stats.interruptionClosedWindowCount == 3u);
        CHECK(kSuite, stats.interruptionCaptureCancelCount == 5u);
        fp = FoldU64(fp, stats.interruptionBegins);
        fp = FoldU64(fp, stats.interruptionEnds);
        fp = FoldU64(fp, stats.interruptionClosedWindowCount);
        fp = FoldU64(fp, stats.interruptionPausedWindowCount);
        fp = FoldU64(fp, stats.interruptionCaptureCancelCount);

        stack.ClearAll();
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 0u);
        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s interrupt_capture=1 interrupt_policies=3 nested_idempotent=1 modal_restore=1 fp=%016" PRIx64
               "\n",
               kSuite, fp);
    }
    return fp;
}

// ---- WSTACK-24: Cross-Scene + System Interruption Overlap, Confirm Arm Pause & 25-Round Zero-Leak Soak ----
inline uint64_t RunSuite24() noexcept {
    const char* kSuite = "WSTACK-24";
    const uint64_t failBefore = g_failures;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap{};
    {
        const AllocatorContext alloc = MakeAllocatorContext(heap);
        RhiFixture fx;
        CHECK(kSuite, fx.Init(alloc));

        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.allocator = alloc;
        uiCfg.device = fx.device.Get();
        uiCfg.graphics2D = &fx.g2d;
        uiCfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
        CHECK(kSuite, ui.Initialize(uiCfg).IsOk());
        RegisterBaseVirtualFiles(kSuite, ui);

        const UiContextHandle ctx = ui.CreateContext(StringView("ws24_ctx"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);
        CHECK(kSuite, ui.SetDispatchContext(ctx, 1u, 1u, 100u).IsOk());

        BridgeCallbackLog cbLog{};
        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = alloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        sCfg.callbacks = MakeBridgeCallbacks(cbLog);
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        // Setup HUD (Persist + Preserve) + Guarded ConfirmDialog (HideAndRestore + PauseAndCancelCaptures, 1.0s arm).
        UiWindowDesc hudDesc = MakeHudDesc();
        hudDesc.isHudLayer = true;
        hudDesc.sceneTransitionPolicy = UiSceneTransitionPolicy::PersistAcrossScene;
        hudDesc.interruptionPolicy = UiInterruptionPolicy::PreserveState;
        CHECK(kSuite, stack.PushWindow(hudDesc).IsOk());

        UiConfirmDialogDesc guardDesc{};
        guardDesc.windowDesc = MakeConfirmDesc(true, false);
        guardDesc.windowDesc.sceneTransitionPolicy = UiSceneTransitionPolicy::HideAndRestoreOnScene;
        guardDesc.windowDesc.interruptionPolicy = UiInterruptionPolicy::PauseAndCancelCaptures;
        guardDesc.confirmElementId = StringView("btn_confirm");
        guardDesc.cancelElementId = StringView("btn_cancel");
        guardDesc.requestTag = 777u;
        guardDesc.confirmArmDelaySeconds = 1.0f;
        guardDesc.autoCloseOnDecision = false;
        CHECK(kSuite, stack.PushConfirmDialog(guardDesc).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, !stack.IsConfirmDialogArmed(StringView("confirm_dialog")));

        // Overlap Order A: SceneBegin(1) -> InterruptBegin -> Update(2.0s) -> InterruptEnd -> SceneComplete(1).
        CHECK(kSuite, stack.OnSceneTransitionBegin(1u).IsOk());
        CHECK(kSuite, stack.OnSystemInterruptionBegin(UiInterruptionReason::AppBackground).IsOk());
        // While hidden & paused, confirm arm delay MUST NOT expire!
        CHECK(kSuite, stack.Update(2.0).IsOk());
        CHECK(kSuite, !stack.IsConfirmDialogArmed(StringView("confirm_dialog")));

        CHECK(kSuite, stack.OnSystemInterruptionEnd().IsOk());
        // Still in scene transition: confirm_dialog MUST remain hidden & not accepting actions!
        UiWindowInfo info{};
        CHECK(kSuite, stack.GetWindowInfo(StringView("confirm_dialog"), info).IsOk());
        CHECK(kSuite, info.hiddenBySceneTransition && !info.pausedByInterruption && !info.acceptingActions);
        CHECK(kSuite, !stack.IsWindowVisible(StringView("confirm_dialog")));

        CHECK(kSuite, stack.OnSceneTransitionComplete(1u).IsOk());
        CHECK(kSuite, stack.IsWindowVisible(StringView("confirm_dialog")));
        CHECK(kSuite, stack.HasActiveModalBarrier());
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("confirm_dialog"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_confirm"));
        CHECK(kSuite, !stack.IsConfirmDialogArmed(StringView("confirm_dialog")));

        // Overlap Order B: InterruptBegin -> SceneBegin(2) -> SceneComplete(2) -> InterruptEnd.
        CHECK(kSuite, stack.OnSystemInterruptionBegin(UiInterruptionReason::AudioOrCall).IsOk());
        CHECK(kSuite, stack.OnSceneTransitionBegin(2u).IsOk());
        CHECK(kSuite, stack.OnSceneTransitionComplete(2u).IsOk());
        // Still interrupted: confirm_dialog MUST remain paused & not accepting actions!
        CHECK(kSuite, stack.GetWindowInfo(StringView("confirm_dialog"), info).IsOk());
        CHECK(kSuite, !info.hiddenBySceneTransition && info.pausedByInterruption && !info.acceptingActions);
        CHECK(kSuite, stack.Update(2.0).IsOk());
        CHECK(kSuite, !stack.IsConfirmDialogArmed(StringView("confirm_dialog")));

        CHECK(kSuite, stack.OnSystemInterruptionEnd().IsOk());
        CHECK(kSuite, stack.GetWindowInfo(StringView("confirm_dialog"), info).IsOk());
        CHECK(kSuite, !info.hiddenBySceneTransition && !info.pausedByInterruption && info.acceptingActions);
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("confirm_dialog"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_confirm"));

        // Now advance 1.1s while active -> confirm dialog arms cleanly and click succeeds!
        CHECK(kSuite, stack.Update(1.1).IsOk());
        CHECK(kSuite, stack.IsConfirmDialogArmed(StringView("confirm_dialog")));
        const UiRectI confRect =
            stack.GetWindowElementRect(StringView("confirm_dialog"), StringView("btn_confirm")).Value();
        CHECK(kSuite, ui.BeginStep(ctx, 10u).IsOk());
        const Result<UiInputRouteResult> armedClick =
            stack.ProcessPointerClick(confRect.CenterX(), confRect.CenterY(), 10u);
        CHECK(kSuite, armedClick.IsOk() && armedClick.Value().triggeredClick);
        CHECK(kSuite, stack.GetConfirmDialogResult(StringView("confirm_dialog")).Value().outcome ==
                          UiConfirmOutcome::Confirmed);
        FixedArray<UiActionEvent, 8> drained{};
        CHECK(kSuite, ui.DrainActionEvents(ctx, drained.AsSpan()) == 1u && drained[0].actionId == 104u);
        CHECK(kSuite, stack.PopWindow().IsOk());

        // 25-round interleaved scene transition + nested interruption soak -> 0 leaks, 0 stale docs!
        uint64_t nextEpoch = 10u;
        for (uint32_t round = 0u; round < 25u; ++round) {
            UiWindowDesc invD = MakeInventoryDesc();
            invD.sceneTransitionPolicy = UiSceneTransitionPolicy::HideAndRestoreOnScene;
            invD.interruptionPolicy = UiInterruptionPolicy::PauseAndCancelCaptures;
            CHECK(kSuite, stack.PushWindow(invD).IsOk());

            UiWindowDesc detD = MakeDetailDesc();
            detD.sceneTransitionPolicy = UiSceneTransitionPolicy::CloseOnSceneChange;
            detD.interruptionPolicy = UiInterruptionPolicy::CloseOnInterruption;
            CHECK(kSuite, stack.PushWindow(detD).IsOk());

            UiWindowDesc prepD = MakeConfirmDesc(true, false);
            prepD.sceneTransitionPolicy = UiSceneTransitionPolicy::CloseOnSceneChange;
            const Result<UiWindowPrepareTicket> pt = stack.BeginPushWindow(prepD, true);
            CHECK(kSuite, pt.IsOk());

            const UiInterruptionReason reason = static_cast<UiInterruptionReason>(round % 4u);
            if ((round & 1u) == 0u) {
                CHECK(kSuite, stack.OnSceneTransitionBegin(nextEpoch).IsOk());
                CHECK(kSuite, stack.CompletePushWindow(pt.Value()).Code() == ErrorCode::StaleLease);
                CHECK(kSuite, stack.OnSystemInterruptionBegin(reason).IsOk());
                CHECK(kSuite, stack.OnSystemInterruptionEnd().IsOk());
                CHECK(kSuite, stack.OnSceneTransitionComplete(nextEpoch).IsOk());
            } else {
                CHECK(kSuite, stack.OnSystemInterruptionBegin(reason).IsOk());
                CHECK(kSuite, stack.OnSceneTransitionBegin(nextEpoch).IsOk());
                CHECK(kSuite, stack.CompletePushWindow(pt.Value()).Code() == ErrorCode::StaleLease);
                CHECK(kSuite, stack.OnSceneTransitionComplete(nextEpoch).IsOk());
                CHECK(kSuite, stack.OnSystemInterruptionEnd().IsOk());
            }
            ++nextEpoch;

            CHECK(kSuite, stack.IsWindowAlive(StringView("hud")));
            CHECK(kSuite, stack.IsWindowAlive(StringView("inventory")));
            CHECK(kSuite, stack.IsWindowVisible(StringView("inventory")));
            CHECK(kSuite, !stack.IsWindowAlive(StringView("item_detail")));
            CHECK(kSuite, stack.CloseWindow(StringView("inventory")).IsOk());
        }

        stack.ClearAll();
        CHECK(kSuite, stack.GetStackDepth() == 0u);
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 0u);
        const UiWindowStackStats finalSt = stack.GetStats();
        CHECK(kSuite, finalSt.activeDocuments == 0u);
        CHECK(kSuite, finalSt.pendingRequests == 0u);
        CHECK(kSuite, finalSt.inFlightCandidateDocs == 0u);
        fp = FoldU64(fp, finalSt.sceneTransitionCompletes);
        fp = FoldU64(fp, finalSt.interruptionEnds);
        fp = FoldU64(fp, finalSt.sceneStaleTicketsRejected);

        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s overlap_ab=1 arm_pause=1 soak_rounds=25 leaks=0 fp=%016" PRIx64 "\n", kSuite, fp);
    }
    return fp;
}

// ---- WSTACK-25: CORE-48 Modal/Lifetime Isolation, ProcessPointerWheel (G-01), Hidden Focus (G-03),
//                 Keyboard ConfirmGuard (GAP-46-02) & In-Place Active ReplaceTheme (G-01b) ----
inline uint64_t RunSuite25() noexcept {
    const char* kSuite = "WSTACK-25";
    const uint64_t failBefore = g_failures;
    uint64_t fp = kFnvOffset;

    struct ObserverLog {
        uint32_t modalEvents = 0u;
        uint32_t closeEvents = 0u;
        uint32_t clearEvents = 0u;
        uint32_t shutdownEvents = 0u;
        uint32_t sceneOrIntEvents = 0u;
    };

    auto onObserver = [](void* ud, const UiWindowStack* /*stack*/, UiWindowStackObserverEvent ev,
                         UiWindowHandle /*win*/) noexcept {
        auto* log = static_cast<ObserverLog*>(ud);
        if (log == nullptr) {
            return;
        }
        switch (ev) {
            case UiWindowStackObserverEvent::ModalBarrierChanged:
                ++log->modalEvents;
                break;
            case UiWindowStackObserverEvent::WindowClosed:
                ++log->closeEvents;
                break;
            case UiWindowStackObserverEvent::StackCleared:
                ++log->clearEvents;
                break;
            case UiWindowStackObserverEvent::StackShutdown:
                ++log->shutdownEvents;
                break;
            case UiWindowStackObserverEvent::SceneOrInterruptionChanged:
                ++log->sceneOrIntEvents;
                break;
        }
    };

    HeapAllocator heap{};
    {
        const AllocatorContext alloc = MakeAllocatorContext(heap);
        RhiFixture fx;
        CHECK(kSuite, fx.Init(alloc));

        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.allocator = alloc;
        uiCfg.device = fx.device.Get();
        uiCfg.graphics2D = &fx.g2d;
        uiCfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
        CHECK(kSuite, ui.Initialize(uiCfg).IsOk());
        RegisterBaseVirtualFiles(kSuite, ui);

        const UiContextHandle ctx = ui.CreateContext(StringView("ws25_ctx"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);
        CHECK(kSuite, ui.SetDispatchContext(ctx, 1u, 1u, 100u).IsOk());

        // 1. Observer lifecycle & modal-barrier input-allowed guard (CORE-48).
        CHECK(kSuite, UiWindowStack::GetCurrentlyRenderingStack() == nullptr);
        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = alloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        ObserverLog obsLog{};
        CHECK(kSuite, stack.RegisterStackObserver(&obsLog, onObserver));

        // Push base window + modal window -> verify IsWindowInputAllowed & IsWindowBlockedByModal.
        const Result<UiWindowHandle> hHud = stack.PushWindow(MakeHudDesc());
        CHECK(kSuite, hHud.IsOk());
        CHECK(kSuite, stack.IsWindowInputAllowed(hHud.Value()));
        CHECK(kSuite, !stack.IsWindowBlockedByModal(hHud.Value()));

        const Result<UiWindowHandle> hModal = stack.PushWindow(MakeConfirmDesc(true, false));
        CHECK(kSuite, hModal.IsOk());
        CHECK(kSuite, obsLog.modalEvents == 1u);
        CHECK(kSuite, !stack.IsWindowInputAllowed(hHud.Value()));
        CHECK(kSuite, stack.IsWindowBlockedByModal(hHud.Value()));
        CHECK(kSuite, stack.IsWindowInputAllowed(hModal.Value()));
        CHECK(kSuite, !stack.IsWindowBlockedByModal(hModal.Value()));

        // Async BeginCloseWindow immediately revokes IsWindowInputAllowed on the closing modal
        // while preserving modal block on lower HUD!
        const Result<UiWindowCloseTicket> ct = stack.BeginCloseWindow(StringView("confirm_dialog"));
        CHECK(kSuite, ct.IsOk());
        CHECK(kSuite, obsLog.closeEvents >= 1u);
        CHECK(kSuite, !stack.IsWindowInputAllowed(hModal.Value()));
        CHECK(kSuite, !stack.IsWindowInputAllowed(hHud.Value()));
        CHECK(kSuite, stack.IsWindowBlockedByModal(hHud.Value()));
        CHECK(kSuite, stack.CompleteCloseWindow(ct.Value()).IsOk());
        CHECK(kSuite, stack.IsWindowInputAllowed(hHud.Value()));
        CHECK(kSuite, !stack.IsWindowBlockedByModal(hHud.Value()));
        CHECK(kSuite, !stack.IsWindowInputAllowed(hModal.Value()));

        // 2. CORE-47 G-01: ProcessPointerWheel with nested scroll containers + modal isolation.
        static const char* kNestedScrollRml =
            "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/><style>"
            "scrollbarvertical { width: 12px; }"
            "#outer_scroll { position:absolute;left:40px;top:160px;width:320px;height:220px;overflow:auto;background-color:#202c3d; }"
            "#inner_scroll { display:block;width:260px;height:90px;overflow:auto;background-color:#304055; }"
            ".srow { display:block;width:220px;height:32px; }"
            "</style></head><body>"
            "<div id=\"outer_scroll\">"
            "<div id=\"inner_scroll\">"
            "<button id=\"in_0\" class=\"srow\">In 0</button><button id=\"in_1\" class=\"srow\">In 1</button>"
            "<button id=\"in_2\" class=\"srow\">In 2</button><button id=\"in_3\" class=\"srow\">In 3</button>"
            "<button id=\"in_4\" class=\"srow\">In 4</button><button id=\"in_5\" class=\"srow\">In 5</button>"
            "<button id=\"in_6\" class=\"srow\">In 6</button><button id=\"in_7\" class=\"srow\">In 7</button>"
            "</div>"
            "<button id=\"out_0\" class=\"srow\">Out 0</button><button id=\"out_1\" class=\"srow\">Out 1</button>"
            "<button id=\"out_2\" class=\"srow\">Out 2</button><button id=\"out_3\" class=\"srow\">Out 3</button>"
            "<button id=\"out_4\" class=\"srow\">Out 4</button><button id=\"out_5\" class=\"srow\">Out 5</button>"
            "<button id=\"out_6\" class=\"srow\">Out 6</button><button id=\"out_7\" class=\"srow\">Out 7</button>"
            "</div></body></rml>";
        UiWindowDesc scrollDesc{};
        scrollDesc.windowId = StringView("scroll_win");
        scrollDesc.mode = UiWindowMode::Overlay;
        scrollDesc.isInlineRml = true;
        scrollDesc.rmlContent = StringView(kNestedScrollRml);
        scrollDesc.defaultFocusElementId = StringView("in_0");
        CHECK(kSuite, stack.PushWindow(scrollDesc).IsOk());
        CHECK(kSuite, stack.Update(0.0).IsOk());

        // Non-finite wheel deltas rejected.
        CHECK(kSuite, stack.ProcessPointerWheel(100, 200, 0.0f, NAN, 0u, 1u).Code() == ErrorCode::InvalidArgument);
        CHECK(kSuite, stack.ProcessPointerWheel(100, 200, INFINITY, 0.0f, 0u, 2u).Code() == ErrorCode::InvalidArgument);

        const UiRectI innerRect = stack.GetWindowElementRect(StringView("scroll_win"), StringView("inner_scroll")).Value();
        const UiRectI outerRect = stack.GetWindowElementRect(StringView("scroll_win"), StringView("outer_scroll")).Value();
        CHECK(kSuite, !innerRect.IsEmpty() && !outerRect.IsEmpty());

        for (uint64_t step = 0u; step < 4u; ++step) {
            const Result<UiInputRouteResult> wr =
                stack.ProcessPointerWheel(innerRect.CenterX(), innerRect.CenterY(), 0.0f, 3.0f, 0u, 10u + step);
            CHECK(kSuite, wr.IsOk() && wr.Value().consumed && !wr.Value().blockedByModal);
        }
        for (int t = 0; t < 20; ++t) {
            CHECK(kSuite, stack.Update(0.05).IsOk());
        }
        float inL = 0.0f, inT = 0.0f, outL = 0.0f, outT = 0.0f;
        CHECK(kSuite, stack.GetWindowElementScroll(StringView("scroll_win"), StringView("inner_scroll"), inL, inT).IsOk());
        CHECK(kSuite, stack.GetWindowElementScroll(StringView("scroll_win"), StringView("outer_scroll"), outL, outT).IsOk());
        CHECK(kSuite, inT > 0.0f && outT == 0.0f);

        // Wheel over outer area below inner scrolls outer only.
        const int32_t outerOnlyX = outerRect.CenterX();
        const int32_t outerOnlyY = outerRect.y + outerRect.height - 20;
        for (uint64_t step = 0u; step < 3u; ++step) {
            const Result<UiInputRouteResult> wr =
                stack.ProcessPointerWheel(outerOnlyX, outerOnlyY, 0.0f, 3.0f, 0u, 20u + step);
            CHECK(kSuite, wr.IsOk() && wr.Value().consumed);
        }
        for (int t = 0; t < 20; ++t) {
            CHECK(kSuite, stack.Update(0.05).IsOk());
        }
        float inT2 = 0.0f, outT2 = 0.0f;
        CHECK(kSuite, stack.GetWindowElementScroll(StringView("scroll_win"), StringView("inner_scroll"), inL, inT2).IsOk());
        CHECK(kSuite, stack.GetWindowElementScroll(StringView("scroll_win"), StringView("outer_scroll"), outL, outT2).IsOk());
        CHECK(kSuite, inT2 == inT && outT2 > 0.0f);

        // Modal window with its OWN nested scroll containers: wheel inside modal scrolls modal ONLY
        // without bleeding to lower scroll_win, and backdrop wheel is blocked with zero bleed!
        static const char* kModalNestedScrollRml =
            "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/><style>"
            "scrollbarvertical { width: 12px; }"
            "#modal_outer_scroll { position:absolute;left:420px;top:160px;width:320px;height:220px;overflow:auto;background-color:#36222a; }"
            "#modal_inner_scroll { display:block;width:260px;height:90px;overflow:auto;background-color:#4a303a; }"
            ".msrow { display:block;width:220px;height:32px; }"
            "</style></head><body><div id=\"modal_backdrop\" class=\"modal-backdrop\">"
            "<div id=\"modal_outer_scroll\">"
            "<div id=\"modal_inner_scroll\">"
            "<button id=\"min_0\" class=\"msrow\">MIn 0</button><button id=\"min_1\" class=\"msrow\">MIn 1</button>"
            "<button id=\"min_2\" class=\"msrow\">MIn 2</button><button id=\"min_3\" class=\"msrow\">MIn 3</button>"
            "<button id=\"min_4\" class=\"msrow\">MIn 4</button><button id=\"min_5\" class=\"msrow\">MIn 5</button>"
            "</div>"
            "<button id=\"mout_0\" class=\"msrow\">MOut 0</button><button id=\"mout_1\" class=\"msrow\">MOut 1</button>"
            "<button id=\"mout_2\" class=\"msrow\">MOut 2</button><button id=\"mout_3\" class=\"msrow\">MOut 3</button>"
            "<button id=\"mout_4\" class=\"msrow\">MOut 4</button><button id=\"mout_5\" class=\"msrow\">MOut 5</button>"
            "</div></div></body></rml>";
        UiWindowDesc modalScrollDesc{};
        modalScrollDesc.windowId = StringView("modal_scroll_win");
        modalScrollDesc.mode = UiWindowMode::Modal;
        modalScrollDesc.isInlineRml = true;
        modalScrollDesc.rmlContent = StringView(kModalNestedScrollRml);
        modalScrollDesc.backdropElementId = StringView("modal_backdrop");
        modalScrollDesc.defaultFocusElementId = StringView("min_0");
        CHECK(kSuite, stack.PushWindow(modalScrollDesc).IsOk());
        CHECK(kSuite, stack.Update(0.0).IsOk());

        const UiRectI modalInRect =
            stack.GetWindowElementRect(StringView("modal_scroll_win"), StringView("modal_inner_scroll")).Value();
        const UiRectI modalOutRect =
            stack.GetWindowElementRect(StringView("modal_scroll_win"), StringView("modal_outer_scroll")).Value();
        CHECK(kSuite, !modalInRect.IsEmpty() && !modalOutRect.IsEmpty());

        for (uint64_t step = 0u; step < 3u; ++step) {
            const Result<UiInputRouteResult> mwr = stack.ProcessPointerWheel(
                modalInRect.CenterX(), modalInRect.CenterY(), 0.0f, 3.0f, 0u, 25u + step);
            CHECK(kSuite, mwr.IsOk() && mwr.Value().consumed && mwr.Value().blockedByModal &&
                              mwr.Value().hitWindowId.Equals(StringView("modal_scroll_win")));
        }
        for (int t = 0; t < 20; ++t) {
            CHECK(kSuite, stack.Update(0.05).IsOk());
        }
        float mInL = 0.0f, mInT = 0.0f, mOutL = 0.0f, mOutT = 0.0f;
        CHECK(kSuite, stack.GetWindowElementScroll(StringView("modal_scroll_win"), StringView("modal_inner_scroll"),
                                                   mInL, mInT)
                          .IsOk());
        CHECK(kSuite, stack.GetWindowElementScroll(StringView("modal_scroll_win"), StringView("modal_outer_scroll"),
                                                   mOutL, mOutT)
                          .IsOk());
        CHECK(kSuite, mInT > 0.0f && mOutT == 0.0f);

        // Wheel over modal outer area below modal inner scrolls ONLY modal outer.
        for (uint64_t step = 0u; step < 3u; ++step) {
            const Result<UiInputRouteResult> mwr = stack.ProcessPointerWheel(
                modalOutRect.CenterX(), modalOutRect.y + modalOutRect.height - 20, 0.0f, 3.0f, 0u, 30u + step);
            CHECK(kSuite, mwr.IsOk() && mwr.Value().consumed && mwr.Value().blockedByModal);
        }
        for (int t = 0; t < 20; ++t) {
            CHECK(kSuite, stack.Update(0.05).IsOk());
        }
        float mInT2 = 0.0f, mOutT2 = 0.0f;
        CHECK(kSuite, stack.GetWindowElementScroll(StringView("modal_scroll_win"), StringView("modal_inner_scroll"),
                                                   mInL, mInT2)
                          .IsOk());
        CHECK(kSuite, stack.GetWindowElementScroll(StringView("modal_scroll_win"), StringView("modal_outer_scroll"),
                                                   mOutL, mOutT2)
                          .IsOk());
        CHECK(kSuite, mInT2 == mInT && mOutT2 > 0.0f);

        // Wheel over lower scroll_win area while modal is active: blocked by modal barrier with ZERO bleed!
        const Result<UiInputRouteResult> modalBlockedWheel =
            stack.ProcessPointerWheel(innerRect.CenterX(), innerRect.CenterY(), 0.0f, 3.0f, 0u, 35u);
        CHECK(kSuite, modalBlockedWheel.IsOk() && modalBlockedWheel.Value().consumed &&
                          modalBlockedWheel.Value().blockedByModal);
        for (int t = 0; t < 10; ++t) {
            CHECK(kSuite, stack.Update(0.05).IsOk());
        }
        float inT3 = 0.0f;
        CHECK(kSuite, stack.GetWindowElementScroll(StringView("scroll_win"), StringView("inner_scroll"), inL, inT3).IsOk());
        CHECK(kSuite, inT3 == inT2);
        CHECK(kSuite, stack.PopWindow().IsOk());

        // Wheel over empty space outside any Overlay window (no modal) falls through to gameplay!
        const Result<UiInputRouteResult> emptySpaceWheel =
            stack.ProcessPointerWheel(1150, 650, 0.0f, 2.0f, 0u, 36u);
        CHECK(kSuite, emptySpaceWheel.IsOk() && !emptySpaceWheel.Value().consumed &&
                          !emptySpaceWheel.Value().blockedByModal);
        CHECK(kSuite, stack.CloseWindow(StringView("scroll_win")).IsOk());

        // 3. CORE-47 G-03: SetWindowElementVisible(..., false) migrates focus & cancels capture!
        static const char* kRowsRml =
            "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head><body>"
            "<div class=\"inv-panel\">"
            "<button id=\"row_btn_0\">Row 0</button>"
            "<button id=\"row_btn_1\">Row 1</button>"
            "<div id=\"row_group\"><button id=\"row_btn_2\">Row 2</button></div>"
            "</div></body></rml>";
        UiWindowDesc rowsDesc{};
        rowsDesc.windowId = StringView("rows_win");
        rowsDesc.mode = UiWindowMode::Overlay;
        rowsDesc.isInlineRml = true;
        rowsDesc.rmlContent = StringView(kRowsRml);
        rowsDesc.defaultFocusElementId = StringView("row_btn_0");
        CHECK(kSuite, stack.PushWindow(rowsDesc).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, stack.FocusWindowElement(StringView("rows_win"), StringView("row_btn_1")).IsOk());
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("row_btn_1"));
        const UiRectI row1Rect = stack.GetWindowElementRect(StringView("rows_win"), StringView("row_btn_1")).Value();
        CHECK(kSuite, stack.ProcessPointerDown(5u, row1Rect.CenterX(), row1Rect.CenterY(), 40u).Value().captureStarted);
        CHECK(kSuite, stack.IsPointerCaptureActive());

        CHECK(kSuite, stack.SetWindowElementVisible(StringView("rows_win"), StringView("row_btn_1"), false).IsOk());
        CHECK(kSuite, !stack.IsPointerCaptureActive());
        CHECK(kSuite, stack.GetFocusedElementId() != StringView("row_btn_1"));
        CHECK(kSuite, stack.IsWindowElementHitTarget(StringView("rows_win"), stack.GetFocusedElementId()));

        // Hiding ancestor container #row_group while child #row_btn_2 has focus also migrates focus!
        CHECK(kSuite, stack.FocusWindowElement(StringView("rows_win"), StringView("row_btn_2")).IsOk());
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("row_btn_2"));
        CHECK(kSuite, stack.SetWindowElementVisible(StringView("rows_win"), StringView("row_group"), false).IsOk());
        CHECK(kSuite, stack.GetFocusedElementId() != StringView("row_btn_2"));
        CHECK(kSuite, stack.IsWindowElementHitTarget(StringView("rows_win"), stack.GetFocusedElementId()));
        CHECK(kSuite, stack.CloseWindow(StringView("rows_win")).IsOk());

        // 4. CORE-46 GAP-46-02: Keyboard Enter/Space confirm guard & single-shot autoCloseOnDecision!
        static const char* kKbConfirmRml =
            "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
            "<body><div id=\"modal_backdrop\" class=\"modal-backdrop\">"
            "<div class=\"modal-box\" data-model=\"game_ui\">"
            "<div id=\"confirm_title\" class=\"title\">Confirm Delete</div>"
            "<button id=\"btn_confirm\" tabindex=\"0\" style=\"tab-index: auto;\" data-event-click=\"confirm_ok(104)\">Confirm</button>"
            "<button id=\"btn_cancel\" tabindex=\"0\" style=\"tab-index: auto;\" data-event-click=\"confirm_cancel(105)\">Cancel</button>"
            "</div></div></body></rml>";
        FixedArray<UiActionEvent, 8> drained{};
        (void)ui.DrainActionEvents(ctx, drained.AsSpan());
        UiConfirmDialogDesc kbConf{};
        kbConf.windowDesc = MakeConfirmDesc(true, false);
        kbConf.windowDesc.isInlineRml = true;
        kbConf.windowDesc.rmlContent = StringView(kKbConfirmRml);
        kbConf.confirmElementId = StringView("btn_confirm");
        kbConf.cancelElementId = StringView("btn_cancel");
        kbConf.requestTag = 4602u;
        kbConf.confirmArmDelaySeconds = 0.5f;
        kbConf.autoCloseOnDecision = true;
        CHECK(kSuite, stack.PushConfirmDialog(kbConf).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, stack.Update(0.1).IsOk());
        CHECK(kSuite, !stack.IsConfirmDialogArmed(StringView("confirm_dialog")));

        // Unarmed Enter (13) & Space (32) MUST be blocked with 0 actions and dialog alive!
        CHECK(kSuite, ui.BeginStep(ctx, 50u).IsOk());
        const Result<UiKeyRouteResult> unarmedEnter = stack.ProcessKeyEventWithModifiers(13u, true, 0u, 50u, false);
        CHECK(kSuite, unarmedEnter.IsOk() && unarmedEnter.Value().consumedByUi && !unarmedEnter.Value().gameplayKeyEdge);
        CHECK(kSuite, stack.ProcessKeyEventWithModifiers(13u, false, 0u, 51u, false).IsOk());
        const Result<UiKeyRouteResult> unarmedSpace = stack.ProcessKeyEventWithModifiers(32u, true, 0u, 52u, false);
        CHECK(kSuite, unarmedSpace.IsOk() && unarmedSpace.Value().consumedByUi);
        CHECK(kSuite, stack.ProcessKeyEventWithModifiers(32u, false, 0u, 53u, false).IsOk());
        CHECK(kSuite, ui.DrainActionEvents(ctx, drained.AsSpan()) == 0u);
        CHECK(kSuite, stack.IsWindowAlive(StringView("confirm_dialog")));
        const UiConfirmDialogResult preRes = stack.GetConfirmDialogResult(StringView("confirm_dialog")).Value();
        CHECK(kSuite, preRes.guardBlockedPrematureConfirm && preRes.blockedConfirmAttempts == 2u &&
                          preRes.outcome == UiConfirmOutcome::Pending);

        // Arm dialog -> Enter (13) fires confirm_ok(104) ONCE, auto-closes dialog, and restores focus!
        CHECK(kSuite, stack.Update(0.5).IsOk());
        CHECK(kSuite, stack.IsConfirmDialogArmed(StringView("confirm_dialog")));
        CHECK(kSuite, ui.BeginStep(ctx, 51u).IsOk());
        const Result<UiKeyRouteResult> armedEnter = stack.ProcessKeyEventWithModifiers(13u, true, 0u, 54u, false);
        CHECK(kSuite, armedEnter.IsOk() && armedEnter.Value().consumedByUi && !armedEnter.Value().gameplayKeyEdge);
        CHECK(kSuite, stack.ProcessKeyEventWithModifiers(13u, false, 0u, 55u, false).IsOk());
        CHECK(kSuite, !stack.IsWindowAlive(StringView("confirm_dialog")));
        CHECK(kSuite, stack.GetLastConfirmDialogResult().outcome == UiConfirmOutcome::Confirmed &&
                          stack.GetLastConfirmDialogResult().requestTag == 4602u);
        const size_t kbActs = ui.DrainActionEvents(ctx, drained.AsSpan());
        CHECK(kSuite, kbActs == 1u && drained[0].actionId == 104u);
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("hud"));

        // 5. CORE-49 G-01b: In-place ReplaceTheme for active theme (rollback on bad RCSS / missing token, atomic swap on valid).
        static const char* kThemeBoxRml =
            "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head><body>"
            "<div class=\"inv-panel\" data-theme-bg=\"panel.bg\">"
            "<button id=\"btn_theme_ok\">Apply</button>"
            "</div></body></rml>";
        UiWindowDesc themeWin{};
        themeWin.windowId = StringView("theme_win");
        themeWin.mode = UiWindowMode::Overlay;
        themeWin.isInlineRml = true;
        themeWin.rmlContent = StringView(kThemeBoxRml);
        themeWin.defaultFocusElementId = StringView("btn_theme_ok");
        CHECK(kSuite, stack.PushWindow(themeWin).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());

        UiThemeToken tokV1{};
        tokV1.name.Assign(StringView("panel.bg"));
        tokV1.kind = UiThemeTokenKind::Color;
        tokV1.color = UiThemeColor{0x11u, 0x22u, 0x33u, 0xFFu};
        UiThemeDescriptor tV1{};
        tV1.themeId = StringView("brand");
        tV1.tokens = Span<const UiThemeToken>(&tokV1, 1u);
        tV1.applyStylesheet = true;
        tV1.isInlineStylesheet = false;
        tV1.stylesheetPathOrContent = StringView("theme_en.rcss");
        CHECK(kSuite, stack.RegisterTheme(tV1).IsOk());
        CHECK(kSuite, stack.SwitchTheme(StringView("brand")).IsOk());
        const uint64_t genV1 = stack.GetThemeState().themeGeneration;
        CHECK(kSuite, stack.GetThemeColor(StringView("panel.bg")).Value().r == 0x11u);

        // Bad RCSS in-place ReplaceTheme MUST fail and preserve v1 untouched!
        UiThemeDescriptor tBadCss = tV1;
        tBadCss.stylesheetPathOrContent = StringView("broken.rcss");
        CHECK(kSuite, stack.ReplaceTheme(tBadCss).Code() == ErrorCode::CompileFailed);
        CHECK(kSuite, stack.GetThemeState().themeGeneration == genV1);
        CHECK(kSuite, stack.GetThemeColor(StringView("panel.bg")).Value().r == 0x11u);

        // Missing token in-place ReplaceTheme MUST fail and preserve v1 untouched!
        UiThemeDescriptor tMissingTok = tV1;
        tMissingTok.tokens = Span<const UiThemeToken>{};
        CHECK(kSuite, stack.ReplaceTheme(tMissingTok).Code() == ErrorCode::NotFound);
        CHECK(kSuite, stack.GetThemeState().themeGeneration == genV1);
        CHECK(kSuite, stack.GetThemeColor(StringView("panel.bg")).Value().r == 0x11u);

        // Valid v2 in-place ReplaceTheme MUST swap atomically & bump generation by 1!
        UiThemeToken tokV2 = tokV1;
        tokV2.color = UiThemeColor{0x44u, 0x55u, 0x66u, 0xFFu};
        UiThemeDescriptor tV2 = tV1;
        tV2.tokens = Span<const UiThemeToken>(&tokV2, 1u);
        tV2.stylesheetPathOrContent = StringView("theme_zh.rcss");
        CHECK(kSuite, stack.ReplaceTheme(tV2).IsOk());
        CHECK(kSuite, stack.GetThemeState().themeGeneration == genV1 + 1u);
        CHECK(kSuite, stack.GetThemeColor(StringView("panel.bg")).Value().r == 0x44u);
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("theme_win") &&
                          stack.GetFocusedElementId() == StringView("btn_theme_ok"));

        // 6. CORE-46 GAP-46-01: UiWindowStack input modality switching, gamepad navigation,
        //    capture cancellation, modal isolation, confirm-guard & single-shot Cancel!
        {
            // Canonical gamepad nav key-code encoding round-trip & physical key isolation.
            for (uint32_t a = 0u; a <= static_cast<uint32_t>(UiGamepadNavAction::Cancel); ++a) {
                const UiGamepadNavAction expected = static_cast<UiGamepadNavAction>(a);
                const uint32_t encoded = UiWindowStack::EncodeGamepadNavKeyCode(expected);
                UiGamepadNavAction decoded = UiGamepadNavAction::Up;
                CHECK(kSuite, UiWindowStack::TryDecodeGamepadNavKeyCode(encoded, decoded) && decoded == expected);
            }
            UiGamepadNavAction unusedDecoded = UiGamepadNavAction::Up;
            CHECK(kSuite, !UiWindowStack::TryDecodeGamepadNavKeyCode(13u, unusedDecoded));
            CHECK(kSuite, !UiWindowStack::TryDecodeGamepadNavKeyCode(272u, unusedDecoded));
            CHECK(kSuite, !UiWindowStack::TryDecodeGamepadNavKeyCode(0x1008u, unusedDecoded));

            static const char* kGamepadGridRml =
                "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
                "<body><div style=\"position:absolute;left:40px;top:160px;width:440px;height:240px;background-color:#202c3d;\" data-model=\"game_ui\">"
                "<button id=\"gp_tl\" style=\"position:absolute;left:20px;top:20px;width:120px;height:44px;margin-top:0px;\" data-event-click=\"inv_use(102)\">TopLeft</button>"
                "<button id=\"gp_tr\" style=\"position:absolute;left:180px;top:20px;width:120px;height:44px;margin-top:0px;\" data-event-click=\"detail_equip(103)\">TopRight</button>"
                "<button id=\"gp_bl\" style=\"position:absolute;left:20px;top:100px;width:120px;height:44px;margin-top:0px;\" data-event-click=\"hud_skill(101)\">BotLeft</button>"
                "<button id=\"gp_dis\" style=\"position:absolute;left:180px;top:100px;width:120px;height:44px;margin-top:0px;\" disabled=\"disabled\" data-event-click=\"confirm_cancel(105)\">Disabled</button>"
                "<button id=\"gp_passive\" style=\"position:absolute;left:320px;top:20px;width:100px;height:44px;margin-top:0px;pointer-events:none;focus:none;\" data-event-click=\"confirm_cancel(105)\">Passive</button>"
                "</div></body></rml>";
            UiWindowDesc gpWin{};
            gpWin.windowId = StringView("gp_grid_win");
            gpWin.mode = UiWindowMode::Overlay;
            gpWin.isInlineRml = true;
            gpWin.rmlContent = StringView(kGamepadGridRml);
            gpWin.defaultFocusElementId = StringView("gp_tl");
            gpWin.handleBackAction = true;
            CHECK(kSuite, stack.PushWindow(gpWin).IsOk());
            CHECK(kSuite, stack.Update(0.0).IsOk());
            CHECK(kSuite, stack.GetFocusedWindowId() == StringView("gp_grid_win"));
            CHECK(kSuite, stack.GetFocusedElementId() == StringView("gp_tl"));

            // Active pointer capture is canceled when modality transitions to Gamepad -> stale Up produces 0 click!
            CHECK(kSuite, stack.SetInputModality(UiInputModality::KeyboardMouse).IsOk());
            const UiInputModalityState modBefore = stack.GetInputModalityState();
            CHECK(kSuite, modBefore.activeModality == UiInputModality::KeyboardMouse &&
                              !modBefore.pointerHoverSuppressed);
            const UiRectI tlRect = stack.GetWindowElementRect(StringView("gp_grid_win"), StringView("gp_tl")).Value();
            CHECK(kSuite, ui.BeginStep(ctx, 60u).IsOk());
            CHECK(kSuite, stack.ProcessPointerDown(77u, tlRect.CenterX(), tlRect.CenterY(), 60u).Value().captureStarted);
            CHECK(kSuite, stack.IsPointerCaptureActive());

            const Result<UiKeyRouteResult> navRight =
                stack.ProcessGamepadNavigation(UiGamepadNavAction::Right, true, 61u);
            CHECK(kSuite, navRight.IsOk() && navRight.Value().consumedByUi && navRight.Value().consumedByControl);
            CHECK(kSuite, !stack.IsPointerCaptureActive());
            CHECK(kSuite, stack.GetFocusedElementId() == StringView("gp_tr"));
            const UiInputModalityState modGp = stack.GetInputModalityState();
            CHECK(kSuite, modGp.activeModality == UiInputModality::Gamepad &&
                              modGp.previousModality == UiInputModality::KeyboardMouse &&
                              modGp.pointerHoverSuppressed && modGp.switchCount == modBefore.switchCount + 1u);

            // Stale pointer Up after Gamepad switch must be canceled with zero click!
            const Result<UiInputRouteResult> stalePtrUp =
                stack.ProcessPointerUp(77u, tlRect.CenterX(), tlRect.CenterY(), 62u);
            CHECK(kSuite, stalePtrUp.IsOk() && stalePtrUp.Value().captureCanceled && !stalePtrUp.Value().triggeredClick);
            CHECK(kSuite, ui.DrainActionEvents(ctx, drained.AsSpan()) == 0u);

            // Directional & cyclic nav skips disabled (#gp_dis) and passive (#gp_passive) controls!
            CHECK(kSuite, stack.ProcessGamepadNavigation(UiGamepadNavAction::Down, true, 63u).IsOk());
            CHECK(kSuite, stack.GetFocusedElementId() == StringView("gp_bl"));
            CHECK(kSuite, stack.ProcessGamepadNavigation(UiGamepadNavAction::FocusNext, true, 64u).IsOk());
            CHECK(kSuite, stack.GetFocusedElementId() == StringView("gp_tl"));
            CHECK(kSuite, stack.ProcessGamepadNavigation(UiGamepadNavAction::FocusPrev, true, 65u).IsOk());
            CHECK(kSuite, stack.GetFocusedElementId() == StringView("gp_bl"));

            // Confirm single-shot hold debounce: pressed=true fires ONCE, held pressed=true ignored, release resets!
            CHECK(kSuite, ui.BeginStep(ctx, 61u).IsOk());
            const Result<UiKeyRouteResult> gpConf1 =
                stack.ProcessGamepadNavigation(UiGamepadNavAction::Confirm, true, 66u);
            const Result<UiKeyRouteResult> gpConfHeld =
                stack.ProcessGamepadNavigation(UiGamepadNavAction::Confirm, true, 67u);
            CHECK(kSuite, gpConf1.IsOk() && gpConf1.Value().consumedByControl);
            CHECK(kSuite, gpConfHeld.IsOk() && gpConfHeld.Value().consumedByControl);
            CHECK(kSuite, ui.DrainActionEvents(ctx, drained.AsSpan()) == 1u && drained[0].actionId == 101u);
            CHECK(kSuite, stack.ProcessGamepadNavigation(UiGamepadNavAction::Confirm, false, 68u).IsOk());

            // Gamepad navigation + Modal ConfirmGuard (unarmed blocked -> armed single-shot auto-close + focus restore)!
            UiConfirmDialogDesc gpConfDesc{};
            gpConfDesc.windowDesc = MakeConfirmDesc(true, false);
            gpConfDesc.windowDesc.isInlineRml = true;
            gpConfDesc.windowDesc.rmlContent = StringView(kKbConfirmRml);
            gpConfDesc.confirmElementId = StringView("btn_confirm");
            gpConfDesc.cancelElementId = StringView("btn_cancel");
            gpConfDesc.requestTag = 4601u;
            gpConfDesc.confirmArmDelaySeconds = 0.5f;
            gpConfDesc.allowBackToCancel = false;
            gpConfDesc.autoCloseOnDecision = true;
            CHECK(kSuite, stack.PushConfirmDialog(gpConfDesc).IsOk());
            CHECK(kSuite, stack.Update(0.1).IsOk());
            CHECK(kSuite, !stack.IsConfirmDialogArmed(StringView("confirm_dialog")));
            CHECK(kSuite, stack.GetFocusedWindowId() == StringView("confirm_dialog") &&
                              stack.GetFocusedElementId() == StringView("btn_confirm"));

            // Modal barrier keeps directional nav strictly inside confirm_dialog and blocks Cancel when allowBackToCancel=false!
            CHECK(kSuite, stack.ProcessGamepadNavigation(UiGamepadNavAction::Down, true, 70u).IsOk());
            CHECK(kSuite, stack.GetFocusedWindowId() == StringView("confirm_dialog") &&
                              stack.GetFocusedElementId() == StringView("btn_cancel"));
            CHECK(kSuite, stack.ProcessGamepadNavigation(UiGamepadNavAction::Up, true, 71u).IsOk());
            CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_confirm"));

            const Result<UiKeyRouteResult> blockedCancel =
                stack.ProcessGamepadNavigation(UiGamepadNavAction::Cancel, true, 72u);
            CHECK(kSuite, blockedCancel.IsOk() && blockedCancel.Value().blockedByModal &&
                              stack.IsWindowAlive(StringView("confirm_dialog")));
            CHECK(kSuite, stack.ProcessGamepadNavigation(UiGamepadNavAction::Cancel, false, 73u).IsOk());

            // Unarmed Gamepad Confirm MUST be blocked with 0 actions and dialog alive!
            CHECK(kSuite, ui.BeginStep(ctx, 62u).IsOk());
            const Result<UiKeyRouteResult> unarmedGpConf =
                stack.ProcessGamepadNavigation(UiGamepadNavAction::Confirm, true, 74u);
            CHECK(kSuite, unarmedGpConf.IsOk() && unarmedGpConf.Value().consumedByUi &&
                              unarmedGpConf.Value().blockedByModal);
            CHECK(kSuite, stack.ProcessGamepadNavigation(UiGamepadNavAction::Confirm, false, 75u).IsOk());
            CHECK(kSuite, ui.DrainActionEvents(ctx, drained.AsSpan()) == 0u);
            CHECK(kSuite, stack.IsWindowAlive(StringView("confirm_dialog")));
            const UiConfirmDialogResult gpPreRes =
                stack.GetConfirmDialogResult(StringView("confirm_dialog")).Value();
            CHECK(kSuite, gpPreRes.guardBlockedPrematureConfirm && gpPreRes.blockedConfirmAttempts == 1u &&
                              gpPreRes.blockedRoutingAttempts >= 1u && gpPreRes.outcome == UiConfirmOutcome::Pending);

            // Arm dialog -> Gamepad Confirm fires confirm_ok(104) ONCE, auto-closes dialog, and restores focus to gp_grid_win!
            CHECK(kSuite, stack.Update(0.5).IsOk());
            CHECK(kSuite, stack.IsConfirmDialogArmed(StringView("confirm_dialog")));
            CHECK(kSuite, ui.BeginStep(ctx, 63u).IsOk());
            const Result<UiKeyRouteResult> armedGpConf =
                stack.ProcessGamepadNavigation(UiGamepadNavAction::Confirm, true, 76u);
            CHECK(kSuite, armedGpConf.IsOk() && armedGpConf.Value().consumedByUi);
            CHECK(kSuite, !stack.IsWindowAlive(StringView("confirm_dialog")));
            CHECK(kSuite, stack.GetLastConfirmDialogResult().outcome == UiConfirmOutcome::Confirmed &&
                              stack.GetLastConfirmDialogResult().requestTag == 4601u);
            CHECK(kSuite, ui.DrainActionEvents(ctx, drained.AsSpan()) == 1u && drained[0].actionId == 104u);
            CHECK(kSuite, stack.GetFocusedWindowId() == StringView("gp_grid_win") &&
                              stack.GetFocusedElementId() == StringView("gp_bl"));

            // Held Confirm after dialog auto-close MUST NOT leak a confirm to gp_grid_win!
            CHECK(kSuite, ui.BeginStep(ctx, 64u).IsOk());
            CHECK(kSuite, stack.ProcessGamepadNavigation(UiGamepadNavAction::Confirm, true, 77u).IsOk());
            CHECK(kSuite, ui.DrainActionEvents(ctx, drained.AsSpan()) == 0u);
            CHECK(kSuite, stack.ProcessGamepadNavigation(UiGamepadNavAction::Confirm, false, 78u).IsOk());

            // Gamepad Cancel closes at most ONE dismissible window (gp_grid_win) and debounces held press!
            const Result<UiKeyRouteResult> gpCancelClose =
                stack.ProcessGamepadNavigation(UiGamepadNavAction::Cancel, true, 79u);
            CHECK(kSuite, gpCancelClose.IsOk() && gpCancelClose.Value().consumedByControl &&
                              !stack.IsWindowAlive(StringView("gp_grid_win")));
            CHECK(kSuite, stack.GetFocusedWindowId() == StringView("theme_win"));
            CHECK(kSuite, stack.ProcessGamepadNavigation(UiGamepadNavAction::Cancel, true, 80u).IsOk());
            CHECK(kSuite, stack.IsWindowAlive(StringView("theme_win")));
            CHECK(kSuite, stack.ProcessGamepadNavigation(UiGamepadNavAction::Cancel, false, 81u).IsOk());

            // Modality transitions: Gamepad -> Touch -> KeyboardMouse!
            CHECK(kSuite, stack.SetInputModality(UiInputModality::Touch).IsOk());
            const UiInputModalityState modTouch = stack.GetInputModalityState();
            CHECK(kSuite, modTouch.activeModality == UiInputModality::Touch &&
                              modTouch.previousModality == UiInputModality::Gamepad &&
                              !modTouch.pointerHoverSuppressed);
            CHECK(kSuite, stack.SetInputModality(UiInputModality::KeyboardMouse).IsOk());
            const UiInputModalityState modKbm = stack.GetInputModalityState();
            CHECK(kSuite, modKbm.activeModality == UiInputModality::KeyboardMouse &&
                              modKbm.previousModality == UiInputModality::Touch &&
                              !modKbm.pointerHoverSuppressed);
            fp = FoldU64(fp, modKbm.switchCount);
        }

        // Verify ClearAll & Shutdown observer notifications!
        stack.ClearAll();
        CHECK(kSuite, obsLog.clearEvents == 1u);
        fp = FoldU64(fp, obsLog.modalEvents);
        fp = FoldU64(fp, obsLog.closeEvents);
        fp = FoldU64(fp, obsLog.clearEvents);
        fp = FoldU64(fp, stack.GetThemeState().themeGeneration);

        stack.Shutdown();
        CHECK(kSuite, obsLog.shutdownEvents == 1u);
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s modal_guard=1 wheel=1 hide_focus=1 kb_confirm_guard=1 replace_theme=1 gamepad_nav=1 leaks=0 fp=%016" PRIx64
               "\n",
               kSuite, fp);
    }
    return fp;
}

} // namespace nova_c16_tests
