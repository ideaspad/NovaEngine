#pragma once

// WP-09 dedicated verification suites (WSTACK-14..17):
// - WSTACK-14: Unified single UiContextHandle + Layer 0 optional HUD + Exclusive/Overlay/Modal 4-layer semantics
// - WSTACK-15: Generic dynamic UiDataModel + UiActionEvent(windowId, actionName, sourceElementId, arg) + diff dirty
// - WSTACK-16: SetLocale() auto-relocalization + SetWindowElementText injection fix + display:flex visibility fix
// - WSTACK-17: Empty-stack memory footprint (< 8 KiB) + external-texture invalidation hook +
//              PopTo / CompletePushWindow / blockedByModal regressions
//
// Zero-STL and zero-RmlUi per ADR-0012.

#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace nova_wp09_tests {

using namespace nova;
using namespace nova::ui;
using namespace nova::i18n;

struct TextureInvalidationLog {
    uint32_t stackCallbackCount = 0u;
    uint32_t windowClosedCount = 0u;
    uint32_t localeChangedCount = 0u;
    uint32_t fontChangedCount = 0u;
    uint32_t stackClearedCount = 0u;
    uint32_t stackShutdownCount = 0u;
    uint64_t lastEpoch = 0u;
    UiFixedText<64> lastWindowId{};

    uint32_t bridgeCallbackCount = 0u;
    uint32_t bridgeDocClosedCount = 0u;
    uint32_t bridgeLocaleChangedCount = 0u;
    uint32_t bridgeFontChangedCount = 0u;
};

inline void OnStackTextureInvalidated(void* ud, const UiTextureInvalidationEvent& ev) noexcept {
    TextureInvalidationLog* log = static_cast<TextureInvalidationLog*>(ud);
    ++log->stackCallbackCount;
    log->lastEpoch = ev.invalidationEpoch;
    log->lastWindowId = ev.windowId;
    switch (ev.reason) {
        case UiTextureInvalidationReason::WindowClosed:
            ++log->windowClosedCount;
            break;
        case UiTextureInvalidationReason::LocaleChanged:
            ++log->localeChangedCount;
            break;
        case UiTextureInvalidationReason::FontChanged:
            ++log->fontChangedCount;
            break;
        case UiTextureInvalidationReason::StackCleared:
            ++log->stackClearedCount;
            break;
        case UiTextureInvalidationReason::StackShutdown:
            ++log->stackShutdownCount;
            break;
        default:
            break;
    }
}

inline void OnBridgeTextureInvalidated(void* ud, rhi::TextureHandle /*tex*/,
                                       UiBridgeTextureInvalidationReason reason) noexcept {
    TextureInvalidationLog* log = static_cast<TextureInvalidationLog*>(ud);
    ++log->bridgeCallbackCount;
    if (reason == UiBridgeTextureInvalidationReason::DocumentClosed) {
        ++log->bridgeDocClosedCount;
    } else if (reason == UiBridgeTextureInvalidationReason::LocaleChanged) {
        ++log->bridgeLocaleChangedCount;
    } else if (reason == UiBridgeTextureInvalidationReason::FontChanged) {
        ++log->bridgeFontChangedCount;
    }
}

struct ServerLocaleResolverCtx {
    LocalizationServer* server = nullptr;
    bool failOnKey = false;
    bool useScratchBuffer = false;
    StringView missingKey{};
    char scratchBuf[128]{};
};

inline bool ResolveFromLocServer(void* ud, StringView localeTag, StringView key, StringView& outText) noexcept {
    ServerLocaleResolverCtx* ctx = static_cast<ServerLocaleResolverCtx*>(ud);
    if (ctx == nullptr || ctx->server == nullptr) {
        return false;
    }
    if (ctx->failOnKey && key == ctx->missingKey) {
        return false;
    }
    if (ctx->server->ActiveLocale().Tag() != localeTag) {
        if (ctx->server->SetActiveLocale(localeTag).IsErr()) {
            return false;
        }
    }
    const StringView val = ctx->server->Get(key);
    if (val.IsEmpty() || val == key) {
        return false;
    }
    if (ctx->useScratchBuffer) {
        const size_t n = val.Size() < (sizeof(ctx->scratchBuf) - 1u) ? val.Size() : (sizeof(ctx->scratchBuf) - 1u);
        memcpy(ctx->scratchBuf, val.Data(), n);
        ctx->scratchBuf[n] = '\0';
        outText = StringView(ctx->scratchBuf, n);
        return true;
    }
    outText = val;
    return true;
}

// ---- WSTACK-14: Unified single UiContextHandle + Layer 0 HUD + Exclusive/Overlay/Modal 4-layer flow ----
inline uint64_t RunSuite14() noexcept {
    const char* kSuite = "WSTACK-14";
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

        // Single unified UiContextHandle shared by Layer 0 HUD + all stack layers!
        const UiContextHandle ctx = ui.CreateContext(StringView("ws14_unified_ctx"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);

        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = alloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());
        CHECK(kSuite, stack.GetContext() == ctx);
        CHECK(kSuite, !stack.HasHudWindow());

        // Negative: Layer 0 HUD cannot be Modal/Exclusive; windowId >= 64 rejected; > 8 requiredHitIds rejected.
        {
            UiWindowDesc badHud = MakeHudDesc();
            badHud.isHudLayer = true;
            badHud.mode = UiWindowMode::Modal;
            CHECK(kSuite, stack.PushWindow(badHud).Code() == ErrorCode::InvalidArgument);

            char longId[72]{};
            memset(longId, 'a', 65u);
            UiWindowDesc longDesc = MakeHudDesc();
            longDesc.windowId = StringView(longId, 65u);
            CHECK(kSuite, stack.PushWindow(longDesc).Code() == ErrorCode::InvalidArgument);

            FixedArray<StringView, 9> tooManyHits{};
            for (size_t i = 0u; i < 9u; ++i) {
                tooManyHits[i] = StringView("btn_bag");
            }
            UiWindowDesc hitOverflow = MakeHudDesc();
            hitOverflow.requiredHitElementIds = Span<const StringView>(tooManyHits.Data(), 9u);
            CHECK(kSuite, stack.PushWindow(hitOverflow).Code() == ErrorCode::OutOfCapacity);
        }

        // 1. Push Exclusive title screen FIRST, then push Layer 0 HUD -> HUD pins at index 0, stays hidden behind
        //    Exclusive, and NEVER steals focus from the active Exclusive title screen!
        UiWindowDesc titleDesc{};
        titleDesc.windowId = StringView("title_exclusive");
        titleDesc.mode = UiWindowMode::Exclusive;
        titleDesc.rmlPath = StringView("exclusive.rml");
        titleDesc.defaultFocusElementId = StringView("btn_excl_close");
        CHECK(kSuite, stack.PushWindow(titleDesc).IsOk());
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("title_exclusive"));

        UiWindowDesc hudDesc = MakeHudDesc();
        hudDesc.isHudLayer = true;
        CHECK(kSuite, stack.PushWindow(hudDesc).IsOk());
        CHECK(kSuite, stack.HasHudWindow() && stack.GetHudWindowId() == StringView("hud"));
        CHECK(kSuite, stack.GetStackDepth() == 2u);
        CHECK(kSuite, stack.GetWindowIdAt(0u) == StringView("hud"));
        CHECK(kSuite, stack.GetWindowIdAt(1u) == StringView("title_exclusive"));
        CHECK(kSuite, !stack.IsWindowVisible(StringView("hud")));
        CHECK(kSuite, stack.IsWindowVisible(StringView("title_exclusive")));
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("title_exclusive"));

        // Duplicate Layer 0 HUD rejected cleanly.
        UiWindowDesc hud2Desc = MakeHudDesc();
        hud2Desc.windowId = StringView("hud_second");
        hud2Desc.isHudLayer = true;
        CHECK(kSuite, stack.PushWindow(hud2Desc).Code() == ErrorCode::AlreadyExists);

        UiWindowInfo hudInfo{};
        CHECK(kSuite, stack.GetWindowInfo(StringView("hud"), hudInfo).IsOk());
        CHECK(kSuite, hudInfo.isHudLayer && hudInfo.stackIndex == 0u && !hudInfo.visible && hudInfo.blockedByModal);

        // 2. Pop Exclusive title -> Layer 0 HUD becomes visible & focused!
        CHECK(kSuite, stack.PopWindow().IsOk());
        CHECK(kSuite, stack.GetStackDepth() == 1u);
        CHECK(kSuite, stack.IsWindowVisible(StringView("hud")));
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("hud"));
        CHECK(kSuite, stack.Update(0.016).IsOk());

        // 3. Push Overlay above Layer 0 HUD -> Overlay clicks hit Overlay; outside Overlay falls through to HUD
        //    (zero lost pointerDown!); empty space falls through to gameplay!
        CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
        CHECK(kSuite, stack.Update(0.016).IsOk());
        const UiRectI skillRect = stack.GetWindowElementRect(StringView("hud"), StringView("btn_skill")).Value();
        const UiRectI swordRect = stack.GetWindowElementRect(StringView("inventory"), StringView("slot_sword")).Value();

        stack.SetDispatchContext(1u, 10u, 100u);
        stack.BeginStep(10u);
        const Result<UiInputRouteResult> clickHudThroughOverlay =
            stack.ProcessPointerClick(skillRect.CenterX(), skillRect.CenterY(), 1u);
        CHECK(kSuite, clickHudThroughOverlay.IsOk() && clickHudThroughOverlay.Value().consumed &&
                          clickHudThroughOverlay.Value().triggeredClick &&
                          clickHudThroughOverlay.Value().hitWindowId.Equals(StringView("hud")));
        FixedArray<UiActionEvent, 8> drained{};
        CHECK(kSuite, ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size())) == 1u);
        CHECK(kSuite, drained[0].actionId == 101u);

        stack.BeginStep(11u);
        const Result<UiInputRouteResult> clickOverlay =
            stack.ProcessPointerClick(swordRect.CenterX(), swordRect.CenterY(), 2u);
        CHECK(kSuite, clickOverlay.IsOk() && clickOverlay.Value().consumed && clickOverlay.Value().triggeredClick &&
                          clickOverlay.Value().hitWindowId.Equals(StringView("inventory")));
        CHECK(kSuite, ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size())) == 1u);
        CHECK(kSuite, drained[0].actionId == 102u);

        const Result<UiInputRouteResult> clickEmpty = stack.ProcessPointerClick(1150, 650, 3u);
        CHECK(kSuite, clickEmpty.IsOk() && !clickEmpty.Value().consumed && !clickEmpty.Value().blockedByModal);

        // 4. Push Modal pause on top -> HUD + Overlay stay visible, blockedByModal=true, unified Update/Render clean!
        CHECK(kSuite, stack.PushWindow(MakeConfirmDesc()).IsOk());
        CHECK(kSuite, stack.IsWindowVisible(StringView("hud")) && stack.IsWindowVisible(StringView("inventory")));
        CHECK(kSuite, stack.GetWindowInfo(StringView("hud"), hudInfo).IsOk() && hudInfo.blockedByModal);
        fx.g2d.BeginFrame();
        ui.BeginFrame();
        CHECK(kSuite, stack.Update(0.016).IsOk());
        CHECK(kSuite, stack.Render().IsOk());
        CHECK(kSuite, ui.GetRenderStats().drawCommandsLastFrame > 0u);
        CHECK(kSuite, fx.g2d.ClipStackDepth() == 0u);
        // Negative: negative / NaN advanceSeconds rejected cleanly.
        CHECK(kSuite, stack.Update(-1.0).Code() == ErrorCode::InvalidArgument);
        CHECK(kSuite, stack.Update(static_cast<double>(NAN)).Code() == ErrorCode::InvalidArgument);

        // 5. Nested Modal Stacking + Middle-Modal Close + Deep Focus Restoration across 4 layers:
        //    HUD (#btn_skill) -> Inventory (#slot_potion) -> Modal A (#btn_ma_2) -> Modal B (#btn_mb_2) -> Exclusive.
        {
            stack.ClearAll();
            UiWindowDesc hudLayer = MakeHudDesc();
            hudLayer.isHudLayer = true;
            CHECK(kSuite, stack.PushWindow(hudLayer).IsOk());
            CHECK(kSuite, stack.FocusWindowElement(StringView("hud"), StringView("btn_skill")).IsOk());
            CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_skill"));

            CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
            CHECK(kSuite, stack.FocusWindowElement(StringView("inventory"), StringView("slot_potion")).IsOk());
            CHECK(kSuite, stack.GetFocusedElementId() == StringView("slot_potion"));

            static const char* kModalARml =
                "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
                "<body><div id=\"ma_bd\" class=\"modal-backdrop\">"
                "<div style=\"position: absolute; left: 100px; top: 200px; width: 300px; height: 220px; background-color: #2a1d24; padding: 12px;\">"
                "<button id=\"btn_ma_1\">MA1</button><button id=\"btn_ma_2\">MA2</button>"
                "</div></div></body></rml>";
            static const char* kModalBRml =
                "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
                "<body><div id=\"mb_bd\" class=\"modal-backdrop\">"
                "<div style=\"position: absolute; left: 520px; top: 200px; width: 300px; height: 220px; background-color: #1d2a24; padding: 12px;\">"
                "<button id=\"btn_mb_1\">MB1</button><button id=\"btn_mb_2\">MB2</button>"
                "</div></div></body></rml>";

            UiWindowDesc modalA{};
            modalA.windowId = StringView("modal_a");
            modalA.mode = UiWindowMode::Modal;
            modalA.isInlineRml = true;
            modalA.rmlPath = StringView("modal_a.rml");
            modalA.rmlContent = StringView(kModalARml);
            modalA.defaultFocusElementId = StringView("btn_ma_1");
            modalA.backdropElementId = StringView("ma_bd");
            CHECK(kSuite, stack.PushWindow(modalA).IsOk());
            CHECK(kSuite, stack.GetModalBarrierIndex() == 2);
            CHECK(kSuite, stack.FocusWindowElement(StringView("modal_a"), StringView("btn_ma_2")).IsOk());
            CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_ma_2"));

            UiWindowDesc modalB{};
            modalB.windowId = StringView("modal_b");
            modalB.mode = UiWindowMode::Modal;
            modalB.isInlineRml = true;
            modalB.rmlPath = StringView("modal_b.rml");
            modalB.rmlContent = StringView(kModalBRml);
            modalB.defaultFocusElementId = StringView("btn_mb_1");
            modalB.backdropElementId = StringView("mb_bd");
            CHECK(kSuite, stack.PushWindow(modalB).IsOk());
            CHECK(kSuite, stack.Update(0.016).IsOk());
            CHECK(kSuite, stack.GetModalBarrierIndex() == 3);
            CHECK(kSuite, stack.FocusWindowElement(StringView("modal_b"), StringView("btn_mb_2")).IsOk());
            CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_mb_2"));

            // Lower Modal A stays visible under Modal B, but reports blockedByModal and rejects pointer clicks!
            UiWindowInfo maInfo{};
            CHECK(kSuite, stack.GetWindowInfo(StringView("modal_a"), maInfo).IsOk());
            CHECK(kSuite, maInfo.visible && maInfo.blockedByModal);
            const UiRectI maBtnRect = stack.GetWindowElementRect(StringView("modal_a"), StringView("btn_ma_1")).Value();
            const UiRectI mbBtnRect = stack.GetWindowElementRect(StringView("modal_b"), StringView("btn_mb_2")).Value();
            stack.BeginStep(20u);
            const Result<UiInputRouteResult> clickLowerModal =
                stack.ProcessPointerClick(maBtnRect.CenterX(), maBtnRect.CenterY(), 20u);
            CHECK(kSuite, clickLowerModal.IsOk() && clickLowerModal.Value().blockedByModal &&
                              !clickLowerModal.Value().triggeredClick);
            const Result<UiInputRouteResult> clickTopModal =
                stack.ProcessPointerClick(mbBtnRect.CenterX(), mbBtnRect.CenterY(), 21u);
            CHECK(kSuite, clickTopModal.IsOk() && clickTopModal.Value().triggeredClick &&
                              clickTopModal.Value().hitWindowId.Equals(StringView("modal_b")));

            // Exclusive above dual modals hides BOTH modals, then popping Exclusive restores visibility & modal_b focus!
            UiWindowDesc exclTop{};
            exclTop.windowId = StringView("excl_top");
            exclTop.mode = UiWindowMode::Exclusive;
            exclTop.rmlPath = StringView("exclusive.rml");
            exclTop.defaultFocusElementId = StringView("btn_excl_close");
            CHECK(kSuite, stack.PushWindow(exclTop).IsOk());
            CHECK(kSuite, stack.GetModalBarrierIndex() == 4);
            CHECK(kSuite, !stack.IsWindowVisible(StringView("modal_a")) &&
                              !stack.IsWindowVisible(StringView("modal_b")));
            CHECK(kSuite, stack.PopWindow().IsOk());
            CHECK(kSuite, stack.IsWindowVisible(StringView("modal_a")) &&
                              stack.IsWindowVisible(StringView("modal_b")));
            CHECK(kSuite, stack.GetFocusedWindowId() == StringView("modal_b") &&
                              stack.GetFocusedElementId() == StringView("btn_mb_2"));
            CHECK(kSuite, stack.GetModalBarrierIndex() == 3);

            // Middle-close modal_a while modal_b is active: modal_b stays barrier & focused; popping modal_b
            // drops barrier completely and restores inventory:#slot_potion, then popping inventory restores hud:#btn_skill!
            CHECK(kSuite, stack.CloseWindow(StringView("modal_a")).IsOk());
            CHECK(kSuite, stack.GetStackDepth() == 3u && stack.GetModalBarrierIndex() == 2);
            CHECK(kSuite, stack.GetFocusedWindowId() == StringView("modal_b") &&
                              stack.GetFocusedElementId() == StringView("btn_mb_2"));

            CHECK(kSuite, stack.PopWindow().IsOk());
            CHECK(kSuite, !stack.HasActiveModalBarrier() && stack.GetModalBarrierIndex() == -1);
            CHECK(kSuite, stack.GetFocusedWindowId() == StringView("inventory") &&
                              stack.GetFocusedElementId() == StringView("slot_potion"));

            CHECK(kSuite, stack.PopWindow().IsOk());
            CHECK(kSuite, stack.GetFocusedWindowId() == StringView("hud") &&
                              stack.GetFocusedElementId() == StringView("btn_skill"));

            fp = FoldU64(fp, stack.GetStats().focusRestoredFromSaved);
            fp = FoldU64(fp, stack.GetStats().modalBlockedPointers);
        }

        fp = FoldU64(fp, stack.GetStackDepth());
        fp = FoldU64(fp, stack.GetStats().pushCount);

        stack.ClearAll();
        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s unified_ctx=1 layer0_hud=1 exclusive_hide=1 overlay_fallthrough=1 fp=%016" PRIx64 "\n", kSuite,
               fp);
    }
    return fp;
}

// ---- WSTACK-15: Generic dynamic UiDataModel + UiActionEvent(windowId, actionName, sourceElementId, arg) ----
inline uint64_t RunSuite15() noexcept {
    const char* kSuite = "WSTACK-15";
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

        const UiContextHandle ctx = ui.CreateContext(StringView("ws15_model_ctx"), 1280, 720, 1.0f).Value();

        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = alloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        // Mount generic dynamic DataModels directly on UiWindowStack (no hardcoded HUD fields!).
        CHECK(kSuite, stack.EnsureDataModel(StringView("dyn_hud")).IsOk());
        CHECK(kSuite, stack.EnsureDataModel(StringView("dyn_hud")).IsOk()); // Idempotent!
        CHECK(kSuite, stack.SetModelInt32(StringView("dyn_hud"), StringView("score"), 42).IsOk());
        CHECK(kSuite, stack.SetModelFloat32(StringView("dyn_hud"), StringView("ratio"), 0.75f).IsOk());
        CHECK(kSuite, stack.SetModelBool(StringView("dyn_hud"), StringView("alive"), true).IsOk());
        CHECK(kSuite, stack.SetModelText(StringView("dyn_hud"), StringView("banner"), StringView("Wave 1")).IsOk());

        // Diff-based dirty suppression: writing identical values produces 0 dirty notifications!
        const uint64_t dirtyBefore = stack.GetStats().dynamicModelDirtyNotifications;
        CHECK(kSuite, stack.SetModelInt32(StringView("dyn_hud"), StringView("score"), 42).IsOk());
        CHECK(kSuite, stack.SetModelFloat32(StringView("dyn_hud"), StringView("ratio"), 0.75f).IsOk());
        CHECK(kSuite, stack.SetModelBool(StringView("dyn_hud"), StringView("alive"), true).IsOk());
        CHECK(kSuite, stack.SetModelText(StringView("dyn_hud"), StringView("banner"), StringView("Wave 1")).IsOk());
        CHECK(kSuite, stack.GetStats().dynamicModelDirtyNotifications == dirtyBefore);

        // Changing values bumps dirty notifications cleanly & reads back identically.
        CHECK(kSuite, stack.SetModelInt32(StringView("dyn_hud"), StringView("score"), 99).IsOk());
        CHECK(kSuite, stack.GetStats().dynamicModelDirtyNotifications == dirtyBefore + 1u);
        int32_t outI = 0;
        float outF = 0.0f;
        bool outB = false;
        UiFixedText<256> outT{};
        CHECK(kSuite, stack.GetModelInt32(StringView("dyn_hud"), StringView("score"), outI).IsOk() && outI == 99);
        CHECK(kSuite, stack.GetModelFloat32(StringView("dyn_hud"), StringView("ratio"), outF).IsOk() && outF == 0.75f);
        CHECK(kSuite, stack.GetModelBool(StringView("dyn_hud"), StringView("alive"), outB).IsOk() && outB);
        CHECK(kSuite, stack.GetModelText(StringView("dyn_hud"), StringView("banner"), outT).IsOk() &&
                          outT.Equals(StringView("Wave 1")));

        // Negative: type mismatch, non-finite float, and invalid UTF-8 / embedded NUL rejected cleanly!
        CHECK(kSuite, stack.SetModelBool(StringView("dyn_hud"), StringView("score"), false).Code() ==
                          ErrorCode::InvalidArgument);
        CHECK(kSuite, stack.SetModelFloat32(StringView("dyn_hud"), StringView("ratio"), NAN).Code() ==
                          ErrorCode::InvalidArgument);
        CHECK(kSuite, stack.SetModelFloat32(StringView("dyn_hud"), StringView("ratio"), INFINITY).Code() ==
                          ErrorCode::InvalidArgument);
        static const char kBadUtf8[] = {'O', 'K', '\xFF', '\xFE'};
        static const char kEmbeddedNul[] = {'A', '\0', 'B'};
        CHECK(kSuite, stack.SetModelText(StringView("dyn_hud"), StringView("banner"),
                                         StringView(kBadUtf8, sizeof(kBadUtf8)))
                              .Code() == ErrorCode::InvalidArgument);
        CHECK(kSuite, stack.SetModelText(StringView("dyn_hud"), StringView("banner"),
                                         StringView(kEmbeddedNul, sizeof(kEmbeddedNul)))
                              .Code() == ErrorCode::InvalidArgument);

        // Bind actions on two models with typed arguments (Int64, Text, Bool, Float64).
        CHECK(kSuite, stack.BindModelAction(StringView("dyn_hud"), StringView("cast_spell"), 501u).IsOk());
        CHECK(kSuite, stack.BindModelAction(StringView("dyn_pause"), StringView("select_mode"), 502u).IsOk());
        CHECK(kSuite, stack.BindModelAction(StringView("dyn_pause"), StringView("toggle_flag"), 503u).IsOk());

        static const char* kDynHudRml =
            "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
            "<body><div class=\"hud-bar\" data-model=\"dyn_hud\">"
            "<div id=\"lbl_banner\" class=\"title\">{{ banner }} {{ score }}</div>"
            "<button id=\"btn_cast\" data-event-click=\"cast_spell(77)\">Cast</button>"
            "</div></body></rml>";
        static const char* kDynPauseRml =
            "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
            "<body><div id=\"modal_backdrop\" class=\"modal-backdrop\">"
            "<div class=\"modal-box\" data-model=\"dyn_pause\">"
            "<button id=\"btn_mode\" data-event-click=\"select_mode('hardcore')\">Mode</button>"
            "<button id=\"btn_flag\" data-event-click=\"toggle_flag(true)\">Flag</button>"
            "</div></div></body></rml>";

        UiWindowDesc hudDesc{};
        hudDesc.windowId = StringView("hud_dyn");
        hudDesc.mode = UiWindowMode::Overlay;
        hudDesc.isHudLayer = true;
        hudDesc.isInlineRml = true;
        hudDesc.rmlContent = StringView(kDynHudRml);
        hudDesc.rmlPath = StringView("hud_dyn.rml");
        hudDesc.defaultFocusElementId = StringView("btn_cast");
        CHECK(kSuite, stack.PushWindow(hudDesc).IsOk());
        CHECK(kSuite, stack.Update(0.016).IsOk());

        // Verify bound text rendered into DOM!
        UiFixedText<256> boundTxt{};
        CHECK(kSuite, stack.GetWindowElementText(StringView("hud_dyn"), StringView("lbl_banner"), boundTxt).IsOk());
        CHECK(kSuite, boundTxt.Equals(StringView("Wave 1 99")));

        // Click #btn_cast -> UiActionEvent carries exact (windowId, actionName, sourceElementId, arg)!
        stack.SetDispatchContext(7u, 100u, 55u);
        stack.BeginStep(100u);
        const UiRectI castRect = stack.GetWindowElementRect(StringView("hud_dyn"), StringView("btn_cast")).Value();
        CHECK(kSuite, stack.ProcessPointerClick(castRect.CenterX(), castRect.CenterY(), 1u).Value().triggeredClick);
        // Same-step duplicate click on same button deduplicated!
        CHECK(kSuite, stack.ProcessPointerClick(castRect.CenterX(), castRect.CenterY(), 2u).Value().triggeredClick);
        CHECK(kSuite, stack.PendingActionEvents().Size() == 1u);

        FixedArray<UiActionEvent, 8> events{};
        size_t drained = stack.DrainActionEvents(Span<UiActionEvent>(events.Data(), events.Size()));
        CHECK(kSuite, drained == 1u);
        CHECK(kSuite, events[0].worldKey == 7u && events[0].targetTick == 100u && events[0].entityRef == 55u);
        CHECK(kSuite, events[0].actionId == 501u);
        CHECK(kSuite, events[0].windowId.Equals(StringView("hud_dyn")));
        CHECK(kSuite, events[0].actionName.Equals(StringView("cast_spell")));
        CHECK(kSuite, events[0].sourceElementId.Equals(StringView("btn_cast")));
        CHECK(kSuite, events[0].arg.type == UiActionArgType::Int64 && events[0].arg.intValue == 77);
        fp = FoldStr(fp, events[0].windowId.View());
        fp = FoldStr(fp, events[0].actionName.View());

        // Push Modal pause -> test Text and Bool args with windowId == "pause_dyn"!
        UiWindowDesc pauseDesc{};
        pauseDesc.windowId = StringView("pause_dyn");
        pauseDesc.mode = UiWindowMode::Modal;
        pauseDesc.isInlineRml = true;
        pauseDesc.rmlContent = StringView(kDynPauseRml);
        pauseDesc.rmlPath = StringView("pause_dyn.rml");
        pauseDesc.defaultFocusElementId = StringView("btn_mode");
        pauseDesc.backdropElementId = StringView("modal_backdrop");
        CHECK(kSuite, stack.PushWindow(pauseDesc).IsOk());
        CHECK(kSuite, stack.Update(0.016).IsOk());

        stack.BeginStep(101u);
        const UiRectI modeRect = stack.GetWindowElementRect(StringView("pause_dyn"), StringView("btn_mode")).Value();
        const UiRectI flagRect = stack.GetWindowElementRect(StringView("pause_dyn"), StringView("btn_flag")).Value();
        CHECK(kSuite, stack.ProcessPointerClick(modeRect.CenterX(), modeRect.CenterY(), 3u).Value().triggeredClick);
        CHECK(kSuite, stack.ProcessPointerClick(flagRect.CenterX(), flagRect.CenterY(), 4u).Value().triggeredClick);
        drained = stack.DrainActionEvents(Span<UiActionEvent>(events.Data(), events.Size()));
        CHECK(kSuite, drained == 2u);
        CHECK(kSuite, events[0].windowId.Equals(StringView("pause_dyn")) &&
                          events[0].actionName.Equals(StringView("select_mode")) &&
                          events[0].sourceElementId.Equals(StringView("btn_mode")) &&
                          events[0].arg.type == UiActionArgType::Text &&
                          events[0].arg.textValue.Equals(StringView("hardcore")));
        CHECK(kSuite, events[1].windowId.Equals(StringView("pause_dyn")) &&
                          events[1].actionName.Equals(StringView("toggle_flag")) &&
                          events[1].sourceElementId.Equals(StringView("btn_flag")) &&
                          events[1].arg.type == UiActionArgType::Bool && events[1].arg.boolValue);

        // Regression (#453 #3): SetDispatchContext (world/entity switch) and OnWorldChanged clear stale
        // actionQueue & stepDedup so stale scene events never leak into the new world and same-tick clicks work again.
        stack.BeginStep(102u);
        CHECK(kSuite, stack.ProcessPointerClick(modeRect.CenterX(), modeRect.CenterY(), 5u).Value().triggeredClick);
        CHECK(kSuite, stack.PendingActionEvents().Size() == 1u);
        stack.SetDispatchContext(8u, 102u, 55u); // worldKey switched 7 -> 8!
        CHECK(kSuite, stack.PendingActionEvents().IsEmpty());
        // Same step tick 102 in new world 8 must NOT be blocked by stale stepDedup from world 7!
        CHECK(kSuite, stack.ProcessPointerClick(modeRect.CenterX(), modeRect.CenterY(), 6u).Value().triggeredClick);
        CHECK(kSuite, stack.PendingActionEvents().Size() == 1u);
        CHECK(kSuite, stack.PendingActionEvents()[0].worldKey == 8u);
        stack.OnWorldChanged(9u);
        CHECK(kSuite, stack.PendingActionEvents().IsEmpty());

        fp = FoldU64(fp, stack.GetStats().actionEventsDispatched);
        fp = FoldU64(fp, stack.GetStats().actionEventsDropped);

        stack.ClearAll();
        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s dynamic_model=1 diff_dirty=1 action_window_id=1 typed_args=1 fp=%016" PRIx64 "\n", kSuite, fp);
    }
    return fp;
}

// ---- WSTACK-16: SetLocale() auto-relocalization + SetWindowElementText injection + display:flex visibility ----
inline uint64_t RunSuite16() noexcept {
    const char* kSuite = "WSTACK-16";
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

        const UiContextHandle ctx = ui.CreateContext(StringView("ws16_loc_ctx"), 1280, 720, 1.0f).Value();

        LocalizationServer locServer(alloc);
        CHECK(kSuite, locServer.AddLocaleNode(StringView("en-US")).IsOk());
        CHECK(kSuite, locServer.AddLocaleNode(StringView("zh-CN")).IsOk());
        CHECK(kSuite, locServer.AddFallbackEdge(StringView("zh-CN"), StringView("en-US")).IsOk());
        CHECK(kSuite, locServer.BuildFallbackGraph().IsOk());
        CHECK(kSuite, locServer.LoadStringTable(StringView("en-US"), StringView(kCsvEnUs), StringTableFormat::Csv).IsOk());
        CHECK(kSuite, locServer.LoadStringTable(StringView("zh-CN"), StringView(kCsvZhCn), StringTableFormat::Csv).IsOk());
        CHECK(kSuite, locServer.SetActiveLocale(StringView("en-US")).IsOk());

        ServerLocaleResolverCtx resCtx{};
        resCtx.server = &locServer;
        TextureInvalidationLog invLog{};

        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = alloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        sCfg.initialLocaleTag = StringView("en-US");
        sCfg.callbacks.userData = &invLog;
        sCfg.callbacks.onExternalTextureInvalidated = &OnStackTextureInvalidated;
        sCfg.localeResolver.userData = &resCtx;
        sCfg.localeResolver.resolveText = &ResolveFromLocServer;
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        // Bind a localized DataModel text field too!
        CHECK(kSuite, stack.BindModelLocalizedText(StringView("loc_m"), StringView("confirm_lbl"),
                                                   StringView("ui.confirm.title")).IsOk());

        static const char* kFlexLocRml =
            "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/>"
            "<style>"
            ".flex-row { display: flex; flex-direction: row; width: 300px; height: 60px; }"
            ".flex-item { width: 100px; height: 40px; }"
            ".css-hidden { display: none; width: 100px; height: 30px; }"
            "</style></head>"
            "<body><div class=\"hud-bar\" data-model=\"loc_m\">"
            "<div id=\"loc_title\" class=\"title\" data-l10n=\"ui.hud.title\">Placeholder</div>"
            "<div id=\"model_loc\" class=\"title\">{{ confirm_lbl }}</div>"
            "<button id=\"btn_loc_focus\">Focus</button>"
            "<div id=\"flex_css\" class=\"flex-row\">"
            "  <div id=\"fc_a\" class=\"flex-item\">A</div>"
            "  <div id=\"fc_b\" class=\"flex-item\">B</div>"
            "</div>"
            "<div id=\"flex_inline\" style=\"display: flex; flex-direction: row; width: 300px; height: 60px;\">"
            "  <div id=\"fi_a\" class=\"flex-item\">A</div>"
            "  <div id=\"fi_b\" class=\"flex-item\">B</div>"
            "</div>"
            "<div id=\"css_hidden_box\" class=\"css-hidden\">Hidden</div>"
            "</div></body></rml>";

        UiWindowDesc locWin{};
        locWin.windowId = StringView("loc_flex_win");
        locWin.mode = UiWindowMode::Overlay;
        locWin.isInlineRml = true;
        locWin.rmlContent = StringView(kFlexLocRml);
        locWin.rmlPath = StringView("loc_flex.rml");
        CHECK(kSuite, stack.PushWindow(locWin).IsOk());
        CHECK(kSuite, stack.Update(0.016).IsOk());

        // Initial activation auto-localized data-l10n + model field to en-US!
        UiFixedText<256> txt{};
        CHECK(kSuite, stack.GetWindowElementText(StringView("loc_flex_win"), StringView("loc_title"), txt).IsOk());
        CHECK(kSuite, txt.Equals(StringView("Main HUD")));
        CHECK(kSuite, stack.GetWindowElementText(StringView("loc_flex_win"), StringView("model_loc"), txt).IsOk());
        CHECK(kSuite, txt.Equals(StringView("Confirm Delete")));

        // 1. SetLocale("zh-CN") with a scratch-buffer-reusing resolver (#453 #1) auto-relocalizes BOTH
        //    elements & DataModel fields cleanly without dangling/overwritten views, emitting LocaleChanged once!
        resCtx.useScratchBuffer = true;
        const uint32_t locInvBefore = invLog.localeChangedCount;
        CHECK(kSuite, stack.SetLocale(StringView("zh-CN")).IsOk());
        CHECK(kSuite, stack.GetActiveLocaleTag() == StringView("zh-CN"));
        CHECK(kSuite, invLog.localeChangedCount == locInvBefore + 1u);
        CHECK(kSuite, stack.GetWindowElementText(StringView("loc_flex_win"), StringView("loc_title"), txt).IsOk());
        CHECK(kSuite, txt.Equals(StringView("主界面")));
        CHECK(kSuite, stack.GetWindowElementText(StringView("loc_flex_win"), StringView("model_loc"), txt).IsOk());
        CHECK(kSuite, txt.Equals(StringView("确认删除")));
        fp = FoldStr(fp, txt.View());

        // Regression (#453 #4): Overlay/HUD focus preservation on SetLocale()!
        // Push a second Overlay above loc_flex_win, focus loc_flex_win explicitly, then SetLocale -> must NOT steal focus!
        static const char* kTopOverlayRml =
            "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
            "<body><div class=\"inv-panel\">"
            "<div id=\"top_loc_title\" class=\"title\" data-l10n=\"ui.inv.title\">Inv</div>"
            "<button id=\"btn_top_ov\">Top</button>"
            "</div></body></rml>";
        UiWindowDesc topOvDesc{};
        topOvDesc.windowId = StringView("overlay_top");
        topOvDesc.mode = UiWindowMode::Overlay;
        topOvDesc.isInlineRml = true;
        topOvDesc.rmlContent = StringView(kTopOverlayRml);
        topOvDesc.rmlPath = StringView("overlay_top.rml");
        topOvDesc.defaultFocusElementId = StringView("btn_top_ov");
        CHECK(kSuite, stack.PushWindow(topOvDesc).IsOk());
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("overlay_top"));
        CHECK(kSuite, stack.FocusWindowElement(StringView("loc_flex_win"), StringView("btn_loc_focus")).IsOk());
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("loc_flex_win") &&
                          stack.GetFocusedElementId() == StringView("btn_loc_focus"));
        CHECK(kSuite, stack.SetLocale(StringView("en-US")).IsOk());
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("loc_flex_win") &&
                          stack.GetFocusedElementId() == StringView("btn_loc_focus"));
        CHECK(kSuite, stack.GetWindowElementText(StringView("overlay_top"), StringView("top_loc_title"), txt).IsOk());
        CHECK(kSuite, txt.Equals(StringView("Inventory")));
        CHECK(kSuite, stack.PopWindow().IsOk());

        // Regression (#453 #2): SetLocale(tag, gen, optionalRefresh) atomicity & single LocaleChanged emission!
        {
            UiLocaleRefreshRequest optReq{};
            optReq.localeTag = StringView("zh-CN");
            optReq.applyGlobalStyle = false;
            optReq.reloadAllDocuments = true;

            // Missing key during SetLocale(..., &optReq) MUST roll back staged doc/style & emit 0 LocaleChanged!
            const uint32_t invBeforeFail = invLog.localeChangedCount;
            resCtx.failOnKey = true;
            resCtx.missingKey = StringView("ui.confirm.title");
            CHECK(kSuite, stack.SetLocale(StringView("zh-CN"), 0u, &optReq).Code() == ErrorCode::NotFound);
            CHECK(kSuite, stack.GetActiveLocaleTag() == StringView("en-US"));
            CHECK(kSuite, invLog.localeChangedCount == invBeforeFail);
            CHECK(kSuite, !stack.HasPendingLocaleRefresh());
            CHECK(kSuite, stack.GetWindowElementText(StringView("loc_flex_win"), StringView("loc_title"), txt).IsOk());
            CHECK(kSuite, txt.Equals(StringView("Main HUD")));
            resCtx.failOnKey = false;

            // Valid SetLocale(..., &optReq) commits atomically, updates reloaded doc + model, emits LocaleChanged ONCE!
            const uint32_t invBeforeOk = invLog.localeChangedCount;
            CHECK(kSuite, stack.SetLocale(StringView("zh-CN"), 0u, &optReq).IsOk());
            CHECK(kSuite, stack.GetActiveLocaleTag() == StringView("zh-CN"));
            CHECK(kSuite, invLog.localeChangedCount == invBeforeOk + 1u);
            CHECK(kSuite, stack.GetWindowElementText(StringView("loc_flex_win"), StringView("loc_title"), txt).IsOk());
            CHECK(kSuite, txt.Equals(StringView("主界面")));
            CHECK(kSuite, stack.GetWindowElementText(StringView("loc_flex_win"), StringView("model_loc"), txt).IsOk());
            CHECK(kSuite, txt.Equals(StringView("确认删除")));
        }

        // Negative: SetLocale (in-place) with missing key fails atomically with ZERO mutation!
        resCtx.failOnKey = true;
        resCtx.missingKey = StringView("ui.confirm.title");
        CHECK(kSuite, stack.SetLocale(StringView("en-US")).Code() == ErrorCode::NotFound);
        CHECK(kSuite, stack.GetActiveLocaleTag() == StringView("zh-CN"));
        CHECK(kSuite, stack.GetWindowElementText(StringView("loc_flex_win"), StringView("loc_title"), txt).IsOk());
        CHECK(kSuite, txt.Equals(StringView("主界面")));
        resCtx.failOnKey = false;
        resCtx.useScratchBuffer = false;

        // Invalid UTF-8 & embedded NUL rejected in SetWindowElementText!
        static const char kBadElemUtf8[] = {'X', '\xC0', '\xAF'};
        CHECK(kSuite, stack.SetWindowElementText(StringView("loc_flex_win"), StringView("loc_title"),
                                                 StringView(kBadElemUtf8, sizeof(kBadElemUtf8)))
                              .Code() == ErrorCode::InvalidArgument);

        // 2. SetWindowElementText injection fix: markup must remain literal text with 0 injected DOM nodes!
        const StringView evilText("<button id=\"evil_injected\" data-event-click=\"hack()\">X</button> & 1 < 2 > 0");
        CHECK(kSuite, stack.SetWindowElementText(StringView("loc_flex_win"), StringView("loc_title"), evilText).IsOk());
        CHECK(kSuite, stack.Update(0.016).IsOk());
        UiDomSnapshot snap{};
        CHECK(kSuite, stack.CaptureWindowDomSnapshot(StringView("loc_flex_win"), alloc, snap).IsOk());
        CHECK(kSuite, snap.FindById(StringView("evil_injected")) == nullptr);
        CHECK(kSuite, stack.GetWindowElementText(StringView("loc_flex_win"), StringView("loc_title"), txt).IsOk());
        CHECK(kSuite, txt.Equals(evilText));
        // Empty text also safe (no nullptrUB!).
        CHECK(kSuite, stack.SetWindowElementText(StringView("loc_flex_win"), StringView("loc_title"), StringView()).IsOk());
        CHECK(kSuite, stack.GetWindowElementText(StringView("loc_flex_win"), StringView("loc_title"), txt).IsOk());
        CHECK(kSuite, txt.IsEmpty());

        // 3. SetWindowElementVisible display:flex preservation (both stylesheet CSS & inline style)!
        const UiRectI fcABefore = stack.GetWindowElementRect(StringView("loc_flex_win"), StringView("fc_a")).Value();
        const UiRectI fcBBefore = stack.GetWindowElementRect(StringView("loc_flex_win"), StringView("fc_b")).Value();
        CHECK(kSuite, fcABefore.width == 100 && fcABefore.height == 40);
        CHECK(kSuite, fcBBefore.x >= fcABefore.x + 100 && fcBBefore.y == fcABefore.y); // Horizontal flex row!

        CHECK(kSuite, stack.SetWindowElementVisible(StringView("loc_flex_win"), StringView("flex_css"), false).IsOk());
        CHECK(kSuite, stack.SetWindowElementVisible(StringView("loc_flex_win"), StringView("flex_css"), false).IsOk()); // Double-hide safe!
        CHECK(kSuite, stack.GetWindowElementRect(StringView("loc_flex_win"), StringView("flex_css")).Value().IsEmpty());
        CHECK(kSuite, stack.SetWindowElementVisible(StringView("loc_flex_win"), StringView("flex_css"), true).IsOk());
        const UiRectI fcAAfter = stack.GetWindowElementRect(StringView("loc_flex_win"), StringView("fc_a")).Value();
        const UiRectI fcBAfter = stack.GetWindowElementRect(StringView("loc_flex_win"), StringView("fc_b")).Value();
        CHECK(kSuite, fcAAfter.width == 100 && fcAAfter.height == 40);
        CHECK(kSuite, fcBAfter.x >= fcAAfter.x + 100 && fcBAfter.y == fcAAfter.y); // Still horizontal flex row!

        // Inline style="display: flex" preserved too!
        const UiRectI fiABefore = stack.GetWindowElementRect(StringView("loc_flex_win"), StringView("fi_a")).Value();
        const UiRectI fiBBefore = stack.GetWindowElementRect(StringView("loc_flex_win"), StringView("fi_b")).Value();
        CHECK(kSuite, fiBBefore.x > fiABefore.x && fiBBefore.y == fiABefore.y);
        CHECK(kSuite, stack.SetWindowElementVisible(StringView("loc_flex_win"), StringView("flex_inline"), false).IsOk());
        CHECK(kSuite, stack.SetWindowElementVisible(StringView("loc_flex_win"), StringView("flex_inline"), true).IsOk());
        const UiRectI fiAAfter = stack.GetWindowElementRect(StringView("loc_flex_win"), StringView("fi_a")).Value();
        const UiRectI fiBAfter = stack.GetWindowElementRect(StringView("loc_flex_win"), StringView("fi_b")).Value();
        CHECK(kSuite, fiBAfter.x > fiAAfter.x && fiBAfter.y == fiAAfter.y);

        // Stylesheet display:none element becomes visible on SetWindowElementVisible(..., true).
        CHECK(kSuite, stack.GetWindowElementRect(StringView("loc_flex_win"), StringView("css_hidden_box")).Value().IsEmpty());
        CHECK(kSuite, stack.SetWindowElementVisible(StringView("loc_flex_win"), StringView("css_hidden_box"), true).IsOk());
        CHECK(kSuite, !stack.GetWindowElementRect(StringView("loc_flex_win"), StringView("css_hidden_box")).Value().IsEmpty());

        fp = FoldU64(fp, stack.GetStats().autoRelocalizeCount);
        stack.ClearAll();
        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s auto_relocalize=1 text_injection_safe=1 flex_visible_preserved=1 fp=%016" PRIx64 "\n", kSuite,
               fp);
    }
    return fp;
}

// ---- WSTACK-17: Empty-stack footprint + texture invalidation hook + PopTo/CompletePushWindow/blockedByModal ----
inline uint64_t RunSuite17() noexcept {
    const char* kSuite = "WSTACK-17";
    const uint64_t failBefore = g_failures;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap{};
    HeapAllocator stackHeap{};
    uint64_t emptyStackBytes = 0u;
    {
        const AllocatorContext alloc = MakeAllocatorContext(heap);
        const AllocatorContext stackAlloc = MakeAllocatorContext(stackHeap);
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

        TextureInvalidationLog invLog{};
        ui.SetTextureInvalidationCallback(&OnBridgeTextureInvalidated, &invLog);

        const UiContextHandle ctx = ui.CreateContext(StringView("ws17_fix_ctx"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);

        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = stackAlloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        sCfg.callbacks.userData = &invLog;
        sCfg.callbacks.onExternalTextureInvalidated = &OnStackTextureInvalidated;
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        // 1. Empty-stack memory footprint: MUST be lean (< 8 KiB, slashed from ~92 KiB)!
        emptyStackBytes = stackHeap.ActiveBytes();
        CHECK(kSuite, emptyStackBytes > 0u && emptyStackBytes < 8192u);
        CHECK(kSuite, stack.GetTextureInvalidationEpoch() == 0u);

        // 2. CompletePushWindow fix: preloaded candidate + override payload RML MUST honor override!
        const Result<UiWindowPrepareTicket> preTicket = stack.BeginPushWindow(MakeHudDesc(), true);
        CHECK(kSuite, preTicket.IsOk());
        static const char* kOverrideHudRml =
            "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
            "<body><div class=\"hud-bar\"><div id=\"hud_title\" class=\"title\">Override Active</div>"
            "<button id=\"btn_bag\">Bag</button></div></body></rml>";
        UiWindowPreparedPayload ovPayload{};
        ovPayload.useOverrideRml = true;
        ovPayload.isInlineRml = true;
        ovPayload.rmlPath = StringView("override_hud.rml");
        ovPayload.rmlContent = StringView(kOverrideHudRml);
        CHECK(kSuite, stack.CompletePushWindow(preTicket.Value(), &ovPayload).IsOk());
        UiFixedText<256> txt{};
        CHECK(kSuite, stack.GetWindowElementText(StringView("hud"), StringView("hud_title"), txt).IsOk());
        CHECK(kSuite, txt.Equals(StringView("Override Active")));

        // Steady-state Update/Render/PointerMove emits ZERO invalidation events!
        const uint64_t epochSteady = stack.GetTextureInvalidationEpoch();
        CHECK(kSuite, stack.Update(0.016).IsOk());
        CHECK(kSuite, stack.ProcessPointerMove(100, 100, 1u).IsOk());
        CHECK(kSuite, stack.GetTextureInvalidationEpoch() == epochSteady);

        // 3. PopTo fix: Closing target rejected; popping Closing window with queued reopen cancels orphan cleanly!
        CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
        CHECK(kSuite, stack.PushWindow(MakeDetailDesc()).IsOk());
        const Result<UiWindowCloseTicket> detClose = stack.BeginCloseWindow(StringView("item_detail"));
        CHECK(kSuite, detClose.IsOk());
        // Cannot PopTo a Closing window!
        CHECK(kSuite, stack.PopTo(StringView("item_detail")).Code() == ErrorCode::InvalidState);
        // Queue a same-ID reopen behind Closing item_detail, then PopTo("hud") -> must cancel orphan reopen!
        const Result<UiWindowPrepareTicket> queuedReopen = stack.BeginPushWindow(MakeDetailDesc(), false);
        CHECK(kSuite, queuedReopen.IsOk());
        CHECK(kSuite, stack.CompletePushWindow(queuedReopen.Value()).IsOk());
        CHECK(kSuite, stack.CompletePushWindow(queuedReopen.Value(), &ovPayload).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, stack.GetStats().pendingRequests == 2u);
        const uint64_t closeStartedBeforePopTo = stack.GetStats().closeStartedCount;
        const uint32_t winClosedBefore = invLog.windowClosedCount;
        const Result<uint32_t> popRes = stack.PopTo(StringView("hud"));
        CHECK(kSuite, popRes.IsOk() && popRes.Value() == 2u);
        CHECK(kSuite, stack.GetStats().pendingRequests == 0u);
        CHECK(kSuite, stack.GetWindowState(queuedReopen.Value().handle) == UiWindowState::Idle);
        // item_detail was already Closing -> closeStartedCount incremented ONLY once (for inventory)!
        CHECK(kSuite, stack.GetStats().closeStartedCount == closeStartedBeforePopTo + 1u);
        // Both popped windows emitted WindowClosed invalidations!
        CHECK(kSuite, invLog.windowClosedCount == winClosedBefore + 2u);

        // Neither a preloaded document nor a deferred reopen can enter the next world.
        CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
        const auto closing = stack.BeginCloseWindow(StringView("inventory"));
        CHECK(kSuite, closing.IsOk());
        const auto deferred = stack.PushWindow(MakeInventoryDesc());
        const auto preloaded = stack.BeginPushWindow(MakeDetailDesc(), true);
        CHECK(kSuite, deferred.IsOk() && preloaded.IsOk());
        stack.OnWorldChanged(20261217u);
        CHECK(kSuite, stack.CompletePushWindow(preloaded.Value()).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, stack.GetWindowState(deferred.Value()) == UiWindowState::Idle);
        CHECK(kSuite, stack.CompleteCloseWindow(closing.Value()).IsOk());
        CHECK(kSuite, stack.GetStackDepth() == 1u && stack.GetStats().pendingRequests == 0u);
        CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
        CHECK(kSuite, stack.PopWindow().IsOk());

        // 4. Font change invalidation hook (explicit NotifyFontChanged + automatic bump detection in Update)!
        const uint32_t fontBefore = invLog.fontChangedCount;
        stack.NotifyFontChanged();
        CHECK(kSuite, invLog.fontChangedCount == fontBefore + 1u);
        CHECK(kSuite, invLog.bridgeFontChangedCount >= 1u);

        // DrainTextureInvalidations returns queued events cleanly.
        FixedArray<UiTextureInvalidationEvent, 16> drainedInv{};
        const size_t nInv = stack.DrainTextureInvalidations(Span<UiTextureInvalidationEvent>(drainedInv.Data(), 16u));
        CHECK(kSuite, nInv >= 3u);
        CHECK(kSuite, stack.PendingTextureInvalidations().IsEmpty());

        // 5. blockedByModal fixes:
        //    (a) Clipped element inside a closeOnBackdropClick=true Modal MUST NOT close the modal!
        static const char* kClippedModalRml =
            "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
            "<body><div id=\"modal_backdrop\" class=\"modal-backdrop\">"
            "<div id=\"clip_box\" style=\"display: block; position: relative; left: 40px; top: 100px; width: 200px; "
            "height: 120px; overflow: hidden; clip: always; background-color: #203040;\">"
            "<button id=\"btn_clip_m\" style=\"position: absolute; left: 150px; top: 20px; width: 140px; height: 44px; "
            "margin-top: 0px;\">Clip</button>"
            "</div></div></body></rml>";
        UiWindowDesc clipModal{};
        clipModal.windowId = StringView("clip_modal");
        clipModal.mode = UiWindowMode::Modal;
        clipModal.isInlineRml = true;
        clipModal.rmlContent = StringView(kClippedModalRml);
        clipModal.rmlPath = StringView("clip_modal.rml");
        clipModal.backdropElementId = StringView("modal_backdrop");
        clipModal.closeOnBackdropClick = true;
        CHECK(kSuite, stack.PushWindow(clipModal).IsOk());
        CHECK(kSuite, stack.Update(0.016).IsOk());
        const UiRectI clipBtnRect =
            stack.GetWindowElementRect(StringView("clip_modal"), StringView("btn_clip_m")).Value();
        // Click clipped-out portion at x=280 (outside clip_box right=240): blockedByModal=true, hitBackdrop=false, NOT closed!
        const Result<UiInputRouteResult> clipClick = stack.ProcessPointerClick(280, clipBtnRect.CenterY(), 10u);
        CHECK(kSuite, clipClick.IsOk() && clipClick.Value().clippedOut && clipClick.Value().blockedByModal &&
                          !clipClick.Value().hitBackdrop && !clipClick.Value().backdropClosedWindow);
        CHECK(kSuite, stack.IsWindowAlive(StringView("clip_modal")));

        //    (b) Overlay with closeOnBackdropClick=true stacked ABOVE a Modal: dismissing the Overlay backdrop
        //        MUST report backdropClosedWindow=true and blockedByModal=false!
        static const char* kOverlayWithBackdropRml =
            "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
            "<body><div id=\"ov_bd\" style=\"position: absolute; left: 600px; top: 200px; width: 300px; height: 200px; "
            "background-color: #101010aa;\"></div></body></rml>";
        UiWindowDesc ovBd{};
        ovBd.windowId = StringView("ov_backdrop_win");
        ovBd.mode = UiWindowMode::Overlay;
        ovBd.isInlineRml = true;
        ovBd.rmlContent = StringView(kOverlayWithBackdropRml);
        ovBd.rmlPath = StringView("ov_bd.rml");
        ovBd.backdropElementId = StringView("ov_bd");
        ovBd.closeOnBackdropClick = true;
        CHECK(kSuite, stack.PushWindow(ovBd).IsOk());
        CHECK(kSuite, stack.Update(0.016).IsOk());
        const Result<UiInputRouteResult> ovBdClick = stack.ProcessPointerClick(700, 300, 11u);
        CHECK(kSuite, ovBdClick.IsOk() && ovBdClick.Value().hitBackdrop && ovBdClick.Value().backdropClosedWindow &&
                          !ovBdClick.Value().blockedByModal);
        CHECK(kSuite, !stack.IsWindowAlive(StringView("ov_backdrop_win")));
        CHECK(kSuite, stack.IsWindowAlive(StringView("clip_modal")));

        // ClearAll returns stack memory EXACTLY to initial empty-stack footprint & emits StackCleared!
        const uint32_t clearedBefore = invLog.stackClearedCount;
        stack.ClearAll();
        CHECK(kSuite, invLog.stackClearedCount == clearedBefore + 1u);
        CHECK(kSuite, stackHeap.ActiveBytes() == emptyStackBytes);

        fp = FoldU64(fp, invLog.windowClosedCount);
        fp = FoldU64(fp, invLog.fontChangedCount);
        fp = FoldU64(fp, invLog.stackClearedCount);

        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    // 6. Targeted UAF regression:
    //    (a) Dirty lower window + top window PopWindow/CloseWindow (FlushContextUpdate runs OnLayout after freeing
    //        old activeDocument -> must NOT UAF in RefreshHiddenElementRectCache),
    //    (b) ValidateWindowCandidate invalid RML reject without UAF/side-effects + clean recovery push/click,
    //    (c) Same-step close+reopen (BeginPushWindow allowActiveSameId=true -> CloseWindow -> CompletePushWindow).
    {
        const AllocatorContext alloc = MakeAllocatorContext(heap);
        RhiFixture fx;
        CHECK(kSuite, fx.Init(alloc));

        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.allocator = alloc;
        uiCfg.device = fx.device.Get();
        uiCfg.graphics2D = &fx.g2d;
        CHECK(kSuite, ui.Initialize(uiCfg).IsOk());
        RegisterBaseVirtualFiles(kSuite, ui);

        const UiContextHandle ctx = ui.CreateContext(StringView("ws17_uaf_reg"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);

        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = MakeAllocatorContext(stackHeap);
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        // (a) Push HUD + Inventory, dirty HUD layout, then PopWindow() top ("inventory"):
        //     FlushContextUpdate frees old activeDocument ("inventory") AND lays out dirty "hud" in one Update().
        CHECK(kSuite, stack.PushWindow(MakeHudDesc()).IsOk());
        CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
        CHECK(kSuite, stack.Update(0.016).IsOk());
        CHECK(kSuite, stack.SetWindowElementText(StringView("hud"), StringView("hud_title"),
                                                 StringView("HUD Relayout Trigger")).IsOk());
        CHECK(kSuite, stack.PopWindow().IsOk());
        CHECK(kSuite, stack.GetStackDepth() == 1u);
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 1u);
        CHECK(kSuite, stack.Update(0.016).IsOk());
        const Result<UiRectI> bagRect = stack.GetWindowElementRect(StringView("hud"), StringView("btn_bag"));
        CHECK(kSuite, bagRect.IsOk() && !bagRect.Value().IsEmpty());
        const Result<UiInputRouteResult> hudClick =
            stack.ProcessPointerClick(bagRect.Value().CenterX(), bagRect.Value().CenterY(), 41u);
        CHECK(kSuite, hudClick.IsOk() && hudClick.Value().triggeredClick &&
                          hudClick.Value().hitWindowId.Equals(StringView("hud")));

        // (b) Invalid RML / malformed RCSS candidate rejection leaves active stack intact & zero leaked docs.
        UiWindowDesc badDesc{};
        badDesc.windowId = StringView("bad_win");
        badDesc.mode = UiWindowMode::Overlay;
        badDesc.isInlineRml = true;
        badDesc.rmlPath = StringView("bad.rml");
        badDesc.rmlContent = StringView("<rml><head><style>body { color: ;</style></head><body><div/></body></rml>");
        CHECK(kSuite, stack.ValidateWindowCandidate(badDesc).IsErr());
        CHECK(kSuite, stack.PushWindow(badDesc).IsErr());
        CHECK(kSuite, stack.GetStackDepth() == 1u);
        CHECK(kSuite, stack.Update(0.016).IsOk());
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 1u);

        // Recovery: valid push & click immediately after invalid RML rejection succeeds cleanly.
        CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
        CHECK(kSuite, stack.Update(0.016).IsOk());
        const Result<UiRectI> swordRect = stack.GetWindowElementRect(StringView("inventory"), StringView("slot_sword"));
        CHECK(kSuite, swordRect.IsOk() && !swordRect.Value().IsEmpty());
        const Result<UiInputRouteResult> invClick =
            stack.ProcessPointerClick(swordRect.Value().CenterX(), swordRect.Value().CenterY(), 42u);
        CHECK(kSuite, invClick.IsOk() && invClick.Value().triggeredClick &&
                          invClick.Value().hitWindowId.Equals(StringView("inventory")));

        // (c) Same-step close + reopen (TD-016 Case C pattern: allowActiveSameId=true).
        const Result<UiWindowPrepareTicket> reopenTicket =
            stack.BeginPushWindow(MakeInventoryDesc(), true, true);
        CHECK(kSuite, reopenTicket.IsOk());
        CHECK(kSuite, stack.CloseWindow(StringView("inventory")).IsOk());
        CHECK(kSuite, stack.CompletePushWindow(reopenTicket.Value()).IsOk());
        CHECK(kSuite, stack.GetStackDepth() == 2u);
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 2u);
        CHECK(kSuite, stack.Update(0.016).IsOk());
        const Result<UiRectI> swordRect2 = stack.GetWindowElementRect(StringView("inventory"), StringView("slot_sword"));
        CHECK(kSuite, swordRect2.IsOk() && !swordRect2.Value().IsEmpty());
        const Result<UiInputRouteResult> invClick2 =
            stack.ProcessPointerClick(swordRect2.Value().CenterX(), swordRect2.Value().CenterY(), 43u);
        CHECK(kSuite, invClick2.IsOk() && invClick2.Value().triggeredClick &&
                          invClick2.Value().hitWindowId.Equals(StringView("inventory")));

        stack.ClearAll();
        CHECK(kSuite, stack.GetStackDepth() == 0u);
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 0u);
        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    // 7. Empty-stack, double-pop, double-complete/cancel stale-ticket, and 60-round rapid open/close churn flatness.
    {
        const AllocatorContext alloc = MakeAllocatorContext(heap);
        RhiFixture fx;
        CHECK(kSuite, fx.Init(alloc));

        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.allocator = alloc;
        uiCfg.device = fx.device.Get();
        uiCfg.graphics2D = &fx.g2d;
        CHECK(kSuite, ui.Initialize(uiCfg).IsOk());
        RegisterBaseVirtualFiles(kSuite, ui);

        const UiContextHandle ctx = ui.CreateContext(StringView("ws17_churn_ctx"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);

        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = MakeAllocatorContext(stackHeap);
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        const uint64_t churnEmptyBytes = stackHeap.ActiveBytes();
        CHECK(kSuite, churnEmptyBytes > 0u && churnEmptyBytes < 8192u);

        // (a) Empty-stack & double-pop defensive behavior.
        CHECK(kSuite, stack.PopWindow().Code() == ErrorCode::NotFound);
        CHECK(kSuite, stack.PopWindow().Code() == ErrorCode::NotFound);
        CHECK(kSuite, stack.PopTo(StringView("hud")).Code() == ErrorCode::NotFound);
        CHECK(kSuite, stack.CloseWindow(StringView("hud")).Code() == ErrorCode::NotFound);
        CHECK(kSuite, stack.CloseWindow(UiWindowHandle{}).IsErr());
        CHECK(kSuite, stack.BeginCloseWindow(StringView("hud")).Code() == ErrorCode::NotFound);
        const Result<UiBackActionResult> emptyBack = stack.ProcessBackAction(1u);
        CHECK(kSuite, emptyBack.IsOk() && !emptyBack.Value().handled && !emptyBack.Value().closedWindow &&
                          !emptyBack.Value().blockedByModal);
        const Result<UiKeyRouteResult> emptyKey = stack.ProcessKeyEvent(13u, true, 2u);
        CHECK(kSuite, emptyKey.IsOk() && !emptyKey.Value().consumedByUi && !emptyKey.Value().blockedByModal);
        const Result<UiInputRouteResult> emptyClick = stack.ProcessPointerClick(100, 100, 3u);
        CHECK(kSuite, emptyClick.IsOk() && !emptyClick.Value().consumed && !emptyClick.Value().blockedByModal);
        stack.ClearAll();
        CHECK(kSuite, stack.GetStackDepth() == 0u && stack.GetLiveRmlDocumentCount() == 0u);

        // Push 1 window -> PopWindow -> immediate second PopWindow (double-pop) & stale handle close!
        const Result<UiWindowHandle> hSingle = stack.PushWindow(MakeHudDesc());
        CHECK(kSuite, hSingle.IsOk() && stack.GetStackDepth() == 1u);
        CHECK(kSuite, stack.PopWindow().IsOk());
        CHECK(kSuite, stack.PopWindow().Code() == ErrorCode::NotFound);
        CHECK(kSuite, stack.CloseWindow(hSingle.Value()).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, stack.CloseWindow(StringView("hud")).Code() == ErrorCode::NotFound);
        CHECK(kSuite, stack.GetStackDepth() == 0u && stack.GetLiveRmlDocumentCount() == 0u);
        CHECK(kSuite, stack.GetFocusedWindowId().IsEmpty() && stack.GetFocusedElementId().IsEmpty());
        CHECK(kSuite, stackHeap.ActiveBytes() == churnEmptyBytes);

        // Double-cancel prepare ticket & double-complete close ticket rejected cleanly with StaleLease!
        const Result<UiWindowPrepareTicket> cancelPrep = stack.BeginPushWindow(MakeInventoryDesc(), true);
        CHECK(kSuite, cancelPrep.IsOk());
        CHECK(kSuite, stack.CancelPreparingWindow(cancelPrep.Value()).IsOk());
        CHECK(kSuite, stack.CancelPreparingWindow(cancelPrep.Value()).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, stack.CompletePushWindow(cancelPrep.Value()).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, stack.GetStats().pendingRequests == 0u && stack.GetStats().inFlightCandidateDocs == 0u);

        CHECK(kSuite, stack.PushWindow(MakeHudDesc()).IsOk());
        const Result<UiWindowCloseTicket> closeT = stack.BeginCloseWindow(StringView("hud"));
        CHECK(kSuite, closeT.IsOk());
        CHECK(kSuite, stack.CompleteCloseWindow(closeT.Value()).IsOk());
        CHECK(kSuite, stack.CompleteCloseWindow(closeT.Value()).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, stack.GetStackDepth() == 0u && stack.GetLiveRmlDocumentCount() == 0u);

        // (b) 60-round rapid open/close churn across sync, async, modal-stacking, and PopTo patterns!
        UiWindowDesc baseHud = MakeHudDesc();
        baseHud.isHudLayer = true;
        CHECK(kSuite, stack.PushWindow(baseHud).IsOk());
        CHECK(kSuite, stack.FocusWindowElement(StringView("hud"), StringView("btn_skill")).IsOk());
        uint64_t steadyChurnBytes = 0u;

        for (uint32_t round = 1u; round <= 60u; ++round) {
            const uint32_t pattern = round % 4u;
            if (pattern == 0u) {
                CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
                CHECK(kSuite, stack.FocusWindowElement(StringView("inventory"), StringView("slot_potion")).IsOk());
                CHECK(kSuite, stack.PushWindow(MakeConfirmDesc()).IsOk());
                CHECK(kSuite, stack.HasActiveModalBarrier());
                CHECK(kSuite, stack.PopWindow().IsOk());
                CHECK(kSuite, !stack.HasActiveModalBarrier());
                CHECK(kSuite, stack.GetFocusedWindowId() == StringView("inventory") &&
                                  stack.GetFocusedElementId() == StringView("slot_potion"));
                CHECK(kSuite, stack.PopWindow().IsOk());
            } else if (pattern == 1u) {
                const Result<UiWindowPrepareTicket> pt = stack.BeginPushWindow(MakeInventoryDesc(), true);
                CHECK(kSuite, pt.IsOk());
                CHECK(kSuite, stack.CompletePushWindow(pt.Value()).IsOk());
                const Result<UiWindowCloseTicket> ct = stack.BeginCloseWindow(StringView("inventory"));
                CHECK(kSuite, ct.IsOk());
                CHECK(kSuite, stack.CompleteCloseWindow(ct.Value()).IsOk());
            } else if (pattern == 2u) {
                CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
                CHECK(kSuite, stack.PushWindow(MakeDetailDesc()).IsOk());
                CHECK(kSuite, stack.CloseWindow(StringView("inventory")).IsOk());
                CHECK(kSuite, stack.GetTopWindowId() == StringView("item_detail"));
                CHECK(kSuite, stack.PopWindow().IsOk());
            } else {
                CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
                CHECK(kSuite, stack.PushWindow(MakeDetailDesc()).IsOk());
                CHECK(kSuite, stack.PushWindow(MakeConfirmDesc()).IsOk());
                const Result<uint32_t> popped = stack.PopTo(StringView("hud"));
                CHECK(kSuite, popped.IsOk() && popped.Value() == 3u);
            }

            if (round % 15u == 0u) {
                CHECK(kSuite, stack.Update(0.016).IsOk());
                CHECK(kSuite, stack.GetStackDepth() == 1u && stack.GetLiveRmlDocumentCount() == 1u);
                CHECK(kSuite, !stack.HasActiveModalBarrier());
                CHECK(kSuite, stack.GetFocusedWindowId() == StringView("hud") &&
                                  stack.GetFocusedElementId() == StringView("btn_skill"));
                CHECK(kSuite, stack.GetStats().pendingRequests == 0u && stack.GetStats().inFlightCandidateDocs == 0u);
                if (round == 15u) {
                    steadyChurnBytes = stackHeap.ActiveBytes();
                } else {
                    CHECK(kSuite, stackHeap.ActiveBytes() == steadyChurnBytes);
                }
            }
        }

        fp = FoldU64(fp, stack.GetStats().pushCount);
        fp = FoldU64(fp, stack.GetStats().popCount);
        fp = FoldU64(fp, stack.GetStats().staleAsyncCompletionsRejected);
        fp = FoldU64(fp, stack.GetStats().staleCloseCompletionsRejected);

        stack.ClearAll();
        CHECK(kSuite, stack.GetStackDepth() == 0u && stack.GetLiveRmlDocumentCount() == 0u);
        CHECK(kSuite, stackHeap.ActiveBytes() == churnEmptyBytes);
        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, stackHeap);
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s empty_bytes=%" PRIu64 " tex_invalidation=1 popto_fix=1 complete_push_fix=1 modal_fix=1 fp=%016" PRIx64
               "\n",
               kSuite, emptyStackBytes, fp);
    }
    return fp;
}

} // namespace nova_wp09_tests
