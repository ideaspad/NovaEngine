// Wave 10 Integration Test: Composed Tween Sequences (Cubic-Bezier, Repeat/Yoyo, Playback Rate,
// Reverse, TweenSequencePlan, TweenGroup) + Painter2D Procedural Game Shapes (AA Rounded Rects,
// Radial Cooldown / Annular Sector AoE Telegraphs, Cubic Beziers, Dashed Polylines, 9-Slice Panels)
// wired through live Runtime2DApp & Graphics2D with zero-step redraw invariance and zero heap leaks.
//
// Strictly zero-STL (ADR-0012).

#include <limits>
#include <math.h>
#include <stdint.h>
#include <stdio.h>

#include "backends/null/null_device.hpp"
#include "graphics2d.hpp"
#include "memory/allocator.hpp"
#include "painter_2d.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "runtime_app.hpp"
#include "script_world_api.hpp"
#include "tween.hpp"

// Wave 10 Runtime2D presentation tween bridge helpers (defined in runtime_presentation_commands.cpp).
namespace nova::runtime2d::presentation {

[[nodiscard]] uint64_t PackRuntimeTweenCubicBezierQ3_12(float x1, float y1, float x2, float y2) noexcept;
[[nodiscard]] Result<tween::PropertyBindingKey> ResolveRuntimePresentationPropertyKey(
    const Runtime2DApp& app, uint64_t uuidHigh, uint64_t uuidLow, uint64_t componentStableKey,
    uint32_t fieldId) noexcept;
[[nodiscard]] Result<tween::TweenHandle> SubmitRuntimeTweenSequence(
    Runtime2DApp& app, const tween::TweenSequencePlan& sequence, const tween::SubmitOptions& options) noexcept;
[[nodiscard]] Result<tween::TweenHandle> SubmitRuntimeTweenGroup(
    Runtime2DApp& app, const tween::TweenGroup& group, const tween::SubmitOptions& options) noexcept;
[[nodiscard]] Result<void> SetRuntimeTweenPlaybackRate(Runtime2DApp& app, tween::TweenHandle handle,
                                                       double playbackRate) noexcept;
[[nodiscard]] Result<void> ReverseRuntimeTween(Runtime2DApp& app, tween::TweenHandle handle) noexcept;
[[nodiscard]] Result<void> PauseRuntimeTween(Runtime2DApp& app, tween::TweenHandle handle) noexcept;
[[nodiscard]] Result<void> ResumeRuntimeTween(Runtime2DApp& app, tween::TweenHandle handle) noexcept;
[[nodiscard]] Result<void> SeekRuntimeTween(Runtime2DApp& app, tween::TweenHandle handle,
                                            tween::TimeNs totalTimeNs) noexcept;
[[nodiscard]] Result<void> StopRuntimeTween(Runtime2DApp& app, tween::TweenHandle handle) noexcept;
[[nodiscard]] Result<tween::TweenHandle> RestartRuntimeTween(Runtime2DApp& app, tween::TweenHandle handle) noexcept;
[[nodiscard]] Result<tween::TweenInspectInfo> InspectRuntimeTween(const Runtime2DApp& app,
                                                                  tween::TweenHandle handle) noexcept;

} // namespace nova::runtime2d::presentation

// Wave 10 Runtime2D Painter2D procedural overlay helpers (defined in runtime_app_render.cpp).
namespace nova::runtime2d {

void ClearRuntimeProceduralOverlays(Runtime2DApp& app) noexcept;
[[nodiscard]] uint32_t RuntimeProceduralOverlayCount(const Runtime2DApp& app) noexcept;
[[nodiscard]] render::geometry::PainterStats QueryRuntimeProceduralOverlayStats(const Runtime2DApp& app) noexcept;
[[nodiscard]] render::geometry::GeometryCacheStats QueryRuntimeProceduralOverlayCacheStats(
    const Runtime2DApp& app) noexcept;
[[nodiscard]] Result<void> EnqueueRuntimeRoundedRectAA(Runtime2DApp& app, bool screenSpace, Rect2 rect,
                                                       float cornerRadius, uint32_t colorRgba,
                                                       float fringeWidthPx = 1.0f, int16_t sortingLayer = 4,
                                                       int16_t zIndex = 0) noexcept;
[[nodiscard]] Result<void> EnqueueRuntimeStrokeRoundedRectAA(Runtime2DApp& app, bool screenSpace, Rect2 rect,
                                                             float cornerRadius, float strokeWidth, uint32_t colorRgba,
                                                             float fringeWidthPx = 1.0f, int16_t sortingLayer = 4,
                                                             int16_t zIndex = 0) noexcept;
[[nodiscard]] Result<void> EnqueueRuntimeAnnularSector(Runtime2DApp& app, bool screenSpace, Vec2 center,
                                                       float innerRadius, float outerRadius, float startAngleRad,
                                                       float sweepAngleRad, uint32_t colorRgba,
                                                       uint32_t segmentCount = 0u, int16_t sortingLayer = 4,
                                                       int16_t zIndex = 0) noexcept;
[[nodiscard]] Result<void> EnqueueRuntimeRadialCooldown(Runtime2DApp& app, bool screenSpace, Vec2 center,
                                                        float innerRadius, float outerRadius, float progress01,
                                                        uint32_t colorRgba,
                                                        float startAngleRad = -render::geometry::kHalfPiF,
                                                        bool clockwise = true, uint32_t segmentCount = 0u,
                                                        int16_t sortingLayer = 4, int16_t zIndex = 0) noexcept;
[[nodiscard]] Result<void> EnqueueRuntimeCubicBezier(Runtime2DApp& app, bool screenSpace, Vec2 p0, Vec2 control1,
                                                     Vec2 control2, Vec2 p1, float strokeWidth, uint32_t colorRgba,
                                                     uint32_t fixedSegments = 0u, int16_t sortingLayer = 4,
                                                     int16_t zIndex = 0) noexcept;
[[nodiscard]] Result<void> EnqueueRuntimeDashedPolyline(Runtime2DApp& app, bool screenSpace, Span<const Vec2> points,
                                                        bool closed, float dashLength, float gapLength,
                                                        float phaseOffset, float strokeWidth, uint32_t colorRgba,
                                                        int16_t sortingLayer = 4, int16_t zIndex = 0) noexcept;
[[nodiscard]] Result<void> EnqueueRuntimeNineSlice(Runtime2DApp& app, bool screenSpace,
                                                   const render::geometry::NineSliceDesc& desc,
                                                   uint64_t textureAssetId = 0u, bool linearSampler = true,
                                                   int16_t sortingLayer = 4, int16_t zIndex = 0) noexcept;
[[nodiscard]] Result<render::geometry::PainterStats> SubmitPainter2DToGraphics2D(
    render::geometry::Painter2D& painter, render::Graphics2D& graphics, const render::geometry::GeometrySubmitMeta& meta,
    const render::DrawSubmitOptions& baseOptions = render::DrawSubmitOptions{},
    render::geometry::GeometryRejectInfo* outReject = nullptr) noexcept;

} // namespace nova::runtime2d

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::render;
using namespace nova::render::geometry;
using namespace nova::runtime2d;
using namespace nova::runtime2d::presentation;
namespace pc = nova::presentation::contract;

int g_failures = 0;

void CheckImpl(bool cond, const char* expr, int line) noexcept {
    if (!cond) {
        fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        ++g_failures;
    }
}

#define W10_CHECK(expr) CheckImpl(static_cast<bool>(expr), #expr, __LINE__)

constexpr uint64_t kSpriteTexGuid = UINT64_C(0x5731305445580001);
constexpr uint64_t kPanelTexGuid = UINT64_C(0x5731305445580002);
constexpr uint32_t kViewportW = 640u;
constexpr uint32_t kViewportH = 384u;

constexpr uint16_t kTweenFlagYoyo = static_cast<uint16_t>(tween::LoopMode::Yoyo);
constexpr uint16_t kTweenFlagStartReversed = 0x0010u;
constexpr uint16_t kTweenCtrlFlagExtended = 0x0001u;

struct W10ScriptHost final : public IScriptHost2D {
    FixedArray<ScriptPresentationCmd, 32u> cmds{};
    FixedArray<pc::CommandReceipt, 64u> receipts{};
    uint32_t cmdCount = 0u;
    uint32_t receiptCount = 0u;

    ScriptPresentationCmd& Push(ScriptUnifiedOpCode op, uint32_t targetRef = 0u) noexcept {
        auto& c = cmds[cmdCount++];
        c = ScriptPresentationCmd{};
        c.opcode = op;
        c.targetLocalRef = targetRef;
        return c;
    }

    uint32_t SpawnSpriteEntity(uint64_t uuidLow, float x, float y, uint64_t spriteCompKey = 100u) noexcept {
        auto& sp = Push(ScriptUnifiedOpCode::PresPrefabInstantiate);
        sp.assetGuid = 777u;
        sp.uuidHigh = 1u;
        sp.uuidLow = uuidLow;
        sp.f0 = x;
        sp.f1 = y;
        sp.f2 = 1.0f;
        sp.f3 = 1.0f;
        uint32_t createdRef = 0u;
        for (uint32_t i = 0u; i < cmdCount; ++i) {
            if (UnifiedOpCreatesLocalRef(cmds[i].opcode)) {
                ++createdRef;
            }
        }
        auto& spr = Push(ScriptUnifiedOpCode::PresSpriteBind, createdRef);
        spr.keyA = spriteCompKey;
        spr.assetGuid = kSpriteTexGuid;
        spr.f2 = 1.0f;
        spr.f3 = 1.0f;
        return createdRef;
    }

    Result<void> LoadSource(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> TryReload(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return Result<void>::Success(); }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& out) const noexcept override {
        out = 0u;
        return Result<void>::Success();
    }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return Result<void>::Success(); }
    Result<void> Reset() noexcept override { return Result<void>::Success(); }
    uint32_t CurrentVersion() const noexcept override { return 1u; }
    uint32_t BindingFailureCount() const noexcept override { return 0u; }
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x5731305343524950); }
    bool SupportsWorldContext() const noexcept override { return true; }
    Result<void> ResetWorld(IScriptWorldContext&) noexcept override { return Result<void>::Success(); }

    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        // Drain and acknowledge previous receipts so the 64-slot ring stays fresh.
        const uint32_t pending = world.ActivePresentationReceiptCount();
        for (uint32_t i = 0u; i < pending; ++i) {
            IScriptWorldContext::PresentationReceiptSummary summary{};
            if (world.ReadActivePresentationReceiptAt(0u, summary)) {
                auto detail = world.QueryPresentationReceipt(summary.requestId);
                if (detail.IsOk() && receiptCount < receipts.Size()) {
                    receipts[receiptCount++] = detail.Value();
                }
                (void)world.AcknowledgePresentationReceipt(summary.requestId);
            }
        }
        for (uint32_t i = 0u; i < cmdCount; ++i) {
            auto r = world.StagePresentationCommand(cmds[i]);
            if (r.IsErr()) {
                return r.GetError();
            }
        }
        cmdCount = 0u;
        return Result<void>::Success();
    }
};

bool InitApp(AllocatorContext alloc, IDevice& dev, W10ScriptHost& host, Runtime2DApp& app) noexcept {
    ProjectConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = &dev;
    cfg.scriptHost = &host;
    cfg.gameId = StringView("w10_tween_painter");
    cfg.initialSceneName = StringView("stage_w10");
    cfg.initialLocale = StringView("en-US");
    cfg.width = kViewportW;
    cfg.height = kViewportH;
    cfg.enableUi = false;
    cfg.headless = false;
    cfg.workerThreadCount = 0u;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
    if (app.Initialize(cfg).IsErr()) {
        return false;
    }
    uint8_t px[16u * 16u * 4u]{};
    for (size_t i = 0u; i < sizeof(px); i += 4u) {
        px[i + 0u] = 240u;
        px[i + 1u] = 180u;
        px[i + 2u] = 60u;
        px[i + 3u] = 255u;
    }
    if (app.RegisterProjectTextureRGBA8(kSpriteTexGuid, 16u, 16u, {px, sizeof(px)}).IsErr()) {
        return false;
    }
    if (app.RegisterProjectTextureRGBA8(kPanelTexGuid, 16u, 16u, {px, sizeof(px)}).IsErr()) {
        return false;
    }
    const uint8_t emptyNpac[32] = {'N', 'P', 'A', 'C', 1u};
    PresentationMountOptions opts{};
    opts.explicitEmptyCatalog = true;
    return MountRuntimePresentationCatalog(app, {emptyNpac, sizeof(emptyNpac)}, {}, opts).IsOk();
}

void TestRuntimeTweenScriptAndComposedDispatch(AllocatorContext alloc) noexcept {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto devRes = rhi::NullDevice::Create(alloc, desc);
    W10_CHECK(devRes.IsOk());
    if (devRes.IsErr()) return;
    auto& dev = *devRes.Value();

    W10ScriptHost host{};
    Runtime2DApp app;
    W10_CHECK(InitApp(alloc, dev, host, app));

    // ---- 1. Script PresTweenSequence: Cubic-Bezier overshoot + fail-closed validation ----
    const uint32_t e1Ref = host.SpawnSpriteEntity(10u, 100.0f, 80.0f);
    const uint32_t e2Ref = host.SpawnSpriteEntity(20u, 50.0f, 120.0f);
    const uint32_t e3Ref = host.SpawnSpriteEntity(30u, 200.0f, 160.0f);

    // Valid overshoot cubic-bezier(0.34, 1.56, 0.64, 1.0) on e1 LocalX: 100 -> 200 over 0.2s.
    {
        auto& tw = host.Push(ScriptUnifiedOpCode::PresTweenSequence, e1Ref);
        tw.keyA = 501u;
        tw.keyB = 1u; // LocalX
        tw.u32A = static_cast<uint32_t>(pc::ClockDomain::VisualFrame);
        tw.u32B = static_cast<uint32_t>(tween::EaseType::CubicBezier);
        tw.valueBits = PackRuntimeTweenCubicBezierQ3_12(0.34f, 1.56f, 0.64f, 1.0f);
        tw.f0 = 100.0f;
        tw.f1 = 200.0f;
        tw.f2 = 0.2f;
    }
    // Fail-closed: invalid cubic-bezier x1 = -0.25 (outside [0, 1]).
    {
        auto& bad = host.Push(ScriptUnifiedOpCode::PresTweenSequence, e2Ref);
        bad.keyA = 502u;
        bad.keyB = 1u;
        bad.u32A = static_cast<uint32_t>(pc::ClockDomain::VisualFrame);
        bad.u32B = static_cast<uint32_t>(tween::EaseType::CubicBezier);
        bad.valueBits = PackRuntimeTweenCubicBezierQ3_12(-0.25f, 0.5f, 0.5f, 1.0f);
        bad.f0 = 50.0f;
        bad.f1 = 150.0f;
        bad.f2 = 0.2f;
    }
    // Fail-closed: unknown flag bit.
    {
        auto& badFlag = host.Push(ScriptUnifiedOpCode::PresTweenSequence, e2Ref);
        badFlag.keyA = 502u;
        badFlag.keyB = 1u;
        badFlag.flags = 0x0080u;
        badFlag.u32A = static_cast<uint32_t>(pc::ClockDomain::VisualFrame);
        badFlag.u32B = static_cast<uint32_t>(tween::EaseType::Linear);
        badFlag.f0 = 50.0f;
        badFlag.f1 = 150.0f;
        badFlag.f2 = 0.2f;
    }
    // Valid bounded Yoyo (2 laps) at 2.0x playback rate on e2 LocalX: 50 -> 150 over 0.2s per lap.
    {
        auto& yoyo = host.Push(ScriptUnifiedOpCode::PresTweenSequence, e2Ref);
        yoyo.keyA = 502u;
        yoyo.keyB = 1u;
        yoyo.flags = kTweenFlagYoyo;
        yoyo.u32C = 2u; // 2 laps (forward + back)
        yoyo.u32A = static_cast<uint32_t>(pc::ClockDomain::VisualFrame);
        yoyo.u32B = static_cast<uint32_t>(tween::EaseType::Linear);
        yoyo.f0 = 50.0f;
        yoyo.f1 = 150.0f;
        yoyo.f2 = 0.2f;
        yoyo.f3 = 2.0f; // 2x playback rate -> each lap takes 0.1s real visual time
    }
    // Valid start-reversed tween on e3 LocalX: 200 -> 300 over 0.2s (starts at 300 and runs back to 200).
    {
        auto& rev = host.Push(ScriptUnifiedOpCode::PresTweenSequence, e3Ref);
        rev.keyA = 503u;
        rev.keyB = 1u;
        rev.flags = kTweenFlagStartReversed;
        rev.u32A = static_cast<uint32_t>(pc::ClockDomain::VisualFrame);
        rev.u32B = static_cast<uint32_t>(tween::EaseType::Linear);
        rev.f0 = 200.0f;
        rev.f1 = 300.0f;
        rev.f2 = 0.2f;
    }

    W10_CHECK(dev.WaitIdle().IsOk());
    W10_CHECK(app.StepFixedTicks(1u).IsOk());
    // Step once more to harvest receipts from step 1.
    W10_CHECK(dev.WaitIdle().IsOk());
    W10_CHECK(app.StepFixedTicks(1u).IsOk());

    // 3*(spawn+sprite) = 6 + 5 tween ops = 11 receipts.
    W10_CHECK(host.receiptCount == 11u);
    W10_CHECK(host.receipts[6].status == pc::ReceiptStatus::Published); // CubicBezier
    W10_CHECK(host.receipts[7].status == pc::ReceiptStatus::Failed &&
              host.receipts[7].errorCode == pc::ContractError::InvalidArgument); // bad x1
    W10_CHECK(host.receipts[8].status == pc::ReceiptStatus::Failed &&
              host.receipts[8].errorCode == pc::ContractError::InvalidArgument); // bad flag
    W10_CHECK(host.receipts[9].status == pc::ReceiptStatus::Published);          // Yoyo 2x
    W10_CHECK(host.receipts[10].status == pc::ReceiptStatus::Published);         // StartReversed

    const pc::PresentationHandle yoyoHandle = host.receipts[9].resultHandle;
    W10_CHECK(yoyoHandle.IsValid());

    // First visual advance activates start phase (P10 §4). Then advance 12 frames (~0.2s total).
    // At ~0.1s (frame 7), cubic-bezier overshoot exceeds 200, yoyo reaches 150 peak, start-reversed moves toward 200.
    bool sawCubicOvershoot = false;
    bool sawYoyoPeak = false;
    bool sawReversedMid = false;
    PresentationSpriteSnapshot s1{}, s2{}, s3{};
    for (uint32_t f = 0u; f < 14u; ++f) {
        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
        W10_CHECK(app.InspectPresentationSprite(1u, 10u, 100u, s1));
        W10_CHECK(app.InspectPresentationSprite(1u, 20u, 100u, s2));
        W10_CHECK(app.InspectPresentationSprite(1u, 30u, 100u, s3));
        if (s1.worldTransform.m02 > 202.0f) {
            sawCubicOvershoot = true;
        }
        if (s2.worldTransform.m02 >= 145.0f) {
            sawYoyoPeak = true;
        }
        if (s3.worldTransform.m02 < 295.0f && s3.worldTransform.m02 > 205.0f) {
            sawReversedMid = true;
        }
    }
    W10_CHECK(sawCubicOvershoot);
    W10_CHECK(sawYoyoPeak);
    W10_CHECK(sawReversedMid);
    // Final settled values: e1 == 200, e2 (2-lap yoyo) returned to 50, e3 (reversed) settled at 200.
    W10_CHECK(fabsf(s1.worldTransform.m02 - 200.0f) < 0.01f);
    W10_CHECK(fabsf(s2.worldTransform.m02 - 50.0f) < 0.01f);
    W10_CHECK(fabsf(s3.worldTransform.m02 - 200.0f) < 0.01f);

    // ---- 2. Extended PresTweenControl (Resume / SetPlaybackRate / Reverse / Restart) ----
    const uint32_t e4Ref = host.SpawnSpriteEntity(40u, 0.0f, 40.0f);
    {
        auto& tw = host.Push(ScriptUnifiedOpCode::PresTweenSequence, e4Ref);
        tw.keyA = 504u;
        tw.keyB = 1u;
        tw.u32A = static_cast<uint32_t>(pc::ClockDomain::VisualFrame);
        tw.u32B = static_cast<uint32_t>(tween::EaseType::Linear);
        tw.f0 = 0.0f;
        tw.f1 = 200.0f;
        tw.f2 = 1.0f;
    }
    W10_CHECK(dev.WaitIdle().IsOk());
    W10_CHECK(app.StepFixedTicks(1u).IsOk());
    host.receiptCount = 0u;
    W10_CHECK(dev.WaitIdle().IsOk());
    W10_CHECK(app.StepFixedTicks(1u).IsOk());
    W10_CHECK(host.receiptCount == 3u && host.receipts[2].status == pc::ReceiptStatus::Published);
    const pc::PresentationHandle ctrlH = host.receipts[2].resultHandle;

    // Advance 7 frames (1 activate + 6 steps = 0.1s -> x = 20).
    for (uint32_t f = 0u; f < 7u; ++f) {
        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    }
    PresentationSpriteSnapshot s4{};
    W10_CHECK(app.InspectPresentationSprite(1u, 40u, 100u, s4));
    const float xBeforeRateAndReverse = s4.worldTransform.m02;
    W10_CHECK(xBeforeRateAndReverse > 15.0f && xBeforeRateAndReverse < 30.0f);

    // Pause, verify frozen, then Resume + SetPlaybackRate(2.0) + Reverse via extended flags==1.
    {
        auto& p = host.Push(ScriptUnifiedOpCode::PresTweenControl);
        p.keyA = ctrlH.slot;
        p.u32A = ctrlH.playGeneration;
        p.u32B = 0u; // Pause
    }
    W10_CHECK(dev.WaitIdle().IsOk());
    W10_CHECK(app.StepFixedTicks(1u).IsOk());
    for (uint32_t f = 0u; f < 3u; ++f) {
        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    }
    W10_CHECK(app.InspectPresentationSprite(1u, 40u, 100u, s4));
    W10_CHECK(fabsf(s4.worldTransform.m02 - xBeforeRateAndReverse) < 0.001f);

    // Resume + SetPlaybackRate(2.0) + Reverse + invalid flags==2 fail-closed check.
    {
        auto& res = host.Push(ScriptUnifiedOpCode::PresTweenControl);
        res.keyA = ctrlH.slot;
        res.u32A = ctrlH.playGeneration;
        res.flags = kTweenCtrlFlagExtended;
        res.u32B = 0u; // Resume

        auto& rate = host.Push(ScriptUnifiedOpCode::PresTweenControl);
        rate.keyA = ctrlH.slot;
        rate.u32A = ctrlH.playGeneration;
        rate.flags = kTweenCtrlFlagExtended;
        rate.u32B = 1u; // SetPlaybackRate
        rate.f3 = 2.0f;

        auto& rev = host.Push(ScriptUnifiedOpCode::PresTweenControl);
        rev.keyA = ctrlH.slot;
        rev.u32A = ctrlH.playGeneration;
        rev.flags = kTweenCtrlFlagExtended;
        rev.u32B = 2u; // Reverse

        auto& badCtrl = host.Push(ScriptUnifiedOpCode::PresTweenControl);
        badCtrl.keyA = ctrlH.slot;
        badCtrl.u32A = ctrlH.playGeneration;
        badCtrl.flags = 2u; // Invalid flags -> fail closed
        badCtrl.u32B = 0u;
    }
    host.receiptCount = 0u;
    W10_CHECK(dev.WaitIdle().IsOk());
    W10_CHECK(app.StepFixedTicks(1u).IsOk());
    // Advance 2 frames in reverse at 2x speed (2 * 1/60 * 2.0 = 0.0667s < 0.1s, keeping tween alive!).
    for (uint32_t f = 0u; f < 2u; ++f) {
        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    }
    W10_CHECK(app.InspectPresentationSprite(1u, 40u, 100u, s4));
    W10_CHECK(s4.worldTransform.m02 < xBeforeRateAndReverse - 5.0f);
    // Verify receipts from Resume, SetPlaybackRate, Reverse (Published) and badCtrl (Failed / InvalidArgument).
    W10_CHECK(host.receiptCount == 4u);
    W10_CHECK(host.receipts[0].status == pc::ReceiptStatus::Published);
    W10_CHECK(host.receipts[1].status == pc::ReceiptStatus::Published);
    W10_CHECK(host.receipts[2].status == pc::ReceiptStatus::Published);
    W10_CHECK(host.receipts[3].status == pc::ReceiptStatus::Failed &&
              host.receipts[3].errorCode == pc::ContractError::InvalidArgument);

    // Restart via extended control -> playGeneration increments; stale old playGen fails with StaleLease.
    {
        auto& rst = host.Push(ScriptUnifiedOpCode::PresTweenControl);
        rst.keyA = ctrlH.slot;
        rst.u32A = ctrlH.playGeneration;
        rst.flags = kTweenCtrlFlagExtended;
        rst.u32B = 3u; // Restart

        auto& stale = host.Push(ScriptUnifiedOpCode::PresTweenControl);
        stale.keyA = ctrlH.slot;
        stale.u32A = ctrlH.playGeneration; // Now stale!
        stale.u32B = 0u;
    }
    host.receiptCount = 0u;
    W10_CHECK(dev.WaitIdle().IsOk());
    W10_CHECK(app.StepFixedTicks(1u).IsOk());
    host.receiptCount = 0u;
    W10_CHECK(dev.WaitIdle().IsOk());
    W10_CHECK(app.StepFixedTicks(1u).IsOk());
    W10_CHECK(host.receiptCount == 2u);
    W10_CHECK(host.receipts[0].status == pc::ReceiptStatus::Published &&
              host.receipts[0].resultHandle.playGeneration == ctrlH.playGeneration + 1u);
    W10_CHECK(host.receipts[1].status == pc::ReceiptStatus::Failed &&
              host.receipts[1].errorCode == pc::ContractError::StaleLease);

    // ---- 3. Composed TweenSequencePlan & TweenGroup via Runtime2D presentation bridge ----
    const auto k1X = ResolveRuntimePresentationPropertyKey(app, 1u, 10u, 601u, 1u);
    const auto k1Y = ResolveRuntimePresentationPropertyKey(app, 1u, 10u, 601u, 2u);
    const auto k2X = ResolveRuntimePresentationPropertyKey(app, 1u, 20u, 602u, 1u);
    W10_CHECK(k1X.IsOk() && k1Y.IsOk() && k2X.IsOk());

    // Unsealed plan MUST fail closed (atomic rollback).
    {
        tween::TweenSequencePlan unsealed(alloc, tween::TimeDomain::WorldVisual);
        W10_CHECK(unsealed.Append(tween::TweenSegmentSpec::FromTo(
                                      k1X.Value(), tween::PropertyValue::Scalar(10.0f),
                                      tween::PropertyValue::Scalar(50.0f), tween::MillisecondsToNs(100)))
                      .IsOk());
        tween::SubmitOptions opts{};
        opts.conflictPolicy = tween::ConflictPolicy::Replace;
        W10_CHECK(SubmitRuntimeTweenSequence(app, unsealed, opts).IsErr());
    }

    // Build nested TweenGroup (parallel X on e1 & e2) + composed TweenSequencePlan with CubicBezier + PingPong!
    tween::TweenGroup childGroup(alloc, tween::TimeDomain::WorldVisual);
    W10_CHECK(childGroup.Join(tween::TweenSegmentSpec::FromToCubicBezier(
                                  k1X.Value(), tween::PropertyValue::Scalar(100.0f),
                                  tween::PropertyValue::Scalar(180.0f), tween::MillisecondsToNs(100),
                                  tween::CubicBezierEaseParams::EaseOut()))
                  .IsOk());
    W10_CHECK(childGroup.Join(tween::TweenSegmentSpec::FromTo(
                                  k2X.Value(), tween::PropertyValue::Scalar(50.0f),
                                  tween::PropertyValue::Scalar(130.0f), tween::MillisecondsToNs(100),
                                  tween::EaseType::Linear))
                  .IsOk());

    tween::TweenSequencePlan composed(alloc, tween::TimeDomain::WorldVisual, tween::RepeatConfig::PingPong(2u));
    W10_CHECK(composed.Append(childGroup).IsOk());
    W10_CHECK(composed.Join(tween::TweenSegmentSpec::FromTo(
                                k1Y.Value(), tween::PropertyValue::Scalar(80.0f),
                                tween::PropertyValue::Scalar(140.0f), tween::MillisecondsToNs(100),
                                tween::EaseType::Linear))
                  .IsOk());
    W10_CHECK(composed.AppendInterval(tween::MillisecondsToNs(50)).IsOk());
    W10_CHECK(composed.Seal().IsOk());

    tween::SubmitOptions compOpts{};
    compOpts.conflictPolicy = tween::ConflictPolicy::Replace;
    const Result<tween::TweenHandle> seqHandle = SubmitRuntimeTweenSequence(app, composed, compOpts);
    W10_CHECK(seqHandle.IsOk() && seqHandle.Value().IsValid());

    // Cross-component aliasing check MUST fail closed with zero mutation!
    const auto aliasedKey = ResolveRuntimePresentationPropertyKey(app, 1u, 10u, 999u, 1u);
    W10_CHECK(aliasedKey.IsOk());
    {
        tween::TweenGroup aliasGroup(alloc, tween::TimeDomain::WorldVisual);
        W10_CHECK(aliasGroup.Join(tween::TweenSegmentSpec::FromTo(
                                      aliasedKey.Value(), tween::PropertyValue::Scalar(0.0f),
                                      tween::PropertyValue::Scalar(10.0f), tween::MillisecondsToNs(100)))
                      .IsOk());
        W10_CHECK(aliasGroup.Seal().IsOk());
        const auto aliasRes = SubmitRuntimeTweenGroup(app, aliasGroup, compOpts);
        W10_CHECK(aliasRes.IsErr() && aliasRes.Code() == ErrorCode::InvalidArgument);
    }

    // Verify Inspect + SetPlaybackRate + zero-dt RenderFrame redraw invariance.
    const auto info0 = InspectRuntimeTween(app, seqHandle.Value());
    W10_CHECK(info0.IsOk() && info0.Value().loopMode == tween::LoopMode::Rewind && info0.Value().repeatCount == 2u);
    W10_CHECK(SetRuntimeTweenPlaybackRate(app, seqHandle.Value(), -1.0).IsErr()); // Negative rate fails closed
    W10_CHECK(SetRuntimeTweenPlaybackRate(app, seqHandle.Value(), 1.5).IsOk());

    // Advance 6 frames -> composed group moves both e1 (X & Y) and e2 (X) in lockstep.
    for (uint32_t f = 0u; f < 6u; ++f) {
        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    }
    W10_CHECK(app.InspectPresentationSprite(1u, 10u, 100u, s1));
    W10_CHECK(app.InspectPresentationSprite(1u, 20u, 100u, s2));
    W10_CHECK(s1.worldTransform.m02 > 110.0f && s1.worldTransform.m12 > 90.0f);
    W10_CHECK(s2.worldTransform.m02 > 60.0f);

    // Zero-step redraw invariance: RenderFrame() must NOT advance tweens!
    const auto telBeforeRedraw = QueryRuntimePresentationTelemetry(app);
    const PresentationSpriteSnapshot s1BeforeRedraw = s1;
    W10_CHECK(dev.WaitIdle().IsOk());
    W10_CHECK(app.RenderFrame().IsOk());
    W10_CHECK(QueryRuntimePresentationTelemetry(app).tweenStepsExecuted == telBeforeRedraw.tweenStepsExecuted);
    W10_CHECK(app.InspectPresentationSprite(1u, 10u, 100u, s1));
    W10_CHECK(s1.commitVersion == s1BeforeRedraw.commitVersion &&
              s1.worldTransform.m02 == s1BeforeRedraw.worldTransform.m02);

    // Submit a standalone sealed TweenGroup via SubmitRuntimeTweenGroup.
    const auto k3X = ResolveRuntimePresentationPropertyKey(app, 1u, 30u, 603u, 1u);
    const auto k3Y = ResolveRuntimePresentationPropertyKey(app, 1u, 30u, 603u, 2u);
    W10_CHECK(k3X.IsOk() && k3Y.IsOk());
    tween::TweenGroup standaloneGroup(alloc, tween::TimeDomain::UiUnscaled);
    W10_CHECK(standaloneGroup.Join(tween::TweenSegmentSpec::FromTo(
                                       k3X.Value(), tween::PropertyValue::Scalar(200.0f),
                                       tween::PropertyValue::Scalar(260.0f), tween::MillisecondsToNs(100)))
                  .IsOk());
    W10_CHECK(standaloneGroup.Join(tween::TweenSegmentSpec::FromTo(
                                       k3Y.Value(), tween::PropertyValue::Scalar(160.0f),
                                       tween::PropertyValue::Scalar(220.0f), tween::MillisecondsToNs(100)))
                  .IsOk());
    W10_CHECK(standaloneGroup.Seal().IsOk());
    const auto grpHandle = SubmitRuntimeTweenGroup(app, standaloneGroup, compOpts);
    W10_CHECK(grpHandle.IsOk() && grpHandle.Value().IsValid());
    W10_CHECK(ReverseRuntimeTween(app, grpHandle.Value()).IsOk());
    W10_CHECK(StopRuntimeTween(app, grpHandle.Value()).IsOk());

    // Clean world-change retirement: Restart() retires ALL tweens and rejects stale handles with CrossContext!
    W10_CHECK(dev.WaitIdle().IsOk());
    W10_CHECK(app.Restart().IsOk());
    W10_CHECK(QueryRuntimePresentationTelemetry(app).activeTweenRoots == 0u);
    const auto staleInspect = InspectRuntimeTween(app, seqHandle.Value());
    W10_CHECK(staleInspect.IsErr() && staleInspect.Code() == ErrorCode::CrossContext);
    const auto staleReverse = ReverseRuntimeTween(app, seqHandle.Value());
    W10_CHECK(staleReverse.IsErr() && staleReverse.Code() == ErrorCode::CrossContext);
    const auto staleRate = SetRuntimeTweenPlaybackRate(app, seqHandle.Value(), 1.0);
    W10_CHECK(staleRate.IsErr() && staleRate.Code() == ErrorCode::CrossContext);

    W10_CHECK(dev.WaitIdle().IsOk());
    app.Shutdown();
    W10_CHECK(dev.WaitIdle().IsOk());
    devRes.Value().Reset();
}

void TestRuntimePainterProceduralOverlaysAndGraphics2D(AllocatorContext alloc) noexcept {
    const float nanF = std::numeric_limits<float>::quiet_NaN();

    // ---- 1. Live Runtime2DApp unified Graphics2D procedural overlays ----
    {
        rhi::DeviceDesc desc{};
        desc.backend = rhi::BackendType::Null;
        desc.uploadRingBytes = 4u * 1024u * 1024u;
        auto dev1Res = rhi::NullDevice::Create(alloc, desc);
        auto dev2Res = rhi::NullDevice::Create(alloc, desc);
        W10_CHECK(dev1Res.IsOk() && dev2Res.IsOk());
        if (dev1Res.IsErr() || dev2Res.IsErr()) return;
        auto& dev1 = *dev1Res.Value();
        auto& dev2 = *dev2Res.Value();

        W10ScriptHost host{};
        Runtime2DApp app;
        W10_CHECK(InitApp(alloc, dev1, host, app));

        // Fail-closed validation at enqueue time (zero partial state queued!).
        W10_CHECK(EnqueueRuntimeRoundedRectAA(app, true, Rect2(Vec2(0.0f, 0.0f), Vec2(-10.0f, 20.0f)), 4.0f,
                                              0xFFFFFFFFu)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeRoundedRectAA(app, true, Rect2(Vec2(nanF, 0.0f), Vec2(20.0f, 20.0f)), 4.0f,
                                              0xFFFFFFFFu)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeAnnularSector(app, false, Vec2(100.0f, 100.0f), 40.0f, 20.0f, 0.0f, 1.0f,
                                              0xFF0000FFu)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeRadialCooldown(app, true, Vec2(50.0f, 50.0f), -1.0f, 20.0f, 0.5f, 0xFFFFFFFFu).IsErr());
        W10_CHECK(EnqueueRuntimeRadialCooldown(app, true, Vec2(50.0f, 50.0f), 0.0f, 20.0f, nanF, 0xFFFFFFFFu).IsErr());
        W10_CHECK(EnqueueRuntimeCubicBezier(app, false, Vec2(0.0f, 0.0f), Vec2(10.0f, 10.0f), Vec2(20.0f, 10.0f),
                                            Vec2(30.0f, 0.0f), 0.0f, 0xFFFFFFFFu)
                      .IsErr());
        const Vec2 singlePt[1] = {Vec2(0.0f, 0.0f)};
        W10_CHECK(EnqueueRuntimeDashedPolyline(app, false, Span<const Vec2>(singlePt, 1u), false, 8.0f, 4.0f, 0.0f,
                                               2.0f, 0xFFFFFFFFu)
                      .IsErr());
        NineSliceDesc badNs{};
        badNs.targetRect = Rect2(Vec2(0.0f, 0.0f), Vec2(-20.0f, 20.0f));
        W10_CHECK(EnqueueRuntimeNineSlice(app, true, badNs, 0u).IsErr());
        NineSliceDesc unregisteredTexNs{};
        unregisteredTexNs.targetRect = Rect2(Vec2(10.0f, 10.0f), Vec2(64.0f, 48.0f));
        W10_CHECK(EnqueueRuntimeNineSlice(app, true, unregisteredTexNs, UINT64_C(0xDEADBEEF)).IsErr());
        W10_CHECK(RuntimeProceduralOverlayCount(app) == 0u);

        // Enqueue full set of Wave 9 procedural shapes on World & Screen canvases:
        // 1. World-space AoE annular sector telegraph
        W10_CHECK(EnqueueRuntimeAnnularSector(app, false, Vec2(320.0f, 192.0f), 24.0f, 96.0f, -kHalfPiF, kHalfPiF,
                                              PackRGBA8(255u, 64u, 32u, 180u), 16u)
                      .IsOk());
        // 2. World-space cubic Bezier telegraph/trajectory arc
        W10_CHECK(EnqueueRuntimeCubicBezier(app, false, Vec2(40.0f, 300.0f), Vec2(160.0f, 80.0f), Vec2(360.0f, 80.0f),
                                            Vec2(520.0f, 260.0f), 4.0f, PackRGBA8(64u, 220u, 255u, 255u), 24u)
                      .IsOk());
        // 3. World-space closed dashed patrol polyline
        const Vec2 patrolPts[4] = {
            Vec2(100.0f, 100.0f), Vec2(240.0f, 100.0f), Vec2(240.0f, 220.0f), Vec2(100.0f, 220.0f)};
        W10_CHECK(EnqueueRuntimeDashedPolyline(app, false, Span<const Vec2>(patrolPts, 4u), true, 12.0f, 6.0f, 3.0f,
                                               3.0f, PackRGBA8(255u, 220u, 80u, 255u))
                      .IsOk());
        // 4. Screen-space HUD radial cooldown indicator (75% clockwise from 12 o'clock)
        W10_CHECK(EnqueueRuntimeRadialCooldown(app, true, Vec2(64.0f, 64.0f), 14.0f, 28.0f, 0.75f,
                                               PackRGBA8(20u, 20u, 30u, 200u), -kHalfPiF, true, 24u)
                      .IsOk());
        // 5. Screen-space AA filled rounded card + AA stroked rounded border
        W10_CHECK(EnqueueRuntimeRoundedRectAA(app, true, Rect2(Vec2(120.0f, 24.0f), Vec2(180.0f, 64.0f)), 10.0f,
                                              PackRGBA8(24u, 36u, 52u, 235u), 1.0f)
                      .IsOk());
        W10_CHECK(EnqueueRuntimeStrokeRoundedRectAA(app, true, Rect2(Vec2(120.0f, 24.0f), Vec2(180.0f, 64.0f)), 10.0f,
                                                    2.0f, PackRGBA8(110u, 200u, 255u, 255u), 1.0f)
                      .IsOk());
        // 6. Screen-space textured 9-slice panel (using registered project texture kPanelTexGuid)
        NineSliceDesc panel{};
        panel.targetRect = Rect2(Vec2(340.0f, 20.0f), Vec2(220.0f, 120.0f));
        panel.margins = NineSliceMargins{12.0f, 12.0f, 12.0f, 12.0f};
        panel.sourceSize = Vec2(16.0f, 16.0f);
        panel.colorRGBA = PackRGBA8(255u, 255u, 255u, 240u);
        W10_CHECK(EnqueueRuntimeNineSlice(app, true, panel, kPanelTexGuid, false).IsOk());
        W10_CHECK(RuntimeProceduralOverlayCount(app) == 7u);

        // Render frame 1 & inspect stats.
        W10_CHECK(dev1.WaitIdle().IsOk());
        W10_CHECK(app.RenderFrame().IsOk());
        W10_CHECK(app.LastFrameResult().code == RuntimeFrameResultCode::Presented);
        const RenderFrameStats rf1 = app.Snapshot().lastRenderStats;
        const PainterStats ps1 = QueryRuntimeProceduralOverlayStats(app);
        W10_CHECK(rf1.meshDraws > 0u && rf1.drawCalls > 0u && rf1.batchCount > 0u);
        W10_CHECK(ps1.commandCount == 7u);
        W10_CHECK(ps1.actualAAMode == AAMode2D::Fringe1Px);
        W10_CHECK(ps1.totalVertices >= 16u + 8u);
        W10_CHECK(ps1.totalIndices >= 54u + 30u);
        W10_CHECK(ps1.totalPayloadBytes > 0u);

        // Zero-step redraw invariance: second RenderFrame() with 0 dt emits exact identical render & painter stats!
        W10_CHECK(dev1.WaitIdle().IsOk());
        W10_CHECK(app.RenderFrame().IsOk());
        const RenderFrameStats rf2 = app.Snapshot().lastRenderStats;
        const PainterStats ps2 = QueryRuntimeProceduralOverlayStats(app);
        W10_CHECK(rf2.batchCount == rf1.batchCount && rf2.drawCalls == rf1.drawCalls &&
                  rf2.meshDraws == rf1.meshDraws && rf2.orderHash == rf1.orderHash);
        W10_CHECK(ps2.commandCount == ps1.commandCount && ps2.totalVertices == ps1.totalVertices &&
                  ps2.totalIndices == ps1.totalIndices && ps2.totalPayloadBytes == ps1.totalPayloadBytes);

        // Device-loss & RebindDevice recovery preserves procedural overlays cleanly with new device generation!
        app.OnDeviceLost();
        W10_CHECK(app.RebindDevice(&dev2).IsOk());
        W10_CHECK(dev2.WaitIdle().IsOk());
        W10_CHECK(app.RenderFrame().IsOk());
        const PainterStats psRebound = QueryRuntimeProceduralOverlayStats(app);
        W10_CHECK(psRebound.commandCount == ps1.commandCount && psRebound.totalVertices == ps1.totalVertices &&
                  psRebound.totalIndices == ps1.totalIndices);

        // World-change retirement clears procedural overlays cleanly!
        W10_CHECK(dev2.WaitIdle().IsOk());
        W10_CHECK(app.Restart().IsOk());
        W10_CHECK(RuntimeProceduralOverlayCount(app) == 0u);
        W10_CHECK(dev2.WaitIdle().IsOk());
        W10_CHECK(app.RenderFrame().IsOk());
        W10_CHECK(QueryRuntimeProceduralOverlayStats(app).commandCount == 0u);

        W10_CHECK(dev2.WaitIdle().IsOk());
        app.Shutdown();
        W10_CHECK(dev1.WaitIdle().IsOk());
        W10_CHECK(dev2.WaitIdle().IsOk());
        dev1Res.Value().Reset();
        dev2Res.Value().Reset();
    }

    // ---- 2. Direct Painter2D -> Graphics2D submission + mesh winding & atomic rollback ----
    {
        Graphics2D gfx;
        W10_CHECK(gfx.Initialize(alloc, 64u, 512u, 1024u).IsOk());
        gfx.BeginFrame();
        gfx.SetActiveCanvas(1u, kWorldCanvasDefaultOrder, 0u, 1u);

        Painter2D painter;
        W10_CHECK(painter.Initialize(alloc).IsOk());

        FillStyle2D fill{};
        fill.colorRGBA = PackRGBA8(180u, 220u, 255u, 255u);
        StrokeStyle2D stroke{};
        stroke.strip.widthStart = 3.0f;
        stroke.strip.widthEnd = 3.0f;
        stroke.strip.colorStartRGBA = PackRGBA8(255u, 200u, 60u, 255u);
        stroke.strip.colorEndRGBA = PackRGBA8(255u, 200u, 60u, 255u);

        // Progress == 0.0 is valid no-op; progress == 0.5 emits half-sweep.
        W10_CHECK(painter.FillRadialCooldown(Vec2(100.0f, 100.0f), 10.0f, 30.0f, 0.0f, fill).IsOk());
        W10_CHECK(painter.RecordedCommandCount() == 0u);
        W10_CHECK(painter.FillRadialCooldown(Vec2(100.0f, 100.0f), 10.0f, 30.0f, 0.5f, fill, -kHalfPiF, true, 12u)
                      .IsOk());
        W10_CHECK(painter.FillRoundedRectAA(Rect2(Vec2(10.0f, 10.0f), Vec2(80.0f, 40.0f)), 6.0f, fill).IsOk());
        W10_CHECK(painter.StrokeCubicBezier(Vec2(0.0f, 0.0f), Vec2(20.0f, 40.0f), Vec2(60.0f, 40.0f),
                                            Vec2(80.0f, 0.0f), stroke, 12u)
                      .IsOk());
        NineSliceDesc ns{};
        ns.targetRect = Rect2(Vec2(200.0f, 20.0f), Vec2(100.0f, 60.0f));
        ns.margins = NineSliceMargins{8.0f, 8.0f, 8.0f, 8.0f};
        ns.sourceSize = Vec2(32.0f, 32.0f);
        W10_CHECK(painter.DrawNineSlice(ns).IsOk());

        GeometrySubmitMeta meta{};
        meta.texture = rhi::TextureHandle{1u};
        meta.sampler = rhi::SamplerHandle{1u};
        meta.pipeline = rhi::RenderPipelineHandle{1u};
        const Result<PainterStats> st = SubmitPainter2DToGraphics2D(painter, gfx, meta);
        W10_CHECK(st.IsOk());
        W10_CHECK(st.Value().commandCount == 4u);
        W10_CHECK(gfx.Items().Size() > 0u);
        W10_CHECK(gfx.MeshVertices().Size() == st.Value().totalVertices);
        W10_CHECK(gfx.MeshIndices16().Size() == st.Value().totalIndices);

        // Verify every vertex in Graphics2D is finite and every triangle index is in-bounds with positive area.
        const Span<const Vertex2D> verts = gfx.MeshVertices();
        const Span<const uint16_t> idx16 = gfx.MeshIndices16();
        for (size_t i = 0u; i < verts.Size(); ++i) {
            W10_CHECK(IsFiniteVertex2D(verts[i]));
        }
        for (size_t m = 0u; m < gfx.MeshPayloads().Size(); ++m) {
            const RecordedMeshPayload& mp = gfx.MeshPayloads()[m];
            W10_CHECK(mp.indexCount > 0u && (mp.indexCount % 3u) == 0u);
            for (uint32_t t = 0u; t < mp.indexCount; t += 3u) {
                const uint16_t i0 = idx16[mp.firstIndex + t + 0u];
                const uint16_t i1 = idx16[mp.firstIndex + t + 1u];
                const uint16_t i2 = idx16[mp.firstIndex + t + 2u];
                W10_CHECK(i0 < mp.vertexCount && i1 < mp.vertexCount && i2 < mp.vertexCount);
                const Vertex2D& a = verts[mp.firstVertex + i0];
                const Vertex2D& b = verts[mp.firstVertex + i1];
                const Vertex2D& c = verts[mp.firstVertex + i2];
                const double area2 = (static_cast<double>(b.x) - a.x) * (static_cast<double>(c.y) - a.y) -
                                     (static_cast<double>(b.y) - a.y) * (static_cast<double>(c.x) - a.x);
                W10_CHECK(area2 > 1e-6);
            }
        }

        // Atomic rollback test: enforce tight Graphics2DFrameLimits so SubmitPainter2DToGraphics2D fails cleanly.
        const size_t itemsBefore = gfx.Items().Size();
        const size_t vertsBefore = gfx.MeshVertices().Size();
        Graphics2DFrameLimits tight{};
        tight.maxVertices = vertsBefore + 4u; // 9-slice requires 16 vertices -> must fail atomically!
        gfx.SetFrameLimits(tight);
        W10_CHECK(painter.DrawNineSlice(ns).IsOk());
        GeometryRejectInfo reject{};
        const Result<PainterStats> overflowRes = SubmitPainter2DToGraphics2D(painter, gfx, meta, {}, &reject);
        W10_CHECK(overflowRes.IsErr() && overflowRes.Code() == ErrorCode::OutOfCapacity);
        W10_CHECK(gfx.Items().Size() == itemsBefore && gfx.MeshVertices().Size() == vertsBefore);
        painter.Cancel();
    }
}

// ---- CORE-39 Helpers: Deterministic CPU triangle coverage rasterizer (zero-STL) ----

[[nodiscard]] bool IsTopLeftEdge(const Vertex2D& p0, const Vertex2D& p1) noexcept {
    const double dy = static_cast<double>(p1.y) - static_cast<double>(p0.y);
    const double dx = static_cast<double>(p1.x) - static_cast<double>(p0.x);
    return (dy < 0.0) || (dy == 0.0 && dx > 0.0);
}

[[nodiscard]] bool SampleTriangleHit(const Vertex2D& a, const Vertex2D& b, const Vertex2D& c, double px, double py,
                                     double* outU = nullptr, double* outV = nullptr) noexcept {
    const double area2 = (static_cast<double>(b.x) - a.x) * (static_cast<double>(c.y) - a.y) -
                         (static_cast<double>(b.y) - a.y) * (static_cast<double>(c.x) - a.x);
    if (!(area2 > 1e-9)) {
        return false;
    }
    const double w0 = (static_cast<double>(b.x) - px) * (static_cast<double>(c.y) - py) -
                      (static_cast<double>(b.y) - py) * (static_cast<double>(c.x) - px);
    const double w1 = (static_cast<double>(c.x) - px) * (static_cast<double>(a.y) - py) -
                      (static_cast<double>(c.y) - py) * (static_cast<double>(a.x) - px);
    const double w2 = (static_cast<double>(a.x) - px) * (static_cast<double>(b.y) - py) -
                      (static_cast<double>(a.y) - py) * (static_cast<double>(b.x) - px);
    // Exact GPU top-left fill rule: every shared edge/diagonal belongs to exactly one triangle.
    const bool ok0 = IsTopLeftEdge(b, c) ? (w0 >= 0.0) : (w0 > 0.0);
    const bool ok1 = IsTopLeftEdge(c, a) ? (w1 >= 0.0) : (w1 > 0.0);
    const bool ok2 = IsTopLeftEdge(a, b) ? (w2 >= 0.0) : (w2 > 0.0);
    const bool inside = ok0 && ok1 && ok2;
    if (inside && outU != nullptr && outV != nullptr) {
        const double l0 = w0 / area2;
        const double l1 = w1 / area2;
        const double l2 = w2 / area2;
        *outU = l0 * a.u + l1 * b.u + l2 * c.u;
        *outV = l0 * a.v + l1 * b.v + l2 * c.v;
    }
    return inside;
}

[[nodiscard]] uint32_t CountSinkPixelHits(const MemoryGeometrySink& sink, double px, double py,
                                          double* outLastU = nullptr, double* outLastV = nullptr) noexcept {
    uint32_t hits = 0u;
    const Span<const RecordedGeometrySegment> segs = sink.Segments();
    const Span<const Vertex2D> verts = sink.Vertices();
    const Span<const uint16_t> idx16 = sink.Indices16();
    const Span<const uint32_t> idx32 = sink.Indices32();
    for (size_t s = 0u; s < segs.Size(); ++s) {
        const RecordedGeometrySegment& seg = segs[s];
        for (uint32_t t = 0u; t + 2u < seg.indexCount; t += 3u) {
            const uint32_t i0 = seg.indexFormat == rhi::IndexFormat::Uint16 ? idx16[seg.firstIndex + t + 0u]
                                                                            : idx32[seg.firstIndex + t + 0u];
            const uint32_t i1 = seg.indexFormat == rhi::IndexFormat::Uint16 ? idx16[seg.firstIndex + t + 1u]
                                                                            : idx32[seg.firstIndex + t + 1u];
            const uint32_t i2 = seg.indexFormat == rhi::IndexFormat::Uint16 ? idx16[seg.firstIndex + t + 2u]
                                                                            : idx32[seg.firstIndex + t + 2u];
            if (SampleTriangleHit(verts[seg.firstVertex + i0], verts[seg.firstVertex + i1],
                                  verts[seg.firstVertex + i2], px, py, outLastU, outLastV)) {
                ++hits;
            }
        }
    }
    return hits;
}

[[nodiscard]] uint32_t CountGraphics2DClippedPixelHits(const Graphics2D& gfx, double px, double py) noexcept {
    uint32_t hits = 0u;
    const Span<const DrawItem2D> items = gfx.Items();
    const Span<const RecordedMeshPayload> payloads = gfx.MeshPayloads();
    const Span<const Vertex2D> verts = gfx.MeshVertices();
    const Span<const uint16_t> idx16 = gfx.MeshIndices16();
    const Span<const uint32_t> idx32 = gfx.MeshIndices32();
    for (size_t i = 0u; i < items.Size(); ++i) {
        const DrawItem2D& item = items[i];
        if (item.batchKey.vertexLayout != Draw2DKind::IndexedMesh20B) {
            continue;
        }
        if (item.batchKey.clipStateId != 0u) {
            const ClipState2D* clip = gfx.TryGetClipState(item.batchKey.clipStateId);
            if (clip == nullptr || clip->empty) {
                continue;
            }
            const double cx0 = static_cast<double>(clip->rect.x);
            const double cy0 = static_cast<double>(clip->rect.y);
            const double cx1 = cx0 + static_cast<double>(clip->rect.width);
            const double cy1 = cy0 + static_cast<double>(clip->rect.height);
            if (px < cx0 || px >= cx1 || py < cy0 || py >= cy1) {
                continue;
            }
        }
        const RecordedMeshPayload& mp = payloads[item.payloadIndex];
        for (uint32_t t = 0u; t + 2u < mp.indexCount; t += 3u) {
            const uint32_t i0 = mp.indexFormat == rhi::IndexFormat::Uint16 ? idx16[mp.firstIndex + t + 0u]
                                                                           : idx32[mp.firstIndex + t + 0u];
            const uint32_t i1 = mp.indexFormat == rhi::IndexFormat::Uint16 ? idx16[mp.firstIndex + t + 1u]
                                                                           : idx32[mp.firstIndex + t + 1u];
            const uint32_t i2 = mp.indexFormat == rhi::IndexFormat::Uint16 ? idx16[mp.firstIndex + t + 2u]
                                                                           : idx32[mp.firstIndex + t + 2u];
            if (SampleTriangleHit(verts[mp.firstVertex + i0], verts[mp.firstVertex + i1], verts[mp.firstVertex + i2],
                                  px, py)) {
                ++hits;
            }
        }
    }
    return hits;
}

// ---- CORE-39 Test A: Arc/Annular/Cooldown, Quad/Cubic Bezier, Dashed Polyline, 9-Slice & Clipped Raster Coverage ----
void TestCore39GeometryCoverageAndClipping(AllocatorContext alloc) noexcept {
    Painter2D painter;
    W10_CHECK(painter.Initialize(alloc).IsOk());
    MemoryGeometrySink sink;
    W10_CHECK(sink.Initialize(alloc).IsOk());

    FillStyle2D fill{};
    fill.colorRGBA = PackRGBA8(220u, 180u, 90u, 255u);
    StrokeStyle2D stroke{};
    stroke.strip.widthStart = 6.0f;
    stroke.strip.widthEnd = 6.0f;
    stroke.strip.colorStartRGBA = PackRGBA8(80u, 210u, 255u, 255u);
    stroke.strip.colorEndRGBA = PackRGBA8(80u, 210u, 255u, 255u);

    // 1. Stroked Arc + Annular Sector + Radial Cooldown rasterized pixel coverage.
    {
        sink.ResetFrame();
        W10_CHECK(painter.DrawArc(Vec2(60.0f, 60.0f), 40.0f, 0.0f, kHalfPiF, stroke).IsOk());
        const Result<PainterStats> stArc = painter.Submit(sink, GeometrySubmitMeta{});
        W10_CHECK(stArc.IsOk() && stArc.Value().totalVertices > 0u && stArc.Value().totalIndices > 0u);
        // Point at 45 deg on radius 40: (60 + 28.284, 60 + 28.284) must be covered; center & opposite quadrant must not.
        W10_CHECK(CountSinkPixelHits(sink, 88.284, 88.284) >= 1u);
        W10_CHECK(CountSinkPixelHits(sink, 60.5, 60.5) == 0u);
        W10_CHECK(CountSinkPixelHits(sink, 31.7, 31.7) == 0u);

        sink.ResetFrame();
        W10_CHECK(painter.FillAnnularSector(Vec2(80.0f, 80.0f), 20.0f, 40.0f, 0.0f, kHalfPiF, fill, 16u).IsOk());
        const Result<PainterStats> stRing = painter.Submit(sink, GeometrySubmitMeta{});
        W10_CHECK(stRing.IsOk() && stRing.Value().totalVertices == 34u && stRing.Value().totalIndices == 96u);
        // Mid-ring at 45 deg (r=30): covered exactly once; inner hole (r=0, r=12), outer (r=45), and -45 deg: 0 hits.
        W10_CHECK(CountSinkPixelHits(sink, 80.0 + 30.0 * 0.70710678, 80.0 + 30.0 * 0.70710678) == 1u);
        W10_CHECK(CountSinkPixelHits(sink, 80.5, 80.5) == 0u);
        W10_CHECK(CountSinkPixelHits(sink, 88.5, 88.5) == 0u);
        W10_CHECK(CountSinkPixelHits(sink, 125.5, 80.5) == 0u);
        W10_CHECK(CountSinkPixelHits(sink, 80.0 + 30.0 * 0.70710678, 80.0 - 30.0 * 0.70710678) == 0u);

        sink.ResetFrame();
        // 25% clockwise radial cooldown from 12 o'clock (-pi/2 -> 0, i.e., top-right quadrant only).
        W10_CHECK(painter.FillRadialCooldown(Vec2(80.0f, 80.0f), 12.0f, 32.0f, 0.25f, fill, -kHalfPiF, true, 16u)
                      .IsOk());
        const Result<PainterStats> stCd = painter.Submit(sink, GeometrySubmitMeta{});
        W10_CHECK(stCd.IsOk() && stCd.Value().totalVertices == 34u && stCd.Value().totalIndices == 96u);
        W10_CHECK(CountSinkPixelHits(sink, 80.0 + 22.0 * 0.70710678, 80.0 - 22.0 * 0.70710678) == 1u); // 1:30 o'clock
        W10_CHECK(CountSinkPixelHits(sink, 80.0 - 22.0 * 0.70710678, 80.0 - 22.0 * 0.70710678) == 0u); // 10:30 o'clock
        W10_CHECK(CountSinkPixelHits(sink, 80.5, 80.5) == 0u);                                          // hole
    }

    // 2. Quadratic & Cubic Bezier rasterized coverage along analytical curve points vs off-curve background.
    {
        sink.ResetFrame();
        W10_CHECK(painter.StrokeQuadraticBezier(Vec2(10.0f, 50.0f), Vec2(50.0f, 10.0f), Vec2(90.0f, 50.0f), stroke)
                      .IsOk());
        const Result<PainterStats> stQ = painter.Submit(sink, GeometrySubmitMeta{});
        W10_CHECK(stQ.IsOk() && stQ.Value().curveSplits > 0u && stQ.Value().totalIndices > 0u);
        // Quadratic B(0.5) = 0.25*(10,50) + 0.5*(50,10) + 0.25*(90,50) = (50, 30).
        W10_CHECK(CountSinkPixelHits(sink, 50.0, 30.0) >= 1u);
        W10_CHECK(CountSinkPixelHits(sink, 50.0, 10.0) == 0u); // control point is outside stroke
        W10_CHECK(CountSinkPixelHits(sink, 50.0, 50.0) == 0u); // chord midpoint is outside stroke

        sink.ResetFrame();
        W10_CHECK(painter.StrokeCubicBezier(Vec2(10.0f, 60.0f), Vec2(30.0f, 10.0f), Vec2(70.0f, 10.0f),
                                            Vec2(90.0f, 60.0f), stroke, 24u)
                      .IsOk());
        const Result<PainterStats> stC = painter.Submit(sink, GeometrySubmitMeta{});
        W10_CHECK(stC.IsOk() && stC.Value().totalVertices > 0u && stC.Value().totalIndices > 0u);
        // Cubic B(0.5) = 0.125*(10,60) + 0.375*(30,10) + 0.375*(70,10) + 0.125*(90,60) = (50, 22.5).
        W10_CHECK(CountSinkPixelHits(sink, 50.0, 22.5) >= 1u);
        W10_CHECK(CountSinkPixelHits(sink, 50.0, 60.0) == 0u);
        W10_CHECK(CountSinkPixelHits(sink, 50.0, 5.0) == 0u);
    }

    // 3. Dashed Polyline rasterized coverage: dash intervals hit, gap intervals empty, phase shift flips parity.
    {
        const Vec2 seg[2] = {Vec2(10.0f, 30.0f), Vec2(110.0f, 30.0f)};
        StrokeStyle2D dashStroke = stroke;
        dashStroke.strip.widthStart = 4.0f;
        dashStroke.strip.widthEnd = 4.0f;

        sink.ResetFrame();
        W10_CHECK(painter.StrokeDashedPolyline(Span<const Vec2>(seg, 2u), false, 10.0f, 10.0f, 0.0f, dashStroke)
                      .IsOk());
        const Result<PainterStats> stD0 = painter.Submit(sink, GeometrySubmitMeta{});
        W10_CHECK(stD0.IsOk() && stD0.Value().totalVertices == 20u && stD0.Value().totalIndices == 30u);
        for (int k = 0; k < 5; ++k) {
            const double dashCenterX = 15.0 + static_cast<double>(k) * 20.0;
            const double gapCenterX = 25.0 + static_cast<double>(k) * 20.0;
            W10_CHECK(CountSinkPixelHits(sink, dashCenterX, 30.0) == 1u);
            W10_CHECK(CountSinkPixelHits(sink, gapCenterX, 30.0) == 0u);
        }

        sink.ResetFrame();
        W10_CHECK(painter.StrokeDashedPolyline(Span<const Vec2>(seg, 2u), false, 10.0f, 10.0f, 10.0f, dashStroke)
                      .IsOk());
        const Result<PainterStats> stD1 = painter.Submit(sink, GeometrySubmitMeta{});
        W10_CHECK(stD1.IsOk() && stD1.Value().totalVertices == 20u && stD1.Value().totalIndices == 30u);
        for (int k = 0; k < 5; ++k) {
            const double gapCenterX = 15.0 + static_cast<double>(k) * 20.0;
            const double dashCenterX = 25.0 + static_cast<double>(k) * 20.0;
            W10_CHECK(CountSinkPixelHits(sink, gapCenterX, 30.0) == 0u);
            W10_CHECK(CountSinkPixelHits(sink, dashCenterX, 30.0) == 1u);
        }
    }

    // 4. 9-Slice exact single-hit pixel coverage (zero cracks, zero overlaps) + UV verification.
    {
        sink.ResetFrame();
        NineSliceDesc ns{};
        ns.targetRect = Rect2(Vec2(10.0f, 20.0f), Vec2(100.0f, 60.0f));
        ns.uvRect = Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f));
        ns.margins = NineSliceMargins{12.0f, 8.0f, 16.0f, 10.0f};
        ns.sourceSize = Vec2(64.0f, 64.0f);
        W10_CHECK(painter.DrawNineSlice(ns).IsOk());
        const Result<PainterStats> stNs = painter.Submit(sink, GeometrySubmitMeta{});
        W10_CHECK(stNs.IsOk() && stNs.Value().totalVertices == 16u && stNs.Value().totalIndices == 54u);

        uint32_t insideSingleHits = 0u;
        uint32_t insideCracksOrOverlaps = 0u;
        uint32_t outsideFalseHits = 0u;
        for (int y = 15; y < 85; ++y) {
            for (int x = 5; x < 115; ++x) {
                const double px = static_cast<double>(x) + 0.5;
                const double py = static_cast<double>(y) + 0.5;
                const bool expectIn = (x >= 10 && x < 110 && y >= 20 && y < 80);
                const uint32_t hits = CountSinkPixelHits(sink, px, py);
                if (expectIn) {
                    if (hits == 1u) {
                        ++insideSingleHits;
                    } else {
                        ++insideCracksOrOverlaps;
                    }
                } else if (hits != 0u) {
                    ++outsideFalseHits;
                }
            }
        }
        W10_CHECK(insideSingleHits == 6000u); // 100 * 60 pixels, every single pixel covered once!
        W10_CHECK(insideCracksOrOverlaps == 0u);
        W10_CHECK(outsideFalseHits == 0u);

        // Verify exact corner UV vs center UV mapping:
        // Top-left corner center (16, 24) -> local frac (6/12, 4/8) of margin (12/64, 8/64) -> UV = (6/64, 4/64).
        double u = 0.0;
        double v = 0.0;
        W10_CHECK(CountSinkPixelHits(sink, 16.0, 24.0, &u, &v) == 1u);
        W10_CHECK(fabs(u - (6.0 / 64.0)) < 1e-4 && fabs(v - (4.0 / 64.0)) < 1e-4);
        // Center slice center (10+12 + 72/2 = 58, 20+8 + 42/2 = 49) -> UV = (0.5*(12/64 + 48/64)=30/64, 0.5*(8/64 + 54/64)=31/64).
        W10_CHECK(CountSinkPixelHits(sink, 58.0, 49.0, &u, &v) == 1u);
        W10_CHECK(fabs(u - (30.0 / 64.0)) < 1e-4 && fabs(v - (31.0 / 64.0)) < 1e-4);
    }

    // 5. Clipped Geometry via Graphics2D::PushClipRect (nested intersection + empty clip culling + clipped rasterization).
    {
        Graphics2D gfx;
        W10_CHECK(gfx.Initialize(alloc, 64u, 512u, 1024u).IsOk());
        gfx.BeginFrame();
        gfx.SetActiveCanvas(1u, kWorldCanvasDefaultOrder, 0u, 1u);

        GeometrySubmitMeta meta{};
        meta.texture = rhi::TextureHandle{1u};
        meta.sampler = rhi::SamplerHandle{1u};
        meta.pipeline = rhi::RenderPipelineHandle{1u};

        // Nested clip: [20..100) x [20..80) intersected with [50..130) x [30..100) => [50..100) x [30..80) (50x50 = 2500 px).
        W10_CHECK(gfx.PushClipRect(rhi::Rect2D{20, 20, 80u, 60u}).IsOk());
        W10_CHECK(gfx.PushClipRect(rhi::Rect2D{50, 30, 80u, 70u}).IsOk());
        const ClipState2D curClip = gfx.CurrentClipState();
        W10_CHECK(!curClip.empty && curClip.rect.x == 50 && curClip.rect.y == 30 && curClip.rect.width == 50u &&
                  curClip.rect.height == 50u);

        NineSliceDesc ns{};
        ns.targetRect = Rect2(Vec2(10.0f, 20.0f), Vec2(100.0f, 60.0f));
        ns.margins = NineSliceMargins{10.0f, 10.0f, 10.0f, 10.0f};
        W10_CHECK(painter.DrawNineSlice(ns).IsOk());
        const Result<PainterStats> stClipped = SubmitPainter2DToGraphics2D(painter, gfx, meta);
        W10_CHECK(stClipped.IsOk() && gfx.Items().Size() == 1u);
        W10_CHECK(gfx.Items()[0].batchKey.clipStateId == gfx.CurrentClipStateId());

        uint32_t clippedCovered = 0u;
        uint32_t clippedLeak = 0u;
        for (int y = 15; y < 85; ++y) {
            for (int x = 5; x < 115; ++x) {
                const uint32_t hits =
                    CountGraphics2DClippedPixelHits(gfx, static_cast<double>(x) + 0.5, static_cast<double>(y) + 0.5);
                const bool inIntersection = (x >= 50 && x < 100 && y >= 30 && y < 80);
                if (inIntersection) {
                    if (hits == 1u) {
                        ++clippedCovered;
                    } else {
                        ++clippedLeak;
                    }
                } else if (hits != 0u) {
                    ++clippedLeak;
                }
            }
        }
        W10_CHECK(clippedCovered == 2500u);
        W10_CHECK(clippedLeak == 0u);

        // Disjoint nested clip => empty clip must cull Painter2D submission cleanly with 0 emitted items/vertices!
        W10_CHECK(gfx.PushClipRect(rhi::Rect2D{200, 200, 20u, 20u}).IsOk());
        W10_CHECK(gfx.CurrentClipState().empty);
        const size_t itemsBeforeEmpty = gfx.Items().Size();
        const size_t vertsBeforeEmpty = gfx.MeshVertices().Size();
        const uint32_t culledBeforeEmpty = gfx.CulledCount();
        W10_CHECK(painter.DrawNineSlice(ns).IsOk());
        W10_CHECK(SubmitPainter2DToGraphics2D(painter, gfx, meta).IsOk());
        W10_CHECK(gfx.Items().Size() == itemsBeforeEmpty && gfx.MeshVertices().Size() == vertsBeforeEmpty);
        W10_CHECK(gfx.CulledCount() == culledBeforeEmpty + 1u);

        W10_CHECK(gfx.PopClipRect().IsOk());
        W10_CHECK(gfx.PopClipRect().IsOk());
        W10_CHECK(gfx.PopClipRect().IsOk());
        W10_CHECK(gfx.ClipStackDepth() == 0u);
    }
}

// ---- CORE-39 Test B: Degenerate Inputs + Exact Capacity (kMaxProceduralOverlays == 128) & 129th Fail-Closed ----
void TestCore39DegenerateInputsAndOverlayCapacity(AllocatorContext alloc) noexcept {
    const float nanF = std::numeric_limits<float>::quiet_NaN();
    const float posInfF = std::numeric_limits<float>::infinity();
    const float negInfF = -std::numeric_limits<float>::infinity();

    // 1. Direct Painter2D degenerate inputs (zero radius, NaN/Inf, negative dash, empty polyline).
    {
        Painter2D painter;
        W10_CHECK(painter.Initialize(alloc).IsOk());
        FillStyle2D fill{};
        StrokeStyle2D stroke{};
        stroke.strip.widthStart = 2.0f;
        stroke.strip.widthEnd = 2.0f;
        GeometryRejectInfo reject{};

        // Zero radius
        W10_CHECK(painter.DrawCircle(Vec2(10.0f, 10.0f), 0.0f, fill, &reject).IsErr());
        W10_CHECK(painter.DrawArc(Vec2(10.0f, 10.0f), 0.0f, 0.0f, kHalfPiF, stroke, &reject).IsErr());
        W10_CHECK(painter.FillAnnularSector(Vec2(10.0f, 10.0f), 0.0f, 0.0f, 0.0f, kHalfPiF, fill, 8u, &reject).IsErr());
        W10_CHECK(painter.FillRadialCooldown(Vec2(10.0f, 10.0f), 0.0f, 0.0f, 0.5f, fill, -kHalfPiF, true, 8u, &reject)
                      .IsErr());

        // NaN & ±Inf
        W10_CHECK(painter.FillAnnularSector(Vec2(posInfF, 0.0f), 0.0f, 10.0f, 0.0f, 1.0f, fill, 8u, &reject).IsErr());
        W10_CHECK(painter.FillAnnularSector(Vec2(0.0f, 0.0f), 0.0f, posInfF, 0.0f, 1.0f, fill, 8u, &reject).IsErr());
        W10_CHECK(painter.FillRadialCooldown(Vec2(0.0f, 0.0f), 5.0f, 10.0f, negInfF, fill, -kHalfPiF, true, 8u, &reject)
                      .IsErr());
        W10_CHECK(painter.StrokeQuadraticBezier(Vec2(0.0f, 0.0f), Vec2(posInfF, 0.0f), Vec2(10.0f, 0.0f), stroke, 0u,
                                                &reject)
                      .IsErr());
        W10_CHECK(painter.StrokeCubicBezier(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f), Vec2(negInfF, 1.0f), Vec2(10.0f, 0.0f),
                                            stroke, 0u, &reject)
                      .IsErr());

        // Empty polyline & negative dash
        const Span<const Vec2> emptyPts{};
        const Vec2 twoPts[2] = {Vec2(0.0f, 0.0f), Vec2(50.0f, 0.0f)};
        W10_CHECK(painter.DrawPolyline(emptyPts, false, stroke, &reject).IsErr());
        W10_CHECK(painter.StrokeDashedPolyline(emptyPts, false, 8.0f, 4.0f, 0.0f, stroke, &reject).IsErr());
        W10_CHECK(painter.StrokeDashedPolyline(Span<const Vec2>(twoPts, 2u), false, -4.0f, 4.0f, 0.0f, stroke, &reject)
                      .IsErr());
        W10_CHECK(painter.StrokeDashedPolyline(Span<const Vec2>(twoPts, 2u), false, 4.0f, -4.0f, 0.0f, stroke, &reject)
                      .IsErr());
        W10_CHECK(painter.StrokeDashedPolyline(Span<const Vec2>(twoPts, 2u), false, posInfF, 4.0f, 0.0f, stroke,
                                               &reject)
                      .IsErr());

        // Degenerate zero-width strokes (widthStart == widthEnd == 0.0f) MUST fail closed!
        StrokeStyle2D zeroWidthStroke = stroke;
        zeroWidthStroke.strip.widthStart = 0.0f;
        zeroWidthStroke.strip.widthEnd = 0.0f;
        W10_CHECK(painter.StrokeQuadraticBezier(Vec2(0.0f, 0.0f), Vec2(10.0f, 20.0f), Vec2(20.0f, 0.0f),
                                                zeroWidthStroke, 0u, &reject)
                      .IsErr());
        W10_CHECK(painter.StrokeCubicBezier(Vec2(0.0f, 0.0f), Vec2(5.0f, 10.0f), Vec2(15.0f, 10.0f), Vec2(20.0f, 0.0f),
                                            zeroWidthStroke, 0u, &reject)
                      .IsErr());
        W10_CHECK(painter.StrokeDashedPolyline(Span<const Vec2>(twoPts, 2u), false, 8.0f, 4.0f, 0.0f, zeroWidthStroke,
                                               &reject)
                      .IsErr());
        W10_CHECK(painter.RecordedCommandCount() == 0u);
    }

    // 2. Runtime2DApp degenerate enqueue checks + exact capacity 128 + 129th overflow fail-closed + recovery.
    {
        rhi::DeviceDesc desc{};
        desc.backend = rhi::BackendType::Null;
        desc.uploadRingBytes = 8u * 1024u * 1024u;
        auto devRes = rhi::NullDevice::Create(alloc, desc);
        W10_CHECK(devRes.IsOk());
        if (devRes.IsErr()) return;
        auto& dev = *devRes.Value();

        W10ScriptHost host{};
        Runtime2DApp app;
        W10_CHECK(InitApp(alloc, dev, host, app));

        // Degenerate Runtime2DApp overlay inputs must fail closed with 0 queued overlays.
        const Span<const Vec2> emptyPts{};
        const Vec2 twoPts[2] = {Vec2(0.0f, 0.0f), Vec2(40.0f, 0.0f)};
        FixedArray<Vec2, 65u> tooManyPts{};
        for (size_t i = 0u; i < 65u; ++i) {
            tooManyPts[i] = Vec2(static_cast<float>(i) * 2.0f, 10.0f);
        }
        W10_CHECK(EnqueueRuntimeAnnularSector(app, false, Vec2(10.0f, 10.0f), 0.0f, 0.0f, 0.0f, 1.0f, 0xFFFFFFFFu)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeRadialCooldown(app, true, Vec2(10.0f, 10.0f), 0.0f, 0.0f, 0.5f, 0xFFFFFFFFu).IsErr());
        W10_CHECK(EnqueueRuntimeRadialCooldown(app, true, Vec2(10.0f, 10.0f), 5.0f, 15.0f, posInfF, 0xFFFFFFFFu)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeCubicBezier(app, false, Vec2(0.0f, 0.0f), Vec2(nanF, 0.0f), Vec2(10.0f, 10.0f),
                                            Vec2(20.0f, 0.0f), 2.0f, 0xFFFFFFFFu)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeCubicBezier(app, false, Vec2(0.0f, 0.0f), Vec2(5.0f, 5.0f), Vec2(10.0f, 10.0f),
                                            Vec2(20.0f, 0.0f), posInfF, 0xFFFFFFFFu)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeDashedPolyline(app, false, emptyPts, false, 8.0f, 4.0f, 0.0f, 2.0f, 0xFFFFFFFFu)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeDashedPolyline(app, false, Span<const Vec2>(twoPts, 2u), false, -8.0f, 4.0f, 0.0f, 2.0f,
                                               0xFFFFFFFFu)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeDashedPolyline(app, false, Span<const Vec2>(twoPts, 2u), false, 8.0f, -4.0f, 0.0f, 2.0f,
                                               0xFFFFFFFFu)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeDashedPolyline(app, false, tooManyPts.AsSpan(), false, 8.0f, 4.0f, 0.0f, 2.0f,
                                               0xFFFFFFFFu)
                      .IsErr());
        W10_CHECK(RuntimeProceduralOverlayCount(app) == 0u);

        // Fill to EXACT capacity (kMaxProceduralOverlays == 128) cycling all 7 procedural overlay shapes!
        constexpr uint32_t kExpectedMaxOverlays = 128u;
        for (uint32_t i = 0u; i < kExpectedMaxOverlays; ++i) {
            const float ox = 20.0f + static_cast<float>(i % 16u) * 32.0f;
            const float oy = 20.0f + static_cast<float>(i / 16u) * 32.0f;
            const bool screenSpace = (i & 1u) != 0u;
            Result<void> enq = Result<void>::Success();
            switch (i % 7u) {
                case 0u:
                    enq = EnqueueRuntimeRoundedRectAA(app, screenSpace, Rect2(Vec2(ox, oy), Vec2(24.0f, 16.0f)), 4.0f,
                                                      PackRGBA8(180u, 220u, 255u, 220u));
                    break;
                case 1u:
                    enq = EnqueueRuntimeStrokeRoundedRectAA(app, screenSpace, Rect2(Vec2(ox, oy), Vec2(24.0f, 16.0f)),
                                                            4.0f, 2.0f, PackRGBA8(255u, 200u, 80u, 255u));
                    break;
                case 2u:
                    enq = EnqueueRuntimeAnnularSector(app, screenSpace, Vec2(ox + 12.0f, oy + 12.0f), 4.0f, 12.0f, 0.0f,
                                                      kHalfPiF, PackRGBA8(255u, 90u, 90u, 200u), 8u);
                    break;
                case 3u:
                    enq = EnqueueRuntimeRadialCooldown(app, screenSpace, Vec2(ox + 12.0f, oy + 12.0f), 4.0f, 12.0f,
                                                       0.5f, PackRGBA8(80u, 160u, 255u, 220u), -kHalfPiF, true, 8u);
                    break;
                case 4u:
                    enq = EnqueueRuntimeCubicBezier(app, screenSpace, Vec2(ox, oy), Vec2(ox + 8.0f, oy + 12.0f),
                                                    Vec2(ox + 16.0f, oy - 4.0f), Vec2(ox + 24.0f, oy + 8.0f), 2.0f,
                                                    PackRGBA8(120u, 255u, 140u, 255u), 8u);
                    break;
                case 5u: {
                    const Vec2 pts[2] = {Vec2(ox, oy), Vec2(ox + 24.0f, oy)};
                    enq = EnqueueRuntimeDashedPolyline(app, screenSpace, Span<const Vec2>(pts, 2u), false, 6.0f, 4.0f,
                                                       0.0f, 2.0f, PackRGBA8(255u, 240u, 120u, 255u));
                    break;
                }
                default: {
                    NineSliceDesc ns{};
                    ns.targetRect = Rect2(Vec2(ox, oy), Vec2(24.0f, 18.0f));
                    ns.margins = NineSliceMargins{4.0f, 4.0f, 4.0f, 4.0f};
                    ns.sourceSize = Vec2(16.0f, 16.0f);
                    enq = EnqueueRuntimeNineSlice(app, screenSpace, ns, kPanelTexGuid, false);
                    break;
                }
            }
            W10_CHECK(enq.IsOk());
        }
        W10_CHECK(RuntimeProceduralOverlayCount(app) == kExpectedMaxOverlays);

        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.RenderFrame().IsOk());
        W10_CHECK(app.LastFrameResult().code == RuntimeFrameResultCode::Presented);
        const RenderFrameStats rf128 = app.Snapshot().lastRenderStats;
        const PainterStats ps128 = QueryRuntimeProceduralOverlayStats(app);
        W10_CHECK(ps128.commandCount == kExpectedMaxOverlays);
        W10_CHECK(ps128.totalVertices > 0u && ps128.totalIndices > 0u && ps128.totalPayloadBytes > 0u);

        // 129th overlay MUST fail cleanly with OutOfCapacity, zero partial geometry, unchanged count & frame stats!
        NineSliceDesc overflowNs{};
        overflowNs.targetRect = Rect2(Vec2(4.0f, 4.0f), Vec2(32.0f, 32.0f));
        overflowNs.margins = NineSliceMargins{4.0f, 4.0f, 4.0f, 4.0f};
        const Result<void> ovf1 = EnqueueRuntimeNineSlice(app, true, overflowNs, kPanelTexGuid, false);
        W10_CHECK(ovf1.IsErr() && ovf1.Code() == ErrorCode::OutOfCapacity);
        const Result<void> ovf2 =
            EnqueueRuntimeRoundedRectAA(app, false, Rect2(Vec2(0.0f, 0.0f), Vec2(20.0f, 20.0f)), 4.0f, 0xFFFFFFFFu);
        W10_CHECK(ovf2.IsErr() && ovf2.Code() == ErrorCode::OutOfCapacity);
        W10_CHECK(RuntimeProceduralOverlayCount(app) == kExpectedMaxOverlays);

        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.RenderFrame().IsOk());
        const RenderFrameStats rfAfterOvf = app.Snapshot().lastRenderStats;
        const PainterStats psAfterOvf = QueryRuntimeProceduralOverlayStats(app);
        W10_CHECK(rfAfterOvf.batchCount == rf128.batchCount && rfAfterOvf.drawCalls == rf128.drawCalls &&
                  rfAfterOvf.meshDraws == rf128.meshDraws && rfAfterOvf.orderHash == rf128.orderHash);
        W10_CHECK(psAfterOvf.commandCount == ps128.commandCount && psAfterOvf.totalVertices == ps128.totalVertices &&
                  psAfterOvf.totalIndices == ps128.totalIndices &&
                  psAfterOvf.totalPayloadBytes == ps128.totalPayloadBytes);

        // Recovery after capacity failure: Clear -> next valid enqueue & RenderFrame succeeds cleanly!
        ClearRuntimeProceduralOverlays(app);
        W10_CHECK(RuntimeProceduralOverlayCount(app) == 0u);
        W10_CHECK(EnqueueRuntimeNineSlice(app, true, overflowNs, kPanelTexGuid, false).IsOk());
        W10_CHECK(RuntimeProceduralOverlayCount(app) == 1u);
        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.RenderFrame().IsOk());
        const PainterStats psRecovered = QueryRuntimeProceduralOverlayStats(app);
        W10_CHECK(psRecovered.commandCount == 1u && psRecovered.totalVertices == 16u &&
                  psRecovered.totalIndices == 54u);

        W10_CHECK(dev.WaitIdle().IsOk());
        app.Shutdown();
        W10_CHECK(dev.WaitIdle().IsOk());
        devRes.Value().Reset();
    }
}

// ---- CORE-39 Test C: GeometryCache2D Lifecycle + Repeated Draw Steady-State Allocation Measurement ----
void TestCore39GeometryCacheAndSteadyStateAllocations() noexcept {
    // 1. GeometryCache2D exact capacity, invalidation, key-dimension misses, and 0 steady-state allocations!
    {
        HeapAllocator cacheHeap;
        const AllocatorContext cacheAlloc = cacheHeap.Context();
        GeometryCache2D cache;
        W10_CHECK(cache.Initialize(cacheAlloc, 4u).IsOk());
        const uint64_t allocsAfterInit = cacheHeap.TotalAllocationCount();

        for (uint32_t i = 0u; i < 4u; ++i) {
            GeometryCache2D::Entry e{};
            e.key.sourceVersion = 100u + i;
            e.key.styleVersion = 1u;
            e.key.transformHash = HashTransform2D(Transform2D::Translation(Vec2(static_cast<float>(i), 0.0f)));
            e.key.targetWidthPx = 640u;
            e.key.targetHeightPx = 384u;
            e.key.dprMilli = 1000u;
            e.key.toleranceMicroPx = 250000u;
            e.key.aaMode = AAMode2D::Fringe1Px;
            e.key.deviceGeneration = 1u;
            e.key.instanceGeneration = 10u + i;
            e.targetLeaseToken = 42u;
            e.vertexCount = 16u + i;
            e.indexCount = 54u;
            W10_CHECK(cache.Insert(e).IsOk());
        }
        W10_CHECK(cache.LiveCount() == 4u);

        // 5th distinct entry must fail cleanly with OutOfCapacity (zero eviction corruption).
        GeometryCache2D::Entry extra{};
        extra.key.sourceVersion = 999u;
        extra.key.deviceGeneration = 1u;
        extra.targetLeaseToken = 42u;
        const Result<void> ovf = cache.Insert(extra);
        W10_CHECK(ovf.IsErr() && ovf.Code() == ErrorCode::OutOfCapacity);
        W10_CHECK(cache.LiveCount() == 4u);

        // Exact hit vs misses on lease, deviceGen, DPR, styleVersion, transformHash.
        GeometryCacheKey probe{};
        probe.sourceVersion = 100u;
        probe.styleVersion = 1u;
        probe.transformHash = HashTransform2D(Transform2D::Translation(Vec2(0.0f, 0.0f)));
        probe.targetWidthPx = 640u;
        probe.targetHeightPx = 384u;
        probe.dprMilli = 1000u;
        probe.toleranceMicroPx = 250000u;
        probe.aaMode = AAMode2D::Fringe1Px;
        probe.deviceGeneration = 1u;
        probe.instanceGeneration = 10u;
        const GeometryCache2D::Entry* hit = cache.Find(probe, 42u, 1u);
        W10_CHECK(hit != nullptr && hit->vertexCount == 16u && hit->indexCount == 54u);
        W10_CHECK(cache.Find(probe, 99u, 1u) == nullptr); // stale target lease
        W10_CHECK(cache.Find(probe, 42u, 2u) == nullptr); // stale device generation
        GeometryCacheKey dprChanged = probe;
        dprChanged.dprMilli = 2000u;
        W10_CHECK(cache.Find(dprChanged, 42u, 1u) == nullptr);
        GeometryCacheKey styleChanged = probe;
        styleChanged.styleVersion = 2u;
        W10_CHECK(cache.Find(styleChanged, 42u, 1u) == nullptr);

        // Instance invalidation frees exact slot, allowing next insert without reallocation.
        cache.InvalidateInstanceGeneration(11u);
        W10_CHECK(cache.LiveCount() == 3u);
        W10_CHECK(cache.Insert(extra).IsOk());
        W10_CHECK(cache.LiveCount() == 4u);

        // Device generation invalidation clears stale device entries cleanly.
        cache.InvalidateDeviceGeneration(2u);
        W10_CHECK(cache.LiveCount() == 0u);

        // Zero steady-state heap allocations across all Find/Insert/Invalidate operations!
        W10_CHECK(cacheHeap.TotalAllocationCount() == allocsAfterInit);
    }

    // 2. Direct Painter2D repeated-draw steady-state allocation & zero-leak check.
    {
        HeapAllocator painterHeap;
        const AllocatorContext pAlloc = painterHeap.Context();
        Painter2D painter;
        W10_CHECK(painter.Initialize(pAlloc).IsOk());
        MemoryGeometrySink sink;
        W10_CHECK(sink.Initialize(pAlloc).IsOk());

        FillStyle2D fill{};
        fill.colorRGBA = PackRGBA8(200u, 150u, 80u, 255u);
        StrokeStyle2D stroke{};
        stroke.strip.widthStart = 3.0f;
        stroke.strip.widthEnd = 3.0f;
        const Vec2 dashPts[2] = {Vec2(0.0f, 0.0f), Vec2(100.0f, 0.0f)};
        NineSliceDesc ns{};
        ns.targetRect = Rect2(Vec2(10.0f, 10.0f), Vec2(80.0f, 40.0f));
        ns.margins = NineSliceMargins{8.0f, 8.0f, 8.0f, 8.0f};

        auto runOnce = [&]() noexcept -> PainterStats {
            sink.ResetFrame();
            W10_CHECK(painter.FillAnnularSector(Vec2(50.0f, 50.0f), 10.0f, 30.0f, 0.0f, kHalfPiF, fill, 16u).IsOk());
            W10_CHECK(painter.StrokeCubicBezier(Vec2(0.0f, 0.0f), Vec2(20.0f, 40.0f), Vec2(60.0f, 40.0f),
                                                Vec2(80.0f, 0.0f), stroke, 16u)
                          .IsOk());
            W10_CHECK(painter.StrokeDashedPolyline(Span<const Vec2>(dashPts, 2u), false, 10.0f, 10.0f, 0.0f, stroke)
                          .IsOk());
            W10_CHECK(painter.DrawNineSlice(ns).IsOk());
            const Result<PainterStats> st = painter.Submit(sink, GeometrySubmitMeta{});
            W10_CHECK(st.IsOk());
            return st.IsOk() ? st.Value() : PainterStats{};
        };

        const PainterStats warmStats = runOnce();
        (void)runOnce();
        const uint64_t activeBefore = painterHeap.ActiveCount();
        const uint64_t bytesBefore = painterHeap.ActiveBytes();
        const uint64_t allocsBefore = painterHeap.TotalAllocationCount();
        const uint64_t freesBefore = painterHeap.TotalDeallocationCount();

        constexpr uint32_t kRepeats = 10u;
        for (uint32_t r = 0u; r < kRepeats; ++r) {
            const PainterStats st = runOnce();
            W10_CHECK(st.commandCount == warmStats.commandCount && st.totalVertices == warmStats.totalVertices &&
                      st.totalIndices == warmStats.totalIndices && st.totalPayloadBytes == warmStats.totalPayloadBytes);
        }
        const uint64_t deltaAllocs = painterHeap.TotalAllocationCount() - allocsBefore;
        const uint64_t deltaFrees = painterHeap.TotalDeallocationCount() - freesBefore;
        W10_CHECK(painterHeap.ActiveCount() == activeBefore && painterHeap.ActiveBytes() == bytesBefore);
        W10_CHECK(deltaAllocs == deltaFrees);
        W10_CHECK(deltaAllocs == 0u);

        printf("CORE39_STEADY_STATE_PAINTER repeats=%u cmds=4 total_allocs=%llu allocs_per_submit=%.2f "
               "active_blocks_delta=%lld active_bytes_delta=%lld\n",
               kRepeats, static_cast<unsigned long long>(deltaAllocs),
               static_cast<double>(deltaAllocs) / static_cast<double>(kRepeats),
               static_cast<long long>(painterHeap.ActiveCount() - activeBefore),
               static_cast<long long>(painterHeap.ActiveBytes() - bytesBefore));
    }

    // 3. Repeated draw steady-state allocation & zero-leak check across live Runtime2DApp (0 vs 4 overlays).
    {
        HeapAllocator runtimeHeap;
        const AllocatorContext rAlloc = runtimeHeap.Context();
        rhi::DeviceDesc desc{};
        desc.backend = rhi::BackendType::Null;
        desc.uploadRingBytes = 4u * 1024u * 1024u;
        auto devRes = rhi::NullDevice::Create(rAlloc, desc);
        W10_CHECK(devRes.IsOk());
        if (devRes.IsErr()) return;
        auto& dev = *devRes.Value();

        W10ScriptHost host{};
        Runtime2DApp app;
        W10_CHECK(InitApp(rAlloc, dev, host, app));

        // Baseline: 0 procedural overlays steady-state allocations over 10 frames.
        for (uint32_t w = 0u; w < 3u; ++w) {
            W10_CHECK(dev.WaitIdle().IsOk());
            W10_CHECK(app.RenderFrame().IsOk());
        }
        const uint64_t baseAllocs0 = runtimeHeap.TotalAllocationCount();
        for (uint32_t f = 0u; f < 10u; ++f) {
            W10_CHECK(dev.WaitIdle().IsOk());
            W10_CHECK(app.RenderFrame().IsOk());
        }
        const uint64_t zeroOverlayAllocs = runtimeHeap.TotalAllocationCount() - baseAllocs0;
        printf("CORE39_STEADY_STATE_RUNTIME_BASE frames=10 overlays=0 total_allocs=%llu allocs_per_frame=%.2f\n",
               static_cast<unsigned long long>(zeroOverlayAllocs), static_cast<double>(zeroOverlayAllocs) / 10.0);

        // Enqueue representative set of 4 procedural overlays (AnnularSector, CubicBezier, DashedPolyline, NineSlice).
        W10_CHECK(EnqueueRuntimeAnnularSector(app, false, Vec2(200.0f, 150.0f), 16.0f, 48.0f, 0.0f, kHalfPiF,
                                              PackRGBA8(255u, 80u, 80u, 200u), 16u)
                      .IsOk());
        W10_CHECK(EnqueueRuntimeCubicBezier(app, false, Vec2(20.0f, 200.0f), Vec2(80.0f, 80.0f), Vec2(160.0f, 80.0f),
                                            Vec2(220.0f, 200.0f), 3.0f, PackRGBA8(64u, 220u, 255u, 255u), 16u)
                      .IsOk());
        const Vec2 dashPts[2] = {Vec2(40.0f, 40.0f), Vec2(240.0f, 40.0f)};
        W10_CHECK(EnqueueRuntimeDashedPolyline(app, false, Span<const Vec2>(dashPts, 2u), false, 12.0f, 6.0f, 0.0f,
                                               2.0f, PackRGBA8(255u, 220u, 80u, 255u))
                      .IsOk());
        NineSliceDesc ns{};
        ns.targetRect = Rect2(Vec2(300.0f, 40.0f), Vec2(140.0f, 80.0f));
        ns.margins = NineSliceMargins{10.0f, 10.0f, 10.0f, 10.0f};
        ns.sourceSize = Vec2(16.0f, 16.0f);
        W10_CHECK(EnqueueRuntimeNineSlice(app, true, ns, kPanelTexGuid, false).IsOk());

        // Warm-up frames (3 frames) so Graphics2D / Renderer2D / NullDevice ring buffers settle.
        for (uint32_t w = 0u; w < 3u; ++w) {
            W10_CHECK(dev.WaitIdle().IsOk());
            W10_CHECK(app.RenderFrame().IsOk());
        }
        const RenderFrameStats rfWarm = app.Snapshot().lastRenderStats;
        const PainterStats psWarm = QueryRuntimeProceduralOverlayStats(app);

        const uint64_t activeBlocksBefore = runtimeHeap.ActiveCount();
        const uint64_t activeBytesBefore = runtimeHeap.ActiveBytes();
        const uint64_t totalAllocsBefore = runtimeHeap.TotalAllocationCount();
        const uint64_t totalFreesBefore = runtimeHeap.TotalDeallocationCount();
        const GeometryCacheStats cacheBefore = QueryRuntimeProceduralOverlayCacheStats(app);
        W10_CHECK(cacheBefore.liveCount == 4u && cacheBefore.capacity == 128u);

        constexpr uint32_t kSteadyFrames = 10u;
        for (uint32_t f = 0u; f < kSteadyFrames; ++f) {
            W10_CHECK(dev.WaitIdle().IsOk());
            W10_CHECK(app.RenderFrame().IsOk());
            const RenderFrameStats rf = app.Snapshot().lastRenderStats;
            const PainterStats ps = QueryRuntimeProceduralOverlayStats(app);
            W10_CHECK(rf.batchCount == rfWarm.batchCount && rf.drawCalls == rfWarm.drawCalls &&
                      rf.meshDraws == rfWarm.meshDraws && rf.orderHash == rfWarm.orderHash);
            W10_CHECK(ps.commandCount == psWarm.commandCount && ps.totalVertices == psWarm.totalVertices &&
                      ps.totalIndices == psWarm.totalIndices && ps.totalPayloadBytes == psWarm.totalPayloadBytes);
        }

        const uint64_t steadyAllocs = runtimeHeap.TotalAllocationCount() - totalAllocsBefore;
        const uint64_t steadyFrees = runtimeHeap.TotalDeallocationCount() - totalFreesBefore;
        const GeometryCacheStats cacheAfter = QueryRuntimeProceduralOverlayCacheStats(app);
        // Zero steady-state hot allocations, zero retained heap growth, and 100% GeometryCache2D reuse!
        W10_CHECK(runtimeHeap.ActiveCount() == activeBlocksBefore);
        W10_CHECK(runtimeHeap.ActiveBytes() == activeBytesBefore);
        W10_CHECK(steadyAllocs == steadyFrees);
        W10_CHECK(steadyAllocs == 0u);
        W10_CHECK(cacheAfter.hits >= cacheBefore.hits + kSteadyFrames * 4u);
        W10_CHECK(cacheAfter.misses == cacheBefore.misses);
        W10_CHECK(cacheAfter.liveCount == 4u);

        printf("CORE39_STEADY_STATE_RUNTIME frames=%u overlays=4 total_allocs=%llu allocs_per_frame=%.2f "
               "cache_hits_delta=%llu cache_misses_delta=%llu active_blocks_delta=%lld active_bytes_delta=%lld\n",
               kSteadyFrames, static_cast<unsigned long long>(steadyAllocs),
               static_cast<double>(steadyAllocs) / static_cast<double>(kSteadyFrames),
               static_cast<unsigned long long>(cacheAfter.hits - cacheBefore.hits),
               static_cast<unsigned long long>(cacheAfter.misses - cacheBefore.misses),
               static_cast<long long>(runtimeHeap.ActiveCount() - activeBlocksBefore),
               static_cast<long long>(runtimeHeap.ActiveBytes() - activeBytesBefore));

        W10_CHECK(dev.WaitIdle().IsOk());
        app.Shutdown();
        W10_CHECK(dev.WaitIdle().IsOk());
        devRes.Value().Reset();
        W10_CHECK(runtimeHeap.ActiveCount() == 0u && runtimeHeap.ActiveBytes() == 0u);
    }
}

// ---- R10 Test 6: Tween Zero-Duration, NaN/Inf/Negative Guards, Seek/Pause/Resume/Restart/Complete ----
void TestTweenZeroDurationNanInfAndControlGuards(AllocatorContext alloc) noexcept {
    const float nanF = std::numeric_limits<float>::quiet_NaN();
    const float posInfF = std::numeric_limits<float>::infinity();
    const float negInfF = -std::numeric_limits<float>::infinity();
    const double nanD = std::numeric_limits<double>::quiet_NaN();
    const double posInfD = std::numeric_limits<double>::infinity();
    const double negInfD = -std::numeric_limits<double>::infinity();

    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto devRes = rhi::NullDevice::Create(alloc, desc);
    W10_CHECK(devRes.IsOk());
    if (devRes.IsErr()) return;
    auto& dev = *devRes.Value();

    W10ScriptHost host{};
    Runtime2DApp app;
    W10_CHECK(InitApp(alloc, dev, host, app));

    (void)host.SpawnSpriteEntity(110u, 100.0f, 50.0f);
    (void)host.SpawnSpriteEntity(120u, 20.0f, 90.0f);
    W10_CHECK(dev.WaitIdle().IsOk());
    W10_CHECK(app.StepFixedTicks(1u).IsOk());
    host.receiptCount = 0u;
    W10_CHECK(dev.WaitIdle().IsOk());
    W10_CHECK(app.StepFixedTicks(1u).IsOk());
    W10_CHECK(host.receiptCount == 4u);

    const auto k1X = ResolveRuntimePresentationPropertyKey(app, 1u, 110u, 701u, 1u);
    const auto k1Y = ResolveRuntimePresentationPropertyKey(app, 1u, 110u, 701u, 2u);
    const auto k2X = ResolveRuntimePresentationPropertyKey(app, 1u, 120u, 702u, 1u);
    W10_CHECK(k1X.IsOk() && k1Y.IsOk() && k2X.IsOk());
    // Invalid property key lookups fail closed.
    W10_CHECK(ResolveRuntimePresentationPropertyKey(app, 1u, 110u, 0u, 1u).IsErr());
    W10_CHECK(ResolveRuntimePresentationPropertyKey(app, 1u, 110u, 701u, 0u).IsErr());
    W10_CHECK(ResolveRuntimePresentationPropertyKey(app, 9u, 999u, 701u, 1u).IsErr());

    // 1. Zero-duration TweenSequencePlan snaps immediately on first visual step and retires cleanly!
    {
        tween::TweenSequencePlan zeroSeq(alloc, tween::TimeDomain::WorldVisual);
        W10_CHECK(zeroSeq.Append(tween::TweenSegmentSpec::FromTo(
                                     k1X.Value(), tween::PropertyValue::Scalar(100.0f),
                                     tween::PropertyValue::Scalar(275.0f), 0))
                      .IsOk());
        W10_CHECK(zeroSeq.Seal().IsOk());
        tween::SubmitOptions opts{};
        opts.conflictPolicy = tween::ConflictPolicy::Replace;
        const auto h = SubmitRuntimeTweenSequence(app, zeroSeq, opts);
        W10_CHECK(h.IsOk() && h.Value().IsValid());
        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
        PresentationSpriteSnapshot snap{};
        W10_CHECK(app.InspectPresentationSprite(1u, 110u, 100u, snap));
        W10_CHECK(fabsf(snap.worldTransform.m02 - 275.0f) < 0.01f);
        W10_CHECK(QueryRuntimePresentationTelemetry(app).activeTweenRoots == 0u);
    }

    // 2. Zero-duration snap segment followed by non-zero linear segment in composed sequence.
    {
        tween::TweenSequencePlan chained(alloc, tween::TimeDomain::WorldVisual);
        W10_CHECK(chained.Append(tween::TweenSegmentSpec::FromTo(
                                     k1X.Value(), tween::PropertyValue::Scalar(275.0f),
                                     tween::PropertyValue::Scalar(150.0f), 0))
                      .IsOk());
        W10_CHECK(chained.Append(tween::TweenSegmentSpec::FromTo(
                                     k1X.Value(), tween::PropertyValue::Scalar(150.0f),
                                     tween::PropertyValue::Scalar(250.0f), tween::MillisecondsToNs(100)))
                      .IsOk());
        W10_CHECK(chained.Seal().IsOk());
        tween::SubmitOptions opts{};
        opts.conflictPolicy = tween::ConflictPolicy::Replace;
        const auto h = SubmitRuntimeTweenSequence(app, chained, opts);
        W10_CHECK(h.IsOk());
        for (uint32_t f = 0u; f < 9u; ++f) {
            W10_CHECK(dev.WaitIdle().IsOk());
            W10_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
        }
        PresentationSpriteSnapshot snap{};
        W10_CHECK(app.InspectPresentationSprite(1u, 110u, 100u, snap));
        W10_CHECK(fabsf(snap.worldTransform.m02 - 250.0f) < 0.01f);
    }

    // 3. NaN / ±Inf / negative guards on TweenSequencePlan, TweenGroup, and runtime bridge controls.
    {
        tween::TweenSequencePlan guardSeq(alloc, tween::TimeDomain::WorldVisual);
        W10_CHECK(guardSeq.Append(tween::TweenSegmentSpec::FromTo(
                                      k1X.Value(), tween::PropertyValue::Scalar(nanF),
                                      tween::PropertyValue::Scalar(10.0f), tween::MillisecondsToNs(100)))
                      .IsErr());
        W10_CHECK(guardSeq.Append(tween::TweenSegmentSpec::FromTo(
                                      k1X.Value(), tween::PropertyValue::Scalar(0.0f),
                                      tween::PropertyValue::Scalar(posInfF), tween::MillisecondsToNs(100)))
                      .IsErr());
        W10_CHECK(guardSeq.Append(tween::TweenSegmentSpec::FromTo(
                                      k1X.Value(), tween::PropertyValue::Scalar(negInfF),
                                      tween::PropertyValue::Scalar(10.0f), tween::MillisecondsToNs(100)))
                      .IsErr());
        W10_CHECK(guardSeq.Append(tween::TweenSegmentSpec::FromTo(
                                      k1X.Value(), tween::PropertyValue::Scalar(0.0f),
                                      tween::PropertyValue::Scalar(10.0f), -1))
                      .IsErr());
        W10_CHECK(guardSeq.Append(tween::TweenSegmentSpec::FromTo(
                                      k1X.Value(), tween::PropertyValue::Scalar(0.0f),
                                      tween::PropertyValue::Scalar(10.0f), tween::MillisecondsToNs(100),
                                      tween::EaseType::Linear, -1))
                      .IsErr());
        W10_CHECK(guardSeq.Append(tween::TweenSegmentSpec::FromToCubicBezier(
                                      k1X.Value(), tween::PropertyValue::Scalar(0.0f),
                                      tween::PropertyValue::Scalar(10.0f), tween::MillisecondsToNs(100),
                                      tween::CubicBezierEaseParams{nanD, 0.0, 0.5, 1.0}))
                      .IsErr());
        W10_CHECK(guardSeq.Append(tween::TweenSegmentSpec::FromToCubicBezier(
                                      k1X.Value(), tween::PropertyValue::Scalar(0.0f),
                                      tween::PropertyValue::Scalar(10.0f), tween::MillisecondsToNs(100),
                                      tween::CubicBezierEaseParams{0.5, posInfD, 0.5, 1.0}))
                      .IsErr());
        W10_CHECK(guardSeq.AppendInterval(-1).IsErr());
        W10_CHECK(guardSeq.SegmentCount() == 0u);
        // Empty sequence seals as empty plan, which SubmitRuntimeTweenSequence rejects fail-closed!
        W10_CHECK(guardSeq.Seal().IsOk());
        tween::SubmitOptions emptyOpts{};
        emptyOpts.conflictPolicy = tween::ConflictPolicy::Replace;
        W10_CHECK(SubmitRuntimeTweenSequence(app, guardSeq, emptyOpts).IsErr());
    }

    // 4. Bridge speed=NaN/±Inf/negative rejection + speed=0 freeze + Seek/Pause/Resume/Restart lifecycle.
    {
        tween::TweenSequencePlan ctrlSeq(alloc, tween::TimeDomain::WorldVisual);
        W10_CHECK(ctrlSeq.Append(tween::TweenSegmentSpec::FromTo(
                                     k2X.Value(), tween::PropertyValue::Scalar(20.0f),
                                     tween::PropertyValue::Scalar(220.0f), tween::MillisecondsToNs(1000)))
                      .IsOk());
        W10_CHECK(ctrlSeq.Seal().IsOk());

        for (double badSpeed : {nanD, posInfD, negInfD, -0.25}) {
            tween::SubmitOptions badOpts{};
            badOpts.conflictPolicy = tween::ConflictPolicy::Replace;
            badOpts.speed = badSpeed;
            W10_CHECK(SubmitRuntimeTweenSequence(app, ctrlSeq, badOpts).IsErr());
        }

        // Submit at speed=0.0 -> valid, freezes at start until playback rate > 0.
        tween::SubmitOptions zeroSpeedOpts{};
        zeroSpeedOpts.conflictPolicy = tween::ConflictPolicy::Replace;
        zeroSpeedOpts.speed = 0.0;
        const auto hRes = SubmitRuntimeTweenSequence(app, ctrlSeq, zeroSpeedOpts);
        W10_CHECK(hRes.IsOk() && hRes.Value().IsValid());
        const tween::TweenHandle h = hRes.Value();

        for (uint32_t f = 0u; f < 4u; ++f) {
            W10_CHECK(dev.WaitIdle().IsOk());
            W10_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
        }
        PresentationSpriteSnapshot s2{};
        W10_CHECK(app.InspectPresentationSprite(1u, 120u, 100u, s2));
        W10_CHECK(fabsf(s2.worldTransform.m02 - 20.0f) < 0.01f);

        // Invalid playback rates, negative seek, and out-of-range seek fail closed without disturbing tween.
        W10_CHECK(SetRuntimeTweenPlaybackRate(app, h, nanD).IsErr());
        W10_CHECK(SetRuntimeTweenPlaybackRate(app, h, posInfD).IsErr());
        W10_CHECK(SetRuntimeTweenPlaybackRate(app, h, negInfD).IsErr());
        W10_CHECK(SetRuntimeTweenPlaybackRate(app, h, -1.0).IsErr());
        W10_CHECK(SeekRuntimeTween(app, h, -1).IsErr());
        W10_CHECK(SeekRuntimeTween(app, h, tween::MillisecondsToNs(1001)).IsErr());

        // Valid Seek to midpoint (500ms) -> applied on next visual step (speed=0.0 holds exact 120.0f)!
        W10_CHECK(SeekRuntimeTween(app, h, tween::MillisecondsToNs(500)).IsOk());
        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
        W10_CHECK(app.InspectPresentationSprite(1u, 120u, 100u, s2));
        W10_CHECK(fabsf(s2.worldTransform.m02 - 120.0f) < 0.1f);

        W10_CHECK(SetRuntimeTweenPlaybackRate(app, h, 1.0).IsOk());
        W10_CHECK(PauseRuntimeTween(app, h).IsOk());
        for (uint32_t f = 0u; f < 3u; ++f) {
            W10_CHECK(dev.WaitIdle().IsOk());
            W10_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
        }
        W10_CHECK(app.InspectPresentationSprite(1u, 120u, 100u, s2));
        W10_CHECK(fabsf(s2.worldTransform.m02 - 120.0f) < 0.1f);

        W10_CHECK(ResumeRuntimeTween(app, h).IsOk());
        for (uint32_t f = 0u; f < 3u; ++f) {
            W10_CHECK(dev.WaitIdle().IsOk());
            W10_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
        }
        W10_CHECK(app.InspectPresentationSprite(1u, 120u, 100u, s2));
        W10_CHECK(s2.worldTransform.m02 > 125.0f);

        const auto restarted = RestartRuntimeTween(app, h);
        W10_CHECK(restarted.IsOk() && restarted.Value().playGeneration == h.playGeneration + 1u);
        W10_CHECK(PauseRuntimeTween(app, h).IsErr()); // Old playGeneration rejected!
        W10_CHECK(StopRuntimeTween(app, restarted.Value()).IsOk());
    }

    // 5. Script PresTweenSequence & PresTweenControl:
    //    (a) Non-finite floats rejected atomically at StagePresentationCommand preflight (zero partial mutation);
    //    (b) Semantic negatives rejected per-receipt while valid ops & Complete commit cleanly!
    {
        const uint32_t kLinear = static_cast<uint32_t>(tween::EaseType::Linear);
        const uint32_t kCubic = static_cast<uint32_t>(tween::EaseType::CubicBezier);

        // 5a. Preflight atomic rollback on NaN/+Inf/-Inf floats in PresTweenSequence:
        //     spawning entity 139 + bad non-finite tween in same tick MUST roll back the entire step!
        auto assertPreflightRejects = [&](float f0, float f1, float f2, float f3) noexcept {
            const uint32_t tmpRef = host.SpawnSpriteEntity(139u, 10.0f, 10.0f);
            auto& tw = host.Push(ScriptUnifiedOpCode::PresTweenSequence, tmpRef);
            tw.keyA = 709u;
            tw.keyB = 1u;
            tw.u32A = static_cast<uint32_t>(pc::ClockDomain::VisualFrame);
            tw.u32B = kLinear;
            tw.f0 = f0;
            tw.f1 = f1;
            tw.f2 = f2;
            tw.f3 = f3;
            W10_CHECK(dev.WaitIdle().IsOk());
            W10_CHECK(app.StepFixedTicks(1u).IsErr());
            host.cmdCount = 0u;
            PresentationSpriteSnapshot ghost{};
            W10_CHECK(!app.InspectPresentationSprite(1u, 139u, 100u, ghost));
        };
        assertPreflightRejects(nanF, 100.0f, 0.2f, 1.0f);
        assertPreflightRejects(10.0f, posInfF, 0.2f, 1.0f);
        assertPreflightRejects(10.0f, 100.0f, posInfF, 1.0f);
        assertPreflightRejects(10.0f, 100.0f, 0.2f, nanF);
        assertPreflightRejects(10.0f, 100.0f, 0.2f, negInfF);

        // 5b. Semantic rejections (negative rate, NaN/+Inf packed cubic-bezier sentinel, Infinite+StartReversed)
        //     fail closed per-receipt while valid sibling tween publishes cleanly!
        const uint32_t e3Ref = host.SpawnSpriteEntity(130u, 10.0f, 10.0f);
        auto pushTween = [&](float f0, float f1, float f2, float f3, uint16_t flags, uint32_t ease,
                             uint64_t valBits) noexcept {
            auto& tw = host.Push(ScriptUnifiedOpCode::PresTweenSequence, e3Ref);
            tw.keyA = 703u;
            tw.keyB = 1u;
            tw.flags = flags;
            tw.u32A = static_cast<uint32_t>(pc::ClockDomain::VisualFrame);
            tw.u32B = ease;
            tw.valueBits = valBits;
            tw.f0 = f0;
            tw.f1 = f1;
            tw.f2 = f2;
            tw.f3 = f3;
        };
        pushTween(10.0f, 100.0f, 0.2f, -1.0f, 0u, kLinear, 0u);
        pushTween(10.0f, 100.0f, 0.2f, 1.0f, 0u, kCubic, PackRuntimeTweenCubicBezierQ3_12(nanF, 0.0f, 0.5f, 1.0f));
        pushTween(10.0f, 100.0f, 0.2f, 1.0f, 0u, kCubic,
                  PackRuntimeTweenCubicBezierQ3_12(0.2f, 0.0f, posInfF, 1.0f));
        // Infinite (0x0008) + StartReversed (0x0010) must fail closed!
        pushTween(10.0f, 100.0f, 0.2f, 1.0f, static_cast<uint16_t>(0x0008u | kTweenFlagStartReversed), kLinear, 0u);
        // Valid tween at the end so we can test bad Seek/Rate + Complete controls on it.
        pushTween(10.0f, 190.0f, 1.0f, 1.0f, 0u, kLinear, 0u);

        host.receiptCount = 0u;
        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.StepFixedTicks(1u).IsOk());
        host.receiptCount = 0u;
        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.StepFixedTicks(1u).IsOk());
        // 2 (spawn+sprite) + 4 bad + 1 valid = 7 receipts.
        W10_CHECK(host.receiptCount == 7u);
        for (uint32_t i = 2u; i < 6u; ++i) {
            W10_CHECK(host.receipts[i].status == pc::ReceiptStatus::Failed &&
                      host.receipts[i].errorCode == pc::ContractError::InvalidArgument);
        }
        W10_CHECK(host.receipts[6].status == pc::ReceiptStatus::Published);
        const pc::PresentationHandle h3 = host.receipts[6].resultHandle;

        // Preflight rejects non-finite, negative Seek/Rate, and out-of-range action codes in PresTweenControl atomically.
        auto assertBadControlPreflight = [&](uint16_t flags, uint32_t action, float f3Val) noexcept {
            auto& c = host.Push(ScriptUnifiedOpCode::PresTweenControl);
            c.keyA = h3.slot;
            c.u32A = h3.playGeneration;
            c.flags = flags;
            c.u32B = action;
            c.f3 = f3Val;
            W10_CHECK(dev.WaitIdle().IsOk());
            W10_CHECK(app.StepFixedTicks(1u).IsErr());
            host.cmdCount = 0u;
        };
        assertBadControlPreflight(0u, 1u, nanF);
        assertBadControlPreflight(0u, 1u, posInfF);
        assertBadControlPreflight(0u, 1u, negInfF);
        assertBadControlPreflight(0u, 1u, -0.1f);
        assertBadControlPreflight(kTweenCtrlFlagExtended, 1u, -1.0f);
        assertBadControlPreflight(0u, 99u, 0.0f);
        assertBadControlPreflight(kTweenCtrlFlagExtended, 99u, 0.0f);

        // Semantic bad control (flags==2) fails per-receipt while Complete snaps entity cleanly to 190.0f!
        {
            auto& badFlags = host.Push(ScriptUnifiedOpCode::PresTweenControl);
            badFlags.keyA = h3.slot;
            badFlags.u32A = h3.playGeneration;
            badFlags.flags = 2u;
            badFlags.u32B = 0u;

            auto& comp = host.Push(ScriptUnifiedOpCode::PresTweenControl);
            comp.keyA = h3.slot;
            comp.u32A = h3.playGeneration;
            comp.u32B = 3u; // Complete -> snaps to 190.0f on next visual frame
        }
        host.receiptCount = 0u;
        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.StepFixedTicks(1u).IsOk());
        host.receiptCount = 0u;
        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.StepFixedTicks(1u).IsOk());
        W10_CHECK(host.receiptCount == 2u);
        W10_CHECK(host.receipts[0].status == pc::ReceiptStatus::Failed &&
                  host.receipts[0].errorCode == pc::ContractError::InvalidArgument);
        W10_CHECK(host.receipts[1].status == pc::ReceiptStatus::Published);
        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
        PresentationSpriteSnapshot s3{};
        W10_CHECK(app.InspectPresentationSprite(1u, 130u, 100u, s3));
        W10_CHECK(fabsf(s3.worldTransform.m02 - 190.0f) < 0.01f);
    }

    W10_CHECK(dev.WaitIdle().IsOk());
    app.Shutdown();
    W10_CHECK(dev.WaitIdle().IsOk());
    devRes.Value().Reset();
}

// ---- R10 Test 7: Painter2D NaN/Inf Exhaustive Guards, Multi-Shape Clipped Rasterization & 128/129 Refill ----
void TestPainter2DNanInfClipAndCapacityBoundary(AllocatorContext alloc) noexcept {
    const float nanF = std::numeric_limits<float>::quiet_NaN();
    const float posInfF = std::numeric_limits<float>::infinity();
    const float negInfF = -std::numeric_limits<float>::infinity();

    // 1. Multi-shape clipped rasterization + clip stack underflow + zero-area clip culling.
    {
        Graphics2D gfx;
        W10_CHECK(gfx.Initialize(alloc, 128u, 2048u, 4096u).IsOk());
        gfx.BeginFrame();
        gfx.SetActiveCanvas(1u, kWorldCanvasDefaultOrder, 0u, 1u);

        // Clip stack underflow fails closed.
        W10_CHECK(gfx.ClipStackDepth() == 0u);
        W10_CHECK(gfx.PopClipRect().IsErr());

        Painter2D painter;
        W10_CHECK(painter.Initialize(alloc).IsOk());
        FillStyle2D fill{};
        fill.colorRGBA = PackRGBA8(255u, 200u, 100u, 255u);
        StrokeStyle2D stroke{};
        stroke.strip.widthStart = 6.0f;
        stroke.strip.widthEnd = 6.0f;
        stroke.strip.colorStartRGBA = PackRGBA8(80u, 220u, 255u, 255u);
        stroke.strip.colorEndRGBA = PackRGBA8(80u, 220u, 255u, 255u);

        GeometrySubmitMeta meta{};
        meta.texture = rhi::TextureHandle{1u};
        meta.sampler = rhi::SamplerHandle{1u};
        meta.pipeline = rhi::RenderPipelineHandle{1u};

        // Push outer clip [10..110) x [10..110) then inner clip [50..90) x [10..70) => [50..90) x [10..70).
        W10_CHECK(gfx.PushClipRect(rhi::Rect2D{10, 10, 100u, 100u}).IsOk());
        W10_CHECK(gfx.PushClipRect(rhi::Rect2D{50, 10, 40u, 60u}).IsOk());

        // Draw AA rounded rect spanning [20..100) x [20..100) under inner clip [50..90) x [10..70).
        W10_CHECK(painter.FillRoundedRectAA(Rect2(Vec2(20.0f, 20.0f), Vec2(80.0f, 80.0f)), 4.0f, fill).IsOk());
        // Draw horizontal dashed polyline y=40 from x=20..100 (dashes [20..30],[40..50],[60..70],[80..90]).
        const Vec2 hSeg[2] = {Vec2(20.0f, 40.0f), Vec2(100.0f, 40.0f)};
        W10_CHECK(painter.StrokeDashedPolyline(Span<const Vec2>(hSeg, 2u), false, 10.0f, 10.0f, 0.0f, stroke).IsOk());
        W10_CHECK(SubmitPainter2DToGraphics2D(painter, gfx, meta).IsOk());

        // Inside inner clip [50..90) x [20..70): covered; outside inner clip (x=30, y=40 or x=65, y=85): clipped!
        W10_CHECK(CountGraphics2DClippedPixelHits(gfx, 65.0, 40.0) >= 2u); // both rounded rect & dash hit
        W10_CHECK(CountGraphics2DClippedPixelHits(gfx, 25.0, 40.0) == 0u); // clipped on left
        W10_CHECK(CountGraphics2DClippedPixelHits(gfx, 65.0, 85.0) == 0u); // clipped on bottom
        W10_CHECK(CountGraphics2DClippedPixelHits(gfx, 95.0, 40.0) == 0u); // clipped on right

        // Pop inner clip -> outer clip [10..110) x [10..110) restored; new shape at (30, 80) is visible!
        W10_CHECK(gfx.PopClipRect().IsOk());
        W10_CHECK(gfx.ClipStackDepth() == 1u);
        W10_CHECK(painter.FillAnnularSector(Vec2(30.0f, 80.0f), 4.0f, 14.0f, 0.0f, kTwoPiF, fill, 16u).IsOk());
        W10_CHECK(SubmitPainter2DToGraphics2D(painter, gfx, meta).IsOk());
        W10_CHECK(CountGraphics2DClippedPixelHits(gfx, 39.0, 80.0) == 1u);

        // Zero-width clip becomes empty clip -> culls submission cleanly.
        W10_CHECK(gfx.PushClipRect(rhi::Rect2D{30, 30, 0u, 20u}).IsOk());
        W10_CHECK(gfx.CurrentClipState().empty);
        const size_t itemsBeforeZero = gfx.Items().Size();
        const uint32_t culledBeforeZero = gfx.CulledCount();
        W10_CHECK(painter.FillRoundedRectAA(Rect2(Vec2(20.0f, 20.0f), Vec2(40.0f, 40.0f)), 2.0f, fill).IsOk());
        W10_CHECK(SubmitPainter2DToGraphics2D(painter, gfx, meta).IsOk());
        W10_CHECK(gfx.Items().Size() == itemsBeforeZero && gfx.CulledCount() == culledBeforeZero + 1u);

        W10_CHECK(gfx.PopClipRect().IsOk());
        W10_CHECK(gfx.PopClipRect().IsOk());
        W10_CHECK(gfx.PopClipRect().IsErr());
    }

    // 2. Exhaustive NaN/Inf/degenerate guards across all 7 overlay facades + 128 -> 129 -> Clear -> Refill-128 cycle.
    {
        rhi::DeviceDesc desc{};
        desc.backend = rhi::BackendType::Null;
        desc.uploadRingBytes = 8u * 1024u * 1024u;
        auto devRes = rhi::NullDevice::Create(alloc, desc);
        W10_CHECK(devRes.IsOk());
        if (devRes.IsErr()) return;
        auto& dev = *devRes.Value();

        W10ScriptHost host{};
        Runtime2DApp app;
        W10_CHECK(InitApp(alloc, dev, host, app));

        // Exhaustive NaN/Inf/negative rejections across every overlay facade.
        W10_CHECK(EnqueueRuntimeRoundedRectAA(app, true, Rect2(Vec2(0.0f, 0.0f), Vec2(20.0f, 20.0f)), nanF,
                                              0xFFFFFFFFu)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeRoundedRectAA(app, true, Rect2(Vec2(0.0f, 0.0f), Vec2(20.0f, 20.0f)), -1.0f,
                                              0xFFFFFFFFu)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeRoundedRectAA(app, true, Rect2(Vec2(0.0f, 0.0f), Vec2(20.0f, 20.0f)), 4.0f,
                                              0xFFFFFFFFu, posInfF)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeStrokeRoundedRectAA(app, true, Rect2(Vec2(0.0f, 0.0f), Vec2(20.0f, 20.0f)), 4.0f,
                                                    nanF, 0xFFFFFFFFu)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeStrokeRoundedRectAA(app, true, Rect2(Vec2(0.0f, 0.0f), Vec2(20.0f, 20.0f)), 4.0f,
                                                    -2.0f, 0xFFFFFFFFu)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeAnnularSector(app, false, Vec2(10.0f, 10.0f), 4.0f, 12.0f, nanF, 1.0f, 0xFFFFFFFFu)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeAnnularSector(app, false, Vec2(10.0f, 10.0f), 4.0f, 12.0f, 0.0f, negInfF, 0xFFFFFFFFu)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeAnnularSector(app, false, Vec2(10.0f, 10.0f), 4.0f, 12.0f, 0.0f, kTwoPiF, 0xFFFFFFFFu,
                                              2u)
                      .IsErr()); // full circle < 3 segments rejected
        W10_CHECK(EnqueueRuntimeRadialCooldown(app, true, Vec2(10.0f, 10.0f), 4.0f, 12.0f, 0.5f, 0xFFFFFFFFu, posInfF)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeCubicBezier(app, false, Vec2(negInfF, 0.0f), Vec2(5.0f, 5.0f), Vec2(10.0f, 5.0f),
                                            Vec2(20.0f, 0.0f), 2.0f, 0xFFFFFFFFu)
                      .IsErr());
        const Vec2 nanPt[2] = {Vec2(0.0f, 0.0f), Vec2(nanF, 10.0f)};
        const Vec2 okPt[2] = {Vec2(0.0f, 0.0f), Vec2(40.0f, 0.0f)};
        W10_CHECK(EnqueueRuntimeDashedPolyline(app, false, Span<const Vec2>(nanPt, 2u), false, 8.0f, 4.0f, 0.0f, 2.0f,
                                               0xFFFFFFFFu)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeDashedPolyline(app, false, Span<const Vec2>(okPt, 2u), false, 8.0f, 4.0f, posInfF, 2.0f,
                                               0xFFFFFFFFu)
                      .IsErr());
        W10_CHECK(EnqueueRuntimeDashedPolyline(app, false, Span<const Vec2>(okPt, 2u), false, 8.0f, 4.0f, 0.0f, nanF,
                                               0xFFFFFFFFu)
                      .IsErr());
        NineSliceDesc badNs{};
        badNs.targetRect = Rect2(Vec2(10.0f, 10.0f), Vec2(40.0f, 40.0f));
        badNs.margins = NineSliceMargins{nanF, 4.0f, 4.0f, 4.0f};
        W10_CHECK(EnqueueRuntimeNineSlice(app, true, badNs, 0u).IsErr());
        badNs.margins = NineSliceMargins{-1.0f, 4.0f, 4.0f, 4.0f};
        W10_CHECK(EnqueueRuntimeNineSlice(app, true, badNs, 0u).IsErr());
        W10_CHECK(RuntimeProceduralOverlayCount(app) == 0u);

        // Fill 128 -> verify 129th fails on every facade -> Clear -> Refill 128 -> verify bit-identical stats!
        auto fill128 = [&]() noexcept {
            for (uint32_t i = 0u; i < 128u; ++i) {
                const float ox = 8.0f + static_cast<float>(i % 16u) * 36.0f;
                const float oy = 8.0f + static_cast<float>(i / 16u) * 36.0f;
                W10_CHECK(EnqueueRuntimeRoundedRectAA(app, (i & 1u) != 0u, Rect2(Vec2(ox, oy), Vec2(24.0f, 20.0f)),
                                                      4.0f, PackRGBA8(160u, 210u, 255u, 230u))
                              .IsOk());
            }
        };

        fill128();
        W10_CHECK(RuntimeProceduralOverlayCount(app) == 128u);
        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.RenderFrame().IsOk());
        const PainterStats statsPass1 = QueryRuntimeProceduralOverlayStats(app);
        W10_CHECK(statsPass1.commandCount == 128u && statsPass1.totalVertices > 0u && statsPass1.totalIndices > 0u);

        // 129th rejected across all 7 facades with OutOfCapacity.
        W10_CHECK(EnqueueRuntimeRoundedRectAA(app, true, Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, 10.0f)), 2.0f, 0xFFFFFFFFu)
                      .Code() == ErrorCode::OutOfCapacity);
        W10_CHECK(EnqueueRuntimeStrokeRoundedRectAA(app, true, Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, 10.0f)), 2.0f, 1.0f,
                                                    0xFFFFFFFFu)
                      .Code() == ErrorCode::OutOfCapacity);
        W10_CHECK(EnqueueRuntimeAnnularSector(app, false, Vec2(10.0f, 10.0f), 2.0f, 8.0f, 0.0f, 1.0f, 0xFFFFFFFFu)
                      .Code() == ErrorCode::OutOfCapacity);
        W10_CHECK(EnqueueRuntimeRadialCooldown(app, true, Vec2(10.0f, 10.0f), 2.0f, 8.0f, 0.5f, 0xFFFFFFFFu).Code() ==
                  ErrorCode::OutOfCapacity);
        W10_CHECK(EnqueueRuntimeCubicBezier(app, false, Vec2(0.0f, 0.0f), Vec2(4.0f, 4.0f), Vec2(8.0f, 4.0f),
                                            Vec2(12.0f, 0.0f), 2.0f, 0xFFFFFFFFu)
                      .Code() == ErrorCode::OutOfCapacity);
        W10_CHECK(EnqueueRuntimeDashedPolyline(app, false, Span<const Vec2>(okPt, 2u), false, 6.0f, 4.0f, 0.0f, 2.0f,
                                               0xFFFFFFFFu)
                      .Code() == ErrorCode::OutOfCapacity);
        NineSliceDesc okNs{};
        okNs.targetRect = Rect2(Vec2(0.0f, 0.0f), Vec2(24.0f, 24.0f));
        okNs.margins = NineSliceMargins{4.0f, 4.0f, 4.0f, 4.0f};
        W10_CHECK(EnqueueRuntimeNineSlice(app, true, okNs, 0u).Code() == ErrorCode::OutOfCapacity);
        W10_CHECK(RuntimeProceduralOverlayCount(app) == 128u);

        // Clear and refill 128 -> deterministic stats match pass 1!
        ClearRuntimeProceduralOverlays(app);
        W10_CHECK(RuntimeProceduralOverlayCount(app) == 0u);
        fill128();
        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.RenderFrame().IsOk());
        const PainterStats statsPass2 = QueryRuntimeProceduralOverlayStats(app);
        W10_CHECK(statsPass2.commandCount == statsPass1.commandCount &&
                  statsPass2.totalVertices == statsPass1.totalVertices &&
                  statsPass2.totalIndices == statsPass1.totalIndices &&
                  statsPass2.totalPayloadBytes == statsPass1.totalPayloadBytes);

        W10_CHECK(dev.WaitIdle().IsOk());
        app.Shutdown();
        W10_CHECK(dev.WaitIdle().IsOk());
        devRes.Value().Reset();
    }
}

// ---- CORE-30 K-D5: Runtime2D 4-Domain Clock Passthrough (TimeScale / Hitstop / ManualPause / HostBlocked Resume) ----
void TestCore30Kd5ClockDomainPassthrough(AllocatorContext alloc) noexcept {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto devRes = rhi::NullDevice::Create(alloc, desc);
    W10_CHECK(devRes.IsOk());
    if (devRes.IsErr()) return;
    auto& dev = *devRes.Value();

    W10ScriptHost host{};
    Runtime2DApp app;
    W10_CHECK(InitApp(alloc, dev, host, app));

    (void)host.SpawnSpriteEntity(301u, 0.0f, 10.0f);
    (void)host.SpawnSpriteEntity(302u, 0.0f, 40.0f);
    W10_CHECK(dev.WaitIdle().IsOk());
    W10_CHECK(app.StepFixedTicks(1u).IsOk());
    W10_CHECK(dev.WaitIdle().IsOk());
    W10_CHECK(app.StepFixedTicks(1u).IsOk());

    const auto kWorldX = ResolveRuntimePresentationPropertyKey(app, 1u, 301u, 801u, 1u);
    const auto kUiX = ResolveRuntimePresentationPropertyKey(app, 1u, 302u, 802u, 1u);
    W10_CHECK(kWorldX.IsOk() && kUiX.IsOk());

    // WorldVisual tween: 0 -> 1000 over 1.0s (1000 units/sec)
    tween::TweenSequencePlan worldSeq(alloc, tween::TimeDomain::WorldVisual);
    W10_CHECK(worldSeq.Append(tween::TweenSegmentSpec::FromTo(
                                  kWorldX.Value(), tween::PropertyValue::Scalar(0.0f),
                                  tween::PropertyValue::Scalar(1000.0f), tween::MillisecondsToNs(1000)))
                  .IsOk());
    W10_CHECK(worldSeq.Seal().IsOk());

    // UiUnscaled tween: 0 -> 1000 over 1.0s (1000 units/sec)
    tween::TweenSequencePlan uiSeq(alloc, tween::TimeDomain::UiUnscaled);
    W10_CHECK(uiSeq.Append(tween::TweenSegmentSpec::FromTo(
                               kUiX.Value(), tween::PropertyValue::Scalar(0.0f),
                               tween::PropertyValue::Scalar(1000.0f), tween::MillisecondsToNs(1000)))
                  .IsOk());
    W10_CHECK(uiSeq.Seal().IsOk());

    tween::SubmitOptions opts{};
    opts.conflictPolicy = tween::ConflictPolicy::Replace;
    W10_CHECK(SubmitRuntimeTweenSequence(app, worldSeq, opts).IsOk());
    W10_CHECK(SubmitRuntimeTweenSequence(app, uiSeq, opts).IsOk());

    // Frame 0 activates start phase (P10 §4).
    W10_CHECK(dev.WaitIdle().IsOk());
    W10_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());

    PresentationSpriteSnapshot sw{}, su{};
    auto sampleBoth = [&]() noexcept {
        W10_CHECK(app.InspectPresentationSprite(1u, 301u, 100u, sw));
        W10_CHECK(app.InspectPresentationSprite(1u, 302u, 100u, su));
    };
    sampleBoth();
    const float w0 = sw.worldTransform.m02;
    const float u0 = su.worldTransform.m02;

    // 1. Slow-mo 0.5x for 6 frames (0.10s real): World advances +50, UI advances +100!
    W10_CHECK(app.SetGameplayTimeScale(0.5).IsOk());
    for (uint32_t f = 0u; f < 6u; ++f) {
        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
        W10_CHECK(fabsf(app.CurrentClockState().visualDt - static_cast<float>(0.5 / 60.0)) < 1e-4f);
        W10_CHECK(fabsf(app.CurrentClockState().uiUnscaledDt - static_cast<float>(1.0 / 60.0)) < 1e-4f);
    }
    sampleBoth();
    const float wAfterSlow = sw.worldTransform.m02;
    const float uAfterSlow = su.worldTransform.m02;
    W10_CHECK(fabsf((wAfterSlow - w0) - 50.0f) < 1.0f);
    W10_CHECK(fabsf((uAfterSlow - u0) - 100.0f) < 1.0f);

    // 2. Hitstop 0.10s (2 x 0.05s real frames): World MUST stay frozen (+0), UI MUST advance (+100)!
    W10_CHECK(app.SetGameplayTimeScale(1.0).IsOk());
    W10_CHECK(app.TriggerGameplayHitstop(0.10, RuntimeHitstopPolicy::Replace).IsOk());
    const auto telBeforeHitstop = QueryRuntimePresentationTelemetry(app);
    for (uint32_t f = 0u; f < 2u; ++f) {
        W10_CHECK(dev.WaitIdle().IsOk());
        W10_CHECK(app.AdvanceFrame(0.05).IsOk());
        W10_CHECK(app.CurrentClockState().visualDt == 0.0f);
        W10_CHECK(fabsf(app.CurrentClockState().uiUnscaledDt - 0.05f) < 1e-4f);
    }
    const auto telAfterHitstop = QueryRuntimePresentationTelemetry(app);
    sampleBoth();
    W10_CHECK(telAfterHitstop.worldVisualAdvances == telBeforeHitstop.worldVisualAdvances);
    W10_CHECK(telAfterHitstop.uiUnscaledAdvances == telBeforeHitstop.uiUnscaledAdvances + 2u);
    W10_CHECK(fabsf(sw.worldTransform.m02 - wAfterSlow) < 0.01f);
    W10_CHECK(fabsf((su.worldTransform.m02 - uAfterSlow) - 100.0f) < 1.0f);
    const float uAfterHitstop = su.worldTransform.m02;

    // 3. Host-blocked (backgrounded) + 5.0s resume first foreground frame:
    //    BOTH World and UI MUST stay frozen (0.0s), NEVER leaking 5.0s background time into UI!
    W10_CHECK(app.SetSuspendReason(HostSuspendReason::Hidden, true, 1000u).IsOk());
    const auto telBeforeBlock = QueryRuntimePresentationTelemetry(app);
    W10_CHECK(dev.WaitIdle().IsOk());
    W10_CHECK(app.AdvanceFrame(0.05).IsOk());
    W10_CHECK(app.CurrentClockState().visualDt == 0.0f);
    W10_CHECK(app.CurrentClockState().uiUnscaledDt == 0.0f);
    sampleBoth();
    W10_CHECK(fabsf(sw.worldTransform.m02 - wAfterSlow) < 0.01f);
    W10_CHECK(fabsf(su.worldTransform.m02 - uAfterHitstop) < 0.01f);

    // Unblock and feed huge 5.0s background resume frame -> baseline reset suppresses BOTH visual & UI!
    W10_CHECK(app.SetSuspendReason(HostSuspendReason::Hidden, false, 5001000u).IsOk());
    W10_CHECK(dev.WaitIdle().IsOk());
    W10_CHECK(app.AdvanceFrame(5.0).IsOk());
    const auto telAfterHostResume = QueryRuntimePresentationTelemetry(app);
    W10_CHECK(app.CurrentClockState().visualDt == 0.0f);
    W10_CHECK(app.CurrentClockState().uiUnscaledDt == 0.0f);
    W10_CHECK(telAfterHostResume.worldVisualAdvances == telBeforeBlock.worldVisualAdvances);
    W10_CHECK(telAfterHostResume.uiUnscaledAdvances == telBeforeBlock.uiUnscaledAdvances);
    sampleBoth();
    W10_CHECK(fabsf(sw.worldTransform.m02 - wAfterSlow) < 0.01f);
    W10_CHECK(fabsf(su.worldTransform.m02 - uAfterHitstop) < 0.01f);

    // 4. Subsequent normal foreground frame (0.05s) resumes BOTH World (+50) and UI (+50) cleanly!
    W10_CHECK(dev.WaitIdle().IsOk());
    W10_CHECK(app.AdvanceFrame(0.05).IsOk());
    const auto telAfterCleanResume = QueryRuntimePresentationTelemetry(app);
    W10_CHECK(fabsf(app.CurrentClockState().visualDt - 0.05f) < 1e-4f);
    W10_CHECK(fabsf(app.CurrentClockState().uiUnscaledDt - 0.05f) < 1e-4f);
    W10_CHECK(telAfterCleanResume.worldVisualAdvances == telBeforeBlock.worldVisualAdvances + 1u);
    W10_CHECK(telAfterCleanResume.uiUnscaledAdvances == telBeforeBlock.uiUnscaledAdvances + 1u);
    sampleBoth();
    W10_CHECK(fabsf((sw.worldTransform.m02 - wAfterSlow) - 50.0f) < 1.0f);
    W10_CHECK(fabsf((su.worldTransform.m02 - uAfterHitstop) - 50.0f) < 1.0f);

    W10_CHECK(dev.WaitIdle().IsOk());
    app.Shutdown();
    W10_CHECK(dev.WaitIdle().IsOk());
    devRes.Value().Reset();
}

} // namespace

int main() {
    HeapAllocator heap;
    const AllocatorContext alloc = heap.Context();

    TestRuntimeTweenScriptAndComposedDispatch(alloc);
    TestRuntimePainterProceduralOverlaysAndGraphics2D(alloc);
    TestCore39GeometryCoverageAndClipping(alloc);
    TestCore39DegenerateInputsAndOverlayCapacity(alloc);
    TestCore39GeometryCacheAndSteadyStateAllocations();
    TestTweenZeroDurationNanInfAndControlGuards(alloc);
    TestPainter2DNanInfClipAndCapacityBoundary(alloc);
    TestCore30Kd5ClockDomainPassthrough(alloc);

    W10_CHECK(heap.ActiveCount() == 0u);
    W10_CHECK(heap.ActiveBytes() == 0u);
    W10_CHECK(heap.InvalidDeallocationCount() == 0u);

    if (g_failures != 0) {
        fprintf(stderr, "FAIL test_tween_painter_w10: %d failure(s) (activeBlocks=%llu activeBytes=%llu)\n", g_failures,
                static_cast<unsigned long long>(heap.ActiveCount()),
                static_cast<unsigned long long>(heap.ActiveBytes()));
        return 1;
    }
    puts("PASS test_tween_painter_w10 (8/8 suites: composed tween + zero-duration/NaN/Inf/controls + Painter2D overlays/clip/128-129 + CORE-39 zero-alloc/cache + CORE-30 K-D5, 0 leaks)");
    return 0;
}
