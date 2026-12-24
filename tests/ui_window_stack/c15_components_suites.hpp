#pragma once

// C15/C16 Game UI Component Verification Suites (WSTACK-18..21):
// - WSTACK-18: Theme token registry & transactional theme switching (Prepare/Commit/Rollback,
//              layout invalidation, failure preservation, mid-prepare invalidation)
// - WSTACK-19: Virtualized list / recycled viewport-window DataModel controller
//              (2,500 items with bounded 16-slot pool, clamping, overscan, zero-alloc scroll,
//              insert/remove selection preservation, resize/stride, zero-leak)
// - WSTACK-20: Standard game UI component helpers in UiWindowStack
//              (toast/banner queue policy, tabbed panel state & focus restoration,
//              modal confirm-dialog routing guard)
// - WSTACK-21: Zero-STL safe rich-text inline span parser & RML sanitizer,
//              virtualized chat log ring buffer (1,000-msg eviction, sticky bottom/unread,
//              channel filter), and bounded input-history recall with draft preservation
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

        // Manual dismiss promotes highest-priority queued toast (idHigh); double-dismiss returns NotFound!
        CHECK(kSuite, stack.DismissToast(id2.Value()).IsOk());
        CHECK(kSuite, stack.DismissToast(id2.Value()).Code() == ErrorCode::NotFound);
        CHECK(kSuite, stack.DismissToast(UINT64_C(999999)).Code() == ErrorCode::NotFound);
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

        // Stacked dual Modal ConfirmDialogs + rapid open/close churn preserving tabbed panel focus!
        {
            (void)ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size()));
            const uint32_t baseDepth = stack.GetStackDepth();
            UiConfirmDialogDesc outerConf = confDesc;
            outerConf.windowDesc = MakeConfirmDesc(true, false);
            outerConf.windowDesc.windowId = StringView("confirm_outer");
            outerConf.requestTag = 1101u;
            outerConf.confirmArmDelaySeconds = 0.0f;

            UiConfirmDialogDesc innerConf = confDesc;
            innerConf.windowDesc = MakeConfirmDesc(true, false);
            innerConf.windowDesc.windowId = StringView("confirm_inner");
            innerConf.requestTag = 1102u;
            innerConf.confirmArmDelaySeconds = 0.0f;

            CHECK(kSuite, stack.PushConfirmDialog(outerConf).IsOk());
            CHECK(kSuite, stack.PushConfirmDialog(innerConf).IsOk());
            CHECK(kSuite, stack.GetStackDepth() == baseDepth + 2u);
            CHECK(kSuite, stack.GetFocusedWindowId() == StringView("confirm_inner"));
            CHECK(kSuite, stack.GetModalBarrierIndex() == static_cast<int32_t>(baseDepth + 1u));

            // Back closes inner confirm first and restores focus to outer confirm!
            const Result<UiBackActionResult> closeInner = stack.ProcessBackAction(60u);
            CHECK(kSuite, closeInner.IsOk() && closeInner.Value().closedWindow &&
                              !stack.IsWindowAlive(StringView("confirm_inner")));
            CHECK(kSuite, stack.GetLastConfirmDialogResult().outcome == UiConfirmOutcome::DismissedByBack &&
                              stack.GetLastConfirmDialogResult().requestTag == 1102u);
            CHECK(kSuite, stack.GetFocusedWindowId() == StringView("confirm_outer") &&
                              stack.GetFocusedElementId() == StringView("btn_confirm"));

            // Confirming outer dialog closes it and restores focus cleanly to tabbed_inv:#btn_sword!
            CHECK(kSuite, stack.Update(0.016).IsOk());
            const UiRectI outerConfBtn =
                stack.GetWindowElementRect(StringView("confirm_outer"), StringView("btn_confirm")).Value();
            stack.BeginStep(60u);
            const Result<UiInputRouteResult> outerOk =
                stack.ProcessPointerClick(outerConfBtn.CenterX(), outerConfBtn.CenterY(), 61u);
            CHECK(kSuite, outerOk.IsOk() && outerOk.Value().triggeredClick &&
                              !stack.IsWindowAlive(StringView("confirm_outer")));
            CHECK(kSuite, ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size())) == 1u);
            CHECK(kSuite, stack.GetLastConfirmDialogResult().outcome == UiConfirmOutcome::Confirmed &&
                              stack.GetLastConfirmDialogResult().requestTag == 1101u);
            CHECK(kSuite, stack.GetStackDepth() == baseDepth);
            CHECK(kSuite, stack.GetFocusedWindowId() == StringView("tabbed_inv") &&
                              stack.GetFocusedElementId() == StringView("btn_sword"));

            // 16-round rapid ConfirmDialog open/close churn alternating Back / Cancel / Armed-Confirm.
            for (uint32_t r = 0u; r < 16u; ++r) {
                UiConfirmDialogDesc churnConf = confDesc;
                churnConf.windowDesc = MakeConfirmDesc(true, false);
                churnConf.requestTag = 2000u + r;
                churnConf.confirmArmDelaySeconds = 0.0f;
                CHECK(kSuite, stack.PushConfirmDialog(churnConf).IsOk());
                if ((r % 3u) == 0u) {
                    const Result<UiBackActionResult> b = stack.ProcessBackAction(100u + r);
                    CHECK(kSuite, b.IsOk() && b.Value().closedWindow);
                    CHECK(kSuite, stack.GetLastConfirmDialogResult().outcome == UiConfirmOutcome::DismissedByBack);
                } else if ((r % 3u) == 1u) {
                    CHECK(kSuite, stack.Update(0.016).IsOk());
                    const UiRectI cRect =
                        stack.GetWindowElementRect(StringView("confirm_dialog"), StringView("btn_cancel")).Value();
                    stack.BeginStep(100u + r);
                    CHECK(kSuite, stack.ProcessPointerClick(cRect.CenterX(), cRect.CenterY(), 200u + r).Value().triggeredClick);
                    (void)ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size()));
                    CHECK(kSuite, stack.GetLastConfirmDialogResult().outcome == UiConfirmOutcome::Canceled);
                } else {
                    CHECK(kSuite, stack.Update(0.016).IsOk());
                    const UiRectI okRect =
                        stack.GetWindowElementRect(StringView("confirm_dialog"), StringView("btn_confirm")).Value();
                    stack.BeginStep(100u + r);
                    CHECK(kSuite, stack.ProcessPointerClick(okRect.CenterX(), okRect.CenterY(), 300u + r).Value().triggeredClick);
                    (void)ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size()));
                    CHECK(kSuite, stack.GetLastConfirmDialogResult().outcome == UiConfirmOutcome::Confirmed);
                }
                CHECK(kSuite, stack.GetStackDepth() == baseDepth);
                CHECK(kSuite, stack.GetFocusedWindowId() == StringView("tabbed_inv") &&
                                  stack.GetFocusedElementId() == StringView("btn_sword"));
            }
        }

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

inline bool ContainsSubstring(StringView haystack, StringView needle) noexcept {
    if (needle.IsEmpty()) {
        return true;
    }
    if (haystack.Size() < needle.Size() || haystack.Data() == nullptr || needle.Data() == nullptr) {
        return false;
    }
    const size_t limit = haystack.Size() - needle.Size();
    for (size_t i = 0u; i <= limit; ++i) {
        if (memcmp(haystack.Data() + i, needle.Data(), needle.Size()) == 0) {
            return true;
        }
    }
    return false;
}

// ---- WSTACK-21: Safe Rich-Text Parser/Sanitizer + Virtualized Chat Log + Input History Ring ----
inline uint64_t RunSuite21() noexcept {
    const char* kSuite = "WSTACK-21";
    const uint64_t failBefore = g_failures;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap{};
    HeapAllocator chatHeap{};
    {
        const AllocatorContext alloc = MakeAllocatorContext(heap);
        const AllocatorContext chatAlloc = MakeAllocatorContext(chatHeap);

        // ==== Part A: Safe Rich-Text Inline Span Parser & RML Sanitizer ====
        {
            UiRichTextDocument doc(alloc);
            const StringView richInput(
                "Hello [b]Hero[/b] [i]of [color=#FF8800]Nova \xF0\x9F\x94\xA5[/color][/i] "
                "[icon=sword_01] [link=item:excalibur_01][b]Excalibur[/b][/link]!");
            CHECK(kSuite, ParseSafeRichText(richInput, alloc, doc).IsOk());
            CHECK(kSuite, doc.unclosedTagCount == 0u && doc.malformedTagCount == 0u);
            CHECK(kSuite, !doc.spanCapReached && !doc.depthCapReached && !doc.inputTruncated);
            CHECK(kSuite, doc.maxObservedDepth == 2u);
            CHECK(kSuite, doc.SpanCount() == 10u);

            // Verify span styles, colors, icons, links, and UTF-8 emoji preservation.
            CHECK(kSuite, doc.spans[0].style == UiRichTextStyleFlags::None &&
                              doc.spans[0].text.Equals(StringView("Hello ")));
            CHECK(kSuite, doc.spans[1].IsBold() && !doc.spans[1].IsItalic() &&
                              doc.spans[1].text.Equals(StringView("Hero")));
            CHECK(kSuite, doc.spans[3].IsItalic() && !doc.spans[3].HasColor() &&
                              doc.spans[3].text.Equals(StringView("of ")));
            const UiThemeColor orange{0xFFu, 0x88u, 0x00u, 0xFFu};
            CHECK(kSuite, doc.spans[4].IsItalic() && doc.spans[4].HasColor() && doc.spans[4].color == orange &&
                              doc.spans[4].text.Equals(StringView("Nova \xF0\x9F\x94\xA5")));
            CHECK(kSuite, doc.spans[6].IsIcon() && doc.spans[6].iconId.Equals(StringView("sword_01")));
            CHECK(kSuite, doc.spans[8].HasLink() && doc.spans[8].IsBold() &&
                              doc.spans[8].linkId.Equals(StringView("item:excalibur_01")) &&
                              doc.spans[8].text.Equals(StringView("Excalibur")));
            CHECK(kSuite, doc.spans[9].style == UiRichTextStyleFlags::None &&
                              doc.spans[9].text.Equals(StringView("!")));
        }

        // Re-verify exact rendered RML on clean markup + emoji + CJK.
        {
            UiRichTextDocument doc(alloc);
            const StringView cleanMarkup(
                "[b]Bold[/b] [color=#1A2B3C]CJK:\xE4\xB8\xAD\xE6\x96\x87\xF0\x9F\x94\xA5[/color] "
                "[icon=potion_hp] [link=item:42]Sword[/link]");
            CHECK(kSuite, ParseSafeRichText(cleanMarkup, alloc, doc).IsOk());
            CHECK(kSuite, doc.unclosedTagCount == 0u && doc.malformedTagCount == 0u);
            String rml(alloc);
            CHECK(kSuite, RenderRichTextToSafeRml(doc, rml).IsOk());
            CHECK(kSuite, ContainsSubstring(rml.View(), StringView("font-weight: bold;")));
            CHECK(kSuite, ContainsSubstring(rml.View(), StringView("color: #1a2b3c;")));
            CHECK(kSuite, ContainsSubstring(rml.View(), StringView("data-icon-id=\"potion_hp\"")));
            CHECK(kSuite, ContainsSubstring(rml.View(), StringView("data-link-id=\"item:42\"")));
            CHECK(kSuite, ContainsSubstring(rml.View(), StringView("\xE4\xB8\xAD\xE6\x96\x87\xF0\x9F\x94\xA5")));
            fp = FoldStr(fp, rml.View());
        }

        // Adversarial RML/HTML injection, unclosed tags, mismatched tags, malformed hex colors & IDs.
        {
            const StringView evilInput(
                "<script>alert(1)</script>"
                "<button onclick=\"steal()\">Click & 'win'</button>"
                "[color=#123]short[/color]"
                "[color=#GGGGGG]nonhex[/color]"
                "[color=red]named[/color]"
                "[color=#ff0000;onclick=evil()]cssinj[/color]"
                "[icon=bad\"><script>]"
                "[link=javascript:alert(1)]badjs[/link]"
                "[b][i]overlap[/b]still_i[/i]"
                "[/b]"
                "[b][color=#00FF00]unclosed_tail");

            UiRichTextDocument evilDoc(alloc);
            CHECK(kSuite, ParseSafeRichText(evilInput, alloc, evilDoc).IsOk());
            CHECK(kSuite, evilDoc.unclosedTagCount == 2u);
            CHECK(kSuite, evilDoc.malformedTagCount >= 8u);

            String safeRml(alloc);
            CHECK(kSuite, RenderRichTextToSafeRml(evilDoc, safeRml).IsOk());
            // ZERO raw dangerous tags or unescaped attributes may exist!
            CHECK(kSuite, !ContainsSubstring(safeRml.View(), StringView("<script")));
            CHECK(kSuite, !ContainsSubstring(safeRml.View(), StringView("<button")));
            CHECK(kSuite, !ContainsSubstring(safeRml.View(), StringView("onclick=\"steal")));
            CHECK(kSuite, !ContainsSubstring(safeRml.View(), StringView("data-link-id=\"javascript:")));
            CHECK(kSuite, !ContainsSubstring(safeRml.View(), StringView("data-icon-id=\"bad")));
            // Escaped entities MUST be present!
            CHECK(kSuite, ContainsSubstring(safeRml.View(), StringView("&lt;script&gt;alert(1)&lt;/script&gt;")));
            CHECK(kSuite, ContainsSubstring(safeRml.View(), StringView("&lt;button onclick=&quot;steal()&quot;&gt;")));
            CHECK(kSuite, ContainsSubstring(safeRml.View(), StringView("&amp; &#39;win&#39;")));
            // Unclosed [b][color=#00FF00] still emitted valid closed <span>!
            CHECK(kSuite, ContainsSubstring(safeRml.View(), StringView("color: #00ff00;")));
            CHECK(kSuite, ContainsSubstring(safeRml.View(), StringView("unclosed_tail</span>")));
            fp = FoldStr(fp, safeRml.View());
        }

        // Deterministic span cap & nesting depth cap.
        {
            UiRichTextParseOptions capOpts{};
            capOpts.maxSpans = 4u;
            capOpts.maxDepth = 2u;
            capOpts.maxInputBytes = 512u;

            UiRichTextDocument capDoc(alloc);
            const StringView deepInput(
                "[b][i][color=#112233][link=p1]deep[/link][/color][/i][/b]"
                "[b]s1[/b][i]s2[/i][b]s3[/b][i]s4[/i][b]s5[/b]");
            CHECK(kSuite, ParseSafeRichText(deepInput, alloc, capDoc, &capOpts).IsOk());
            CHECK(kSuite, capDoc.depthCapReached && capDoc.maxObservedDepth == 2u);
            CHECK(kSuite, capDoc.spanCapReached && capDoc.SpanCount() == 4u && capDoc.droppedSpanCount > 0u);
            fp = FoldU64(fp, capDoc.SpanCount());
            fp = FoldU64(fp, capDoc.droppedSpanCount);
        }

        // ==== Part B: Live RmlUi DOM Verification + Virtualized Chat Log + Input History ====
        RhiFixture fx;
        CHECK(kSuite, fx.Init(alloc));

        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.allocator = alloc;
        uiCfg.device = fx.device.Get();
        uiCfg.graphics2D = &fx.g2d;
        CHECK(kSuite, ui.Initialize(uiCfg).IsOk());
        RegisterBaseVirtualFiles(kSuite, ui);

        const UiContextHandle ctx = ui.CreateContext(StringView("ws21_chat_ctx"), 1280, 720, 1.0f).Value();

        // Live RmlUi injection test via UiWindowStack::SetWindowElementRichText.
        {
            static const char* kChatPreviewRml =
                "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
                "<body><div id=\"chat_box\" class=\"detail-panel\">"
                "<div id=\"rich_msg\" class=\"title\">Initial</div>"
                "</div></body></rml>";
            CHECK(kSuite, ui.SetMemoryFile(StringView("chat_preview.rml"), StringView(kChatPreviewRml)).IsOk());

            UiWindowStack stack;
            UiWindowStackConfig sCfg{};
            sCfg.allocator = alloc;
            sCfg.uiSystem = &ui;
            sCfg.context = ctx;
            CHECK(kSuite, stack.Initialize(sCfg).IsOk());

            UiWindowDesc wDesc{};
            wDesc.windowId = StringView("chat_preview");
            wDesc.mode = UiWindowMode::Overlay;
            wDesc.rmlPath = StringView("chat_preview.rml");
            CHECK(kSuite, stack.PushWindow(wDesc).IsOk());

            const StringView livePayload(
                "Hi <script>boom()</script><button id=\"evil_btn\" onclick=\"x()\">Bad</button> "
                "[b][color=#FFAA00]Safe[/color][/b] [icon=gem_blue]");
            CHECK(kSuite, stack.SetWindowElementRichText(StringView("chat_preview"), StringView("rich_msg"),
                                                         livePayload).IsOk());

            UiDomSnapshot snap{};
            CHECK(kSuite, stack.CaptureWindowDomSnapshot(StringView("chat_preview"), alloc, snap).IsOk());
            // Injected <button id="evil_btn"> or <script> MUST NOT exist as DOM nodes!
            CHECK(kSuite, snap.FindById(StringView("evil_btn")) == nullptr);
            uint32_t spanCount = 0u;
            for (size_t i = 0u; i < snap.nodes.Size(); ++i) {
                CHECK(kSuite, !snap.nodes[i].tag.Equals(StringView("script")));
                CHECK(kSuite, !snap.nodes[i].tag.Equals(StringView("button")));
                if (snap.nodes[i].tag.Equals(StringView("span"))) {
                    ++spanCount;
                }
            }
            CHECK(kSuite, spanCount >= 2u);
            fp = FoldU64(fp, spanCount);

            stack.Shutdown();
        }

        // Virtualized Chat Log: 1,000-message ring eviction (cap 200) + 16-slot recycled DOM pool!
        constexpr uint32_t kChanWorld = 1u << 0u;
        constexpr uint32_t kChanParty = 1u << 1u;
        constexpr uint32_t kChanSystem = 1u << 2u;

        UiChatLogController chat;
        // Negative config checks.
        {
            UiChatLogConfig bad{};
            bad.allocator = chatAlloc;
            bad.maxMessages = 0u;
            CHECK(kSuite, chat.Initialize(bad).Code() == ErrorCode::InvalidArgument);
            bad.maxMessages = 99999u;
            CHECK(kSuite, chat.Initialize(bad).Code() == ErrorCode::InvalidArgument);
        }

        UiChatLogConfig chatCfg{};
        chatCfg.allocator = chatAlloc;
        chatCfg.maxMessages = 200u;
        chatCfg.maxInputHistory = 4u;
        chatCfg.viewportHeightPx = 192.0f; // 8 visible rows at 24px stride
        chatCfg.rowStridePx = 24.0f;
        chatCfg.overscanRows = 2u;
        chatCfg.maxPoolRows = 16u;
        chatCfg.initialChannelMask = 0xFFFFFFFFu;
        CHECK(kSuite, chat.Initialize(chatCfg).IsOk());
        CHECK(kSuite, chat.IsInitialized() && chat.IsPinnedToBottom() && chat.GetUnreadCount() == 0u);

        CHECK(kSuite, chat.BindToDataModel(&ui, ctx, StringView("chat_vlist")).IsOk());
        CHECK(kSuite, chat.IsBoundToDataModel());

        String chatRml(alloc);
        CHECK(kSuite, chatRml.TryAssign(StringView(
            "<rml><head><style>"
            "body { font-family: NovaCJK; font-size: 16px; width: 1280px; height: 720px; }"
            ".chat-vp { position: relative; width: 420px; height: 192px; overflow: hidden; }"
            ".chat-row { display: block; width: 400px; height: 24px; }"
            "</style></head><body data-model=\"chat_vlist\">"
            "<div id=\"chat_meta\">{{ total_count }}:{{ render_start }}..{{ render_end }}</div>"
            "<div id=\"chat_vp\" class=\"chat-vp\">")));
        for (uint32_t s = 0u; s < 16u; ++s) {
            char rowBuf[192]{};
            const int n = snprintf(rowBuf, sizeof(rowBuf),
                                   "<div id=\"crow_%u\" class=\"chat-row\" data-if=\"slot_%u_active\">{{ slot_%u_text }}</div>",
                                   static_cast<unsigned>(s), static_cast<unsigned>(s), static_cast<unsigned>(s));
            CHECK(kSuite, chatRml.TryAppend(StringView(rowBuf, static_cast<size_t>(n))));
        }
        CHECK(kSuite, chatRml.TryAppend(StringView("</div></body></rml>")));

        const Result<UiDocumentHandle> chatDoc =
            ui.LoadDocumentFromMemory(ctx, chatRml.View(), StringView("chat_vlist.rml"));
        CHECK(kSuite, chatDoc.IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());

        // Steady-state 1,000-message flood into 200-message ring: ZERO heap allocations in chatHeap!
        const uint64_t chatAllocsBeforeFlood = chatHeap.TotalAllocationCount();
        for (uint32_t m = 1u; m <= 1000u; ++m) {
            const uint32_t chan = (m % 5u == 0u) ? kChanSystem : ((m % 2u == 0u) ? kChanParty : kChanWorld);
            char msgBuf[96]{};
            const int len = snprintf(msgBuf, sizeof(msgBuf), "Msg #%u [b]hello[/b]", static_cast<unsigned>(m));
            const Result<uint64_t> idRes =
                chat.PushMessage(chan, StringView("Player"), StringView(msgBuf, static_cast<size_t>(len)),
                                 static_cast<uint64_t>(m) * 100u);
            CHECK(kSuite, idRes.IsOk() && idRes.Value() == static_cast<uint64_t>(m));
        }
        CHECK(kSuite, chatHeap.TotalAllocationCount() == chatAllocsBeforeFlood);
        CHECK(kSuite, chat.GetStoredMessageCount() == 200u);
        CHECK(kSuite, chat.GetFilteredMessageCount() == 200u);
        CHECK(kSuite, chat.GetStats().evictedCount == 800u);
        CHECK(kSuite, chat.IsPinnedToBottom());
        CHECK(kSuite, chat.GetUnreadCount() == 0u);
        CHECK(kSuite, chat.GetFilteredMessage(0u) != nullptr && chat.GetFilteredMessage(0u)->messageId == 801u);
        CHECK(kSuite, chat.GetFilteredMessage(199u) != nullptr && chat.GetFilteredMessage(199u)->messageId == 1000u);
        CHECK(kSuite, chat.FindMessageById(800u) == nullptr);
        CHECK(kSuite, chat.FindMessageById(801u) != nullptr);

        // Sync to DataModel and verify bounded DOM (< 32 nodes) at bottom of 200-entry virtualized window!
        CHECK(kSuite, chat.SyncDataModel().IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        const UiVirtualListRange bottomRg = chat.GetVirtualListRange();
        CHECK(kSuite, bottomRg.totalItemCount == 200u && bottomRg.visibleStart == 192u && bottomRg.visibleEnd == 200u);
        CHECK(kSuite, bottomRg.activeSlotCount <= 16u);
        UiDomSnapshot chatSnap{};
        CHECK(kSuite, ui.CaptureDomSnapshot(ctx, chatDoc.Value(), alloc, chatSnap).IsOk());
        CHECK(kSuite, chatSnap.nodes.Size() < 32u);
        const UiDomNodeSnapshot* chatMeta = chatSnap.FindById(StringView("chat_meta"));
        CHECK(kSuite, chatMeta != nullptr && chatMeta->text.Equals(StringView("200:190..200")));

        // Sticky bottom vs unread counter when scrolled up!
        CHECK(kSuite, chat.SetScrollOffset(480.0f).IsOk()); // Row 20 -> unpinned from bottom
        CHECK(kSuite, !chat.IsPinnedToBottom());
        CHECK(kSuite, chat.GetUnreadCount() == 0u);
        const float scrollBeforeUnread = chat.GetVirtualListRange().scrollOffsetPx;

        // Restrict filter to World|Party so System messages don't inflate unread count.
        CHECK(kSuite, chat.SetChannelFilterMask(kChanWorld | kChanParty).IsOk());
        // Still scrolled up; push 3 Party messages and 2 System (filtered-out) messages!
        CHECK(kSuite, chat.SetScrollOffset(240.0f).IsOk());
        CHECK(kSuite, !chat.IsPinnedToBottom());
        for (uint32_t k = 0u; k < 3u; ++k) {
            CHECK(kSuite, chat.PushMessage(kChanParty, StringView("Ally"), StringView("Ready!"), 200000u + k).IsOk());
        }
        CHECK(kSuite, chat.GetUnreadCount() == 3u);
        CHECK(kSuite, !chat.IsPinnedToBottom());
        // Filtered-out channel MUST NOT increment unreadCount!
        CHECK(kSuite, chat.PushMessage(kChanSystem, StringView("Sys"), StringView("Maintenance"), 200010u).IsOk());
        CHECK(kSuite, chat.PushMessage(kChanSystem, StringView("Sys"), StringView("Ping"), 200011u).IsOk());
        CHECK(kSuite, chat.GetUnreadCount() == 3u);
        CHECK(kSuite, scrollBeforeUnread > 0.0f);

        // ScrollToBottom re-pins and clears unreadCount!
        CHECK(kSuite, chat.ScrollToBottom().IsOk());
        CHECK(kSuite, chat.IsPinnedToBottom() && chat.GetUnreadCount() == 0u);
        CHECK(kSuite, chat.PushMessage(kChanParty, StringView("Ally"), StringView("Go!"), 200012u).IsOk());
        CHECK(kSuite, chat.IsPinnedToBottom() && chat.GetUnreadCount() == 0u);

        // Channel filter mask checks (zero heap allocations!).
        CHECK(kSuite, chat.SetChannelFilterMask(kChanSystem).IsOk());
        const uint32_t sysCount = chat.GetFilteredMessageCount();
        CHECK(kSuite, sysCount > 0u && sysCount < 200u);
        for (uint32_t idx = 0u; idx < sysCount; ++idx) {
            const UiChatMessage* mPtr = chat.GetFilteredMessage(idx);
            CHECK(kSuite, mPtr != nullptr && (mPtr->channelBit & kChanSystem) != 0u);
        }
        CHECK(kSuite, chat.SetChannelFilterMask(kChanParty | kChanSystem).IsOk());
        const uint32_t partySysCount = chat.GetFilteredMessageCount();
        CHECK(kSuite, partySysCount > sysCount);
        CHECK(kSuite, chat.SetChannelFilterMask(0xFFFFFFFFu).IsOk());
        CHECK(kSuite, chat.GetFilteredMessageCount() == 200u);
        CHECK(kSuite, chatHeap.TotalAllocationCount() == chatAllocsBeforeFlood);

        // Bounded input-history recall (cap 4) + draft preservation (zero heap allocations!).
        CHECK(kSuite, chat.PushInputHistory(StringView("/cmd1")).IsOk());
        CHECK(kSuite, chat.PushInputHistory(StringView("/cmd2")).IsOk());
        CHECK(kSuite, chat.PushInputHistory(StringView("/cmd3")).IsOk());
        CHECK(kSuite, chat.PushInputHistory(StringView("/cmd4")).IsOk());
        CHECK(kSuite, chat.PushInputHistory(StringView("/cmd5")).IsOk());
        CHECK(kSuite, chat.PushInputHistory(StringView("/cmd6")).IsOk());
        CHECK(kSuite, chat.GetInputHistoryCount() == 4u && chat.GetInputHistoryCursor() == -1);
        CHECK(kSuite, chatHeap.TotalAllocationCount() == chatAllocsBeforeFlood);

        UiFixedText<256> recalled{};
        // Pressing DOWN while at draft does nothing.
        CHECK(kSuite, !chat.RecallNextHistory(recalled));

        // Pressing UP saves draft "my unsent draft" and walks newest -> oldest (/cmd6 -> /cmd3).
        CHECK(kSuite, chat.RecallPrevHistory(StringView("my unsent draft"), recalled) &&
                          recalled.Equals(StringView("/cmd6")));
        CHECK(kSuite, chat.GetSavedDraft() == StringView("my unsent draft") && chat.GetInputHistoryCursor() == 0);
        CHECK(kSuite, chat.RecallPrevHistory(recalled.View(), recalled) && recalled.Equals(StringView("/cmd5")));
        CHECK(kSuite, chat.RecallPrevHistory(recalled.View(), recalled) && recalled.Equals(StringView("/cmd4")));
        CHECK(kSuite, chat.RecallPrevHistory(recalled.View(), recalled) && recalled.Equals(StringView("/cmd3")));
        // At oldest entry: further UP clamps and returns false.
        CHECK(kSuite, !chat.RecallPrevHistory(recalled.View(), recalled) && recalled.Equals(StringView("/cmd3")));

        // Pressing DOWN walks oldest -> newest -> restores exact saved draft!
        CHECK(kSuite, chat.RecallNextHistory(recalled) && recalled.Equals(StringView("/cmd4")));
        CHECK(kSuite, chat.RecallNextHistory(recalled) && recalled.Equals(StringView("/cmd5")));
        CHECK(kSuite, chat.RecallNextHistory(recalled) && recalled.Equals(StringView("/cmd6")));
        CHECK(kSuite, chat.RecallNextHistory(recalled) && recalled.Equals(StringView("my unsent draft")));
        CHECK(kSuite, chat.GetInputHistoryCursor() == -1);
        CHECK(kSuite, !chat.RecallNextHistory(recalled));

        // Verify zero allocations across entire flood + filter + history lifecycle!
        CHECK(kSuite, chatHeap.TotalAllocationCount() == chatAllocsBeforeFlood);

        const UiChatLogStats cSt = chat.GetStats();
        fp = FoldU64(fp, cSt.totalPushed);
        fp = FoldU64(fp, cSt.evictedCount);
        fp = FoldU64(fp, cSt.storedMessageCount);
        fp = FoldU64(fp, cSt.inputHistoryCount);
        fp = FoldU64(fp, sysCount);
        fp = FoldU64(fp, partySysCount);

        chat.Shutdown();
        CHECK(kSuite, ui.CloseDocument(ctx, chatDoc.Value()).IsOk());
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, chatHeap);
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s richtext_sanitized=1 chat_ring_1000=1 sticky_unread_filter=1 history_draft=1 "
               "fp=%016" PRIx64 "\n",
               kSuite, fp);
    }
    return fp;
}

} // namespace nova_c15_components_tests
