// Wave 8 Unified Live C++20 Full-Stack Integration Test (Waves 1-7 Together):
// Strictly zero-STL (ADR-0012). Exercises all major Wave 1-7 subsystems in ONE live Runtime2DApp session:
//   1. Explicit multithreaded startup (InitializeWithWorkers with 2 workers) + deterministic fixed-step
//      visibility/transform execution + C23 TelemetryCollector & C24 LocalProbe attachment.
//   2. Startup JSON theme mount (MountRuntimeUiThemeConfigJson) + transactional theme switch +
//      invalid-theme rollback preserving live HUD.
//   3. Script "__nova_ui" commands in one session: toast.enqueue, tab.select, confirm.push/dismiss,
//      vlist.create/scroll, chat.create/push (with <script>/<button> RML injection payload proving
//      0 injected DOM nodes), and richtext.set.
//   4. C13 LayoutParagraph on mixed LTR/RTL + combining marks + ZWJ color emoji verified alongside
//      UiSystem cluster-safe grapheme/caret APIs (certified == false honestly asserted).
//   5. Multi-node VFX (LiveVfxMultiNodeInstance) unified flipbook + velocity-stretch + tint overrides +
//      rollback + telemetry + Runtime2D multi-emitter VFX telemetry.
//   6. C19 Reflection CompareSchemas + MigrateRecord (alias rename + default hydration + breaking rejection).
//   7. Live LocalProbe::InspectSceneJson() check verifying jobs, uiTheme, vfx, and scripting sections.
//   8. Clean Restart() + Shutdown() verifying 0 GPU liveResources and 0 HeapAllocator leaks.

#include <atomic>
#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <utility>

#include "accounting/host_memory_trim.hpp"
#include "accounting/memory_residency.hpp"
#include "action_map.hpp"
#include "ai_probe.hpp"
#include "backends/null/null_device.hpp"
#include "batcher2d.hpp"
#include "camera2d_controller.hpp"
#include "camera2d_system.hpp"
#include "complex_text.hpp"
#include "data/nef1_compiler.hpp"
#include "diagnostics.hpp"
#include "geometry/painter_2d.hpp"
#include "graphics2d.hpp"
#include "input_router.hpp"
#include "memory/allocator.hpp"
#include "presentation/vfx/live_vfx_multi_node.hpp"
#include "registry/schema_evolution.hpp"
#include "renderer_2d.hpp"
#include "runtime_app.hpp"
#include "script_world_api.hpp"
#include "ui_dom.hpp"
#include "ui_system.hpp"
#include "ui_window_stack.hpp"

#include "../../asset/asset_manager.hpp"
#include "../../presentation/tween/tween.hpp"
#include "../../scene/prefab/prefab.hpp"

namespace nova::runtime2d {
// Runtime2D UI component & Wave 5 rich-text/chat facade functions (runtime_app_ui_assets.cpp / runtime_ui_transaction.cpp).
[[nodiscard]] Result<void> MountRuntimeUiThemeConfigJson(Runtime2DApp& app, StringView themeConfigJsonUtf8) noexcept;
[[nodiscard]] Result<void> SwitchRuntimeUiTheme(Runtime2DApp& app, StringView themeId) noexcept;
[[nodiscard]] ui::UiThemeState QueryRuntimeUiThemeState(const Runtime2DApp& app) noexcept;
[[nodiscard]] Result<ui::UiThemeColor> QueryRuntimeUiThemeColor(const Runtime2DApp& app, StringView tokenName) noexcept;
[[nodiscard]] Result<void> ConfigureRuntimeUiToastQueue(Runtime2DApp& app, const ui::UiToastConfig& config) noexcept;
[[nodiscard]] ui::UiToastStats QueryRuntimeUiToastStats(const Runtime2DApp& app) noexcept;
[[nodiscard]] size_t QueryRuntimeUiVisibleToasts(const Runtime2DApp& app, Span<ui::UiToastEntry> outEntries) noexcept;
[[nodiscard]] Result<void> RegisterRuntimeUiTabGroup(Runtime2DApp& app, const ui::UiTabGroupDesc& desc) noexcept;
[[nodiscard]] Result<ui::UiTabGroupState> QueryRuntimeUiTabGroupState(const Runtime2DApp& app, StringView windowId,
                                                                      StringView groupId) noexcept;
[[nodiscard]] bool IsRuntimeUiConfirmDialogArmed(const Runtime2DApp& app, StringView windowId) noexcept;
[[nodiscard]] Result<void> SetRuntimeUiRichText(Runtime2DApp& app, StringView windowId, StringView elementId,
                                                StringView markupUtf8,
                                                const ui::UiRichTextParseOptions* options = nullptr) noexcept;
[[nodiscard]] Result<ui::UiChatLogStats> QueryScriptUiChatLogStats(const Runtime2DApp& app, StringView chatId) noexcept;
[[nodiscard]] Result<ui::UiChatMessage> QueryScriptUiChatMessage(const Runtime2DApp& app, StringView chatId,
                                                                 uint32_t filteredIndex) noexcept;

// Wave 10 C02/C12 Asset Residency, Transactional Hot-Reload & Host Memory Trim facade functions (runtime_project_textures.cpp).
[[nodiscard]] MemoryTrimResult TrimRuntime2DHostMemory(Runtime2DApp& app, uint64_t targetBytes = UINT64_MAX) noexcept;
[[nodiscard]] asset::AssetManager::ResidencyBreakdown QueryRuntime2DAssetResidencyBreakdown(
    const Runtime2DApp& app) noexcept;
[[nodiscard]] bool QueryRuntime2DMemoryResidencyReport(const Runtime2DApp& app,
                                                       MemoryDomainResidencyReport& outReport) noexcept;
[[nodiscard]] Result<void> ConfigureRuntime2DAssetBudget(Runtime2DApp& app, uint64_t totalBudgetBytes,
                                                         uint64_t maxPinnedBytes) noexcept;
[[nodiscard]] Result<void> SetRuntime2DProjectTextureResidencyTier(Runtime2DApp& app, uint64_t assetId,
                                                                   asset::AssetResidencyTier tier) noexcept;
[[nodiscard]] Result<asset::AssetResidencyTier> GetRuntime2DProjectTextureResidencyTier(
    const Runtime2DApp& app, uint64_t assetId) noexcept;
[[nodiscard]] Result<asset::ReadLease> AcquireRuntime2DProjectTextureLease(Runtime2DApp& app,
                                                                           uint64_t assetId) noexcept;
[[nodiscard]] Result<asset::ReloadTransaction> BeginRuntime2DProjectTextureReload(
    Runtime2DApp& app, uint64_t assetId, uint32_t width, uint32_t height, Span<const uint8_t> rgbaPixels,
    bool premultiplied = false) noexcept;
[[nodiscard]] Result<asset::AssetVersion> CommitRuntime2DProjectTextureReload(
    Runtime2DApp& app, const asset::ReloadTransaction& tx) noexcept;
[[nodiscard]] Result<void> RollbackRuntime2DProjectTextureReload(Runtime2DApp& app,
                                                                 const asset::ReloadTransaction& tx) noexcept;
[[nodiscard]] Result<void> RegisterRuntime2DCacheAsset(
    Runtime2DApp& app, asset::AssetKey key, Span<const uint8_t> payloadBytes,
    asset::AssetResidencyTier tier = asset::AssetResidencyTier::Evictable) noexcept;
[[nodiscard]] Result<void> SetRuntime2DAssetPoolPinned(Runtime2DApp& app, bool pinned) noexcept;
} // namespace nova::runtime2d

namespace {

using namespace nova;
using namespace nova::runtime2d;

int g_checks = 0;
int g_failures = 0;

void RecordCheck(bool ok, const char* expr, int line) noexcept {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        fprintf(stderr, "WAVE8_FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(expr)                               \
    do {                                          \
        const bool _ok = static_cast<bool>(expr); \
        RecordCheck(_ok, #expr, __LINE__);        \
        if (!_ok) {                               \
            return false;                         \
        }                                         \
    } while (false)

#define OK(expr)                                                                                                   \
    do {                                                                                                           \
        const auto& _r = (expr);                                                                                   \
        ++g_checks;                                                                                                \
        if (_r.IsErr()) {                                                                                          \
            ++g_failures;                                                                                          \
            const Error& _e = _r.GetError();                                                                       \
            fprintf(stderr, "WAVE8_FAIL line %d: %s (code=%u %.*s)\n", __LINE__, #expr,                            \
                    static_cast<unsigned>(_e.code), static_cast<int>(_e.message.Size()),                           \
                    _e.message.Data() ? _e.message.Data() : "");                                                   \
            return false;                                                                                          \
        }                                                                                                          \
    } while (false)

[[nodiscard]] bool Contains(StringView haystack, const char* needle) noexcept {
    if (needle == nullptr || needle[0] == '\0') {
        return true;
    }
    const size_t nlen = strlen(needle);
    if (haystack.Data() == nullptr || nlen > haystack.Size()) {
        return false;
    }
    for (size_t i = 0u; i + nlen <= haystack.Size(); ++i) {
        if (memcmp(haystack.Data() + i, needle, nlen) == 0) {
            return true;
        }
    }
    return false;
}

constexpr const char* kIntegrationHudRcss =
    "body { font-family: NovaCJK; font-size: 20px; width: 640px; height: 384px; position: absolute; left: 0px; top: 0px; }\n"
    ".hud-panel { position: absolute; left: 16px; top: 16px; width: 320px; height: 96px; padding: 12px; background-color: #161b26; }\n"
    ".hud-title { display: block; height: 28px; color: #e2e8f0; }\n"
    "button { display: block; width: 140px; height: 36px; margin-top: 8px; background-color: #2563eb; color: #ffffff; }\n";

constexpr const char* kIntegrationHudRml =
    "<rml><head><link type=\"text/rcss\" href=\"default_hud.rcss\"/></head>"
    "<body><div id=\"hud_panel\" class=\"hud-panel\" data-model=\"theme\" "
    "data-theme-bg=\"color.panel.bg\" data-theme-padding=\"spacing.panel\">"
    "<div id=\"hud_title\" class=\"hud-title\" data-theme-color=\"color.text.primary\" "
    "data-theme-font-scale=\"font.scale.title\" data-base-font-px=\"20\">HUD {{ color_panel_bg }}</div>"
    "<button id=\"btn_hud_ok\" data-theme-margin-top=\"spacing.gap\">Play</button>"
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

constexpr const char* kRichAndChatPreviewRml =
    "<rml><head><link type=\"text/rcss\" href=\"default_hud.rcss\"/></head>"
    "<body><div id=\"preview_box\" style=\"position:absolute;left:350px;top:16px;width:270px;height:160px;\">"
    "<div id=\"rich_msg\" style=\"display:block;height:48px;\">Initial Rich</div>"
    "<div id=\"chat_row_0\" style=\"display:block;height:48px;\">Initial Chat</div>"
    "</div></body></rml>";

constexpr const char* kMultiEmitterVfxJson = R"JSON({
  "schema": 1,
  "name": "wave8_live_fx",
  "assetGuid": 880101,
  "emitters": [
    {
      "name": "sparks_cpu",
      "emitterId": 801,
      "simMode": "auto",
      "maxParticles": 64,
      "seed": 111111,
      "streamId": 1,
      "spawnRate": 60.0,
      "lifetimeMin": 0.6,
      "lifetimeMax": 0.9,
      "velocityMin": [-10.0, -15.0, 0.0],
      "velocityMax": [10.0, -5.0, 0.0],
      "initialSizeMin": [6.0, 6.0],
      "initialSizeMax": [10.0, 10.0],
      "initialColor": "#FFE066FF",
      "outputs": [
        { "type": "canvas_quad", "canvasTarget": "world", "textureKey": "particle", "blendMode": "alpha" }
      ]
    },
    {
      "name": "smoke_cpu",
      "emitterId": 802,
      "simMode": "cpu_only",
      "maxParticles": 32,
      "seed": 222222,
      "streamId": 2,
      "spawnRate": 30.0,
      "lifetimeMin": 0.5,
      "lifetimeMax": 0.8,
      "velocityMin": [-6.0, -10.0, 0.0],
      "velocityMax": [6.0, -2.0, 0.0],
      "initialSizeMin": [8.0, 8.0],
      "initialSizeMax": [12.0, 12.0],
      "initialColor": "#66E0FFFF",
      "outputs": [
        { "type": "canvas_quad", "canvasTarget": "world", "textureKey": "particle", "blendMode": "alpha" }
      ]
    }
  ]
})JSON";

constexpr const char kMultiNodeEffectJson[] = R"JSON({
  "schema": 2,
  "assetGuid": "ab00000000000081",
  "clock": "visual",
  "stepHz": 60,
  "seed": 424242,
  "mode": "auto",
  "recovery": "continuous",
  "emitters": [
    {
      "emitterId": 10,
      "space": "local",
      "maxParticles": 4,
      "bursts": [{"time": 0, "count": 2}],
      "lifetime": 1.0,
      "size": [16, 16],
      "angularVelocity": 1.0,
      "outputs": [{"kind": "quad", "order": -2, "material": "ab00000000000101", "texture": "ab00000000000201"}]
    },
    {
      "emitterId": 20,
      "space": "world",
      "maxParticles": 4,
      "bursts": [{"time": 0, "count": 2}],
      "lifetime": 0.5,
      "size": [10, 6],
      "velocity": [80, 0],
      "speedLimit": 120,
      "outputs": [{"kind": "quad", "order": -1, "material": "ab00000000000102", "texture": "ab00000000000202"}]
    },
    {
      "emitterId": 30,
      "space": "world",
      "maxParticles": 4,
      "onDeath": {"source": 20, "count": 2, "inheritVelocity": 0.5},
      "lifetime": 0.5,
      "size": [4, 4],
      "velocity": [10, 0],
      "outputs": [{"kind": "quad", "order": 2, "material": "ab00000000000101", "texture": "ab00000000000203"}]
    },
    {
      "emitterId": 40,
      "space": "world",
      "maxParticles": 1,
      "bursts": [{"time": 0, "count": 1}],
      "lifetime": 1.0,
      "velocity": [120, 0],
      "outputs": [{
        "kind": "trail",
        "order": 1,
        "material": "ab00000000000102",
        "texture": "ab00000000000204",
        "history": {"capacity": 32, "spacing": 1, "lifetime": 0.5, "width": 6, "keepTail": true}
      }]
    }
  ]
})JSON";

constexpr const char kSingleBurstEffectJson[] = R"JSON({
  "schema": 2,
  "assetGuid": "ab00000000000082",
  "clock": "visual",
  "stepHz": 60,
  "seed": 999111,
  "mode": "auto",
  "recovery": "continuous",
  "emitters": [
    {
      "emitterId": 100,
      "space": "world",
      "maxParticles": 4,
      "bursts": [{"time": 0, "count": 2}],
      "lifetime": 0.5,
      "size": [20, 12],
      "velocity": [60, 0],
      "angularVelocity": 0.5,
      "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}]
    }
  ]
})JSON";

static ui::UiWindowStack* g_observedStack = nullptr;

Result<void> ConfigureIntegrationHud(ui::UiWindowStack& stack) noexcept {
    g_observedStack = &stack;
    Result<void> r = stack.SetModelText(StringView("theme"), StringView("color_panel_bg"), StringView("#161b26ff"));
    if (r.IsOk()) {
        r = stack.SetModelFloat32(StringView("theme"), StringView("spacing_panel"), 12.0f);
    }
    if (r.IsOk()) {
        r = stack.SetModelFloat32(StringView("theme"), StringView("font_scale_title"), 1.0f);
    }
    return r;
}

struct Wave13HapticsSink final : IRuntimeHapticsSink {
    uint32_t writeCount = 0u;
    uint32_t zeroWriteCount = 0u;
    uint32_t lastSlot = UINT32_MAX;
    uint64_t lastGen = 0u;
    RuntimeHapticsMotorState lastMotors{};

    void ApplyMotorState(uint32_t slotIndex, uint64_t deviceGeneration,
                         RuntimeHapticsMotorState motors) noexcept override {
        ++writeCount;
        if (!motors.IsActive()) {
            ++zeroWriteCount;
        }
        lastSlot = slotIndex;
        lastGen = deviceGeneration;
        lastMotors = motors;
    }
};

struct FullStackScriptHost final : IScriptHost2D {
    enum class Action : uint8_t {
        Idle = 0,
        SwitchTheme,
        SwitchThemeThenFailStep,
        EnqueueToast,
        SelectTab,
        ConfirmPush,
        ConfirmDismiss,
        VListCreate,
        VListScroll,
        VListScrollInvalidNan,
        ChatCreate,
        ChatPush,
        RichTextSet,
        TriggerFeelCommit,
        TriggerFeelThenScriptFault,
        TriggerFeelThenPostSimUiFail,
        Core25FullStackCrossModuleMutate,
    };

    Action nextAction = Action::Idle;
    StringView payload{};
    uint32_t version = 1u;
    int64_t fieldScore = 100;
    int64_t fieldCombo = 1;
    ScriptUiStateFeedback observedUiState{};

    Result<void> LoadSource(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> TryReload(StringView, StringView) noexcept override {
        ++version;
        return Result<void>::Success();
    }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return Result<void>::Success(); }
    Result<void> ExportState(Span<ScriptFieldKV> outFields, uint32_t& outCount) const noexcept override {
        if (outFields.Size() < 2u) {
            outCount = 0u;
            return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("Wave8Host"), StringView("field buffer too small")});
        }
        outFields[0] = ScriptFieldKV{201u, fieldScore};
        outFields[1] = ScriptFieldKV{202u, fieldCombo};
        outCount = 2u;
        return Result<void>::Success();
    }
    Result<void> ImportState(Span<const ScriptFieldKV> fields) noexcept override {
        for (size_t i = 0u; i < fields.Size(); ++i) {
            if (fields[i].fieldId == 201u) fieldScore = fields[i].value;
            if (fields[i].fieldId == 202u) fieldCombo = fields[i].value;
        }
        return Result<void>::Success();
    }
    Result<void> Reset() noexcept override {
        fieldScore = 100;
        fieldCombo = 1;
        return Result<void>::Success();
    }
    uint32_t CurrentVersion() const noexcept override { return version; }
    uint32_t BindingFailureCount() const noexcept override { return 0u; }
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x5741564538494E54); }
    bool SupportsWorldContext() const noexcept override { return true; }

    Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
        // Spawn 24 deterministic entities: on-screen, parent-child hierarchy, and off-screen culled.
        for (uint32_t i = 0u; i < 24u; ++i) {
            ScriptSpawnEntityDesc e{};
            e.uuid = ScriptEntityUuid{UINT64_C(0x8800), static_cast<uint64_t>(i + 1u)};
            if (i > 0u && (i % 6u) == 5u) {
                e.parentUuid = ScriptEntityUuid{UINT64_C(0x8800), static_cast<uint64_t>(i)};
                e.local.x = 16.0f;
                e.local.y = -10.0f;
            } else if ((i % 4u) == 3u) {
                // Intentionally offscreen to verify deterministic visibility culling.
                e.local.x = 2400.0f + static_cast<float>(i * 32u);
                e.local.y = 1800.0f + static_cast<float>(i * 16u);
            } else {
                e.local.x = 48.0f + static_cast<float>((i * 43u) % 520u);
                e.local.y = 40.0f + static_cast<float>((i * 29u) % 300u);
            }
            e.width = 20.0f;
            e.height = 18.0f;
            const Result<void> sp = world.QueueSpawnEntity(e);
            if (sp.IsErr()) {
                return sp;
            }
        }
        return Result<void>::Success();
    }

    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        ++fieldScore;
        observedUiState = world.QueryUiStateFeedback();
        const Action act = nextAction;
        nextAction = Action::Idle;
        switch (act) {
            case Action::Idle:
                return Result<void>::Success();
            case Action::SwitchTheme:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("theme.switch"), payload);
            case Action::SwitchThemeThenFailStep: {
                const Result<void> okTheme =
                    world.StageUiBindText(StringView("__nova_ui"), StringView("theme.switch"), payload);
                if (okTheme.IsErr()) {
                    return okTheme;
                }
                ScriptUiWindowCommand badClose{};
                badClose.kind = ScriptUiWindowCommandKind::Close;
                badClose.windowId = StringView("nonexistent_rollback_win");
                return world.StageUiWindowCommand(badClose);
            }
            case Action::EnqueueToast:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("toast.enqueue"), payload);
            case Action::SelectTab:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("tab.select"), payload);
            case Action::ConfirmPush:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("confirm.push"), payload);
            case Action::ConfirmDismiss:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("confirm.dismiss"), payload);
            case Action::VListCreate:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.create"), payload);
            case Action::VListScroll:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.scroll"), payload);
            case Action::VListScrollInvalidNan:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.scroll"),
                                             StringView("inv_10k|NaN"));
            case Action::ChatCreate:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("chat.create"), payload);
            case Action::ChatPush:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("chat.push"), payload);
            case Action::RichTextSet:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("richtext.set"), payload);
            case Action::TriggerFeelCommit: {
                Result<void> r = world.TriggerHitstop(0.20f);
                if (r.IsErr()) return r;
                r = world.SetTimeScale(0.5f);
                if (r.IsErr()) return r;
                return world.TriggerHapticsPulse(0u, 0.75f, 0.35f, 180u);
            }
            case Action::TriggerFeelThenScriptFault: {
                Result<void> r = world.TriggerHitstop(0.40f);
                if (r.IsErr()) return r;
                r = world.SetTimeScale(2.0f);
                if (r.IsErr()) return r;
                r = world.TriggerHapticsPulse(0u, 0.90f, 0.80f, 500u);
                if (r.IsErr()) return r;
                // Trigger an invalid feel call that latches a script fault so the whole step MUST roll back.
                return world.TriggerHitstop(-1.0f);
            }
            case Action::TriggerFeelThenPostSimUiFail: {
                Result<void> r = world.TriggerHitstop(0.35f);
                if (r.IsErr()) return r;
                r = world.SetTimeScale(0.25f);
                if (r.IsErr()) return r;
                r = world.TriggerHapticsPulse(0u, 0.85f, 0.50f, 400u);
                if (r.IsErr()) return r;
                // Fails AFTER FixedSimulate during SealFixedStep UI commit to verify post-simulate feel rollback.
                ScriptUiWindowCommand badClose{};
                badClose.kind = ScriptUiWindowCommandKind::Close;
                badClose.windowId = StringView("nonexistent_feel_rollback_win");
                return world.StageUiWindowCommand(badClose);
            }
            case Action::Core25FullStackCrossModuleMutate: {
                // Mutate Scene + Script persistent field + UI toast + TimeScale + Hitstop + Haptics in ONE step.
                const Result<int64_t> curScore = world.ReadFieldI64(BoundTypeGuid(), 201u, fieldScore);
                const int64_t baseScore = curScore.IsOk() ? curScore.Value() : fieldScore;
                Result<void> r = world.WriteFieldI64(BoundTypeGuid(), 201u, baseScore + 50);
                if (r.IsErr()) return r;
                ScriptSpawnEntityDesc tmp{};
                tmp.uuid = ScriptEntityUuid{UINT64_C(0x8825), 1u};
                tmp.local.x = 200.0f;
                tmp.local.y = 140.0f;
                tmp.width = 16.0f;
                tmp.height = 16.0f;
                r = world.QueueSpawnEntity(tmp);
                if (r.IsErr()) return r;
                r = world.StageUiBindText(StringView("__nova_ui"), StringView("toast.enqueue"),
                                          StringView("Core25|CORE-25 TX Toast|2.0|high|core25_tx"));
                if (r.IsErr()) return r;
                r = world.SetTimeScale(0.50f);
                if (r.IsErr()) return r;
                r = world.TriggerHitstop(0.125f);
                if (r.IsErr()) return r;
                return world.TriggerHapticsPulse(0u, 0.60f, 0.30f, 120u);
            }
        }
        return Result<void>::Success();
    }
};

struct ReloadCtx {
    FullStackScriptHost* host = nullptr;
    bool failValidate = false;
};

// Compute-capable NullDevice subclass for deterministic LiveVfxMultiNodeInstance GPU live-node verification.
class ComputeBridgeDevice final : public rhi::DeviceBase {
public:
    ComputeBridgeDevice(AllocatorContext allocator, const rhi::DeviceDesc& desc) noexcept
        : rhi::DeviceBase(allocator, MakeCaps(), desc) {}

private:
    static rhi::DeviceCaps MakeCaps() noexcept {
        rhi::DeviceCaps caps = rhi::NullDevice::NullCaps();
        caps.features = caps.features | rhi::Feature::Compute | rhi::Feature::StorageBuffer;
        return caps;
    }
};

struct MockLiveVfxGpuBackend {
    struct LeaseSlot {
        uint64_t leaseKey = 0u;
        uint32_t playGeneration = 0u;
        uint64_t deviceGeneration = 0u;
        rhi::TextureHandle texture{};
        Unique<Renderer2D> donorRenderer;
    };

    AllocatorContext allocator{};
    rhi::IDevice* device = nullptr;
    LeaseSlot slots[4]{};
    uint32_t prepares = 0u;
    uint32_t dispatches = 0u;
    uint32_t retires = 0u;
    uint32_t liveTextures = 0u;

    LeaseSlot* Find(uint64_t key, uint32_t playGen) noexcept {
        for (auto& s : slots) {
            if (s.leaseKey == key && s.playGeneration == playGen) {
                return &s;
            }
        }
        return nullptr;
    }

    LiveVfxBackend Bind() noexcept {
        LiveVfxBackend b{};
        b.context = this;
        b.supportsTimedTrail = true;
        b.prepare = [](void* ctx, const LiveVfxDispatch& req) noexcept -> Result<void> {
            auto& self = *static_cast<MockLiveVfxGpuBackend*>(ctx);
            ++self.prepares;
            if (self.device == nullptr || !self.allocator.IsValid() || req.instanceId == 0u ||
                req.textureSide == 0u || self.Find(req.instanceId, req.playGeneration) != nullptr) {
                return Error{ErrorCode::InvalidState, StringView("Wave8VfxGpu"), StringView("bad prepare"), 0u};
            }
            for (auto& s : self.slots) {
                if (s.leaseKey != 0u) continue;
                auto donor = MakeUnique<Renderer2D>(self.allocator);
                if (!donor) {
                    return Error{ErrorCode::OutOfMemory, StringView("Wave8VfxGpu"), StringView("donor OOM"), 0u};
                }
                Renderer2DConfig rcfg{};
                rcfg.allocator = self.allocator;
                rcfg.device = self.device;
                rcfg.width = req.textureSide;
                rcfg.height = req.textureSide;
                rcfg.createOffscreenTarget = true;
                auto init = donor->Initialize(rcfg);
                if (init.IsErr()) return init;
                render::Graphics2D emptyGfx;
                render::Batcher2D emptyBatcher;
                auto gi = emptyGfx.Initialize(self.allocator, 8u, 16u, 32u);
                if (gi.IsErr()) return gi;
                auto bi = emptyBatcher.Initialize(self.allocator, 8u, 16u, 32u);
                if (bi.IsErr()) return bi;
                emptyGfx.BeginFrame();
                donor->ConfigureGraphics(emptyGfx);
                auto rf = donor->RenderFrame(emptyGfx, emptyBatcher, rhi::ColorF{0.0f, 0.0f, 0.0f, 0.0f});
                if (rf.IsErr()) return rf;
                auto wi = self.device->WaitIdle();
                if (wi.IsErr()) return wi;

                s.leaseKey = req.instanceId;
                s.playGeneration = req.playGeneration;
                s.deviceGeneration = req.deviceGeneration;
                s.texture = donor->ColorTexture();
                s.donorRenderer = std::move(donor);
                ++self.liveTextures;
                return Result<void>::Success();
            }
            return Error{ErrorCode::OutOfCapacity, StringView("Wave8VfxGpu"), StringView("lease table full"), 0u};
        };
        b.dispatchDraw = [](void* ctx, const LiveVfxDispatch& req) noexcept -> Result<LiveVfxImage> {
            auto& self = *static_cast<MockLiveVfxGpuBackend*>(ctx);
            LeaseSlot* s = self.Find(req.instanceId, req.playGeneration);
            if (s == nullptr || s->deviceGeneration != req.deviceGeneration) {
                return Error{ErrorCode::StaleLease, StringView("Wave8VfxGpu"), StringView("stale dispatch"), 0u};
            }
            ++self.dispatches;
            LiveVfxImage img{};
            img.texture = s->texture;
            img.dispatchCount = 1u;
            img.drawCount = 1u;
            img.instanceId = req.instanceId;
            img.step = req.step;
            img.deviceGeneration = req.deviceGeneration;
            img.playGeneration = req.playGeneration;
            return Result<LiveVfxImage>::Success(img);
        };
        b.retire = [](void* ctx, uint64_t key, uint32_t playGen) noexcept {
            auto& self = *static_cast<MockLiveVfxGpuBackend*>(ctx);
            LeaseSlot* s = self.Find(key, playGen);
            if (s == nullptr || key == 0u) return;
            if (s->donorRenderer) {
                s->donorRenderer->Shutdown();
                s->donorRenderer.Reset();
                if (self.liveTextures > 0u) --self.liveTextures;
            }
            ++self.retires;
            s->leaseKey = 0u;
            s->playGeneration = 0u;
            s->deviceGeneration = 0u;
            s->texture = rhi::TextureHandle{};
        };
        return b;
    }
};

bool CookNef1Plan(AllocatorContext allocator, StringView json, bool includeComputeBurst,
                  Shared<vfx::Nef1Plan>& outPlan) noexcept {
    vfx::Nef1CompileRequest req{};
    req.verifyRoundTrip = true;
    vfx::Nef1TargetVariantSpec variants[5]{};
    uint32_t vCount = 0u;
    const uint64_t kMatA = UINT64_C(0xAB00000000000101);
    const uint64_t kMatB = UINT64_C(0xAB00000000000102);
    auto pushVar = [&](uint64_t matGuid, uint8_t outKind, uint8_t pathBit, uint32_t layoutId,
                       vfx::Sha256Digest digest, bool testRefl) noexcept {
        vfx::Nef1TargetVariantSpec sp{};
        sp.materialGuid = matGuid;
        sp.outputKind = outKind;
        sp.pathBit = pathBit;
        sp.layoutId = layoutId;
        sp.variantDigest = digest;
        sp.useTestReflectionDigest = testRefl;
        variants[vCount++] = sp;
    };
    pushVar(kMatA, static_cast<uint8_t>(vfx::Nef1OutputKind::Quad), vfx::Nef1Path_Cpu, 1u, {}, true);
    pushVar(kMatB, static_cast<uint8_t>(vfx::Nef1OutputKind::Quad), vfx::Nef1Path_Cpu, 1u, {}, true);
    pushVar(kMatB, static_cast<uint8_t>(vfx::Nef1OutputKind::Trail), vfx::Nef1Path_Cpu, 3u, {}, true);
    if (includeComputeBurst) {
        pushVar(kMatA, static_cast<uint8_t>(vfx::Nef1OutputKind::Quad), vfx::Nef1Path_Compute, vfx::kNef1BurstLayoutV1,
                vfx::Nef1BurstLayoutDigest(), false);
    }
    req.targetVariants = Span<const vfx::Nef1TargetVariantSpec>(variants, vCount);

    vfx::Nef1Diagnostic diag{};
    auto compiled = vfx::CompileEffectSourceToNef1(json, req, allocator, &diag);
    if (compiled.IsErr()) {
        return false;
    }
    auto decoded = vfx::ValidateAndReadNef1Envelope(compiled.Value().Nbl1Blob(), allocator,
                                                    &compiled.Value().EnvelopeSha256(), &diag);
    if (decoded.IsErr()) {
        return false;
    }
    outPlan = MakeShared<vfx::Nef1Plan>(allocator, std::move(decoded.Value()));
    return outPlan.IsValid();
}

// ============================================================================
// Subsystem Verification Helpers (strictly zero-STL)
// ============================================================================

bool VerifyC13ComplexTextAndStaticClusterApis(AllocatorContext alloc, uint32_t& outClusterCount) noexcept {
    // Mixed LTR Latin + combining acute accent ("e\u0301") + RTL Arabic ("مرحبا") + ZWJ color emoji ("👨‍👩‍👧")
    const char kMixedUtf8[] = "Cafe\xCC\x81 \xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 \xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7!";
    const StringView mixedView(kMixedUtf8, sizeof(kMixedUtf8) - 1u);

    const uint32_t kCombiningStart = 3u;
    const uint32_t kCombiningMid = 4u;
    const uint32_t kCombiningEnd = 6u;
    const uint32_t kZwjStart = 18u;
    const uint32_t kZwjMid = 24u;
    const uint32_t kZwjEnd = 36u;

    // 4a. C13 i18n::LayoutParagraph verification
    i18n::ParagraphLayoutOptions opts{};
    opts.baseDirection = i18n::TextDirection::Auto;
    opts.maxWidth = 0.0f;
    auto layoutRes = i18n::LayoutParagraph(alloc, mixedView, opts);
    OK(layoutRes);
    const i18n::ParagraphLayoutResult& layout = layoutRes.Value();

    // Honest uncertified assertion (docs/localization.md §6.1 / ADR boundary)
    CHECK(layout.certified == false);
    CHECK(layout.textByteLength == mixedView.Size());
    CHECK(layout.ClusterCount() >= 10u);
    CHECK(layout.VisualRunCount() >= 2u);
    outClusterCount = layout.ClusterCount();

    bool sawCombining = false;
    bool sawRtl = false;
    bool sawZwjEmoji = false;
    for (size_t i = 0u; i < layout.clusters.Size(); ++i) {
        const i18n::GraphemeClusterSpan& c = layout.clusters[i];
        if (c.HasFlag(i18n::ClusterFlags::HasCombiningMarks) && c.byteOffset == kCombiningStart &&
            c.ByteEnd() == kCombiningEnd) {
            sawCombining = true;
        }
        if (c.IsRtl()) {
            sawRtl = true;
        }
        if (c.HasFlag(i18n::ClusterFlags::HasZwj) && c.IsColorEmoji() && c.byteOffset == kZwjStart &&
            c.ByteEnd() == kZwjEnd) {
            sawZwjEmoji = true;
        }
    }
    CHECK(sawCombining && sawRtl && sawZwjEmoji);

    bool sawLtrRun = false;
    bool sawRtlRun = false;
    for (size_t i = 0u; i < layout.visualRuns.Size(); ++i) {
        if (layout.visualRuns[i].IsRtl()) {
            sawRtlRun = true;
        } else {
            sawLtrRun = true;
        }
    }
    CHECK(sawLtrRun && sawRtlRun);

    // Mid-cluster bytes MUST clamp to cluster boundaries without splitting combining marks or ZWJ emoji.
    CHECK(layout.ClampToClusterBoundary(kCombiningMid, false) == kCombiningStart);
    CHECK(layout.ClampToClusterBoundary(kCombiningMid, true) == kCombiningEnd);
    CHECK(layout.ClampToClusterBoundary(kZwjMid, false) == kZwjStart);
    CHECK(layout.ClampToClusterBoundary(kZwjMid, true) == kZwjEnd);

    const i18n::CaretPosition cAtZwj = layout.ResolveCaret(kZwjStart);
    const i18n::CaretPosition cAfterZwj = layout.MoveCaretLogical(cAtZwj, 1);
    CHECK(cAfterZwj.byteOffset == kZwjEnd);
    const i18n::CaretPosition cVisNext = layout.MoveCaretVisual(layout.ResolveCaret(0u), 1);
    CHECK(cVisNext.byteOffset > 0u);

    Array<i18n::SelectionRect> selRects(alloc);
    OK(layout.ComputeSelectionRects(i18n::SelectionRange{kCombiningStart, kZwjEnd}, selRects));
    CHECK(selRects.Size() >= 1u);

    // 4b. UiSystem static cluster-safe grapheme APIs on the exact same mixed string
    CHECK(ui::UiSystem::SnapToGraphemeBoundary(mixedView, kCombiningMid, false) == kCombiningStart);
    CHECK(ui::UiSystem::SnapToGraphemeBoundary(mixedView, kCombiningMid, true) == kCombiningEnd);
    CHECK(ui::UiSystem::NextGraphemeCluster(mixedView, kCombiningStart) == kCombiningEnd);
    CHECK(ui::UiSystem::PrevGraphemeCluster(mixedView, kCombiningEnd) == kCombiningStart);

    CHECK(ui::UiSystem::SnapToGraphemeBoundary(mixedView, kZwjMid, false) == kZwjStart);
    CHECK(ui::UiSystem::SnapToGraphemeBoundary(mixedView, kZwjMid, true) == kZwjEnd);
    CHECK(ui::UiSystem::NextGraphemeCluster(mixedView, kZwjStart) == kZwjEnd);
    CHECK(ui::UiSystem::PrevGraphemeCluster(mixedView, kZwjEnd) == kZwjStart);
    return true;
}

bool VerifyUiSystemLiveClusterCaretApis(AllocatorContext alloc, rhi::NullDevice& dev,
                                        uint32_t expectedClusterCount) noexcept {
    const char kMixedUtf8[] = "Cafe\xCC\x81 \xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 \xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7!";
    const StringView mixedView(kMixedUtf8, sizeof(kMixedUtf8) - 1u);
    const uint32_t kCombiningStart = 3u;
    const uint32_t kZwjStart = 18u;
    const uint32_t kZwjEnd = 36u;

    // Live UiSystem paragraph query + editable input cluster-safe caret navigation/deletion
    // (runs after Runtime2DApp::Shutdown because RmlUi holds a process-global singleton).
    render::Graphics2D uiGfx;
    OK(uiGfx.Initialize(alloc, 32u, 256u, 512u));
    ui::UiSystem uiSys;
    ui::UiSystemConfig uiCfg{};
    uiCfg.allocator = alloc;
    uiCfg.device = &dev;
    uiCfg.graphics2D = &uiGfx;
    OK(uiSys.Initialize(uiCfg));

    ui::UiTextLayoutRequest uiReq{};
    uiReq.pixelSize = 20;
    uiReq.direction = ui::UiTextDirection::Auto;
    ui::UiTextParagraphLayout uiLayout{};
    OK(uiSys.QueryParagraphLayout(mixedView, uiReq, alloc, uiLayout));
    // Honest uncertified assertion on both UiTextParagraphLayout and WebCanvas capability probe
    CHECK(uiLayout.certifiedShaping == false);
    CHECK(uiSys.GetWebCanvasTextCapabilities().certifiedShaping == false);
    CHECK(uiLayout.clusters.Size() == expectedClusterCount);
    CHECK(uiLayout.runs.Size() >= 2u);

    auto caretRes = uiSys.QueryLayoutCaret(uiLayout, kZwjStart);
    OK(caretRes);
    CHECK(caretRes.Value().byteOffset == kZwjStart);
    auto hitRes = uiSys.HitTestLayoutPoint(uiLayout, caretRes.Value().x + 1.0f, caretRes.Value().y + 4.0f);
    OK(hitRes);
    ui::UiRectF uiSelRects[8]{};
    auto selCountRes =
        uiSys.QueryLayoutSelectionRects(uiLayout, kCombiningStart, kZwjEnd, Span<ui::UiRectF>(uiSelRects, 8u));
    OK(selCountRes);
    CHECK(selCountRes.Value() >= 1u);

    // Editable input cluster-safe caret stepping & grapheme-atomic backspace (ZWJ + combining mark)
    auto ctxRes = uiSys.CreateContext(StringView("w8_text_ctx"), 400, 120, 1.0f);
    OK(ctxRes);
    const ui::UiContextHandle ctx = ctxRes.Value();
    constexpr const char* kInputDocRml =
        "<rml><head><title>Edit</title></head>"
        "<body style=\"position:absolute;left:0px;top:0px;width:400px;height:120px;\">"
        "<input id=\"chat_input\" type=\"text\" style=\"display:block;width:320px;height:36px;\"/>"
        "</body></rml>";
    auto docRes = uiSys.LoadDocumentFromMemory(ctx, StringView(kInputDocRml), StringView("w8_edit.rml"));
    OK(docRes);
    OK(uiSys.UpdateContext(ctx, 0.0));
    auto elemRes = uiSys.FindElementById(ctx, docRes.Value(), StringView("chat_input"));
    OK(elemRes);
    OK(uiSys.FocusElement(elemRes.Value()));
    CHECK(uiSys.WantsTextInput(ctx));

    // Insert "e\u0301" + ZWJ emoji ("👨‍👩‍👧") -> 2 grapheme clusters total (3 + 18 = 21 bytes)
    const char kEditSample[] = "e\xCC\x81\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7";
    const StringView editView(kEditSample, sizeof(kEditSample) - 1u);
    CHECK(editView.Size() == 21u);
    OK(uiSys.ProcessTextInput(ctx, editView, 1u));

    // Move caret backward by 1 cluster -> lands cleanly at byte 3 (start of ZWJ emoji, end of "e\u0301")
    auto selPrev = uiSys.MoveTextCaret(ctx, ui::UiCaretMove::PrevCluster, false);
    OK(selPrev);
    CHECK(selPrev.Value().focusByte == 3u);
    // Move forward by 1 cluster -> lands cleanly at byte 21
    auto selNext = uiSys.MoveTextCaret(ctx, ui::UiCaretMove::NextCluster, false);
    OK(selNext);
    CHECK(selNext.Value().focusByte == 21u);
    // Delete backward 1 cluster -> removes ENTIRE 18-byte ZWJ emoji atomically, leaving exact 3-byte "e\u0301"!
    auto delRes = uiSys.DeleteTextBackward(ctx, false);
    OK(delRes);
    CHECK(delRes.Value() == true);
    char editBuf[64]{};
    auto readRes = uiSys.GetEditableText(ctx, Span<char>(editBuf, sizeof(editBuf)));
    OK(readRes);
    CHECK(readRes.Value() == 3u && memcmp(editBuf, "e\xCC\x81", 3u) == 0);

    OK(uiSys.CloseDocument(ctx, docRes.Value()));
    OK(uiSys.DestroyContext(ctx));
    uiSys.Shutdown();
    dev.CompleteAllSubmissions();
    return true;
}

bool VerifyMultiNodeVfxOverridesRollbackAndTelemetry(AllocatorContext alloc) noexcept {
    static_assert(sizeof(vfx::analytic::AnalyticFrameUniforms) == 128u);
    static_assert(sizeof(vfx::compute::ComputeSimUniformsGpu) == 128u);
    static_assert(sizeof(vfx::compute::ComputeDrawUniformsGpu) == 96u);

    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Null;
    dd.uploadRingBytes = 4u * 1024u * 1024u;
    ComputeBridgeDevice vfxDev(alloc, dd);
    CHECK(vfxDev.IsInitialized());

    Renderer2D renderer;
    Renderer2DConfig rcfg{};
    rcfg.allocator = alloc;
    rcfg.device = &vfxDev;
    rcfg.width = 640u;
    rcfg.height = 384u;
    rcfg.createOffscreenTarget = true;
    OK(renderer.Initialize(rcfg));

    Shared<vfx::Nef1Plan> multiPlan;
    Shared<vfx::Nef1Plan> gpuBurstPlan;
    CHECK(CookNef1Plan(alloc, StringView(kMultiNodeEffectJson), false, multiPlan));
    CHECK(CookNef1Plan(alloc, StringView(kSingleBurstEffectJson), true, gpuBurstPlan));

    MockLiveVfxGpuBackend mockGpu{};
    mockGpu.allocator = alloc;
    mockGpu.device = &vfxDev;
    const LiveVfxBackend gpuBackend = mockGpu.Bind();

    LiveVfxMultiNodeStartDesc start{};
    start.plan = multiPlan;
    start.worldKey = 88u;
    start.instanceId = 808u;
    start.playGeneration = 5u;
    start.requestedMode = vfx::Nef1SimMode::Auto;
    start.vfxCaps.deviceCaps = vfxDev.GetCaps();
    start.initialSocket = LiveVfxSocketTransform{81u, Vec2(200.0f, 160.0f), 0.0f, Vec2(1.0f, 1.0f), false};
    start.computeEnabled = true;

    LiveVfxMultiNodeInstance fx;
    OK(fx.Start(alloc, start, gpuBackend, renderer));
    OK(fx.AttachGpuLiveNode(gpuBurstPlan, gpuBackend, renderer, false));
    OK(fx.AdvanceSteps(6u)); // 6 steps at 60 Hz => age 0.10 s
    OK(fx.PrepareFrame(gpuBackend, renderer));

    // Unified flipbook + velocity-stretch + tint override bundle across CPU / Analytic / Compute
    LiveVfxUnifiedOverrideConfig unified{};
    unified.tintColorRGBA = 0xCC4488EEu;
    unified.emissionRateScale = 1.5f;
    unified.uniformScale = 2.0f;
    unified.simSpace = VfxSimSpaceOverride::ForceWorld;
    unified.stretch.mode = VfxQuadAlignmentMode::VelocityStretched;
    unified.stretch.velocityStretchScale = 0.5f;
    unified.stretch.lengthScale = 1.0f;
    unified.stretch.minStretchRatio = 1.0f;
    unified.stretch.maxStretchRatio = 12.0f;
    unified.flipbook.cols = 4u;
    unified.flipbook.rows = 2u;
    unified.flipbook.frameCount = 6u;
    unified.flipbook.startFrame = 1u;
    unified.flipbook.fps = 20.0f; // 0.10s * 20fps = frame 2 -> cell 3 -> u=[0.75,1.0], v=[0.0,0.5]
    unified.flipbook.loop = true;
    unified.flipbook.useFps = true;
    unified.flipbook.randomStart = false;

    const uint64_t revBefore = fx.OverrideRevision();
    OK(fx.ApplyUnifiedOverrides(unified));
    CHECK(fx.OverrideRevision() == revBefore + 1u);
    CHECK(!fx.HasStagedOverrides());
    OK(fx.PrepareFrame(gpuBackend, renderer));

    // Verify CPU prepared quad for Node 1 matches flipbook + stretch + tint
    const Span<const LiveVfxPreparedQuad> quads = fx.PreparedQuads();
    bool foundNode1 = false;
    LiveVfxPreparedQuad q1{};
    for (size_t i = 0u; i < quads.Size(); ++i) {
        if (quads[i].nodeRow == 1u) {
            q1 = quads[i];
            foundNode1 = true;
            break;
        }
    }
    CHECK(foundNode1);
    CHECK(q1.isStretched && q1.hasFlipbook && q1.flipbookFrame == 2u);
    CHECK(fabsf(q1.size.x - 60.0f) < 1e-3f && fabsf(q1.size.y - 12.0f) < 1e-3f);
    CHECK(fabsf(q1.uvMin.x - 0.75f) < 1e-6f && fabsf(q1.uvMax.x - 1.0f) < 1e-6f);
    CHECK(fabsf(q1.uvMin.y - 0.0f) < 1e-6f && fabsf(q1.uvMax.y - 0.5f) < 1e-6f);
    CHECK(q1.colorRGBA == unified.tintColorRGBA);

    // Verify Analytic 128B & Compute 128B/96B uniform snapshots match CPU identically
    const LiveVfxNodeUniformSnapshot* snap1 = fx.TryGetNodeUniformSnapshot(1u);
    CHECK(snap1 != nullptr && snap1->emitterId == 20u);
    CHECK((vfx::analytic::GetAnalyticFeatureFlags(snap1->analyticUniforms) &
           vfx::analytic::AnalyticFeature_VelocityStretch) != 0u);
    CHECK(snap1->computeSimUniforms.tintColorRGBA == unified.tintColorRGBA);
    CHECK(snap1->computeDrawUniforms.tintColorRGBA == unified.tintColorRGBA);
    CHECK((snap1->computeDrawUniforms.drawFeatureFlags & vfx::compute::ComputeDrawFeature_Flipbook) != 0u);
    CHECK((snap1->computeDrawUniforms.drawFeatureFlags & vfx::compute::ComputeDrawFeature_VelocityStretch) != 0u);

    // Rollback on invalid overrides (pre-staged tint + NaN uniformScale + invalid flipbook grid)
    const uint64_t revGood = fx.OverrideRevision();
    const uint64_t fpGood = fx.PreparedContentFingerprint();
    const LiveVfxNodeUniformSnapshot snapBeforeBad = *snap1;

    OK(fx.StageTint(0x11223344u));
    CHECK(fx.HasStagedOverrides());
    LiveVfxUnifiedOverrideConfig badNan = unified;
    badNan.uniformScale = NAN;
    CHECK(fx.ApplyUnifiedOverrides(badNan).Code() == ErrorCode::InvalidArgument);
    CHECK(!fx.HasStagedOverrides());

    LiveVfxUnifiedOverrideConfig badGrid = unified;
    badGrid.flipbook.cols = 0u;
    CHECK(fx.ApplyUnifiedOverrides(badGrid).Code() == ErrorCode::InvalidArgument);

    CHECK(fx.OverrideRevision() == revGood);
    CHECK(fx.CommittedTintRGBA() == unified.tintColorRGBA);
    CHECK(fx.PreparedContentFingerprint() == fpGood);
    CHECK(memcmp(&snapBeforeBad.computeDrawUniforms, &fx.TryGetNodeUniformSnapshot(1u)->computeDrawUniforms,
                 sizeof(vfx::compute::ComputeDrawUniformsGpu)) == 0);

    // Execution telemetry check
    const VfxInstanceExecutionTelemetry tel = fx.QueryTelemetry(1u);
    CHECK(tel.worldKey == 88u && tel.instanceId == 808u && tel.playGeneration == 5u);
    CHECK(tel.isHybridMultiNode && tel.totalNodeCount == 5u);
    CHECK(tel.gpuNodeCount == 1u && tel.cpuNodeCount == 4u);
    CHECK(tel.stretchedBillboardOutputCount >= 2u && tel.trailOutputCount == 1u && tel.gpuImageOutputCount == 1u);
    CHECK(tel.committedStep == 6u && !tel.deviceLost);

    fx.Shutdown();
    CHECK(mockGpu.prepares == mockGpu.retires && mockGpu.liveTextures == 0u);
    renderer.Shutdown();
    CHECK(vfxDev.WaitIdle().IsOk());
    return true;
}

[[nodiscard]] StringName InternOrEmpty(ClassDB& db, const char* s) noexcept {
    const Result<StringName> r = db.InternName(StringView(s));
    return r.IsOk() ? r.Value() : StringName{};
}

bool PushProp(TypeInfo& type, const PropertyInfo& prop) noexcept {
    return type.properties.Reserve(type.properties.Size() + 1u) && type.properties.TryPushBack(prop);
}

bool VerifyC19SchemaEvolutionAndMigration(AllocatorContext alloc) noexcept {
    ClassDB v1(alloc);
    ClassDB v2Additive(alloc);
    ClassDB v2Breaking(alloc);

    // Build v1 schema: PlayerProfile(hp: Int64, level: Int64)
    {
        TypeInfo t{};
        t.typeGuid = 9001u;
        t.name = InternOrEmpty(v1, "PlayerProfile");
        t.schemaVersion = 1u;
        t.semanticVersion = SchemaSemVer{1u, 0u, 0u};
        t.compatibilityPolicy = CompatibilityPolicy::StrictAliasRequired;
        t.size = 64u;
        t.alignment = 8u;
        t.properties = Array<PropertyInfo>(alloc);
        t.methods = Array<MethodInfo>(alloc);
        t.signals = Array<SignalInfo>(alloc);
        t.tombstoneFieldIds = Array<uint64_t>(alloc);

        PropertyInfo hp{};
        hp.stableFieldId = 10u;
        hp.name = InternOrEmpty(v1, "hp");
        hp.variantType = VariantType::Int64;
        hp.flags = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save;
        hp.defaultValue = Variant::FromInt64(100);
        CHECK(PushProp(t, hp));

        PropertyInfo level{};
        level.stableFieldId = 20u;
        level.name = InternOrEmpty(v1, "level");
        level.variantType = VariantType::Int64;
        level.flags = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save;
        level.defaultValue = Variant::FromInt64(1);
        CHECK(PushProp(t, level));

        OK(v1.RegisterType(t));
        OK(v1.Freeze());
    }

    // Build v2 additive schema: rename hp -> health_points (alias "hp") + add "title" ("rookie") + "spawn_pos" (4, 8)
    {
        TypeInfo t{};
        t.typeGuid = 9001u;
        t.name = InternOrEmpty(v2Additive, "PlayerProfile");
        t.schemaVersion = 2u;
        t.semanticVersion = SchemaSemVer{1u, 1u, 0u};
        t.compatibilityPolicy = CompatibilityPolicy::StrictAliasRequired;
        t.size = 96u;
        t.alignment = 8u;
        t.properties = Array<PropertyInfo>(alloc);
        t.methods = Array<MethodInfo>(alloc);
        t.signals = Array<SignalInfo>(alloc);
        t.tombstoneFieldIds = Array<uint64_t>(alloc);

        PropertyInfo hp{};
        hp.stableFieldId = 10u;
        hp.name = InternOrEmpty(v2Additive, "health_points");
        hp.variantType = VariantType::Int64;
        hp.flags = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save | PropertyFlags::Observe;
        hp.defaultValue = Variant::FromInt64(100);
        hp.evolution.introducedInVersion = 1u;
        CHECK(hp.evolution.TryAddAlias(InternOrEmpty(v2Additive, "hp")));
        CHECK(PushProp(t, hp));

        PropertyInfo level{};
        level.stableFieldId = 20u;
        level.name = InternOrEmpty(v2Additive, "level");
        level.variantType = VariantType::Int64;
        level.flags = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save;
        level.defaultValue = Variant::FromInt64(1);
        level.evolution.introducedInVersion = 1u;
        CHECK(PushProp(t, level));

        Variant defaultTitle;
        CHECK(defaultTitle.TrySetString(alloc, StringView("rookie")));
        PropertyInfo title{};
        title.stableFieldId = 30u;
        title.name = InternOrEmpty(v2Additive, "title");
        title.variantType = VariantType::String;
        title.flags = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save;
        title.defaultValue = defaultTitle;
        title.evolution.introducedInVersion = 2u;
        CHECK(PushProp(t, title));

        PropertyInfo spawn{};
        spawn.stableFieldId = 40u;
        spawn.name = InternOrEmpty(v2Additive, "spawn_pos");
        spawn.variantType = VariantType::Vec2;
        spawn.flags = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save;
        spawn.defaultValue = Variant::FromVec2(Vec2(4.0f, 8.0f));
        spawn.evolution.introducedInVersion = 2u;
        CHECK(PushProp(t, spawn));

        OK(v2Additive.RegisterType(t));
        OK(v2Additive.Freeze());
    }

    // Build v2 breaking schema: narrows hp Int64 -> Bool AND drops level without tombstone!
    {
        TypeInfo t{};
        t.typeGuid = 9001u;
        t.name = InternOrEmpty(v2Breaking, "PlayerProfile");
        t.schemaVersion = 2u;
        t.semanticVersion = SchemaSemVer{1u, 1u, 0u};
        t.compatibilityPolicy = CompatibilityPolicy::StrictBackward;
        t.size = 32u;
        t.alignment = 8u;
        t.properties = Array<PropertyInfo>(alloc);
        t.methods = Array<MethodInfo>(alloc);
        t.signals = Array<SignalInfo>(alloc);
        t.tombstoneFieldIds = Array<uint64_t>(alloc);

        PropertyInfo hpNarrow{};
        hpNarrow.stableFieldId = 10u;
        hpNarrow.name = InternOrEmpty(v2Breaking, "hp");
        hpNarrow.variantType = VariantType::Bool;
        hpNarrow.flags = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save;
        hpNarrow.defaultValue = Variant::FromBool(true);
        CHECK(PushProp(t, hpNarrow));

        OK(v2Breaking.RegisterType(t));
        OK(v2Breaking.Freeze());
    }

    // 6a. CompareSchemas: additive compatible vs breaking rejected
    auto addDiffRes = CompareSchemas(v1, v2Additive, CompatibilityPolicy::StrictAliasRequired, alloc);
    OK(addDiffRes);
    CHECK(addDiffRes.Value().isCompatible && !addDiffRes.Value().HasBreakingChanges());
    bool sawAliasRename = false;
    bool sawTitleAdded = false;
    for (size_t i = 0u; i < addDiffRes.Value().entries.Size(); ++i) {
        const SchemaDiffEntry& e = addDiffRes.Value().entries[i];
        if (e.kind == SchemaChangeKind::PropertyRenamedWithAlias && e.stableFieldId == 10u) {
            sawAliasRename = true;
        }
        if (e.kind == SchemaChangeKind::PropertyAdded && e.stableFieldId == 30u) {
            sawTitleAdded = true;
        }
    }
    CHECK(sawAliasRename && sawTitleAdded);

    auto breakDiffRes = CompareSchemas(v1, v2Breaking, CompatibilityPolicy::StrictBackward, alloc);
    OK(breakDiffRes);
    CHECK(!breakDiffRes.Value().isCompatible && breakDiffRes.Value().HasBreakingChanges());
    CHECK(breakDiffRes.Value().breakingCount >= 2u);

    // 6b. MigrateRecord: alias rename ("hp" -> "health_points") + default hydration ("title", "spawn_pos")
    PropertyBag bag(alloc);
    bag.typeGuid = 9001u;
    bag.schemaVersion = 1u;
    bag.semanticVersion = SchemaSemVer{1u, 0u, 0u};
    OK(bag.SetByName(StringView("hp"), Variant::FromInt64(88)));
    OK(bag.SetByName(StringView("level"), Variant::FromInt64(7)));

    MigrationReport migReport{};
    OK(MigrateRecord(v1, v2Additive, bag, migReport, CompatibilityPolicy::StrictAliasRequired));
    CHECK(!migReport.rolledBack);
    CHECK(migReport.fieldsRenamed == 1u && migReport.fieldsPreserved == 1u && migReport.fieldsHydrated == 2u);
    CHECK(bag.schemaVersion == 2u && bag.Count() == 4u);

    const PropertyBagEntry* hpMigrated = bag.FindByName(StringView("health_points"));
    int64_t hpVal = 0;
    CHECK(hpMigrated != nullptr && hpMigrated->stableFieldId == 10u && hpMigrated->value.TryGetInt64(hpVal) &&
          hpVal == 88);
    CHECK(bag.FindByName(StringView("hp")) == nullptr);
    const PropertyBagEntry* titleHydrated = bag.FindById(30u);
    CHECK(titleHydrated != nullptr && titleHydrated->value.AsStringView() == StringView("rookie"));
    const PropertyBagEntry* spawnHydrated = bag.FindById(40u);
    Vec2 spawnVal{};
    CHECK(spawnHydrated != nullptr && spawnHydrated->value.TryGetVec2(spawnVal) &&
          fabsf(spawnVal.x - 4.0f) < 1e-6f && fabsf(spawnVal.y - 8.0f) < 1e-6f);

    // 6c. Breaking-change migration rejection preserves original bag intact
    PropertyBag breakingBag(alloc);
    breakingBag.typeGuid = 9001u;
    breakingBag.schemaVersion = 1u;
    breakingBag.semanticVersion = SchemaSemVer{1u, 0u, 0u};
    OK(breakingBag.SetById(10u, StringView("hp"), Variant::FromInt64(50)));
    OK(breakingBag.SetById(20u, StringView("level"), Variant::FromInt64(3)));
    auto snapshotRes = breakingBag.TryClone(alloc);
    OK(snapshotRes);

    MigrationReport breakMigReport{};
    const Result<void> breakRes =
        MigrateRecord(v1, v2Breaking, breakingBag, breakMigReport, CompatibilityPolicy::StrictBackward);
    CHECK(breakRes.IsErr() && breakMigReport.rolledBack);
    CHECK(breakingBag.Equals(snapshotRes.Value()));
    return true;
}

// ============================================================================
// Wave 9 & Wave 10 Full-Stack Subsystem Verifiers (strictly zero-STL)
// ============================================================================

bool VerifyWave9SceneSpatialAndPrefabBatchRollback(AllocatorContext alloc) noexcept {
    WorldManager wm(alloc, UINT64_C(0x9001), 1u);
    auto wkRes = wm.Create(64u);
    OK(wkRes);
    SceneWorld* world = wm.Find(wkRes.Value());
    CHECK(world != nullptr);
    OK(world->Reserve2DComponents(64u));

    // Spawn 5 entities at known world positions with layer/flag metadata & bounds.
    struct Spec {
        uint64_t uuidLow;
        float x;
        float y;
        uint32_t layer;
        uint32_t flags;
        bool active;
    };
    const Spec specs[5] = {
        {50u, 100.0f, 100.0f, 0x1u, 0x01u, true},
        {20u, 120.0f, 105.0f, 0x1u, 0x02u, true},
        {30u, 150.0f, 110.0f, 0x2u, 0x01u, true},
        {40u, 500.0f, 500.0f, 0x1u, 0x01u, true},
        {10u, 110.0f, 102.0f, 0x1u, 0x01u, false}, // inactive
    };
    EntityHandle handles[5]{};
    for (size_t i = 0u; i < 5u; ++i) {
        Transform2D tr = Transform2D::Identity();
        tr.m02 = specs[i].x;
        tr.m12 = specs[i].y;
        auto hRes = world->Spawn(EntityUUID{UINT64_C(0x9000), specs[i].uuidLow}, Attributes{}, tr);
        OK(hRes);
        handles[i] = hRes.Value();
        MetaComponent meta{};
        meta.layerMask = specs[i].layer;
        meta.flags = specs[i].flags;
        meta.active = specs[i].active;
        OK(world->SetMeta(handles[i], meta));
        EntityPropsComponent props{};
        props.width = 16.0f;
        props.height = 16.0f;
        OK(world->SetEntityProps(handles[i], props));
    }
    OK(world->Refresh());

    // 1. QueryEntitiesInRect: canonical EntityUUID ordering + activeOnly + truncation.
    EntityHandle rectHits[4]{};
    SpatialQueryFilter filter{};
    filter.layerMask = 0x3u;
    filter.activeOnly = true;
    auto rectRes = world->QueryEntitiesInRect(Rect2(Vec2(80.0f, 80.0f), Vec2(90.0f, 60.0f)),
                                              Span<EntityHandle>(rectHits, 4u), filter);
    OK(rectRes);
    CHECK(rectRes.Value().totalMatched == 3u && rectRes.Value().written == 3u && !rectRes.Value().truncated);
    // Canonical UUID order: low=20, 30, 50 (inactive low=10 excluded, far low=40 excluded).
    CHECK(world->Id(rectHits[0]).low == 20u);
    CHECK(world->Id(rectHits[1]).low == 30u);
    CHECK(world->Id(rectHits[2]).low == 50u);

    // Bounded output buffer truncates cleanly while reporting exact totalMatched.
    EntityHandle smallBuf[2]{};
    auto truncRes = world->QueryEntitiesInRect(Rect2(Vec2(80.0f, 80.0f), Vec2(90.0f, 60.0f)),
                                               Span<EntityHandle>(smallBuf, 2u), filter);
    OK(truncRes);
    CHECK(truncRes.Value().written == 2u && truncRes.Value().totalMatched == 3u && truncRes.Value().truncated);

    // 2. QueryEntitiesInRadius with layer mask & self-exclusion.
    SpatialQueryFilter radFilter{};
    radFilter.layerMask = 0x1u;
    radFilter.activeOnly = true;
    radFilter.exclude = handles[0]; // exclude low=50 at (100,100)
    EntityHandle radHits[4]{};
    auto radRes = world->QueryEntitiesInRadius(Vec2(100.0f, 100.0f), 40.0f, Span<EntityHandle>(radHits, 4u), radFilter);
    OK(radRes);
    CHECK(radRes.Value().totalMatched == 1u && radRes.Value().written == 1u);
    CHECK(world->Id(radHits[0]).low == 20u);

    // 3. FindNearestEntity within maxRadius.
    SpatialQueryFilter nearFilter{};
    nearFilter.layerMask = 0x3u;
    nearFilter.activeOnly = true;
    auto nearRes = world->FindNearestEntity(Vec2(118.0f, 104.0f), 100.0f, nearFilter);
    OK(nearRes);
    CHECK(nearRes.Value().HasValue());
    CHECK(nearRes.Value().Value().id.low == 20u);
    CHECK(nearRes.Value().Value().distanceSquared < 10.0f);

    // 4. Transactional SpawnPrefabBatch: success + atomic rollback on mid-batch failure.
    scene::PrefabLibrary lib(alloc);
    {
        scene::PrefabAsset asset(alloc, 901u, 1u);
        CHECK(asset.name.TryAssign("squad_unit"));
        scene::PrefabNode root(alloc);
        root.nodeId = 1u;
        CHECK(root.name.TryAssign("unit_root"));
        root.local = Transform2D::Identity();
        OK(asset.AddNode(std::move(root)));

        scene::PrefabNode child(alloc);
        child.nodeId = 2u;
        child.parentNodeId = 1u;
        CHECK(child.name.TryAssign("unit_weapon"));
        child.local = Transform2D::Identity();
        child.local.m02 = 12.0f;
        OK(asset.AddNode(std::move(child)));
        OK(lib.Register(std::move(asset)));
    }

    const uint32_t aliveBeforeBatch = world->Entities().AliveCount();
    Transform2D posA = Transform2D::Identity();
    posA.m02 = 220.0f;
    posA.m12 = 100.0f;
    Transform2D posB = Transform2D::Identity();
    posB.m02 = 260.0f;
    posB.m12 = 100.0f;

    scene::PrefabBatchSpawnItem okItems[2]{};
    okItems[0].prefabId = 901u;
    okItems[0].instanceId = 1u;
    okItems[0].uuidSalt = 101u;
    okItems[0].rootTransform = Optional<Transform2D>(posA);
    okItems[1].prefabId = 901u;
    okItems[1].instanceId = 2u;
    okItems[1].uuidSalt = 102u;
    okItems[1].rootTransform = Optional<Transform2D>(posB);

    scene::PrefabReport okReport(alloc);
    auto batchOk = scene::SpawnPrefabBatch(*world, lib, Span<const scene::PrefabBatchSpawnItem>(okItems, 2u), &okReport);
    OK(batchOk);
    CHECK(batchOk.Value().Size() == 2u && !okReport.rolledBack);
    CHECK(world->Entities().AliveCount() == aliveBeforeBatch + 4u);

    // 4a. Pre-validation rejection (2nd item references nonexistent prefab 9999) leaves world untouched.
    const uint32_t aliveBeforeFail = world->Entities().AliveCount();
    scene::PrefabBatchSpawnItem badItems[2]{};
    badItems[0].prefabId = 901u;
    badItems[0].instanceId = 3u;
    badItems[0].uuidSalt = 103u;
    badItems[1].prefabId = 9999u; // missing!
    badItems[1].instanceId = 4u;
    badItems[1].uuidSalt = 104u;

    scene::PrefabReport failReport(alloc);
    auto batchFail =
        scene::SpawnPrefabBatch(*world, lib, Span<const scene::PrefabBatchSpawnItem>(badItems, 2u), &failReport);
    CHECK(batchFail.IsErr() && !failReport.conflicts.IsEmpty() &&
          failReport.conflicts[0].reason == scene::PrefabConflictReason::MissingPrefab);
    CHECK(world->Entities().AliveCount() == aliveBeforeFail);

    // 4b. Mid-commit Refresh() transform overflow on 2nd item rolls back ALL spawned entities atomically!
    Transform2D overflowRoot = Transform2D::Identity();
    overflowRoot.m00 = 1.0e38f;
    overflowRoot.m11 = 1.0e38f;
    scene::PrefabBatchSpawnItem overflowItems[2]{};
    overflowItems[0].prefabId = 901u;
    overflowItems[0].instanceId = 5u;
    overflowItems[0].uuidSalt = 105u;
    overflowItems[0].rootTransform = Optional<Transform2D>(posA);
    overflowItems[1].prefabId = 901u;
    overflowItems[1].instanceId = 6u;
    overflowItems[1].uuidSalt = 106u;
    overflowItems[1].rootTransform = Optional<Transform2D>(overflowRoot);

    scene::PrefabReport overflowReport(alloc);
    auto batchOverflow = scene::SpawnPrefabBatch(
        *world, lib, Span<const scene::PrefabBatchSpawnItem>(overflowItems, 2u), &overflowReport);
    CHECK(batchOverflow.IsErr() && overflowReport.rolledBack && overflowReport.rolledBackEntities == 4u);
    CHECK(world->Entities().AliveCount() == aliveBeforeFail);

    OK(wm.Stop(wkRes.Value()));
    return true;
}

bool VerifyWave9Camera2DTraumaBoundsAndPixelSnap() noexcept {
    camera::Camera2DSystem camSys;
    camera::ScreenAdapterConfig adapterCfg{};
    adapterCfg.designWidth = 320.0f;
    adapterCfg.designHeight = 180.0f;
    adapterCfg.scaleMode = camera::ScaleMode::Expand;
    OK(camSys.RegisterViewport(1u, adapterCfg));
    camera::SurfaceMetrics metrics{};
    metrics.logicalWidth = 640u;
    metrics.logicalHeight = 360u;
    metrics.rawDpr = 2.0f;
    OK(camSys.CommitSurfaceMetrics(1u, metrics));

    camera::Follow2DConfig followCfg{};
    followCfg.dampingTauSeconds = 0.1f;
    followCfg.SetDeadzoneRect(Rect2(Vec2(-16.0f, -12.0f), Vec2(32.0f, 24.0f)));
    camera::Shake2DConfig shakeCfg{};
    shakeCfg.maxOffsetX = 18.0f;
    shakeCfg.maxOffsetY = 14.0f;
    shakeCfg.maxRotationRadians = 0.08f;
    shakeCfg.traumaDecayPerSecond = 1.0f;
    shakeCfg.frequencyHz = 20.0f;
    shakeCfg.traumaCurve = camera::TraumaCurve::Cubic;
    shakeCfg.reducedMotion = false;
    OK(camSys.ConfigureController(1u, followCfg, shakeCfg));

    // World bounds [0..1000] x [0..600] + pixel-perfect snap at 16 PPU.
    const Rect2 worldBounds(Vec2(0.0f, 0.0f), Vec2(1000.0f, 600.0f));
    OK(camSys.SetWorldBounds(1u, worldBounds, true));
    OK(camSys.SetPixelSnap(1u, true, 16.0f));

    // Teleport near left/top edge: bounds clamping keeps camera view strictly inside worldBounds.
    OK(camSys.TeleportCamera(1u, Vec2(20.0f, 15.0f)));
    OK(camSys.AddTrauma(1u, 0.8f, 42u));
    OK(camSys.StepControllerFixedTick(1u, 1.0f / 60.0f));
    OK(camSys.StepVisualFrame(1u, 0.5f, 1.0f / 60.0f));

    auto snapRes = camSys.GetSnapshot(1u);
    OK(snapRes);
    const camera::Camera2DSnapshot& s = snapRes.Value();
    CHECK(s.valid && s.fixedState.clampToBounds && s.fixedState.pixelSnap);
    // Half-view at zoom=1 for 320x180 is (160, 90), so clamped center >= (160, 90).
    CHECK(s.fixedState.position.x >= 160.0f - 1e-3f && s.fixedState.position.y >= 90.0f - 1e-3f);
    // Cubic trauma curve: intensity == trauma^3.
    const float expectedCubic = s.shake.trauma * s.shake.trauma * s.shake.trauma;
    CHECK(s.shake.trauma > 0.7f && fabsf(s.shake.intensity - expectedCubic) < 1e-5f);
    CHECK(fabsf(s.shake.offset.x) > 0.0f || fabsf(s.shake.offset.y) > 0.0f);
    // Shake-safe bounds: visual camera center MUST NOT cross outside [160..840] x [90..510].
    CHECK(s.visualState.position.x >= 160.0f - 1e-2f && s.visualState.position.x <= 840.0f + 1e-2f);
    CHECK(s.visualState.position.y >= 90.0f - 1e-2f && s.visualState.position.y <= 510.0f + 1e-2f);

    // Pixel grid snap check (16 PPU -> step 0.0625).
    auto snappedRes = camera::SnapPositionToPixelGrid(Vec2(10.03f, 20.09f), 16.0f);
    OK(snappedRes);
    CHECK(fabsf(snappedRes.Value().x - 10.0f) < 1e-5f);
    CHECK(fabsf(snappedRes.Value().y - 20.0625f) < 1e-5f);

    // Pause-safety (visual dt == 0 -> zero trauma decay) & ReducedMotion accessibility guardrail.
    const float traumaBeforePause = s.shake.trauma;
    OK(camSys.StepVisualFrame(1u, 0.5f, 0.0f));
    CHECK(fabsf(camSys.GetSnapshot(1u).Value().shake.trauma - traumaBeforePause) < 1e-6f);

    OK(camSys.SetReducedMotion(1u, true));
    OK(camSys.StepVisualFrame(1u, 0.5f, 1.0f / 60.0f));
    const camera::Camera2DSnapshot sReduced = camSys.GetSnapshot(1u).Value();
    CHECK(sReduced.shake.intensity == 0.0f && sReduced.shake.offset.x == 0.0f && sReduced.shake.offset.y == 0.0f);
    return true;
}

bool VerifyWave9TweenSequenceCubicBezierAndYoyo(AllocatorContext alloc) noexcept {
    // 1. Direct cubic-bezier evaluator + fail-closed invalid control points.
    const tween::CubicBezierEaseParams easeBezier{0.25, 0.1, 0.25, 1.0};
    auto midRes = tween::EvaluateCubicBezierEase(easeBezier, 0.5);
    OK(midRes);
    CHECK(midRes.Value() > 0.75 && midRes.Value() < 0.85);
    CHECK(tween::EvaluateCubicBezierEase(-0.1, 0.0, 0.5, 1.0, 0.5).IsErr());

    // 2. Composed TweenSequencePlan (CubicBezier + Join + Interval + Append + Marker) + Yoyo/PingPong in TweenEngine.
    struct MockBridge final : tween::IPropertyBridge {
        float x = 0.0f;
        float alpha = 1.0f;
        ErrorCode ValidateTarget(const tween::PropertyBindingKey&) const noexcept override { return ErrorCode::Ok; }
        ErrorCode ReadAbsolute(const tween::PropertyBindingKey& b, tween::PropertyValue& out) const noexcept override {
            out = tween::PropertyValue::Scalar(b.fieldId == 1u ? x : alpha);
            return ErrorCode::Ok;
        }
        ErrorCode ApplyWrites(Span<const tween::PropertyWriteItem> writes) noexcept override {
            for (size_t i = 0u; i < writes.Size(); ++i) {
                if (writes[i].binding.fieldId == 1u) x = writes[i].value.c[0];
                if (writes[i].binding.fieldId == 2u) alpha = writes[i].value.c[0];
            }
            return ErrorCode::Ok;
        }
    };
    struct MockSink final : tween::INotificationSink {
        uint32_t markerHits = 0u;
        uint32_t lapHits = 0u;
        uint32_t completeHits = 0u;
        ErrorCode OnTweenNotification(const tween::NotificationEvent& ev) noexcept override {
            if (ev.kind == tween::NotificationKind::OnMarker && ev.callbackTag == 777u) ++markerHits;
            if (ev.kind == tween::NotificationKind::OnLapComplete) ++lapHits;
            if (ev.kind == tween::NotificationKind::OnComplete) ++completeHits;
            return ErrorCode::Ok;
        }
    };

    tween::TweenEngine engine;
    tween::TweenEngineConfig ecfg{};
    ecfg.sessionId = 99u;
    ecfg.worldKey = 99u;
    ecfg.maxRoots = 32u;
    ecfg.maxSegments = 64u;
    ecfg.maxBindings = 64u;
    OK(engine.Initialize(ecfg, alloc));

    const tween::TargetKey target{UINT64_C(0x1234), 1u, 1u};
    const tween::PropertyBindingKey bindX{target, 1u, 1u, 0x1u, tween::PropertyValueType::Scalar, 0u};
    const tween::PropertyBindingKey bindAlpha{target, 2u, 1u, 0x1u, tween::PropertyValueType::Scalar, 0u};

    tween::TweenSequencePlan seq(alloc, tween::TimeDomain::WorldVisual);
    OK(seq.Reserve(8u, 4u));
    OK(seq.Append(tween::TweenSegmentSpec::FromToCubicBezier(
        bindX, tween::PropertyValue::Scalar(0.0f), tween::PropertyValue::Scalar(100.0f),
        tween::MillisecondsToNs(200), easeBezier)));
    OK(seq.Join(tween::TweenSegmentSpec::FromTo(
        bindAlpha, tween::PropertyValue::Scalar(1.0f), tween::PropertyValue::Scalar(0.2f),
        tween::MillisecondsToNs(200), tween::EaseType::Linear)));
    OK(seq.At(tween::MillisecondsToNs(100), 777u));
    OK(seq.AppendInterval(tween::MillisecondsToNs(100)));
    OK(seq.SetRepeat(tween::RepeatConfig::PingPong(2u))); // 2 cycles = 600ms total (forward then reverse)
    OK(seq.Seal());

    MockBridge bridge{};
    MockSink sink{};
    tween::SubmitOptions sopts{};
    sopts.scopeId = 10u;
    sopts.ownerTarget = target;
    sopts.onCompleteTag = 778u;
    auto ticketRes = engine.SubmitSequence(seq, sopts);
    OK(ticketRes);

    tween::StepClock clk{};
    clk.sessionId = 99u;
    clk.worldKey = 99u;
    // Activate newly submitted sequence at seq=1, dt=0.
    clk.updateSequence = 1u;
    clk.visualDtNs = 0;
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    const tween::TweenHandle seqHandle = engine.Resolve(ticketRes.Value()).handle;
    CHECK(seqHandle.IsValid());

    // Step 2 (t=100ms): CubicBezier > 75.0, alpha == 0.6, marker 777 fired!
    clk.updateSequence = 2u;
    clk.visualDtNs = tween::MillisecondsToNs(100);
    auto rep1 = engine.Step(clk, bridge, &sink);
    CHECK(rep1.error.IsOk() && bridge.x > 75.0f && bridge.x < 85.0f && fabsf(bridge.alpha - 0.6f) < 1e-4f);
    CHECK(sink.markerHits == 1u);

    // Step 3..4 (t=300ms): end of forward lap 0 -> x == 100.0, alpha == 0.2.
    clk.updateSequence = 3u;
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    clk.updateSequence = 4u;
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    CHECK(fabsf(bridge.x - 100.0f) < 1e-4f && fabsf(bridge.alpha - 0.2f) < 1e-4f);

    // Step 5 (t=400ms): inside ping-pong reverse lap 1 (lapIndex == 1).
    clk.updateSequence = 5u;
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    CHECK(engine.Inspect(seqHandle).Value().lapIndex == 1u);

    // Step 6..7 (t=600ms): ping-pong reverse lap 1 completes back at origin x == 0.0, alpha == 1.0!
    for (uint64_t s = 6u; s <= 7u; ++s) {
        clk.updateSequence = s;
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    }
    CHECK(fabsf(bridge.x - 0.0f) < 1e-4f && fabsf(bridge.alpha - 1.0f) < 1e-4f);
    CHECK(sink.completeHits == 1u && engine.Stats().liveRoots == 0u);

    engine.Shutdown();
    return true;
}

bool VerifyWave9InputRebindBufferAndCombo(AllocatorContext alloc) noexcept {
    constexpr input::ActionId kActLight = 101u;
    constexpr input::ActionId kActHeavy = 102u;
    constexpr input::ActionId kActJump = 103u;
    constexpr uint32_t kKeyJ = 74u;
    constexpr uint32_t kKeyK = 75u;
    constexpr uint32_t kKeySpace = 32u;

    input::ActionDef defs[3]{};
    defs[0] = input::ActionDef{kActLight, input::ActionValueType::Button, input::AggregateMode::MaxMagnitude, 4u, 0u};
    defs[1] = input::ActionDef{kActHeavy, input::ActionValueType::Button, input::AggregateMode::MaxMagnitude, 4u, 0u};
    defs[2] = input::ActionDef{kActJump, input::ActionValueType::Button, input::AggregateMode::MaxMagnitude, 6u, 0u};

    input::InputBinding binds[3]{};
    binds[0].stableBindingId = 1u;
    binds[0].actionId = kActLight;
    binds[0].device = input::DeviceKind::Keyboard;
    binds[0].primaryCode = kKeyJ;
    binds[1].stableBindingId = 2u;
    binds[1].actionId = kActHeavy;
    binds[1].device = input::DeviceKind::Keyboard;
    binds[1].primaryCode = kKeyK;
    binds[2].stableBindingId = 3u;
    binds[2].actionId = kActJump;
    binds[2].device = input::DeviceKind::Keyboard;
    binds[2].primaryCode = kKeySpace;

    input::ActionMap amap;
    OK(amap.Load(alloc, Span<const input::ActionDef>(defs, 3u), Span<const input::InputBinding>(binds, 3u)));

    input::InputRouter router;
    OK(router.Initialize(alloc, input::InputScope{1u, 1u, 0u}, amap));
    auto kbRes = router.Connect(input::DeviceKind::Keyboard, 1000u);
    OK(kbRes);

    // 1. Transactional Rebind: Swap + Rollback leaves original intact; Swap + Commit applies atomically!
    OK(router.BeginRebind());
    input::RebindChange swapLightToK{};
    swapLightToK.stableBindingId = 1u;
    swapLightToK.primaryCode = kKeyK;
    auto conflictRes = router.StageRebind(swapLightToK, input::RebindConflictPolicy::Swap);
    OK(conflictRes);
    CHECK(conflictRes.Value().swapped && conflictRes.Value().conflictingBindingId == 2u);
    router.RollbackRebind();
    CHECK(!router.IsRebindTransactionActive());
    CHECK(router.BindingCode(1u) == kKeyJ && router.BindingCode(2u) == kKeyK);

    OK(router.BeginRebind());
    OK(router.StageRebind(swapLightToK, input::RebindConflictPolicy::Swap));
    OK(router.CommitRebind());
    CHECK(router.BindingCode(1u) == kKeyK && router.BindingCode(2u) == kKeyJ);

    // Analog stick shaping (deadzone + saturation + NaN fail-closed).
    input::AnalogStickConfig stickCfg{};
    stickCfg.innerDeadzone = 0.2f;
    stickCfg.outerThreshold = 0.9f;
    stickCfg.responseGamma = 1.5f;
    CHECK(!input::ShapeAnalogStick2D(Vec2(0.1f, 0.0f), stickCfg).active);
    const auto shaped = input::ShapeAnalogStick2D(Vec2(0.6f, 0.0f), stickCfg);
    CHECK(shaped.valid && shaped.active && shaped.value.x > 0.0f && shaped.value.x < 1.0f);
    CHECK(!input::ShapeAnalogStick2D(Vec2(NAN, 0.0f), stickCfg).valid);

    // 2. ActionInputBuffer + coyote window + one-shot consumption.
    input::ActionInputBuffer buf(input::ActionInputBufferConfig{150000000ULL, 9u});
    CHECK(buf.RecordPress(kActJump, 1000000000ULL, 10u));
    CHECK(buf.HasBufferedAction(kActJump, 1100000000ULL));
    input::BufferedActionEntry consumed{};
    CHECK(buf.ConsumeWithCoyoteWindow(kActJump, 1100000000ULL, 150000000ULL, 1050000000ULL, 100000000ULL, &consumed));
    CHECK(consumed.valid && consumed.actionId == kActJump);
    // Second consume MUST fail (one-shot!).
    CHECK(!buf.ConsumeBufferedAction(kActJump, 1100000000ULL));

    // 3. InputSequenceMatcher ordered timed combo (Light -> Light -> Heavy).
    input::InputSequenceMatcher matcher;
    input::ComboPattern combo{};
    combo.comboId = 9001u;
    combo.kind = input::ComboKind::Sequence;
    combo.stepCount = 3u;
    combo.steps[0] = kActLight;
    combo.steps[1] = kActLight;
    combo.steps[2] = kActHeavy;
    combo.maxStepGapNs = 300000000ULL;
    combo.maxTotalWindowNs = 900000000ULL;
    OK(matcher.RegisterPattern(combo));

    input::ComboMatch matches[4]{};
    CHECK(matcher.RecordActionPress(kActLight, input::kModNone, 100000000ULL, 1u, Span<input::ComboMatch>(matches, 4u)) == 0u);
    CHECK(matcher.RecordActionPress(kActLight, input::kModNone, 250000000ULL, 2u, Span<input::ComboMatch>(matches, 4u)) == 0u);
    const uint32_t hitCount =
        matcher.RecordActionPress(kActHeavy, input::kModNone, 400000000ULL, 3u, Span<input::ComboMatch>(matches, 4u));
    CHECK(hitCount == 1u && matches[0].comboId == 9001u && matches[0].kind == input::ComboKind::Sequence);

    // Expired gap resets sequence cleanly (no false trigger).
    CHECK(matcher.RecordActionPress(kActLight, input::kModNone, 1000000000ULL, 10u, Span<input::ComboMatch>(matches, 4u)) == 0u);
    CHECK(matcher.RecordActionPress(kActLight, input::kModNone, 1600000000ULL, 15u, Span<input::ComboMatch>(matches, 4u)) == 0u);
    CHECK(matcher.RecordActionPress(kActHeavy, input::kModNone, 1700000000ULL, 16u, Span<input::ComboMatch>(matches, 4u)) == 0u);

    router.Shutdown();
    return true;
}

bool VerifyWave9Painter2DProceduralShapesAndNineSlice(AllocatorContext alloc) noexcept {
    render::geometry::Painter2D painter;
    OK(painter.Initialize(alloc));
    render::geometry::MemoryGeometrySink sink;
    OK(sink.Initialize(alloc));

    render::geometry::FillStyle2D fill{};
    fill.colorRGBA = 0x33AAEEFFu;
    fill.aaMode = render::geometry::AAMode2D::Fringe1Px;

    // 1. Radial cooldown sweep (progress = 65%, annular ring 16..32px).
    OK(painter.FillRadialCooldown(Vec2(100.0f, 100.0f), 16.0f, 32.0f, 0.65f, fill));

    // 2. 9-slice panel mesh (exact 16 vertices, 54 indices).
    render::geometry::NineSliceDesc nine{};
    nine.targetRect = Rect2(Vec2(160.0f, 40.0f), Vec2(200.0f, 120.0f));
    nine.margins = render::geometry::NineSliceMargins{16.0f, 16.0f, 16.0f, 16.0f};
    nine.sourceSize = Vec2(64.0f, 64.0f);
    nine.colorRGBA = 0xFFFFFFFFu;
    OK(painter.DrawNineSlice(nine));

    // 3. AA filled rounded rectangle & AA stroked rounded rectangle.
    OK(painter.FillRoundedRectAA(Rect2(Vec2(20.0f, 180.0f), Vec2(140.0f, 64.0f)), 12.0f, fill, 1.0f));
    OK(painter.StrokeRoundedRectAA(Rect2(Vec2(180.0f, 180.0f), Vec2(140.0f, 64.0f)), 12.0f, 3.0f, fill, 1.0f));

    // Invalid NaN radius fails closed without corrupting recorded commands.
    CHECK(painter.FillRoundedRectAA(Rect2(Vec2(0.0f, 0.0f), Vec2(40.0f, 40.0f)), NAN, fill, 1.0f).IsErr());
    CHECK(painter.RecordedCommandCount() == 4u);

    render::geometry::GeometrySubmitMeta meta{};
    meta.deviceGeneration = 1u;
    auto statsRes = painter.Submit(sink, meta);
    OK(statsRes);
    const render::geometry::PainterStats& stats = statsRes.Value();
    CHECK(stats.commandCount == 4u && stats.batchCount >= 1u);
    CHECK(stats.totalVertices >= 16u + 32u && stats.totalIndices >= 54u + 60u);
    CHECK(stats.bounds.size.x > 0.0f && stats.bounds.size.y > 0.0f);

    // Direct 9-slice mesh verification (exact 16 vertices / 54 indices).
    FixedArray<render::Vertex2D, 16> nsVerts{};
    FixedArray<uint16_t, 54> nsIdx{};
    OK(render::geometry::BuildNineSliceMesh(nine, nsVerts, nsIdx));
    for (size_t i = 0u; i < 54u; ++i) {
        CHECK(nsIdx[i] < 16u);
    }
    return true;
}

// Refuse the first return during the targeted trim, including subsequent
// attempts to return that same block. Other allocations remain independent.
class TrimRefusalAllocator final : public IAllocator {
public:
    explicit TrimRefusalAllocator(HeapAllocator& heap) noexcept : m_heap(heap) {}

    uint64_t InstanceId() const noexcept override { return m_id; }
    void* Allocate(size_t bytes, size_t alignment) noexcept override { return m_heap.Allocate(bytes, alignment); }
    bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
        if (refuse.load()) {
            void* expected = nullptr;
            if (m_retained.compare_exchange_strong(expected, ptr) || expected == ptr) {
                retainedBytes.store(bytes);
                ++attempts;
                return false;
            }
        }
        return m_heap.Deallocate(ptr, bytes, alignment);
    }

    std::atomic<bool> refuse{false};
    std::atomic<size_t> retainedBytes{0};
    std::atomic<uint32_t> attempts{0};

private:
    HeapAllocator& m_heap;
    const uint64_t m_id = NextAllocatorInstanceId();
    std::atomic<void*> m_retained{nullptr};
};

bool VerifyWave10LiveAssetResidencyReloadAndHostTrim(Runtime2DApp& app, AllocatorContext alloc,
                                                     TrimRefusalAllocator& hostAllocator) noexcept {
    // 1. Core UI/font assets MUST already be pinned at startup with 0 B budget overshoot.
    const auto initBd = QueryRuntime2DAssetResidencyBreakdown(app);
    CHECK(initBd.totalLiveCount >= 3u);
    CHECK(initBd.totalTierPinnedBytes > 0u);
    CHECK(initBd.totalBudgetBytes > 0u && initBd.totalResidentBytes <= initBd.totalBudgetBytes);
    CHECK(initBd.Category(asset::AssetType::UIDocument).liveCount >= 1u);
    CHECK(initBd.Category(asset::AssetType::UIStyle).liveCount >= 1u);
    CHECK(initBd.Category(asset::AssetType::Blob).liveCount >= 1u);
    CHECK(initBd.Category(asset::AssetType::UIDocument).tierPinnedBytes > 0u);
    CHECK(initBd.Category(asset::AssetType::UIStyle).tierPinnedBytes > 0u);

    // 2. Register a persistent project texture (8x8 = 256B RGBA8 -> 264B NRG1) and pin it!
    constexpr uint64_t kTexGuid = 7701u;
    uint8_t pixelsV1[8u * 8u * 4u]{};
    uint8_t pixelsV2[8u * 8u * 4u]{};
    for (size_t i = 0u; i < sizeof(pixelsV1); ++i) {
        pixelsV1[i] = static_cast<uint8_t>((i * 3u + 11u) & 0xFFu);
        pixelsV2[i] = static_cast<uint8_t>((i * 5u + 97u) & 0xFFu);
    }
    OK(app.RegisterProjectTextureRGBA8(kTexGuid, 8u, 8u, Span<const uint8_t>(pixelsV1, sizeof(pixelsV1))));
    CHECK(GetRuntime2DProjectTextureResidencyTier(app, kTexGuid).Value() == asset::AssetResidencyTier::HighPriority);
    OK(SetRuntime2DProjectTextureResidencyTier(app, kTexGuid, asset::AssetResidencyTier::Pinned));
    CHECK(GetRuntime2DProjectTextureResidencyTier(app, kTexGuid).Value() == asset::AssetResidencyTier::Pinned);

    // 3. Register evictable (8 KiB) and high-priority (4 KiB) cache blobs.
    Array<uint8_t> evictBlob(alloc);
    CHECK(evictBlob.Reserve(8192u));
    const char kNblMagic[4] = {'N', 'B', 'L', '1'};
    for (size_t i = 0u; i < 8192u; ++i) {
        CHECK(evictBlob.TryPushBack(i < 4u ? static_cast<uint8_t>(kNblMagic[i]) : static_cast<uint8_t>(i & 0xFFu)));
    }
    Array<uint8_t> hiPrioBlob(alloc);
    CHECK(hiPrioBlob.Reserve(4096u));
    for (size_t i = 0u; i < 4096u; ++i) {
        CHECK(hiPrioBlob.TryPushBack(i < 4u ? static_cast<uint8_t>(kNblMagic[i]) : static_cast<uint8_t>((i + 7u) & 0xFFu)));
    }
    OK(RegisterRuntime2DCacheAsset(app, asset::AssetKey{7702u, asset::AssetType::Blob, 0u}, evictBlob.AsSpan(),
                                   asset::AssetResidencyTier::Evictable));
    OK(RegisterRuntime2DCacheAsset(app, asset::AssetKey{7703u, asset::AssetType::Blob, 0u}, hiPrioBlob.AsSpan(),
                                   asset::AssetResidencyTier::HighPriority));

    // 4. Fail-closed budget enforcement (0 B overshoot!).
    const auto beforeTight = QueryRuntime2DAssetResidencyBreakdown(app);
    const uint64_t tightTotal = beforeTight.totalResidentBytes + 1024u;
    const uint64_t tightPinned = beforeTight.totalTierPinnedBytes + 512u;
    OK(ConfigureRuntime2DAssetBudget(app, tightTotal, tightPinned));
    // Oversized blob (8 KiB > 1024 B headroom) MUST fail closed with OutOfCapacity!
    CHECK(RegisterRuntime2DCacheAsset(app, asset::AssetKey{7704u, asset::AssetType::Blob, 0u}, evictBlob.AsSpan(),
                                      asset::AssetResidencyTier::Evictable)
              .Code() == ErrorCode::OutOfCapacity);
    const auto afterRejected = QueryRuntime2DAssetResidencyBreakdown(app);
    CHECK(afterRejected.totalResidentBytes == beforeTight.totalResidentBytes);
    CHECK(afterRejected.totalResidentBytes <= tightTotal);

    // Restore comfortable budget for transactional hot-reload verification.
    OK(ConfigureRuntime2DAssetBudget(app, UINT64_C(32) * 1024u * 1024u, UINT64_C(16) * 1024u * 1024u));

    // 5. Transactional project texture hot-reload preserving live old ReadLease!
    {
        CHECK(app.Renderer() != nullptr);
        const rhi::TextureHandle gpuTexV1 = app.Renderer()->ResolveProjectTexture(kTexGuid);
        CHECK(gpuTexV1.IsValid());

        auto oldLeaseRes = AcquireRuntime2DProjectTextureLease(app, kTexGuid);
        OK(oldLeaseRes);
        asset::ReadLease oldLease = std::move(oldLeaseRes.Value());
        CHECK(oldLease.Bytes().Size() == sizeof(pixelsV1) + 8u);
        CHECK(memcmp(oldLease.Bytes().Data() + 8u, pixelsV1, sizeof(pixelsV1)) == 0);
        const asset::AssetVersion v1 = oldLease.Ticket().version;
        CHECK(v1 >= 1u);

        // 5a. Begin reload -> in-flight trim skips BOTH CoreUiFontPinnedPool and in-flight AssetCachePool -> Rollback!
        auto tx1Res = BeginRuntime2DProjectTextureReload(app, kTexGuid, 8u, 8u,
                                                         Span<const uint8_t>(pixelsV2, sizeof(pixelsV2)));
        OK(tx1Res);
        CHECK(QueryRuntime2DAssetResidencyBreakdown(app).pendingStagingBytes == sizeof(pixelsV2) + 8u);
        // Old lease & live GPU handle stay intact while reload is staged in flight.
        CHECK(memcmp(oldLease.Bytes().Data() + 8u, pixelsV1, sizeof(pixelsV1)) == 0);
        CHECK(app.Renderer()->ResolveProjectTexture(kTexGuid) == gpuTexV1);
        const MemoryTrimResult inFlightTrim = TrimRuntime2DHostMemory(app, UINT64_MAX);
        CHECK(inFlightTrim.skippedPinnedPools >= 2u && inFlightTrim.failedPools == 0u);
        CHECK(app.QueryTelemetryCollector()->CaptureSnapshot().memoryResidency.lastTrimSkippedPinnedPools ==
              inFlightTrim.skippedPinnedPools);
        OK(RollbackRuntime2DProjectTextureReload(app, tx1Res.Value()));
        CHECK(QueryRuntime2DAssetResidencyBreakdown(app).pendingStagingBytes == 0u);
        CHECK(QueryRuntime2DAssetResidencyBreakdown(app).retiredLeaseBytes == 0u);
        CHECK(app.Renderer()->ResolveProjectTexture(kTexGuid) == gpuTexV1);
        // Rolled-back transaction cannot be committed or rolled back again (single-publish guard).
        CHECK(CommitRuntime2DProjectTextureReload(app, tx1Res.Value()).Code() == ErrorCode::StaleLease);
        CHECK(RollbackRuntime2DProjectTextureReload(app, tx1Res.Value()).Code() == ErrorCode::StaleLease);
        CHECK(memcmp(oldLease.Bytes().Data() + 8u, pixelsV1, sizeof(pixelsV1)) == 0);

        // Live lease still sees v1 untouched after rollback.
        auto stillV1 = AcquireRuntime2DProjectTextureLease(app, kTexGuid);
        OK(stillV1);
        CHECK(stillV1.Value().Ticket().version == v1);
        CHECK(memcmp(stillV1.Value().Bytes().Data() + 8u, pixelsV1, sizeof(pixelsV1)) == 0);

        // 5b. Begin reload + Commit -> new lease sees v2 (published exactly once); OLD lease stays valid on v1 until dropped!
        auto tx2Res = BeginRuntime2DProjectTextureReload(app, kTexGuid, 8u, 8u,
                                                         Span<const uint8_t>(pixelsV2, sizeof(pixelsV2)));
        OK(tx2Res);
        auto committedVer = CommitRuntime2DProjectTextureReload(app, tx2Res.Value());
        OK(committedVer);
        CHECK(committedVer.Value() > v1);
        CHECK(committedVer.Value() == v1 + 1u);
        const rhi::TextureHandle gpuTexV2 = app.Renderer()->ResolveProjectTexture(kTexGuid);
        CHECK(gpuTexV2.IsValid() && gpuTexV2 != gpuTexV1);

        // Second commit or late rollback on the same transaction fails closed without republishing.
        CHECK(CommitRuntime2DProjectTextureReload(app, tx2Res.Value()).Code() == ErrorCode::StaleLease);
        CHECK(RollbackRuntime2DProjectTextureReload(app, tx2Res.Value()).Code() == ErrorCode::StaleLease);
        CHECK(app.Renderer()->ResolveProjectTexture(kTexGuid) == gpuTexV2);

        // Old lease STILL holds exact v1 pixels and is honestly charged to retiredLeaseBytes!
        CHECK(memcmp(oldLease.Bytes().Data() + 8u, pixelsV1, sizeof(pixelsV1)) == 0);
        CHECK(memcmp(stillV1.Value().Bytes().Data() + 8u, pixelsV1, sizeof(pixelsV1)) == 0);
        CHECK(QueryRuntime2DAssetResidencyBreakdown(app).retiredLeaseBytes == sizeof(pixelsV1) + 8u);

        auto newLeaseRes = AcquireRuntime2DProjectTextureLease(app, kTexGuid);
        OK(newLeaseRes);
        CHECK(newLeaseRes.Value().Ticket().version == committedVer.Value());
        CHECK(memcmp(newLeaseRes.Value().Bytes().Data() + 8u, pixelsV2, sizeof(pixelsV2)) == 0);

        // Drop first old lease while second old lease (stillV1) stays alive -> retired charge persists until last old reader drops!
        oldLease = asset::ReadLease{};
        CHECK(memcmp(stillV1.Value().Bytes().Data() + 8u, pixelsV1, sizeof(pixelsV1)) == 0);
        CHECK(QueryRuntime2DAssetResidencyBreakdown(app).retiredLeaseBytes == sizeof(pixelsV1) + 8u);

        // Drop final old lease -> retiredLeaseBytes returns to 0 while new v2 lease remains readable!
        stillV1.Value() = asset::ReadLease{};
        CHECK(QueryRuntime2DAssetResidencyBreakdown(app).retiredLeaseBytes == 0u);
        CHECK(newLeaseRes.Value().Ticket().version == committedVer.Value());
        CHECK(memcmp(newLeaseRes.Value().Bytes().Data() + 8u, pixelsV2, sizeof(pixelsV2)) == 0);
    }

    // 6. Explicit HostMemoryTrimCoordinator passes when idle:
    //    (a) Bounded target (8192B) reclaims Evictable cache & idle scratch in priority order and stops early!
    //    (b) Full trim (UINT64_MAX) sweeps remaining non-pinned caches, visits & skips CoreUiFontPinnedPool,
    //        and preserves pinned core UI/font & pinned project texture 7701 untouched!
    const uint64_t pinnedBytesBeforeTrim = QueryRuntime2DAssetResidencyBreakdown(app).totalTierPinnedBytes;
    const MemoryTrimResult partialTrim = TrimRuntime2DHostMemory(app, 8192u);
    CHECK(partialTrim.failedPools == 0u);
    CHECK(partialTrim.trimmedPools >= 1u);
    CHECK(partialTrim.reclaimedBytes >= 8192u);
    const auto bounded = app.QueryTelemetryCollector()->CaptureSnapshot().memoryResidency;
    CHECK(bounded.lastTrimSkippedPinnedPools == partialTrim.skippedPinnedPools);
    CHECK(bounded.lastTrimReclaimedBytes == partialTrim.reclaimedBytes);

    const MemoryTrimResult fullTrim = TrimRuntime2DHostMemory(app, UINT64_MAX);
    CHECK(fullTrim.failedPools == 0u);
    CHECK(fullTrim.skippedPinnedPools >= 1u);

    const auto afterTrimBd = QueryRuntime2DAssetResidencyBreakdown(app);
    CHECK(afterTrimBd.totalEvictionCount >= 2u && afterTrimBd.totalEvictedBytes >= 8192u + 4096u);
    CHECK(afterTrimBd.totalTierPinnedBytes == pinnedBytesBeforeTrim);
    // Pinned project texture 7701 MUST still be live and readable after trim!
    auto pinnedLeaseAfterTrim = AcquireRuntime2DProjectTextureLease(app, kTexGuid);
    OK(pinnedLeaseAfterTrim);
    CHECK(memcmp(pinnedLeaseAfterTrim.Value().Bytes().Data() + 8u, pixelsV2, sizeof(pixelsV2)) == 0);
    pinnedLeaseAfterTrim.Value() = asset::ReadLease{};

    // Explicitly pinning the asset cache pool causes coordinator to skip it as well.
    OK(SetRuntime2DAssetPoolPinned(app, true));
    const MemoryTrimResult pinnedPoolTrim = TrimRuntime2DHostMemory(app, UINT64_MAX);
    CHECK(pinnedPoolTrim.skippedPinnedPools >= 2u && pinnedPoolTrim.failedPools == 0u);
    const auto pinnedSample = app.QueryTelemetryCollector()->CaptureSnapshot().memoryResidency;
    CHECK(pinnedSample.lastTrimSkippedPinnedPools == pinnedPoolTrim.skippedPinnedPools);
    CHECK(pinnedSample.lastTrimReclaimedBytes == pinnedPoolTrim.reclaimedBytes);
    OK(SetRuntime2DAssetPoolPinned(app, false));

    // 7. QueryRuntime2DMemoryResidencyReport: real 5-domain hierarchy + 8-bucket AllocationSizeHistogram!
    auto memReport = MakeUnique<MemoryDomainResidencyReport>(alloc);
    CHECK(static_cast<bool>(memReport));
    OK(RegisterRuntime2DCacheAsset(app, asset::AssetKey{7705u, asset::AssetType::Blob, 0u}, evictBlob.AsSpan(),
                                   asset::AssetResidencyTier::Evictable));
    hostAllocator.refuse.store(true);
    const auto refusedTrim = TrimRuntime2DHostMemory(app, UINT64_MAX);
    hostAllocator.refuse.store(false);
    CHECK(refusedTrim.skippedPinnedPools >= 1u);
    CHECK(hostAllocator.attempts.load() >= 2u && app.HasRetainedMemory());
    CHECK(QueryRuntime2DMemoryResidencyReport(app, *memReport));
    CHECK(memReport->GlobalRetainedBlockCount() == 1u);
    CHECK(memReport->GlobalRefusedFreeRetryCount() == hostAllocator.attempts.load());
    CHECK(memReport->GlobalActiveBytes() == app.MemoryLedger()->Global().activeBytes);
    CHECK(memReport->GlobalHistogram().TotalActiveBytes() == memReport->GlobalActiveBytes());
    const uint64_t retainedActive = memReport->GlobalActiveBytes();
    const uint64_t retainedFrees = memReport->GlobalTotalFreeOps();
    const size_t refusedBytes = hostAllocator.retainedBytes.load();
    const size_t bucket = AllocationSizeHistogram::BucketIndexForSize(refusedBytes);
    const uint64_t retainedBucket = memReport->GlobalHistogram().Bucket(bucket).activeBytes;
    CHECK(refusedBytes != 0u && retainedBucket >= refusedBytes);
    CHECK(app.DrainRetainedMemory() && !app.HasRetainedMemory());
    CHECK(app.DrainRetainedMemory());
    CHECK(QueryRuntime2DMemoryResidencyReport(app, *memReport));
    CHECK(memReport->GlobalRetainedBlockCount() == 0u);
    CHECK(memReport->GlobalRefusedFreeRetryCount() == hostAllocator.attempts.load());
    CHECK(memReport->GlobalTotalFreeOps() == retainedFrees + 1u);
    CHECK(memReport->GlobalActiveBytes() + refusedBytes == retainedActive);
    CHECK(memReport->GlobalHistogram().Bucket(bucket).activeBytes + refusedBytes == retainedBucket);
    CHECK(app.QueryTelemetryCollector()->CaptureSnapshot().memoryResidency.refusedFreeRetries ==
          hostAllocator.attempts.load());
    CHECK(memReport->DomainCount() == 5u);
    CHECK(memReport->GlobalTrusted());
    CHECK(memReport->GlobalActiveBytes() > 0u);
    CHECK(memReport->GlobalPeakHighWatermarkBytes() >= memReport->GlobalActiveBytes());
    CHECK(memReport->GlobalLiveAllocationCount() > 0u);
    CHECK(memReport->GlobalTotalAllocOps() >= memReport->GlobalLiveAllocationCount());

    const AllocationSizeHistogram& hist = memReport->GlobalHistogram();
    CHECK(hist.TotalActiveBytes() == memReport->GlobalActiveBytes());
    CHECK(hist.TotalLiveAllocations() == memReport->GlobalLiveAllocationCount());
    uint32_t nonEmptyBuckets = 0u;
    for (size_t b = 0u; b < AllocationSizeHistogram::kBucketCount; ++b) {
        if (hist.Bucket(b).totalAllocOps > 0u) {
            ++nonEmptyBuckets;
        }
    }
    CHECK(nonEmptyBuckets >= 3u);

    // Parent domain rollup verification (runtime2d_root >= render2d + ui2d).
    const MemoryDomainResidencyEntry rootEntry = memReport->DomainEntry(0u);
    const MemoryDomainResidencyEntry renderEntry = memReport->DomainEntry(2u);
    const MemoryDomainResidencyEntry uiEntry = memReport->DomainEntry(3u);
    CHECK(rootEntry.valid && renderEntry.valid && uiEntry.valid);
    CHECK(renderEntry.activeBytes > 0u && uiEntry.activeBytes > 0u);
    CHECK(rootEntry.activeBytes >= renderEntry.activeBytes + uiEntry.activeBytes);
    CHECK(rootEntry.peakHighWatermarkBytes >= rootEntry.activeBytes);

    return true;
}

bool VerifyWave11Renderer2DYSortAndBatchBreakStats(AllocatorContext alloc) noexcept {
    rhi::DeviceDesc ddesc{};
    ddesc.backend = rhi::BackendType::Null;
    ddesc.uploadRingBytes = 2u * 1024u * 1024u;
    auto devRes = rhi::NullDevice::Create(alloc, ddesc);
    OK(devRes);
    auto& dev = *devRes.Value();

    Renderer2D renderer;
    // Uninitialized renderer fails closed and reports empty stats.
    CHECK(!renderer.IsWorldYSortEnabled());
    CHECK(renderer.SetWorldYSortRange(0.0f, 100.0f, false).Code() == ErrorCode::InvalidState);
    CHECK(renderer.QueryLastBatchBreakStats().totalBatches == 0u);

    Renderer2DConfig rcfg{};
    rcfg.allocator = alloc;
    rcfg.device = &dev;
    rcfg.width = 640u;
    rcfg.height = 384u;
    rcfg.maxTextureSlots = 4u;
    rcfg.createOffscreenTarget = true;
    OK(renderer.Initialize(rcfg));

    // Fail-closed validation on invalid Y-sort bounds (NaN / Inf / minY >= maxY).
    CHECK(renderer.SetWorldYSortRange(NAN, 100.0f, false).Code() == ErrorCode::InvalidArgument);
    CHECK(renderer.SetWorldYSortRange(100.0f, 100.0f, false).Code() == ErrorCode::InvalidArgument);
    CHECK(renderer.SetWorldYSortRange(200.0f, 100.0f, false).Code() == ErrorCode::InvalidArgument);
    CHECK(!renderer.IsWorldYSortEnabled());

    render::Graphics2D gfx;
    render::Batcher2D batcher;
    OK(gfx.Initialize(alloc, 64u, 256u, 512u));
    OK(batcher.Initialize(alloc, 64u, 256u, 512u));

    auto buildYSortScene = [&]() noexcept -> bool {
        gfx.BeginFrame();
        renderer.ConfigureGraphics(gfx);
        // WorldCanvas (canvasId=1, canvasOrder=0): 4 sprites at bottom-Y {300, 100, 200, 100}
        gfx.SetActiveCanvas(1u, render::kWorldCanvasDefaultOrder, 0u, 1u);
        render::DrawSubmitOptions wOpts{};
        wOpts.pipeline = renderer.QuadAlphaPipeline();
        wOpts.sampler = renderer.NearestSampler();
        wOpts.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
        wOpts.sortingLayer = 0;
        wOpts.zIndex = 0;
        const Rect2 uv(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f));
        const float bottomYs[4] = {300.0f, 100.0f, 200.0f, 100.0f};
        for (uint32_t i = 0u; i < 4u; ++i) {
            wOpts.explicitStableOrder = 10u + i;
            wOpts.entityStableId = 1000u + i;
            // Height = 20 => dst.y = bottomY - 20 so bottom edge sortY == bottomYs[i]
            const Rect2 dst(Vec2(40.0f + static_cast<float>(i) * 32.0f, bottomYs[i] - 20.0f), Vec2(20.0f, 20.0f));
            if (gfx.DrawImage(renderer.SpriteAtlasTexture(), uv, dst, 0.0f, 0.0f, 0xFFFFFFFFu, wOpts).IsErr()) {
                return false;
            }
        }
        // ScreenCanvas UI (canvasId=2, canvasOrder=100): 2 items with reversed Y to prove UI keeps paint order
        gfx.SetActiveCanvas(2u, render::kScreenCanvasDefaultOrder, 1u, 1u);
        render::DrawSubmitOptions uiOpts = wOpts;
        uiOpts.explicitStableOrder = 50u;
        if (gfx.DrawImage(renderer.WhiteTexture(), uv, Rect2(Vec2(10.0f, 320.0f), Vec2(40.0f, 20.0f)), 0.0f, 0.0f,
                          0xFFFFFFFFu, uiOpts)
                .IsErr()) {
            return false;
        }
        uiOpts.explicitStableOrder = 51u;
        if (gfx.DrawImage(renderer.WhiteTexture(), uv, Rect2(Vec2(10.0f, 20.0f), Vec2(40.0f, 20.0f)), 0.0f, 0.0f,
                          0xFFFFFFFFu, uiOpts)
                .IsErr()) {
            return false;
        }
        return true;
    };

    // 1. Default (unset) preserves exact painter submission order [0, 1, 2, 3, 4, 5].
    CHECK(buildYSortScene());
    RenderFrameStats defaultStats{};
    OK(renderer.RenderFrame(gfx, batcher, Renderer2D::kMainClearColor, &defaultStats));
    dev.CompleteAllSubmissions();
    CHECK(batcher.SortedIndices().Size() == 6u);
    CHECK(batcher.SortedIndices()[0] == 0u && batcher.SortedIndices()[1] == 1u && batcher.SortedIndices()[2] == 2u &&
          batcher.SortedIndices()[3] == 3u && batcher.SortedIndices()[4] == 4u && batcher.SortedIndices()[5] == 5u);

    // 2. Enable deterministic QuantizedYSort [0, 1000] ascending -> [1, 3, 2, 0, 4, 5].
    OK(renderer.SetWorldYSortRange(0.0f, 1000.0f, false));
    CHECK(renderer.IsWorldYSortEnabled());
    CHECK(renderer.WorldYSortRange().minY == 0.0f && renderer.WorldYSortRange().maxY == 1000.0f &&
          !renderer.WorldYSortRange().invertY);
    // Subsequent invalid call fails closed without disturbing active Y-sort range.
    CHECK(renderer.SetWorldYSortRange(500.0f, 100.0f, true).Code() == ErrorCode::InvalidArgument);
    CHECK(renderer.IsWorldYSortEnabled() && renderer.WorldYSortRange().minY == 0.0f &&
          renderer.WorldYSortRange().maxY == 1000.0f && !renderer.WorldYSortRange().invertY);

    OK(renderer.RenderFrame(gfx, batcher, Renderer2D::kMainClearColor));
    dev.CompleteAllSubmissions();
    CHECK(batcher.SortedIndices().Size() == 6u);
    CHECK(batcher.SortedIndices()[0] == 1u && batcher.SortedIndices()[1] == 3u && batcher.SortedIndices()[2] == 2u &&
          batcher.SortedIndices()[3] == 0u && batcher.SortedIndices()[4] == 4u && batcher.SortedIndices()[5] == 5u);

    // 3. Inverted QuantizedYSort [0, 1000] invertY=true -> [0, 2, 1, 3, 4, 5] (equal-Y tie-break stays 1 before 3).
    OK(renderer.SetWorldYSortRange(0.0f, 1000.0f, true));
    CHECK(renderer.IsWorldYSortEnabled() && renderer.WorldYSortRange().invertY);
    OK(renderer.RenderFrame(gfx, batcher, Renderer2D::kMainClearColor));
    dev.CompleteAllSubmissions();
    CHECK(batcher.SortedIndices().Size() == 6u);
    CHECK(batcher.SortedIndices()[0] == 0u && batcher.SortedIndices()[1] == 2u && batcher.SortedIndices()[2] == 1u &&
          batcher.SortedIndices()[3] == 3u && batcher.SortedIndices()[4] == 4u && batcher.SortedIndices()[5] == 5u);

    // 4. ClearWorldYSortRange restores exact default order & orderHash.
    renderer.ClearWorldYSortRange();
    CHECK(!renderer.IsWorldYSortEnabled());
    RenderFrameStats restoredStats{};
    OK(renderer.RenderFrame(gfx, batcher, Renderer2D::kMainClearColor, &restoredStats));
    dev.CompleteAllSubmissions();
    CHECK(batcher.SortedIndices().Size() == 6u);
    CHECK(batcher.SortedIndices()[0] == 0u && batcher.SortedIndices()[1] == 1u && batcher.SortedIndices()[2] == 2u &&
          batcher.SortedIndices()[3] == 3u && batcher.SortedIndices()[4] == 4u && batcher.SortedIndices()[5] == 5u);
    CHECK(restoredStats.orderHash == defaultStats.orderHash);

    // 5. Live QueryLastBatchBreakStats across texture-slot overflow, pipeline, blend, scissor clip & merged draws.
    const uint8_t extraPx[4u * 4u * 4u] = {255u};
    OK(renderer.RegisterProjectTextureRGBA8(9911u, 4u, 4u, Span<const uint8_t>(extraPx, sizeof(extraPx))));
    const rhi::TextureHandle extraTex = renderer.ResolveProjectTexture(9911u);
    CHECK(extraTex.IsValid());

    gfx.BeginFrame();
    renderer.ConfigureGraphics(gfx);
    gfx.SetActiveCanvas(1u, render::kWorldCanvasDefaultOrder, 0u, 1u);
    const Rect2 uv(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f));
    const Rect2 qRect(Vec2(10.0f, 10.0f), Vec2(24.0f, 24.0f));

    render::DrawSubmitOptions opts{};
    opts.pipeline = renderer.QuadAlphaPipeline();
    opts.sampler = renderer.NearestSampler();
    opts.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
    opts.sortingLayer = 0;
    opts.zIndex = 0;

    // 5 draws with same pipeline/blend/clip filling 4 texture slots (2 with whiteTex + 3 distinct) -> 1 batch, 4 merged.
    const rhi::TextureHandle batch0Texs[5] = {
        renderer.WhiteTexture(), renderer.WhiteTexture(), renderer.SpriteAtlasTexture(),
        renderer.ParticleTexture(), renderer.TrailTexture(),
    };
    for (uint32_t i = 0u; i < 5u; ++i) {
        opts.explicitStableOrder = 1u + i;
        OK(gfx.DrawImage(batch0Texs[i], uv, qRect, 0.0f, 0.0f, 0xFFFFFFFFu, opts));
    }
    // Draw 6: 5th unique texture exceeds maxTextureSlots=4 -> breaksByTexture == 1.
    opts.explicitStableOrder = 6u;
    OK(gfx.DrawImage(extraTex, uv, qRect, 0.0f, 0.0f, 0xFFFFFFFFu, opts));

    // Draw 7: pipeline change (same blendMode=Alpha) -> breaksByPipeline == 1.
    opts.pipeline = renderer.QuadAdditivePipeline();
    opts.explicitStableOrder = 7u;
    OK(gfx.DrawImage(extraTex, uv, qRect, 0.0f, 0.0f, 0xFFFFFFFFu, opts));

    // Draw 8: blend mode change (same pipeline=QuadAdditivePipeline) -> breaksByBlend == 1.
    opts.blendMode = static_cast<uint8_t>(render::BlendMode2D::Additive);
    opts.explicitStableOrder = 8u;
    OK(gfx.DrawImage(extraTex, uv, qRect, 0.0f, 0.0f, 0xFFFFFFFFu, opts));

    // Draw 9: scissor clip change -> breaksByScissorClip == 1.
    OK(gfx.PushClipRect(rhi::Rect2D{8, 8, 128u, 128u}));
    opts.explicitStableOrder = 9u;
    OK(gfx.DrawImage(extraTex, uv, qRect, 0.0f, 0.0f, 0xFFFFFFFFu, opts));
    OK(gfx.PopClipRect());

    OK(renderer.RenderFrame(gfx, batcher, Renderer2D::kMainClearColor));
    dev.CompleteAllSubmissions();

    const render::BatchBreakStats bs = renderer.QueryLastBatchBreakStats();
    CHECK(bs.totalBatches == 5u);
    CHECK(bs.breaksByTexture == 1u);
    CHECK(bs.breaksByPipeline == 1u);
    CHECK(bs.breaksByBlend == 1u);
    CHECK(bs.breaksByScissorClip == 1u);
    CHECK(bs.mergedDrawCalls == 4u);
    CHECK(bs.totalBatches + bs.mergedDrawCalls == 9u);

    renderer.Shutdown();
    CHECK(dev.WaitIdle().IsOk() && dev.Stats().liveResources == 0u);
    devRes.Value().Reset();
    return true;
}

bool RunWave8FullStackIntegration(HeapAllocator& heap) noexcept {
    AllocatorContext alloc = heap.Context();

    rhi::DeviceDesc ddesc{};
    ddesc.backend = rhi::BackendType::Null;
    ddesc.uploadRingBytes = 4u * 1024u * 1024u;
    auto devRes = rhi::NullDevice::Create(alloc, ddesc);
    OK(devRes);
    auto& dev = *devRes.Value();

    // ------------------------------------------------------------------------
    // 1. Explicit Multithreaded Startup (2 workers) + Deterministic Fixed-Step
    //    Visibility/Transform Execution + C23 Telemetry & C24 LocalProbe
    // ------------------------------------------------------------------------
    std::atomic<uint64_t> clockNs{1000000u};
    FullStackScriptHost host{};
    TrimRefusalAllocator trimAllocator(heap);
    Runtime2DApp app;
    diag::TelemetryCollector collector;

    ProjectConfig cfg{};
    cfg.allocator = MakeAllocatorContext(trimAllocator);
    cfg.device = &dev;
    cfg.scriptHost = &host;
    cfg.gameId = StringView("wave8_full_stack");
    cfg.buildId = StringView("nova-w8-integration");
    cfg.sessionId = UINT64_C(0x8800000000000001);
    cfg.requireExplicitSessionIdentity = true;
    cfg.initialSceneName = StringView("arena_01");
    cfg.initialLocale = StringView("en-US");
    cfg.width = 640u;
    cfg.height = 384u;
    cfg.enableUi = true;
    cfg.headless = false;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
    cfg.rmlOverrideUtf8 = StringView(kIntegrationHudRml);
    cfg.rcssOverrideUtf8 = StringView(kIntegrationHudRcss);
    cfg.configureHud = &ConfigureIntegrationHud;
    struct Wave8VisFault {
        std::atomic<bool> failNext{false};
    } visFault{};

    cfg.visibilityJobHookContext = &visFault;
    cfg.visibilityJobHook = [](void* p, uint64_t, uint32_t) noexcept -> Result<void> {
        auto* vf = static_cast<Wave8VisFault*>(p);
        if (vf != nullptr && vf->failNext.exchange(false, std::memory_order_acq_rel)) {
            return Result<void>::Failure(
                Error{ErrorCode::InternalError, StringView("Wave8VisFault"), StringView("CORE-25 PostUpdate fault")});
        }
        return Result<void>::Success();
    };
    cfg.monotonicClockContext = &clockNs;
    cfg.monotonicClockNs = [](void* p) noexcept -> uint64_t {
        return static_cast<std::atomic<uint64_t>*>(p)->fetch_add(250000u, std::memory_order_relaxed);
    };

    // Attach C23 TelemetryCollector before startup
    app.AttachTelemetryCollector(&collector);
    CHECK(app.QueryTelemetryCollector() == &collector);

    // Explicit 2-worker startup via InitializeWithWorkers
    WorkerThreadConfig workerCfg{};
    workerCfg.policy = static_cast<int32_t>(WorkerThreadPolicy::Workers2);
    workerCfg.visibilityChunkSize = 8u;
    workerCfg.transformChunkSize = 8u;
    const Result<ResolvedWorkerThreadConfig> resolvedWorkers = ResolveWorkerThreadPolicy(workerCfg.policy);
    OK(resolvedWorkers);

    g_observedStack = nullptr;
    OK(app.InitializeWithWorkers(cfg, workerCfg));
    CHECK(g_observedStack != nullptr);
    CHECK(app.WorkerThreadCount() == resolvedWorkers.Value().resolvedWorkers);
    CHECK(app.QueryJobDiagnostics().configuredPolicy == static_cast<int32_t>(WorkerThreadPolicy::Workers2));

    // Attach C24 LocalProbe (both external probe wired to collector & built-in dev observation)
    OK(app.EnableDevObservation(UINT64_C(0x8800BEEF)));
    probe::LocalProbe externalProbe;
    probe::Config pcfg{};
    pcfg.sessionId = UINT64_C(0x8800000000000002);
    pcfg.bundleDigest = UINT64_C(0x8800CAFE);
    pcfg.profile = probe::BuildProfile::Development;
    pcfg.protocolVersion = 1u;
    pcfg.permissions = probe::kAll;
    pcfg.local = true;
    pcfg.buildId = StringView("nova-w8-external-probe");
    auto openProbeRes = externalProbe.Open(alloc, pcfg, 1337u);
    OK(openProbeRes);
    const probe::Session extSession = openProbeRes.Value();
    externalProbe.SetTelemetryCollector(&collector);
    uint64_t probeReqId = 0u;

    // Step deterministic fixed ticks and verify transform + visibility passes committed
    OK(app.StepFixedTicks(2u));
    dev.CompleteAllSubmissions();
    auto passHashA = app.RunWorkerJobPass(64u);
    auto passHashB = app.RunWorkerJobPass(64u);
    OK(passHashA);
    OK(passHashB);
    CHECK(passHashA.Value() == passHashB.Value());

    const RuntimeJobDiagnostics jobDiag = app.QueryJobDiagnostics();
    CHECK(jobDiag.transformPassesCommitted >= 2u);
    CHECK(jobDiag.visibilityPassesCommitted >= 2u);
    CHECK(jobDiag.waves > 0u && jobDiag.claimed > 0u);
    CHECK(app.LastActorTransformCandidates().Size() == 24u);
    CHECK(app.LastActorVisibility().Size() == 24u);
    const VisibilityPassStats visStats = app.LastFixedStepVisibilityStats();
    CHECK(visStats.visibleCount > 0u && visStats.culledCount > 0u);
    CHECK(visStats.visibleCount + visStats.culledCount == 24u);

    // Cross-check deterministic parity against a 0-worker InlineZero reference run on the same initial world
    {
        FullStackScriptHost refHost{};
        Runtime2DApp refApp;
        ProjectConfig refCfg = cfg;
        refCfg.scriptHost = &refHost;
        refCfg.enableUi = false;
        refCfg.headless = true;
        refCfg.configureHud = nullptr;
        refCfg.sessionId = UINT64_C(0x8800000000000099);
        WorkerThreadConfig inlineCfg{};
        inlineCfg.policy = static_cast<int32_t>(WorkerThreadPolicy::InlineZero);
        inlineCfg.visibilityChunkSize = 8u;
        inlineCfg.transformChunkSize = 8u;
        OK(refApp.InitializeWithWorkers(refCfg, inlineCfg));
        OK(refApp.StepFixedTicks(2u));
        dev.CompleteAllSubmissions();
        CHECK(refApp.QueryJobDiagnostics().lastTransformHash == jobDiag.lastTransformHash);
        CHECK(refApp.QueryJobDiagnostics().lastVisibilityHash == jobDiag.lastVisibilityHash);
        CHECK(refApp.LastFixedStepVisibilityStats().visibleCount == visStats.visibleCount);
        CHECK(refApp.LastFixedStepVisibilityStats().culledCount == visStats.culledCount);
        refApp.Shutdown();
    }

    // ------------------------------------------------------------------------
    // 2. Startup JSON Theme Mount + Transactional Switch + Invalid Rollback
    // ------------------------------------------------------------------------
    constexpr const char* kStartupThemeJson =
        "{"
        "  \"name\": \"wave8_demo\","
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
        "}";
    OK(MountRuntimeUiThemeConfigJson(app, StringView(kStartupThemeJson)));
    const ui::UiThemeState themeAfterMount = QueryRuntimeUiThemeState(app);
    CHECK(themeAfterMount.activeThemeId.Equals(StringView("nova-dark")));
    CHECK(!themeAfterMount.hasPendingSwitch);
    const ui::UiThemeColor expectedNovaDark{0x12u, 0x18u, 0x26u, 0xFFu};
    CHECK(QueryRuntimeUiThemeColor(app, StringView("color.panel.bg")).Value() == expectedNovaDark);
    CHECK(g_observedStack->IsWindowAlive(StringView("hud")));
    CHECK(g_observedStack->IsWindowElementHitTarget(StringView("hud"), StringView("btn_hud_ok")));

    // Invalid JSON / unknown theme / mid-step script failure MUST roll back preserving live HUD & active theme!
    CHECK(MountRuntimeUiThemeConfigJson(app, StringView("{broken_json")).Code() == ErrorCode::InvalidArgument);
    CHECK(MountRuntimeUiThemeConfigJson(app, StringView("{\"ui\":{\"defaultTheme\":\"no_such_theme\"}}")).Code() ==
          ErrorCode::NotFound);
    host.nextAction = FullStackScriptHost::Action::SwitchThemeThenFailStep;
    host.payload = StringView("high_contrast");
    CHECK(app.StepFixedTicks(1u).IsErr());
    CHECK(QueryRuntimeUiThemeState(app).activeThemeId.Equals(StringView("nova-dark")));
    CHECK(!QueryRuntimeUiThemeState(app).hasPendingSwitch);
    CHECK(QueryRuntimeUiThemeState(app).themeGeneration == themeAfterMount.themeGeneration);
    CHECK(g_observedStack->IsWindowElementHitTarget(StringView("hud"), StringView("btn_hud_ok")));

    // Transactional theme switches: direct C++ -> amber_rpg, then script "__nova_ui" -> high_contrast
    OK(SwitchRuntimeUiTheme(app, StringView("amber_rpg")));
    const ui::UiThemeColor expectedAmber{0x2Au, 0x1Fu, 0x14u, 0xFFu};
    CHECK(QueryRuntimeUiThemeColor(app, StringView("color.panel.bg")).Value() == expectedAmber);

    host.nextAction = FullStackScriptHost::Action::SwitchTheme;
    host.payload = StringView("high_contrast");
    OK(app.StepFixedTicks(1u));
    dev.CompleteAllSubmissions();
    CHECK(QueryRuntimeUiThemeState(app).activeThemeId.Equals(StringView("high_contrast")));
    const ui::UiThemeColor expectedHc{0x00u, 0x00u, 0x00u, 0xFFu};
    CHECK(QueryRuntimeUiThemeColor(app, StringView("color.panel.bg")).Value() == expectedHc);

    // ------------------------------------------------------------------------
    // 3. Script "__nova_ui" Commands in One Session:
    //    toast.enqueue, tab.select, confirm.push/dismiss, vlist.create/scroll,
    //    chat.create/push (with injection payload -> 0 injected DOM nodes), richtext.set
    // ------------------------------------------------------------------------
    // 3a. toast.enqueue
    ui::UiToastConfig toastCfg{};
    toastCfg.maxVisible = 3u;
    toastCfg.maxQueued = 6u;
    toastCfg.pauseTimersDuringModal = true;
    OK(ConfigureRuntimeUiToastQueue(app, toastCfg));
    host.nextAction = FullStackScriptHost::Action::EnqueueToast;
    host.payload = StringView("Wave8|Live Toast Ready|8.0|high|w8_toast");
    OK(app.StepFixedTicks(1u));
    dev.CompleteAllSubmissions();
    CHECK(QueryRuntimeUiToastStats(app).activeVisibleCount == 1u);

    // 3b. tab.select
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
    host.nextAction = FullStackScriptHost::Action::SelectTab;
    host.payload = StringView("tabs_win|main_tabs|stats");
    OK(app.StepFixedTicks(1u));
    dev.CompleteAllSubmissions();
    auto tabStateRes = QueryRuntimeUiTabGroupState(app, StringView("tabs_win"), StringView("main_tabs"));
    OK(tabStateRes);
    CHECK(tabStateRes.Value().activeTabIndex == 1u && tabStateRes.Value().activeTabId.Equals(StringView("stats")));

    // 3c. confirm.push / arm delay / confirm.dismiss
    host.nextAction = FullStackScriptHost::Action::ConfirmPush;
    host.payload = StringView("w8_confirm|Reset?|Proceed with reset?|Yes|No|250|9001");
    OK(app.StepFixedTicks(1u));
    dev.CompleteAllSubmissions();
    CHECK(app.HasActiveModalUiWindow());
    CHECK(!IsRuntimeUiConfirmDialogArmed(app, StringView("w8_confirm")));
    for (int i = 0; i < 4; ++i) {
        OK(app.AdvanceFrame(0.1));
        dev.CompleteAllSubmissions();
    }
    CHECK(IsRuntimeUiConfirmDialogArmed(app, StringView("w8_confirm")));
    host.nextAction = FullStackScriptHost::Action::ConfirmDismiss;
    host.payload = StringView("w8_confirm");
    OK(app.StepFixedTicks(1u));
    dev.CompleteAllSubmissions();
    CHECK(!app.HasActiveModalUiWindow());
    CHECK(QueryScriptUiStateFeedback(app).lastConfirmResult.requestTag == 9001u);
    CHECK(QueryScriptUiStateFeedback(app).lastConfirmResult.outcome == ScriptUiConfirmOutcome::ClosedExternally);

    // 3d. vlist.create / vlist.scroll + invalid NaN scroll rollback
    host.nextAction = FullStackScriptHost::Action::VListCreate;
    host.payload = StringView("inv_10k|320|32|10000|2|16");
    OK(app.StepFixedTicks(1u));
    dev.CompleteAllSubmissions();
    host.nextAction = FullStackScriptHost::Action::VListScroll;
    host.payload = StringView("inv_10k|160000");
    OK(app.StepFixedTicks(1u));
    dev.CompleteAllSubmissions();
    auto vlRes = QueryScriptUiVirtualListRange(app, StringView("inv_10k"));
    OK(vlRes);
    CHECK(vlRes.Value().totalItemCount == 10000u && vlRes.Value().firstVisible == 5000u);
    CHECK(vlRes.Value().poolCapacity == 16u && vlRes.Value().activeSlotCount <= 16u);
    const uint64_t vlRevGood = vlRes.Value().revision;
    host.nextAction = FullStackScriptHost::Action::VListScrollInvalidNan;
    CHECK(app.StepFixedTicks(1u).IsErr());
    CHECK(QueryScriptUiVirtualListRange(app, StringView("inv_10k")).Value().revision == vlRevGood);

    // 3e. chat.create / chat.push (with <script>/<button> RML injection payload) + richtext.set -> 0 injected DOM nodes!
    OK(app.PushUiWindow(StringView("rich_preview"), StringView(kRichAndChatPreviewRml), UiLayerMode::Overlay));

    host.nextAction = FullStackScriptHost::Action::ChatCreate;
    host.payload = StringView("guild_chat|16|96|24|8|4|0xFFFFFFFF|1");
    OK(app.StepFixedTicks(1u));
    dev.CompleteAllSubmissions();

    host.nextAction = FullStackScriptHost::Action::ChatPush;
    host.payload = StringView(
        "guild_chat|1|Attacker|[b]Loot[/b] <script id=\"evil_chat_script\">pwn()</script>"
        "<button id=\"evil_chat_btn\">Hack</button> [color=#00ffaa]Safe[/color]");
    OK(app.StepFixedTicks(1u));
    dev.CompleteAllSubmissions();

    auto chatStatsRes = QueryScriptUiChatLogStats(app, StringView("guild_chat"));
    OK(chatStatsRes);
    CHECK(chatStatsRes.Value().storedMessageCount == 1u && chatStatsRes.Value().pinnedToBottom);
    auto chatMsgRes = QueryScriptUiChatMessage(app, StringView("guild_chat"), 0u);
    OK(chatMsgRes);

    // Render the pushed chat message into #chat_row_0 via SetRuntimeUiRichText AND verify script richtext.set on #rich_msg!
    OK(SetRuntimeUiRichText(app, StringView("rich_preview"), StringView("chat_row_0"), chatMsgRes.Value().rawText.View()));

    host.nextAction = FullStackScriptHost::Action::RichTextSet;
    host.payload = StringView(
        "rich_preview|rich_msg|[b]Quest[/b]: <script id=\"evil_rt_script\">x()</script>"
        "<button id=\"evil_rt_btn\">X</button> [color=#ffaa00]ok[/color]");
    OK(app.StepFixedTicks(1u));
    dev.CompleteAllSubmissions();

    // Inspect live DOM snapshot of rich_preview: 0 <script> or <button> nodes injected!
    {
        ui::UiDomSnapshot domSnap{};
        OK(g_observedStack->CaptureWindowDomSnapshot(StringView("rich_preview"), alloc, domSnap));
        CHECK(domSnap.FindById(StringView("evil_chat_script")) == nullptr);
        CHECK(domSnap.FindById(StringView("evil_chat_btn")) == nullptr);
        CHECK(domSnap.FindById(StringView("evil_rt_script")) == nullptr);
        CHECK(domSnap.FindById(StringView("evil_rt_btn")) == nullptr);
        uint32_t spanCount = 0u;
        bool sawLoot = false;
        bool sawQuest = false;
        bool sawEscapedChatScript = false;
        bool sawEscapedRtButton = false;
        for (size_t i = 0u; i < domSnap.nodes.Size(); ++i) {
            const auto& node = domSnap.nodes[i];
            CHECK(!node.tag.Equals(StringView("script")));
            CHECK(!node.tag.Equals(StringView("button")));
            if (node.tag.Equals(StringView("span"))) {
                ++spanCount;
            }
            if (strstr(node.text.CStr(), "Loot") != nullptr) sawLoot = true;
            if (strstr(node.text.CStr(), "Quest") != nullptr) sawQuest = true;
            if (strstr(node.text.CStr(), "<script id=\"evil_chat_script\">pwn()</script>") != nullptr) {
                sawEscapedChatScript = true;
            }
            if (strstr(node.text.CStr(), "<button id=\"evil_rt_btn\">X</button>") != nullptr) {
                sawEscapedRtButton = true;
            }
        }
        CHECK(spanCount >= 4u && sawLoot && sawQuest && sawEscapedChatScript && sawEscapedRtButton);
    }

    // ------------------------------------------------------------------------
    // 4. C13 LayoutParagraph + UiSystem Cluster-Safe Grapheme APIs
    // ------------------------------------------------------------------------
    uint32_t c13ClusterCount = 0u;
    CHECK(VerifyC13ComplexTextAndStaticClusterApis(alloc, c13ClusterCount));

    // ------------------------------------------------------------------------
    // 5. Multi-Node VFX (LiveVfxMultiNodeInstance) + Live Runtime2D VFX Telemetry
    // ------------------------------------------------------------------------
    OK(app.LoadVfxEffectJson(StringView(kMultiEmitterVfxJson), 0u));
    OK(app.AdvanceFrame(1.0 / 30.0));
    dev.CompleteAllSubmissions();
    OK(app.RenderFrame());
    dev.CompleteAllSubmissions();
    CHECK(VerifyMultiNodeVfxOverridesRollbackAndTelemetry(alloc));

    // ------------------------------------------------------------------------
    // 6. C19 Reflection CompareSchemas + MigrateRecord
    // ------------------------------------------------------------------------
    CHECK(VerifyC19SchemaEvolutionAndMigration(alloc));

    // ------------------------------------------------------------------------
    // 7. Live StepBoundaryReload + LocalProbe::InspectSceneJson() Telemetry Check
    // ------------------------------------------------------------------------
    ReloadCtx reloadCtx{&host, true};
    StepBoundaryReloadOps reloadOps{};
    reloadOps.context = &reloadCtx;
    reloadOps.validate = [](void* raw) noexcept -> Result<void> {
        auto* rc = static_cast<ReloadCtx*>(raw);
        if (rc->failValidate) {
            return Result<void>::Failure(
                Error{ErrorCode::IncompatibleContent, StringView("Wave8Reload"), StringView("schema mismatch")});
        }
        return Result<void>::Success();
    };
    reloadOps.publish = [](void* raw, uint64_t) noexcept -> Result<void> {
        auto* rc = static_cast<ReloadCtx*>(raw);
        ++rc->host->version;
        return Result<void>::Success();
    };
    reloadOps.syncScriptFieldsAfterPublish = true;
    CHECK(app.ExecuteStepBoundaryReload(reloadOps).IsErr());
    reloadCtx.failValidate = false;
    OK(app.ExecuteStepBoundaryReload(reloadOps));

    const diag::SubsystemTelemetrySnapshot snap = collector.CaptureSnapshot();
    CHECK(snap.HasJobs() && snap.HasUi() && snap.HasVfx() && snap.HasScripting() && snap.HasMemoryResidency() &&
          snap.HasFrameTiming() && snap.HasRenderBatchShader());
    CHECK(snap.jobs.activeWorkers == app.WorkerThreadCount());
    CHECK(snap.jobs.waves > 0u && snap.jobs.claimed > 0u);
    CHECK(StringView(snap.ui.activeThemeId) == StringView("high_contrast"));
    CHECK(snap.ui.virtualListActiveCount == 1u);
    CHECK(snap.ui.activeToastCount == 1u);
    CHECK(snap.vfx.activeInstances >= 1u && snap.vfx.activeCpuGroups >= 2u);
    CHECK(snap.scripting.reloadGeneration == 1u && snap.scripting.structuredErrorCount == 1u &&
          snap.scripting.activeAliasCount == 2u);
    CHECK(snap.memoryResidency.totalActiveBytes > 0u);
    CHECK(snap.memoryResidency.globalPeakBytes >= snap.memoryResidency.totalActiveBytes);
    CHECK(snap.memoryResidency.liveAllocCount > 0u);
    {
        uint64_t histSum = 0u;
        uint32_t nonZeroBuckets = 0u;
        for (size_t b = 0u; b < diag::MemoryResidencyTelemetry::kSizeHistogramBuckets; ++b) {
            histSum += snap.memoryResidency.sizeHistogram[b];
            if (snap.memoryResidency.sizeHistogram[b] > 0u) {
                ++nonZeroBuckets;
            }
        }
        CHECK(histSum == snap.memoryResidency.totalActiveBytes && nonZeroBuckets >= 2u);
    }
    {
        const RuntimeFrameTimingSummary liveTiming = app.QueryFrameTimingSummary(RuntimeFrameTimingMetric::Total);
        CHECK(liveTiming.sampleCount > 0u);
        CHECK(snap.frameTiming.sampleCount == liveTiming.sampleCount);
        CHECK(snap.frameTiming.p50Us == liveTiming.p50Us && snap.frameTiming.p50Us > 0u);
        CHECK(snap.frameTiming.p95Us == liveTiming.p95Us && snap.frameTiming.p95Us >= snap.frameTiming.p50Us);
        CHECK(snap.frameTiming.p99Us == liveTiming.p99Us && snap.frameTiming.p99Us >= snap.frameTiming.p95Us);
        CHECK(snap.frameTiming.maxUs == liveTiming.maxUs && snap.frameTiming.maxUs >= snap.frameTiming.p99Us);
        CHECK(snap.frameTiming.meanUs > 0u);
        CHECK(!snap.frameTiming.hitstopActive);
        CHECK(snap.frameTiming.timeScaleMilli == 1000u);
    }
    {
        const render::BatchBreakStats liveBs = QueryRuntimeLastBatchBreakStats(app);
        CHECK(liveBs.totalBatches >= 1u);
        CHECK(snap.renderBatchShader.totalBatches == liveBs.totalBatches);
        CHECK(snap.renderBatchShader.mergedDrawCalls == liveBs.mergedDrawCalls);
        CHECK(snap.renderBatchShader.breaksByTexture == liveBs.breaksByTexture);
        CHECK(snap.renderBatchShader.breaksByPipeline == liveBs.breaksByPipeline);
        CHECK(snap.renderBatchShader.breaksByBlend == liveBs.breaksByBlend);
        CHECK(snap.renderBatchShader.breaksByScissorClip == liveBs.breaksByScissorClip);
        CHECK(snap.renderBatchShader.psoCacheHits >= 4u);
    }

    auto probeJsonRes =
        externalProbe.InspectSceneJson(probe::Request{extSession.sessionId, extSession.worldEpoch, ++probeReqId});
    OK(probeJsonRes);
    const StringView probeJs = probeJsonRes.Value().View();
    CHECK(Contains(probeJs, "\"jobs\":{"));
    CHECK(Contains(probeJs, "\"uiTheme\":{"));
    CHECK(Contains(probeJs, "\"vfx\":{"));
    CHECK(Contains(probeJs, "\"scripting\":{"));
    CHECK(Contains(probeJs, "\"memoryResidency\":{"));
    CHECK(Contains(probeJs, "\"sizeHistogram\":["));
    CHECK(Contains(probeJs, "\"frameTiming\":{"));
    CHECK(Contains(probeJs, "\"renderBatchShader\":{"));

    char expectedWorkers[64]{};
    snprintf(expectedWorkers, sizeof(expectedWorkers), "\"activeWorkers\":%u",
             static_cast<unsigned>(app.WorkerThreadCount()));
    CHECK(Contains(probeJs, expectedWorkers));
    CHECK(Contains(probeJs, "\"activeThemeId\":\"high_contrast\""));
    CHECK(Contains(probeJs, "\"virtualListActiveCount\":1"));
    CHECK(Contains(probeJs, "\"activeToastCount\":1"));
    CHECK(Contains(probeJs, "\"activeInstances\":1"));
    CHECK(Contains(probeJs, "\"activeCpuGroups\":2"));
    CHECK(Contains(probeJs, "\"reloadGeneration\":\"1\""));
    CHECK(Contains(probeJs, "\"structuredErrorCount\":1"));
    CHECK(Contains(probeJs, "\"activeAliasCount\":2"));
    CHECK(Contains(probeJs, "\"hitstopActive\":false"));
    CHECK(Contains(probeJs, "\"timeScaleMilli\":1000"));
    {
        char expectedSamples[64]{};
        snprintf(expectedSamples, sizeof(expectedSamples), "\"sampleCount\":%u",
                 static_cast<unsigned>(snap.frameTiming.sampleCount));
        CHECK(Contains(probeJs, expectedSamples));
        char expectedBatches[64]{};
        snprintf(expectedBatches, sizeof(expectedBatches), "\"totalBatches\":%u",
                 static_cast<unsigned>(snap.renderBatchShader.totalBatches));
        CHECK(Contains(probeJs, expectedBatches));
        char expectedPsoHits[64]{};
        snprintf(expectedPsoHits, sizeof(expectedPsoHits), "\"psoCacheHits\":\"%" PRIu64 "\"",
                 snap.renderBatchShader.psoCacheHits);
        CHECK(Contains(probeJs, expectedPsoHits));
    }

    // Built-in dev probe reflects all 7 live telemetry sections.
    auto devJsonRes = app.InspectDevSceneJson();
    OK(devJsonRes);
    CHECK(Contains(devJsonRes.Value().View(), "\"jobs\":{"));
    CHECK(Contains(devJsonRes.Value().View(), "\"uiTheme\":{"));
    CHECK(Contains(devJsonRes.Value().View(), "\"vfx\":{"));
    CHECK(Contains(devJsonRes.Value().View(), "\"scripting\":{"));
    CHECK(Contains(devJsonRes.Value().View(), "\"memoryResidency\":{"));
    CHECK(Contains(devJsonRes.Value().View(), "\"sizeHistogram\":["));
    CHECK(Contains(devJsonRes.Value().View(), "\"frameTiming\":{"));
    CHECK(Contains(devJsonRes.Value().View(), "\"renderBatchShader\":{"));

    // ------------------------------------------------------------------------
    // 7b. Wave 9 + Wave 10 + Wave 11 Full-Stack Capabilities in the Live Session:
    //     Scene spatial queries + SpawnPrefabBatch rollback, Camera2D trauma/
    //     bounds/pixel-snap, Tween composed sequence + cubic-bezier + yoyo,
    //     Input transactional rebind + input buffer + combo, Painter2D radial
    //     cooldown + 9-slice + AA rounded rect, live Asset residency tiers +
    //     transactional hot-reload + HostMemoryTrimCoordinator + histogram, and
    //     Wave 11 QuantizedYSort + BatchBreakStats + live LocalProbe memoryResidency!
    // ------------------------------------------------------------------------
    CHECK(VerifyWave9SceneSpatialAndPrefabBatchRollback(alloc));
    CHECK(VerifyWave9Camera2DTraumaBoundsAndPixelSnap());
    CHECK(VerifyWave9TweenSequenceCubicBezierAndYoyo(alloc));
    CHECK(VerifyWave9InputRebindBufferAndCombo(alloc));
    CHECK(VerifyWave9Painter2DProceduralShapesAndNineSlice(alloc));
    CHECK(VerifyWave10LiveAssetResidencyReloadAndHostTrim(app, alloc, trimAllocator));
    CHECK(VerifyWave11Renderer2DYSortAndBatchBreakStats(alloc));

    // Wave 11 live Runtime2DApp Y-sort, BatchBreakStats & post-trim LocalProbe "memoryResidency" verification.
    CHECK(!IsRuntimeWorldYSortEnabled(app));
    OK(SetRuntimeWorldYSortRange(app, -512.0f, 2048.0f, false));
    CHECK(IsRuntimeWorldYSortEnabled(app));
    OK(app.RenderFrame());
    dev.CompleteAllSubmissions();
    const render::BatchBreakStats liveRtBreaks = QueryRuntimeLastBatchBreakStats(app);
    CHECK(app.Renderer() != nullptr);
    const render::BatchBreakStats directRtBreaks = app.Renderer()->QueryLastBatchBreakStats();
    CHECK(liveRtBreaks.totalBatches == directRtBreaks.totalBatches && liveRtBreaks.totalBatches >= 1u);
    CHECK(liveRtBreaks.mergedDrawCalls == directRtBreaks.mergedDrawCalls && liveRtBreaks.mergedDrawCalls >= 1u);
    ClearRuntimeWorldYSortRange(app);
    CHECK(!IsRuntimeWorldYSortEnabled(app));
    OK(app.RenderFrame());
    dev.CompleteAllSubmissions();

    const diag::SubsystemTelemetrySnapshot snapAfterTrim = collector.CaptureSnapshot();
    CHECK(snapAfterTrim.HasMemoryResidency());
    CHECK(snapAfterTrim.memoryResidency.totalActiveBytes > 0u);
    CHECK(snapAfterTrim.memoryResidency.globalPeakBytes >= snapAfterTrim.memoryResidency.totalActiveBytes);
    CHECK(snapAfterTrim.memoryResidency.liveAllocCount > 0u);
    CHECK(snapAfterTrim.memoryResidency.lastTrimReclaimedBytes > 0u);
    CHECK(snapAfterTrim.memoryResidency.lastTrimSkippedPinnedPools >= 1u);
    {
        uint64_t histSumAfter = 0u;
        for (size_t b = 0u; b < diag::MemoryResidencyTelemetry::kSizeHistogramBuckets; ++b) {
            histSumAfter += snapAfterTrim.memoryResidency.sizeHistogram[b];
        }
        CHECK(histSumAfter == snapAfterTrim.memoryResidency.totalActiveBytes);
    }

    auto probeJsonAfterTrim =
        externalProbe.InspectSceneJson(probe::Request{extSession.sessionId, extSession.worldEpoch, ++probeReqId});
    OK(probeJsonAfterTrim);
    const StringView probeJsTrim = probeJsonAfterTrim.Value().View();
    CHECK(Contains(probeJsTrim, "\"memoryResidency\":{"));
    CHECK(Contains(probeJsTrim, "\"sizeHistogram\":["));
    char expectedReclaimed[64]{};
    snprintf(expectedReclaimed, sizeof(expectedReclaimed), "\"lastTrimReclaimedBytes\":\"%" PRIu64 "\"",
             snapAfterTrim.memoryResidency.lastTrimReclaimedBytes);
    CHECK(Contains(probeJsTrim, expectedReclaimed));
    char expectedSkipped[64]{};
    snprintf(expectedSkipped, sizeof(expectedSkipped), "\"lastTrimSkippedPinnedPools\":%u",
             static_cast<unsigned>(snapAfterTrim.memoryResidency.lastTrimSkippedPinnedPools));
    CHECK(Contains(probeJsTrim, expectedSkipped));

    auto devJsonAfterTrim = app.InspectDevSceneJson();
    OK(devJsonAfterTrim);
    CHECK(Contains(devJsonAfterTrim.Value().View(), "\"memoryResidency\":{"));
    CHECK(Contains(devJsonAfterTrim.Value().View(), expectedReclaimed));
    CHECK(Contains(devJsonAfterTrim.Value().View(), expectedSkipped));

    // ------------------------------------------------------------------------
    // 7c. Wave 13: Script-Driven FeelInput (TriggerHitstop / SetTimeScale /
    //     TriggerHapticsPulse) Live Commit, Pre/Post-Simulate Fault Rollback,
    //     Idle No-Leak Check, and Live C23/C24 FrameTiming Telemetry Update
    // ------------------------------------------------------------------------
    Wave13HapticsSink feelSink{};
    app.AttachHapticsSink(&feelSink);
    const Result<uint64_t> padGenRes = app.SyncGamepadConnection(0u, true, UINT64_C(0x1301), true);
    OK(padGenRes);
    const uint64_t padGen = padGenRes.Value();
    CHECK(!app.IsGameplayHitstopActive());
    CHECK(fabs(app.GameplayTimeScale() - 1.0) < 1e-6);
    CHECK(app.ActiveGamepadRumbleCount() == 0u);
    CHECK(feelSink.writeCount == 0u);

    // Pre-FixedSimulate script fault rollback: staged hitstop / timeScale / haptics MUST be discarded!
    const uint64_t feelStepsBeforeFail = app.CommittedStepCount();
    host.nextAction = FullStackScriptHost::Action::TriggerFeelThenScriptFault;
    CHECK(app.StepFixedTicks(1u).IsErr());
    CHECK(app.CommittedStepCount() == feelStepsBeforeFail);
    CHECK(!app.IsGameplayHitstopActive());
    CHECK(app.GameplayHitstopRemainingSeconds() == 0.0);
    CHECK(fabs(app.GameplayTimeScale() - 1.0) < 1e-6);
    CHECK(app.ActiveGamepadRumbleCount() == 0u);
    CHECK(!app.QueryGamepadHapticsMotors(0u).IsActive());
    CHECK(feelSink.writeCount == 0u);

    // Post-FixedSimulate (SealFixedStep UI failure) rollback: staged feel ops MUST STILL be discarded!
    host.nextAction = FullStackScriptHost::Action::TriggerFeelThenPostSimUiFail;
    CHECK(app.StepFixedTicks(1u).IsErr());
    CHECK(app.CommittedStepCount() == feelStepsBeforeFail);
    CHECK(!app.IsGameplayHitstopActive());
    CHECK(app.GameplayHitstopRemainingSeconds() == 0.0);
    CHECK(fabs(app.GameplayTimeScale() - 1.0) < 1e-6);
    CHECK(app.ActiveGamepadRumbleCount() == 0u);
    CHECK(!app.QueryGamepadHapticsMotors(0u).IsActive());
    CHECK(feelSink.writeCount == 0u);

    // Next valid idle step proves zero leftover staged feel ops leak after rollback!
    host.nextAction = FullStackScriptHost::Action::Idle;
    OK(app.StepFixedTicks(1u));
    dev.CompleteAllSubmissions();
    CHECK(app.CommittedStepCount() == feelStepsBeforeFail + 1u);
    CHECK(!app.IsGameplayHitstopActive());
    CHECK(app.GameplayHitstopRemainingSeconds() == 0.0);
    CHECK(fabs(app.GameplayTimeScale() - 1.0) < 1e-6);
    CHECK(app.ActiveGamepadRumbleCount() == 0u);
    CHECK(feelSink.writeCount == 0u);

    // Committed script step: TriggerHitstop(0.20) + SetTimeScale(0.5) + TriggerHapticsPulse(0, 0.75, 0.35, 180)
    // MUST commit live into KernelTimeScaleController & PalHapticsController AND update C23/C24 telemetry!
    host.nextAction = FullStackScriptHost::Action::TriggerFeelCommit;
    OK(app.StepFixedTicks(1u));
    dev.CompleteAllSubmissions();
    CHECK(app.IsGameplayHitstopActive());
    CHECK(app.GameplayHitstopRemainingSeconds() > 0.15 && app.GameplayHitstopRemainingSeconds() <= 0.21);
    CHECK(fabs(app.GameplayTimeScale() - 0.5) < 1e-6);
    CHECK(app.ActiveGamepadRumbleCount() == 1u);
    const RuntimeHapticsMotorState expectedFeelMotors{0.75f, 0.35f};
    CHECK(app.QueryGamepadHapticsMotors(0u) == expectedFeelMotors);
    CHECK(feelSink.writeCount == 1u && feelSink.lastSlot == 0u && feelSink.lastGen == padGen &&
          feelSink.lastMotors == expectedFeelMotors);

    {
        const diag::SubsystemTelemetrySnapshot snapFeel = collector.CaptureSnapshot();
        CHECK(snapFeel.HasFrameTiming() && snapFeel.HasRenderBatchShader());
        CHECK(snapFeel.frameTiming.hitstopActive);
        CHECK(snapFeel.frameTiming.timeScaleMilli == 500u);
        CHECK(snapFeel.frameTiming.sampleCount > 0u);

        auto probeFeelRes =
            externalProbe.InspectSceneJson(probe::Request{extSession.sessionId, extSession.worldEpoch, ++probeReqId});
        OK(probeFeelRes);
        CHECK(Contains(probeFeelRes.Value().View(), "\"frameTiming\":{"));
        CHECK(Contains(probeFeelRes.Value().View(), "\"hitstopActive\":true"));
        CHECK(Contains(probeFeelRes.Value().View(), "\"timeScaleMilli\":500"));

        auto devFeelRes = app.InspectDevSceneJson();
        OK(devFeelRes);
        CHECK(Contains(devFeelRes.Value().View(), "\"hitstopActive\":true"));
        CHECK(Contains(devFeelRes.Value().View(), "\"timeScaleMilli\":500"));
    }

    // Advance 50ms under hitstop: 0 fixed steps committed, hitstop shrinks, 180ms haptics still active.
    const uint64_t stepsBeforeHitstopFrame = app.CommittedStepCount();
    OK(app.AdvanceFrame(0.05));
    dev.CompleteAllSubmissions();
    CHECK(app.CommittedStepCount() == stepsBeforeHitstopFrame);
    CHECK(app.IsGameplayHitstopActive());
    CHECK(app.ActiveGamepadRumbleCount() == 1u);

    // Advance 200ms: both hitstop (200ms) and haptics (180ms) expire; hardware sink receives zero write!
    const uint32_t zerosBeforeExpiry = feelSink.zeroWriteCount;
    OK(app.AdvanceFrame(0.20));
    dev.CompleteAllSubmissions();
    CHECK(!app.IsGameplayHitstopActive());
    CHECK(app.ActiveGamepadRumbleCount() == 0u);
    CHECK(!app.QueryGamepadHapticsMotors(0u).IsActive());
    CHECK(feelSink.zeroWriteCount == zerosBeforeExpiry + 1u);
    {
        const diag::SubsystemTelemetrySnapshot snapPostHitstop = collector.CaptureSnapshot();
        CHECK(!snapPostHitstop.frameTiming.hitstopActive);
        CHECK(snapPostHitstop.frameTiming.timeScaleMilli == 500u);
    }

    // Re-trigger live feel state right before Section 8 Restart() to verify clean Restart reset!
    // Also exercise CORE-25 full-stack 2-worker Stage::PostUpdate rollback (Scene + Script + UI + Time + Haptics)
    // followed by clean retry and next-valid-step with live C23/C24 telemetry verification!
    {
        OK(app.SetGameplayTimeScale(0.75));
        OK(app.TriggerGameplayHitstop(0.0625));
        const uint64_t hashBeforeTx = app.ComputeWorldStateHash();
        const uint64_t stepsBeforeTx = app.CommittedStepCount();
        const int64_t scoreBeforeTx = host.fieldScore;
        const uint32_t sinkBeforeTx = feelSink.writeCount;
        const uint32_t toastsBeforeTx = QueryRuntimeUiToastStats(app).activeVisibleCount;

        host.nextAction = FullStackScriptHost::Action::Core25FullStackCrossModuleMutate;
        visFault.failNext.store(true, std::memory_order_release);
        const Result<void> txFailRes = app.StepFixedTicks(1u);
        CHECK(txFailRes.IsErr() && txFailRes.Code() == ErrorCode::InternalError);
        CHECK(!visFault.failNext.load(std::memory_order_acquire));
        dev.CompleteAllSubmissions();
        CHECK(app.CommittedStepCount() == stepsBeforeTx);
        CHECK(app.ComputeWorldStateHash() == hashBeforeTx);
        CHECK(host.fieldScore == scoreBeforeTx);
        CHECK(fabs(app.GameplayTimeScale() - 0.75) < 1e-6);
        CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.0625) < 1e-4);
        CHECK(feelSink.writeCount == sinkBeforeTx);
        CHECK(app.ActiveGamepadRumbleCount() == 0u);
        CHECK(QueryRuntimeUiToastStats(app).activeVisibleCount == toastsBeforeTx);

        // Next idle step proves zero leaked ops after 2-worker PostUpdate rollback.
        host.nextAction = FullStackScriptHost::Action::Idle;
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(app.CommittedStepCount() == stepsBeforeTx + 1u);
        CHECK(host.fieldScore == scoreBeforeTx);
        CHECK(fabs(app.GameplayTimeScale() - 0.75) < 1e-6);
        CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.0625) < 1e-4);
        CHECK(feelSink.writeCount == sinkBeforeTx);

        // Retry with fault cleared commits all 6 modules atomically once!
        host.nextAction = FullStackScriptHost::Action::Core25FullStackCrossModuleMutate;
        OK(app.StepFixedTicks(1u));
        dev.CompleteAllSubmissions();
        CHECK(app.CommittedStepCount() == stepsBeforeTx + 2u);
        CHECK(host.fieldScore == scoreBeforeTx + 50);
        CHECK(fabs(app.GameplayTimeScale() - 0.50) < 1e-6);
        CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.125) < 1e-4);
        CHECK(app.ActiveGamepadRumbleCount() == 1u);
        CHECK(feelSink.writeCount == sinkBeforeTx + 1u);
    }

    // Re-trigger live feel state right before Section 8 Restart() to verify clean Restart reset!
    host.nextAction = FullStackScriptHost::Action::TriggerFeelCommit;
    OK(app.StepFixedTicks(1u));
    dev.CompleteAllSubmissions();
    CHECK(app.IsGameplayHitstopActive());
    CHECK(app.ActiveGamepadRumbleCount() == 1u);
    const uint32_t zerosBeforeRestart = feelSink.zeroWriteCount;

    // ------------------------------------------------------------------------
    // 8. Clean Restart() + Shutdown() -> 0 GPU liveResources & 0 HeapAllocator Leaks
    // ------------------------------------------------------------------------
    OK(app.Restart());
    dev.CompleteAllSubmissions();

    // Restart clears hitstop, resets timeScale to 1.0, and cancels active haptics (emitting zero write to sink).
    CHECK(!app.IsGameplayHitstopActive());
    CHECK(fabs(app.GameplayTimeScale() - 1.0) < 1e-6);
    CHECK(app.ActiveGamepadRumbleCount() == 0u);
    CHECK(!app.QueryGamepadHapticsMotors(0u).IsActive());
    CHECK(feelSink.zeroWriteCount == zerosBeforeRestart + 1u);

    // Theme & pinned core UI/font assets persist across Restart; transient toasts, tabs, vlist, and chat cleanly reset while HUD stays live!
    CHECK(QueryRuntimeUiThemeState(app).activeThemeId.Equals(StringView("high_contrast")));
    CHECK(QueryRuntime2DAssetResidencyBreakdown(app).totalTierPinnedBytes > 0u);
    CHECK(QueryRuntimeUiToastStats(app).activeVisibleCount == 0u);
    CHECK(QueryRuntimeUiTabGroupState(app, StringView("tabs_win"), StringView("main_tabs")).Code() ==
          ErrorCode::NotFound);
    CHECK(QueryScriptUiVirtualListRange(app, StringView("inv_10k")).Code() == ErrorCode::NotFound);
    CHECK(QueryScriptUiChatLogStats(app, StringView("guild_chat")).Code() == ErrorCode::NotFound);
    CHECK(g_observedStack->IsWindowAlive(StringView("hud")));
    CHECK(g_observedStack->IsWindowElementHitTarget(StringView("hud"), StringView("btn_hud_ok")));

    // Trigger live script haptics right before Shutdown() to verify Shutdown() emits zero write & zero leaks!
    host.nextAction = FullStackScriptHost::Action::TriggerFeelCommit;
    OK(app.StepFixedTicks(1u));
    dev.CompleteAllSubmissions();
    CHECK(app.ActiveGamepadRumbleCount() == 1u);
    const uint32_t zerosBeforeShutdown = feelSink.zeroWriteCount;

    OK(app.RenderFrame());
    dev.CompleteAllSubmissions();

    OK(externalProbe.Close());
    app.DisableDevObservation();
    app.Shutdown();
    CHECK(feelSink.zeroWriteCount == zerosBeforeShutdown + 1u);
    CHECK(!feelSink.lastMotors.IsActive());
    CHECK(dev.WaitIdle().IsOk() && dev.Stats().liveResources == 0u);

    // 8b. Live UiSystem cluster-safe paragraph layout & caret editing (after Runtime2DApp releases RmlUi)
    CHECK(VerifyUiSystemLiveClusterCaretApis(alloc, dev, c13ClusterCount));
    CHECK(dev.WaitIdle().IsOk() && dev.Stats().liveResources == 0u);

    devRes.Value().Reset();
    return true;
}

} // namespace

int main() {
    HeapAllocator heap;
    const bool ok = RunWave8FullStackIntegration(heap);
    const uint64_t leaks = heap.ActiveCount() + heap.ActiveBytes() + heap.InvalidDeallocationCount() +
                           heap.CrossContextDeallocationCount();
    if (!ok || leaks != 0u || g_failures != 0) {
        fprintf(stderr, "NOVA_WAVE8_INTEGRATION_TESTS FAIL checks=%d failures=%d leaks=%llu\n", g_checks, g_failures,
                static_cast<unsigned long long>(leaks));
        return 1;
    }
    printf("NOVA_WAVE8_INTEGRATION_TESTS PASS checks=%d failures=%d leaks=0\n", g_checks, g_failures);
    return 0;
}
