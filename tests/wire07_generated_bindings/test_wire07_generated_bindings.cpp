#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "backends/null/null_device.hpp"
#include "das_bindings.hpp"
#include "engine_c_api.h"
#include "renderer2d.hpp"
#include "ui.hpp"
#include "wire07_binding_host.hpp"

namespace {

using namespace nova;
using namespace nova::ui;
using namespace nova::wire07;
namespace gen = ::nova::generated::das_bindings;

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

void MixI64(int64_t v) noexcept { MixU64(static_cast<uint64_t>(v)); }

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
    uint32_t length = 0u;

    bool Load(const char* name) noexcept {
        char relative[128]{};
        snprintf(relative, sizeof(relative), "scripts/%s.das", name);
        FILE* f = fopen(relative, "rb");
        if (f == nullptr) {
            return false;
        }
        const size_t n = fread(source, 1u, sizeof(source) - 1u, f);
        const bool ok = n > 0u && n < (sizeof(source) - 1u) && feof(f) && !ferror(f) && memchr(source, 0, n) == nullptr;
        fclose(f);
        if (!ok) {
            source[0] = '\0';
            length = 0u;
            return false;
        }
        source[n] = '\0';
        length = static_cast<uint32_t>(n);
        return true;
    }

    [[nodiscard]] StringView View() const noexcept { return StringView(source, length); }
};

// Chinese HUD stylesheet and RML bound directly to generated PlayerHudState field names.
static const char* kHudRcss =
    "body { font-family: NovaCJK; font-size: 20px; width: 100%; height: 100%; background-color: #0f172a; color: #f8fafc; }\n"
    "#hud_panel { display: block; position: absolute; left: 24px; top: 24px; width: 620px; height: 420px; padding: 14px; background-color: #1e293b; }\n"
    "#hud_title { display: block; width: 580px; height: 32px; }\n"
    "#hud_score { display: block; width: 580px; height: 32px; margin-top: 6px; }\n"
    "#hud_hp { display: block; width: 580px; height: 32px; margin-top: 6px; }\n"
    "#hud_combo { display: block; width: 580px; height: 32px; margin-top: 6px; }\n"
    "#hud_bonus { display: block; width: 580px; height: 32px; margin-top: 6px; }\n"
    "#shield_badge { display: block; width: 260px; height: 30px; margin-top: 8px; background-color: #0284c7; color: #ffffff; }\n"
    "#dead_banner { display: block; width: 260px; height: 32px; margin-top: 8px; background-color: #dc2626; color: #ffffff; }\n"
    "#btn_action { display: block; position: absolute; left: 32px; top: 320px; width: 240px; height: 48px; background-color: #2563eb; color: #ffffff; }\n";

// UTF-8 Chinese HUD labels bound to exact field names from generated das_bindings.hpp:
// score, hp, combo, bonus, alive, shield, and method ApplyAction.
static const char* kHudRml =
    "<rml><head><link type=\"text/rcss\" href=\"wire07.rcss\"/></head>"
    "<body data-model=\"hud\">"
    "<div id=\"hud_panel\">"
    "  <div id=\"hud_title\">\xE7\xBB\x9F\xE4\xB8\x80\xE7\x94\x9F\xE6\x88\x90\xE7\xBB\x91\xE5\xAE\x9A\xE9\x9D\xA2\xE6\x9D\xBF</div>"
    "  <div id=\"hud_score\">\xE5\xBE\x97\xE5\x88\x86\xEF\xBC\x9A{{ score }}</div>"
    "  <div id=\"hud_hp\">\xE7\x94\x9F\xE5\x91\xBD\xEF\xBC\x9A{{ hp }}</div>"
    "  <div id=\"hud_combo\">\xE8\xBF\x9E\xE5\x87\xBB\xEF\xBC\x9Ax{{ combo }}</div>"
    "  <div id=\"hud_bonus\">\xE5\x8A\xA0\xE6\x88\x90\xEF\xBC\x9A+{{ bonus }}</div>"
    "  <div id=\"shield_badge\" data-if=\"shield\">\xE6\x8A\xA4\xE7\x9B\xBE\xE5\xB7\xB2\xE6\xBF\x80\xE6\xB4\xBB</div>"
    "  <div id=\"dead_banner\" data-if=\"!alive\">\xE8\xA7\x92\xE8\x89\xB2\xE5\xB7\xB2\xE9\x98\xB5\xE4\xBA\xA1</div>"
    "  <button id=\"btn_action\" data-event-click=\"ApplyAction(1)\">\xE6\x89\xA7\xE8\xA1\x8C\xE8\x84\x9A\xE6\x9C\xAC\xE5\x8A\xA8\xE4\xBD\x9C</button>"
    "</div>"
    "</body></rml>";

inline constexpr uint32_t kActionApplyId = 7001u;

// Register EVERY UiSystem DataModel field and action callback strictly by iterating
// the generated table nova::generated::das_bindings::kTypes[0] (single source of truth).
bool RegisterUiModelFromGeneratedTable(UiSystem& ui, UiContextHandle ctx, const Wire07BindingHost& host,
                                       const char* suite) noexcept {
    const uint32_t failBefore = g_failures;
    CHECK(suite, gen::kTypeCount == 1u);
    const gen::TypeBinding& gType = gen::kTypes[0];
    CHECK(suite, ui.CreateDataModel(ctx, StringView("hud")).IsOk());

    for (uint32_t i = 0u; i < gType.property_count; ++i) {
        const gen::PropertyBinding& prop = gType.properties[i];
        const StringView fieldName(prop.name);
        const StringView typeName(prop.type_name);
        if (typeName == StringView("Int64")) {
            const Result<int64_t> initVal = host.ReadInt64ByFieldId(prop.stable_field_id);
            CHECK(suite, initVal.IsOk());
            CHECK(suite, ui.RegisterFieldInt32(ctx, StringView("hud"), fieldName,
                                               static_cast<int32_t>(initVal.IsOk() ? initVal.Value() : 0))
                             .IsOk());
        } else if (typeName == StringView("Bool")) {
            const Result<bool> initVal = host.ReadBoolByFieldId(prop.stable_field_id);
            CHECK(suite, initVal.IsOk());
            CHECK(suite, ui.RegisterFieldBool(ctx, StringView("hud"), fieldName,
                                              initVal.IsOk() ? initVal.Value() : false)
                             .IsOk());
        } else {
            CHECK(suite, false);
        }
    }

    // Bind action callbacks from the generated method table.
    bool boundApply = false;
    for (uint32_t i = 0u; i < gType.method_count; ++i) {
        const gen::MethodBinding* method = gType.methods[i];
        CHECK(suite, method != nullptr);
        if (method != nullptr && StringView(method->name) == StringView("ApplyAction")) {
            CHECK(suite, ui.BindActionCallback(ctx, StringView("hud"), StringView(method->name), kActionApplyId).IsOk());
            boundApply = true;
        }
    }
    CHECK(suite, boundApply);
    return g_failures == failBefore;
}

// Synchronize EVERY field from the live script/ClassDB state into RmlUi DataModel strictly
// via the generated table nova::generated::das_bindings::kTypes[0].properties.
bool SyncUiModelFromGeneratedTable(UiSystem& ui, UiContextHandle ctx, const Wire07BindingHost& host,
                                   const char* suite) noexcept {
    const uint32_t failBefore = g_failures;
    const gen::TypeBinding& gType = gen::kTypes[0];
    for (uint32_t i = 0u; i < gType.property_count; ++i) {
        const gen::PropertyBinding& prop = gType.properties[i];
        const StringView fieldName(prop.name);
        const StringView typeName(prop.type_name);
        if (typeName == StringView("Int64")) {
            const Result<int64_t> val = host.ReadInt64ByFieldId(prop.stable_field_id);
            CHECK(suite, val.IsOk());
            if (val.IsOk()) {
                CHECK(suite, ui.SetFieldInt32(ctx, StringView("hud"), fieldName, static_cast<int32_t>(val.Value())).IsOk());
                MixU64(prop.stable_field_id);
                MixI64(val.Value());
            }
        } else if (typeName == StringView("Bool")) {
            const Result<bool> val = host.ReadBoolByFieldId(prop.stable_field_id);
            CHECK(suite, val.IsOk());
            if (val.IsOk()) {
                CHECK(suite, ui.SetFieldBool(ctx, StringView("hud"), fieldName, val.Value()).IsOk());
                MixU64(prop.stable_field_id);
                MixU64(val.Value() ? 1u : 0u);
            }
        } else {
            CHECK(suite, false);
        }
    }
    return g_failures == failBefore;
}

bool RenderAndSubmitFrame(UiSystem& ui, UiContextHandle ctx, render::Graphics2D& g2d, uint64_t tokenValue,
                          const char* suite) noexcept {
    g2d.BeginFrame();
    CHECK(suite, ui.RenderContext(ctx, &g2d).IsOk());
    CHECK(suite, g2d.ClipStackDepth() == 0u);
    rhi::SubmissionToken tok{};
    tok.value = tokenValue;
    ui.NotifyFrameSubmitted(tok);
    return true;
}

void VerifyDomSnapshot(UiSystem& ui, UiContextHandle ctx, UiDocumentHandle doc, AllocatorContext alloc,
                       const char* suite, const char* expScoreUtf8, const char* expHpUtf8, const char* expComboUtf8,
                       const char* expBonusUtf8, bool expShieldVisible, bool expDeadVisible,
                       UiRectI* outBtnRect = nullptr) noexcept {
    UiDomSnapshot dom{};
    CHECK(suite, ui.CaptureDomSnapshot(ctx, doc, alloc, dom).IsOk());
    const UiDomNodeSnapshot* nTitle = dom.FindById(StringView("hud_title"));
    const UiDomNodeSnapshot* nScore = dom.FindById(StringView("hud_score"));
    const UiDomNodeSnapshot* nHp = dom.FindById(StringView("hud_hp"));
    const UiDomNodeSnapshot* nCombo = dom.FindById(StringView("hud_combo"));
    const UiDomNodeSnapshot* nBonus = dom.FindById(StringView("hud_bonus"));
    const UiDomNodeSnapshot* nShield = dom.FindById(StringView("shield_badge"));
    const UiDomNodeSnapshot* nDead = dom.FindById(StringView("dead_banner"));
    const UiDomNodeSnapshot* nBtn = dom.FindById(StringView("btn_action"));

    CHECK(suite, nTitle != nullptr && nTitle->visible &&
                     nTitle->text.Equals(StringView("\xE7\xBB\x9F\xE4\xB8\x80\xE7\x94\x9F\xE6\x88\x90\xE7\xBB\x91\xE5\xAE\x9A\xE9\x9D\xA2\xE6\x9D\xBF")));
    CHECK(suite, nScore != nullptr && nScore->visible && nScore->text.Equals(StringView(expScoreUtf8)));
    CHECK(suite, nHp != nullptr && nHp->visible && nHp->text.Equals(StringView(expHpUtf8)));
    CHECK(suite, nCombo != nullptr && nCombo->visible && nCombo->text.Equals(StringView(expComboUtf8)));
    CHECK(suite, nBonus != nullptr && nBonus->visible && nBonus->text.Equals(StringView(expBonusUtf8)));

    const bool shieldVisible = (nShield != nullptr && nShield->visible);
    const bool deadVisible = (nDead != nullptr && nDead->visible);
    CHECK(suite, shieldVisible == expShieldVisible);
    CHECK(suite, deadVisible == expDeadVisible);
    if (expShieldVisible && nShield != nullptr) {
        CHECK(suite, nShield->text.Equals(StringView("\xE6\x8A\xA4\xE7\x9B\xBE\xE5\xB7\xB2\xE6\xBF\x80\xE6\xB4\xBB")));
    }
    if (expDeadVisible && nDead != nullptr) {
        CHECK(suite, nDead->text.Equals(StringView("\xE8\xA7\x92\xE8\x89\xB2\xE5\xB7\xB2\xE9\x98\xB5\xE4\xBA\xA1")));
    }
    CHECK(suite, nBtn != nullptr && nBtn->visible && nBtn->clickable && !nBtn->hitRect.IsEmpty());
    if (outBtnRect != nullptr && nBtn != nullptr) {
        *outBtnRect = nBtn->hitRect;
    }

    MixText(nTitle != nullptr ? nTitle->text.View() : StringView());
    MixText(nScore != nullptr ? nScore->text.View() : StringView());
    MixText(nHp != nullptr ? nHp->text.View() : StringView());
    MixText(nCombo != nullptr ? nCombo->text.View() : StringView());
    MixText(nBonus != nullptr ? nBonus->text.View() : StringView());
    MixU64(shieldVisible ? 1u : 0u);
    MixU64(deadVisible ? 1u : 0u);
}

void RunWire07MainSuite(const DasScriptFile& hudLogic, const DasScriptFile& droppedHp) noexcept {
    HeapAllocator heap{};
    const AllocatorContext alloc = MakeAllocatorContext(heap);

    {
        rhi::DeviceDesc devDesc{};
        devDesc.backend = rhi::BackendType::Null;
        Result<Unique<rhi::NullDevice>> devRes = rhi::NullDevice::Create(alloc, devDesc);
        CHECK("WIRE07-01", devRes.IsOk());
        Unique<rhi::NullDevice> device = static_cast<Unique<rhi::NullDevice>&&>(devRes.Value());

        render::Graphics2D g2d;
        CHECK("WIRE07-01", g2d.Initialize(alloc, 256u, 1024u, 2048u).IsOk());

        // ---- WIRE07-01: Single Source of Truth Generated Table -> daScript + RmlUi 6.1 DataModel ----
        Wire07BindingHost host;
        Wire07Diag diag{};
        CHECK("WIRE07-01", host.Initialize(alloc, hudLogic.View(), diag).IsOk());

        const Wire07TableAudit audit = host.GetTableAudit();
        CHECK("WIRE07-01", audit.generatedTypeCount == 1u && audit.generatedPropertyCount == 6u &&
                               audit.generatedMethodCount == 2u && audit.generatedEnumCount == 1u &&
                               audit.prologueBytes > 200u && audit.schemaBytes > 500u && audit.schemaHash != 0u &&
                               audit.allPropertiesMatchedClassDb && audit.allMethodsMatchedClassDb &&
                               audit.allEnumsMatchedClassDb);
        CHECK("WIRE07-01", gen::PlayerHudStateFieldIds::kScore == UINT64_C(1001) &&
                               gen::PlayerHudStateFieldIds::kHp == UINT64_C(1002) &&
                               gen::PlayerHudStateFieldIds::kCombo == UINT64_C(1003) &&
                               gen::PlayerHudStateFieldIds::kAlive == UINT64_C(1004) &&
                               gen::PlayerHudStateFieldIds::kShield == UINT64_C(1005) &&
                               gen::PlayerHudStateFieldIds::kBonus == UINT64_C(4294967303));
        CHECK("WIRE07-01", gen::kApiSchemaSha256 != nullptr && strlen(gen::kApiSchemaSha256) == 64u &&
                               StringView(gen::kApiSchemaSha256) == StringView(NOVA_GEN_API_SCHEMA_SHA256));
        CHECK("WIRE07-01", gen::kTypes[0].tombstone_count == 1u &&
                               gen::kTypes[0].tombstone_field_ids != nullptr &&
                               gen::kTypes[0].tombstone_field_ids[0] == UINT64_C(1099));
        CHECK("WIRE07-01", gen::kTypes[0].properties[0].stable_field_id == UINT64_C(1001) &&
                               gen::kTypes[0].properties[0].exact_type_guid == UINT64_C(0x4E5657303700E032));
        MixU64(audit.schemaHash);
        MixU64(audit.schemaBytes);
        MixU64(audit.prologueBytes);

        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.allocator = alloc;
        uiCfg.device = device.Get();
        uiCfg.graphics2D = &g2d;
        CHECK("WIRE07-01", ui.Initialize(uiCfg).IsOk());
        CHECK("WIRE07-01", ui.SetMemoryFile(StringView("wire07.rcss"), StringView(kHudRcss)).IsOk());

        Result<UiContextHandle> ctxRes = ui.CreateContext(StringView("wire07_hud"), 1280, 720, 1.0f);
        CHECK("WIRE07-01", ctxRes.IsOk());
        const UiContextHandle ctx = ctxRes.Value();

        CHECK("WIRE07-01", RegisterUiModelFromGeneratedTable(ui, ctx, host, "WIRE07-01"));

        Result<UiDocumentHandle> docRes =
            ui.LoadDocumentFromMemory(ctx, StringView(kHudRml), StringView("wire07_hud.rml"));
        CHECK("WIRE07-01", docRes.IsOk());
        const UiDocumentHandle doc = docRes.Value();
        CHECK("WIRE07-01", ui.UpdateContext(ctx).IsOk());
        CHECK("WIRE07-01", RenderAndSubmitFrame(ui, ctx, g2d, 1u, "WIRE07-01"));

        const UiRenderStats render1 = ui.GetRenderStats();
        const UiContextStats ctxStats1 = ui.GetContextStats(ctx);
        CHECK("WIRE07-01", render1.drawCommandsLastFrame > 0u && render1.verticesLastFrame > 0u &&
                               render1.graphics2DSubmissions > 0u && ctxStats1.layoutVersion >= 1u);

        UiRectI btnRect{};
        VerifyDomSnapshot(ui, ctx, doc, alloc, "WIRE07-01",
                          "\xE5\xBE\x97\xE5\x88\x86\xEF\xBC\x9A" "0",
                          "\xE7\x94\x9F\xE5\x91\xBD\xEF\xBC\x9A" "100",
                          "\xE8\xBF\x9E\xE5\x87\xBB\xEF\xBC\x9Ax1",
                          "\xE5\x8A\xA0\xE6\x88\x90\xEF\xBC\x9A+5",
                          false, false, &btnRect);

        printf("PASS WIRE07-01 schema_hash=%016llx props=%u methods=%u prologue_bytes=%u draws=%u layout_ver=%llu\n",
               static_cast<unsigned long long>(audit.schemaHash), audit.generatedPropertyCount,
               audit.generatedMethodCount, audit.prologueBytes, render1.drawCommandsLastFrame,
               static_cast<unsigned long long>(ctxStats1.layoutVersion));

        // ---- WIRE07-02: Shared Table Script Read/Write + Bound Methods -> Auto Sync to Chinese HUD DOM ----
        NovaPlayerHudState* cSelf = host.CAbiHandle();
        CHECK("WIRE07-02", cSelf != nullptr);

        // Step A: Click Chinese button #btn_action -> ActionEvent -> generated C API nova_player_hud_state_apply_action
        CHECK("WIRE07-02", ui.SetDispatchContext(ctx, 9001u, 1u, 42u).IsOk());
        CHECK("WIRE07-02", ui.BeginStep(ctx, 1u).IsOk());
        CHECK("WIRE07-02", ui.ProcessPointerClick(ctx, btnRect.CenterX(), btnRect.CenterY(), 1u).Value());
        UiActionEvent evBuf[4]{};
        const size_t drained = ui.DrainActionEvents(ctx, Span<UiActionEvent>(evBuf, 4u));
        CHECK("WIRE07-02", drained == 1u && evBuf[0].actionId == kActionApplyId && evBuf[0].arg.intValue == 1);

        int64_t retScore1 = -1;
        CHECK("WIRE07-02", nova_player_hud_state_apply_action(cSelf, NOVA_ENUM_ACTION_MODE_NORMAL,
                                                              evBuf[0].arg.intValue, &retScore1) == 0);
        CHECK("WIRE07-02", retScore1 == 15); // 0 + (10 + 5) * 1

        // Read all 6 fields via generated C99 API getters and verify exact match with daScript state.
        int64_t cScore = 0, cHp = 0, cCombo = 0, cBonus = 0;
        uint8_t cAlive = 0, cShield = 0;
        CHECK("WIRE07-02", nova_player_hud_state_get_score(cSelf, &cScore) == 0 && cScore == 15);
        CHECK("WIRE07-02", nova_player_hud_state_get_hp(cSelf, &cHp) == 0 && cHp == 85);
        CHECK("WIRE07-02", nova_player_hud_state_get_combo(cSelf, &cCombo) == 0 && cCombo == 2);
        CHECK("WIRE07-02", nova_player_hud_state_get_alive(cSelf, &cAlive) == 0 && cAlive == 1u);
        CHECK("WIRE07-02", nova_player_hud_state_get_shield(cSelf, &cShield) == 0 && cShield == 1u);
        CHECK("WIRE07-02", nova_player_hud_state_get_bonus(cSelf, &cBonus) == 0 && cBonus == 5);

        // Call generated pure method ComputeRating via both C API (PtrCall) and default-arg VariantCall.
        int64_t ratingPtr = 0;
        CHECK("WIRE07-02", nova_player_hud_state_compute_rating(cSelf, 3, &ratingPtr) == 0);
        CHECK("WIRE07-02", ratingPtr == 70); // 15*3 + 2*10 + 5
        Result<int64_t> ratingDef = host.InvokeComputeRating(0, false, true, diag);
        CHECK("WIRE07-02", ratingDef.IsOk() && ratingDef.Value() == 55); // default weight=2: 15*2 + 2*10 + 5
        MixI64(ratingPtr);
        MixI64(ratingDef.IsOk() ? ratingDef.Value() : -1);

        // Sync UI DataModel via the exact same generated table & verify layout + Chinese DOM update!
        CHECK("WIRE07-02", SyncUiModelFromGeneratedTable(ui, ctx, host, "WIRE07-02"));
        CHECK("WIRE07-02", ui.UpdateContext(ctx).IsOk());
        CHECK("WIRE07-02", RenderAndSubmitFrame(ui, ctx, g2d, 2u, "WIRE07-02"));
        const UiContextStats ctxStats2 = ui.GetContextStats(ctx);
        const UiRenderStats render2 = ui.GetRenderStats();
        CHECK("WIRE07-02", ctxStats2.layoutVersion > ctxStats1.layoutVersion && render2.drawCommandsLastFrame > 0u);

        VerifyDomSnapshot(ui, ctx, doc, alloc, "WIRE07-02",
                          "\xE5\xBE\x97\xE5\x88\x86\xEF\xBC\x9A" "15",
                          "\xE7\x94\x9F\xE5\x91\xBD\xEF\xBC\x9A" "85",
                          "\xE8\xBF\x9E\xE5\x87\xBB\xEF\xBC\x9Ax2",
                          "\xE5\x8A\xA0\xE6\x88\x90\xEF\xBC\x9A+5",
                          true, false);

        // Step B: Mutate 64-bit stableFieldId `bonus` (4294967303) via generated C API setter ->
        // real daScript Boost action reads updated bonus=12 and writes all fields!
        CHECK("WIRE07-02", nova_player_hud_state_set_bonus(cSelf, 12) == 0);
        CHECK("WIRE07-02", nova_player_hud_state_get_bonus(cSelf, &cBonus) == 0 && cBonus == 12);

        // Invoke ApplyAction via PtrCall path (Boost, delta=2):
        // score = 15 + (25 + 12*2)*2 = 15 + 98 = 113; hp = 85 - 20 = 65; combo = 2 + 4 = 6; shield = true; alive = true
        Result<int64_t> boostRes = host.InvokeApplyAction(static_cast<int64_t>(gen::ActionMode::Boost), 2, true, diag);
        CHECK("WIRE07-02", boostRes.IsOk() && boostRes.Value() == 113);
        int64_t ratingBoost = 0;
        CHECK("WIRE07-02", nova_player_hud_state_compute_rating(cSelf, 2, &ratingBoost) == 0 && ratingBoost == 298); // 113*2 + 6*10 + 12
        MixI64(ratingBoost);

        CHECK("WIRE07-02", SyncUiModelFromGeneratedTable(ui, ctx, host, "WIRE07-02"));
        CHECK("WIRE07-02", ui.UpdateContext(ctx).IsOk());
        CHECK("WIRE07-02", RenderAndSubmitFrame(ui, ctx, g2d, 3u, "WIRE07-02"));
        const UiContextStats ctxStats3 = ui.GetContextStats(ctx);
        CHECK("WIRE07-02", ctxStats3.layoutVersion > ctxStats2.layoutVersion);
        VerifyDomSnapshot(ui, ctx, doc, alloc, "WIRE07-02",
                          "\xE5\xBE\x97\xE5\x88\x86\xEF\xBC\x9A" "113",
                          "\xE7\x94\x9F\xE5\x91\xBD\xEF\xBC\x9A" "65",
                          "\xE8\xBF\x9E\xE5\x87\xBB\xEF\xBC\x9Ax6",
                          "\xE5\x8A\xA0\xE6\x88\x90\xEF\xBC\x9A+12",
                          true, false);

        // Step C: Lethal Penalty action drives hp=0, alive=false -> Chinese #dead_banner becomes visible!
        // delta=2: score = 113 - 10 = 103; hp = max(0, 65 - 100) = 0; combo = 0; shield = false; alive = false
        int64_t penaltyScore = -1;
        CHECK("WIRE07-02", nova_player_hud_state_apply_action(cSelf, NOVA_ENUM_ACTION_MODE_PENALTY, 2, &penaltyScore) == 0);
        CHECK("WIRE07-02", penaltyScore == 103);
        CHECK("WIRE07-02", SyncUiModelFromGeneratedTable(ui, ctx, host, "WIRE07-02"));
        CHECK("WIRE07-02", ui.UpdateContext(ctx).IsOk());
        CHECK("WIRE07-02", RenderAndSubmitFrame(ui, ctx, g2d, 4u, "WIRE07-02"));
        const UiContextStats ctxStats4 = ui.GetContextStats(ctx);
        CHECK("WIRE07-02", ctxStats4.layoutVersion > ctxStats3.layoutVersion);
        VerifyDomSnapshot(ui, ctx, doc, alloc, "WIRE07-02",
                          "\xE5\xBE\x97\xE5\x88\x86\xEF\xBC\x9A" "103",
                          "\xE7\x94\x9F\xE5\x91\xBD\xEF\xBC\x9A" "0",
                          "\xE8\xBF\x9E\xE5\x87\xBB\xEF\xBC\x9Ax0",
                          "\xE5\x8A\xA0\xE6\x88\x90\xEF\xBC\x9A+12",
                          false, true);

        printf("PASS WIRE07-02 normal_score=15 boost_score=113 penalty_score=103 rating_ptr=%lld rating_def=%lld layout_ver=%llu\n",
               static_cast<long long>(ratingPtr),
               static_cast<long long>(ratingDef.IsOk() ? ratingDef.Value() : -1),
               static_cast<unsigned long long>(ctxStats4.layoutVersion));

        // ---- WIRE07-03: Negative Controls (Delete Required Field Rejected) & Old Bindings Keep Running ----
        // 1. Invalid enum value rejected by ClassDB before touching daScript or DOM.
        int64_t badRet = -999;
        CHECK("WIRE07-03", nova_player_hud_state_apply_action(cSelf, 999, 1, &badRet) != 0);
        CHECK("WIRE07-03", badRet == -999);
        CHECK("WIRE07-03", nova_player_hud_state_get_score(cSelf, &cScore) == 0 && cScore == 103);

        // 2. ClassDB::CheckCompatibilityWith rejects deleting required hp (1002), score (1001),
        // losing Save flag, or retyping; and real daScript candidate dropping hp is rejected pre-commit!
        Result<Wire07CompatProbeResult> compatRes = host.ProbeSchemaCompatibilityRejections(droppedHp.View(), diag);
        CHECK("WIRE07-03", compatRes.IsOk());
        const Wire07CompatProbeResult cp = compatRes.IsOk() ? compatRes.Value() : Wire07CompatProbeResult{};
        CHECK("WIRE07-03", cp.dropRequiredHpRejected && cp.dropRequiredScoreRejected && cp.dropSaveFlagRejected &&
                               cp.retypeHpRejected && cp.retypeScoreI32ToU32Rejected && cp.reuseTombstoneRejected &&
                               cp.dropTombstoneRejected && cp.breakMethodSigRejected &&
                               cp.staleHeaderMismatchRejected && cp.layoutMismatchRejected &&
                               cp.duplicateNameRegisterRejected &&
                               cp.droppedScriptCandidateRejected && cp.firstMismatchFieldId == UINT64_C(1001) &&
                               cp.dropRequiredHpError == ErrorCode::IncompatibleContent);
        CHECK("WIRE07-03", host.ActiveProgramVersion() == 1u && host.ActiveFieldCount() == 6u);
        MixU64(static_cast<uint64_t>(cp.dropRequiredHpError));
        MixText(StringView(cp.dropRequiredHpMessage));

        // 3. Old already-loaded generated bindings continue to execute cleanly after rejection (0 crash, 0 leak)!
        // Restore hp=50 via generated C API setter, then execute Normal action (delta=1):
        // score = 103 + (10 + 12)*1 = 125; hp = 50 - 15 = 35; combo = 0 + 1 = 1; shield = false; alive = true!
        CHECK("WIRE07-03", nova_player_hud_state_set_hp(cSelf, 50) == 0);
        int64_t postRejectScore = -1;
        CHECK("WIRE07-03",
              nova_player_hud_state_apply_action(cSelf, NOVA_ENUM_ACTION_MODE_NORMAL, 1, &postRejectScore) == 0);
        CHECK("WIRE07-03", postRejectScore == 125);
        int64_t postRejectRating = 0;
        CHECK("WIRE07-03", nova_player_hud_state_compute_rating(cSelf, 2, &postRejectRating) == 0 &&
                               postRejectRating == 272); // 125*2 + 1*10 + 12
        MixI64(postRejectScore);
        MixI64(postRejectRating);

        CHECK("WIRE07-03", SyncUiModelFromGeneratedTable(ui, ctx, host, "WIRE07-03"));
        CHECK("WIRE07-03", ui.UpdateContext(ctx).IsOk());
        CHECK("WIRE07-03", RenderAndSubmitFrame(ui, ctx, g2d, 5u, "WIRE07-03"));
        VerifyDomSnapshot(ui, ctx, doc, alloc, "WIRE07-03",
                          "\xE5\xBE\x97\xE5\x88\x86\xEF\xBC\x9A" "125",
                          "\xE7\x94\x9F\xE5\x91\xBD\xEF\xBC\x9A" "35",
                          "\xE8\xBF\x9E\xE5\x87\xBB\xEF\xBC\x9Ax1",
                          "\xE5\x8A\xA0\xE6\x88\x90\xEF\xBC\x9A+12",
                          false, false);

        printf("PASS WIRE07-03 compat_drop_hp_rej=1 compat_drop_score_rej=1 compat_save_rej=1 compat_retype_rej=1 "
               "compat_i32_u32_rej=1 compat_tomb_reuse_rej=1 compat_method_sig_rej=1 stale_hdr_rej=1 layout_rej=1 "
               "dup_reg_rej=1 script_drop_rej=1 old_binding_score=%lld old_binding_rating=%lld\n",
               static_cast<long long>(postRejectScore), static_cast<long long>(postRejectRating));

        // ---- WIRE07-04: Multi-Step Deterministic Endurance with Deferred Geometry Reclaim ----
        uint64_t token = 6u;
        for (int round = 0; round < 6; ++round) {
            const int64_t mode = (round % 2 == 0) ? NOVA_ENUM_ACTION_MODE_NORMAL : NOVA_ENUM_ACTION_MODE_BOOST;
            int64_t rScore = -1;
            CHECK("WIRE07-04", nova_player_hud_state_apply_action(cSelf, mode, 1, &rScore) == 0 && rScore > 0);
            int64_t rRating = 0;
            CHECK("WIRE07-04", nova_player_hud_state_compute_rating(cSelf, 2, &rRating) == 0 && rRating > 0);
            MixI64(rScore);
            MixI64(rRating);
            CHECK("WIRE07-04", SyncUiModelFromGeneratedTable(ui, ctx, host, "WIRE07-04"));
            CHECK("WIRE07-04", ui.UpdateContext(ctx).IsOk());
            CHECK("WIRE07-04", RenderAndSubmitFrame(ui, ctx, g2d, token++, "WIRE07-04"));
        }
        int64_t finalScore = 0;
        int64_t finalCombo = 0;
        CHECK("WIRE07-04", nova_player_hud_state_get_score(cSelf, &finalScore) == 0 && finalScore == 338);
        CHECK("WIRE07-04", nova_player_hud_state_get_combo(cSelf, &finalCombo) == 0 && finalCombo == 10);

        printf("PASS WIRE07-04 rounds=6 final_score=%lld final_combo=%lld\n",
               static_cast<long long>(finalScore), static_cast<long long>(finalCombo));

        // ---- WIRE07-05: Generated C99 (engine_c_api.h) vs C++20 (das_bindings.hpp) ABI Layout & Metadata Parity ----
        static_assert(sizeof(NovaVec2) == sizeof(gen::Vec2) && alignof(NovaVec2) == alignof(gen::Vec2) &&
                          sizeof(NovaVec2) == 8u && offsetof(NovaVec2, x) == offsetof(gen::Vec2, x) &&
                          offsetof(NovaVec2, y) == offsetof(gen::Vec2, y),
                      "NovaVec2/gen::Vec2 ABI parity");
        static_assert(sizeof(NovaVec3) == sizeof(gen::Vec3) && alignof(NovaVec3) == alignof(gen::Vec3) &&
                          sizeof(NovaVec3) == 12u && offsetof(NovaVec3, z) == offsetof(gen::Vec3, z),
                      "NovaVec3/gen::Vec3 ABI parity");
        static_assert(sizeof(NovaVec4) == sizeof(gen::Vec4) && alignof(NovaVec4) == alignof(gen::Vec4) &&
                          sizeof(NovaVec4) == 16u && offsetof(NovaVec4, w) == offsetof(gen::Vec4, w),
                      "NovaVec4/gen::Vec4 ABI parity");
        static_assert(sizeof(NovaQuat) == sizeof(gen::Quat) && alignof(NovaQuat) == alignof(gen::Quat) &&
                          sizeof(NovaQuat) == 16u && offsetof(NovaQuat, w) == offsetof(gen::Quat, w),
                      "NovaQuat/gen::Quat ABI parity");
        static_assert(sizeof(NovaColor) == sizeof(gen::Color) && alignof(NovaColor) == alignof(gen::Color) &&
                          sizeof(NovaColor) == 16u && offsetof(NovaColor, a) == offsetof(gen::Color, a),
                      "NovaColor/gen::Color ABI parity");
        static_assert(sizeof(NovaRect2) == sizeof(gen::Rect2) && alignof(NovaRect2) == alignof(gen::Rect2) &&
                          sizeof(NovaRect2) == 16u && offsetof(NovaRect2, size) == offsetof(gen::Rect2, size),
                      "NovaRect2/gen::Rect2 ABI parity");
        static_assert(sizeof(NovaEntityHandle) == sizeof(gen::EntityHandle) &&
                          alignof(NovaEntityHandle) == alignof(gen::EntityHandle) && sizeof(NovaEntityHandle) == 8u &&
                          offsetof(NovaEntityHandle, generation) == offsetof(gen::EntityHandle, generation),
                      "NovaEntityHandle/gen::EntityHandle ABI parity");
        static_assert(sizeof(NovaEntityRef) == sizeof(gen::EntityRef) &&
                          alignof(NovaEntityRef) == alignof(gen::EntityRef) && sizeof(NovaEntityRef) == 16u &&
                          offsetof(NovaEntityRef, world_key) == offsetof(gen::EntityRef, worldKey) &&
                          offsetof(NovaEntityRef, handle) == offsetof(gen::EntityRef, handle),
                      "NovaEntityRef/gen::EntityRef ABI parity");
        static_assert(sizeof(NovaAssetHandle) == sizeof(gen::AssetHandle) &&
                          alignof(NovaAssetHandle) == alignof(gen::AssetHandle) && sizeof(NovaAssetHandle) == 8u &&
                          offsetof(NovaAssetHandle, guid) == offsetof(gen::AssetHandle, guid),
                      "NovaAssetHandle/gen::AssetHandle ABI parity");
        static_assert(sizeof(NovaStringName) == sizeof(gen::StringName) &&
                          alignof(NovaStringName) == alignof(gen::StringName) && sizeof(NovaStringName) == 16u &&
                          offsetof(NovaStringName, table_instance_id) == offsetof(gen::StringName, tableInstanceId) &&
                          offsetof(NovaStringName, index) == offsetof(gen::StringName, index) &&
                          offsetof(NovaStringName, reserved) == offsetof(gen::StringName, reserved),
                      "NovaStringName/gen::StringName ABI parity");
        static_assert(sizeof(NovaStringView) == sizeof(gen::StringView) &&
                          alignof(NovaStringView) == alignof(gen::StringView) &&
                          sizeof(NovaStringView) == (sizeof(const char*) == 4u ? 12u : 16u) &&
                          offsetof(NovaStringView, data) == offsetof(gen::StringView, data) &&
                          offsetof(NovaStringView, length) == offsetof(gen::StringView, length) &&
                          offsetof(NovaStringView, reserved) == offsetof(gen::StringView, reserved),
                      "NovaStringView/gen::StringView ABI parity");
        static_assert(sizeof(NovaCallableRef) == sizeof(gen::CallableRef) &&
                          alignof(NovaCallableRef) == alignof(gen::CallableRef) && sizeof(NovaCallableRef) == 24u &&
                          offsetof(NovaCallableRef, target) == offsetof(gen::CallableRef, target) &&
                          offsetof(NovaCallableRef, method_id) == offsetof(gen::CallableRef, methodId) &&
                          offsetof(NovaCallableRef, script_slot) == offsetof(gen::CallableRef, scriptSlot),
                      "NovaCallableRef/gen::CallableRef ABI parity");
        static_assert(sizeof(NovaEnumActionMode) == sizeof(gen::ActionMode) && sizeof(NovaEnumActionMode) == 8u,
                      "ActionMode C/C++ enum width parity");

        CHECK("WIRE07-05", NOVA_GEN_API_MAJOR == gen::kApiMajor && NOVA_GEN_API_MINOR == gen::kApiMinor &&
                               NOVA_GEN_SCHEMA_VERSION == gen::kSchemaVersion);
        CHECK("WIRE07-05", NOVA_ENUM_ACTION_MODE_NORMAL == static_cast<int64_t>(gen::ActionMode::Normal) &&
                               NOVA_ENUM_ACTION_MODE_BOOST == static_cast<int64_t>(gen::ActionMode::Boost) &&
                               NOVA_ENUM_ACTION_MODE_PENALTY == static_cast<int64_t>(gen::ActionMode::Penalty));
        CHECK("WIRE07-05", gen::kEnumCount == 1u && gen::kEnums[0].value_count == 3u &&
                               StringView(gen::kEnums[0].name) == StringView("ActionMode"));
        CHECK("WIRE07-05", StringView(gen::kEnums[0].values[0].name) == StringView("Penalty") &&
                               gen::kEnums[0].values[0].value == NOVA_ENUM_ACTION_MODE_PENALTY &&
                               StringView(gen::kEnums[0].values[1].name) == StringView("Normal") &&
                               gen::kEnums[0].values[1].value == NOVA_ENUM_ACTION_MODE_NORMAL &&
                               StringView(gen::kEnums[0].values[2].name) == StringView("Boost") &&
                               gen::kEnums[0].values[2].value == NOVA_ENUM_ACTION_MODE_BOOST);

        const gen::TypeBinding& gType = gen::kTypes[0];
        CHECK("WIRE07-05", gType.size > 0u && gType.alignment > 0u &&
                               (gType.alignment & (gType.alignment - 1u)) == 0u &&
                               (gType.size % gType.alignment) == 0u);
        CHECK("WIRE07-05", (gen::PlayerHudStateFieldIds::kBonus >> 32u) == UINT64_C(1) &&
                               (gen::PlayerHudStateFieldIds::kBonus & UINT64_C(0xFFFFFFFF)) == UINT64_C(7));
        for (uint32_t i = 0u; i < gType.property_count; ++i) {
            const gen::PropertyBinding& p = gType.properties[i];
            CHECK("WIRE07-05", p.name != nullptr && p.name[0] != '\0' && p.c_getter != nullptr &&
                                   p.c_getter[0] != '\0' && p.c_setter != nullptr && p.c_setter[0] != '\0' &&
                                   p.stable_field_id != 0u && p.type_name != nullptr && p.default_repr != nullptr);
            for (uint32_t j = i + 1u; j < gType.property_count; ++j) {
                CHECK("WIRE07-05", p.stable_field_id != gType.properties[j].stable_field_id &&
                                       StringView(p.name) != StringView(gType.properties[j].name));
            }
            for (uint32_t t = 0u; t < gType.tombstone_count; ++t) {
                CHECK("WIRE07-05", p.stable_field_id != gType.tombstone_field_ids[t]);
            }
            MixU64(p.stable_field_id);
            MixText(StringView(p.c_getter));
        }

        CHECK("WIRE07-05", gType.method_count == 2u && gType.methods != nullptr);
        bool sawApplyMeta = false;
        bool sawRatingMeta = false;
        for (uint32_t i = 0u; i < gType.method_count; ++i) {
            const gen::MethodBinding* m = gType.methods[i];
            CHECK("WIRE07-05", m != nullptr && m->name != nullptr && m->c_symbol != nullptr &&
                                   m->return_type != nullptr && m->type_guid == gType.type_guid &&
                                   m->required_params <= m->param_count);
            if (m != nullptr && StringView(m->name) == StringView("ApplyAction")) {
                sawApplyMeta = true;
                CHECK("WIRE07-05", m->has_side_effects && m->param_count == 2u && m->required_params == 1u &&
                                       m->parameters != nullptr &&
                                       StringView(m->parameters[0].enum_name) == StringView("ActionMode") &&
                                       m->parameters[0].enum_type_guid == gen::kEnums[0].enum_guid &&
                                       m->parameters[1].default_repr != nullptr &&
                                       StringView(m->parameters[1].default_repr) == StringView("1") &&
                                       StringView(m->c_symbol) == StringView("nova_player_hud_state_apply_action"));
            } else if (m != nullptr && StringView(m->name) == StringView("ComputeRating")) {
                sawRatingMeta = true;
                CHECK("WIRE07-05", !m->has_side_effects && m->param_count == 1u && m->required_params == 0u &&
                                       m->parameters != nullptr && m->parameters[0].default_repr != nullptr &&
                                       StringView(m->parameters[0].default_repr) == StringView("2") &&
                                       StringView(m->c_symbol) == StringView("nova_player_hud_state_compute_rating"));
            }
        }
        CHECK("WIRE07-05", sawApplyMeta && sawRatingMeta);
        printf("PASS WIRE07-05 abi_structs=12 ptr_bytes=%u sv_bytes=%u type_size=%u type_align=%u\n",
               static_cast<unsigned>(sizeof(const char*)), static_cast<unsigned>(sizeof(NovaStringView)), gType.size,
               gType.alignment);

        // ---- WIRE07-06: C99 Negative Guards, 64-bit Truncation Rejection & PtrCall/VariantCall/C-ABI Parity ----
        // 1. Null-handle and null-out-pointer guards across all 6 getters, 6 setters, and 2 methods.
        int64_t sentinelI64 = INT64_C(-777777);
        uint8_t sentinelU8 = 0xAAu;
        CHECK("WIRE07-06", nova_player_hud_state_get_score(nullptr, &sentinelI64) == -1 &&
                               nova_player_hud_state_get_score(cSelf, nullptr) == -1 &&
                               nova_player_hud_state_set_score(nullptr, 1) == -1);
        CHECK("WIRE07-06", nova_player_hud_state_get_hp(nullptr, &sentinelI64) == -1 &&
                               nova_player_hud_state_get_hp(cSelf, nullptr) == -1 &&
                               nova_player_hud_state_set_hp(nullptr, 1) == -1);
        CHECK("WIRE07-06", nova_player_hud_state_get_combo(nullptr, &sentinelI64) == -1 &&
                               nova_player_hud_state_get_combo(cSelf, nullptr) == -1 &&
                               nova_player_hud_state_set_combo(nullptr, 1) == -1);
        CHECK("WIRE07-06", nova_player_hud_state_get_bonus(nullptr, &sentinelI64) == -1 &&
                               nova_player_hud_state_get_bonus(cSelf, nullptr) == -1 &&
                               nova_player_hud_state_set_bonus(nullptr, 1) == -1);
        CHECK("WIRE07-06", nova_player_hud_state_get_alive(nullptr, &sentinelU8) == -1 &&
                               nova_player_hud_state_get_alive(cSelf, nullptr) == -1 &&
                               nova_player_hud_state_set_alive(nullptr, 1u) == -1);
        CHECK("WIRE07-06", nova_player_hud_state_get_shield(nullptr, &sentinelU8) == -1 &&
                               nova_player_hud_state_get_shield(cSelf, nullptr) == -1 &&
                               nova_player_hud_state_set_shield(nullptr, 1u) == -1);
        CHECK("WIRE07-06", nova_player_hud_state_apply_action(nullptr, NOVA_ENUM_ACTION_MODE_NORMAL, 1, &sentinelI64) == -1 &&
                               nova_player_hud_state_apply_action(cSelf, NOVA_ENUM_ACTION_MODE_NORMAL, 1, nullptr) == -1);
        CHECK("WIRE07-06", nova_player_hud_state_compute_rating(nullptr, 2, &sentinelI64) == -1 &&
                               nova_player_hud_state_compute_rating(cSelf, 2, nullptr) == -1);
        CHECK("WIRE07-06", sentinelI64 == INT64_C(-777777) && sentinelU8 == 0xAAu);

        // 2. Negative / overflow / 64->32-bit truncation trap values rejected without mutating live state.
        const int64_t truncScoreTrap = (INT64_C(1) << 32) + 42; // low 32 bits == 42 (valid if silently narrowed!)
        const int64_t truncEnumTrap = (INT64_C(1) << 32) | NOVA_ENUM_ACTION_MODE_NORMAL;
        CHECK("WIRE07-06", nova_player_hud_state_set_score(cSelf, -1) != 0 &&
                               nova_player_hud_state_set_score(cSelf, 9999) != 0 &&
                               nova_player_hud_state_set_score(cSelf, truncScoreTrap) != 0);
        CHECK("WIRE07-06", nova_player_hud_state_set_hp(cSelf, -5) != 0 &&
                               nova_player_hud_state_set_hp(cSelf, truncScoreTrap) != 0);
        CHECK("WIRE07-06", nova_player_hud_state_set_combo(cSelf, -1) != 0 &&
                               nova_player_hud_state_set_combo(cSelf, truncScoreTrap) != 0);
        CHECK("WIRE07-06", nova_player_hud_state_set_bonus(cSelf, -1) != 0 &&
                               nova_player_hud_state_set_bonus(cSelf, truncScoreTrap) != 0);
        CHECK("WIRE07-06", nova_player_hud_state_apply_action(cSelf, 0, 1, &sentinelI64) != 0 &&
                               nova_player_hud_state_apply_action(cSelf, -2, 1, &sentinelI64) != 0 &&
                               nova_player_hud_state_apply_action(cSelf, 3, 1, &sentinelI64) != 0 &&
                               nova_player_hud_state_apply_action(cSelf, truncEnumTrap, 1, &sentinelI64) != 0 &&
                               sentinelI64 == INT64_C(-777777));

        // 3. Field-ID lookup guards: 32-bit truncated bonus ID (7 != 4294967303), tombstone ID (1099),
        //    and Int64/Bool cross-type reads must fail cleanly with exact ErrorCodes.
        const Result<int64_t> truncBonusRead = host.ReadInt64ByFieldId(UINT64_C(7));
        const Result<int64_t> tombRead = host.ReadInt64ByFieldId(UINT64_C(1099));
        const Result<int64_t> boolAsInt = host.ReadInt64ByFieldId(gen::PlayerHudStateFieldIds::kAlive);
        const Result<bool> intAsBool = host.ReadBoolByFieldId(gen::PlayerHudStateFieldIds::kScore);
        CHECK("WIRE07-06", truncBonusRead.IsErr() && truncBonusRead.Code() == ErrorCode::NotFound);
        CHECK("WIRE07-06", tombRead.IsErr() && tombRead.Code() == ErrorCode::NotFound);
        CHECK("WIRE07-06", boolAsInt.IsErr() && boolAsInt.Code() == ErrorCode::IncompatibleContent);
        CHECK("WIRE07-06", intAsBool.IsErr() && intAsBool.Code() == ErrorCode::IncompatibleContent);

        // Live state must remain completely untouched after every negative check!
        int64_t checkScoreAfterNeg = 0;
        int64_t checkComboAfterNeg = 0;
        CHECK("WIRE07-06", nova_player_hud_state_get_score(cSelf, &checkScoreAfterNeg) == 0 &&
                               checkScoreAfterNeg == finalScore);
        CHECK("WIRE07-06", nova_player_hud_state_get_combo(cSelf, &checkComboAfterNeg) == 0 &&
                               checkComboAfterNeg == finalCombo);

        // 4. 3-way invocation parity: C99 API == ClassDB PtrCall == ClassDB VariantCall across signed weights.
        const int64_t testWeights[5] = {-3, 0, 1, 2, 5};
        for (size_t wi = 0u; wi < 5u; ++wi) {
            const int64_t w = testWeights[wi];
            int64_t cRating = 0;
            const int32_t cRc = nova_player_hud_state_compute_rating(cSelf, w, &cRating);
            const Result<int64_t> ptrRes = host.InvokeComputeRating(w, true, false, diag);
            const Result<int64_t> varRes = host.InvokeComputeRating(w, false, false, diag);
            const int64_t expectedRating = finalScore * w + finalCombo * 10 + 12;
            CHECK("WIRE07-06", cRc == 0 && ptrRes.IsOk() && varRes.IsOk() && cRating == expectedRating &&
                                   ptrRes.Value() == expectedRating && varRes.Value() == expectedRating);
            MixI64(cRating);
        }

        // 5. Bool C99 ABI setter normalization (0 -> 0, non-zero 42 -> 1) and round-trip parity with ClassDB.
        uint8_t origShield = 0u;
        CHECK("WIRE07-06", nova_player_hud_state_get_shield(cSelf, &origShield) == 0);
        uint8_t readShield = 0u;
        CHECK("WIRE07-06", nova_player_hud_state_set_shield(cSelf, 0u) == 0 &&
                               nova_player_hud_state_get_shield(cSelf, &readShield) == 0 && readShield == 0u);
        const Result<bool> dbShield0 = host.ReadBoolByFieldId(gen::PlayerHudStateFieldIds::kShield);
        CHECK("WIRE07-06", dbShield0.IsOk() && !dbShield0.Value());
        CHECK("WIRE07-06", nova_player_hud_state_set_shield(cSelf, 42u) == 0 &&
                               nova_player_hud_state_get_shield(cSelf, &readShield) == 0 && readShield == 1u);
        const Result<bool> dbShield1 = host.ReadBoolByFieldId(gen::PlayerHudStateFieldIds::kShield);
        CHECK("WIRE07-06", dbShield1.IsOk() && dbShield1.Value());
        CHECK("WIRE07-06", nova_player_hud_state_set_shield(cSelf, origShield) == 0);
        printf("PASS WIRE07-06 null_guards=16 trunc_traps=10 field_guards=4 parity_weights=5 bool_norm=1\n");

        CHECK("WIRE07-04", ui.CloseDocument(ctx, doc).IsOk());
        rhi::SubmissionToken doneTok{};
        doneTok.value = token;
        (void)ui.CollectDeferredDeletions(doneTok);
        CHECK("WIRE07-04", ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
        host.Shutdown();
    }

    const uint64_t activeCount = heap.ActiveCount();
    const uint64_t activeBytes = heap.ActiveBytes();
    g_leaks += activeCount;
    CHECK("WIRE07-LEAK", activeCount == 0u && activeBytes == 0u);
    printf("PASS WIRE07-LEAK active=%llu bytes=%llu\n",
           static_cast<unsigned long long>(activeCount),
           static_cast<unsigned long long>(activeBytes));
}

} // namespace

int main() {
    DasScriptFile hudLogic{};
    DasScriptFile droppedHp{};
    if (!hudLogic.Load("hud_logic") || !droppedHp.Load("hud_dropped_hp")) {
        fprintf(stderr, "FAIL could not load scripts/hud_logic.das or scripts/hud_dropped_hp.das\n");
        return 1;
    }

    RunWire07MainSuite(hudLogic, droppedHp);

    const int clean = (g_failures == 0u && g_leaks == 0u) ? 1 : 0;
    printf("NOVA_WIRE07_GENERATED_BINDINGS checks=%u failures=%u leaks=%llu clean=%d overall_hash=%016llx\n",
           g_checks, g_failures, static_cast<unsigned long long>(g_leaks), clean,
           static_cast<unsigned long long>(g_digest));
    return clean ? 0 : 1;
}
