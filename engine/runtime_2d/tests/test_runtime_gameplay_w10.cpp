// Wave 10 Runtime2D Gameplay Integration & Transaction Regression Test:
// - Live SceneWorld 2D spatial queries via IScriptWorldContext:
//   QueryEntitiesInRect, QueryEntitiesInRadius, FindNearestEntity
//   (canonical UUID ordering & tie-breaking, bounded truncation, kind/tag/exclusion/bounds filters,
//    NaN/Inf/negative radius fail-closed rejection with unmodified caller output span)
// - Live Camera2D gameplay feel controls via IScriptWorldContext:
//   AddCameraTrauma, ConfigureCameraShake, ConfigureCameraFollowDeadzone,
//   SetCameraWorldBounds, SetCameraPixelSnap, ResetCameraShake
//   (trauma shake visual isolation, reduced motion, zero-dt & paused invariance,
//    zoom + bounds clamping with shake, pixel-perfect snapping without mutating authoritative fixed state,
//    pre- and post-FixedSimulate failed-step rollback, Restart/LoadLevel reset, Shutdown zero-leak cleanup)
// Strictly zero-STL (ADR-0012).

#include <float.h>
#include <math.h>
#include <new>
#include <stdio.h>
#include <string.h>

#include "backends/null/null_device.hpp"
#include "kernel.hpp"
#include "memory/allocator.hpp"
#include "runtime_app.hpp"
#include "script_world_api.hpp"

namespace {

using namespace nova;
using namespace nova::runtime2d;

#define CHECK(expr)                                                     \
    do {                                                                \
        if (!(expr)) {                                                  \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);     \
            return false;                                               \
        }                                                               \
    } while (false)

#define OK(expr)                                                                                             \
    do {                                                                                                     \
        auto _r = (expr);                                                                                    \
        if (_r.IsErr()) {                                                                                    \
            const Error& _e = _r.GetError();                                                                 \
            fprintf(stderr, "FAIL line %d: %s (code=%u %.*s)\n", __LINE__, #expr,                            \
                    static_cast<unsigned>(_e.code), static_cast<int>(_e.message.Size()), _e.message.Data()); \
            return false;                                                                                    \
        }                                                                                                    \
    } while (false)

[[nodiscard]] bool NearF(float a, float b, float eps = 1e-3f) noexcept {
    return fabsf(a - b) <= eps;
}

[[nodiscard]] float MakeQuietNaN() noexcept {
    uint32_t bits = 0x7FC00000u;
    float f = 0.0f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

[[nodiscard]] float MakePosInf() noexcept {
    uint32_t bits = 0x7F800000u;
    float f = 0.0f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

constexpr ScriptEntityUuid kUuidAlpha{0u, 10u};
constexpr ScriptEntityUuid kUuidBeta{0u, 20u};
constexpr ScriptEntityUuid kUuidGamma{0u, 30u};
constexpr ScriptEntityUuid kUuidDelta{0u, 40u};
constexpr ScriptEntityUuid kUuidChild{0u, 50u};
constexpr ScriptEntityUuid kUuidPlayer{1u, 100u};

struct VisibilityFaultCtx {
    bool failNext = false;
};

Result<void> VisibilityFaultHook(void* raw, uint64_t, uint32_t) noexcept {
    auto* ctx = static_cast<VisibilityFaultCtx*>(raw);
    if (ctx != nullptr && ctx->failNext) {
        ctx->failNext = false;
        return Result<void>::Failure(
            Error{ErrorCode::InternalError, StringView("W10.Test"), StringView("injected StagePostUpdate failure"), 1u});
    }
    return Result<void>::Success();
}

struct GameplayW10ScriptHost final : IScriptHost2D {
    enum class Mode : uint8_t {
        Idle = 0u,
        VerifySpatialQueries,
        TriggerShakeAndTrauma,
        ConfigureReducedMotionAndTrauma,
        ResetShakeOnly,
        ConfigureDeadzoneFollowEntity,
        MovePlayerInsideDeadzone,
        MovePlayerOutsideDeadzone,
        TeleportFollowToPlayer,
        DisableFollowAndSetPos,
        ApplyBoundsAndEdgePos,
        SetZoomOnly,
        ApplyTinyBounds,
        DisableBoundsAndSetFractionalPixelSnap,
        DisablePixelSnap,
        MutateCameraThenFailInScript,
        MutateCameraForPostUpdateRollback,
        InvalidTraumaNaN,
        InvalidTraumaNegative,
        InvalidShakeFreqZero,
        InvalidBoundsNegative,
        InvalidPixelSnapNegative,
        InvalidFollowNegativeDeadzone,
        ResetConfiguresBoundsAndPixelSnap,
        SetTimeScaleAndHitstop,
        SetTimeScaleAndHitstopWithCameraAndHaptics,
        SetTimeScaleAndHitstopThenScriptFail,
        InvalidTimeScaleNaN,
        InvalidTimeScaleNegative,
        InvalidTimeScaleOverMax,
        InvalidHitstopNaN,
        InvalidHitstopNegative,
        InvalidHitstopOverMax,
    };

    Mode mode = Mode::Idle;
    bool configureResetCameraFeel = false;
    bool spatialPassed = false;
    float targetZoom = 1.0f;
    Vec2 targetPos{};
    float pixelSnapPpu = 16.0f;
    float reqTimeScale = 0.5f;
    float reqHitstopSec = 0.100f;
    ScriptCameraSnapshot inStepObservedCam{};
    IScriptWorldContext* escapedCtxForUnboundTest = nullptr;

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
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x57313047414D4531); }
    bool SupportsWorldContext() const noexcept override { return true; }

    Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
        // Spawn entities intentionally in non-UUID order to prove canonical UUID sorting & tie-breaking!
        // Gamma (uuid 30) and Beta (uuid 20) are placed at the EXACT same distance (10.0) from origin (100, 100):
        //   Gamma at (110, 100), Beta at (90, 100). Beta (uuid 20) must win tie-breaking!
        // Alpha (uuid 10) at (150, 100) with wide bounds (width=60, height=20) so bounds reach x=120..180!
        // Delta (uuid 40) at (500, 500), kind=2, flags=0x4.
        // Child (uuid 50) parented to Gamma (110, 100) with local (0, 5) -> world (110, 105) (closest to (110, 106)!).
        // Player (uuid 1:100) at (320, 192).
        auto spawnOne = [&](ScriptEntityUuid id, ScriptEntityUuid parent, float x, float y, float w, float h,
                            uint32_t kind, uint32_t flags) noexcept -> Result<void> {
            ScriptSpawnEntityDesc d{};
            d.uuid = id;
            d.parentUuid = parent;
            d.kind = kind;
            d.flags = flags;
            d.local = ScriptTransform2D{x, y, 0.0f, 1.0f, 1.0f};
            d.width = w;
            d.height = h;
            return world.QueueSpawnEntity(d);
        };

        Result<void> r = spawnOne(kUuidDelta, {}, 500.0f, 500.0f, 20.0f, 20.0f, 2u, 0x4u);
        if (r.IsOk()) r = spawnOne(kUuidGamma, {}, 110.0f, 100.0f, 10.0f, 10.0f, 1u, 0x1u);
        if (r.IsOk()) r = spawnOne(kUuidAlpha, {}, 150.0f, 100.0f, 60.0f, 20.0f, 1u, 0x2u);
        if (r.IsOk()) r = spawnOne(kUuidBeta, {}, 90.0f, 100.0f, 10.0f, 10.0f, 1u, 0x3u);
        if (r.IsOk()) r = spawnOne(kUuidChild, kUuidGamma, 0.0f, 5.0f, 8.0f, 8.0f, 3u, 0x1u);
        if (r.IsOk()) r = spawnOne(kUuidPlayer, {}, 320.0f, 192.0f, 16.0f, 16.0f, 9u, 0x8u);
        if (r.IsErr()) {
            return r;
        }

        if (configureResetCameraFeel) {
            r = world.SetCameraWorldBounds(Rect2(Vec2(0.0f, 0.0f), Vec2(1000.0f, 600.0f)), true);
            if (r.IsOk()) {
                r = world.SetCameraPixelSnap(true, 8.0f);
            }
        }
        return r;
    }

    bool RunSpatialChecks(const IScriptWorldContext& world) noexcept {
        const float qnan = MakeQuietNaN();
        const float pinf = MakePosInf();

        // 1. Rect query covering [80, 130] x [90, 115]:
        // Matches: Alpha (bounds [120, 180] overlaps [80, 130]!), Beta (90, 100), Gamma (110, 100), Child (110, 105).
        // Canonical UUID order MUST be: Alpha (10), Beta (20), Gamma (30), Child (50)!
        ScriptEntityRef refs[8]{};
        const Rect2 queryRect(Vec2(80.0f, 90.0f), Vec2(50.0f, 25.0f));
        const Result<ScriptSpatialQueryResult> rectRes =
            world.QueryEntitiesInRect(queryRect, Span<ScriptEntityRef>(refs, 8u));
        CHECK(rectRes.IsOk());
        CHECK(rectRes.Value().written == 4u);
        CHECK(rectRes.Value().totalMatched == 4u);
        CHECK(!rectRes.Value().truncated);

        // 2. PositionOnly rect query on same rect excludes Alpha (position x=150 > 130):
        // Matches Beta (20), Gamma (30), Child (50) in canonical order.
        ScriptSpatialQueryFilter posOnly{};
        posOnly.boundsMode = ScriptSpatialBoundsMode::PositionOnly;
        ScriptEntityRef posRefs[8]{};
        const Result<ScriptSpatialQueryResult> posRectRes =
            world.QueryEntitiesInRect(queryRect, Span<ScriptEntityRef>(posRefs, 8u), posOnly);
        CHECK(posRectRes.IsOk());
        CHECK(posRectRes.Value().written == 3u);
        CHECK(posRectRes.Value().totalMatched == 3u);
        CHECK(!posRectRes.Value().truncated);
        // Since Alpha (10) was first in `refs`, refs[1..3] must exactly equal posRefs[0..2]!
        CHECK(posRefs[0] == refs[1]);
        CHECK(posRefs[1] == refs[2]);
        CHECK(posRefs[2] == refs[3]);

        // 3. Bounded truncation: buffer size 2 on 4 matches returns first 2 canonical UUIDs (Alpha, Beta) & truncated=true!
        ScriptEntityRef truncRefs[2]{};
        const Result<ScriptSpatialQueryResult> truncRes =
            world.QueryEntitiesInRect(queryRect, Span<ScriptEntityRef>(truncRefs, 2u));
        CHECK(truncRes.IsOk());
        CHECK(truncRes.Value().written == 2u);
        CHECK(truncRes.Value().totalMatched == 4u);
        CHECK(truncRes.Value().truncated);
        CHECK(truncRefs[0] == refs[0]);
        CHECK(truncRefs[1] == refs[1]);

        // 4. Counting-only query (empty output span) reports totalMatched & truncated accurately.
        const Result<ScriptSpatialQueryResult> countOnly = world.QueryEntitiesInRect(queryRect, Span<ScriptEntityRef>{});
        CHECK(countOnly.IsOk());
        CHECK(countOnly.Value().written == 0u);
        CHECK(countOnly.Value().totalMatched == 4u);
        CHECK(countOnly.Value().truncated);

        // 5. Filter by kind & tagMask & fail-closed layerMask == 0:
        ScriptSpatialQueryFilter kindFilter{};
        kindFilter.filterKind = true;
        kindFilter.requiredKind = 3u; // Child only
        ScriptEntityRef kindRefs[4]{};
        const Result<ScriptSpatialQueryResult> kindRes =
            world.QueryEntitiesInRect(queryRect, Span<ScriptEntityRef>(kindRefs, 4u), kindFilter);
        CHECK(kindRes.IsOk() && kindRes.Value().written == 1u && kindRefs[0] == refs[3]);

        ScriptSpatialQueryFilter tagFilter{};
        tagFilter.tagMask = 0x2u; // Alpha (0x2) and Beta (0x3)
        ScriptEntityRef tagRefs[4]{};
        const Result<ScriptSpatialQueryResult> tagRes =
            world.QueryEntitiesInRect(queryRect, Span<ScriptEntityRef>(tagRefs, 4u), tagFilter);
        CHECK(tagRes.IsOk() && tagRes.Value().written == 2u && tagRefs[0] == refs[0] && tagRefs[1] == refs[1]);

        ScriptSpatialQueryFilter zeroLayer{};
        zeroLayer.layerMask = 0u;
        const Result<ScriptSpatialQueryResult> zeroLayerRes =
            world.QueryEntitiesInRect(queryRect, Span<ScriptEntityRef>(tagRefs, 4u), zeroLayer);
        CHECK(zeroLayerRes.IsOk() && zeroLayerRes.Value().written == 0u && zeroLayerRes.Value().totalMatched == 0u);

        // 6. Radius query around (100, 100), radius = 10.5 (PositionOnly):
        // Beta at (90,100) dist=10, Gamma at (110,100) dist=10 -> both match!
        // Child at (110,105) dist=sqrt(125)=11.18 > 10.5 -> excluded!
        ScriptEntityRef radRefs[4]{};
        const Result<ScriptSpatialQueryResult> radRes =
            world.QueryEntitiesInRadius(Vec2(100.0f, 100.0f), 10.5f, Span<ScriptEntityRef>(radRefs, 4u), posOnly);
        CHECK(radRes.IsOk() && radRes.Value().written == 2u && radRes.Value().totalMatched == 2u);
        CHECK(radRefs[0] == refs[1]); // Beta (20)
        CHECK(radRefs[1] == refs[2]); // Gamma (30)

        // Radius query around (100, 100), radius = 21.0 with EntityBounds:
        // Alpha bounds are [120..180, 90..110], closest point to (100,100) is (120,100), dist=20 <= 21 -> INCLUDED!
        ScriptSpatialQueryFilter boundsOnly{};
        boundsOnly.boundsMode = ScriptSpatialBoundsMode::EntityBounds;
        ScriptEntityRef radBoundsRefs[8]{};
        const Result<ScriptSpatialQueryResult> radBoundsRes =
            world.QueryEntitiesInRadius(Vec2(100.0f, 100.0f), 21.0f, Span<ScriptEntityRef>(radBoundsRefs, 8u),
                                        boundsOnly);
        CHECK(radBoundsRes.IsOk() && radBoundsRes.Value().written == 4u);
        CHECK(radBoundsRefs[0] == refs[0]); // Alpha (10)

        // 7. FindNearestEntity canonical UUID tie-breaking!
        // Origin (100, 100): Beta (20) at (90, 100) and Gamma (30) at (110, 100) are BOTH at distSq == 100.0f.
        // Beta (uuid 20 < uuid 30) MUST win!
        const Result<Optional<ScriptNearestEntityMatch>> nearestTie = world.FindNearestEntity(Vec2(100.0f, 100.0f));
        CHECK(nearestTie.IsOk() && nearestTie.Value().HasValue());
        CHECK(nearestTie.Value().Value().uuid == kUuidBeta);
        CHECK(NearF(nearestTie.Value().Value().distanceSquared, 100.0f, 1e-2f));
        CHECK(NearF(nearestTie.Value().Value().worldPosition.x, 90.0f));
        CHECK(NearF(nearestTie.Value().Value().worldPosition.y, 100.0f));

        // Exclude Beta by UUID -> Gamma (uuid 30) must now be nearest at exact distSq == 100.0f!
        ScriptSpatialQueryFilter exclBeta{};
        exclBeta.excludeUuid = kUuidBeta;
        const Result<Optional<ScriptNearestEntityMatch>> nearestNoBeta =
            world.FindNearestEntity(Vec2(100.0f, 100.0f), exclBeta);
        CHECK(nearestNoBeta.IsOk() && nearestNoBeta.Value().HasValue());
        CHECK(nearestNoBeta.Value().Value().uuid == kUuidGamma);

        // Exclude BOTH Beta (by UUID) and Gamma (by ref) -> Child at (110, 105) distSq=125 must be nearest!
        ScriptSpatialQueryFilter exclBoth{};
        exclBoth.excludeUuid = kUuidBeta;
        exclBoth.excludeRef = nearestNoBeta.Value().Value().ref;
        const Result<Optional<ScriptNearestEntityMatch>> nearestChild =
            world.FindNearestEntity(Vec2(100.0f, 100.0f), exclBoth);
        CHECK(nearestChild.IsOk() && nearestChild.Value().HasValue());
        CHECK(nearestChild.Value().Value().uuid == kUuidChild);
        CHECK(NearF(nearestChild.Value().Value().worldPosition.x, 110.0f));
        CHECK(NearF(nearestChild.Value().Value().worldPosition.y, 105.0f));

        // Bounded maxRadius miss returns empty Optional (Ok, !HasValue):
        const Result<Optional<ScriptNearestEntityMatch>> missNearest =
            world.FindNearestEntity(Vec2(100.0f, 100.0f), 5.0f);
        CHECK(missNearest.IsOk() && !missNearest.Value().HasValue());

        // Stale worldKey in excludeRef fails closed with StaleLease!
        ScriptSpatialQueryFilter staleExcl{};
        staleExcl.excludeRef = ScriptEntityRef{999999u, refs[0].handleRaw};
        CHECK(world.FindNearestEntity(Vec2(100.0f, 100.0f), staleExcl).Code() == ErrorCode::StaleLease);

        // 8. NaN / Inf / negative radius fail-closed rejection (must leave outRefs completely unmodified!)
        const ScriptEntityRef sentinel{0xABCDu, 0x1234u};
        ScriptEntityRef guardBuf[2] = {sentinel, sentinel};
        const Span<ScriptEntityRef> guardSpan(guardBuf, 2u);

        CHECK(world.QueryEntitiesInRect(Rect2(Vec2(qnan, 0.0f), Vec2(10.0f, 10.0f)), guardSpan).Code() ==
              ErrorCode::InvalidArgument);
        CHECK(world.QueryEntitiesInRect(Rect2(Vec2(0.0f, 0.0f), Vec2(-5.0f, 10.0f)), guardSpan).Code() ==
              ErrorCode::InvalidArgument);
        CHECK(world.QueryEntitiesInRect(Rect2(Vec2(0.0f, 0.0f), Vec2(pinf, 10.0f)), guardSpan).Code() ==
              ErrorCode::InvalidArgument);
        CHECK(world.QueryEntitiesInRadius(Vec2(qnan, 0.0f), 10.0f, guardSpan).Code() == ErrorCode::InvalidArgument);
        CHECK(world.QueryEntitiesInRadius(Vec2(0.0f, pinf), 10.0f, guardSpan).Code() == ErrorCode::InvalidArgument);
        CHECK(world.QueryEntitiesInRadius(Vec2(0.0f, 0.0f), -0.001f, guardSpan).Code() == ErrorCode::InvalidArgument);
        CHECK(world.QueryEntitiesInRadius(Vec2(0.0f, 0.0f), qnan, guardSpan).Code() == ErrorCode::InvalidArgument);
        CHECK(world.QueryEntitiesInRadius(Vec2(0.0f, 0.0f), pinf, guardSpan).Code() == ErrorCode::InvalidArgument);
        // Invalid boundsMode enum fails closed without mutating outRefs; nullptr Span normalizes to 0-cap counting query.
        ScriptSpatialQueryFilter badBoundsMode{};
        badBoundsMode.boundsMode = static_cast<ScriptSpatialBoundsMode>(99u);
        CHECK(world.QueryEntitiesInRadius(Vec2(100.0f, 100.0f), 10.0f, guardSpan, badBoundsMode).Code() ==
              ErrorCode::InvalidArgument);
        const Result<ScriptSpatialQueryResult> nullSpanCount =
            world.QueryEntitiesInRadius(Vec2(100.0f, 100.0f), 10.5f, Span<ScriptEntityRef>(nullptr, 2u), posOnly);
        CHECK(nullSpanCount.IsOk() && nullSpanCount.Value().written == 0u && nullSpanCount.Value().totalMatched == 2u &&
              nullSpanCount.Value().truncated);
        CHECK(world.FindNearestEntity(Vec2(qnan, 0.0f)).Code() == ErrorCode::InvalidArgument);
        CHECK(world.FindNearestEntity(Vec2(0.0f, pinf)).Code() == ErrorCode::InvalidArgument);
        CHECK(world.FindNearestEntity(Vec2(0.0f, 0.0f), -1.0f).Code() == ErrorCode::InvalidArgument);
        CHECK(world.FindNearestEntity(Vec2(0.0f, 0.0f), qnan).Code() == ErrorCode::InvalidArgument);
        CHECK(world.FindNearestEntity(Vec2(0.0f, 0.0f), pinf).Code() == ErrorCode::InvalidArgument);

        // Verify caller's output buffer was NEVER modified on any failed query!
        CHECK(guardBuf[0] == sentinel && guardBuf[1] == sentinel);
        return true;
    }

    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        escapedCtxForUnboundTest = &world;
        inStepObservedCam = world.QueryCameraSnapshot();
        const Mode active = mode;
        mode = Mode::Idle;

        switch (active) {
            case Mode::Idle:
                return Result<void>::Success();

            case Mode::VerifySpatialQueries:
                spatialPassed = RunSpatialChecks(world);
                return spatialPassed
                           ? Result<void>::Success()
                           : Result<void>::Failure(
                                 Error{ErrorCode::InternalError, StringView("W10.Test"),
                                       StringView("spatial query assertions failed"), 1u});

            case Mode::TriggerShakeAndTrauma: {
                ScriptCameraShakeConfig sc{};
                sc.maxOffsetX = 24.0f;
                sc.maxOffsetY = 18.0f;
                sc.maxRotationRadians = 0.08f;
                sc.traumaDecayPerSecond = 2.0f;
                sc.frequencyHz = 20.0f;
                sc.reducedMotion = false;
                sc.traumaCurve = ScriptCameraTraumaCurve::Quadratic;
                Result<void> r = world.ConfigureCameraShake(sc);
                if (r.IsOk()) {
                    r = world.AddCameraTrauma(0.8f, 42u);
                }
                return r;
            }

            case Mode::ConfigureReducedMotionAndTrauma: {
                ScriptCameraShakeConfig sc{};
                sc.maxOffsetX = 24.0f;
                sc.maxOffsetY = 18.0f;
                sc.maxRotationRadians = 0.08f;
                sc.traumaDecayPerSecond = 2.0f;
                sc.frequencyHz = 20.0f;
                sc.reducedMotion = true;
                sc.traumaCurve = ScriptCameraTraumaCurve::Cubic;
                Result<void> r = world.ConfigureCameraShake(sc);
                if (r.IsOk()) {
                    r = world.AddCameraTrauma(0.9f, 42u);
                }
                return r;
            }

            case Mode::ResetShakeOnly:
                return world.ResetCameraShake(7u);

            case Mode::ConfigureDeadzoneFollowEntity: {
                ScriptCameraFollowDeadzoneConfig fc{};
                fc.enabled = true;
                fc.dampingTauSeconds = 0.1f;
                fc.deadzoneHalfSize = Vec2(40.0f, 30.0f);
                fc.deadzoneSoftness = 8.0f;
                fc.lookaheadTime = 0.0f;
                fc.targetEntityUuid = kUuidPlayer;
                fc.teleportImmediate = true;
                return world.ConfigureCameraFollowDeadzone(fc);
            }

            case Mode::MovePlayerInsideDeadzone:
                return world.QueueSetLocalTransformByUuid(kUuidPlayer, ScriptTransform2D{345.0f, 205.0f, 0.0f, 1.0f, 1.0f});

            case Mode::MovePlayerOutsideDeadzone:
                return world.QueueSetLocalTransformByUuid(kUuidPlayer, ScriptTransform2D{460.0f, 260.0f, 0.0f, 1.0f, 1.0f});

            case Mode::TeleportFollowToPlayer: {
                ScriptCameraFollowDeadzoneConfig fc{};
                fc.enabled = true;
                fc.dampingTauSeconds = 0.1f;
                fc.deadzoneHalfSize = Vec2(40.0f, 30.0f);
                fc.targetEntityUuid = kUuidPlayer;
                fc.teleportImmediate = true;
                return world.ConfigureCameraFollowDeadzone(fc);
            }

            case Mode::DisableFollowAndSetPos: {
                ScriptCameraFollowDeadzoneConfig fc{};
                fc.enabled = false;
                Result<void> r = world.ConfigureCameraFollowDeadzone(fc);
                if (r.IsOk()) {
                    ScriptCameraRequest req{};
                    req.x = targetPos.x;
                    req.y = targetPos.y;
                    req.zoom = targetZoom;
                    req.setPosition = true;
                    req.setZoom = true;
                    req.snapImmediate = true;
                    r = world.StageCameraRequest(req);
                }
                return r;
            }

            case Mode::ApplyBoundsAndEdgePos: {
                Result<void> r = world.SetCameraWorldBounds(Rect2(Vec2(0.0f, 0.0f), Vec2(1000.0f, 600.0f)), true);
                if (r.IsOk()) {
                    ScriptCameraRequest req{};
                    req.x = 950.0f;
                    req.y = 550.0f;
                    req.zoom = 1.0f;
                    req.setPosition = true;
                    req.setZoom = true;
                    req.snapImmediate = true;
                    r = world.StageCameraRequest(req);
                }
                if (r.IsOk()) {
                    ScriptCameraShakeConfig sc{};
                    sc.maxOffsetX = 120.0f;
                    sc.maxOffsetY = 120.0f;
                    sc.maxRotationRadians = 0.0f;
                    sc.traumaDecayPerSecond = 0.5f;
                    sc.frequencyHz = 12.0f;
                    sc.reducedMotion = false;
                    r = world.ConfigureCameraShake(sc);
                }
                if (r.IsOk()) {
                    r = world.AddCameraTrauma(1.0f, 101u);
                }
                return r;
            }

            case Mode::SetZoomOnly: {
                ScriptCameraRequest req{};
                req.zoom = targetZoom;
                req.setZoom = true;
                req.snapImmediate = true;
                Result<void> r = world.StageCameraRequest(req);
                if (r.IsOk()) {
                    r = world.ResetCameraShake(1u);
                }
                return r;
            }

            case Mode::ApplyTinyBounds: {
                ScriptCameraRequest req{};
                req.zoom = 1.0f;
                req.setZoom = true;
                req.snapImmediate = true;
                Result<void> r = world.StageCameraRequest(req);
                if (r.IsOk()) {
                    r = world.SetCameraWorldBounds(Rect2(Vec2(100.0f, 50.0f), Vec2(200.0f, 100.0f)), true);
                }
                return r;
            }

            case Mode::DisableBoundsAndSetFractionalPixelSnap: {
                Result<void> r = world.SetCameraWorldBounds(Rect2{}, false);
                if (r.IsOk()) {
                    r = world.ResetCameraShake(1u);
                }
                if (r.IsOk()) {
                    ScriptCameraRequest req{};
                    req.x = 320.37f;
                    req.y = 192.63f;
                    req.zoom = 1.0f;
                    req.setPosition = true;
                    req.setZoom = true;
                    req.snapImmediate = true;
                    r = world.StageCameraRequest(req);
                }
                if (r.IsOk()) {
                    r = world.SetCameraPixelSnap(true, pixelSnapPpu);
                }
                return r;
            }

            case Mode::DisablePixelSnap:
                return world.SetCameraPixelSnap(false, 0.0f);

            case Mode::MutateCameraThenFailInScript: {
                Result<void> r = world.AddCameraTrauma(0.95f, 99u);
                if (r.IsOk()) r = world.SetCameraWorldBounds(Rect2(Vec2(0.0f, 0.0f), Vec2(800.0f, 500.0f)), true);
                if (r.IsOk()) r = world.SetCameraPixelSnap(true, 8.0f);
                if (r.IsErr()) return r;
                return Result<void>::Failure(
                    Error{ErrorCode::InternalError, StringView("W10.Test"), StringView("script step aborted"), 99u});
            }

            case Mode::MutateCameraForPostUpdateRollback: {
                Result<void> r = world.AddCameraTrauma(0.95f, 99u);
                if (r.IsOk()) r = world.SetCameraWorldBounds(Rect2(Vec2(0.0f, 0.0f), Vec2(800.0f, 500.0f)), true);
                if (r.IsOk()) r = world.SetCameraPixelSnap(true, 8.0f);
                if (r.IsOk()) {
                    ScriptCameraFollowDeadzoneConfig fc{};
                    fc.enabled = true;
                    fc.deadzoneHalfSize = Vec2(20.0f, 20.0f);
                    r = world.ConfigureCameraFollowDeadzone(fc);
                }
                return r;
            }

            case Mode::InvalidTraumaNaN:
                // Intentionally ignore return value to verify ErrorLatch aborts & rolls back step!
                (void)world.AddCameraTrauma(MakeQuietNaN(), 1u);
                return Result<void>::Success();

            case Mode::InvalidTraumaNegative:
                return world.AddCameraTrauma(-0.25f, 1u);

            case Mode::InvalidShakeFreqZero: {
                ScriptCameraShakeConfig bad{};
                bad.frequencyHz = 0.0f;
                return world.ConfigureCameraShake(bad);
            }

            case Mode::InvalidBoundsNegative:
                return world.SetCameraWorldBounds(Rect2(Vec2(0.0f, 0.0f), Vec2(-10.0f, 100.0f)), true);

            case Mode::InvalidPixelSnapNegative:
                return world.SetCameraPixelSnap(true, -4.0f);

            case Mode::InvalidFollowNegativeDeadzone: {
                ScriptCameraFollowDeadzoneConfig bad{};
                bad.deadzoneHalfSize = Vec2(-5.0f, 10.0f);
                return world.ConfigureCameraFollowDeadzone(bad);
            }

            case Mode::ResetConfiguresBoundsAndPixelSnap:
                return Result<void>::Success();

            case Mode::SetTimeScaleAndHitstop: {
                Result<void> r = world.SetTimeScale(reqTimeScale);
                if (r.IsOk()) {
                    r = world.TriggerHitstop(reqHitstopSec);
                }
                return r;
            }

            case Mode::SetTimeScaleAndHitstopWithCameraAndHaptics: {
                Result<void> r = world.AddCameraTrauma(0.90f, 77u);
                if (r.IsOk()) r = world.SetCameraWorldBounds(Rect2(Vec2(0.0f, 0.0f), Vec2(800.0f, 500.0f)), true);
                if (r.IsOk()) r = world.SetCameraPixelSnap(true, 8.0f);
                if (r.IsOk()) r = world.SetTimeScale(reqTimeScale);
                if (r.IsOk()) r = world.TriggerHitstop(reqHitstopSec);
                if (r.IsOk()) r = world.TriggerHapticsPulse(0u, 0.75f, 0.35f, 150u);
                return r;
            }

            case Mode::SetTimeScaleAndHitstopThenScriptFail: {
                Result<void> r = world.SetTimeScale(reqTimeScale);
                if (r.IsOk()) {
                    r = world.TriggerHitstop(reqHitstopSec);
                }
                if (r.IsErr()) {
                    return r;
                }
                return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("CORE07.Test"),
                                                   StringView("script step aborted before FixedSimulate"), 7u});
            }

            case Mode::InvalidTimeScaleNaN:
                (void)world.SetTimeScale(MakeQuietNaN());
                return Result<void>::Success();

            case Mode::InvalidTimeScaleNegative:
                return world.SetTimeScale(-0.25f);

            case Mode::InvalidTimeScaleOverMax:
                return world.SetTimeScale(4.5f);

            case Mode::InvalidHitstopNaN:
                (void)world.TriggerHitstop(MakeQuietNaN());
                return Result<void>::Success();

            case Mode::InvalidHitstopNegative:
                return world.TriggerHitstop(-0.05f);

            case Mode::InvalidHitstopOverMax:
                return world.TriggerHitstop(4.5f);
        }
        return Result<void>::Success();
    }
};

bool RunRuntimeGameplayW10Tests(HeapAllocator& heap) noexcept {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto devRes = rhi::NullDevice::Create(heap.Context(), desc);
    CHECK(devRes.IsOk());
    auto& dev = *devRes.Value();

    {
        GameplayW10ScriptHost host{};
        VisibilityFaultCtx visFault{};
        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.device = &dev;
        cfg.scriptHost = &host;
        cfg.gameId = StringView("w10_gameplay_test");
        cfg.buildId = StringView("w10-gameplay-1");
        cfg.sessionId = 10010u;
        cfg.initialSceneName = StringView("stage_01");
        cfg.initialLocale = StringView("en-US");
        cfg.width = 640u;
        cfg.height = 384u;
        cfg.enableUi = false;
        cfg.headless = false;
        cfg.workerThreadCount = 0u;
        cfg.simulationMode = SimulationMode::ScriptDriven;
        cfg.simulationModeExplicit = true;
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
        cfg.visibilityJobHookContext = &visFault;
        cfg.visibilityJobHook = &VisibilityFaultHook;

        OK(app.Initialize(cfg));
        auto drain = [&]() noexcept { dev.CompleteAllSubmissions(); };

        // --------------------------------------------------------------------
        // 1. Live Spatial 2D Gameplay Queries (rect, radius, nearest, tie-break, NaN)
        // --------------------------------------------------------------------
        host.mode = GameplayW10ScriptHost::Mode::VerifySpatialQueries;
        OK(app.StepFixedTicks(1u));
        drain();
        CHECK(host.spatialPassed);

        // Verify unbound context fails closed outside an active step!
        CHECK(host.escapedCtxForUnboundTest != nullptr);
        {
            ScriptEntityRef dummy[2]{};
            CHECK(host.escapedCtxForUnboundTest
                      ->QueryEntitiesInRect(Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, 10.0f)),
                                            Span<ScriptEntityRef>(dummy, 2u))
                      .Code() == ErrorCode::InvalidState);
            CHECK(host.escapedCtxForUnboundTest
                      ->QueryEntitiesInRadius(Vec2(0.0f, 0.0f), 10.0f, Span<ScriptEntityRef>(dummy, 2u))
                      .Code() == ErrorCode::InvalidState);
            CHECK(host.escapedCtxForUnboundTest->FindNearestEntity(Vec2(0.0f, 0.0f)).Code() == ErrorCode::InvalidState);
            CHECK(host.escapedCtxForUnboundTest->AddCameraTrauma(0.5f, 1u).Code() == ErrorCode::InvalidState);
            CHECK(host.escapedCtxForUnboundTest->SetCameraPixelSnap(true, 16.0f).Code() == ErrorCode::InvalidState);
        }

        // --------------------------------------------------------------------
        // 2. Live Camera2D Trauma Shake + Zero-dt Invariance + Decay + Reset + Reduced Motion
        // --------------------------------------------------------------------
        const ScriptCameraSnapshot baseCam = QueryScriptCameraSnapshot(app);
        CHECK(baseCam.valid);
        CHECK(NearF(baseCam.fixedPosition.x, 320.0f) && NearF(baseCam.fixedPosition.y, 192.0f));
        CHECK(NearF(baseCam.shakeTrauma, 0.0f) && NearF(baseCam.shakeIntensity, 0.0f));

        host.mode = GameplayW10ScriptHost::Mode::TriggerShakeAndTrauma;
        OK(app.StepFixedTicks(1u));
        drain();
        const ScriptCameraSnapshot shaken0 = QueryScriptCameraSnapshot(app);
        CHECK(shaken0.valid);
        CHECK(NearF(shaken0.shakeTrauma, 0.8f, 1e-4f));
        CHECK(NearF(shaken0.shakeIntensity, 0.64f, 1e-4f)); // Quadratic: 0.8^2 = 0.64
        CHECK(fabsf(shaken0.shakeOffset.x) > 1e-4f || fabsf(shaken0.shakeOffset.y) > 1e-4f);
        // Authoritative fixed state MUST remain completely unpolluted by shake!
        CHECK(NearF(shaken0.fixedPosition.x, 320.0f) && NearF(shaken0.fixedPosition.y, 192.0f));
        CHECK(NearF(shaken0.fixedRotation, 0.0f));
        // Visual state & ScreenToWorld(InterpolatedVisual) reflect shake offset!
        const Result<Vec2> fixedCenterW = app.ScreenToWorld(Vec2(320.0f, 192.0f), camera::CameraSample::FixedTick);
        const Result<Vec2> visualCenterW =
            app.ScreenToWorld(Vec2(320.0f, 192.0f), camera::CameraSample::InterpolatedVisual);
        CHECK(fixedCenterW.IsOk() && visualCenterW.IsOk());
        CHECK(NearF(fixedCenterW.Value().x, 320.0f) && NearF(fixedCenterW.Value().y, 192.0f));
        CHECK(NearF(visualCenterW.Value().x, 320.0f + shaken0.shakeOffset.x, 1e-2f));
        CHECK(NearF(visualCenterW.Value().y, 192.0f + shaken0.shakeOffset.y, 1e-2f));

        // Zero-dt invariance via AdvanceFrame(0.0): trauma, shake, fixed & visual pose MUST be bit-for-bit identical!
        for (int i = 0; i < 3; ++i) {
            OK(app.AdvanceFrame(0.0));
            drain();
            const ScriptCameraSnapshot afterZeroDt = QueryScriptCameraSnapshot(app);
            CHECK(afterZeroDt.shakeTrauma == shaken0.shakeTrauma);
            CHECK(afterZeroDt.shakeIntensity == shaken0.shakeIntensity);
            CHECK(afterZeroDt.shakeOffset.x == shaken0.shakeOffset.x);
            CHECK(afterZeroDt.shakeOffset.y == shaken0.shakeOffset.y);
            CHECK(afterZeroDt.shakeRotationRadians == shaken0.shakeRotationRadians);
            CHECK(afterZeroDt.fixedPosition.x == shaken0.fixedPosition.x);
            CHECK(afterZeroDt.fixedPosition.y == shaken0.fixedPosition.y);
            CHECK(afterZeroDt.visualPosition.x == shaken0.visualPosition.x);
            CHECK(afterZeroDt.visualPosition.y == shaken0.visualPosition.y);
        }

        // Paused invariance: SetPaused(true) + AdvanceFrame(0.05) -> visualDt == 0 -> zero decay, zero drift!
        app.SetPaused(true);
        for (int i = 0; i < 4; ++i) {
            OK(app.AdvanceFrame(0.05));
            drain();
            const ScriptCameraSnapshot whilePaused = QueryScriptCameraSnapshot(app);
            CHECK(whilePaused.shakeTrauma == shaken0.shakeTrauma);
            CHECK(whilePaused.shakeOffset.x == shaken0.shakeOffset.x);
            CHECK(whilePaused.shakeOffset.y == shaken0.shakeOffset.y);
            CHECK(whilePaused.shakeRotationRadians == shaken0.shakeRotationRadians);
        }
        app.SetPaused(false);
        // First realtime frame after unpause resets baseline (dt suppressed); subsequent frames advance visualDt.
        OK(app.AdvanceFrame(0.005));
        drain();
        OK(app.AdvanceFrame(0.10)); // visualDt = 0.1s -> trauma decays by 2.0 * 0.1 = 0.2 -> ~0.6
        drain();
        const ScriptCameraSnapshot decayed1 = QueryScriptCameraSnapshot(app);
        CHECK(decayed1.shakeTrauma < shaken0.shakeTrauma - 0.15f);
        CHECK(decayed1.shakeTrauma > 0.50f && decayed1.shakeTrauma < 0.65f);
        CHECK(NearF(decayed1.fixedPosition.x, 320.0f) && NearF(decayed1.fixedPosition.y, 192.0f));

        // ResetCameraShake immediately zeroes trauma & visual shake!
        host.mode = GameplayW10ScriptHost::Mode::ResetShakeOnly;
        OK(app.StepFixedTicks(1u));
        drain();
        const ScriptCameraSnapshot afterResetShake = QueryScriptCameraSnapshot(app);
        CHECK(NearF(afterResetShake.shakeTrauma, 0.0f) && NearF(afterResetShake.shakeIntensity, 0.0f));
        CHECK(NearF(afterResetShake.shakeOffset.x, 0.0f) && NearF(afterResetShake.shakeOffset.y, 0.0f));
        CHECK(NearF(afterResetShake.shakeRotationRadians, 0.0f));

        // ReducedMotion guardrail: trauma accumulates, but visual shake offset/rotation/intensity remain strictly 0!
        host.mode = GameplayW10ScriptHost::Mode::ConfigureReducedMotionAndTrauma;
        OK(app.StepFixedTicks(1u));
        drain();
        const ScriptCameraSnapshot reduced = QueryScriptCameraSnapshot(app);
        CHECK(reduced.reducedMotion);
        CHECK(NearF(reduced.shakeTrauma, 0.9f, 1e-4f));
        CHECK(NearF(reduced.shakeIntensity, 0.0f));
        CHECK(NearF(reduced.shakeOffset.x, 0.0f) && NearF(reduced.shakeOffset.y, 0.0f));
        CHECK(NearF(reduced.shakeRotationRadians, 0.0f));

        host.mode = GameplayW10ScriptHost::Mode::ResetShakeOnly;
        OK(app.StepFixedTicks(1u));
        drain();

        // --------------------------------------------------------------------
        // 3. Live Camera2D Follow Deadzone + Entity Tracking + Zero-dt + Teleport
        // --------------------------------------------------------------------
        host.mode = GameplayW10ScriptHost::Mode::ConfigureDeadzoneFollowEntity;
        OK(app.StepFixedTicks(1u));
        drain();
        const ScriptCameraSnapshot followStart = QueryScriptCameraSnapshot(app);
        CHECK(followStart.followEnabled);
        CHECK(NearF(followStart.fixedPosition.x, 320.0f) && NearF(followStart.fixedPosition.y, 192.0f));

        // Move player to (345, 205): delta = (+25, +13), strictly inside deadzoneHalfSize = (40, 30)!
        host.mode = GameplayW10ScriptHost::Mode::MovePlayerInsideDeadzone;
        OK(app.StepFixedTicks(1u));
        drain();
        OK(app.StepFixedTicks(5u));
        drain();
        const ScriptCameraSnapshot stillInsideDz = QueryScriptCameraSnapshot(app);
        CHECK(NearF(stillInsideDz.fixedPosition.x, 320.0f, 1e-4f));
        CHECK(NearF(stillInsideDz.fixedPosition.y, 192.0f, 1e-4f));

        // Move player outside deadzone to (460, 260) -> camera smoothly follows without overshooting!
        host.mode = GameplayW10ScriptHost::Mode::MovePlayerOutsideDeadzone;
        OK(app.StepFixedTicks(1u));
        drain();
        const ScriptCameraSnapshot followTick1 = QueryScriptCameraSnapshot(app);
        CHECK(followTick1.fixedPosition.x > 320.0f && followTick1.fixedPosition.x < 420.0f);
        CHECK(followTick1.fixedPosition.y > 192.0f && followTick1.fixedPosition.y < 230.0f);

        // Zero-dt invariance while following!
        OK(app.AdvanceFrame(0.0));
        drain();
        const ScriptCameraSnapshot followZeroDt = QueryScriptCameraSnapshot(app);
        CHECK(followZeroDt.fixedPosition.x == followTick1.fixedPosition.x);
        CHECK(followZeroDt.fixedPosition.y == followTick1.fixedPosition.y);

        // Advance more ticks -> converges smoothly toward deadzone edge (460 - 40 = 420, 260 - 30 = 230) without overshoot!
        OK(app.StepFixedTicks(120u));
        drain();
        const ScriptCameraSnapshot followSettled = QueryScriptCameraSnapshot(app);
        CHECK(followSettled.fixedPosition.x > followTick1.fixedPosition.x && followSettled.fixedPosition.x <= 420.01f);
        CHECK(followSettled.fixedPosition.y > followTick1.fixedPosition.y && followSettled.fixedPosition.y <= 230.01f);
        CHECK(NearF(followSettled.fixedPosition.x, 420.0f, 1.0f));
        CHECK(NearF(followSettled.fixedPosition.y, 230.0f, 1.0f));

        // TeleportFollowToPlayer snaps immediately to exact player position (460, 260)!
        host.mode = GameplayW10ScriptHost::Mode::TeleportFollowToPlayer;
        OK(app.StepFixedTicks(1u));
        drain();
        const ScriptCameraSnapshot followTeleported = QueryScriptCameraSnapshot(app);
        CHECK(NearF(followTeleported.fixedPosition.x, 460.0f, 1e-2f));
        CHECK(NearF(followTeleported.fixedPosition.y, 260.0f, 1e-2f));

        // Disable follow and restore direct camera positioning.
        host.mode = GameplayW10ScriptHost::Mode::DisableFollowAndSetPos;
        host.targetPos = Vec2(320.0f, 192.0f);
        host.targetZoom = 1.0f;
        OK(app.StepFixedTicks(1u));
        drain();
        const ScriptCameraSnapshot followOff = QueryScriptCameraSnapshot(app);
        CHECK(!followOff.followEnabled);
        CHECK(NearF(followOff.fixedPosition.x, 320.0f) && NearF(followOff.fixedPosition.y, 192.0f));

        // --------------------------------------------------------------------
        // 4. Live Camera2D Zoom + World Bounds Clamping (incl. Shaken Visual Clamp & Auto-Center)
        // --------------------------------------------------------------------
        // Viewport 640x384, bounds [0..1000] x [0..600]:
        // At zoom=1.0, visible half is (320, 192) -> clamped center range is [320..680] x [192..408].
        // Requesting (950, 550) + huge shake (120px) must clamp BOTH fixedPosition AND visualPosition!
        host.mode = GameplayW10ScriptHost::Mode::ApplyBoundsAndEdgePos;
        OK(app.StepFixedTicks(1u));
        drain();
        const ScriptCameraSnapshot clampedZ1 = QueryScriptCameraSnapshot(app);
        CHECK(clampedZ1.clampToBounds);
        CHECK(NearF(clampedZ1.fixedPosition.x, 680.0f, 1e-2f));
        CHECK(NearF(clampedZ1.fixedPosition.y, 408.0f, 1e-2f));
        CHECK(clampedZ1.visualPosition.x >= 320.0f - 1e-2f && clampedZ1.visualPosition.x <= 680.0f + 1e-2f);
        CHECK(clampedZ1.visualPosition.y >= 192.0f - 1e-2f && clampedZ1.visualPosition.y <= 408.0f + 1e-2f);

        // Zoom in to 2.0 -> visible half shrinks to (160, 96) -> clamped max becomes (840, 504)!
        host.mode = GameplayW10ScriptHost::Mode::SetZoomOnly;
        host.targetZoom = 2.0f;
        OK(app.StepFixedTicks(1u));
        drain();
        const ScriptCameraSnapshot clampedZ2 = QueryScriptCameraSnapshot(app);
        CHECK(NearF(clampedZ2.fixedZoom, 2.0f, 1e-4f));
        CHECK(NearF(clampedZ2.fixedPosition.x, 840.0f, 1e-2f));
        CHECK(NearF(clampedZ2.fixedPosition.y, 504.0f, 1e-2f));

        // Bounds smaller than visible view ([100..300] x [50..150] at zoom=1.0 on 640x384) -> auto-center (200, 100)!
        host.mode = GameplayW10ScriptHost::Mode::ApplyTinyBounds;
        OK(app.StepFixedTicks(1u));
        drain();
        const ScriptCameraSnapshot tinyClamped = QueryScriptCameraSnapshot(app);
        CHECK(NearF(tinyClamped.fixedPosition.x, 200.0f, 1e-2f));
        CHECK(NearF(tinyClamped.fixedPosition.y, 100.0f, 1e-2f));
        CHECK(NearF(tinyClamped.visualPosition.x, 200.0f, 1e-2f));
        CHECK(NearF(tinyClamped.visualPosition.y, 100.0f, 1e-2f));

        // --------------------------------------------------------------------
        // 5. Live Camera2D Pixel-Perfect Snapping (Visual-Only, Preserves Authoritative Fixed State)
        // --------------------------------------------------------------------
        host.mode = GameplayW10ScriptHost::Mode::DisableBoundsAndSetFractionalPixelSnap;
        host.pixelSnapPpu = 16.0f;
        OK(app.StepFixedTicks(1u));
        drain();
        const ScriptCameraSnapshot snapped = QueryScriptCameraSnapshot(app);
        CHECK(snapped.pixelSnap && NearF(snapped.pixelsPerUnit, 16.0f));
        CHECK(!snapped.clampToBounds);
        // Authoritative fixed position MUST remain exact un-snapped (320.37, 192.63)!
        CHECK(NearF(snapped.fixedPosition.x, 320.37f, 1e-4f));
        CHECK(NearF(snapped.fixedPosition.y, 192.63f, 1e-4f));
        // Visual projection ScreenToWorld(center, InterpolatedVisual) MUST be snapped to exact 1/16 = 0.0625 grid:
        // floor(320.37*16 + 0.5)/16 = 320.375; floor(192.63*16 + 0.5)/16 = 192.625.
        const Result<Vec2> fixedUnSnapped = app.ScreenToWorld(Vec2(320.0f, 192.0f), camera::CameraSample::FixedTick);
        const Result<Vec2> visualSnapped =
            app.ScreenToWorld(Vec2(320.0f, 192.0f), camera::CameraSample::InterpolatedVisual);
        CHECK(fixedUnSnapped.IsOk() && visualSnapped.IsOk());
        CHECK(NearF(fixedUnSnapped.Value().x, 320.37f, 1e-4f));
        CHECK(NearF(fixedUnSnapped.Value().y, 192.63f, 1e-4f));
        CHECK(NearF(visualSnapped.Value().x, 320.375f, 1e-4f));
        CHECK(NearF(visualSnapped.Value().y, 192.625f, 1e-4f));

        // Disable pixel snap -> visual center returns to exact (320.37, 192.63)!
        host.mode = GameplayW10ScriptHost::Mode::DisablePixelSnap;
        OK(app.StepFixedTicks(1u));
        drain();
        const ScriptCameraSnapshot unsnapped = QueryScriptCameraSnapshot(app);
        CHECK(!unsnapped.pixelSnap);
        const Result<Vec2> visualUnSnapped =
            app.ScreenToWorld(Vec2(320.0f, 192.0f), camera::CameraSample::InterpolatedVisual);
        CHECK(visualUnSnapped.IsOk());
        CHECK(NearF(visualUnSnapped.Value().x, 320.37f, 1e-4f));
        CHECK(NearF(visualUnSnapped.Value().y, 192.63f, 1e-4f));

        // --------------------------------------------------------------------
        // 6. Fail-Closed Parameter Validation & Failed-Step Rollback Safety
        // --------------------------------------------------------------------
        const ScriptCameraSnapshot beforeRollback = QueryScriptCameraSnapshot(app);
        const uint64_t rolledBackBefore = app.RolledBackStepCount();

        // 6a. Invalid arguments fail closed & roll back (including ignored NaN via ErrorLatch!).
        const GameplayW10ScriptHost::Mode invalidModes[6] = {
            GameplayW10ScriptHost::Mode::InvalidTraumaNaN,
            GameplayW10ScriptHost::Mode::InvalidTraumaNegative,
            GameplayW10ScriptHost::Mode::InvalidShakeFreqZero,
            GameplayW10ScriptHost::Mode::InvalidBoundsNegative,
            GameplayW10ScriptHost::Mode::InvalidPixelSnapNegative,
            GameplayW10ScriptHost::Mode::InvalidFollowNegativeDeadzone,
        };
        for (size_t i = 0u; i < 6u; ++i) {
            host.mode = invalidModes[i];
            const Result<void> badRes = app.StepFixedTicks(1u);
            drain();
            CHECK(badRes.IsErr() && badRes.Code() == ErrorCode::InvalidArgument);
            const ScriptCameraSnapshot afterBad = QueryScriptCameraSnapshot(app);
            CHECK(afterBad.cameraGeneration == beforeRollback.cameraGeneration);
            CHECK(afterBad.shakeTrauma == beforeRollback.shakeTrauma);
            CHECK(afterBad.clampToBounds == beforeRollback.clampToBounds);
            CHECK(afterBad.pixelSnap == beforeRollback.pixelSnap);
            CHECK(afterBad.followEnabled == beforeRollback.followEnabled);
            CHECK(afterBad.fixedPosition.x == beforeRollback.fixedPosition.x);
            CHECK(afterBad.fixedPosition.y == beforeRollback.fixedPosition.y);
        }

        // 6b. Pre-FixedSimulate rollback (valid camera feel calls + later script failure).
        host.mode = GameplayW10ScriptHost::Mode::MutateCameraThenFailInScript;
        CHECK(app.StepFixedTicks(1u).IsErr());
        drain();
        {
            const ScriptCameraSnapshot afterPreFail = QueryScriptCameraSnapshot(app);
            CHECK(afterPreFail.cameraGeneration == beforeRollback.cameraGeneration);
            CHECK(afterPreFail.shakeTrauma == beforeRollback.shakeTrauma);
            CHECK(!afterPreFail.clampToBounds && !afterPreFail.pixelSnap && !afterPreFail.followEnabled);
        }

        // 6c. Post-FixedSimulate rollback (FixedSimulate ALREADY mutated camera, then StagePostUpdate fails!).
        host.mode = GameplayW10ScriptHost::Mode::MutateCameraForPostUpdateRollback;
        visFault.failNext = true;
        CHECK(app.StepFixedTicks(1u).IsErr());
        drain();
        {
            const ScriptCameraSnapshot afterPostFail = QueryScriptCameraSnapshot(app);
            CHECK(afterPostFail.cameraGeneration == beforeRollback.cameraGeneration);
            CHECK(afterPostFail.shakeTrauma == beforeRollback.shakeTrauma);
            CHECK(afterPostFail.shakeOffset.x == beforeRollback.shakeOffset.x);
            CHECK(afterPostFail.shakeOffset.y == beforeRollback.shakeOffset.y);
            CHECK(!afterPostFail.clampToBounds);
            CHECK(!afterPostFail.pixelSnap);
            CHECK(!afterPostFail.followEnabled);
            CHECK(afterPostFail.fixedPosition.x == beforeRollback.fixedPosition.x);
            CHECK(afterPostFail.fixedPosition.y == beforeRollback.fixedPosition.y);
        }
        CHECK(app.RolledBackStepCount() == rolledBackBefore + 8u);

        // Verify next clean step works with zero leftover staged camera ops from the rolled-back steps!
        host.mode = GameplayW10ScriptHost::Mode::Idle;
        OK(app.StepFixedTicks(1u));
        drain();
        {
            const ScriptCameraSnapshot afterClean = QueryScriptCameraSnapshot(app);
            CHECK(NearF(afterClean.shakeTrauma, 0.0f));
            CHECK(!afterClean.clampToBounds && !afterClean.pixelSnap && !afterClean.followEnabled);
        }

        // --------------------------------------------------------------------
        // 7. Restart / LoadLevel Clean Reset & ResetWorld Feel Configuration + Shutdown Zero-Leak
        // --------------------------------------------------------------------
        // Activate trauma, bounds, pixelSnap, and follow before Restart.
        host.mode = GameplayW10ScriptHost::Mode::ApplyBoundsAndEdgePos;
        OK(app.StepFixedTicks(1u));
        drain();
        host.mode = GameplayW10ScriptHost::Mode::DisableBoundsAndSetFractionalPixelSnap;
        OK(app.StepFixedTicks(1u));
        drain();
        host.mode = GameplayW10ScriptHost::Mode::TriggerShakeAndTrauma;
        OK(app.StepFixedTicks(1u));
        drain();
        CHECK(QueryScriptCameraSnapshot(app).shakeTrauma > 0.5f);
        CHECK(QueryScriptCameraSnapshot(app).pixelSnap);

        // Render one frame to exercise live render path with shake + pixelSnap.
        OK(app.RenderFrame());
        dev.CompleteAllSubmissions();

        // Restart() without ResetWorld feel config -> MUST wipe trauma, shake, bounds, pixelSnap, follow!
        host.configureResetCameraFeel = false;
        OK(app.Restart());
        {
            const ScriptCameraSnapshot afterRestart = QueryScriptCameraSnapshot(app);
            CHECK(afterRestart.valid);
            CHECK(NearF(afterRestart.shakeTrauma, 0.0f));
            CHECK(NearF(afterRestart.shakeIntensity, 0.0f));
            CHECK(NearF(afterRestart.shakeOffset.x, 0.0f) && NearF(afterRestart.shakeOffset.y, 0.0f));
            CHECK(!afterRestart.clampToBounds);
            CHECK(!afterRestart.pixelSnap);
            CHECK(!afterRestart.followEnabled);
        }

        // LoadLevel with ResetWorld configuring bounds + pixelSnap -> cleanly committed on new world!
        host.configureResetCameraFeel = true;
        OK(app.LoadLevel(2u, StringView("stage_02")));
        {
            const ScriptCameraSnapshot afterLevel2 = QueryScriptCameraSnapshot(app);
            CHECK(afterLevel2.valid);
            CHECK(afterLevel2.clampToBounds);
            CHECK(afterLevel2.pixelSnap && NearF(afterLevel2.pixelsPerUnit, 8.0f));
            CHECK(NearF(afterLevel2.shakeTrauma, 0.0f));
        }

        OK(app.RenderFrame());
        dev.CompleteAllSubmissions();

        app.Shutdown();
        CHECK(!app.IsInitialized());
        CHECK(!QueryScriptCameraSnapshot(app).valid);
    }

    devRes.Value().Reset();
    CHECK(heap.ActiveCount() == 0u);
    CHECK(heap.ActiveBytes() == 0u);
    return true;
}

struct RecordingHapticsSink final : IRuntimeHapticsSink {
    struct Event {
        uint32_t slotIndex = 0u;
        uint64_t generation = 0u;
        RuntimeHapticsMotorState motors{};
    };

    static constexpr uint32_t kMaxEvents = 64u;
    Event events[kMaxEvents]{};
    uint32_t count = 0u;
    uint32_t zeroWrites = 0u;

    void ApplyMotorState(uint32_t slotIndex, uint64_t deviceGeneration,
                         RuntimeHapticsMotorState motors) noexcept override {
        if (count < kMaxEvents) {
            events[count++] = Event{slotIndex, deviceGeneration, motors};
        }
        if (!motors.IsActive()) {
            ++zeroWrites;
        }
    }

    [[nodiscard]] const Event* Last() const noexcept { return count > 0u ? &events[count - 1u] : nullptr; }
};

struct StepMonotonicClock {
    uint64_t nowNs = UINT64_C(1000000);
    uint64_t stepNs = UINT64_C(250000); // 250 us per sample

    static uint64_t Read(void* ctx) noexcept {
        auto* self = static_cast<StepMonotonicClock*>(ctx);
        self->nowNs += self->stepNs;
        return self->nowNs;
    }
};

bool RunRuntimeWave12Tests(HeapAllocator& heap) noexcept {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto devRes = rhi::NullDevice::Create(heap.Context(), desc);
    CHECK(devRes.IsOk());
    auto& dev = *devRes.Value();

    RecordingHapticsSink sink{};
    StepMonotonicClock testClock{};

    {
        GameplayW10ScriptHost host{};
        Runtime2DApp app;

        // Pre-init fail-closed checks
        CHECK(app.SetGameplayTimeScale(0.5).Code() == ErrorCode::InvalidState);
        CHECK(app.TriggerGameplayHitstop(0.1).Code() == ErrorCode::InvalidState);
        CHECK(app.GameplayTimeScale() == 1.0);
        CHECK(!app.IsGameplayHitstopActive());
        CHECK(app.QueryFrameTimingSummary().sampleCount == 0u);
        CHECK(app.SyncGamepadConnection(0u, true).Code() == ErrorCode::InvalidState);
        CHECK(app.TriggerGamepadHaptics(0u, 0.5f, 0.5f, 100u).Code() == ErrorCode::InvalidState);
        CHECK(app.QueryDisplayMetrics().metricsGeneration == 0u);

        ProjectConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.device = &dev;
        cfg.scriptHost = &host;
        cfg.gameId = StringView("w12_hitstop_haptics_test");
        cfg.buildId = StringView("w12-test-1");
        cfg.sessionId = 12012u;
        cfg.initialSceneName = StringView("stage_01");
        cfg.initialLocale = StringView("en-US");
        cfg.width = 640u;
        cfg.height = 384u;
        cfg.dpr = 1.0f;
        cfg.enableUi = false;
        cfg.headless = false;
        cfg.workerThreadCount = 0u;
        cfg.simulationMode = SimulationMode::ScriptDriven;
        cfg.simulationModeExplicit = true;
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
        cfg.monotonicClockContext = &testClock;
        cfg.monotonicClockNs = &StepMonotonicClock::Read;

        OK(app.Initialize(cfg));
        auto drain = [&]() noexcept { dev.CompleteAllSubmissions(); };

        // --------------------------------------------------------------------
        // 1. Live Hitstop Freeze + UI unscaled dt + Camera Trauma Shake + Spike-Free Resume
        // --------------------------------------------------------------------
        // Trigger camera trauma shake (trauma=0.8, decay=2.0/s -> 0.1 decay per 0.05s)
        host.mode = GameplayW10ScriptHost::Mode::TriggerShakeAndTrauma;
        OK(app.StepFixedTicks(1u));
        drain();
        const ScriptCameraSnapshot preHitstopCam = QueryScriptCameraSnapshot(app);
        CHECK(NearF(preHitstopCam.shakeTrauma, 0.8f, 1e-4f));
        CHECK(NearF(preHitstopCam.fixedPosition.x, 320.0f));
        CHECK(NearF(preHitstopCam.fixedPosition.y, 192.0f));

        // Fail-closed hitstop validation (NaN / Inf / negative / invalid policy)
        const double qnan = static_cast<double>(MakeQuietNaN());
        const double pinf = static_cast<double>(MakePosInf());
        CHECK(app.TriggerGameplayHitstop(qnan).Code() == ErrorCode::InvalidArgument);
        CHECK(app.TriggerGameplayHitstop(pinf).Code() == ErrorCode::InvalidArgument);
        CHECK(app.TriggerGameplayHitstop(-0.05).Code() == ErrorCode::InvalidArgument);
        CHECK(app.TriggerGameplayHitstop(0.1, static_cast<RuntimeHitstopPolicy>(99u)).Code() ==
              ErrorCode::InvalidArgument);
        CHECK(!app.IsGameplayHitstopActive());

        // Trigger 100ms hitstop; ExtendMax / AccumulateClamped / Replace policies
        OK(app.TriggerGameplayHitstop(0.06, RuntimeHitstopPolicy::ExtendMax));
        CHECK(app.IsGameplayHitstopActive());
        OK(app.TriggerGameplayHitstop(0.04, RuntimeHitstopPolicy::AccumulateClamped)); // 0.06 + 0.04 = 0.10s
        CHECK(app.GameplayHitstopRemainingSeconds() > 0.095 && app.GameplayHitstopRemainingSeconds() < 0.105);
        OK(app.TriggerGameplayHitstop(0.05, RuntimeHitstopPolicy::ExtendMax)); // 0.05 < 0.10 -> keeps 0.10s
        CHECK(app.GameplayHitstopRemainingSeconds() > 0.095);
        OK(app.TriggerGameplayHitstop(0.10, RuntimeHitstopPolicy::Replace));
        CHECK(app.GameplayHitstopRemainingSeconds() > 0.095 && app.GameplayHitstopRemainingSeconds() < 0.105);

        const uint64_t stepsBeforeHitstop = app.CommittedStepCount();
        const uint64_t tickBeforeHitstop = app.Snapshot().simTick;

        // Frame 1 inside hitstop (50ms real dt):
        // - 0 fixed gameplay steps executed
        // - uiUnscaledDt == 0.05f (> 0), visualDt == 0.0f
        // - camera trauma shake decays smoothly (~0.8 -> ~0.7) while authoritative fixed pose stays frozen!
        OK(app.AdvanceFrame(0.05));
        drain();
        CHECK(app.CommittedStepCount() == stepsBeforeHitstop);
        CHECK(app.Snapshot().simTick == tickBeforeHitstop);
        CHECK(app.IsGameplayHitstopActive());
        CHECK(NearF(app.CurrentClockState().uiUnscaledDt, 0.05f, 1e-4f));
        CHECK(NearF(app.CurrentClockState().visualDt, 0.0f, 1e-6f));
        const ScriptCameraSnapshot midHitstopCam = QueryScriptCameraSnapshot(app);
        CHECK(midHitstopCam.shakeTrauma < preHitstopCam.shakeTrauma - 0.08f);
        CHECK(midHitstopCam.shakeTrauma > 0.65f && midHitstopCam.shakeTrauma < 0.75f);
        CHECK(NearF(midHitstopCam.fixedPosition.x, 320.0f));
        CHECK(NearF(midHitstopCam.fixedPosition.y, 192.0f));

        // Frame 2 completes the 100ms hitstop (another 50ms real dt):
        // - Still 0 fixed steps on expiry boundary frame (zero catch-up burst!)
        // - Hitstop is now finished; UI unscaled dt & camera shake continued cleanly
        OK(app.AdvanceFrame(0.05));
        drain();
        CHECK(app.CommittedStepCount() == stepsBeforeHitstop);
        CHECK(app.Snapshot().simTick == tickBeforeHitstop);
        CHECK(!app.IsGameplayHitstopActive());
        CHECK(NearF(app.CurrentClockState().uiUnscaledDt, 0.05f, 1e-4f));
        const ScriptCameraSnapshot endHitstopCam = QueryScriptCameraSnapshot(app);
        CHECK(endHitstopCam.shakeTrauma < midHitstopCam.shakeTrauma - 0.08f);
        CHECK(endHitstopCam.shakeTrauma > 0.55f && endHitstopCam.shakeTrauma < 0.65f);

        // Frame 3 after hitstop (1/60s): resumes SPIKE-FREE with exactly 1 fixed step!
        OK(app.AdvanceFrame(1.0 / 60.0));
        drain();
        CHECK(app.CommittedStepCount() == stepsBeforeHitstop + 1u);
        CHECK(app.Snapshot().simTick == tickBeforeHitstop + 1u);
        CHECK(app.LastFrameReport().committedSteps == 1u);

        // ClearGameplayHitstop immediately clears active hitstop
        OK(app.TriggerGameplayHitstop(0.50));
        CHECK(app.IsGameplayHitstopActive());
        app.ClearGameplayHitstop();
        CHECK(!app.IsGameplayHitstopActive());
        CHECK(app.GameplayHitstopRemainingSeconds() == 0.0);

        // Restart clears active hitstop so new level never starts frozen
        OK(app.TriggerGameplayHitstop(0.25));
        CHECK(app.IsGameplayHitstopActive());
        OK(app.Restart());
        CHECK(!app.IsGameplayHitstopActive());

        // --------------------------------------------------------------------
        // 2. Slow-Mo / Fast-Forward / Zero Time-Scale Scaling
        // --------------------------------------------------------------------
        CHECK(app.SetGameplayTimeScale(qnan).Code() == ErrorCode::InvalidArgument);
        CHECK(app.SetGameplayTimeScale(pinf).Code() == ErrorCode::InvalidArgument);
        CHECK(app.SetGameplayTimeScale(-0.25).Code() == ErrorCode::InvalidArgument);
        CHECK(app.SetGameplayTimeScale(4.01).Code() == ErrorCode::InvalidArgument);
        CHECK(app.GameplayTimeScale() == 1.0);

        // Slow-mo 0.5x: two 1/60s frames produce 1 fixed step (first frame alpha=0.5, second commits 1 step)
        OK(app.SetGameplayTimeScale(0.5));
        CHECK(app.GameplayTimeScale() == 0.5);
        const uint64_t slowStartSteps = app.CommittedStepCount();
        OK(app.AdvanceFrame(1.0 / 60.0));
        drain();
        CHECK(app.CommittedStepCount() == slowStartSteps);
        CHECK(NearF(app.InterpolationAlpha(), 0.5f, 1e-3f));
        CHECK(NearF(app.CurrentClockState().uiUnscaledDt, static_cast<float>(1.0 / 60.0), 1e-4f));
        OK(app.AdvanceFrame(1.0 / 60.0));
        drain();
        CHECK(app.CommittedStepCount() == slowStartSteps + 1u);
        CHECK(NearF(app.InterpolationAlpha(), 0.0f, 1e-3f));

        // Fast-forward 2.0x: single 1/60s frame executes 2 fixed steps
        OK(app.SetGameplayTimeScale(2.0));
        const uint64_t fastStartSteps = app.CommittedStepCount();
        OK(app.AdvanceFrame(1.0 / 60.0));
        drain();
        CHECK(app.CommittedStepCount() == fastStartSteps + 2u);
        CHECK(app.LastFrameReport().committedSteps == 2u);

        // Zero scale: 0 fixed steps while uiUnscaledDt flows
        OK(app.SetGameplayTimeScale(0.0));
        const uint64_t zeroStartSteps = app.CommittedStepCount();
        OK(app.AdvanceFrame(0.05));
        drain();
        CHECK(app.CommittedStepCount() == zeroStartSteps);
        CHECK(NearF(app.CurrentClockState().uiUnscaledDt, 0.05f, 1e-4f));
        CHECK(NearF(app.CurrentClockState().visualDt, 0.0f, 1e-6f));

        OK(app.SetGameplayTimeScale(1.0));

        // --------------------------------------------------------------------
        // 3. 120-Frame Timing Percentile Summary Recording (FrameTimingRing)
        // --------------------------------------------------------------------
        app.ResetFrameTiming();
        CHECK(app.QueryFrameTimingSummary().sampleCount == 0u);
        CHECK(app.QueryFrameTimingSummary().totalRecorded == 0u);

        // Record 150 frames (> 120 capacity) including 5 hitstop frames near the tail
        for (uint32_t i = 0u; i < 150u; ++i) {
            if (i == 140u) {
                OK(app.TriggerGameplayHitstop(0.05)); // ~3 frames of 1/60s hitstop
            }
            // Vary clock step slightly so p50 < p95 <= p99 <= max is non-trivial
            testClock.stepNs = (i % 10u == 0u) ? UINT64_C(600000) : UINT64_C(150000);
            OK(app.AdvanceFrame(1.0 / 60.0));
            drain();
        }
        testClock.stepNs = UINT64_C(250000);

        const RuntimeFrameTimingSummary totalSummary = app.QueryFrameTimingSummary(RuntimeFrameTimingMetric::Total);
        const RuntimeFrameTimingSummary simSummary = app.QueryFrameTimingSummary(RuntimeFrameTimingMetric::Sim);
        const RuntimeFrameTimingSummary renderSummary = app.QueryFrameTimingSummary(RuntimeFrameTimingMetric::Render);
        CHECK(totalSummary.capacity == 120u);
        CHECK(totalSummary.sampleCount == 120u);
        CHECK(totalSummary.totalRecorded == 150u);
        CHECK(totalSummary.hitstopFrameCount == 3u);
        CHECK(totalSummary.p50Us > 0u);
        CHECK(totalSummary.p50Us <= totalSummary.p95Us);
        CHECK(totalSummary.p95Us <= totalSummary.p99Us);
        CHECK(totalSummary.p99Us <= totalSummary.maxUs);
        CHECK(totalSummary.meanUs > 0.0 && totalSummary.meanUs <= static_cast<double>(totalSummary.maxUs));
        CHECK(simSummary.sampleCount == 120u && simSummary.maxUs > 0u && simSummary.p50Us <= simSummary.maxUs);
        CHECK(renderSummary.sampleCount == 120u && renderSummary.maxUs > 0u && renderSummary.p50Us <= renderSummary.maxUs);

        // --------------------------------------------------------------------
        // 4. Gamepad Haptics Pulse + Auto-Mute on Pause / Focus-Lost / Background / Disconnect / Shutdown
        // --------------------------------------------------------------------
        app.AttachHapticsSink(&sink);

        // Disconnected slot fails closed
        CHECK(app.TriggerGamepadHaptics(0u, 0.5f, 0.5f, 100u).Code() == ErrorCode::InvalidState);

        // Connect slot 0
        const Result<uint64_t> gen1Res = app.SyncGamepadConnection(0u, true, UINT64_C(0xA101), true);
        CHECK(gen1Res.IsOk() && gen1Res.Value() == 1u);
        const uint64_t gen1 = gen1Res.Value();

        // Fail-closed validation (bad slot, NaN, Inf, negative, stale generation)
        CHECK(app.TriggerGamepadHaptics(4u, 0.5f, 0.5f, 100u).Code() == ErrorCode::InvalidArgument);
        CHECK(app.TriggerGamepadHaptics(0u, MakeQuietNaN(), 0.5f, 100u).Code() == ErrorCode::InvalidArgument);
        CHECK(app.TriggerGamepadHaptics(0u, 0.5f, MakePosInf(), 100u).Code() == ErrorCode::InvalidArgument);
        CHECK(app.TriggerGamepadHaptics(0u, -0.1f, 0.5f, 100u).Code() == ErrorCode::InvalidArgument);
        CHECK(app.TriggerGamepadHaptics(0u, 0.5f, 0.5f, 100u, gen1 + 5u).Code() == ErrorCode::StaleLease);
        CHECK(app.ActiveGamepadRumbleCount() == 0u);

        // Clamping (>1.0 motors clamp to 1.0, >5000ms clamps to 5000ms) + natural expiry on AdvanceFrame
        const RuntimeHapticsMotorState kFullMotors{1.0f, 1.0f};
        OK(app.TriggerGamepadHaptics(0u, 1.8f, 2.2f, 80u, gen1));
        CHECK(app.ActiveGamepadRumbleCount() == 1u);
        CHECK(app.QueryGamepadHapticsMotors(0u) == kFullMotors);
        CHECK(sink.Last() != nullptr && sink.Last()->slotIndex == 0u && sink.Last()->generation == gen1);
        CHECK(sink.Last()->motors == kFullMotors);

        // 50ms < 80ms -> still active
        OK(app.AdvanceFrame(0.05));
        drain();
        CHECK(app.ActiveGamepadRumbleCount() == 1u);
        // Another 50ms -> expires and writes (0, 0) to sink!
        OK(app.AdvanceFrame(0.05));
        drain();
        CHECK(app.ActiveGamepadRumbleCount() == 0u);
        CHECK(sink.Last() != nullptr && !sink.Last()->motors.IsActive());

        // Auto-mute on SetPaused(true)
        OK(app.TriggerGamepadHaptics(0u, 0.6f, 0.3f, 500u, gen1));
        CHECK(app.ActiveGamepadRumbleCount() == 1u);
        const uint32_t zerosBeforePause = sink.zeroWrites;
        app.SetPaused(true);
        CHECK(app.IsGamepadHapticsMuted());
        CHECK(app.ActiveGamepadRumbleCount() == 0u);
        CHECK(sink.zeroWrites == zerosBeforePause + 1u);
        CHECK(!sink.Last()->motors.IsActive());
        CHECK(app.TriggerGamepadHaptics(0u, 0.5f, 0.5f, 100u, gen1).Code() == ErrorCode::InvalidState);
        app.SetPaused(false);
        CHECK(!app.IsGamepadHapticsMuted());
        CHECK(app.ActiveGamepadRumbleCount() == 0u); // Never stranded or restarted on unpause!

        // Auto-mute on OnFocusLost()
        OK(app.TriggerGamepadHaptics(0u, 0.7f, 0.4f, 500u, gen1));
        CHECK(app.ActiveGamepadRumbleCount() == 1u);
        const uint32_t zerosBeforeBlur = sink.zeroWrites;
        OK(app.OnFocusLost());
        CHECK(app.IsGamepadHapticsMuted());
        CHECK(app.ActiveGamepadRumbleCount() == 0u);
        CHECK(sink.zeroWrites == zerosBeforeBlur + 1u);
        OK(app.OnFocusGained());
        CHECK(!app.IsGamepadHapticsMuted());

        // Auto-mute on Background (HostSuspendReason::Hidden)
        OK(app.TriggerGamepadHaptics(0u, 0.4f, 0.8f, 500u, gen1));
        CHECK(app.ActiveGamepadRumbleCount() == 1u);
        const uint32_t zerosBeforeBg = sink.zeroWrites;
        OK(app.SetSuspendReason(HostSuspendReason::Hidden, true));
        CHECK(app.IsGamepadHapticsMuted());
        CHECK(app.ActiveGamepadRumbleCount() == 0u);
        CHECK(sink.zeroWrites == zerosBeforeBg + 1u);
        OK(app.SetSuspendReason(HostSuspendReason::Hidden, false));
        CHECK(!app.IsGamepadHapticsMuted());

        // Auto-mute on Disconnect + generation bump
        OK(app.TriggerGamepadHaptics(0u, 0.9f, 0.2f, 500u, gen1));
        CHECK(app.ActiveGamepadRumbleCount() == 1u);
        const uint32_t zerosBeforeDisc = sink.zeroWrites;
        const Result<uint64_t> discRes = app.SyncGamepadConnection(0u, false);
        CHECK(discRes.IsOk() && discRes.Value() == gen1 + 1u);
        CHECK(app.ActiveGamepadRumbleCount() == 0u);
        CHECK(sink.zeroWrites == zerosBeforeDisc + 1u);

        // --------------------------------------------------------------------
        // 5. Display-Metrics Transaction Commit / Coalescing / Rollback
        // --------------------------------------------------------------------
        const RuntimeDisplayMetricsSnapshot initialDm = app.QueryDisplayMetrics();
        CHECK(initialDm.metricsGeneration == 1u);
        CHECK(initialDm.logicalWidth == 640u && initialDm.logicalHeight == 384u);
        CHECK(initialDm.physicalWidth == 640u && initialDm.physicalHeight == 384u);
        CHECK(NearF(initialDm.dpiScale, 1.0f));

        // Valid StageAndCommitDisplayMetrics updates committed snapshot, derives physical size, and updates surface!
        const uint64_t surfaceVerBefore = app.SurfaceVersion();
        RuntimeDisplayMetricsSnapshot nextDm{};
        nextDm.logicalWidth = 1280u;
        nextDm.logicalHeight = 720u;
        nextDm.dpiScale = 2.0f;
        nextDm.safeArea = camera::SafeAreaInsets{44.0f, 34.0f, 16.0f, 16.0f};
        nextDm.orientation = RuntimeDisplayOrientation::LandscapeRight;
        nextDm.displayId = 2u;
        const Result<RuntimeDisplayMetricsSnapshot> commit1 = app.StageAndCommitDisplayMetrics(nextDm);
        CHECK(commit1.IsOk());
        CHECK(commit1.Value().metricsGeneration == 2u);
        CHECK(commit1.Value().logicalWidth == 1280u && commit1.Value().logicalHeight == 720u);
        CHECK(commit1.Value().physicalWidth == 2560u && commit1.Value().physicalHeight == 1440u);
        CHECK(NearF(commit1.Value().SafeViewportWidth(), 1248.0f));
        CHECK(NearF(commit1.Value().SafeViewportHeight(), 642.0f));
        CHECK(app.QueryDisplayMetrics() == commit1.Value());
        CHECK(app.SurfaceVersion() > surfaceVerBefore);

        // Fail-closed invalid candidates never mutate committed state or generation
        {
            RuntimeDisplayMetricsSnapshot badZero = nextDm;
            badZero.logicalWidth = 0u;
            CHECK(app.StageAndCommitDisplayMetrics(badZero).Code() == ErrorCode::InvalidArgument);

            RuntimeDisplayMetricsSnapshot badDpi = nextDm;
            badDpi.dpiScale = MakeQuietNaN();
            CHECK(app.StageAndCommitDisplayMetrics(badDpi).Code() == ErrorCode::InvalidArgument);

            RuntimeDisplayMetricsSnapshot badSafe = nextDm;
            badSafe.safeArea = camera::SafeAreaInsets{0.0f, 0.0f, 700.0f, 600.0f};
            CHECK(app.StageAndCommitDisplayMetrics(badSafe).Code() == ErrorCode::InvalidArgument);

            RuntimeDisplayMetricsSnapshot badPhys = nextDm;
            badPhys.physicalWidth = 2560u;
            badPhys.physicalHeight = 0u;
            CHECK(app.StageAndCommitDisplayMetrics(badPhys).Code() == ErrorCode::InvalidArgument);

            RuntimeDisplayMetricsSnapshot badOrient = nextDm;
            badOrient.orientation = static_cast<RuntimeDisplayOrientation>(99u);
            CHECK(app.StageAndCommitDisplayMetrics(badOrient).Code() == ErrorCode::InvalidArgument);

            CHECK(app.QueryDisplayMetrics() == commit1.Value());
            CHECK(app.StagedDisplayMetricsCount() == 0u);
        }

        // Explicit multi-stage + Rollback preserves committed generation & geometry!
        RuntimeDisplayMetricsSnapshot stagedA = nextDm;
        stagedA.logicalWidth = 800u;
        stagedA.logicalHeight = 600u;
        stagedA.dpiScale = 1.0f;
        stagedA.safeArea = {};
        RuntimeDisplayMetricsSnapshot stagedB = nextDm;
        stagedB.logicalWidth = 960u;
        stagedB.logicalHeight = 540u;
        stagedB.dpiScale = 1.5f;
        stagedB.safeArea = camera::SafeAreaInsets{20.0f, 20.0f, 10.0f, 10.0f};

        OK(app.StageDisplayMetrics(stagedA));
        OK(app.StageDisplayMetrics(stagedB));
        CHECK(app.StagedDisplayMetricsCount() == 2u);
        CHECK(app.QueryDisplayMetrics() == commit1.Value()); // Still untouched!
        CHECK(app.RollbackDisplayMetrics());
        CHECK(app.StagedDisplayMetricsCount() == 0u);
        CHECK(!app.RollbackDisplayMetrics());
        CHECK(app.QueryDisplayMetrics() == commit1.Value());

        // Multi-stage coalescing Commit publishes latest candidate with generation + 1
        OK(app.StageDisplayMetrics(stagedA));
        OK(app.StageDisplayMetrics(stagedB));
        CHECK(app.StagedDisplayMetricsCount() == 2u);
        const Result<RuntimeDisplayMetricsSnapshot> commit2 = app.CommitDisplayMetrics();
        CHECK(commit2.IsOk());
        CHECK(commit2.Value().metricsGeneration == 3u);
        CHECK(commit2.Value().logicalWidth == 960u && commit2.Value().logicalHeight == 540u);
        CHECK(commit2.Value().physicalWidth == 1440u && commit2.Value().physicalHeight == 810u);
        CHECK(app.StagedDisplayMetricsCount() == 0u);
        CHECK(app.QueryDisplayMetrics() == commit2.Value());

        // Surface failure during StageAndCommitDisplayMetrics (device lost) rolls back staged entry automatically
        app.OnDeviceLost();
        CHECK(app.IsGamepadHapticsMuted());
        CHECK(app.StageAndCommitDisplayMetrics(stagedA, true).Code() == ErrorCode::DeviceLost);
        CHECK(app.StagedDisplayMetricsCount() == 0u);
        CHECK(app.QueryDisplayMetrics() == commit2.Value());
        OK(app.RebindDevice(&dev));
        CHECK(!app.IsGamepadHapticsMuted());

        // Auto-mute on Shutdown(): reconnect slot 0, trigger live pulse, call Shutdown() -> sink MUST receive (0, 0)!
        const Result<uint64_t> gen3Res = app.SyncGamepadConnection(0u, true, UINT64_C(0xA102), true);
        CHECK(gen3Res.IsOk());
        OK(app.TriggerGamepadHaptics(0u, 0.8f, 0.5f, 2000u, gen3Res.Value()));
        CHECK(app.ActiveGamepadRumbleCount() == 1u);
        const uint32_t zerosBeforeShutdown = sink.zeroWrites;

        app.Shutdown();
        CHECK(!app.IsInitialized());
        CHECK(sink.zeroWrites == zerosBeforeShutdown + 1u);
        CHECK(sink.Last() != nullptr && !sink.Last()->motors.IsActive());
    }

    devRes.Value().Reset();
    CHECK(heap.ActiveCount() == 0u);
    CHECK(heap.ActiveBytes() == 0u);
    return true;
}

struct Core07KernelHarness {
    EngineApp* app = nullptr;
    bool failPostUpdate = false;
    bool hasPending = false;
    double pendingScale = 0.5;
    double pendingHitstop = 0.100;
    uint32_t commitCount = 0u;
    uint32_t rollbackCount = 0u;
};

struct Core07DeferredTimePlugin final : IPlugin {
    Core07KernelHarness* h = nullptr;
    explicit Core07DeferredTimePlugin(Core07KernelHarness* harness) noexcept : h(harness) {}
    StringView Name() const override { return StringView("Core07.DeferredTime"); }

    Result<void> Build(PluginContext& ctx) override {
        Result<void> r = ctx.RegisterFixedSystem(
            FixedPhase::Decision, StringView("Core07.StageTime"),
            {[](void* raw, float) {
                 auto* x = static_cast<Core07KernelHarness*>(raw);
                 x->hasPending = true;
             },
             h});
        if (r.IsOk()) {
            r = ctx.RegisterStageSystem(
                Stage::PostUpdate, StringView("Core07.FaultPostUpdate"),
                {[](void* raw, float) {
                     auto* x = static_cast<Core07KernelHarness*>(raw);
                     if (x->failPostUpdate) {
                         x->failPostUpdate = false;
                         x->app->AbortFrame(Error{ErrorCode::InternalError, StringView("Core07.Kernel"),
                                                  StringView("injected StagePostUpdate abort"), 7u});
                     }
                 },
                 h});
        }
        if (r.IsOk()) {
            r = ctx.RegisterFixedStepCommit(
                {[](void* raw, uint64_t) {
                     auto* x = static_cast<Core07KernelHarness*>(raw);
                     ++x->commitCount;
                     if (x->hasPending) {
                         (void)x->app->SetTimeScale(x->pendingScale);
                         (void)x->app->TriggerHitstop(x->pendingHitstop);
                         x->hasPending = false;
                     }
                 },
                 h},
                {[](void* raw, uint64_t, Stage, Error) {
                     auto* x = static_cast<Core07KernelHarness*>(raw);
                     ++x->rollbackCount;
                     x->hasPending = false;
                 },
                 h});
        }
        return r;
    }
};

bool RunCore07TimeControlRegressionTests(HeapAllocator& heap) noexcept {
    // ------------------------------------------------------------------------
    // 1. Direct Kernel EngineApp deferred-onCommit rollback & single-apply contract
    //    (verifies C04-01 commit boundary used by Wave 13 e420c34 FeelInput commit).
    // ------------------------------------------------------------------------
    {
        pal::HeadlessHost palHost;
        pal::PlatformHostServices hs = palHost.Services();
        hs.memory = &heap;

        EngineApp kernelApp{};
        Core07KernelHarness h{};
        h.app = &kernelApp;
        OK(kernelApp.Inject(hs));
        void* mem = heap.Allocate(sizeof(Core07DeferredTimePlugin), alignof(Core07DeferredTimePlugin));
        CHECK(mem != nullptr);
        auto* pluginObj = ::new (mem) Core07DeferredTimePlugin(&h);
        Unique<IPlugin> plugin(
            pluginObj,
            [](IPlugin* p, void* ctx) noexcept {
                auto* typed = static_cast<Core07DeferredTimePlugin*>(p);
                typed->~Core07DeferredTimePlugin();
                (void)static_cast<HeapAllocator*>(ctx)->Deallocate(typed, sizeof(Core07DeferredTimePlugin),
                                                                   alignof(Core07DeferredTimePlugin));
            },
            &heap);
        OK(kernelApp.AddPlugin(std::move(plugin)));
        OK(kernelApp.Initialize());

        // Non-default initial time state: timeScale=0.75, active hitstop=0.040s.
        OK(kernelApp.SetTimeScale(0.75));
        OK(kernelApp.TriggerHitstop(0.040));
        const uint64_t triggersBefore = kernelApp.TimeScaleController().HitstopTriggerCount();

        // PostUpdate abort rolls back tick and leaves non-default time state completely untouched.
        h.failPostUpdate = true;
        const Result<void> failStep = kernelApp.StepFixedTicks(1u);
        CHECK(failStep.IsErr());
        CHECK(kernelApp.CurrentTick() == 0u && kernelApp.CommittedTick() == 0u);
        CHECK(h.commitCount == 0u && h.rollbackCount == 1u);
        CHECK(fabs(kernelApp.TimeScale() - 0.75) < 1e-9);
        CHECK(kernelApp.IsHitstopActive() && fabs(kernelApp.HitstopRemainingSeconds() - 0.040) < 1e-6);
        CHECK(kernelApp.TimeScaleController().HitstopTriggerCount() == triggersBefore);

        // Clearing fault and retrying applies SetTimeScale(0.5) + TriggerHitstop(0.100) EXACTLY ONCE.
        OK(kernelApp.StepFixedTicks(1u));
        CHECK(kernelApp.CurrentTick() == 1u && kernelApp.CommittedTick() == 1u);
        CHECK(h.commitCount == 1u && h.rollbackCount == 1u);
        CHECK(fabs(kernelApp.TimeScale() - 0.5) < 1e-9);
        CHECK(kernelApp.IsHitstopActive() && fabs(kernelApp.HitstopRemainingSeconds() - 0.100) < 1e-6);
        CHECK(kernelApp.TimeScaleController().HitstopTriggerCount() == triggersBefore + 1u);

        kernelApp.Shutdown();
        CHECK(kernelApp.Stopped());
    }
    CHECK(heap.ActiveCount() == 0u);
    CHECK(heap.ActiveBytes() == 0u);

    // ------------------------------------------------------------------------
    // 2. Runtime2D script-path SetTimeScale + TriggerHitstop + Haptics
    //    transactional commit & rollback (before-fail, after-fail, idle no-leak,
    //    next-valid-step single-apply, default & non-default initial state,
    //    fixed-step & realtime Stage::PostUpdate fault rollback, Restart reset).
    // ------------------------------------------------------------------------
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto devRes = rhi::NullDevice::Create(heap.Context(), desc);
    CHECK(devRes.IsOk());
    auto& dev = *devRes.Value();

    {
        GameplayW10ScriptHost host{};
        VisibilityFaultCtx visFault{};
        RecordingHapticsSink feelSink{};
        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.device = &dev;
        cfg.scriptHost = &host;
        cfg.gameId = StringView("core07_time_control_test");
        cfg.buildId = StringView("core07-time-1");
        cfg.sessionId = 70070u;
        cfg.initialSceneName = StringView("stage_01");
        cfg.initialLocale = StringView("en-US");
        cfg.width = 640u;
        cfg.height = 384u;
        cfg.enableUi = false;
        cfg.headless = false;
        cfg.workerThreadCount = 0u;
        cfg.simulationMode = SimulationMode::ScriptDriven;
        cfg.simulationModeExplicit = true;
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
        cfg.visibilityJobHookContext = &visFault;
        cfg.visibilityJobHook = &VisibilityFaultHook;

        OK(app.Initialize(cfg));
        app.AttachHapticsSink(&feelSink);
        const Result<uint64_t> padGenRes = app.SyncGamepadConnection(0u, true, UINT64_C(0xC007), true);
        CHECK(padGenRes.IsOk());
        auto drain = [&]() noexcept { dev.CompleteAllSubmissions(); };

        // 2a. Default initial state (1.0, 0.0s) Stage::PostUpdate rollback (camera + timeScale + hitstop + haptics).
        {
            host.mode = GameplayW10ScriptHost::Mode::Idle;
            OK(app.StepFixedTicks(1u));
            drain();

            const ScriptCameraSnapshot camBefore = QueryScriptCameraSnapshot(app);
            const uint64_t stepsBefore = app.CommittedStepCount();
            const uint64_t tickBefore = app.Snapshot().simTick;
            const uint64_t rolledBefore = app.RolledBackStepCount();
            CHECK(fabs(app.GameplayTimeScale() - 1.0) < 1e-6);
            CHECK(!app.IsGameplayHitstopActive());
            CHECK(app.GameplayHitstopRemainingSeconds() == 0.0);
            CHECK(app.ActiveGamepadRumbleCount() == 0u);
            CHECK(feelSink.count == 0u);

            host.mode = GameplayW10ScriptHost::Mode::SetTimeScaleAndHitstopWithCameraAndHaptics;
            host.reqTimeScale = 0.5f;
            host.reqHitstopSec = 0.100f;
            visFault.failNext = true;
            const Result<void> postFail = app.StepFixedTicks(1u);
            drain();
            CHECK(postFail.IsErr() && postFail.Code() == ErrorCode::InternalError);
            CHECK(app.CommittedStepCount() == stepsBefore);
            CHECK(app.Snapshot().simTick == tickBefore);
            CHECK(app.RolledBackStepCount() == rolledBefore + 1u);
            CHECK(fabs(app.GameplayTimeScale() - 1.0) < 1e-6);
            CHECK(!app.IsGameplayHitstopActive());
            CHECK(app.GameplayHitstopRemainingSeconds() == 0.0);
            CHECK(app.ActiveGamepadRumbleCount() == 0u);
            CHECK(feelSink.count == 0u);
            const ScriptCameraSnapshot camAfter = QueryScriptCameraSnapshot(app);
            CHECK(camAfter.cameraGeneration == camBefore.cameraGeneration);
            CHECK(camAfter.shakeTrauma == camBefore.shakeTrauma);
            CHECK(!camAfter.clampToBounds && !camAfter.pixelSnap);

            // Idle next step verifies zero leaked staged feel/camera ops after PostUpdate rollback!
            host.mode = GameplayW10ScriptHost::Mode::Idle;
            OK(app.StepFixedTicks(1u));
            drain();
            CHECK(app.CommittedStepCount() == stepsBefore + 1u);
            CHECK(fabs(app.GameplayTimeScale() - 1.0) < 1e-6);
            CHECK(!app.IsGameplayHitstopActive());
            CHECK(app.GameplayHitstopRemainingSeconds() == 0.0);
            CHECK(app.ActiveGamepadRumbleCount() == 0u);
            CHECK(feelSink.count == 0u);

            // Clear-fault retry commits camera + timeScale + hitstop + haptics EXACTLY ONCE.
            host.mode = GameplayW10ScriptHost::Mode::SetTimeScaleAndHitstopWithCameraAndHaptics;
            host.reqTimeScale = 0.5f;
            host.reqHitstopSec = 0.125f;
            OK(app.StepFixedTicks(1u));
            drain();
            CHECK(app.CommittedStepCount() == stepsBefore + 2u);
            CHECK(fabs(app.GameplayTimeScale() - 0.5) < 1e-6);
            CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.125) < 1e-6);
            CHECK(app.ActiveGamepadRumbleCount() == 1u);
            CHECK(feelSink.count == 1u);

            // Restart cleanly resets timeScale=1.0, clears hitstop, cancels haptics (emitting zero write), and resets camera.
            const uint32_t zerosBeforeRestart = feelSink.zeroWrites;
            OK(app.Restart());
            drain();
            CHECK(fabs(app.GameplayTimeScale() - 1.0) < 1e-6);
            CHECK(!app.IsGameplayHitstopActive());
            CHECK(app.GameplayHitstopRemainingSeconds() == 0.0);
            CHECK(app.ActiveGamepadRumbleCount() == 0u);
            CHECK(feelSink.zeroWrites == zerosBeforeRestart + 1u);
        }

        // 2b. Non-default initial time state: timeScale=0.75, active hitstop=0.040s.
        OK(app.SetGameplayTimeScale(0.75));
        OK(app.TriggerGameplayHitstop(0.040));
        const uint64_t stepsBeforeInvalid = app.CommittedStepCount();
        const uint64_t tickBeforeInvalid = app.Snapshot().simTick;
        const uint64_t rolledBeforeInvalid = app.RolledBackStepCount();
        const uint32_t sinkBeforeNonDefault = feelSink.count;

        // Fail-closed script argument validation (including ErrorLatch on ignored NaN).
        const GameplayW10ScriptHost::Mode invalidTimeModes[6] = {
            GameplayW10ScriptHost::Mode::InvalidTimeScaleNaN,
            GameplayW10ScriptHost::Mode::InvalidTimeScaleNegative,
            GameplayW10ScriptHost::Mode::InvalidTimeScaleOverMax,
            GameplayW10ScriptHost::Mode::InvalidHitstopNaN,
            GameplayW10ScriptHost::Mode::InvalidHitstopNegative,
            GameplayW10ScriptHost::Mode::InvalidHitstopOverMax,
        };
        for (size_t i = 0u; i < 6u; ++i) {
            host.mode = invalidTimeModes[i];
            const Result<void> badRes = app.StepFixedTicks(1u);
            drain();
            CHECK(badRes.IsErr() && badRes.Code() == ErrorCode::InvalidArgument);
            CHECK(app.CommittedStepCount() == stepsBeforeInvalid);
            CHECK(fabs(app.GameplayTimeScale() - 0.75) < 1e-6);
            CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.040) < 1e-4);
        }
        CHECK(app.RolledBackStepCount() == rolledBeforeInvalid + 6u);

        // Pre-FixedSimulate script-stage rollback preserves non-default (0.75, 0.040s).
        host.mode = GameplayW10ScriptHost::Mode::SetTimeScaleAndHitstopThenScriptFail;
        host.reqTimeScale = 0.5f;
        host.reqHitstopSec = 0.100f;
        CHECK(app.StepFixedTicks(1u).IsErr());
        drain();
        CHECK(app.CommittedStepCount() == stepsBeforeInvalid);
        CHECK(app.Snapshot().simTick == tickBeforeInvalid);
        CHECK(app.RolledBackStepCount() == rolledBeforeInvalid + 7u);
        CHECK(fabs(app.GameplayTimeScale() - 0.75) < 1e-6);
        CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.040) < 1e-4);

        // PostUpdate rollback on non-default (0.75, 0.040s) preserves non-default state & emits 0 haptics!
        host.mode = GameplayW10ScriptHost::Mode::SetTimeScaleAndHitstopWithCameraAndHaptics;
        host.reqTimeScale = 0.5f;
        host.reqHitstopSec = 0.100f;
        visFault.failNext = true;
        const Result<void> nonDefPostFail = app.StepFixedTicks(1u);
        drain();
        CHECK(nonDefPostFail.IsErr() && nonDefPostFail.Code() == ErrorCode::InternalError);
        CHECK(app.CommittedStepCount() == stepsBeforeInvalid);
        CHECK(app.Snapshot().simTick == tickBeforeInvalid);
        CHECK(app.RolledBackStepCount() == rolledBeforeInvalid + 8u);
        CHECK(fabs(app.GameplayTimeScale() - 0.75) < 1e-6);
        CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.040) < 1e-4);
        CHECK(feelSink.count == sinkBeforeNonDefault);

        // Idle step after non-default PostUpdate rollback preserves (0.75, 0.040s) with 0 leaked ops.
        host.mode = GameplayW10ScriptHost::Mode::Idle;
        OK(app.StepFixedTicks(1u));
        drain();
        CHECK(app.CommittedStepCount() == stepsBeforeInvalid + 1u);
        CHECK(fabs(app.GameplayTimeScale() - 0.75) < 1e-6);
        CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.040) < 1e-4);
        CHECK(feelSink.count == sinkBeforeNonDefault);

        // 2c. Clean StepFixedTicks(1) applies script SetTimeScale(0.5) + TriggerHitstop(0.125f) cleanly.
        //     (0.125f is exact in binary float32 so 2 * 0.0625s hits exact zero ticks.)
        const uint64_t stepsBeforeClean = app.CommittedStepCount();
        host.mode = GameplayW10ScriptHost::Mode::SetTimeScaleAndHitstop;
        host.reqTimeScale = 0.5f;
        host.reqHitstopSec = 0.125f;
        OK(app.StepFixedTicks(1u));
        drain();
        CHECK(app.CommittedStepCount() == stepsBeforeClean + 1u);
        CHECK(fabs(app.GameplayTimeScale() - 0.5) < 1e-6);
        CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.125) < 1e-6);

        // UI clock advances while hitstop freezes gameplay; zero catch-up burst on expiry; then 0.5x slow-mo.
        const uint64_t stepsFrozen = app.CommittedStepCount();
        OK(app.AdvanceFrame(0.0625));
        drain();
        CHECK(app.CommittedStepCount() == stepsFrozen);
        CHECK(NearF(app.CurrentClockState().uiUnscaledDt, 0.0625f, 1e-4f));
        CHECK(NearF(app.CurrentClockState().visualDt, 0.0f, 1e-6f));
        CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.0625) < 1e-5);

        OK(app.AdvanceFrame(0.0625));
        drain();
        CHECK(app.CommittedStepCount() == stepsFrozen);
        CHECK(NearF(app.CurrentClockState().uiUnscaledDt, 0.0625f, 1e-4f));
        CHECK(!app.IsGameplayHitstopActive());

        OK(app.AdvanceFrame(1.0 / 60.0));
        drain();
        CHECK(app.CommittedStepCount() == stepsFrozen);
        CHECK(NearF(app.InterpolationAlpha(), 0.5f, 1e-3f));
        CHECK(NearF(app.CurrentClockState().uiUnscaledDt, static_cast<float>(1.0 / 60.0), 1e-4f));

        OK(app.AdvanceFrame(1.0 / 60.0));
        drain();
        CHECK(app.CommittedStepCount() == stepsFrozen + 1u);
        CHECK(NearF(app.InterpolationAlpha(), 0.0f, 1e-3f));

        // 2d. Realtime AdvanceFrame(1/60) Stage::PostUpdate rollback & clean retry:
        //     failed frame MUST NOT freeze retry frame with leaked hitstop!
        OK(app.SetGameplayTimeScale(1.0));
        app.ClearGameplayHitstop();
        app.CancelAllGamepadHaptics();
        {
            const uint64_t rtStepsBefore = app.CommittedStepCount();
            const uint64_t rtTickBefore = app.Snapshot().simTick;
            const uint32_t rtSinkBefore = feelSink.count;

            host.mode = GameplayW10ScriptHost::Mode::SetTimeScaleAndHitstopWithCameraAndHaptics;
            host.reqTimeScale = 0.5f;
            host.reqHitstopSec = 0.125f;
            visFault.failNext = true;
            const Result<void> rtFail = app.AdvanceFrame(1.0 / 60.0);
            drain();
            CHECK(rtFail.IsErr() && rtFail.Code() == ErrorCode::InternalError);
            CHECK(app.CommittedStepCount() == rtStepsBefore);
            CHECK(app.Snapshot().simTick == rtTickBefore);
            CHECK(fabs(app.GameplayTimeScale() - 1.0) < 1e-6);
            CHECK(!app.IsGameplayHitstopActive());
            CHECK(app.GameplayHitstopRemainingSeconds() == 0.0);
            CHECK(app.ActiveGamepadRumbleCount() == 0u);
            CHECK(feelSink.count == rtSinkBefore);

            // Clearing fault and retrying AdvanceFrame(1/60) commits EXACTLY 1 step (not frozen by leaked hitstop!).
            host.mode = GameplayW10ScriptHost::Mode::SetTimeScaleAndHitstopWithCameraAndHaptics;
            host.reqTimeScale = 0.5f;
            host.reqHitstopSec = 0.125f;
            OK(app.AdvanceFrame(1.0 / 60.0));
            drain();
            CHECK(app.CommittedStepCount() == rtStepsBefore + 1u);
            CHECK(app.LastFrameReport().committedSteps == 1u);
            CHECK(fabs(app.GameplayTimeScale() - 0.5) < 1e-6);
            CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.125) < 1e-5);
            CHECK(NearF(app.CurrentClockState().visualDt, 0.0f, 1e-6f));
            CHECK(NearF(app.CurrentClockState().uiUnscaledDt, static_cast<float>(1.0 / 60.0), 1e-4f));
            CHECK(app.ActiveGamepadRumbleCount() == 1u);
            CHECK(feelSink.count == rtSinkBefore + 1u);
        }

        // 2e. Realtime-driven multi-substep AdvanceFrame(0.05) (3 candidate substeps):
        //     step 1 requests SetTimeScale(0.5) + TriggerHitstop(0.100f) -> halts remaining substeps cleanly!
        OK(app.SetGameplayTimeScale(1.0));
        app.ClearGameplayHitstop();
        app.CancelAllGamepadHaptics();
        const uint64_t multiStartSteps = app.CommittedStepCount();
        host.mode = GameplayW10ScriptHost::Mode::SetTimeScaleAndHitstop;
        host.reqTimeScale = 0.5f;
        host.reqHitstopSec = 0.100f;
        OK(app.AdvanceFrame(0.05));
        drain();
        CHECK(app.CommittedStepCount() == multiStartSteps + 1u);
        CHECK(app.LastFrameReport().committedSteps == 1u);
        CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.100) < 1e-4);
        CHECK(fabs(app.GameplayTimeScale() - 0.5) < 1e-6);
        CHECK(NearF(app.CurrentClockState().uiUnscaledDt, 0.05f, 1e-4f));
        CHECK(NearF(app.CurrentClockState().visualDt, 0.0f, 1e-6f));

        app.Shutdown();
        CHECK(!app.IsInitialized());
    }

    // ------------------------------------------------------------------------
    // 3. Multi-worker (workerThreadCount = 2) Stage::PostUpdate feel rollback
    //    (verifies concurrent visibility pass rollback matches single-thread).
    // ------------------------------------------------------------------------
    {
        GameplayW10ScriptHost host{};
        VisibilityFaultCtx visFault{};
        RecordingHapticsSink feelSink{};
        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.device = &dev;
        cfg.scriptHost = &host;
        cfg.gameId = StringView("core07_mt_time_control_test");
        cfg.buildId = StringView("core07-mt-1");
        cfg.sessionId = 70071u;
        cfg.initialSceneName = StringView("stage_01");
        cfg.initialLocale = StringView("en-US");
        cfg.width = 640u;
        cfg.height = 384u;
        cfg.enableUi = false;
        cfg.headless = false;
        cfg.workerThreadCount = 2u;
        cfg.simulationMode = SimulationMode::ScriptDriven;
        cfg.simulationModeExplicit = true;
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
        cfg.visibilityJobHookContext = &visFault;
        cfg.visibilityJobHook = &VisibilityFaultHook;

        OK(app.Initialize(cfg));
        app.AttachHapticsSink(&feelSink);
        OK(app.SyncGamepadConnection(0u, true, UINT64_C(0xC008), true));
        auto drain = [&]() noexcept { dev.CompleteAllSubmissions(); };

        OK(app.SetGameplayTimeScale(0.75));
        OK(app.TriggerGameplayHitstop(0.040));
        const uint64_t mtStepsBefore = app.CommittedStepCount();

        host.mode = GameplayW10ScriptHost::Mode::SetTimeScaleAndHitstopWithCameraAndHaptics;
        host.reqTimeScale = 0.5f;
        host.reqHitstopSec = 0.125f;
        visFault.failNext = true;
        CHECK(app.StepFixedTicks(1u).IsErr());
        drain();
        CHECK(app.CommittedStepCount() == mtStepsBefore);
        CHECK(fabs(app.GameplayTimeScale() - 0.75) < 1e-6);
        CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.040) < 1e-4);
        CHECK(feelSink.count == 0u);

        host.mode = GameplayW10ScriptHost::Mode::Idle;
        OK(app.StepFixedTicks(1u));
        drain();
        CHECK(app.CommittedStepCount() == mtStepsBefore + 1u);
        CHECK(fabs(app.GameplayTimeScale() - 0.75) < 1e-6);
        CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.040) < 1e-4);
        CHECK(feelSink.count == 0u);

        host.mode = GameplayW10ScriptHost::Mode::SetTimeScaleAndHitstopWithCameraAndHaptics;
        host.reqTimeScale = 0.5f;
        host.reqHitstopSec = 0.125f;
        OK(app.StepFixedTicks(1u));
        drain();
        CHECK(app.CommittedStepCount() == mtStepsBefore + 2u);
        CHECK(fabs(app.GameplayTimeScale() - 0.5) < 1e-6);
        CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.125) < 1e-6);
        CHECK(feelSink.count == 1u);

        app.Shutdown();
        CHECK(!app.IsInitialized());
    }

    devRes.Value().Reset();
    CHECK(heap.ActiveCount() == 0u);
    CHECK(heap.ActiveBytes() == 0u);
    return true;
}

bool RunCore27RuntimeScriptWorldTests(HeapAllocator& heap) noexcept {
    using namespace nova::input;
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto devRes = rhi::NullDevice::Create(heap.Context(), desc);
    CHECK(devRes.IsOk());
    auto& dev = *devRes.Value();

    constexpr ActionId kHighActA = UINT64_C(0xCAFEBABE00000001);
    constexpr ActionId kHighActB = UINT64_C(0xCAFEBABE00000002);
    constexpr ComboId kDashStrike64 = UINT64_C(0x8195bb05ae1bec18);
    constexpr uint32_t kKeyJ = 74u;
    constexpr uint32_t kKeyK = 75u;

    struct Core27ScriptHost final : IScriptHost2D {
        bool checkDtOk = false;
        bool checkBufferedOk = false;
        bool checkComboOk = false;
        bool checkSpineOk = false;
        bool failAfterSpineStage = false;
        uint32_t stepCalls = 0u;

        bool SupportsWorldContext() const noexcept override { return true; }
        Result<void> LoadSource(StringView, StringView) noexcept override { return Result<void>::Success(); }
        Result<void> TryReload(StringView, StringView) noexcept override { return Result<void>::Success(); }
        Result<void> ResetWorld(IScriptWorldContext&) noexcept override { return Result<void>::Success(); }
        Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
            ++stepCalls;
            const ScriptStepInfo info = world.StepInfo();
            checkDtOk = (info.fixedDt == (1.0 / 60.0)) &&
                        (info.fixedDt != static_cast<double>(static_cast<float>(1.0 / 60.0)));

            if (stepCalls == 1u) {
                // Verify 64-bit buffered action IDs (> UINT32_MAX) are NOT dropped.
                const uint32_t bufCount = world.BufferedActionCount();
                bool foundHighA = false;
                for (uint32_t i = 0u; i < bufCount; ++i) {
                    if (world.BufferedActionIdAt(i) == kHighActA) {
                        foundHighA = true;
                    }
                }
                const bool truncMiss = !world.ConsumeBufferedAction(kHighActA & UINT64_C(0xFFFFFFFF));
                const bool hit1 = world.ConsumeBufferedAction(kHighActA);
                const bool hit2 = !world.ConsumeBufferedAction(kHighActA);
                checkBufferedOk = foundHighA && truncMiss && hit1 && hit2;
            } else if (stepCalls == 3u) {
                // Step 2 committed the 2nd key of dash_strike (0x8195bb05ae1bec18); verify Step 3 reads
                // the lossless 64-bit combo match without <= UINT32_MAX dropping!
                const uint32_t cCount = world.ActiveComboMatchCount();
                const uint64_t c0 = cCount > 0u ? world.ActiveComboMatchIdAt(0u) : 0u;
                checkComboOk = (cCount == 1u) && (c0 == kDashStrike64) && world.HasComboMatch(kDashStrike64) &&
                               !world.HasComboMatch(kDashStrike64 & UINT64_C(0xFFFFFFFF));

                // Verify real RuntimeScriptWorld SpineProvider staging, negative rejection & event readback.
                ScriptSpineMixRuleCmd badMix{ScriptEntityUuid{1u, 10u}, 0u, 1u, 0u, 0.2f};
                ScriptSpineMixRuleCmd goodMix{ScriptEntityUuid{1u, 10u}, 0u, 1u, 2u, 0.2f};
                ScriptSpineEventVfxRuleCmd goodEvt{ScriptEntityUuid{1u, 10u}, 0u, 9u, 0xE001u, 0u, 2u, 0xFFFFFFFFu, 1.0f};
                if (failAfterSpineStage) {
                    const Result<void> okMix = world.StageSpineMixRule(goodMix);
                    const Result<void> okEvt = world.StageSpineEventVfxRule(goodEvt);
                    const Result<void> badRes = world.StageSpineMixRule(badMix);
                    checkSpineOk = okMix.IsOk() && okEvt.IsOk() && badRes.IsErr() &&
                                   badRes.Code() == ErrorCode::InvalidArgument;
                    return badRes;
                }
                const Result<void> okMix = world.StageSpineMixRule(goodMix);
                const Result<void> okEvt = world.StageSpineEventVfxRule(goodEvt);
                ScriptSpineAnimEventSummary evOut{};
                const bool emptyEv = (world.SpineAnimationEventCount() == 0u) &&
                                     !world.ReadSpineAnimationEventAt(0u, evOut);
                checkSpineOk = okMix.IsOk() && okEvt.IsOk() && emptyEv;
            }
            return Result<void>::Success();
        }
        Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return Result<void>::Success(); }
        Result<void> Reset() noexcept override { return Result<void>::Success(); }
        Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& outCount) const noexcept override {
            outCount = 0u;
            return Result<void>::Success();
        }
        Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return Result<void>::Success(); }
        uint32_t CurrentVersion() const noexcept override { return 1u; }
        uint32_t BindingFailureCount() const noexcept override { return 0u; }
        StringView LastDiagnostic() const noexcept override { return StringView("ok"); }
    };

    {
        Core27ScriptHost host{};
        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.device = &dev;
        cfg.scriptHost = &host;
        cfg.gameId = StringView("core27_runtime_script_world_test");
        cfg.buildId = StringView("core27-rsw-1");
        cfg.sessionId = 27001u;
        cfg.initialSceneName = StringView("stage_01");
        cfg.initialLocale = StringView("en-US");
        cfg.width = 640u;
        cfg.height = 384u;
        cfg.fixedDeltaSeconds = 1.0 / 60.0;
        cfg.enableUi = false;
        cfg.headless = false;
        cfg.workerThreadCount = 0u;
        cfg.simulationMode = SimulationMode::ScriptDriven;
        cfg.simulationModeExplicit = true;
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitRequired;

        ActionDef actions[2]{};
        actions[0].actionId = kHighActA;
        actions[0].type = ActionValueType::Button;
        actions[0].aggregate = AggregateMode::MaxMagnitude;
        actions[0].bufferTicks = 4u;
        actions[1].actionId = kHighActB;
        actions[1].type = ActionValueType::Button;
        actions[1].aggregate = AggregateMode::MaxMagnitude;
        actions[1].bufferTicks = 4u;
        cfg.customActions = Span<const ActionDef>(actions, 2u);

        InputBinding bindings[2]{};
        bindings[0].stableBindingId = UINT64_C(0xA001);
        bindings[0].actionId = kHighActA;
        bindings[0].device = DeviceKind::Keyboard;
        bindings[0].primaryCode = kKeyJ;
        bindings[1].stableBindingId = UINT64_C(0xA002);
        bindings[1].actionId = kHighActB;
        bindings[1].device = DeviceKind::Keyboard;
        bindings[1].primaryCode = kKeyK;
        cfg.customBindings = Span<const InputBinding>(bindings, 2u);

        ComboPattern combos[1]{};
        combos[0].comboId = kDashStrike64;
        combos[0].kind = ComboKind::Sequence;
        combos[0].stepCount = 2u;
        combos[0].steps[0] = kHighActA;
        combos[0].steps[1] = kHighActB;
        combos[0].maxStepGapNs = UINT64_C(500000000);
        combos[0].maxTotalWindowNs = UINT64_C(1000000000);
        combos[0].strictOrder = false;
        combos[0].consumeOnTrigger = true;
        combos[0].priority = 10;
        cfg.comboPatterns = Span<const ComboPattern>(combos, 1u);

        OK(app.Initialize(cfg));
        auto drain = [&]() noexcept { dev.CompleteAllSubmissions(); };

        // Step 1: Press key J -> buffers 64-bit kHighActA (> UINT32_MAX) and starts dash_strike combo.
        OK(app.FeedKey(kKeyJ, true));
        OK(app.StepFixedTicks(1u));
        drain();
        CHECK(host.checkDtOk);
        CHECK(host.checkBufferedOk);

        // Step 2: Press key K -> CommitStep evaluates 64-bit dash_strike (0x8195bb05ae1bec18) into LastComboMatches.
        OK(app.FeedKey(kKeyJ, false));
        OK(app.FeedKey(kKeyK, true));
        OK(app.StepFixedTicks(1u));
        drain();

        // Step 3a: StepWorld reads 64-bit dash_strike combo + tests SpineProvider rollback on invalid mix rule.
        OK(app.FeedKey(kKeyK, false));
        host.failAfterSpineStage = true;
        const Result<void> rbRes = app.StepFixedTicks(1u);
        drain();
        CHECK(rbRes.IsErr() && rbRes.Code() == ErrorCode::InvalidArgument);
        CHECK(host.checkComboOk && host.checkSpineOk);

        // Step 3b: Retry cleanly -> preserves 64-bit combo match across rollback and commits Spine staging cleanly.
        host.stepCalls = 2u;
        host.failAfterSpineStage = false;
        host.checkComboOk = false;
        host.checkSpineOk = false;
        OK(app.StepFixedTicks(1u));
        drain();
        CHECK(host.checkDtOk && host.checkComboOk && host.checkSpineOk);

        app.Shutdown();
        CHECK(!app.IsInitialized());
    }

    devRes.Value().Reset();
    CHECK(heap.ActiveCount() == 0u);
    CHECK(heap.ActiveBytes() == 0u);
    return true;
}

} // namespace

int main() {
    HeapAllocator heap;
    if (!RunRuntimeGameplayW10Tests(heap)) {
        fprintf(stderr, "nova_runtime_gameplay_w10_tests: FAILED (W10)\n");
        return 1;
    }
    if (!RunRuntimeWave12Tests(heap)) {
        fprintf(stderr, "nova_runtime_gameplay_w10_tests: FAILED (W12)\n");
        return 1;
    }
    if (!RunCore07TimeControlRegressionTests(heap)) {
        fprintf(stderr, "nova_runtime_gameplay_w10_tests: FAILED (CORE-07)\n");
        return 1;
    }
    if (!RunCore27RuntimeScriptWorldTests(heap)) {
        fprintf(stderr, "nova_runtime_gameplay_w10_tests: FAILED (CORE-27)\n");
        return 1;
    }
    if (heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u) {
        fprintf(stderr, "nova_runtime_gameplay_w10_tests: MEMORY LEAK (allocs=%llu bytes=%llu)\n",
                static_cast<unsigned long long>(heap.ActiveCount()),
                static_cast<unsigned long long>(heap.ActiveBytes()));
        return 1;
    }
    printf("nova_runtime_gameplay_w10_tests: ALL PASSED (W10 + W12 + CORE-07 + CORE-27, 0 leaks)\n");
    return 0;
}
