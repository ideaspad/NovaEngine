#include "budget_app.hpp"

#include <new>
#include <stdio.h>
#include <string.h>

#include "batcher2d.hpp"
#include "canvas_composer.hpp"
#include "vfx_canvas_output.hpp"
#include "graphics2d.hpp"
#include "ui.hpp"
#include "vfx.hpp"

namespace nova::budget2d {
namespace {

inline constexpr uint16_t kWorldCanvasId = 1u;
inline constexpr uint16_t kScreenCanvasId = 2u;
inline constexpr uint64_t kVfxWorldKey = 1u;
inline constexpr float kFixedDt = 1.0f / 60.0f;

inline constexpr uint8_t kStarPng[] = {
#include "star.inc"
};

// A fixed Chinese HUD for the two script budget profiles.
inline constexpr char kHudRml[] =
    "<rml>\n"
    "<head>\n"
    "    <title>\xE8\xB4\x9F\xE8\xBD\xBD\xE6\xB5\x8B\xE9\x87\x8F Nova2D</title>\n"
    "    <link type=\"text/rcss\" href=\"hud.rcss\"/>\n"
    "</head>\n"
    "<body data-model=\"hud\">\n"
    "    <div id=\"hud_bar\">\n"
    "        <div id=\"hud_title\">{{ title_text }}</div>\n"
    "        <div id=\"hud_score\">{{ score_text }}</div>\n"
    "        <div id=\"hud_status\">{{ status_text }}</div>\n"
    "        <button id=\"boost_btn\" data-event-click=\"ui_boost(1)\">\xE5\x8A\xA0\xE9\x80\x9F\xE5\x8A\xA0\xE5\x88\x86</button>\n"
    "        <button id=\"restart_btn\" data-event-click=\"ui_restart(1)\">\xE9\x87\x8D\xE6\x96\xB0\xE5\xBC\x80\xE5\xA7\x8B</button>\n"
    "    </div>\n"
    "</body>\n"
    "</rml>\n";

inline constexpr char kHudRcss[] =
    "body { font-family: \"Microsoft YaHei\"; font-size: 18px; width: 100%; height: 100%; background-color: transparent; color: #f8fafc; }\n"
    "#hud_bar { display: block; position: absolute; left: 8px; top: 8px; width: 624px; height: 80px; background-color: #142033; }\n"
    "#hud_title { display: block; position: absolute; left: 14px; top: 10px; width: 380px; height: 28px; color: #f8fafc; }\n"
    "#hud_score { display: block; position: absolute; left: 14px; top: 44px; width: 170px; height: 28px; color: #fde047; }\n"
    "#hud_status { display: block; position: absolute; left: 192px; top: 44px; width: 214px; height: 28px; color: #38bdf8; }\n"
    "button { display: block; position: absolute; top: 16px; width: 86px; height: 36px; padding-top: 12px; padding-left: 10px; color: #ffffff; }\n"
    "#boost_btn { left: 416px; background-color: #2563eb; }\n"
    "#restart_btn { left: 520px; background-color: #dc2626; }\n";

[[nodiscard]] Error MakeErr(ErrorCode code, const char* msg, uint32_t pos = 0u) noexcept {
    return Error{code, StringView("Budget2D.App"), StringView(msg), pos};
}

void CopyUtf8(char* dst, size_t cap, StringView src) noexcept {
    if (dst == nullptr || cap == 0u) {
        return;
    }
    if (src.Data() == nullptr || src.Size() == 0u) {
        dst[0] = '\0';
        return;
    }
    const size_t n = src.Size() < (cap - 1u) ? src.Size() : (cap - 1u);
    memcpy(dst, src.Data(), n);
    dst[n] = '\0';
}

[[nodiscard]] vfx::EmitterDesc MakeTrailEmitter(rhi::TextureHandle trailTex,
                                                rhi::TextureHandle particleTex) noexcept {
    vfx::EmitterDesc d{};
    d.emitterId = 801u;
    d.simulation.maxParticles = 32u;
    d.simulation.localSpace = false;
    d.simulation.simMode = vfx::SimMode::CpuOnly;
    d.simulation.dimensionMode = 2u;
    d.simulation.seed = UINT64_C(0x55AA2468ACE01357);
    d.simulation.streamId = 11u;
    d.attributeMask = vfx::Attr_Position | vfx::Attr_Velocity | vfx::Attr_Color | vfx::Attr_Age |
                      vfx::Attr_Lifetime | vfx::Attr_Size | vfx::Attr_Rotation | vfx::Attr_SubUV;
    d.spawnRate = 110.0f;
    d.bursts[0] = vfx::BurstEntry{0.0f, 6u, 1u, 0.1f};
    d.burstCount = 1u;
    d.lifetimeMin = 0.25f;
    d.lifetimeMax = 0.50f;
    d.initShape.kind = vfx::InitShapeKind::Circle;
    d.initShape.radius = 8.0f;
    d.velocityMin = vfx::Vec3(-28.0f, -26.0f, 0.0f);
    d.velocityMax = vfx::Vec3(28.0f, 22.0f, 0.0f);
    d.radialSpeedMin = 6.0f;
    d.radialSpeedMax = 18.0f;
    d.initialSizeMin = Vec2(10.0f, 10.0f);
    d.initialSizeMax = Vec2(15.0f, 15.0f);
    d.initialColorRGBA = render::PackRGBA8(255u, 208u, 64u, 255u);
    d.defaultZDepth = 0.35f;
    d.gravity = vfx::Vec3(0.0f, 16.0f, 0.0f);
    d.drag = 0.15f;
    d.sizeOverLife.keys[0] = vfx::SizeKey{0.0f, Vec2(12.0f, 12.0f)};
    d.sizeOverLife.keys[1] = vfx::SizeKey{0.5f, Vec2(16.0f, 16.0f)};
    d.sizeOverLife.keys[2] = vfx::SizeKey{1.0f, Vec2(8.0f, 8.0f)};
    d.sizeOverLife.keyCount = 3u;
    d.colorOverLife.keys[0] = vfx::ColorKey{0.0f, render::PackRGBA8(255u, 232u, 88u, 255u)};
    d.colorOverLife.keys[1] = vfx::ColorKey{1.0f, render::PackRGBA8(255u, 96u, 32u, 210u)};
    d.colorOverLife.keyCount = 2u;
    d.subUv.columns = 2u;
    d.subUv.rows = 2u;
    d.subUv.frameCount = 4u;
    d.subUv.fps = 0.0f;
    d.subUv.loop = true;

    d.ribbon.enabled = true;
    d.ribbon.maxPoints = 20u;
    d.ribbon.pointLifetime = 0.55f;
    d.ribbon.minVertexDistance = 2.0f;
    d.ribbon.widthStart = 18.0f;
    d.ribbon.widthEnd = 7.0f;
    d.ribbon.colorStartRGBA = render::PackRGBA8(64u, 224u, 255u, 255u);
    d.ribbon.colorEndRGBA = render::PackRGBA8(32u, 112u, 255u, 220u);
    d.ribbon.zDepth = 0.42f;

    d.outputs[0] = vfx::OutputConfig{};
    d.outputs[0].type = vfx::OutputType::CanvasTrail;
    d.outputs[0].canvasTarget = vfx::CanvasTarget::WorldCanvas;
    d.outputs[0].texture = trailTex;
    d.outputs[0].sortingLayer = 1;
    d.outputs[0].zIndex = 0;
    d.outputs[0].zDepth = 0.42f;

    d.outputs[1] = vfx::OutputConfig{};
    d.outputs[1].type = vfx::OutputType::CanvasQuad;
    d.outputs[1].canvasTarget = vfx::CanvasTarget::WorldCanvas;
    d.outputs[1].texture = particleTex;
    d.outputs[1].sortingLayer = 1;
    d.outputs[1].zIndex = 1;
    d.outputs[1].zDepth = 0.35f;

    d.outputCount = 2u;
    return d;
}

} // namespace

struct BudgetAppImpl {
    AllocatorContext allocator{};
    rhi::IDevice* device = nullptr;
    uint32_t width = kDefaultWidth;
    uint32_t height = kDefaultHeight;
    float dpr = 1.0f;
    bool scriptBackendReady = false;
    bool scriptProgramReady = false;

    runtime2d::Renderer2D renderer;
    render::CanvasComposer composer;
    render::Graphics2D graphics;
    render::Batcher2D batcher;

    // Universal fixed-step gameplay clock state (zero custom animation dependency)
    uint64_t simTick = 0u;
    uint32_t fixedStepEvents = 0u;
    uint32_t boostTimerTicks = 0u;
    bool activePhase = false;
    float boostOffsetY = 0.0f;
    float pulseScale = 1.0f;

    // Real engine/vfx state
    vfx::VfxSystem vfxSystem;
    runtime2d::CanvasQuadOutput2D quadOut;
    runtime2d::CanvasTrailOutput2D trailOut;
    vfx::EffectInstanceHandle vfxHandle{};

    // Real RmlUi 6.1 Chinese HUD with WebCanvasGlyphRasterizer (Shipping WebGL2 only)
#if defined(__EMSCRIPTEN__)
    Unique<ui::WebCanvasGlyphRasterizer> ownedRasterizer;
#else
#error "tests/wasm_budget_2d requires Emscripten (__EMSCRIPTEN__)"
#endif
    ui::IGlyphRasterizer* activeRasterizer = nullptr;
    ui::UiSystem uiSystem;
    ui::UiContextHandle uiCtx{};
    ui::UiDocumentHandle uiDoc{};
    ui::UiElementHandle elHudBar{};
    ui::UiElementHandle elHudTitle{};
    ui::UiElementHandle elHudScore{};
    ui::UiElementHandle elHudStatus{};
    ui::UiElementHandle elBoostBtn{};
    ui::UiElementHandle elRestartBtn{};

    // Authoritative gameplay world state (mutated by daScript AOT or .nvprog)
    WorldState world{};
    uint32_t restartCount = 0u;
    char titleUtf8[64]{};
    char scoreTextUtf8[64]{};
    char statusTextUtf8[96]{};
    runtime2d::RenderFrameStats lastRenderStats{};

    [[nodiscard]] Vec2 MapArenaToScreen(float ax, float ay) const noexcept {
        const float playX0 = 16.0f;
        const float playY0 = 104.0f;
        const float playW = static_cast<float>(width) - 32.0f;
        const float playH = static_cast<float>(height) - 116.0f;
        const float sx = playX0 + (ax / static_cast<float>(kArenaWidth)) * playW;
        const float sy = playY0 + (ay / static_cast<float>(kArenaHeight)) * playH;
        return Vec2(sx, sy);
    }

    [[nodiscard]] Vec2 PlayerScreenPos() const noexcept {
        return MapArenaToScreen(static_cast<float>(world.playerX), static_cast<float>(world.playerY));
    }

    void ResetFixedClockState() noexcept {
        simTick = 0u;
        fixedStepEvents = 0u;
        boostTimerTicks = 0u;
        activePhase = false;
        boostOffsetY = 0.0f;
        pulseScale = 1.0f;
    }

    void AdvanceFixedClockOneTick(bool triggerBoost) noexcept {
        ++simTick;
        const uint64_t phaseTick = simTick % 30u;
        if (phaseTick == 4u || phaseTick == 15u) {
            ++fixedStepEvents;
        }
        activePhase = (phaseTick >= 4u && phaseTick < 15u);
        if (triggerBoost) {
            boostTimerTicks = 15u;
        }
        if (boostTimerTicks > 0u) {
            const float progress = static_cast<float>(15u - boostTimerTicks) / 15.0f;
            boostOffsetY = -10.0f * (1.0f - progress);
            --boostTimerTicks;
        } else {
            boostOffsetY = 0.0f;
        }
        const float half = (phaseTick <= 15u) ? (static_cast<float>(phaseTick) / 15.0f)
                                              : (static_cast<float>(30u - phaseTick) / 15.0f);
        pulseScale = 1.00f + 0.18f * half;
    }

    [[nodiscard]] Result<void> RespawnVfxFresh() noexcept {
        if (vfxHandle.IsValid()) {
            (void)vfxSystem.StopEffect(vfxHandle, true);
            (void)vfxSystem.DestroyEffect(vfxHandle);
            vfxHandle = vfx::EffectInstanceHandle{};
        }
        vfxSystem.ClearAllTrails(kVfxWorldKey);
        quadOut.Reset();
        trailOut.Reset();

        const vfx::EmitterDesc em = MakeTrailEmitter(renderer.TrailTexture(), renderer.ParticleTexture());
        const vfx::EffectAssetDesc assetDesc{UINT64_C(0x5202), Span<const vfx::EmitterDesc>(&em, 1u)};
        Result<vfx::CompiledEffectAsset> compiled = vfx::CompileEffectAsset(assetDesc, allocator);
        if (compiled.IsErr()) {
            return compiled.GetError();
        }
        const Vec2 p = PlayerScreenPos();
        Result<vfx::EffectInstanceHandle> spawned =
            vfxSystem.SpawnEffect(compiled.Value(), kVfxWorldKey, vfx::Vec3(p.x, p.y, 0.0f));
        if (spawned.IsErr()) {
            return spawned.GetError();
        }
        vfxHandle = spawned.Value();
        return Result<void>::Success();
    }

    [[nodiscard]] Result<void> SyncUiDataModel() noexcept {
        snprintf(scoreTextUtf8, sizeof(scoreTextUtf8), "\xE5\xBE\x97\xE5\x88\x86: %d", world.score); // "得分: N"
        const char* ruleLabel = (world.ruleId == kRuleIdB) ? "\xE8\xA7\x84\xE5\x88\x99" "B" // "规则B"
                                                           : "\xE8\xA7\x84\xE5\x88\x99" "A"; // "规则A"
        snprintf(statusTextUtf8, sizeof(statusTextUtf8), "\xE7\x8A\xB6\xE6\x80\x81: %s \xE5\xBE\x97\xE5\x88\x86:%d",
                 ruleLabel, world.score);
        Result<void> step = uiSystem.SetFieldText(uiCtx, StringView("hud"), StringView("title_text"),
                                                  StringView(titleUtf8));
        if (step.IsOk()) {
            step = uiSystem.SetFieldText(uiCtx, StringView("hud"), StringView("score_text"),
                                         StringView(scoreTextUtf8));
        }
        if (step.IsOk()) {
            step = uiSystem.SetFieldText(uiCtx, StringView("hud"), StringView("status_text"),
                                         StringView(statusTextUtf8));
        }
        return step;
    }

    [[nodiscard]] Result<void> ResetAllState(bool countRestart) noexcept {
        if (!scriptProgramReady) {
            return Result<void>::Failure(MakeErr(ErrorCode::InvalidState, "script program not loaded", 20u));
        }
        const int32_t initRc = ScriptInitWorld(world, kDefaultSeed, kDefaultWorldKey, kDefaultLevelId);
        if (initRc != kScriptOk) {
            return Result<void>::Failure(MakeErr(ErrorCode::InvalidState, "ScriptInitWorld failed", 21u));
        }
        if (countRestart) {
            ++restartCount;
        }
        ResetFixedClockState();
        Result<void> step = RespawnVfxFresh();
        if (step.IsErr()) {
            return step;
        }

        ui::UiActionEvent scratch[16]{};
        (void)uiSystem.DrainActionEvents(uiCtx, Span<ui::UiActionEvent>(scratch, 16u));
        step = uiSystem.SetDispatchContext(uiCtx, kVfxWorldKey, 1u, 1u);
        if (step.IsOk()) {
            step = uiSystem.BeginStep(uiCtx, 1u);
        }
        if (step.IsOk()) {
            step = SyncUiDataModel();
        }
        if (step.IsOk()) {
            step = uiSystem.UpdateContext(uiCtx, 0.0);
        }
        return step;
    }

    static void OnUiTextureInvalidated(void* userData, rhi::TextureHandle texture,
                                       ui::UiBridgeTextureInvalidationReason) noexcept {
        auto* self = static_cast<BudgetAppImpl*>(userData);
        if (self == nullptr) {
            return;
        }
        if (texture.IsValid()) {
            self->renderer.InvalidateExternalTextureView(texture);
        } else {
            self->renderer.InvalidateAllExternalTextureViews();
        }
    }

    void ShutdownAll() noexcept {
        if (device != nullptr && !device->IsLost()) {
            (void)device->WaitIdle();
        }
        // Release cached external texture views (e.g., RmlUi glyph atlas pages)
        // before UiSystem destroys its textures, matching Runtime2DApp::Shutdown().
        renderer.ReleaseExternalTextureViews();
        if (uiSystem.IsInitialized()) {
            uiSystem.SetTextureInvalidationCallback(nullptr, nullptr);
            if (uiDoc.IsValid()) {
                (void)uiSystem.CloseDocument(uiCtx, uiDoc);
                uiDoc = ui::UiDocumentHandle{};
            }
            if (uiCtx.IsValid()) {
                (void)uiSystem.DestroyContext(uiCtx);
                uiCtx = ui::UiContextHandle{};
            }
            uiSystem.Shutdown();
        }
        activeRasterizer = nullptr;
        ownedRasterizer.Reset();
        if (vfxHandle.IsValid()) {
            (void)vfxSystem.DestroyEffect(vfxHandle);
            vfxHandle = vfx::EffectInstanceHandle{};
        }
        vfxSystem.Shutdown();
        quadOut.Reset();
        trailOut.Reset();
        batcher.Reset();
        graphics.ResetState();
        renderer.Shutdown();
        if (device != nullptr && !device->IsLost()) {
            (void)device->WaitIdle();
            device->CollectGarbage();
        }
        if (scriptBackendReady) {
            ShutdownScriptBackend();
            scriptBackendReady = false;
            scriptProgramReady = false;
        }
    }
};

BudgetApp::~BudgetApp() {
    Shutdown();
}

Result<void> BudgetApp::Initialize(const BudgetAppConfig& config) noexcept {
    Shutdown();
    if (!config.allocator.IsValid() || config.device == nullptr || config.width == 0u || config.height == 0u) {
        return Result<void>::Failure(MakeErr(ErrorCode::InvalidArgument, "invalid BudgetAppConfig", 1u));
    }
    m_allocator = config.allocator;
    void* mem = m_allocator.AllocateRaw(sizeof(BudgetAppImpl), alignof(BudgetAppImpl));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeErr(ErrorCode::OutOfMemory, "BudgetAppImpl alloc failed", 2u));
    }
    BudgetAppImpl* impl = ::new (mem) BudgetAppImpl();
    m_impl = impl;

    impl->allocator = config.allocator;
    impl->device = config.device;
    impl->width = config.width;
    impl->height = config.height;
    impl->dpr = config.dpr > 0.25f ? config.dpr : 1.0f;
    CopyUtf8(impl->titleUtf8, sizeof(impl->titleUtf8),
             StringView("\xE8\xB4\x9F\xE8\xBD\xBD\xE6\xB5\x8B\xE9\x87\x8F Nova2D"));

    // 1. Initialize script backend (Tier A Standalone Nano AOT or Tier B C40-NoFusion-Oz)
    if (InitScriptBackend() != kScriptOk) {
        Shutdown();
        return Result<void>::Failure(MakeErr(ErrorCode::InvalidState, "InitScriptBackend failed", 3u));
    }
    impl->scriptBackendReady = true;
    const ScriptRuntimeInfo sinfo = QueryScriptRuntimeInfo();
    impl->scriptProgramReady = !sinfo.supportsDynamicSwap;

    // 2. Initialize Renderer2D (WebGL2)
    runtime2d::Renderer2DConfig rcfg{};
    rcfg.allocator = impl->allocator;
    rcfg.device = impl->device;
    rcfg.width = impl->width;
    rcfg.height = impl->height;
    rcfg.colorFormat = rhi::Format::RGBA8Unorm;
    rcfg.createOffscreenTarget = true;
    Result<void> step = impl->renderer.Initialize(rcfg);

    if (step.IsOk()) {
        step = impl->renderer.LoadExternalSpriteTextureFromPngBytes({kStarPng, sizeof(kStarPng)});
    }

    // 3. Initialize CanvasComposer + Graphics2D + Batcher2D
    if (step.IsOk()) {
        step = impl->composer.RegisterWorldCanvas(kWorldCanvasId, 1u, render::kWorldCanvasDefaultOrder);
    }
    if (step.IsOk()) {
        step = impl->composer.RegisterScreenCanvas(kScreenCanvasId, 1u, render::kScreenCanvasDefaultOrder);
    }
    if (step.IsOk()) {
        step = impl->graphics.Initialize(impl->allocator, 2048u, 4096u, 8192u);
    }
    if (step.IsOk()) {
        step = impl->batcher.Initialize(impl->allocator, 2048u, 4096u, 8192u);
    }

    // 4. Initialize VFX2D system
    if (step.IsOk()) {
        step = impl->vfxSystem.Initialize(impl->allocator, impl->device->GetCaps(), 16u);
    }
    if (step.IsOk()) {
        step = impl->quadOut.Initialize(impl->allocator, 128u);
    }
    if (step.IsOk()) {
        step = impl->trailOut.Initialize(impl->allocator, 64u);
    }
    if (step.IsOk()) {
        step = impl->vfxSystem.RegisterOutput(&impl->quadOut);
    }
    if (step.IsOk()) {
        step = impl->vfxSystem.RegisterOutput(&impl->trailOut);
    }

    // 6. Initialize real RmlUi 6.1 UiSystem with WebCanvasGlyphRasterizer
    if (step.IsOk()) {
#if defined(__EMSCRIPTEN__)
        impl->ownedRasterizer = MakeUnique<ui::WebCanvasGlyphRasterizer>(impl->allocator, impl->dpr);
#else
#error "tests/wasm_budget_2d requires Emscripten (__EMSCRIPTEN__)"
#endif
        impl->activeRasterizer = impl->ownedRasterizer.Get();
        if (impl->activeRasterizer == nullptr) {
            step = Result<void>::Failure(MakeErr(ErrorCode::OutOfMemory, "glyph rasterizer alloc failed", 4u));
        }
    }
    if (step.IsOk()) {
        ui::UiSystemConfig ucfg{};
        ucfg.allocator = impl->allocator;
        ucfg.device = impl->device;
        ucfg.graphics2D = &impl->graphics;
        ucfg.rasterizer = impl->activeRasterizer;
        ucfg.atlasConfig.pageWidth = 512u;
        ucfg.atlasConfig.pageHeight = 512u;
        ucfg.atlasConfig.maxPages = 2u;
        ucfg.atlasConfig.paddingPx = 1u;
        ucfg.uiCanvasId = kScreenCanvasId;
        ucfg.uiCanvasOrder = render::kScreenCanvasDefaultOrder;
        ucfg.uiViewportId = 1u;
        ucfg.meshSubmitMode = ui::UiMeshSubmitMode::Auto;
        step = impl->uiSystem.Initialize(ucfg);
    }
    if (step.IsOk()) {
        impl->uiSystem.SetTextureInvalidationCallback(&BudgetAppImpl::OnUiTextureInvalidated, impl);
    }
    if (step.IsOk()) {
        step = impl->uiSystem.SetMemoryFile(StringView("ui/hud.rml"), StringView(kHudRml));
        if (step.IsOk()) {
            step = impl->uiSystem.SetMemoryFile(StringView("ui/hud.rcss"), StringView(kHudRcss));
        }
        if (step.IsOk()) {
            step = impl->uiSystem.SetMemoryFile(StringView("hud.rcss"), StringView(kHudRcss));
        }
    }
    if (step.IsOk()) {
        Result<ui::UiContextHandle> ctxRes = impl->uiSystem.CreateContext(
            StringView("budget_hud"), static_cast<int32_t>(impl->width), static_cast<int32_t>(impl->height),
            impl->dpr);
        if (ctxRes.IsErr()) {
            step = ctxRes.GetError();
        } else {
            impl->uiCtx = ctxRes.Value();
        }
    }
    if (step.IsOk()) {
        step = impl->uiSystem.CreateDataModel(impl->uiCtx, StringView("hud"));
    }
    if (step.IsOk()) {
        step = impl->uiSystem.RegisterFieldText(impl->uiCtx, StringView("hud"), StringView("title_text"),
                                                StringView(impl->titleUtf8));
    }
    if (step.IsOk()) {
        step = impl->uiSystem.RegisterFieldText(impl->uiCtx, StringView("hud"), StringView("score_text"),
                                                StringView("\xE5\xBE\x97\xE5\x88\x86: 0"));
    }
    if (step.IsOk()) {
        step = impl->uiSystem.RegisterFieldText(impl->uiCtx, StringView("hud"), StringView("status_text"),
                                                StringView("\xE7\x8A\xB6\xE6\x80\x81: \xE5\xB0\xB1\xE7\xBB\xAA"));
    }
    if (step.IsOk()) {
        step = impl->uiSystem.BindActionCallback(impl->uiCtx, StringView("hud"), StringView("ui_boost"),
                                                 kUiActionBoost);
    }
    if (step.IsOk()) {
        step = impl->uiSystem.BindActionCallback(impl->uiCtx, StringView("hud"), StringView("ui_restart"),
                                                 kUiActionRestart);
    }
    if (step.IsOk()) {
        Result<ui::UiDocumentHandle> docRes =
            impl->uiSystem.LoadDocumentFromFile(impl->uiCtx, StringView("ui/hud.rml"));
        if (docRes.IsErr()) {
            step = docRes.GetError();
        } else {
            impl->uiDoc = docRes.Value();
        }
    }
    if (step.IsOk()) {
        auto bindEl = [&](const char* id, ui::UiElementHandle& outEl) -> Result<void> {
            Result<ui::UiElementHandle> r = impl->uiSystem.FindElementById(impl->uiCtx, impl->uiDoc, StringView(id));
            if (r.IsErr()) {
                return r.GetError();
            }
            outEl = r.Value();
            return Result<void>::Success();
        };
        step = bindEl("hud_bar", impl->elHudBar);
        if (step.IsOk()) step = bindEl("hud_title", impl->elHudTitle);
        if (step.IsOk()) step = bindEl("hud_score", impl->elHudScore);
        if (step.IsOk()) step = bindEl("hud_status", impl->elHudStatus);
        if (step.IsOk()) step = bindEl("boost_btn", impl->elBoostBtn);
        if (step.IsOk()) step = bindEl("restart_btn", impl->elRestartBtn);
    }

    if (step.IsOk()) {
        if (impl->scriptProgramReady) {
            step = impl->ResetAllState(false);
        } else {
            // Tier B waits for LoadScriptPackageAndReset with A.nvprog before first game tick.
            impl->ResetFixedClockState();
            step = impl->RespawnVfxFresh();
            if (step.IsOk()) {
                step = impl->uiSystem.SetDispatchContext(impl->uiCtx, kVfxWorldKey, 1u, 1u);
            }
            if (step.IsOk()) {
                step = impl->uiSystem.BeginStep(impl->uiCtx, 1u);
            }
            if (step.IsOk()) {
                step = impl->uiSystem.UpdateContext(impl->uiCtx, 0.0);
            }
        }
    }

    if (step.IsErr()) {
        Shutdown();
        return step;
    }
    return Result<void>::Success();
}

void BudgetApp::Shutdown() noexcept {
    if (m_impl != nullptr) {
        BudgetAppImpl* impl = m_impl;
        m_impl = nullptr;
        impl->ShutdownAll();
        impl->~BudgetAppImpl();
        m_allocator.DeallocateRaw(impl, sizeof(BudgetAppImpl), alignof(BudgetAppImpl));
    }
}

bool BudgetApp::IsInitialized() const noexcept {
    return m_impl != nullptr;
}

Result<void> BudgetApp::LoadScriptPackageAndReset(const uint8_t* bytes, uint32_t len,
                                                  int32_t* outScriptRc) noexcept {
    if (m_impl == nullptr) {
        if (outScriptRc) *outScriptRc = kScriptNotReady;
        return Result<void>::Failure(MakeErr(ErrorCode::InvalidState, "app not initialized", 30u));
    }
    const int32_t rc = LoadScriptPackage(bytes, len);
    if (outScriptRc) {
        *outScriptRc = rc;
    }
    if (rc != kScriptOk) {
        // Atomic rollback: existing active program and world state remain untouched.
        return Result<void>::Failure(MakeErr(ErrorCode::InvalidArgument, "LoadScriptPackage rejected", 31u));
    }
    m_impl->scriptProgramReady = true;
    return m_impl->ResetAllState(false);
}

Result<void> BudgetApp::Restart() noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeErr(ErrorCode::InvalidState, "app not initialized", 32u));
    }
    return m_impl->ResetAllState(true);
}

Result<void> BudgetApp::StepFixed(const BudgetFrameInput& input) noexcept {
    if (m_impl == nullptr || !m_impl->scriptProgramReady) {
        return Result<void>::Failure(MakeErr(ErrorCode::InvalidState, "app/script not ready", 33u));
    }
    BudgetAppImpl& s = *m_impl;

    ui::UiActionEvent events[16]{};
    const size_t eventCount = s.uiSystem.DrainActionEvents(s.uiCtx, Span<ui::UiActionEvent>(events, 16u));
    bool boostClicked = false;
    bool restartClicked = false;
    for (size_t i = 0u; i < eventCount; ++i) {
        if (events[i].actionId == kUiActionRestart) {
            restartClicked = true;
        } else if (events[i].actionId == kUiActionBoost) {
            boostClicked = true;
        }
    }
    if (restartClicked) {
        return s.ResetAllState(true);
    }

    const int32_t stepRc = ScriptStepWorld(
        s.world,
        input.moveDir,
        input.moveY,
        input.actionPressed ? 1 : 0,
        boostClicked ? 1 : 0);
    if (stepRc != kScriptOk) {
        return Result<void>::Failure(MakeErr(ErrorCode::InvalidState, "ScriptStepWorld failed", 34u));
    }

    s.AdvanceFixedClockOneTick(boostClicked || input.actionPressed);

    const Vec2 playerPos = s.PlayerScreenPos();
    const float trailY = playerPos.y + s.boostOffsetY;
    Result<void> step = s.vfxSystem.SetEffectTransform(
        s.vfxHandle, vfx::Vec3(playerPos.x, trailY, 0.0f), 0.0f, Vec2(1.0f, 1.0f));
    if (step.IsErr()) {
        return step;
    }
    step = s.vfxSystem.StepFixed(1u, kFixedDt);
    if (step.IsErr()) {
        return step;
    }

    step = s.SyncUiDataModel();
    if (step.IsOk()) {
        step = s.uiSystem.UpdateContext(s.uiCtx, static_cast<double>(kFixedDt));
    }
    if (step.IsOk()) {
        step = s.uiSystem.BeginStep(s.uiCtx, static_cast<uint64_t>(s.world.tick) + 1u);
    }
    return step;
}

Result<bool> BudgetApp::ClickPointer(int32_t x, int32_t y, uint64_t seq) noexcept {
    if (m_impl == nullptr) {
        return Result<bool>::Failure(MakeErr(ErrorCode::InvalidState, "app not initialized", 35u));
    }
    Result<bool> moved = m_impl->uiSystem.ProcessPointerMove(m_impl->uiCtx, x, y, seq);
    if (moved.IsErr()) {
        return moved;
    }
    return m_impl->uiSystem.ProcessPointerClick(m_impl->uiCtx, x, y, seq);
}

int32_t BudgetApp::TriggerScriptPanicCheck() noexcept {
    if (m_impl == nullptr || !m_impl->scriptProgramReady) {
        return kScriptNotReady;
    }
    return ScriptTriggerPanic(m_impl->world);
}

Result<void> BudgetApp::Render() noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeErr(ErrorCode::InvalidState, "app not initialized", 36u));
    }
    BudgetAppImpl& s = *m_impl;

    s.graphics.BeginFrame();
    s.renderer.ConfigureGraphics(s.graphics);

    // ---- Pass A: WorldCanvas (Playfield + Entities + VFX2D) ----
    Result<void> step = s.composer.ActivateCanvas(s.graphics, kWorldCanvasId);
    if (step.IsErr()) {
        return step;
    }

    const float playX0 = 12.0f;
    const float playY0 = 96.0f;
    const float playW = static_cast<float>(s.width) - 24.0f;
    const float playH = static_cast<float>(s.height) - 104.0f;

    render::DrawSubmitOptions bgOpts{};
    bgOpts.pipeline = s.renderer.QuadAlphaPipeline();
    bgOpts.sampler = s.renderer.NearestSampler();
    bgOpts.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
    bgOpts.sortingLayer = 0;
    bgOpts.zIndex = 0;

    const uint32_t borderCol = (s.world.ruleId == kRuleIdB) ? render::PackRGBA8(116u, 52u, 128u, 255u)
                                                            : render::PackRGBA8(42u, 66u, 102u, 255u);
    const uint32_t innerCol = (s.world.ruleId == kRuleIdB) ? render::PackRGBA8(38u, 20u, 54u, 255u)
                                                           : render::PackRGBA8(22u, 35u, 56u, 255u);
    step = s.graphics.DrawRect(Rect2{Vec2(playX0, playY0), Vec2(playW, playH)}, borderCol, 0.0f, 0.80f, bgOpts);
    if (step.IsOk()) {
        step = s.graphics.DrawRect(Rect2{Vec2(playX0 + 3.0f, playY0 + 3.0f), Vec2(playW - 6.0f, playH - 6.0f)},
                                   innerCol, 0.0f, 0.78f, bgOpts);
    }

    render::DrawSubmitOptions spriteOpts{};
    spriteOpts.pipeline = s.renderer.QuadAlphaPipeline();
    spriteOpts.sampler = s.renderer.NearestSampler();
    spriteOpts.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
    spriteOpts.sortingLayer = 1;
    spriteOpts.zIndex = 2;

    const float simSec = static_cast<float>(s.simTick) * kFixedDt;

    // Draw world entities (coins & hazards)
    for (uint32_t i = 0u; i < kMaxWorldEntities && step.IsOk(); ++i) {
        const WorldEntity& e = s.world.entities[i];
        if (e.active == 0) {
            continue;
        }
        const Vec2 c = s.MapArenaToScreen(static_cast<float>(e.x), static_cast<float>(e.y));
        const float sz = static_cast<float>(e.radius) * 2.2f;
        const bool isCoin = (e.kind == static_cast<int32_t>(kEntityKindCoin));
        const Rect2 uv{Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)};
        const float rot = isCoin ? (simSec * 1.8f) : (-simSec * 1.2f);
        const uint32_t tint = isCoin ? render::PackRGBA8(255u, 220u, 80u, 255u)
                                     : render::PackRGBA8(250u, 90u, 120u, 255u);
        const Rect2 dst{Vec2(c.x - sz * 0.5f, c.y - sz * 0.5f), Vec2(sz, sz)};
        step = s.graphics.DrawImage(s.renderer.SpriteAtlasTexture(), uv, dst, rot, 0.32f, tint, spriteOpts);
    }

    // Draw player hero (pulse scale driven by universal fixed-step clock)
    if (step.IsOk()) {
        Vec2 p = s.PlayerScreenPos();
        p.y += s.boostOffsetY;
        const float pSize = 28.0f * s.pulseScale;
        const uint32_t pTint = s.activePhase ? render::PackRGBA8(230u, 255u, 240u, 255u)
                                             : render::PackRGBA8(255u, 255u, 255u, 255u);
        const Rect2 pDst{Vec2(p.x - pSize * 0.5f, p.y - pSize * 0.5f), Vec2(pSize, pSize)};
        step = s.graphics.DrawImage(s.renderer.SpriteAtlasTexture(), Rect2{Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)},
                                    pDst, 0.0f, 0.28f, pTint, spriteOpts);
    }

    // VFX2D extraction (ribbon trail + SubUV particles)
    if (step.IsOk()) {
        runtime2d::VfxCanvasExtractionContext domainCtx{};
        domainCtx.graphics = &s.graphics;
        domainCtx.composer = &s.composer;
        domainCtx.worldCanvasId = kWorldCanvasId;
        domainCtx.screenCanvasId = kScreenCanvasId;
        domainCtx.fallbackTexture = s.renderer.ParticleTexture();
        domainCtx.fallbackSampler = s.renderer.NearestSampler();
        domainCtx.fallbackInstancedPipeline = s.renderer.QuadAlphaPipeline();
        domainCtx.fallbackMeshPipeline = s.renderer.MeshAlphaPipeline();

        vfx::RenderExtractionContext extractCtx{};
        extractCtx.viewportId = 1u;
        extractCtx.worldKey = kVfxWorldKey;
        extractCtx.renderFrameIndex = s.world.tick;
        extractCtx.userData = &domainCtx;
        step = s.vfxSystem.Extract(extractCtx);
    }

    // ---- Pass B: ScreenCanvas (Real RmlUi 6.1 Chinese HUD) ----
    if (step.IsOk()) {
        step = s.composer.ActivateCanvas(s.graphics, kScreenCanvasId);
    }
    if (step.IsOk()) {
        s.uiSystem.BeginFrame();
        step = s.uiSystem.UpdateContext(s.uiCtx, 0.0);
    }
    if (step.IsOk()) {
        step = s.uiSystem.RenderContext(s.uiCtx, &s.graphics);
    }

    // ---- Execute Batcher2D + Hardware WebGL2 RenderPass ----
    if (step.IsOk()) {
        const rhi::ColorF clearColor{16.0f / 255.0f, 24.0f / 255.0f, 38.0f / 255.0f, 1.0f};
        step = s.renderer.RenderFrame(s.graphics, s.batcher, clearColor, &s.lastRenderStats, {});
    }
    if (step.IsOk()) {
        s.uiSystem.NotifyFrameSubmitted(s.lastRenderStats.submissionToken);
        (void)s.uiSystem.CollectDeferredDeletions(s.lastRenderStats.submissionToken);
    }
    return step;
}

BudgetAppSnapshot BudgetApp::Snapshot() const noexcept {
    BudgetAppSnapshot snap{};
    if (m_impl == nullptr) {
        return snap;
    }
    const BudgetAppImpl& s = *m_impl;
    snap.world = s.world;
    snap.script = QueryScriptRuntimeInfo();
    snap.restartCount = s.restartCount;
    snap.simTick = s.simTick;
    snap.fixedStepEvents = s.fixedStepEvents;
    snap.boostOffsetY = s.boostOffsetY;
    snap.pulseScale = s.pulseScale;
    if (const vfx::ParticleBufferSoA* pb = s.vfxSystem.TryGetParticleBuffer(s.vfxHandle, 0u)) {
        snap.vfxAliveParticles = pb->aliveCount;
    }
    if (const vfx::RibbonTrailBuffer* rt = s.vfxSystem.TryGetRibbonTrail(s.vfxHandle, 0u)) {
        snap.vfxTrailPoints = static_cast<uint32_t>(rt->points.Size());
    }
    snap.vfxFingerprint = s.vfxSystem.ComputeStateFingerprint();

    const ui::UiRenderStats uStats = s.uiSystem.GetRenderStats();
    snap.uiDrawCommands = uStats.drawCommandsLastFrame;
    snap.uiActiveTextures = uStats.activeTextures;
    if (const ui::DynamicGlyphAtlas* atlas = s.uiSystem.GetAtlas()) {
        snap.uiGlyphsRasterized = atlas->Stats().glyphsRasterized;
    }
    if (s.activeRasterizer != nullptr) {
        snap.uiRasterizerBackend = static_cast<uint32_t>(s.activeRasterizer->BackendKind());
    }
    CopyUtf8(snap.titleUtf8, sizeof(snap.titleUtf8), StringView(s.titleUtf8));
    CopyUtf8(snap.scoreTextUtf8, sizeof(snap.scoreTextUtf8), StringView(s.scoreTextUtf8));
    CopyUtf8(snap.statusTextUtf8, sizeof(snap.statusTextUtf8), StringView(s.statusTextUtf8));

    auto fetchRect = [&](ui::UiElementHandle h, ui::UiRectI& out) {
        Result<ui::UiRectI> r = s.uiSystem.GetElementRect(h);
        if (r.IsOk()) out = r.Value();
    };
    fetchRect(s.elHudBar, snap.hudBarRect);
    fetchRect(s.elHudTitle, snap.hudTitleRect);
    fetchRect(s.elHudScore, snap.hudScoreRect);
    fetchRect(s.elHudStatus, snap.hudStatusRect);
    fetchRect(s.elBoostBtn, snap.boostBtnRect);
    fetchRect(s.elRestartBtn, snap.restartBtnRect);
    snap.lastRenderStats = s.lastRenderStats;
    return snap;
}

Result<void> BudgetApp::CaptureDomSnapshot(ui::UiDomSnapshot& outSnapshot) const noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeErr(ErrorCode::InvalidState, "app not initialized", 37u));
    }
    return m_impl->uiSystem.CaptureDomSnapshot(m_impl->uiCtx, m_impl->uiDoc, m_impl->allocator, outSnapshot);
}

rhi::TextureHandle BudgetApp::ColorTexture() const noexcept {
    return m_impl != nullptr ? m_impl->renderer.ColorTexture() : rhi::TextureHandle{};
}

} // namespace nova::budget2d
