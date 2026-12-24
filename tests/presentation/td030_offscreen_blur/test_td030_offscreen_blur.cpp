// Wave 2 Verification Suite: TD-030 (Dynamic Camera-Driven Offscreen RTs & Recovery)
// + TD-020 (Path A Single Physical Pass, Path B Modal Backdrop Blur, Path C World vs Full-Frame Capture).
//
// Covers all 5 mandatory verification dimensions on formal Runtime2DApp + RmlUi 6.1 + NullDevice:
//   1. Normal:
//      - 2 windows ("char_win", "shop_win") sharing identical local view-key="preview" bound to distinct
//        offscreen targets (rtA, rtB) with distinct moving cameras: moving camA updates ONLY rtA
//        (contentVersion, cameraGeneration, extractedSceneHash, HitTest worldPoint) with zero bleed into rtB.
//      - TD-020 Path A: blur enabled + modal closed -> BlurH & BlurV culled (blurPassesCulled == 2,
//        physicalPassCount == 1) vs merge-OFF control (physicalPassCount == 3, mergedPassCount == 0).
//      - TD-020 Path B: modal pushed -> real 2-pass separable blur executes (blurPassesExecuted == 2,
//        blurPassesCulled == 0, physicalPassCount == 4, blurResidentBytes > 0); modal popped -> culled back to 1.
//      - TD-020 Path C: RequestRuntimeWorldCapture vs RequestRuntimeFullFrameCapture (and both in one frame)
//        while preserving normal presentation.
//   2. Boundary:
//      - Odd non-aligned offscreen RT 257x129 (camera render, exact RGBA8 readback size, hit-test unprojection).
//      - Partially out-of-bounds clamped sub-viewport & 0-size / fully OOB viewport (clampedEmptyViewport == true,
//        0 draws, valid clear, no crash).
//      - Max offscreen targets capacity (16 active -> 17th rejected with OutOfCapacity).
//      - Surface Resize invalidates old-size Path C captures (Readback returns StaleLease).
//   3. Failure:
//      - Target #2 (rtB) upload failure -> localized error (position == rtB), PresentFrameId unchanged,
//        HitTestRuntimeNovaViewLogical remains strictly on last committed frame for BOTH windows.
//      - OnDeviceLost() + Target #2 rebuild allocation failure -> RebindDevice returns Err (NEVER reports
//        full-group recovery success!), OffscreenRecoveryReport pinpoints target #2 slot & ordinal,
//        and replacement device has ZERO leaked GPU textures/buffers/bind groups.
//   4. Recovery:
//      - Retry RebindDevice succeeds cleanly (allRecovered == true), next frame renders both targets,
//        and FIRST click (ClickRuntimeNovaViewLogical) hits target window cleanly with exact unprojected worldPoint.
//      - Clean Shutdown with 0 CPU bytes/allocations leaked and 0 GPU resources leaked.
//   5. Real Perf:
//      - Steady-state 120-frame measurements of physicalPassCount, offscreenPassCount, offscreenSubmitCount,
//        WaitIdle calls (0 on steady frames), blur resident/peak bytes, offscreen CPU ns, encode/present ns.
//
// Strictly zero-STL (ADR-0012).

#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "backends/null/null_device.hpp"
#include "commands/command_encoder.hpp"
#include "memory/allocator.hpp"
#include "memory/ownership.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "presentation/targets/render_texture_pool.hpp"
#include "renderer_2d.hpp"
#include "runtime_app.hpp"
#include "script_world_api.hpp"

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::runtime2d;
using namespace nova::runtime2d::presentation;

int g_failures = 0;

void CheckImpl(bool cond, const char* expr, int line) noexcept {
    if (!cond) {
        printf("FAIL [line %d]: %s\n", line, expr);
        ++g_failures;
    }
}

#define TD030_CHECK(expr) CheckImpl(static_cast<bool>(expr), #expr, __LINE__)

constexpr char kCharWinRml[] =
    "<rml><head><title>CharWin</title></head>"
    "<body style=\"width: 640px; height: 384px;\">"
    "<nova-view id=\"nv_char\" view-key=\"preview\" input-mode=\"box\" "
    "style=\"display: block; position: absolute; left: 16px; top: 16px; width: 128px; height: 128px; pointer-events: auto;\"/>"
    "</body></rml>";

constexpr char kShopWinRml[] =
    "<rml><head><title>ShopWin</title></head>"
    "<body style=\"width: 640px; height: 384px;\">"
    "<nova-view id=\"nv_shop\" view-key=\"preview\" input-mode=\"box\" "
    "style=\"display: block; position: absolute; left: 320px; top: 16px; width: 128px; height: 128px; pointer-events: auto;\"/>"
    "</body></rml>";

constexpr char kModalDialogRml[] =
    "<rml><head><title>ModalDialog</title></head>"
    "<body style=\"width: 640px; height: 384px;\">"
    "<div id=\"modal_box\" style=\"display: block; position: absolute; left: 180px; top: 110px; width: 280px; height: 160px; background-color: #203050;\"></div>"
    "</body></rml>";

constexpr char kOddWinRml[] =
    "<rml><head><title>OddWin</title></head>"
    "<body style=\"width: 640px; height: 384px;\">"
    "<nova-view id=\"nv_odd\" view-key=\"odd\" input-mode=\"box\" "
    "style=\"display: block; position: absolute; left: 20px; top: 20px; width: 257px; height: 129px; pointer-events: auto;\"/>"
    "</body></rml>";

bool AllocZeroBytes(Array<uint8_t>& out, size_t n) noexcept {
    out.Clear();
    if (!out.Reserve(n)) {
        return false;
    }
    for (size_t i = 0u; i < n; ++i) {
        if (!out.TryPushBack(0u)) {
            return false;
        }
    }
    return true;
}

UiSlotMountDesc MakeSampleSlot(const char* viewKey, uint32_t targetSlot, float w, float h) noexcept {
    UiSlotMountDesc d{};
    d.viewKey = StringView(viewKey);
    d.targetSlot = targetSlot;
    d.worldSpaceSource = true;
    d.ownedByDocument = false;
    d.interactive = true;
    d.sourceWidth = w;
    d.sourceHeight = h;
    return d;
}

class SceneSpawnerScriptHost final : public IScriptHost2D {
public:
    Result<void> LoadSource(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> TryReload(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return Result<void>::Success(); }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& outCount) const noexcept override {
        outCount = 0u;
        return Result<void>::Success();
    }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return Result<void>::Success(); }
    Result<void> Reset() noexcept override { return Result<void>::Success(); }
    uint32_t CurrentVersion() const noexcept override { return 1u; }
    uint32_t BindingFailureCount() const noexcept override { return 0u; }
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x5444303330000001); }
    bool SupportsWorldContext() const noexcept override { return true; }

    Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
        auto spawnBox = [&](uint64_t id, uint32_t kind, float x, float y, float w, float h, uint32_t rgba,
                            ScriptBlendMode blend) noexcept -> Result<void> {
            ScriptSpawnEntityDesc e{};
            e.uuid = ScriptEntityUuid{1u, id};
            e.kind = kind;
            e.local.x = x;
            e.local.y = y;
            e.width = w;
            e.height = h;
            Result<void> r = world.QueueSpawnEntity(e);
            if (r.IsErr()) {
                return r;
            }
            ScriptSpriteVisualDesc v{};
            v.shape = useAtlas && kind == 1u ? ScriptShapeKind::Sprite : ScriptShapeKind::SdfRect;
            v.colorRgba = rgba;
            v.blend = blend;
            return world.StageSpriteVisualByUuid(e.uuid, v);
        };
        Result<void> r = spawnBox(1u, 1u, 100.0f, 100.0f, 48.0f, 48.0f, 0xFF3030FFu, ScriptBlendMode::Opaque);
        if (r.IsOk()) {
            r = spawnBox(2u, 2u, 420.0f, 220.0f, 64.0f, 40.0f, 0xFF30E050u, ScriptBlendMode::Opaque);
        }
        if (r.IsOk()) {
            r = spawnBox(3u, 3u, 260.0f, 160.0f, 36.0f, 36.0f, 0xFFFFB030u, ScriptBlendMode::Alpha);
        }
        return r;
    }

    bool useAtlas = false;
    bool bindLive = false;
    bool controlVisual = false;
    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        if (controlVisual) {
            const auto reorder = world.IsKeyHeld(KeyS);
            const auto hide = world.IsKeyHeld(KeyD);
            if (!reorder) return reorder.GetError();
            if (!hide) return hide.GetError();
            ScriptSpriteVisualDesc visual{};
            visual.shape = ScriptShapeKind::Sprite;
            visual.colorRgba = 0xFF3030FFu;
            visual.blend = ScriptBlendMode::Opaque;
            visual.sortLayer = reorder.Value() ? 5 : 0;
            visual.visible = !hide.Value();
            return world.StageSpriteVisualByUuid({1u, 1u}, visual);
        }
        if (!bindLive) return {};
        bindLive = false;
        ScriptPresentationCmd spawn{};
        spawn.opcode = ScriptUnifiedOpCode::PresPrefabInstantiate;
        spawn.assetGuid = 900u;
        spawn.uuidHigh = 1u;
        spawn.uuidLow = 77u;
        spawn.f0 = spawn.f1 = 96.0f;
        spawn.f2 = spawn.f3 = 1.0f;
        auto created = world.StagePresentationCommand(spawn);
        if (created.IsErr()) return created.GetError();
        ScriptPresentationCmd sprite{};
        sprite.opcode = ScriptUnifiedOpCode::PresSpriteBind;
        sprite.targetLocalRef = 1u;
        sprite.keyA = 23u;
        sprite.assetGuid = 1004u;
        sprite.flags = 1u;
        sprite.f2 = sprite.f3 = 1.0f;
        auto bound = world.StagePresentationCommand(sprite);
        if (bound.IsErr()) return bound.GetError();
        return {};
    }
};

uint64_t g_testClockNs = 1000000u;
uint64_t TestClockNowNs(void*) noexcept {
    g_testClockNs += 1000u;
    return g_testClockNs;
}

Result<void> InitApp(AllocatorContext alloc, IDevice* device, IScriptHost2D* host, Runtime2DApp& app,
                     const char* buildId, uint32_t w = 640u, uint32_t h = 384u) noexcept {
    ProjectConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = device;
    cfg.width = w;
    cfg.height = h;
    cfg.dpr = 1.0f;
    cfg.fixedDeltaSeconds = 1.0 / 60.0;
    cfg.enableUi = true;
    cfg.headless = false;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.scriptHost = host;
    cfg.buildId = StringView(buildId);
    cfg.sessionId = 3001u;
    cfg.monotonicClockNs = &TestClockNowNs;
    return app.Initialize(cfg);
}

bool NearF(float a, float b, float eps = 1.5f) noexcept { return fabsf(a - b) <= eps; }

// ----------------------------------------------------------------------------
// Dimension 1 + 3 + 4: Normal (2-Window Camera Isolation, Path A/B/C),
//                      Failure (Target #2 Upload Fault & Rebuild Alloc Fault),
//                      Recovery (Rebind Retry + First Click + Zero Leaks)
// ----------------------------------------------------------------------------
void TestOffscreenReaderFence() noexcept {
    namespace rt = nova::presentation::targets;
    HeapAllocator heap;
    auto pool = MakeUnique<rt::RenderTexturePool>(heap.Context());
    TD030_CHECK(pool);
    if (!pool) {
        return;
    }
    rt::RenderTexturePoolConfig config{};
    config.maxLogicalTargets = 1u;
    config.maxPhysicalSlots = 2u;
    config.initialDeviceEpoch = 7u;
    rt::FenceCompletionState fences(7u);
    TD030_CHECK(pool->Initialize(config, {}).IsOk());
    rt::RenderTextureDesc desc{};
    desc.width = 128u;
    desc.height = 128u;
    desc.stableResourceKey = 1u;
    desc.usage = rt::TargetUsageFlags::ColorAttachment | rt::TargetUsageFlags::Sampled;
    constexpr uint64_t world = 123u;
    const auto target = pool->CreateTarget(world, desc, 1u);
    TD030_CHECK(target.IsOk());
    if (!target) {
        return;
    }
    const auto handle = target.Value().handle;
    const auto first = pool->BeginCandidateWrite(world, handle, 2u, nullptr, &fences);
    TD030_CHECK(first.IsOk());
    TD030_CHECK(pool->PublishCandidate(world, handle, 2u, {7u, 0u, 50u}, true, &fences).IsOk());
    TD030_CHECK(pool->RecordPublishedUse(world, handle, {6u, 0u, 100u}).Code() == ErrorCode::StaleLease);
    TD030_CHECK(pool->RecordPublishedUse(world, handle, {7u, 0u, 54u}).IsOk());
    const auto next = pool->BeginCandidateWrite(world, handle, 3u, nullptr, &fences);
    TD030_CHECK(first.IsOk() && next.IsOk() && first.Value().physicalAllocId != next.Value().physicalAllocId);
    TD030_CHECK(pool->PublishCandidate(world, handle, 2u, {}, false, &fences).Code() == ErrorCode::StaleLease);
    TD030_CHECK(pool->PublishCandidate(world, handle, 3u, {7u, 0u, 55u}, true, &fences).IsOk());
    fences.MarkQueueCompleted(7u, 0u, 53u);
    TD030_CHECK(pool->BeginCandidateWrite(world, handle, 4u, nullptr, &fences).Code() == ErrorCode::OutOfCapacity);
    fences.MarkQueueCompleted(7u, 0u, 54u);
    const auto retry = pool->BeginCandidateWrite(world, handle, 5u, nullptr, &fences);
    TD030_CHECK(first.IsOk() && retry.IsOk() && retry.Value().physicalAllocId == first.Value().physicalAllocId);
    TD030_CHECK(pool->PublishCandidate(world, handle, 5u, {7u, 0u, 57u}, false, &fences).IsOk());
    TD030_CHECK(pool->BeginCandidateWrite(world, handle, 6u, nullptr, &fences).Code() == ErrorCode::OutOfCapacity);
    fences.MarkQueueCompleted(7u, 0u, 57u);
    TD030_CHECK(pool->BeginCandidateWrite(world, handle, 7u, nullptr, &fences).IsOk());
    TD030_CHECK(pool->PublishCandidate(world, handle, 7u, {}, false, &fences).IsOk());
}

void LoadCameraBurst(Runtime2DApp& app, NullDevice& device, bool screen) noexcept {
    // Identical bursts. Only the world output belongs to an offscreen camera.
    char json[1024]{};
    const int size = snprintf(json, sizeof(json), R"JSON({
        "schema":1,"name":"cameraBurst","emitterId":305,"maxParticles":32,
        "localSpace":false,"simMode":"cpu_only","dimensionMode":2,"seed":42,"streamId":3,
        "attributes":["position","velocity","color","age","lifetime","size","rotation","sub_uv"],
        "spawnRate":0.0,"bursts":[{"time":0.0,"count":6,"cycles":1,"interval":0.1}],
        "lifetimeMin":0.06,"lifetimeMax":0.06,"initShape":{"kind":"circle","radius":4.0},
        "velocityMin":[-12.0,-12.0,0.0],"velocityMax":[12.0,12.0,0.0],
        "initialSizeMin":[6.0,6.0],"initialSizeMax":[10.0,10.0],
        "initialColor":"#FFE066FF","defaultZDepth":0.3,
        "outputs":[{"type":"canvas_quad","canvasTarget":"%s","textureKey":"sprite","blendMode":"alpha"}]
    })JSON", screen ? "screen" : "world");
    TD030_CHECK(size > 0 && static_cast<size_t>(size) < sizeof(json));
    device.CompleteAllSubmissions();
    TD030_CHECK(app.LoadVfxEmitterJson(StringView(json)).IsOk());
    TD030_CHECK(app.SetActiveVfxPositionForTest(160.0f, 130.0f).IsOk());
}

void CheckCameraEffects(Runtime2DApp& app, NullDevice& device, uint32_t rtA, uint32_t rtB, bool screen) noexcept {
    LoadCameraBurst(app, device, screen);
    OffscreenCameraConfig cam{};
    cam.position = Vec2(160.0f, 130.0f);
    cam.kindMask = 1u << 31u;
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtA, cam).IsOk());
    const auto center = cam;
    cam.hasViewportRect = true;
    cam.viewportRect = Rect2(Vec2(1024.0f, 1024.0f), Vec2(4.0f, 4.0f));
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtB, cam).IsOk());
    bool sawParticles = false;
    bool cleared = false;
    uint32_t previousDraws = 0u;
    for (uint32_t i = 0u; i < 8u; ++i) {
        device.CompleteAllSubmissions();
        TD030_CHECK(app.StepFixedTicks(1u).IsOk());
        const auto primary = app.LastVfxRenderStats();
        const auto state = app.Snapshot();
        const auto a = QueryRuntimeOffscreenTargetStatus(app, rtA);
        const auto b = QueryRuntimeOffscreenTargetStatus(app, rtB);
        TD030_CHECK(a.IsOk() && b.IsOk());
        if (a.IsErr() || b.IsErr()) return;
        const uint32_t expected = screen ? 0u : state.vfxAliveParticles;
        TD030_CHECK(primary.particlesTraversed == state.vfxAliveParticles);
        TD030_CHECK(a.Value().extractedDrawCount == expected && b.Value().extractedDrawCount == 0u);
        const auto targets = QueryRuntimeFramePathTelemetry(app).offscreenTargetsRendered;
        TD030_CHECK(targets == (i == 0u ? 2u : (expected || previousDraws ? 1u : 0u)));
        sawParticles |= state.vfxAliveParticles != 0u;
        cleared |= previousDraws != 0u && expected == 0u && targets == 1u;
        previousDraws = expected;
        if (i == 0u) {
            // Same simulation step, new consumed texture. The empty camera never redraws.
            constexpr uint8_t png[] = {
                0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au, 0x00u, 0x00u, 0x00u, 0x0Du, 0x49u, 0x48u, 0x44u,
                0x52u, 0x00u, 0x00u, 0x00u, 0x08u, 0x00u, 0x00u, 0x00u, 0x08u, 0x08u, 0x06u, 0x00u, 0x00u, 0x00u, 0xC4u,
                0x0Fu, 0xBEu, 0x8Bu, 0x00u, 0x00u, 0x00u, 0x1Eu, 0x49u, 0x44u, 0x41u, 0x54u, 0x78u, 0xDAu, 0x63u, 0xE1u,
                0x12u, 0x61u, 0xF8u, 0x2Fu, 0xCFu, 0x20u, 0xC8u, 0x80u, 0x0Bu, 0xB3u, 0x30u, 0xC8u, 0x0Au, 0x32u, 0x30u,
                0x30u, 0xE0u, 0xC6u, 0xC3u, 0x43u, 0x01u, 0x00u, 0x8Bu, 0x8Eu, 0x07u, 0x11u, 0xBDu, 0x19u, 0x73u, 0xD4u,
                0x00u, 0x00u, 0x00u, 0x00u, 0x49u, 0x45u, 0x4Eu, 0x44u, 0xAEu, 0x42u, 0x60u, 0x82u};
            const auto before = app.InspectVfxOutputTexture(0u, 0u);
            device.CompleteAllSubmissions();
            TD030_CHECK(app.LoadExternalSpriteTextureFromPngBytes(Span<const uint8_t>(png, sizeof(png))).IsOk());
            const auto after = app.InspectVfxOutputTexture(0u, 0u);
            TD030_CHECK(before.IsValid() && after.IsValid() && before != after);
            TD030_CHECK(app.RenderFrame().IsOk());
            TD030_CHECK(app.Snapshot().vfxStepCount == state.vfxStepCount);
            const auto nextA = QueryRuntimeOffscreenTargetStatus(app, rtA);
            const auto nextB = QueryRuntimeOffscreenTargetStatus(app, rtB);
            TD030_CHECK(nextA.IsOk() && nextB.IsOk());
            if (nextA.IsErr() || nextB.IsErr()) return;
            TD030_CHECK(nextA.Value().contentVersion == a.Value().contentVersion + (screen ? 0u : 1u));
            TD030_CHECK(nextB.Value().contentVersion == b.Value().contentVersion);
            TD030_CHECK(QueryRuntimeFramePathTelemetry(app).offscreenTargetsRendered == (screen ? 0u : 1u));
            if (!screen) {
                // Neither the primary view nor the empty target controls A's culling.
                auto away = center;
                away.position = Vec2(4096.0f, 4096.0f);
                TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtA, away).IsOk());
                device.CompleteAllSubmissions();
                TD030_CHECK(app.RenderFrame().IsOk());
                const auto hidden = QueryRuntimeOffscreenTargetStatus(app, rtA);
                TD030_CHECK(hidden.IsOk() && hidden.Value().extractedDrawCount == 0u);
                TD030_CHECK(app.LastVfxRenderStats().particlesTraversed == primary.particlesTraversed);
                TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtA, center).IsOk());
                device.CompleteAllSubmissions();
                TD030_CHECK(app.RenderFrame().IsOk());
                const auto shown = QueryRuntimeOffscreenTargetStatus(app, rtA);
                TD030_CHECK(shown.IsOk() && shown.Value().extractedDrawCount == expected);
                TD030_CHECK(app.Snapshot().vfxStepCount == state.vfxStepCount);
            }
        }
        device.CompleteAllSubmissions();
        TD030_CHECK(app.RenderFrame().IsOk());
        TD030_CHECK(app.Snapshot().vfxStepCount == state.vfxStepCount);
        TD030_CHECK(app.LastVfxRenderStats().particlesTraversed == primary.particlesTraversed);
        TD030_CHECK(QueryRuntimeFramePathTelemetry(app).offscreenTargetsRendered == 0u);
    }
    TD030_CHECK(sawParticles && (screen || cleared));
}


void TestCameraResourceChanges() noexcept {
    HeapAllocator heap;
    const auto alloc = heap.Context();
    DeviceDesc desc{};
    desc.backend = BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto device = NullDevice::Create(alloc, desc);
    TD030_CHECK(device.IsOk());
    if (device.IsErr()) return;
    SceneSpawnerScriptHost host;
    host.useAtlas = true;
    Runtime2DApp app;
    TD030_CHECK(InitApp(alloc, device.Value().Get(), &host, app, "td030_camera_content"));
    if (!app.IsInitialized()) return;
    auto a = CreateRuntimeOffscreenTarget(app, 128u, 128u);
    auto b = CreateRuntimeOffscreenTarget(app, 128u, 128u);
    TD030_CHECK(a.IsOk() && b.IsOk());
    if (a.IsErr() || b.IsErr()) return;
    OffscreenCameraConfig camera{};
    camera.position = Vec2(100.0f, 100.0f);
    camera.kindMask = 1u << 1u;
    camera.renderLivePresentation = true;
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, a.Value(), camera));
    camera.kindMask = 1u << 2u;
    camera.renderLivePresentation = false;
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, b.Value(), camera));
    const auto frame = [&](uint32_t expectedA) {
        device.Value()->CompleteAllSubmissions();
        TD030_CHECK(app.RenderFrame());
        const auto sa = QueryRuntimeOffscreenTargetStatus(app, a.Value());
        const auto sb = QueryRuntimeOffscreenTargetStatus(app, b.Value());
        TD030_CHECK(sa.IsOk() && sa.Value().renderCount == expectedA);
        TD030_CHECK(sb.IsOk() && sb.Value().renderCount == 1u);
        device.Value()->CompleteAllSubmissions();
    };
    frame(1u);
    frame(1u);
    uint8_t pixels[4u * 4u * 4u]{};
    pixels[3] = 255u;
    TD030_CHECK(app.LoadExternalSpriteTextureRGBA8(4u, 4u, {pixels, sizeof(pixels)}));
    frame(2u);
    TD030_CHECK(app.LoadExternalSpriteTextureRGBA8(4u, 4u, {pixels, 4u}).IsErr());
    frame(2u);
    TD030_CHECK(app.RegisterProjectTextureRGBA8(1004u, 4u, 4u, {pixels, sizeof(pixels)}));
    frame(2u);
    host.bindLive = true;
    TD030_CHECK(app.StepFixedTicks(1u));
    frame(3u);
    TD030_CHECK(QueryRuntimePresentationTelemetry(app).activeSpriteDraws == 1u);
    pixels[0] = 255u;
    TD030_CHECK(app.RegisterProjectTextureRGBA8(1004u, 4u, 4u, {pixels, sizeof(pixels)}));
    frame(4u);
    frame(4u);
    TD030_CHECK(app.RegisterProjectTextureRGBA8(1005u, 4u, 4u, {pixels, sizeof(pixels)}));
    frame(4u);

    // Same GUID, dimensions and live component count. Reject a failed upload
    // without dirtying either camera, then publish once for the camera using it.
    pixels[1] = 255u;
    device.Value()->SimulateNextSubmitFailure();
    TD030_CHECK(app.RegisterProjectTextureRGBA8(1004u, 4u, 4u, {pixels, sizeof(pixels)}).IsErr());
    frame(4u);
    TD030_CHECK(app.RegisterProjectTextureRGBA8(1004u, 4u, 4u, {pixels, sizeof(pixels)}));
    frame(5u);
    frame(5u);

    // Camera A sees kind 1 and live sprites. B only sees kind 2. Changing
    // order alone must change A's published scene hash, even at equal draw count.
    host.controlVisual = true;
    const auto original = QueryRuntimeOffscreenTargetStatus(app, a.Value());
    const auto other = QueryRuntimeOffscreenTargetStatus(app, b.Value());
    TD030_CHECK(app.FeedKey(KeyS, true) && app.StepFixedTicks(1u));
    frame(6u);
    const auto changed = QueryRuntimeOffscreenTargetStatus(app, a.Value());
    TD030_CHECK(original && changed && changed.Value().extractedDrawCount == original.Value().extractedDrawCount &&
                changed.Value().extractedSceneHash != original.Value().extractedSceneHash);
    TD030_CHECK(app.FeedKey(KeyD, true) && app.StepFixedTicks(1u));
    frame(7u);
    const auto hidden = QueryRuntimeOffscreenTargetStatus(app, a.Value());
    TD030_CHECK(changed && hidden && hidden.Value().extractedDrawCount + 1u == changed.Value().extractedDrawCount &&
                hidden.Value().extractedSceneHash != changed.Value().extractedSceneHash);
    TD030_CHECK(app.FeedKey(KeyD, false) && app.FeedKey(KeyS, false) && app.StepFixedTicks(1u));
    frame(8u);
    const auto restored = QueryRuntimeOffscreenTargetStatus(app, a.Value());
    const auto untouched = QueryRuntimeOffscreenTargetStatus(app, b.Value());
    TD030_CHECK(original && restored && restored.Value().extractedSceneHash == original.Value().extractedSceneHash);
    TD030_CHECK(other && untouched && other.Value().contentVersion == untouched.Value().contentVersion &&
                other.Value().extractedSceneHash == untouched.Value().extractedSceneHash);

    // Warm both physical backings and move both cameras throughout the sample.
    camera.kindMask = 1u << 1u;
    camera.renderLivePresentation = true;
    for (uint32_t pass = 0u; pass < 2u; ++pass) {
        const auto calls = heap.TotalAllocationCount();
        const auto stats = device.Value()->Stats();
        for (uint32_t i = 0u; i < 16u; ++i) {
            camera.position.x = 80.0f + static_cast<float>(i);
            TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, a.Value(), camera));
            camera.position.x += 16.0f;
            TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, b.Value(), camera));
            TD030_CHECK(app.RenderFrame());
            TD030_CHECK(QueryRuntimeFramePathTelemetry(app).offscreenTargetsRendered == 2u);
            device.Value()->CompleteAllSubmissions();
        }
        if (pass != 0u) {
            TD030_CHECK(heap.TotalAllocationCount() == calls);
            TD030_CHECK(device.Value()->Stats().shadersCreated == stats.shadersCreated);
            TD030_CHECK(device.Value()->Stats().renderPipelinesCreated == stats.renderPipelinesCreated);
        }
    }
    app.Shutdown();
    device.Value()->CompleteAllSubmissions();
    device.Value()->Poll();
    TD030_CHECK(device.Value()->Stats().liveResources == 0u);
    device.Value().Reset();
    TD030_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
}

void RunNormalFailureRecoverySuite() noexcept {
    TestCameraResourceChanges();
    TestOffscreenReaderFence();
    HeapAllocator heapAlloc;
    AllocatorContext alloc = heapAlloc.Context();

    DeviceDesc devDesc{};
    devDesc.backend = BackendType::Null;
    devDesc.uploadRingBytes = 4u * 1024u * 1024u;
    Result<Unique<NullDevice>> dev1Res = NullDevice::Create(alloc, devDesc);
    TD030_CHECK(dev1Res.IsOk() && static_cast<bool>(dev1Res.Value()));
    if (dev1Res.IsErr()) {
        return;
    }
    Unique<NullDevice> device1 = std::move(dev1Res.Value());

    SceneSpawnerScriptHost scriptHost{};
    Runtime2DApp app{};
    TD030_CHECK(InitApp(alloc, device1.Get(), &scriptHost, app, "td030_main").IsOk());
    if (!app.IsInitialized()) {
        return;
    }

    // Create 2 distinct offscreen targets for char_win & shop_win.
    Result<uint32_t> rtARes = CreateRuntimeOffscreenTarget(app, 128u, 128u);
    Result<uint32_t> rtBRes = CreateRuntimeOffscreenTarget(app, 128u, 128u);
    TD030_CHECK(rtARes.IsOk() && rtBRes.IsOk() && rtARes.Value() != rtBRes.Value());
    const uint32_t rtA = rtARes.IsOk() ? rtARes.Value() : 1u;
    const uint32_t rtB = rtBRes.IsOk() ? rtBRes.Value() : 2u;

    // Mount two windows ("char_win", "shop_win") BOTH using local view-key="preview".
    UiSlotMountDesc slotA{};
    slotA.viewKey = StringView("preview");
    slotA.targetSlot = rtA;
    slotA.worldSpaceSource = true;
    slotA.interactive = true;
    slotA.sourceWidth = 128.0f;
    slotA.sourceHeight = 128.0f;

    UiSlotMountDesc slotB{};
    slotB.viewKey = StringView("preview");
    slotB.targetSlot = rtB;
    slotB.worldSpaceSource = true;
    slotB.interactive = true;
    slotB.sourceWidth = 128.0f;
    slotB.sourceHeight = 128.0f;

    TD030_CHECK(MountRuntimeUiPresentationDocumentForWindow(app, 1u, StringView("char_win"),
                                                            Span<const UiSlotMountDesc>(&slotA, 1u))
                    .IsOk());
    TD030_CHECK(MountRuntimeUiPresentationDocumentForWindow(app, 2u, StringView("shop_win"),
                                                            Span<const UiSlotMountDesc>(&slotB, 1u))
                    .IsOk());
    TD030_CHECK(app.PushUiWindow(StringView("char_win"), StringView(kCharWinRml), UiLayerMode::Overlay).IsOk());
    TD030_CHECK(app.PushUiWindow(StringView("shop_win"), StringView(kShopWinRml), UiLayerMode::Overlay).IsOk());

    // Configure independent cameras for rtA (centered at 100,100 zoom=1) and rtB (centered at 420,220 zoom=2).
    OffscreenCameraConfig camA{};
    camA.position = Vec2(100.0f, 100.0f);
    camA.zoom = 1.0f;
    camA.clearColor = ColorF{0.10f, 0.05f, 0.05f, 1.0f};
    camA.kindMask = (1u << 1u) | (1u << 3u);

    OffscreenCameraConfig camB{};
    camB.position = Vec2(420.0f, 220.0f);
    camB.zoom = 2.0f;
    camB.clearColor = ColorF{0.05f, 0.12f, 0.06f, 1.0f};
    camB.kindMask = (1u << 2u);

    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtA, camA).IsOk());
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtB, camB).IsOk());

    // Initial render: both targets render with 0 WaitIdle on steady frame.
    const uint32_t waitIdleBefore = app.Renderer()->WaitIdleCallCount();
    device1->CompleteAllSubmissions();
    // Fail after UBO allocation. A retry on the same ring slot must rebuild its missing bind group.
    const NullStats beforeBinding = device1->Stats();
    app.Renderer()->FailNextOffscreenBindingForTest();
    TD030_CHECK(app.RenderFrame().Code() == ErrorCode::OutOfMemory);
    TD030_CHECK(device1->Stats().submissionsSucceeded == beforeBinding.submissionsSucceeded);
    TD030_CHECK(device1->Stats().uploadBytes == beforeBinding.uploadBytes);
    app.ClearLastError();
    TD030_CHECK(app.RenderFrame().IsOk());
    TD030_CHECK(app.Renderer()->WaitIdleCallCount() == waitIdleBefore);

    FramePathTelemetry fpt = QueryRuntimeFramePathTelemetry(app);
    TD030_CHECK(fpt.offscreenTargetsRendered == 2u);
    TD030_CHECK(fpt.offscreenPassCount == 2u);
    TD030_CHECK(fpt.offscreenSubmitCount == 2u);
    TD030_CHECK(fpt.physicalPassCount == 1u);

    Result<OffscreenTargetRenderStatus> stA1 = QueryRuntimeOffscreenTargetStatus(app, rtA);
    Result<OffscreenTargetRenderStatus> stB1 = QueryRuntimeOffscreenTargetStatus(app, rtB);
    TD030_CHECK(stA1.IsOk() && stB1.IsOk());
    TD030_CHECK(stA1.Value().renderCount == 1u && stB1.Value().renderCount == 1u);
    TD030_CHECK(stA1.Value().extractedDrawCount >= 2u);
    TD030_CHECK(stB1.Value().extractedDrawCount == 1u);
    TD030_CHECK(stA1.Value().extractedSceneHash != stB1.Value().extractedSceneHash);

    // Hit-test centers of char_win (16+64=80, 16+64=80) and shop_win (320+64=384, 16+64=80).
    Result<OffscreenSlotHitInfo> hitA1 = HitTestRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f));
    Result<OffscreenSlotHitInfo> hitB1 = HitTestRuntimeNovaViewLogical(app, Vec2(384.0f, 80.0f));
    TD030_CHECK(hitA1.IsOk() && hitA1.Value().hit && hitA1.Value().documentSlot == 1u && hitA1.Value().targetSlot == rtA);
    TD030_CHECK(hitA1.Value().hasWorldPoint && NearF(hitA1.Value().worldPoint.x, 100.0f) &&
                NearF(hitA1.Value().worldPoint.y, 100.0f));
    TD030_CHECK(hitB1.IsOk() && hitB1.Value().hit && hitB1.Value().documentSlot == 2u && hitB1.Value().targetSlot == rtB);
    TD030_CHECK(hitB1.Value().hasWorldPoint && NearF(hitB1.Value().worldPoint.x, 420.0f) &&
                NearF(hitB1.Value().worldPoint.y, 220.0f));

    // C11. Failed matrix validation must not consume a generation or replace the published hit.
    OffscreenCameraConfig singular = camA;
    singular.zoom = 1e-8f;
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtA, singular).Code() == ErrorCode::SingularMatrix);
    const auto retained = HitTestRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f));
    TD030_CHECK(retained.IsOk() && retained.Value().hasWorldPoint &&
                retained.Value().presentationToken == hitA1.Value().presentationToken &&
                NearF(retained.Value().worldPoint.x, 100.0f));
    TD030_CHECK(app.OnFocusLost(1000u).IsOk());
    TD030_CHECK(ClickRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f), 7u).Code() == ErrorCode::InvalidState);
    TD030_CHECK(app.OnFocusGained(2000u).IsOk());

    // ---- Move ONLY camA -> rtA updates, rtB MUST stay 100% isolated (zero bleed)! ----
    camA.rotationRad = 1.57079632679f;
    camA.position = Vec2(164.0f, 132.0f);
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtA, camA).IsOk());
    device1->CompleteAllSubmissions();
    TD030_CHECK(app.RenderFrame().IsOk());

    fpt = QueryRuntimeFramePathTelemetry(app);
    TD030_CHECK(fpt.offscreenTargetsRendered == 1u);
    TD030_CHECK(fpt.offscreenPassCount == 1u);

    const auto firstRotated = ClickRuntimeNovaViewLogical(app, Vec2(96.0f, 80.0f), 7u);
    TD030_CHECK(firstRotated.IsOk() && firstRotated.Value().hasWorldPoint &&
                NearF(firstRotated.Value().worldPoint.x, 164.0f) && NearF(firstRotated.Value().worldPoint.y, 148.0f));
    Result<OffscreenTargetRenderStatus> stA2 = QueryRuntimeOffscreenTargetStatus(app, rtA);
    Result<OffscreenTargetRenderStatus> stB2 = QueryRuntimeOffscreenTargetStatus(app, rtB);
    TD030_CHECK(stA2.IsOk() && stB2.IsOk());
    TD030_CHECK(stA2.Value().renderCount == 2u);
    TD030_CHECK(stA2.Value().contentVersion > stA1.Value().contentVersion);
    TD030_CHECK(stA2.Value().cameraGeneration > stA1.Value().cameraGeneration);
    TD030_CHECK(stA2.Value().extractedSceneHash != stA1.Value().extractedSceneHash);
    // Zero bleed into window B:
    TD030_CHECK(stB2.Value().renderCount == stB1.Value().renderCount);
    TD030_CHECK(stB2.Value().contentVersion == stB1.Value().contentVersion);
    TD030_CHECK(stB2.Value().cameraGeneration == stB1.Value().cameraGeneration);
    TD030_CHECK(stB2.Value().extractedSceneHash == stB1.Value().extractedSceneHash);

    Result<OffscreenSlotHitInfo> hitA2 = HitTestRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f));
    Result<OffscreenSlotHitInfo> hitB2 = HitTestRuntimeNovaViewLogical(app, Vec2(384.0f, 80.0f));
    TD030_CHECK(hitA2.IsOk() && hitA2.Value().hit && NearF(hitA2.Value().worldPoint.x, 164.0f) &&
                NearF(hitA2.Value().worldPoint.y, 132.0f));
    TD030_CHECK(hitB2.IsOk() && hitB2.Value().hit && NearF(hitB2.Value().worldPoint.x, 420.0f) &&
                NearF(hitB2.Value().worldPoint.y, 220.0f));

    // ---- TD-020 Path A (single physical pass + dead-pass blur culling) & Path B (real modal backdrop blur) ----
    TD030_CHECK(SetRuntimeModalBackdropBlurEnabled(app, true).IsOk());
    TD030_CHECK(IsRuntimeModalBackdropBlurEnabled(app));

    // Modal CLOSED: BlurH + BlurV MUST be culled -> 1 physical pass!
    device1->CompleteAllSubmissions();
    TD030_CHECK(app.RenderFrame().IsOk());
    fpt = QueryRuntimeFramePathTelemetry(app);
    TD030_CHECK(fpt.modalBackdropBlurEnabled);
    TD030_CHECK(!fpt.modalBackdropBlurActive);
    TD030_CHECK(fpt.blurPassesCulled == 2u);
    TD030_CHECK(fpt.blurPassesExecuted == 0u);
    TD030_CHECK(fpt.physicalPassCount == 1u);
    TD030_CHECK(fpt.mergedPassCount == 2u);
    TD030_CHECK(fpt.blurResidentBytes > 0u);

    // Merge-OFF control (Path A control): 3 live passes -> 3 physical passes, 0 merged!
    SetRuntimePassMergingEnabled(app, false);
    device1->CompleteAllSubmissions();
    TD030_CHECK(app.RenderFrame().IsOk());
    fpt = QueryRuntimeFramePathTelemetry(app);
    TD030_CHECK(!fpt.passMergingEnabled);
    TD030_CHECK(fpt.blurPassesCulled == 2u);
    TD030_CHECK(fpt.physicalPassCount == 3u);
    TD030_CHECK(fpt.mergedPassCount == 0u);
    SetRuntimePassMergingEnabled(app, true);

    // Modal OPEN: Push real Modal UI window -> Path B activates, 2 blur passes execute, 4 physical passes!
    TD030_CHECK(app.PushUiWindow(StringView("modal_dlg"), StringView(kModalDialogRml), UiLayerMode::Modal).IsOk());
    TD030_CHECK(app.HasActiveModalUiWindow());
    device1->CompleteAllSubmissions();
    TD030_CHECK(app.RenderFrame().IsOk());
    fpt = QueryRuntimeFramePathTelemetry(app);
    TD030_CHECK(fpt.modalBackdropBlurEnabled);
    TD030_CHECK(fpt.modalBackdropBlurActive);
    TD030_CHECK(fpt.blurPassesExecuted == 2u);
    TD030_CHECK(fpt.blurPassesCulled == 0u);
    TD030_CHECK(fpt.physicalPassCount == 4u);
    TD030_CHECK(fpt.blurPeakBytes >= fpt.blurResidentBytes && fpt.blurResidentBytes > 0u);

    // Modal CLOSED again: Pop modal -> blur passes culled back to 1 physical pass!
    TD030_CHECK(app.PopUiWindow().IsOk());
    TD030_CHECK(!app.HasActiveModalUiWindow());
    device1->CompleteAllSubmissions();
    TD030_CHECK(app.RenderFrame().IsOk());
    fpt = QueryRuntimeFramePathTelemetry(app);
    TD030_CHECK(!fpt.modalBackdropBlurActive);
    TD030_CHECK(fpt.blurPassesCulled == 2u);
    TD030_CHECK(fpt.blurPassesExecuted == 0u);
    TD030_CHECK(fpt.physicalPassCount == 1u);

    // ---- TD-020 Path C: World-only capture vs Full-frame capture (and simultaneous) ----
    TD030_CHECK(RequestRuntimeWorldCapture(app).IsOk());
    TD030_CHECK(RequestRuntimeFullFrameCapture(app).IsOk());
    device1->CompleteAllSubmissions();
    TD030_CHECK(app.RenderFrame().IsOk());
    fpt = QueryRuntimeFramePathTelemetry(app);
    TD030_CHECK(fpt.worldCaptureExecuted);
    TD030_CHECK(fpt.fullFrameCaptureExecuted);
    TD030_CHECK(HasRuntimeCapturedWorldFrame(app));
    TD030_CHECK(HasRuntimeCapturedFullFrame(app));

    Array<uint8_t> capBuf(alloc);
    const size_t fullBytes = 640u * 384u * 4u;
    TD030_CHECK(AllocZeroBytes(capBuf, fullBytes));
    TD030_CHECK(ReadbackRuntimeWorldCaptureRGBA8(app, capBuf.AsSpan()).IsOk());
    TD030_CHECK(ReadbackRuntimeFullFrameCaptureRGBA8(app, capBuf.AsSpan()).IsOk());

    // Disable blur -> blurResidentBytes MUST return to 0!
    TD030_CHECK(SetRuntimeModalBackdropBlurEnabled(app, false).IsOk());
    device1->CompleteAllSubmissions();
    TD030_CHECK(app.RenderFrame().IsOk());
    fpt = QueryRuntimeFramePathTelemetry(app);
    TD030_CHECK(!fpt.modalBackdropBlurEnabled);
    TD030_CHECK(fpt.blurResidentBytes == 0u);
    TD030_CHECK(fpt.physicalPassCount == 1u);

    // ---- Dimension 3A: Failure — Target #2 upload failure -> localized error + hit-test stays on last committed frame! ----
    const uint64_t committedPresentId = app.PresentFrameId();
    const Result<OffscreenSlotHitInfo> committedHitA = HitTestRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f));
    const Result<OffscreenSlotHitInfo> committedHitB = HitTestRuntimeNovaViewLogical(app, Vec2(384.0f, 80.0f));
    TD030_CHECK(committedHitA.IsOk() && committedHitA.Value().hit);
    TD030_CHECK(committedHitB.IsOk() && committedHitB.Value().hit);

    camA.position = Vec2(999.0f, 999.0f);
    camB.position = Vec2(888.0f, 888.0f);
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtA, camA).IsOk());
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtB, camB).IsOk());
    SetRuntimeOffscreenUploadFaultForTest(app, rtB, true);

    device1->CompleteAllSubmissions();
    const NullStats beforeRejected = device1->Stats();
    const auto priorA = QueryRuntimeOffscreenTargetStatus(app, rtA);
    const auto priorB = QueryRuntimeOffscreenTargetStatus(app, rtB);
    TD030_CHECK(priorA.IsOk() && priorB.IsOk());
    Result<void> failedUploadFrame = app.RenderFrame();
    TD030_CHECK(failedUploadFrame.IsErr());
    TD030_CHECK(failedUploadFrame.Code() == ErrorCode::IOError);
    TD030_CHECK(failedUploadFrame.GetError().position == rtB);
    TD030_CHECK(app.PresentFrameId() == committedPresentId);
    TD030_CHECK(device1->Stats().submissionsSucceeded == beforeRejected.submissionsSucceeded);
    TD030_CHECK(device1->Stats().uploadBytes == beforeRejected.uploadBytes);

    Result<OffscreenTargetRenderStatus> stBFail = QueryRuntimeOffscreenTargetStatus(app, rtB);
    TD030_CHECK(stBFail.IsOk() && stBFail.Value().failureCount == 1u && stBFail.Value().lastError.code == ErrorCode::IOError);

    // Hit-testing MUST remain cleanly on the last committed frame for BOTH windows (zero stale-lease corruption)!
    Result<OffscreenSlotHitInfo> postFailHitA = HitTestRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f));
    Result<OffscreenSlotHitInfo> postFailHitB = HitTestRuntimeNovaViewLogical(app, Vec2(384.0f, 80.0f));
    TD030_CHECK(postFailHitA.IsOk() && postFailHitA.Value().hit);
    TD030_CHECK(postFailHitA.Value().presentationToken == committedHitA.Value().presentationToken);
    TD030_CHECK(NearF(postFailHitA.Value().worldPoint.x, 164.0f) && NearF(postFailHitA.Value().worldPoint.y, 132.0f));
    TD030_CHECK(postFailHitB.IsOk() && postFailHitB.Value().hit);
    TD030_CHECK(postFailHitB.Value().presentationToken == committedHitB.Value().presentationToken);
    TD030_CHECK(NearF(postFailHitB.Value().worldPoint.x, 420.0f) && NearF(postFailHitB.Value().worldPoint.y, 220.0f));

    // Both offscreen passes were prepared. A main graph rejection must still precede any
    // device write. After a real prefix submit, preserve the old published version on failure.
    app.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::InjectFeedbackLoopDecl);
    TD030_CHECK(app.RenderFrame().IsErr());
    TD030_CHECK(device1->Stats().submissionsSucceeded == beforeRejected.submissionsSucceeded);
    TD030_CHECK(device1->Stats().uploadBytes == beforeRejected.uploadBytes);
    TD030_CHECK(app.PresentFrameId() == committedPresentId);
    app.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::FailSecondSegmentPreSubmit);
    TD030_CHECK(app.RenderFrame().IsErr());
    TD030_CHECK(device1->Stats().submissionsSucceeded > beforeRejected.submissionsSucceeded);
    TD030_CHECK(app.PresentFrameId() == committedPresentId);
    const auto retainedA = QueryRuntimeOffscreenTargetStatus(app, rtA);
    const auto retainedB = QueryRuntimeOffscreenTargetStatus(app, rtB);
    TD030_CHECK(retainedA.IsOk() && retainedA.Value().contentVersion == priorA.Value().contentVersion);
    TD030_CHECK(retainedB.IsOk() && retainedB.Value().contentVersion == priorB.Value().contentVersion);
    app.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::None);
    app.ClearLastError();
    // Reject the last logical publication after both device submissions. Earlier
    // outputs, hit snapshots and presentation counters must stay together.
    const uint64_t beforePublishFault = device1->Stats().submissionsSucceeded;
    app.SetOffscreenPublishOrdinalFaultForTest(1u);
    TD030_CHECK(app.RenderFrame().Code() == ErrorCode::StaleLease);
    TD030_CHECK(device1->Stats().submissionsSucceeded >= beforePublishFault + 2u);
    TD030_CHECK(app.PresentFrameId() == committedPresentId);
    TD030_CHECK(app.LastFrameResult().code == RuntimeFrameResultCode::Failed);
    TD030_CHECK(!app.LastSubmissionToken().IsValid());
    const auto heldA = QueryRuntimeOffscreenTargetStatus(app, rtA);
    const auto heldB = QueryRuntimeOffscreenTargetStatus(app, rtB);
    TD030_CHECK(heldA.IsOk() && heldA.Value().contentVersion == priorA.Value().contentVersion);
    TD030_CHECK(heldB.IsOk() && heldB.Value().contentVersion == priorB.Value().contentVersion);
    const auto heldHitA = HitTestRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f));
    const auto heldHitB = HitTestRuntimeNovaViewLogical(app, Vec2(384.0f, 80.0f));
    TD030_CHECK(heldHitA.IsOk() && heldHitA.Value().hit &&
                heldHitA.Value().presentationToken == committedHitA.Value().presentationToken);
    TD030_CHECK(heldHitB.IsOk() && heldHitB.Value().hit &&
                heldHitB.Value().presentationToken == committedHitB.Value().presentationToken);
    app.ClearLastError();
    const uint64_t allocatedBeforeRetry = device1->Stats().texturesCreated;
    TD030_CHECK(app.RenderFrame().IsOk());
    TD030_CHECK(app.PresentFrameId() == committedPresentId + 1u);
    TD030_CHECK(device1->Stats().texturesCreated >= allocatedBeforeRetry + 2u);
    const auto resumedA = QueryRuntimeOffscreenTargetStatus(app, rtA);
    TD030_CHECK(resumedA.IsOk() && resumedA.Value().contentVersion > priorA.Value().contentVersion);
    device1->CompleteAllSubmissions();

    // A valid live emitter must survive failure after both preview textures
    // have already been recreated. Compare an unchanged redraw against a
    // single-camera change, with the same script tick and particle state.
    constexpr char emitter[] = R"JSON({
        "schema":1,"name":"preview","emitterId":303,"maxParticles":32,
        "localSpace":false,"simMode":"cpu_only","dimensionMode":2,"seed":42,"streamId":3,
        "attributes":["position","velocity","color","age","lifetime","size","rotation","sub_uv"],
        "spawnRate":90.0,"bursts":[{"time":0.0,"count":6,"cycles":1,"interval":0.1}],
        "lifetimeMin":0.2,"lifetimeMax":0.4,"initShape":{"kind":"circle","radius":4.0},
        "velocityMin":[-12.0,-12.0,0.0],"velocityMax":[12.0,12.0,0.0],
        "initialSizeMin":[6.0,6.0],"initialSizeMax":[10.0,10.0],
        "initialColor":"#FFE066FF","defaultZDepth":0.3,
        "outputs":[{"type":"canvas_quad","canvasTarget":"world","textureKey":"particle","blendMode":"alpha"}]
    })JSON";
    TD030_CHECK(app.LoadVfxEmitterJson(StringView(emitter)).IsOk());
    TD030_CHECK(app.StepFixedTicks(4u).IsOk());
    TD030_CHECK(app.RenderFrame().IsOk());
    const auto particles = app.LastVfxRenderStats();
    const auto liveHash = app.ComputeWorldStateHash();
    TD030_CHECK(particles.outputsEvaluated == 1u && particles.particlesTraversed != 0u);
    device1->CompleteAllSubmissions();
    TD030_CHECK(app.RenderFrame().IsOk());
    TD030_CHECK(QueryRuntimeFramePathTelemetry(app).offscreenTargetsRendered == 0u);
    device1->CompleteAllSubmissions();
    camB.position.x += 32.0f;
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtB, camB).IsOk());
    TD030_CHECK(app.RenderFrame().IsOk());
    TD030_CHECK(QueryRuntimeFramePathTelemetry(app).offscreenTargetsRendered == 1u);
    TD030_CHECK(app.LastVfxRenderStats().particlesTraversed == particles.particlesTraversed);
    TD030_CHECK(app.ComputeWorldStateHash() == liveHash);
    device1->CompleteAllSubmissions();
    const auto liveFrame = app.PresentFrameId();

    // ---- Dimension 3B: Failure — OnDeviceLost + Target #2 rebuild allocation failure ----
    // MUST NEVER report full-group recovery success when target #2 fails, and MUST leak 0 GPU handles on device2!
    app.OnDeviceLost();
    // The host dropped its renderer while the Null device still accepts cleanup.
    device1->Poll();
    device1->CollectGarbage();
    TD030_CHECK(device1->TextureRetirements().pendingTextures == 0u);
    TD030_CHECK(device1->Stats().liveResources == 0u);
    TD030_CHECK(app.IsDeviceLost());

    Result<Unique<NullDevice>> dev2Res = NullDevice::Create(alloc, devDesc);
    TD030_CHECK(dev2Res.IsOk() && static_cast<bool>(dev2Res.Value()));
    Unique<NullDevice> device2 = std::move(dev2Res.Value());

    SetRuntimeOffscreenRebuildOrdinalFaultForTest(app, 1u, true); // Fail target #2 (ordinal 1 = rtB)!
    Result<void> badRebind = app.RebindDevice(device2.Get());
    TD030_CHECK(badRebind.IsErr());
    TD030_CHECK(badRebind.Code() == ErrorCode::OutOfMemory);
    TD030_CHECK(badRebind.GetError().position == rtB);
    TD030_CHECK(app.IsDeviceLost()); // Must remain lost!

    OffscreenRecoveryReport recRep = QueryRuntimeOffscreenRecoveryReport(app);
    TD030_CHECK(!recRep.allRecovered);
    TD030_CHECK(recRep.totalActiveTargets == 2u);
    TD030_CHECK(recRep.failedTargetCount == 1u);
    TD030_CHECK(recRep.firstFailedTargetSlot == rtB);
    TD030_CHECK(recRep.firstFailedTargetOrdinal == 1u);
    TD030_CHECK(recRep.firstError.code == ErrorCode::OutOfMemory);

    // Zero GPU resource leaks on device2 after failed partial rebuild!
    device2->CompleteAllSubmissions();
    device2->Poll();
    device2->CollectGarbage();
    const NullStats dev2StatsAfterFail = device2->Stats();
    TD030_CHECK(dev2StatsAfterFail.liveResources == 0u);

    TD030_CHECK(recRep.recoveredTargetCount == 0u);
    for (uint32_t attempt = 0u; attempt < 4u; ++attempt) {
        SetRuntimeOffscreenRebuildOrdinalFaultForTest(app, 1u, true);
        const auto failed = app.RebindDevice(device2.Get());
        TD030_CHECK(failed.Code() == ErrorCode::OutOfMemory && app.IsDeviceLost());
        const auto report = QueryRuntimeOffscreenRecoveryReport(app);
        TD030_CHECK(!report.allRecovered && report.recoveredTargetCount == 0u);
        TD030_CHECK(report.firstFailedTargetSlot == rtB && report.firstFailedTargetOrdinal == 1u);
        device2->CompleteAllSubmissions();
        device2->Poll();
        device2->CollectGarbage();
        TD030_CHECK(device2->TextureRetirements().pendingTextures == 0u);
        TD030_CHECK(device2->Stats().liveResources == 0u);
    }
    for (uint32_t attempt = 0u; attempt < 4u; ++attempt) {
        app.SetVfxRebuildFaultForTest(true);
        TD030_CHECK(app.RebindDevice(device2.Get()).Code() == ErrorCode::InternalError);
        TD030_CHECK(app.IsDeviceLost() && app.RenderFrame().Code() == ErrorCode::DeviceLost);
        TD030_CHECK(app.PresentFrameId() == liveFrame && app.ComputeWorldStateHash() == liveHash);
        recRep = QueryRuntimeOffscreenRecoveryReport(app);
        TD030_CHECK(!recRep.allRecovered && recRep.recoveredTargetCount == 0u);
        TD030_CHECK(recRep.totalActiveTargets == 2u && recRep.firstError.code == ErrorCode::DeviceLost);
        const auto lostHit = HitTestRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f));
        TD030_CHECK(lostHit.IsErr() || !lostHit.Value().hit);
        device2->CompleteAllSubmissions();
        device2->Poll();
        device2->CollectGarbage();
        TD030_CHECK(device2->Stats().liveResources == 0u);
    }

    // ---- Dimension 4: Recovery — Retry RebindDevice succeeds, first click hits target window cleanly! ----
    Result<void> okRebind = app.RebindDevice(device2.Get());
    TD030_CHECK(okRebind.IsOk());
    TD030_CHECK(!app.IsDeviceLost());

    recRep = QueryRuntimeOffscreenRecoveryReport(app);
    TD030_CHECK(recRep.allRecovered);
    TD030_CHECK(recRep.totalActiveTargets == 2u);
    TD030_CHECK(recRep.recoveredTargetCount == 2u);
    TD030_CHECK(recRep.failedTargetCount == 0u);

    // Update cameras to clean distinct coordinates and render recovered frame.
    camA.position = Vec2(210.0f, 140.0f);
    camB.position = Vec2(510.0f, 260.0f);
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtA, camA).IsOk());
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtB, camB).IsOk());
    TD030_CHECK(app.RenderFrame().IsOk());

    const auto restored = app.LastVfxRenderStats();
    TD030_CHECK(restored.outputState == VfxOutputState::Ready && restored.bindingCount == particles.bindingCount);
    TD030_CHECK(restored.activeDeviceGeneration == particles.activeDeviceGeneration + 1u);
    TD030_CHECK(restored.particlesTraversed == particles.particlesTraversed);
    TD030_CHECK(app.ComputeWorldStateHash() == liveHash);

    // FIRST click after recovery MUST hit target window cleanly with exact unprojected worldPoint!
    Result<OffscreenSlotHitInfo> firstClickA = ClickRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f), 1u);
    TD030_CHECK(firstClickA.IsOk() && firstClickA.Value().hit);
    TD030_CHECK(firstClickA.Value().documentSlot == 1u && firstClickA.Value().targetSlot == rtA);
    TD030_CHECK(firstClickA.Value().hasWorldPoint && NearF(firstClickA.Value().worldPoint.x, 210.0f) &&
                NearF(firstClickA.Value().worldPoint.y, 140.0f));

    Result<OffscreenSlotHitInfo> firstClickB = ClickRuntimeNovaViewLogical(app, Vec2(384.0f, 80.0f), 2u);
    TD030_CHECK(firstClickB.IsOk() && firstClickB.Value().hit);
    TD030_CHECK(firstClickB.Value().documentSlot == 2u && firstClickB.Value().targetSlot == rtB);
    TD030_CHECK(firstClickB.Value().hasWorldPoint && NearF(firstClickB.Value().worldPoint.x, 510.0f) &&
                NearF(firstClickB.Value().worldPoint.y, 260.0f));

    CheckCameraEffects(app, *device2, rtA, rtB, false);
    CheckCameraEffects(app, *device2, rtA, rtB, true);
    LoadCameraBurst(app, *device2, false);
    TD030_CHECK(app.StepFixedTicks(1u).IsOk());
    TD030_CHECK(app.Snapshot().vfxAliveParticles > 0u);
    const auto world = app.ActiveWorldKey();
    const auto snapshot = app.TryExportWorldSnapshot();
    TD030_CHECK(snapshot.IsOk() && app.ApplyWorldSnapshot(snapshot.Value()).IsOk());
    TD030_CHECK(app.ActiveWorldKey() != world);
    TD030_CHECK(app.Snapshot().vfxAliveParticles == 0u);
    TD030_CHECK(QueryRuntimeOffscreenTargetStatus(app, rtA).IsErr());
    TD030_CHECK(QueryRuntimeOffscreenTargetStatus(app, rtB).IsErr());
    const auto next = CreateRuntimeOffscreenTarget(app, 128u, 128u);
    TD030_CHECK(next.IsOk());
    if (next.IsOk()) {
        OffscreenCameraConfig empty{};
        empty.kindMask = 1u << 31u;
        TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, next.Value(), empty).IsOk());
        TD030_CHECK(app.RenderFrame().IsOk());
        const auto result = QueryRuntimeOffscreenTargetStatus(app, next.Value());
        TD030_CHECK(result.IsOk() && result.Value().extractedDrawCount == 0u);
    }
    capBuf.Reset();
    app.Shutdown();
    TD030_CHECK(!app.IsInitialized());
    TD030_CHECK(!app.HasRetainedMemory());
    device2->CompleteAllSubmissions();
    device2->Poll();
    device2->CollectGarbage();
    TD030_CHECK(device2->Stats().liveResources == 0u);
    device2.Reset();
    device1.Reset();
    TD030_CHECK(heapAlloc.ActiveCount() == 0u);
    TD030_CHECK(heapAlloc.ActiveBytes() == 0u);
}

[[nodiscard]] SubmissionToken SaturateDeletionQueue(NullDevice& device, AllocatorContext alloc,
                                                    uint32_t occupied = 256u) noexcept {
    BufferDesc bd{};
    bd.size = 32u;
    bd.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
    BufferHandle buffers[256]{};
    if (occupied < 2u || occupied > 256u) return {};
    for (uint32_t i = 0u; i < occupied; ++i) {
        const auto made = device.CreateBuffer(bd);
        TD030_CHECK(made.IsOk());
        if (!made) return {};
        buffers[i] = made.Value();
    }
    CommandEncoder encoder;
    CommandEncoderDescriptor encoderDesc{};
    encoderDesc.arenaCapacityBytes = 8192u;
    TD030_CHECK(encoder.Initialize(device, alloc, encoderDesc).IsOk());
    TD030_CHECK(encoder.CopyBufferToBuffer(buffers[0], 0u, buffers[1], 0u, 16u).IsOk());
    auto commands = encoder.Finish();
    TD030_CHECK(commands.IsOk());
    if (!commands) return {};
    const auto token = device.Submit(commands.Value());
    TD030_CHECK(token.IsOk());
    if (!token) return {};
    for (uint32_t i = 0u; i < occupied; ++i) TD030_CHECK(device.DestroyBuffer(buffers[i]).IsOk());
    TD030_CHECK(device.PendingDeferredCount() == occupied);
    return token.Value();
}

// ----------------------------------------------------------------------------
// Dimension 2: Boundary (257x129 Odd Non-Aligned RT, 0-size / Clamped Viewport,
//                        Max 16 Offscreen Targets Capacity, Resize Stale Capture)
// ----------------------------------------------------------------------------
// Leave unrelated work on the queue after an initialized, unused target.
// The target's own fence is complete, so a world switch must not wait for it.
void RunAttachmentRetirementSuite() noexcept {
    HeapAllocator heap;
    const auto alloc = heap.Context();
    DeviceDesc desc{};
    desc.backend = BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto result = NullDevice::Create(alloc, desc);
    TD030_CHECK(result.IsOk());
    if (!result) return;
    auto device = std::move(result.Value());
    SceneSpawnerScriptHost script{};
    Runtime2DApp app{};
    TD030_CHECK(InitApp(alloc, device.Get(), &script, app, "td030_retire").IsOk());
    if (!app.IsInitialized()) return;
    const auto slot = CreateRuntimeOffscreenTarget(app, 64u, 64u);
    const auto snapshot = app.TryExportWorldSnapshot();
    TD030_CHECK(slot.IsOk() && snapshot.IsOk());
    if (!slot || !snapshot) return;
    device->CompleteAllSubmissions();
    device->Poll();
    device->CollectGarbage();
    const auto before = device->TextureRetirements();
    {
        const auto token = SaturateDeletionQueue(*device, alloc);
        if (!token.IsValid()) return;
        const auto oldWorld = app.ActiveWorldKey();
        TD030_CHECK(app.ApplyWorldSnapshot(snapshot.Value()).IsOk());
        TD030_CHECK(app.ActiveWorldKey() != oldWorld && !device->IsComplete(token));
        TD030_CHECK(QueryRuntimeOffscreenTargetStatus(app, slot.Value()).IsErr());
        const auto pending = device->TextureRetirements();
        TD030_CHECK(pending.pendingTextures == before.pendingTextures + 1u);
        TD030_CHECK(pending.queueFullRetries > before.queueFullRetries);
    }
    device->CompleteAllSubmissions();
    device->Poll();
    device->CollectGarbage();
    const auto drained = device->TextureRetirements();
    TD030_CHECK(drained.pendingTextures == 0u && drained.pendingViews == 0u);
    TD030_CHECK(drained.reclaimedTextures == before.reclaimedTextures + 1u);
    TD030_CHECK(CreateRuntimeOffscreenTarget(app, 64u, 64u).IsOk());
    app.Shutdown();
    device->CollectGarbage();
    TD030_CHECK(device->TextureRetirements().pendingTextures == 0u);
    TD030_CHECK(device->Stats().liveResources == 0u);
}

enum class FreshClearExit { Retry, SwitchWorld, Shutdown, LoseDevice, Camera };

void RunFreshClearRetry(uint32_t occupied, FreshClearExit exit) noexcept {
    HeapAllocator heap;
    const auto alloc = heap.Context();
    DeviceDesc desc{};
    desc.backend = BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto result = NullDevice::Create(alloc, desc);
    TD030_CHECK(result.IsOk());
    if (!result) return;
    auto device = std::move(result.Value());
    Unique<NullDevice> replacement{};
    SceneSpawnerScriptHost script{};
    Runtime2DApp app{};
    TD030_CHECK(InitApp(alloc, device.Get(), &script, app, "td030_fresh_clear").IsOk());
    if (!app.IsInitialized()) return;
    const uint32_t height = exit == FreshClearExit::Camera ? 2048u : 4096u;
    if (exit == FreshClearExit::Camera) {
        const auto first = CreateRuntimeOffscreenTarget(app, 4096u, height);
        TD030_CHECK(first && SetRuntimeOffscreenTargetCamera(app, first.Value(), OffscreenCameraConfig{}));
    }
    device->CompleteAllSubmissions();
    device->Poll();
    const auto token = SaturateDeletionQueue(*device, alloc, occupied);
    if (!token.IsValid()) return;
    const auto before = device->Stats();
    // The fresh RGBA8 parent fills the remaining budget. No cached
    // backing exists to track its lifetime if the initial clear fails.
    device->SimulateNextSubmitFailure(ErrorCode::IOError);
    TD030_CHECK(CreateRuntimeOffscreenTarget(app, 4096u, height).Code() == ErrorCode::IOError);
    TD030_CHECK(device->Stats().texturesCreated == before.texturesCreated + 1u);
    const auto failed = device->TextureRetirements();
    TD030_CHECK(failed.pendingTextures == (occupied >= 255u ? 1u : 0u));
    TD030_CHECK(failed.pendingViews == (occupied == 256u ? 1u : 0u));
    TD030_CHECK(!device->IsComplete(token));
    if (exit == FreshClearExit::SwitchWorld) {
        const auto snapshot = app.TryExportWorldSnapshot();
        TD030_CHECK(snapshot && app.ApplyWorldSnapshot(snapshot.Value()));
    }
    if (occupied >= 255u) {
        for (uint32_t i = 0u; i < 2u; ++i) {
            const auto retry = CreateRuntimeOffscreenTarget(app, 4096u, height);
            TD030_CHECK(retry.Code() == ErrorCode::OutOfCapacity);
            TD030_CHECK(device->Stats().texturesCreated == before.texturesCreated + 1u);
            TD030_CHECK(device->Stats().submissionsSucceeded == before.submissionsSucceeded);
            TD030_CHECK(!device->IsComplete(token));
        }
    }
    if (exit == FreshClearExit::Camera) {
        const auto frame = app.PresentFrameId();
        TD030_CHECK(app.RenderFrame().Code() == ErrorCode::OutOfCapacity);
        TD030_CHECK(app.PresentFrameId() == frame && !device->IsComplete(token));
        TD030_CHECK(device->Stats().texturesCreated == before.texturesCreated + 1u);
        TD030_CHECK(device->Stats().submissionsSucceeded == before.submissionsSucceeded);
        device->CompleteSubmissionsUpTo(token.value);
        TD030_CHECK(app.RenderFrame().IsOk());
        TD030_CHECK(QueryRuntimeFramePathTelemetry(app).offscreenTargetsRendered == 1u);
    } else if (exit == FreshClearExit::LoseDevice) {
        device->SimulateDeviceLost();
        app.OnDeviceLost();
        TD030_CHECK(device->TextureRetirements().pendingTextures == 0u);
        auto next = NullDevice::Create(alloc, desc);
        TD030_CHECK(next.IsOk());
        if (!next) return;
        replacement = std::move(next.Value());
        TD030_CHECK(replacement->GetEpoch() != token.epoch);
        TD030_CHECK(app.RebindDevice(replacement.Get()).IsOk());
        TD030_CHECK(CreateRuntimeOffscreenTarget(app, 4096u, height).IsOk());
    } else if (exit != FreshClearExit::Shutdown) {
        if (occupied >= 255u) device->CompleteSubmissionsUpTo(token.value);
        TD030_CHECK(CreateRuntimeOffscreenTarget(app, 4096u, height).IsOk());
        TD030_CHECK(device->Stats().texturesCreated == before.texturesCreated + 2u);
        TD030_CHECK(device->TextureRetirements().pendingTextures == 0u);
        TD030_CHECK(device->TextureRetirements().pendingViews == 0u);
    }
    app.Shutdown();
    if (replacement) {
        replacement->CollectGarbage();
        TD030_CHECK(replacement->Stats().liveResources == 0u);
    } else {
        device->CompleteAllSubmissions();
        device->Poll();
        TD030_CHECK(device->TextureRetirements().pendingTextures == 0u);
        TD030_CHECK(device->TextureRetirements().pendingViews == 0u);
        TD030_CHECK(device->Stats().liveResources == 0u);
    }
}

// Sixteen RGBA8 images plus sixteen isolated frame candidates occupy
// 67,094,528 bytes at 724x724 and 67,280,000 bytes at 725x725.
// These figures describe the pool's 64 MiB accounting, before backend padding.
void RunBudgetEdge(uint32_t size, bool fits) noexcept {
    HeapAllocator heap;
    const auto alloc = heap.Context();
    DeviceDesc desc{};
    desc.backend = BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto result = NullDevice::Create(alloc, desc);
    TD030_CHECK(result.IsOk());
    if (!result) return;
    auto device = std::move(result.Value());
    SceneSpawnerScriptHost script{};
    Runtime2DApp app{};
    TD030_CHECK(InitApp(alloc, device.Get(), &script, app, "td030_bytes").IsOk());
    if (!app.IsInitialized()) return;
    uint32_t slots[16]{};
    OffscreenCameraConfig camera{};
    camera.position = Vec2(100.0f, 100.0f);
    for (auto& id : slots) {
        const auto slot = CreateRuntimeOffscreenTarget(app, size, size);
        TD030_CHECK(slot.IsOk());
        if (!slot) return;
        id = slot.Value();
        TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, id, camera).IsOk());
    }
    device->CompleteAllSubmissions();
    const auto submitted = device->Stats().submissionsSucceeded;
    const auto oldFrame = app.PresentFrameId();
    const auto rc = app.RenderFrame();
    if (fits) {
        TD030_CHECK(rc.IsOk() && QueryRuntimeFramePathTelemetry(app).offscreenTargetsRendered == 16u);
        for (uint32_t i = 0u; i < 3u; ++i) {
            device->CompleteAllSubmissions();
            camera.position.x += 1.0f;
            for (const auto id : slots) {
                TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, id, camera).IsOk());
            }
            TD030_CHECK(app.RenderFrame().IsOk());
            TD030_CHECK(QueryRuntimeFramePathTelemetry(app).offscreenTargetsRendered == 16u);
        }
    } else {
        TD030_CHECK(rc.Code() == ErrorCode::OutOfCapacity);
        TD030_CHECK(app.PresentFrameId() == oldFrame && device->Stats().submissionsSucceeded == submitted);
        TD030_CHECK(ClearRuntimeOffscreenTargetCamera(app, slots[15]).IsOk());
        TD030_CHECK(app.RenderFrame().IsOk());
        TD030_CHECK(QueryRuntimeFramePathTelemetry(app).offscreenTargetsRendered == 15u);
    }
    app.Shutdown();
    device->CompleteAllSubmissions();
    device->Poll();
    device->CollectGarbage();
    TD030_CHECK(device->Stats().liveResources == 0u);
}

enum class FailedClearRetry { None, Larger, SameSize, Saturated };

void RunInitialBudget(bool full, bool backend, FailedClearRetry retry = FailedClearRetry::None) noexcept {
    HeapAllocator heap;
    const auto alloc = heap.Context();
    DeviceDesc desc{};
    desc.backend = BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto result = NullDevice::Create(alloc, desc);
    TD030_CHECK(result.IsOk());
    if (!result) return;
    auto device = std::move(result.Value());
    SceneSpawnerScriptHost script{};
    Runtime2DApp app{};
    TD030_CHECK(InitApp(alloc, device.Get(), &script, app, "td030_initial_budget").IsOk());
    if (!app.IsInitialized()) return;
    const uint32_t side = full ? 4096u : 2048u;
    const auto a = CreateRuntimeOffscreenTarget(app, side, side);
    TD030_CHECK(a.IsOk());
    if (!a) return;
    const auto reject = [&](uint32_t width, uint32_t height, ErrorCode reason) {
        const auto before = device->Stats();
        const auto previous = QueryRuntimeOffscreenTargetStatus(app, a.Value());
        const auto frame = app.PresentFrameId();
        const auto denied = CreateRuntimeOffscreenTarget(app, width, height);
        const auto current = QueryRuntimeOffscreenTargetStatus(app, a.Value());
        const auto after = device->Stats();
        printf("ADMISSION %ux%u code=%u allocations=%llu submits=%llu\n", width, height,
               static_cast<unsigned>(denied.Code()),
               static_cast<unsigned long long>(after.texturesCreated - before.texturesCreated),
               static_cast<unsigned long long>(after.submissionsSucceeded - before.submissionsSucceeded));
        TD030_CHECK(denied.Code() == reason);
        TD030_CHECK(before.texturesCreated == after.texturesCreated);
        TD030_CHECK(before.submissionsSucceeded == after.submissionsSucceeded);
        TD030_CHECK(previous && current && previous.Value().contentVersion == current.Value().contentVersion);
        TD030_CHECK(frame == app.PresentFrameId());
    };
    reject(4097u, 1u, ErrorCode::InvalidArgument);
    reject(4096u, 4096u, ErrorCode::OutOfCapacity);
    if (backend) {
        // A failed physical creation must preserve the backend error and cancel
        // the candidate. The caller can retry on the same live device.
        TextureDesc td{};
        td.extent = {1u, 1u, 1u};
        td.format = Format::RGBA8Unorm;
        td.usage = TextureUsage::Sampled;
        TextureHandle reserved[DeviceBase::kDefaultResourceTableBudget]{};
        size_t used = 0u;
        while (used < DeviceBase::kDefaultResourceTableBudget) {
            const auto image = device->CreateTexture(td);
            if (!image) {
                TD030_CHECK(image.Code() == ErrorCode::OutOfCapacity);
                break;
            }
            reserved[used++] = image.Value();
        }
        reject(8u, 8u, ErrorCode::OutOfCapacity);
        while (used) TD030_CHECK(device->DestroyTexture(reserved[--used]).IsOk());
        TD030_CHECK(CreateRuntimeOffscreenTarget(app, 8u, 8u).IsOk());
    } else if (!full) {
        OffscreenCameraConfig camera{};
        camera.position = Vec2(100.0f, 100.0f);
        TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, a.Value(), camera).IsOk());
        TD030_CHECK(app.RenderFrame().IsOk());
        device->CompleteAllSubmissions();
        // A's original 16 MiB image is idle. Its allocation identity and texture
        // must transfer together, without allocating another copy for B.
        const auto count = device->Stats().texturesCreated;
        const auto b = CreateRuntimeOffscreenTarget(app, side, side);
        TD030_CHECK(b.IsOk() && device->Stats().texturesCreated == count);
        if (!b) return;
        TextureViewHandle borrowed{};
        TextureHandle borrowedParent{};
        for (uint32_t i = 0u; i < 2u; ++i) {
            camera.position.x += 1.0f;
            TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, b.Value(), camera).IsOk());
            const auto prior = device->AuditCount();
            TD030_CHECK(app.RenderFrame().IsOk());
            if (i == 0u) {
                for (size_t j = prior; j < device->AuditLog().Size(); ++j) {
                    const auto& event = device->AuditLog()[j];
                    if (event.op != NullAuditOp::ResourceCreated || event.kind != ResourceKind::Texture) continue;
                    const TextureHandle image(event.handle);
                    const auto imageDesc = device->GetTextureDesc(image);
                    if (!imageDesc || imageDesc.Value().extent.width != side) continue;
                    const auto view = device->CreateTextureView(image, {});
                    TD030_CHECK(view.IsOk());
                    if (view) {
                        borrowed = view.Value();
                        borrowedParent = image;
                    }
                    break;
                }
                TD030_CHECK(borrowed.IsValid());
            }
        }
        // Two published targets and B's in-flight previous frame leave less than
        // 32 MiB available. An unrelated creation must not force completion.
        const auto latest = app.Renderer()->LastSubmissionToken();
        TD030_CHECK(latest.IsValid() && !device->IsComplete(latest));
        reject(4096u, 2048u, ErrorCode::OutOfCapacity);
        TD030_CHECK(!device->IsComplete(latest));
        device->CompleteAllSubmissions();
        SubmissionToken pressure{};
        if (retry == FailedClearRetry::Saturated) {
            pressure = SaturateDeletionQueue(*device, alloc);
            if (!pressure.IsValid()) return;
        }
        const auto oldPending = device->TextureRetirements().pendingTextures;
        if (retry != FailedClearRetry::None) {
            // Reuse the idle 16 MiB image, then fail its initial clear. Even
            // after the pool cancels the candidate an external view pins it.
            const auto oldCount = device->Stats().texturesCreated;
            device->SimulateNextSubmitFailure(ErrorCode::IOError);
            TD030_CHECK(CreateRuntimeOffscreenTarget(app, side, side).Code() == ErrorCode::IOError);
            TD030_CHECK(device->Stats().texturesCreated == oldCount);
            TD030_CHECK(device->TextureRetirements().pendingTextures == oldPending + 1u);
            TD030_CHECK(device->GetTextureDesc(borrowedParent).IsOk());
            if (retry == FailedClearRetry::SameSize) reject(side, side, ErrorCode::OutOfCapacity);
            TD030_CHECK(device->GetTextureDesc(borrowedParent).IsOk());
        }
        // Even a completed frame can be pinned by an independent view. A
        // rejected eviction must not create a new image or retire twice.
        reject(4096u, 2048u, ErrorCode::OutOfCapacity);
        reject(4096u, 2048u, ErrorCode::OutOfCapacity);
        TD030_CHECK(device->TextureRetirements().pendingTextures == oldPending + 1u);
        if (retry == FailedClearRetry::Saturated) {
            TD030_CHECK(device->TextureRetirements().pendingViews == 1u);
            TD030_CHECK(device->DestroyTextureView(borrowed).Code() == ErrorCode::OutOfCapacity);
            TD030_CHECK(!device->IsComplete(pressure));
            device->CompleteSubmissionsUpTo(pressure.value);
            device->Poll();
            // A failed attachment invalidation must be retried even without rendering a new frame.
            reject(side, side, ErrorCode::OutOfCapacity);
        }
        TD030_CHECK(device->DestroyTextureView(borrowed).IsOk());
        device->Poll();
        device->CollectGarbage();
        TD030_CHECK(device->TextureRetirements().pendingTextures == oldPending);
        TD030_CHECK(device->GetTextureDesc(borrowedParent).IsErr());
        if (retry == FailedClearRetry::SameSize || retry == FailedClearRetry::Saturated) {
            // The failed transfer cannot become a cache hit when the allocator
            // issues the same size again. A new parent must be created once.
            const auto oldCount = device->Stats().texturesCreated;
            TD030_CHECK(CreateRuntimeOffscreenTarget(app, side, side).IsOk());
            TD030_CHECK(device->Stats().texturesCreated == oldCount + 1u);
            TD030_CHECK(device->GetTextureDesc(borrowedParent).IsErr());
        } else {
            const auto published = QueryRuntimeOffscreenTargetStatus(app, b.Value());
            // Reclaim idle storage, then fail the new clear. Existing owners stay live.
            device->SimulateNextSubmitFailure(ErrorCode::IOError);
            TD030_CHECK(CreateRuntimeOffscreenTarget(app, 4096u, 2048u).Code() == ErrorCode::IOError);
            const auto still = QueryRuntimeOffscreenTargetStatus(app, b.Value());
            TD030_CHECK(still && published && still.Value().contentVersion == published.Value().contentVersion);
            TD030_CHECK(CreateRuntimeOffscreenTarget(app, 4096u, 2048u).IsOk());
        }
        TD030_CHECK(app.RenderFrame().IsOk());
        TD030_CHECK(QueryRuntimeFramePathTelemetry(app).offscreenTargetsRendered == 0u);
    }
    app.Shutdown();
    device->CompleteAllSubmissions();
    device->Poll();
    device->CollectGarbage();
    TD030_CHECK(device->Stats().liveResources == 0u);
}

void RunBoundarySuite() noexcept {
    HeapAllocator heapAlloc;
    AllocatorContext alloc = heapAlloc.Context();

    DeviceDesc devDesc{};
    devDesc.backend = BackendType::Null;
    devDesc.uploadRingBytes = 4u * 1024u * 1024u;
    Result<Unique<NullDevice>> devRes = NullDevice::Create(alloc, devDesc);
    TD030_CHECK(devRes.IsOk() && static_cast<bool>(devRes.Value()));
    if (devRes.IsErr()) {
        return;
    }
    Unique<NullDevice> device = std::move(devRes.Value());

    SceneSpawnerScriptHost scriptHost{};
    Runtime2DApp app{};
    TD030_CHECK(InitApp(alloc, device.Get(), &scriptHost, app, "td030_boundary").IsOk());
    if (!app.IsInitialized()) {
        return;
    }

    // 1. Odd non-aligned 257x129 RT.
    Result<uint32_t> rtOddRes = CreateRuntimeOffscreenTarget(app, 257u, 129u);
    TD030_CHECK(rtOddRes.IsOk());
    const uint32_t rtOdd = rtOddRes.IsOk() ? rtOddRes.Value() : 1u;

    UiSlotMountDesc oddSlot{};
    oddSlot.viewKey = StringView("odd");
    oddSlot.targetSlot = rtOdd;
    oddSlot.worldSpaceSource = true;
    oddSlot.interactive = true;
    oddSlot.sourceWidth = 257.0f;
    oddSlot.sourceHeight = 129.0f;
    TD030_CHECK(MountRuntimeUiPresentationDocumentForWindow(app, 1u, StringView("odd_win"),
                                                            Span<const UiSlotMountDesc>(&oddSlot, 1u))
                    .IsOk());
    TD030_CHECK(app.PushUiWindow(StringView("odd_win"), StringView(kOddWinRml), UiLayerMode::Overlay).IsOk());

    OffscreenCameraConfig oddCam{};
    oddCam.position = Vec2(100.0f, 100.0f);
    oddCam.zoom = 1.0f;
    oddCam.hasViewportRect = true;
    oddCam.viewportRect = Rect2(Vec2(-16.0f, -8.0f), Vec2(140.0f, 90.0f)); // Clamped to [0,0,124,82]
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtOdd, oddCam).IsOk());
    TD030_CHECK(app.RenderFrame().IsOk());

    Result<OffscreenTargetRenderStatus> stOdd = QueryRuntimeOffscreenTargetStatus(app, rtOdd);
    TD030_CHECK(stOdd.IsOk() && stOdd.Value().width == 257u && stOdd.Value().height == 129u);
    TD030_CHECK(!stOdd.Value().clampedEmptyViewport);
    TD030_CHECK(stOdd.Value().extractedDrawCount >= 1u);
    const auto viewportCenter = HitTestRuntimeNovaViewLogical(app, Vec2(82.0f, 61.0f));
    TD030_CHECK(viewportCenter.IsOk() && viewportCenter.Value().hit && viewportCenter.Value().hasWorldPoint &&
                NearF(viewportCenter.Value().worldPoint.x, 100.0f) && NearF(viewportCenter.Value().worldPoint.y, 100.0f));
    const auto outside = HitTestRuntimeNovaViewLogical(app, Vec2(160.0f, 61.0f));
    TD030_CHECK(outside.IsOk() && outside.Value().hit && !outside.Value().hasWorldPoint);

    Array<uint8_t> oddRgba(alloc);
    TD030_CHECK(AllocZeroBytes(oddRgba, 257u * 129u * 4u));
    TD030_CHECK(ReadbackRuntimeOffscreenTargetRGBA8(app, rtOdd, oddRgba.AsSpan()).IsOk());

    // 2. 0-size and fully out-of-bounds viewport -> clampedEmptyViewport == true, 0 draws, valid clear, no crash!
    oddCam.viewportRect = Rect2(Vec2(900.0f, 900.0f), Vec2(64.0f, 64.0f));
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtOdd, oddCam).IsOk());
    device->CompleteAllSubmissions();
    TD030_CHECK(app.RenderFrame().IsOk());
    stOdd = QueryRuntimeOffscreenTargetStatus(app, rtOdd);
    TD030_CHECK(stOdd.IsOk() && stOdd.Value().clampedEmptyViewport && stOdd.Value().extractedDrawCount == 0u);

    oddCam.viewportRect = Rect2(Vec2(10.0f, 10.0f), Vec2(0.0f, 0.0f));
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtOdd, oddCam).IsOk());
    device->CompleteAllSubmissions();
    TD030_CHECK(app.RenderFrame().IsOk());
    stOdd = QueryRuntimeOffscreenTargetStatus(app, rtOdd);
    TD030_CHECK(stOdd.IsOk() && stOdd.Value().clampedEmptyViewport && stOdd.Value().extractedDrawCount == 0u);

    // 3. Max offscreen targets boundary: 1 already created + 15 more = 16 -> 17th MUST fail with OutOfCapacity!
    for (uint32_t i = 1u; i < 16u; ++i) {
        Result<uint32_t> extra = CreateRuntimeOffscreenTarget(app, 32u, 32u);
        TD030_CHECK(extra.IsOk());
        if (extra) {
            OffscreenCameraConfig active{};
            active.position = Vec2(100.0f, 100.0f);
            TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, extra.Value(), active).IsOk());
        }
    }
    Result<uint32_t> overCap = CreateRuntimeOffscreenTarget(app, 32u, 32u);
    TD030_CHECK(overCap.IsErr() && overCap.Code() == ErrorCode::OutOfCapacity);

    // All sixteen published images must fit alongside their new candidates.
    oddCam.hasViewportRect = false;
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtOdd, oddCam).IsOk());
    device->CompleteAllSubmissions();
    TD030_CHECK(app.RenderFrame().IsOk());
    TD030_CHECK(QueryRuntimeFramePathTelemetry(app).offscreenTargetsRendered == 16u);

    // 4. Resize invalidates old-size Path C captures -> Readback returns StaleLease!
    TD030_CHECK(RequestRuntimeWorldCapture(app).IsOk());
    TD030_CHECK(RequestRuntimeFullFrameCapture(app).IsOk());
    device->CompleteAllSubmissions();
    TD030_CHECK(app.RenderFrame().IsOk());
    TD030_CHECK(HasRuntimeCapturedWorldFrame(app) && HasRuntimeCapturedFullFrame(app));

    TD030_CHECK(app.Resize(480u, 270u, 1.0f).IsOk());
    TD030_CHECK(!HasRuntimeCapturedWorldFrame(app) && !HasRuntimeCapturedFullFrame(app));
    Array<uint8_t> staleBuf(alloc);
    TD030_CHECK(AllocZeroBytes(staleBuf, 640u * 384u * 4u));
    Result<void> rbWorldStale = ReadbackRuntimeWorldCaptureRGBA8(app, staleBuf.AsSpan());
    Result<void> rbFullStale = ReadbackRuntimeFullFrameCaptureRGBA8(app, staleBuf.AsSpan());
    TD030_CHECK(rbWorldStale.IsErr() && rbWorldStale.Code() == ErrorCode::StaleLease);
    TD030_CHECK(rbFullStale.IsErr() && rbFullStale.Code() == ErrorCode::StaleLease);

    staleBuf.Reset();
    oddRgba.Reset();
    app.Shutdown();
    device->CompleteAllSubmissions();
    device->Poll();
    device->CollectGarbage();
    TD030_CHECK(device->TextureRetirements().pendingTextures == 0u);
    TD030_CHECK(device->Stats().liveResources == 0u);
    device.Reset();
    TD030_CHECK(heapAlloc.ActiveCount() == 0u);
    TD030_CHECK(heapAlloc.ActiveBytes() == 0u);
}

// ----------------------------------------------------------------------------
// Dimension 5: Real Perf (Pass Counts, Submit Counts, Zero WaitIdle, CPU Render Cost)
// ----------------------------------------------------------------------------
void RunPerfSuite() noexcept {
    HeapAllocator heapAlloc;
    AllocatorContext alloc = heapAlloc.Context();

    DeviceDesc devDesc{};
    devDesc.backend = BackendType::Null;
    devDesc.uploadRingBytes = 8u * 1024u * 1024u;
    Result<Unique<NullDevice>> devRes = NullDevice::Create(alloc, devDesc);
    TD030_CHECK(devRes.IsOk() && static_cast<bool>(devRes.Value()));
    if (devRes.IsErr()) {
        return;
    }
    Unique<NullDevice> device = std::move(devRes.Value());

    SceneSpawnerScriptHost scriptHost{};
    Runtime2DApp app{};
    TD030_CHECK(InitApp(alloc, device.Get(), &scriptHost, app, "td030_perf").IsOk());
    if (!app.IsInitialized()) {
        return;
    }

    Result<uint32_t> rtA = CreateRuntimeOffscreenTarget(app, 128u, 128u);
    Result<uint32_t> rtB = CreateRuntimeOffscreenTarget(app, 128u, 128u);
    TD030_CHECK(rtA.IsOk() && rtB.IsOk());
    UiSlotMountDesc slotA = MakeSampleSlot("preview", rtA.Value(), 128.0f, 128.0f);
    UiSlotMountDesc slotB = MakeSampleSlot("preview", rtB.Value(), 128.0f, 128.0f);
    TD030_CHECK(MountRuntimeUiPresentationDocumentForWindow(app, 1u, StringView("char_win"),
                                                            Span<const UiSlotMountDesc>(&slotA, 1u))
                    .IsOk());
    TD030_CHECK(MountRuntimeUiPresentationDocumentForWindow(app, 2u, StringView("shop_win"),
                                                            Span<const UiSlotMountDesc>(&slotB, 1u))
                    .IsOk());
    TD030_CHECK(app.PushUiWindow(StringView("char_win"), StringView(kCharWinRml), UiLayerMode::Overlay).IsOk());
    TD030_CHECK(app.PushUiWindow(StringView("shop_win"), StringView(kShopWinRml), UiLayerMode::Overlay).IsOk());
    TD030_CHECK(SetRuntimeModalBackdropBlurEnabled(app, true).IsOk());
    TD030_CHECK(app.PushUiWindow(StringView("modal_dlg"), StringView(kModalDialogRml), UiLayerMode::Modal).IsOk());

    OffscreenCameraConfig camA{};
    OffscreenCameraConfig camB{};
    camB.position = Vec2(420.0f, 220.0f);

    // Warmup frame.
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtA.Value(), camA).IsOk());
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtB.Value(), camB).IsOk());
    device->CompleteAllSubmissions();
    TD030_CHECK(app.RenderFrame().IsOk());

    const uint32_t waitIdleStart = app.Renderer()->WaitIdleCallCount();
    uint64_t totalOffscreenNs = 0u;
    uint64_t totalEncodeNs = 0u;
    uint64_t totalPresentNs = 0u;
    uint32_t lastPhysPasses = 0u;
    uint32_t lastOffscreenPasses = 0u;
    uint32_t lastOffscreenSubmits = 0u;
    uint64_t blurResBytes = 0u;
    uint64_t blurPeakBytes = 0u;

    constexpr uint32_t kPerfFrames = 120u;
    for (uint32_t f = 0u; f < kPerfFrames; ++f) {
        device->CompleteAllSubmissions();
        camA.position.x = 100.0f + static_cast<float>(f % 64u);
        camB.position.y = 200.0f + static_cast<float>(f % 32u);
        TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtA.Value(), camA).IsOk());
        TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtB.Value(), camB).IsOk());
        TD030_CHECK(app.RenderFrame().IsOk());
        const FramePathTelemetry fpt = QueryRuntimeFramePathTelemetry(app);
        const RenderGraphTelemetry rgt = app.LastRenderGraphTelemetry();
        totalOffscreenNs += fpt.offscreenCpuRenderNs;
        totalEncodeNs += rgt.encodeDurationNs;
        totalPresentNs += rgt.presentDurationNs;
        lastPhysPasses = fpt.physicalPassCount;
        lastOffscreenPasses = fpt.offscreenPassCount;
        lastOffscreenSubmits = fpt.offscreenSubmitCount;
        blurResBytes = fpt.blurResidentBytes;
        blurPeakBytes = fpt.blurPeakBytes;
    }
    const uint32_t steadyWaitIdles = app.Renderer()->WaitIdleCallCount() - waitIdleStart;
    TD030_CHECK(steadyWaitIdles == 0u);
    TD030_CHECK(lastPhysPasses == 4u);
    TD030_CHECK(lastOffscreenPasses == 2u);
    TD030_CHECK(lastOffscreenSubmits == 2u);

    printf("PERF_NULL_DEVICE frames=%u physPasses=%u offscreenPasses=%u offscreenSubmits=%u steadyWaitIdle=%u "
           "blurResidentBytes=%" PRIu64 " blurPeakBytes=%" PRIu64
           " avgOffscreenNs=%" PRIu64 " avgEncodeNs=%" PRIu64 " avgPresentNs=%" PRIu64 "\n",
           kPerfFrames, lastPhysPasses, lastOffscreenPasses, lastOffscreenSubmits, steadyWaitIdles, blurResBytes,
           blurPeakBytes, totalOffscreenNs / kPerfFrames, totalEncodeNs / kPerfFrames, totalPresentNs / kPerfFrames);

    app.Shutdown();
    device->CompleteAllSubmissions();
    device->Poll();
    device->CollectGarbage();
    TD030_CHECK(device->TextureRetirements().pendingTextures == 0u);
    TD030_CHECK(device->Stats().liveResources == 0u);
    device.Reset();
    TD030_CHECK(heapAlloc.ActiveCount() == 0u);
    TD030_CHECK(heapAlloc.ActiveBytes() == 0u);
}

// ----------------------------------------------------------------------------
// CORE-50 Regression: DEFECT-CORE50-01 (0 B Steady-State Host Growth Across
// Repeated OnDeviceLost() + RebindDevice() Cycles) & CORE-48 G-01 Modal Guard
// ----------------------------------------------------------------------------
void RunCore50RebindMemoryAndModalRegression() noexcept {
    HeapAllocator heapAlloc;
    AllocatorContext alloc = heapAlloc.Context();

    DeviceDesc devDesc{};
    devDesc.backend = BackendType::Null;
    devDesc.uploadRingBytes = 4u * 1024u * 1024u;
    Result<Unique<NullDevice>> devRes = NullDevice::Create(alloc, devDesc);
    TD030_CHECK(devRes.IsOk() && static_cast<bool>(devRes.Value()));
    if (devRes.IsErr()) {
        return;
    }
    Unique<NullDevice> activeDev = std::move(devRes.Value());

    SceneSpawnerScriptHost scriptHost{};
    Runtime2DApp app{};
    TD030_CHECK(InitApp(alloc, activeDev.Get(), &scriptHost, app, "core50_rebind_slope").IsOk());
    if (!app.IsInitialized()) {
        return;
    }

    Result<uint32_t> rtARes = CreateRuntimeOffscreenTarget(app, 128u, 128u);
    Result<uint32_t> rtBRes = CreateRuntimeOffscreenTarget(app, 96u, 96u);
    TD030_CHECK(rtARes.IsOk() && rtBRes.IsOk());
    if (rtARes.IsErr() || rtBRes.IsErr()) {
        app.Shutdown();
        return;
    }
    const uint32_t rtA = rtARes.Value();
    const uint32_t rtB = rtBRes.Value();

    UiSlotMountDesc slotA = MakeSampleSlot("preview", rtA, 128.0f, 128.0f);
    UiSlotMountDesc slotB = MakeSampleSlot("preview", rtB, 96.0f, 96.0f);
    TD030_CHECK(MountRuntimeUiPresentationDocumentForWindow(app, 1u, StringView("char_win"),
                                                            Span<const UiSlotMountDesc>(&slotA, 1u))
                    .IsOk());
    TD030_CHECK(MountRuntimeUiPresentationDocumentForWindow(app, 2u, StringView("shop_win"),
                                                            Span<const UiSlotMountDesc>(&slotB, 1u))
                    .IsOk());
    TD030_CHECK(app.PushUiWindow(StringView("char_win"), StringView(kCharWinRml), UiLayerMode::Overlay).IsOk());
    TD030_CHECK(app.PushUiWindow(StringView("shop_win"), StringView(kShopWinRml), UiLayerMode::Overlay).IsOk());

    OffscreenCameraConfig camA{};
    camA.position = Vec2(100.0f, 100.0f);
    camA.kindMask = (1u << 1u) | (1u << 3u);
    OffscreenCameraConfig camB{};
    camB.position = Vec2(420.0f, 220.0f);
    camB.kindMask = (1u << 2u);
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtA, camA).IsOk());
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtB, camB).IsOk());
    TD030_CHECK(SetRuntimeModalBackdropBlurEnabled(app, true).IsOk());

    activeDev->CompleteAllSubmissions();
    TD030_CHECK(app.RenderFrame().IsOk());

    // CORE-48 G-01 verification: Modal window MUST block <nova-view> hit & click penetration.
    const Result<OffscreenSlotHitInfo> beforeModal = HitTestRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f));
    TD030_CHECK(beforeModal.IsOk() && beforeModal.Value().hit);
    TD030_CHECK(app.PushUiWindow(StringView("modal_dlg"), StringView(kModalDialogRml), UiLayerMode::Modal).IsOk());
    activeDev->CompleteAllSubmissions();
    TD030_CHECK(app.RenderFrame().IsOk());
    const Result<OffscreenSlotHitInfo> duringModalHit = HitTestRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f));
    const Result<OffscreenSlotHitInfo> duringModalClick = ClickRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f), 11u);
    TD030_CHECK(duringModalHit.IsErr() || !duringModalHit.Value().hit);
    TD030_CHECK(duringModalClick.IsErr() || !duringModalClick.Value().hit);
    TD030_CHECK(app.PopUiWindow().IsOk());
    activeDev->CompleteAllSubmissions();
    TD030_CHECK(app.RenderFrame().IsOk());
    const Result<OffscreenSlotHitInfo> afterModal = HitTestRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f));
    TD030_CHECK(afterModal.IsOk() && afterModal.Value().hit &&
                NearF(afterModal.Value().worldPoint.x, 100.0f) && NearF(afterModal.Value().worldPoint.y, 100.0f));

    // DEFECT-CORE50-01 verification: 24 full OnDeviceLost() + RebindDevice() cycles with fresh
    // device epochs MUST hold 0 B steady-state host growth (RenderPipeline::m_committedVersions cleared).
    uint64_t bytesAtC6 = 0u;
    uint64_t bytesAtC12 = 0u;
    uint64_t bytesAtC18 = 0u;
    uint64_t bytesAtC24 = 0u;
    uint64_t liveResAtC6 = 0u;
    uint64_t liveResAtC24 = 0u;
    for (uint32_t cycle = 1u; cycle <= 24u; ++cycle) {
        activeDev->CompleteAllSubmissions();
        app.OnDeviceLost();
        activeDev->Poll();
        activeDev->CollectGarbage();
        TD030_CHECK(activeDev->Stats().liveResources == 0u);
        TD030_CHECK(app.IsDeviceLost());

        Result<Unique<NullDevice>> nextRes = NullDevice::Create(alloc, devDesc);
        TD030_CHECK(nextRes.IsOk() && static_cast<bool>(nextRes.Value()));
        if (nextRes.IsErr()) {
            break;
        }
        Unique<NullDevice> nextDev = std::move(nextRes.Value());
        TD030_CHECK(nextDev->GetEpoch() != activeDev->GetEpoch());
        TD030_CHECK(app.RebindDevice(nextDev.Get()).IsOk());
        TD030_CHECK(!app.IsDeviceLost());
        activeDev = std::move(nextDev);

        camA.position = Vec2(100.0f + static_cast<float>(cycle % 4u), 100.0f);
        TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtA, camA).IsOk());
        activeDev->CompleteAllSubmissions();
        TD030_CHECK(app.RenderFrame().IsOk());
        activeDev->CompleteAllSubmissions();
        activeDev->Poll();
        activeDev->CollectGarbage();

        const Result<OffscreenSlotHitInfo> hit = ClickRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f), 100u + cycle);
        TD030_CHECK(hit.IsOk() && hit.Value().hit &&
                    NearF(hit.Value().worldPoint.x, camA.position.x) && NearF(hit.Value().worldPoint.y, 100.0f));

        if (cycle == 6u) {
            bytesAtC6 = heapAlloc.ActiveBytes();
            liveResAtC6 = activeDev->Stats().liveResources;
        } else if (cycle == 12u) {
            bytesAtC12 = heapAlloc.ActiveBytes();
        } else if (cycle == 18u) {
            bytesAtC18 = heapAlloc.ActiveBytes();
        } else if (cycle == 24u) {
            bytesAtC24 = heapAlloc.ActiveBytes();
            liveResAtC24 = activeDev->Stats().liveResources;
        }
    }

    TD030_CHECK(bytesAtC6 > 0u);
    TD030_CHECK(bytesAtC12 == bytesAtC6);
    TD030_CHECK(bytesAtC18 == bytesAtC12);
    TD030_CHECK(bytesAtC24 == bytesAtC18);
    TD030_CHECK(liveResAtC24 == liveResAtC6);
    printf("CORE50_REBIND_SLOPE cycles=24 c6=%" PRIu64 " c12=%" PRIu64 " c18=%" PRIu64 " c24=%" PRIu64
           " delta18=%" PRId64 " gpuLive=%" PRIu64 "->%" PRIu64 " modalBlocked=1\n",
           bytesAtC6, bytesAtC12, bytesAtC18, bytesAtC24,
           static_cast<int64_t>(bytesAtC24) - static_cast<int64_t>(bytesAtC6), liveResAtC6, liveResAtC24);

    app.Shutdown();
    activeDev->CompleteAllSubmissions();
    activeDev->Poll();
    activeDev->CollectGarbage();
    TD030_CHECK(activeDev->TextureRetirements().pendingTextures == 0u);
    TD030_CHECK(activeDev->Stats().liveResources == 0u);
    activeDev.Reset();
    TD030_CHECK(heapAlloc.ActiveCount() == 0u);
    TD030_CHECK(heapAlloc.ActiveBytes() == 0u);
    TD030_CHECK(heapAlloc.InvalidDeallocationCount() == 0u);
}

} // namespace

int main() {
    RunNormalFailureRecoverySuite();
    RunAttachmentRetirementSuite();
    RunFreshClearRetry(256u, FreshClearExit::Retry);
    RunFreshClearRetry(255u, FreshClearExit::SwitchWorld);
    RunFreshClearRetry(256u, FreshClearExit::LoseDevice);
    RunFreshClearRetry(256u, FreshClearExit::Shutdown);
    RunFreshClearRetry(254u, FreshClearExit::Retry);
    RunFreshClearRetry(256u, FreshClearExit::Camera);
    RunBudgetEdge(724u, true);
    RunBudgetEdge(725u, false);
    RunInitialBudget(true, false);
    RunInitialBudget(false, false);
    RunInitialBudget(false, true);
    RunInitialBudget(false, false, FailedClearRetry::Larger);
    RunInitialBudget(false, false, FailedClearRetry::SameSize);
    RunInitialBudget(false, false, FailedClearRetry::Saturated);
    RunBoundarySuite();
    RunPerfSuite();
    RunCore50RebindMemoryAndModalRegression();

    if (g_failures == 0) {
        printf("PASS nova_td030_offscreen_blur_tests (5/5 dimensions + CORE-50 rebind/modal verified, 0 failures)\n");
        return 0;
    }
    printf("FAIL nova_td030_offscreen_blur_tests (%d failures)\n", g_failures);
    return 1;
}
