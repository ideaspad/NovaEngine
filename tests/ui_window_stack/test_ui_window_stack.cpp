#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <utility>

#include "backends/null/null_device.hpp"
#include "commands/command_encoder.hpp"
#include "localization.hpp"
#include "memory/allocator.hpp"
#include "renderer2d.hpp"
#include "text/string.hpp"
#include "ui.hpp"
#include "ui_window_stack.hpp"

namespace {

using namespace nova;
using namespace nova::ui;
using namespace nova::i18n;

uint64_t g_checks = 0u;
uint64_t g_failures = 0u;
uint64_t g_totalAllocs = 0u;
uint64_t g_totalDeallocs = 0u;
uint64_t g_totalLeaks = 0u;
int g_passedSuites = 0;

void CheckCond(bool cond, const char* suite, const char* expr, int line) noexcept {
    ++g_checks;
    if (!cond) {
        printf("FAIL [%s] line %d: %s\n", suite, line, expr);
        ++g_failures;
    }
}

#define CHECK(suite, expr) CheckCond(static_cast<bool>(expr), (suite), #expr, __LINE__)

constexpr uint64_t kFnvOffset = UINT64_C(0xCBF29CE484222325);
constexpr uint64_t kFnvPrime = UINT64_C(0x100000001B3);

[[nodiscard]] uint64_t FoldBytes(uint64_t hash, const void* data, size_t size) noexcept {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        hash ^= static_cast<uint64_t>(p[i]);
        hash *= kFnvPrime;
    }
    return hash;
}

[[nodiscard]] uint64_t FoldU64(uint64_t hash, uint64_t value) noexcept {
    uint8_t le[8]{};
    for (int i = 0; i < 8; ++i) {
        le[i] = static_cast<uint8_t>((value >> (i * 8)) & 0xFFu);
    }
    return FoldBytes(hash, le, sizeof(le));
}

[[nodiscard]] uint64_t FoldStr(uint64_t hash, StringView sv) noexcept {
    hash = FoldU64(hash, static_cast<uint64_t>(sv.Size()));
    if (sv.Data() != nullptr && sv.Size() > 0u) {
        hash = FoldBytes(hash, sv.Data(), sv.Size());
    }
    return hash;
}

struct RhiFixture {
    AllocatorContext allocator{};
    Unique<rhi::NullDevice> device;
    render::Graphics2D g2d;

    [[nodiscard]] bool Init(AllocatorContext alloc) noexcept {
        allocator = alloc;
        rhi::DeviceDesc desc{};
        desc.backend = rhi::BackendType::Null;
        Result<Unique<rhi::NullDevice>> devRes = rhi::NullDevice::Create(allocator, desc);
        if (devRes.IsErr()) {
            return false;
        }
        device = std::move(devRes.Value());
        if (g2d.Initialize(allocator, 256u, 2048u, 4096u).IsErr()) {
            return false;
        }
        return true;
    }
};

void VerifyZeroLeaks(const char* suite, const HeapAllocator& heap) noexcept {
    const uint64_t activeCount = heap.ActiveCount();
    const uint64_t activeBytes = heap.ActiveBytes();
    const uint64_t crossCtx = heap.CrossContextDeallocationCount();
    const uint64_t invalidDealloc = heap.InvalidDeallocationCount();
    const uint64_t allocs = heap.TotalAllocationCount();
    const uint64_t deallocs = heap.TotalDeallocationCount();

    g_totalAllocs += allocs;
    g_totalDeallocs += deallocs;
    g_totalLeaks += activeCount;

    CHECK(suite, activeCount == 0u);
    CHECK(suite, activeBytes == 0u);
    CHECK(suite, crossCtx == 0u);
    CHECK(suite, invalidDealloc == 0u);
    CHECK(suite, allocs == deallocs);
}

// Commercial 4-layer UI stylesheets and documents:
// - Layer 0: HUD (top-left bar at x:20..420, y:20..120)
// - Layer 1: Inventory (left panel at x:40..420, y:160..580)
// - Layer 2: Item Detail (right panel at x:460..840, y:160..540)
// - Layer 3: Confirm Dialog (centered Modal at x:420..860, y:240..480 with full-screen #modal_backdrop)
// - Extra:   Exclusive Settings (fullscreen Exclusive at x:0..1280, y:0..720)
// - Extra:   Empty/No-button Info Panel (for root-focus fallback testing)

static const char* kThemeEnRcss =
    "body { font-family: NovaCJK; font-size: 20px; width: 1280px; height: 720px; position: absolute; left: 0px; top: 0px; }\n"
    ".hud-bar { position: absolute; left: 20px; top: 20px; width: 400px; height: 100px; background-color: #182230; padding: 8px; }\n"
    ".inv-panel { position: absolute; left: 40px; top: 160px; width: 380px; height: 420px; background-color: #202c3d; padding: 12px; }\n"
    ".detail-panel { position: absolute; left: 460px; top: 160px; width: 380px; height: 380px; background-color: #26354a; padding: 12px; }\n"
    ".modal-backdrop { position: absolute; left: 0px; top: 0px; width: 1280px; height: 720px; background-color: #00000099; }\n"
    ".modal-box { position: absolute; left: 420px; top: 240px; width: 440px; height: 240px; background-color: #36222a; padding: 16px; }\n"
    ".exclusive-box { position: absolute; left: 0px; top: 0px; width: 1280px; height: 720px; background-color: #12161e; padding: 24px; }\n"
    "button { display: block; width: 160px; height: 44px; margin-top: 8px; background-color: #3a6ea5; color: #ffffff; }\n"
    ".title { display: block; height: 28px; color: #ffffff; }\n";

static const char* kThemeZhRcss =
    "body { font-family: NovaCJK; font-size: 22px; width: 1280px; height: 720px; position: absolute; left: 0px; top: 0px; }\n"
    ".hud-bar { position: absolute; left: 20px; top: 20px; width: 400px; height: 100px; background-color: #1c2b3a; padding: 8px; }\n"
    ".inv-panel { position: absolute; left: 40px; top: 160px; width: 380px; height: 420px; background-color: #223244; padding: 12px; }\n"
    ".detail-panel { position: absolute; left: 460px; top: 160px; width: 380px; height: 380px; background-color: #293c52; padding: 12px; }\n"
    ".modal-backdrop { position: absolute; left: 0px; top: 0px; width: 1280px; height: 720px; background-color: #000000aa; }\n"
    ".modal-box { position: absolute; left: 420px; top: 240px; width: 440px; height: 240px; background-color: #3d242e; padding: 16px; }\n"
    ".exclusive-box { position: absolute; left: 0px; top: 0px; width: 1280px; height: 720px; background-color: #141923; padding: 24px; }\n"
    "button { display: block; width: 160px; height: 44px; margin-top: 8px; background-color: #2e7d67; color: #ffffff; }\n"
    ".title { display: block; height: 28px; color: #f5f5dc; }\n";

static const char* kBrokenRcss = "body { color: #ff0000; .unclosed_selector { width: 100px; ";

static const char* kHudRmlEn =
    "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
    "<body><div class=\"hud-bar\" data-model=\"game_ui\">"
    "<div id=\"hud_title\" class=\"title\">Main HUD</div>"
    "<button id=\"btn_skill\" data-event-click=\"hud_skill(101)\">Cast Skill</button>"
    "<button id=\"btn_bag\" data-event-click=\"open_bag(100)\">Bag</button>"
    "</div></body></rml>";

static const char* kInventoryRmlEn =
    "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
    "<body><div class=\"inv-panel\" data-model=\"game_ui\">"
    "<div id=\"inv_title\" class=\"title\">Inventory</div>"
    "<button id=\"slot_sword\" data-event-click=\"inv_use(102)\">Iron Sword</button>"
    "<button id=\"slot_potion\" data-event-click=\"inv_use(202)\">Health Potion</button>"
    "<button id=\"slot_shield\" data-event-click=\"inv_use(302)\">Oak Shield</button>"
    "</div></body></rml>";

static const char* kDetailRmlEn =
    "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
    "<body><div class=\"detail-panel\" data-model=\"game_ui\">"
    "<div id=\"detail_title\" class=\"title\">Item Detail</div>"
    "<button id=\"btn_equip\" data-event-click=\"detail_equip(103)\">Equip</button>"
    "<button id=\"btn_delete\" data-event-click=\"detail_delete(103)\">Delete Item</button>"
    "</div></body></rml>";

static const char* kConfirmRmlEn =
    "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
    "<body><div id=\"modal_backdrop\" class=\"modal-backdrop\">"
    "<div class=\"modal-box\" data-model=\"game_ui\">"
    "<div id=\"confirm_title\" class=\"title\">Confirm Delete</div>"
    "<button id=\"btn_confirm\" data-event-click=\"confirm_ok(104)\">Confirm</button>"
    "<button id=\"btn_cancel\" data-event-click=\"confirm_cancel(105)\">Cancel</button>"
    "</div></div></body></rml>";

static const char* kExclusiveRml =
    "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
    "<body><div class=\"exclusive-box\" data-model=\"game_ui\">"
    "<div id=\"excl_title\" class=\"title\">System Settings</div>"
    "<button id=\"btn_excl_close\" data-event-click=\"confirm_cancel(106)\">Return</button>"
    "</div></body></rml>";

static const char* kRootOnlyRml =
    "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
    "<body><div id=\"info_box\" class=\"detail-panel\">"
    "<div id=\"info_text\" class=\"title\">Static Notice</div>"
    "<button id=\"only_btn\">Temp</button>"
    "</div></body></rml>";

static const char* kCsvEnUs =
    "key,text\n"
    "ui.hud.title,Main HUD\n"
    "ui.inv.title,Inventory\n"
    "ui.detail.title,Item Detail\n"
    "ui.confirm.title,Confirm Delete\n";

static const char* kCsvZhCn =
    "key,text\n"
    "ui.hud.title,主界面\n"
    "ui.inv.title,背包\n"
    "ui.detail.title,物品详情\n"
    "ui.confirm.title,确认删除\n";

static const char* kCsvJaJp =
    "key,text\n"
    "ui.hud.title,メインHUD\n"
    "ui.inv.title,インベントリ\n"
    "ui.detail.title,アイテム詳細\n"
    "ui.confirm.title,削除確認\n";

void RegisterBaseVirtualFiles(const char* suite, UiSystem& ui) noexcept {
    CHECK(suite, ui.SetMemoryFile(StringView("theme_en.rcss"), StringView(kThemeEnRcss)).IsOk());
    CHECK(suite, ui.SetMemoryFile(StringView("theme_zh.rcss"), StringView(kThemeZhRcss)).IsOk());
    CHECK(suite, ui.SetMemoryFile(StringView("broken.rcss"), StringView(kBrokenRcss)).IsOk());
    CHECK(suite, ui.SetMemoryFile(StringView("hud_en.rml"), StringView(kHudRmlEn)).IsOk());
    CHECK(suite, ui.SetMemoryFile(StringView("inv_en.rml"), StringView(kInventoryRmlEn)).IsOk());
    CHECK(suite, ui.SetMemoryFile(StringView("detail_en.rml"), StringView(kDetailRmlEn)).IsOk());
    CHECK(suite, ui.SetMemoryFile(StringView("confirm_en.rml"), StringView(kConfirmRmlEn)).IsOk());
    CHECK(suite, ui.SetMemoryFile(StringView("exclusive.rml"), StringView(kExclusiveRml)).IsOk());
    CHECK(suite, ui.SetMemoryFile(StringView("root_only.rml"), StringView(kRootOnlyRml)).IsOk());
}

void RegisterGameDataModel(const char* suite, UiSystem& ui, UiContextHandle ctx) noexcept {
    CHECK(suite, ui.CreateDataModel(ctx, StringView("game_ui")).IsOk());
    CHECK(suite, ui.BindActionCallback(ctx, StringView("game_ui"), StringView("hud_skill"), 101u).IsOk());
    CHECK(suite, ui.BindActionCallback(ctx, StringView("game_ui"), StringView("open_bag"), 100u).IsOk());
    CHECK(suite, ui.BindActionCallback(ctx, StringView("game_ui"), StringView("inv_use"), 102u).IsOk());
    CHECK(suite, ui.BindActionCallback(ctx, StringView("game_ui"), StringView("detail_equip"), 103u).IsOk());
    CHECK(suite, ui.BindActionCallback(ctx, StringView("game_ui"), StringView("detail_delete"), 103u).IsOk());
    CHECK(suite, ui.BindActionCallback(ctx, StringView("game_ui"), StringView("confirm_ok"), 104u).IsOk());
    CHECK(suite, ui.BindActionCallback(ctx, StringView("game_ui"), StringView("confirm_cancel"), 105u).IsOk());
}

UiWindowDesc MakeHudDesc() noexcept {
    UiWindowDesc d{};
    d.windowId = StringView("hud");
    d.mode = UiWindowMode::Overlay;
    d.rmlPath = StringView("hud_en.rml");
    d.defaultFocusElementId = StringView("btn_bag");
    d.handleBackAction = false;
    return d;
}

UiWindowDesc MakeInventoryDesc() noexcept {
    UiWindowDesc d{};
    d.windowId = StringView("inventory");
    d.mode = UiWindowMode::Overlay;
    d.rmlPath = StringView("inv_en.rml");
    d.defaultFocusElementId = StringView("slot_sword");
    d.handleBackAction = true;
    return d;
}

UiWindowDesc MakeDetailDesc() noexcept {
    UiWindowDesc d{};
    d.windowId = StringView("item_detail");
    d.mode = UiWindowMode::Overlay;
    d.rmlPath = StringView("detail_en.rml");
    d.defaultFocusElementId = StringView("btn_delete");
    d.handleBackAction = true;
    return d;
}

UiWindowDesc MakeConfirmDesc(bool handleBack = true, bool closeOnBackdrop = false) noexcept {
    UiWindowDesc d{};
    d.windowId = StringView("confirm_dialog");
    d.mode = UiWindowMode::Modal;
    d.rmlPath = StringView("confirm_en.rml");
    d.defaultFocusElementId = StringView("btn_confirm");
    d.backdropElementId = StringView("modal_backdrop");
    d.handleBackAction = handleBack;
    d.closeOnBackdropClick = closeOnBackdrop;
    return d;
}

[[nodiscard]] bool BuildLocalizedRml(String& out, StringView cssHref, StringView panelClass, StringView titleId,
                                     StringView titleText, StringView btnId, StringView btnAction, StringView btnText,
                                     bool modalWrap) noexcept {
    out.Clear();
    if (!out.TryAppend(StringView("<rml><head><link type=\"text/rcss\" href=\"")) ||
        !out.TryAppend(cssHref) ||
        !out.TryAppend(StringView("\"/></head><body>"))) {
        return false;
    }
    if (modalWrap) {
        if (!out.TryAppend(StringView("<div id=\"modal_backdrop\" class=\"modal-backdrop\">"))) {
            return false;
        }
    }
    if (!out.TryAppend(StringView("<div class=\"")) ||
        !out.TryAppend(panelClass) ||
        !out.TryAppend(StringView("\" data-model=\"game_ui\"><div id=\"")) ||
        !out.TryAppend(titleId) ||
        !out.TryAppend(StringView("\" class=\"title\">")) ||
        !out.TryAppend(titleText) ||
        !out.TryAppend(StringView("</div><button id=\"")) ||
        !out.TryAppend(btnId) ||
        !out.TryAppend(StringView("\" data-event-click=\"")) ||
        !out.TryAppend(btnAction) ||
        !out.TryAppend(StringView("\">")) ||
        !out.TryAppend(btnText) ||
        !out.TryAppend(StringView("</button></div>"))) {
        return false;
    }
    if (modalWrap) {
        if (!out.TryAppend(StringView("</div>"))) {
            return false;
        }
    }
    return out.TryAppend(StringView("</body></rml>"));
}

// Real ILocaleConsumer adapter bridging nova::i18n::LocalizationServer -> nova::ui::UiWindowStack!
class WindowStackLocaleConsumer final : public ILocaleConsumer {
public:
    WindowStackLocaleConsumer(AllocatorContext allocator, LocalizationServer& server, UiSystem& ui,
                              UiWindowStack& stack) noexcept
        : m_allocator(allocator),
          m_server(server),
          m_ui(ui),
          m_stack(stack),
          m_bufHud(allocator),
          m_bufInv(allocator),
          m_bufDetail(allocator),
          m_bufConfirm(allocator) {}

    void SetUseVirtualFilesForJa(bool enabled) noexcept { m_useVirtualFilesForJa = enabled; }

    Result<void> PrepareLocale(const LocaleSnapshot& candidate, const LocaleSnapshot& /*current*/) override {
        const StringView tag = candidate.uiLocale.Tag();
        const bool isZh = (tag == StringView("zh-CN"));
        const bool isJa = (tag == StringView("ja-JP"));
        const StringView cssHref = isZh ? StringView("theme_zh.rcss") : StringView("theme_en.rcss");

        const StringView hudTitle = m_server.Get(StringView("ui.hud.title"), &candidate);
        const StringView invTitle = m_server.Get(StringView("ui.inv.title"), &candidate);
        const StringView detailTitle = m_server.Get(StringView("ui.detail.title"), &candidate);
        const StringView confirmTitle = m_server.Get(StringView("ui.confirm.title"), &candidate);

        if (!BuildLocalizedRml(m_bufHud, cssHref, StringView("hud-bar"), StringView("hud_title"), hudTitle,
                               StringView("btn_bag"), StringView("open_bag(100)"), StringView("Bag"), false) ||
            !BuildLocalizedRml(m_bufInv, cssHref, StringView("inv-panel"), StringView("inv_title"), invTitle,
                               StringView("slot_sword"), StringView("inv_use(102)"), StringView("Sword"), false) ||
            !BuildLocalizedRml(m_bufDetail, cssHref, StringView("detail-panel"), StringView("detail_title"),
                               detailTitle, StringView("btn_delete"), StringView("detail_delete(103)"),
                               StringView("Delete"), false) ||
            !BuildLocalizedRml(m_bufConfirm, cssHref, StringView("modal-box"), StringView("confirm_title"),
                               confirmTitle, StringView("btn_confirm"), StringView("confirm_ok(104)"),
                               StringView("OK"), true)) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Test"), StringView("RML build OOM"), 1});
        }

        FixedArray<UiWindowReloadSpec, 4> overrides{};
        overrides[0].windowId = StringView("hud");
        overrides[0].reloadDocument = true;
        overrides[0].isInlineRml = true;
        overrides[0].rmlContent = m_bufHud.View();
        overrides[0].rmlPath = StringView("hud_loc.rml");

        overrides[1].windowId = StringView("inventory");
        overrides[1].reloadDocument = true;
        overrides[1].isInlineRml = true;
        overrides[1].rmlContent = m_bufInv.View();
        overrides[1].rmlPath = StringView("inv_loc.rml");

        overrides[2].windowId = StringView("item_detail");
        overrides[2].reloadDocument = true;
        overrides[2].isInlineRml = true;
        overrides[2].rmlContent = m_bufDetail.View();
        overrides[2].rmlPath = StringView("detail_loc.rml");

        overrides[3].windowId = StringView("confirm_dialog");
        overrides[3].reloadDocument = true;
        if (isJa && m_useVirtualFilesForJa) {
            overrides[3].isInlineRml = false;
            overrides[3].rmlPath = StringView("confirm_ja.rml");
        } else {
            overrides[3].isInlineRml = true;
            overrides[3].rmlContent = m_bufConfirm.View();
            overrides[3].rmlPath = StringView("confirm_loc.rml");
        }

        UiLocaleRefreshRequest req{};
        req.localeTag = tag;
        req.localeGeneration = candidate.generation;
        req.globalStylePathOrContent = cssHref;
        req.applyGlobalStyle = true;
        req.isInlineGlobalStyle = false;
        req.overrides = Span<const UiWindowReloadSpec>(overrides.Data(), 4u);

        return m_stack.BeginLocaleRefresh(req);
    }

    void CommitLocale(const LocaleSnapshot& candidate) noexcept override {
        if (m_stack.CommitLocaleRefresh().IsOk()) {
            m_appliedGen = candidate.generation;
        }
        (void)m_ui;
    }

    void RollbackLocale(const LocaleSnapshot& /*previous*/) noexcept override { m_stack.RollbackLocaleRefresh(); }

    uint64_t AppliedGeneration() const noexcept override { return m_appliedGen; }

private:
    AllocatorContext m_allocator{};
    LocalizationServer& m_server;
    UiSystem& m_ui;
    UiWindowStack& m_stack;
    String m_bufHud;
    String m_bufInv;
    String m_bufDetail;
    String m_bufConfirm;
    bool m_useVirtualFilesForJa = false;
    uint64_t m_appliedGen = 0u;
};

class FailingVoiceConsumer final : public ILocaleConsumer {
public:
    Result<void> PrepareLocale(const LocaleSnapshot& /*candidate*/, const LocaleSnapshot& /*current*/) override {
        ++prepareCalls;
        return Result<void>::Failure(Error{ErrorCode::IOError, StringView("Voice"), StringView("missing voice pack"), 1});
    }
    void CommitLocale(const LocaleSnapshot& candidate) noexcept override { m_gen = candidate.generation; }
    void RollbackLocale(const LocaleSnapshot& /*previous*/) noexcept override { ++rollbackCalls; }
    uint64_t AppliedGeneration() const noexcept override { return m_gen; }

    uint32_t prepareCalls = 0u;
    uint32_t rollbackCalls = 0u;

private:
    uint64_t m_gen = 0u;
};

// ---- WSTACK-01: 4-layer commercial stack lifecycle, Exclusive mode, middle-layer close & negative cases ----
uint64_t RunSuite01() noexcept {
    const char* kSuite = "WSTACK-01";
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

        const UiContextHandle ctx = ui.CreateContext(StringView("ws01_ctx"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);

        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = alloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        sCfg.initialLocaleTag = StringView("en-US");
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        // Push 4-layer commercial stack: HUD -> Inventory -> ItemDetail -> ConfirmDialog (Modal).
        const Result<UiWindowHandle> hHud = stack.PushWindow(MakeHudDesc());
        const Result<UiWindowHandle> hInv = stack.PushWindow(MakeInventoryDesc());
        const Result<UiWindowHandle> hDet = stack.PushWindow(MakeDetailDesc());
        const Result<UiWindowHandle> hConf = stack.PushWindow(MakeConfirmDesc());
        CHECK(kSuite, hHud.IsOk() && hInv.IsOk() && hDet.IsOk() && hConf.IsOk());
        CHECK(kSuite, stack.GetStackDepth() == 4u);
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 4u);
        CHECK(kSuite, stack.GetWindowIdAt(0u) == StringView("hud"));
        CHECK(kSuite, stack.GetWindowIdAt(1u) == StringView("inventory"));
        CHECK(kSuite, stack.GetWindowIdAt(2u) == StringView("item_detail"));
        CHECK(kSuite, stack.GetWindowIdAt(3u) == StringView("confirm_dialog"));
        CHECK(kSuite, stack.GetTopWindowId() == StringView("confirm_dialog"));
        CHECK(kSuite, stack.HasActiveModalBarrier());
        CHECK(kSuite, stack.GetModalBarrierIndex() == 3);

        // All 4 remain visible under Modal, and bottom 3 report blockedByModal == true.
        CHECK(kSuite, stack.IsWindowVisible(StringView("hud")));
        CHECK(kSuite, stack.IsWindowVisible(StringView("inventory")));
        CHECK(kSuite, stack.IsWindowVisible(StringView("item_detail")));
        CHECK(kSuite, stack.IsWindowVisible(StringView("confirm_dialog")));

        UiWindowInfo hudInfo{};
        UiWindowInfo confInfo{};
        CHECK(kSuite, stack.GetWindowInfo(StringView("hud"), hudInfo).IsOk());
        CHECK(kSuite, stack.GetWindowInfo(StringView("confirm_dialog"), confInfo).IsOk());
        CHECK(kSuite, hudInfo.blockedByModal && !hudInfo.isTop && hudInfo.stackIndex == 0u);
        CHECK(kSuite, !confInfo.blockedByModal && confInfo.isTop && confInfo.stackIndex == 3u);

        // Render all 4 layers cleanly with zero Graphics2D clip leak.
        ui.BeginFrame();
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, ui.RenderContext(ctx).IsOk());
        CHECK(kSuite, ui.GetRenderStats().drawCommandsLastFrame > 0u);
        CHECK(kSuite, fx.g2d.ClipStackDepth() == 0u);

        // Negative cases: duplicate id, empty id, missing file, malformed RCSS, unknown Close/PopTo.
        const Result<UiWindowHandle> dupRes = stack.PushWindow(MakeInventoryDesc());
        CHECK(kSuite, dupRes.IsErr() && dupRes.Code() == ErrorCode::AlreadyExists);

        UiWindowDesc emptyIdDesc = MakeHudDesc();
        emptyIdDesc.windowId = StringView();
        CHECK(kSuite, stack.PushWindow(emptyIdDesc).Code() == ErrorCode::InvalidArgument);

        UiWindowDesc badCssDesc = MakeHudDesc();
        badCssDesc.windowId = StringView("bad_css_win");
        badCssDesc.applyInitialStyle = true;
        badCssDesc.stylePathOrContent = StringView("broken.rcss");
        CHECK(kSuite, stack.PushWindow(badCssDesc).Code() == ErrorCode::CompileFailed);

        UiWindowDesc missingFileDesc = MakeHudDesc();
        missingFileDesc.windowId = StringView("missing_win");
        missingFileDesc.rmlPath = StringView("does_not_exist.rml");
        CHECK(kSuite, stack.PushWindow(missingFileDesc).Code() == ErrorCode::IOError);

        CHECK(kSuite, stack.CloseWindow(StringView("nonexistent")).Code() == ErrorCode::NotFound);
        CHECK(kSuite, stack.PopTo(StringView("nonexistent")).Code() == ErrorCode::NotFound);
        CHECK(kSuite, stack.GetStackDepth() == 4u);
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 4u);

        // Middle-layer close: close "inventory" without disturbing top ("confirm_dialog") or order!
        CHECK(kSuite, stack.CloseWindow(StringView("inventory")).IsOk());
        CHECK(kSuite, stack.GetStackDepth() == 3u);
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 3u);
        CHECK(kSuite, stack.GetWindowIdAt(0u) == StringView("hud"));
        CHECK(kSuite, stack.GetWindowIdAt(1u) == StringView("item_detail"));
        CHECK(kSuite, stack.GetWindowIdAt(2u) == StringView("confirm_dialog"));
        CHECK(kSuite, stack.GetTopWindowId() == StringView("confirm_dialog"));
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("confirm_dialog"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_confirm"));
        CHECK(kSuite, !stack.IsWindowAlive(StringView("inventory")));
        CHECK(kSuite, !stack.IsWindowHandleAlive(hInv.Value()));
        CHECK(kSuite, stack.CloseWindow(hInv.Value()).Code() == ErrorCode::StaleLease);

        // Exclusive mode hides all lower layers and restores them on pop!
        UiWindowDesc exclDesc{};
        exclDesc.windowId = StringView("settings_exclusive");
        exclDesc.mode = UiWindowMode::Exclusive;
        exclDesc.rmlPath = StringView("exclusive.rml");
        exclDesc.defaultFocusElementId = StringView("btn_excl_close");
        CHECK(kSuite, stack.PushWindow(exclDesc).IsOk());
        CHECK(kSuite, stack.GetStackDepth() == 4u);
        CHECK(kSuite, stack.IsWindowVisible(StringView("settings_exclusive")));
        CHECK(kSuite, !stack.IsWindowVisible(StringView("hud")));
        CHECK(kSuite, !stack.IsWindowVisible(StringView("item_detail")));
        CHECK(kSuite, !stack.IsWindowVisible(StringView("confirm_dialog")));

        CHECK(kSuite, stack.PopWindow().IsOk());
        CHECK(kSuite, stack.GetStackDepth() == 3u);
        CHECK(kSuite, stack.IsWindowVisible(StringView("hud")));
        CHECK(kSuite, stack.IsWindowVisible(StringView("item_detail")));
        CHECK(kSuite, stack.IsWindowVisible(StringView("confirm_dialog")));

        // PopTo("hud") pops item_detail & confirm_dialog atomically.
        const Result<uint32_t> poppedRes = stack.PopTo(StringView("hud"));
        CHECK(kSuite, poppedRes.IsOk() && poppedRes.Value() == 2u);
        CHECK(kSuite, stack.GetStackDepth() == 1u);
        CHECK(kSuite, stack.GetTopWindowId() == StringView("hud"));
        CHECK(kSuite, !stack.HasActiveModalBarrier());

        stack.ClearAll();
        CHECK(kSuite, stack.GetStackDepth() == 0u);
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 0u);
        CHECK(kSuite, stack.PopWindow().Code() == ErrorCode::NotFound);

        const UiWindowStackStats st = stack.GetStats();
        fp = FoldU64(fp, st.pushCount);
        fp = FoldU64(fp, st.popCount);
        fp = FoldU64(fp, st.closeMiddleCount);
        fp = FoldU64(fp, st.clearAllCount);

        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s layers=4 middle_close=1 exclusive_hide_restore=1 fp=%016" PRIx64 "\n", kSuite, fp);
    }
    return fp;
}

// ---- WSTACK-02: Deterministic focus stack save/restore & destroyed-element safe fallback ----
uint64_t RunSuite02() noexcept {
    const char* kSuite = "WSTACK-02";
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

        const UiContextHandle ctx = ui.CreateContext(StringView("ws02_ctx"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);

        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = alloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        // 1. Push HUD -> focuses default #btn_bag.
        CHECK(kSuite, stack.PushWindow(MakeHudDesc()).IsOk());
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("hud"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_bag"));
        fp = FoldStr(fp, stack.GetFocusedElementId());

        // Display-only overlay above a keyboard-driven title. The document
        // participates in paint order, but neither focus nor press ownership.
        {
            UiWindowDesc title{};
            title.windowId = StringView("title");
            title.mode = UiWindowMode::Exclusive;
            title.isInlineRml = true;
            title.rmlContent = StringView(
                "<rml><head><link type='text/rcss' href='theme_en.rcss'/></head><body data-model='game_ui'>"
                "<button id='start' tabindex='0' style='tab-index:auto;' data-event-click='open_bag(100)'>Start</button>"
                "<button id='locale' tabindex='0' style='tab-index:auto;'>Locale</button></body></rml>");
            title.defaultFocusElementId = StringView("start");
            UiWindowDesc preview{};
            preview.windowId = StringView("preview");
            preview.isInlineRml = true;
            preview.rmlContent = StringView(
                "<rml><body style='width:100%;height:100%;pointer-events:none;focus:none;tab-index:none;'>"
                "<nova-view style='display:block;width:128px;height:128px;pointer-events:none;focus:none;'/>"
                "</body></rml>");
            preview.handleBackAction = false;
            CHECK(kSuite, stack.PushWindow(title).IsOk());
            CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
            const auto rect = stack.GetWindowElementRect(title.windowId, title.defaultFocusElementId).Value();
            const int x = rect.CenterX(), y = rect.CenterY();
            UiActionEvent events[2]{};
            // Press across both activation and removal of the transparent layer.
            for (uint64_t i = 0u; i < 2u; ++i) {
                stack.BeginStep(101u + i);
                const auto down = stack.ProcessPointerDown(2u, UiPointerButton::Primary, x, y, 101u + 2u * i);
                CHECK(kSuite, down && down.Value().captureStarted);
                if (i == 0u)
                    CHECK(kSuite, stack.PushWindow(preview).IsOk());
                else
                    CHECK(kSuite, stack.CloseWindow(preview.windowId).IsOk());
                CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
                CHECK(kSuite, stack.GetFocusedWindowId() == title.windowId);
                CHECK(kSuite, stack.GetFocusedElementId() == title.defaultFocusElementId);
                const auto up = stack.ProcessPointerUp(2u, UiPointerButton::Primary, x, y, 102u + 2u * i);
                CHECK(kSuite, up && up.Value().triggeredClick);
                CHECK(kSuite, ui.DrainActionEvents(ctx, {events, 2u}) == 1u && events[0].actionId == 100u);
            }
            CHECK(kSuite, stack.PushWindow(preview).IsOk());
            CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
            stack.BeginStep(103u);
            const auto enter = stack.ProcessKeyEvent(13u, true, 105u);
            CHECK(kSuite, enter && enter.Value().targetWindowId.Equals(title.windowId));
            CHECK(kSuite, stack.ProcessKeyEvent(13u, false, 106u).IsOk());
            CHECK(kSuite, ui.DrainActionEvents(ctx, {events, 2u}) == 1u && events[0].actionId == 100u);
            CHECK(kSuite, stack.ProcessKeyEvent(9u, true, 107u).IsOk());
            CHECK(kSuite, stack.ProcessKeyEvent(9u, false, 108u).IsOk());
            CHECK(kSuite, stack.GetFocusedElementId() == StringView("locale"));
            // Modal focus wins, then returns through the preview to Locale.
            CHECK(kSuite, stack.PushWindow(MakeConfirmDesc()).IsOk());
            CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_confirm"));
            CHECK(kSuite, stack.PopWindow().IsOk());
            CHECK(kSuite, stack.GetFocusedElementId() == StringView("locale"));
            CHECK(kSuite, stack.CloseWindow(title.windowId).IsOk());
            CHECK(kSuite, stack.GetFocusedWindowId() == StringView("hud"));
            CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
            CHECK(kSuite, stack.GetFocusedElementId() == StringView("slot_sword"));
            CHECK(kSuite, stack.PopWindow().IsOk());
            CHECK(kSuite, stack.GetFocusedWindowId() == StringView("hud"));
            CHECK(kSuite, stack.CloseWindow(preview.windowId).IsOk());
            // Even if its content opts out, a modal must block gameplay.
            preview.mode = UiWindowMode::Modal;
            CHECK(kSuite, stack.PushWindow(preview).IsOk());
            const auto barrier = stack.ProcessKeyEvent(13u, true, 109u);
            CHECK(kSuite, barrier && barrier.Value().blockedByModal && !barrier.Value().gameplayKeyEdge);
            CHECK(kSuite, stack.ProcessKeyEvent(13u, false, 110u).IsOk());
            CHECK(kSuite, stack.PopWindow().IsOk());
            // A hidden then revealed preview cannot claim focus from the HUD.
            preview.mode = UiWindowMode::Overlay;
            CHECK(kSuite, stack.PushWindow(preview).IsOk());
            CHECK(kSuite, stack.PushWindow(title).IsOk());
            CHECK(kSuite, !stack.IsWindowVisible(preview.windowId));
            CHECK(kSuite, stack.PopWindow().IsOk());
            CHECK(kSuite, stack.IsWindowVisible(preview.windowId));
            CHECK(kSuite, stack.GetFocusedWindowId() == StringView("hud"));
            CHECK(kSuite, stack.CloseWindow(preview.windowId).IsOk());
            // A descendant may opt back in. Its window must keep normal focus.
            preview.rmlContent = StringView(
                "<rml><body style='pointer-events:none;focus:none;'>"
                "<button id='active' style='pointer-events:auto;focus:auto;'>Tap</button></body></rml>");
            preview.defaultFocusElementId = StringView("active");
            CHECK(kSuite, stack.PushWindow(preview).IsOk());
            CHECK(kSuite, stack.GetFocusedElementId() == StringView("active"));
            CHECK(kSuite, stack.CloseWindow(preview.windowId).IsOk());
        }

        // 2. Push Inventory -> focuses default #slot_sword, then user selects #slot_potion.
        CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("inventory"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("slot_sword"));
        CHECK(kSuite, stack.FocusWindowElement(StringView("inventory"), StringView("slot_potion")).IsOk());
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("slot_potion"));
        fp = FoldStr(fp, stack.GetFocusedElementId());

        // 3. Push ItemDetail -> Inventory's #slot_potion is saved; ItemDetail focuses #btn_delete.
        CHECK(kSuite, stack.PushWindow(MakeDetailDesc()).IsOk());
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("item_detail"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_delete"));

        // 4. Push ConfirmDialog (Modal) -> ItemDetail's #btn_delete is saved; Confirm focuses #btn_confirm.
        CHECK(kSuite, stack.PushWindow(MakeConfirmDesc()).IsOk());
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("confirm_dialog"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_confirm"));

        // Negative: stealing focus to modal-blocked lower window MUST be rejected!
        CHECK(kSuite, stack.FocusWindowElement(StringView("hud"), StringView("btn_skill")).Code() == ErrorCode::InvalidState);
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("confirm_dialog"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_confirm"));

        // Scenario A: Pop ConfirmDialog -> deterministically restores ItemDetail's #btn_delete!
        CHECK(kSuite, stack.PopWindow().IsOk());
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("item_detail"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_delete"));
        fp = FoldStr(fp, stack.GetFocusedElementId());

        // Scenario B: Re-push ConfirmDialog, destroy #slot_potion in Inventory (simulating item deleted!),
        // then PopTo("inventory") -> MUST safely detect destroyed focus node and fall back to #slot_sword!
        CHECK(kSuite, stack.PushWindow(MakeConfirmDesc()).IsOk());
        CHECK(kSuite, stack.RemoveWindowElement(StringView("inventory"), StringView("slot_potion")).IsOk());
        const Result<uint32_t> poppedToInv = stack.PopTo(StringView("inventory"));
        CHECK(kSuite, poppedToInv.IsOk() && poppedToInv.Value() == 2u);
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("inventory"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("slot_sword"));
        CHECK(kSuite, !stack.IsFocusedOnWindowRoot());
        CHECK(kSuite, stack.GetStats().focusFallbackToFirstFocusable >= 1u);
        fp = FoldStr(fp, stack.GetFocusedElementId());

        // Scenario C: Push root_only window (only 1 button #only_btn), push confirm on top,
        // remove #only_btn from root_only while buried, then pop confirm -> safely falls back to window root!
        UiWindowDesc rootOnlyDesc{};
        rootOnlyDesc.windowId = StringView("notice_panel");
        rootOnlyDesc.mode = UiWindowMode::Overlay;
        rootOnlyDesc.rmlPath = StringView("root_only.rml");
        rootOnlyDesc.defaultFocusElementId = StringView("only_btn");
        CHECK(kSuite, stack.PushWindow(rootOnlyDesc).IsOk());
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("only_btn"));
        CHECK(kSuite, stack.PushWindow(MakeConfirmDesc()).IsOk());
        CHECK(kSuite, stack.RemoveWindowElement(StringView("notice_panel"), StringView("only_btn")).IsOk());
        CHECK(kSuite, stack.PopWindow().IsOk());
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("notice_panel"));
        CHECK(kSuite, stack.IsFocusedOnWindowRoot());
        CHECK(kSuite, stack.GetStats().focusFallbackToRoot >= 1u);
        fp = FoldU64(fp, stack.GetStats().focusRestoredFromSaved);
        fp = FoldU64(fp, stack.GetStats().focusFallbackToFirstFocusable);
        fp = FoldU64(fp, stack.GetStats().focusFallbackToRoot);

        stack.ClearAll();
        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s saved_restore=1 destroyed_fallback_node=1 destroyed_fallback_root=1 fp=%016" PRIx64 "\n",
               kSuite, fp);
    }
    return fp;
}

// ---- WSTACK-03: Input routing, modal anti-penetration, key/back blocking & capture cancellation ----
uint64_t RunSuite03() noexcept {
    const char* kSuite = "WSTACK-03";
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

        const UiContextHandle ctx = ui.CreateContext(StringView("ws03_ctx"), 1280, 720, 1.0f).Value();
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
        CHECK(kSuite, stack.PushWindow(MakeDetailDesc()).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());

        const UiRectI skillRect = stack.GetWindowElementRect(StringView("hud"), StringView("btn_skill")).Value();
        const UiRectI swordRect = stack.GetWindowElementRect(StringView("inventory"), StringView("slot_sword")).Value();
        const UiRectI delRect = stack.GetWindowElementRect(StringView("item_detail"), StringView("btn_delete")).Value();
        CHECK(kSuite, !skillRect.IsEmpty() && !swordRect.IsEmpty() && !delRect.IsEmpty());

        // 1. Overlay layering: clicking ItemDetail button hits ItemDetail; clicking Inventory button outside
        //    ItemDetail hits Inventory; clicking empty space falls through to gameplay!
        CHECK(kSuite, ui.BeginStep(ctx, 10u).IsOk());
        const Result<UiInputRouteResult> clickDet = stack.ProcessPointerClick(delRect.CenterX(), delRect.CenterY(), 1u);
        CHECK(kSuite, clickDet.IsOk() && clickDet.Value().consumed && clickDet.Value().triggeredClick &&
                          clickDet.Value().hitWindowId.Equals(StringView("item_detail")));
        FixedArray<UiActionEvent, 8> drained{};
        size_t nDrained = ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size()));
        CHECK(kSuite, nDrained == 1u && drained[0].actionId == 103u);

        CHECK(kSuite, ui.BeginStep(ctx, 11u).IsOk());
        const Result<UiInputRouteResult> clickInv = stack.ProcessPointerClick(swordRect.CenterX(), swordRect.CenterY(), 2u);
        CHECK(kSuite, clickInv.IsOk() && clickInv.Value().consumed && clickInv.Value().triggeredClick &&
                          clickInv.Value().hitWindowId.Equals(StringView("inventory")));
        nDrained = ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size()));
        CHECK(kSuite, nDrained == 1u && drained[0].actionId == 102u);

        // Empty bottom-right corner (1150, 650) misses all 3 overlays -> falls through to gameplay!
        const Result<UiInputRouteResult> clickEmpty = stack.ProcessPointerClick(1150, 650, 3u);
        CHECK(kSuite, clickEmpty.IsOk() && !clickEmpty.Value().consumed && !clickEmpty.Value().blockedByModal);

        // 2. Press capture on HUD button -> push Modal before release -> release MUST be canceled (0 clicks)!
        CHECK(kSuite, ui.BeginStep(ctx, 12u).IsOk());
        const Result<UiInputRouteResult> downHud =
            stack.ProcessPointerDown(0u, skillRect.CenterX(), skillRect.CenterY(), 4u);
        CHECK(kSuite, downHud.IsOk() && downHud.Value().captureStarted && stack.IsPointerCaptureActive());
        CHECK(kSuite, stack.GetCapturedWindowId() == StringView("hud"));
        CHECK(kSuite, stack.GetCapturedElementId() == StringView("btn_skill"));

        CHECK(kSuite, stack.PushWindow(MakeConfirmDesc(true, false)).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, !stack.IsPointerCaptureActive());

        const Result<UiInputRouteResult> staleUp =
            stack.ProcessPointerUp(0u, skillRect.CenterX(), skillRect.CenterY(), 5u);
        CHECK(kSuite, staleUp.IsOk() && staleUp.Value().captureCanceled && !staleUp.Value().triggeredClick);
        CHECK(kSuite, ui.PendingActionEvents(ctx).Size() == 0u);

        // 3. Strict Modal anti-penetration: clicking HUD skill, Inventory sword, or outer backdrop MUST NOT penetrate!
        CHECK(kSuite, ui.BeginStep(ctx, 13u).IsOk());
        const Result<UiInputRouteResult> modalBlockHud =
            stack.ProcessPointerClick(skillRect.CenterX(), skillRect.CenterY(), 6u);
        CHECK(kSuite, modalBlockHud.IsOk() && modalBlockHud.Value().consumed && modalBlockHud.Value().blockedByModal &&
                          !modalBlockHud.Value().triggeredClick);

        const Result<UiInputRouteResult> modalBlockInv =
            stack.ProcessPointerClick(swordRect.CenterX(), swordRect.CenterY(), 7u);
        CHECK(kSuite, modalBlockInv.IsOk() && modalBlockInv.Value().consumed && modalBlockInv.Value().blockedByModal &&
                          !modalBlockInv.Value().triggeredClick);

        const Result<UiInputRouteResult> modalBlockOut = stack.ProcessPointerClick(1150, 650, 8u);
        CHECK(kSuite, modalBlockOut.IsOk() && modalBlockOut.Value().consumed && modalBlockOut.Value().blockedByModal &&
                          modalBlockOut.Value().hitBackdrop && !modalBlockOut.Value().triggeredClick);
        CHECK(kSuite, ui.PendingActionEvents(ctx).Size() == 0u);

        // Clicking inside Modal on #btn_confirm DOES fire action 104!
        const UiRectI confirmRect =
            stack.GetWindowElementRect(StringView("confirm_dialog"), StringView("btn_confirm")).Value();
        CHECK(kSuite, !confirmRect.IsEmpty());
        const Result<UiInputRouteResult> clickConfirm =
            stack.ProcessPointerClick(confirmRect.CenterX(), confirmRect.CenterY(), 9u);
        CHECK(kSuite, clickConfirm.IsOk() && clickConfirm.Value().consumed && !clickConfirm.Value().blockedByModal &&
                          clickConfirm.Value().triggeredClick &&
                          clickConfirm.Value().hitWindowId.Equals(StringView("confirm_dialog")));
        nDrained = ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size()));
        CHECK(kSuite, nDrained == 1u && drained[0].actionId == 104u);

        // 4. Key anti-penetration & held-key suppression across modal boundary!
        constexpr uint32_t kKeySpace = 32u;
        const Result<UiKeyRouteResult> keyInModal = stack.ProcessKeyEvent(kKeySpace, true, 10u);
        CHECK(kSuite, keyInModal.IsOk() && keyInModal.Value().consumedByUi && keyInModal.Value().blockedByModal &&
                          !keyInModal.Value().gameplayKeyEdge);

        // 5. Back action: first test mandatory non-dismissible Modal (handleBackAction=false) -> intercepts Back!
        CHECK(kSuite, stack.PopWindow().IsOk()); // remove dismissible confirm_dialog
        CHECK(kSuite, stack.PushWindow(MakeConfirmDesc(false, false)).IsOk()); // push mandatory modal
        const Result<UiBackActionResult> blockedBack = stack.ProcessBackAction(11u);
        CHECK(kSuite, blockedBack.IsOk() && blockedBack.Value().handled && blockedBack.Value().blockedByModal &&
                          !blockedBack.Value().closedWindow && stack.GetStackDepth() == 4u);

        // Replace with dismissible Modal -> Back closes ONLY ConfirmDialog, restores ItemDetail focus!
        CHECK(kSuite, stack.PopWindow().IsOk());
        CHECK(kSuite, stack.PushWindow(MakeConfirmDesc(true, false)).IsOk());
        const Result<UiBackActionResult> dismissBack = stack.ProcessBackAction(12u);
        CHECK(kSuite, dismissBack.IsOk() && dismissBack.Value().handled && dismissBack.Value().closedWindow &&
                          dismissBack.Value().closedWindowId.Equals(StringView("confirm_dialog")) &&
                          dismissBack.Value().newTopWindowId.Equals(StringView("item_detail")) &&
                          stack.GetStackDepth() == 3u);

        // Held KEY_SPACE from modal period stays suppressed until released, then pressed anew!
        const Result<UiKeyRouteResult> heldAfterModal = stack.ProcessKeyEvent(kKeySpace, true, 13u);
        CHECK(kSuite, heldAfterModal.IsOk() && !heldAfterModal.Value().gameplayKeyEdge);
        const Result<UiKeyRouteResult> releaseKey = stack.ProcessKeyEvent(kKeySpace, false, 14u);
        CHECK(kSuite, releaseKey.IsOk() && !releaseKey.Value().gameplayKeyEdge);
        const Result<UiKeyRouteResult> freshPress = stack.ProcessKeyEvent(kKeySpace, true, 15u);
        CHECK(kSuite, freshPress.IsOk() && freshPress.Value().gameplayKeyEdge);

        // 6. OnWindowFocusLost & drag-off release cancel active press capture cleanly!
        CHECK(kSuite, ui.BeginStep(ctx, 16u).IsOk());
        CHECK(kSuite, stack.ProcessPointerDown(0u, swordRect.CenterX(), swordRect.CenterY(), 16u).Value().captureStarted);
        stack.OnWindowFocusLost();
        CHECK(kSuite, !stack.IsPointerCaptureActive());
        const Result<UiInputRouteResult> upAfterBlur =
            stack.ProcessPointerUp(0u, swordRect.CenterX(), swordRect.CenterY(), 17u);
        CHECK(kSuite, upAfterBlur.IsOk() && upAfterBlur.Value().captureCanceled && !upAfterBlur.Value().triggeredClick);
        CHECK(kSuite, ui.PendingActionEvents(ctx).Size() == 0u);

        // Drag-off release: press on sword, release on empty space -> zero click!
        CHECK(kSuite, stack.ProcessPointerDown(0u, swordRect.CenterX(), swordRect.CenterY(), 18u).Value().captureStarted);
        const Result<UiInputRouteResult> dragOffUp = stack.ProcessPointerUp(0u, 1150, 650, 19u);
        CHECK(kSuite, dragOffUp.IsOk() && !dragOffUp.Value().triggeredClick);
        CHECK(kSuite, ui.PendingActionEvents(ctx).Size() == 0u);

        const UiWindowStackStats st = stack.GetStats();
        CHECK(kSuite, st.modalBlockedPointers >= 3u);
        CHECK(kSuite, st.modalBlockedKeys >= 1u);
        CHECK(kSuite, st.modalBlockedBackActions >= 1u);
        CHECK(kSuite, st.pointerCaptureCancellations >= 2u);
        CHECK(kSuite, st.canceledPointerReleases >= 2u);
        fp = FoldU64(fp, st.modalBlockedPointers);
        fp = FoldU64(fp, st.modalBlockedKeys);
        fp = FoldU64(fp, st.modalBlockedBackActions);
        fp = FoldU64(fp, st.pointerCaptureCancellations);
        fp = FoldU64(fp, st.canceledPointerReleases);

        stack.ClearAll();
        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s modal_penetration=0 key_penetration=0 back_penetration=0 capture_cancel=1 fp=%016" PRIx64 "\n",
               kSuite, fp);
    }
    return fp;
}

// ---- WSTACK-04: Atomic hot locale & stylesheet refresh with real nova_localization & full rollback ----
uint64_t RunSuite04() noexcept {
    const char* kSuite = "WSTACK-04";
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

        const UiContextHandle ctx = ui.CreateContext(StringView("ws04_ctx"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);

        auto owner = MakeUnique<LocalizationServer>(alloc, alloc);
        CHECK(kSuite, owner);
        if (!owner) {
            return 0u;
        }
        LocalizationServer& locServer = *owner;
        CHECK(kSuite, locServer.AddLocaleNode(StringView("en-US")).IsOk());
        CHECK(kSuite, locServer.AddLocaleNode(StringView("zh-CN")).IsOk());
        CHECK(kSuite, locServer.AddLocaleNode(StringView("ja-JP")).IsOk());
        CHECK(kSuite, locServer.AddFallbackEdge(StringView("zh-CN"), StringView("en-US")).IsOk());
        CHECK(kSuite, locServer.AddFallbackEdge(StringView("ja-JP"), StringView("en-US")).IsOk());
        CHECK(kSuite, locServer.BuildFallbackGraph().IsOk());
        CHECK(kSuite, locServer.LoadStringTable(StringView("en-US"), StringView(kCsvEnUs), StringTableFormat::Csv).IsOk());
        CHECK(kSuite, locServer.LoadStringTable(StringView("zh-CN"), StringView(kCsvZhCn), StringTableFormat::Csv).IsOk());
        CHECK(kSuite, locServer.LoadStringTable(StringView("ja-JP"), StringView(kCsvJaJp), StringTableFormat::Csv).IsOk());
        CHECK(kSuite, locServer.SetActiveLocale(StringView("en-US")).IsOk());

        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = alloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        sCfg.initialLocaleTag = StringView("en-US");
        sCfg.initialLocaleGeneration = locServer.Generation();
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        // Open 4-layer commercial stack in en-US.
        CHECK(kSuite, stack.PushWindow(MakeHudDesc()).IsOk());
        CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
        CHECK(kSuite, stack.PushWindow(MakeDetailDesc()).IsOk());
        CHECK(kSuite, stack.PushWindow(MakeConfirmDesc()).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());

        WindowStackLocaleConsumer consumer(alloc, locServer, ui, stack);
        CHECK(kSuite, locServer.AttachConsumer(1u, &consumer).IsOk());

        // Start a pointer press on #btn_confirm before switching locale to prove capture is canceled on switch!
        const UiRectI confirmRect =
            stack.GetWindowElementRect(StringView("confirm_dialog"), StringView("btn_confirm")).Value();
        CHECK(kSuite, stack.ProcessPointerDown(0u, confirmRect.CenterX(), confirmRect.CenterY(), 1u).Value().captureStarted);

        // 1. Atomic hot switch en-US -> zh-CN across ALL 4 windows!
        CHECK(kSuite, locServer.SetActiveLocale(StringView("zh-CN")).IsOk());
        CHECK(kSuite, stack.GetActiveLocaleTag() == StringView("zh-CN"));
        CHECK(kSuite, stack.GetStackDepth() == 4u);
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 4u);
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("confirm_dialog"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_confirm"));
        CHECK(kSuite, !stack.IsPointerCaptureActive());

        // Stale release after hot locale switch MUST be canceled (zero click)!
        const Result<UiInputRouteResult> upAfterSwitch =
            stack.ProcessPointerUp(0u, confirmRect.CenterX(), confirmRect.CenterY(), 2u);
        CHECK(kSuite, upAfterSwitch.IsOk() && upAfterSwitch.Value().captureCanceled && !upAfterSwitch.Value().triggeredClick);

        UiFixedText<256> tHud{}, tInv{}, tDet{}, tConf{};
        CHECK(kSuite, stack.GetWindowElementText(StringView("hud"), StringView("hud_title"), tHud).IsOk());
        CHECK(kSuite, stack.GetWindowElementText(StringView("inventory"), StringView("inv_title"), tInv).IsOk());
        CHECK(kSuite, stack.GetWindowElementText(StringView("item_detail"), StringView("detail_title"), tDet).IsOk());
        CHECK(kSuite, stack.GetWindowElementText(StringView("confirm_dialog"), StringView("confirm_title"), tConf).IsOk());
        CHECK(kSuite, tHud.Equals(StringView("主界面")));
        CHECK(kSuite, tInv.Equals(StringView("背包")));
        CHECK(kSuite, tDet.Equals(StringView("物品详情")));
        CHECK(kSuite, tConf.Equals(StringView("确认删除")));
        fp = FoldStr(fp, tHud.View());
        fp = FoldStr(fp, tInv.View());
        fp = FoldStr(fp, tDet.View());
        fp = FoldStr(fp, tConf.View());

        // 2. Negative A: 4th window fails to load during zh-CN -> ja-JP (first 3 succeed, 4th fails) -> COMPLETE rollback!
        ui.SetFileLoadFailure(StringView("confirm_ja.rml"), true);
        consumer.SetUseVirtualFilesForJa(true);
        const Result<void> jaFail = locServer.SetActiveLocale(StringView("ja-JP"));
        CHECK(kSuite, jaFail.IsErr() && jaFail.Code() == ErrorCode::IOError);
        CHECK(kSuite, locServer.ActiveLocale().Tag() == StringView("zh-CN"));
        CHECK(kSuite, stack.GetActiveLocaleTag() == StringView("zh-CN"));
        CHECK(kSuite, !stack.HasPendingLocaleRefresh());
        CHECK(kSuite, stack.GetStackDepth() == 4u);
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 4u);
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("confirm_dialog"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_confirm"));
        CHECK(kSuite, stack.GetWindowElementText(StringView("hud"), StringView("hud_title"), tHud).IsOk());
        CHECK(kSuite, stack.GetWindowElementText(StringView("inventory"), StringView("inv_title"), tInv).IsOk());
        CHECK(kSuite, stack.GetWindowElementText(StringView("item_detail"), StringView("detail_title"), tDet).IsOk());
        CHECK(kSuite, stack.GetWindowElementText(StringView("confirm_dialog"), StringView("confirm_title"), tConf).IsOk());
        CHECK(kSuite, tHud.Equals(StringView("主界面")) && tInv.Equals(StringView("背包")) &&
                          tDet.Equals(StringView("物品详情")) && tConf.Equals(StringView("确认删除")));

        // 3. Negative B: 3rd window has broken RCSS stylesheet -> COMPLETE rollback, zero partial style mutation!
        FixedArray<UiWindowReloadSpec, 3> badStyleOv{};
        badStyleOv[0].windowId = StringView("hud");
        badStyleOv[0].applyStyle = true;
        badStyleOv[0].stylePathOrContent = StringView("theme_en.rcss");
        badStyleOv[1].windowId = StringView("inventory");
        badStyleOv[1].applyStyle = true;
        badStyleOv[1].stylePathOrContent = StringView("theme_en.rcss");
        badStyleOv[2].windowId = StringView("item_detail");
        badStyleOv[2].applyStyle = true;
        badStyleOv[2].stylePathOrContent = StringView("broken.rcss");

        UiLocaleRefreshRequest badStyleReq{};
        badStyleReq.localeTag = StringView("en-US");
        badStyleReq.localeGeneration = locServer.Generation() + 1u;
        badStyleReq.overrides = Span<const UiWindowReloadSpec>(badStyleOv.Data(), 3u);
        const Result<void> styleFail = stack.RefreshLocaleAndStyles(badStyleReq);
        CHECK(kSuite, styleFail.IsErr() && styleFail.Code() == ErrorCode::CompileFailed);
        CHECK(kSuite, stack.GetActiveLocaleTag() == StringView("zh-CN"));
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 4u);

        // 4. Negative C: UiWindowStack PrepareLocale SUCCEEDS (4 staged docs), then 2nd consumer fails ->
        //    LocalizationServer rolls back UiWindowStack and destroys all 4 staged docs cleanly!
        FailingVoiceConsumer badVoice;
        CHECK(kSuite, locServer.AttachConsumer(2u, &badVoice).IsOk());
        const Result<void> voiceFail = locServer.SetActiveLocale(StringView("en-US"));
        CHECK(kSuite, voiceFail.IsErr() && voiceFail.Code() == ErrorCode::IOError);
        CHECK(kSuite, badVoice.prepareCalls == 1u);
        CHECK(kSuite, locServer.ActiveLocale().Tag() == StringView("zh-CN"));
        CHECK(kSuite, stack.GetActiveLocaleTag() == StringView("zh-CN"));
        CHECK(kSuite, !stack.HasPendingLocaleRefresh());
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 4u);

        // Detach failing consumer -> retry en-US succeeds!
        locServer.DetachConsumer(2u);
        CHECK(kSuite, locServer.SetActiveLocale(StringView("en-US")).IsOk());
        CHECK(kSuite, stack.GetActiveLocaleTag() == StringView("en-US"));
        CHECK(kSuite, stack.GetWindowElementText(StringView("hud"), StringView("hud_title"), tHud).IsOk());
        CHECK(kSuite, stack.GetWindowElementText(StringView("confirm_dialog"), StringView("confirm_title"), tConf).IsOk());
        CHECK(kSuite, tHud.Equals(StringView("Main HUD")) && tConf.Equals(StringView("Confirm Delete")));
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 4u);

        const UiWindowStackStats st = stack.GetStats();
        CHECK(kSuite, st.localeRefreshSuccesses == 2u);
        CHECK(kSuite, st.localeRefreshFailures >= 2u);
        CHECK(kSuite, st.localeRollbacks >= 3u);
        fp = FoldU64(fp, st.localeRefreshSuccesses);
        fp = FoldU64(fp, st.localeRefreshFailures);
        fp = FoldU64(fp, st.localeRollbacks);

        locServer.DetachConsumer(1u);
        stack.ClearAll();
        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s atomic_switch=2 rollback_doc=1 rollback_rcss=1 rollback_2nd_consumer=1 fp=%016" PRIx64 "\n",
               kSuite, fp);
    }
    return fp;
}

// ---- WSTACK-05: 50-round 4-layer commercial UI soak with zero RmlUi doc / geometry / heap leaks ----
uint64_t RunSuite05() noexcept {
    const char* kSuite = "WSTACK-05";
    const uint64_t failBefore = g_failures;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap{};
    HeapAllocator stackHeap{};
    uint64_t bytesAtRound10 = 0u;
    uint64_t bytesAtRound50 = 0u;
    uint32_t totalCompiled = 0u;
    uint32_t totalReleased = 0u;
    size_t liveBuffersAfterRound50 = 0u;
    size_t liveBuffersAfterShutdown = 0u;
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

        const UiContextHandle ctx = ui.CreateContext(StringView("ws05_ctx"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);

        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = MakeAllocatorContext(stackHeap);
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        for (uint32_t round = 1u; round <= 50u; ++round) {
            CHECK(kSuite, stack.PushWindow(MakeHudDesc()).IsOk());
            CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
            CHECK(kSuite, stack.PushWindow(MakeDetailDesc()).IsOk());
            CHECK(kSuite, stack.PushWindow(MakeConfirmDesc()).IsOk());
            CHECK(kSuite, stack.GetStackDepth() == 4u);
            CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 4u);

            fx.g2d.BeginFrame();
            ui.BeginFrame();
            CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
            CHECK(kSuite, ui.RenderContext(ctx).IsOk());

            // Simulate GPU submission & deferred deletion cycle on NullDevice.
            rhi::CommandEncoder enc;
            CHECK(kSuite, enc.Initialize(*fx.device, alloc).IsOk());
            Result<rhi::CommandBuffer> cbRes = enc.Finish();
            CHECK(kSuite, cbRes.IsOk());
            Result<rhi::SubmissionToken> tokRes = fx.device->Submit(cbRes.Value());
            CHECK(kSuite, tokRes.IsOk());
            rhi::SubmissionToken tok = tokRes.Value();
            ui.NotifyFrameSubmitted(tok);

            // Exercise a blocked modal click & valid focus each round.
            const Result<UiInputRouteResult> blk = stack.ProcessPointerClick(30, 30, round);
            CHECK(kSuite, blk.IsOk() && blk.Value().blockedByModal);

            if (round % 10u == 0u) {
                UiLocaleRefreshRequest styleSwap{};
                styleSwap.localeTag = (round % 20u == 0u) ? StringView("en-US") : StringView("zh-CN");
                styleSwap.localeGeneration = round;
                styleSwap.globalStylePathOrContent =
                    (round % 20u == 0u) ? StringView("theme_en.rcss") : StringView("theme_zh.rcss");
                styleSwap.applyGlobalStyle = true;
                styleSwap.isInlineGlobalStyle = false;
                styleSwap.reloadAllDocuments = true;
                CHECK(kSuite, stack.RefreshLocaleAndStyles(styleSwap).IsOk());
                fx.g2d.BeginFrame();
                ui.BeginFrame();
                CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
                CHECK(kSuite, ui.RenderContext(ctx).IsOk());
                // Pair the post-refresh render with its own GPU submission fence (C15-01 contract).
                rhi::CommandEncoder enc2;
                CHECK(kSuite, enc2.Initialize(*fx.device, alloc).IsOk());
                Result<rhi::CommandBuffer> cb2Res = enc2.Finish();
                CHECK(kSuite, cb2Res.IsOk());
                Result<rhi::SubmissionToken> tok2Res = fx.device->Submit(cb2Res.Value());
                CHECK(kSuite, tok2Res.IsOk());
                tok = tok2Res.Value();
                ui.NotifyFrameSubmitted(tok);
            }

            if (round % 2u == 1u) {
                // Pop top-to-bottom.
                CHECK(kSuite, stack.PopWindow().IsOk());
                CHECK(kSuite, stack.PopWindow().IsOk());
                CHECK(kSuite, stack.PopWindow().IsOk());
                CHECK(kSuite, stack.PopWindow().IsOk());
            } else {
                // Middle close + PopTo + ClearAll.
                CHECK(kSuite, stack.CloseWindow(StringView("inventory")).IsOk());
                CHECK(kSuite, stack.PopTo(StringView("hud")).IsOk());
                stack.ClearAll();
            }

            fx.device->CompleteSubmissionsUpTo(tok.value);
            (void)ui.CollectDeferredDeletions(tok);
            const UiRenderStats rSt = ui.GetRenderStats();
            CHECK(kSuite, stack.GetStackDepth() == 0u);
            CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 0u);
            CHECK(kSuite, rSt.activeGeometries == 0u);
            CHECK(kSuite, rSt.deferredPendingGeometries == 0u);
            // Only the single persistent texture staging buffer may remain while UiSystem is alive.
            CHECK(kSuite, fx.device->LiveBufferCount() <= 1u);

            if (round == 10u) {
                bytesAtRound10 = stackHeap.ActiveBytes();
            } else if (round == 50u) {
                bytesAtRound50 = stackHeap.ActiveBytes();
                totalCompiled = rSt.compiledGeometries;
                totalReleased = rSt.releasedGeometries;
                liveBuffersAfterRound50 = fx.device->LiveBufferCount();
            }
        }

        CHECK(kSuite, totalCompiled > 0u && totalCompiled == totalReleased);
        // Steady-state heap after round 50 must have ZERO byte drift vs round 10!
        CHECK(kSuite, bytesAtRound50 == bytesAtRound10);

        fp = FoldU64(fp, totalCompiled);
        fp = FoldU64(fp, totalReleased);
        fp = FoldU64(fp, stack.GetStats().pushCount);

        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
        liveBuffersAfterShutdown = fx.device->LiveBufferCount();
        CHECK(kSuite, liveBuffersAfterShutdown == 0u);
    }
    VerifyZeroLeaks(kSuite, stackHeap);
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        const uint64_t heapDrift = (bytesAtRound50 >= bytesAtRound10) ? (bytesAtRound50 - bytesAtRound10) : 0u;
        printf("PASS %s rounds=50 live_docs=0 active_geo=0 geo_compiled=%u geo_released=%u "
               "rhi_bufs_mid=%zu rhi_bufs_shutdown=%zu heap_drift=%" PRIu64 " heap_leaks=0 fp=%016" PRIx64 "\n",
               kSuite, totalCompiled, totalReleased, liveBuffersAfterRound50, liveBuffersAfterShutdown,
               heapDrift, fp);
    }
    return fp;
}

// ---- WSTACK-06: Stale context destruction & pending refresh teardown safety ----
uint64_t RunSuite06() noexcept {
    const char* kSuite = "WSTACK-06";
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

        // Case 1: Destroy UiContext while UiWindowStack still has 4 windows -> zero UAF/crash!
        const UiContextHandle ctx1 = ui.CreateContext(StringView("ws06_ctx1"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx1);
        UiWindowStack stack1;
        UiWindowStackConfig sCfg1{};
        sCfg1.allocator = alloc;
        sCfg1.uiSystem = &ui;
        sCfg1.context = ctx1;
        CHECK(kSuite, stack1.Initialize(sCfg1).IsOk());
        CHECK(kSuite, stack1.PushWindow(MakeHudDesc()).IsOk());
        CHECK(kSuite, stack1.PushWindow(MakeConfirmDesc()).IsOk());

        CHECK(kSuite, ui.DestroyContext(ctx1).IsOk());
        CHECK(kSuite, stack1.PushWindow(MakeInventoryDesc()).Code() == ErrorCode::InvalidHandle);
        CHECK(kSuite, stack1.PopWindow().Code() == ErrorCode::InvalidHandle);
        CHECK(kSuite, stack1.ProcessPointerClick(100, 100).Code() == ErrorCode::InvalidHandle);
        CHECK(kSuite, stack1.ProcessKeyEvent(32u, true).Code() == ErrorCode::InvalidHandle);
        CHECK(kSuite, stack1.ProcessBackAction().Code() == ErrorCode::InvalidHandle);
        CHECK(kSuite, stack1.GetLiveRmlDocumentCount() == 0u);
        stack1.ClearAll();
        stack1.Shutdown();

        // Case 2: Shutdown while BeginLocaleRefresh is pending -> auto-reaps staged docs with zero leaks!
        const UiContextHandle ctx2 = ui.CreateContext(StringView("ws06_ctx2"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx2);
        UiWindowStack stack2;
        UiWindowStackConfig sCfg2{};
        sCfg2.allocator = alloc;
        sCfg2.uiSystem = &ui;
        sCfg2.context = ctx2;
        CHECK(kSuite, stack2.Initialize(sCfg2).IsOk());
        CHECK(kSuite, stack2.PushWindow(MakeHudDesc()).IsOk());
        CHECK(kSuite, stack2.PushWindow(MakeInventoryDesc()).IsOk());

        UiLocaleRefreshRequest pendingReq{};
        pendingReq.localeTag = StringView("zh-CN");
        pendingReq.localeGeneration = 9u;
        pendingReq.globalStylePathOrContent = StringView("theme_zh.rcss");
        pendingReq.applyGlobalStyle = true;
        pendingReq.reloadAllDocuments = true;
        CHECK(kSuite, stack2.BeginLocaleRefresh(pendingReq).IsOk());
        CHECK(kSuite, stack2.HasPendingLocaleRefresh());
        // Concurrent PushWindow during active pending refresh is rejected cleanly;
        // PopWindow during pending refresh invalidates candidate first, then pops (docs/ui.md §5.2).
        CHECK(kSuite, stack2.PushWindow(MakeDetailDesc()).Code() == ErrorCode::InvalidState);
        CHECK(kSuite, stack2.PopWindow().IsOk());
        CHECK(kSuite, stack2.IsPendingLocaleRefreshInvalidated());
        CHECK(kSuite, stack2.CommitLocaleRefresh().Code() == ErrorCode::StaleLease);
        stack2.RollbackLocaleRefresh();
        CHECK(kSuite, !stack2.HasPendingLocaleRefresh());
        // Stage a fresh pending refresh right before Shutdown() to verify automatic candidate reaping!
        CHECK(kSuite, stack2.BeginLocaleRefresh(pendingReq).IsOk());
        CHECK(kSuite, stack2.HasPendingLocaleRefresh());

        stack2.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx2).IsOk());
        ui.Shutdown();
        fp = FoldU64(fp, 0x5A60u);
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s stale_ctx_safe=1 pending_refresh_teardown=1 fp=%016" PRIx64 "\n", kSuite, fp);
    }
    return fp;
}

// ---- WSTACK-07: Backdrop close-on-click + DOM snapshot per window ----
uint64_t RunSuite07() noexcept {
    const char* kSuite = "WSTACK-07";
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

        const UiContextHandle ctx = ui.CreateContext(StringView("ws07_ctx"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);

        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = alloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        CHECK(kSuite, stack.PushWindow(MakeHudDesc()).IsOk());
        CHECK(kSuite, stack.PushWindow(MakeConfirmDesc(true, true)).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());

        // Capture per-window DOM snapshot for both HUD and ConfirmDialog.
        UiDomSnapshot hudSnap{};
        UiDomSnapshot confSnap{};
        CHECK(kSuite, stack.CaptureWindowDomSnapshot(StringView("hud"), alloc, hudSnap).IsOk());
        CHECK(kSuite, stack.CaptureWindowDomSnapshot(StringView("confirm_dialog"), alloc, confSnap).IsOk());
        CHECK(kSuite, hudSnap.FindById(StringView("btn_skill")) != nullptr);
        CHECK(kSuite, confSnap.FindById(StringView("btn_confirm")) != nullptr);
        fp = FoldU64(fp, hudSnap.visibleCount);
        fp = FoldU64(fp, confSnap.visibleCount);

        // With closeOnBackdropClick=true, clicking backdrop closes ConfirmDialog cleanly & restores HUD focus,
        // without triggering HUD's #btn_skill!
        const UiRectI skillRect = stack.GetWindowElementRect(StringView("hud"), StringView("btn_skill")).Value();
        const Result<UiInputRouteResult> backdropClick =
            stack.ProcessPointerClick(skillRect.CenterX(), skillRect.CenterY(), 1u);
        CHECK(kSuite, backdropClick.IsOk() && backdropClick.Value().consumed && backdropClick.Value().hitBackdrop &&
                          backdropClick.Value().backdropClosedWindow);
        CHECK(kSuite, stack.GetStackDepth() == 1u);
        CHECK(kSuite, stack.GetTopWindowId() == StringView("hud"));
        CHECK(kSuite, stack.GetFocusedWindowId() == StringView("hud"));
        CHECK(kSuite, stack.GetFocusedElementId() == StringView("btn_bag"));
        CHECK(kSuite, ui.PendingActionEvents(ctx).Size() == 0u);
        fp = FoldStr(fp, stack.GetFocusedElementId());

        stack.ClearAll();
        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s dom_snapshot_per_window=1 backdrop_dismiss_no_penetration=1 fp=%016" PRIx64 "\n", kSuite, fp);
    }
    return fp;
}

// ---- WSTACK-08: Multi-document glyph uploads retain the in-flight texture and retire old buffers ----
uint64_t RunSuite08() noexcept {
    const char* kSuite = "WSTACK-08";
    const uint64_t failBefore = g_failures;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap{};
    size_t liveTexturesAfterShutdown = 0u;
    size_t liveBuffersAfterShutdown = 0u;
    uint32_t reclaimedOnFrame2 = 0u;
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

        const UiContextHandle ctx = ui.CreateContext(StringView("ws08_ctx"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);

        // Minimal HUD with a small glyph set ("HUD 01") loaded onto shared ctx.
        const char* hudMinimalRml =
            "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
            "<body><div class=\"hud-bar\"><div id=\"hud_lbl\" class=\"title\">HUD 01</div></div></body></rml>";
        CHECK(kSuite, ui.LoadDocumentFromMemory(ctx, StringView(hudMinimalRml), StringView("hud_min.rml")).IsOk());

        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = alloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        // Frame 1: Render HUD, submit token tok1, and COMPLETE tok1 on GPU so tok1 is no longer in-flight.
        fx.g2d.BeginFrame();
        ui.BeginFrame();
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, ui.RenderContext(ctx).IsOk());

        rhi::TextureHandle hudTex1{};
        {
            const Span<const UiDrawRecord> draws1 = ui.LastFrameDraws();
            for (size_t i = 0; i < draws1.Size(); ++i) {
                if (draws1[i].rhiTexture.IsValid()) {
                    hudTex1 = draws1[i].rhiTexture;
                    break;
                }
            }
        }
        CHECK(kSuite, hudTex1.IsValid());
        CHECK(kSuite, fx.device->GetTextureDesc(hudTex1).IsOk());

        rhi::CommandEncoder enc1;
        CHECK(kSuite, enc1.Initialize(*fx.device, alloc).IsOk());
        const Result<rhi::CommandBuffer> cb1 = enc1.Finish();
        CHECK(kSuite, cb1.IsOk());
        const rhi::SubmissionToken tok1 = fx.device->Submit(cb1.Value()).Value();
        ui.NotifyFrameSubmitted(tok1);
        fx.device->CompleteSubmissionsUpTo(tok1.value);
        CHECK(kSuite, fx.device->IsComplete(tok1));

        const UiRenderStats beforeModal = ui.GetRenderStats();
        // Frame 2: Push a modal popup introducing brand-new uncached glyphs into the same atlas page.
        // During RenderContext, HUD renders FIRST (referencing hudTex1 -> drawnInCurrentFrame=true),
        // then the modal renders SECOND, triggering local uploads to the shared callback texture.
        const char* modalNewGlyphsRml =
            "<rml><head><link type=\"text/rcss\" href=\"theme_en.rcss\"/></head>"
            "<body><div id=\"modal_backdrop\" class=\"modal-backdrop\">"
            "<div class=\"modal-box\"><div id=\"m_lbl\" class=\"title\">"
            "\xE7\xA1\xAE\xE8\xAE\xA4\xE5\xBC\xB9\xE7\xAA\x97 XYZQ 9876"
            "</div><button id=\"m_ok\">OK</button></div></div></body></rml>";
        UiWindowDesc modalDesc{};
        modalDesc.windowId = StringView("modal_new_glyphs");
        modalDesc.mode = UiWindowMode::Modal;
        modalDesc.isInlineRml = true;
        modalDesc.rmlContent = StringView(modalNewGlyphsRml);
        modalDesc.rmlPath = StringView("modal_new_glyphs.rml");
        modalDesc.defaultFocusElementId = StringView("m_ok");
        modalDesc.backdropElementId = StringView("modal_backdrop");
        CHECK(kSuite, stack.PushWindow(modalDesc).IsOk());

        fx.g2d.BeginFrame();
        ui.BeginFrame();
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, ui.RenderContext(ctx).IsOk());

        bool sawHudTex1InFrame2 = false;
        rhi::TextureHandle modalTex2{};
        {
            const Span<const UiDrawRecord> draws2 = ui.LastFrameDraws();
            for (size_t i = 0; i < draws2.Size(); ++i) {
                if (draws2[i].rhiTexture.IsValid()) {
                    if (draws2[i].rhiTexture == hudTex1) {
                        sawHudTex1InFrame2 = true;
                    } else {
                        modalTex2 = draws2[i].rhiTexture;
                    }
                    // EVERY texture referenced by Frame 2 draws MUST remain alive on device before submission!
                    CHECK(kSuite, fx.device->GetTextureDesc(draws2[i].rhiTexture).IsOk());
                }
            }
        }
        CHECK(kSuite, sawHudTex1InFrame2);
        CHECK(kSuite, !modalTex2.IsValid());
        CHECK(kSuite, ui.GetRenderStats().glyphPageDirtyUploadBytes > beforeModal.glyphPageDirtyUploadBytes);
        CHECK(kSuite, ui.GetRenderStats().glyphPageFullRebuilds == beforeModal.glyphPageFullRebuilds);
        CHECK(kSuite, fx.device->GetTextureDesc(hudTex1).IsOk());
        CHECK(kSuite, ui.GetRenderStats().deferredPendingGeometries >= 1u);

        // Collecting with completed old token tok1 BEFORE Frame 2 submits MUST NOT destroy hudTex1!
        // Completed geometry buffers may retire independently of the still-live glyph texture.
        reclaimedOnFrame2 = static_cast<uint32_t>(ui.CollectDeferredDeletions(tok1));
        CHECK(kSuite, fx.device->GetTextureDesc(hudTex1).IsOk());

        // Submit Frame 2 -> tok2; while tok2 is still in-flight, hudTex1 MUST remain alive!
        rhi::CommandEncoder enc2;
        CHECK(kSuite, enc2.Initialize(*fx.device, alloc).IsOk());
        const Result<rhi::CommandBuffer> cb2 = enc2.Finish();
        CHECK(kSuite, cb2.IsOk());
        const rhi::SubmissionToken tok2 = fx.device->Submit(cb2.Value()).Value();
        ui.NotifyFrameSubmitted(tok2);
        CHECK(kSuite, !fx.device->IsComplete(tok2));
        CHECK(kSuite, ui.CollectDeferredDeletions(tok1) == 0u);
        CHECK(kSuite, fx.device->GetTextureDesc(hudTex1).IsOk());

        // Complete Frame 2 on GPU. The shared glyph page remains alive through Frame 3.
        fx.device->CompleteSubmissionsUpTo(tok2.value);
        CHECK(kSuite, fx.device->IsComplete(tok2));
        reclaimedOnFrame2 += static_cast<uint32_t>(ui.CollectDeferredDeletions(tok2));
        CHECK(kSuite, reclaimedOnFrame2 >= 1u);
        CHECK(kSuite, fx.device->GetTextureDesc(hudTex1).IsOk());
        CHECK(kSuite, ui.GetRenderStats().deferredPendingGeometries == 0u);

        // Frame 3: Render again after reclamation -> zero stale texture rejections, all draw textures live!
        const uint32_t staleBefore = ui.GetRenderStats().staleTextureRejections;
        fx.g2d.BeginFrame();
        ui.BeginFrame();
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, ui.RenderContext(ctx).IsOk());
        CHECK(kSuite, ui.GetRenderStats().staleTextureRejections == staleBefore);
        {
            const Span<const UiDrawRecord> draws3 = ui.LastFrameDraws();
            uint32_t liveTexDraws = 0u;
            for (size_t i = 0; i < draws3.Size(); ++i) {
                if (draws3[i].rhiTexture.IsValid()) {
                    CHECK(kSuite, fx.device->GetTextureDesc(draws3[i].rhiTexture).IsOk());
                    ++liveTexDraws;
                }
            }
            CHECK(kSuite, liveTexDraws > 0u);
        }

        fp = FoldU64(fp, reclaimedOnFrame2);
        fp = FoldU64(fp, ui.GetRenderStats().staleTextureRejections);

        stack.ClearAll();
        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
        liveTexturesAfterShutdown = fx.device->LiveTextureCount();
        liveBuffersAfterShutdown = fx.device->LiveBufferCount();
        CHECK(kSuite, liveTexturesAfterShutdown == 0u);
        CHECK(kSuite, liveBuffersAfterShutdown == 0u);
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s stable_glyph_texture=1 reclaimed=%u live_tex_shutdown=%zu live_buf_shutdown=%zu fp=%016" PRIx64
               "\n",
               kSuite, reclaimedOnFrame2, liveTexturesAfterShutdown, liveBuffersAfterShutdown, fp);
    }
    return fp;
}

// ---- WSTACK-09: Shared uiCtx PopWindow / CloseDocument restores activeDocument & preserves live handles ----
uint64_t RunSuite09() noexcept {
    const char* kSuite = "WSTACK-09";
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

        const UiContextHandle ctx = ui.CreateContext(StringView("ws09_ctx"), 1280, 720, 1.0f).Value();
        RegisterGameDataModel(kSuite, ui, ctx);
        CHECK(kSuite, ui.SetDispatchContext(ctx, 1u, 1u, 100u).IsOk());

        // Load base HUD directly via UiSystem on the shared uiCtx (matches Runtime2DApp).
        const Result<UiDocumentHandle> docHudRes =
            ui.LoadDocumentFromMemory(ctx, StringView(kHudRmlEn), StringView("hud_shared.rml"));
        CHECK(kSuite, docHudRes.IsOk());
        const UiDocumentHandle docHud = docHudRes.Value();
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, ui.IsInputEnabled(ctx));

        // Cache base HUD element handles before pushing any UiWindowStack modal.
        const UiElementHandle elTitle = ui.FindElementById(ctx, docHud, StringView("hud_title")).Value();
        const UiElementHandle elSkill = ui.FindElementById(ctx, docHud, StringView("btn_skill")).Value();
        const UiElementHandle elBag = ui.FindElementById(ctx, docHud, StringView("btn_bag")).Value();
        CHECK(kSuite, elTitle.IsValid() && elSkill.IsValid() && elBag.IsValid());
        const UiRectI skillRectBefore = ui.GetElementRect(elSkill).Value();
        const UiRectI bagRectBefore = ui.GetElementRect(elBag).Value();
        CHECK(kSuite, !skillRectBefore.IsEmpty() && !bagRectBefore.IsEmpty());

        UiWindowStack stack;
        UiWindowStackConfig sCfg{};
        sCfg.allocator = alloc;
        sCfg.uiSystem = &ui;
        sCfg.context = ctx;
        CHECK(kSuite, stack.Initialize(sCfg).IsOk());

        // Scenario A: Push Modal on shared ctx, verify modal & base HUD both work, then PopWindow back to base HUD.
        CHECK(kSuite, stack.PushWindow(MakeConfirmDesc()).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());

        const Result<UiRectI> confBtnRect =
            stack.GetWindowElementRect(StringView("confirm_dialog"), StringView("btn_confirm"));
        CHECK(kSuite, confBtnRect.IsOk() && !confBtnRect.Value().IsEmpty());
        // Base HUD handles & DOM snapshot MUST stay valid while modal is stacked on top.
        CHECK(kSuite, ui.GetElementRect(elSkill).IsOk());
        UiDomSnapshot hudSnapDuringModal{};
        CHECK(kSuite, ui.CaptureDomSnapshot(ctx, docHud, alloc, hudSnapDuringModal).IsOk());
        CHECK(kSuite, hudSnapDuringModal.FindById(StringView("btn_skill")) != nullptr);

        // Pop the only UiWindowStack window -> stack depth becomes 0, base HUD MUST be restored as activeDocument!
        CHECK(kSuite, stack.PopWindow().IsOk());
        CHECK(kSuite, stack.GetStackDepth() == 0u);
        CHECK(kSuite, ui.IsInputEnabled(ctx));

        // Cached HUD handles MUST remain valid and mutable after PopWindow!
        const Result<UiRectI> skillRectAfter = ui.GetElementRect(elSkill);
        CHECK(kSuite, skillRectAfter.IsOk() && !skillRectAfter.Value().IsEmpty());
        UiFixedText<256> txt{};
        CHECK(kSuite, ui.GetElementText(elTitle, txt).IsOk() && txt.Equals(StringView("Main HUD")));
        CHECK(kSuite, ui.SetElementText(elTitle, StringView("HUD Restored")).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, ui.GetElementText(elTitle, txt).IsOk() && txt.Equals(StringView("HUD Restored")));
        fp = FoldStr(fp, txt.View());

        UiDomSnapshot hudSnap{};
        CHECK(kSuite, ui.CaptureDomSnapshot(ctx, docHud, alloc, hudSnap).IsOk());
        CHECK(kSuite, hudSnap.FindById(StringView("btn_skill")) != nullptr);

        // Pointer click on base HUD #btn_skill via UiSystem MUST succeed and dispatch action 101!
        CHECK(kSuite, ui.BeginStep(ctx, 20u).IsOk());
        const Result<bool> clickSkill =
            ui.ProcessPointerClick(ctx, skillRectAfter.Value().CenterX(), skillRectAfter.Value().CenterY(), 20u);
        CHECK(kSuite, clickSkill.IsOk() && clickSkill.Value());
        FixedArray<UiActionEvent, 8> drained{};
        size_t nDrained = ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size()));
        CHECK(kSuite, nDrained == 1u && drained[0].actionId == 101u);

        // Scenario B: Multi-layer stack on shared ctx (Inventory + Confirm), middle close + ClearAll restores HUD!
        CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
        CHECK(kSuite, stack.PushWindow(MakeConfirmDesc()).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, stack.GetWindowElementRect(StringView("inventory"), StringView("slot_sword")).IsOk());
        CHECK(kSuite, stack.GetWindowElementRect(StringView("confirm_dialog"), StringView("btn_confirm")).IsOk());

        CHECK(kSuite, stack.CloseWindow(StringView("inventory")).IsOk());
        CHECK(kSuite, stack.GetWindowElementRect(StringView("inventory"), StringView("slot_sword")).Code() ==
                          ErrorCode::NotFound);
        CHECK(kSuite, stack.GetWindowElementRect(StringView("confirm_dialog"), StringView("btn_confirm")).IsOk());
        CHECK(kSuite, ui.GetElementRect(elBag).IsOk());

        stack.ClearAll();
        CHECK(kSuite, stack.GetStackDepth() == 0u);
        CHECK(kSuite, ui.IsInputEnabled(ctx));
        CHECK(kSuite, ui.GetElementRect(elBag).IsOk());
        CHECK(kSuite, ui.BeginStep(ctx, 21u).IsOk());
        const Result<bool> clickBag =
            ui.ProcessPointerClick(ctx, bagRectBefore.CenterX(), bagRectBefore.CenterY(), 21u);
        CHECK(kSuite, clickBag.IsOk() && clickBag.Value());
        nDrained = ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size()));
        CHECK(kSuite, nDrained == 1u && drained[0].actionId == 100u);

        // Scenario C: CloseDocument(ctx, docHud) while a UiWindowStack window is alive on top (non-active close!).
        CHECK(kSuite, stack.PushWindow(MakeInventoryDesc()).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        const Result<UiRectI> swordRectLive =
            stack.GetWindowElementRect(StringView("inventory"), StringView("slot_sword"));
        CHECK(kSuite, swordRectLive.IsOk() && !swordRectLive.Value().IsEmpty());

        CHECK(kSuite, ui.CloseDocument(ctx, docHud).IsOk());
        // Base HUD handles & docHud are now stale, while surviving top window ("inventory") remains active & valid!
        CHECK(kSuite, ui.GetElementRect(elSkill).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, ui.GetElementRect(elBag).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, ui.GetElementText(elTitle, txt).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, ui.FindElementById(ctx, docHud, StringView("btn_skill")).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, ui.CaptureDomSnapshot(ctx, docHud, alloc, hudSnap).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, ui.CloseDocument(ctx, docHud).Code() == ErrorCode::InvalidHandle);
        CHECK(kSuite, ui.IsInputEnabled(ctx));
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 1u);
        CHECK(kSuite, ui.BeginStep(ctx, 22u).IsOk());
        const Result<bool> clickSword =
            ui.ProcessPointerClick(ctx, swordRectLive.Value().CenterX(), swordRectLive.Value().CenterY(), 22u);
        CHECK(kSuite, clickSword.IsOk() && clickSword.Value());
        nDrained = ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained.Data(), drained.Size()));
        CHECK(kSuite, nDrained == 1u && drained[0].actionId == 102u);

        // Pop the last remaining document -> now zero live documents remain -> activeDocument cleared & input disabled!
        CHECK(kSuite, stack.PopWindow().IsOk());
        CHECK(kSuite, stack.GetLiveRmlDocumentCount() == 0u);
        CHECK(kSuite, !ui.IsInputEnabled(ctx));
        CHECK(kSuite, ui.ProcessPointerClick(ctx, 10, 10).IsErr());
        fp = FoldU64(fp, 0x9090u);

        stack.Shutdown();
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
    }
    VerifyZeroLeaks(kSuite, heap);

    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s shared_ctx_pop_restores_hud=1 non_active_close_preserves_top=1 stale_closed_rejected=1 "
               "fp=%016" PRIx64 "\n",
               kSuite, fp);
    }
    return fp;
}

#include "c16_suites.hpp"
#include "wp09_suites.hpp"
#include "c15_components_suites.hpp"

} // namespace

int main() {
    uint64_t overallFp = kFnvOffset;
    // Isolate suite frames on the default WASM stack. Inlining all fixtures into main
    // otherwise leaves insufficient space for RmlUi's nested stylesheet number parsing.
    constexpr uint64_t (*suites[])() noexcept = {
        RunSuite01, RunSuite02, RunSuite03, RunSuite04, RunSuite05, RunSuite06, RunSuite07, RunSuite08, RunSuite09,
        nova_c16_tests::RunSuite10, nova_c16_tests::RunSuite11, nova_c16_tests::RunSuite12, nova_c16_tests::RunSuite13,
        nova_wp09_tests::RunSuite14, nova_wp09_tests::RunSuite15, nova_wp09_tests::RunSuite16, nova_wp09_tests::RunSuite17,
        nova_c15_components_tests::RunSuite18, nova_c15_components_tests::RunSuite19, nova_c15_components_tests::RunSuite20,
        nova_c15_components_tests::RunSuite21, nova_c16_tests::RunSuite22, nova_c16_tests::RunSuite23,
        nova_c16_tests::RunSuite24, nova_c16_tests::RunSuite25
    };
    for (auto runSuite : suites) {
        overallFp = FoldU64(overallFp, runSuite());
    }

    printf("UI_WINDOW_STACK_TESTS suites=%d/25 checks=%" PRIu64 " failures=%" PRIu64
           " allocs=%" PRIu64 "/%" PRIu64 " leaks=%" PRIu64 " overall_fp=%016" PRIx64 "\n",
           g_passedSuites, g_checks, g_failures, g_totalAllocs, g_totalDeallocs, g_totalLeaks, overallFp);
    return (g_failures == 0u && g_passedSuites == 25 && g_totalLeaks == 0u) ? 0 : 1;
}
