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

} // namespace

int main() {
    HeapAllocator heap;
    const AllocatorContext alloc = heap.Context();

    TestRuntimeTweenScriptAndComposedDispatch(alloc);
    TestRuntimePainterProceduralOverlaysAndGraphics2D(alloc);

    W10_CHECK(heap.ActiveCount() == 0u);
    W10_CHECK(heap.ActiveBytes() == 0u);
    W10_CHECK(heap.InvalidDeallocationCount() == 0u);

    if (g_failures != 0) {
        fprintf(stderr, "FAIL test_tween_painter_w10: %d failure(s) (activeBlocks=%llu activeBytes=%llu)\n", g_failures,
                static_cast<unsigned long long>(heap.ActiveCount()),
                static_cast<unsigned long long>(heap.ActiveBytes()));
        return 1;
    }
    puts("PASS test_tween_painter_w10 (composed tween + cubic-bezier + yoyo/reverse + Painter2D overlays, 0 leaks)");
    return 0;
}
