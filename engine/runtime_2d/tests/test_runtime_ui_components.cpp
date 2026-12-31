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
#include "graphics2d.hpp"
#include "memory/allocator.hpp"
#include "runtime_app.hpp"
#include "script_world_api.hpp"
#include "sequence/array.hpp"
#include "text/string.hpp"
#include "ui_dom.hpp"
#include "ui_system.hpp"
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

// Wave 5: Safe Rich-Text & Managed Virtualized Chat Log facade functions (runtime_app_ui_assets.cpp).
[[nodiscard]] Result<void> SetRuntimeUiRichText(Runtime2DApp& app, StringView windowId, StringView elementId,
                                                StringView markupUtf8,
                                                const ui::UiRichTextParseOptions* options = nullptr) noexcept;
[[nodiscard]] Result<uint32_t> CreateRuntimeUiChatLog(Runtime2DApp& app, StringView modelName, uint32_t maxMessages,
                                                      uint32_t maxInputHistory, float viewportHeightPx,
                                                      float rowStridePx, uint32_t overscanRows, uint32_t maxPoolRows,
                                                      uint32_t initialChannelMask = 0xFFFFFFFFu,
                                                      bool worldScoped = true) noexcept;
[[nodiscard]] Result<void> DestroyRuntimeUiChatLog(Runtime2DApp& app, uint32_t chatLogId) noexcept;
[[nodiscard]] Result<uint64_t> PushRuntimeUiChatMessage(Runtime2DApp& app, uint32_t chatLogId, uint32_t channelBit,
                                                        StringView sender, StringView rawText,
                                                        uint64_t timestampMs = 0u) noexcept;
[[nodiscard]] Result<void> ClearRuntimeUiChatLog(Runtime2DApp& app, uint32_t chatLogId) noexcept;
[[nodiscard]] Result<void> SetRuntimeUiChatChannelFilter(Runtime2DApp& app, uint32_t chatLogId,
                                                         uint32_t channelMask) noexcept;
[[nodiscard]] Result<void> ScrollRuntimeUiChatLog(Runtime2DApp& app, uint32_t chatLogId, float offsetOrDeltaPx,
                                                  bool relative = false) noexcept;
[[nodiscard]] Result<void> PinRuntimeUiChatLogBottom(Runtime2DApp& app, uint32_t chatLogId) noexcept;
[[nodiscard]] Result<void> PushRuntimeUiChatHistory(Runtime2DApp& app, uint32_t chatLogId,
                                                    StringView utf8Text) noexcept;
[[nodiscard]] Result<bool> RecallRuntimeUiChatHistoryPrev(Runtime2DApp& app, uint32_t chatLogId,
                                                          StringView currentInput,
                                                          ui::UiFixedText<256>& outText) noexcept;
[[nodiscard]] Result<bool> RecallRuntimeUiChatHistoryNext(Runtime2DApp& app, uint32_t chatLogId,
                                                          ui::UiFixedText<256>& outText) noexcept;
[[nodiscard]] Result<ui::UiChatLogStats> QueryRuntimeUiChatLogStats(const Runtime2DApp& app,
                                                                    uint32_t chatLogId) noexcept;
[[nodiscard]] Result<ui::UiVirtualListRange> QueryRuntimeUiChatLogRange(const Runtime2DApp& app,
                                                                        uint32_t chatLogId) noexcept;
[[nodiscard]] Result<ui::UiChatMessage> QueryRuntimeUiChatMessage(const Runtime2DApp& app, uint32_t chatLogId,
                                                                  uint32_t filteredIndex) noexcept;

// Wave 5: Script-managed chat log query/history helpers (runtime_ui_transaction.cpp).
[[nodiscard]] Result<ui::UiChatLogStats> QueryScriptUiChatLogStats(const Runtime2DApp& app, StringView chatId) noexcept;
[[nodiscard]] Result<ui::UiVirtualListRange> QueryScriptUiChatLogRange(const Runtime2DApp& app,
                                                                       StringView chatId) noexcept;
[[nodiscard]] Result<ui::UiChatMessage> QueryScriptUiChatMessage(const Runtime2DApp& app, StringView chatId,
                                                                 uint32_t filteredIndex) noexcept;
[[nodiscard]] Result<bool> RecallScriptUiChatHistoryPrev(Runtime2DApp& app, StringView chatId, StringView currentInput,
                                                         ui::UiFixedText<256>& outText) noexcept;
[[nodiscard]] Result<bool> RecallScriptUiChatHistoryNext(Runtime2DApp& app, StringView chatId,
                                                         ui::UiFixedText<256>& outText) noexcept;

// CORE-49: Unified {Theme, Font, Atlas} atomic UI hot-reload coordinator & render diagnostics (runtime_app_ui_assets.cpp).
[[nodiscard]] Result<uint64_t> BeginRuntimeUiAssetHotReloadBatch(
    Runtime2DApp& app, StringView themeConfigJsonUtf8, StringView targetThemeId, StringView fontFamily,
    Span<const uint8_t> fontBytes, uint16_t fontWeight, bool fontItalic, bool fontFallback,
    ui::IGlyphRasterizer* candidateRasterizer, Span<const StringView> atlasPaths, Span<const uint32_t> atlasWidths,
    Span<const uint32_t> atlasHeights, Span<const Span<const uint8_t>> atlasRgbaSpans,
    Span<const StringView> retireAtlasPaths) noexcept;
[[nodiscard]] Result<void> CommitRuntimeUiAssetHotReloadBatch(Runtime2DApp& app, uint64_t batchTicket) noexcept;
[[nodiscard]] Result<void> RollbackRuntimeUiAssetHotReloadBatch(Runtime2DApp& app, uint64_t batchTicket) noexcept;
[[nodiscard]] Result<void> ApplyRuntimeUiAssetHotReloadBatch(
    Runtime2DApp& app, StringView themeConfigJsonUtf8, StringView targetThemeId, StringView fontFamily,
    Span<const uint8_t> fontBytes, uint16_t fontWeight, bool fontItalic, bool fontFallback,
    ui::IGlyphRasterizer* candidateRasterizer, Span<const StringView> atlasPaths, Span<const uint32_t> atlasWidths,
    Span<const uint32_t> atlasHeights, Span<const Span<const uint8_t>> atlasRgbaSpans,
    Span<const StringView> retireAtlasPaths) noexcept;
[[nodiscard]] ui::UiRenderStats QueryRuntimeUiRenderStats(const Runtime2DApp& app) noexcept;
[[nodiscard]] int32_t QueryRuntimeUiPrimaryFontVersion(const Runtime2DApp& app, int32_t pixelSize) noexcept;
[[nodiscard]] Result<void> RegisterRuntimeUiTextureAsset(Runtime2DApp& app, StringView path, uint32_t width,
                                                         uint32_t height, Span<const uint8_t> rgbaPixels) noexcept;
void UnregisterRuntimeUiTextureAsset(Runtime2DApp& app, StringView path) noexcept;
[[nodiscard]] uint64_t QueryRuntimeUiLastFrameDrawSignature(const Runtime2DApp& app, uint32_t* outDrawCount,
                                                            uint64_t* outFirstImageTexHandle) noexcept;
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
        ObserveFeedbackOnly,
        ConfirmPushScript,
        ConfirmPushInvalidArmDelay,
        ConfirmPushDuplicate,
        ConfirmPushThenFailStep,
        ConfirmDismissById,
        ConfirmDismissTopBool,
        ConfirmDismissInvalidId,
        ConfirmPushAndDismissSameStep,
        VListCreateInvalidPoolCap,
        VListCreateInvalidStride,
        VListCreate10K,
        VListScrollAbs,
        VListScrollBy,
        VListScrollTo,
        VListSelect,
        VListSetCount,
        VListBatchThenNonFiniteScroll,
        VListScrollInf,
        VListScrollToOutOfRange,
        VListSelectOutOfRange,
        VListDestroy,
        RichTextSet,
        RichTextSetThenFailStep,
        ChatCreate,
        ChatPush,
        ChatFilter,
        ChatScroll,
        ChatHistoryPush,
        ChatClear,
        ChatDestroy,
        ChatBatchThenNonFiniteScroll,
        ChatCreateAndPushThenFailStep,
    };

    Mode mode = Mode::Idle;
    StringView themeTarget{};
    int32_t dismissToastId = 0;
    StringView payloadArg{};
    StringView observeVListId{};

    // Script-observed state feedback snapshots captured inside StepWorld()
    ScriptUiStateFeedback observedUiState{};
    bool observedVListOk = false;
    ErrorCode observedVListErr = ErrorCode::Ok;
    ScriptUiVirtualListRangeFeedback observedVListRange{};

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

    void CaptureFeedback(const IScriptWorldContext& world) noexcept {
        observedUiState = world.QueryUiStateFeedback();
        observedVListOk = false;
        observedVListErr = ErrorCode::Ok;
        observedVListRange = ScriptUiVirtualListRangeFeedback{};
        if (!observeVListId.IsEmpty()) {
            const Result<ScriptUiVirtualListRangeFeedback> vr = world.QueryUiVirtualListRange(observeVListId);
            if (vr.IsOk()) {
                observedVListOk = true;
                observedVListRange = vr.Value();
            } else {
                observedVListErr = vr.Code();
            }
        }
    }

    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        CaptureFeedback(world);
        const Mode activeMode = mode;
        mode = Mode::Idle;
        switch (activeMode) {
            case Mode::Idle:
            case Mode::ObserveFeedbackOnly:
                return Result<void>::Success();
            case Mode::SwitchThemeOk:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("theme.switch"), themeTarget);
            case Mode::SwitchThemeInvalid:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("theme.switch"),
                                             StringView("does_not_exist"));
            case Mode::SwitchThemeThenFailStep: {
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
                return world.StageUiBindText(StringView("__nova_ui"), StringView("toast.enqueue"),
                                             StringView("Loot|Found Epic Sword|1.0|high|loot_sword"));
            case Mode::DismissToastById:
                return world.StageUiBindInt32(StringView("__nova_ui"), StringView("toast.dismiss"), dismissToastId);
            case Mode::ClearToasts:
                return world.StageUiBindBool(StringView("__nova_ui"), StringView("toast.clear"), true);
            case Mode::SelectStatsTab:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("tab.select"),
                                             StringView("tabs_win|main_tabs|stats"));
            case Mode::ConfirmPushScript:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("confirm.push"), payloadArg);
            case Mode::ConfirmPushInvalidArmDelay:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("confirm.push"),
                                             StringView("bad_confirm|Title|Body|Yes|No|-50"));
            case Mode::ConfirmPushDuplicate:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("confirm.push"),
                                             StringView("script_confirm|Dup|Dup Body|Yes|No|100"));
            case Mode::ConfirmPushThenFailStep: {
                const Result<void> r1 = world.StageUiBindText(
                    StringView("__nova_ui"), StringView("confirm.push"),
                    StringView("rolled_back_confirm|Rollback|Should not open|Ok|No|200|9901"));
                if (r1.IsErr()) {
                    return r1;
                }
                ScriptUiWindowCommand badClose{};
                badClose.kind = ScriptUiWindowCommandKind::Close;
                badClose.windowId = StringView("nonexistent_window");
                return world.StageUiWindowCommand(badClose);
            }
            case Mode::ConfirmDismissById:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("confirm.dismiss"), payloadArg);
            case Mode::ConfirmDismissTopBool:
                return world.StageUiBindBool(StringView("__nova_ui"), StringView("confirm.dismiss"), true);
            case Mode::ConfirmDismissInvalidId:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("confirm.dismiss"), payloadArg);
            case Mode::ConfirmPushAndDismissSameStep: {
                const Result<void> r1 = world.StageUiBindText(
                    StringView("__nova_ui"), StringView("confirm.push"),
                    StringView("ephemeral_confirm|Temp|Auto cancel|Ok|Cancel|100|8802"));
                if (r1.IsErr()) {
                    return r1;
                }
                return world.StageUiBindText(StringView("__nova_ui"), StringView("confirm.dismiss"),
                                             StringView("ephemeral_confirm"));
            }
            case Mode::VListCreateInvalidPoolCap:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.create"),
                                             StringView("too_big_pool|320|32|10000|2|65"));
            case Mode::VListCreateInvalidStride:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.create"),
                                             StringView("bad_stride|320|0|10000|2|16"));
            case Mode::VListCreate10K:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.create"), payloadArg);
            case Mode::VListScrollAbs:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.scroll"), payloadArg);
            case Mode::VListScrollBy:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.scroll"), payloadArg);
            case Mode::VListScrollTo:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.scroll_to"), payloadArg);
            case Mode::VListSelect:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.select"), payloadArg);
            case Mode::VListSetCount:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.set_count"), payloadArg);
            case Mode::VListBatchThenNonFiniteScroll: {
                Result<void> r = world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.set_count"),
                                                       StringView("inv_10k|10000"));
                if (r.IsErr()) return r;
                r = world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.scroll"),
                                          StringView("inv_10k|32000"));
                if (r.IsErr()) return r;
                r = world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.select"),
                                          StringView("inv_10k|1005"));
                if (r.IsErr()) return r;
                return world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.scroll"),
                                             StringView("inv_10k|NaN"));
            }
            case Mode::VListScrollInf:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.scroll"),
                                             StringView("inv_10k|-inf"));
            case Mode::VListScrollToOutOfRange:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.scroll_to"),
                                             StringView("inv_10k|99999|top"));
            case Mode::VListSelectOutOfRange:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.select"),
                                             StringView("inv_10k|99999"));
            case Mode::VListDestroy:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.destroy"), payloadArg);
            case Mode::RichTextSet:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("richtext.set"), payloadArg);
            case Mode::RichTextSetThenFailStep: {
                Result<void> r =
                    world.StageUiBindText(StringView("__nova_ui"), StringView("richtext.set"), payloadArg);
                if (r.IsErr()) return r;
                ScriptUiWindowCommand badClose{};
                badClose.kind = ScriptUiWindowCommandKind::Close;
                badClose.windowId = StringView("no_such_window_rt");
                return world.StageUiWindowCommand(badClose);
            }
            case Mode::ChatCreate:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("chat.create"), payloadArg);
            case Mode::ChatPush:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("chat.push"), payloadArg);
            case Mode::ChatFilter:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("chat.filter"), payloadArg);
            case Mode::ChatScroll:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("chat.scroll"), payloadArg);
            case Mode::ChatHistoryPush:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("chat.history_push"), payloadArg);
            case Mode::ChatClear:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("chat.clear"), payloadArg);
            case Mode::ChatDestroy:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("chat.destroy"), payloadArg);
            case Mode::ChatBatchThenNonFiniteScroll: {
                Result<void> r = world.StageUiBindText(StringView("__nova_ui"), StringView("chat.push"),
                                                       StringView("guild_chat|1|Alice|Should roll back"));
                if (r.IsErr()) return r;
                r = world.StageUiBindText(StringView("__nova_ui"), StringView("chat.filter"),
                                          StringView("guild_chat|2"));
                if (r.IsErr()) return r;
                r = world.StageUiBindText(StringView("__nova_ui"), StringView("chat.history_push"),
                                          StringView("guild_chat|/rollback_cmd"));
                if (r.IsErr()) return r;
                return world.StageUiBindText(StringView("__nova_ui"), StringView("chat.scroll"),
                                             StringView("guild_chat|NaN"));
            }
            case Mode::ChatCreateAndPushThenFailStep: {
                Result<void> r = world.StageUiBindText(StringView("__nova_ui"), StringView("chat.create"),
                                                       StringView("ephemeral_chat|32|120|24|8|4|0xFFFFFFFF|1"));
                if (r.IsErr()) return r;
                r = world.StageUiBindText(StringView("__nova_ui"), StringView("chat.push"),
                                          StringView("ephemeral_chat|1|Bob|Never committed"));
                if (r.IsErr()) return r;
                ScriptUiWindowCommand badClose{};
                badClose.kind = ScriptUiWindowCommandKind::Close;
                badClose.windowId = StringView("nonexistent_chat_win");
                return world.StageUiWindowCommand(badClose);
            }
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

bool RunWindowLocaleTransaction(HeapAllocator& heap) noexcept {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto device = rhi::NullDevice::Create(heap.Context(), desc);
    CHECK(device.IsOk());
    UiScriptTestHost host{};
    Runtime2DApp app;
    ProjectConfig cfg{};
    cfg.allocator = heap.Context();
    cfg.device = device.Value().Get();
    cfg.scriptHost = &host;
    cfg.gameId = StringView("window_locale");
    cfg.initialSceneName = StringView("stage_01");
    cfg.initialLocale = StringView("en-US");
    cfg.enableUi = true;
    cfg.headless = false;
    cfg.workerThreadCount = 0u;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
    cfg.configureHud = &ConfigureThemedHud;
    cfg.rmlOverrideUtf8 = StringView(kThemedHudRml);
    cfg.rcssOverrideUtf8 = StringView(kThemedHudRcss);
    const InitialLocaleCsv tables[] = {
        {"en-US", "key,text,args,note\nshop.title,Store,,\nshop.buy,Buy,,\n"},
        {"fr-CA", "key,text,args,note\nshop.title,Boutique,,\n"},
        {"fr-FR", "key,text,args,note\nshop.buy,Acheter,,\n"},
        {"de-DE", "key,text,args,note\nshop.buy,Kaufen,,\n"},
        {"de-AT", "key,text,args,note\nshop.cart,Warenkorb,,\n"},
        {"de-CH", "key,text,args,note\nshop.title,Laden,,\n"},
    };
    const ProjectLocaleFallback edges[] = {{"de-DE", "de-AT"}, {"fr-CA", "fr-FR"}};
    cfg.initialLocaleTables = {tables, 6u};
    cfg.localeFallbacks = {edges, 2u};
    g_observedStack = nullptr;
    OK(app.Initialize(cfg));
    CHECK(g_observedStack != nullptr);
    auto& stack = *g_observedStack;
    const StringView original(
        "<rml><head></head><body><div id=\"name\" data-l10n=\"shop.title\">placeholder</div></body></rml>");
    OK(app.PushUiWindow("shop", original, UiLayerMode::Overlay));
    OK(stack.BindModelLocalizedText("cart", "label", "shop.buy"));
    ui::UiFixedText<256> text{};
    OK(stack.GetWindowElementText("shop", "name", text));
    CHECK(text.Equals("Store"));
    OK(stack.GetModelText("cart", "label", text));
    CHECK(text.Equals("Buy"));
    const uint64_t generation = app.LocaleGeneration();
    const uint64_t epoch = stack.GetTextureInvalidationEpoch();
    const auto stats = stack.GetStats();

    // Missing in both the target and its fallback. No consumer may publish.
    CHECK(app.SetLocale("de-DE").Code() == ErrorCode::NotFound);
    // A valid element translation must stay staged when the subsequent model lookup fails.
    CHECK(app.SetLocale("de-CH").Code() == ErrorCode::NotFound);
    UiWindowLocaleReloadItem reload{};
    reload.windowId = "shop";
    reload.reloadDocument = true;
    reload.rmlContent = "<rml><head></head><body><p data-i18n=\"shop.missing\">bad</p></body></rml>";
    CHECK(app.SetLocaleWithWindowOverrides("fr-CA", {&reload, 1u}).Code() == ErrorCode::NotFound);
    CHECK(stack.GetStats().localeRefreshFailures == stats.localeRefreshFailures + 3u);
    // Span normalizes null data to an empty list. Translation failures still propagate.
    CHECK(app.SetLocaleWithWindowOverrides("de-DE", {nullptr, 1u}).Code() == ErrorCode::NotFound);
    reload.requiredHitElementIds = {nullptr, 1u};
    CHECK(app.SetLocaleWithWindowOverrides("fr-CA", {&reload, 1u}).Code() == ErrorCode::NotFound);
    const StringView tooManyTargets[9]{};
    reload.requiredHitElementIds = {tooManyTargets, 9u};
    CHECK(app.SetLocaleWithWindowOverrides("fr-CA", {&reload, 1u}).Code() == ErrorCode::OutOfCapacity);
    reload.requiredHitElementIds = {};
    CHECK(!stack.HasPendingLocaleRefresh() && stack.GetTextureInvalidationEpoch() == epoch);
    CHECK(stack.GetStats().localeRefreshSuccesses == stats.localeRefreshSuccesses);
    CHECK(app.LocaleGeneration() == generation && app.WindowStackLocaleAppliedGeneration() == generation);
    CHECK(stack.GetActiveLocaleTag() == StringView("en-US") && stack.GetActiveLocaleGeneration() == generation);
    CHECK(strcmp(app.Snapshot().activeLocale, "en-US") == 0);
    CHECK(app.GetLocalizedText("shop.title") == StringView("Store"));
    OK(stack.GetWindowElementText("shop", "name", text));
    CHECK(text.Equals("Store"));
    OK(stack.GetModelText("cart", "label", text));
    CHECK(text.Equals("Buy"));

    OK(app.SetLocale("fr-CA"));
    CHECK(stack.GetStats().localeRefreshSuccesses == stats.localeRefreshSuccesses + 1u);
    CHECK(stack.GetActiveLocaleGeneration() == app.LocaleGeneration() && app.LocaleGeneration() > generation);
    OK(stack.GetWindowElementText("shop", "name", text));
    CHECK(text.Equals("Boutique"));
    OK(stack.GetModelText("cart", "label", text));
    CHECK(text.Equals("Acheter"));
    reload.rmlContent = original;
    OK(app.SetLocaleWithWindowOverrides("en-US", {&reload, 1u}));
    OK(stack.GetWindowElementText("shop", "name", text));
    CHECK(text.Equals("Store"));
    app.Shutdown();
    g_observedStack = nullptr;
    CHECK(device.Value()->WaitIdle().IsOk() && device.Value()->Stats().liveResources == 0u);
    puts("PASS runtime_window_locale (DOM, model, override, fallback, rollback and retry)");
    return true;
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
        // CORE-49 G-01a: failed MountRuntimeUiThemeConfigJson MUST unregister newlyRegistered themes!
        CHECK(MountRuntimeUiThemeConfigJson(
                  app, StringView("{\"ui\":{\"defaultTheme\":\"bad_rcss\",\"themes\":[{\"id\":\"bad_rcss\","
                                  "\"stylesheet\":\"missing_file.rcss\",\"inlineStylesheet\":false,"
                                  "\"tokens\":[{\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#112233ff\"},"
                                  "{\"name\":\"color.text.primary\",\"kind\":\"color\",\"value\":\"#ffffffff\"},"
                                  "{\"name\":\"spacing.panel\",\"kind\":\"spacing\",\"value\":10},"
                                  "{\"name\":\"spacing.gap\",\"kind\":\"spacing\",\"value\":8},"
                                  "{\"name\":\"font.scale.title\",\"kind\":\"fontScale\",\"value\":1.0}]}]}}"))
                  .IsErr());
        CHECK(QueryRuntimeUiThemeState(app).registeredThemeCount == beforeInvalid.registeredThemeCount);

        CHECK(MountRuntimeUiThemeConfigJson(
                  app, StringView("{\"ui\":{\"defaultTheme\":\"incomplete_toks\",\"themes\":[{\"id\":\"incomplete_toks\","
                                  "\"tokens\":[{\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#112233ff\"}]}]}}"))
                  .Code() == ErrorCode::NotFound);
        CHECK(QueryRuntimeUiThemeState(app).registeredThemeCount == beforeInvalid.registeredThemeCount);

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
        // 5b. Wave 3: Script-Driven confirm.push / confirm.dismiss & Feedback
        // --------------------------------------------------------------------
        // Close direct confirm dialog before exercising script-driven confirm bridge.
        OK(app.CloseUiWindow(StringView("confirm_reset")));
        CHECK(!app.HasActiveModalUiWindow());

        // Invalid armDelayMs fails closed in prepare with zero UI mutation.
        host.mode = UiScriptTestHost::Mode::ConfirmPushInvalidArmDelay;
        CHECK(app.StepFixedTicks(1u).IsErr());
        CHECK(!app.HasActiveModalUiWindow());

        // Valid confirm.push followed by failing step op rolls back atomically.
        host.mode = UiScriptTestHost::Mode::ConfirmPushThenFailStep;
        CHECK(app.StepFixedTicks(1u).IsErr());
        CHECK(!app.HasActiveModalUiWindow());
        CHECK(!g_observedStack->IsWindowAlive(StringView("rolled_back_confirm")));

        // Same-step confirm.push + confirm.dismiss cancels cleanly without leaving modal open.
        host.mode = UiScriptTestHost::Mode::ConfirmPushAndDismissSameStep;
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(!app.HasActiveModalUiWindow());
        CHECK(!g_observedStack->IsWindowAlive(StringView("ephemeral_confirm")));

        // Script-driven confirm.push with XML-escaped body & 300ms arm delay.
        host.mode = UiScriptTestHost::Mode::ConfirmPushScript;
        host.payloadArg = StringView("script_confirm|Delete Save?|Erase slot <1> & reset?|Delete|Keep|300|8801");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(app.HasActiveModalUiWindow());
        CHECK(g_observedStack->IsWindowAlive(StringView("script_confirm")));
        CHECK(!IsRuntimeUiConfirmDialogArmed(app, StringView("script_confirm")));
        ui::UiFixedText<256> escapedBody{};
        OK(g_observedStack->GetWindowElementText(StringView("script_confirm"), StringView("confirm_body"), escapedBody));
        CHECK(escapedBody.Equals(StringView("Erase slot <1> & reset?")));
        CHECK(g_observedStack->IsWindowElementHitTarget(StringView("script_confirm"), StringView("btn_confirm")));
        CHECK(g_observedStack->IsWindowElementHitTarget(StringView("script_confirm"), StringView("btn_cancel")));

        // Host & script read-only state feedback both observe active theme, toast count, and pending confirm.
        const ScriptUiStateFeedback hostFbPending = QueryScriptUiStateFeedback(app);
        CHECK(hostFbPending.ActiveThemeId() == StringView("high_contrast"));
        CHECK(hostFbPending.activeToastCount == 1u);
        CHECK(hostFbPending.hasActiveConfirmDialog && !hostFbPending.activeConfirmArmed);
        CHECK(hostFbPending.lastConfirmResult.hasResult);
        CHECK(hostFbPending.lastConfirmResult.WindowId() == StringView("script_confirm"));
        CHECK(hostFbPending.lastConfirmResult.requestTag == 8801u);
        CHECK(hostFbPending.lastConfirmResult.outcome == ScriptUiConfirmOutcome::Pending);

        // Duplicate confirm.push and invalid confirm.dismiss fail closed while preserving live dialog.
        host.mode = UiScriptTestHost::Mode::ConfirmPushDuplicate;
        CHECK(app.StepFixedTicks(1u).IsErr());
        CHECK(g_observedStack->IsWindowAlive(StringView("script_confirm")));

        host.mode = UiScriptTestHost::Mode::ConfirmDismissInvalidId;
        host.payloadArg = StringView("hud"); // Non-confirm window must be rejected by confirm.dismiss!
        CHECK(app.StepFixedTicks(1u).IsErr());
        CHECK(g_observedStack->IsWindowAlive(StringView("script_confirm")));

        host.mode = UiScriptTestHost::Mode::ConfirmDismissInvalidId;
        host.payloadArg = StringView("no_such_confirm");
        CHECK(app.StepFixedTicks(1u).IsErr());
        CHECK(g_observedStack->IsWindowAlive(StringView("script_confirm")));

        // Advance uiUnscaledDt >= 0.3s so script confirm dialog becomes armed!
        for (int i = 0; i < 4; ++i) {
            OK(app.AdvanceFrame(0.1));
            dev.CompleteAllSubmissions();
        }
        CHECK(IsRuntimeUiConfirmDialogArmed(app, StringView("script_confirm")));
        CHECK(QueryScriptUiStateFeedback(app).activeConfirmArmed);

        // Script observer inside StepWorld sees armed confirm dialog + theme + toast count.
        host.mode = UiScriptTestHost::Mode::ObserveFeedbackOnly;
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(host.observedUiState.ActiveThemeId() == StringView("high_contrast"));
        CHECK(host.observedUiState.hasActiveConfirmDialog && host.observedUiState.activeConfirmArmed);
        CHECK(host.observedUiState.lastConfirmResult.requestTag == 8801u);

        // Script-driven confirm.dismiss by explicit windowId.
        host.mode = UiScriptTestHost::Mode::ConfirmDismissById;
        host.payloadArg = StringView("script_confirm");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(!app.HasActiveModalUiWindow());
        CHECK(!g_observedStack->IsWindowAlive(StringView("script_confirm")));
        const ScriptUiStateFeedback hostFbDismissed = QueryScriptUiStateFeedback(app);
        CHECK(!hostFbDismissed.hasActiveConfirmDialog);
        CHECK(hostFbDismissed.lastConfirmResult.hasResult);
        CHECK(hostFbDismissed.lastConfirmResult.requestTag == 8801u);
        CHECK(hostFbDismissed.lastConfirmResult.outcome == ScriptUiConfirmOutcome::ClosedExternally);

        // Script-driven confirm.push + confirm.dismiss(bool=true) topmost dismiss.
        host.mode = UiScriptTestHost::Mode::ConfirmPushScript;
        host.payloadArg = StringView("confirm_top_bool|Quit?|Leave stage?|0");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(app.HasActiveModalUiWindow());
        host.mode = UiScriptTestHost::Mode::ConfirmDismissTopBool;
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(!app.HasActiveModalUiWindow());
        CHECK(QueryScriptUiStateFeedback(app).lastConfirmResult.WindowId() == StringView("confirm_top_bool"));
        CHECK(QueryScriptUiStateFeedback(app).lastConfirmResult.outcome == ScriptUiConfirmOutcome::ClosedExternally);

        // --------------------------------------------------------------------
        // 5c. Wave 3: Script-Driven 10,000-Item vlist.* Lifecycle & Rollback
        // --------------------------------------------------------------------
        // Invalid pool capacity (> 64) and invalid stride (<= 0) fail closed in prepare.
        host.mode = UiScriptTestHost::Mode::VListCreateInvalidPoolCap;
        CHECK(app.StepFixedTicks(1u).IsErr());
        CHECK(QueryScriptUiStateFeedback(app).activeVirtualListCount == 0u);

        host.mode = UiScriptTestHost::Mode::VListCreateInvalidStride;
        CHECK(app.StepFixedTicks(1u).IsErr());
        CHECK(QueryScriptUiStateFeedback(app).activeVirtualListCount == 0u);

        // Create 10,000-item script virtualized list with bounded 16-row recycled pool.
        host.mode = UiScriptTestHost::Mode::VListCreate10K;
        host.payloadArg = StringView("inv_10k|320|32|10000|2|16");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(QueryScriptUiStateFeedback(app).activeVirtualListCount == 1u);

        const Result<ScriptUiVirtualListRangeFeedback> sv0Res =
            QueryScriptUiVirtualListRange(app, StringView("inv_10k"));
        CHECK(sv0Res.IsOk());
        const ScriptUiVirtualListRangeFeedback sv0 = sv0Res.Value();
        CHECK(sv0.ListId() == StringView("inv_10k"));
        CHECK(sv0.totalItemCount == 10000u);
        CHECK(sv0.firstVisible == 0u && sv0.visibleCount == 10u);
        CHECK(sv0.poolCapacity == 16u && sv0.activeSlotCount <= 16u && sv0.peakActiveSlots <= 16u);
        CHECK(sv0.selectedItemIndex == -1);

        // Verify DataModel mirror updated for pure RML data-model="inv_10k" binding.
        int32_t dmTotalCount = 0;
        int32_t dmVisibleCount = 0;
        OK(g_observedStack->GetModelInt32(StringView("inv_10k"), StringView("total_count"), dmTotalCount));
        OK(g_observedStack->GetModelInt32(StringView("inv_10k"), StringView("visible_count"), dmVisibleCount));
        CHECK(dmTotalCount == 10000 && dmVisibleCount == 10);

        // Absolute scroll to row 5000 (160000px), then relative scroll +320px (row 5010).
        host.mode = UiScriptTestHost::Mode::VListScrollAbs;
        host.payloadArg = StringView("inv_10k|160000");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        const ScriptUiVirtualListRangeFeedback sv1 = QueryScriptUiVirtualListRange(app, StringView("inv_10k")).Value();
        CHECK(sv1.firstVisible == 5000u && sv1.visibleCount == 10u);
        CHECK(sv1.activeSlotCount <= 16u && sv1.peakActiveSlots <= 16u);

        host.mode = UiScriptTestHost::Mode::VListScrollBy;
        host.payloadArg = StringView("inv_10k|320|by");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        const ScriptUiVirtualListRangeFeedback sv2 = QueryScriptUiVirtualListRange(app, StringView("inv_10k")).Value();
        CHECK(sv2.firstVisible == 5010u && sv2.visibleCount == 10u);
        CHECK(sv2.activeSlotCount <= 16u && sv2.peakActiveSlots <= 16u);

        // scroll_to(9999, bottom) and scroll_to(2500, top)
        host.mode = UiScriptTestHost::Mode::VListScrollTo;
        host.payloadArg = StringView("inv_10k|9999|bottom");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        const ScriptUiVirtualListRangeFeedback svEnd =
            QueryScriptUiVirtualListRange(app, StringView("inv_10k")).Value();
        CHECK(svEnd.firstVisible == 9990u && svEnd.visibleCount == 10u);
        CHECK(svEnd.activeSlotCount <= 16u && svEnd.peakActiveSlots <= 16u);

        host.mode = UiScriptTestHost::Mode::VListScrollTo;
        host.payloadArg = StringView("inv_10k|2500|top");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        const ScriptUiVirtualListRangeFeedback svTop =
            QueryScriptUiVirtualListRange(app, StringView("inv_10k")).Value();
        CHECK(svTop.firstVisible == 2500u && svTop.visibleCount == 10u);

        // select item 2503 with stableKey 992503, then verify script-side observer matches host!
        host.mode = UiScriptTestHost::Mode::VListSelect;
        host.payloadArg = StringView("inv_10k|2503|992503");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();

        host.mode = UiScriptTestHost::Mode::ObserveFeedbackOnly;
        host.observeVListId = StringView("inv_10k");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(host.observedVListOk);
        CHECK(host.observedVListRange.totalItemCount == 10000u);
        CHECK(host.observedVListRange.firstVisible == 2500u && host.observedVListRange.visibleCount == 10u);
        CHECK(host.observedVListRange.selectedItemIndex == 2503);
        CHECK(host.observedVListRange.selectedItemKey == 992503u);
        CHECK(host.observedVListRange.activeSlotCount <= 16u && host.observedVListRange.poolCapacity == 16u);

        // set_count: grow to 12,000 (selection kept), then shrink to 2,000 (selection cleared, scroll clamped).
        host.mode = UiScriptTestHost::Mode::VListSetCount;
        host.payloadArg = StringView("inv_10k|12000");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(QueryScriptUiVirtualListRange(app, StringView("inv_10k")).Value().totalItemCount == 12000u);
        CHECK(QueryScriptUiVirtualListRange(app, StringView("inv_10k")).Value().selectedItemIndex == 2503);

        host.mode = UiScriptTestHost::Mode::VListSetCount;
        host.payloadArg = StringView("inv_10k|2000");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        const ScriptUiVirtualListRangeFeedback beforeBadScroll =
            QueryScriptUiVirtualListRange(app, StringView("inv_10k")).Value();
        CHECK(beforeBadScroll.totalItemCount == 2000u);
        CHECK(beforeBadScroll.selectedItemIndex == -1);
        CHECK(beforeBadScroll.firstVisible == 1990u && beforeBadScroll.visibleCount == 10u);

        // Atomic invalid-scroll rollback: valid set_count + valid scroll + valid select + NaN scroll MUST roll back!
        host.mode = UiScriptTestHost::Mode::VListBatchThenNonFiniteScroll;
        CHECK(app.StepFixedTicks(1u).IsErr());
        const ScriptUiVirtualListRangeFeedback afterBadScroll =
            QueryScriptUiVirtualListRange(app, StringView("inv_10k")).Value();
        CHECK(afterBadScroll.totalItemCount == beforeBadScroll.totalItemCount);
        CHECK(afterBadScroll.firstVisible == beforeBadScroll.firstVisible);
        CHECK(afterBadScroll.visibleCount == beforeBadScroll.visibleCount);
        CHECK(afterBadScroll.selectedItemIndex == beforeBadScroll.selectedItemIndex);
        CHECK(fabsf(afterBadScroll.scrollOffsetPx - beforeBadScroll.scrollOffsetPx) < 0.001f);
        CHECK(afterBadScroll.revision == beforeBadScroll.revision);

        // Reject -inf scroll, out-of-range scroll_to, and out-of-range select during prepare!
        host.mode = UiScriptTestHost::Mode::VListScrollInf;
        CHECK(app.StepFixedTicks(1u).IsErr());
        host.mode = UiScriptTestHost::Mode::VListScrollToOutOfRange;
        CHECK(app.StepFixedTicks(1u).IsErr());
        host.mode = UiScriptTestHost::Mode::VListSelectOutOfRange;
        CHECK(app.StepFixedTicks(1u).IsErr());
        CHECK(QueryScriptUiVirtualListRange(app, StringView("inv_10k")).Value().revision == beforeBadScroll.revision);

        // Explicit vlist.destroy and clean re-creation under the same listId (10,000 items).
        host.mode = UiScriptTestHost::Mode::VListDestroy;
        host.payloadArg = StringView("inv_10k");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(QueryScriptUiVirtualListRange(app, StringView("inv_10k")).Code() == ErrorCode::NotFound);
        CHECK(QueryScriptUiStateFeedback(app).activeVirtualListCount == 0u);

        host.mode = UiScriptTestHost::Mode::VListCreate10K;
        host.payloadArg = StringView("inv_10k|320|32|10000|2|16");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        host.mode = UiScriptTestHost::Mode::VListScrollAbs;
        host.payloadArg = StringView("inv_10k|64000");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(QueryScriptUiVirtualListRange(app, StringView("inv_10k")).Value().firstVisible == 2000u);

        // --------------------------------------------------------------------
        // 5d. Wave 5: Safe Rich-Text Sanitization & Virtualized Chat Log Bridge
        // --------------------------------------------------------------------
        // 5d-1. Direct facade SetRuntimeUiRichText & script-driven richtext.set injection rejection
        static const char* kRichPreviewRml =
            "<rml><head><link type=\"text/rcss\" href=\"default_hud.rcss\"/></head>"
            "<body><div id=\"rich_box\" style=\"position:absolute;left:360px;top:20px;width:260px;height:120px;\">"
            "<div id=\"rich_msg\" style=\"display:block;height:40px;\">Initial</div>"
            "</div></body></rml>";
        OK(app.PushUiWindow(StringView("rich_preview"), StringView(kRichPreviewRml), UiLayerMode::Overlay));

        OK(SetRuntimeUiRichText(
            app, StringView("rich_preview"), StringView("rich_msg"),
            StringView("[b]Safe[/b] <button id=\"evil_facade_btn\">Inject</button> & [color=#ff8800]Gold[/color]")));
        {
            ui::UiDomSnapshot snap{};
            OK(g_observedStack->CaptureWindowDomSnapshot(StringView("rich_preview"), heap.Context(), snap));
            CHECK(snap.FindById(StringView("evil_facade_btn")) == nullptr);
            uint32_t spanCount = 0u;
            bool sawSafe = false;
            bool sawEscapedTag = false;
            bool sawGold = false;
            for (size_t i = 0u; i < snap.nodes.Size(); ++i) {
                const auto& node = snap.nodes[i];
                CHECK(!node.tag.Equals(StringView("button")));
                CHECK(!node.tag.Equals(StringView("script")));
                if (node.tag.Equals(StringView("span"))) {
                    ++spanCount;
                }
                if (strstr(node.text.CStr(), "Safe") != nullptr) sawSafe = true;
                if (strstr(node.text.CStr(), "<button id=\"evil_facade_btn\">Inject</button>") != nullptr) {
                    sawEscapedTag = true;
                }
                if (strstr(node.text.CStr(), "Gold") != nullptr) sawGold = true;
            }
            CHECK(spanCount >= 2u && sawSafe && sawEscapedTag && sawGold);
        }

        // Script-driven richtext.set: safe markup + RML/HTML injection payload strictly escaped!
        host.mode = UiScriptTestHost::Mode::RichTextSet;
        host.payloadArg = StringView(
            "rich_preview|rich_msg|[b]Quest[/b]: <script id=\"evil_script\">x()</script>"
            "<button id=\"evil_btn\">X</button> | [color=#ffaa00]ok[/color]");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        uint32_t questSpanCount = 0u;
        {
            ui::UiDomSnapshot snap{};
            OK(g_observedStack->CaptureWindowDomSnapshot(StringView("rich_preview"), heap.Context(), snap));
            CHECK(snap.FindById(StringView("evil_btn")) == nullptr);
            CHECK(snap.FindById(StringView("evil_script")) == nullptr);
            bool sawQuest = false;
            bool sawEscapedScript = false;
            bool sawPipeOk = false;
            for (size_t i = 0u; i < snap.nodes.Size(); ++i) {
                const auto& node = snap.nodes[i];
                CHECK(!node.tag.Equals(StringView("button")));
                CHECK(!node.tag.Equals(StringView("script")));
                if (node.tag.Equals(StringView("span"))) {
                    ++questSpanCount;
                }
                if (strstr(node.text.CStr(), "Quest") != nullptr) sawQuest = true;
                if (strstr(node.text.CStr(), "<script id=\"evil_script\">x()</script>") != nullptr) {
                    sawEscapedScript = true;
                }
                if (strstr(node.text.CStr(), "ok") != nullptr) sawPipeOk = true;
            }
            CHECK(questSpanCount >= 2u && sawQuest && sawEscapedScript && sawPipeOk);
        }

        // Fail-closed prepare checks for invalid richtext.set windowId/elementId + atomic rollback!
        host.mode = UiScriptTestHost::Mode::RichTextSet;
        host.payloadArg = StringView("missing_win|rich_msg|[b]Nope[/b]");
        CHECK(app.StepFixedTicks(1u).IsErr());
        host.mode = UiScriptTestHost::Mode::RichTextSet;
        host.payloadArg = StringView("rich_preview|missing_elem|[b]Nope[/b]");
        CHECK(app.StepFixedTicks(1u).IsErr());
        host.mode = UiScriptTestHost::Mode::RichTextSet;
        host.payloadArg = StringView("../bad|rich_msg|[b]Nope[/b]");
        CHECK(app.StepFixedTicks(1u).IsErr());

        host.mode = UiScriptTestHost::Mode::RichTextSetThenFailStep;
        host.payloadArg = StringView("rich_preview|rich_msg|[b]MUST_ROLL_BACK[/b]");
        CHECK(app.StepFixedTicks(1u).IsErr());
        {
            ui::UiDomSnapshot snap{};
            OK(g_observedStack->CaptureWindowDomSnapshot(StringView("rich_preview"), heap.Context(), snap));
            uint32_t spanCountAfter = 0u;
            bool sawQuestAfter = false;
            bool sawRolledBackText = false;
            for (size_t i = 0u; i < snap.nodes.Size(); ++i) {
                const auto& node = snap.nodes[i];
                if (node.tag.Equals(StringView("span"))) {
                    ++spanCountAfter;
                    if (strstr(node.text.CStr(), "Quest") != nullptr) sawQuestAfter = true;
                    if (strstr(node.text.CStr(), "MUST_ROLL_BACK") != nullptr) sawRolledBackText = true;
                }
            }
            CHECK(spanCountAfter == questSpanCount && sawQuestAfter && !sawRolledBackText);
        }
        OK(app.CloseUiWindow(StringView("rich_preview")));

        // 5d-2. Direct facade managed UiChatLogController slots (eviction, filter, sticky-bottom, unread, history)
        CHECK(CreateRuntimeUiChatLog(app, StringView("bad_pool_chat"), 16u, 4u, 96.0f, 24.0f, 1u, 65u, 0xFFFFFFFFu,
                                     true)
                  .Code() == ErrorCode::OutOfCapacity);
        const Result<uint32_t> facadeChatRes =
            CreateRuntimeUiChatLog(app, StringView("party_chat_dm"), 10u, 3u, 96.0f, 24.0f, 1u, 8u, 0xFFFFFFFFu, true);
        CHECK(facadeChatRes.IsOk() && facadeChatRes.Value() > 0u);
        const uint32_t facadeChatId = facadeChatRes.Value();

        // Push 14 messages across channels 1 and 2 into capacity-10 ring -> 4 evicted, pinned bottom, 0 unread.
        for (uint32_t m = 0u; m < 14u; ++m) {
            char msgBuf[64]{};
            const int n = snprintf(msgBuf, sizeof(msgBuf), "Line %u", static_cast<unsigned>(m));
            const uint32_t chBit = (m % 2u == 0u) ? 1u : 2u;
            CHECK(PushRuntimeUiChatMessage(app, facadeChatId, chBit, StringView("Sys"),
                                           StringView(msgBuf, n > 0 ? static_cast<size_t>(n) : 0u), m * 100u)
                      .IsOk());
        }
        const ui::UiChatLogStats fcSt0 = QueryRuntimeUiChatLogStats(app, facadeChatId).Value();
        CHECK(fcSt0.totalPushed == 14u && fcSt0.evictedCount == 4u && fcSt0.storedMessageCount == 10u);
        CHECK(fcSt0.filteredMessageCount == 10u && fcSt0.pinnedToBottom && fcSt0.unreadCount == 0u);
        const ui::UiVirtualListRange fcRg0 = QueryRuntimeUiChatLogRange(app, facadeChatId).Value();
        CHECK(fcRg0.poolCapacity == 8u && fcRg0.activeSlotCount <= 8u);

        // Scroll up to unpin, push 2 matching messages -> unreadCount == 2; PinBottom resets unreadCount == 0.
        CHECK(ScrollRuntimeUiChatLog(app, facadeChatId, NAN, false).Code() == ErrorCode::InvalidArgument);
        OK(ScrollRuntimeUiChatLog(app, facadeChatId, 0.0f, false));
        CHECK(!QueryRuntimeUiChatLogStats(app, facadeChatId).Value().pinnedToBottom);
        CHECK(PushRuntimeUiChatMessage(app, facadeChatId, 1u, StringView("P1"), StringView("Unread A"), 1500u).IsOk());
        CHECK(PushRuntimeUiChatMessage(app, facadeChatId, 2u, StringView("P2"), StringView("Unread B"), 1600u).IsOk());
        const ui::UiChatLogStats fcStUnread = QueryRuntimeUiChatLogStats(app, facadeChatId).Value();
        CHECK(!fcStUnread.pinnedToBottom && fcStUnread.unreadCount == 2u && fcStUnread.evictedCount == 6u);
        OK(PinRuntimeUiChatLogBottom(app, facadeChatId));
        const ui::UiChatLogStats fcStPinned = QueryRuntimeUiChatLogStats(app, facadeChatId).Value();
        CHECK(fcStPinned.pinnedToBottom && fcStPinned.unreadCount == 0u);

        // Channel filter to channel 1 only -> 5 filtered messages; restore to all (3u) -> 10 messages.
        OK(SetRuntimeUiChatChannelFilter(app, facadeChatId, 1u));
        CHECK(QueryRuntimeUiChatLogStats(app, facadeChatId).Value().filteredMessageCount == 5u);
        CHECK(QueryRuntimeUiChatMessage(app, facadeChatId, 4u).Value().rawText.Equals(StringView("Unread A")));
        OK(SetRuntimeUiChatChannelFilter(app, facadeChatId, 3u));
        CHECK(QueryRuntimeUiChatLogStats(app, facadeChatId).Value().filteredMessageCount == 10u);

        // Input history ring (capacity 3): push 4 -> oldest dropped; Prev saves draft, Next restores draft.
        OK(PushRuntimeUiChatHistory(app, facadeChatId, StringView("/old")));
        OK(PushRuntimeUiChatHistory(app, facadeChatId, StringView("/help")));
        OK(PushRuntimeUiChatHistory(app, facadeChatId, StringView("/who")));
        OK(PushRuntimeUiChatHistory(app, facadeChatId, StringView("/dance")));
        CHECK(QueryRuntimeUiChatLogStats(app, facadeChatId).Value().inputHistoryCount == 3u);
        ui::UiFixedText<256> recalled{};
        CHECK(RecallRuntimeUiChatHistoryPrev(app, facadeChatId, StringView("draft_txt"), recalled).Value());
        CHECK(recalled.Equals(StringView("/dance")));
        CHECK(RecallRuntimeUiChatHistoryPrev(app, facadeChatId, StringView("ignored"), recalled).Value());
        CHECK(recalled.Equals(StringView("/who")));
        CHECK(RecallRuntimeUiChatHistoryPrev(app, facadeChatId, StringView("ignored"), recalled).Value());
        CHECK(recalled.Equals(StringView("/help")));
        CHECK(!RecallRuntimeUiChatHistoryPrev(app, facadeChatId, StringView("ignored"), recalled).Value());
        CHECK(RecallRuntimeUiChatHistoryNext(app, facadeChatId, recalled).Value());
        CHECK(recalled.Equals(StringView("/who")));
        CHECK(RecallRuntimeUiChatHistoryNext(app, facadeChatId, recalled).Value());
        CHECK(recalled.Equals(StringView("/dance")));
        CHECK(RecallRuntimeUiChatHistoryNext(app, facadeChatId, recalled).Value());
        CHECK(recalled.Equals(StringView("draft_txt")));

        // 5d-3. Script-driven transactional "__nova_ui" chat.* commands & atomic rollback
        // Prepare fail-closed rejections: invalid ID, bad pool cap (> 64), bad maxMessages (0), non-finite stride.
        host.mode = UiScriptTestHost::Mode::ChatCreate;
        host.payloadArg = StringView("../bad_chat|16|96|24|8|4");
        CHECK(app.StepFixedTicks(1u).IsErr());
        host.mode = UiScriptTestHost::Mode::ChatCreate;
        host.payloadArg = StringView("bad_pool|16|96|24|65|4");
        CHECK(app.StepFixedTicks(1u).IsErr());
        host.mode = UiScriptTestHost::Mode::ChatCreate;
        host.payloadArg = StringView("bad_cap|0|96|24|8|4");
        CHECK(app.StepFixedTicks(1u).IsErr());
        host.mode = UiScriptTestHost::Mode::ChatCreate;
        host.payloadArg = StringView("bad_stride|16|96|0|8|4");
        CHECK(app.StepFixedTicks(1u).IsErr());
        CHECK(QueryScriptUiChatLogStats(app, StringView("bad_pool")).Code() == ErrorCode::NotFound);

        // Create script-managed chat log: maxMessages=8, viewport=96px, stride=24px, maxPool=8, history=3
        host.mode = UiScriptTestHost::Mode::ChatCreate;
        host.payloadArg = StringView("guild_chat|8|96|24|8|3|0xFFFFFFFF|1");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();

        // Duplicate create fails closed.
        host.mode = UiScriptTestHost::Mode::ChatCreate;
        host.payloadArg = StringView("guild_chat|8|96|24|8|3");
        CHECK(app.StepFixedTicks(1u).IsErr());

        // Push 10 messages (channels 1 & 2, including '|' inside message text) -> 2 evicted, 8 stored, pinned.
        for (uint32_t m = 0u; m < 10u; ++m) {
            char pay[128]{};
            const uint32_t chBit = (m % 2u == 0u) ? 1u : 2u;
            const int n = snprintf(pay, sizeof(pay), "guild_chat|%u|Hero%u|Msg %u | [b]ok[/b]",
                                   static_cast<unsigned>(chBit), static_cast<unsigned>(m), static_cast<unsigned>(m));
            host.mode = UiScriptTestHost::Mode::ChatPush;
            host.payloadArg = StringView(pay, n > 0 ? static_cast<size_t>(n) : 0u);
            OK(app.StepFixedTicks(1u));
            dev.CompleteAllSubmissions();
        }
        const ui::UiChatLogStats scSt0 = QueryScriptUiChatLogStats(app, StringView("guild_chat")).Value();
        CHECK(scSt0.totalPushed == 10u && scSt0.evictedCount == 2u && scSt0.storedMessageCount == 8u);
        CHECK(scSt0.filteredMessageCount == 8u && scSt0.pinnedToBottom && scSt0.unreadCount == 0u);
        CHECK(QueryScriptUiChatMessage(app, StringView("guild_chat"), 7u)
                  .Value()
                  .rawText.Equals(StringView("Msg 9 | [b]ok[/b]")));

        // Verify DataModel mirror populated for pure RML binding.
        int32_t dmChatStored = 0;
        int32_t dmChatUnread = -1;
        bool dmChatPinned = false;
        OK(g_observedStack->GetModelInt32(StringView("guild_chat"), StringView("stored_count"), dmChatStored));
        OK(g_observedStack->GetModelInt32(StringView("guild_chat"), StringView("unread_count"), dmChatUnread));
        OK(g_observedStack->GetModelBool(StringView("guild_chat"), StringView("pinned_to_bottom"), dmChatPinned));
        CHECK(dmChatStored == 8 && dmChatUnread == 0 && dmChatPinned);

        // Reject channelBit==0 and non-finite scroll in prepare.
        host.mode = UiScriptTestHost::Mode::ChatPush;
        host.payloadArg = StringView("guild_chat|0|Hero|Bad channel");
        CHECK(app.StepFixedTicks(1u).IsErr());
        host.mode = UiScriptTestHost::Mode::ChatScroll;
        host.payloadArg = StringView("guild_chat|inf");
        CHECK(app.StepFixedTicks(1u).IsErr());

        // Scroll up (0px) -> unpins; push matching message -> unreadCount == 1; scroll bottom -> re-pins & unread==0.
        host.mode = UiScriptTestHost::Mode::ChatScroll;
        host.payloadArg = StringView("guild_chat|0");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(!QueryScriptUiChatLogStats(app, StringView("guild_chat")).Value().pinnedToBottom);

        host.mode = UiScriptTestHost::Mode::ChatPush;
        host.payloadArg = StringView("guild_chat|1|Scout|Boss incoming!");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        const ui::UiChatLogStats scStUnread = QueryScriptUiChatLogStats(app, StringView("guild_chat")).Value();
        CHECK(!scStUnread.pinnedToBottom && scStUnread.unreadCount == 1u);

        host.mode = UiScriptTestHost::Mode::ChatScroll;
        host.payloadArg = StringView("guild_chat|bottom");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        const ui::UiChatLogStats scStRepinned = QueryScriptUiChatLogStats(app, StringView("guild_chat")).Value();
        CHECK(scStRepinned.pinnedToBottom && scStRepinned.unreadCount == 0u);

        // Filter to channel 1 only, then push history entries and verify recall.
        host.mode = UiScriptTestHost::Mode::ChatFilter;
        host.payloadArg = StringView("guild_chat|0x1");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        const ui::UiChatLogStats scStFiltered = QueryScriptUiChatLogStats(app, StringView("guild_chat")).Value();
        CHECK(scStFiltered.channelFilterMask == 1u && scStFiltered.filteredMessageCount == 4u);

        host.mode = UiScriptTestHost::Mode::ChatHistoryPush;
        host.payloadArg = StringView("guild_chat|/party ready | go");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        host.mode = UiScriptTestHost::Mode::ChatHistoryPush;
        host.payloadArg = StringView("guild_chat|/status");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();

        ui::UiFixedText<256> scRecalled{};
        CHECK(RecallScriptUiChatHistoryPrev(app, StringView("guild_chat"), StringView("typing..."), scRecalled).Value());
        CHECK(scRecalled.Equals(StringView("/status")));
        CHECK(RecallScriptUiChatHistoryPrev(app, StringView("guild_chat"), StringView(""), scRecalled).Value());
        CHECK(scRecalled.Equals(StringView("/party ready | go")));
        CHECK(RecallScriptUiChatHistoryNext(app, StringView("guild_chat"), scRecalled).Value());
        CHECK(scRecalled.Equals(StringView("/status")));
        CHECK(RecallScriptUiChatHistoryNext(app, StringView("guild_chat"), scRecalled).Value());
        CHECK(scRecalled.Equals(StringView("typing...")));

        // Atomic rollback: batch of valid chat.push + chat.filter + chat.history_push + NaN chat.scroll MUST roll back!
        const ui::UiChatLogStats scBeforeRollback = QueryScriptUiChatLogStats(app, StringView("guild_chat")).Value();
        host.mode = UiScriptTestHost::Mode::ChatBatchThenNonFiniteScroll;
        CHECK(app.StepFixedTicks(1u).IsErr());
        const ui::UiChatLogStats scAfterRollback = QueryScriptUiChatLogStats(app, StringView("guild_chat")).Value();
        CHECK(scAfterRollback.totalPushed == scBeforeRollback.totalPushed);
        CHECK(scAfterRollback.channelFilterMask == scBeforeRollback.channelFilterMask);
        CHECK(scAfterRollback.filteredMessageCount == scBeforeRollback.filteredMessageCount);
        CHECK(scAfterRollback.inputHistoryCount == scBeforeRollback.inputHistoryCount);

        // Atomic rollback: chat.create + chat.push + failing CloseWindow MUST NOT create ephemeral_chat!
        host.mode = UiScriptTestHost::Mode::ChatCreateAndPushThenFailStep;
        CHECK(app.StepFixedTicks(1u).IsErr());
        CHECK(QueryScriptUiChatLogStats(app, StringView("ephemeral_chat")).Code() == ErrorCode::NotFound);

        // Script chat.clear + chat.destroy + re-create cleanly before Restart!
        host.mode = UiScriptTestHost::Mode::ChatClear;
        host.payloadArg = StringView("guild_chat|messages");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(QueryScriptUiChatLogStats(app, StringView("guild_chat")).Value().storedMessageCount == 0u);
        CHECK(QueryScriptUiChatLogStats(app, StringView("guild_chat")).Value().inputHistoryCount == 2u);

        host.mode = UiScriptTestHost::Mode::ChatDestroy;
        host.payloadArg = StringView("guild_chat");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(QueryScriptUiChatLogStats(app, StringView("guild_chat")).Code() == ErrorCode::NotFound);

        // Re-create script chat log so Restart() verifies automatic world-change teardown of BOTH facade & script chats!
        host.mode = UiScriptTestHost::Mode::ChatCreate;
        host.payloadArg = StringView("guild_chat|16|96|24|8|4");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        host.mode = UiScriptTestHost::Mode::ChatPush;
        host.payloadArg = StringView("guild_chat|1|Hero|Before restart");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(QueryScriptUiChatLogStats(app, StringView("guild_chat")).Value().storedMessageCount == 1u);

        // Push a fresh confirm dialog right before Restart to verify Restart cleans up BOTH confirm & script vlist!
        host.mode = UiScriptTestHost::Mode::ConfirmPushScript;
        host.payloadArg = StringView("confirm_reset|Reset?|Confirm reset?|Yes|No|300|777");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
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
        // Tracked tab group, host virtualized list & script-driven 10,000-item virtualized list cleanly torn down!
        CHECK(QueryRuntimeUiTabGroupState(app, StringView("tabs_win"), StringView("main_tabs")).Code() ==
              ErrorCode::NotFound);
        CHECK(QueryRuntimeUiVirtualListRange(app, listId).Code() == ErrorCode::NotFound);
        CHECK(QueryScriptUiVirtualListRange(app, StringView("inv_10k")).Code() == ErrorCode::NotFound);
        CHECK(QueryRuntimeUiChatLogStats(app, facadeChatId).Code() == ErrorCode::NotFound);
        CHECK(QueryScriptUiChatLogStats(app, StringView("guild_chat")).Code() == ErrorCode::NotFound);
        const ScriptUiStateFeedback postRestartFb = QueryScriptUiStateFeedback(app);
        CHECK(postRestartFb.ActiveThemeId() == StringView("high_contrast"));
        CHECK(postRestartFb.activeToastCount == 0u);
        CHECK(postRestartFb.activeVirtualListCount == 0u);
        CHECK(!postRestartFb.hasActiveConfirmDialog);
        CHECK(postRestartFb.lastConfirmResult.requestTag == 777u);
        CHECK(postRestartFb.lastConfirmResult.outcome == ScriptUiConfirmOutcome::ClosedExternally);

        // Re-create BOTH host (with the SAME modelName "inv_vlist" freed by Restart! — CORE-47 / G-04) &
        // script-driven 10,000-item virtual list + toast after restart to verify full Shutdown tears down cleanly
        // with 0 HeapAllocator leaks!
        const Result<uint32_t> listId2 = CreateRuntimeUiVirtualList(
            app, StringView("inv_vlist"), 320.0f, 32.0f, 1000u, 2u, 16u, &ProvideVirtualItem, &vlState, false);
        CHECK(listId2.IsOk());
        OK(DestroyRuntimeUiVirtualList(app, listId2.Value()));
        const Result<uint32_t> listId3 = CreateRuntimeUiVirtualList(
            app, StringView("inv_vlist"), 320.0f, 32.0f, 1000u, 2u, 16u, &ProvideVirtualItem, &vlState, false);
        CHECK(listId3.IsOk());
        host.mode = UiScriptTestHost::Mode::VListCreate10K;
        host.payloadArg = StringView("post_restart_10k|320|32|10000|2|16");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(QueryScriptUiVirtualListRange(app, StringView("post_restart_10k")).IsOk());
        // Re-create BOTH non-world-scoped facade chat log & script chat log to verify full Shutdown tears down with 0 leaks!
        const Result<uint32_t> postRestartChatId = CreateRuntimeUiChatLog(
            app, StringView("post_restart_chat_dm"), 16u, 4u, 96.0f, 24.0f, 1u, 8u, 0xFFFFFFFFu, false);
        CHECK(postRestartChatId.IsOk());
        CHECK(PushRuntimeUiChatMessage(app, postRestartChatId.Value(), 1u, StringView("Sys"),
                                       StringView("Shutdown leak check"), 1u)
                  .IsOk());
        host.mode = UiScriptTestHost::Mode::ChatCreate;
        host.payloadArg = StringView("post_restart_script_chat|16|96|24|8|4");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        host.mode = UiScriptTestHost::Mode::ChatPush;
        host.payloadArg = StringView("post_restart_script_chat|1|Hero|Shutdown script chat");
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(QueryScriptUiChatLogStats(app, StringView("post_restart_script_chat")).Value().storedMessageCount == 1u);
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

    // ------------------------------------------------------------------------
    // 8. CORE-47: 10,000-Item Fast Scroll, Nested Scroll, Delete+Reuse,
    //    Stale Async Row Isolation, Focus Validity, & Peak Memory Metrics
    // ------------------------------------------------------------------------
    {
        class Core47PeakAllocator final : public IAllocator {
        public:
            explicit Core47PeakAllocator(HeapAllocator& inner) noexcept
                : m_id(NextAllocatorInstanceId()), m_inner(inner) {}

            [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_id; }
            [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

            [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
                void* ptr = m_inner.Allocate(sizeBytes, alignment);
                if (ptr != nullptr) {
                    const uint64_t cur = m_inner.ActiveBytes();
                    if (cur > m_peakBytes) {
                        m_peakBytes = cur;
                    }
                    ++m_allocCalls;
                }
                return ptr;
            }

            [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
                return m_inner.Deallocate(ptr, sizeBytes, alignment);
            }

            [[nodiscard]] uint64_t PeakBytes() const noexcept { return m_peakBytes; }
            [[nodiscard]] uint64_t AllocCalls() const noexcept { return m_allocCalls; }

        private:
            uint64_t m_id = 0u;
            HeapAllocator& m_inner;
            uint64_t m_peakBytes = 0u;
            uint64_t m_allocCalls = 0u;
        };

        struct Core47BackingRow {
            uint64_t stableKey = 0u;
            uint32_t originalId = 0u;
            int32_t badge = 0;
            ui::UiFixedText<64> asyncLabel{};
        };

        struct Core47BackingStore {
            Array<Core47BackingRow> rows;
            uint32_t providerCalls = 0u;
            uint64_t nextKey = 200000u;

            explicit Core47BackingStore(AllocatorContext alloc) noexcept : rows(alloc) {}

            bool Populate(uint32_t count) noexcept {
                rows.Clear();
                if (!rows.Reserve(count)) {
                    return false;
                }
                for (uint32_t i = 0u; i < count; ++i) {
                    Core47BackingRow r{};
                    r.stableKey = nextKey++;
                    r.originalId = i;
                    r.badge = static_cast<int32_t>(i % 100u);
                    r.asyncLabel.Assign(StringView("init"));
                    if (!rows.TryPushBack(r)) {
                        return false;
                    }
                }
                return true;
            }

            bool RemoveRange(uint32_t index, uint32_t count) noexcept {
                if (index > rows.Size() || count > (rows.Size() - index)) {
                    return false;
                }
                const size_t newSize = rows.Size() - count;
                for (size_t i = index; i < newSize; ++i) {
                    rows.Data()[i] = rows.Data()[i + count];
                }
                while (rows.Size() > newSize) {
                    rows.PopBack();
                }
                return true;
            }

            bool InsertRange(uint32_t index, uint32_t count) noexcept {
                if (index > rows.Size()) {
                    return false;
                }
                const size_t oldSize = rows.Size();
                const size_t newSize = oldSize + count;
                if (!rows.Reserve(newSize)) {
                    return false;
                }
                for (uint32_t i = 0u; i < count; ++i) {
                    if (!rows.TryPushBack(Core47BackingRow{})) {
                        return false;
                    }
                }
                for (size_t i = oldSize; i > index; --i) {
                    rows.Data()[i - 1u + count] = rows.Data()[i - 1u];
                }
                for (uint32_t i = 0u; i < count; ++i) {
                    Core47BackingRow r{};
                    r.stableKey = nextKey++;
                    r.originalId = 800000u + i;
                    r.badge = static_cast<int32_t>(i);
                    r.asyncLabel.Assign(StringView("reinserted"));
                    rows.Data()[index + i] = r;
                }
                return true;
            }

            static bool Provide(void* ud, uint32_t itemIndex, ui::UiVirtualListItemData& outItem) noexcept {
                auto* self = static_cast<Core47BackingStore*>(ud);
                if (self == nullptr || itemIndex >= self->rows.Size()) {
                    return false;
                }
                ++self->providerCalls;
                const Core47BackingRow& r = self->rows.Data()[itemIndex];
                outItem.stableKey = r.stableKey;
                char buf[128]{};
                const int n = snprintf(buf, sizeof(buf), "Row#%u[k=%llu]:%s", static_cast<unsigned>(r.originalId),
                                       static_cast<unsigned long long>(r.stableKey), r.asyncLabel.CStr());
                outItem.primaryText.Assign(StringView(buf, n > 0 ? static_cast<size_t>(n) : 0u));
                outItem.secondaryText.Assign(r.asyncLabel.View());
                outItem.badgeValue = r.badge;
                outItem.enabled = true;
                return true;
            }
        };

        struct Core47AsyncTicket {
            uint64_t listRevision = 0u;
            uint32_t poolSlot = 0u;
            uint32_t itemIndex = 0u;
            uint64_t itemKey = 0u;
        };

        auto tryCommitAsyncRow = [](ui::UiVirtualizedListController& list, Core47BackingStore& store,
                                    const Core47AsyncTicket& ticket, StringView label) noexcept -> bool {
            const Span<const ui::UiVirtualListRowBinding> pool = list.GetPoolBindings();
            if (ticket.poolSlot >= pool.Size()) {
                return false;
            }
            const ui::UiVirtualListRowBinding& slotB = pool[ticket.poolSlot];
            if (!slotB.active || slotB.itemIndex != ticket.itemIndex || slotB.itemKey != ticket.itemKey) {
                return false;
            }
            const ui::UiVirtualListRowBinding* byItem = list.FindBindingForItem(ticket.itemIndex);
            if (byItem == nullptr || byItem->poolSlot != ticket.poolSlot || byItem->itemKey != ticket.itemKey) {
                return false;
            }
            if (ticket.itemIndex >= store.rows.Size() ||
                store.rows.Data()[ticket.itemIndex].stableKey != ticket.itemKey) {
                return false;
            }
            store.rows.Data()[ticket.itemIndex].asyncLabel.Assign(label);
            list.InvalidateItem(ticket.itemIndex);
            return list.SyncDataModel().IsOk();
        };

        Core47PeakAllocator peakAlloc(heap);
        const AllocatorContext allocCtx = peakAlloc.Context();

        render::Graphics2D g2d;
        OK(g2d.Initialize(allocCtx, 1024u, 16384u, 32768u));

        ui::UiSystem uiSys;
        ui::UiSystemConfig uiCfg{};
        uiCfg.allocator = allocCtx;
        uiCfg.device = &dev;
        uiCfg.graphics2D = &g2d;
        OK(uiSys.Initialize(uiCfg));

        const Result<ui::UiContextHandle> ctxRes = uiSys.CreateContext(StringView("core47_ctx"), 640, 480, 1.0f);
        CHECK(ctxRes.IsOk());
        const ui::UiContextHandle uiCtx = ctxRes.Value();

        ui::UiWindowStack stack;
        ui::UiWindowStackConfig stCfg{};
        stCfg.allocator = allocCtx;
        stCfg.uiSystem = &uiSys;
        stCfg.context = uiCtx;
        stCfg.initialLocaleTag = StringView("en-US");
        OK(stack.Initialize(stCfg));

        // 8a. 10,000-item virtualized list bound to real 16-row RmlUi DOM pool + fast scroll sweep
        Core47BackingStore store(allocCtx);
        CHECK(store.Populate(10000u));

        ui::UiVirtualizedListController vlist;
        ui::UiVirtualListConfig vCfg{};
        vCfg.allocator = allocCtx;
        vCfg.viewportHeightPx = 320.0f;
        vCfg.itemStridePx = 32.0f;
        vCfg.overscanRows = 2u;
        vCfg.maxPoolRows = 16u;
        vCfg.totalItemCount = 10000u;
        OK(vlist.Initialize(vCfg));

        ui::UiVirtualListModelBindingConfig bCfg{};
        bCfg.uiSystem = &uiSys;
        bCfg.context = uiCtx;
        bCfg.modelName = StringView("core47_vl");
        bCfg.itemProvider = &Core47BackingStore::Provide;
        bCfg.itemProviderUserData = &store;
        OK(vlist.BindToDataModel(bCfg));

        String vlRml(allocCtx);
        CHECK(vlRml.TryAppend(StringView(
            "<rml><head><style>"
            "body { font-family: NovaCJK; font-size: 16px; position: absolute; left: 0px; top: 0px; width: 640px; height: 480px; }"
            "#vl_box { position: absolute; left: 16px; top: 16px; width: 320px; height: 360px; overflow: hidden; }"
            ".vrow { display: block; width: 300px; height: 22px; }"
            "</style></head><body data-model=\"core47_vl\"><div id=\"vl_box\">")));
        for (uint32_t i = 0u; i < 16u; ++i) {
            char rowTag[128]{};
            const int n = snprintf(rowTag, sizeof(rowTag),
                                   "<button id=\"vl_row_%u\" class=\"vrow\">{{ slot_%u_text }}</button>",
                                   static_cast<unsigned>(i), static_cast<unsigned>(i));
            CHECK(n > 0 && vlRml.TryAppend(StringView(rowTag, static_cast<size_t>(n))));
        }
        CHECK(vlRml.TryAppend(StringView("</div></body></rml>")));

        ui::UiWindowDesc vlWin{};
        vlWin.windowId = StringView("core47_vlist_win");
        vlWin.mode = ui::UiWindowMode::Overlay;
        vlWin.rmlContent = vlRml.View();
        vlWin.isInlineRml = true;
        vlWin.defaultFocusElementId = StringView("vl_row_0");
        OK(stack.PushWindow(vlWin));
        OK(stack.Update(0.0));

        uint32_t domNodeCount0 = 0u;
        uint32_t domRowBtnCount0 = 0u;
        {
            ui::UiDomSnapshot snap{};
            OK(stack.CaptureWindowDomSnapshot(StringView("core47_vlist_win"), allocCtx, snap));
            domNodeCount0 = static_cast<uint32_t>(snap.nodes.Size());
            for (size_t i = 0u; i < snap.nodes.Size(); ++i) {
                if (snap.nodes[i].tag.Equals(StringView("button"))) {
                    ++domRowBtnCount0;
                }
            }
            CHECK(domRowBtnCount0 == 16u && domNodeCount0 <= 24u);
        }

        // Fail-closed checks on invalid scroll/select inputs
        const uint64_t revBeforeInvalid = vlist.GetRange().revision;
        CHECK(vlist.SetScrollOffset(NAN).Code() == ErrorCode::InvalidArgument);
        CHECK(vlist.SetScrollOffset(INFINITY).Code() == ErrorCode::InvalidArgument);
        CHECK(vlist.ScrollToIndex(10000u).Code() == ErrorCode::InvalidArgument);
        CHECK(vlist.SelectIndex(10000).Code() == ErrorCode::InvalidArgument);
        CHECK(vlist.GetRange().revision == revBeforeInvalid);

        // 250 rapid fast-scroll jumps & 1-row step slides across 10,000 items
        const ui::UiVirtualListStats stBefore = vlist.GetStats();
        uint32_t rng = 0xC04E47u;
        for (uint32_t step = 0u; step < 250u; ++step) {
            if (step % 4u == 0u) {
                OK(vlist.ScrollBy(32.0f));
            } else if (step % 15u == 0u) {
                OK(vlist.SetScrollOffset((step % 30u == 0u) ? 999999.0f : -250.0f));
            } else {
                rng = rng * 1664525u + 1013904223u;
                OK(vlist.SetScrollOffset(static_cast<float>(rng % 10000u) * 32.0f));
            }
            const ui::UiVirtualListRange rg = vlist.GetRange();
            CHECK(rg.activeSlotCount <= 16u && rg.poolCapacity == 16u);
            if (step % 25u == 0u) {
                CHECK(vlist.SyncDataModel().IsOk());
                OK(stack.Update(0.0));
            }
        }
        // Pure controller steady-state fast scroll MUST allocate 0 bytes
        const uint64_t allocsBeforePure = peakAlloc.AllocCalls();
        for (uint32_t i = 0u; i < 100u; ++i) {
            OK(vlist.SetScrollOffset(static_cast<float>((i * 73u) % 9990u) * 32.0f));
        }
        CHECK(peakAlloc.AllocCalls() == allocsBeforePure);

        // Verify DOM node count stayed constant after fast scrolling 10,000 items
        {
            ui::UiDomSnapshot snap{};
            OK(stack.CaptureWindowDomSnapshot(StringView("core47_vlist_win"), allocCtx, snap));
            CHECK(static_cast<uint32_t>(snap.nodes.Size()) == domNodeCount0);
        }

        // 8b. Stale async row isolation on fast-scroll slot reuse AND delete+shift same-index reuse
        //     verified directly via engine-level per-slot bindGeneration + TryCommitAsyncRowData (CORE-47 / G-04)
        OK(vlist.ScrollToIndex(0u, ui::UiVirtualListScrollAlign::Top));
        CHECK(vlist.SyncDataModel().IsOk());
        const ui::UiVirtualListRowBinding* bind2 = vlist.FindBindingForItem(2u);
        CHECK(bind2 != nullptr && bind2->poolSlot == 2u && bind2->itemKey == store.rows.Data()[2u].stableKey &&
              bind2->bindGeneration > 0u);
        const uint64_t staleFastGen = bind2->bindGeneration;
        const Core47AsyncTicket staleFastTicket{vlist.GetRange().revision, bind2->poolSlot, bind2->itemIndex,
                                                bind2->itemKey};

        // Jump to 5000 -> item 5010 (5010 % 16 == 2) reuses poolSlot 2 with bumped bindGeneration
        OK(vlist.ScrollToIndex(5000u, ui::UiVirtualListScrollAlign::Top));
        CHECK(vlist.SyncDataModel().IsOk());
        const ui::UiVirtualListRowBinding* bind5010 = vlist.FindBindingForItem(5010u);
        CHECK(bind5010 != nullptr && bind5010->poolSlot == 2u && bind5010->itemKey != staleFastTicket.itemKey &&
              bind5010->bindGeneration > staleFastGen);
        {
            ui::UiVirtualListItemData staleFastPayload{};
            staleFastPayload.stableKey = staleFastTicket.itemKey;
            staleFastPayload.primaryText.Assign(StringView("STALE_ENGINE_FAST_2"));
            staleFastPayload.badgeValue = 999;
            const uint64_t rejectedBefore = vlist.GetStats().staleAsyncCommitsRejected;
            CHECK(!vlist.TryCommitAsyncRowData(2u, staleFastGen, staleFastPayload));
            CHECK(!vlist.TryCommitAsyncRowData(2u, staleFastGen, staleFastPayload, staleFastTicket.itemKey));
            CHECK(vlist.GetStats().staleAsyncCommitsRejected == rejectedBefore + 2u);
        }
        CHECK(!tryCommitAsyncRow(vlist, store, staleFastTicket, StringView("STALE_CORRUPT_2")));
        OK(stack.Update(0.0));
        ui::UiFixedText<256> slot2Text{};
        OK(stack.GetWindowElementText(StringView("core47_vlist_win"), StringView("vl_row_2"), slot2Text));
        CHECK(strstr(slot2Text.CStr(), "Row#5010") != nullptr);
        CHECK(strstr(slot2Text.CStr(), "STALE_CORRUPT_2") == nullptr);
        CHECK(strstr(slot2Text.CStr(), "STALE_ENGINE_FAST_2") == nullptr);

        // Delete item 5010 -> surviving item 5011 shifts into SAME index 5010 & SAME poolSlot 2 with bumped bindGeneration!
        const uint64_t staleDeletedGen = bind5010->bindGeneration;
        const Core47AsyncTicket staleDeletedTicket{vlist.GetRange().revision, bind5010->poolSlot, bind5010->itemIndex,
                                                   bind5010->itemKey};
        const uint64_t key5011 = store.rows.Data()[5011u].stableKey;
        CHECK(store.RemoveRange(5010u, 1u));
        OK(vlist.NotifyItemsRemoved(5010u, 1u));
        CHECK(vlist.SyncDataModel().IsOk());
        const ui::UiVirtualListRowBinding* bindNew5010 = vlist.FindBindingForItem(5010u);
        CHECK(bindNew5010 != nullptr && bindNew5010->poolSlot == 2u && bindNew5010->itemIndex == 5010u &&
              bindNew5010->itemKey == key5011 && bindNew5010->bindGeneration > staleDeletedGen);
        {
            ui::UiVirtualListItemData staleDelPayload{};
            staleDelPayload.stableKey = staleDeletedTicket.itemKey;
            staleDelPayload.primaryText.Assign(StringView("STALE_ENGINE_DEL_5010"));
            // Engine rejects stale bindGeneration automatically even without passing expectedItemKey!
            CHECK(!vlist.TryCommitAsyncRowData(2u, staleDeletedGen, staleDelPayload));
            // Engine also rejects mismatched expectedItemKey, mismatched payload stableKey, zero gen, OOB slot, & bad UTF-8!
            ui::UiVirtualListItemData goodShapePayload{};
            goodShapePayload.primaryText.Assign(StringView("WRONG_KEY_REJECT"));
            CHECK(!vlist.TryCommitAsyncRowData(2u, bindNew5010->bindGeneration, goodShapePayload,
                                               staleDeletedTicket.itemKey));
            CHECK(!vlist.TryCommitAsyncRowData(2u, bindNew5010->bindGeneration, staleDelPayload));
            CHECK(!vlist.TryCommitAsyncRowData(2u, 0u, goodShapePayload));
            CHECK(!vlist.TryCommitAsyncRowData(99u, bindNew5010->bindGeneration, goodShapePayload));
            ui::UiVirtualListItemData badUtf8Payload{};
            badUtf8Payload.stableKey = key5011;
            const char badBytes[3] = {static_cast<char>(0xFF), static_cast<char>(0xFE), '\0'};
            badUtf8Payload.primaryText.Assign(StringView(badBytes, 2u));
            CHECK(!vlist.TryCommitAsyncRowData(2u, bindNew5010->bindGeneration, badUtf8Payload, key5011));
        }
        CHECK(!tryCommitAsyncRow(vlist, store, staleDeletedTicket, StringView("STALE_DELETED_5010")));

        // Engine-level guarded async commit succeeds zero-alloc for the current (slot, bindGeneration, itemKey)!
        {
            ui::UiVirtualListItemData freshPayload{};
            freshPayload.stableKey = key5011;
            freshPayload.primaryText.Assign(StringView("Row#5011[k=live]:ENGINE_ASYNC_OK_5011"));
            freshPayload.secondaryText.Assign(StringView("loaded_5011"));
            freshPayload.badgeValue = 47;
            freshPayload.enabled = true;
            const uint64_t allocsBeforeCommit = peakAlloc.AllocCalls();
            const uint64_t acceptedBefore = vlist.GetStats().asyncCommitsAccepted;
            CHECK(vlist.TryCommitAsyncRowData(2u, bindNew5010->bindGeneration, freshPayload, key5011));
            CHECK(peakAlloc.AllocCalls() == allocsBeforeCommit);
            CHECK(vlist.GetStats().asyncCommitsAccepted == acceptedBefore + 1u);
            const Result<uint32_t> syncRes = vlist.SyncDataModel();
            CHECK(syncRes.IsOk() && syncRes.Value() > 0u);
            OK(stack.Update(0.0));
            OK(stack.GetWindowElementText(StringView("core47_vlist_win"), StringView("vl_row_2"), slot2Text));
            CHECK(strstr(slot2Text.CStr(), "Row#5011") != nullptr);
            CHECK(strstr(slot2Text.CStr(), "ENGINE_ASYNC_OK_5011") != nullptr);
            // Selecting the row preserves the committed async row payload rather than clobbering it!
            OK(vlist.SelectIndex(5010, key5011));
            CHECK(vlist.SyncDataModel().IsOk());
            OK(stack.Update(0.0));
            OK(stack.GetWindowElementText(StringView("core47_vlist_win"), StringView("vl_row_2"), slot2Text));
            CHECK(strstr(slot2Text.CStr(), "ENGINE_ASYNC_OK_5011") != nullptr);
            vlist.ClearSelection();
        }

        // Legacy backing-store invalidation path still works and replaces override with provider output!
        const Core47AsyncTicket freshTicket{vlist.GetRange().revision, bindNew5010->poolSlot, bindNew5010->itemIndex,
                                            bindNew5010->itemKey};
        CHECK(tryCommitAsyncRow(vlist, store, freshTicket, StringView("ASYNC_OK_5011")));
        OK(stack.Update(0.0));
        OK(stack.GetWindowElementText(StringView("core47_vlist_win"), StringView("vl_row_2"), slot2Text));
        CHECK(strstr(slot2Text.CStr(), "Row#5011") != nullptr);
        CHECK(strstr(slot2Text.CStr(), "ASYNC_OK_5011") != nullptr);

        // SetItemProvider swap MUST bump bindGeneration on active slots so pre-swap async completions are rejected!
        {
            const uint64_t preSwapGen = vlist.FindBindingForItem(5010u)->bindGeneration;
            vlist.SetItemProvider(&Core47BackingStore::Provide, &store);
            const ui::UiVirtualListRowBinding* postSwapBind = vlist.FindBindingForItem(5010u);
            CHECK(postSwapBind != nullptr && postSwapBind->bindGeneration > preSwapGen);
            ui::UiVirtualListItemData staleProviderPayload{};
            staleProviderPayload.stableKey = key5011;
            staleProviderPayload.primaryText.Assign(StringView("STALE_PRE_PROVIDER_SWAP"));
            CHECK(!vlist.TryCommitAsyncRowData(2u, preSwapGen, staleProviderPayload, key5011));
        }

        // 8c. Item deletion shifting selection, G-02 inactive tail slot reset + generation bump,
        //     delete-all -> re-insert recovery, & focus fallback on row removal
        const uint64_t selKey = store.rows.Data()[5005u].stableKey;
        OK(vlist.SelectIndex(5005, selKey));
        CHECK(store.RemoveRange(100u, 3u));
        OK(vlist.NotifyItemsRemoved(100u, 3u));
        CHECK(vlist.GetRange().selectedItemIndex == 5002 && vlist.GetRange().selectedItemKey == selKey);
        // Deleting selected item clears selection cleanly, then neighbor is selectable
        const uint64_t nextNeighborKey = store.rows.Data()[5003u].stableKey;
        CHECK(store.RemoveRange(5002u, 1u));
        OK(vlist.NotifyItemsRemoved(5002u, 1u));
        CHECK(vlist.GetRange().selectedItemIndex == -1 && vlist.GetRange().selectedItemKey == 0u);
        OK(vlist.SelectIndex(5002, nextNeighborKey));
        CHECK(vlist.GetRange().selectedItemIndex == 5002 && vlist.GetRange().selectedItemKey == nextNeighborKey);

        // Delete all items -> activeSlotCount == 0 & ALL inactive slots have zeroed idx/sel/key!
        const uint32_t remCount = static_cast<uint32_t>(store.rows.Size());
        CHECK(store.RemoveRange(0u, remCount));
        OK(vlist.NotifyItemsRemoved(0u, remCount));
        CHECK(vlist.GetRange().totalItemCount == 0u && vlist.GetRange().activeSlotCount == 0u);
        {
            const Span<const ui::UiVirtualListRowBinding> poolEmpty = vlist.GetPoolBindings();
            for (size_t s = 0u; s < poolEmpty.Size(); ++s) {
                CHECK(!poolEmpty[s].active && !poolEmpty[s].selected && !poolEmpty[s].isOverscan);
                CHECK(poolEmpty[s].itemIndex == 0u && poolEmpty[s].itemKey == 0u && poolEmpty[s].offsetPx == 0.0f);
            }
        }
        // Re-insert 10 items, select tail item 9 (slot 9), then delete item 5 -> shrink to 9 items (CORE-47 / G-02)!
        CHECK(store.InsertRange(0u, 10u));
        OK(vlist.NotifyItemsInserted(0u, 10u));
        CHECK(vlist.SyncDataModel().IsOk());
        CHECK(vlist.GetRange().totalItemCount == 10u && vlist.GetRange().activeSlotCount == 10u);
        const uint64_t tailKey9 = store.rows.Data()[9u].stableKey;
        OK(vlist.SelectIndex(9, tailKey9));
        const ui::UiVirtualListRowBinding tailBefore = vlist.GetPoolBindings()[9u];
        CHECK(tailBefore.active && tailBefore.selected && tailBefore.itemIndex == 9u &&
              tailBefore.itemKey == tailKey9 && tailBefore.bindGeneration > 0u);
        CHECK(store.RemoveRange(5u, 1u));
        OK(vlist.NotifyItemsRemoved(5u, 1u));
        CHECK(vlist.GetRange().totalItemCount == 9u && vlist.GetRange().activeSlotCount == 9u);
        CHECK(vlist.GetRange().selectedItemIndex == 8 && vlist.GetRange().selectedItemKey == tailKey9);
        {
            // G-02 regression assertion: inactive tail slot 9 MUST reset idx/sel/key/offset & bump bindGeneration!
            const ui::UiVirtualListRowBinding tailAfter = vlist.GetPoolBindings()[9u];
            CHECK(!tailAfter.active && !tailAfter.selected && !tailAfter.isOverscan);
            CHECK(tailAfter.itemIndex == 0u && tailAfter.itemKey == 0u && tailAfter.offsetPx == 0.0f);
            CHECK(tailAfter.bindGeneration > tailBefore.bindGeneration);
            // Both pre-removal and post-removal generations MUST be rejected on the now-inactive tail slot!
            ui::UiVirtualListItemData tailPayload{};
            tailPayload.primaryText.Assign(StringView("STALE_TAIL_SLOT_9"));
            CHECK(!vlist.TryCommitAsyncRowData(9u, tailBefore.bindGeneration, tailPayload));
            CHECK(!vlist.TryCommitAsyncRowData(9u, tailAfter.bindGeneration, tailPayload));
        }
        // Insert 3 more items -> total 12 items, clean recovery!
        CHECK(store.InsertRange(9u, 3u));
        OK(vlist.NotifyItemsInserted(9u, 3u));
        CHECK(vlist.SyncDataModel().IsOk());
        CHECK(vlist.GetRange().totalItemCount == 12u && vlist.GetRange().activeSlotCount == 12u);

        // DOM focus validity when focused row element is removed
        OK(stack.FocusWindowElement(StringView("core47_vlist_win"), StringView("vl_row_3")));
        CHECK(stack.GetFocusedElementId() == StringView("vl_row_3"));
        OK(stack.RemoveWindowElement(StringView("core47_vlist_win"), StringView("vl_row_3")));
        const StringView focusAfterDel = stack.GetFocusedElementId();
        CHECK(!focusAfterDel.IsEmpty() && focusAfterDel != StringView("vl_row_3"));
        CHECK(stack.IsWindowElementHitTarget(StringView("core47_vlist_win"), focusAfterDel));

        const ui::UiVirtualListStats stAfter = vlist.GetStats();
        CHECK(stAfter.peakActiveSlots <= 16u);
        CHECK(stAfter.slotRecycles > stBefore.slotRecycles);
        CHECK(stAfter.slotPreservedHits > stBefore.slotPreservedHits);
        CHECK(stAfter.asyncCommitsAccepted >= 1u && stAfter.staleAsyncCommitsRejected >= 9u);

        // 8c-2. G-04 same-context same-modelName live-duplicate rejection + clean destroy/recreate cycle (0 leaks)
        {
            // While `vlist` is live and bound to "core47_vl", duplicate bind on SAME context MUST still return AlreadyExists!
            ui::UiVirtualizedListController dupVlist;
            OK(dupVlist.Initialize(vCfg));
            CHECK(dupVlist.BindToDataModel(bCfg).Code() == ErrorCode::AlreadyExists);
            CHECK(!dupVlist.IsBoundToDataModel());
            dupVlist.Shutdown();
        }
        vlist.Shutdown();
        OK(stack.CloseWindow(StringView("core47_vlist_win")));

        // Recreate with the EXACT same modelName "core47_vl" on the SAME uiCtx across 12 cycles (> kMaxDataModelsPerContext=8),
        // exercising both UnbindDataModel()+rebind AND Shutdown()+new-instance recreate (including pending-field teardown!).
        {
            ui::UiVirtualListConfig recCfg = vCfg;
            recCfg.totalItemCount = 12u;
            for (uint32_t cycle = 0u; cycle < 12u; ++cycle) {
                ui::UiVirtualizedListController recList;
                OK(recList.Initialize(recCfg));
                OK(recList.BindToDataModel(bCfg));
                CHECK(recList.IsBoundToDataModel());
                // Exercise UnbindDataModel() + immediate same-name rebind on even cycles.
                if (cycle % 2u == 0u) {
                    recList.UnbindDataModel();
                    CHECK(!recList.IsBoundToDataModel());
                    OK(recList.BindToDataModel(bCfg));
                    CHECK(recList.IsBoundToDataModel());
                }
                // Queue pending DataModel writes right before Shutdown() (without UpdateContext) to verify pendingFields unlink!
                OK(recList.SelectIndex(static_cast<int32_t>(cycle % 12u)));
                CHECK(recList.SyncDataModel().IsOk());
                if (cycle == 11u) {
                    // Final cycle: mount a fresh window bound to recreated data-model="core47_vl" and verify live DOM!
                    OK(stack.PushWindow(vlWin));
                    OK(stack.Update(0.0));
                    ui::UiFixedText<256> recRow0{};
                    OK(stack.GetWindowElementText(StringView("core47_vlist_win"), StringView("vl_row_0"), recRow0));
                    CHECK(strstr(recRow0.CStr(), "Row#800000") != nullptr);
                    OK(stack.CloseWindow(StringView("core47_vlist_win")));
                }
                recList.Shutdown();
            }
            // Flush context after pending-field unlinking to prove zero dangling ModelFieldSlot pointers!
            OK(stack.Update(0.0));
        }

        // 8d. Nested scroll containers: inner wheel isolation, outer wheel independence, & non-finite rejection
        String nestedRml(allocCtx);
        CHECK(nestedRml.TryAppend(StringView(
            "<rml><head><style>"
            "body { font-family: NovaCJK; font-size: 16px; position: absolute; left: 0px; top: 0px; width: 640px; height: 480px; }"
            "scrollbarvertical { width: 12px; }"
            "#outer_scroll { position: absolute; left: 20px; top: 20px; width: 320px; height: 220px; overflow: auto; }"
            "#inner_scroll { display: block; width: 260px; height: 90px; overflow: auto; }"
            ".oitem { display: block; width: 260px; height: 32px; }"
            ".iitem { display: block; width: 220px; height: 28px; }"
            "</style></head><body><div id=\"outer_scroll\">"
            "<button id=\"outer_top\" class=\"oitem\">Top</button><div id=\"inner_scroll\">")));
        for (int i = 0; i < 20; ++i) {
            char b[96]{};
            const int n = snprintf(b, sizeof(b), "<button id=\"in_%d\" class=\"iitem\">In %d</button>", i, i);
            CHECK(n > 0 && nestedRml.TryAppend(StringView(b, static_cast<size_t>(n))));
        }
        CHECK(nestedRml.TryAppend(StringView("</div>")));
        for (int i = 0; i < 20; ++i) {
            char b[96]{};
            const int n = snprintf(b, sizeof(b), "<button id=\"out_%d\" class=\"oitem\">Out %d</button>", i, i);
            CHECK(n > 0 && nestedRml.TryAppend(StringView(b, static_cast<size_t>(n))));
        }
        CHECK(nestedRml.TryAppend(StringView("</div></body></rml>")));

        ui::UiWindowDesc nestedWin{};
        nestedWin.windowId = StringView("core47_nested_win");
        nestedWin.mode = ui::UiWindowMode::Overlay;
        nestedWin.rmlContent = nestedRml.View();
        nestedWin.isInlineRml = true;
        nestedWin.defaultFocusElementId = StringView("in_0");
        OK(stack.PushWindow(nestedWin));
        OK(stack.Update(0.0));

        const ui::UiRectI innerRect =
            stack.GetWindowElementRect(StringView("core47_nested_win"), StringView("inner_scroll")).Value();
        const ui::UiRectI outerRect =
            stack.GetWindowElementRect(StringView("core47_nested_win"), StringView("outer_scroll")).Value();
        CHECK(!innerRect.IsEmpty() && !outerRect.IsEmpty());

        // Wheel over inner_scroll scrolls ONLY inner_scroll (even past bottom clamp!)
        CHECK(stack.ProcessPointerMove(innerRect.CenterX(), innerRect.CenterY()).IsOk());
        CHECK(uiSys.ProcessPointerWheel(uiCtx, 0.0f, 3.0f).IsOk());
        for (int t = 0; t < 20; ++t) {
            OK(stack.Update(0.05));
        }
        float inL = 0.0f, inT = 0.0f, outL = 0.0f, outT = 0.0f;
        OK(stack.GetWindowElementScroll(StringView("core47_nested_win"), StringView("inner_scroll"), inL, inT));
        OK(stack.GetWindowElementScroll(StringView("core47_nested_win"), StringView("outer_scroll"), outL, outT));
        CHECK(inT > 0.0f && outT == 0.0f);

        for (int w = 0; w < 20; ++w) {
            CHECK(uiSys.ProcessPointerWheel(uiCtx, 0.0f, 3.0f).IsOk());
        }
        for (int t = 0; t < 25; ++t) {
            OK(stack.Update(0.05));
        }
        float inClamped = 0.0f, outAfterInnerBottom = 0.0f;
        OK(stack.GetWindowElementScroll(StringView("core47_nested_win"), StringView("inner_scroll"), inL, inClamped));
        OK(stack.GetWindowElementScroll(StringView("core47_nested_win"), StringView("outer_scroll"), outL,
                                        outAfterInnerBottom));
        CHECK(inClamped > inT && outAfterInnerBottom == 0.0f);

        // Set both independently, then wheel outer area outside inner_scroll -> ONLY outer scrolls!
        OK(stack.SetWindowElementScroll(StringView("core47_nested_win"), StringView("inner_scroll"), 0.0f, 40.0f));
        OK(stack.SetWindowElementScroll(StringView("core47_nested_win"), StringView("outer_scroll"), 0.0f, 60.0f));
        OK(stack.Update(0.0));
        CHECK(stack.ProcessPointerMove(outerRect.CenterX(), outerRect.y + outerRect.height - 20).IsOk());
        CHECK(uiSys.ProcessPointerWheel(uiCtx, 0.0f, 2.0f).IsOk());
        for (int t = 0; t < 20; ++t) {
            OK(stack.Update(0.05));
        }
        float inAfterOuter = 0.0f, outAfterOuter = 0.0f;
        OK(stack.GetWindowElementScroll(StringView("core47_nested_win"), StringView("inner_scroll"), inL, inAfterOuter));
        OK(stack.GetWindowElementScroll(StringView("core47_nested_win"), StringView("outer_scroll"), outL,
                                        outAfterOuter));
        CHECK(fabsf(inAfterOuter - 40.0f) < 1.0f && outAfterOuter > 60.0f);

        // Reject non-finite wheel/scroll inputs
        CHECK(uiSys.ProcessPointerWheel(uiCtx, 0.0f, NAN).Code() == ErrorCode::InvalidArgument);
        CHECK(stack.SetWindowElementScroll(StringView("core47_nested_win"), StringView("inner_scroll"), 0.0f, INFINITY)
                  .Code() == ErrorCode::InvalidArgument);

        printf("CORE47_METRICS domNodes=%u rowPool=%u peakActiveSlots=%u rebinds=%llu preserved=%llu "
               "modelWrites=%llu peakHeapBytes=%llu nestedInnerMax=%.1f nestedOuter=%.1f\n",
               static_cast<unsigned>(domNodeCount0), static_cast<unsigned>(domRowBtnCount0),
               static_cast<unsigned>(stAfter.peakActiveSlots),
               static_cast<unsigned long long>(stAfter.slotRecycles - stBefore.slotRecycles),
               static_cast<unsigned long long>(stAfter.slotPreservedHits - stBefore.slotPreservedHits),
               static_cast<unsigned long long>(stAfter.modelFieldWrites - stBefore.modelFieldWrites),
               static_cast<unsigned long long>(peakAlloc.PeakBytes()), inClamped, outAfterOuter);

        stack.Shutdown();
        OK(uiSys.DestroyContext(uiCtx));
        uiSys.Shutdown();
        CHECK(dev.WaitIdle().IsOk() && dev.Stats().liveResources == 0u);
    }

    // ------------------------------------------------------------------------
    // 9. CORE-49: UI Asset Hot-Reload (Theme/Font/Atlas), Tail-Failure Rollback,
    //    Same-ID Retry, In-Place Texture Swap & Live GPU Reclamation (0 leaks)
    // ------------------------------------------------------------------------
    {
        auto fillSolidRgba = [](Array<uint8_t>& buf, uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b,
                                uint8_t a) noexcept -> bool {
            buf.Clear();
            const size_t total = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
            if (!buf.Reserve(total)) {
                return false;
            }
            for (size_t i = 0u; i < total; i += 4u) {
                (void)buf.TryPushBack(r);
                (void)buf.TryPushBack(g);
                (void)buf.TryPushBack(b);
                (void)buf.TryPushBack(a);
            }
            return true;
        };

        // 9b. CORE-49 G-03: In-place UI <img> texture reload, intrinsic resize, live GPU reclamation, & 80-round soak
        uint32_t g03TexReleased = 0u;
        uint32_t g03SoakReleased = 0u;
        {
            render::Graphics2D g2d;
            OK(g2d.Initialize(heap.Context(), 512u, 8192u, 16384u));

            ui::UiSystem uiSys;
            ui::UiSystemConfig uiCfg{};
            uiCfg.allocator = heap.Context();
            uiCfg.device = &dev;
            uiCfg.graphics2D = &g2d;
            OK(uiSys.Initialize(uiCfg));

            const Result<ui::UiContextHandle> ctxRes = uiSys.CreateContext(StringView("core49_g03_ctx"), 640, 384, 1.0f);
            CHECK(ctxRes.IsOk());
            const ui::UiContextHandle uiCtx = ctxRes.Value();

            ui::UiWindowStack stack;
            ui::UiWindowStackConfig stCfg{};
            stCfg.allocator = heap.Context();
            stCfg.uiSystem = &uiSys;
            stCfg.context = uiCtx;
            stCfg.initialLocaleTag = StringView("en-US");
            OK(stack.Initialize(stCfg));

            Array<uint8_t> red32(heap.Context());
            Array<uint8_t> green32(heap.Context());
            Array<uint8_t> blue48(heap.Context());
            CHECK(fillSolidRgba(red32, 32u, 32u, 220u, 40u, 40u, 255u));
            CHECK(fillSolidRgba(green32, 32u, 32u, 40u, 220u, 60u, 255u));
            CHECK(fillSolidRgba(blue48, 48u, 48u, 40u, 90u, 230u, 255u));

            OK(uiSys.RegisterTextureAsset(StringView("sheet.rgba"), 32u, 32u, red32.AsSpan()));

            static const char* kImgWinRml =
                "<rml><head><style>"
                "body { font-family: NovaCJK; font-size: 16px; position: absolute; left: 0px; top: 0px; width: 640px; height: 384px; }"
                "#icon_box { position: absolute; left: 20px; top: 20px; }"
                "#hero_img { display: inline-block; }"
                "</style></head><body><div id=\"icon_box\"><img id=\"hero_img\" src=\"sheet.rgba\"/></div></body></rml>";

            ui::UiWindowDesc imgWin{};
            imgWin.windowId = StringView("img_hot_win");
            imgWin.mode = ui::UiWindowMode::Overlay;
            imgWin.rmlContent = StringView(kImgWinRml);
            imgWin.isInlineRml = true;
            OK(stack.PushWindow(imgWin));
            OK(stack.Update(0.0));

            auto renderAndFindImgHandle = [&]() noexcept -> uint64_t {
                g2d.BeginFrame();
                if (uiSys.RenderContext(uiCtx, &g2d).IsErr()) {
                    return 0u;
                }
                const Span<const ui::UiDrawRecord> draws = uiSys.LastFrameDraws();
                uint64_t found = 0u;
                for (size_t i = 0u; i < draws.Size(); ++i) {
                    if (draws[i].textureHandle != 0u && draws[i].vertexCount == 4u && draws[i].indexCount == 6u) {
                        found = draws[i].textureHandle;
                        break;
                    }
                }
                const rhi::SubmissionToken tok = dev.LastSubmittedToken();
                uiSys.NotifyFrameSubmitted(tok);
                dev.CompleteAllSubmissions();
                (void)uiSys.CollectDeferredDeletions(tok);
                return found;
            };

            const uint64_t tex1 = renderAndFindImgHandle();
            CHECK(tex1 != 0u);
            const ui::UiRectI rect1 = stack.GetWindowElementRect(StringView("img_hot_win"), StringView("hero_img")).Value();
            CHECK(rect1.width == 32 && rect1.height == 32);
            const ui::UiRenderStats st1 = uiSys.GetRenderStats();
            CHECK(st1.activeTextures == 1u && st1.texturesReleased == 0u);

            // Truncated RGBA8 update MUST fail closed without swapping or releasing live texture!
            CHECK(uiSys.RegisterTextureAsset(StringView("sheet.rgba"), 32u, 32u, Span<const uint8_t>(red32.Data(), 16u))
                      .Code() == ErrorCode::BufferTooSmall);
            const uint64_t texAfterBad = renderAndFindImgHandle();
            CHECK(texAfterBad == tex1);
            CHECK(uiSys.GetRenderStats().activeTextures == 1u && uiSys.GetRenderStats().texturesReleased == 0u);

            // In-place same-size hot-reload MUST release old texture and load new texture on live doc!
            OK(uiSys.RegisterTextureAsset(StringView("sheet.rgba"), 32u, 32u, green32.AsSpan()));
            CHECK(uiSys.GetRenderStats().texturesReleased >= 1u);
            OK(stack.Update(0.0));
            const uint64_t tex2 = renderAndFindImgHandle();
            CHECK(tex2 != 0u && tex2 != tex1);
            CHECK(uiSys.GetRenderStats().activeTextures == 1u);

            // In-place resized hot-reload (32x32 -> 48x48) MUST swap handle AND update intrinsic DOM dimensions!
            OK(uiSys.RegisterTextureAsset(StringView("sheet.rgba"), 48u, 48u, blue48.AsSpan()));
            OK(stack.Update(0.0));
            const uint64_t tex3 = renderAndFindImgHandle();
            CHECK(tex3 != 0u && tex3 != tex2);
            const ui::UiRectI rect3 = stack.GetWindowElementRect(StringView("img_hot_win"), StringView("hero_img")).Value();
            CHECK(rect3.width == 48 && rect3.height == 48);
            CHECK(uiSys.GetRenderStats().activeTextures == 1u && uiSys.GetRenderStats().texturesReleased >= 2u);

            // 80 consecutive in-place hot-reload rounds (> legacy 64 cap) MUST never exhaust bridge texture slots!
            uint64_t prevSoakTex = tex3;
            for (uint32_t round = 0u; round < 80u; ++round) {
                const Span<const uint8_t> pixels = (round % 2u == 0u) ? red32.AsSpan() : green32.AsSpan();
                OK(uiSys.RegisterTextureAsset(StringView("sheet.rgba"), 32u, 32u, pixels));
                OK(stack.Update(0.0));
                const uint64_t curTex = renderAndFindImgHandle();
                CHECK(curTex != 0u && curTex != prevSoakTex);
                CHECK(uiSys.GetRenderStats().activeTextures == 1u);
                prevSoakTex = curTex;
            }
            g03SoakReleased = uiSys.GetRenderStats().texturesReleased;
            CHECK(g03SoakReleased >= 82u);

            // Close document + UnregisterTextureAsset MUST release and reclaim GPU texture DURING live execution!
            OK(stack.CloseWindow(StringView("img_hot_win")));
            OK(stack.Update(0.0));
            uiSys.UnregisterTextureAsset(StringView("sheet.rgba"));
            dev.CompleteAllSubmissions();
            (void)uiSys.CollectDeferredDeletions(dev.LastSubmittedToken());
            const ui::UiRenderStats stAfterUnreg = uiSys.GetRenderStats();
            g03TexReleased = stAfterUnreg.texturesReleased;
            CHECK(stAfterUnreg.activeTextures == 0u && stAfterUnreg.texturesReleased >= 83u);
            CHECK(stAfterUnreg.deferredPendingGeometries == 0u);

            stack.Shutdown();
            OK(uiSys.DestroyContext(uiCtx));
            uiSys.Shutdown();
            CHECK(dev.WaitIdle().IsOk() && dev.Stats().liveResources == 0u);
        }

        // 9d. CORE-49 G-02: Direct UiSystem::LoadFontFaceFromMemory SFNT validation +
        //     UiSystem::SetRasterizer dirty-layout invalidation & failing-rasterizer recovery (0 leaks)
        bool g02CorruptRejected = false;
        bool g02RastDirtyCaught = false;
        {
            class DirectFailRasterizer final : public ui::IGlyphRasterizer {
            public:
                [[nodiscard]] ui::GlyphRasterizerBackend BackendKind() const noexcept override {
                    return ui::GlyphRasterizerBackend::DesktopDeterministic;
                }
                [[nodiscard]] ui::FontFaceMetrics QueryFaceMetrics(StringView, uint16_t px, uint16_t,
                                                                   float scale) const noexcept override {
                    ui::FontFaceMetrics m{};
                    m.pixelSize = static_cast<int32_t>(px);
                    m.scale = scale;
                    return m;
                }
                [[nodiscard]] bool RasterizeGlyph(const ui::GlyphRasterizeRequest&, Span<uint8_t>,
                                                  ui::RasterizedGlyphInfo& outInfo) noexcept override {
                    outInfo = ui::RasterizedGlyphInfo{};
                    outInfo.found = false;
                    outInfo.hostFailed = true;
                    return false;
                }
            };

            render::Graphics2D g2d;
            OK(g2d.Initialize(heap.Context(), 512u, 8192u, 16384u));

            ui::UiSystem uiSys;
            ui::UiSystemConfig uiCfg{};
            uiCfg.allocator = heap.Context();
            uiCfg.device = &dev;
            uiCfg.graphics2D = &g2d;
            OK(uiSys.Initialize(uiCfg));

            const Result<ui::UiContextHandle> ctxRes =
                uiSys.CreateContext(StringView("core49_g02_ctx"), 640, 384, 1.0f);
            CHECK(ctxRes.IsOk());
            const ui::UiContextHandle uiCtx = ctxRes.Value();

            ui::UiWindowStack stack;
            ui::UiWindowStackConfig stCfg{};
            stCfg.allocator = heap.Context();
            stCfg.uiSystem = &uiSys;
            stCfg.context = uiCtx;
            stCfg.initialLocaleTag = StringView("en-US");
            OK(stack.Initialize(stCfg));

            static const char* kFontTestRml =
                "<rml><head><style>"
                "body { font-family: NovaCJK; font-size: 16px; position: absolute; left: 0px; top: 0px; width: 640px; height: 384px; }"
                "#lbl { position: absolute; left: 16px; top: 16px; width: 300px; height: 32px; }"
                "</style></head><body><div id=\"lbl\">CORE49 G02 Font Test</div></body></rml>";
            ui::UiWindowDesc fWin{};
            fWin.windowId = StringView("font_g02_win");
            fWin.mode = ui::UiWindowMode::Overlay;
            fWin.rmlContent = StringView(kFontTestRml);
            fWin.isInlineRml = true;
            OK(stack.PushWindow(fWin));
            OK(stack.Update(0.0));

            g2d.BeginFrame();
            OK(uiSys.RenderContext(uiCtx, &g2d));
            dev.CompleteAllSubmissions();
            (void)uiSys.CollectDeferredDeletions(dev.LastSubmittedToken());

            // Corrupt & truncated SFNT bytes MUST fail closed without bumping font version!
            const int32_t verInitial = uiSys.GetPrimaryFontVersion(16);
            const uint8_t corruptBytes[8] = {0xDEu, 0xADu, 0xBEu, 0xEFu, 0x00u, 0xFFu, 0x13u, 0x37u};
            const uint8_t truncSfnt[16] = {
                0x00u, 0x01u, 0x00u, 0x00u, 0x00u, 0x04u, 0x00u, 0x40u,
                0x00u, 0x00u, 0x00u, 0x00u, 'h',   'e',   'a',   'd'};
            CHECK(uiSys.LoadFontFaceFromMemory(StringView("CorruptG02"),
                                               Span<const uint8_t>(corruptBytes, sizeof(corruptBytes)), 400u, false,
                                               false)
                      .Code() == ErrorCode::IncompatibleContent);
            CHECK(uiSys.GetPrimaryFontVersion(16) == verInitial);
            CHECK(uiSys.LoadFontFaceFromMemory(StringView("TruncG02"),
                                               Span<const uint8_t>(truncSfnt, sizeof(truncSfnt)), 400u, false, false)
                      .Code() == ErrorCode::IncompatibleContent);
            CHECK(uiSys.GetPrimaryFontVersion(16) == verInitial);
            g02CorruptRejected = true;

            // Valid SFNT header MUST succeed and bump primary font version!
            const uint8_t validSfnt[28] = {
                0x00u, 0x01u, 0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x10u, 0x00u, 0x00u, 0x00u, 0x00u,
                'h',   'e',   'a',   'd',   0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x1Cu,
                0x00u, 0x00u, 0x00u, 0x00u};
            OK(uiSys.LoadFontFaceFromMemory(StringView("ValidG02"), Span<const uint8_t>(validSfnt, sizeof(validSfnt)),
                                            400u, false, false));
            const int32_t verAfterValid = uiSys.GetPrimaryFontVersion(16);
            CHECK(verAfterValid > verInitial);

            // SetRasterizer with failing rasterizer MUST mark live context & document layouts dirty
            // so the very next UpdateContext + RenderContext (with zero DOM edits!) catches the failure!
            DirectFailRasterizer failRast{};
            uiSys.SetRasterizer(&failRast);
            const int32_t verAfterFailRast = uiSys.GetPrimaryFontVersion(16);
            CHECK(verAfterFailRast > verAfterValid);
            OK(uiSys.UpdateContext(uiCtx, 0.0));
            g2d.BeginFrame();
            const Result<void> failRender = uiSys.RenderContext(uiCtx, &g2d);
            CHECK(failRender.IsErr());
            g02RastDirtyCaught = true;

            // Restoring default rasterizer MUST mark context/document dirty again and recover cleanly!
            uiSys.SetRasterizer(nullptr);
            CHECK(uiSys.GetPrimaryFontVersion(16) > verAfterFailRast);
            OK(uiSys.UpdateContext(uiCtx, 0.0));
            g2d.BeginFrame();
            OK(uiSys.RenderContext(uiCtx, &g2d));
            dev.CompleteAllSubmissions();
            (void)uiSys.CollectDeferredDeletions(dev.LastSubmittedToken());

            stack.Shutdown();
            OK(uiSys.DestroyContext(uiCtx));
            uiSys.Shutdown();
            CHECK(dev.WaitIdle().IsOk() && dev.Stats().liveResources == 0u);
        }

        // 9a & 9c. CORE-49 G-01a + G-01b + G-02 + G-03 + G-04: Runtime2DApp Theme JSON rollback/same-ID retry,
        //          active-theme in-place ReplaceTheme, AND unified {Theme, Font, Atlas} two-phase + one-shot
        //          hot-reload batch (before-fail, after-fail, fixed next-valid single-switch, stale ticket, & 0 leaks)!
        {
            class FaultyProbeRasterizer final : public ui::IGlyphRasterizer {
            public:
                [[nodiscard]] ui::GlyphRasterizerBackend BackendKind() const noexcept override {
                    return ui::GlyphRasterizerBackend::DesktopDeterministic;
                }
                [[nodiscard]] ui::FontFaceMetrics QueryFaceMetrics(StringView, uint16_t px, uint16_t,
                                                                   float scale) const noexcept override {
                    ui::FontFaceMetrics m{};
                    m.pixelSize = static_cast<int32_t>(px);
                    m.scale = scale;
                    return m;
                }
                [[nodiscard]] bool RasterizeGlyph(const ui::GlyphRasterizeRequest&, Span<uint8_t>,
                                                  ui::RasterizedGlyphInfo& outInfo) noexcept override {
                    outInfo = ui::RasterizedGlyphInfo{};
                    outInfo.found = false;
                    outInfo.hostFailed = true;
                    return false;
                }
            };

            UiScriptTestHost host{};
            Runtime2DApp app;
            ProjectConfig cfg{};
            cfg.allocator = heap.Context();
            cfg.device = &dev;
            cfg.scriptHost = &host;
            cfg.gameId = StringView("core49_hotreload");
            cfg.buildId = StringView("r18-core49");
            cfg.sessionId = 9491u;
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

            g_observedStack = nullptr;
            OK(app.Initialize(cfg));
            CHECK(g_observedStack != nullptr);

            // Seed initial UI texture assets (sheet.rgba + old_badge.rgba) and push a settings window with <img> & focus.
            Array<uint8_t> sheetV1(heap.Context());
            Array<uint8_t> sheetV2(heap.Context());
            Array<uint8_t> oldBadge(heap.Context());
            CHECK(fillSolidRgba(sheetV1, 32u, 32u, 200u, 50u, 50u, 255u));
            CHECK(fillSolidRgba(sheetV2, 48u, 48u, 50u, 210u, 90u, 255u));
            CHECK(fillSolidRgba(oldBadge, 16u, 16u, 230u, 200u, 40u, 255u));
            OK(RegisterRuntimeUiTextureAsset(app, StringView("sheet.rgba"), 32u, 32u, sheetV1.AsSpan()));
            OK(RegisterRuntimeUiTextureAsset(app, StringView("old_badge.rgba"), 16u, 16u, oldBadge.AsSpan()));

            static const char* kSettingsHotRml =
                "<rml><head><link type=\"text/rcss\" href=\"default_hud.rcss\"/></head>"
                "<body><div id=\"settings_panel\" style=\"position:absolute;left:24px;top:160px;width:340px;height:180px;\">"
                "<img id=\"hero_icon\" src=\"sheet.rgba\"/>"
                "<img id=\"old_badge\" src=\"old_badge.rgba\"/>"
                "<button id=\"btn_apply\" style=\"width:120px;height:32px;\">Apply</button>"
                "</div></body></rml>";
            StringView reqHits[1] = {StringView("btn_apply")};
            UiWindowRequest setWin{};
            setWin.windowId = StringView("settings_hot");
            setWin.mode = UiLayerMode::Overlay;
            setWin.rmlContent = StringView(kSettingsHotRml);
            setWin.defaultFocusElementId = StringView("btn_apply");
            setWin.requiredHitElementIds = Span<const StringView>(reqHits, 1u);
            OK(app.PushUiWindow(setWin));
            OK(g_observedStack->FocusWindowElement(StringView("settings_hot"), StringView("btn_apply")));
            OK(app.RenderFrame());
            dev.CompleteAllSubmissions();

            // 9a. G-01a exact repro: MountRuntimeUiThemeConfigJson fails on broken RCSS -> 0 reg leak -> fixed same-ID succeeds!
            const ui::UiThemeState g01Before = QueryRuntimeUiThemeState(app);
            static const char* kHotV2BrokenRcssJson =
                "{\"ui\":{\"defaultTheme\":\"hot_v2\",\"themes\":[{\"id\":\"hot_v2\","
                "\"stylesheet\":\"body { width: 640px; height: 384px; } button { broken_decl\",\"inlineStylesheet\":true,"
                "\"tokens\":[{\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#223344ff\"},"
                "{\"name\":\"color.text.primary\",\"kind\":\"color\",\"value\":\"#ffffffff\"},"
                "{\"name\":\"spacing.panel\",\"kind\":\"spacing\",\"value\":14},"
                "{\"name\":\"spacing.gap\",\"kind\":\"spacing\",\"value\":8},"
                "{\"name\":\"font.scale.title\",\"kind\":\"fontScale\",\"value\":1.2}]}]}}";
            CHECK(MountRuntimeUiThemeConfigJson(app, StringView(kHotV2BrokenRcssJson)).IsErr());
            const ui::UiThemeState g01AfterFail = QueryRuntimeUiThemeState(app);
            CHECK(g01AfterFail.registeredThemeCount == g01Before.registeredThemeCount);
            CHECK(g01AfterFail.themeGeneration == g01Before.themeGeneration);
            CHECK(g01AfterFail.activeThemeId.Equals(g01Before.activeThemeId.View()));
            CHECK(!g01AfterFail.hasPendingSwitch);

            // Fixed same-ID "hot_v2" JSON MUST succeed (NO AlreadyExists leak!)
            static const char* kHotV2FixedJson =
                "{\"ui\":{\"defaultTheme\":\"hot_v2\",\"themes\":[{\"id\":\"hot_v2\","
                "\"tokens\":[{\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#223344ff\"},"
                "{\"name\":\"color.text.primary\",\"kind\":\"color\",\"value\":\"#ffffffff\"},"
                "{\"name\":\"spacing.panel\",\"kind\":\"spacing\",\"value\":14},"
                "{\"name\":\"spacing.gap\",\"kind\":\"spacing\",\"value\":8},"
                "{\"name\":\"font.scale.title\",\"kind\":\"fontScale\",\"value\":1.2}]}]}}";
            OK(MountRuntimeUiThemeConfigJson(app, StringView(kHotV2FixedJson)));
            const ui::UiThemeState g01AfterRetry = QueryRuntimeUiThemeState(app);
            CHECK(g01AfterRetry.activeThemeId.Equals(StringView("hot_v2")));
            CHECK(g01AfterRetry.registeredThemeCount == g01Before.registeredThemeCount + 1u);
            CHECK(g01AfterRetry.themeGeneration == g01Before.themeGeneration + 1u);
            CHECK(g_observedStack->GetThemeSpacing(StringView("spacing.panel")).Value() == 14.0f);

            // 9a-2. CORE-49 G-01b: MountRuntimeUiThemeConfigJson replacing the CURRENTLY ACTIVE theme ("hot_v2")
            //       in-place via UiWindowStack::ReplaceTheme — invalid stylesheet/token/hit-target MUST roll back
            //       atomically preserving prior "hot_v2", and valid replacement MUST swap in-place (+1 gen, 0 reg growth)!
            OK(app.RenderFrame());
            dev.CompleteAllSubmissions();
            const ui::UiThemeState g01bBefore = QueryRuntimeUiThemeState(app);
            uint32_t g01bDrawsBefore = 0u;
            uint64_t g01bImgBefore = 0u;
            const uint64_t g01bSigBefore =
                QueryRuntimeUiLastFrameDrawSignature(app, &g01bDrawsBefore, &g01bImgBefore);

            auto verifyHotV2Unchanged = [&]() noexcept -> bool {
                const ui::UiThemeState cur = QueryRuntimeUiThemeState(app);
                CHECK(cur.activeThemeId.Equals(StringView("hot_v2")));
                CHECK(cur.themeGeneration == g01bBefore.themeGeneration);
                CHECK(cur.registeredThemeCount == g01bBefore.registeredThemeCount);
                CHECK(!cur.hasPendingSwitch);
                CHECK(g_observedStack->GetThemeSpacing(StringView("spacing.panel")).Value() == 14.0f);
                CHECK(g_observedStack->GetFocusedElementId() == StringView("btn_apply"));
                OK(app.RenderFrame());
                dev.CompleteAllSubmissions();
                uint32_t dNow = 0u;
                uint64_t iNow = 0u;
                const uint64_t sNow = QueryRuntimeUiLastFrameDrawSignature(app, &dNow, &iNow);
                CHECK(dNow == g01bDrawsBefore && iNow == g01bImgBefore && sNow == g01bSigBefore);
                return true;
            };

            // G-01b fail 1: active-theme in-place broken RCSS -> CompileFailed + atomic preserve
            CHECK(MountRuntimeUiThemeConfigJson(app, StringView(kHotV2BrokenRcssJson)).Code() ==
                  ErrorCode::CompileFailed);
            CHECK(verifyHotV2Unchanged());

            // G-01b fail 2: active-theme in-place missing required token -> NotFound + atomic preserve
            static const char* kHotV2MissingTokenJson =
                "{\"ui\":{\"defaultTheme\":\"hot_v2\",\"themes\":[{\"id\":\"hot_v2\","
                "\"tokens\":[{\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#442255ff\"}]}]}}";
            CHECK(MountRuntimeUiThemeConfigJson(app, StringView(kHotV2MissingTokenJson)).Code() == ErrorCode::NotFound);
            CHECK(verifyHotV2Unchanged());

            // G-01b fail 3: active-theme in-place collapsed hit-target -> IncompatibleContent + atomic preserve
            static const char* kHotV2CollapsedHitJson =
                "{\"ui\":{\"defaultTheme\":\"hot_v2\",\"themes\":[{\"id\":\"hot_v2\","
                "\"stylesheet\":\"body { width: 640px; height: 384px; } button { display: none; visibility: hidden; }\",\"inlineStylesheet\":true,"
                "\"tokens\":[{\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#442255ff\"},"
                "{\"name\":\"color.text.primary\",\"kind\":\"color\",\"value\":\"#ffffffff\"},"
                "{\"name\":\"spacing.panel\",\"kind\":\"spacing\",\"value\":22},"
                "{\"name\":\"spacing.gap\",\"kind\":\"spacing\",\"value\":8},"
                "{\"name\":\"font.scale.title\",\"kind\":\"fontScale\",\"value\":1.2}]}]}}";
            CHECK(MountRuntimeUiThemeConfigJson(app, StringView(kHotV2CollapsedHitJson)).Code() ==
                  ErrorCode::IncompatibleContent);
            CHECK(verifyHotV2Unchanged());

            // G-01b pass: valid in-place active replacement of "hot_v2" (same ID, new token values, single +1 gen!)
            static const char* kHotV2InPlaceV2Json =
                "{\"ui\":{\"defaultTheme\":\"hot_v2\",\"themes\":[{\"id\":\"hot_v2\","
                "\"tokens\":[{\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#442255ff\"},"
                "{\"name\":\"color.text.primary\",\"kind\":\"color\",\"value\":\"#f8f8ffff\"},"
                "{\"name\":\"spacing.panel\",\"kind\":\"spacing\",\"value\":22},"
                "{\"name\":\"spacing.gap\",\"kind\":\"spacing\",\"value\":10},"
                "{\"name\":\"font.scale.title\",\"kind\":\"fontScale\",\"value\":1.25}]}]}}";
            OK(MountRuntimeUiThemeConfigJson(app, StringView(kHotV2InPlaceV2Json)));
            const ui::UiThemeState g01bAfter = QueryRuntimeUiThemeState(app);
            CHECK(g01bAfter.activeThemeId.Equals(StringView("hot_v2")));
            CHECK(g01bAfter.registeredThemeCount == g01bBefore.registeredThemeCount);
            CHECK(g01bAfter.themeGeneration == g01bBefore.themeGeneration + 1u);
            CHECK(!g01bAfter.hasPendingSwitch);
            CHECK(g_observedStack->GetThemeSpacing(StringView("spacing.panel")).Value() == 22.0f);
            const ui::UiThemeColor hotV2Bg = g_observedStack->GetThemeColor(StringView("color.panel.bg")).Value();
            CHECK(hotV2Bg.r == 0x44u && hotV2Bg.g == 0x22u && hotV2Bg.b == 0x55u && hotV2Bg.a == 0xFFu);
            CHECK(g_observedStack->GetFocusedElementId() == StringView("btn_apply"));

            // Render once after hot_v2 and capture complete before-fail baseline for unified {Theme, Font, Atlas} batch!
            OK(app.RenderFrame());
            dev.CompleteAllSubmissions();
            const ui::UiThemeState beforeUnified = QueryRuntimeUiThemeState(app);
            const ui::UiRectI panelRectBefore =
                g_observedStack->GetWindowElementRect(StringView("settings_hot"), StringView("settings_panel")).Value();
            const ui::UiRectI iconRectBefore =
                g_observedStack->GetWindowElementRect(StringView("settings_hot"), StringView("hero_icon")).Value();
            CHECK(iconRectBefore.width == 32 && iconRectBefore.height == 32);
            CHECK(g_observedStack->GetFocusedElementId() == StringView("btn_apply"));
            const int32_t fontVerBefore = QueryRuntimeUiPrimaryFontVersion(app, 16);
            uint32_t drawCountBefore = 0u;
            uint64_t imgTexBefore = 0u;
            const uint64_t drawSigBefore =
                QueryRuntimeUiLastFrameDrawSignature(app, &drawCountBefore, &imgTexBefore);
            CHECK(drawCountBefore > 0u && imgTexBefore != 0u);

            auto verifyExactPreservation = [&]() noexcept -> bool {
                const ui::UiThemeState stNow = QueryRuntimeUiThemeState(app);
                CHECK(stNow.activeThemeId.Equals(beforeUnified.activeThemeId.View()));
                CHECK(stNow.themeGeneration == beforeUnified.themeGeneration);
                CHECK(stNow.registeredThemeCount == beforeUnified.registeredThemeCount);
                CHECK(!stNow.hasPendingSwitch);
                CHECK(g_observedStack->GetFocusedElementId() == StringView("btn_apply"));
                const ui::UiRectI pRect =
                    g_observedStack->GetWindowElementRect(StringView("settings_hot"), StringView("settings_panel"))
                        .Value();
                const ui::UiRectI iRect =
                    g_observedStack->GetWindowElementRect(StringView("settings_hot"), StringView("hero_icon")).Value();
                CHECK(pRect.x == panelRectBefore.x && pRect.y == panelRectBefore.y &&
                      pRect.width == panelRectBefore.width && pRect.height == panelRectBefore.height);
                CHECK(iRect.width == 32 && iRect.height == 32);
                CHECK(QueryRuntimeUiPrimaryFontVersion(app, 16) == fontVerBefore);
                OK(app.RenderFrame());
                dev.CompleteAllSubmissions();
                uint32_t drawCountNow = 0u;
                uint64_t imgTexNow = 0u;
                const uint64_t drawSigNow = QueryRuntimeUiLastFrameDrawSignature(app, &drawCountNow, &imgTexNow);
                CHECK(drawCountNow == drawCountBefore && imgTexNow == imgTexBefore && drawSigNow == drawSigBefore);
                return true;
            };

            // Minimal valid SFNT header (TrueType 0x00010000, numTables=1, 12 + 16 = 28 bytes) vs corrupt bytes.
            const uint8_t validSfntBytes[28] = {
                0x00u, 0x01u, 0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x10u, 0x00u, 0x00u, 0x00u, 0x00u,
                'h',   'e',   'a',   'd',   0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x1Cu,
                0x00u, 0x00u, 0x00u, 0x00u};
            const uint8_t corruptFontBytes[8] = {0xDEu, 0xADu, 0xBEu, 0xEFu, 0x00u, 0xFFu, 0x13u, 0x37u};

            static const char* kUnifiedV2Json =
                "{\"ui\":{\"defaultTheme\":\"unified_v2\",\"themes\":[{\"id\":\"unified_v2\","
                "\"tokens\":[{\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#331828ff\"},"
                "{\"name\":\"color.text.primary\",\"kind\":\"color\",\"value\":\"#fff0d8ff\"},"
                "{\"name\":\"spacing.panel\",\"kind\":\"spacing\",\"value\":20},"
                "{\"name\":\"spacing.gap\",\"kind\":\"spacing\",\"value\":12},"
                "{\"name\":\"font.scale.title\",\"kind\":\"fontScale\",\"value\":1.3}]}]}}";

            // 9c-1. Tail failure #1: valid theme + valid font + valid atlas #1 + TRUNCATED last atlas #2!
            {
                const StringView paths[2] = {StringView("sheet.rgba"), StringView("tail_bad.rgba")};
                const uint32_t widths[2] = {48u, 32u};
                const uint32_t heights[2] = {48u, 32u};
                const Span<const uint8_t> spans[2] = {sheetV2.AsSpan(), Span<const uint8_t>(sheetV1.Data(), 12u)};
                CHECK(ApplyRuntimeUiAssetHotReloadBatch(
                          app, StringView(kUnifiedV2Json), StringView(), StringView("NovaHotFont"),
                          Span<const uint8_t>(validSfntBytes, sizeof(validSfntBytes)), 400u, false, false, nullptr,
                          Span<const StringView>(paths, 2u), Span<const uint32_t>(widths, 2u),
                          Span<const uint32_t>(heights, 2u), Span<const Span<const uint8_t>>(spans, 2u),
                          Span<const StringView>())
                          .Code() == ErrorCode::BufferTooSmall);
                CHECK(verifyExactPreservation());
            }

            // 9c-2. Tail failure #2: valid theme + CORRUPT font bytes + valid atlas!
            {
                const StringView paths[1] = {StringView("sheet.rgba")};
                const uint32_t widths[1] = {48u};
                const uint32_t heights[1] = {48u};
                const Span<const uint8_t> spans[1] = {sheetV2.AsSpan()};
                CHECK(ApplyRuntimeUiAssetHotReloadBatch(
                          app, StringView(kUnifiedV2Json), StringView(), StringView("NovaHotFont"),
                          Span<const uint8_t>(corruptFontBytes, sizeof(corruptFontBytes)), 400u, false, false, nullptr,
                          Span<const StringView>(paths, 1u), Span<const uint32_t>(widths, 1u),
                          Span<const uint32_t>(heights, 1u), Span<const Span<const uint8_t>>(spans, 1u),
                          Span<const StringView>())
                          .Code() == ErrorCode::IncompatibleContent);
                CHECK(verifyExactPreservation());
            }

            // 9c-3. Tail failure #3: valid theme + FAULTY candidate rasterizer + valid atlas!
            {
                FaultyProbeRasterizer badRast{};
                const StringView paths[1] = {StringView("sheet.rgba")};
                const uint32_t widths[1] = {48u};
                const uint32_t heights[1] = {48u};
                const Span<const uint8_t> spans[1] = {sheetV2.AsSpan()};
                CHECK(ApplyRuntimeUiAssetHotReloadBatch(
                          app, StringView(kUnifiedV2Json), StringView(), StringView("NovaHotFont"),
                          Span<const uint8_t>(validSfntBytes, sizeof(validSfntBytes)), 400u, false, false, &badRast,
                          Span<const StringView>(paths, 1u), Span<const uint32_t>(widths, 1u),
                          Span<const uint32_t>(heights, 1u), Span<const Span<const uint8_t>>(spans, 1u),
                          Span<const StringView>())
                          .Code() == ErrorCode::InvalidState);
                CHECK(verifyExactPreservation());
            }

            // 9c-4. Tail failure #4: broken RCSS theme + valid font + valid atlas!
            {
                static const char* kUnifiedBadRcssJson =
                    "{\"ui\":{\"defaultTheme\":\"unified_v2\",\"themes\":[{\"id\":\"unified_v2\","
                    "\"stylesheet\":\"missing_unified.rcss\",\"inlineStylesheet\":false,"
                    "\"tokens\":[{\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#331828ff\"},"
                    "{\"name\":\"color.text.primary\",\"kind\":\"color\",\"value\":\"#fff0d8ff\"},"
                    "{\"name\":\"spacing.panel\",\"kind\":\"spacing\",\"value\":20},"
                    "{\"name\":\"spacing.gap\",\"kind\":\"spacing\",\"value\":12},"
                    "{\"name\":\"font.scale.title\",\"kind\":\"fontScale\",\"value\":1.3}]}]}}";
                const StringView paths[1] = {StringView("sheet.rgba")};
                const uint32_t widths[1] = {48u};
                const uint32_t heights[1] = {48u};
                const Span<const uint8_t> spans[1] = {sheetV2.AsSpan()};
                CHECK(ApplyRuntimeUiAssetHotReloadBatch(
                          app, StringView(kUnifiedBadRcssJson), StringView(), StringView("NovaHotFont"),
                          Span<const uint8_t>(validSfntBytes, sizeof(validSfntBytes)), 400u, false, false, nullptr,
                          Span<const StringView>(paths, 1u), Span<const uint32_t>(widths, 1u),
                          Span<const uint32_t>(heights, 1u), Span<const Span<const uint8_t>>(spans, 1u),
                          Span<const StringView>())
                          .IsErr());
                CHECK(verifyExactPreservation());
            }

            // 9c-5. Two-phase Begin -> pre-commit isolation -> explicit Rollback -> StaleLease guard!
            {
                const StringView paths[1] = {StringView("sheet.rgba")};
                const uint32_t widths[1] = {48u};
                const uint32_t heights[1] = {48u};
                const Span<const uint8_t> spans[1] = {sheetV2.AsSpan()};
                const Result<uint64_t> stagedRes = BeginRuntimeUiAssetHotReloadBatch(
                    app, StringView(kUnifiedV2Json), StringView(), StringView("NovaHotFont"),
                    Span<const uint8_t>(validSfntBytes, sizeof(validSfntBytes)), 400u, false, false, nullptr,
                    Span<const StringView>(paths, 1u), Span<const uint32_t>(widths, 1u),
                    Span<const uint32_t>(heights, 1u), Span<const Span<const uint8_t>>(spans, 1u),
                    Span<const StringView>());
                CHECK(stagedRes.IsOk() && stagedRes.Value() > 0u);
                // While staged (before commit), active theme/layout/draw signature MUST still be old!
                CHECK(QueryRuntimeUiThemeState(app).activeThemeId.Equals(StringView("hot_v2")));
                CHECK(QueryRuntimeUiThemeState(app).themeGeneration == beforeUnified.themeGeneration);
                // Second concurrent Begin MUST be rejected while first batch is active!
                CHECK(BeginRuntimeUiAssetHotReloadBatch(
                          app, StringView(), StringView("default"), StringView(), Span<const uint8_t>(), 400u, false,
                          false, nullptr, Span<const StringView>(), Span<const uint32_t>(), Span<const uint32_t>(),
                          Span<const Span<const uint8_t>>(), Span<const StringView>())
                          .Code() == ErrorCode::InvalidState);
                OK(RollbackRuntimeUiAssetHotReloadBatch(app, stagedRes.Value()));
                // Stale ticket rollback/commit MUST fail with StaleLease!
                CHECK(RollbackRuntimeUiAssetHotReloadBatch(app, stagedRes.Value()).Code() == ErrorCode::StaleLease);
                CHECK(CommitRuntimeUiAssetHotReloadBatch(app, stagedRes.Value()).Code() == ErrorCode::StaleLease);
                CHECK(verifyExactPreservation());
            }

            // 9c-6. Fixed next-valid unified reload: SINGLE switch of Theme + Font + Atlas + Retire old atlas!
            const uint32_t texRelBeforeCommit = QueryRuntimeUiRenderStats(app).texturesReleased;
            {
                const StringView paths[1] = {StringView("sheet.rgba")};
                const uint32_t widths[1] = {48u};
                const uint32_t heights[1] = {48u};
                const Span<const uint8_t> spans[1] = {sheetV2.AsSpan()};
                const StringView retirePaths[1] = {StringView("old_badge.rgba")};
                const Result<uint64_t> ticketRes = BeginRuntimeUiAssetHotReloadBatch(
                    app, StringView(kUnifiedV2Json), StringView(), StringView("NovaHotFont"),
                    Span<const uint8_t>(validSfntBytes, sizeof(validSfntBytes)), 400u, false, false, nullptr,
                    Span<const StringView>(paths, 1u), Span<const uint32_t>(widths, 1u),
                    Span<const uint32_t>(heights, 1u), Span<const Span<const uint8_t>>(spans, 1u),
                    Span<const StringView>(retirePaths, 1u));
                CHECK(ticketRes.IsOk() && ticketRes.Value() > 0u);
                OK(CommitRuntimeUiAssetHotReloadBatch(app, ticketRes.Value()));
                // Double commit & late rollback MUST return StaleLease (single switch guaranteed!).
                CHECK(CommitRuntimeUiAssetHotReloadBatch(app, ticketRes.Value()).Code() == ErrorCode::StaleLease);
                CHECK(RollbackRuntimeUiAssetHotReloadBatch(app, ticketRes.Value()).Code() == ErrorCode::StaleLease);
            }

            const ui::UiThemeState afterUnified = QueryRuntimeUiThemeState(app);
            CHECK(afterUnified.activeThemeId.Equals(StringView("unified_v2")));
            CHECK(afterUnified.themeGeneration == beforeUnified.themeGeneration + 1u);
            CHECK(afterUnified.registeredThemeCount == beforeUnified.registeredThemeCount + 1u);
            CHECK(!afterUnified.hasPendingSwitch);
            CHECK(g_observedStack->GetFocusedElementId() == StringView("btn_apply"));
            CHECK(QueryRuntimeUiPrimaryFontVersion(app, 16) > fontVerBefore);

            OK(app.RenderFrame());
            dev.CompleteAllSubmissions();
            uint32_t drawCountAfter = 0u;
            uint64_t imgTexAfter = 0u;
            (void)QueryRuntimeUiLastFrameDrawSignature(app, &drawCountAfter, &imgTexAfter);
            CHECK(imgTexAfter != 0u && imgTexAfter != imgTexBefore);
            const ui::UiRectI iconRectAfter =
                g_observedStack->GetWindowElementRect(StringView("settings_hot"), StringView("hero_icon")).Value();
            CHECK(iconRectAfter.width == 48 && iconRectAfter.height == 48);
            const ui::UiRenderStats rsAfterCommit = QueryRuntimeUiRenderStats(app);
            CHECK(rsAfterCommit.texturesReleased >= texRelBeforeCommit + 2u);

            // 9e. JOINT G-01a + G-01b + G-02 + G-03 + G-04: ApplyRuntimeUiAssetHotReloadBatch & Begin/Rollback/Commit
            //     replacing CURRENTLY ACTIVE theme ("unified_v2") IN-PLACE + font + live atlas swap!
            Array<uint8_t> sheetV3(heap.Context());
            CHECK(fillSolidRgba(sheetV3, 24u, 24u, 90u, 140u, 240u, 255u));
            const ui::UiThemeState jointBefore = QueryRuntimeUiThemeState(app);
            const int32_t jointFontVerBefore = QueryRuntimeUiPrimaryFontVersion(app, 16);
            const uint32_t jointTexRelBefore = QueryRuntimeUiRenderStats(app).texturesReleased;
            uint32_t jointDrawsBefore = 0u;
            uint64_t jointImgTexBefore = 0u;
            const uint64_t jointSigBefore =
                QueryRuntimeUiLastFrameDrawSignature(app, &jointDrawsBefore, &jointImgTexBefore);
            CHECK(jointImgTexBefore != 0u);
            CHECK(g_observedStack->GetThemeSpacing(StringView("spacing.panel")).Value() == 20.0f);

            auto verifyJointExactPreservation = [&]() noexcept -> bool {
                const ui::UiThemeState stNow = QueryRuntimeUiThemeState(app);
                CHECK(stNow.activeThemeId.Equals(StringView("unified_v2")));
                CHECK(stNow.themeGeneration == jointBefore.themeGeneration);
                CHECK(stNow.registeredThemeCount == jointBefore.registeredThemeCount);
                CHECK(!stNow.hasPendingSwitch);
                CHECK(g_observedStack->GetThemeSpacing(StringView("spacing.panel")).Value() == 20.0f);
                CHECK(g_observedStack->GetFocusedElementId() == StringView("btn_apply"));
                const ui::UiRectI iRect =
                    g_observedStack->GetWindowElementRect(StringView("settings_hot"), StringView("hero_icon")).Value();
                CHECK(iRect.width == 48 && iRect.height == 48);
                CHECK(QueryRuntimeUiPrimaryFontVersion(app, 16) == jointFontVerBefore);
                OK(app.RenderFrame());
                dev.CompleteAllSubmissions();
                uint32_t dNow = 0u;
                uint64_t iNow = 0u;
                const uint64_t sNow = QueryRuntimeUiLastFrameDrawSignature(app, &dNow, &iNow);
                CHECK(dNow == jointDrawsBefore && iNow == jointImgTexBefore && sNow == jointSigBefore);
                return true;
            };

            static const char* kUnifiedInPlaceValidJson =
                "{\"ui\":{\"defaultTheme\":\"unified_v2\",\"themes\":[{\"id\":\"unified_v2\","
                "\"tokens\":[{\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#183828ff\"},"
                "{\"name\":\"color.text.primary\",\"kind\":\"color\",\"value\":\"#e8fff0ff\"},"
                "{\"name\":\"spacing.panel\",\"kind\":\"spacing\",\"value\":28},"
                "{\"name\":\"spacing.gap\",\"kind\":\"spacing\",\"value\":14},"
                "{\"name\":\"font.scale.title\",\"kind\":\"fontScale\",\"value\":1.35}]}]}}";

            // 9e-1. Active-theme in-place broken RCSS + valid font + valid atlas -> CompileFailed, 0 mutation!
            {
                static const char* kUnifiedInPlaceBadRcss =
                    "{\"ui\":{\"defaultTheme\":\"unified_v2\",\"themes\":[{\"id\":\"unified_v2\","
                    "\"stylesheet\":\"body { width: 640px; } button { broken_prop\",\"inlineStylesheet\":true,"
                    "\"tokens\":[{\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#183828ff\"},"
                    "{\"name\":\"color.text.primary\",\"kind\":\"color\",\"value\":\"#e8fff0ff\"},"
                    "{\"name\":\"spacing.panel\",\"kind\":\"spacing\",\"value\":28},"
                    "{\"name\":\"spacing.gap\",\"kind\":\"spacing\",\"value\":14},"
                    "{\"name\":\"font.scale.title\",\"kind\":\"fontScale\",\"value\":1.35}]}]}}";
                const StringView paths[1] = {StringView("sheet.rgba")};
                const uint32_t widths[1] = {24u};
                const uint32_t heights[1] = {24u};
                const Span<const uint8_t> spans[1] = {sheetV3.AsSpan()};
                CHECK(ApplyRuntimeUiAssetHotReloadBatch(
                          app, StringView(kUnifiedInPlaceBadRcss), StringView(), StringView("NovaJointFont"),
                          Span<const uint8_t>(validSfntBytes, sizeof(validSfntBytes)), 400u, false, false, nullptr,
                          Span<const StringView>(paths, 1u), Span<const uint32_t>(widths, 1u),
                          Span<const uint32_t>(heights, 1u), Span<const Span<const uint8_t>>(spans, 1u),
                          Span<const StringView>())
                          .Code() == ErrorCode::CompileFailed);
                CHECK(verifyJointExactPreservation());
            }

            // 9e-2. Active-theme in-place missing token + valid font + valid atlas -> NotFound, 0 mutation!
            {
                static const char* kUnifiedInPlaceMissingTok =
                    "{\"ui\":{\"defaultTheme\":\"unified_v2\",\"themes\":[{\"id\":\"unified_v2\","
                    "\"tokens\":[{\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#183828ff\"}]}]}}";
                const StringView paths[1] = {StringView("sheet.rgba")};
                const uint32_t widths[1] = {24u};
                const uint32_t heights[1] = {24u};
                const Span<const uint8_t> spans[1] = {sheetV3.AsSpan()};
                CHECK(ApplyRuntimeUiAssetHotReloadBatch(
                          app, StringView(kUnifiedInPlaceMissingTok), StringView(), StringView("NovaJointFont"),
                          Span<const uint8_t>(validSfntBytes, sizeof(validSfntBytes)), 400u, false, false, nullptr,
                          Span<const StringView>(paths, 1u), Span<const uint32_t>(widths, 1u),
                          Span<const uint32_t>(heights, 1u), Span<const Span<const uint8_t>>(spans, 1u),
                          Span<const StringView>())
                          .Code() == ErrorCode::NotFound);
                CHECK(verifyJointExactPreservation());
            }

            // 9e-3. Active-theme in-place collapsed hit-target + valid font + valid atlas -> IncompatibleContent, 0 mutation!
            {
                static const char* kUnifiedInPlaceCollapsedHit =
                    "{\"ui\":{\"defaultTheme\":\"unified_v2\",\"themes\":[{\"id\":\"unified_v2\","
                    "\"stylesheet\":\"body { width: 640px; height: 384px; } button { display: none; visibility: hidden; }\",\"inlineStylesheet\":true,"
                    "\"tokens\":[{\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#183828ff\"},"
                    "{\"name\":\"color.text.primary\",\"kind\":\"color\",\"value\":\"#e8fff0ff\"},"
                    "{\"name\":\"spacing.panel\",\"kind\":\"spacing\",\"value\":28},"
                    "{\"name\":\"spacing.gap\",\"kind\":\"spacing\",\"value\":14},"
                    "{\"name\":\"font.scale.title\",\"kind\":\"fontScale\",\"value\":1.35}]}]}}";
                const StringView paths[1] = {StringView("sheet.rgba")};
                const uint32_t widths[1] = {24u};
                const uint32_t heights[1] = {24u};
                const Span<const uint8_t> spans[1] = {sheetV3.AsSpan()};
                CHECK(ApplyRuntimeUiAssetHotReloadBatch(
                          app, StringView(kUnifiedInPlaceCollapsedHit), StringView(), StringView("NovaJointFont"),
                          Span<const uint8_t>(validSfntBytes, sizeof(validSfntBytes)), 400u, false, false, nullptr,
                          Span<const StringView>(paths, 1u), Span<const uint32_t>(widths, 1u),
                          Span<const uint32_t>(heights, 1u), Span<const Span<const uint8_t>>(spans, 1u),
                          Span<const StringView>())
                          .Code() == ErrorCode::IncompatibleContent);
                CHECK(verifyJointExactPreservation());
            }

            // 9e-4. Valid active-theme in-place + corrupt SFNT font + valid atlas -> IncompatibleContent, 0 mutation!
            {
                const StringView paths[1] = {StringView("sheet.rgba")};
                const uint32_t widths[1] = {24u};
                const uint32_t heights[1] = {24u};
                const Span<const uint8_t> spans[1] = {sheetV3.AsSpan()};
                CHECK(ApplyRuntimeUiAssetHotReloadBatch(
                          app, StringView(kUnifiedInPlaceValidJson), StringView(), StringView("NovaJointFont"),
                          Span<const uint8_t>(corruptFontBytes, sizeof(corruptFontBytes)), 400u, false, false, nullptr,
                          Span<const StringView>(paths, 1u), Span<const uint32_t>(widths, 1u),
                          Span<const uint32_t>(heights, 1u), Span<const Span<const uint8_t>>(spans, 1u),
                          Span<const StringView>())
                          .Code() == ErrorCode::IncompatibleContent);
                CHECK(verifyJointExactPreservation());
            }

            // 9e-5. Valid active-theme in-place + failing rasterizer + valid atlas -> InvalidState, 0 mutation!
            {
                FaultyProbeRasterizer badRast{};
                const StringView paths[1] = {StringView("sheet.rgba")};
                const uint32_t widths[1] = {24u};
                const uint32_t heights[1] = {24u};
                const Span<const uint8_t> spans[1] = {sheetV3.AsSpan()};
                CHECK(ApplyRuntimeUiAssetHotReloadBatch(
                          app, StringView(kUnifiedInPlaceValidJson), StringView(), StringView("NovaJointFont"),
                          Span<const uint8_t>(validSfntBytes, sizeof(validSfntBytes)), 400u, false, false, &badRast,
                          Span<const StringView>(paths, 1u), Span<const uint32_t>(widths, 1u),
                          Span<const uint32_t>(heights, 1u), Span<const Span<const uint8_t>>(spans, 1u),
                          Span<const StringView>())
                          .Code() == ErrorCode::InvalidState);
                CHECK(verifyJointExactPreservation());
            }

            // 9e-6. Valid active-theme in-place + valid SFNT + truncated tail atlas -> BufferTooSmall, 0 mutation!
            {
                const StringView paths[2] = {StringView("sheet.rgba"), StringView("tail_trunc.rgba")};
                const uint32_t widths[2] = {24u, 32u};
                const uint32_t heights[2] = {24u, 32u};
                const Span<const uint8_t> spans[2] = {sheetV3.AsSpan(), Span<const uint8_t>(sheetV3.Data(), 12u)};
                CHECK(ApplyRuntimeUiAssetHotReloadBatch(
                          app, StringView(kUnifiedInPlaceValidJson), StringView(), StringView("NovaJointFont"),
                          Span<const uint8_t>(validSfntBytes, sizeof(validSfntBytes)), 400u, false, false, nullptr,
                          Span<const StringView>(paths, 2u), Span<const uint32_t>(widths, 2u),
                          Span<const uint32_t>(heights, 2u), Span<const Span<const uint8_t>>(spans, 2u),
                          Span<const StringView>())
                          .Code() == ErrorCode::BufferTooSmall);
                CHECK(verifyJointExactPreservation());
            }

            // 9e-7. Two-phase Begin for active-theme in-place replace -> pre-commit isolation -> Rollback + StaleLease!
            {
                static const char* kUnifiedInPlaceWithSibling =
                    "{\"ui\":{\"defaultTheme\":\"unified_v2\",\"themes\":["
                    "{\"id\":\"sibling_rollback\",\"tokens\":[{\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#111111ff\"}]},"
                    "{\"id\":\"unified_v2\",\"tokens\":[{\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#183828ff\"},"
                    "{\"name\":\"color.text.primary\",\"kind\":\"color\",\"value\":\"#e8fff0ff\"},"
                    "{\"name\":\"spacing.panel\",\"kind\":\"spacing\",\"value\":28},"
                    "{\"name\":\"spacing.gap\",\"kind\":\"spacing\",\"value\":14},"
                    "{\"name\":\"font.scale.title\",\"kind\":\"fontScale\",\"value\":1.35}]}]}}";
                const StringView paths[1] = {StringView("sheet.rgba")};
                const uint32_t widths[1] = {24u};
                const uint32_t heights[1] = {24u};
                const Span<const uint8_t> spans[1] = {sheetV3.AsSpan()};
                const Result<uint64_t> tRes = BeginRuntimeUiAssetHotReloadBatch(
                    app, StringView(kUnifiedInPlaceWithSibling), StringView(), StringView("NovaJointFont"),
                    Span<const uint8_t>(validSfntBytes, sizeof(validSfntBytes)), 400u, false, false, nullptr,
                    Span<const StringView>(paths, 1u), Span<const uint32_t>(widths, 1u),
                    Span<const uint32_t>(heights, 1u), Span<const Span<const uint8_t>>(spans, 1u),
                    Span<const StringView>());
                CHECK(tRes.IsOk() && tRes.Value() > 0u);
                // Before Commit: live active theme tokens & generation MUST NOT have mutated yet!
                CHECK(QueryRuntimeUiThemeState(app).themeGeneration == jointBefore.themeGeneration);
                CHECK(g_observedStack->GetThemeSpacing(StringView("spacing.panel")).Value() == 20.0f);
                OK(RollbackRuntimeUiAssetHotReloadBatch(app, tRes.Value()));
                CHECK(RollbackRuntimeUiAssetHotReloadBatch(app, tRes.Value()).Code() == ErrorCode::StaleLease);
                CHECK(CommitRuntimeUiAssetHotReloadBatch(app, tRes.Value()).Code() == ErrorCode::StaleLease);
                CHECK(verifyJointExactPreservation());
            }

            // 9e-8. Fixed joint one-shot ApplyRuntimeUiAssetHotReloadBatch replacing active "unified_v2" IN-PLACE +
            //       valid SFNT font + live 48x48 -> 24x24 atlas swap: SINGLE atomic switch!
            {
                const StringView paths[1] = {StringView("sheet.rgba")};
                const uint32_t widths[1] = {24u};
                const uint32_t heights[1] = {24u};
                const Span<const uint8_t> spans[1] = {sheetV3.AsSpan()};
                OK(ApplyRuntimeUiAssetHotReloadBatch(
                    app, StringView(kUnifiedInPlaceValidJson), StringView(), StringView("NovaJointFont"),
                    Span<const uint8_t>(validSfntBytes, sizeof(validSfntBytes)), 400u, false, false, nullptr,
                    Span<const StringView>(paths, 1u), Span<const uint32_t>(widths, 1u),
                    Span<const uint32_t>(heights, 1u), Span<const Span<const uint8_t>>(spans, 1u),
                    Span<const StringView>()));
            }
            const ui::UiThemeState jointAfter = QueryRuntimeUiThemeState(app);
            CHECK(jointAfter.activeThemeId.Equals(StringView("unified_v2")));
            CHECK(jointAfter.registeredThemeCount == jointBefore.registeredThemeCount);
            CHECK(jointAfter.themeGeneration == jointBefore.themeGeneration + 1u);
            CHECK(!jointAfter.hasPendingSwitch);
            CHECK(g_observedStack->GetThemeSpacing(StringView("spacing.panel")).Value() == 28.0f);
            const ui::UiThemeColor jointBg = g_observedStack->GetThemeColor(StringView("color.panel.bg")).Value();
            CHECK(jointBg.r == 0x18u && jointBg.g == 0x38u && jointBg.b == 0x28u && jointBg.a == 0xFFu);
            CHECK(g_observedStack->GetFocusedElementId() == StringView("btn_apply"));
            CHECK(QueryRuntimeUiPrimaryFontVersion(app, 16) > jointFontVerBefore);
            OK(app.RenderFrame());
            dev.CompleteAllSubmissions();
            uint32_t jointDrawsAfter = 0u;
            uint64_t jointImgTexAfter = 0u;
            (void)QueryRuntimeUiLastFrameDrawSignature(app, &jointDrawsAfter, &jointImgTexAfter);
            CHECK(jointImgTexAfter != 0u && jointImgTexAfter != jointImgTexBefore);
            const ui::UiRectI jointIconAfter =
                g_observedStack->GetWindowElementRect(StringView("settings_hot"), StringView("hero_icon")).Value();
            CHECK(jointIconAfter.width == 24 && jointIconAfter.height == 24);
            const ui::UiRenderStats jointRsAfter = QueryRuntimeUiRenderStats(app);
            CHECK(jointRsAfter.texturesReleased >= jointTexRelBefore + 1u);

            // Verify Restart() cleans up an uncommitted staged batch without leaking themes or heap memory!
            {
                static const char* kRestartStagedJson =
                    "{\"ui\":{\"defaultTheme\":\"restart_staged\",\"themes\":[{\"id\":\"restart_staged\","
                    "\"tokens\":[{\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#101010ff\"},"
                    "{\"name\":\"color.text.primary\",\"kind\":\"color\",\"value\":\"#ffffffff\"},"
                    "{\"name\":\"spacing.panel\",\"kind\":\"spacing\",\"value\":10},"
                    "{\"name\":\"spacing.gap\",\"kind\":\"spacing\",\"value\":8},"
                    "{\"name\":\"font.scale.title\",\"kind\":\"fontScale\",\"value\":1.0}]}]}}";
                const Result<uint64_t> pendingBeforeRestart = BeginRuntimeUiAssetHotReloadBatch(
                    app, StringView(kRestartStagedJson), StringView(), StringView(), Span<const uint8_t>(), 400u,
                    false, false, nullptr, Span<const StringView>(), Span<const uint32_t>(), Span<const uint32_t>(),
                    Span<const Span<const uint8_t>>(), Span<const StringView>());
                CHECK(pendingBeforeRestart.IsOk());
                OK(app.Restart());
                dev.CompleteAllSubmissions();
                CHECK(QueryRuntimeUiThemeState(app).activeThemeId.Equals(StringView("unified_v2")));
                CHECK(!QueryRuntimeUiThemeState(app).hasPendingSwitch);
                CHECK(QueryRuntimeUiThemeState(app).registeredThemeCount == jointAfter.registeredThemeCount);
                CHECK(CommitRuntimeUiAssetHotReloadBatch(app, pendingBeforeRestart.Value()).Code() ==
                      ErrorCode::StaleLease);
            }

            printf("CORE49_METRICS g01a_reg_leak=0 g01b_inplace_replace=1 g02_corrupt_rejected=%d "
                   "g02_rast_dirty_caught=%d g03_inplace_swap=1 g03_soak_released=%u g03_final_released=%u "
                   "g04_theme_gen=%llu->%llu->%llu g04_font_ver=%d->%d->%d g04_tex_released=%u->%u->%u\n",
                   g02CorruptRejected ? 1 : 0, g02RastDirtyCaught ? 1 : 0, static_cast<unsigned>(g03SoakReleased),
                   static_cast<unsigned>(g03TexReleased),
                   static_cast<unsigned long long>(beforeUnified.themeGeneration),
                   static_cast<unsigned long long>(afterUnified.themeGeneration),
                   static_cast<unsigned long long>(jointAfter.themeGeneration), fontVerBefore, jointFontVerBefore,
                   QueryRuntimeUiPrimaryFontVersion(app, 16), static_cast<unsigned>(texRelBeforeCommit),
                   static_cast<unsigned>(rsAfterCommit.texturesReleased),
                   static_cast<unsigned>(jointRsAfter.texturesReleased));

            app.Shutdown();
            CHECK(dev.WaitIdle().IsOk() && dev.Stats().liveResources == 0u);
        }
    }

    devRes.Value().Reset();
    return true;
}

struct GamepadCrossWireScriptHost final : IScriptHost2D {
    static constexpr uint64_t kActJump = 101u;
    static constexpr uint64_t kActDash = 102u;
    static constexpr uint64_t kActAttack = 103u;
    static constexpr uint64_t kActMoveStick = 104u;

    uint32_t jumpPresses = 0u;
    uint32_t dashPresses = 0u;
    uint32_t attackPresses = 0u;
    bool jumpHeld = false;
    bool dashHeld = false;
    bool attackHeld = false;
    float stickX = 0.0f;
    float stickY = 0.0f;

    uint32_t uiConfirmOkCount = 0u;
    uint32_t uiConfirmCancelCount = 0u;
    uint32_t uiMenuActionCount = 0u;
    uint32_t uiLastActionId = 0u;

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
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x5232304750554931); }
    bool SupportsWorldContext() const noexcept override { return true; }
    Result<void> ResetWorld(IScriptWorldContext&) noexcept override { return Result<void>::Success(); }

    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        if (const auto s = world.ReadAction(kActJump); s.IsOk()) {
            if (s.Value().justPressed) {
                ++jumpPresses;
            }
            jumpHeld = s.Value().held;
        }
        if (const auto s = world.ReadAction(kActDash); s.IsOk()) {
            if (s.Value().justPressed) {
                ++dashPresses;
            }
            dashHeld = s.Value().held;
        }
        if (const auto s = world.ReadAction(kActAttack); s.IsOk()) {
            if (s.Value().justPressed) {
                ++attackPresses;
            }
            attackHeld = s.Value().held;
        }
        if (const auto s = world.ReadAction(kActMoveStick); s.IsOk()) {
            stickX = s.Value().x;
            stickY = s.Value().y;
        }
        const uint32_t uiCount = world.UiActionEventCount();
        for (uint32_t i = 0u; i < uiCount; ++i) {
            const auto ev = world.ReadUiActionEvent(i);
            if (ev.IsOk()) {
                uiLastActionId = ev.Value().actionId;
                if (ev.Value().actionId == 104u) {
                    ++uiConfirmOkCount;
                } else if (ev.Value().actionId == 105u) {
                    ++uiConfirmCancelCount;
                } else if (ev.Value().actionId >= 200u) {
                    ++uiMenuActionCount;
                }
            }
        }
        return Result<void>::Success();
    }
};

Result<void> ConfigureGamepadCrossWireHud(ui::UiWindowStack& stack) noexcept {
    g_observedStack = &stack;
    Result<void> r = stack.BindModelAction(StringView("game_ui"), StringView("menu_tl"), 201u);
    if (r.IsOk()) r = stack.BindModelAction(StringView("game_ui"), StringView("menu_tr"), 202u);
    if (r.IsOk()) r = stack.BindModelAction(StringView("game_ui"), StringView("menu_bl"), 203u);
    if (r.IsOk()) r = stack.BindModelAction(StringView("game_ui"), StringView("confirm_ok"), 104u);
    if (r.IsOk()) r = stack.BindModelAction(StringView("game_ui"), StringView("confirm_cancel"), 105u);
    return r;
}

bool RunRuntimeGamepadUiCrossWireTests(HeapAllocator& heap) noexcept {
    using namespace nova::input;
    constexpr uint32_t kGamepadSouth = 1u;
    constexpr uint32_t kGamepadEast = 2u;
    constexpr uint32_t kGamepadWest = 3u;
    constexpr uint32_t kGamepadDpadUp = 13u;
    constexpr uint32_t kGamepadDpadDown = 14u;
    constexpr uint32_t kGamepadDpadLeft = 15u;
    constexpr uint32_t kGamepadDpadRight = 16u;
    constexpr uint32_t kGamepadLeftStick = 201u;

    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto devRes = rhi::NullDevice::Create(heap.Context(), desc);
    CHECK(devRes.IsOk());
    auto& dev = *devRes.Value();

    {
        GamepadCrossWireScriptHost host{};
        Runtime2DApp app;

        static constexpr ActionDef actions[] = {
            {GamepadCrossWireScriptHost::kActJump, ActionValueType::Button, AggregateMode::MaxMagnitude, 0u, 1u},
            {GamepadCrossWireScriptHost::kActDash, ActionValueType::Button, AggregateMode::MaxMagnitude, 0u, 1u},
            {GamepadCrossWireScriptHost::kActAttack, ActionValueType::Button, AggregateMode::MaxMagnitude, 0u, 1u},
            {GamepadCrossWireScriptHost::kActMoveStick, ActionValueType::Axis2D, AggregateMode::SumClamp, 0u, 1u},
        };
        static constexpr InputBinding bindings[] = {
            {1001u, GamepadCrossWireScriptHost::kActJump, DeviceKind::Gamepad, kGamepadSouth, 0u, 0u, 0u, kNoSlot,
             Calibration{}, kModNone},
            {1002u, GamepadCrossWireScriptHost::kActDash, DeviceKind::Gamepad, kGamepadEast, 0u, 0u, 0u, kNoSlot,
             Calibration{}, kModNone},
            {1003u, GamepadCrossWireScriptHost::kActAttack, DeviceKind::Gamepad, kGamepadWest, 0u, 0u, 0u, kNoSlot,
             Calibration{}, kModNone},
            {1004u, GamepadCrossWireScriptHost::kActMoveStick, DeviceKind::Gamepad, kGamepadLeftStick, 0u, 0u, 0u,
             kNoSlot, Calibration{}, kModNone},
        };

        ProjectConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.device = &dev;
        cfg.scriptHost = &host;
        cfg.gameId = StringView("r20_gp_ui_wire");
        cfg.buildId = StringView("r20-cross-wire-gamepad");
        cfg.sessionId = 9201u;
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
        cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitRequired;
        cfg.customActions = Span<const ActionDef>(actions, 4u);
        cfg.customBindings = Span<const InputBinding>(bindings, 4u);
        cfg.rcssOverrideUtf8 = StringView(kThemedHudRcss);
        // No initial HUD window pushed yet (depth == 0) so we can verify both empty-stack gameplay
        // and multi-layer UI navigation/modal/auto-close paths in one deterministic session.
        cfg.configureHud = &ConfigureGamepadCrossWireHud;

        g_observedStack = nullptr;
        OK(app.Initialize(cfg));
        CHECK(g_observedStack != nullptr);
        CHECK(app.UiWindowStackDepth() == 0u);

        uint64_t hostUs = 1000u;
        auto nextUs = [&]() noexcept -> uint64_t {
            hostUs += 500u;
            return hostUs;
        };

        // --------------------------------------------------------------------
        // A. Fail-closed checks & empty-stack gameplay baseline via REAL FeedGamepadButton
        // --------------------------------------------------------------------
        CHECK(app.FeedGamepadButton(DeviceId{}, kGamepadSouth, true, nextUs()).Code() == ErrorCode::InvalidHandle);
        const auto padRes = app.ConnectGamepadInput(nextUs());
        CHECK(padRes.IsOk());
        const DeviceId pad = padRes.Value();
        CHECK(app.FeedGamepadButton(pad, 0u, true, nextUs()).Code() == ErrorCode::InvalidArgument);

        OK(app.FeedGamepadButton(pad, kGamepadSouth, true, nextUs()));
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(host.jumpPresses == 1u && host.jumpHeld);
        CHECK(g_observedStack->GetInputModalityState().activeModality == ui::UiInputModality::Gamepad);
        OK(app.FeedGamepadButton(pad, kGamepadSouth, false, nextUs()));
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(!host.jumpHeld);

        // --------------------------------------------------------------------
        // B. Interactive overlay + KBM pointer capture canceled by FeedGamepadStick modality sync
        // --------------------------------------------------------------------
        static constexpr const char* kGamepadMenuRml =
            "<rml><head><link type=\"text/rcss\" href=\"default_hud.rcss\"/></head>"
            "<body><div style=\"position:absolute;left:40px;top:40px;width:440px;height:220px;\" data-model=\"game_ui\">"
            "<button id=\"gp_tl\" style=\"position:absolute;left:16px;top:16px;width:120px;height:44px;margin-top:0px;\" "
            "data-event-click=\"menu_tl(201)\">TopLeft</button>"
            "<button id=\"gp_tr\" style=\"position:absolute;left:160px;top:16px;width:120px;height:44px;margin-top:0px;\" "
            "data-event-click=\"menu_tr(202)\">TopRight</button>"
            "<button id=\"gp_bl\" style=\"position:absolute;left:16px;top:96px;width:120px;height:44px;margin-top:0px;\" "
            "data-event-click=\"menu_bl(203)\">BotLeft</button>"
            "<button id=\"gp_dis\" style=\"position:absolute;left:160px;top:96px;width:120px;height:44px;margin-top:0px;\" "
            "disabled=\"disabled\" data-event-click=\"confirm_cancel(105)\">Disabled</button>"
            "<button id=\"gp_passive\" style=\"position:absolute;left:304px;top:16px;width:110px;height:44px;margin-top:0px;"
            "pointer-events:none;focus:none;\" data-event-click=\"confirm_cancel(105)\">Passive</button>"
            "</div></body></rml>";

        UiWindowRequest menuReq{};
        menuReq.windowId = StringView("gp_menu");
        menuReq.mode = UiLayerMode::Overlay;
        menuReq.rmlContent = StringView(kGamepadMenuRml);
        menuReq.defaultFocusElementId = StringView("gp_tl");
        menuReq.handleBackAction = true;
        OK(app.PushUiWindow(menuReq));
        CHECK(app.UiWindowStackDepth() == 1u && app.TopUiWindowId() == StringView("gp_menu"));
        CHECK(g_observedStack->GetFocusedElementId() == StringView("gp_tl"));

        // Press mouse button on #gp_tl -> active UI pointer capture in KeyboardMouse modality.
        const auto tlRectRes = g_observedStack->GetWindowElementRect(StringView("gp_menu"), StringView("gp_tl"));
        CHECK(tlRectRes.IsOk() && tlRectRes.Value().width > 0 && tlRectRes.Value().height > 0);
        const float tlX = static_cast<float>(tlRectRes.Value().x + tlRectRes.Value().width / 2);
        const float tlY = static_cast<float>(tlRectRes.Value().y + tlRectRes.Value().height / 2);
        OK(app.FeedPointerButton(ControlCode(PhysicalKey::MouseLeft), true, tlX, tlY, 1u, nextUs()));
        CHECK(g_observedStack->IsPointerCaptureActive());
        CHECK(g_observedStack->GetInputModalityState().activeModality == ui::UiInputModality::KeyboardMouse);

        // Move gamepad stick -> UiWindowStack::SetInputModality(Gamepad) cancels active pointer capture!
        OK(app.FeedGamepadStick(pad, kGamepadLeftStick, 0.85f, 0.0f, nextUs()));
        CHECK(g_observedStack->GetInputModalityState().activeModality == ui::UiInputModality::Gamepad);
        CHECK(g_observedStack->GetInputModalityState().pointerHoverSuppressed);
        CHECK(!g_observedStack->IsPointerCaptureActive());
        // Old mouse release must not trigger a click!
        const uint32_t menuActionsBeforeRelease = host.uiMenuActionCount;
        OK(app.FeedPointerButton(ControlCode(PhysicalKey::MouseLeft), false, tlX, tlY, 1u, nextUs()));
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(host.uiMenuActionCount == menuActionsBeforeRelease);
        CHECK(g_observedStack->GetInputModalityState().activeModality == ui::UiInputModality::KeyboardMouse);
        OK(app.FeedGamepadStick(pad, kGamepadLeftStick, 0.0f, 0.0f, nextUs()));

        // --------------------------------------------------------------------
        // C. DPad navigation via REAL FeedGamepadButton (skips disabled & passive controls)
        // --------------------------------------------------------------------
        OK(g_observedStack->FocusWindowElement(StringView("gp_menu"), StringView("gp_tl")));
        CHECK(g_observedStack->GetFocusedElementId() == StringView("gp_tl"));

        OK(app.FeedGamepadButton(pad, kGamepadDpadRight, true, nextUs()));
        CHECK(g_observedStack->GetInputModalityState().activeModality == ui::UiInputModality::Gamepad);
        CHECK(g_observedStack->GetFocusedElementId() == StringView("gp_tr"));
        OK(app.FeedGamepadButton(pad, kGamepadDpadRight, false, nextUs()));

        // Down from gp_tr must skip disabled gp_dis and land on gp_bl (or remain valid focusable).
        OK(app.FeedGamepadButton(pad, kGamepadDpadDown, true, nextUs()));
        CHECK(g_observedStack->GetFocusedElementId() != StringView("gp_dis"));
        CHECK(g_observedStack->GetFocusedElementId() != StringView("gp_passive"));
        OK(app.FeedGamepadButton(pad, kGamepadDpadDown, false, nextUs()));

        // Explicitly focus gp_tl, move Down -> gp_bl, then Up -> gp_tl, then Left/Right check.
        OK(g_observedStack->FocusWindowElement(StringView("gp_menu"), StringView("gp_tl")));
        OK(app.FeedGamepadButton(pad, kGamepadDpadDown, true, nextUs()));
        CHECK(g_observedStack->GetFocusedElementId() == StringView("gp_bl"));
        OK(app.FeedGamepadButton(pad, kGamepadDpadDown, false, nextUs()));

        OK(app.FeedGamepadButton(pad, kGamepadDpadUp, true, nextUs()));
        CHECK(g_observedStack->GetFocusedElementId() == StringView("gp_tl"));
        OK(app.FeedGamepadButton(pad, kGamepadDpadUp, false, nextUs()));

        OK(app.FeedGamepadButton(pad, kGamepadDpadRight, true, nextUs()));
        CHECK(g_observedStack->GetFocusedElementId() == StringView("gp_tr"));
        OK(app.FeedGamepadButton(pad, kGamepadDpadRight, false, nextUs()));

        OK(app.FeedGamepadButton(pad, kGamepadDpadLeft, true, nextUs()));
        CHECK(g_observedStack->GetFocusedElementId() == StringView("gp_tl"));
        OK(app.FeedGamepadButton(pad, kGamepadDpadLeft, false, nextUs()));

        // Move focus to gp_tr so we can verify exact focus restore after modal ConfirmDialog closes!
        OK(app.FeedGamepadButton(pad, kGamepadDpadRight, true, nextUs()));
        OK(app.FeedGamepadButton(pad, kGamepadDpadRight, false, nextUs()));
        CHECK(g_observedStack->GetFocusedElementId() == StringView("gp_tr"));

        // --------------------------------------------------------------------
        // D. Modal ConfirmDialog: gameplay anti-sticky release + non-bleed +
        //    unarmed Confirm blocked -> armed Confirm auto-close + focus restore + held Confirm non-leak
        // --------------------------------------------------------------------
        // Hold non-nav gameplay Attack (West) BEFORE modal opens so we verify anti-sticky release while modal is open.
        OK(app.FeedGamepadButton(pad, kGamepadWest, true, nextUs()));
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(host.attackPresses == 1u && host.attackHeld);

        static constexpr const char* kGamepadConfirmRml =
            "<rml><head><link type=\"text/rcss\" href=\"default_hud.rcss\"/></head>"
            "<body><div style=\"position:absolute;left:140px;top:90px;width:320px;height:160px;\" data-model=\"game_ui\">"
            "<button id=\"btn_confirm\" style=\"position:absolute;left:20px;top:40px;width:120px;height:40px;margin-top:0px;\" "
            "data-event-click=\"confirm_ok(104)\">Confirm</button>"
            "<button id=\"btn_cancel\" style=\"position:absolute;left:160px;top:40px;width:120px;height:40px;margin-top:0px;\" "
            "data-event-click=\"confirm_cancel(105)\">Cancel</button>"
            "</div></body></rml>";

        ui::UiConfirmDialogDesc confirmDesc{};
        confirmDesc.windowDesc.windowId = StringView("gp_confirm");
        confirmDesc.windowDesc.mode = ui::UiWindowMode::Modal;
        confirmDesc.windowDesc.rmlContent = StringView(kGamepadConfirmRml);
        confirmDesc.windowDesc.isInlineRml = true;
        confirmDesc.windowDesc.defaultFocusElementId = StringView("btn_confirm");
        confirmDesc.windowDesc.handleBackAction = true;
        confirmDesc.confirmElementId = StringView("btn_confirm");
        confirmDesc.cancelElementId = StringView("btn_cancel");
        confirmDesc.requestTag = 7701u;
        confirmDesc.confirmArmDelaySeconds = 0.25f;
        confirmDesc.allowCancelBeforeArmed = true;
        confirmDesc.allowBackToCancel = true;
        confirmDesc.autoCloseOnDecision = true;
        CHECK(PushRuntimeUiConfirmDialog(app, confirmDesc).IsOk());
        CHECK(app.HasActiveModalUiWindow());
        CHECK(app.UiWindowStackDepth() == 2u && app.TopUiWindowId() == StringView("gp_confirm"));
        CHECK(g_observedStack->GetFocusedElementId() == StringView("btn_confirm"));
        CHECK(!IsRuntimeUiConfirmDialogArmed(app, StringView("gp_confirm")));

        // Release previously-held Attack (West) while modal is open -> anti-sticky release clears gameplay hold!
        OK(app.FeedGamepadButton(pad, kGamepadWest, false, nextUs()));
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(!host.attackHeld);

        // Press non-nav Attack (West) while modal is open -> MUST NOT bleed into gameplay!
        const uint32_t attackBeforeModal = host.attackPresses;
        OK(app.FeedGamepadButton(pad, kGamepadWest, true, nextUs()));
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(host.attackPresses == attackBeforeModal && !host.attackHeld);
        OK(app.FeedGamepadButton(pad, kGamepadWest, false, nextUs()));

        // Unarmed South (Confirm) press -> blocked by ConfirmGuard, 0 actions, 0 gameplay jump bleed!
        const uint32_t jumpBeforeModal = host.jumpPresses;
        const uint32_t confirmOkBefore = host.uiConfirmOkCount;
        OK(app.FeedGamepadButton(pad, kGamepadSouth, true, nextUs()));
        CHECK(app.TopUiWindowId() == StringView("gp_confirm") && app.HasActiveModalUiWindow());
        {
            const auto guardRes = QueryRuntimeUiConfirmDialogResult(app, StringView("gp_confirm"));
            CHECK(guardRes.IsOk());
            CHECK(guardRes.Value().outcome == ui::UiConfirmOutcome::Pending);
            CHECK(guardRes.Value().guardBlockedPrematureConfirm);
            CHECK(guardRes.Value().blockedConfirmAttempts == 1u);
        }
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(host.jumpPresses == jumpBeforeModal && !host.jumpHeld);
        CHECK(host.uiConfirmOkCount == confirmOkBefore);
        OK(app.FeedGamepadButton(pad, kGamepadSouth, false, nextUs()));

        // Advance time >= 0.25s so ConfirmDialog becomes armed.
        for (int i = 0; i < 6; ++i) {
            OK(app.AdvanceFrame(0.05));
            dev.CompleteAllSubmissions();
        }
        CHECK(IsRuntimeUiConfirmDialogArmed(app, StringView("gp_confirm")));

        // Armed South (Confirm) press -> single confirm + auto-close + focus restore to gp_menu/#gp_tr + 0 gameplay bleed!
        const uint32_t menuActionsBeforeConfirm = host.uiMenuActionCount;
        OK(app.FeedGamepadButton(pad, kGamepadSouth, true, nextUs()));
        CHECK(!app.HasActiveModalUiWindow());
        CHECK(app.UiWindowStackDepth() == 1u && app.TopUiWindowId() == StringView("gp_menu"));
        CHECK(g_observedStack->GetFocusedWindowId() == StringView("gp_menu"));
        CHECK(g_observedStack->GetFocusedElementId() == StringView("gp_tr"));
        {
            const ui::UiConfirmDialogResult lastRes = QueryLastRuntimeUiConfirmDialogResult(app);
            CHECK(lastRes.requestTag == 7701u && lastRes.outcome == ui::UiConfirmOutcome::Confirmed);
        }

        // Duplicate held South (Confirm) press BEFORE release -> MUST NOT leak to gp_menu/#gp_tr OR gameplay!
        OK(app.FeedGamepadButton(pad, kGamepadSouth, true, nextUs()));
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(host.uiConfirmOkCount == confirmOkBefore + 1u);
        CHECK(host.uiMenuActionCount == menuActionsBeforeConfirm);
        CHECK(host.jumpPresses == jumpBeforeModal && !host.jumpHeld);

        // Release South (Confirm).
        OK(app.FeedGamepadButton(pad, kGamepadSouth, false, nextUs()));
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(host.jumpPresses == jumpBeforeModal && !host.jumpHeld);

        // --------------------------------------------------------------------
        // E. Cancel (East) closes SINGLE window + held Cancel non-leak + 0 gameplay dash bleed
        // --------------------------------------------------------------------
        UiWindowRequest subReq{};
        subReq.windowId = StringView("gp_sub");
        subReq.mode = UiLayerMode::Overlay;
        subReq.rmlContent = StringView(kGamepadMenuRml);
        subReq.defaultFocusElementId = StringView("gp_bl");
        subReq.handleBackAction = true;
        OK(app.PushUiWindow(subReq));
        CHECK(app.UiWindowStackDepth() == 2u && app.TopUiWindowId() == StringView("gp_sub"));

        const uint32_t dashBeforeCancel = host.dashPresses;
        OK(app.FeedGamepadButton(pad, kGamepadEast, true, nextUs()));
        // Must close ONLY gp_sub, leaving gp_menu alive with focus restored to gp_tr!
        CHECK(app.UiWindowStackDepth() == 1u && app.TopUiWindowId() == StringView("gp_menu"));
        CHECK(g_observedStack->GetFocusedWindowId() == StringView("gp_menu"));
        CHECK(g_observedStack->GetFocusedElementId() == StringView("gp_tr"));

        // Duplicate held East (Cancel) BEFORE release -> MUST NOT close gp_menu OR bleed dash!
        OK(app.FeedGamepadButton(pad, kGamepadEast, true, nextUs()));
        CHECK(app.UiWindowStackDepth() == 1u && app.TopUiWindowId() == StringView("gp_menu"));
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(host.dashPresses == dashBeforeCancel && !host.dashHeld);

        // Release East, then tap East once more -> closes gp_menu (stack depth -> 0).
        OK(app.FeedGamepadButton(pad, kGamepadEast, false, nextUs()));
        OK(app.FeedGamepadButton(pad, kGamepadEast, true, nextUs()));
        CHECK(app.UiWindowStackDepth() == 0u);
        OK(app.FeedGamepadButton(pad, kGamepadEast, false, nextUs()));
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(host.dashPresses == dashBeforeCancel && !host.dashHeld);

        // --------------------------------------------------------------------
        // F. Empty-stack auto-close held-Confirm non-leak, DisconnectGamepadInput & OnFocusLost reset
        // --------------------------------------------------------------------
        // 1. Single modal ConfirmDialog (depth 1 -> 0 on auto-close): held duplicate South MUST NOT bleed to gameplay!
        ui::UiConfirmDialogDesc zeroUnderDesc = confirmDesc;
        zeroUnderDesc.windowDesc.windowId = StringView("gp_confirm_solo");
        zeroUnderDesc.requestTag = 7702u;
        zeroUnderDesc.confirmArmDelaySeconds = 0.0f;
        CHECK(PushRuntimeUiConfirmDialog(app, zeroUnderDesc).IsOk());
        CHECK(app.UiWindowStackDepth() == 1u && app.HasActiveModalUiWindow());

        const uint32_t jumpBeforeSolo = host.jumpPresses;
        OK(app.FeedGamepadButton(pad, kGamepadSouth, true, nextUs()));
        CHECK(app.UiWindowStackDepth() == 0u && !app.HasActiveModalUiWindow());
        // Held duplicate South while stack is now EMPTY must STILL be suppressed until release!
        OK(app.FeedGamepadButton(pad, kGamepadSouth, true, nextUs()));
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(host.jumpPresses == jumpBeforeSolo && !host.jumpHeld);
        // After release, a fresh South press reaches gameplay cleanly!
        OK(app.FeedGamepadButton(pad, kGamepadSouth, false, nextUs()));
        OK(app.FeedGamepadButton(pad, kGamepadSouth, true, nextUs()));
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(host.jumpPresses == jumpBeforeSolo + 1u && host.jumpHeld);
        OK(app.FeedGamepadButton(pad, kGamepadSouth, false, nextUs()));
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(!host.jumpHeld);

        // 2. DisconnectGamepadInput while UI Confirm is held -> cleanly releases UI Confirm without stuck input!
        OK(app.PushUiWindow(menuReq));
        CHECK(app.UiWindowStackDepth() == 1u && g_observedStack->GetFocusedElementId() == StringView("gp_tl"));
        const uint32_t menuBeforeDisc = host.uiMenuActionCount;
        OK(app.FeedGamepadButton(pad, kGamepadSouth, true, nextUs()));
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(host.uiMenuActionCount == menuBeforeDisc + 1u);
        // Disconnect WITHOUT sending South release!
        OK(app.DisconnectGamepadInput(pad, nextUs()));
        // Reconnect new gamepad and immediately press South -> must NOT be stuck!
        const auto pad2Res = app.ConnectGamepadInput(nextUs());
        CHECK(pad2Res.IsOk());
        const DeviceId pad2 = pad2Res.Value();
        OK(app.FeedGamepadButton(pad2, kGamepadSouth, true, nextUs()));
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(host.uiMenuActionCount == menuBeforeDisc + 2u);
        CHECK(g_observedStack->GetFocusedElementId() == StringView("gp_tl"));

        // 3. Host-blocked transition (OnFocusLost) while UI Confirm is STILL held -> cleanly releases UI Confirm!
        OK(app.OnFocusLost(nextUs()));
        CHECK(app.IsHostBlocked());
        // Presses while host-blocked are ignored cleanly.
        OK(app.FeedGamepadButton(pad2, kGamepadSouth, true, nextUs()));
        OK(app.OnFocusGained(nextUs()));
        CHECK(!app.IsHostBlocked());
        // First South press after resume (without prior release) fires cleanly once!
        OK(app.FeedGamepadButton(pad2, kGamepadSouth, true, nextUs()));
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(host.uiMenuActionCount == menuBeforeDisc + 3u);
        OK(app.FeedGamepadButton(pad2, kGamepadSouth, false, nextUs()));
        OK(app.DisconnectGamepadInput(pad2, nextUs()));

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
    if (!RunWindowLocaleTransaction(heap)) {
        return 1;
    }
    if (!RunRuntimeUiComponentsTests(heap)) {
        return 1;
    }
    if (!RunRuntimeGamepadUiCrossWireTests(heap)) {
        return 1;
    }
    if (heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u || heap.InvalidDeallocationCount() != 0u) {
        fprintf(stderr, "LEAK activeCount=%llu activeBytes=%llu invalidDealloc=%llu\n",
                static_cast<unsigned long long>(heap.ActiveCount()),
                static_cast<unsigned long long>(heap.ActiveBytes()),
                static_cast<unsigned long long>(heap.InvalidDeallocationCount()));
        return 2;
    }
    puts("PASS runtime_ui_components (themes, rollback, toasts, tabs, confirm, vlist, gamepad_ui_wire, restart, 0 leaks)");
    return 0;
}
