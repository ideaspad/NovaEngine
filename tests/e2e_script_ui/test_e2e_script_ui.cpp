#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "backends/null/null_device.hpp"
#include "e2e_script_host.hpp"
#include "localization.hpp"
#include "renderer2d.hpp"
#include "ui.hpp"
#include "../font_runs/synthetic_run_host.hpp"

namespace {

using namespace nova;
using namespace nova::e2e_script_ui;
using namespace nova::i18n;
using namespace nova::ui;

uint32_t g_checks = 0u;
uint32_t g_failures = 0u;
uint64_t g_leaks = 0u;
uint64_t g_digest = UINT64_C(0xCBF29CE484222325);

void MixBytes(const void* data, size_t size) noexcept {
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        g_digest ^= static_cast<uint64_t>(bytes[i]);
        g_digest *= UINT64_C(0x100000001B3);
    }
}

void MixU64(uint64_t v) noexcept {
    uint8_t le[8]{};
    for (int i = 0; i < 8; ++i) {
        le[i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
    }
    MixBytes(le, sizeof(le));
}

void MixText(StringView sv) noexcept {
    MixU64(static_cast<uint64_t>(sv.Size()));
    if (sv.Data() != nullptr && sv.Size() > 0u) {
        MixBytes(sv.Data(), sv.Size());
    }
}

void CheckImpl(bool cond, const char* suite, const char* expr, int line) noexcept {
    ++g_checks;
    if (!cond) {
        fprintf(stderr, "FAIL [%s] line=%d expr=%s\n", suite, line, expr);
        ++g_failures;
    }
}

#define CHECK(suite, expr) CheckImpl((expr), (suite), #expr, __LINE__)

struct DasScriptFile {
    char source[4096]{};
    char path[128]{};
    uint32_t length = 0u;

    bool Load(const char* name) noexcept {
        char relative[128]{};
        snprintf(relative, sizeof(relative), "scripts/%s.das", name);
        snprintf(path, sizeof(path), "res://%s.das", name);
        FILE* file = fopen(relative, "rb");
        if (file == nullptr) {
            return false;
        }
        const size_t bytes = fread(source, 1u, sizeof(source) - 1u, file);
        const bool ok = bytes > 0u && bytes < (sizeof(source) - 1u) && feof(file) && !ferror(file) &&
                        memchr(source, 0, bytes) == nullptr;
        fclose(file);
        if (!ok) {
            source[0] = '\0';
            length = 0u;
            return false;
        }
        source[bytes] = '\0';
        length = static_cast<uint32_t>(bytes);
        return true;
    }

    [[nodiscard]] StringView PathView() const noexcept { return StringView(path, strlen(path)); }
    [[nodiscard]] StringView SourceView() const noexcept { return StringView(source, length); }
};

struct DasFixtureSet {
    DasScriptFile v1;
    DasScriptFile v2;
    DasScriptFile v3Syntax;
    DasScriptFile v4BadSig;
    DasScriptFile v5Incompat;
    DasScriptFile v6Heal;

    bool LoadAll() noexcept {
        return v1.Load("hud_v1") && v2.Load("hud_v2") && v3Syntax.Load("hud_v3_syntax") &&
               v4BadSig.Load("hud_v4_bad_sig") && v5Incompat.Load("hud_v5_incompat") && v6Heal.Load("hud_v6_heal");
    }
};

// Localization tables: CSV for en-US & zh-Hans-CN, JSON for ja-JP & ar-SA.
static const char* kEnUsCsv =
    "key,text,args,note\n"
    "hud.title,\"Nova HUD ({ver, number})\",ver:number,\n"
    "hud.score,\"Score: {score, number} ({clicks, plural, one {# click} other {# clicks}})\",score:number;clicks:number,\n"
    "hud.status,\"HP {hp, number} | Bonus +{bonus, number} | Combo x{combo, number}\",hp:number;bonus:number;combo:number,\n"
    "hud.btn_click,Trigger Script Click,,\n"
    "hud.btn_panic,Inject Script Panic,,\n"
    "hud.btn_lang,Switch Locale,,\n"
    "hud.gameover,GAME OVER,,\n"
    "hud.fallback_only,EN Fallback Tag,,\n";

static const char* kZhHansCsv =
    "key,text,args,note\n"
    "hud.title,\"\xE6\x98\x9F\xE7\x95\x8C\xE9\x9D\xA2\xE6\x9D\xBF v{ver, number}\",ver:number,\n"
    "hud.score,\"\xE5\xBE\x97\xE5\x88\x86: {score, number} ({clicks, plural, other {# \xE6\xAC\xA1\xE7\x82\xB9\xE5\x87\xBB}})\",score:number;clicks:number,\n"
    "hud.status,\"\xE7\x94\x9F\xE5\x91\xBD {hp, number} | \xE5\x8A\xA0\xE6\x88\x90 +{bonus, number} | \xE8\xBF\x9E\xE5\x87\xBB x{combo, number}\",hp:number;bonus:number;combo:number,\n"
    "hud.btn_click,\xE8\xA7\xA6\xE5\x8F\x91\xE8\x84\x9A\xE6\x9C\xAC\xE7\x82\xB9\xE5\x87\xBB,,\n"
    "hud.btn_panic,\xE6\xB3\xA8\xE5\x85\xA5\xE8\x84\x9A\xE6\x9C\xAC\xE5\xBC\x82\xE5\xB8\xB8,,\n"
    "hud.btn_lang,\xE5\x88\x87\xE6\x8D\xA2\xE8\xAF\xAD\xE8\xA8\x80,,\n"
    "hud.gameover,\xE6\xB8\xB8\xE6\x88\x8F\xE7\xBB\x93\xE6\x9D\x9F,,\n";

static const char* kJaJpJson =
    "{\n"
    "  \"entries\": [\n"
    "    {\"key\": \"hud.title\", \"text\": \"\xE3\x83\x8E\xE3\x83\xB4\xE3\x82\xA1HUD v{ver, number}\", \"args\": {\"ver\": \"number\"}},\n"
    "    {\"key\": \"hud.score\", \"text\": \"\xE3\x82\xB9\xE3\x82\xB3\xE3\x82\xA2: {score, number} ({clicks, plural, other {#\xE5\x9B\x9E}})\", \"args\": {\"score\": \"number\", \"clicks\": \"number\"}},\n"
    "    {\"key\": \"hud.status\", \"text\": \"HP {hp, number} | +{bonus, number} | x{combo, number}\", \"args\": {\"hp\": \"number\", \"bonus\": \"number\", \"combo\": \"number\"}},\n"
    "    {\"key\": \"hud.btn_click\", \"text\": \"\xE3\x82\xAF\xE3\x83\xAA\xE3\x83\x83\xE3\x82\xAF\"},\n"
    "    {\"key\": \"hud.btn_panic\", \"text\": \"\xE4\xBE\x8B\xE5\xA4\x96\"},\n"
    "    {\"key\": \"hud.btn_lang\", \"text\": \"\xE8\xA8\x80\xE8\xAA\x9E\"},\n"
    "    {\"key\": \"hud.gameover\", \"text\": \"\xE3\x82\xB2\xE3\x83\xBC\xE3\x83\xA0\xE3\x82\xAA\xE3\x83\xBC\xE3\x83\x90\xE3\x83\xBC\"}\n"
    "  ]\n"
    "}\n";

static const char* kArSaJson =
    "{\n"
    "  \"entries\": [\n"
    "    {\"key\": \"hud.title\", \"text\": \"\xE2\x81\xA7\xD9\x84\xD9\x88\xD8\xAD\xD8\xA9 \xD9\x86\xD9\x88\xD9\x81\xD8\xA7 v{ver, number}\xE2\x81\xA9\", \"args\": {\"ver\": \"number\"}},\n"
    "    {\"key\": \"hud.score\", \"text\": \"\xD8\xA7\xD9\x84\xD9\x86\xD9\x82\xD8\xA7\xD8\xB7: {score, number} ({clicks, plural, zero {\xD8\xB5\xD9\x81\xD8\xB1} one {\xD9\x86\xD9\x82\xD8\xB1\xD8\xA9} two {\xD9\x86\xD9\x82\xD8\xB1\xD8\xAA\xD8\xA7\xD9\x86} few {# \xD9\x86\xD9\x82\xD8\xB1\xD8\xA7\xD8\xAA} many {# \xD9\x86\xD9\x82\xD8\xB1\xD8\xA9} other {# \xD9\x86\xD9\x82\xD8\xB1\xD8\xA9}})\", \"args\": {\"score\": \"number\", \"clicks\": \"number\"}},\n"
    "    {\"key\": \"hud.status\", \"text\": \"HP {hp, number} | +{bonus, number} | x{combo, number}\", \"args\": {\"hp\": \"number\", \"bonus\": \"number\", \"combo\": \"number\"}},\n"
    "    {\"key\": \"hud.btn_click\", \"text\": \"\xD9\x86\xD9\x82\xD8\xB1\"},\n"
    "    {\"key\": \"hud.btn_panic\", \"text\": \"\xD8\xAE\xD8\xB7\xD8\xA3\"},\n"
    "    {\"key\": \"hud.btn_lang\", \"text\": \"\xD8\xA7\xD9\x84\xD9\x84\xD8\xBA\xD8\xA9\"},\n"
    "    {\"key\": \"hud.gameover\", \"text\": \"\xD8\xA7\xD9\x86\xD8\xAA\xD9\x87\xD8\xAA \xD8\xA7\xD9\x84\xD9\x84\xD8\xB9\xD8\xA8\xD8\xA9\"}\n"
    "  ]\n"
    "}\n";

static const char* kLightRcss =
    "body { font-family: NovaCJK; font-size: 20px; width: 100%; height: 100%; background-color: #f4f6fa; color: #182030; }\n"
    "#hud_panel { display: block; position: absolute; left: 20px; top: 20px; width: 640px; height: 460px; padding: 12px; background-color: #e2e8f0; }\n"
    "#hud_title { display: block; width: 600px; height: 34px; }\n"
    "#hud_score { display: block; width: 600px; height: 34px; margin-top: 6px; }\n"
    "#hud_status { display: block; width: 600px; height: 34px; margin-top: 6px; }\n"
    "#game_over { display: block; width: 320px; height: 36px; margin-top: 6px; background-color: #b91c1c; color: #ffffff; }\n"
    "#note_input { display: block; width: 360px; height: 38px; margin-top: 8px; background-color: #ffffff; }\n"
    "button { display: block; position: absolute; width: 220px; height: 48px; background-color: #2563eb; color: #ffffff; }\n"
    "#btn_click { left: 32px; top: 280px; }\n"
    "#btn_panic { left: 272px; top: 280px; }\n"
    "#btn_lang { left: 32px; top: 348px; }\n";

static const char* kDarkRcss =
    "body { font-family: NovaCJK; font-size: 20px; width: 100%; height: 100%; background-color: #0f172a; color: #f8fafc; }\n"
    "#hud_panel { display: block; position: absolute; left: 20px; top: 20px; width: 640px; height: 460px; padding: 12px; background-color: #1e293b; }\n"
    "#hud_title { display: block; width: 600px; height: 34px; }\n"
    "#hud_score { display: block; width: 600px; height: 34px; margin-top: 6px; }\n"
    "#hud_status { display: block; width: 600px; height: 34px; margin-top: 6px; }\n"
    "#game_over { display: block; width: 320px; height: 36px; margin-top: 6px; background-color: #dc2626; color: #ffffff; }\n"
    "#note_input { display: block; width: 360px; height: 38px; margin-top: 8px; background-color: #334155; }\n"
    "button { display: block; position: absolute; width: 220px; height: 48px; background-color: #3b82f6; color: #ffffff; }\n"
    "#btn_click { left: 32px; top: 280px; }\n"
    "#btn_panic { left: 272px; top: 280px; }\n"
    "#btn_lang { left: 32px; top: 348px; }\n";

static const char* kHudRml =
    "<rml><head><link type=\"text/rcss\" href=\"light.rcss\"/></head>"
    "<body data-model=\"hud\">"
    "<div id=\"hud_panel\">"
    "  <div id=\"hud_title\">{{ title_text }}</div>"
    "  <div id=\"hud_score\">{{ score_text }}</div>"
    "  <div id=\"hud_status\">{{ status_text }}</div>"
    "  <div id=\"game_over\" data-if=\"!alive\">{{ gameover_text }}</div>"
    "  <div id=\"note_input\" value=\"\xE7\x8E\xA9\xE5\xAE\xB6\">\xE7\x8E\xA9\xE5\xAE\xB6</div>"
    "  <button id=\"btn_click\" data-event-click=\"ui_click(1)\">{{ btn_click_label }}</button>"
    "  <button id=\"btn_panic\" data-event-click=\"ui_panic(-1)\">{{ btn_panic_label }}</button>"
    "  <button id=\"btn_lang\" data-event-click=\"ui_switch_locale(1)\">{{ btn_lang_label }}</button>"
    "</div>"
    "</body></rml>";

inline constexpr uint32_t kActionUiClick = 101u;
inline constexpr uint32_t kActionUiPanic = 102u;
inline constexpr uint32_t kActionUiSwitchLocale = 103u;

// Transactional ILocaleConsumer wired directly into LocalizationServer + UiSystem DataModel.
class UiLocaleConsumer final : public ILocaleConsumer {
public:
    UiLocaleConsumer(LocalizationServer& i18n, UiSystem& ui, UiContextHandle ctx) noexcept
        : m_i18n(i18n), m_ui(ui), m_ctx(ctx) {}

    void SetFailNextPrepare(bool fail) noexcept { m_failNextPrepare = fail; }
    void SetHudState(const HudScriptSnapshot& snap, int64_t clickCount) noexcept {
        m_lastSnap = snap;
        m_clickCount = clickCount;
    }

    Result<void> PrepareLocale(const LocaleSnapshot& candidate, const LocaleSnapshot& current) override {
        (void)current;
        if (m_failNextPrepare) {
            m_failNextPrepare = false;
            return Result<void>::Failure(Error{ErrorCode::IOError, StringView("E2E.UiLocale"),
                                               StringView("injected UI locale prepare failure"), 1});
        }
        // Validate candidate snapshot can format every required HUD key before commit!
        const LocArg verArg = LocArg::FromInt(StringView("ver"), static_cast<int64_t>(m_lastSnap.hudVersion));
        const LocArg scoreArgs[2] = {
            LocArg::FromInt(StringView("score"), m_lastSnap.score),
            LocArg::FromInt(StringView("clicks"), m_clickCount),
        };
        const LocArg statusArgs[3] = {
            LocArg::FromInt(StringView("hp"), m_lastSnap.hp),
            LocArg::FromInt(StringView("bonus"), m_lastSnap.hasBonus ? m_lastSnap.bonus : 0),
            LocArg::FromInt(StringView("combo"), m_lastSnap.hasCombo ? m_lastSnap.combo : 1),
        };
        if (m_i18n.Format(StringView("hud.title"), Span<const LocArg>(&verArg, 1u), &candidate).IsErr() ||
            m_i18n.Format(StringView("hud.score"), Span<const LocArg>(scoreArgs, 2u), &candidate).IsErr() ||
            m_i18n.Format(StringView("hud.status"), Span<const LocArg>(statusArgs, 3u), &candidate).IsErr()) {
            return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.UiLocale"),
                                               StringView("candidate locale formatting failed"), 2});
        }
        ++m_prepareCount;
        return Result<void>::Success();
    }

    void CommitLocale(const LocaleSnapshot& candidate) noexcept override {
        m_appliedGen = candidate.generation;
        ++m_commitCount;
        (void)PushLocalizedTexts(&candidate);
    }

    void RollbackLocale(const LocaleSnapshot& previous) noexcept override {
        m_appliedGen = previous.generation;
        ++m_rollbackCount;
    }

    uint64_t AppliedGeneration() const noexcept override { return m_appliedGen; }

    [[nodiscard]] Result<void> PushLocalizedTexts(const LocaleSnapshot* snapOverride = nullptr) noexcept {
        const LocArg verArg = LocArg::FromInt(StringView("ver"), static_cast<int64_t>(m_lastSnap.hudVersion));
        const LocArg scoreArgs[2] = {
            LocArg::FromInt(StringView("score"), m_lastSnap.score),
            LocArg::FromInt(StringView("clicks"), m_clickCount),
        };
        const LocArg statusArgs[3] = {
            LocArg::FromInt(StringView("hp"), m_lastSnap.hp),
            LocArg::FromInt(StringView("bonus"), m_lastSnap.hasBonus ? m_lastSnap.bonus : 0),
            LocArg::FromInt(StringView("combo"), m_lastSnap.hasCombo ? m_lastSnap.combo : 1),
        };
        Result<String> title = m_i18n.Format(StringView("hud.title"), Span<const LocArg>(&verArg, 1u), snapOverride);
        Result<String> score = m_i18n.Format(StringView("hud.score"), Span<const LocArg>(scoreArgs, 2u), snapOverride);
        Result<String> status =
            m_i18n.Format(StringView("hud.status"), Span<const LocArg>(statusArgs, 3u), snapOverride);
        if (title.IsErr() || score.IsErr() || status.IsErr()) {
            return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.UiLocale"),
                                               StringView("format failed during UI push"), 3});
        }
        const StringView btnClick = m_i18n.Get(StringView("hud.btn_click"), snapOverride);
        const StringView btnPanic = m_i18n.Get(StringView("hud.btn_panic"), snapOverride);
        const StringView btnLang = m_i18n.Get(StringView("hud.btn_lang"), snapOverride);
        const StringView gameOver = m_i18n.Get(StringView("hud.gameover"), snapOverride);

        if (m_ui.SetFieldInt32(m_ctx, StringView("hud"), StringView("score"), static_cast<int32_t>(m_lastSnap.score))
                .IsErr() ||
            m_ui.SetFieldInt32(m_ctx, StringView("hud"), StringView("hp"), static_cast<int32_t>(m_lastSnap.hp))
                .IsErr() ||
            m_ui.SetFieldBool(m_ctx, StringView("hud"), StringView("alive"), m_lastSnap.alive).IsErr() ||
            m_ui.SetFieldInt32(m_ctx, StringView("hud"), StringView("script_ver"),
                               static_cast<int32_t>(m_lastSnap.hudVersion))
                .IsErr() ||
            m_ui.SetFieldText(m_ctx, StringView("hud"), StringView("title_text"), title.Value().View()).IsErr() ||
            m_ui.SetFieldText(m_ctx, StringView("hud"), StringView("score_text"), score.Value().View()).IsErr() ||
            m_ui.SetFieldText(m_ctx, StringView("hud"), StringView("status_text"), status.Value().View()).IsErr() ||
            m_ui.SetFieldText(m_ctx, StringView("hud"), StringView("btn_click_label"), btnClick).IsErr() ||
            m_ui.SetFieldText(m_ctx, StringView("hud"), StringView("btn_panic_label"), btnPanic).IsErr() ||
            m_ui.SetFieldText(m_ctx, StringView("hud"), StringView("btn_lang_label"), btnLang).IsErr() ||
            m_ui.SetFieldText(m_ctx, StringView("hud"), StringView("gameover_text"), gameOver).IsErr()) {
            return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.UiLocale"),
                                               StringView("UiSystem SetField failed"), 4});
        }
        return Result<void>::Success();
    }

    [[nodiscard]] uint32_t PrepareCount() const noexcept { return m_prepareCount; }
    [[nodiscard]] uint32_t CommitCount() const noexcept { return m_commitCount; }
    [[nodiscard]] uint32_t RollbackCount() const noexcept { return m_rollbackCount; }

private:
    LocalizationServer& m_i18n;
    UiSystem& m_ui;
    UiContextHandle m_ctx{};
    HudScriptSnapshot m_lastSnap{};
    int64_t m_clickCount = 0;
    uint64_t m_appliedGen = 0u;
    uint32_t m_prepareCount = 0u;
    uint32_t m_commitCount = 0u;
    uint32_t m_rollbackCount = 0u;
    bool m_failNextPrepare = false;
};

bool SetupLocalization(LocalizationServer& i18n, const char* suite) noexcept {
    const uint32_t failBefore = g_failures;
    CHECK(suite, i18n.AddLocaleNode(StringView("en-US")).IsOk());
    CHECK(suite, i18n.AddLocaleNode(StringView("zh-Hans-CN")).IsOk());
    CHECK(suite, i18n.AddLocaleNode(StringView("ja-JP")).IsOk());
    CHECK(suite, i18n.AddLocaleNode(StringView("ar-SA")).IsOk());
    CHECK(suite, i18n.AddFallbackEdge(StringView("zh-Hans-CN"), StringView("en-US")).IsOk());
    CHECK(suite, i18n.AddFallbackEdge(StringView("ja-JP"), StringView("en-US")).IsOk());
    CHECK(suite, i18n.AddFallbackEdge(StringView("ar-SA"), StringView("en-US")).IsOk());
    CHECK(suite, i18n.BuildFallbackGraph().IsOk());
    CHECK(suite, i18n.LoadStringTable(StringView("en-US"), StringView(kEnUsCsv), StringTableFormat::Csv).IsOk());
    CHECK(suite,
          i18n.LoadStringTable(StringView("zh-Hans-CN"), StringView(kZhHansCsv), StringTableFormat::Csv).IsOk());
    CHECK(suite, i18n.LoadStringTable(StringView("ja-JP"), StringView(kJaJpJson), StringTableFormat::Json).IsOk());
    CHECK(suite, i18n.LoadStringTable(StringView("ar-SA"), StringView(kArSaJson), StringTableFormat::Json).IsOk());
    return g_failures == failBefore;
}

bool RegisterHudDataModel(UiSystem& ui, UiContextHandle ctx, const char* suite) noexcept {
    const uint32_t failBefore = g_failures;
    CHECK(suite, ui.CreateDataModel(ctx, StringView("hud")).IsOk());
    CHECK(suite, ui.RegisterFieldInt32(ctx, StringView("hud"), StringView("score"), 0).IsOk());
    CHECK(suite, ui.RegisterFieldInt32(ctx, StringView("hud"), StringView("hp"), 100).IsOk());
    CHECK(suite, ui.RegisterFieldBool(ctx, StringView("hud"), StringView("alive"), true).IsOk());
    CHECK(suite, ui.RegisterFieldInt32(ctx, StringView("hud"), StringView("script_ver"), 1).IsOk());
    CHECK(suite, ui.RegisterFieldText(ctx, StringView("hud"), StringView("title_text"), StringView("")).IsOk());
    CHECK(suite, ui.RegisterFieldText(ctx, StringView("hud"), StringView("score_text"), StringView("")).IsOk());
    CHECK(suite, ui.RegisterFieldText(ctx, StringView("hud"), StringView("status_text"), StringView("")).IsOk());
    CHECK(suite, ui.RegisterFieldText(ctx, StringView("hud"), StringView("btn_click_label"), StringView("")).IsOk());
    CHECK(suite, ui.RegisterFieldText(ctx, StringView("hud"), StringView("btn_panic_label"), StringView("")).IsOk());
    CHECK(suite, ui.RegisterFieldText(ctx, StringView("hud"), StringView("btn_lang_label"), StringView("")).IsOk());
    CHECK(suite, ui.RegisterFieldText(ctx, StringView("hud"), StringView("gameover_text"), StringView("")).IsOk());
    CHECK(suite, ui.BindActionCallback(ctx, StringView("hud"), StringView("ui_click"), kActionUiClick).IsOk());
    CHECK(suite, ui.BindActionCallback(ctx, StringView("hud"), StringView("ui_panic"), kActionUiPanic).IsOk());
    CHECK(suite,
          ui.BindActionCallback(ctx, StringView("hud"), StringView("ui_switch_locale"), kActionUiSwitchLocale).IsOk());
    return g_failures == failBefore;
}

bool RenderUiFrame(UiSystem& ui, UiContextHandle ctx, render::Graphics2D& g2d, uint64_t frameToken,
                   const char* suite) noexcept {
    g2d.BeginFrame();
    CHECK(suite, ui.RenderContext(ctx, &g2d).IsOk());
    CHECK(suite, g2d.ClipStackDepth() == 0u);
    rhi::SubmissionToken tok{};
    tok.value = frameToken;
    ui.NotifyFrameSubmitted(tok);
    return true;
}

void RunMainLifecycleE2E(const DasFixtureSet& scripts) noexcept {
    HeapAllocator heap{};
    const AllocatorContext alloc = MakeAllocatorContext(heap);

    {
        rhi::DeviceDesc devDesc{};
        devDesc.backend = rhi::BackendType::Null;
        Result<Unique<rhi::NullDevice>> devRes = rhi::NullDevice::Create(alloc, devDesc);
        CHECK("E2E-01", devRes.IsOk());
        Unique<rhi::NullDevice> device = static_cast<Unique<rhi::NullDevice>&&>(devRes.Value());

        render::Graphics2D g2d;
        CHECK("E2E-01", g2d.Initialize(alloc, 256u, 1024u, 2048u).IsOk());

        ScriptReflectHost host;
        ReloadDiagSnapshot diag{};
        CHECK("E2E-01", host.Initialize(alloc, scripts.v1.PathView(), scripts.v1.SourceView(), diag).IsOk());
        const ScriptReflectStats refStats = host.GetReflectStats();
        CHECK("E2E-01", refStats.reflectedTypeCount == 1u && refStats.reflectedEnumCount == 1u &&
                            refStats.reflectedPropertyCount == 6u && refStats.schemaBytes > 100u &&
                            refStats.schemaHash != 0u);
        MixU64(refStats.schemaHash);
        MixU64(refStats.schemaBytes);

        nova::ui::test::SyntheticRunHost runHost;
        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.rasterizer = &runHost;
        uiCfg.allocator = alloc;
        uiCfg.device = device.Get();
        uiCfg.graphics2D = &g2d;
        CHECK("E2E-01", ui.Initialize(uiCfg).IsOk());
        CHECK("E2E-01", ui.SetMemoryFile(StringView("light.rcss"), StringView(kLightRcss)).IsOk());
        CHECK("E2E-01", ui.SetMemoryFile(StringView("dark.rcss"), StringView(kDarkRcss)).IsOk());

        Result<UiContextHandle> ctxRes = ui.CreateContext(StringView("hud_main"), 1280, 720, 1.0f);
        CHECK("E2E-01", ctxRes.IsOk());
        const UiContextHandle ctx = ctxRes.Value();
        CHECK("E2E-01", RegisterHudDataModel(ui, ctx, "E2E-01"));

        LocalizationServer i18n(alloc);
        CHECK("E2E-01", SetupLocalization(i18n, "E2E-01"));
        UiLocaleConsumer localeConsumer(i18n, ui, ctx);
        CHECK("E2E-01", i18n.AttachConsumer(1u, &localeConsumer).IsOk());

        Result<HudScriptSnapshot> initSnapRes = host.ReadHudState();
        CHECK("E2E-01", initSnapRes.IsOk());
        HudScriptSnapshot snap = initSnapRes.Value();
        CHECK("E2E-01", snap.score == 0 && snap.hp == 100 && snap.alive && snap.hudVersion == 1u &&
                            snap.peerVersion == 1u && snap.hudFieldCount == 3u && snap.activeSubId != 0u);
        const uint64_t oldSubId = snap.activeSubId;
        const uint64_t v1SchemaTag = host.ActiveSchemaAddressTag();
        int64_t totalClicks = 0;

        localeConsumer.SetHudState(snap, totalClicks);
        CHECK("E2E-01", i18n.SetActiveLocale(StringView("en-US")).IsOk());
        CHECK("E2E-01", localeConsumer.CommitCount() == 1u);

        Result<UiDocumentHandle> docRes =
            ui.LoadDocumentFromMemory(ctx, StringView(kHudRml), StringView("hud_e2e.rml"));
        CHECK("E2E-01", docRes.IsOk());
        const UiDocumentHandle doc = docRes.Value();
        CHECK("E2E-01", !ui.IsInputEnabled(ctx));
        CHECK("E2E-01", ui.UpdateContext(ctx).IsOk());
        CHECK("E2E-01", ui.IsInputEnabled(ctx));

        CHECK("E2E-01", RenderUiFrame(ui, ctx, g2d, 1u, "E2E-01"));
        const UiRenderStats rStats1 = ui.GetRenderStats();
        CHECK("E2E-01", rStats1.drawCommandsLastFrame > 0u && rStats1.graphics2DSubmissions > 0u);

        UiRectI btnClickRect{};
        UiRectI btnPanicRect{};
        {
            UiDomSnapshot dom1{};
            CHECK("E2E-01", ui.CaptureDomSnapshot(ctx, doc, alloc, dom1).IsOk());
            const UiDomNodeSnapshot* nTitle = dom1.FindById(StringView("hud_title"));
            const UiDomNodeSnapshot* nScore = dom1.FindById(StringView("hud_score"));
            const UiDomNodeSnapshot* nOver = dom1.FindById(StringView("game_over"));
            const UiDomNodeSnapshot* nBtnClick = dom1.FindById(StringView("btn_click"));
            const UiDomNodeSnapshot* nBtnPanic = dom1.FindById(StringView("btn_panic"));
            CHECK("E2E-01", nTitle != nullptr && nTitle->text.Equals(StringView("Nova HUD (1)")));
            CHECK("E2E-01", nScore != nullptr && nScore->text.Equals(StringView("Score: 0 (0 clicks)")));
            CHECK("E2E-01", nOver == nullptr || !nOver->visible);
            CHECK("E2E-01", nBtnClick != nullptr && nBtnClick->visible && nBtnClick->clickable);
            CHECK("E2E-01", nBtnPanic != nullptr && nBtnPanic->visible && nBtnPanic->clickable);
            if (nBtnClick != nullptr) {
                btnClickRect = nBtnClick->hitRect;
            }
            if (nBtnPanic != nullptr) {
                btnPanicRect = nBtnPanic->hitRect;
            }
            MixText(nTitle != nullptr ? nTitle->text.View() : StringView());
            MixText(nScore != nullptr ? nScore->text.View() : StringView());
        }
        printf("PASS E2E-01 schema_hash=%016llx schema_bytes=%u props=%u draws=%u\n",
               static_cast<unsigned long long>(refStats.schemaHash), refStats.schemaBytes,
               refStats.reflectedPropertyCount, rStats1.drawCommandsLastFrame);

        // ---- E2E-02: Full UI Click -> Dedup -> ClassDB Enum Guard + VariantCall -> daScript v1 -> i18n -> DOM ----
        CHECK("E2E-02", ui.SetDispatchContext(ctx, 777u, 1u, 9001u).IsOk());
        CHECK("E2E-02", ui.BeginStep(ctx, 1u).IsOk());
        CHECK("E2E-02", ui.ProcessPointerClick(ctx, btnClickRect.CenterX(), btnClickRect.CenterY(), 10u).Value());
        CHECK("E2E-02", ui.ProcessPointerClick(ctx, btnClickRect.CenterX(), btnClickRect.CenterY(), 11u).Value());
        CHECK("E2E-02", ui.PendingActionEvents(ctx).Size() == 1u);
        CHECK("E2E-02", ui.GetContextStats(ctx).duplicateActionEventsDropped == 1u);

        UiActionEvent evBuf[4]{};
        const size_t drained1 = ui.DrainActionEvents(ctx, Span<UiActionEvent>(evBuf, 4u));
        CHECK("E2E-02", drained1 == 1u && evBuf[0].actionId == kActionUiClick &&
                            evBuf[0].targetStage == UiDispatchStage::First && evBuf[0].arg.intValue == 1);

        // Negative test: ClassDB enum validation rejects invalid actionMode 999 BEFORE touching daScript!
        Result<int64_t> badEnumCall = host.DispatchActionViaReflection(999, 1, false, diag);
        CHECK("E2E-02", badEnumCall.IsErr() && badEnumCall.Code() == ErrorCode::InvalidArgument);
        CHECK("E2E-02", host.ReadHudState().Value().score == 0);

        // Positive test: ClassDB VariantCall dispatches valid HudActionMode::Normal -> daScript v1 click!
        Result<int64_t> clickRes1 =
            host.DispatchActionViaReflection(static_cast<int64_t>(HudActionMode::Normal), evBuf[0].arg.intValue, false,
                                             diag);
        CHECK("E2E-02", clickRes1.IsOk() && clickRes1.Value() == 10);
        ++totalClicks;

        // Also click peer directly to confirm peer stays tracked in dependency closure.
        Result<int32_t> peerClick1 = host.CallPeerDirect(1, diag);
        CHECK("E2E-02", peerClick1.IsOk() && peerClick1.Value() == 10);

        snap = host.ReadHudState().Value();
        CHECK("E2E-02", snap.score == 10 && snap.hp == 85 && snap.alive && snap.peerScore == 10 &&
                            snap.signalEmitCount == 1u);
        localeConsumer.SetHudState(snap, totalClicks);
        CHECK("E2E-02", localeConsumer.PushLocalizedTexts().IsOk());
        CHECK("E2E-02", ui.SetFieldInt32(ctx, StringView("hud"), StringView("missing_field"), 1).Code() ==
                            ErrorCode::NotFound);
        CHECK("E2E-02", ui.UpdateContext(ctx).IsOk());
        CHECK("E2E-02", RenderUiFrame(ui, ctx, g2d, 2u, "E2E-02"));
        {
            UiDomSnapshot dom2{};
            CHECK("E2E-02", ui.CaptureDomSnapshot(ctx, doc, alloc, dom2).IsOk());
            const UiDomNodeSnapshot* nScore = dom2.FindById(StringView("hud_score"));
            const UiDomNodeSnapshot* nStatus = dom2.FindById(StringView("hud_status"));
            CHECK("E2E-02", nScore != nullptr && nScore->text.Equals(StringView("Score: 10 (1 click)")));
            CHECK("E2E-02", nStatus != nullptr && nStatus->text.Equals(StringView("HP 85 | Bonus +0 | Combo x1")));
            MixText(nScore != nullptr ? nScore->text.View() : StringView());
            MixText(nStatus != nullptr ? nStatus->text.View() : StringView());
        }
        printf("PASS E2E-02 dedup=1 enum_rejected=1 v1_score=10 hp=85 signals=1\n");

        // ---- E2E-03: Mid-Session Hot-Reload (v1 -> v2) Preserving Active UI Focus & IME Preedit ----
        Result<UiElementHandle> noteRes = ui.FindElementById(ctx, doc, StringView("note_input"));
        CHECK("E2E-03", noteRes.IsOk() && noteRes.Value().IsValid());
        const UiElementHandle noteHandle = noteRes.Value();
        CHECK("E2E-03", ui.FocusElement(noteHandle).IsOk());
        CHECK("E2E-03", ui.ImeSetComposition(ctx, StringView("shuru")).IsOk());

        auto verifyFocusAndIme = [&](const char* suiteTag, const char* expectedPreedit, const char* expectedCommitted,
                                     bool expectedComposing) {
            const UiImeState ime = ui.GetImeState(ctx);
            CHECK(suiteTag, ime.focusedElementId.Equals(StringView("note_input")));
            CHECK(suiteTag, ime.composing == expectedComposing);
            CHECK(suiteTag, ime.preeditText.Equals(StringView(expectedPreedit)));
            CHECK(suiteTag, ime.committedValue.Equals(StringView(expectedCommitted)));
            UiFixedText<256> textOut{};
            CHECK(suiteTag, ui.GetElementText(noteHandle, textOut).IsOk());
        };
        const char* kInitialCommitted = "\xE7\x8E\xA9\xE5\xAE\xB6"; // "玩家"
        verifyFocusAndIme("E2E-03", "shuru", kInitialCommitted, true);

        // Fault 1: Bad signature on peer in closure -> atomic binding rollback, v1 & focus preserved!
        CHECK("E2E-03", host.PrepareClosure(scripts.v2.PathView(), scripts.v2.SourceView(),
                                            scripts.v4BadSig.PathView(), scripts.v4BadSig.SourceView(), diag)
                            .Code() == ErrorCode::IncompatibleContent);
        CHECK("E2E-03", diag.program == kPeerProgramId && host.ActiveSchemaAddressTag() == v1SchemaTag &&
                            host.IsCallbackActive(oldSubId));
        verifyFocusAndIme("E2E-03", "shuru", kInitialCommitted, true);

        // Fault 2: Prepare valid v2 then cancel -> v1 & focus preserved!
        CHECK("E2E-03", host.PrepareClosure(scripts.v2.PathView(), scripts.v2.SourceView(), scripts.v2.PathView(),
                                            scripts.v2.SourceView(), diag)
                            .IsOk());
        CHECK("E2E-03", host.ReadHudState().Value().preparedCount == 2u);
        host.CancelPrepared();
        CHECK("E2E-03", host.ReadHudState().Value().preparedCount == 0u &&
                            host.ReadHudState().Value().canceledBatches == 1u &&
                            host.ActiveSchemaAddressTag() == v1SchemaTag);
        verifyFocusAndIme("E2E-03", "shuru", kInitialCommitted, true);

        // Fault 3: CallLease drain, blocked writes during prepared, mid-tick drain, wrong tick boundary.
        CHECK("E2E-03", host.HoldCallLease(diag).IsOk());
        CHECK("E2E-03", host.PrepareClosure(scripts.v2.PathView(), scripts.v2.SourceView(), scripts.v2.PathView(),
                                            scripts.v2.SourceView(), diag)
                            .IsOk());
        CHECK("E2E-03", host.CommitPrepared(1u, diag).Code() == ErrorCode::InvalidState);
        CHECK("E2E-03", host.ReadHudState().Value().inFlightCalls == 1u);
        host.ReleaseCallLease();
        CHECK("E2E-03", host.ReadHudState().Value().inFlightCalls == 0u);
        CHECK("E2E-03", host.TryRawCallHud(1, diag).Code() == ErrorCode::InvalidState);
        CHECK("E2E-03", host.TryRawDispatchHud(1, diag).Code() == ErrorCode::InvalidState);
        CHECK("E2E-03", host.BeginTick(diag).IsOk());
        CHECK("E2E-03", host.CommitPrepared(1u, diag).Code() == ErrorCode::InvalidState);
        CHECK("E2E-03", host.EndTick(diag).IsOk());
        CHECK("E2E-03", host.CommitPrepared(1u, diag).Code() == ErrorCode::InvalidState);

        // Atomic tick-boundary commit (v1 -> v2) at tick 2!
        CHECK("E2E-03", host.CommitPrepared(2u, diag).IsOk());
        snap = host.ReadHudState().Value();
        CHECK("E2E-03", snap.hudVersion == 2u && snap.peerVersion == 2u && snap.currentTick == 2u &&
                            snap.failedCommits == 3u && snap.preparedCount == 0u);
        CHECK("E2E-03", snap.lastPreservedFields == 6u && snap.lastAddedFields == 4u && snap.lastDroppedFields == 0u);
        CHECK("E2E-03", snap.score == 10 && snap.hp == 85 && snap.alive && snap.hasBonus && snap.bonus == 5 &&
                            snap.hasCombo && snap.combo == 2 && snap.peerScore == 10 && snap.peerHasBonus &&
                            snap.peerBonus == 5);
        CHECK("E2E-03", snap.activeSubId != 0u && snap.activeSubId != oldSubId && !host.IsCallbackActive(oldSubId) &&
                            host.IsCallbackActive(snap.activeSubId) && snap.revokedSubCount == 1u);
        const uint64_t v2SubId = snap.activeSubId;
        const uint64_t v2SchemaTag = host.ActiveSchemaAddressTag();

        // Push migrated v2 fields to live UI DataModel and relayout WITHOUT closing document!
        localeConsumer.SetHudState(snap, totalClicks);
        CHECK("E2E-03", localeConsumer.PushLocalizedTexts().IsOk());
        CHECK("E2E-03", ui.UpdateContext(ctx).IsOk());
        CHECK("E2E-03", RenderUiFrame(ui, ctx, g2d, 3u, "E2E-03"));

        // Verify UI focus + IME preedit survived mid-session hot-reload intact!
        verifyFocusAndIme("E2E-03", "shuru", kInitialCommitted, true);

        // Click #btn_click under v2 via PtrCall path -> score: 10 + 20 + 5 = 35, hp: 85 - 25 = 60, combo: 3!
        CHECK("E2E-03", ui.BeginStep(ctx, 3u).IsOk());
        CHECK("E2E-03", ui.ProcessPointerClick(ctx, btnClickRect.CenterX(), btnClickRect.CenterY(), 20u).Value());
        CHECK("E2E-03", ui.DrainActionEvents(ctx, Span<UiActionEvent>(evBuf, 4u)) == 1u);
        Result<int64_t> clickRes2 =
            host.DispatchActionViaReflection(static_cast<int64_t>(HudActionMode::Normal), evBuf[0].arg.intValue, true,
                                             diag);
        CHECK("E2E-03", clickRes2.IsOk() && clickRes2.Value() == 35);
        ++totalClicks;
        snap = host.ReadHudState().Value();
        CHECK("E2E-03", snap.score == 35 && snap.hp == 60 && snap.combo == 3 && snap.bonus == 5 &&
                            snap.peerScore == 10);
        localeConsumer.SetHudState(snap, totalClicks);
        CHECK("E2E-03", localeConsumer.PushLocalizedTexts().IsOk());
        CHECK("E2E-03", ui.UpdateContext(ctx).IsOk());
        CHECK("E2E-03", RenderUiFrame(ui, ctx, g2d, 4u, "E2E-03"));
        verifyFocusAndIme("E2E-03", "shuru", kInitialCommitted, true);
        {
            UiDomSnapshot dom3{};
            CHECK("E2E-03", ui.CaptureDomSnapshot(ctx, doc, alloc, dom3).IsOk());
            const UiDomNodeSnapshot* nTitle = dom3.FindById(StringView("hud_title"));
            const UiDomNodeSnapshot* nScore = dom3.FindById(StringView("hud_score"));
            const UiDomNodeSnapshot* nStatus = dom3.FindById(StringView("hud_status"));
            CHECK("E2E-03", nTitle != nullptr && nTitle->text.Equals(StringView("Nova HUD (2)")));
            CHECK("E2E-03", nScore != nullptr && nScore->text.Equals(StringView("Score: 35 (2 clicks)")));
            CHECK("E2E-03", nStatus != nullptr && nStatus->text.Equals(StringView("HP 60 | Bonus +5 | Combo x3")));
            MixText(nTitle != nullptr ? nTitle->text.View() : StringView());
            MixText(nScore != nullptr ? nScore->text.View() : StringView());
            MixText(nStatus != nullptr ? nStatus->text.View() : StringView());
        }
        printf("PASS E2E-03 reload=1->2 preserved=6 added=4 revoked=1 focus_preserved=1 ime_preserved=1 score=10->35\n");

        // ---- E2E-04: Mid-Session Faults (Syntax, Incompat Field, Script Panic, Bad RCSS, Locale Rollback) ----
        // 4a. Real daScript syntax error rejected with path + line number; v2 & focus intact!
        CHECK("E2E-04", host.PrepareClosure(scripts.v3Syntax.PathView(), scripts.v3Syntax.SourceView(),
                                            scripts.v2.PathView(), scripts.v2.SourceView(), diag)
                            .Code() == ErrorCode::CompileFailed);
        CHECK("E2E-04", diag.program == kHudProgramId && strstr(diag.detail, "hud_v3_syntax.das:") != nullptr &&
                            strstr(diag.detail, "hud_v3_syntax.das:0 ") == nullptr &&
                            host.ActiveSchemaAddressTag() == v2SchemaTag);
        verifyFocusAndIme("E2E-04", "shuru", kInitialCommitted, true);

        // 4b. Incompatible field type (Int64 -> Bool on field 7) rolls back entire closure!
        CHECK("E2E-04", host.PrepareClosure(scripts.v2.PathView(), scripts.v2.SourceView(),
                                            scripts.v5Incompat.PathView(), scripts.v5Incompat.SourceView(), diag)
                            .Code() == ErrorCode::IncompatibleContent);
        CHECK("E2E-04", diag.program == kPeerProgramId && diag.fieldId == kFieldScore &&
                            host.ActiveSchemaAddressTag() == v2SchemaTag && host.IsCallbackActive(v2SubId));
        verifyFocusAndIme("E2E-04", "shuru", kInitialCommitted, true);

        // 4c. Real UI click on #btn_panic triggers daScript panic() -> draft (+999) discarded, score stays 35!
        CHECK("E2E-04", ui.BeginStep(ctx, 4u).IsOk());
        CHECK("E2E-04", ui.ProcessPointerClick(ctx, btnPanicRect.CenterX(), btnPanicRect.CenterY(), 30u).Value());
        CHECK("E2E-04", ui.DrainActionEvents(ctx, Span<UiActionEvent>(evBuf, 4u)) == 1u &&
                            evBuf[0].actionId == kActionUiPanic && evBuf[0].arg.intValue == -1);
        Result<int64_t> panicRes = host.DispatchActionViaReflection(static_cast<int64_t>(HudActionMode::PanicProbe),
                                                                    evBuf[0].arg.intValue, false, diag);
        CHECK("E2E-04", panicRes.IsErr() && panicRes.Code() == ErrorCode::InvalidState &&
                            strstr(diag.detail, "discard ui click draft") != nullptr);
        CHECK("E2E-04", host.ReadHudState().Value().score == 35);
        // Next normal click after context restart recovers cleanly: 35 -> 60, hp: 60 -> 35, combo: 4!
        CHECK("E2E-04", ui.BeginStep(ctx, 5u).IsOk());
        CHECK("E2E-04", ui.ProcessPointerClick(ctx, btnClickRect.CenterX(), btnClickRect.CenterY(), 31u).Value());
        CHECK("E2E-04", ui.DrainActionEvents(ctx, Span<UiActionEvent>(evBuf, 4u)) == 1u);
        Result<int64_t> recoverRes = host.DispatchActionViaReflection(static_cast<int64_t>(HudActionMode::Normal),
                                                                      evBuf[0].arg.intValue, false, diag);
        CHECK("E2E-04", recoverRes.IsOk() && recoverRes.Value() == 60);
        ++totalClicks;
        snap = host.ReadHudState().Value();
        CHECK("E2E-04", snap.score == 60 && snap.hp == 35 && snap.combo == 4);
        verifyFocusAndIme("E2E-04", "shuru", kInitialCommitted, true);

        // 4d. Malformed theme RCSS rejected preserving IME preedit; commit IME then swap to dark.rcss!
        CHECK("E2E-04", ui.ApplyThemeStylesheet(ctx, doc, StringView("body { color "), true).Code() ==
                            ErrorCode::CompileFailed);
        verifyFocusAndIme("E2E-04", "shuru", kInitialCommitted, true);
        CHECK("E2E-04", ui.ImeCommitComposition(ctx, StringView("\xE4\xB8\x80\xE5\x8F\xB7")).IsOk()); // "一号"
        const char* kFullCommitted = "\xE7\x8E\xA9\xE5\xAE\xB6\xE4\xB8\x80\xE5\x8F\xB7"; // "玩家一号"
        verifyFocusAndIme("E2E-04", "", kFullCommitted, false);
        CHECK("E2E-04", ui.ApplyThemeStylesheet(ctx, doc, StringView("dark.rcss"), false).IsOk());
        CHECK("E2E-04", ui.UpdateContext(ctx).IsOk());
        verifyFocusAndIme("E2E-04", "", kFullCommitted, false);

        // 4e. Transactional locale switch: rollback preserves pointer gate + DOM; commit updates CJK/RTL + cancels stale press!
        localeConsumer.SetHudState(snap, totalClicks);
        const uint64_t pressGen = i18n.InteractionGeneration();
        CHECK("E2E-04", i18n.PointerGate().PointerDown(1u, pressGen, StringView("btn_click")).IsOk());
        localeConsumer.SetFailNextPrepare(true);
        CHECK("E2E-04", i18n.SetActiveLocale(StringView("ja-JP")).Code() == ErrorCode::IOError);
        CHECK("E2E-04", i18n.RollbackCount() == 1u && i18n.ActiveLocale().Tag() == StringView("en-US"));
        CHECK("E2E-04", i18n.PointerGate().CaptureActive());

        // Switch en-US -> zh-Hans-CN -> ja-JP -> ar-SA verifying fallback key, DOM update, and preserved focus!
        CHECK("E2E-04", i18n.SetActiveLocale(StringView("zh-Hans-CN")).IsOk());
        CHECK("E2E-04",
              i18n.PointerGate().PointerUp(1u, pressGen, StringView("btn_click")) ==
                  PointerReleaseResult::RejectedCanceled);
        CHECK("E2E-04", i18n.Get(StringView("hud.fallback_only")) == StringView("EN Fallback Tag"));
        CHECK("E2E-04", ui.UpdateContext(ctx).IsOk());
        CHECK("E2E-04", RenderUiFrame(ui, ctx, g2d, 5u, "E2E-04"));
        verifyFocusAndIme("E2E-04", "", kFullCommitted, false);
        {
            UiDomSnapshot domZh{};
            CHECK("E2E-04", ui.CaptureDomSnapshot(ctx, doc, alloc, domZh).IsOk());
            const UiDomNodeSnapshot* nTitle = domZh.FindById(StringView("hud_title"));
            const UiDomNodeSnapshot* nScore = domZh.FindById(StringView("hud_score"));
            CHECK("E2E-04", nTitle != nullptr && nTitle->text.Equals(StringView("\xE6\x98\x9F\xE7\x95\x8C\xE9\x9D\xA2\xE6\x9D\xBF v2")));
            CHECK("E2E-04", nScore != nullptr && nScore->text.Equals(StringView("\xE5\xBE\x97\xE5\x88\x86: 60 (3 \xE6\xAC\xA1\xE7\x82\xB9\xE5\x87\xBB)")));
            MixText(nTitle != nullptr ? nTitle->text.View() : StringView());
            MixText(nScore != nullptr ? nScore->text.View() : StringView());
        }

        CHECK("E2E-04", i18n.SetActiveLocale(StringView("ja-JP")).IsOk());
        CHECK("E2E-04", ui.UpdateContext(ctx).IsOk());
        CHECK("E2E-04", RenderUiFrame(ui, ctx, g2d, 6u, "E2E-04"));
        verifyFocusAndIme("E2E-04", "", kFullCommitted, false);

        CHECK("E2E-04", i18n.SetActiveLocale(StringView("ar-SA")).IsOk());
        CHECK("E2E-04", i18n.ActiveLocale().isRtl);
        CHECK("E2E-04", ui.UpdateContext(ctx).IsOk());
        CHECK("E2E-04", RenderUiFrame(ui, ctx, g2d, 7u, "E2E-04"));
        verifyFocusAndIme("E2E-04", "", kFullCommitted, false);

        // Save preferences, verify tampered checksum falls back, restore valid ar-SA!
        Result<String> savedPref = i18n.SaveLocalePreferences();
        CHECK("E2E-04", savedPref.IsOk());
        Result<LocaleRestoreReport> badRestore =
            i18n.RestoreLocalePreferences(StringView("version=1\nui=ar-SA\nvoice=ar-SA\nregion=ar-SA\nchecksum=00000000\n"),
                                          StringView("en-US"));
        CHECK("E2E-04", badRestore.IsOk() && badRestore.Value().fallbackUsed &&
                            i18n.ActiveLocale().Tag() == StringView("en-US"));
        Result<LocaleRestoreReport> okRestore =
            i18n.RestoreLocalePreferences(savedPref.Value().View(), StringView("en-US"));
        CHECK("E2E-04", okRestore.IsOk() && okRestore.Value().restored &&
                            i18n.ActiveLocale().Tag() == StringView("ar-SA"));
        CHECK("E2E-04", i18n.SetActiveLocale(StringView("en-US")).IsOk());
        CHECK("E2E-04", ui.UpdateContext(ctx).IsOk());
        verifyFocusAndIme("E2E-04", "", kFullCommitted, false);
        printf("PASS E2E-04 syntax_rej=1 incompat_rej=1 panic_rollback=1 locale_rollback=1 pref_restore=1 focus_preserved=1\n");

        // ---- E2E-05: Second Hot-Reload (v2 -> v6_heal), data-if alive transition, HiDPI 2x, Stale Handles & Deferred GPU ----
        // Drive HP from 35 -> 0 using Boost mode (delta=1 -> scriptArg=2 -> -50 HP -> 0, alive=false)!
        Result<int64_t> boostClick = host.DispatchActionViaReflection(static_cast<int64_t>(HudActionMode::Boost), 1,
                                                                      false, diag);
        CHECK("E2E-05", boostClick.IsOk() && boostClick.Value() == 105);
        ++totalClicks;
        snap = host.ReadHudState().Value();
        CHECK("E2E-05", snap.score == 105 && snap.hp == 0 && !snap.alive);
        localeConsumer.SetHudState(snap, totalClicks);
        CHECK("E2E-05", localeConsumer.PushLocalizedTexts().IsOk());
        CHECK("E2E-05", ui.UpdateContext(ctx).IsOk());
        {
            UiDomSnapshot domDead{};
            CHECK("E2E-05", ui.CaptureDomSnapshot(ctx, doc, alloc, domDead).IsOk());
            const UiDomNodeSnapshot* nOver = domDead.FindById(StringView("game_over"));
            CHECK("E2E-05", nOver != nullptr && nOver->visible && nOver->text.Equals(StringView("GAME OVER")));
        }

        // Second mid-session hot-reload (v2 -> v6_heal) while game_over is visible & #note_input is focused!
        CHECK("E2E-05", host.PrepareClosure(scripts.v6Heal.PathView(), scripts.v6Heal.SourceView(),
                                            scripts.v6Heal.PathView(), scripts.v6Heal.SourceView(), diag)
                            .IsOk());
        CHECK("E2E-05", host.CommitPrepared(3u, diag).IsOk());
        snap = host.ReadHudState().Value();
        CHECK("E2E-05", snap.hudVersion == 3u && snap.peerVersion == 3u && snap.score == 105 && snap.hp == 0 &&
                            !snap.alive && snap.hasBonus && snap.bonus == 5 && snap.hasCombo && snap.combo == 5 &&
                            snap.hasShield && snap.shield && !host.IsCallbackActive(v2SubId) &&
                            snap.revokedSubCount == 2u);
        verifyFocusAndIme("E2E-05", "", kFullCommitted, false);

        // Trigger click under v6_heal -> revives HP 0 -> 25, alive=true, score 105 -> 135!
        Result<int64_t> healClick =
            host.DispatchActionViaReflection(static_cast<int64_t>(HudActionMode::Normal), 1, false, diag);
        CHECK("E2E-05", healClick.IsOk() && healClick.Value() == 135);
        ++totalClicks;
        snap = host.ReadHudState().Value();
        CHECK("E2E-05", snap.score == 135 && snap.hp == 25 && snap.alive && snap.hasShield && snap.shield);
        localeConsumer.SetHudState(snap, totalClicks);
        CHECK("E2E-05", localeConsumer.PushLocalizedTexts().IsOk());
        CHECK("E2E-05", ui.ResizeContext(ctx, 960, 540, 2.0f).IsOk());
        CHECK("E2E-05", ui.UpdateContext(ctx).IsOk());
        CHECK("E2E-05", RenderUiFrame(ui, ctx, g2d, 10u, "E2E-05"));
        verifyFocusAndIme("E2E-05", "", kFullCommitted, false);
        {
            UiDomSnapshot domRevived{};
            CHECK("E2E-05", ui.CaptureDomSnapshot(ctx, doc, alloc, domRevived).IsOk());
            const UiDomNodeSnapshot* nOver = domRevived.FindById(StringView("game_over"));
            const UiDomNodeSnapshot* nScore = domRevived.FindById(StringView("hud_score"));
            CHECK("E2E-05", nOver == nullptr || !nOver->visible);
            CHECK("E2E-05", nScore != nullptr && nScore->text.Equals(StringView("Score: 135 (5 clicks)")));
            MixText(nScore != nullptr ? nScore->text.View() : StringView());
        }

        // Submit real in-flight command buffer on NullDevice, close document -> stale handle rejected + deferred GPU reclaimed!
        rhi::SubmissionToken inFlightTok{};
        {
            rhi::CommandEncoder enc;
            CHECK("E2E-05", enc.Initialize(*device, alloc).IsOk());
            Result<rhi::CommandBuffer> cbRes = enc.Finish();
            CHECK("E2E-05", cbRes.IsOk());
            Result<rhi::SubmissionToken> subRes = device->Submit(cbRes.Value());
            CHECK("E2E-05", subRes.IsOk());
            inFlightTok = subRes.Value();
            CHECK("E2E-05", !device->IsComplete(inFlightTok));
            ui.NotifyFrameSubmitted(inFlightTok);
        }
        CHECK("E2E-05", ui.CloseDocument(ctx, doc).IsOk());
        CHECK("E2E-05", ui.UpdateContext(ctx).IsOk());
        CHECK("E2E-05", ui.SetElementText(noteHandle, StringView("stale")).Code() == ErrorCode::StaleLease);
        CHECK("E2E-05", ui.GetRenderStats().deferredPendingGeometries > 0u);
        device->CompleteSubmissionsUpTo(inFlightTok.value);
        CHECK("E2E-05", device->IsComplete(inFlightTok));
        const size_t reclaimed = ui.CollectDeferredDeletions(inFlightTok);
        CHECK("E2E-05", reclaimed > 0u && ui.GetRenderStats().deferredPendingGeometries == 0u);
        MixU64(static_cast<uint64_t>(snap.score));
        MixU64(static_cast<uint64_t>(snap.hp));
        printf("PASS E2E-05 reload=2->3 alive=0->1 score=135 shield=1 hidpi=2x stale_rej=1 deferred_reclaimed=%llu\n",
               static_cast<unsigned long long>(reclaimed));

        i18n.DetachConsumer(1u);
        CHECK("E2E-05", ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
        host.Shutdown();
    }

    g_leaks += heap.ActiveCount() + heap.ActiveBytes() + heap.InvalidDeallocationCount() +
               heap.CrossContextDeallocationCount();
    CHECK("E2E-05", heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u &&
                        heap.CrossContextDeallocationCount() == 0u);
}

void RunEnduranceStressE2E(const DasFixtureSet& scripts) noexcept {
    HeapAllocator heap{};
    const AllocatorContext alloc = MakeAllocatorContext(heap);
    uint64_t finalScore = 0u;
    uint64_t finalVersion = 0u;
    uint32_t localeSwitches = 0u;

    {
        rhi::DeviceDesc devDesc{};
        devDesc.backend = rhi::BackendType::Null;
        Result<Unique<rhi::NullDevice>> devRes = rhi::NullDevice::Create(alloc, devDesc);
        CHECK("E2E-06", devRes.IsOk());
        Unique<rhi::NullDevice> device = static_cast<Unique<rhi::NullDevice>&&>(devRes.Value());

        render::Graphics2D g2d;
        CHECK("E2E-06", g2d.Initialize(alloc, 256u, 1024u, 2048u).IsOk());

        ScriptReflectHost host;
        ReloadDiagSnapshot diag{};
        CHECK("E2E-06", host.Initialize(alloc, scripts.v1.PathView(), scripts.v1.SourceView(), diag).IsOk());

        nova::ui::test::SyntheticRunHost runHost;
        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.rasterizer = &runHost;
        uiCfg.allocator = alloc;
        uiCfg.device = device.Get();
        uiCfg.graphics2D = &g2d;
        CHECK("E2E-06", ui.Initialize(uiCfg).IsOk());
        CHECK("E2E-06", ui.SetMemoryFile(StringView("light.rcss"), StringView(kLightRcss)).IsOk());

        const UiContextHandle ctx = ui.CreateContext(StringView("stress_ctx"), 1024, 600, 1.0f).Value();
        CHECK("E2E-06", RegisterHudDataModel(ui, ctx, "E2E-06"));

        LocalizationServer i18n(alloc);
        CHECK("E2E-06", SetupLocalization(i18n, "E2E-06"));
        UiLocaleConsumer consumer(i18n, ui, ctx);
        CHECK("E2E-06", i18n.AttachConsumer(99u, &consumer).IsOk());

        HudScriptSnapshot snap = host.ReadHudState().Value();
        int64_t clickCount = 0;
        consumer.SetHudState(snap, clickCount);
        CHECK("E2E-06", i18n.SetActiveLocale(StringView("en-US")).IsOk());

        const UiDocumentHandle doc =
            ui.LoadDocumentFromMemory(ctx, StringView(kHudRml), StringView("stress_hud.rml")).Value();
        CHECK("E2E-06", ui.UpdateContext(ctx).IsOk());

        const UiElementHandle noteEl = ui.FindElementById(ctx, doc, StringView("note_input")).Value();
        CHECK("E2E-06", ui.FocusElement(noteEl).IsOk());
        CHECK("E2E-06", ui.ImeSetComposition(ctx, StringView("endure")).IsOk());

        UiRectI clickRect{};
        {
            UiDomSnapshot initDom{};
            CHECK("E2E-06", ui.CaptureDomSnapshot(ctx, doc, alloc, initDom).IsOk());
            const UiDomNodeSnapshot* b = initDom.FindById(StringView("btn_click"));
            CHECK("E2E-06", b != nullptr && b->clickable);
            if (b != nullptr) {
                clickRect = b->hitRect;
            }
        }

        const char* kLocales[4] = {"en-US", "zh-Hans-CN", "ja-JP", "ar-SA"};
        int64_t prevScore = 0;
        for (uint32_t round = 1u; round <= 12u; ++round) {
            const DasScriptFile& targetScript =
                (round % 3u == 1u) ? scripts.v2 : ((round % 3u == 2u) ? scripts.v6Heal : scripts.v1);
            CHECK("E2E-06", host.PrepareClosure(targetScript.PathView(), targetScript.SourceView(),
                                                targetScript.PathView(), targetScript.SourceView(), diag)
                                .IsOk());
            const uint64_t commitTick = static_cast<uint64_t>(round);
            CHECK("E2E-06", host.CommitPrepared(commitTick, diag).IsOk());

            CHECK("E2E-06", ui.BeginStep(ctx, commitTick + 1u).IsOk());
            CHECK("E2E-06", ui.ProcessPointerClick(ctx, clickRect.CenterX(), clickRect.CenterY(), 100u + round).Value());
            UiActionEvent evs[2]{};
            CHECK("E2E-06", ui.DrainActionEvents(ctx, Span<UiActionEvent>(evs, 2u)) == 1u);
            Result<int64_t> res = host.DispatchActionViaReflection(static_cast<int64_t>(HudActionMode::Normal),
                                                                   evs[0].arg.intValue, (round % 2u) == 0u, diag);
            CHECK("E2E-06", res.IsOk() && res.Value() > prevScore);
            prevScore = res.Value();
            ++clickCount;

            snap = host.ReadHudState().Value();
            CHECK("E2E-06", snap.hudVersion == static_cast<uint64_t>(round) + 1u && snap.score == prevScore);
            consumer.SetHudState(snap, clickCount);
            CHECK("E2E-06", i18n.SetActiveLocale(StringView(kLocales[round % 4u])).IsOk());
            ++localeSwitches;
            CHECK("E2E-06", ui.UpdateContext(ctx).IsOk());
            CHECK("E2E-06", RenderUiFrame(ui, ctx, g2d, 100u + round, "E2E-06"));

            // Every single round preserves focus and IME composition!
            const UiImeState ime = ui.GetImeState(ctx);
            CHECK("E2E-06", ime.focusedElementId.Equals(StringView("note_input")) && ime.composing &&
                                ime.preeditText.Equals(StringView("endure")));

            rhi::SubmissionToken tok{};
            tok.value = 100u + round;
            (void)ui.CollectDeferredDeletions(tok);
            MixU64(static_cast<uint64_t>(snap.score));
            MixU64(snap.hudVersion);
        }

        finalScore = static_cast<uint64_t>(prevScore);
        finalVersion = snap.hudVersion;
        i18n.DetachConsumer(99u);
        CHECK("E2E-06", ui.CloseDocument(ctx, doc).IsOk());
        CHECK("E2E-06", runHost.runs > 0u && ui.GetAtlas()->Stats().hostRasterizeFailureCount == 0u);

        // A scalar-only host must reject a new shaped line. No stale hit or
        // draw command may escape into the next frame.
        ui.SetRasterizer(&runHost.scalar);
        const auto failedBefore = ui.GetAtlas()->Stats().hostRasterizeFailureCount;
        const char* unsupported =
            "<rml><head><style>body{font-family:NovaCJK;font-size:20px;}</style></head>"
            "<body data-model='hud'><button data-event-click='ui_click(1)'>سعر 456</button></body></rml>";
        const auto blocked = ui.LoadDocumentFromMemory(ctx, unsupported, "unsupported_run.rml");
        CHECK("E2E-06", blocked.IsOk());
        ui.BeginFrame();
        g2d.BeginFrame();
        CHECK("E2E-06", ui.UpdateContext(ctx).IsOk());
        CHECK("E2E-06", ui.GetAtlas()->Stats().hostRasterizeFailureCount > failedBefore);
        CHECK("E2E-06", ui.RenderContext(ctx, &g2d).IsErr());
        CHECK("E2E-06", !ui.IsInputEnabled(ctx) && g2d.Items().IsEmpty());
        CHECK("E2E-06", ui.ProcessPointerClick(ctx, 5, 5).IsErr() && ui.PendingActionEvents(ctx).IsEmpty());
        if (blocked.IsOk()) CHECK("E2E-06", ui.CloseDocument(ctx, blocked.Value()).IsOk());
        rhi::SubmissionToken finalTok{};
        finalTok.value = 1000u;
        (void)ui.CollectDeferredDeletions(finalTok);
        CHECK("E2E-06", ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
        host.Shutdown();
    }

    g_leaks += heap.ActiveCount() + heap.ActiveBytes() + heap.InvalidDeallocationCount() +
               heap.CrossContextDeallocationCount();
    const bool clean = heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u &&
                       heap.InvalidDeallocationCount() == 0u && heap.CrossContextDeallocationCount() == 0u;
    CHECK("E2E-06", clean);
    printf("PASS E2E-06 rounds=12 final_version=%llu final_score=%llu locale_switches=%u active=%llu bytes=%llu\n",
           static_cast<unsigned long long>(finalVersion), static_cast<unsigned long long>(finalScore), localeSwitches,
           static_cast<unsigned long long>(heap.ActiveCount()), static_cast<unsigned long long>(heap.ActiveBytes()));
}

} // namespace

int main() {
    DasFixtureSet scripts{};
    CHECK("INIT", scripts.LoadAll());
    if (g_failures == 0u) {
        RunMainLifecycleE2E(scripts);
        RunEnduranceStressE2E(scripts);
    }
    const bool clean = (g_failures == 0u && g_leaks == 0u);
    printf("NOVA_E2E_SCRIPT_UI checks=%u failures=%u leaks=%llu clean=%d overall_hash=%016llx\n", g_checks, g_failures,
           static_cast<unsigned long long>(g_leaks), clean ? 1 : 0, static_cast<unsigned long long>(g_digest));
    return clean ? 0 : 1;
}
