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

#include "ai_probe.hpp"
#include "backends/null/null_device.hpp"
#include "batcher2d.hpp"
#include "complex_text.hpp"
#include "data/nef1_compiler.hpp"
#include "diagnostics.hpp"
#include "graphics2d.hpp"
#include "memory/allocator.hpp"
#include "presentation/vfx/live_vfx_multi_node.hpp"
#include "registry/schema_evolution.hpp"
#include "renderer_2d.hpp"
#include "runtime_app.hpp"
#include "script_world_api.hpp"
#include "ui_dom.hpp"
#include "ui_system.hpp"
#include "ui_window_stack.hpp"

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
    Runtime2DApp app;
    diag::TelemetryCollector collector;

    ProjectConfig cfg{};
    cfg.allocator = alloc;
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
    CHECK(snap.HasJobs() && snap.HasUi() && snap.HasVfx() && snap.HasScripting());
    CHECK(snap.jobs.activeWorkers == app.WorkerThreadCount());
    CHECK(snap.jobs.waves > 0u && snap.jobs.claimed > 0u);
    CHECK(StringView(snap.ui.activeThemeId) == StringView("high_contrast"));
    CHECK(snap.ui.virtualListActiveCount == 1u);
    CHECK(snap.ui.activeToastCount == 1u);
    CHECK(snap.vfx.activeInstances >= 1u && snap.vfx.activeCpuGroups >= 2u);
    CHECK(snap.scripting.reloadGeneration == 1u && snap.scripting.structuredErrorCount == 1u &&
          snap.scripting.activeAliasCount == 2u);

    auto probeJsonRes =
        externalProbe.InspectSceneJson(probe::Request{extSession.sessionId, extSession.worldEpoch, ++probeReqId});
    OK(probeJsonRes);
    const StringView probeJs = probeJsonRes.Value().View();
    CHECK(Contains(probeJs, "\"jobs\":{"));
    CHECK(Contains(probeJs, "\"uiTheme\":{"));
    CHECK(Contains(probeJs, "\"vfx\":{"));
    CHECK(Contains(probeJs, "\"scripting\":{"));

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

    // Built-in dev probe reflects the exact same live sections
    auto devJsonRes = app.InspectDevSceneJson();
    OK(devJsonRes);
    CHECK(Contains(devJsonRes.Value().View(), "\"jobs\":{"));
    CHECK(Contains(devJsonRes.Value().View(), "\"uiTheme\":{"));
    CHECK(Contains(devJsonRes.Value().View(), "\"vfx\":{"));
    CHECK(Contains(devJsonRes.Value().View(), "\"scripting\":{"));

    // ------------------------------------------------------------------------
    // 8. Clean Restart() + Shutdown() -> 0 GPU liveResources & 0 HeapAllocator Leaks
    // ------------------------------------------------------------------------
    OK(app.Restart());
    dev.CompleteAllSubmissions();

    // Theme persists across Restart; transient toasts, tabs, vlist, and chat cleanly reset while HUD stays live!
    CHECK(QueryRuntimeUiThemeState(app).activeThemeId.Equals(StringView("high_contrast")));
    CHECK(QueryRuntimeUiToastStats(app).activeVisibleCount == 0u);
    CHECK(QueryRuntimeUiTabGroupState(app, StringView("tabs_win"), StringView("main_tabs")).Code() ==
          ErrorCode::NotFound);
    CHECK(QueryScriptUiVirtualListRange(app, StringView("inv_10k")).Code() == ErrorCode::NotFound);
    CHECK(QueryScriptUiChatLogStats(app, StringView("guild_chat")).Code() == ErrorCode::NotFound);
    CHECK(g_observedStack->IsWindowAlive(StringView("hud")));
    CHECK(g_observedStack->IsWindowElementHitTarget(StringView("hud"), StringView("btn_hud_ok")));

    OK(app.RenderFrame());
    dev.CompleteAllSubmissions();

    OK(externalProbe.Close());
    app.DisableDevObservation();
    app.Shutdown();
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
