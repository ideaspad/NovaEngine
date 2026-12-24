#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>

#include "camera2d.hpp"
#include "memory/allocator.hpp"
#include "memory/ownership.hpp"

namespace {

using namespace nova;
using namespace nova::camera;

struct TestContext {
    // A single camera system is 24 KiB on wasm32. Keep systems off the 64 KiB stack,
    // including when the compiler inlines multiple test cases into main.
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

#define NOVA_CHECK(ctx, ...) (ctx).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)

void RunCase(TestContext& ctx, const char* name, void (*fn)(TestContext&)) {
    ctx.BeginCase(name);
    fn(ctx);
    NOVA_CHECK(ctx, ctx.heap.ActiveCount() == 0u);
    ctx.EndCase();
}

[[nodiscard]] bool ApproxFloat(float a, float b, float eps = 1e-4f) noexcept { return AbsFloat(a - b) <= eps; }

// ---- CAM-01: Logical-to-physical viewport calculation ---------------------

void TestCam01DocsNumericalExampleAndDprCap(TestContext& ctx) {
    // docs/camera.md §1.3 exact example:
    // Host logical 400x800, design 720x1280, Letterbox, rawDpr 3 capped to maxDpr 2.
    ScreenAdapterConfig cfg;
    cfg.designWidth = 720.0f;
    cfg.designHeight = 1280.0f;
    cfg.scaleMode = ScaleMode::Letterbox;
    cfg.safePolicy = SafeAreaPolicy::WorldFullBleed_UIInset;
    cfg.maxDpr = 2.0f;
    cfg.renderScale = 1.0f;

    ScreenAdapter adapter;
    NOVA_CHECK(ctx, adapter.Configure(cfg).IsOk());

    SurfaceMetrics m3;
    m3.logicalWidth = 400u;
    m3.logicalHeight = 800u;
    m3.physicalWidth = 1200u; // rawDpr = 3 -> 1200x2400 raw physical
    m3.physicalHeight = 2400u;
    m3.rawDpr = 3.0f;
    NOVA_CHECK(ctx, adapter.CommitMetrics(m3).IsOk());

    const ScreenLayout& l3 = adapter.Layout();
    const float expectedScale = 400.0f / 720.0f;
    const float expectedBar = (800.0f - 1280.0f * expectedScale) * 0.5f; // ~44.444444
    NOVA_CHECK(ctx, l3.active && !l3.minimized);
    NOVA_CHECK(ctx, l3.metricsRevision == 1u);
    NOVA_CHECK(ctx, ApproxFloat(l3.scaleFactor, expectedScale, 1e-6f));
    NOVA_CHECK(ctx, l3.logicalCanvasSize.ApproxEquals(Vec2(720.0f, 1280.0f), 1e-5f));
    NOVA_CHECK(ctx, l3.viewportOffset.ApproxEquals(Vec2(0.0f, expectedBar), 1e-4f));
    NOVA_CHECK(ctx, ApproxFloat(l3.effectiveRect.position.x, 0.0f, 1e-4f));
    NOVA_CHECK(ctx, ApproxFloat(l3.effectiveRect.position.y, expectedBar, 1e-4f));
    NOVA_CHECK(ctx, ApproxFloat(l3.effectiveRect.size.x, 400.0f, 1e-4f));
    NOVA_CHECK(ctx, ApproxFloat(l3.effectiveRect.size.y, 1280.0f * expectedScale, 1e-3f));

    // DPR cap: effectiveDpr = min(3, 2) = 2; framebufferSize = 800x1600 (NOT double-multiplied!).
    NOVA_CHECK(ctx, ApproxFloat(l3.rawDpr, 3.0f, 1e-6f));
    NOVA_CHECK(ctx, ApproxFloat(l3.effectiveDpr, 2.0f, 1e-6f));
    NOVA_CHECK(ctx, l3.framebufferSize == Extent2U{800u, 1600u});
    NOVA_CHECK(ctx, l3.framebufferRect.x == 0);
    NOVA_CHECK(ctx, l3.framebufferRect.width == 800u);
    NOVA_CHECK(ctx, l3.framebufferRect.y == 89); // round(44.4444 * 2) = 89
    NOVA_CHECK(ctx, l3.framebufferRect.height == 1422u);

    // Center (200, 400) -> (360, 640); top bar (200, 20) -> OutsideViewport; bottom bar (200, 780) -> OutsideViewport.
    const HostToDesignResult center3 = adapter.HostToDesign(Vec2(200.0f, 400.0f));
    NOVA_CHECK(ctx, center3.status == HostToDesignStatus::Inside);
    NOVA_CHECK(ctx, center3.designPos.ApproxEquals(Vec2(360.0f, 640.0f), 1e-4f));

    const HostToDesignResult topBar = adapter.HostToDesign(Vec2(200.0f, 20.0f));
    NOVA_CHECK(ctx, topBar.status == HostToDesignStatus::OutsideViewport);
    const HostToDesignResult botBar = adapter.HostToDesign(Vec2(200.0f, 780.0f));
    NOVA_CHECK(ctx, botBar.status == HostToDesignStatus::OutsideViewport);

    // Verify HostToFramebuffer uses actual physical/logical ratio (2.0), never double-multiplying DPR.
    const Result<Vec2> fbCenter = l3.HostToFramebuffer(Vec2(200.0f, 400.0f));
    NOVA_CHECK(ctx, fbCenter.IsOk() && fbCenter.Value().ApproxEquals(Vec2(400.0f, 800.0f), 1e-4f));

    // Compare across DPR 1.0, 1.5, 2.0, 3.0: logical hit coordinates remain IDENTICAL.
    const float dprs[4] = {1.0f, 1.5f, 2.0f, 3.0f};
    for (int i = 0; i < 4; ++i) {
        SurfaceMetrics md;
        md.logicalWidth = 400u;
        md.logicalHeight = 800u;
        md.rawDpr = dprs[i];
        NOVA_CHECK(ctx, adapter.CommitMetrics(md).IsOk());
        const HostToDesignResult hit = adapter.HostToDesign(Vec2(200.0f, 400.0f));
        NOVA_CHECK(ctx, hit.status == HostToDesignStatus::Inside);
        NOVA_CHECK(ctx, hit.designPos.ApproxEquals(center3.designPos, 1e-6f));
        const float expectedEffDpr = dprs[i] < 2.0f ? dprs[i] : 2.0f;
        NOVA_CHECK(ctx, ApproxFloat(adapter.Layout().effectiveDpr, expectedEffDpr, 1e-6f));
    }

    std::printf("TRACE CAM01_EXAMPLE scale=%.6f offset=(%.4f,%.4f) center=(%.4f,%.4f) fb=%ux%u\n",
                static_cast<double>(l3.scaleFactor), static_cast<double>(l3.viewportOffset.x),
                static_cast<double>(l3.viewportOffset.y), static_cast<double>(center3.designPos.x),
                static_cast<double>(center3.designPos.y), l3.framebufferSize.width, l3.framebufferSize.height);
}

void TestCam01AllScaleModesRenderScaleAndSplitScreen(TestContext& ctx) {
    // Verify all 5 ScaleModes on landscape 1600x900 with design 720x1280.
    SurfaceMetrics landscape;
    landscape.logicalWidth = 1600u;
    landscape.logicalHeight = 900u;
    landscape.rawDpr = 2.0f;

    struct ModeExpectation {
        ScaleMode mode;
        float expectedScale;
        Vec2 expectedCanvas;
        Vec2 expectedOffset;
    };
    const float sW = 1600.0f / 720.0f;
    const float sH = 900.0f / 1280.0f;
    const ModeExpectation cases[5] = {
        {ScaleMode::FitWidth, sW, Vec2(720.0f, 900.0f / sW), Vec2(0.0f, 0.0f)},
        {ScaleMode::FitHeight, sH, Vec2(1600.0f / sH, 1280.0f), Vec2(0.0f, 0.0f)},
        {ScaleMode::Expand, sH, Vec2(1600.0f / sH, 900.0f / sH), Vec2(0.0f, 0.0f)},
        {ScaleMode::Letterbox, sH, Vec2(720.0f, 1280.0f), Vec2((1600.0f - 720.0f * sH) * 0.5f, 0.0f)},
        {ScaleMode::Cover, sW, Vec2(720.0f, 1280.0f), Vec2(0.0f, (900.0f - 1280.0f * sW) * 0.5f)},
    };

    for (int i = 0; i < 5; ++i) {
        ScreenAdapterConfig cfg;
        cfg.designWidth = 720.0f;
        cfg.designHeight = 1280.0f;
        cfg.scaleMode = cases[i].mode;
        cfg.maxDpr = 2.0f;
        cfg.renderScale = 1.0f;

        ScreenAdapter adapter;
        NOVA_CHECK(ctx, adapter.Configure(cfg).IsOk());
        NOVA_CHECK(ctx, adapter.CommitMetrics(landscape).IsOk());

        const ScreenLayout& layout = adapter.Layout();
        NOVA_CHECK(ctx, ApproxFloat(layout.scaleFactor, cases[i].expectedScale, 1e-5f));
        NOVA_CHECK(ctx, layout.logicalCanvasSize.ApproxEquals(cases[i].expectedCanvas, 1e-3f));
        NOVA_CHECK(ctx, layout.viewportOffset.ApproxEquals(cases[i].expectedOffset, 1e-3f));

        // Round-trip center of effectiveRect.
        const Vec2 hostCenter = layout.effectiveRect.Center();
        const HostToDesignResult toDesign = layout.HostToDesign(hostCenter);
        NOVA_CHECK(ctx, toDesign.IsInside());
        const Result<Vec2> backHost = layout.DesignToHost(toDesign.designPos);
        NOVA_CHECK(ctx, backHost.IsOk() && backHost.Value().ApproxEquals(hostCenter, 1e-4f));

        // Verify renderScale affects ONLY internalRenderTargetSize, never UI or logical coordinates.
        ScreenAdapterConfig halfRes = cfg;
        halfRes.renderScale = 0.5f;
        NOVA_CHECK(ctx, adapter.UpdateConfig(halfRes).IsOk());
        const ScreenLayout& halfLayout = adapter.Layout();
        NOVA_CHECK(ctx, ApproxFloat(halfLayout.scaleFactor, layout.scaleFactor, 1e-6f));
        NOVA_CHECK(ctx, halfLayout.logicalCanvasSize.ApproxEquals(layout.logicalCanvasSize, 1e-6f));
        NOVA_CHECK(ctx, halfLayout.viewportOffset.ApproxEquals(layout.viewportOffset, 1e-6f));
        NOVA_CHECK(ctx, halfLayout.effectiveRect.ApproxEquals(layout.effectiveRect, 1e-6f));
        NOVA_CHECK(ctx, halfLayout.framebufferRect == layout.framebufferRect);
        NOVA_CHECK(ctx, halfLayout.HostToDesign(hostCenter).designPos.ApproxEquals(toDesign.designPos, 1e-6f));
        NOVA_CHECK(ctx, halfLayout.internalRenderTargetSize.width == layout.framebufferRect.width / 2u);
        NOVA_CHECK(ctx, halfLayout.internalRenderTargetSize.height == layout.framebufferRect.height / 2u);
    }

    // Odd-pixel split-screen: unified boundary rounding produces zero gap and zero overlap.
    SurfaceMetrics oddSurface;
    oddSurface.logicalWidth = 801u;
    oddSurface.logicalHeight = 601u;
    oddSurface.rawDpr = 1.5f;

    ScreenAdapter leftAdapter;
    ScreenAdapter rightAdapter;
    ScreenAdapterConfig splitCfg;
    splitCfg.designWidth = 400.0f;
    splitCfg.designHeight = 600.0f;
    splitCfg.scaleMode = ScaleMode::Expand;
    splitCfg.maxDpr = 2.0f;
    NOVA_CHECK(ctx, leftAdapter.Configure(splitCfg, NormalizedViewport{0.0f, 0.0f, 0.5f, 1.0f}).IsOk());
    NOVA_CHECK(ctx, rightAdapter.Configure(splitCfg, NormalizedViewport{0.5f, 0.0f, 0.5f, 1.0f}).IsOk());
    NOVA_CHECK(ctx, leftAdapter.CommitMetrics(oddSurface).IsOk());
    NOVA_CHECK(ctx, rightAdapter.CommitMetrics(oddSurface).IsOk());

    const Rect2 leftVp = leftAdapter.Layout().normalizedViewportLogical;
    const Rect2 rightVp = rightAdapter.Layout().normalizedViewportLogical;
    NOVA_CHECK(ctx, ApproxFloat(leftVp.End().x, rightVp.position.x, 1e-6f));
    NOVA_CHECK(ctx, ApproxFloat(leftVp.size.x + rightVp.size.x, 801.0f, 1e-6f));

    const PixelRect leftFb = leftAdapter.Layout().framebufferRect;
    const PixelRect rightFb = rightAdapter.Layout().framebufferRect;
    NOVA_CHECK(ctx, leftFb.x + static_cast<int32_t>(leftFb.width) == rightFb.x);
    NOVA_CHECK(ctx, leftFb.width + rightFb.width == leftAdapter.Layout().framebufferSize.width);
}

void TestCam01ZeroSizeGuardMinimizedAndRestore(TestContext& ctx) {
    ScreenAdapter adapter;
    ScreenAdapterConfig cfg;
    cfg.designWidth = 720.0f;
    cfg.designHeight = 1280.0f;
    cfg.scaleMode = ScaleMode::Letterbox;
    NOVA_CHECK(ctx, adapter.Configure(cfg).IsOk());

    // Start normal.
    SurfaceMetrics normal;
    normal.logicalWidth = 400u;
    normal.logicalHeight = 800u;
    normal.rawDpr = 2.0f;
    NOVA_CHECK(ctx, adapter.CommitMetrics(normal).IsOk());
    NOVA_CHECK(ctx, adapter.Layout().active && !adapter.Layout().minimized);

    // Minimize (0x0, 0x800, 400x0): no division by zero, explicit minimized state.
    const Extent2U zeroCases[3] = {{0u, 0u}, {0u, 800u}, {400u, 0u}};
    for (int i = 0; i < 3; ++i) {
        SurfaceMetrics minM;
        minM.logicalWidth = zeroCases[i].width;
        minM.logicalHeight = zeroCases[i].height;
        minM.rawDpr = 2.0f;
        NOVA_CHECK(ctx, adapter.CommitMetrics(minM).IsOk());
        NOVA_CHECK(ctx, adapter.Layout().minimized && !adapter.Layout().active);
        NOVA_CHECK(ctx, ApproxFloat(adapter.Layout().scaleFactor, 0.0f, 1e-6f));
        NOVA_CHECK(ctx, adapter.Layout().framebufferSize == Extent2U{0u, 0u});
        NOVA_CHECK(ctx, adapter.Layout().internalRenderTargetSize == Extent2U{0u, 0u});
        NOVA_CHECK(ctx, adapter.HostToDesign(Vec2(100.0f, 100.0f)).status == HostToDesignStatus::Minimized);
        NOVA_CHECK(ctx, adapter.DesignToHost(Vec2(360.0f, 640.0f)).Code() == ErrorCode::InvalidState);
    }

    // Restore cleanly.
    NOVA_CHECK(ctx, adapter.CommitMetrics(normal).IsOk());
    NOVA_CHECK(ctx, adapter.Layout().active && !adapter.Layout().minimized);
    NOVA_CHECK(ctx, adapter.MetricsRevision() == 5u);
    const HostToDesignResult restored = adapter.HostToDesign(Vec2(200.0f, 400.0f));
    NOVA_CHECK(ctx, restored.IsInside() && restored.designPos.ApproxEquals(Vec2(360.0f, 640.0f), 1e-4f));

    // Invalid configs must be rejected.
    ScreenAdapterConfig bad = cfg;
    bad.designWidth = 0.0f;
    NOVA_CHECK(ctx, ValidateScreenAdapterConfig(bad).Code() == ErrorCode::InvalidArgument);
    bad = cfg;
    bad.maxDpr = -1.0f;
    NOVA_CHECK(ctx, ValidateScreenAdapterConfig(bad).Code() == ErrorCode::InvalidArgument);
    bad = cfg;
    bad.renderScale = std::numeric_limits<float>::quiet_NaN();
    NOVA_CHECK(ctx, ValidateScreenAdapterConfig(bad).Code() == ErrorCode::InvalidArgument);
}

// ---- CAM-02: Safe area policies, anti-double-deduction, occlusions --------

void TestCam02AntiDoubleDeductionDocsExample(TestContext& ctx) {
    // docs/camera.md §1.3 counter-example:
    // 400x800, design 720x1280, Letterbox -> black bar = 44.4444..., s = 400/720.
    // Top safe inset = 60 -> HUD extra design padding = (60 - 44.4444...) / s = 28.0 (NOT 108!).
    // Top safe inset = 30 (< 44.4444...) -> HUD extra design padding = 0.0!
    ScreenAdapterConfig cfg;
    cfg.designWidth = 720.0f;
    cfg.designHeight = 1280.0f;
    cfg.scaleMode = ScaleMode::Letterbox;
    cfg.safePolicy = SafeAreaPolicy::WorldFullBleed_UIInset;
    cfg.maxDpr = 2.0f;

    ScreenAdapter adapter;
    NOVA_CHECK(ctx, adapter.Configure(cfg).IsOk());

    SurfaceMetrics m60;
    m60.logicalWidth = 400u;
    m60.logicalHeight = 800u;
    m60.rawDpr = 2.0f;
    m60.safeArea = SafeAreaInsets{60.0f, 0.0f, 0.0f, 0.0f};
    NOVA_CHECK(ctx, adapter.CommitMetrics(m60).IsOk());

    const SafeAreaInsets pad60 = adapter.Layout().uiDesignPadding;
    NOVA_CHECK(ctx, ApproxFloat(pad60.top, 28.0f, 1e-3f));
    NOVA_CHECK(ctx, !ApproxFloat(pad60.top, 108.0f, 1.0f));
    NOVA_CHECK(ctx, ApproxFloat(pad60.bottom, 0.0f, 1e-5f));
    NOVA_CHECK(ctx, ApproxFloat(pad60.left, 0.0f, 1e-5f));
    NOVA_CHECK(ctx, ApproxFloat(pad60.right, 0.0f, 1e-5f));

    // Top safe inset = 30 (< 44.4444... black bar): extra HUD padding MUST be 0!
    SurfaceMetrics m30 = m60;
    m30.safeArea = SafeAreaInsets{30.0f, 0.0f, 0.0f, 0.0f};
    NOVA_CHECK(ctx, adapter.CommitMetrics(m30).IsOk());
    NOVA_CHECK(ctx, ApproxFloat(adapter.Layout().uiDesignPadding.top, 0.0f, 1e-5f));

    // InsetAll: world & UI both constrained before ScaleMode -> extra HUD padding = 0 (no double deduction).
    ScreenAdapterConfig insetAllCfg = cfg;
    insetAllCfg.safePolicy = SafeAreaPolicy::InsetAll;
    NOVA_CHECK(ctx, adapter.UpdateConfig(insetAllCfg).IsOk());
    NOVA_CHECK(ctx, adapter.CommitMetrics(m60).IsOk());
    NOVA_CHECK(ctx, ApproxFloat(adapter.Layout().worldHostRect.position.y, 60.0f, 1e-4f));
    NOVA_CHECK(ctx, ApproxFloat(adapter.Layout().worldHostRect.size.y, 740.0f, 1e-4f));
    NOVA_CHECK(ctx, adapter.Layout().uiDesignPadding.ApproxEquals(SafeAreaInsets{0.0f, 0.0f, 0.0f, 0.0f}, 1e-5f));

    // Ignore: world full bleed, extra HUD padding = 0.
    ScreenAdapterConfig ignoreCfg = cfg;
    ignoreCfg.safePolicy = SafeAreaPolicy::Ignore;
    NOVA_CHECK(ctx, adapter.UpdateConfig(ignoreCfg).IsOk());
    NOVA_CHECK(ctx, ApproxFloat(adapter.Layout().worldHostRect.position.y, 0.0f, 1e-4f));
    NOVA_CHECK(ctx, ApproxFloat(adapter.Layout().worldHostRect.size.y, 800.0f, 1e-4f));
    NOVA_CHECK(ctx, adapter.Layout().uiDesignPadding.ApproxEquals(SafeAreaInsets{0.0f, 0.0f, 0.0f, 0.0f}, 1e-5f));

    std::printf("TRACE CAM02_SAFE_PAD top60=%.4f top30=%.4f\n", static_cast<double>(pad60.top),
                static_cast<double>(0.0f));
}

void TestCam02RotationOcclusionsAndNegativeAreaRejection(TestContext& ctx) {
    ScreenAdapterConfig cfg;
    cfg.designWidth = 720.0f;
    cfg.designHeight = 1280.0f;
    cfg.scaleMode = ScaleMode::Expand;
    cfg.safePolicy = SafeAreaPolicy::WorldFullBleed_UIInset;

    ScreenAdapter adapter;
    NOVA_CHECK(ctx, adapter.Configure(cfg).IsOk());

    // Portrait with notch + mobile browser/Web host overlay capsule + IME keyboard.
    SurfaceMetrics portrait;
    portrait.revision = 10u;
    portrait.logicalWidth = 400u;
    portrait.logicalHeight = 800u;
    portrait.rawDpr = 2.0f;
    portrait.safeArea = SafeAreaInsets{44.0f, 34.0f, 0.0f, 0.0f};
    NOVA_CHECK(ctx, portrait.TryAddOcclusion(OcclusionKind::HostControl, Rect2(Vec2(300.0f, 8.0f), Vec2(87.0f, 32.0f))));
    NOVA_CHECK(ctx, portrait.TryAddOcclusion(OcclusionKind::IME, Rect2(Vec2(0.0f, 500.0f), Vec2(400.0f, 300.0f))));
    NOVA_CHECK(ctx, adapter.CommitMetrics(portrait).IsOk());

    const ScreenLayout pLayout = adapter.Layout();
    NOVA_CHECK(ctx, pLayout.metricsRevision == 10u);
    NOVA_CHECK(ctx, pLayout.HasOcclusion(OcclusionKind::HostControl));
    NOVA_CHECK(ctx, pLayout.HasOcclusion(OcclusionKind::IME));
    NOVA_CHECK(ctx, !pLayout.HasOcclusion(OcclusionKind::Hinge));
    // Permanent safe rect keeps bottom = 800 - 34 = 766 (NOT polluted by temporary IME!).
    NOVA_CHECK(ctx, ApproxFloat(pLayout.uiSafeLogicalRect.position.y, 44.0f, 1e-4f));
    NOVA_CHECK(ctx, ApproxFloat(pLayout.uiSafeLogicalRect.End().y, 766.0f, 1e-4f));
    // Temporary unoccluded rect trims bottom to IME top (500).
    NOVA_CHECK(ctx, ApproxFloat(pLayout.uiUnoccludedLogicalRect.position.y, 44.0f, 1e-4f));
    NOVA_CHECK(ctx, ApproxFloat(pLayout.uiUnoccludedLogicalRect.End().y, 500.0f, 1e-4f));

    // Rotate to landscape (800x400), close IME, add foldable hinge occlusion -> revision bumps atomically.
    SurfaceMetrics landscape;
    landscape.revision = 11u;
    landscape.logicalWidth = 800u;
    landscape.logicalHeight = 400u;
    landscape.rawDpr = 2.0f;
    landscape.safeArea = SafeAreaInsets{0.0f, 20.0f, 44.0f, 44.0f};
    NOVA_CHECK(ctx, landscape.TryAddOcclusion(OcclusionKind::Hinge, Rect2(Vec2(390.0f, 0.0f), Vec2(20.0f, 400.0f))));
    NOVA_CHECK(ctx, adapter.CommitMetrics(landscape).IsOk());
    NOVA_CHECK(ctx, adapter.MetricsRevision() == 11u);
    NOVA_CHECK(ctx, adapter.Layout().HasOcclusion(OcclusionKind::Hinge));
    NOVA_CHECK(ctx, !adapter.Layout().HasOcclusion(OcclusionKind::IME));
    NOVA_CHECK(ctx, ApproxFloat(adapter.Layout().uiSafeLogicalRect.position.x, 44.0f, 1e-4f));
    NOVA_CHECK(ctx, ApproxFloat(adapter.Layout().uiSafeLogicalRect.End().x, 756.0f, 1e-4f));

    // Snapshot committed layout before negative tests.
    const ScreenLayout committedBeforeFailure = adapter.Layout();

    // Negative-area safe insets (left + right >= width, top + bottom >= height, negative inset) -> rejected!
    SurfaceMetrics badWidth = landscape;
    badWidth.revision = 12u;
    badWidth.safeArea = SafeAreaInsets{0.0f, 0.0f, 400.0f, 400.0f};
    NOVA_CHECK(ctx, adapter.CommitMetrics(badWidth).Code() == ErrorCode::InvalidArgument);

    SurfaceMetrics badHeight = landscape;
    badHeight.revision = 12u;
    badHeight.safeArea = SafeAreaInsets{250.0f, 200.0f, 0.0f, 0.0f};
    NOVA_CHECK(ctx, adapter.CommitMetrics(badHeight).Code() == ErrorCode::InvalidArgument);

    SurfaceMetrics badNeg = landscape;
    badNeg.revision = 12u;
    badNeg.safeArea = SafeAreaInsets{-10.0f, 0.0f, 0.0f, 0.0f};
    NOVA_CHECK(ctx, adapter.CommitMetrics(badNeg).Code() == ErrorCode::InvalidArgument);

    // Out-of-order / stale explicit revision -> VersionMismatch.
    SurfaceMetrics staleRev = landscape;
    staleRev.revision = 11u;
    NOVA_CHECK(ctx, adapter.CommitMetrics(staleRev).Code() == ErrorCode::VersionMismatch);

    // Verify committed metrics and layout are completely untouched after all failed commits.
    NOVA_CHECK(ctx, adapter.MetricsRevision() == committedBeforeFailure.metricsRevision);
    NOVA_CHECK(ctx, adapter.Layout().effectiveRect.ApproxEquals(committedBeforeFailure.effectiveRect, 1e-6f));
    NOVA_CHECK(ctx, adapter.Layout().uiSafeLogicalRect.ApproxEquals(committedBeforeFailure.uiSafeLogicalRect, 1e-6f));
}

// ---- CAM-03: Forward/inverse transforms, singular guard, pixelSnap/bounds -

void TestCam03FourCornersRoundTripAllModes(TestContext& ctx) {
    const ScaleMode modes[5] = {
        ScaleMode::FitWidth, ScaleMode::FitHeight, ScaleMode::Expand, ScaleMode::Letterbox, ScaleMode::Cover,
    };
    const float rotations[3] = {0.0f, 0.42f, -1.15f};
    const float zooms[3] = {0.5f, 1.0f, 2.25f};

    SurfaceMetrics surface;
    surface.logicalWidth = 400u;
    surface.logicalHeight = 800u;
    surface.rawDpr = 2.0f;

    float maxRoundTripErr = 0.0f;

    for (int m = 0; m < 5; ++m) {
        ScreenAdapterConfig cfg;
        cfg.designWidth = 720.0f;
        cfg.designHeight = 1280.0f;
        cfg.scaleMode = modes[m];
        cfg.maxDpr = 2.0f;

        ScreenAdapter adapter;
        NOVA_CHECK(ctx, adapter.Configure(cfg).IsOk());
        NOVA_CHECK(ctx, adapter.CommitMetrics(surface).IsOk());
        const ScreenLayout& layout = adapter.Layout();

        for (int r = 0; r < 3; ++r) {
            for (int z = 0; z < 3; ++z) {
                Camera2DState cam;
                cam.position = Vec2(125.5f, -73.25f);
                cam.rotation = rotations[r];
                cam.zoom = zooms[z];

                const Result<ViewProj2D> vpRes = BuildViewProj2D(layout, cam, false);
                NOVA_CHECK(ctx, vpRes.IsOk() && vpRes.Value().valid);
                const ViewProj2D& vp = vpRes.Value();

                // Verify all 4 corners + center of effectiveRect round-trip Screen -> World -> Screen and World -> Screen -> World.
                const Rect2 er = layout.effectiveRect;
                const Vec2 screenSamples[5] = {
                    er.position,
                    Vec2(er.End().x, er.position.y),
                    Vec2(er.position.x, er.End().y),
                    er.End(),
                    er.Center(),
                };

                for (int k = 0; k < 5; ++k) {
                    const Result<Vec2> wRes = TransformScreenToWorld(vp, layout, screenSamples[k], 1e-4f);
                    NOVA_CHECK(ctx, wRes.IsOk());
                    const Result<ProjectedPoint2D> sBack = TransformWorldToScreen(vp, layout, wRes.Value(), 1e-4f);
                    NOVA_CHECK(ctx, sBack.IsOk() && sBack.Value().insideViewport);
                    const float errS = (sBack.Value().screenLogicalPos - screenSamples[k]).Length();
                    if (errS > maxRoundTripErr) {
                        maxRoundTripErr = errS;
                    }
                    NOVA_CHECK(ctx, errS <= 1e-3f);

                    const Result<Vec2> wBack = TransformScreenToWorld(vp, layout, sBack.Value().screenLogicalPos, 1e-4f);
                    NOVA_CHECK(ctx, wBack.IsOk());
                    const float errW = (wBack.Value() - wRes.Value()).Length();
                    NOVA_CHECK(ctx, errW <= 1e-3f);
                }

                // In Letterbox mode, black bar clicks MUST be rejected!
                if (modes[m] == ScaleMode::Letterbox) {
                    NOVA_CHECK(ctx, TransformScreenToWorld(vp, layout, Vec2(200.0f, 20.0f)).Code() ==
                                        ErrorCode::InvalidArgument);
                    NOVA_CHECK(ctx, TransformScreenToWorld(vp, layout, Vec2(200.0f, 780.0f)).Code() ==
                                        ErrorCode::InvalidArgument);
                }
            }
        }
    }

    NOVA_CHECK(ctx, maxRoundTripErr < 0.01f);
    std::printf("TRACE CAM03_ROUNDTRIP max_err=%.6f\n", static_cast<double>(maxRoundTripErr));
}

void TestCam03SingularAndInvalidGuards(TestContext& ctx) {
    ScreenAdapter adapter;
    ScreenAdapterConfig cfg;
    cfg.designWidth = 720.0f;
    cfg.designHeight = 1280.0f;
    cfg.scaleMode = ScaleMode::Expand;
    NOVA_CHECK(ctx, adapter.Configure(cfg).IsOk());
    SurfaceMetrics sm;
    sm.logicalWidth = 720u;
    sm.logicalHeight = 1280u;
    sm.rawDpr = 1.0f;
    NOVA_CHECK(ctx, adapter.CommitMetrics(sm).IsOk());
    const ScreenLayout& layout = adapter.Layout();

    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    const float infVal = std::numeric_limits<float>::infinity();

    // Non-positive / NaN / Inf zoom rejected.
    Camera2DState badCam;
    badCam.zoom = 0.0f;
    NOVA_CHECK(ctx, BuildViewProj2D(layout, badCam, false).Code() == ErrorCode::InvalidArgument);
    badCam.zoom = -2.0f;
    NOVA_CHECK(ctx, BuildViewProj2D(layout, badCam, false).Code() == ErrorCode::InvalidArgument);
    badCam.zoom = nanVal;
    NOVA_CHECK(ctx, BuildViewProj2D(layout, badCam, false).Code() == ErrorCode::InvalidArgument);
    badCam.zoom = infVal;
    NOVA_CHECK(ctx, BuildViewProj2D(layout, badCam, false).Code() == ErrorCode::InvalidArgument);

    // Non-finite position / rotation / invalid depth range rejected.
    badCam = Camera2DState{};
    badCam.position = Vec2(nanVal, 0.0f);
    NOVA_CHECK(ctx, BuildViewProj2D(layout, badCam, false).Code() == ErrorCode::InvalidArgument);
    badCam = Camera2DState{};
    badCam.rotation = infVal;
    NOVA_CHECK(ctx, BuildViewProj2D(layout, badCam, false).Code() == ErrorCode::InvalidArgument);
    badCam = Camera2DState{};
    badCam.nearZ = 100.0f;
    badCam.farZ = 100.0f;
    NOVA_CHECK(ctx, BuildViewProj2D(layout, badCam, false).Code() == ErrorCode::InvalidArgument);

    // Singular / degenerate ViewProj2D must explicitly fail with SingularMatrix (never false hit).
    ViewProj2D zeroVp{};
    zeroVp.valid = true;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            zeroVp.worldToScreen.m[r][c] = 0.0f;
            zeroVp.screenToWorld.m[r][c] = 0.0f;
        }
    }
    NOVA_CHECK(ctx, TransformScreenToWorld(zeroVp, layout, Vec2(360.0f, 640.0f)).Code() == ErrorCode::SingularMatrix);
    NOVA_CHECK(ctx, TransformWorldToScreen(zeroVp, layout, Vec2(0.0f, 0.0f)).Code() == ErrorCode::SingularMatrix);

    // Rank-1 singular matrix (det == 0).
    ViewProj2D rank1Vp{};
    rank1Vp.valid = true;
    rank1Vp.worldToScreen.m[0][0] = 1.0f;
    rank1Vp.worldToScreen.m[0][1] = 2.0f;
    rank1Vp.worldToScreen.m[1][0] = 2.0f;
    rank1Vp.worldToScreen.m[1][1] = 4.0f;
    rank1Vp.screenToWorld = rank1Vp.worldToScreen;
    NOVA_CHECK(ctx, TransformScreenToWorld(rank1Vp, layout, Vec2(360.0f, 640.0f)).Code() == ErrorCode::SingularMatrix);

    // Invalid (valid == false) ViewProj2D.
    ViewProj2D uninitVp{};
    NOVA_CHECK(ctx, TransformScreenToWorld(uninitVp, layout, Vec2(360.0f, 640.0f)).Code() == ErrorCode::SingularMatrix);

    // Non-finite input point rejected.
    const Result<ViewProj2D> goodVp = BuildViewProj2D(layout, Camera2DState{}, false);
    NOVA_CHECK(ctx, goodVp.IsOk());
    NOVA_CHECK(ctx, TransformScreenToWorld(goodVp.Value(), layout, Vec2(nanVal, 640.0f)).Code() ==
                        ErrorCode::InvalidArgument);
}

void TestCam03PixelSnapAndSmallBoundsAutoCenter(TestContext& ctx) {
    ScreenAdapterConfig cfg;
    cfg.designWidth = 320.0f;
    cfg.designHeight = 180.0f;
    cfg.scaleMode = ScaleMode::Letterbox;
    cfg.maxDpr = 2.0f;

    SurfaceMetrics sm;
    sm.logicalWidth = 320u;
    sm.logicalHeight = 180u;
    sm.rawDpr = 1.0f;

    auto systemOwner = MakeUnique<Camera2DSystem>(ctx.heap.Context());
    NOVA_CHECK(ctx, systemOwner);
    if (!systemOwner) {
        return;
    }
    Camera2DSystem& system = *systemOwner;
    NOVA_CHECK(ctx, system.RegisterViewport(1u, cfg).IsOk());
    NOVA_CHECK(ctx, system.CommitSurfaceMetrics(1u, sm).IsOk());

    // PixelSnap applies ONLY to visual matrix, NEVER mutates authoritative position.
    Camera2DState state;
    state.position = Vec2(10.33f, 20.67f);
    state.zoom = 1.0f;
    state.pixelSnap = true;
    NOVA_CHECK(ctx, system.SetCameraState(1u, state).IsOk());

    const Result<Camera2DSnapshot> snapRes = system.GetSnapshot(1u);
    NOVA_CHECK(ctx, snapRes.IsOk());
    const Camera2DSnapshot& snap = snapRes.Value();
    // Authoritative fixed position is untouched!
    NOVA_CHECK(ctx, snap.fixedState.position.ApproxEquals(Vec2(10.33f, 20.67f), 1e-6f));
    // FixedTick center projects back to exact fractional (10.33, 20.67).
    const Result<Vec2> fixedCenter =
        system.ScreenToWorld2D(snap.Token(), Vec2(160.0f, 90.0f), CameraSample::FixedTick);
    NOVA_CHECK(ctx, fixedCenter.IsOk() && fixedCenter.Value().ApproxEquals(Vec2(10.33f, 20.67f), 1e-5f));
    // InterpolatedVisual center snaps to integer pixel grid (10.0, 21.0)!
    const Result<Vec2> visualCenter =
        system.ScreenToWorld2D(snap.Token(), Vec2(160.0f, 90.0f), CameraSample::InterpolatedVisual);
    NOVA_CHECK(ctx, visualCenter.IsOk() && visualCenter.Value().ApproxEquals(Vec2(10.0f, 21.0f), 1e-5f));

    // ClampToBounds: small map (< visible 320x180) auto-centers with zero jitter.
    const Rect2 smallMap(Vec2(100.0f, 50.0f), Vec2(160.0f, 80.0f)); // Center = (180, 90)
    const Vec2 probes[4] = {Vec2(-500.0f, -500.0f), Vec2(1000.0f, 1000.0f), Vec2(179.9f, 90.1f), Vec2(180.1f, 89.9f)};
    for (int i = 0; i < 4; ++i) {
        const Vec2 clamped = ClampCameraPositionToBounds(probes[i], 0.0f, 1.0f, Vec2(320.0f, 180.0f), smallMap);
        NOVA_CHECK(ctx, clamped.ApproxEquals(Vec2(180.0f, 90.0f), 1e-6f));
    }

    // ClampToBounds: large map clamps to [min + halfView, max - halfView].
    const Rect2 largeMap(Vec2(0.0f, 0.0f), Vec2(1000.0f, 600.0f));
    const Vec2 clampedLow = ClampCameraPositionToBounds(Vec2(10.0f, 10.0f), 0.0f, 1.0f, Vec2(320.0f, 180.0f), largeMap);
    NOVA_CHECK(ctx, clampedLow.ApproxEquals(Vec2(160.0f, 90.0f), 1e-5f));
    const Vec2 clampedHigh =
        ClampCameraPositionToBounds(Vec2(990.0f, 590.0f), 0.0f, 1.0f, Vec2(320.0f, 180.0f), largeMap);
    NOVA_CHECK(ctx, clampedHigh.ApproxEquals(Vec2(840.0f, 510.0f), 1e-5f));

    // Asymmetric map: small X (width 200 < 320 -> auto-center X=100), large Y (height 600 > 180 -> clamp Y).
    const Rect2 asymMap(Vec2(0.0f, 0.0f), Vec2(200.0f, 600.0f));
    const Vec2 clampedAsym = ClampCameraPositionToBounds(Vec2(500.0f, 10.0f), 0.0f, 1.0f, Vec2(320.0f, 180.0f), asymMap);
    NOVA_CHECK(ctx, clampedAsym.ApproxEquals(Vec2(100.0f, 90.0f), 1e-5f));
}

// ---- CAM-04: Multi-viewport double-buffered snapshots & stale click guard -

void TestCam04MultiViewportSnapshotsAndStaleGuard(TestContext& ctx) {
    auto systemOwner = MakeUnique<Camera2DSystem>(ctx.heap.Context());
    NOVA_CHECK(ctx, systemOwner);
    if (!systemOwner) {
        return;
    }
    Camera2DSystem& system = *systemOwner;

    ScreenAdapterConfig leftCfg;
    leftCfg.designWidth = 400.0f;
    leftCfg.designHeight = 600.0f;
    leftCfg.scaleMode = ScaleMode::Expand;

    ScreenAdapterConfig rightCfg;
    rightCfg.designWidth = 400.0f;
    rightCfg.designHeight = 600.0f;
    rightCfg.scaleMode = ScaleMode::Letterbox;

    NOVA_CHECK(ctx, system.RegisterViewport(1u, leftCfg, NormalizedViewport{0.0f, 0.0f, 0.5f, 1.0f}).IsOk());
    NOVA_CHECK(ctx, system.RegisterViewport(2u, rightCfg, NormalizedViewport{0.5f, 0.0f, 0.5f, 1.0f}).IsOk());
    NOVA_CHECK(ctx, system.RegisterViewport(1u, leftCfg).Code() == ErrorCode::AlreadyExists);
    NOVA_CHECK(ctx, system.ActiveViewportCount() == 2u);

    SurfaceMetrics sm;
    sm.logicalWidth = 800u;
    sm.logicalHeight = 600u;
    sm.rawDpr = 1.0f;
    NOVA_CHECK(ctx, system.CommitSurfaceMetrics(1u, sm).IsOk());
    NOVA_CHECK(ctx, system.CommitSurfaceMetrics(2u, sm).IsOk());

    // Set distinct cameras on viewport 1 and viewport 2.
    Camera2DState cam1;
    cam1.position = Vec2(100.0f, 200.0f);
    Camera2DState cam2;
    cam2.position = Vec2(-500.0f, 300.0f);
    cam2.zoom = 2.0f;
    NOVA_CHECK(ctx, system.SwitchCamera(1u, cam1).IsOk());
    NOVA_CHECK(ctx, system.SwitchCamera(2u, cam2).IsOk());

    const Camera2DSnapshot* ptrBefore = system.TryPeekPublishedSnapshot(1u);
    NOVA_CHECK(ctx, ptrBefore != nullptr);
    const Camera2DSnapshot snap1Copy = *ptrBefore;
    const SnapshotToken vp2TokenBefore = system.GetSnapshotToken(2u).Value();

    // Advance FixedTick on viewport 1 from (100, 200) -> (200, 200), then visual frame at alpha = 0.5.
    Camera2DState cam1Next = cam1;
    cam1Next.position = Vec2(200.0f, 200.0f);
    NOVA_CHECK(ctx, system.StepFixedTick(1u, cam1Next).IsOk());
    const Camera2DSnapshot* ptrAfterTick = system.TryPeekPublishedSnapshot(1u);
    NOVA_CHECK(ctx, ptrAfterTick != nullptr && ptrAfterTick != ptrBefore); // Double buffer swapped!

    NOVA_CHECK(ctx, system.StepVisualFrame(1u, 0.5f, 0.0f).IsOk());
    const Camera2DSnapshot* ptrAfterVisual = system.TryPeekPublishedSnapshot(1u);
    NOVA_CHECK(ctx, ptrAfterVisual == ptrBefore); // Swapped back to the other slot!

    // Viewport 2 MUST be completely unaffected by viewport 1 updates.
    NOVA_CHECK(ctx, system.GetSnapshotToken(2u).Value() == vp2TokenBefore);

    // FixedTick vs InterpolatedVisual samples at alpha = 0.5f.
    const SnapshotToken curToken1 = system.GetSnapshotToken(1u).Value();
    const Result<Vec2> pickFixed =
        system.ScreenToWorld2D(curToken1, Vec2(200.0f, 300.0f), CameraSample::FixedTick);
    const Result<Vec2> pickVisual =
        system.ScreenToWorld2D(curToken1, Vec2(200.0f, 300.0f), CameraSample::InterpolatedVisual);
    NOVA_CHECK(ctx, pickFixed.IsOk() && pickFixed.Value().ApproxEquals(Vec2(200.0f, 200.0f), 1e-4f));
    NOVA_CHECK(ctx, pickVisual.IsOk() && pickVisual.Value().ApproxEquals(Vec2(150.0f, 200.0f), 1e-4f));

    // Stale click generation rejection: old snapshot token from before StepFixedTick fails with StaleLease!
    NOVA_CHECK(ctx, system.ScreenToWorld2D(snap1Copy.Token(), Vec2(200.0f, 300.0f), CameraSample::FixedTick).Code() ==
                        ErrorCode::StaleLease);
    NOVA_CHECK(ctx, system.WorldToScreen2D(snap1Copy.Token(), Vec2(100.0f, 200.0f), CameraSample::FixedTick).Code() ==
                        ErrorCode::StaleLease);

    // Camera switch invalidates previous generation token immediately!
    Camera2DState cam1Switched;
    cam1Switched.position = Vec2(999.0f, -999.0f);
    NOVA_CHECK(ctx, system.SwitchCamera(1u, cam1Switched).IsOk());
    NOVA_CHECK(ctx, system.ScreenToWorld2D(curToken1, Vec2(200.0f, 300.0f), CameraSample::FixedTick).Code() ==
                        ErrorCode::StaleLease);
    const SnapshotToken postSwitchToken = system.GetSnapshotToken(1u).Value();
    NOVA_CHECK(ctx, postSwitchToken.cameraGeneration > curToken1.cameraGeneration);
    const Result<Vec2> postSwitchPick =
        system.ScreenToWorld2D(postSwitchToken, Vec2(200.0f, 300.0f), CameraSample::FixedTick);
    NOVA_CHECK(ctx, postSwitchPick.IsOk() && postSwitchPick.Value().ApproxEquals(Vec2(999.0f, -999.0f), 1e-4f));

    // Resize / rotation bumps metricsRevision -> old token rejected with VersionMismatch!
    SurfaceMetrics rotated;
    rotated.logicalWidth = 600u;
    rotated.logicalHeight = 800u;
    rotated.rawDpr = 1.0f;
    NOVA_CHECK(ctx, system.CommitSurfaceMetrics(1u, rotated).IsOk());
    NOVA_CHECK(ctx, system.ScreenToWorld2D(postSwitchToken, Vec2(200.0f, 300.0f), CameraSample::FixedTick).Code() ==
                        ErrorCode::VersionMismatch);

    // Minimize -> active pick rejected with InvalidState; restore -> recovers cleanly!
    SurfaceMetrics minimized;
    minimized.logicalWidth = 0u;
    minimized.logicalHeight = 0u;
    minimized.rawDpr = 1.0f;
    NOVA_CHECK(ctx, system.CommitSurfaceMetrics(1u, minimized).IsOk());
    const SnapshotToken minToken = system.GetSnapshotToken(1u).Value();
    NOVA_CHECK(ctx, system.ScreenToWorld2D(minToken, Vec2(100.0f, 100.0f), CameraSample::FixedTick).Code() ==
                        ErrorCode::InvalidState);

    NOVA_CHECK(ctx, system.CommitSurfaceMetrics(1u, sm).IsOk());
    const SnapshotToken restoredToken = system.GetSnapshotToken(1u).Value();
    NOVA_CHECK(ctx, restoredToken.metricsRevision > minToken.metricsRevision);
    NOVA_CHECK(ctx, restoredToken.cameraGeneration > minToken.cameraGeneration);
    NOVA_CHECK(ctx, system.ScreenToWorld2D(restoredToken, Vec2(200.0f, 300.0f), CameraSample::FixedTick).IsOk());

    // Unregister cleans up slot.
    NOVA_CHECK(ctx, system.UnregisterViewport(2u).IsOk());
    NOVA_CHECK(ctx, system.ActiveViewportCount() == 1u);
    NOVA_CHECK(ctx, system.GetSnapshot(2u).Code() == ErrorCode::NotFound);
}

// ---- CAM-05: Framerate-independent follow, pause, teleport & trauma shake -

void TestCam05FollowFramerateIndependenceDeadzoneLookaheadTeleportPause(TestContext& ctx) {
    // 1. Framerate independence: alpha = 1 - exp(-dt / tau) produces identical result across 1x, 30x, 60x steps.
    const float tau = 0.25f;
    const float totalTime = 0.5f;
    const Vec2 target(100.0f, -50.0f);
    const Vec2 analytical = target * (1.0f - std::exp(-totalTime / tau));

    const int stepCounts[3] = {1, 30, 60};
    Vec2 results[3]{};
    for (int s = 0; s < 3; ++s) {
        Camera2DController ctrl;
        Follow2DConfig fcfg;
        fcfg.dampingTauSeconds = tau;
        NOVA_CHECK(ctx, ctrl.SetFollowConfig(fcfg).IsOk());
        NOVA_CHECK(ctx, ctrl.Teleport(Vec2(0.0f, 0.0f)).IsOk());
        NOVA_CHECK(ctx, ctrl.SetTarget(target).IsOk());
        const float dt = totalTime / static_cast<float>(stepCounts[s]);
        for (int i = 0; i < stepCounts[s]; ++i) {
            const Result<Vec2> stepRes = ctrl.StepFollow(dt);
            NOVA_CHECK(ctx, stepRes.IsOk());
        }
        results[s] = ctrl.FollowPosition();
        NOVA_CHECK(ctx, results[s].ApproxEquals(analytical, 1e-3f));
    }
    NOVA_CHECK(ctx, results[0].ApproxEquals(results[1], 1e-3f));
    NOVA_CHECK(ctx, results[1].ApproxEquals(results[2], 1e-3f));

    // 2. tau <= 0 immediate snap.
    Camera2DController snapCtrl;
    Follow2DConfig snapCfg;
    snapCfg.dampingTauSeconds = 0.0f;
    NOVA_CHECK(ctx, snapCtrl.SetFollowConfig(snapCfg).IsOk());
    NOVA_CHECK(ctx, snapCtrl.Teleport(Vec2(0.0f, 0.0f)).IsOk());
    NOVA_CHECK(ctx, snapCtrl.SetTarget(Vec2(420.0f, -180.0f)).IsOk());
    const Result<Vec2> snapped = snapCtrl.StepFollow(0.016f);
    NOVA_CHECK(ctx, snapped.IsOk() && snapped.Value().ApproxEquals(Vec2(420.0f, -180.0f), 1e-5f));

    // 3. Soft deadzone: inside deadzone -> zero movement; outside -> moves smoothly without overshoot.
    Camera2DController dzCtrl;
    Follow2DConfig dzCfg;
    dzCfg.dampingTauSeconds = 0.1f;
    dzCfg.deadzoneHalfSize = Vec2(20.0f, 10.0f);
    dzCfg.deadzoneSoftness = 10.0f;
    NOVA_CHECK(ctx, dzCtrl.SetFollowConfig(dzCfg).IsOk());
    NOVA_CHECK(ctx, dzCtrl.Teleport(Vec2(0.0f, 0.0f)).IsOk());
    NOVA_CHECK(ctx, dzCtrl.SetTarget(Vec2(15.0f, -8.0f)).IsOk());
    NOVA_CHECK(ctx, dzCtrl.StepFollow(0.1f).Value().ApproxEquals(Vec2(0.0f, 0.0f), 1e-6f));

    NOVA_CHECK(ctx, dzCtrl.SetTarget(Vec2(35.0f, 0.0f)).IsOk());
    const Vec2 moved = dzCtrl.StepFollow(0.1f).Value();
    NOVA_CHECK(ctx, moved.x > 0.0f && moved.x < 15.0f);
    NOVA_CHECK(ctx, ApproxFloat(moved.y, 0.0f, 1e-6f));

    // 4. Lookahead & Teleport history reset.
    Camera2DController lookCtrl;
    Follow2DConfig lookCfg;
    lookCfg.dampingTauSeconds = 0.0f;
    lookCfg.lookaheadTime = 0.5f;
    lookCfg.maxLookaheadDistance = 50.0f;
    lookCfg.lookaheadTauSeconds = 0.0f;
    NOVA_CHECK(ctx, lookCtrl.SetFollowConfig(lookCfg).IsOk());
    NOVA_CHECK(ctx, lookCtrl.Teleport(Vec2(0.0f, 0.0f)).IsOk());
    NOVA_CHECK(ctx, lookCtrl.SetTarget(Vec2(100.0f, 0.0f), Vec2(200.0f, 0.0f)).IsOk());
    const Vec2 withLook = lookCtrl.StepFollow(0.016f).Value();
    // Target 100 + clamped lookahead 50 (raw 200*0.5=100 clamped to 50) = 150.
    NOVA_CHECK(ctx, withLook.ApproxEquals(Vec2(150.0f, 0.0f), 1e-4f));

    // Teleport clears lookahead history and snaps cleanly.
    NOVA_CHECK(ctx, lookCtrl.Teleport(Vec2(5000.0f, -3000.0f)).IsOk());
    NOVA_CHECK(ctx, lookCtrl.FollowPosition().ApproxEquals(Vec2(5000.0f, -3000.0f), 1e-6f));
    NOVA_CHECK(ctx, lookCtrl.LookaheadOffset().ApproxEquals(Vec2(0.0f, 0.0f), 1e-6f));

    // 5. Pause (dt = 0) produces zero movement and zero accumulated jump on resume.
    Camera2DController pauseCtrl;
    Camera2DController refCtrl;
    Follow2DConfig pCfg;
    pCfg.dampingTauSeconds = 0.2f;
    NOVA_CHECK(ctx, pauseCtrl.SetFollowConfig(pCfg).IsOk());
    NOVA_CHECK(ctx, refCtrl.SetFollowConfig(pCfg).IsOk());
    NOVA_CHECK(ctx, pauseCtrl.Teleport(Vec2(0.0f, 0.0f)).IsOk());
    NOVA_CHECK(ctx, refCtrl.Teleport(Vec2(0.0f, 0.0f)).IsOk());
    NOVA_CHECK(ctx, pauseCtrl.SetTarget(Vec2(200.0f, 100.0f)).IsOk());
    NOVA_CHECK(ctx, refCtrl.SetTarget(Vec2(200.0f, 100.0f)).IsOk());

    // Simulate 100 paused frames (dt = 0).
    for (int i = 0; i < 100; ++i) {
        const Result<Vec2> p = pauseCtrl.StepFollow(0.0f);
        NOVA_CHECK(ctx, p.IsOk() && p.Value().ApproxEquals(Vec2(0.0f, 0.0f), 1e-6f));
    }
    // Resume with one single 1/60s step: must match unpaused reference exactly (zero accumulated jump).
    const float oneFrame = 1.0f / 60.0f;
    const Vec2 resumedPos = pauseCtrl.StepFollow(oneFrame).Value();
    const Vec2 refPos = refCtrl.StepFollow(oneFrame).Value();
    NOVA_CHECK(ctx, resumedPos.ApproxEquals(refPos, 1e-6f));

    // Negative / NaN dt must be rejected.
    NOVA_CHECK(ctx, pauseCtrl.StepFollow(-0.01f).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, pauseCtrl.StepFollow(std::numeric_limits<float>::quiet_NaN()).Code() == ErrorCode::InvalidArgument);
}

void TestCam05TraumaShakeDeterministicReducedMotionAndVisualIsolation(TestContext& ctx) {
    auto systemOwner = MakeUnique<Camera2DSystem>(ctx.heap.Context());
    NOVA_CHECK(ctx, systemOwner);
    if (!systemOwner) {
        return;
    }
    Camera2DSystem& system = *systemOwner;
    ScreenAdapterConfig cfg;
    cfg.designWidth = 720.0f;
    cfg.designHeight = 1280.0f;
    cfg.scaleMode = ScaleMode::Expand;
    NOVA_CHECK(ctx, system.RegisterViewport(1u, cfg).IsOk());

    SurfaceMetrics sm;
    sm.logicalWidth = 720u;
    sm.logicalHeight = 1280u;
    sm.rawDpr = 1.0f;
    NOVA_CHECK(ctx, system.CommitSurfaceMetrics(1u, sm).IsOk());

    Follow2DConfig fcfg;
    fcfg.dampingTauSeconds = 0.25f;
    fcfg.lookaheadTime = 0.2f;
    fcfg.maxLookaheadDistance = 40.0f;
    fcfg.lookaheadTauSeconds = 0.1f;

    Shake2DConfig scfg;
    scfg.maxOffsetX = 20.0f;
    scfg.maxOffsetY = 12.0f;
    scfg.maxRotationRadians = 0.04f;
    scfg.traumaDecayPerSecond = 1.0f;
    scfg.frequencyHz = 16.0f;
    scfg.reducedMotion = false;

    NOVA_CHECK(ctx, system.ConfigureController(1u, fcfg, scfg).IsOk());
    NOVA_CHECK(ctx, system.TeleportCamera(1u, Vec2(0.0f, 0.0f)).IsOk());
    NOVA_CHECK(ctx, system.SetFollowTarget(1u, Vec2(100.0f, 50.0f), Vec2(80.0f, -40.0f)).IsOk());
    NOVA_CHECK(ctx, system.AddShakeImpulse(1u, 1.0f, 42u).IsOk());

    // Reference system with NO shake to prove shake NEVER mutates authoritative FixedTick camera!
    auto noShakeSystemOwner = MakeUnique<Camera2DSystem>(ctx.heap.Context());
    NOVA_CHECK(ctx, noShakeSystemOwner);
    if (!noShakeSystemOwner) {
        return;
    }
    Camera2DSystem& noShakeSystem = *noShakeSystemOwner;
    NOVA_CHECK(ctx, noShakeSystem.RegisterViewport(1u, cfg).IsOk());
    NOVA_CHECK(ctx, noShakeSystem.CommitSurfaceMetrics(1u, sm).IsOk());
    NOVA_CHECK(ctx, noShakeSystem.ConfigureController(1u, fcfg, scfg).IsOk());
    NOVA_CHECK(ctx, noShakeSystem.TeleportCamera(1u, Vec2(0.0f, 0.0f)).IsOk());
    NOVA_CHECK(ctx, noShakeSystem.SetFollowTarget(1u, Vec2(100.0f, 50.0f), Vec2(80.0f, -40.0f)).IsOk());

    // Run deterministic 10-step fixed trajectory (dt = 0.05s per step).
    const float dt = 0.05f;
    bool sawNonZeroVisualShake = false;
    Camera2DSnapshot step5Snap{};
    Camera2DSnapshot step10Snap{};
    for (int step = 1; step <= 10; ++step) {
        NOVA_CHECK(ctx, system.StepControllerFixedTick(1u, dt).IsOk());
        NOVA_CHECK(ctx, system.StepVisualFrame(1u, 1.0f, dt).IsOk());

        NOVA_CHECK(ctx, noShakeSystem.StepControllerFixedTick(1u, dt).IsOk());
        NOVA_CHECK(ctx, noShakeSystem.StepVisualFrame(1u, 1.0f, dt).IsOk());

        const Camera2DSnapshot s = system.GetSnapshot(1u).Value();
        const Camera2DSnapshot r = noShakeSystem.GetSnapshot(1u).Value();

        // Authoritative FixedTick position & rotation are 100% isolated from shake!
        NOVA_CHECK(ctx, s.fixedState.position.ApproxEquals(r.fixedState.position, 1e-6f));
        NOVA_CHECK(ctx, ApproxFloat(s.fixedState.rotation, r.fixedState.rotation, 1e-6f));

        // Picking with FixedTick is identical with and without shake!
        const Vec2 pShake = system.ScreenToWorld2D(s.Token(), Vec2(360.0f, 640.0f), CameraSample::FixedTick).Value();
        const Vec2 pRef = noShakeSystem.ScreenToWorld2D(r.Token(), Vec2(360.0f, 640.0f), CameraSample::FixedTick).Value();
        NOVA_CHECK(ctx, pShake.ApproxEquals(pRef, 1e-5f));

        // Verify trauma-squared law: intensity == trauma * trauma.
        const float expectedTrauma = 1.0f - static_cast<float>(step) * dt * scfg.traumaDecayPerSecond;
        NOVA_CHECK(ctx, ApproxFloat(s.shake.trauma, expectedTrauma, 1e-5f));
        NOVA_CHECK(ctx, ApproxFloat(s.shake.intensity, expectedTrauma * expectedTrauma, 1e-5f));

        if (AbsFloat(s.shake.offset.x) > 1e-4f || AbsFloat(s.shake.offset.y) > 1e-4f) {
            sawNonZeroVisualShake = true;
        }
        if (step == 5) {
            step5Snap = s;
        }
        if (step == 10) {
            step10Snap = s;
        }
    }
    NOVA_CHECK(ctx, sawNonZeroVisualShake);

    // At step 10 (t = 0.5s), trauma = 0.5 -> trauma^2 = 0.25.
    NOVA_CHECK(ctx, ApproxFloat(step10Snap.shake.trauma, 0.5f, 1e-5f));
    NOVA_CHECK(ctx, ApproxFloat(step10Snap.shake.intensity, 0.25f, 1e-5f));

    // Pause during active shake (visualDt = 0): zero trauma decay, zero jump.
    NOVA_CHECK(ctx, system.StepVisualFrame(1u, 1.0f, 0.0f).IsOk());
    const Camera2DSnapshot pausedSnap = system.GetSnapshot(1u).Value();
    NOVA_CHECK(ctx, ApproxFloat(pausedSnap.shake.trauma, step10Snap.shake.trauma, 1e-6f));
    NOVA_CHECK(ctx, pausedSnap.shake.offset.ApproxEquals(step10Snap.shake.offset, 1e-6f));

    // Accessibility guardrail: reducedMotion = true zeroes visual shake immediately even with trauma > 0!
    NOVA_CHECK(ctx, system.SetReducedMotion(1u, true).IsOk());
    const Camera2DSnapshot reducedSnap = system.GetSnapshot(1u).Value();
    NOVA_CHECK(ctx, reducedSnap.shake.trauma > 0.4f);
    NOVA_CHECK(ctx, ApproxFloat(reducedSnap.shake.intensity, 0.0f, 1e-6f));
    NOVA_CHECK(ctx, reducedSnap.shake.offset.ApproxEquals(Vec2(0.0f, 0.0f), 1e-6f));
    NOVA_CHECK(ctx, ApproxFloat(reducedSnap.shake.rotationRadians, 0.0f, 1e-6f));
    NOVA_CHECK(ctx, reducedSnap.visualState.position.ApproxEquals(reducedSnap.fixedState.position, 1e-6f));

    // Determinism check: second independent controller with identical seed produces bit-identical trajectory.
    Camera2DController c1;
    Camera2DController c2;
    NOVA_CHECK(ctx, c1.SetShakeConfig(scfg).IsOk());
    NOVA_CHECK(ctx, c2.SetShakeConfig(scfg).IsOk());
    NOVA_CHECK(ctx, c1.AddShakeImpulse(1.0f, 42u).IsOk());
    NOVA_CHECK(ctx, c2.AddShakeImpulse(1.0f, 42u).IsOk());
    for (int i = 0; i < 10; ++i) {
        const Shake2DSample s1 = c1.StepVisualShake(dt).Value();
        const Shake2DSample s2 = c2.StepVisualShake(dt).Value();
        NOVA_CHECK(ctx, s1.offset.x == s2.offset.x && s1.offset.y == s2.offset.y &&
                            s1.rotationRadians == s2.rotationRadians && s1.intensity == s2.intensity);
    }

    // Verify fixed-trajectory deterministic output against locked reference values
    // (must match on both Native x64 and Emscripten wasm32).
    NOVA_CHECK(ctx, step5Snap.fixedState.position.ApproxEquals(Vec2(70.9568f, 27.7337f), 1e-3f));
    NOVA_CHECK(ctx, step5Snap.shake.offset.ApproxEquals(Vec2(2.3597f, -4.1151f), 1e-3f));
    NOVA_CHECK(ctx, ApproxFloat(step5Snap.shake.rotationRadians, 0.00919f, 1e-4f));
    NOVA_CHECK(ctx, step10Snap.fixedState.position.ApproxEquals(Vec2(99.2350f, 36.8489f), 1e-3f));
    NOVA_CHECK(ctx, step10Snap.shake.offset.ApproxEquals(Vec2(-0.2948f, -0.3493f), 1e-3f));
    NOVA_CHECK(ctx, ApproxFloat(step10Snap.shake.rotationRadians, -0.00204f, 1e-4f));

    // Print canonical deterministic trajectory checkpoints for Native x64 vs Emscripten wasm32 parity comparison.
    std::printf(
        "TRACE CAM05_TRAJECTORY step5_fix=(%.4f,%.4f) step5_shake=(%.4f,%.4f,%.5f) "
        "step10_fix=(%.4f,%.4f) step10_shake=(%.4f,%.4f,%.5f)\n",
        static_cast<double>(step5Snap.fixedState.position.x), static_cast<double>(step5Snap.fixedState.position.y),
        static_cast<double>(step5Snap.shake.offset.x), static_cast<double>(step5Snap.shake.offset.y),
        static_cast<double>(step5Snap.shake.rotationRadians), static_cast<double>(step10Snap.fixedState.position.x),
        static_cast<double>(step10Snap.fixedState.position.y), static_cast<double>(step10Snap.shake.offset.x),
        static_cast<double>(step10Snap.shake.offset.y), static_cast<double>(step10Snap.shake.rotationRadians));
}

// ---- Hardening regressions: DPR matrix, asymmetric safe area, 0/90/180/270 rotation & atomic rollback ----

void TestHardenDprAsymmetricSafeAreaAndFbBounds(TestContext& ctx) {
    // 1. DPR 1.0 / 1.5 / 2.0 / 3.0 uncapped (maxDpr=3.0) and capped (maxDpr=2.0) with asymmetric safe area.
    const float dprs[4] = {1.0f, 1.5f, 2.0f, 3.0f};
    const SafeAreaInsets asymPortrait{59.0f, 34.0f, 12.0f, 4.0f};
    const SafeAreaInsets asymLandscape{16.0f, 28.0f, 59.0f, 12.0f};

    for (int capMode = 0; capMode < 2; ++capMode) {
        const float maxDpr = (capMode == 0) ? 3.0f : 2.0f;
        ScreenAdapterConfig cfg{};
        cfg.designWidth = 720.0f;
        cfg.designHeight = 1280.0f;
        cfg.scaleMode = ScaleMode::Letterbox;
        cfg.safePolicy = SafeAreaPolicy::WorldFullBleed_UIInset;
        cfg.maxDpr = maxDpr;
        cfg.renderScale = 1.0f;

        ScreenAdapter adapter;
        NOVA_CHECK(ctx, adapter.Configure(cfg).IsOk());

        Vec2 refDesignHit{};
        SafeAreaInsets refPadding{};
        for (int i = 0; i < 4; ++i) {
            SurfaceMetrics sm{};
            sm.logicalWidth = 400u;
            sm.logicalHeight = 800u;
            sm.physicalWidth = static_cast<uint32_t>(std::floor(400.0f * dprs[i] + 0.5f));
            sm.physicalHeight = static_cast<uint32_t>(std::floor(800.0f * dprs[i] + 0.5f));
            sm.rawDpr = dprs[i];
            sm.safeArea = asymPortrait;
            NOVA_CHECK(ctx, adapter.CommitMetrics(sm).IsOk());

            const ScreenLayout& l = adapter.Layout();
            const float expectedEffDpr = dprs[i] < maxDpr ? dprs[i] : maxDpr;
            const uint32_t expectedFbW = static_cast<uint32_t>(std::floor(400.0f * expectedEffDpr + 0.5f));
            const uint32_t expectedFbH = static_cast<uint32_t>(std::floor(800.0f * expectedEffDpr + 0.5f));
            NOVA_CHECK(ctx, ApproxFloat(l.effectiveDpr, expectedEffDpr, 1e-6f));
            NOVA_CHECK(ctx, l.framebufferSize == Extent2U{expectedFbW, expectedFbH});
            NOVA_CHECK(ctx, static_cast<uint32_t>(l.framebufferRect.x) + l.framebufferRect.width <= l.framebufferSize.width);
            NOVA_CHECK(ctx, static_cast<uint32_t>(l.framebufferRect.y) + l.framebufferRect.height <= l.framebufferSize.height);

            // Asymmetric safe area anti-double-deduction in Letterbox:
            // s = 400/720, top/bottom black bar = 44.4444..., left/right bar = 0.
            // top=59 -> excess (59 - bar)/s; bottom=34 < bar -> 0; left=12 -> 12/s; right=4 -> 4/s.
            const float s = 400.0f / 720.0f;
            const float bar = (800.0f - 1280.0f * s) * 0.5f;
            NOVA_CHECK(ctx, ApproxFloat(l.uiDesignPadding.top, (59.0f - bar) / s, 1e-3f));
            NOVA_CHECK(ctx, ApproxFloat(l.uiDesignPadding.bottom, 0.0f, 1e-5f));
            NOVA_CHECK(ctx, ApproxFloat(l.uiDesignPadding.left, 12.0f / s, 1e-3f));
            NOVA_CHECK(ctx, ApproxFloat(l.uiDesignPadding.right, 4.0f / s, 1e-3f));

            const HostToDesignResult hit = l.HostToDesign(Vec2(175.0f, 430.0f));
            NOVA_CHECK(ctx, hit.IsInside());
            const Result<Vec2> fbPos = l.HostToFramebuffer(Vec2(175.0f, 430.0f));
            NOVA_CHECK(ctx, fbPos.IsOk());
            NOVA_CHECK(ctx, fbPos.Value().ApproxEquals(
                                Vec2(175.0f * static_cast<float>(expectedFbW) / 400.0f,
                                     430.0f * static_cast<float>(expectedFbH) / 800.0f),
                                1e-3f));
            if (i == 0) {
                refDesignHit = hit.designPos;
                refPadding = l.uiDesignPadding;
            } else {
                NOVA_CHECK(ctx, hit.designPos.ApproxEquals(refDesignHit, 1e-6f));
                NOVA_CHECK(ctx, l.uiDesignPadding.ApproxEquals(refPadding, 1e-5f));
            }
        }
    }

    // 2. Asymmetric landscape safe area under WorldFullBleed_UIInset vs InsetAll vs Ignore.
    {
        ScreenAdapterConfig cfg{};
        cfg.designWidth = 1280.0f;
        cfg.designHeight = 720.0f;
        cfg.scaleMode = ScaleMode::Expand;
        cfg.safePolicy = SafeAreaPolicy::WorldFullBleed_UIInset;
        cfg.maxDpr = 3.0f;

        SurfaceMetrics land{};
        land.logicalWidth = 844u;
        land.logicalHeight = 390u;
        land.rawDpr = 3.0f;
        land.safeArea = asymLandscape;

        ScreenAdapter aFull;
        NOVA_CHECK(ctx, aFull.Configure(cfg).IsOk() && aFull.CommitMetrics(land).IsOk());
        const ScreenLayout& lf = aFull.Layout();
        NOVA_CHECK(ctx, ApproxFloat(lf.uiDesignPadding.left, 59.0f / lf.scaleFactor, 1e-3f));
        NOVA_CHECK(ctx, ApproxFloat(lf.uiDesignPadding.right, 12.0f / lf.scaleFactor, 1e-3f));
        NOVA_CHECK(ctx, ApproxFloat(lf.uiDesignPadding.top, 16.0f / lf.scaleFactor, 1e-3f));
        NOVA_CHECK(ctx, ApproxFloat(lf.uiDesignPadding.bottom, 28.0f / lf.scaleFactor, 1e-3f));

        cfg.safePolicy = SafeAreaPolicy::InsetAll;
        ScreenAdapter aInset;
        NOVA_CHECK(ctx, aInset.Configure(cfg).IsOk() && aInset.CommitMetrics(land).IsOk());
        NOVA_CHECK(ctx, aInset.Layout().worldHostRect.ApproxEquals(
                            Rect2(Vec2(59.0f, 16.0f), Vec2(844.0f - 59.0f - 12.0f, 390.0f - 16.0f - 28.0f)), 1e-4f));
        NOVA_CHECK(ctx, aInset.Layout().uiDesignPadding.ApproxEquals(SafeAreaInsets{0.0f, 0.0f, 0.0f, 0.0f}, 1e-6f));

        cfg.safePolicy = SafeAreaPolicy::Ignore;
        ScreenAdapter aIgnore;
        NOVA_CHECK(ctx, aIgnore.Configure(cfg).IsOk() && aIgnore.CommitMetrics(land).IsOk());
        NOVA_CHECK(ctx, aIgnore.Layout().worldHostRect.ApproxEquals(Rect2(Vec2(0.0f, 0.0f), Vec2(844.0f, 390.0f)), 1e-4f));
        NOVA_CHECK(ctx, aIgnore.Layout().uiDesignPadding.ApproxEquals(SafeAreaInsets{0.0f, 0.0f, 0.0f, 0.0f}, 1e-6f));
    }

    // 3. Narrow right/bottom-edge sub-viewport framebufferRect bounds regression (CAM-D3a) + single-axis physical derive.
    {
        ScreenAdapterConfig cfg{};
        cfg.designWidth = 10.0f;
        cfg.designHeight = 10.0f;
        cfg.scaleMode = ScaleMode::Expand;
        cfg.maxDpr = 1.0f;

        SurfaceMetrics sm{};
        sm.logicalWidth = 1000u;
        sm.logicalHeight = 1000u;
        sm.rawDpr = 0.01f;
        const NormalizedViewport cornerEdge{0.999f, 0.999f, 0.001f, 0.001f};
        const Result<ScreenLayout> edgeRes = ComputeScreenLayout(sm, cfg, cornerEdge, 0u);
        NOVA_CHECK(ctx, edgeRes.IsOk());
        if (edgeRes.IsOk()) {
            const ScreenLayout& el = edgeRes.Value();
            NOVA_CHECK(ctx, el.framebufferRect.x >= 0 && el.framebufferRect.y >= 0);
            NOVA_CHECK(ctx, el.framebufferRect.width >= 1u && el.framebufferRect.height >= 1u);
            NOVA_CHECK(ctx, static_cast<uint32_t>(el.framebufferRect.x) + el.framebufferRect.width <= el.framebufferSize.width);
            NOVA_CHECK(ctx, static_cast<uint32_t>(el.framebufferRect.y) + el.framebufferRect.height <= el.framebufferSize.height);
        }

        // Single-axis physical dimension specified while other axis auto-derives from logical * effectiveDpr.
        SurfaceMetrics halfPhys{};
        halfPhys.logicalWidth = 400u;
        halfPhys.logicalHeight = 800u;
        halfPhys.physicalWidth = 600u;
        halfPhys.physicalHeight = 0u;
        halfPhys.rawDpr = 1.5f;
        cfg.maxDpr = 2.0f;
        const Result<ScreenLayout> hpRes = ComputeScreenLayout(halfPhys, cfg, NormalizedViewport{}, 0u);
        NOVA_CHECK(ctx, hpRes.IsOk() && hpRes.Value().framebufferSize == Extent2U{600u, 1200u});
    }

    // 4. ComputeClipPixelRect safety against NaN/Inf/extreme coordinates (CAM-D2).
    {
        ScreenAdapter adapter;
        ScreenAdapterConfig cfg{};
        cfg.designWidth = 400.0f;
        cfg.designHeight = 400.0f;
        cfg.scaleMode = ScaleMode::Expand;
        NOVA_CHECK(ctx, adapter.Configure(cfg).IsOk());
        SurfaceMetrics sm{};
        sm.logicalWidth = 400u;
        sm.logicalHeight = 400u;
        sm.rawDpr = 2.0f;
        NOVA_CHECK(ctx, adapter.CommitMetrics(sm).IsOk());
        const ScreenLayout& l = adapter.Layout();
        const float kNan = std::numeric_limits<float>::quiet_NaN();
        const float kInf = std::numeric_limits<float>::infinity();
        NOVA_CHECK(ctx, l.ComputeClipPixelRect(Rect2(Vec2(kNan, 0.0f), Vec2(10.0f, 10.0f))) == PixelRect{0, 0, 0, 0});
        NOVA_CHECK(ctx, l.ComputeClipPixelRect(Rect2(Vec2(0.0f, 0.0f), Vec2(kInf, 10.0f))) == PixelRect{0, 0, 0, 0});
        NOVA_CHECK(ctx, l.ComputeClipPixelRect(Rect2(Vec2(-kInf, 0.0f), Vec2(10.0f, 10.0f))) == PixelRect{0, 0, 0, 0});
        const PixelRect hugeClip = l.ComputeClipPixelRect(Rect2(Vec2(-1e20f, -1e20f), Vec2(2e20f, 2e20f)));
        NOVA_CHECK(ctx, hugeClip == l.framebufferRect);
    }
}

void TestHardenFiniteMappingOverflow(TestContext& ctx) {
    ScreenAdapter adapter;
    ScreenAdapterConfig cfg{};
    cfg.scaleMode = ScaleMode::Cover;
    cfg.designWidth = 200.0f;
    cfg.designHeight = 200.0f;
    cfg.maxDpr = 2.0f;
    SurfaceMetrics sm{};
    sm.logicalWidth = 400u;
    sm.logicalHeight = 400u;
    sm.rawDpr = 2.0f;
    NOVA_CHECK(ctx, adapter.Configure(cfg).IsOk());
    NOVA_CHECK(ctx, adapter.CommitMetrics(sm).IsOk());
    const uint64_t revision = adapter.MetricsRevision();
    const float huge = std::numeric_limits<float>::max();

    // The selected scale is 2, but the cropped axis overflows before centering.
    ScreenAdapterConfig bad = cfg;
    bad.designHeight = huge;
    NOVA_CHECK(ctx, adapter.UpdateConfig(bad).Code() == ErrorCode::InvalidArgument);
    bad = cfg;
    bad.designWidth = huge;
    NOVA_CHECK(ctx, adapter.UpdateConfig(bad).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, adapter.MetricsRevision() == revision && adapter.CommittedMetrics().revision == revision);
    NOVA_CHECK(ctx, adapter.Config().designWidth == cfg.designWidth && adapter.Config().designHeight == cfg.designHeight);
    const auto center = adapter.HostToDesign(Vec2(200.0f, 200.0f));
    NOVA_CHECK(ctx, center.IsInside() && center.designPos.ApproxEquals(Vec2(100.0f, 100.0f), 1e-6f));
    NOVA_CHECK(ctx, adapter.DesignToHost(Vec2(huge, 0.0f)).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, adapter.Layout().HostToFramebuffer(Vec2(0.0f, -huge)).Code() == ErrorCode::InvalidArgument);

    cfg.designWidth = 800.0f;
    cfg.designHeight = 800.0f;
    NOVA_CHECK(ctx, adapter.UpdateConfig(cfg).IsOk() && adapter.MetricsRevision() == revision + 1u);
    NOVA_CHECK(ctx, adapter.HostToDesign(Vec2(huge, 0.0f), huge).status == HostToDesignStatus::InvalidInput);
    const auto retry = adapter.DesignToHost(Vec2(400.0f, 400.0f));
    NOVA_CHECK(ctx, retry.IsOk() && retry.Value().ApproxEquals(Vec2(200.0f, 200.0f), 1e-6f));
}

void TestHardenCardinalRotationsRoundTripConsistency(TestContext& ctx) {
    constexpr float kHalfPi = 1.57079632679489661923f;
    constexpr float kPiLocal = 3.14159265358979323846f;
    const float cardinalAngles[5] = {0.0f, kHalfPi, kPiLocal, 3.0f * kHalfPi, -kHalfPi};
    const float dprs[4] = {1.0f, 1.5f, 2.0f, 3.0f};

    // Simulate 0/90/180/270 screen orientations (swapped portrait/landscape dimensions + rotated asymmetric safe areas)
    // combined with 0/90/180/270 camera rotations across DPR 1.0/1.5/2.0/3.0.
    struct OrientationSample {
        uint32_t width;
        uint32_t height;
        SafeAreaInsets safe;
    };
    const OrientationSample orientations[4] = {
        {390u, 844u, SafeAreaInsets{59.0f, 34.0f, 8.0f, 4.0f}},   // 0 deg portrait
        {844u, 390u, SafeAreaInsets{4.0f, 8.0f, 59.0f, 34.0f}},   // 90 deg landscape-left
        {390u, 844u, SafeAreaInsets{34.0f, 59.0f, 4.0f, 8.0f}},   // 180 deg portrait-upside-down
        {844u, 390u, SafeAreaInsets{8.0f, 4.0f, 34.0f, 59.0f}},   // 270 deg landscape-right
    };

    auto systemOwner = MakeUnique<Camera2DSystem>(ctx.heap.Context());
    NOVA_CHECK(ctx, systemOwner);
    if (!systemOwner) {
        return;
    }
    Camera2DSystem& system = *systemOwner;
    ScreenAdapterConfig cfg{};
    cfg.designWidth = 720.0f;
    cfg.designHeight = 1280.0f;
    cfg.scaleMode = ScaleMode::Expand;
    cfg.safePolicy = SafeAreaPolicy::WorldFullBleed_UIInset;
    cfg.maxDpr = 3.0f;
    NOVA_CHECK(ctx, system.RegisterViewport(1u, cfg).IsOk());

    float maxRoundTripErr = 0.0f;
    for (int ori = 0; ori < 4; ++ori) {
        SurfaceMetrics sm{};
        sm.logicalWidth = orientations[ori].width;
        sm.logicalHeight = orientations[ori].height;
        sm.rawDpr = dprs[ori];
        sm.safeArea = orientations[ori].safe;
        NOVA_CHECK(ctx, system.CommitSurfaceMetrics(1u, sm).IsOk());

        for (int a = 0; a < 5; ++a) {
            Camera2DState cam{};
            cam.position = Vec2(180.25f, -95.5f);
            cam.rotation = cardinalAngles[a];
            cam.zoom = (a % 2 == 0) ? 1.0f : 1.75f;
            cam.pixelSnap = true;
            NOVA_CHECK(ctx, system.SwitchCamera(1u, cam).IsOk());

            const Camera2DSnapshot snap = system.GetSnapshot(1u).Value();
            const SnapshotToken tok = snap.Token();
            const Rect2 er = snap.layout.effectiveRect;

            // Verify directional basis at 0/90/180/270 deg: moving +20 world units along camera-local +X
            // MUST project strictly to the right (+X screen) of screen center with zero Y drift!
            const float c = std::cos(cam.rotation);
            const float s = std::sin(cam.rotation);
            const Vec2 localRightWorld = cam.position + Vec2(20.0f * c, 20.0f * s);
            const Vec2 localDownWorld = cam.position + Vec2(-20.0f * s, 20.0f * c);
            const Result<ProjectedPoint2D> centerProj =
                system.WorldToScreen2D(tok, cam.position, CameraSample::FixedTick);
            const Result<ProjectedPoint2D> rightProj =
                system.WorldToScreen2D(tok, localRightWorld, CameraSample::FixedTick);
            const Result<ProjectedPoint2D> downProj =
                system.WorldToScreen2D(tok, localDownWorld, CameraSample::FixedTick);
            NOVA_CHECK(ctx, centerProj.IsOk() && rightProj.IsOk() && downProj.IsOk());
            const float expectedStep = 20.0f * cam.zoom * snap.layout.scaleFactor;
            NOVA_CHECK(ctx, ApproxFloat(rightProj.Value().screenLogicalPos.x - centerProj.Value().screenLogicalPos.x,
                                        expectedStep, 1e-3f));
            NOVA_CHECK(ctx, ApproxFloat(rightProj.Value().screenLogicalPos.y - centerProj.Value().screenLogicalPos.y,
                                        0.0f, 1e-3f));
            NOVA_CHECK(ctx, ApproxFloat(downProj.Value().screenLogicalPos.x - centerProj.Value().screenLogicalPos.x,
                                        0.0f, 1e-3f));
            NOVA_CHECK(ctx, ApproxFloat(downProj.Value().screenLogicalPos.y - centerProj.Value().screenLogicalPos.y,
                                        expectedStep, 1e-3f));

            // Round-trip 4 corners + center + off-center interior probe for BOTH FixedTick and InterpolatedVisual.
            const Vec2 screenProbes[6] = {
                er.position,
                Vec2(er.End().x, er.position.y),
                Vec2(er.position.x, er.End().y),
                er.End(),
                er.Center(),
                Vec2(er.position.x + er.size.x * 0.27f, er.position.y + er.size.y * 0.73f),
            };
            const CameraSample samples[2] = {CameraSample::FixedTick, CameraSample::InterpolatedVisual};
            for (int smpl = 0; smpl < 2; ++smpl) {
                for (int p = 0; p < 6; ++p) {
                    const auto& projection = smpl == 0 ? snap.fixedViewProj : snap.visualViewProj;
                    // Test closed geometric corners as well as the half-open token picking path.
                    const auto corner = TransformScreenToWorld(projection, snap.layout, screenProbes[p], 1e-4f);
                    NOVA_CHECK(ctx, corner.IsOk());
                    const auto back = TransformWorldToScreen(projection, snap.layout, corner.Value(), 1e-4f);
                    NOVA_CHECK(ctx, back.IsOk() && back.Value().insideViewport &&
                                        back.Value().screenLogicalPos.ApproxEquals(screenProbes[p], 1e-3f));
                    const auto exact = system.ScreenToWorld2D(tok, screenProbes[p], samples[smpl]);
                    NOVA_CHECK(ctx, exact.IsOk() == (p == 0 || p >= 4));
                    const Vec2 probe = p < 4 ? screenProbes[p] + (er.Center() - screenProbes[p]) * 0.001f
                                             : screenProbes[p];
                    const Result<Vec2> w = system.ScreenToWorld2D(tok, probe, samples[smpl]);
                    NOVA_CHECK(ctx, w.IsOk());
                    const Result<ProjectedPoint2D> sBack = system.WorldToScreen2D(tok, w.Value(), samples[smpl]);
                    NOVA_CHECK(ctx, sBack.IsOk() && sBack.Value().insideViewport);
                    const float errS = (sBack.Value().screenLogicalPos - probe).Length();
                    if (errS > maxRoundTripErr) {
                        maxRoundTripErr = errS;
                    }
                    NOVA_CHECK(ctx, errS <= 1e-3f);

                    const Result<Vec2> wBack =
                        system.ScreenToWorld2D(tok, sBack.Value().screenLogicalPos, samples[smpl]);
                    NOVA_CHECK(ctx, wBack.IsOk());
                    NOVA_CHECK(ctx, (wBack.Value() - w.Value()).Length() <= 2e-3f);
                }
            }
        }
    }
    NOVA_CHECK(ctx, maxRoundTripErr <= 1e-3f);
}

void TestHardenAtomicRollbackOnFailure(TestContext& ctx) {
    const float kNan = std::numeric_limits<float>::quiet_NaN();
    const float kInf = std::numeric_limits<float>::infinity();
    const float kNegInf = -kInf;

    // 1. Pre-metrics StepVisualFrame failure must NOT drain shake trauma (CAM-D1c).
    {
        auto preSysOwner = MakeUnique<Camera2DSystem>(ctx.heap.Context());
        NOVA_CHECK(ctx, preSysOwner);
        if (!preSysOwner) {
            return;
        }
        Camera2DSystem& preSys = *preSysOwner;
        ScreenAdapterConfig cfg{};
        NOVA_CHECK(ctx, preSys.RegisterViewport(1u, cfg).IsOk());
        NOVA_CHECK(ctx, preSys.AddShakeImpulse(1u, 1.0f, 77u).IsOk());
        NOVA_CHECK(ctx, preSys.StepVisualFrame(1u, 0.5f, 10.0f).Code() == ErrorCode::InvalidState);
        SurfaceMetrics sm{};
        sm.logicalWidth = 720u;
        sm.logicalHeight = 1280u;
        sm.rawDpr = 1.0f;
        NOVA_CHECK(ctx, preSys.CommitSurfaceMetrics(1u, sm).IsOk());
        NOVA_CHECK(ctx, ApproxFloat(preSys.GetSnapshot(1u).Value().shake.trauma, 1.0f, 1e-6f));
    }

    // 2. Establish valid baseline snapshot, inject EVERY failure class, verify 100% atomic rollback.
    auto sysOwner = MakeUnique<Camera2DSystem>(ctx.heap.Context());
    NOVA_CHECK(ctx, sysOwner);
    if (!sysOwner) {
        return;
    }
    Camera2DSystem& sys = *sysOwner;
    ScreenAdapterConfig goodCfg{};
    goodCfg.designWidth = 720.0f;
    goodCfg.designHeight = 1280.0f;
    goodCfg.scaleMode = ScaleMode::Expand;
    goodCfg.safePolicy = SafeAreaPolicy::WorldFullBleed_UIInset;
    goodCfg.maxDpr = 2.0f;
    goodCfg.renderScale = 1.0f;
    NOVA_CHECK(ctx, sys.RegisterViewport(1u, goodCfg).IsOk());

    SurfaceMetrics goodSm{};
    goodSm.revision = 10u;
    goodSm.logicalWidth = 720u;
    goodSm.logicalHeight = 1280u;
    goodSm.rawDpr = 2.0f;
    goodSm.safeArea = SafeAreaInsets{40.0f, 20.0f, 10.0f, 10.0f};
    NOVA_CHECK(ctx, sys.CommitSurfaceMetrics(1u, goodSm).IsOk());

    Camera2DState baselineCam{};
    baselineCam.position = Vec2(42.5f, -18.25f);
    baselineCam.rotation = 0.25f;
    baselineCam.zoom = 1.5f;
    baselineCam.nearZ = -500.0f;
    baselineCam.farZ = 500.0f;
    NOVA_CHECK(ctx, sys.SwitchCamera(1u, baselineCam).IsOk());

    const Camera2DSnapshot snapBefore = sys.GetSnapshot(1u).Value();
    const SnapshotToken tokBefore = snapBefore.Token();

    // 2A. SetCameraState / SwitchCamera / StepFixedTick failures: NaN, Inf, zero zoom, inverted clip planes,
    // depth overflow, SingularMatrix (1e-8 zoom), matrix overflow (1e35 pos/zoom).
    Camera2DState badStates[8] = {
        baselineCam, baselineCam, baselineCam, baselineCam, baselineCam, baselineCam, baselineCam, baselineCam,
    };
    badStates[0].position = Vec2(kNan, 0.0f);
    badStates[1].rotation = kInf;
    badStates[2].zoom = 0.0f;
    badStates[3].nearZ = 200.0f;
    badStates[3].farZ = -200.0f; // inverted clip planes
    badStates[4].nearZ = -3e38f;
    badStates[4].farZ = 3e38f; // farZ - nearZ overflows to +Inf
    badStates[5].zoom = 1e-8f; // passes ValidateCamera2DState, fails BuildViewProj2D with SingularMatrix
    badStates[6].position = Vec2(1e35f, 1e35f);
    badStates[6].zoom = 1e35f; // non-finite matrix
    badStates[7].zoom = kNegInf;

    for (int i = 0; i < 8; ++i) {
        NOVA_CHECK(ctx, sys.SetCameraState(1u, badStates[i]).IsErr());
        NOVA_CHECK(ctx, sys.SwitchCamera(1u, badStates[i]).IsErr());
        NOVA_CHECK(ctx, sys.StepFixedTick(1u, badStates[i]).IsErr());
    }

    // TeleportCamera failure on NaN and matrix overflow (3e38 * zoom 1.5 overflows float32 -> non-finite matrix).
    NOVA_CHECK(ctx, sys.TeleportCamera(1u, Vec2(kNan, 0.0f)).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, sys.TeleportCamera(1u, Vec2(3e38f, 3e38f)).Code() == ErrorCode::SingularMatrix);

    // Invalid config enums & dimensions.
    ScreenAdapterConfig badEnumCfg = goodCfg;
    badEnumCfg.scaleMode = static_cast<ScaleMode>(99u);
    NOVA_CHECK(ctx, sys.UpdateAdapterConfig(1u, badEnumCfg).Code() == ErrorCode::InvalidArgument);
    badEnumCfg = goodCfg;
    badEnumCfg.safePolicy = static_cast<SafeAreaPolicy>(99u);
    NOVA_CHECK(ctx, sys.UpdateAdapterConfig(1u, badEnumCfg).Code() == ErrorCode::InvalidArgument);

    // Invalid minimized safe area (NaN / negative) rejected without touching committed state.
    SurfaceMetrics badMinSafe{};
    badMinSafe.revision = 11u;
    badMinSafe.logicalWidth = 0u;
    badMinSafe.logicalHeight = 0u;
    badMinSafe.rawDpr = 1.0f;
    badMinSafe.safeArea = SafeAreaInsets{-1.0f, kNan, 0.0f, 0.0f};
    NOVA_CHECK(ctx, sys.CommitSurfaceMetrics(1u, badMinSafe).Code() == ErrorCode::InvalidArgument);

    // Invalid CameraSample enum rejected.
    NOVA_CHECK(ctx, sys.ScreenToWorld2D(tokBefore, Vec2(360.0f, 640.0f), static_cast<CameraSample>(99u)).Code() ==
                        ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, sys.WorldToScreen2D(tokBefore, Vec2(42.5f, -18.25f), static_cast<CameraSample>(99u)).Code() ==
                        ErrorCode::InvalidArgument);

    // Snapshot MUST remain bit-identical to snapBefore, and StepVisualFrame MUST still succeed on rolled-back state!
    const Camera2DSnapshot snapAfter = sys.GetSnapshot(1u).Value();
    NOVA_CHECK(ctx, snapAfter.Token() == tokBefore);
    NOVA_CHECK(ctx, snapAfter.tickIndex == snapBefore.tickIndex);
    NOVA_CHECK(ctx, snapAfter.fixedState.position.ApproxEquals(baselineCam.position, 1e-6f));
    NOVA_CHECK(ctx, ApproxFloat(snapAfter.fixedState.zoom, baselineCam.zoom, 1e-6f));
    NOVA_CHECK(ctx, ApproxFloat(snapAfter.fixedState.nearZ, baselineCam.nearZ, 1e-6f));
    NOVA_CHECK(ctx, ApproxFloat(snapAfter.fixedState.farZ, baselineCam.farZ, 1e-6f));

    // Verify internal slot fixedState/previousFixedState were NOT poisoned by singularCam!
    NOVA_CHECK(ctx, sys.StepVisualFrame(1u, 0.5f, 0.0f).IsOk());
    const Camera2DSnapshot postVisSnap = sys.GetSnapshot(1u).Value();
    NOVA_CHECK(ctx, postVisSnap.fixedState.position.ApproxEquals(baselineCam.position, 1e-6f));
    NOVA_CHECK(ctx, postVisSnap.visualState.position.ApproxEquals(baselineCam.position, 1e-6f));

    // 2B. CommitSurfaceMetrics / UpdateAdapterConfig / SetNormalizedViewport rollback when PublishSnapshot fails!
    Camera2DState smallZoomCam = baselineCam;
    smallZoomCam.zoom = 1e-5f; // det = (1.0 * 1e-5)^2 = 1e-10 > 1e-12 -> valid on 720x1280
    NOVA_CHECK(ctx, sys.SwitchCamera(1u, smallZoomCam).IsOk());
    const uint64_t revBeforeAdapterFail = sys.GetSnapshotToken(1u).Value().metricsRevision;

    // Shrink surface to 10x10 -> adapter succeeds, BuildViewProj2D fails SingularMatrix -> adapter MUST roll back!
    SurfaceMetrics shrinkSm{};
    shrinkSm.revision = revBeforeAdapterFail + 1u;
    shrinkSm.logicalWidth = 10u;
    shrinkSm.logicalHeight = 10u;
    shrinkSm.rawDpr = 1.0f;
    NOVA_CHECK(ctx, sys.CommitSurfaceMetrics(1u, shrinkSm).Code() == ErrorCode::SingularMatrix);
    NOVA_CHECK(ctx, sys.GetSnapshotToken(1u).Value().metricsRevision == revBeforeAdapterFail);

    // Enlarge designWidth to 1e7 -> adapter succeeds, BuildViewProj2D fails SingularMatrix -> config MUST roll back!
    ScreenAdapterConfig hugeDesignCfg = goodCfg;
    hugeDesignCfg.designWidth = 1e7f;
    NOVA_CHECK(ctx, sys.UpdateAdapterConfig(1u, hugeDesignCfg).Code() == ErrorCode::SingularMatrix);
    NOVA_CHECK(ctx, sys.GetSnapshotToken(1u).Value().metricsRevision == revBeforeAdapterFail);

    // Centered tiny normalized viewport (inside safe area) -> adapter succeeds, BuildViewProj2D fails SingularMatrix -> viewport MUST roll back!
    NOVA_CHECK(ctx, sys.SetNormalizedViewport(1u, NormalizedViewport{0.5f, 0.5f, 0.01f, 0.01f}).Code() ==
                        ErrorCode::SingularMatrix);
    NOVA_CHECK(ctx, sys.GetSnapshotToken(1u).Value().metricsRevision == revBeforeAdapterFail);

    // Prove adapter revision truly rolled back by committing the exact same explicit revision (revBeforeAdapterFail + 1)!
    SurfaceMetrics retryValidSm = goodSm;
    retryValidSm.revision = revBeforeAdapterFail + 1u;
    retryValidSm.logicalWidth = 800u;
    retryValidSm.logicalHeight = 1280u;
    NOVA_CHECK(ctx, sys.CommitSurfaceMetrics(1u, retryValidSm).IsOk());
    NOVA_CHECK(ctx, sys.GetSnapshotToken(1u).Value().metricsRevision == revBeforeAdapterFail + 1u);

    // Zero-size minimize (0x0) + restore preserves camera state cleanly.
    SurfaceMetrics zeroSm{};
    zeroSm.revision = revBeforeAdapterFail + 2u;
    zeroSm.logicalWidth = 0u;
    zeroSm.logicalHeight = 0u;
    zeroSm.rawDpr = 2.0f;
    zeroSm.safeArea = goodSm.safeArea;
    NOVA_CHECK(ctx, sys.CommitSurfaceMetrics(1u, zeroSm).IsOk());
    NOVA_CHECK(ctx, sys.GetSnapshot(1u).Value().layout.minimized);
    SurfaceMetrics restoreSm = goodSm;
    restoreSm.revision = revBeforeAdapterFail + 3u;
    NOVA_CHECK(ctx, sys.CommitSurfaceMetrics(1u, restoreSm).IsOk());
    const Camera2DSnapshot restoredSnap = sys.GetSnapshot(1u).Value();
    NOVA_CHECK(ctx, restoredSnap.valid && restoredSnap.fixedState.position.ApproxEquals(smallZoomCam.position, 1e-6f));
}

void TestC11SurfaceTransaction(TestContext& ctx) {
    auto sysOwner = MakeUnique<Camera2DSystem>(ctx.heap.Context());
    NOVA_CHECK(ctx, sysOwner);
    if (!sysOwner) {
        return;
    }
    Camera2DSystem& sys = *sysOwner;
    CameraViewCache2D cache(sys);
    ScreenAdapterConfig cfg{};
    cfg.scaleMode = ScaleMode::Letterbox;
    SurfaceMetrics m{};
    m.revision = 41;
    m.logicalWidth = 400;
    m.logicalHeight = 800;
    m.safeArea.top = 60;
    NOVA_CHECK(ctx, sys.RegisterViewport(7, {}).IsOk());
    NOVA_CHECK(ctx, sys.CommitViewport(7, m, cfg, {}).IsOk());
    const auto old = sys.GetSnapshot(7).Value();
    const Vec2 center(200, 400);
    const auto sample = CameraSample::InterpolatedVisual;
    NOVA_CHECK(ctx, old.metricsRevision == 41 && ApproxFloat(old.layout.uiDesignPadding.top, 28));
    NOVA_CHECK(ctx, cache.Resolve(old.Token(), sample).IsOk());
    NOVA_CHECK(ctx, sys.CommitViewport(7, m, {}, {}).Code() == ErrorCode::VersionMismatch);
    m.revision = 42;
    m.occlusionCount = 9;
    NOVA_CHECK(ctx, sys.CommitViewport(7, m, {}, {}).Code() == ErrorCode::InvalidArgument);
    m.occlusionCount = 0;
    Camera2DState bad{};
    bad.zoom = 1e7f; // forward determinant finite, inverse fails the picker threshold
    NOVA_CHECK(ctx, sys.SwitchCamera(7, bad).Code() == ErrorCode::SingularMatrix);
    ScreenAdapterConfig huge = cfg;
    huge.scaleMode = ScaleMode::Expand;
    huge.designWidth = 1e9f;
    NOVA_CHECK(ctx, sys.CommitViewport(7, m, huge, {0, 0, 0.5f, 1}).Code() == ErrorCode::SingularMatrix);
    NOVA_CHECK(ctx, sys.GetSnapshotToken(7).Value() == old.Token());
    NOVA_CHECK(ctx, cache.Resolve(old.Token(), sample).IsOk());
    NOVA_CHECK(ctx, sys.ScreenToWorld2D(old.Token(), center, sample).Value().ApproxEquals({}, 1e-3f));

    // The page has already reserved the inset. The host reports only remaining overlap.
    m.safeArea.top = 0;
    NOVA_CHECK(ctx, sys.CommitSurfaceMetrics(7, m).IsOk());
    const auto next = sys.GetSnapshot(7).Value();
    NOVA_CHECK(ctx, next.metricsRevision == 42 && next.cameraGeneration == old.cameraGeneration + 1);
    NOVA_CHECK(ctx, next.layout.scaleMode == ScaleMode::Letterbox && next.layout.uiDesignPadding.top == 0);
    NOVA_CHECK(ctx, next.layout.HostToDesign(center).designPos.ApproxEquals(Vec2(360, 640), 1e-3f));
    NOVA_CHECK(ctx, next.layout.HostToDesign(Vec2(200, 20)).status == HostToDesignStatus::OutsideViewport);
    NOVA_CHECK(ctx, cache.Resolve(old.Token(), sample).Code() == ErrorCode::VersionMismatch);
    m.revision = 0;
    for (int axis = 0; axis < 2; ++axis) {
        m.logicalWidth = axis ? 400 : 0;
        m.logicalHeight = axis ? 0 : 800;
        NOVA_CHECK(ctx, sys.CommitSurfaceMetrics(7, m).IsOk());
        const auto pause = sys.GetSnapshot(7).Value();
        NOVA_CHECK(ctx, !pause.valid && pause.layout.minimized && !pause.visualViewProj.valid);
        NOVA_CHECK(ctx, pause.layout.framebufferSize == Extent2U{} && pause.layout.internalRenderTargetSize == Extent2U{});
        NOVA_CHECK(ctx, cache.Resolve(pause.Token(), sample).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(ctx, sys.ScreenToWorld2D(pause.Token(), center, sample).Code() == ErrorCode::InvalidState);
        m.logicalWidth = 400;
        m.logicalHeight = 800;
        m.safeArea.top = 60;
        NOVA_CHECK(ctx, sys.CommitSurfaceMetrics(7, m).IsOk());
        const auto restored = sys.GetSnapshot(7).Value();
        NOVA_CHECK(ctx, restored.valid && restored.metricsRevision == pause.metricsRevision + 1);
        NOVA_CHECK(ctx, ApproxFloat(restored.layout.uiDesignPadding.top, 28));
        NOVA_CHECK(ctx, sys.ScreenToWorld2D(restored.Token(), center, sample).Value().ApproxEquals({}, 1e-3f));
        NOVA_CHECK(ctx, cache.Resolve(restored.Token(), sample).IsOk());
        ++m.logicalWidth;
        NOVA_CHECK(ctx, sys.CommitSurfaceMetrics(7, m).IsOk());
        NOVA_CHECK(ctx, sys.ScreenToWorld2D(sys.GetSnapshotToken(7).Value(), center, sample).IsOk());
    }
}

void TestC11VisiblePixelsAndPicking(TestContext& ctx) {
    auto sys = MakeUnique<Camera2DSystem>(ctx.heap.Context());
    NOVA_CHECK(ctx, sys);
    if (!sys) return;
    ScreenAdapterConfig cfg{};
    cfg.scaleMode = ScaleMode::Cover;
    cfg.designWidth = 100.0f;
    cfg.designHeight = 100.0f;
    cfg.renderScale = 0.75f;
    NOVA_CHECK(ctx, sys->RegisterViewport(3, cfg).IsOk());
    Camera2DState state{};
    state.position = Vec2(100.0f, 70.0f);
    state.rotation = 1.57079632679f;
    state.zoom = 2.0f;
    SurfaceMetrics m{};
    m.rawDpr = 3.0f;
    SnapshotToken previous{};
    constexpr auto sample = CameraSample::InterpolatedVisual;
    for (int i = 0; i < 2; ++i) {
        m.logicalWidth = i == 0 ? 400 : 200;
        m.logicalHeight = i == 0 ? 200 : 400;
        NOVA_CHECK(ctx, sys->CommitSurfaceMetrics(3, m).IsOk());
        NOVA_CHECK(ctx, sys->SwitchCamera(3, state).IsOk());
        const auto snapshot = sys->GetSnapshot(3).Value();
        const auto token = snapshot.Token();
        const Vec2 center(0.5f * m.logicalWidth, 0.5f * m.logicalHeight);
        // Hand reference. Quarter turn sends (4, 7) to (7, -4), zoom 2, Cover scale 4.
        const Vec2 world(104.0f, 77.0f);
        const Vec2 expected = center + Vec2(56.0f, -32.0f);
        const auto projected = sys->WorldToScreen2D(token, world, sample);
        NOVA_CHECK(ctx, projected.IsOk() && projected.Value().insideViewport &&
                            projected.Value().screenLogicalPos.ApproxEquals(expected, 1e-3f));
        const auto picked = sys->ScreenToWorld2D(token, expected, sample);
        NOVA_CHECK(ctx, picked.IsOk() && picked.Value().ApproxEquals(world, 1e-3f));
        const Vec2 clip = snapshot.visualViewProj.worldToNdc.ApplyPoint(world);
        const Vec2 pixels((clip.x + 1.0f) * m.logicalWidth, (1.0f - clip.y) * m.logicalHeight);
        NOVA_CHECK(ctx, pixels.ApproxEquals(expected * 2.0f, 1e-3f));
        NOVA_CHECK(ctx, snapshot.layout.HostToFramebuffer(expected).Value().ApproxEquals(pixels, 1e-3f));
        NOVA_CHECK(ctx, !snapshot.layout.ContainsHostPoint(Vec2(static_cast<float>(m.logicalWidth), center.y)));
        if (i != 0) {
            NOVA_CHECK(ctx, sys->ScreenToWorld2D(previous, expected, sample).Code() == ErrorCode::VersionMismatch);
        }
        previous = token;
    }

    // Independently classify the pixels of a rotated rectangle. A 90 degree rotation
    // with 2x zoom maps the world rectangle [99,101] x [68,72] to [9,17] x [8,12].
    const PixelRect target{5, 4, 16, 12};
    const auto view = BuildTargetViewProj2D(target, state);
    NOVA_CHECK(ctx, view.IsOk());
    if (view.IsErr()) return;
    unsigned covered = 0;
    for (int y = 4; y < 16; ++y) {
        for (int x = 5; x < 21; ++x) {
            const Vec2 pixel(x + 0.5f, y + 0.5f);
            const Vec2 world = view.Value().screenToWorld.ApplyPoint(pixel);
            const bool hit = world.x >= 99 && world.x < 101 && world.y >= 68 && world.y < 72;
            NOVA_CHECK(ctx, hit == (x >= 9 && x < 17 && y >= 8 && y < 12));
            if (hit) ++covered;
        }
    }
    NOVA_CHECK(ctx, covered == 32u);
    NOVA_CHECK(ctx, view.Value().worldToScreen.ApplyPoint(Vec2(101, 72)).ApproxEquals(Vec2(17, 8), 1e-3f));
    NOVA_CHECK(ctx, BuildTargetViewProj2D({0, 0, 0, 16}, state).Code() == ErrorCode::InvalidArgument);
    state.zoom = 1e-8f;
    NOVA_CHECK(ctx, BuildTargetViewProj2D(target, state).Code() == ErrorCode::SingularMatrix);
    state.zoom = 0.00005f;
    NOVA_CHECK(ctx, BuildTargetViewProj2D(target, state).Value().worldToScreen.ApplyPoint(Vec2(100, 20070))
                        .ApproxEquals(Vec2(14, 10), 1e-3f));
}

void TestC11RevisionAndLease(TestContext& ctx) {
    ScreenAdapter adapter;
    SurfaceMetrics m{};
    m.logicalWidth = 401;
    m.logicalHeight = 801;
    m.revision = UINT64_MAX;
    NOVA_CHECK(ctx, adapter.CommitMetrics(m).IsOk());
    m.revision = 0;
    NOVA_CHECK(ctx, adapter.CommitMetrics(m).Code() == ErrorCode::Overflow);
    NOVA_CHECK(ctx, adapter.UpdateConfig({}).Code() == ErrorCode::Overflow);
    NOVA_CHECK(ctx, adapter.MetricsRevision() == UINT64_MAX);
    NOVA_CHECK(ctx, adapter.HostToDesign(Vec2(200, 400)).IsInside());

    auto sysOwner = MakeUnique<Camera2DSystem>(ctx.heap.Context());
    NOVA_CHECK(ctx, sysOwner);
    if (!sysOwner) {
        return;
    }
    Camera2DSystem& sys = *sysOwner;
    for (int axis = 0; axis < 2; ++axis) {
        const bool x = axis == 0;
        const NormalizedViewport first{0, 0, x ? 0.5f : 1.f, x ? 1.f : 0.5f};
        const NormalizedViewport second{x ? 0.5f : 0.f, x ? 0.f : 0.5f, first.width, first.height};
        NOVA_CHECK(ctx, sys.RegisterViewport(1, {}, first).IsOk());
        NOVA_CHECK(ctx, sys.RegisterViewport(2, {}, second).IsOk());
        NOVA_CHECK(ctx, sys.CommitSurfaceMetrics(1, m).IsOk());
        NOVA_CHECK(ctx, sys.CommitSurfaceMetrics(2, m).IsOk());
        const auto a = sys.GetSnapshot(1).Value();
        const auto b = sys.GetSnapshot(2).Value();
        const Vec2 edge = x ? Vec2(201, 200) : Vec2(100, 401);
        const Vec2 before = x ? Vec2(200.99995f, 200) : Vec2(100, 400.99995f);
        NOVA_CHECK(ctx, a.layout.HostToDesign(edge).status == HostToDesignStatus::OutsideViewport);
        NOVA_CHECK(ctx, b.layout.HostToDesign(edge).IsInside());
        NOVA_CHECK(ctx, a.layout.ContainsHostPoint(before) && !b.layout.ContainsHostPoint(before));
        const auto sample = CameraSample::InterpolatedVisual;
        NOVA_CHECK(ctx, sys.ScreenToWorld2D(a.Token(), edge, sample).IsErr());
        NOVA_CHECK(ctx, sys.ScreenToWorld2D(b.Token(), edge, sample).IsOk());
        NOVA_CHECK(ctx, sys.UnregisterViewport(1).IsOk());
        NOVA_CHECK(ctx, sys.UnregisterViewport(2).IsOk());
        NOVA_CHECK(ctx, sys.TryPeekPublishedSnapshot(2) == nullptr);
        // Reuse the ID in a different slot with exactly the same metrics revision.
        NOVA_CHECK(ctx, sys.RegisterViewport(2, {}, second).IsOk());
        NOVA_CHECK(ctx, sys.TryPeekPublishedSnapshot(2) == nullptr);
        NOVA_CHECK(ctx, sys.CommitSurfaceMetrics(2, m).IsOk());
        NOVA_CHECK(ctx, sys.ScreenToWorld2D(b.Token(), edge, sample).Code() == ErrorCode::StaleLease);
        NOVA_CHECK(ctx, sys.WorldToScreen2D(b.Token(), {}, sample).Code() == ErrorCode::StaleLease);
        NOVA_CHECK(ctx, sys.ScreenToWorld2D(sys.GetSnapshotToken(2).Value(), edge, sample).IsOk());
        NOVA_CHECK(ctx, sys.UnregisterViewport(2).IsOk());
    }
}

// ---- Wave 9: Trauma shake curves, dead-zone rect/look-ahead, zoom+shake bounds, pixel-perfect snap ----

void TestW9TraumaShakeCurvesReplayZeroDtAndReset(TestContext& ctx) {
    // 1. Quadratic vs Cubic trauma curves with deterministic seeded replay.
    Shake2DConfig quadCfg{};
    quadCfg.maxOffsetX = 24.0f;
    quadCfg.maxOffsetY = 18.0f;
    quadCfg.maxRotationRadians = 0.08f;
    quadCfg.traumaDecayPerSecond = 0.8f;
    quadCfg.frequencyHz = 14.0f;
    quadCfg.traumaCurve = TraumaCurve::Quadratic;

    Shake2DConfig cubicCfg = quadCfg;
    cubicCfg.traumaCurve = TraumaCurve::Cubic;

    Camera2DController qA;
    Camera2DController qB;
    Camera2DController cA;
    Camera2DController diffSeed;
    NOVA_CHECK(ctx, qA.SetShakeConfig(quadCfg).IsOk());
    NOVA_CHECK(ctx, qB.SetShakeConfig(quadCfg).IsOk());
    NOVA_CHECK(ctx, cA.SetShakeConfig(cubicCfg).IsOk());
    NOVA_CHECK(ctx, diffSeed.SetShakeConfig(quadCfg).IsOk());

    NOVA_CHECK(ctx, qA.AddTrauma(1.0f, 1337u).IsOk());
    NOVA_CHECK(ctx, qB.AddTrauma(1.0f, 1337u).IsOk());
    NOVA_CHECK(ctx, cA.AddTrauma(1.0f, 1337u).IsOk());
    NOVA_CHECK(ctx, diffSeed.AddTrauma(1.0f, 7331u).IsOk());
    NOVA_CHECK(ctx, qA.ShakeSeed() == 1337u);

    const float dt = 1.0f / 60.0f;
    bool sawSeedDiff = false;
    bool sawCubicSmaller = false;
    Shake2DSample prevSample = qA.CurrentShake();
    for (int step = 1; step <= 60; ++step) {
        const Shake2DSample sQA = qA.StepVisualShake(dt).Value();
        const Shake2DSample sQB = qB.StepVisualShake(dt).Value();
        const Shake2DSample sCA = cA.StepVisualShake(dt).Value();
        const Shake2DSample sDiff = diffSeed.StepVisualShake(dt).Value();

        // Bit-identical replay across independent instances with identical seed.
        NOVA_CHECK(ctx, sQA.trauma == sQB.trauma && sQA.intensity == sQB.intensity);
        NOVA_CHECK(ctx, sQA.offset.x == sQB.offset.x && sQA.offset.y == sQB.offset.y);
        NOVA_CHECK(ctx, sQA.rotationRadians == sQB.rotationRadians);

        // Quadratic vs Cubic curve law: intensity_quad == t^2, intensity_cubic == t^3.
        NOVA_CHECK(ctx, ApproxFloat(sQA.intensity, sQA.trauma * sQA.trauma, 1e-5f));
        NOVA_CHECK(ctx, ApproxFloat(sCA.intensity, sCA.trauma * sCA.trauma * sCA.trauma, 1e-5f));
        if (sQA.trauma > 0.1f && sQA.trauma < 0.9f) {
            NOVA_CHECK(ctx, sCA.intensity < sQA.intensity);
            if (AbsFloat(sQA.offset.x) > 1e-3f) {
                NOVA_CHECK(ctx, AbsFloat(sCA.offset.x) < AbsFloat(sQA.offset.x));
                sawCubicSmaller = true;
            }
        }

        // Strict amplitude envelope bounds.
        NOVA_CHECK(ctx, AbsFloat(sQA.offset.x) <= quadCfg.maxOffsetX * sQA.intensity + 1e-4f);
        NOVA_CHECK(ctx, AbsFloat(sQA.offset.y) <= quadCfg.maxOffsetY * sQA.intensity + 1e-4f);
        NOVA_CHECK(ctx, AbsFloat(sQA.rotationRadians) <= quadCfg.maxRotationRadians * sQA.intensity + 1e-5f);

        // Smooth value noise continuity: consecutive 1/60s step changes are bounded.
        NOVA_CHECK(ctx, (sQA.offset - prevSample.offset).Length() < 40.0f);
        prevSample = sQA;

        if (!sQA.offset.ApproxEquals(sDiff.offset, 1e-3f)) {
            sawSeedDiff = true;
        }
    }
    NOVA_CHECK(ctx, sawSeedDiff && sawCubicSmaller);

    // 2. Zero-dt invariance during active shake (zero drift in time, trauma, offset, rotation).
    Camera2DController paused;
    Camera2DController unpaused;
    NOVA_CHECK(ctx, paused.SetShakeConfig(cubicCfg).IsOk());
    NOVA_CHECK(ctx, unpaused.SetShakeConfig(cubicCfg).IsOk());
    NOVA_CHECK(ctx, paused.AddTrauma(0.75f, 9001u).IsOk());
    NOVA_CHECK(ctx, unpaused.AddTrauma(0.75f, 9001u).IsOk());
    const Shake2DSample firstStepP = paused.StepVisualShake(dt).Value();
    const Shake2DSample firstStepU = unpaused.StepVisualShake(dt).Value();
    NOVA_CHECK(ctx, firstStepP.offset.x == firstStepU.offset.x && firstStepP.offset.y == firstStepU.offset.y);
    const float frozenTime = paused.ShakeTime();
    for (int i = 0; i < 100; ++i) {
        const Shake2DSample z = paused.StepVisualShake(0.0f).Value();
        NOVA_CHECK(ctx, paused.ShakeTime() == frozenTime);
        NOVA_CHECK(ctx, z.trauma == firstStepP.trauma && z.intensity == firstStepP.intensity);
        NOVA_CHECK(ctx, z.offset.x == firstStepP.offset.x && z.offset.y == firstStepP.offset.y);
        NOVA_CHECK(ctx, z.rotationRadians == firstStepP.rotationRadians);
    }
    const Shake2DSample resumedP = paused.StepVisualShake(dt).Value();
    const Shake2DSample resumedU = unpaused.StepVisualShake(dt).Value();
    NOVA_CHECK(ctx, resumedP.offset.x == resumedU.offset.x && resumedP.offset.y == resumedU.offset.y);
    NOVA_CHECK(ctx, resumedP.rotationRadians == resumedU.rotationRadians);

    // 3. Clean ResetShake zeroes everything and reproduces exact seeded sequence on replay.
    paused.ResetShake(9001u);
    NOVA_CHECK(ctx, paused.Trauma() == 0.0f && paused.ShakeTime() == 0.0f);
    NOVA_CHECK(ctx, paused.CurrentShake().intensity == 0.0f &&
                        paused.CurrentShake().offset.ApproxEquals(Vec2(0.0f, 0.0f), 1e-6f) &&
                        paused.CurrentShake().rotationRadians == 0.0f);
    NOVA_CHECK(ctx, paused.AddTrauma(0.75f, 9001u).IsOk());
    const Shake2DSample replayed = paused.StepVisualShake(dt).Value();
    NOVA_CHECK(ctx, replayed.offset.x == firstStepU.offset.x && replayed.offset.y == firstStepU.offset.y);
    NOVA_CHECK(ctx, replayed.rotationRadians == firstStepU.rotationRadians);

    // 4. Extreme finite dt decays trauma cleanly to 0 with finite outputs (no NaN/Inf overflow).
    const Shake2DSample hugeDtSample = paused.StepVisualShake(1e30f).Value();
    NOVA_CHECK(ctx, std::isfinite(paused.ShakeTime()) && hugeDtSample.trauma == 0.0f &&
                        hugeDtSample.intensity == 0.0f &&
                        hugeDtSample.offset.ApproxEquals(Vec2(0.0f, 0.0f), 1e-6f));

    // 5. Camera2DSystem SetShakeConfig / AddTrauma / ResetShake integration.
    auto sysOwner = MakeUnique<Camera2DSystem>(ctx.heap.Context());
    NOVA_CHECK(ctx, sysOwner);
    if (!sysOwner) {
        return;
    }
    Camera2DSystem& sys = *sysOwner;
    ScreenAdapterConfig acfg{};
    acfg.designWidth = 640.0f;
    acfg.designHeight = 360.0f;
    acfg.scaleMode = ScaleMode::Expand;
    SurfaceMetrics sm{};
    sm.logicalWidth = 640u;
    sm.logicalHeight = 360u;
    sm.rawDpr = 1.0f;
    NOVA_CHECK(ctx, sys.RegisterViewport(1u, acfg).IsOk());
    NOVA_CHECK(ctx, sys.CommitSurfaceMetrics(1u, sm).IsOk());
    NOVA_CHECK(ctx, sys.SetShakeConfig(1u, cubicCfg).IsOk());
    NOVA_CHECK(ctx, sys.AddTrauma(1u, 0.8f, 404u).IsOk());
    NOVA_CHECK(ctx, sys.StepVisualFrame(1u, 1.0f, 0.05f).IsOk());
    const Camera2DSnapshot activeSnap = sys.GetSnapshot(1u).Value();
    NOVA_CHECK(ctx, activeSnap.shake.trauma > 0.7f &&
                        ApproxFloat(activeSnap.shake.intensity,
                                    activeSnap.shake.trauma * activeSnap.shake.trauma * activeSnap.shake.trauma, 1e-5f));
    NOVA_CHECK(ctx, sys.ResetShake(1u, 404u).IsOk());
    const Camera2DSnapshot resetSnap = sys.GetSnapshot(1u).Value();
    NOVA_CHECK(ctx, resetSnap.shake.trauma == 0.0f && resetSnap.shake.intensity == 0.0f &&
                        resetSnap.shake.offset.ApproxEquals(Vec2(0.0f, 0.0f), 1e-6f) &&
                        resetSnap.shake.rotationRadians == 0.0f);
}

void TestW9DeadzoneRectLookaheadConvergenceAndFailClosed(TestContext& ctx) {
    // 1. Asymmetric dead-zone rect via SetDeadzoneRect / DeadzoneRect().
    Follow2DConfig cfg{};
    cfg.dampingTauSeconds = 0.1f;
    const Rect2 dzRect(Vec2(-30.0f, -10.0f), Vec2(50.0f, 30.0f)); // X in [-30, +20], Y in [-10, +20]
    cfg.SetDeadzoneRect(dzRect);
    NOVA_CHECK(ctx, cfg.DeadzoneRect().ApproxEquals(dzRect, 1e-5f));
    NOVA_CHECK(ctx, cfg.deadzoneHalfSize.ApproxEquals(Vec2(25.0f, 15.0f), 1e-5f));
    NOVA_CHECK(ctx, cfg.deadzoneOffset.ApproxEquals(Vec2(-5.0f, 5.0f), 1e-5f));

    Camera2DController ctrl;
    NOVA_CHECK(ctx, ctrl.SetFollowConfig(cfg).IsOk());
    NOVA_CHECK(ctx, ctrl.Teleport(Vec2(100.0f, 200.0f)).IsOk());

    // Target inside asymmetric rect [70, 120] x [190, 220]: zero movement!
    const Vec2 insidePts[4] = {Vec2(70.5f, 190.5f), Vec2(119.5f, 219.5f), Vec2(95.0f, 205.0f), Vec2(70.0f, 220.0f)};
    for (int i = 0; i < 4; ++i) {
        NOVA_CHECK(ctx, ctrl.SetTarget(insidePts[i]).IsOk());
        const Vec2 p = ctrl.StepFollow(0.05f).Value();
        NOVA_CHECK(ctx, p.ApproxEquals(Vec2(100.0f, 200.0f), 1e-6f));
    }

    // Target exits right edge of asymmetric rect (+20 -> world X = 150, excess = +30).
    // Converges smoothly so camera center approaches 130 (putting target on right deadzone edge 130 + 20 = 150).
    NOVA_CHECK(ctx, ctrl.SetTarget(Vec2(150.0f, 205.0f)).IsOk());
    float prevX = ctrl.FollowPosition().x;
    for (int i = 0; i < 120; ++i) {
        const Vec2 p = ctrl.StepFollow(1.0f / 60.0f).Value();
        NOVA_CHECK(ctx, p.x >= prevX - 1e-6f && p.x <= 130.0f + 1e-4f);
        NOVA_CHECK(ctx, ApproxFloat(p.y, 200.0f, 1e-5f));
        prevX = p.x;
    }
    NOVA_CHECK(ctx, ctrl.FollowPosition().ApproxEquals(Vec2(130.0f, 200.0f), 1e-2f));

    // 2. Look-ahead + exponential damping frame-rate independence across 15Hz / 60Hz / 120Hz.
    Follow2DConfig laCfg{};
    laCfg.dampingTauSeconds = 0.2f;
    laCfg.lookaheadTime = 0.4f;
    laCfg.maxLookaheadDistance = 60.0f;
    laCfg.lookaheadTauSeconds = 0.15f;

    const int rates[3] = {15, 60, 120};
    Vec2 finalPos[3]{};
    Vec2 finalLook[3]{};
    for (int r = 0; r < 3; ++r) {
        Camera2DController c;
        NOVA_CHECK(ctx, c.SetFollowConfig(laCfg).IsOk());
        NOVA_CHECK(ctx, c.Teleport(Vec2(0.0f, 0.0f)).IsOk());
        NOVA_CHECK(ctx, c.SetTarget(Vec2(0.0f, 0.0f), Vec2(180.0f, 240.0f)).IsOk()); // norm = 300 -> clamped look = (36, 48)
        const float stepDt = 0.5f / static_cast<float>(rates[r]);
        for (int s = 0; s < rates[r]; ++s) {
            NOVA_CHECK(ctx, c.StepFollow(stepDt).IsOk());
        }
        finalPos[r] = c.FollowPosition();
        finalLook[r] = c.LookaheadOffset();
        NOVA_CHECK(ctx, finalLook[r].Length() <= 60.0f + 1e-4f);
    }
    // Look-ahead itself is exact closed-form exponential damping -> matches across all framerates!
    NOVA_CHECK(ctx, finalLook[0].ApproxEquals(finalLook[1], 1e-3f));
    NOVA_CHECK(ctx, finalLook[1].ApproxEquals(finalLook[2], 1e-3f));
    // Follow position converges closely across 60Hz and 120Hz.
    NOVA_CHECK(ctx, finalPos[1].ApproxEquals(finalPos[2], 0.5f));

    // 3. NaN / Inf / negative / invalid-enum fail-closed rejection (zero state mutation!).
    const float kNan = std::numeric_limits<float>::quiet_NaN();
    const float kInf = std::numeric_limits<float>::infinity();
    const float kNegInf = -kInf;

    const Vec2 savedPos = ctrl.FollowPosition();
    const Vec2 savedTarget = ctrl.TargetPosition();
    const Follow2DConfig savedFollow = ctrl.FollowConfig();
    const Shake2DConfig savedShake = ctrl.ShakeConfig();

    Follow2DConfig badFollow = savedFollow;
    badFollow.dampingTauSeconds = kNan;
    NOVA_CHECK(ctx, ctrl.SetFollowConfig(badFollow).Code() == ErrorCode::InvalidArgument);
    badFollow = savedFollow;
    badFollow.deadzoneOffset = Vec2(kInf, 0.0f);
    NOVA_CHECK(ctx, ctrl.SetFollowConfig(badFollow).Code() == ErrorCode::InvalidArgument);
    badFollow = savedFollow;
    badFollow.deadzoneHalfSize = Vec2(-1.0f, 0.0f);
    NOVA_CHECK(ctx, ctrl.SetFollowConfig(badFollow).Code() == ErrorCode::InvalidArgument);
    badFollow = savedFollow;
    badFollow.lookaheadTime = kNegInf;
    NOVA_CHECK(ctx, ctrl.SetFollowConfig(badFollow).Code() == ErrorCode::InvalidArgument);
    badFollow = savedFollow;
    badFollow.maxLookaheadDistance = kNan;
    NOVA_CHECK(ctx, ctrl.SetFollowConfig(badFollow).Code() == ErrorCode::InvalidArgument);

    NOVA_CHECK(ctx, ctrl.SetTarget(Vec2(kNan, 0.0f), Vec2(0.0f, 0.0f)).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, ctrl.SetTarget(Vec2(0.0f, 0.0f), Vec2(0.0f, kInf)).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, ctrl.Teleport(Vec2(kNegInf, 1.0f)).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, ctrl.StepFollow(kNan).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, ctrl.StepFollow(kInf).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, ctrl.StepFollow(-0.016f).Code() == ErrorCode::InvalidArgument);

    Shake2DConfig badShake = savedShake;
    badShake.maxOffsetX = kNan;
    NOVA_CHECK(ctx, ctrl.SetShakeConfig(badShake).Code() == ErrorCode::InvalidArgument);
    badShake = savedShake;
    badShake.frequencyHz = 0.0f;
    NOVA_CHECK(ctx, ctrl.SetShakeConfig(badShake).Code() == ErrorCode::InvalidArgument);
    badShake = savedShake;
    badShake.traumaDecayPerSecond = kInf;
    NOVA_CHECK(ctx, ctrl.SetShakeConfig(badShake).Code() == ErrorCode::InvalidArgument);
    badShake = savedShake;
    badShake.traumaCurve = static_cast<TraumaCurve>(99u);
    NOVA_CHECK(ctx, ctrl.SetShakeConfig(badShake).Code() == ErrorCode::InvalidArgument);

    NOVA_CHECK(ctx, ctrl.AddTrauma(kNan).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, ctrl.AddTrauma(kInf).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, ctrl.AddTrauma(-0.2f).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, ctrl.StepVisualShake(kNan).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, ctrl.StepVisualShake(kInf).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, ctrl.StepVisualShake(-0.1f).Code() == ErrorCode::InvalidArgument);

    // State must be completely unmutated after every rejected call.
    NOVA_CHECK(ctx, ctrl.FollowPosition().ApproxEquals(savedPos, 1e-6f));
    NOVA_CHECK(ctx, ctrl.TargetPosition().ApproxEquals(savedTarget, 1e-6f));
    NOVA_CHECK(ctx, ctrl.FollowConfig().deadzoneOffset.ApproxEquals(savedFollow.deadzoneOffset, 1e-6f));
    NOVA_CHECK(ctx, ctrl.Trauma() == 0.0f);
}

void TestW9WorldBoundsClampingUnderZoomAndShake(TestContext& ctx) {
    auto sysOwner = MakeUnique<Camera2DSystem>(ctx.heap.Context());
    NOVA_CHECK(ctx, sysOwner);
    if (!sysOwner) {
        return;
    }
    Camera2DSystem& sys = *sysOwner;

    ScreenAdapterConfig cfg{};
    cfg.designWidth = 320.0f;
    cfg.designHeight = 180.0f;
    cfg.scaleMode = ScaleMode::Letterbox;
    SurfaceMetrics sm{};
    sm.logicalWidth = 320u;
    sm.logicalHeight = 180u;
    sm.rawDpr = 1.0f;
    NOVA_CHECK(ctx, sys.RegisterViewport(1u, cfg).IsOk());
    NOVA_CHECK(ctx, sys.CommitSurfaceMetrics(1u, sm).IsOk());

    const Rect2 worldBounds(Vec2(100.0f, 50.0f), Vec2(800.0f, 500.0f)); // X in [100, 900], Y in [50, 550]
    Shake2DConfig scfg{};
    scfg.maxOffsetX = 60.0f;
    scfg.maxOffsetY = 50.0f;
    scfg.maxRotationRadians = 0.25f;
    scfg.traumaDecayPerSecond = 0.4f;
    scfg.frequencyHz = 18.0f;
    NOVA_CHECK(ctx, sys.SetShakeConfig(1u, scfg).IsOk());

    // 1. Near every corner of worldBounds under multiple zooms + active translational & rotational shake,
    //    ALL FOUR corners of the final visual viewport must stay inside worldBounds!
    const float zooms[3] = {0.75f, 1.0f, 2.0f};
    const Vec2 cornerTargets[4] = {
        Vec2(110.0f, 60.0f),
        Vec2(890.0f, 60.0f),
        Vec2(110.0f, 540.0f),
        Vec2(890.0f, 540.0f),
    };
    for (int z = 0; z < 3; ++z) {
        for (int c = 0; c < 4; ++c) {
            Camera2DState st{};
            st.position = cornerTargets[c];
            st.zoom = zooms[z];
            st.clampToBounds = true;
            st.worldBounds = worldBounds;
            NOVA_CHECK(ctx, sys.SwitchCamera(1u, st).IsOk());
            NOVA_CHECK(ctx, sys.AddTrauma(1u, 1.0f, static_cast<uint32_t>(100 + z * 10 + c)).IsOk());

            for (int step = 0; step < 15; ++step) {
                NOVA_CHECK(ctx, sys.StepVisualFrame(1u, 1.0f, 1.0f / 60.0f).IsOk());
                const Camera2DSnapshot snap = sys.GetSnapshot(1u).Value();
                const Rect2 er = snap.layout.effectiveRect;
                const Vec2 screenCorners[4] = {
                    er.position,
                    Vec2(er.End().x, er.position.y),
                    Vec2(er.position.x, er.End().y),
                    er.End(),
                };
                for (int k = 0; k < 4; ++k) {
                    const Vec2 w = snap.visualViewProj.screenToWorld.ApplyPoint(screenCorners[k]);
                    NOVA_CHECK(ctx, w.x >= worldBounds.position.x - 1e-2f && w.x <= worldBounds.End().x + 1e-2f);
                    NOVA_CHECK(ctx, w.y >= worldBounds.position.y - 1e-2f && w.y <= worldBounds.End().y + 1e-2f);
                }
                // Authoritative FixedTick rotation must stay completely unpolluted by shake!
                NOVA_CHECK(ctx, ApproxFloat(snap.fixedState.rotation, 0.0f, 1e-6f));
            }
        }
    }

    // 2. Viewport exceeds bounds along X only, Y only, and BOTH axes (with active shake!) -> centers gracefully.
    {
        // Narrow X bounds (width 200 < 320 at zoom 1), tall Y bounds (height 600 > 180): center X=100, clamp Y.
        const Rect2 narrowX(Vec2(0.0f, 0.0f), Vec2(200.0f, 600.0f));
        Camera2DState st{};
        st.position = Vec2(500.0f, 10.0f);
        st.zoom = 1.0f;
        st.clampToBounds = true;
        st.worldBounds = narrowX;
        NOVA_CHECK(ctx, sys.SwitchCamera(1u, st).IsOk());
        NOVA_CHECK(ctx, sys.AddTrauma(1u, 1.0f, 555u).IsOk());
        NOVA_CHECK(ctx, sys.StepVisualFrame(1u, 1.0f, 0.02f).IsOk());
        const Camera2DSnapshot snap = sys.GetSnapshot(1u).Value();
        NOVA_CHECK(ctx, ApproxFloat(snap.fixedState.position.x, 100.0f, 1e-4f));
        NOVA_CHECK(ctx, ApproxFloat(snap.visualState.position.x, 100.0f, 1e-4f));
        NOVA_CHECK(ctx, snap.visualState.position.y >= 90.0f - 1e-3f && snap.visualState.position.y <= 510.0f + 1e-3f);
    }
    {
        // Zoomed far out (zoom 0.25 -> visible 1280x720 > 800x500): centers gracefully on BOTH axes even under shake!
        Camera2DState st{};
        st.position = Vec2(-999.0f, 999.0f);
        st.zoom = 0.25f;
        st.clampToBounds = true;
        st.worldBounds = worldBounds; // center = (500, 300)
        NOVA_CHECK(ctx, sys.SwitchCamera(1u, st).IsOk());
        NOVA_CHECK(ctx, sys.AddTrauma(1u, 1.0f, 777u).IsOk());
        for (int i = 0; i < 10; ++i) {
            NOVA_CHECK(ctx, sys.StepVisualFrame(1u, 1.0f, 0.02f).IsOk());
            const Camera2DSnapshot snap = sys.GetSnapshot(1u).Value();
            NOVA_CHECK(ctx, snap.fixedState.position.ApproxEquals(Vec2(500.0f, 300.0f), 1e-4f));
            NOVA_CHECK(ctx, snap.visualState.position.ApproxEquals(Vec2(500.0f, 300.0f), 1e-4f));
        }
    }

    // 3. SetWorldBounds fail-closed rejection on NaN / Inf / negative size / overflowing End().
    const float kNan = std::numeric_limits<float>::quiet_NaN();
    const float kInf = std::numeric_limits<float>::infinity();
    const SnapshotToken tokBefore = sys.GetSnapshotToken(1u).Value();
    NOVA_CHECK(ctx, sys.SetWorldBounds(1u, Rect2(Vec2(kNan, 0.0f), Vec2(100.0f, 100.0f)), true).Code() ==
                        ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, sys.SetWorldBounds(1u, Rect2(Vec2(0.0f, 0.0f), Vec2(-10.0f, 100.0f)), true).Code() ==
                        ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, sys.SetWorldBounds(1u, Rect2(Vec2(0.0f, 0.0f), Vec2(kInf, 100.0f)), true).Code() ==
                        ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, sys.SetWorldBounds(1u, Rect2(Vec2(3e38f, 0.0f), Vec2(3e38f, 100.0f)), true).Code() ==
                        ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, sys.GetSnapshotToken(1u).Value() == tokBefore);
}

void TestW9PixelPerfectSnapPixelsPerUnitAndNoShimmer(TestContext& ctx) {
    // 1. Pure SnapPositionToPixelGrid helper: exact integer texel grid & fail-closed validation.
    const float kNan = std::numeric_limits<float>::quiet_NaN();
    const float kInf = std::numeric_limits<float>::infinity();

    const Result<Vec2> s16 = SnapPositionToPixelGrid(Vec2(1.03f, -2.04f), 16.0f);
    NOVA_CHECK(ctx, s16.IsOk() && s16.Value().ApproxEquals(Vec2(1.0f, -2.0625f), 1e-5f));
    const Result<Vec2> s8 = SnapPositionToPixelGrid(Vec2(10.31f, 20.69f), 8.0f);
    NOVA_CHECK(ctx, s8.IsOk() && s8.Value().ApproxEquals(Vec2(10.25f, 20.75f), 1e-5f));

    // Fail-closed on invalid pixelsPerUnit or non-finite inputs.
    NOVA_CHECK(ctx, SnapPositionToPixelGrid(Vec2(1.0f, 2.0f), 0.0f).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, SnapPositionToPixelGrid(Vec2(1.0f, 2.0f), -16.0f).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, SnapPositionToPixelGrid(Vec2(1.0f, 2.0f), kNan).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, SnapPositionToPixelGrid(Vec2(1.0f, 2.0f), kInf).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, SnapPositionToPixelGrid(Vec2(kNan, 2.0f), 16.0f).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, SnapPositionToPixelGrid(Vec2(1.0f, 2.0f), 16.0f, kInf).Code() == ErrorCode::InvalidArgument);

    // 2. Camera2DSystem pixel-art grid snapping with pixelsPerUnit = 16.0f across DPR changes and sub-texel motion.
    auto sysOwner = MakeUnique<Camera2DSystem>(ctx.heap.Context());
    NOVA_CHECK(ctx, sysOwner);
    if (!sysOwner) {
        return;
    }
    Camera2DSystem& sys = *sysOwner;

    ScreenAdapterConfig cfg{};
    cfg.designWidth = 320.0f;
    cfg.designHeight = 180.0f;
    cfg.scaleMode = ScaleMode::Expand;
    cfg.maxDpr = 3.0f;
    NOVA_CHECK(ctx, sys.RegisterViewport(1u, cfg).IsOk());

    SurfaceMetrics sm{};
    sm.logicalWidth = 640u;
    sm.logicalHeight = 360u;
    sm.rawDpr = 1.5f;
    NOVA_CHECK(ctx, sys.CommitSurfaceMetrics(1u, sm).IsOk());

    NOVA_CHECK(ctx, sys.SetPixelSnap(1u, true, 16.0f).IsOk());

    // Sub-texel motion across 50 tiny steps (0.005 < 1/16 = 0.0625): visual center locks cleanly to exact
    // 1/16 multiples with zero sub-pixel shimmering, while authoritative FixedTick stays exact!
    for (int i = 0; i < 50; ++i) {
        Camera2DState st{};
        st.position = Vec2(10.0f + static_cast<float>(i) * 0.005f, -4.0f + static_cast<float>(i) * 0.003f);
        st.zoom = 2.0f;
        st.pixelSnap = true;
        st.pixelsPerUnit = 16.0f;
        NOVA_CHECK(ctx, sys.SwitchCamera(1u, st).IsOk());

        const Camera2DSnapshot snap = sys.GetSnapshot(1u).Value();
        const Vec2 screenCenter = snap.layout.effectiveRect.Center();
        const Vec2 fixedCenter = sys.ScreenToWorld2D(snap.Token(), screenCenter, CameraSample::FixedTick).Value();
        const Vec2 visualCenter =
            sys.ScreenToWorld2D(snap.Token(), screenCenter, CameraSample::InterpolatedVisual).Value();

        // Authoritative FixedTick is NEVER quantized.
        NOVA_CHECK(ctx, fixedCenter.ApproxEquals(st.position, 1e-4f));

        // Visual center is an exact integer multiple of 1/16 world units!
        const float tx = visualCenter.x * 16.0f;
        const float ty = visualCenter.y * 16.0f;
        NOVA_CHECK(ctx, ApproxFloat(tx, std::floor(tx + 0.5f), 1e-3f));
        NOVA_CHECK(ctx, ApproxFloat(ty, std::floor(ty + 0.5f), 1e-3f));
        NOVA_CHECK(ctx, AbsFloat(visualCenter.x - st.position.x) <= (0.5f / 16.0f) + 1e-4f);
        NOVA_CHECK(ctx, AbsFloat(visualCenter.y - st.position.y) <= (0.5f / 16.0f) + 1e-4f);
    }

    // Art-grid pixelsPerUnit = 16.0f stays invariant across DPR 1.0 / 1.5 / 2.0!
    Camera2DState probeState{};
    probeState.position = Vec2(5.03f, -3.09f); // 5.03*16=80.48 -> 80/16=5.0; -3.09*16=-49.44 -> -49/16=-3.0625
    probeState.zoom = 1.75f;
    probeState.pixelSnap = true;
    probeState.pixelsPerUnit = 16.0f;
    NOVA_CHECK(ctx, sys.SwitchCamera(1u, probeState).IsOk());
    const float dprs[3] = {1.0f, 1.5f, 2.0f};
    for (int d = 0; d < 3; ++d) {
        SurfaceMetrics dm = sm;
        dm.rawDpr = dprs[d];
        NOVA_CHECK(ctx, sys.CommitSurfaceMetrics(1u, dm).IsOk());
        const Camera2DSnapshot snap = sys.GetSnapshot(1u).Value();
        const Vec2 visualCenter =
            sys.ScreenToWorld2D(snap.Token(), snap.layout.effectiveRect.Center(), CameraSample::InterpolatedVisual)
                .Value();
        NOVA_CHECK(ctx, visualCenter.ApproxEquals(Vec2(5.0f, -3.0625f), 1e-4f));
    }

    // Fail-closed rejection of negative / NaN / Inf pixelsPerUnit with atomic rollback.
    const SnapshotToken tokBefore = sys.GetSnapshotToken(1u).Value();
    NOVA_CHECK(ctx, sys.SetPixelSnap(1u, true, -1.0f).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, sys.SetPixelSnap(1u, true, kNan).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, sys.SetPixelSnap(1u, true, kInf).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(ctx, sys.GetSnapshotToken(1u).Value() == tokBefore);
}

} // namespace

int main() {
    TestContext ctx;
    RunCase(ctx, "C11 Surface transaction and first pick", TestC11SurfaceTransaction);
    RunCase(ctx, "C11 Cover, rotation and independent target pixel reference", TestC11VisiblePixelsAndPicking);
    RunCase(ctx, "C11 Revision, shared edges and slot reuse", TestC11RevisionAndLease);
    RunCase(ctx, "CAM-01 DocsNumericalExampleAndDprCap", TestCam01DocsNumericalExampleAndDprCap);
    RunCase(ctx, "CAM-01 AllScaleModesRenderScaleAndSplitScreen", TestCam01AllScaleModesRenderScaleAndSplitScreen);
    RunCase(ctx, "CAM-01 ZeroSizeGuardMinimizedAndRestore", TestCam01ZeroSizeGuardMinimizedAndRestore);
    RunCase(ctx, "CAM-02 AntiDoubleDeductionDocsExample", TestCam02AntiDoubleDeductionDocsExample);
    RunCase(ctx, "CAM-02 RotationOcclusionsAndNegativeAreaRejection",
            TestCam02RotationOcclusionsAndNegativeAreaRejection);
    RunCase(ctx, "CAM-03 FourCornersRoundTripAllModes", TestCam03FourCornersRoundTripAllModes);
    RunCase(ctx, "CAM-03 SingularAndInvalidGuards", TestCam03SingularAndInvalidGuards);
    RunCase(ctx, "CAM-03 PixelSnapAndSmallBoundsAutoCenter", TestCam03PixelSnapAndSmallBoundsAutoCenter);
    RunCase(ctx, "CAM-04 MultiViewportSnapshotsAndStaleGuard", TestCam04MultiViewportSnapshotsAndStaleGuard);
    RunCase(ctx, "CAM-05 FollowFramerateIndependenceDeadzoneLookaheadTeleportPause",
            TestCam05FollowFramerateIndependenceDeadzoneLookaheadTeleportPause);
    RunCase(ctx, "CAM-05 TraumaShakeDeterministicReducedMotionAndVisualIsolation",
            TestCam05TraumaShakeDeterministicReducedMotionAndVisualIsolation);
    RunCase(ctx, "HARDEN DPR1-3 AsymmetricSafeArea And FbBounds", TestHardenDprAsymmetricSafeAreaAndFbBounds);
    RunCase(ctx, "HARDEN FiniteMappingOverflow", TestHardenFiniteMappingOverflow);
    RunCase(ctx, "HARDEN CardinalRotations 0-90-180-270 RoundTrip", TestHardenCardinalRotationsRoundTripConsistency);
    RunCase(ctx, "HARDEN AtomicRollback On InvalidAndSingularUpdates", TestHardenAtomicRollbackOnFailure);
    RunCase(ctx, "W9 TraumaShake Curves Replay ZeroDt And Reset", TestW9TraumaShakeCurvesReplayZeroDtAndReset);
    RunCase(ctx, "W9 DeadzoneRect Lookahead Convergence And FailClosed",
            TestW9DeadzoneRectLookaheadConvergenceAndFailClosed);
    RunCase(ctx, "W9 WorldBounds Clamping Under Zoom And Shake", TestW9WorldBoundsClampingUnderZoomAndShake);
    RunCase(ctx, "W9 PixelPerfectSnap PixelsPerUnit And NoShimmer", TestW9PixelPerfectSnapPixelsPerUnitAndNoShimmer);

    std::printf("NOVA_CAMERA_2D_TESTS summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
                static_cast<unsigned long long>(ctx.cases), static_cast<unsigned long long>(ctx.checks),
                static_cast<unsigned long long>(ctx.failures), static_cast<unsigned long long>(ctx.failedCases));
    return ctx.failures == 0 ? 0 : 1;
}
