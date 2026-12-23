#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>

#include "camera2d.hpp"
#include "memory/allocator.hpp"
#include "memory/ownership.hpp"
#include "sequence/array.hpp"
#include "targets.hpp"

namespace {

using namespace nova;
using namespace nova::camera;
using namespace nova::presentation::targets;

struct TestContext {
    HeapAllocator heap{};
    uint64_t cases = 0;
    uint64_t failedCases = 0;
    uint64_t checks = 0;
    uint64_t failures = 0;
    const char* currentCase = "";
    uint64_t caseChecks = 0;
    uint64_t caseFailures = 0;

    void BeginCase(const char* name) noexcept {
        currentCase = name;
        caseChecks = 0;
        caseFailures = 0;
    }

    void Check(bool condition, const char* expression, int line) noexcept {
        ++checks;
        ++caseChecks;
        if (!condition) {
            ++failures;
            ++caseFailures;
            std::printf("FAIL %s: %s (line %d)\n", currentCase, expression, line);
        }
    }

    void EndCase() noexcept {
        ++cases;
        if (caseFailures != 0) {
            ++failedCases;
        }
        std::printf("%s %s (%llu checks)\n", caseFailures == 0 ? "PASS" : "FAIL", currentCase,
                    static_cast<unsigned long long>(caseChecks));
    }
};

#define P13_CHECK(ctx, ...) (ctx).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)

void RunCase(TestContext& ctx, const char* name, void (*fn)(TestContext&)) {
    ctx.BeginCase(name);
    fn(ctx);
    P13_CHECK(ctx, ctx.heap.ActiveCount() == 0u);
    ctx.EndCase();
}

[[nodiscard]] bool ApproxF(float a, float b, float eps = 1e-4f) noexcept { return AbsFloat(a - b) <= eps; }

[[nodiscard]] bool AllocBytes(Array<uint8_t>& arr, size_t count, uint8_t fill = 0u) noexcept {
    arr.Clear();
    if (!arr.Reserve(count)) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (!arr.TryPushBack(fill)) {
            return false;
        }
    }
    return true;
}

// ---- V10-01: Explicit viewport declarations & multi-camera selection --------

void TestV10ExplicitDeclarationsAndPrioritySelection(TestContext& ctx) {
    auto director = MakeUnique<Camera2DDirector>(ctx.heap.Context());
    P13_CHECK(ctx, static_cast<bool>(director));

    // Reject missing/unspecified outputKind and wrong schemaVersion (no silent fullscreen fallback).
    ViewportOutputDecl bad{};
    bad.viewportId = 1u;
    P13_CHECK(ctx, director->RegisterViewport(bad).Code() == ErrorCode::VersionMismatch);

    bad.schemaVersion = ViewportOutputDecl::kCurrentSchemaVersion;
    P13_CHECK(ctx, director->RegisterViewport(bad).Code() == ErrorCode::InvalidArgument);

    bad.outputKind = ViewportOutputKind::RenderTexture;
    P13_CHECK(ctx, director->RegisterViewport(bad).Code() == ErrorCode::InvalidArgument); // invalid renderTarget ref

    // Register valid Surface viewport 1.
    ViewportOutputDecl vpDecl{};
    vpDecl.schemaVersion = ViewportOutputDecl::kCurrentSchemaVersion;
    vpDecl.viewportId = 1u;
    vpDecl.enabled = true;
    vpDecl.visibleLayerMask = 0x1u;
    vpDecl.outputKind = ViewportOutputKind::Surface;
    vpDecl.normalizedViewport = NormalizedViewport{0.0f, 0.0f, 1.0f, 1.0f};
    vpDecl.adapterConfig.designWidth = 320.0f;
    vpDecl.adapterConfig.designHeight = 180.0f;
    vpDecl.adapterConfig.scaleMode = ScaleMode::Letterbox;
    vpDecl.adapterConfig.safePolicy = SafeAreaPolicy::Ignore;
    P13_CHECK(ctx, director->RegisterViewport(vpDecl).IsOk());

    SurfaceMetrics sm{};
    sm.logicalWidth = 640u;
    sm.logicalHeight = 360u;
    sm.rawDpr = 1.0f;
    P13_CHECK(ctx, director->CommitSurfaceMetrics(1u, sm).IsOk());

    // Priority DESC, stable cameraId ASC tie-break.
    VirtualCamera2DDesc cam10{};
    cam10.cameraId = 10u;
    cam10.priority = 5;
    cam10.initialState.position = Vec2(10.0f, 0.0f);

    VirtualCamera2DDesc cam5{};
    cam5.cameraId = 5u;
    cam5.priority = 5; // Same priority as cam10 -> smaller ID 5 wins!
    cam5.initialState.position = Vec2(5.0f, 0.0f);

    VirtualCamera2DDesc cam20{};
    cam20.cameraId = 20u;
    cam20.priority = 10; // Higher priority -> wins!
    cam20.initialState.position = Vec2(20.0f, 0.0f);

    P13_CHECK(ctx, director->AddVirtualCamera(1u, cam10).IsOk());
    P13_CHECK(ctx, director->AddVirtualCamera(1u, cam10).Code() == ErrorCode::DuplicateKey);
    P13_CHECK(ctx, director->GetSnapshot(1u).Value().activeCameraId == 10u);

    P13_CHECK(ctx, director->AddVirtualCamera(1u, cam5).IsOk());
    P13_CHECK(ctx, director->GetSnapshot(1u).Value().activeCameraId == 5u);

    P13_CHECK(ctx, director->AddVirtualCamera(1u, cam20).IsOk());
    P13_CHECK(ctx, director->GetSnapshot(1u).Value().activeCameraId == 20u);

    // Disable cam20 -> falls back to cam5.
    P13_CHECK(ctx, director->SetVirtualCameraEnabled(1u, 20u, false).IsOk());
    P13_CHECK(ctx, director->GetSnapshot(1u).Value().activeCameraId == 5u);

    // Disable entire viewport -> revokes current-frame valid snapshot.
    P13_CHECK(ctx, director->SetViewportEnabled(1u, false).IsOk());
    const Result<DirectorViewportSnapshot> disabledSnap = director->GetSnapshot(1u);
    P13_CHECK(ctx, disabledSnap.IsOk() && !disabledSnap.Value().viewportEnabled && !disabledSnap.Value().camera.valid);
}

// ---- V10-02: Dual-matrix projection, DPR, orientation & RmlUi hit-test ------

void TestV10DualMatrixDprOrientationAndRmlUiHit(TestContext& ctx) {
    // Exact numerical vector from docs/architecture/presentation/camera-target.md §2.4
    // and tests/presentation/contracts/specs/coordinates_and_colorspace.json:
    // Design 320x180, logical viewport rect [40, 680) x [20, 380) (scaleFactor=2),
    // framebuffer/logical ratio = 1.5, rot=0, zoom=2, world=(110,55),
    // fixedCenter=(100,50), visualCenter=(102,50).
    // Surface 720x400 with normalized viewport [40/720, 20/400, 640/720, 360/400].
    auto director = MakeUnique<Camera2DDirector>(ctx.heap.Context());
    P13_CHECK(ctx, static_cast<bool>(director));

    ViewportOutputDecl vp{};
    vp.schemaVersion = ViewportOutputDecl::kCurrentSchemaVersion;
    vp.viewportId = 1u;
    vp.outputKind = ViewportOutputKind::Surface;
    vp.normalizedViewport = NormalizedViewport{40.0f / 720.0f, 20.0f / 400.0f, 640.0f / 720.0f, 360.0f / 400.0f};
    vp.adapterConfig.designWidth = 320.0f;
    vp.adapterConfig.designHeight = 180.0f;
    vp.adapterConfig.scaleMode = ScaleMode::Letterbox;
    vp.adapterConfig.safePolicy = SafeAreaPolicy::Ignore;
    vp.adapterConfig.maxDpr = 3.0f;
    P13_CHECK(ctx, director->RegisterViewport(vp).IsOk());

    SurfaceMetrics sm{};
    sm.logicalWidth = 720u;
    sm.logicalHeight = 400u;
    sm.physicalWidth = 1080u; // ratio 1.5
    sm.physicalHeight = 600u; // ratio 1.5
    sm.rawDpr = 1.5f;
    P13_CHECK(ctx, director->CommitSurfaceMetrics(1u, sm).IsOk());

    VirtualCamera2DDesc cam{};
    cam.cameraId = 1u;
    cam.initialState.position = Vec2(104.0f, 50.0f);
    cam.initialState.zoom = 2.0f;
    P13_CHECK(ctx, director->AddVirtualCamera(1u, cam).IsOk());

    // Set previous = (104, 50), current = (100, 50); visual alpha = 0.5 -> visualCenter = (102, 50), fixedCenter = (100, 50)!
    Camera2DState nextState = cam.initialState;
    nextState.position = Vec2(100.0f, 50.0f);
    P13_CHECK(ctx, director->SetVirtualCameraState(1u, 1u, nextState).IsOk());
    P13_CHECK(ctx, director->EvaluateVisual(1u, 1u, 0.5f, 0.0f).IsOk());

    const SnapshotToken tok = director->GetSnapshotToken(1u).Value();
    const Vec2 worldPt(110.0f, 55.0f);

    const Result<ProjectedPoint2D> fixedProj = director->WorldToScreen(tok, worldPt, CameraSample::FixedTick);
    const Result<ProjectedPoint2D> visualProj = director->WorldToScreen(tok, worldPt, CameraSample::InterpolatedVisual);
    P13_CHECK(ctx, fixedProj.IsOk() && fixedProj.Value().insideViewport);
    P13_CHECK(ctx, visualProj.IsOk() && visualProj.Value().insideViewport);

    // Fixed: canvas (180, 100), screen (400, 220), fb (600, 330).
    P13_CHECK(ctx, fixedProj.Value().designCanvasPos.ApproxEquals(Vec2(180.0f, 100.0f), 1e-3f));
    P13_CHECK(ctx, fixedProj.Value().screenLogicalPos.ApproxEquals(Vec2(400.0f, 220.0f), 1e-3f));
    const Result<Vec2> fixedFb = director->HostToFramebuffer(tok, fixedProj.Value().screenLogicalPos);
    P13_CHECK(ctx, fixedFb.IsOk() && fixedFb.Value().ApproxEquals(Vec2(600.0f, 330.0f), 1e-3f));

    // Visual: canvas (176, 100), screen (392, 220), fb (588, 330).
    P13_CHECK(ctx, visualProj.Value().designCanvasPos.ApproxEquals(Vec2(176.0f, 100.0f), 1e-3f));
    P13_CHECK(ctx, visualProj.Value().screenLogicalPos.ApproxEquals(Vec2(392.0f, 220.0f), 1e-3f));
    const Result<Vec2> visualFb = director->HostToFramebuffer(tok, visualProj.Value().screenLogicalPos);
    P13_CHECK(ctx, visualFb.IsOk() && visualFb.Value().ApproxEquals(Vec2(588.0f, 330.0f), 1e-3f));

    // Inverse check: (392, 220) -> visual gives (110, 55), fixed gives (108, 55).
    const Result<Vec2> invVisual = director->ScreenToWorld(tok, Vec2(392.0f, 220.0f), CameraSample::InterpolatedVisual);
    const Result<Vec2> invFixed = director->ScreenToWorld(tok, Vec2(392.0f, 220.0f), CameraSample::FixedTick);
    P13_CHECK(ctx, invVisual.IsOk() && invVisual.Value().ApproxEquals(Vec2(110.0f, 55.0f), 1e-3f));
    P13_CHECK(ctx, invFixed.IsOk() && invFixed.Value().ApproxEquals(Vec2(108.0f, 55.0f), 1e-3f));

    // Half-open right boundary x=680 MUST be rejected as out-of-viewport!
    P13_CHECK(ctx, director->ScreenToWorld(tok, Vec2(680.0f, 220.0f), CameraSample::InterpolatedVisual).IsErr());
    // Left padding x=10 MUST be rejected!
    P13_CHECK(ctx, director->ScreenToWorld(tok, Vec2(10.0f, 220.0f), CameraSample::InterpolatedVisual).IsErr());

    // Forward projection of an out-of-viewport world point still returns coordinates with insideViewport == false.
    const Result<ProjectedPoint2D> outProj =
        director->WorldToScreen(tok, Vec2(1000.0f, 55.0f), CameraSample::InterpolatedVisual);
    P13_CHECK(ctx, outProj.IsOk() && !outProj.Value().insideViewport && outProj.Value().screenLogicalPos.x > 680.0f);

    // DPR change invalidates old token (VersionMismatch), new token hits exact same world point!
    SurfaceMetrics smDpr2 = sm;
    smDpr2.rawDpr = 2.25f;
    smDpr2.physicalWidth = 1620u;
    smDpr2.physicalHeight = 900u;
    P13_CHECK(ctx, director->CommitSurfaceMetrics(1u, smDpr2).IsOk());
    P13_CHECK(ctx, director->ScreenToWorld(tok, Vec2(392.0f, 220.0f), CameraSample::InterpolatedVisual).Code() ==
                       ErrorCode::VersionMismatch);
    const SnapshotToken tokDpr2 = director->GetSnapshotToken(1u).Value();
    const Result<Vec2> invAfterDpr =
        director->ScreenToWorld(tokDpr2, Vec2(392.0f, 220.0f), CameraSample::InterpolatedVisual);
    P13_CHECK(ctx, invAfterDpr.IsOk() && invAfterDpr.Value().ApproxEquals(Vec2(110.0f, 55.0f), 1e-3f));

    // Orientation switch (Landscape 720x400 -> Portrait 400x720) round-trip check.
    SurfaceMetrics smPortrait{};
    smPortrait.logicalWidth = 400u;
    smPortrait.logicalHeight = 720u;
    smPortrait.rawDpr = 2.0f;
    P13_CHECK(ctx, director->CommitSurfaceMetrics(1u, smPortrait).IsOk());
    const SnapshotToken tokPort = director->GetSnapshotToken(1u).Value();
    const Result<ProjectedPoint2D> portFwd = director->WorldToScreen(tokPort, worldPt, CameraSample::InterpolatedVisual);
    P13_CHECK(ctx, portFwd.IsOk() && portFwd.Value().insideViewport);
    const Result<Vec2> portInv =
        director->ScreenToWorld(tokPort, portFwd.Value().screenLogicalPos, CameraSample::InterpolatedVisual);
    P13_CHECK(ctx, portInv.IsOk() && portInv.Value().ApproxEquals(worldPt, 1e-3f));

    // Rotated camera with worldBounds smaller than visible view -> auto-centers with zero jitter.
    Camera2DState smallWorldState{};
    smallWorldState.position = Vec2(999.0f, -999.0f);
    smallWorldState.rotation = 0.78539816f; // 45 deg
    smallWorldState.zoom = 1.0f;
    smallWorldState.clampToBounds = true;
    smallWorldState.worldBounds = Rect2(Vec2(10.0f, 20.0f), Vec2(100.0f, 60.0f)); // center (60, 50)
    const Vec2 clampedCenter = ClampCameraPositionToBounds(smallWorldState.position, smallWorldState.rotation,
                                                           smallWorldState.zoom, Vec2(320.0f, 180.0f),
                                                           smallWorldState.worldBounds);
    P13_CHECK(ctx, clampedCenter.ApproxEquals(Vec2(60.0f, 50.0f), 1e-4f));

    // RenderTexture viewport projects full texture extent [0, 512) x [0, 512) with zero screen offset or DPR.
    Camera2DState rtCamState{};
    rtCamState.position = Vec2(0.0f, 0.0f);
    rtCamState.zoom = 1.0f;
    const Result<ViewProj2D> rtVp = BuildRenderTextureViewProj2D(Extent2U{512u, 512u}, rtCamState, false);
    P13_CHECK(ctx, rtVp.IsOk());

    // RmlUi hit-test vector #1 (camera-target.md §2.4): 320x180 aspect-fit in 400x300 box (content H=225, top pad=37.5).
    const Result<ViewProj2D> rtVp320 = BuildRenderTextureViewProj2D(Extent2U{320u, 180u}, rtCamState, false);
    P13_CHECK(ctx, rtVp320.IsOk());
    EmbeddedTextureHitBox fitBox{};
    fitBox.contentBoxLogical = Rect2(Vec2(0.0f, 0.0f), Vec2(400.0f, 300.0f));
    fitBox.sourceTextureSize = Extent2U{320u, 180u};
    fitBox.preserveAspectFit = true;
    const Result<EmbeddedTextureHitResult> fitCenter =
        TransformEmbeddedTextureHitToWorld(fitBox, rtVp320.Value(), Vec2(200.0f, 150.0f));
    P13_CHECK(ctx, fitCenter.IsOk() && fitCenter.Value().hit &&
                       fitCenter.Value().sourceTexturePixelPos.ApproxEquals(Vec2(160.0f, 90.0f), 1e-3f));
    const Result<EmbeddedTextureHitResult> fitPad =
        TransformEmbeddedTextureHitToWorld(fitBox, rtVp320.Value(), Vec2(200.0f, 30.0f));
    P13_CHECK(ctx, fitPad.IsOk() && !fitPad.Value().hit);

    // Decorative box rejects hit.
    fitBox.decorativeOnly = true;
    const Result<EmbeddedTextureHitResult> decHit =
        TransformEmbeddedTextureHitToWorld(fitBox, rtVp320.Value(), Vec2(200.0f, 150.0f));
    P13_CHECK(ctx, decHit.IsOk() && !decHit.Value().hit);

    // RmlUi hit-test vector #2 (frame-walkthrough.md §4): 512x512 in (40, 60, 128, 128),
    // logical click (72, 156) and DPR=2 physical pointer (144, 312) -> UV (0.25, 0.75) -> pixel (128, 384).
    EmbeddedTextureHitBox previewBox{};
    previewBox.contentBoxLogical = Rect2(Vec2(40.0f, 60.0f), Vec2(128.0f, 128.0f));
    previewBox.sourceTextureSize = Extent2U{512u, 512u};
    previewBox.expectedTargetContentVersion = 7u;
    const Result<EmbeddedTextureHitResult> prevLogical =
        TransformEmbeddedTextureHitToWorld(previewBox, rtVp.Value(), Vec2(72.0f, 156.0f), 1.0f, false, 7u, 0u);
    P13_CHECK(ctx, prevLogical.IsOk() && prevLogical.Value().hit &&
                       prevLogical.Value().normalizedUv.ApproxEquals(Vec2(0.25f, 0.75f), 1e-4f) &&
                       prevLogical.Value().sourceTexturePixelPos.ApproxEquals(Vec2(128.0f, 384.0f), 1e-3f));
    const Result<EmbeddedTextureHitResult> prevDpr2 =
        TransformEmbeddedTextureHitToWorld(previewBox, rtVp.Value(), Vec2(144.0f, 312.0f), 2.0f, true, 7u, 0u);
    P13_CHECK(ctx, prevDpr2.IsOk() && prevDpr2.Value().hit &&
                       prevDpr2.Value().sourceTexturePixelPos.ApproxEquals(Vec2(128.0f, 384.0f), 1e-3f));
    // Right boundary x=168 rejected!
    const Result<EmbeddedTextureHitResult> prevRightEdge =
        TransformEmbeddedTextureHitToWorld(previewBox, rtVp.Value(), Vec2(168.0f, 156.0f), 1.0f, false, 7u, 0u);
    P13_CHECK(ctx, prevRightEdge.IsOk() && !prevRightEdge.Value().hit);
    // Stale target content version rejected with VersionMismatch!
    P13_CHECK(ctx, TransformEmbeddedTextureHitToWorld(previewBox, rtVp.Value(), Vec2(72.0f, 156.0f), 1.0f, false, 8u, 0u)
                       .Code() == ErrorCode::VersionMismatch);
}

// ---- V10-03: Follow damping/teleport, TargetGroup, interruptible blend, shake ----

void TestV10FollowTargetGroupBlendShakeAndRedrawDedup(TestContext& ctx) {
    // 1. Exact follow damping numerical example (camera-target.md §2.2):
    // center=0, target=100, vel=40, lookahead=0.25s, maxLookahead=5, immediate lookahead,
    // deadzone=10, softness=0, dt=0.1, tau=0.2 -> 95 * (1 - exp(-0.5)) ≈ 37.379587.
    Camera2DController ctrl{};
    Follow2DConfig fcfg{};
    fcfg.dampingTauSeconds = 0.2f;
    fcfg.deadzoneHalfSize = Vec2(10.0f, 0.0f);
    fcfg.deadzoneSoftness = 0.0f;
    fcfg.lookaheadTime = 0.25f;
    fcfg.maxLookaheadDistance = 5.0f;
    fcfg.lookaheadTauSeconds = 0.0f;
    P13_CHECK(ctx, ctrl.SetFollowConfig(fcfg).IsOk());
    P13_CHECK(ctx, ctrl.Teleport(Vec2(0.0f, 0.0f)).IsOk());
    P13_CHECK(ctx, ctrl.SetTarget(Vec2(100.0f, 0.0f), Vec2(40.0f, 0.0f)).IsOk());

    const Result<Vec2> step1 = ctrl.StepFollow(0.1f);
    const float expectedX = 95.0f * (1.0f - std::exp(-0.5f)); // ~37.379587
    P13_CHECK(ctx, step1.IsOk() && ApproxF(step1.Value().x, expectedX, 1e-4f));

    // Pause dt=0 holds exact value.
    const Result<Vec2> paused = ctrl.StepFollow(0.0f);
    P13_CHECK(ctx, paused.IsOk() && paused.Value().x == step1.Value().x);

    // Teleport(800) snaps immediately to 800 and clears lookahead.
    P13_CHECK(ctx, ctrl.Teleport(Vec2(800.0f, 0.0f)).IsOk());
    P13_CHECK(ctx, ApproxF(ctrl.FollowPosition().x, 800.0f, 1e-6f));
    P13_CHECK(ctx, ctrl.LookaheadOffset().ApproxEquals(Vec2(0.0f, 0.0f), 1e-6f));

    // 2. Exact TargetGroup framing example (camera-target.md §2.2):
    // x=0 (weight 3), x=100 (weight 1), radius=5, padding=10, width=360 -> center=25, hx=90, zoom=2.0.
    TargetGroupMember members[3]{};
    members[0] = TargetGroupMember{1u, Vec2(0.0f, 0.0f), Vec2(0.0f, 0.0f), 5.0f, 3.0f, true};
    members[1] = TargetGroupMember{2u, Vec2(100.0f, 0.0f), Vec2(0.0f, 0.0f), 5.0f, 1.0f, true};
    members[2] = TargetGroupMember{3u, Vec2(999.0f, 0.0f), Vec2(0.0f, 0.0f), 5.0f, 1.0f, false}; // disabled -> excluded
    TargetGroupConfig tgCfg{};
    tgCfg.paddingX = 10.0f;
    tgCfg.paddingY = 0.0f;
    tgCfg.minZoom = 0.5f;
    tgCfg.maxZoom = 4.0f;
    tgCfg.defaultZoom = 1.0f;
    const Result<TargetGroupFrameResult> tgRes =
        SolveTargetGroupFraming(Span<const TargetGroupMember>(members, 3u), tgCfg, Vec2(360.0f, 180.0f), 0.0f,
                                Vec2(0.0f, 0.0f), 1.0f);
    P13_CHECK(ctx, tgRes.IsOk());
    P13_CHECK(ctx, tgRes.Value().activeMemberCount == 2u);
    P13_CHECK(ctx, ApproxF(tgRes.Value().center.x, 25.0f, 1e-4f));
    P13_CHECK(ctx, ApproxF(tgRes.Value().halfExtents.x, 90.0f, 1e-4f));
    P13_CHECK(ctx, ApproxF(tgRes.Value().zoom, 2.0f, 1e-4f));
    P13_CHECK(ctx, tgRes.Value().diagnostic.excludedCount == 1u &&
                       tgRes.Value().diagnostic.excludedMemberIds[0] == 3u);

    // MinZoom clip reporting when members are far apart.
    members[1].worldPosition = Vec2(2000.0f, 0.0f);
    const Result<TargetGroupFrameResult> tgClipped =
        SolveTargetGroupFraming(Span<const TargetGroupMember>(members, 2u), tgCfg, Vec2(360.0f, 180.0f), 0.0f,
                                Vec2(0.0f, 0.0f), 1.0f);
    P13_CHECK(ctx, tgClipped.IsOk() && ApproxF(tgClipped.Value().zoom, 0.5f, 1e-4f) &&
                       tgClipped.Value().diagnostic.clipped &&
                       tgClipped.Value().diagnostic.reason == FramingClipReason::MinZoomReached &&
                       tgClipped.Value().diagnostic.outOfFrameCount > 0u);

    // 3. Interruptible camera blend (camera-target.md §2.3):
    // A=0, B=100, linear 1.0s; at t=0.4s switch to C=10 -> second blend starts at 40, halfway is 25!
    // Also check shortest-arc angle 170 deg -> -170 deg midpoint near 180 deg!
    auto director = MakeUnique<Camera2DDirector>(ctx.heap.Context());
    ViewportOutputDecl vp{};
    vp.schemaVersion = ViewportOutputDecl::kCurrentSchemaVersion;
    vp.viewportId = 1u;
    vp.outputKind = ViewportOutputKind::RenderTexture;
    vp.renderTarget = ViewportTargetRef{1u, 1u, 1u, 320u, 180u};
    P13_CHECK(ctx, director->RegisterViewport(vp).IsOk());

    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    VirtualCamera2DDesc camA{};
    camA.cameraId = 1u;
    camA.priority = 1;
    camA.initialState.position = Vec2(0.0f, 0.0f);
    camA.initialState.rotation = 170.0f * kDegToRad;

    VirtualCamera2DDesc camB{};
    camB.cameraId = 2u;
    camB.priority = 2;
    camB.initialState.position = Vec2(100.0f, 0.0f);
    camB.initialState.rotation = -170.0f * kDegToRad;

    VirtualCamera2DDesc camC{};
    camC.cameraId = 3u;
    camC.priority = 3;
    camC.initialState.position = Vec2(10.0f, 0.0f);
    camC.initialState.rotation = 0.0f;

    P13_CHECK(ctx, director->AddVirtualCamera(1u, camA).IsOk());
    P13_CHECK(ctx, director->EvaluateVisual(1u, 1u, 1.0f, 0.0f).IsOk());

    // Start 1.0s linear blend A -> B.
    P13_CHECK(ctx, director->AddVirtualCamera(1u, camB, CameraBlendConfig{1.0f, CameraEaseCurve::Linear}).IsOk());
    P13_CHECK(ctx, director->EvaluateVisual(1u, 2u, 1.0f, 0.4f).IsOk());
    const DirectorViewportSnapshot at04 = director->GetSnapshot(1u).Value();
    P13_CHECK(ctx, ApproxF(at04.camera.visualState.position.x, 40.0f, 1e-3f));
    // Shortest-arc angle at t=0.4 from 170 -> -170 (+20 deg arc): 170 + 8 = 178 deg!
    P13_CHECK(ctx, ApproxF(at04.camera.visualState.rotation, 178.0f * kDegToRad, 1e-3f));

    // Interrupt at 0.4s to C=10 over 1.0s linear, AND destroy camA & camB immediately to prove frozen source works!
    P13_CHECK(ctx, director->AddVirtualCamera(1u, camC, CameraBlendConfig{1.0f, CameraEaseCurve::Linear}).IsOk());
    P13_CHECK(ctx, director->RemoveVirtualCamera(1u, 1u).IsOk());
    P13_CHECK(ctx, director->RemoveVirtualCamera(1u, 2u).IsOk());

    // Start of second blend = 40.0; halfway (dt=0.5s) = 25.0!
    P13_CHECK(ctx, director->EvaluateVisual(1u, 3u, 1.0f, 0.0f).IsOk());
    P13_CHECK(ctx, ApproxF(director->GetSnapshot(1u).Value().camera.visualState.position.x, 40.0f, 1e-3f));
    P13_CHECK(ctx, director->EvaluateVisual(1u, 4u, 1.0f, 0.5f).IsOk());
    P13_CHECK(ctx, ApproxF(director->GetSnapshot(1u).Value().camera.visualState.position.x, 25.0f, 1e-3f));

    // Redraw with SAME presentationStepSeq (4u) MUST NOT advance blend!
    P13_CHECK(ctx, director->EvaluateVisual(1u, 4u, 1.0f, 0.5f).IsOk());
    P13_CHECK(ctx, ApproxF(director->GetSnapshot(1u).Value().camera.visualState.position.x, 25.0f, 1e-3f));

    // Finish blend to C=10.
    P13_CHECK(ctx, director->EvaluateVisual(1u, 5u, 1.0f, 0.5f).IsOk());
    P13_CHECK(ctx, ApproxF(director->GetSnapshot(1u).Value().camera.visualState.position.x, 10.0f, 1e-3f));

    // 4. Non-accumulating shake + exact trauma math (camera-target.md §2.3) + reducedMotion + eventSeq dedup.
    Shake2DConfig scfg{};
    scfg.maxOffsetX = 16.0f;
    scfg.maxOffsetY = 16.0f;
    scfg.maxRotationRadians = 0.05f;
    scfg.traumaDecayPerSecond = 1.5f;
    scfg.frequencyHz = 18.0f;
    P13_CHECK(ctx, director->SetShakeConfig(1u, scfg).IsOk());

    // Add impulse 0.8 with eventSeq=100; repeating eventSeq=100 must NOT double-add trauma!
    P13_CHECK(ctx, director->AddShakeImpulse(1u, 0.8f, 42u, 100u).IsOk());
    P13_CHECK(ctx, director->AddShakeImpulse(1u, 0.8f, 42u, 100u).IsOk());

    // Step visual dt=0.2s -> trauma = 0.8 - 1.5*0.2 = 0.5 -> intensity = 0.25 -> |offset| <= 4.0!
    P13_CHECK(ctx, director->EvaluateVisual(1u, 6u, 1.0f, 0.2f).IsOk());
    const DirectorViewportSnapshot shakenSnap = director->GetSnapshot(1u).Value();
    P13_CHECK(ctx, ApproxF(shakenSnap.camera.shake.trauma, 0.5f, 1e-5f));
    P13_CHECK(ctx, ApproxF(shakenSnap.camera.shake.intensity, 0.25f, 1e-5f));
    P13_CHECK(ctx, AbsFloat(shakenSnap.camera.shake.offset.x) <= 4.0001f);
    P13_CHECK(ctx, AbsFloat(shakenSnap.camera.shake.offset.y) <= 4.0001f);
    // Authoritative fixed position is NEVER polluted by shake!
    P13_CHECK(ctx, shakenSnap.camera.fixedState.position.ApproxEquals(Vec2(10.0f, 0.0f), 1e-6f));

    // Repeat 50 visual frames of shake -> authoritative fixed position remains exact (10, 0).
    for (uint64_t step = 7u; step < 57u; ++step) {
        P13_CHECK(ctx, director->AddShakeImpulse(1u, 0.2f, 0u, 100u + step).IsOk());
        P13_CHECK(ctx, director->EvaluateVisual(1u, step, 1.0f, 0.016f).IsOk());
        P13_CHECK(ctx, director->GetSnapshot(1u).Value().camera.fixedState.position.ApproxEquals(Vec2(10.0f, 0.0f), 1e-6f));
    }

    // ReducedMotion forces zero shake immediately.
    P13_CHECK(ctx, director->SetReducedMotion(1u, true).IsOk());
    const DirectorViewportSnapshot rmSnap = director->GetSnapshot(1u).Value();
    P13_CHECK(ctx, rmSnap.camera.shake.intensity == 0.0f &&
                       rmSnap.camera.shake.offset.ApproxEquals(Vec2(0.0f, 0.0f), 1e-6f) &&
                       rmSnap.camera.shake.rotationRadians == 0.0f);
}

// ---- V10-04: Negative-coordinate seamless parallax loop ---------------------

void TestV10NegativeCoordinateSeamlessParallax(TestContext& ctx) {
    // Exact numerical vector from camera-target.md §3 & coordinates_and_colorspace.json:
    // viewRange [0, 320), P=128:
    //   A=-1 -> phase=127, tileStarts=[-1, 127, 255]
    //   A=0  -> phase=0,   tileStarts=[0, 128, 256]
    ParallaxLayerConfig layer{};
    layer.spriteAssetId = 0x1001u;
    layer.spriteLogicalSize = Vec2(128.0f, 64.0f);
    layer.scale = Vec2(1.0f, 1.0f);
    layer.repeatX = true;
    layer.repeatY = false;

    FixedArray<ParallaxTileInstance, 64> tiles{};
    const Rect2 viewBounds(Vec2(0.0f, 0.0f), Vec2(320.0f, 64.0f));

    const Result<ParallaxCoverageResult> neg1 = EvaluateParallaxLayerInBounds(
        layer, viewBounds, Vec2(-1.0f, 0.0f), 1.0f, Span<ParallaxTileInstance>(tiles.Data(), tiles.Size()), 64u);
    P13_CHECK(ctx, neg1.IsOk());
    P13_CHECK(ctx, ApproxF(neg1.Value().phase.x, 127.0f, 1e-5f));
    P13_CHECK(ctx, neg1.Value().emittedTileCount == 3u);
    P13_CHECK(ctx, ApproxF(tiles[0].layerRect.position.x, -1.0f, 1e-5f));
    P13_CHECK(ctx, ApproxF(tiles[1].layerRect.position.x, 127.0f, 1e-5f));
    P13_CHECK(ctx, ApproxF(tiles[2].layerRect.position.x, 255.0f, 1e-5f));

    const Result<ParallaxCoverageResult> zero = EvaluateParallaxLayerInBounds(
        layer, viewBounds, Vec2(0.0f, 0.0f), 1.0f, Span<ParallaxTileInstance>(tiles.Data(), tiles.Size()), 64u);
    P13_CHECK(ctx, zero.IsOk());
    P13_CHECK(ctx, ApproxF(zero.Value().phase.x, 0.0f, 1e-5f));
    P13_CHECK(ctx, zero.Value().emittedTileCount == 3u);
    P13_CHECK(ctx, ApproxF(tiles[0].layerRect.position.x, 0.0f, 1e-5f));
    P13_CHECK(ctx, ApproxF(tiles[1].layerRect.position.x, 128.0f, 1e-5f));
    P13_CHECK(ctx, ApproxF(tiles[2].layerRect.position.x, 256.0f, 1e-5f));

    // Sweep continuously across zero and deep negative coordinates: every adjacent tile shares exact edge,
    // first tile always covers x=0, last tile always covers x=320, and step delta is exact 1.0 unit (no 128px jump!).
    layer.pixelSnap = true;
    const float testAnchors[6] = {-10000.25f, -128.5f, -1.0f, -0.25f, 0.0f, 0.75f};
    for (int k = 0; k < 6; ++k) {
        const Result<ParallaxCoverageResult> r = EvaluateParallaxLayerInBounds(
            layer, viewBounds, Vec2(testAnchors[k], 0.0f), 1.5f,
            Span<ParallaxTileInstance>(tiles.Data(), tiles.Size()), 64u);
        P13_CHECK(ctx, r.IsOk() && r.Value().emittedTileCount >= 3u);
        P13_CHECK(ctx, tiles[0].layerRect.position.x <= 0.5f);
        P13_CHECK(ctx, tiles[r.Value().emittedTileCount - 1u].layerRect.End().x >= 319.5f);
        for (uint32_t i = 0; i + 1u < r.Value().emittedTileCount; ++i) {
            // Shared edge bit-exact equality!
            P13_CHECK(ctx, tiles[i].layerRect.End().x == tiles[i + 1u].layerRect.position.x);
        }
    }

    // Long-running scroll precision: 100,000,000 seconds at 16.0 u/s = exact integer cycles
    // (12,500,000 cycles * 128). Naive float32 would lose all fractional bits at 1.6e9!
    layer.pixelSnap = false;
    layer.parallaxFactor = Vec2(0.5f, 0.0f);
    layer.velocity = Vec2(16.0f, 0.0f);
    ParallaxCameraView camView{};
    camView.cameraCenter = Vec2(-250.0f, 0.0f);
    camView.referenceCameraCenter = Vec2(0.0f, 0.0f);
    camView.logicalCanvasSize = Vec2(320.0f, 64.0f);
    camView.originTopLeft = true;

    const Result<ParallaxCoverageResult> t0 = EvaluateParallaxLayer(
        layer, camView, 0.0, Span<ParallaxTileInstance>(tiles.Data(), tiles.Size()), 64u);
    const Result<ParallaxCoverageResult> tLong = EvaluateParallaxLayer(
        layer, camView, 100000000.0, Span<ParallaxTileInstance>(tiles.Data(), tiles.Size()), 64u);
    P13_CHECK(ctx, t0.IsOk() && tLong.IsOk() && ApproxF(t0.Value().phase.x, tLong.Value().phase.x, 1e-4f));

    // Reject non-positive period and atomic capacity overflow.
    ParallaxLayerConfig badPeriod = layer;
    badPeriod.scale = Vec2(0.0f, 1.0f);
    P13_CHECK(ctx, EvaluateParallaxLayer(badPeriod, camView, 0.0, Span<ParallaxTileInstance>(tiles.Data(), tiles.Size()),
                                         64u)
                       .Code() == ErrorCode::InvalidArgument);

    // Atomic capacity rejection: maxBatchCapacity = 2 when 3 tiles needed -> OutOfCapacity, zero writes to sentinel!
    tiles[0].spriteAssetId = 0xDEADu;
    P13_CHECK(ctx, EvaluateParallaxLayerInBounds(layer, viewBounds, Vec2(0.0f, 0.0f), 1.0f,
                                                 Span<ParallaxTileInstance>(tiles.Data(), tiles.Size()), 2u)
                       .Code() == ErrorCode::OutOfCapacity);
    P13_CHECK(ctx, tiles[0].spriteAssetId == 0xDEADu);
}

// ---- V13-01: Premultiplied group alpha (0.375 vs 0.4375) & 257x129 math -----

void TestV13PremulGroupAlphaAndReadbackFootprint(TestContext& ctx) {
    // Exact group premultiplied alpha check (camera-target.md §5.4, frame-walkthrough.md §4,
    // PRESENTATION_ACCEPTANCE.md Supplement #2, coordinates_and_colorspace.json):
    // Red (0.5, 0, 0, 0.5) under Blue (0, 0, 0.5, 0.5) over transparent black:
    //   inner composite = (0.25, 0, 0.5, 0.75) -> RGBA8 (64, 0, 128, 192)
    //   parent group opacity 0.5 -> (0.125, 0, 0.25, 0.375) -> RGBA8 (32, 0, 64, 96)
    //   erroneous per-element attenuation -> alpha 0.4375 (delta 0.0625, ~16 levels in 8-bit)
    const PremulColorRGBA prims[2] = {
        PremulColorRGBA{0.5f, 0.0f, 0.0f, 0.5f},
        PremulColorRGBA{0.0f, 0.0f, 0.5f, 0.5f},
    };
    const PremulColorRGBA inner =
        CompositeIsolatedGroupPremul(Span<const PremulColorRGBA>(prims, 2u), 1.0f);
    P13_CHECK(ctx, ApproxF(inner.r, 0.25f, 1e-6f) && ApproxF(inner.g, 0.0f, 1e-6f) &&
                       ApproxF(inner.b, 0.5f, 1e-6f) && ApproxF(inner.a, 0.75f, 1e-6f));

    const PremulColorRGBA groupHalf =
        CompositeIsolatedGroupPremul(Span<const PremulColorRGBA>(prims, 2u), 0.5f);
    P13_CHECK(ctx, ApproxF(groupHalf.r, 0.125f, 1e-6f) && ApproxF(groupHalf.g, 0.0f, 1e-6f) &&
                       ApproxF(groupHalf.b, 0.25f, 1e-6f) && ApproxF(groupHalf.a, 0.375f, 1e-6f));

    const PremulColorRGBA8 packed = PackPremulRGBA8(groupHalf);
    P13_CHECK(ctx, packed.r == 32u && packed.g == 0u && packed.b == 64u && packed.a == 96u);

    const PremulColorRGBA wrongPerItem =
        CompositePerElementAttenuationReference(Span<const PremulColorRGBA>(prims, 2u), 0.5f);
    P13_CHECK(ctx, ApproxF(wrongPerItem.a, 0.4375f, 1e-6f));
    P13_CHECK(ctx, ApproxF(wrongPerItem.a - groupHalf.a, 0.0625f, 1e-6f));

    // Zero parent opacity zeroes even additive bright RGB (a == 0, rgb > 0) -> no residual glow!
    const PremulColorRGBA additiveSpark[1] = {PremulColorRGBA{1.0f, 0.8f, 0.2f, 0.0f}};
    const PremulColorRGBA zeroGroup =
        CompositeIsolatedGroupPremul(Span<const PremulColorRGBA>(additiveSpark, 1u), 0.0f);
    P13_CHECK(ctx, zeroGroup.r == 0.0f && zeroGroup.g == 0.0f && zeroGroup.b == 0.0f && zeroGroup.a == 0.0f);

    // Exact 257x129 readback layout table (target-backends.md §6):
    const PixelSubRect full257{0u, 0u, 257u, 129u};
    const Result<ReadbackFootprint> fpTight = ComputeReadbackFootprintChecked(257u, 129u, full257, 4u, 1u, 0u, 1u);
    P13_CHECK(ctx, fpTight.IsOk() && fpTight.Value().rowPayloadBytes == 1028u &&
                       fpTight.Value().physicalRowPitchBytes == 1028u &&
                       fpTight.Value().validEndOffsetBytes == 132612u &&
                       fpTight.Value().reservedEndOffsetBytes == 132612u);

    const Result<ReadbackFootprint> fp256 = ComputeReadbackFootprintChecked(257u, 129u, full257, 4u, 256u, 0u, 1u);
    P13_CHECK(ctx, fp256.IsOk() && fp256.Value().rowPayloadBytes == 1028u &&
                       fp256.Value().physicalRowPitchBytes == 1280u &&
                       fp256.Value().validEndOffsetBytes == 164868u &&
                       fp256.Value().reservedEndOffsetBytes == 165120u &&
                       fp256.Value().totalPaddingBytes == 32508u);

    const Result<ReadbackFootprint> fpD3D12 =
        ComputeReadbackFootprintChecked(257u, 129u, full257, 4u, 256u, 512u, 512u);
    P13_CHECK(ctx, fpD3D12.IsOk() && fpD3D12.Value().alignedOffsetBytes == 512u &&
                       fpD3D12.Value().validEndOffsetBytes == 165380u &&
                       fpD3D12.Value().reservedEndOffsetBytes == 165632u);

    // WebGL2 scissor Y check (target-backends.md §7): H=129, rect (7,3,11,5) -> default FBO y=121, texture FBO y=3.
    P13_CHECK(ctx, ComputeWebGL2NativeScissorY(129u, 3u, 5u, true) == 121u);
    P13_CHECK(ctx, ComputeWebGL2NativeScissorY(129u, 3u, 5u, false) == 3u);
    P13_CHECK(ctx, (11u * 5u) == 55u);

    // Overflow & capability checks.
    RenderTextureDesc huge{};
    huge.width = 0xFFFFFFFFu;
    huge.height = 0xFFFFFFFFu;
    P13_CHECK(ctx, ComputeTargetTotalBytesChecked(huge).Code() == ErrorCode::SizeOverflow);

    TargetDeviceCapabilities caps{};
    RenderTextureDesc msaa4{};
    msaa4.width = 257u;
    msaa4.height = 129u;
    msaa4.sampleCount = 4u;
    P13_CHECK(ctx, ValidateRenderTextureDesc(msaa4, caps).Code() == ErrorCode::UnsupportedPlatform);
}

// ---- V13-02: Target graph preflight & feedback-loop rejection ---------------

void TestV13GraphPreflightAndFeedbackLoopRejection(TestContext& ctx) {
    const LogicalTargetHandle hA{1u, 1u, 1u};
    const LogicalTargetHandle hB{1u, 2u, 1u};
    const PhysicalAllocationId physA{101u};
    const PhysicalAllocationId physB{102u};
    const TargetUsageFlags fullUsage =
        TargetUsageFlags::ColorAttachment | TargetUsageFlags::Sampled | TargetUsageFlags::CopySrc;

    // 1. Valid pipeline (camera-target.md §5): Avatar -> A.1 -> Display B.1 -> Main S, plus Readback A.1.
    {
        TargetPassDecl passes[4]{};
        passes[0].passId = 1u;
        P13_CHECK(ctx, passes[0].TryAddResource(PassResourceDecl{
                           hA, physA, 1u, 7u, SubresourceRange{}, PassResourceAccess::WriteAttachment,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));

        passes[1].passId = 2u;
        P13_CHECK(ctx, passes[1].TryAddResource(PassResourceDecl{
                           hA, physA, 1u, 7u, SubresourceRange{}, PassResourceAccess::ReadSampled,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));
        P13_CHECK(ctx, passes[1].TryAddResource(PassResourceDecl{
                           hB, physB, 1u, 7u, SubresourceRange{}, PassResourceAccess::WriteAttachment,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));

        passes[2].passId = 3u;
        passes[2].writesMainSurface = true;
        P13_CHECK(ctx, passes[2].TryAddResource(PassResourceDecl{
                           hB, physB, 1u, 7u, SubresourceRange{}, PassResourceAccess::ReadSampled,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));

        passes[3].passId = 4u;
        passes[3].isReadbackPass = true;
        P13_CHECK(ctx, passes[3].TryAddResource(PassResourceDecl{
                           hA, physA, 1u, 7u, SubresourceRange{}, PassResourceAccess::ReadCopySrc,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));

        const Result<GraphPreflightReport> rep = PreflightTargetGraph(Span<const TargetPassDecl>(passes, 4u), 7u);
        P13_CHECK(ctx, rep.IsOk() && rep.Value().valid && rep.Value().presentCount == 1u &&
                           rep.Value().livePassCount == 4u && rep.Value().physicalPassSplits >= 2u);
    }

    // 2. Pure offscreen readback-only graph: preserves producer chain with ZERO presents!
    {
        TargetPassDecl passes[2]{};
        passes[0].passId = 1u;
        P13_CHECK(ctx, passes[0].TryAddResource(PassResourceDecl{
                           hA, physA, 1u, 7u, SubresourceRange{}, PassResourceAccess::WriteAttachment,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));
        passes[1].passId = 2u;
        passes[1].isReadbackPass = true;
        P13_CHECK(ctx, passes[1].TryAddResource(PassResourceDecl{
                           hA, physA, 1u, 7u, SubresourceRange{}, PassResourceAccess::ReadCopySrc,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));

        const Result<GraphPreflightReport> rep = PreflightTargetGraph(Span<const TargetPassDecl>(passes, 2u), 7u);
        P13_CHECK(ctx, rep.IsOk() && rep.Value().presentCount == 0u && rep.Value().livePassCount == 2u);
    }

    // 3. Same-pass feedback loop (logical handle self-sample) -> CyclicDependency.
    {
        TargetPassDecl pass{};
        pass.passId = 10u;
        pass.isPersistentOutputRoot = true;
        P13_CHECK(ctx, pass.TryAddResource(PassResourceDecl{
                           hA, physA, 1u, 7u, SubresourceRange{}, PassResourceAccess::WriteAttachment,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));
        P13_CHECK(ctx, pass.TryAddResource(PassResourceDecl{
                           hA, physA, 1u, 7u, SubresourceRange{}, PassResourceAccess::ReadSampled,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));
        P13_CHECK(ctx, PreflightTargetGraph(Span<const TargetPassDecl>(&pass, 1u), 7u).Code() ==
                           ErrorCode::CyclicDependency);
    }

    // 4. Same-pass physical-aliasing feedback loop (DIFFERENT logical handles, SAME physicalAllocId!) -> CyclicDependency!
    {
        TargetPassDecl pass{};
        pass.passId = 11u;
        pass.isPersistentOutputRoot = true;
        P13_CHECK(ctx, pass.TryAddResource(PassResourceDecl{
                           hA, physA, 1u, 7u, SubresourceRange{}, PassResourceAccess::WriteAttachment,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));
        P13_CHECK(ctx, pass.TryAddResource(PassResourceDecl{
                           hB, physA, 1u, 7u, SubresourceRange{}, PassResourceAccess::ReadSampled,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));
        P13_CHECK(ctx, PreflightTargetGraph(Span<const TargetPassDecl>(&pass, 1u), 7u).Code() ==
                           ErrorCode::CyclicDependency);
    }

    // 5. Cross-pass cycle (Pass 1 reads B & writes A; Pass 2 reads A & writes B) -> CyclicDependency.
    {
        TargetPassDecl passes[2]{};
        passes[0].passId = 20u;
        passes[0].isPersistentOutputRoot = true;
        P13_CHECK(ctx, passes[0].TryAddResource(PassResourceDecl{
                           hB, physB, 1u, 7u, SubresourceRange{}, PassResourceAccess::ReadSampled,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));
        P13_CHECK(ctx, passes[0].TryAddResource(PassResourceDecl{
                           hA, physA, 1u, 7u, SubresourceRange{}, PassResourceAccess::WriteAttachment,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));

        passes[1].passId = 21u;
        passes[1].isPersistentOutputRoot = true;
        P13_CHECK(ctx, passes[1].TryAddResource(PassResourceDecl{
                           hA, physA, 1u, 7u, SubresourceRange{}, PassResourceAccess::ReadSampled,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));
        P13_CHECK(ctx, passes[1].TryAddResource(PassResourceDecl{
                           hB, physB, 1u, 7u, SubresourceRange{}, PassResourceAccess::WriteAttachment,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));

        P13_CHECK(ctx, PreflightTargetGraph(Span<const TargetPassDecl>(passes, 2u), 7u).Code() ==
                           ErrorCode::CyclicDependency);
    }

    // 6. Uninitialized first-frame LoadOp::Load -> InvalidState (even in an otherwise culled branch!).
    {
        TargetPassDecl pass{};
        pass.passId = 30u;
        pass.writesMainSurface = false;
        pass.isPersistentOutputRoot = false; // Dead branch, MUST still be validated before culling!
        P13_CHECK(ctx, pass.TryAddResource(PassResourceDecl{
                           hA, physA, 1u, 7u, SubresourceRange{}, PassResourceAccess::WriteAttachment,
                           AttachmentLoadOp::Load, AttachmentStoreOp::Store, fullUsage, false}));
        P13_CHECK(ctx, PreflightTargetGraph(Span<const TargetPassDecl>(&pass, 1u), 7u).Code() ==
                           ErrorCode::InvalidState);
    }

    // 7. Missing CopySrc usage on readback pass -> InvalidState.
    {
        TargetPassDecl passes[2]{};
        const TargetUsageFlags noCopyUsage = TargetUsageFlags::ColorAttachment | TargetUsageFlags::Sampled;
        passes[0].passId = 40u;
        P13_CHECK(ctx, passes[0].TryAddResource(PassResourceDecl{
                           hA, physA, 1u, 7u, SubresourceRange{}, PassResourceAccess::WriteAttachment,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, noCopyUsage}));
        passes[1].passId = 41u;
        passes[1].isReadbackPass = true;
        P13_CHECK(ctx, passes[1].TryAddResource(PassResourceDecl{
                           hA, physA, 1u, 7u, SubresourceRange{}, PassResourceAccess::ReadCopySrc,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, noCopyUsage}));
        P13_CHECK(ctx, PreflightTargetGraph(Span<const TargetPassDecl>(passes, 2u), 7u).Code() ==
                           ErrorCode::InvalidState);
    }

    // 8. Verifier-gfx #139 regression: WAR/WAW edges MUST NOT keep dead passes alive!
    // Pass 50 writes RT_A (Clear, ver 1), Pass 51 reads RT_A (ver 1) and writes dead RT_B (non-root),
    // Pass 52 overwrites RT_A (Clear, ver 2) and writes MainSurface (live root).
    // Both Pass 50 and Pass 51 MUST be culled (`livePassCount == 1`, `culledPassCount == 2`).
    {
        TargetPassDecl passes[3]{};
        passes[0].passId = 50u;
        P13_CHECK(ctx, passes[0].TryAddResource(PassResourceDecl{
                           hA, physA, 1u, 7u, SubresourceRange{}, PassResourceAccess::WriteAttachment,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));

        passes[1].passId = 51u;
        P13_CHECK(ctx, passes[1].TryAddResource(PassResourceDecl{
                           hA, physA, 1u, 7u, SubresourceRange{}, PassResourceAccess::ReadSampled,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));
        P13_CHECK(ctx, passes[1].TryAddResource(PassResourceDecl{
                           hB, physB, 1u, 7u, SubresourceRange{}, PassResourceAccess::WriteAttachment,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));

        passes[2].passId = 52u;
        passes[2].writesMainSurface = true;
        P13_CHECK(ctx, passes[2].TryAddResource(PassResourceDecl{
                           hA, physA, 2u, 7u, SubresourceRange{}, PassResourceAccess::WriteAttachment,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));

        const Result<GraphPreflightReport> rep = PreflightTargetGraph(Span<const TargetPassDecl>(passes, 3u), 7u);
        P13_CHECK(ctx, rep.IsOk() && rep.Value().livePassCount == 1u && rep.Value().livePassIds[0] == 52u &&
                           rep.Value().culledPassCount == 2u && rep.Value().presentCount == 1u);
    }

    // 9. Contrast: LoadOp::Load on RT_A IS a true data-flow dependency and keeps prior stored write alive!
    {
        TargetPassDecl passes[2]{};
        passes[0].passId = 60u;
        P13_CHECK(ctx, passes[0].TryAddResource(PassResourceDecl{
                           hA, physA, 1u, 7u, SubresourceRange{}, PassResourceAccess::WriteAttachment,
                           AttachmentLoadOp::Clear, AttachmentStoreOp::Store, fullUsage}));

        passes[1].passId = 61u;
        passes[1].writesMainSurface = true;
        P13_CHECK(ctx, passes[1].TryAddResource(PassResourceDecl{
                           hA, physA, 2u, 7u, SubresourceRange{}, PassResourceAccess::WriteAttachment,
                           AttachmentLoadOp::Load, AttachmentStoreOp::Store, fullUsage}));

        const Result<GraphPreflightReport> rep = PreflightTargetGraph(Span<const TargetPassDecl>(passes, 2u), 7u);
        P13_CHECK(ctx, rep.IsOk() && rep.Value().livePassCount == 2u && rep.Value().culledPassCount == 0u);
    }
}

// ---- V13-05: Candidate batch publication and retry -------------------------

void TestV13BatchPublicationAtomicity(TestContext& ctx) {
    auto pool = MakeUnique<RenderTexturePool>(ctx.heap.Context());
    RenderTexturePoolConfig cfg{};
    cfg.initialDeviceEpoch = 7u;
    FenceCompletionState fences(7u);
    P13_CHECK(ctx, static_cast<bool>(pool));
    if (!pool) return;
    const auto init = pool->Initialize(cfg, {});
    P13_CHECK(ctx, init.IsOk());
    if (init.IsErr()) return;
    constexpr uint64_t world = 77u;
    P13_CHECK(ctx, pool->PublishCandidateBatch(world, {}, &fences).IsOk());
    RenderTextureDesc desc{};
    desc.width = 64u;
    desc.height = 32u;
    desc.stableResourceKey = 110u;
    desc.usage = TargetUsageFlags::ColorAttachment | TargetUsageFlags::Sampled | TargetUsageFlags::CopySrc;
    const auto createdA = pool->CreateTarget(world, desc);
    auto history = desc;
    history.stableResourceKey = 111u;
    history.retention = TargetRetentionPolicy::HistoryDoubleBuffered;
    const auto createdB = pool->CreateTarget(world, history);
    const auto unused = pool->CreateTarget(world, desc);
    P13_CHECK(ctx, createdA.IsOk() && createdB.IsOk() && unused.IsOk());
    if (createdA.IsErr() || createdB.IsErr() || unused.IsErr()) return;
    const auto a = createdA.Value().handle;
    const auto b = createdB.Value().handle;
    P13_CHECK(ctx, pool->BeginCandidateWrite(world, a, 10u, nullptr, &fences).IsOk());
    P13_CHECK(ctx, pool->BeginCandidateWrite(world, b, 11u, nullptr, &fences).IsOk());
    const auto oldA = pool->PublishCandidate(world, a, 10u, {7u, 0u, 1u}, true, &fences);
    const auto oldB = pool->PublishCandidate(world, b, 11u, {7u, 0u, 2u}, true, &fences);
    P13_CHECK(ctx, oldA.IsOk() && oldB.IsOk());
    if (oldA.IsErr() || oldB.IsErr()) return;

    // A resize would cancel this readback. B's history swap must also be invisible on rejection.
    const auto ticket = pool->RequestReadback(world, a, 1u, 1u, {0u, 0u, 4u, 4u}, 12u, 12u, false);
    P13_CHECK(ctx, ticket.IsOk());
    if (ticket.IsErr()) return;
    P13_CHECK(ctx, pool->MarkReadbackRecorded(ticket.Value()).IsOk());
    P13_CHECK(ctx, pool->MarkReadbackSubmitted(ticket.Value(), {7u, 0u, 3u}).IsOk());
    desc.width = 128u;
    const auto nextA = pool->BeginCandidateWrite(world, a, 13u, &desc, &fences);
    const auto nextB = pool->BeginCandidateWrite(world, b, 14u, nullptr, &fences);
    P13_CHECK(ctx, nextA.IsOk() && nextB.IsOk());
    if (nextA.IsErr() || nextB.IsErr()) return;
    const TargetPublishRequest first{a, 13u, {7u, 0u, 4u}, nextA.Value().physicalAllocId, nextA.Value().contentVersion};
    const TargetPublishRequest last{b, 14u, {7u, 0u, 5u}, nextB.Value().physicalAllocId, nextB.Value().contentVersion};
    auto reject = [&](TargetPublishRequest tail, ErrorCode expected, const FenceCompletionState& progress) {
        const TargetPublishRequest batch[]{first, tail};
        P13_CHECK(ctx, pool->PublishCandidateBatch(world, {batch, 2u}, &progress).Code() == expected);
        const auto publishedA = pool->QueryPublishedVersion(world, a);
        const auto publishedB = pool->QueryPublishedVersion(world, b);
        const auto front = pool->QueryHistoryFrontVersion(world, b);
        P13_CHECK(ctx, publishedA.IsOk() && publishedA.Value().physicalAllocId == oldA.Value().physicalAllocId &&
                       publishedA.Value().width == 64u && publishedA.Value().contentVersion == 1u);
        P13_CHECK(ctx, publishedB.IsOk() && publishedB.Value().physicalAllocId == oldB.Value().physicalAllocId &&
                       front.IsOk() && front.Value().physicalAllocId == oldB.Value().physicalAllocId);
        P13_CHECK(ctx, pool->GetReadbackState(ticket.Value()) == ReadbackTicketState::Submitted);
        P13_CHECK(ctx, pool->GetPhysicalSlotState(first.physicalAllocId) == PhysicalSlotState::ActiveCandidate);
        P13_CHECK(ctx, pool->GetPhysicalSlotState(last.physicalAllocId) == PhysicalSlotState::ActiveCandidate);
    };
    reject(first, ErrorCode::InvalidArgument, fences);
    auto bad = last;
    bad.handle = unused.Value().handle;
    reject(bad, ErrorCode::InvalidState, fences);
    bad = last;
    ++bad.handle.generation;
    reject(bad, ErrorCode::InvalidHandle, fences);
    bad = last;
    ++bad.handle.worldKey;
    reject(bad, ErrorCode::CrossContext, fences);
    bad = last;
    ++bad.frameAttempt;
    reject(bad, ErrorCode::StaleLease, fences);
    bad = last;
    bad.physicalAllocId = first.physicalAllocId;
    reject(bad, ErrorCode::StaleLease, fences);
    bad = last;
    ++bad.contentVersion;
    reject(bad, ErrorCode::StaleLease, fences);
    bad = last;
    bad.submitToken.value = 0u;
    reject(bad, ErrorCode::StaleLease, fences);
    bad = last;
    ++bad.submitToken.deviceEpoch;
    reject(bad, ErrorCode::StaleLease, fences);
    reject(last, ErrorCode::StaleLease, FenceCompletionState(8u));
    for (uint32_t q = 1u; q < RenderTexturePool::kMaxQueuesPerSlot; ++q) {
        P13_CHECK(ctx, pool->RecordPublishedUse(world, b, {7u, q, 1u}).IsOk());
    }
    bad = last;
    bad.submitToken.queueId = 99u;
    reject(bad, ErrorCode::OutOfCapacity, fences);

    // Retry the exact pending candidates without another BeginCandidateWrite or allocation.
    const TargetPublishRequest batch[]{first, last};
    P13_CHECK(ctx, pool->PublishCandidateBatch(world, {batch, 2u}, &fences).IsOk());
    const auto resized = pool->QueryPublishedVersion(world, a);
    const auto front = pool->QueryHistoryFrontVersion(world, b);
    P13_CHECK(ctx, resized.IsOk() && resized.Value().physicalAllocId == first.physicalAllocId &&
                   resized.Value().width == 128u && resized.Value().contentVersion == 2u);
    P13_CHECK(ctx, front.IsOk() && front.Value().physicalAllocId == last.physicalAllocId &&
                   front.Value().contentVersion == 2u);
    P13_CHECK(ctx, pool->GetReadbackState(ticket.Value()) == ReadbackTicketState::Canceled);
    P13_CHECK(ctx, pool->QueryCandidateVersion(world, a).IsErr() && pool->QueryCandidateVersion(world, b).IsErr());
    P13_CHECK(ctx, pool->PublishCandidateBatch(world, {batch, 2u}, &fences).Code() == ErrorCode::InvalidState);

    // The successful history swap sampled the old front through token 5.
    // Completing its original writes and every earlier reader is insufficient.
    fences.MarkQueueCompleted(7u, 0u, 4u);
    for (uint32_t q = 1u; q < RenderTexturePool::kMaxQueuesPerSlot; ++q) {
        fences.MarkQueueCompleted(7u, q, 1u);
    }
    pool->PollCompletions(fences);
    P13_CHECK(ctx, pool->IsPhysicalSlotReusable(oldA.Value().physicalAllocId));
    P13_CHECK(ctx, !pool->IsPhysicalSlotReusable(oldB.Value().physicalAllocId));
    fences.MarkQueueCompleted(7u, 0u, 5u);
    pool->PollCompletions(fences);
    P13_CHECK(ctx, pool->IsPhysicalSlotReusable(oldB.Value().physicalAllocId));
}

// ---- V13-03: Logical pool F40-F43 resize/cancel/destroy + history swap ------

void TestV13LogicalPoolF40ToF43AndHistoryDoubleBuffer(TestContext& ctx) {
    auto pool = MakeUnique<RenderTexturePool>(ctx.heap.Context());
    P13_CHECK(ctx, static_cast<bool>(pool));

    RenderTexturePoolConfig cfg{};
    cfg.initialDeviceEpoch = 7u;
    cfg.maxLogicalTargets = 16u;
    cfg.maxPhysicalSlots = 16u;
    cfg.maxResidentBytes = UINT64_C(8) * 1024u * 1024u;
    cfg.maxInFlightReadbacks = 8u;
    TargetDeviceCapabilities caps{};
    caps.readbackRowAlignmentBytes = 256u;
    P13_CHECK(ctx, pool->Initialize(cfg, caps).IsOk());

    FenceCompletionState fences(7u);

    constexpr uint64_t kWorld1 = 1001u;
    constexpr uint64_t kWorld2 = 2002u;
    constexpr uint64_t kSession = 1u;
    constexpr uint64_t kCaller = 77u;

    RenderTextureDesc desc257{};
    desc257.stableResourceKey = 0xAA01u;
    desc257.width = 257u;
    desc257.height = 129u;
    desc257.usage = TargetUsageFlags::ColorAttachment | TargetUsageFlags::Sampled | TargetUsageFlags::CopySrc;

    // F40: Create target A -> addressable, NOT yet readable (InvalidState)!
    const Result<TargetCommandReceipt> createRes = pool->CreateTarget(kWorld1, desc257, 1u);
    P13_CHECK(ctx, createRes.IsOk() && !createRes.Value().readable);
    const LogicalTargetHandle hA = createRes.Value().handle;
    P13_CHECK(ctx, hA.slot == 1u && hA.generation == 1u);
    P13_CHECK(ctx, pool->QueryPublishedVersion(kWorld1, hA).Code() == ErrorCode::InvalidState);
    // Cross-world access MUST return CrossContext!
    P13_CHECK(ctx, pool->QueryPublishedVersion(kWorld2, hA).Code() == ErrorCode::CrossContext);

    // F40: Candidate write A.1 (physical X), request readback Q1, publish!
    const Result<TargetCommandReceipt> f40Begin = pool->BeginCandidateWrite(kWorld1, hA, 40u, nullptr, &fences);
    P13_CHECK(ctx, f40Begin.IsOk() && f40Begin.Value().contentVersion == 1u);
    const PhysicalAllocationId physX = f40Begin.Value().physicalAllocId;

    const Result<uint64_t> q1Res = pool->RequestReadback(kWorld1, hA, kSession, kCaller,
                                                         PixelSubRect{0u, 0u, 257u, 129u}, 40u, 40u, true);
    P13_CHECK(ctx, q1Res.IsOk());
    const uint64_t q1 = q1Res.Value();
    P13_CHECK(ctx, pool->MarkReadbackRecorded(q1).IsOk());
    P13_CHECK(ctx, pool->MarkReadbackSubmitted(q1, SubmissionFenceToken{7u, 0u, 54u}).IsOk());

    const Result<TargetCommandReceipt> f40Pub =
        pool->PublishCandidate(kWorld1, hA, 40u, SubmissionFenceToken{7u, 0u, 51u}, true, &fences);
    P13_CHECK(ctx, f40Pub.IsOk() && f40Pub.Value().readable && f40Pub.Value().descRevision == 1u &&
                       f40Pub.Value().contentVersion == 1u);

    // F41: Resize request 514x258 with injected OOM failure!
    // Must leave contentVersion 2 hole, keep X (257x129, rev 1, ver 1) valid, and keep Q1 alive!
    RenderTextureDesc desc514 = desc257;
    desc514.width = 514u;
    desc514.height = 258u;
    pool->InjectNextAllocationFailure(true);
    P13_CHECK(ctx, pool->BeginCandidateWrite(kWorld1, hA, 41u, &desc514, &fences).Code() == ErrorCode::OutOfMemory);
    const Result<TargetVersionIdentity> afterF41 = pool->QueryPublishedVersion(kWorld1, hA);
    P13_CHECK(ctx, afterF41.IsOk() && afterF41.Value().width == 257u && afterF41.Value().descRevision == 1u &&
                       afterF41.Value().contentVersion == 1u && afterF41.Value().physicalAllocId == physX);
    P13_CHECK(ctx, pool->GetReadbackState(q1) == ReadbackTicketState::Submitted);

    // F42: Retry resize 514x258 -> physical Y, contentVersion 3 (hole at 2!), request Q2, publish!
    const Result<TargetCommandReceipt> f42Begin = pool->BeginCandidateWrite(kWorld1, hA, 42u, &desc514, &fences);
    P13_CHECK(ctx, f42Begin.IsOk() && f42Begin.Value().contentVersion == 3u);
    const PhysicalAllocationId physY = f42Begin.Value().physicalAllocId;
    P13_CHECK(ctx, physY != physX);

    const Result<uint64_t> q2Res = pool->RequestReadback(kWorld1, hA, kSession, kCaller,
                                                         PixelSubRect{0u, 0u, 514u, 258u}, 42u, 42u, true);
    P13_CHECK(ctx, q2Res.IsOk());
    const uint64_t q2 = q2Res.Value();
    P13_CHECK(ctx, pool->MarkReadbackSubmitted(q2, SubmissionFenceToken{7u, 0u, 60u}).IsOk());

    const Result<TargetCommandReceipt> f42Pub =
        pool->PublishCandidate(kWorld1, hA, 42u, SubmissionFenceToken{7u, 0u, 58u}, true, &fences);
    P13_CHECK(ctx, f42Pub.IsOk() && f42Pub.Value().descRevision == 2u && f42Pub.Value().contentVersion == 3u);

    // Q1 (old bindingSeq) MUST be automatically canceled on resize publish, while X stays Retiring until fence 54!
    P13_CHECK(ctx, pool->GetReadbackState(q1) == ReadbackTicketState::Canceled);
    P13_CHECK(ctx, pool->GetPhysicalSlotState(physX) == PhysicalSlotState::Retiring);
    P13_CHECK(ctx, !pool->IsPhysicalSlotReusable(physX));

    // Even when fence 52 completes (target-backends.md §6), Q1's copy fence is 54 so X & staging are NOT freed yet!
    fences.MarkQueueCompleted(7u, 0u, 52u);
    pool->PollCompletions(fences);
    P13_CHECK(ctx, !pool->IsPhysicalSlotReusable(physX));

    // After fence 54 completes, Q1 releases its lease on X -> X becomes IdleReusable!
    fences.MarkQueueCompleted(7u, 0u, 54u);
    pool->PollCompletions(fences);
    P13_CHECK(ctx, pool->IsPhysicalSlotReusable(physX));

    // F43: Destroy A -> old handle immediately InvalidHandle; Q2 canceled; new target in slot 1 gets generation == 2!
    P13_CHECK(ctx, pool->DestroyTarget(kWorld1, hA, SubmissionFenceToken{7u, 0u, 61u}).IsOk());
    P13_CHECK(ctx, pool->QueryPublishedVersion(kWorld1, hA).Code() == ErrorCode::InvalidHandle);
    P13_CHECK(ctx, pool->GetReadbackState(q2) == ReadbackTicketState::Canceled);

    // Late delivery of Q2 MUST be rejected!
    Array<uint8_t> dummyOut(ctx.heap.Context());
    P13_CHECK(ctx, AllocBytes(dummyOut, 16u));
    P13_CHECK(ctx, pool->TryDeliverReadback(q2, kSession, kWorld1, kCaller, 0u, dummyOut.AsSpan()).Code() ==
                       ErrorCode::Canceled);

    const Result<TargetCommandReceipt> recreated = pool->CreateTarget(kWorld1, desc257, 2u);
    P13_CHECK(ctx, recreated.IsOk() && recreated.Value().handle.slot == 1u &&
                       recreated.Value().handle.generation == 2u);

    // Complete fence 61 -> Y becomes reusable, leases and in-flight readbacks drain to zero!
    fences.MarkQueueCompleted(7u, 0u, 61u);
    pool->PollCompletions(fences);
    P13_CHECK(ctx, pool->IsPhysicalSlotReusable(physY));
    P13_CHECK(ctx, pool->Stats().inFlightReadbackCount == 0u && pool->Stats().activeLeaseCount == 0u);

    // Double-buffered history swap check: present failure must NOT swap history front!
    RenderTextureDesc histDesc = desc257;
    histDesc.retention = TargetRetentionPolicy::HistoryDoubleBuffered;
    const LogicalTargetHandle hHist = pool->CreateTarget(kWorld1, histDesc, 3u).Value().handle;
    P13_CHECK(ctx, pool->BeginCandidateWrite(kWorld1, hHist, 50u, nullptr, &fences).IsOk());
    const Result<TargetVersionIdentity> front0 = pool->QueryHistoryFrontVersion(kWorld1, hHist);
    P13_CHECK(ctx, front0.IsOk() && front0.Value().contentVersion == 0u);

    // Failed present -> history front stays at version 0!
    P13_CHECK(ctx, pool->PublishCandidate(kWorld1, hHist, 50u, SubmissionFenceToken{7u, 0u, 70u}, false, &fences).IsOk());
    P13_CHECK(ctx, pool->QueryHistoryFrontVersion(kWorld1, hHist).Value().contentVersion == 0u);

    // Retry & succeed -> history front swaps to version 2!
    P13_CHECK(ctx, pool->BeginCandidateWrite(kWorld1, hHist, 51u, nullptr, &fences).IsOk());
    P13_CHECK(ctx, pool->PublishCandidate(kWorld1, hHist, 51u, SubmissionFenceToken{7u, 0u, 71u}, true, &fences).IsOk());
    P13_CHECK(ctx, pool->QueryHistoryFrontVersion(kWorld1, hHist).Value().contentVersion == 2u);
}

// ---- V13-04: Fence-gated reuse, sentinel de-padding, OOO readback, device-lost ----

void TestV13FenceGatedReuseDePaddingOooAndDeviceLost(TestContext& ctx) {
    // 1. Exact 2-slot transient pool reuse check (camera-target.md §6):
    // U retained by fence 41, V retained by fence 42; only 40 completed -> 3rd acquire fails!
    // After 41 completes -> ONLY U reused; usage mismatch (no CopySrc) cannot be lent to CopySrc!
    {
        auto pool = MakeUnique<RenderTexturePool>(ctx.heap.Context());
        RenderTexturePoolConfig cfg{};
        cfg.maxPhysicalSlots = 2u;
        cfg.maxResidentBytes = UINT64_C(4) * 1024u * 1024u;
        cfg.initialDeviceEpoch = 7u;
        TargetDeviceCapabilities caps{};
        P13_CHECK(ctx, pool->Initialize(cfg, caps).IsOk());

        FenceCompletionState fences(7u);
        fences.MarkQueueCompleted(7u, 0u, 40u);

        RenderTextureDesc descNoCopy{};
        descNoCopy.width = 64u;
        descNoCopy.height = 64u;
        descNoCopy.usage = TargetUsageFlags::ColorAttachment | TargetUsageFlags::Sampled;

        const PhysicalAllocationId u = pool->AcquireTransient(descNoCopy, fences, 1u).Value();
        const PhysicalAllocationId v = pool->AcquireTransient(descNoCopy, fences, 1u).Value();
        P13_CHECK(ctx, pool->ReleaseTransient(u, SubmissionFenceToken{7u, 0u, 41u}).IsOk());
        P13_CHECK(ctx, pool->ReleaseTransient(v, SubmissionFenceToken{7u, 0u, 42u}).IsOk());

        // Only 40 completed -> 3rd acquire MUST fail with OutOfCapacity!
        P13_CHECK(ctx, pool->AcquireTransient(descNoCopy, fences, 2u).Code() == ErrorCode::OutOfCapacity);

        // Complete 41 -> ONLY U becomes reusable!
        fences.MarkQueueCompleted(7u, 0u, 41u);
        // Request WITH CopySrc must NOT reuse U (which lacks CopySrc) — wait: pool has 2 slots (U idle, V retiring),
        // so requesting CopySrc evicts idle U and allocates a fresh physical ID (never reuses U's allocId!).
        RenderTextureDesc descWithCopy = descNoCopy;
        descWithCopy.usage = descNoCopy.usage | TargetUsageFlags::CopySrc;
        const uint64_t hitsBefore = pool->Stats().poolHitCount;
        const Result<PhysicalAllocationId> copyAlloc = pool->AcquireTransient(descWithCopy, fences, 3u);
        P13_CHECK(ctx, copyAlloc.IsOk() && copyAlloc.Value() != u && pool->Stats().poolHitCount == hitsBefore);
        P13_CHECK(ctx, pool->ReleaseTransient(copyAlloc.Value(), SubmissionFenceToken{7u, 0u, 43u}).IsOk());

        // Now complete 42 -> V is reusable for matching descNoCopy (pool hit!).
        fences.MarkQueueCompleted(7u, 0u, 42u);
        const Result<PhysicalAllocationId> reusedV = pool->AcquireTransient(descNoCopy, fences, 4u);
        P13_CHECK(ctx, reusedV.IsOk() && reusedV.Value() == v && pool->Stats().poolHitCount == hitsBefore + 1u);
    }

    // 2. Sentinel-filled 256B-aligned readback de-padding (257x129) + out-of-order completion + DeviceLost epoch isolation.
    {
        auto pool = MakeUnique<RenderTexturePool>(ctx.heap.Context());
        RenderTexturePoolConfig cfg{};
        cfg.initialDeviceEpoch = 7u;
        cfg.maxInFlightReadbacks = 4u;
        TargetDeviceCapabilities caps{};
        caps.readbackRowAlignmentBytes = 256u;
        P13_CHECK(ctx, pool->Initialize(cfg, caps).IsOk());

        FenceCompletionState fences(7u);
        constexpr uint64_t kWorld = 1u;
        RenderTextureDesc desc{};
        desc.width = 257u;
        desc.height = 129u;
        desc.usage = TargetUsageFlags::ColorAttachment | TargetUsageFlags::Sampled | TargetUsageFlags::CopySrc;
        const LogicalTargetHandle h = pool->CreateTarget(kWorld, desc, 1u).Value().handle;
        P13_CHECK(ctx, pool->BeginCandidateWrite(kWorld, h, 1u, nullptr, &fences).IsOk());
        P13_CHECK(ctx, pool->PublishCandidate(kWorld, h, 1u, SubmissionFenceToken{7u, 0u, 10u}, true, &fences).IsOk());
        const uint64_t bindingSeq = pool->QueryPublishedVersion(kWorld, h).Value().bindingSeq;

        // Prepare 256B-aligned staging buffer filled with 0xEE sentinel in all padding bytes!
        const uint64_t rowPayload = 257u * 4u; // 1028
        const uint64_t rowPitch = 1280u;
        Array<uint8_t> staging(ctx.heap.Context());
        P13_CHECK(ctx, AllocBytes(staging, static_cast<size_t>(rowPitch * 129u), 0xEEu));
        for (uint32_t y = 0; y < 129u; ++y) {
            for (uint32_t x = 0; x < 257u; ++x) {
                const size_t off = static_cast<size_t>(y) * rowPitch + static_cast<size_t>(x) * 4u;
                staging[off + 0u] = static_cast<uint8_t>(x & 0x7Fu);
                staging[off + 1u] = static_cast<uint8_t>(y & 0x7Fu);
                staging[off + 2u] = 0x5Au;
                staging[off + 3u] = 0xFFu;
            }
        }

        // Submit slow ticket 1 (fence 100) and fast ticket 2 (fence 60) -> OOO completion!
        const uint64_t tSlow =
            pool->RequestReadback(kWorld, h, 1u, 10u, PixelSubRect{0u, 0u, 257u, 129u}, 1u, 1u).Value();
        const uint64_t tFast =
            pool->RequestReadback(kWorld, h, 1u, 10u, PixelSubRect{0u, 0u, 257u, 129u}, 1u, 2u).Value();
        P13_CHECK(ctx, pool->MarkReadbackSubmitted(tSlow, SubmissionFenceToken{7u, 0u, 100u}, staging.AsSpan()).IsOk());
        P13_CHECK(ctx, pool->MarkReadbackSubmitted(tFast, SubmissionFenceToken{7u, 0u, 60u}, staging.AsSpan()).IsOk());

        fences.MarkQueueCompleted(7u, 0u, 60u);
        pool->PollCompletions(fences);
        P13_CHECK(ctx, pool->GetReadbackState(tSlow) == ReadbackTicketState::Submitted);
        P13_CHECK(ctx, pool->GetReadbackState(tFast) == ReadbackTicketState::Ready);

        Array<uint8_t> tightOut(ctx.heap.Context());
        P13_CHECK(ctx, AllocBytes(tightOut, static_cast<size_t>(rowPayload * 129u)));
        const Result<ReadbackDeliveryMeta> meta =
            pool->TryDeliverReadback(tFast, 1u, kWorld, 10u, bindingSeq, tightOut.AsSpan());
        P13_CHECK(ctx, meta.IsOk() && meta.Value().sourceRowPitchBytes == 1280u &&
                           meta.Value().outputRowPitchBytes == 1028u && meta.Value().outputByteSize == 132612u);

        // Verify ZERO 0xEE sentinel leakage and exact first & last pixel!
        bool sentinelLeaked = false;
        for (size_t i = 0; i < tightOut.Size(); ++i) {
            if (tightOut[i] == 0xEEu) {
                sentinelLeaked = true;
                break;
            }
        }
        P13_CHECK(ctx, !sentinelLeaked);
        P13_CHECK(ctx, tightOut[0] == 0u && tightOut[1] == 0u && tightOut[2] == 0x5Au && tightOut[3] == 0xFFu);
        const size_t lastOff = static_cast<size_t>(128u * rowPayload + 256u * 4u);
        P13_CHECK(ctx, tightOut[lastOff + 0u] == 0u && tightOut[lastOff + 1u] == 0u &&
                           tightOut[lastOff + 2u] == 0x5Au && tightOut[lastOff + 3u] == 0xFFu);

        // At-most-once delivery: second delivery attempt fails!
        P13_CHECK(ctx, pool->TryDeliverReadback(tFast, 1u, kWorld, 10u, bindingSeq, tightOut.AsSpan()).Code() ==
                           ErrorCode::InvalidState);

        // Device Lost: epoch 7 -> epoch 8!
        // tSlow MUST be canceled immediately; new epoch 8 completing token 100 MUST NOT complete epoch-7 tickets;
        // target handle & CPU desc survive, content becomes invalid until rebuilt & redrawn on epoch 8!
        P13_CHECK(ctx, pool->OnDeviceLost(8u, &fences).IsOk());
        P13_CHECK(ctx, pool->GetReadbackState(tSlow) == ReadbackTicketState::Canceled);
        P13_CHECK(ctx, pool->QueryPublishedVersion(kWorld, h).Code() == ErrorCode::InvalidState);
        P13_CHECK(ctx, pool->QueryTargetDesc(kWorld, h).IsOk() &&
                           pool->QueryTargetDesc(kWorld, h).Value().width == 257u);

        // New epoch 8 completing fence 100 does NOT make old epoch-7 token complete!
        fences.MarkQueueCompleted(8u, 0u, 100u);
        P13_CHECK(ctx, !fences.IsComplete(SubmissionFenceToken{7u, 0u, 100u}));
        P13_CHECK(ctx, fences.IsComplete(SubmissionFenceToken{8u, 0u, 100u}));

        // Rebuild and redraw on epoch 8 -> succeeds cleanly, new readback succeeds!
        P13_CHECK(ctx, pool->BeginCandidateWrite(kWorld, h, 2u, nullptr, &fences).IsOk());
        P13_CHECK(ctx, pool->PublishCandidate(kWorld, h, 2u, SubmissionFenceToken{8u, 0u, 101u}, true, &fences).IsOk());
        const TargetVersionIdentity rebuiltVer = pool->QueryPublishedVersion(kWorld, h).Value();
        P13_CHECK(ctx, rebuiltVer.deviceEpoch == 8u && rebuiltVer.valid);

        const uint64_t tAfterRecovery =
            pool->RequestReadback(kWorld, h, 1u, 10u, PixelSubRect{0u, 0u, 257u, 129u}, 2u, 3u).Value();
        P13_CHECK(ctx, pool->MarkReadbackSubmitted(tAfterRecovery, SubmissionFenceToken{8u, 0u, 102u}, staging.AsSpan())
                           .IsOk());
        fences.MarkQueueCompleted(8u, 0u, 102u);
        pool->PollCompletions(fences);
        P13_CHECK(ctx, pool->TryDeliverReadback(tAfterRecovery, 1u, kWorld, 10u, rebuiltVer.bindingSeq, tightOut.AsSpan())
                           .IsOk());
    }
}

} // namespace

int main() {
    TestContext ctx{};
    RunCase(ctx, "V10_01_ExplicitDeclarationsAndPrioritySelection", TestV10ExplicitDeclarationsAndPrioritySelection);
    RunCase(ctx, "V10_02_DualMatrixDprOrientationAndRmlUiHit", TestV10DualMatrixDprOrientationAndRmlUiHit);
    RunCase(ctx, "V10_03_FollowTargetGroupBlendShakeAndRedrawDedup", TestV10FollowTargetGroupBlendShakeAndRedrawDedup);
    RunCase(ctx, "V10_04_NegativeCoordinateSeamlessParallax", TestV10NegativeCoordinateSeamlessParallax);
    RunCase(ctx, "V13_01_PremulGroupAlphaAndReadbackFootprint", TestV13PremulGroupAlphaAndReadbackFootprint);
    RunCase(ctx, "V13_02_GraphPreflightAndFeedbackLoopRejection", TestV13GraphPreflightAndFeedbackLoopRejection);
    RunCase(ctx, "V13_03_LogicalPoolF40ToF43AndHistoryDoubleBuffer", TestV13LogicalPoolF40ToF43AndHistoryDoubleBuffer);
    RunCase(ctx, "V13_04_FenceGatedReuseDePaddingOooAndDeviceLost", TestV13FenceGatedReuseDePaddingOooAndDeviceLost);
    RunCase(ctx, "V13_05_BatchPublicationAtomicity", TestV13BatchPublicationAtomicity);

    std::printf("NOVA_P13_TESTS summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
                static_cast<unsigned long long>(ctx.cases), static_cast<unsigned long long>(ctx.checks),
                static_cast<unsigned long long>(ctx.failures), static_cast<unsigned long long>(ctx.failedCases));
    return ctx.failures == 0 ? 0 : 1;
}
