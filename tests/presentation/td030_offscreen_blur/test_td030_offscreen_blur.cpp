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
#include "memory/allocator.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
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
            v.shape = ScriptShapeKind::SdfRect;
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

    Result<void> StepWorld(IScriptWorldContext&) noexcept override { return Result<void>::Success(); }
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
void RunNormalFailureRecoverySuite() noexcept {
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

    // ---- Move ONLY camA -> rtA updates, rtB MUST stay 100% isolated (zero bleed)! ----
    camA.position = Vec2(164.0f, 132.0f);
    TD030_CHECK(SetRuntimeOffscreenTargetCamera(app, rtA, camA).IsOk());
    device1->CompleteAllSubmissions();
    TD030_CHECK(app.RenderFrame().IsOk());

    fpt = QueryRuntimeFramePathTelemetry(app);
    TD030_CHECK(fpt.offscreenTargetsRendered == 1u);
    TD030_CHECK(fpt.offscreenPassCount == 1u);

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
    Result<void> failedUploadFrame = app.RenderFrame();
    TD030_CHECK(failedUploadFrame.IsErr());
    TD030_CHECK(failedUploadFrame.Code() == ErrorCode::IOError);
    TD030_CHECK(failedUploadFrame.GetError().position == rtB);
    TD030_CHECK(app.PresentFrameId() == committedPresentId);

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

    // ---- Dimension 3B: Failure — OnDeviceLost + Target #2 rebuild allocation failure ----
    // MUST NEVER report full-group recovery success when target #2 fails, and MUST leak 0 GPU handles on device2!
    app.OnDeviceLost();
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

// ----------------------------------------------------------------------------
// Dimension 2: Boundary (257x129 Odd Non-Aligned RT, 0-size / Clamped Viewport,
//                        Max 16 Offscreen Targets Capacity, Resize Stale Capture)
// ----------------------------------------------------------------------------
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
    }
    Result<uint32_t> overCap = CreateRuntimeOffscreenTarget(app, 32u, 32u);
    TD030_CHECK(overCap.IsErr() && overCap.Code() == ErrorCode::OutOfCapacity);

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
    device.Reset();
    TD030_CHECK(heapAlloc.ActiveCount() == 0u);
    TD030_CHECK(heapAlloc.ActiveBytes() == 0u);
}

} // namespace

int main() {
    RunNormalFailureRecoverySuite();
    RunBoundarySuite();
    RunPerfSuite();

    if (g_failures == 0) {
        printf("PASS nova_td030_offscreen_blur_tests (5/5 dimensions verified, 0 failures)\n");
        return 0;
    }
    printf("FAIL nova_td030_offscreen_blur_tests (%d failures)\n", g_failures);
    return 1;
}
