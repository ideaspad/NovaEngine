#pragma once

// C15/C16 Game UI Component Verification Suites (WSTACK-18..20):
// - WSTACK-18: Theme token registry & transactional theme switching (Prepare/Commit/Rollback,
//              layout invalidation, failure preservation, mid-prepare invalidation)
// - WSTACK-19: Virtualized list / recycled viewport-window DataModel controller
//              (2,500 items with bounded 16-slot pool, clamping, overscan, zero-alloc scroll,
//              insert/remove selection preservation, resize/stride, zero-leak)
// - WSTACK-20: Standard game UI component helpers in UiWindowStack
//              (toast/banner queue policy, tabbed panel state & focus restoration,
//              modal confirm-dialog routing guard)
//
// Zero-STL and zero-RmlUi per ADR-0012.

#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace nova_c15_components_tests {

using namespace nova;
using namespace nova::ui;

struct ThemeInvalidationProbe {
    uint32_t themeChangedCount = 0u;
    uint64_t lastEpoch = 0u;
};

inline void OnThemeInvalidated(void* ud, const UiTextureInvalidationEvent& ev) noexcept {
    ThemeInvalidationProbe* p = static_cast<ThemeInvalidationProbe*>(ud);
    if (p != nullptr && ev.reason == UiTextureInvalidationReason::ThemeChanged) {
        ++p->themeChangedCount;
        p->lastEpoch = ev.invalidationEpoch;
    }
}

struct MockInventoryProvider {
    uint32_t generation = 1u;
    uint32_t fetchCount = 0u;
    uint32_t badgeOffset = 0u;
};

inline bool ProvideInventoryItem(void* ud, uint32_t itemIndex, UiVirtualListItemData& outItem) noexcept {
    MockInventoryProvider* p = static_cast<MockInventoryProvider*>(ud);
    if (p == nullptr) {
        return false;
    }
    ++p->fetchCount;
    outItem.stableKey = 10000u + static_cast<uint64_t>(itemIndex);
    char buf[64]{};
    const int n1 = snprintf(buf, sizeof(buf), "Item #%u (g%u)", static_cast<unsigned>(itemIndex),
                            static_cast<unsigned>(p->generation));
    outItem.primaryText.Assign(StringView(buf, static_cast<size_t>(n1)));
    const int n2 = snprintf(buf, sizeof(buf), "Tier %u", static_cast<unsigned>(itemIndex % 5u));
    outItem.secondaryText.Assign(StringView(buf, static_cast<size_t>(n2)));
    outItem.badgeValue = static_cast<int32_t>((itemIndex % 99u) + p->badgeOffset);
    outItem.enabled = true;
    return true;
}

// ---- WSTACK-18: Theme Token Registry & Transactional Theme Switching + Rollback ----
inline uint64_t RunSuite18() noexcept {
    const char* kSuite = "WSTACK-18";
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
        CHECK(kSuite, ui.Initialize(uiCfg).IsOk());
        RegisterBaseVirtualFiles(kSuite, ui);

        static const char* kThemeDarkRcss =
            "body { font-family: NovaCJK; font-size: 20px; width: 1280px; height: 720px; position: absolute; left: 0px; top: 0px; }\n"
            ".themed-panel { position: absolute; left: 60px; top: 80px; width: 360px; height: 280px; background-color: #161b26; padding: 12px; }\n"
            "button { display: block; width: 180px; height: 48px; margin-top: 8px; background-color: #2b5b84; color: #ffffff; }\n"
            ".title { display: block; height: 28px; color: #e2e8f0; }\n";

        static const char* kThemeLightRcss =
            "body { font-family: NovaCJK; font-size: 22px; width: 1280px; height: 720px; position: absolute; left: 0px; top: 0px; }\n"
            ".themed-panel { position: absolute; left: 60px; top: 80px; width: 420px; height: 320px; background-color: #f4f6f9; padding: 18px; }\n"
            "button { display: block; width: 200px; height: 52px; margin-top: 12px; background-color: #1976d2; color: #ffffff; }\n"
            ".title { display: block; height: 32px; color: #111827; }\n";

        static const char* kThemeCollapseRcss =
            "body { font-family: NovaCJK; font-size: 20px; width: 1280px; height: 720px; position: absolute; left: 0px; top: 0px; }\n"
            ".themed-panel { position: absolute; left: 60px; top: 80px; width: 360px; height: 280px; }\n"
            "button { display: none; }\n";

        static const char* kThemedWinRml =
            "<rml><head><link type=\"text/rcss\" href=\"theme_dark.rcss\"/></head>"
            "<body><div id=\"panel_box\" class=\"themed-panel\" data-model=\"theme\" "
            "data-theme-bg=\"color.panel.bg\" data-theme-padding=\"spacing.panel\">"
            "<div id=\"panel_title\" class=\"title\" data-theme-color=\"color.text.primary\" "
            "data-theme-font-scale=\"font.scale.title\" data-base-font-px=\"20\">Themed Panel {{ color_panel_bg }}</div>"
            "<button id=\"btn_apply\" data-theme-margin-top=\"spacing.gap\">Apply</button>"
            "</div></body></rml>";

        CHECK(kSuite, ui.SetMemoryFile(StringView("theme_dark.rcss"), StringView(kThemeDarkRcss)).IsOk());
        CHECK(kSuite, ui.SetMemoryFile(StringView("theme_light.rcss"), StringView(kThemeLightRcss)).IsOk());
        CHECK(kSuite, ui.SetMemoryFile(StringView("theme_collapse.rcss"), StringView(kThemeCollapseRcss)).IsOk());
        CHECK(kSuite, ui.SetMemoryFile(StringView("themed_win.rml"), StringView(kThemedWinRml)).IsOk());

        const UiContextHandle ctx = ui.CreateContext(StringView("ws18_theme_ctx"), 1280, 720, 1.0f).Value();

        ThemeInvalidationProbe probe{};
        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = alloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        sCfg.callbacks.userData = &probe;
        sCfg.callbacks.onExternalTextureInvalidated = &OnThemeInvalidated;
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        // Bind a "theme" dynamic DataModel to verify transactional token propagation.
        CHECK(kSuite, stack.SetModelText(StringView("theme"), StringView("color_panel_bg"), StringView("#000000ff")).IsOk());
        CHECK(kSuite, stack.SetModelFloat32(StringView("theme"), StringView("spacing_panel"), 8.0f).IsOk());
        CHECK(kSuite, stack.SetModelFloat32(StringView("theme"), StringView("font_scale_title"), 1.0f).IsOk());

        // Negative validation tests on RegisterTheme.
        {
            UiThemeToken badName[1] = {UiThemeToken::MakeColor(StringView("bad name!"), 1u, 2u, 3u)};
            UiThemeDescriptor badDesc{};
            badDesc.themeId = StringView("bad_theme");
            badDesc.tokens = Span<const UiThemeToken>(badName, 1u);
            CHECK(kSuite, stack.RegisterTheme(badDesc).Code() == ErrorCode::InvalidArgument);

            UiThemeToken badScale[1] = {UiThemeToken::MakeFontScale(StringView("font.scale"), 0.0f)};
            badDesc.tokens = Span<const UiThemeToken>(badScale, 1u);
            CHECK(kSuite, stack.RegisterTheme(badDesc).Code() == ErrorCode::InvalidArgument);

            UiThemeToken dupToks[2] = {
                UiThemeToken::MakeSpacing(StringView("spacing.md"), 8.0f),
                UiThemeToken::MakeSpacing(StringView("spacing.md"), 12.0f),
            };
            badDesc.tokens = Span<const UiThemeToken>(dupToks, 2u);
            CHECK(kSuite, stack.RegisterTheme(badDesc).Code() == ErrorCode::DuplicateKey);
        }

        // Register valid themes: dark_rpg, high_contrast, plus negative themes for rollback testing.
        const UiThemeToken darkTokens[4] = {
            UiThemeToken::MakeColor(StringView("color.panel.bg"), 0x16u, 0x1Bu, 0x26u, 0xFFu),
            UiThemeToken::MakeColor(StringView("color.text.primary"), 0xE2u, 0xE8u, 0xF0u, 0xFFu),
            UiThemeToken::MakeSpacing(StringView("spacing.panel"), 12.0f),
            UiThemeToken::MakeSpacing(StringView("spacing.gap"), 8.0f),
        };
        UiThemeToken darkTokensFull[5] = {
            darkTokens[0], darkTokens[1], darkTokens[2], darkTokens[3],
            UiThemeToken::MakeFontScale(StringView("font.scale.title"), 1.0f),
        };
        UiThemeDescriptor darkDesc{};
        darkDesc.themeId = StringView("dark_rpg");
        darkDesc.tokens = Span<const UiThemeToken>(darkTokensFull, 5u);
        darkDesc.stylesheetPathOrContent = StringView("theme_dark.rcss");
        darkDesc.applyStylesheet = true;
        CHECK(kSuite, stack.RegisterTheme(darkDesc).IsOk());
        CHECK(kSuite, stack.RegisterTheme(darkDesc).Code() == ErrorCode::AlreadyExists);

        UiThemeToken lightTokens[5] = {
            UiThemeToken::MakeColor(StringView("color.panel.bg"), 0xF4u, 0xF6u, 0xF9u, 0xFFu),
            UiThemeToken::MakeColor(StringView("color.text.primary"), 0x11u, 0x18u, 0x27u, 0xFFu),
            UiThemeToken::MakeSpacing(StringView("spacing.panel"), 24.0f),
            UiThemeToken::MakeSpacing(StringView("spacing.gap"), 14.0f),
            UiThemeToken::MakeFontScale(StringView("font.scale.title"), 1.5f),
        };
        UiThemeDescriptor lightDesc{};
        lightDesc.themeId = StringView("high_contrast");
        lightDesc.tokens = Span<const UiThemeToken>(lightTokens, 5u);
        lightDesc.stylesheetPathOrContent = StringView("theme_light.rcss");
        lightDesc.applyStylesheet = true;
        CHECK(kSuite, stack.RegisterTheme(lightDesc).IsOk());

        UiThemeDescriptor brokenCssDesc{};
        brokenCssDesc.themeId = StringView("broken_css");
        brokenCssDesc.tokens = Span<const UiThemeToken>(lightTokens, 5u);
        brokenCssDesc.stylesheetPathOrContent = StringView("broken.rcss");
        brokenCssDesc.applyStylesheet = true;
        CHECK(kSuite, stack.RegisterTheme(brokenCssDesc).IsOk());

        UiThemeToken incompleteTokens[2] = {
            UiThemeToken::MakeColor(StringView("color.panel.bg"), 0x10u, 0x10u, 0x10u, 0xFFu),
            UiThemeToken::MakeSpacing(StringView("spacing.panel"), 10.0f),
        };
        UiThemeDescriptor missingTokenDesc{};
        missingTokenDesc.themeId = StringView("missing_tokens");
        missingTokenDesc.tokens = Span<const UiThemeToken>(incompleteTokens, 2u);
        CHECK(kSuite, stack.RegisterTheme(missingTokenDesc).IsOk());

        UiThemeDescriptor collapseDesc{};
        collapseDesc.themeId = StringView("collapsed_layout");
        collapseDesc.tokens = Span<const UiThemeToken>(lightTokens, 5u);
        collapseDesc.stylesheetPathOrContent = StringView("theme_collapse.rcss");
        collapseDesc.applyStylesheet = true;
        collapseDesc.verifyCriticalHitTargets = true;
        CHECK(kSuite, stack.RegisterTheme(collapseDesc).IsOk());

        // Push themed window with required interactive hit target #btn_apply.
        StringView reqHits[1] = {StringView("btn_apply")};
        UiWindowDesc winDesc{};
        winDesc.windowId = StringView("themed_win");
        winDesc.mode = UiWindowMode::Overlay;
        winDesc.rmlPath = StringView("themed_win.rml");
        winDesc.defaultFocusElementId = StringView("btn_apply");
        winDesc.requiredHitElementIds = Span<const StringView>(reqHits, 1u);
        CHECK(kSuite, stack.PushWindow(winDesc).IsOk());
        CHECK(kSuite, stack.Update(0.016).IsOk());

        // 1. Transactional switch to dark_rpg (Prepare -> Commit).
        const uint64_t layoutBeforeDark = ui.GetContextStats(ctx).layoutVersion;
        CHECK(kSuite, stack.PrepareThemeSwitch(StringView("dark_rpg")).IsOk());
        CHECK(kSuite, stack.GetThemeState().hasPendingSwitch);
        CHECK(kSuite, stack.GetThemeState().pendingThemeId.Equals(StringView("dark_rpg")));
        // Active theme is NOT switched until Commit!
        CHECK(kSuite, stack.GetThemeState().activeThemeId.IsEmpty());
        // Cannot unregister staged theme.
        CHECK(kSuite, stack.UnregisterTheme(StringView("dark_rpg")).Code() == ErrorCode::InvalidState);

        CHECK(kSuite, stack.CommitThemeSwitch().IsOk());
        const UiThemeState stDark = stack.GetThemeState();
        CHECK(kSuite, stDark.activeThemeId.Equals(StringView("dark_rpg")));
        CHECK(kSuite, stDark.themeGeneration == 1u && !stDark.hasPendingSwitch && stDark.activeTokenCount == 5u);
        CHECK(kSuite, ui.GetContextStats(ctx).layoutVersion > layoutBeforeDark);
        CHECK(kSuite, probe.themeChangedCount == 1u);
        const UiThemeColor expectedDarkBg{0x16u, 0x1Bu, 0x26u, 0xFFu};
        CHECK(kSuite, stack.GetThemeColor(StringView("color.panel.bg")).Value() == expectedDarkBg);
        CHECK(kSuite, fabsf(stack.GetThemeSpacing(StringView("spacing.panel")).Value() - 12.0f) < 0.01f);
        CHECK(kSuite, fabsf(stack.GetThemeFontScale(StringView("font.scale.title")).Value() - 1.0f) < 0.01f);
        CHECK(kSuite, stack.GetThemeColor(StringView("spacing.panel")).Code() == ErrorCode::InvalidArgument);
        CHECK(kSuite, stack.UnregisterTheme(StringView("dark_rpg")).Code() == ErrorCode::InvalidState);

        // Verify DataModel "theme" synced.
        UiFixedText<256> modelBg{};
        float modelSpacing = 0.0f;
        CHECK(kSuite, stack.GetModelText(StringView("theme"), StringView("color_panel_bg"), modelBg).IsOk());
        CHECK(kSuite, modelBg.Equals(StringView("#161b26ff")));
        CHECK(kSuite, stack.GetModelFloat32(StringView("theme"), StringView("spacing_panel"), modelSpacing).IsOk());
        CHECK(kSuite, fabsf(modelSpacing - 12.0f) < 0.01f);

        const UiRectI panelRectDark = stack.GetWindowElementRect(StringView("themed_win"), StringView("panel_box")).Value();
        const UiRectI btnRectDark = stack.GetWindowElementRect(StringView("themed_win"), StringView("btn_apply")).Value();
        CHECK(kSuite, !panelRectDark.IsEmpty() && !btnRectDark.IsEmpty());

        // 2. Failure & Rollback isolation: broken RCSS, missing tokens, collapsed hit-target layout.
        CHECK(kSuite, stack.SwitchTheme(StringView("unknown_theme")).Code() == ErrorCode::NotFound);
        CHECK(kSuite, stack.SwitchTheme(StringView("broken_css")).Code() == ErrorCode::CompileFailed);
        CHECK(kSuite, stack.SwitchTheme(StringView("missing_tokens")).Code() == ErrorCode::NotFound);
        CHECK(kSuite, stack.SwitchTheme(StringView("collapsed_layout")).Code() == ErrorCode::IncompatibleContent);

        // Prior theme dark_rpg, layout, focus, and live doc count MUST remain 100% intact!
        CHECK(kSuite, stack.GetThemeState().activeThemeId.Equals(StringView("dark_rpg")));
        CHECK(kSuite, stack.GetThemeState().themeGeneration == 1u);
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 1u);
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_apply"));
        CHECK(kSuite, stack.GetStats().themeSwitchFailures == 4u);
        CHECK(kSuite, stack.GetStats().themeRollbacks == 4u);

        // 3. Explicit Prepare -> Rollback keeps dark_rpg intact.
        CHECK(kSuite, stack.PrepareThemeSwitch(StringView("high_contrast")).IsOk());
        CHECK(kSuite, stack.GetThemeState().hasPendingSwitch);
        stack.RollbackThemeSwitch();
        CHECK(kSuite, !stack.GetThemeState().hasPendingSwitch);
        CHECK(kSuite, stack.GetThemeState().activeThemeId.Equals(StringView("dark_rpg")));
        CHECK(kSuite, stack.GetStats().themeRollbacks == 5u);

        // 4. Mid-prepare invalidation (focus lost) rejects stale Commit with StaleLease!
        CHECK(kSuite, stack.PrepareThemeSwitch(StringView("high_contrast")).IsOk());
        stack.OnWindowFocusLost();
        CHECK(kSuite, stack.GetThemeState().pendingInvalidated);
        CHECK(kSuite, stack.CommitThemeSwitch().Code() == ErrorCode::StaleLease);
        CHECK(kSuite, stack.GetThemeState().activeThemeId.Equals(StringView("dark_rpg")));
        stack.RollbackThemeSwitch();

        // 5. Commit high_contrast succeeds, invalidates layout (width grows 360 -> 420), preserves focus!
        const uint64_t layoutBeforeLight = ui.GetContextStats(ctx).layoutVersion;
        CHECK(kSuite, stack.SwitchTheme(StringView("high_contrast")).IsOk());
        CHECK(kSuite, stack.GetThemeState().activeThemeId.Equals(StringView("high_contrast")));
        CHECK(kSuite, stack.GetThemeState().themeGeneration == 2u);
        CHECK(kSuite, ui.GetContextStats(ctx).layoutVersion > layoutBeforeLight);
        CHECK(kSuite, probe.themeChangedCount == 2u);
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_apply"));
        const UiRectI panelRectLight = stack.GetWindowElementRect(StringView("themed_win"), StringView("panel_box")).Value();
        CHECK(kSuite, panelRectLight.width > panelRectDark.width);
        CHECK(kSuite, stack.GetModelText(StringView("theme"), StringView("color_panel_bg"), modelBg).IsOk());
        CHECK(kSuite, modelBg.Equals(StringView("#f4f6f9ff")));

        // Unregister unused theme succeeds cleanly.
        CHECK(kSuite, stack.UnregisterTheme(StringView("broken_css")).IsOk());
        CHECK(kSuite, !stack.HasTheme(StringView("broken_css")));

        fp = FoldU64(fp, stack.GetThemeState().themeGeneration);
        fp = FoldU64(fp, stack.GetStats().themeSwitchSuccesses);
        fp = FoldU64(fp, stack.GetStats().themeSwitchFailures);
        fp = FoldU64(fp, stack.GetStats().themeRollbacks);
        fp = FoldU64(fp, static_cast<uint64_t>(panelRectLight.width));

        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s theme_tx_commit=1 rollback_preserves_prior=1 stale_commit_rejected=1 fp=%016" PRIx64 "\n",
               kSuite, fp);
    }
    return fp;
}

// ---- WSTACK-19: Virtualized List / Recycled Viewport-Window Data-Model Controller ----
inline uint64_t RunSuite19() noexcept {
    const char* kSuite = "WSTACK-19";
    const uint64_t failBefore = g_failures;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap{};
    HeapAllocator listHeap{};
    {
        const AllocatorContext alloc = MakeAllocatorContext(heap);
        const AllocatorContext listAlloc = MakeAllocatorContext(listHeap);
        RhiFixture fx;
        CHECK(kSuite, fx.Init(alloc));

        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.allocator = alloc;
        uiCfg.device = fx.device.Get();
        uiCfg.graphics2D = &fx.g2d;
        CHECK(kSuite, ui.Initialize(uiCfg).IsOk());

        const UiContextHandle ctx = ui.CreateContext(StringView("ws19_vlist_ctx"), 800, 600, 1.0f).Value();

        UiVirtualizedListController vlist;
        // Negative config validation.
        {
            UiVirtualListConfig bad{};
            bad.allocator = listAlloc;
            bad.viewportHeightPx = 0.0f;
            bad.itemStridePx = 40.0f;
            CHECK(kSuite, vlist.Initialize(bad).Code() == ErrorCode::InvalidArgument);
            bad.viewportHeightPx = 200.0f;
            bad.itemStridePx = -5.0f;
            CHECK(kSuite, vlist.Initialize(bad).Code() == ErrorCode::InvalidArgument);
            bad.itemStridePx = 40.0f;
            bad.overscanRows = 99u;
            CHECK(kSuite, vlist.Initialize(bad).Code() == ErrorCode::OutOfCapacity);
        }

        // 2,500-item inventory list bound to a strict 16-slot recycled pool!
        UiVirtualListConfig cfg{};
        cfg.allocator = listAlloc;
        cfg.viewportHeightPx = 200.0f;
        cfg.itemStridePx = 40.0f;
        cfg.overscanRows = 2u;
        cfg.maxPoolRows = 16u;
        cfg.totalItemCount = 2500u;
        CHECK(kSuite, vlist.Initialize(cfg).IsOk());
        CHECK(kSuite, vlist.IsInitialized());

        MockInventoryProvider provider{};
        UiVirtualListModelBindingConfig bindCfg{};
        bindCfg.uiSystem = &ui;
        bindCfg.context = ctx;
        bindCfg.modelName = StringView("inv_vlist");
        bindCfg.itemProvider = &ProvideInventoryItem;
        bindCfg.itemProviderUserData = &provider;
        CHECK(kSuite, vlist.BindToDataModel(bindCfg).IsOk());
        CHECK(kSuite, vlist.IsBoundToDataModel());
        // Duplicate bind rejected cleanly.
        CHECK(kSuite, vlist.BindToDataModel(bindCfg).Code() == ErrorCode::AlreadyExists);

        // Build bounded RML template with ONLY 16 recycled slot divs for 2,500 logical items!
        String listRml(alloc);
        CHECK(kSuite, listRml.TryAssign(StringView(
            "<rml><head><style>"
            "body { font-family: NovaCJK; font-size: 16px; width: 800px; height: 600px; }"
            ".viewport { position: relative; width: 400px; height: 200px; overflow: hidden; }"
            ".row { display: block; width: 380px; height: 40px; }"
            "</style></head><body data-model=\"inv_vlist\">"
            "<div id=\"vlist_meta\">{{ total_count }}:{{ render_start }}..{{ render_end }}</div>"
            "<div id=\"vlist_vp\" class=\"viewport\">")));
        for (uint32_t s = 0u; s < 16u; ++s) {
            char rowBuf[192]{};
            const int n = snprintf(rowBuf, sizeof(rowBuf),
                                   "<div id=\"vrow_%u\" class=\"row\" data-if=\"slot_%u_active\">{{ slot_%u_text }}</div>",
                                   static_cast<unsigned>(s), static_cast<unsigned>(s), static_cast<unsigned>(s));
            CHECK(kSuite, listRml.TryAppend(StringView(rowBuf, static_cast<size_t>(n))));
        }
        CHECK(kSuite, listRml.TryAppend(StringView("</div></body></rml>")));

        const Result<UiDocumentHandle> docRes =
            ui.LoadDocumentFromMemory(ctx, listRml.View(), StringView("inv_vlist.rml"));
        CHECK(kSuite, docRes.IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());

        // Initial range at top: visible [0, 5), overscan +2 -> render [0, 7), activeSlotCount == 7 <= 16.
        UiVirtualListRange rg = vlist.GetRange();
        CHECK(kSuite, rg.totalItemCount == 2500u && rg.visibleStart == 0u && rg.visibleEnd == 5u);
        CHECK(kSuite, rg.renderStart == 0u && rg.renderEnd == 7u && rg.activeSlotCount == 7u);
        CHECK(kSuite, fabsf(rg.totalHeightPx - 100000.0f) < 0.01f);
        CHECK(kSuite, fabsf(rg.maxScrollOffsetPx - 99800.0f) < 0.01f);
        CHECK(kSuite, fabsf(rg.topSpacerPx - 0.0f) < 0.01f);
        CHECK(kSuite, fabsf(rg.bottomSpacerPx - (2493.0f * 40.0f)) < 0.1f);

        // Verify DOM node count stays strictly bounded (only 7 active rows materialized, never 2,500!).
        UiDomSnapshot domSnap{};
        CHECK(kSuite, ui.CaptureDomSnapshot(ctx, docRes.Value(), alloc, domSnap).IsOk());
        CHECK(kSuite, domSnap.nodes.Size() < 32u);
        const UiDomNodeSnapshot* metaNode = domSnap.FindById(StringView("vlist_meta"));
        CHECK(kSuite, metaNode != nullptr && metaNode->text.Equals(StringView("2500:0..7")));
        const UiDomNodeSnapshot* row0 = domSnap.FindById(StringView("vrow_0"));
        CHECK(kSuite, row0 != nullptr && row0->text.Equals(StringView("Item #0 (g1)")));

        // Redundant SyncDataModel when nothing changed performs ZERO field writes!
        const Result<uint32_t> noopSync = vlist.SyncDataModel();
        CHECK(kSuite, noopSync.IsOk() && noopSync.Value() == 0u);

        // Scroll clamping & non-finite rejection.
        CHECK(kSuite, vlist.SetScrollOffset(-250.0f).IsOk());
        CHECK(kSuite, fabsf(vlist.GetRange().scrollOffsetPx - 0.0f) < 0.01f);
        CHECK(kSuite, vlist.SetScrollOffset(9999999.0f).IsOk());
        rg = vlist.GetRange();
        CHECK(kSuite, fabsf(rg.scrollOffsetPx - 99800.0f) < 0.01f);
        CHECK(kSuite, rg.visibleStart == 2495u && rg.visibleEnd == 2500u);
        CHECK(kSuite, rg.renderStart == 2493u && rg.renderEnd == 2500u && rg.activeSlotCount == 7u);
        CHECK(kSuite, fabsf(rg.bottomSpacerPx - 0.0f) < 0.01f);
        CHECK(kSuite, vlist.SetScrollOffset(NAN).Code() == ErrorCode::InvalidArgument);
        CHECK(kSuite, vlist.ScrollBy(INFINITY).Code() == ErrorCode::InvalidArgument);

        // Scroll to middle (row 100 -> y=4000), verify overscan [98, 107) and stable slot recycling!
        CHECK(kSuite, vlist.SetScrollOffset(4000.0f).IsOk());
        rg = vlist.GetRange();
        CHECK(kSuite, rg.visibleStart == 100u && rg.visibleEnd == 105u);
        CHECK(kSuite, rg.renderStart == 98u && rg.renderEnd == 107u && rg.activeSlotCount == 9u);
        CHECK(kSuite, vlist.FindBindingForItem(98u) != nullptr && vlist.FindBindingForItem(98u)->isOverscan);
        CHECK(kSuite, vlist.FindBindingForItem(100u) != nullptr && !vlist.FindBindingForItem(100u)->isOverscan);
        CHECK(kSuite, vlist.FindBindingForItem(50u) == nullptr);
        CHECK(kSuite, vlist.SyncDataModel().IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());

        // Scrolling by 1 row (+40px) preserves 8 existing pool slots and recycles ONLY 1 slot!
        const uint64_t allocsBeforeHotScroll = listHeap.TotalAllocationCount();
        const uint64_t preservedBefore = vlist.GetStats().slotPreservedHits;
        const uint64_t recyclesBefore = vlist.GetStats().slotRecycles;
        const uint32_t slot100Before = vlist.FindBindingForItem(100u)->poolSlot;

        CHECK(kSuite, vlist.ScrollBy(40.0f).IsOk());
        CHECK(kSuite, vlist.GetStats().slotPreservedHits == preservedBefore + 8u);
        CHECK(kSuite, vlist.GetStats().slotRecycles == recyclesBefore + 1u);
        CHECK(kSuite, vlist.FindBindingForItem(100u)->poolSlot == slot100Before);
        CHECK(kSuite, vlist.FindBindingForItem(107u) != nullptr);
        CHECK(kSuite, vlist.FindBindingForItem(98u) == nullptr);

        // Hot-loop 200 scroll + sync ticks: ZERO heap allocations in listHeap!
        for (uint32_t step = 0u; step < 200u; ++step) {
            CHECK(kSuite, vlist.ScrollBy(20.0f).IsOk());
            CHECK(kSuite, vlist.SyncDataModel().IsOk());
        }
        CHECK(kSuite, listHeap.TotalAllocationCount() == allocsBeforeHotScroll);
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, ui.CaptureDomSnapshot(ctx, docRes.Value(), alloc, domSnap).IsOk());
        CHECK(kSuite, domSnap.nodes.Size() < 32u);

        // Selection preservation across dynamic insert & remove!
        CHECK(kSuite, vlist.SelectIndex(120, 10120u).IsOk());
        CHECK(kSuite, vlist.GetRange().selectedItemIndex == 120 && vlist.GetRange().selectedItemKey == 10120u);
        CHECK(kSuite, vlist.NotifyItemsInserted(50u, 10u).IsOk());
        CHECK(kSuite, vlist.GetRange().totalItemCount == 2510u && vlist.GetRange().selectedItemIndex == 130 &&
                          vlist.GetRange().selectedItemKey == 10120u);
        CHECK(kSuite, vlist.NotifyItemsRemoved(20u, 5u).IsOk());
        CHECK(kSuite, vlist.GetRange().totalItemCount == 2505u && vlist.GetRange().selectedItemIndex == 125 &&
                          vlist.GetRange().selectedItemKey == 10120u);
        // Removing range containing selected item clears selection cleanly.
        CHECK(kSuite, vlist.NotifyItemsRemoved(124u, 3u).IsOk());
        CHECK(kSuite, vlist.GetRange().totalItemCount == 2502u && vlist.GetRange().selectedItemIndex == -1 &&
                          vlist.GetRange().selectedItemKey == 0u);

        // ScrollToIndex alignment checks.
        CHECK(kSuite, vlist.ScrollToIndex(500u, UiVirtualListScrollAlign::Top).IsOk());
        CHECK(kSuite, fabsf(vlist.GetRange().scrollOffsetPx - (500.0f * 40.0f)) < 0.01f);
        CHECK(kSuite, vlist.ScrollToIndex(500u, UiVirtualListScrollAlign::Center).IsOk());
        CHECK(kSuite, fabsf(vlist.GetRange().scrollOffsetPx - (500.0f * 40.0f - 80.0f)) < 0.01f);
        CHECK(kSuite, vlist.ScrollToIndex(500u, UiVirtualListScrollAlign::Bottom).IsOk());
        CHECK(kSuite, fabsf(vlist.GetRange().scrollOffsetPx - (501.0f * 40.0f - 200.0f)) < 0.01f);

        // Viewport resize & stride change triggering pool-cap truncation cleanly (zero OOB / zero realloc!).
        CHECK(kSuite, vlist.SetViewportHeight(1000.0f).IsOk());
        CHECK(kSuite, vlist.GetRange().truncatedByPoolCap && vlist.GetRange().activeSlotCount == 16u);
        CHECK(kSuite, vlist.SetViewportHeight(200.0f).IsOk());
        CHECK(kSuite, vlist.SetItemStride(50.0f).IsOk());
        CHECK(kSuite, fabsf(vlist.GetRange().itemStridePx - 50.0f) < 0.01f);

        // Dynamic item count shrink below viewport & to zero!
        CHECK(kSuite, vlist.SetTotalItemCount(3u).IsOk());
        CHECK(kSuite, fabsf(vlist.GetRange().scrollOffsetPx - 0.0f) < 0.01f && vlist.GetRange().activeSlotCount == 3u);
        CHECK(kSuite, vlist.SetTotalItemCount(0u).IsOk());
        CHECK(kSuite, vlist.GetRange().activeSlotCount == 0u && fabsf(vlist.GetRange().totalHeightPx - 0.0f) < 0.01f);
        CHECK(kSuite, vlist.SyncDataModel().IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());

        const UiVirtualListStats st = vlist.GetStats();
        CHECK(kSuite, st.poolCapacity == 16u && st.peakActiveSlots <= 16u);
        fp = FoldU64(fp, st.poolCapacity);
        fp = FoldU64(fp, st.peakActiveSlots);
        fp = FoldU64(fp, st.slotRecycles);
        fp = FoldU64(fp, st.slotPreservedHits);
        fp = FoldU64(fp, st.itemCountChanges);

        vlist.Shutdown();
        CHECK(kSuite, ui.CloseDocument(ctx, docRes.Value()).IsOk());
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, listHeap);
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s bounded_pool_2500=1 zero_alloc_scroll=1 selection_preserved=1 fp=%016" PRIx64 "\n", kSuite, fp);
    }
    return fp;
}

// ---- WSTACK-20: Reusable Game UI Helpers (Toast Queue, Tabbed Panel Focus Restore, Confirm Guard) ----
inline uint64_t RunSuite20() noexcept {
    const char* kSuite = "WSTACK-20";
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
        CHECK(kSuite, ui.Initialize(uiCfg).IsOk());
        RegisterBaseVirtualFiles(kSuite, ui);

        static const char* kTabbedInvRml =
            "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
            "<body><div class=\"inv-panel\" style=\"display: flex; flex-direction: column;\">"
            "<div style=\"display: flex; flex-direction: row;\">"
            "<button id=\"tab_weapons\">Weapons</button>"
            "<button id=\"tab_consumables\">Consumables</button>"
            "<button id=\"tab_quests\">Quests</button>"
            "</div>"
            "<div id=\"panel_weapons\" style=\"display: flex; flex-direction: column;\">"
            "<button id=\"btn_sword\">Iron Sword</button>"
            "<button id=\"btn_axe\">Battle Axe</button>"
            "</div>"
            "<div id=\"panel_consumables\" style=\"display: flex; flex-direction: column;\">"
            "<button id=\"btn_hp_pot\">HP Potion</button>"
            "<button id=\"btn_mp_pot\">MP Potion</button>"
            "</div>"
            "<div id=\"panel_quests\" style=\"display: flex; flex-direction: column;\">"
            "<button id=\"btn_quest_1\">Main Quest</button>"
            "</div>"
            "</div></body></rml>";
        CHECK(kSuite, ui.SetMemoryFile(StringView("tabbed_inv.rml"), StringView(kTabbedInvRml)).IsOk());

        const UiContextHandle ctx = ui.CreateContext(StringView("ws20_comp_ctx"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);

        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = alloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        // ==== Part A: Toast / Banner Queue Policy ====
        UiToastConfig toastCfg{};
        toastCfg.maxVisible = 2u;
        toastCfg.maxQueued = 3u;
        toastCfg.overflowPolicy = UiToastQueuePolicy::DropOldestLowestPriority;
        toastCfg.pauseTimersDuringModal = true;
        CHECK(kSuite, stack.ConfigureToastQueue(toastCfg).IsOk());

        UiToastDesc t1{};
        t1.title = StringView("Loot");
        t1.message = StringView("+50 Gold");
        t1.dedupeKey = StringView("loot_gold");
        t1.priority = UiToastPriority::Normal;
        t1.durationSeconds = 2.0f;
        const Result<uint64_t> id1 = stack.EnqueueToast(t1);
        CHECK(kSuite, id1.IsOk() && id1.Value() != 0u);

        // Coalesce duplicate key without consuming a new slot.
        t1.message = StringView("+100 Gold");
        const Result<uint64_t> id1Dup = stack.EnqueueToast(t1);
        CHECK(kSuite, id1Dup.IsOk() && id1Dup.Value() == id1.Value());

        UiToastDesc t2{};
        t2.title = StringView("Quest");
        t2.message = StringView("Updated");
        t2.priority = UiToastPriority::Normal;
        t2.durationSeconds = 3.0f;
        const Result<uint64_t> id2 = stack.EnqueueToast(t2);
        CHECK(kSuite, id2.IsOk());

        // Fill queue with Low, Normal, High -> sorted priority DESC!
        UiToastDesc tLow{};
        tLow.title = StringView("Tip");
        tLow.message = StringView("Press B for bag");
        tLow.priority = UiToastPriority::Low;
        tLow.durationSeconds = 2.0f;
        CHECK(kSuite, stack.EnqueueToast(tLow).IsOk());

        UiToastDesc tNorm{};
        tNorm.title = StringView("Friend");
        tNorm.message = StringView("Alice online");
        tNorm.priority = UiToastPriority::Normal;
        tNorm.durationSeconds = 2.0f;
        CHECK(kSuite, stack.EnqueueToast(tNorm).IsOk());

        UiToastDesc tHigh{};
        tHigh.title = StringView("Warning");
        tHigh.message = StringView("Low HP");
        tHigh.priority = UiToastPriority::High;
        tHigh.durationSeconds = 2.0f;
        const Result<uint64_t> idHigh = stack.EnqueueToast(tHigh);
        CHECK(kSuite, idHigh.IsOk());

        // Overflow eviction: High evicts Low; another Low is rejected because queue has only Normal/High!
        UiToastDesc tHigh2 = tHigh;
        tHigh2.message = StringView("Boss incoming");
        CHECK(kSuite, stack.EnqueueToast(tHigh2).IsOk());
        CHECK(kSuite, stack.GetToastStats().droppedCount == 1u);
        CHECK(kSuite, stack.EnqueueToast(tLow).Code() == ErrorCode::OutOfCapacity);

        // Critical toast preempts oldest lower-priority visible toast immediately!
        UiToastDesc tCrit{};
        tCrit.title = StringView("Server");
        tCrit.message = StringView("Restart in 60s");
        tCrit.priority = UiToastPriority::Critical;
        tCrit.durationSeconds = 5.0f;
        const Result<uint64_t> idCrit = stack.EnqueueToast(tCrit);
        CHECK(kSuite, idCrit.IsOk());

        FixedArray<UiToastEntry, 4> visToasts{};
        const size_t nVis = stack.GetVisibleToasts(Span<UiToastEntry>(visToasts.Data(), visToasts.Size()));
        CHECK(kSuite, nVis == 2u);
        CHECK(kSuite, visToasts[0].toastId == id2.Value() && visToasts[1].toastId == idCrit.Value());

        // Manual dismiss promotes highest-priority queued toast (idHigh)!
        CHECK(kSuite, stack.DismissToast(id2.Value()).IsOk());
        CHECK(kSuite, stack.GetVisibleToasts(Span<UiToastEntry>(visToasts.Data(), visToasts.Size())) == 2u);
        CHECK(kSuite, visToasts[1].toastId == idHigh.Value());

        // ==== Part B: Tabbed Panel State & Focus Restoration ====
        CHECK(kSuite, stack.PushWindow(MakeHudDesc()).IsOk());
        UiWindowDesc tabWin{};
        tabWin.windowId = StringView("tabbed_inv");
        tabWin.mode = UiWindowMode::Overlay;
        tabWin.rmlPath = StringView("tabbed_inv.rml");
        tabWin.defaultFocusElementId = StringView("btn_sword");
        CHECK(kSuite, stack.PushWindow(tabWin).IsOk());
        CHECK(kSuite, stack.Update(0.016).IsOk());

        UiTabDesc tabs[3]{};
        tabs[0] = {StringView("weapons"), StringView("tab_weapons"), StringView("panel_weapons"),
                   StringView("btn_sword"), true};
        tabs[1] = {StringView("consumables"), StringView("tab_consumables"), StringView("panel_consumables"),
                   StringView("btn_hp_pot"), true};
        tabs[2] = {StringView("quests"), StringView("tab_quests"), StringView("panel_quests"),
                   StringView("btn_quest_1"), true};

        UiTabGroupDesc grp{};
        grp.windowId = StringView("tabbed_inv");
        grp.groupId = StringView("inv_tabs");
        grp.tabs = Span<const UiTabDesc>(tabs, 3u);
        grp.initialTabIndex = 0u;
        grp.wrapNavigation = true;
        CHECK(kSuite, stack.RegisterTabGroup(grp).IsOk());
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_sword"));
        CHECK(kSuite, !stack.GetWindowElementRect(StringView("tabbed_inv"), StringView("panel_weapons")).Value().IsEmpty());
        CHECK(kSuite, stack.GetWindowElementRect(StringView("tabbed_inv"), StringView("panel_consumables")).Value().IsEmpty());

        // Focus btn_axe in Tab 0, switch to Tab 1 -> focus btn_mp_pot -> switch back to Tab 0 -> restores btn_axe!
        CHECK(kSuite, stack.FocusWindowElement(StringView("tabbed_inv"), StringView("btn_axe")).IsOk());
        CHECK(kSuite, stack.SelectTab(StringView("tabbed_inv"), StringView("inv_tabs"), 1u).IsOk());
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_hp_pot"));
        CHECK(kSuite, !stack.GetWindowElementRect(StringView("tabbed_inv"), StringView("panel_consumables")).Value().IsEmpty());
        CHECK(kSuite, stack.GetWindowElementRect(StringView("tabbed_inv"), StringView("panel_weapons")).Value().IsEmpty());
        CHECK(kSuite, stack.FocusWindowElement(StringView("tabbed_inv"), StringView("btn_mp_pot")).IsOk());

        CHECK(kSuite, stack.SelectTabById(StringView("tabbed_inv"), StringView("inv_tabs"), StringView("weapons")).IsOk());
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_axe"));

        // Remove saved focus element while on Tab 1 -> returning to Tab 0 safely falls back to default (btn_sword)!
        CHECK(kSuite, stack.SelectTab(StringView("tabbed_inv"), StringView("inv_tabs"), 1u).IsOk());
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_mp_pot"));
        CHECK(kSuite, stack.RemoveWindowElement(StringView("tabbed_inv"), StringView("btn_axe")).IsOk());
        CHECK(kSuite, stack.SelectTab(StringView("tabbed_inv"), StringView("inv_tabs"), 0u).IsOk());
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_sword"));

        // Disable Tab 1 -> CycleTab(+1) skips disabled Tab 1 and lands on Tab 2 ("quests"), then wraps to Tab 0!
        CHECK(kSuite, stack.SetTabEnabled(StringView("tabbed_inv"), StringView("inv_tabs"),
                                          StringView("consumables"), false).IsOk());
        const Result<uint32_t> cyc1 = stack.CycleTab(StringView("tabbed_inv"), StringView("inv_tabs"), 1);
        CHECK(kSuite, cyc1.IsOk() && cyc1.Value() == 2u);
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_quest_1"));
        const Result<uint32_t> cyc2 = stack.CycleTab(StringView("tabbed_inv"), StringView("inv_tabs"), 1);
        CHECK(kSuite, cyc2.IsOk() && cyc2.Value() == 0u);
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_sword"));

        // Cannot disable last remaining enabled tab.
        CHECK(kSuite, stack.SetTabEnabled(StringView("tabbed_inv"), StringView("inv_tabs"),
                                          StringView("quests"), false).IsOk());
        CHECK(kSuite, stack.SetTabEnabled(StringView("tabbed_inv"), StringView("inv_tabs"),
                                          StringView("weapons"), false).Code() == ErrorCode::InvalidState);

        // ==== Part C: Modal Confirm-Dialog Routing Guard ====
        // Negative: Overlay rejected; missing button rolls back pushed window cleanly.
        {
            UiConfirmDialogDesc badConf{};
            badConf.windowDesc = MakeConfirmDesc();
            badConf.windowDesc.mode = UiWindowMode::Overlay;
            badConf.confirmElementId = StringView("btn_confirm");
            badConf.cancelElementId = StringView("btn_cancel");
            CHECK(kSuite, stack.PushConfirmDialog(badConf).Code() == ErrorCode::InvalidArgument);

            badConf.windowDesc.mode = UiWindowMode::Modal;
            badConf.confirmElementId = StringView("missing_btn");
            const uint32_t depthBefore = stack.GetStackDepth();
            CHECK(kSuite, stack.PushConfirmDialog(badConf).Code() == ErrorCode::NotFound);
            CHECK(kSuite, stack.GetStackDepth() == depthBefore);
        }

        UiConfirmDialogDesc confDesc{};
        confDesc.windowDesc = MakeConfirmDesc(false, false);
        confDesc.confirmElementId = StringView("btn_confirm");
        confDesc.cancelElementId = StringView("btn_cancel");
        confDesc.requestTag = 777u;
        confDesc.confirmArmDelaySeconds = 0.5f;
        confDesc.allowCancelBeforeArmed = true;
        confDesc.allowBackToCancel = false;
        confDesc.allowBackdropToCancel = false;
        confDesc.autoCloseOnDecision = true;
        CHECK(kSuite, stack.PushConfirmDialog(confDesc).IsOk());
        CHECK(kSuite, !stack.IsConfirmDialogArmed(StringView("confirm_dialog")));

        // Verify toast timers pause while modal barrier is active!
        const uint64_t expiredBeforeModalTick = stack.GetToastStats().expiredCount;
        CHECK(kSuite, stack.Update(0.25).IsOk()); // 0.25s < 0.5s arm delay
        CHECK(kSuite, stack.GetToastStats().expiredCount == expiredBeforeModalTick);
        CHECK(kSuite, !stack.IsConfirmDialogArmed(StringView("confirm_dialog")));

        const UiRectI confBtnRect =
            stack.GetWindowElementRect(StringView("confirm_dialog"), StringView("btn_confirm")).Value();
        const UiRectI hudBtnRect = stack.GetWindowElementRect(StringView("hud"), StringView("btn_skill")).Value();

        // Premature click on Confirm MUST be blocked by routing guard (zero action events!).
        stack.SetDispatchContext(1u, 50u, 100u);
        stack.BeginStep(50u);
        const Result<UiInputRouteResult> prematureClick =
            stack.ProcessPointerClick(confBtnRect.CenterX(), confBtnRect.CenterY(), 1u);
        CHECK(kSuite, prematureClick.IsOk() && prematureClick.Value().consumed &&
                          prematureClick.Value().blockedByModal && !prematureClick.Value().triggeredClick);
        FixedArray<UiActionEvent, 8> drained{};
        CHECK(kSuite, ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size())) == 0u);
        CHECK(kSuite, stack.IsWindowAlive(StringView("confirm_dialog")));

        // Underlying HUD click, backdrop click, and Back action MUST ALL be blocked!
        const Result<UiInputRouteResult> hudBlocked =
            stack.ProcessPointerClick(hudBtnRect.CenterX(), hudBtnRect.CenterY(), 2u);
        CHECK(kSuite, hudBlocked.IsOk() && hudBlocked.Value().blockedByModal && !hudBlocked.Value().triggeredClick);
        const Result<UiBackActionResult> backBlocked = stack.ProcessBackAction(3u);
        CHECK(kSuite, backBlocked.IsOk() && backBlocked.Value().blockedByModal && !backBlocked.Value().closedWindow);
        CHECK(kSuite, stack.IsWindowAlive(StringView("confirm_dialog")));

        const Result<UiConfirmDialogResult> midRes = stack.GetConfirmDialogResult(StringView("confirm_dialog"));
        CHECK(kSuite, midRes.IsOk() && midRes.Value().outcome == UiConfirmOutcome::Pending &&
                          midRes.Value().guardBlockedPrematureConfirm && midRes.Value().blockedConfirmAttempts == 1u &&
                          midRes.Value().blockedRoutingAttempts >= 2u);

        // Advance past arm delay (0.25 + 0.30 = 0.55s >= 0.50s) -> Confirm now armed & auto-closes!
        CHECK(kSuite, stack.Update(0.30).IsOk());
        CHECK(kSuite, stack.IsConfirmDialogArmed(StringView("confirm_dialog")));
        stack.BeginStep(51u);
        const Result<UiInputRouteResult> armedClick =
            stack.ProcessPointerClick(confBtnRect.CenterX(), confBtnRect.CenterY(), 4u);
        CHECK(kSuite, armedClick.IsOk() && armedClick.Value().triggeredClick);
        CHECK(kSuite, ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size())) == 1u &&
                          drained[0].actionId == 104u);
        CHECK(kSuite, !stack.IsWindowAlive(StringView("confirm_dialog")));
        CHECK(kSuite, stack.GetLastConfirmDialogResult().outcome == UiConfirmOutcome::Confirmed &&
                          stack.GetLastConfirmDialogResult().requestTag == 777u);
        // Focus cleanly restored to underlying tabbed_inv!
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("tabbed_inv"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_sword"));

        // Now modal is gone -> toast timers resume and expire cleanly!
        CHECK(kSuite, stack.Update(6.0).IsOk());
        CHECK(kSuite, stack.GetToastStats().expiredCount > expiredBeforeModalTick);

        // Second confirm dialog: Cancel works immediately before arming & Back-to-cancel records DismissedByBack.
        confDesc.requestTag = 888u;
        confDesc.confirmArmDelaySeconds = 1.0f;
        confDesc.allowBackToCancel = true;
        CHECK(kSuite, stack.PushConfirmDialog(confDesc).IsOk());
        const Result<UiBackActionResult> backCancel = stack.ProcessBackAction(5u);
        CHECK(kSuite, backCancel.IsOk() && backCancel.Value().closedWindow);
        CHECK(kSuite, stack.GetLastConfirmDialogResult().outcome == UiConfirmOutcome::DismissedByBack &&
                          stack.GetLastConfirmDialogResult().requestTag == 888u);

        confDesc.requestTag = 999u;
        CHECK(kSuite, stack.PushConfirmDialog(confDesc).IsOk());
        const UiRectI cancelBtnRect =
            stack.GetWindowElementRect(StringView("confirm_dialog"), StringView("btn_cancel")).Value();
        stack.BeginStep(52u);
        const Result<UiInputRouteResult> cancelClick =
            stack.ProcessPointerClick(cancelBtnRect.CenterX(), cancelBtnRect.CenterY(), 6u);
        CHECK(kSuite, cancelClick.IsOk() && cancelClick.Value().triggeredClick);
        CHECK(kSuite, !stack.IsWindowAlive(StringView("confirm_dialog")));
        CHECK(kSuite, stack.GetLastConfirmDialogResult().outcome == UiConfirmOutcome::Canceled &&
                          stack.GetLastConfirmDialogResult().requestTag == 999u);

        // Closing tabbed_inv cleans up tab group automatically.
        CHECK(kSuite, stack.CloseWindow(StringView("tabbed_inv")).IsOk());
        CHECK(kSuite, stack.GetTabGroupState(StringView("tabbed_inv"), StringView("inv_tabs")).Code() ==
                          ErrorCode::NotFound);

        fp = FoldU64(fp, stack.GetToastStats().enqueuedCount);
        fp = FoldU64(fp, stack.GetToastStats().coalescedCount);
        fp = FoldU64(fp, stack.GetToastStats().droppedCount);
        fp = FoldU64(fp, stack.GetStats().tabSwitchCount);
        fp = FoldU64(fp, stack.GetStats().confirmGuardBlockedCount);

        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s toast_policy=1 tab_focus_restore=1 confirm_routing_guard=1 fp=%016" PRIx64 "\n", kSuite, fp);
    }
    return fp;
}

} // namespace nova_c15_components_tests
