// Wave 2 Runtime2D UI Components Integration & Transaction Regression Test:
// - Built-in & project-declared theme JSON (ui.defaultTheme) startup application
// - Invalid-theme rollback preserving live HUD (JSON, direct API, & script step rollback)
// - Runtime theme switching (direct C++ & transactional "__nova_ui"/"theme.switch")
// - Toast queue ticking on uiUnscaledDt (alive while paused, paused during modal, script enqueue/dismiss)
// - Confirm dialog arm delay on uiUnscaledDt, tab groups, and virtualized list controller (2,000 items, bounded pool)
// - Clean world restart (Restart/LoadLevel) and full Shutdown (0 GPU leaks, 0 HeapAllocator leaks, 0 STL)

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "runtime_app.hpp"
#include "script_world_api.hpp"
#include "ui_dom.hpp"
#include "ui_window_stack.hpp"

namespace nova::runtime2d {
// Runtime2D UI component facade functions defined in runtime_app_ui_assets.cpp (zero-STL ABI).
[[nodiscard]] Result<void> MountRuntimeUiThemeConfigJson(Runtime2DApp& app, StringView themeConfigJsonUtf8) noexcept;
[[nodiscard]] Result<void> RegisterRuntimeUiTheme(Runtime2DApp& app, const ui::UiThemeDescriptor& desc) noexcept;
[[nodiscard]] Result<void> SwitchRuntimeUiTheme(Runtime2DApp& app, StringView themeId) noexcept;
[[nodiscard]] ui::UiThemeState QueryRuntimeUiThemeState(const Runtime2DApp& app) noexcept;
[[nodiscard]] Result<ui::UiThemeColor> QueryRuntimeUiThemeColor(const Runtime2DApp& app, StringView tokenName) noexcept;
[[nodiscard]] Result<float> QueryRuntimeUiThemeSpacing(const Runtime2DApp& app, StringView tokenName) noexcept;
[[nodiscard]] Result<float> QueryRuntimeUiThemeFontScale(const Runtime2DApp& app, StringView tokenName) noexcept;
[[nodiscard]] Result<void> ConfigureRuntimeUiToastQueue(Runtime2DApp& app, const ui::UiToastConfig& config) noexcept;
[[nodiscard]] Result<uint64_t> EnqueueRuntimeUiToast(Runtime2DApp& app, const ui::UiToastDesc& desc) noexcept;
[[nodiscard]] Result<void> DismissRuntimeUiToast(Runtime2DApp& app, uint64_t toastId) noexcept;
void ClearRuntimeUiToasts(Runtime2DApp& app) noexcept;
[[nodiscard]] ui::UiToastStats QueryRuntimeUiToastStats(const Runtime2DApp& app) noexcept;
[[nodiscard]] size_t QueryRuntimeUiVisibleToasts(const Runtime2DApp& app, Span<ui::UiToastEntry> outEntries) noexcept;
[[nodiscard]] Result<void> RegisterRuntimeUiTabGroup(Runtime2DApp& app, const ui::UiTabGroupDesc& desc) noexcept;
[[nodiscard]] Result<void> SelectRuntimeUiTab(Runtime2DApp& app, StringView windowId, StringView groupId,
                                              uint32_t tabIndex, bool restoreFocus = true) noexcept;
[[nodiscard]] Result<ui::UiTabGroupState> QueryRuntimeUiTabGroupState(const Runtime2DApp& app, StringView windowId,
                                                                      StringView groupId) noexcept;
[[nodiscard]] Result<ui::UiWindowHandle> PushRuntimeUiConfirmDialog(Runtime2DApp& app,
                                                                    const ui::UiConfirmDialogDesc& desc) noexcept;
[[nodiscard]] bool IsRuntimeUiConfirmDialogArmed(const Runtime2DApp& app, StringView windowId) noexcept;
[[nodiscard]] Result<ui::UiConfirmDialogResult> QueryRuntimeUiConfirmDialogResult(const Runtime2DApp& app,
                                                                                  StringView windowId) noexcept;
[[nodiscard]] ui::UiConfirmDialogResult QueryLastRuntimeUiConfirmDialogResult(const Runtime2DApp& app) noexcept;
[[nodiscard]] Result<uint32_t> CreateRuntimeUiVirtualList(Runtime2DApp& app, StringView modelName,
                                                          float viewportHeightPx, float itemStridePx,
                                                          uint32_t totalItemCount, uint32_t overscanRows,
                                                          uint32_t maxPoolRows,
                                                          ui::UiVirtualListItemProviderFn provider, void* userData,
                                                          bool worldScoped = true) noexcept;
[[nodiscard]] Result<uint32_t> ScrollRuntimeUiVirtualList(Runtime2DApp& app, uint32_t listId,
                                                          float scrollOffsetPx) noexcept;
[[nodiscard]] Result<ui::UiVirtualListRange> QueryRuntimeUiVirtualListRange(const Runtime2DApp& app,
                                                                            uint32_t listId) noexcept;
[[nodiscard]] Result<ui::UiVirtualListStats> QueryRuntimeUiVirtualListStats(const Runtime2DApp& app,
                                                                            uint32_t listId) noexcept;
[[nodiscard]] Result<void> DestroyRuntimeUiVirtualList(Runtime2DApp& app, uint32_t listId) noexcept;
} // namespace nova::runtime2d

namespace {

using namespace nova;
using namespace nova::runtime2d;

#define CHECK(expr)                                                               \
    do {                                                                          \
        if (!(expr)) {                                                            \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);               \
            return false;                                                         \
        }                                                                         \
    } while (false)

#define OK(expr)                                                                                             \
    do {                                                                                                     \
        auto _r = (expr);                                                                                    \
        if (_r.IsErr()) {                                                                                    \
            const Error& _e = _r.GetError();                                                                 \
            fprintf(stderr, "FAIL line %d: %s (code=%u %.*s)\n", __LINE__, #expr,                            \
                    static_cast<unsigned>(_e.code), static_cast<int>(_e.message.Size()), _e.message.Data()); \
            return false;                                                                                    \
        }                                                                                                    \
    } while (false)

constexpr const char* kThemedHudRcss =
    "body { font-family: NovaCJK; font-size: 20px; width: 640px; height: 384px; position: absolute; left: 0px; top: 0px; }\n"
    ".hud-panel { position: absolute; left: 16px; top: 16px; width: 320px; height: 96px; padding: 12px; background-color: #161b26; }\n"
    ".hud-title { display: block; height: 28px; color: #e2e8f0; }\n"
    "button { display: block; width: 140px; height: 36px; margin-top: 8px; background-color: #2563eb; color: #ffffff; }\n";

constexpr const char* kThemedHudRml =
    "<rml><head><link type=\"text/rcss\" href=\"default_hud.rcss\"/></head>"
    "<body><div id=\"hud_panel\" class=\"hud-panel\" data-model=\"theme\" "
    "data-theme-bg=\"color.panel.bg\" data-theme-padding=\"spacing.panel\">"
    "<div id=\"hud_title\" class=\"hud-title\" data-theme-color=\"color.text.primary\" "
    "data-theme-font-scale=\"font.scale.title\" data-base-font-px=\"20\">HUD {{ color_panel_bg }}</div>"
    "<button id=\"btn_hud_ok\" data-theme-margin-top=\"spacing.gap\">Play</button>"
    "</div></body></rml>";

constexpr const char* kModalOverlayRml =
    "<rml><head><title>Modal</title></head>"
    "<body style=\"position:absolute;left:0px;top:0px;width:640px;height:384px;\">"
    "<div id=\"modal_box\" style=\"position:absolute;left:120px;top:80px;width:240px;height:140px;\">Modal</div>"
    "</body></rml>";

constexpr const char* kConfirmDialogRml =
    "<rml><head><title>Confirm</title></head>"
    "<body style=\"position:absolute;left:0px;top:0px;width:640px;height:384px;\">"
    "<div id=\"confirm_box\" style=\"position:absolute;left:140px;top:90px;width:300px;height:160px;\">"
    "<button id=\"btn_confirm\" style=\"display:block;width:120px;height:40px;\">Confirm</button>"
    "<button id=\"btn_cancel\" style=\"display:block;width:120px;height:40px;\">Cancel</button>"
    "</div></body></rml>";

constexpr const char* kTabbedWinRml =
    "<rml><head><title>Tabs</title></head>"
    "<body style=\"position:absolute;left:0px;top:0px;width:640px;height:384px;\">"
    "<div id=\"tabs_root\" style=\"position:absolute;left:40px;top:140px;width:400px;height:180px;\">"
    "<button id=\"tab_btn_inv\" style=\"display:inline-block;width:90px;height:32px;\">Inv</button>"
    "<button id=\"tab_btn_stats\" style=\"display:inline-block;width:90px;height:32px;\">Stats</button>"
    "<div id=\"panel_inv\" style=\"display:block;width:360px;height:100px;\">"
    "<button id=\"inv_focus\" style=\"display:block;width:100px;height:30px;\">Equip</button>"
    "</div>"
    "<div id=\"panel_stats\" style=\"display:block;width:360px;height:100px;\">"
    "<button id=\"stats_focus\" style=\"display:block;width:100px;height:30px;\">Reset</button>"
    "</div>"
    "</div></body></rml>";

struct UiScriptTestHost final : IScriptHost2D {
    enum class Mode : uint8_t {
        Idle = 0,
        SwitchThemeOk,
        SwitchThemeInvalid,
        SwitchThemeThenFailStep,
        EnqueueToast,
        DismissToastById,
        ClearToasts,
        SelectStatsTab,
    };

    Mode mode = Mode::Idle;
    StringView themeTarget{};
    int32_t dismissToastId = 0;

    Result<void> LoadSource(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> TryReload(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return Result<void>::Success(); }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& out) const noexcept override {
        out = 0u;
        return Result<void>::Success();
    }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return Result<void>::Success(); }
    Result<void> Reset() noexcept override { return Result<void>::Success(); }
    uint32_t CurrentVersion() const noexcept override { return 1u; }
    uint32_t BindingFailureCount() const noexcept override { return 0u; }
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x5549544553543031); }
    bool SupportsWorldContext() const noexcept override { return true; }
    Result<void> ResetWorld(IScriptWorldContext&) noexcept override { return Result<void>::Success(); }

    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        switch (mode) {
            case Mode::Idle:
                return Result<void>::Success();
            case Mode::SwitchThemeOk:
                mode = Mode::Idle;
                return world.StageUiBindText(StringView("__nova_ui"), StringView("theme.switch"), themeTarget);
            case Mode::SwitchThemeInvalid:
                mode = Mode::Idle;
                return world.StageUiBindText(StringView("__nova_ui"), StringView("theme.switch"),
                                             StringView("does_not_exist"));
            case Mode::SwitchThemeThenFailStep: {
                mode = Mode::Idle;
                const Result<void> okTheme =
                    world.StageUiBindText(StringView("__nova_ui"), StringView("theme.switch"), themeTarget);
                if (okTheme.IsErr()) {
                    return okTheme;
                }
                // Force a later failure in the same step so CancelStagedUiTransaction rolls back the theme!
                ScriptUiWindowCommand badClose{};
                badClose.kind = ScriptUiWindowCommandKind::Close;
                badClose.windowId = StringView("no_such_window");
                return world.StageUiWindowCommand(badClose);
            }
            case Mode::EnqueueToast:
                mode = Mode::Idle;
                return world.StageUiBindText(StringView("__nova_ui"), StringView("toast.enqueue"),
                                             StringView("Loot|Found Epic Sword|1.0|high|loot_sword"));
            case Mode::DismissToastById:
                mode = Mode::Idle;
                return world.StageUiBindInt32(StringView("__nova_ui"), StringView("toast.dismiss"), dismissToastId);
            case Mode::ClearToasts:
                mode = Mode::Idle;
                return world.StageUiBindBool(StringView("__nova_ui"), StringView("toast.clear"), true);
            case Mode::SelectStatsTab:
                mode = Mode::Idle;
                return world.StageUiBindText(StringView("__nova_ui"), StringView("tab.select"),
                                             StringView("tabs_win|main_tabs|stats"));
        }
        return Result<void>::Success();
    }
};

struct VirtualListProviderState {
    uint32_t calls = 0u;
};

bool ProvideVirtualItem(void* ud, uint32_t itemIndex, ui::UiVirtualListItemData& outItem) noexcept {
    auto* st = static_cast<VirtualListProviderState*>(ud);
    if (st != nullptr) {
        ++st->calls;
    }
    outItem.stableKey = 5000u + static_cast<uint64_t>(itemIndex);
    char buf[64]{};
    const int n = snprintf(buf, sizeof(buf), "Row %u", static_cast<unsigned>(itemIndex));
    outItem.primaryText.Assign(StringView(buf, n > 0 ? static_cast<size_t>(n) : 0u));
    outItem.secondaryText.Assign(StringView("Slot"));
    outItem.badgeValue = static_cast<int32_t>(itemIndex % 100u);
    outItem.enabled = true;
    return true;
}

static ui::UiWindowStack* g_observedStack = nullptr;

Result<void> ConfigureThemedHud(ui::UiWindowStack& stack) noexcept {
    g_observedStack = &stack;
    Result<void> r = stack.SetModelText(StringView("theme"), StringView("color_panel_bg"), StringView("#000000ff"));
    if (r.IsOk()) {
        r = stack.SetModelFloat32(StringView("theme"), StringView("spacing_panel"), 8.0f);
    }
    if (r.IsOk()) {
        r = stack.SetModelFloat32(StringView("theme"), StringView("font_scale_title"), 1.0f);
    }
    return r;
}

struct StartupThemeMountCtx {
    StringView projectJson{};
    bool rejectOnError = true;
};

Result<void> MountStartupThemeHook(void* ctx, Runtime2DApp& app) noexcept {
    auto* c = static_cast<StartupThemeMountCtx*>(ctx);
    const Result<void> res = MountRuntimeUiThemeConfigJson(app, c->projectJson);
    if (res.IsErr() && !c->rejectOnError) {
        return Result<void>::Success();
    }
    return res;
}

bool RunRuntimeUiComponentsTests(HeapAllocator& heap) noexcept {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto devRes = rhi::NullDevice::Create(heap.Context(), desc);
    CHECK(devRes.IsOk());
    auto& dev = *devRes.Value();

    // ------------------------------------------------------------------------
    // 1. Startup defaultTheme application via nova.project.json schema
    // ------------------------------------------------------------------------
    {
        UiScriptTestHost host{};
        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.device = &dev;
        cfg.scriptHost = &host;
        cfg.gameId = StringView("ui_comp_test");
        cfg.buildId = StringView("w2-ui-comp-1");
        cfg.sessionId = 9101u;
        cfg.initialSceneName = StringView("stage_01");
        cfg.initialLocale = StringView("en-US");
        cfg.width = 640u;
        cfg.height = 384u;
        cfg.enableUi = true;
        cfg.headless = false;
        cfg.workerThreadCount = 0u;
        cfg.simulationMode = SimulationMode::ScriptDriven;
        cfg.simulationModeExplicit = true;
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
        cfg.rmlOverrideUtf8 = StringView(kThemedHudRml);
        cfg.rcssOverrideUtf8 = StringView(kThemedHudRcss);
        cfg.configureHud = &ConfigureThemedHud;

        StartupThemeMountCtx mountCtx{};
        mountCtx.projectJson = StringView(
            "{"
            "  \"name\": \"demo\","
            "  \"ui\": {"
            "    \"defaultTheme\": \"nova-dark\","
            "    \"themes\": ["
            "      {"
            "        \"id\": \"amber_rpg\","
            "        \"verifyCriticalHitTargets\": true,"
            "        \"tokens\": ["
            "          {\"name\": \"color.panel.bg\", \"kind\": \"color\", \"value\": \"#2a1f14ff\"},"
            "          {\"name\": \"color.text.primary\", \"kind\": \"color\", \"r\": 255, \"g\": 244, \"b\": 214, \"a\": 255},"
            "          {\"name\": \"spacing.panel\", \"kind\": \"spacing\", \"value\": 16.0},"
            "          {\"name\": \"spacing.gap\", \"kind\": \"spacing\", \"value\": 10.0},"
            "          {\"name\": \"font.scale.title\", \"kind\": \"fontScale\", \"value\": 1.25}"
            "        ]"
            "      }"
            "    ]"
            "  }"
            "}");

        g_observedStack = nullptr;
        OK(app.InitializeWithPackage(cfg, &MountStartupThemeHook, &mountCtx));
        CHECK(g_observedStack != nullptr);

        // Built-in themes (default, dark, nova-dark, high_contrast) + custom amber_rpg registered;
        // startup ui.defaultTheme == "nova-dark" applied transactionally!
        const ui::UiThemeState st0 = QueryRuntimeUiThemeState(app);
        CHECK(st0.activeThemeId.Equals(StringView("nova-dark")));
        CHECK(st0.registeredThemeCount >= 5u);
        CHECK(!st0.hasPendingSwitch && st0.themeGeneration >= 2u);
        const ui::UiThemeColor expectedNovaDarkBg{0x12u, 0x18u, 0x26u, 0xFFu};
        CHECK(QueryRuntimeUiThemeColor(app, StringView("color.panel.bg")).Value() == expectedNovaDarkBg);
        CHECK(fabsf(QueryRuntimeUiThemeSpacing(app, StringView("spacing.panel")).Value() - 14.0f) < 0.01f);
        CHECK(fabsf(QueryRuntimeUiThemeFontScale(app, StringView("font.scale.title")).Value() - 1.2f) < 0.01f);

        // Verify DataModel "theme" propagated to live HUD!
        ui::UiFixedText<256> modelBg{};
        OK(g_observedStack->GetModelText(StringView("theme"), StringView("color_panel_bg"), modelBg));
        CHECK(modelBg.Equals(StringView("#121826ff")));
        CHECK(app.UiWindowStackDepth() == 1u && app.TopUiWindowId() == StringView("hud"));
        CHECK(g_observedStack->IsWindowElementHitTarget(StringView("hud"), StringView("btn_hud_ok")));
        OK(app.RenderFrame());
        dev.CompleteAllSubmissions();

        // --------------------------------------------------------------------
        // 2. Invalid-theme rollback preserving live HUD
        // --------------------------------------------------------------------
        const ui::UiThemeState beforeInvalid = QueryRuntimeUiThemeState(app);

        // 2a. Malformed JSON, illegal theme ID ("../bad"), unknown defaultTheme
        CHECK(MountRuntimeUiThemeConfigJson(app, StringView("{bad json")).Code() == ErrorCode::InvalidArgument);
        CHECK(MountRuntimeUiThemeConfigJson(app, StringView("{\"ui\":{\"defaultTheme\":\"../evil\"}}")).Code() ==
              ErrorCode::InvalidArgument);
        CHECK(MountRuntimeUiThemeConfigJson(app, StringView("{\"ui\":{\"defaultTheme\":\"missing_theme\"}}")).Code() ==
              ErrorCode::NotFound);

        // 2b. Theme with broken RCSS, missing required token, and collapsed hit-target button
        CHECK(MountRuntimeUiThemeConfigJson(
                  app, StringView("{\"ui\":{\"defaultTheme\":\"bad_rcss\",\"themes\":[{\"id\":\"bad_rcss\","
                                  "\"stylesheet\":\"missing_file.rcss\",\"inlineStylesheet\":false,"
                                  "\"tokens\":[{\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#112233ff\"},"
                                  "{\"name\":\"color.text.primary\",\"kind\":\"color\",\"value\":\"#ffffffff\"},"
                                  "{\"name\":\"spacing.panel\",\"kind\":\"spacing\",\"value\":10},"
                                  "{\"name\":\"spacing.gap\",\"kind\":\"spacing\",\"value\":8},"
                                  "{\"name\":\"font.scale.title\",\"kind\":\"fontScale\",\"value\":1.0}]}]}}"))
                  .IsErr());

        CHECK(MountRuntimeUiThemeConfigJson(
                  app, StringView("{\"ui\":{\"defaultTheme\":\"incomplete_toks\",\"themes\":[{\"id\":\"incomplete_toks\","
                                  "\"tokens\":[{\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#112233ff\"}]}]}}"))
                  .Code() == ErrorCode::NotFound);

        // Register a theme with collapsed hit-target stylesheet (hides button!)
        ui::UiThemeToken collapseToks[5] = {
            ui::UiThemeToken::MakeColor(StringView("color.panel.bg"), 0x11u, 0x22u, 0x33u, 0xFFu),
            ui::UiThemeToken::MakeColor(StringView("color.text.primary"), 0xFFu, 0xFFu, 0xFFu, 0xFFu),
            ui::UiThemeToken::MakeSpacing(StringView("spacing.panel"), 10.0f),
            ui::UiThemeToken::MakeSpacing(StringView("spacing.gap"), 8.0f),
            ui::UiThemeToken::MakeFontScale(StringView("font.scale.title"), 1.0f),
        };
        ui::UiThemeDescriptor collapseDesc{};
        collapseDesc.themeId = StringView("collapsed_btn");
        collapseDesc.tokens = Span<const ui::UiThemeToken>(collapseToks, 5u);
        collapseDesc.stylesheetPathOrContent =
            StringView("body { width: 640px; height: 384px; } button { display: none; }");
        collapseDesc.applyStylesheet = true;
        collapseDesc.isInlineStylesheet = true;
        collapseDesc.verifyCriticalHitTargets = true;
        OK(RegisterRuntimeUiTheme(app, collapseDesc));
        // Push a window requiring #btn_req to verify hit-target collapse rollback!
        StringView reqHits[1] = {StringView("btn_req")};
        UiWindowRequest reqWin{};
        reqWin.windowId = StringView("hit_guard_win");
        reqWin.mode = UiLayerMode::Overlay;
        reqWin.rmlContent = StringView(
            "<rml><head><link type=\"text/rcss\" href=\"default_hud.rcss\"/></head>"
            "<body><div style=\"position:absolute;left:360px;top:20px;width:200px;height:80px;\">"
            "<button id=\"btn_req\">Req</button></div></body></rml>");
        reqWin.requiredHitElementIds = Span<const StringView>(reqHits, 1u);
        OK(app.PushUiWindow(reqWin));
        CHECK(SwitchRuntimeUiTheme(app, StringView("collapsed_btn")).Code() == ErrorCode::IncompatibleContent);
        OK(app.CloseUiWindow(StringView("hit_guard_win")));

        // Verify live HUD & active theme completely preserved after ALL invalid attempts!
        const ui::UiThemeState afterInvalid = QueryRuntimeUiThemeState(app);
        CHECK(afterInvalid.activeThemeId.Equals(beforeInvalid.activeThemeId.View()));
        CHECK(afterInvalid.themeGeneration == beforeInvalid.themeGeneration);
        CHECK(!afterInvalid.hasPendingSwitch);
        CHECK(app.UiWindowStackDepth() == 1u && app.TopUiWindowId() == StringView("hud"));
        CHECK(g_observedStack->IsWindowElementHitTarget(StringView("hud"), StringView("btn_hud_ok")));

        // 2c. Script-transaction invalid theme AND mid-step rollback (valid theme + failing op)
        host.mode = UiScriptTestHost::Mode::SwitchThemeInvalid;
        CHECK(app.StepFixedTicks(1u).IsErr());
        CHECK(QueryRuntimeUiThemeState(app).activeThemeId.Equals(StringView("nova-dark")));
        CHECK(!QueryRuntimeUiThemeState(app).hasPendingSwitch);

        host.mode = UiScriptTestHost::Mode::SwitchThemeThenFailStep;
        host.themeTarget = StringView("high_contrast");
        CHECK(app.StepFixedTicks(1u).IsErr());
        // Valid staged theme MUST have been rolled back when the later op in the step failed!
        CHECK(QueryRuntimeUiThemeState(app).activeThemeId.Equals(StringView("nova-dark")));
        CHECK(!QueryRuntimeUiThemeState(app).hasPendingSwitch);
        CHECK(QueryRuntimeUiThemeState(app).themeGeneration == beforeInvalid.themeGeneration);

        // --------------------------------------------------------------------
        // 3. Runtime theme switch (direct C++ & script transaction)
        // --------------------------------------------------------------------
        OK(SwitchRuntimeUiTheme(app, StringView("amber_rpg")));
        CHECK(QueryRuntimeUiThemeState(app).activeThemeId.Equals(StringView("amber_rpg")));
        const ui::UiThemeColor expectedAmberBg{0x2Au, 0x1Fu, 0x14u, 0xFFu};
        CHECK(QueryRuntimeUiThemeColor(app, StringView("color.panel.bg")).Value() == expectedAmberBg);
        OK(g_observedStack->GetModelText(StringView("theme"), StringView("color_panel_bg"), modelBg));
        CHECK(modelBg.Equals(StringView("#2a1f14ff")));

        // Script transactional theme switch to high_contrast
        host.mode = UiScriptTestHost::Mode::SwitchThemeOk;
        host.themeTarget = StringView("high_contrast");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(QueryRuntimeUiThemeState(app).activeThemeId.Equals(StringView("high_contrast")));
        const ui::UiThemeColor expectedHcBg{0x00u, 0x00u, 0x00u, 0xFFu};
        CHECK(QueryRuntimeUiThemeColor(app, StringView("color.panel.bg")).Value() == expectedHcBg);
        CHECK(fabsf(QueryRuntimeUiThemeSpacing(app, StringView("spacing.panel")).Value() - 18.0f) < 0.01f);
        CHECK(fabsf(QueryRuntimeUiThemeFontScale(app, StringView("font.scale.title")).Value() - 1.35f) < 0.01f);
        OK(app.RenderFrame());
        dev.CompleteAllSubmissions();

        // --------------------------------------------------------------------
        // 4. Toast ticking on uiUnscaledDt, pause during modal, & script ops
        // --------------------------------------------------------------------
        ui::UiToastConfig toastCfg{};
        toastCfg.maxVisible = 2u;
        toastCfg.maxQueued = 4u;
        toastCfg.overflowPolicy = ui::UiToastQueuePolicy::DropOldestLowestPriority;
        toastCfg.pauseTimersDuringModal = true;
        OK(ConfigureRuntimeUiToastQueue(app, toastCfg));

        ui::UiToastDesc t1{};
        t1.title = StringView("Quest");
        t1.message = StringView("Stage Started");
        t1.durationSeconds = 0.5f;
        t1.priority = ui::UiToastPriority::Normal;
        const Result<uint64_t> t1Id = EnqueueRuntimeUiToast(app, t1);
        CHECK(t1Id.IsOk() && t1Id.Value() > 0u);

        // Script transactional toast enqueue + a queued 3rd toast
        host.mode = UiScriptTestHost::Mode::EnqueueToast;
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();

        ui::UiToastDesc t3{};
        t3.title = StringView("Tip");
        t3.message = StringView("Queued Tip");
        t3.durationSeconds = 2.0f;
        t3.priority = ui::UiToastPriority::Low;
        const Result<uint64_t> t3Id = EnqueueRuntimeUiToast(app, t3);
        CHECK(t3Id.IsOk());
        CHECK(QueryRuntimeUiToastStats(app).activeVisibleCount == 2u);
        CHECK(QueryRuntimeUiToastStats(app).queuedCount == 1u);

        // Pause gameplay: toasts MUST still tick on uiUnscaledDt!
        app.SetPaused(true);
        for (int i = 0; i < 4; ++i) {
            OK(app.AdvanceFrame(0.05));
            dev.CompleteAllSubmissions();
        }
        ui::UiToastEntry visBeforeModal[2]{};
        CHECK(QueryRuntimeUiVisibleToasts(app, Span<ui::UiToastEntry>(visBeforeModal, 2u)) == 2u);
        CHECK(visBeforeModal[0].remainingSeconds < 0.35f && visBeforeModal[0].remainingSeconds > 0.25f);

        // Open modal window: toast timers MUST pause while modal barrier is active!
        OK(app.PushUiWindow(StringView("pause_modal"), StringView(kModalOverlayRml), UiLayerMode::Modal));
        CHECK(app.HasActiveModalUiWindow());
        const float remAtModalOpen = visBeforeModal[0].remainingSeconds;
        for (int i = 0; i < 6; ++i) {
            OK(app.AdvanceFrame(0.1));
            dev.CompleteAllSubmissions();
        }
        ui::UiToastEntry visDuringModal[2]{};
        CHECK(QueryRuntimeUiVisibleToasts(app, Span<ui::UiToastEntry>(visDuringModal, 2u)) == 2u);
        CHECK(fabsf(visDuringModal[0].remainingSeconds - remAtModalOpen) < 0.001f);

        // Close modal: toast timers resume, t1 expires, queued t3 promotes!
        OK(app.CloseUiWindow(StringView("pause_modal")));
        CHECK(!app.HasActiveModalUiWindow());
        for (int i = 0; i < 8; ++i) {
            OK(app.AdvanceFrame(0.05));
            dev.CompleteAllSubmissions();
        }
        const ui::UiToastStats afterResumeStats = QueryRuntimeUiToastStats(app);
        CHECK(afterResumeStats.expiredCount >= 1u);
        CHECK(afterResumeStats.queuedCount == 0u);
        CHECK(afterResumeStats.activeVisibleCount == 2u);

        // Unpause and dismiss one toast via script transaction
        app.SetPaused(false);
        ui::UiToastEntry visNow[2]{};
        CHECK(QueryRuntimeUiVisibleToasts(app, Span<ui::UiToastEntry>(visNow, 2u)) == 2u);
        host.mode = UiScriptTestHost::Mode::DismissToastById;
        host.dismissToastId = static_cast<int32_t>(visNow[0].toastId);
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(QueryRuntimeUiToastStats(app).activeVisibleCount == 1u);
        CHECK(QueryRuntimeUiToastStats(app).dismissedCount == 1u);

        // --------------------------------------------------------------------
        // 5. Tab group, Virtualized List (2,000 items), & Confirm Dialog Guard
        // --------------------------------------------------------------------
        OK(app.PushUiWindow(StringView("tabs_win"), StringView(kTabbedWinRml), UiLayerMode::Overlay));
        ui::UiTabDesc tabDefs[2]{};
        tabDefs[0].tabId = StringView("inv");
        tabDefs[0].triggerElementId = StringView("tab_btn_inv");
        tabDefs[0].panelElementId = StringView("panel_inv");
        tabDefs[0].defaultFocusElementId = StringView("inv_focus");
        tabDefs[1].tabId = StringView("stats");
        tabDefs[1].triggerElementId = StringView("tab_btn_stats");
        tabDefs[1].panelElementId = StringView("panel_stats");
        tabDefs[1].defaultFocusElementId = StringView("stats_focus");
        ui::UiTabGroupDesc tabGroup{};
        tabGroup.windowId = StringView("tabs_win");
        tabGroup.groupId = StringView("main_tabs");
        tabGroup.tabs = Span<const ui::UiTabDesc>(tabDefs, 2u);
        tabGroup.initialTabIndex = 0u;
        OK(RegisterRuntimeUiTabGroup(app, tabGroup));
        CHECK(QueryRuntimeUiTabGroupState(app, StringView("tabs_win"), StringView("main_tabs")).Value().activeTabIndex == 0u);

        // Switch tab via script transaction
        host.mode = UiScriptTestHost::Mode::SelectStatsTab;
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        const ui::UiTabGroupState tabSt =
            QueryRuntimeUiTabGroupState(app, StringView("tabs_win"), StringView("main_tabs")).Value();
        CHECK(tabSt.activeTabIndex == 1u && tabSt.activeTabId.Equals(StringView("stats")));

        // Virtualized list: 2,000 items with bounded 16-row recycled pool
        VirtualListProviderState vlState{};
        const Result<uint32_t> listIdRes = CreateRuntimeUiVirtualList(
            app, StringView("inv_vlist"), 320.0f, 32.0f, 2000u, 2u, 16u, &ProvideVirtualItem, &vlState, true);
        CHECK(listIdRes.IsOk() && listIdRes.Value() > 0u);
        const uint32_t listId = listIdRes.Value();
        const ui::UiVirtualListRange r0 = QueryRuntimeUiVirtualListRange(app, listId).Value();
        CHECK(r0.totalItemCount == 2000u && r0.poolCapacity == 16u && r0.activeSlotCount <= 16u);
        CHECK(vlState.calls > 0u && vlState.calls <= 16u);

        const Result<uint32_t> scrollWrites = ScrollRuntimeUiVirtualList(app, listId, 32000.0f);
        CHECK(scrollWrites.IsOk() && scrollWrites.Value() > 0u);
        const ui::UiVirtualListRange r1 = QueryRuntimeUiVirtualListRange(app, listId).Value();
        CHECK(r1.visibleStart == 1000u && r1.activeSlotCount <= 16u);
        const ui::UiVirtualListStats vStats = QueryRuntimeUiVirtualListStats(app, listId).Value();
        CHECK(vStats.peakActiveSlots <= 16u && vStats.scrollUpdates >= 1u);

        // Confirm dialog with 0.3s arm delay ticked on uiUnscaledDt
        ui::UiConfirmDialogDesc confirmDesc{};
        confirmDesc.windowDesc.windowId = StringView("confirm_reset");
        confirmDesc.windowDesc.mode = ui::UiWindowMode::Modal;
        confirmDesc.windowDesc.rmlContent = StringView(kConfirmDialogRml);
        confirmDesc.windowDesc.isInlineRml = true;
        confirmDesc.confirmElementId = StringView("btn_confirm");
        confirmDesc.cancelElementId = StringView("btn_cancel");
        confirmDesc.requestTag = 777u;
        confirmDesc.confirmArmDelaySeconds = 0.3f;
        OK(PushRuntimeUiConfirmDialog(app, confirmDesc));
        CHECK(app.HasActiveModalUiWindow());
        CHECK(!IsRuntimeUiConfirmDialogArmed(app, StringView("confirm_reset")));
        for (int i = 0; i < 4; ++i) {
            OK(app.AdvanceFrame(0.1));
            dev.CompleteAllSubmissions();
        }
        CHECK(IsRuntimeUiConfirmDialogArmed(app, StringView("confirm_reset")));

        // --------------------------------------------------------------------
        // 6. Clean World Restart & Full Shutdown (0 leaks)
        // --------------------------------------------------------------------
        OK(app.Restart());
        dev.CompleteAllSubmissions();

        // Active theme persists cleanly; no pending switch
        CHECK(QueryRuntimeUiThemeState(app).activeThemeId.Equals(StringView("high_contrast")));
        CHECK(!QueryRuntimeUiThemeState(app).hasPendingSwitch);
        // Transient toasts cleared cleanly
        const ui::UiToastStats postRestartToasts = QueryRuntimeUiToastStats(app);
        CHECK(postRestartToasts.activeVisibleCount == 0u && postRestartToasts.queuedCount == 0u);
        // Pending confirm dialog closed cleanly & modal barrier released, while HUD remains live!
        CHECK(!app.HasActiveModalUiWindow());
        const ui::UiConfirmDialogResult lastConfirm = QueryLastRuntimeUiConfirmDialogResult(app);
        CHECK(lastConfirm.requestTag == 777u && lastConfirm.outcome == ui::UiConfirmOutcome::ClosedExternally);
        CHECK(g_observedStack->IsWindowAlive(StringView("hud")));
        CHECK(g_observedStack->IsWindowElementHitTarget(StringView("hud"), StringView("btn_hud_ok")));
        // Tracked tab group & world-scoped virtualized list cleanly reset on world restart
        CHECK(QueryRuntimeUiTabGroupState(app, StringView("tabs_win"), StringView("main_tabs")).Code() ==
              ErrorCode::NotFound);
        CHECK(QueryRuntimeUiVirtualListRange(app, listId).Code() == ErrorCode::NotFound);

        // Re-create a virtual list + toast after restart to verify full Shutdown cleans up everything cleanly!
        const Result<uint32_t> listId2 = CreateRuntimeUiVirtualList(
            app, StringView("inv_vlist_2"), 320.0f, 32.0f, 1000u, 2u, 16u, &ProvideVirtualItem, &vlState, false);
        CHECK(listId2.IsOk());
        CHECK(EnqueueRuntimeUiToast(app, t1).IsOk());
        OK(app.RenderFrame());
        dev.CompleteAllSubmissions();

        app.Shutdown();
        CHECK(dev.WaitIdle().IsOk() && dev.Stats().liveResources == 0u);
    }

    // ------------------------------------------------------------------------
    // 7. Startup invalid defaultTheme preserves fallback "default" theme & HUD
    // ------------------------------------------------------------------------
    {
        UiScriptTestHost host{};
        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.device = &dev;
        cfg.scriptHost = &host;
        cfg.gameId = StringView("ui_comp_fallback");
        cfg.buildId = StringView("w2-ui-comp-2");
        cfg.sessionId = 9102u;
        cfg.initialSceneName = StringView("stage_01");
        cfg.initialLocale = StringView("en-US");
        cfg.width = 640u;
        cfg.height = 384u;
        cfg.enableUi = true;
        cfg.headless = false;
        cfg.workerThreadCount = 0u;
        cfg.simulationMode = SimulationMode::ScriptDriven;
        cfg.simulationModeExplicit = true;
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
        cfg.rmlOverrideUtf8 = StringView(kThemedHudRml);
        cfg.rcssOverrideUtf8 = StringView(kThemedHudRcss);
        cfg.configureHud = &ConfigureThemedHud;

        StartupThemeMountCtx badCtx{};
        badCtx.projectJson = StringView("{\"ui\":{\"defaultTheme\":\"unknown_startup_theme\"}}");
        badCtx.rejectOnError = false; // Host logs & proceeds with rolled-back fallback theme!

        g_observedStack = nullptr;
        OK(app.InitializeWithPackage(cfg, &MountStartupThemeHook, &badCtx));
        CHECK(QueryRuntimeUiThemeState(app).activeThemeId.Equals(StringView("default")));
        CHECK(!QueryRuntimeUiThemeState(app).hasPendingSwitch);
        CHECK(g_observedStack != nullptr && g_observedStack->IsWindowAlive(StringView("hud")));
        CHECK(g_observedStack->IsWindowElementHitTarget(StringView("hud"), StringView("btn_hud_ok")));
        OK(app.RenderFrame());
        dev.CompleteAllSubmissions();

        app.Shutdown();
        CHECK(dev.WaitIdle().IsOk() && dev.Stats().liveResources == 0u);
    }

    devRes.Value().Reset();
    return true;
}

} // namespace

int main() {
    HeapAllocator heap;
    if (!RunRuntimeUiComponentsTests(heap)) {
        return 1;
    }
    if (heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u || heap.InvalidDeallocationCount() != 0u) {
        fprintf(stderr, "LEAK activeCount=%llu activeBytes=%llu invalidDealloc=%llu\n",
                static_cast<unsigned long long>(heap.ActiveCount()),
                static_cast<unsigned long long>(heap.ActiveBytes()),
                static_cast<unsigned long long>(heap.InvalidDeallocationCount()));
        return 2;
    }
    puts("PASS runtime_ui_components (themes, rollback, toasts, tabs, confirm, vlist, restart, 0 leaks)");
    return 0;
}
