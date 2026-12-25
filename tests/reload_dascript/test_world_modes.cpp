// Link this consumer independently against each production bridge. Only the world is a test double.
#include "mock_script_world.hpp"
#include "script_host_2d.hpp"
#if NOVA_TEST_NANO
#include "runtime2d_nano_aot_host.hpp"
#else
#include "world_fixture.hpp"
#endif

#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {
using namespace nova;
using namespace nova::runtime2d;

#define REQUIRE(expr) do { if (!(expr)) { fprintf(stderr, "FAIL line=%d %s\n", __LINE__, #expr); return false; } } while (false)

bool ExerciseWorld(AllocatorContext alloc) {
    test::MockScriptWorldContext world;
#if NOVA_TEST_NANO
    web_r2d::NanoAotScriptHost2D host;
    const StringView source{};
#else
    DasScriptHost2D host;
    const StringView source(kWorldFixture, sizeof(kWorldFixture) - 1u);
#endif
    REQUIRE(host.Initialize(alloc).IsOk());
    ScriptFieldSchemaDesc schema{};
    schema.typeGuid = world.typeGuid;
    schema.fieldCount = 3u;
    for (uint32_t i = 0; i < schema.fieldCount; ++i) {
        schema.fields[i].stableFieldId = i + 1u;
        schema.fields[i].exactTypeGuid = i == 2u ? 2u : 1u;
    }
    REQUIRE(host.BindFieldSchema(schema).IsOk());
    const auto load = host.LoadSource(StringView("nova_project_rules.das"), source);
    if (load.IsErr()) {
        const auto diag = host.LastDiagnostic();
        fprintf(stderr, "Load failed: %.*s\n", static_cast<int>(diag.Size()), diag.Data());
    }
    REQUIRE(load.IsOk());
    REQUIRE(host.SupportsWorldContext() && host.BoundTypeGuid() == world.typeGuid);
    world.stepInfo.worldKey = 17u;
    world.stepInfo.fixedDt = 1.0f / 60.0f;
    world.stepInfo.levelId = 1u;
    world.activeReceipts[0] = {9u, 7, 0u};
    world.activeReceipts[1] = {70u, 4, 1u};
    world.activeReceipts[2] = {4294967305ull, 7, 0u};
    world.activeCount = 3u;
    world.stepInfo.phase = ScriptCallPhase::ResetCandidate;
#if !NOVA_TEST_NANO
    REQUIRE(host.PrepareReloadWithSchema(StringView("world.das"), source, schema).IsOk());
    REQUIRE(host.ResetWorld(world).Code() == ErrorCode::InvalidState);
    REQUIRE(world.spawnCount == 0u && world.spriteCount == 0u && !world.latch.hasError);
    REQUIRE(host.Reset().Code() == ErrorCode::InvalidState);
    REQUIRE(host.HasPreparedReload() && host.CurrentVersion() == 1u);
    host.CancelPreparedReload();
    REQUIRE(host.ImportState(Span<const ScriptFieldKV>()).IsOk());
#endif
    REQUIRE(host.ResetWorld(world).IsOk());
    REQUIRE(world.ackCount == 0u && world.activeCount == 3u);
    REQUIRE(!world.latch.hasError && world.spawnCount == 2u && world.spriteCount == 2u);
    REQUIRE(world.ReadFieldBool(world.typeGuid, 3u, false).Value());

    world.stepInfo.phase = ScriptCallPhase::FixedStep;
    world.actionCount = 1u;
    world.actions[0].actionId = 1u;
    world.actions[0].x = 0.75f;
    world.entityCount = 1u;
    world.entities[0].uuid = ScriptEntityUuid{1u, 1u};
    world.entities[0].hp = 100;
    world.uiEventCount = 1u;
    memcpy(world.uiEvents[0].actionName, "ui_action", sizeof("ui_action"));
    const uint32_t version = host.CurrentVersion();
    for (uint32_t tick = 1; tick <= 2u; ++tick) {
        if (tick == 2u) {
            const auto failed = host.TryReload(StringView("invalid.das"), StringView("options gen2\ndef !!!"));
#if NOVA_TEST_NANO
            REQUIRE(failed.Code() == ErrorCode::UnsupportedPlatform);
#else
            REQUIRE(failed.IsErr() && failed.Code() != ErrorCode::UnsupportedPlatform);
#endif
            REQUIRE(host.CurrentVersion() == version && host.SupportsWorldContext());
        }
        world.ResetStepTelemetry();
        world.stepInfo.simTick = tick;
#if !NOVA_TEST_NANO
        if (tick == 1u) {
            REQUIRE(host.PrepareReloadWithSchema(StringView("world.das"), source, schema).IsOk());
            REQUIRE(host.StepWorld(world).Code() == ErrorCode::InvalidState);
            REQUIRE(!world.latch.hasError && world.rngSteps == 0u && world.transformCount == 0u);
            REQUIRE(world.propsCount == 0u && world.cameraCount == 0u && world.vfxCount == 0u);
            REQUIRE(host.CurrentVersion() == version && host.PreparedVersion() == version + 1u);
            host.CancelPreparedReload();
        }
#endif
        REQUIRE(host.StepWorld(world).IsOk());
        REQUIRE(world.ackCount == 3u && world.activeCount == 0u);
        REQUIRE(world.ackedIds[0] == 70u && world.ackedIds[1] == 9u && world.ackedIds[2] == 4294967305ull);
        REQUIRE(!world.latch.hasError && world.rngSteps == 1u && world.transformCount == 1u);
        REQUIRE(world.propsCount == 1u && world.cameraCount == 1u && world.vfxCount == 1u);
        REQUIRE(world.lastUiBindI32 == static_cast<int32_t>(tick * 10u));
        REQUIRE(world.ReadFieldI64(world.typeGuid, 1u, -1).Value() == world.lastUiBindI32);
        uint32_t xBits = 0u;
        memcpy(&xBits, &world.lastTransform.x, sizeof(xBits));
        printf("WORLD tick=%u score=%d x=%08x rng=%llu\n", tick, world.lastUiBindI32, xBits,
               static_cast<unsigned long long>(world.rng.State()));
    }
    printf("PASS WORLD receipts reset sparse mixed compacted empty\n");
    // TD-017: exercise the last valid reader index in each real VM. Only the final
    // event scores, so neither an empty tail nor replay of a previous slot can pass.
    static_assert(kScriptMaxUiEventsPerStep == 32u);
    const uint32_t sizes[] = {0u, 16u, 17u, 32u, 1u, 0u};
    int32_t expected = 20;
    for (uint32_t count : sizes) {
        world.ResetStepTelemetry();
        ++world.stepInfo.simTick;
        world.uiEventCount = count;
        for (uint32_t i = 0u; i < count; ++i) {
            ScriptUiActionEvent& ev = world.uiEvents[i];
            ev.sequence = i + 1u;
            ev.actionId = 100u + i;
            snprintf(ev.sourceId, sizeof(ev.sourceId), "button_%u", i);
            snprintf(ev.argUtf8, sizeof(ev.argUtf8), "事件%u", i);
            memcpy(ev.windowId, "hud", sizeof("hud"));
            const char* name = i + 1u == count ? "ui_action" : "ignored";
            memcpy(ev.actionName, name, strlen(name) + 1u);
        }
        REQUIRE(host.StepWorld(world).IsOk());
        expected += count ? 10 : 0;
        REQUIRE(!world.latch.hasError && world.vfxCount == (count ? 1u : 0u));
        REQUIRE(world.lastUiBindI32 == expected);
        REQUIRE(world.ReadFieldI64(world.typeGuid, 1u, -1).Value() == expected);
        printf("WORLD ui_events=%u score=%d\n", count, expected);
    }

    // The action map is a complete snapshot, independent of the UI event queue.
    // Put the only movement action at the tail to exercise the real script lookup.
    const uint32_t actionCounts[] = {32u, 33u, 64u, 1u};
    for (uint32_t count : actionCounts) {
        ++world.stepInfo.simTick;
        world.ResetStepTelemetry();
        world.actionCount = count;
        for (uint32_t i = 0u; i < count; ++i) {
            world.actions[i] = ScriptActionState{i + 2u};
        }
        world.actions[count - 1u] = ScriptActionState{1u, 0.75f, -0.375f};
#if NOVA_TEST_NANO
        if (count == 64u) {
            // An oversized custom world must be rejected before running any script.
            const uint64_t previousRng = world.rng.State();
            world.actionCount = 65u;
            REQUIRE(host.StepWorld(world).Code() == ErrorCode::OutOfCapacity);
            REQUIRE(world.latch.hasError && world.rng.State() == previousRng && world.rngSteps == 0u);
            REQUIRE(world.transformCount == 0u && world.uiBindI32Count == 0u);
            printf("WORLD actions=65 rejected_before_script=1\n");
            world.ResetStepTelemetry();
            world.actionCount = count;
        }
#endif
        REQUIRE(host.StepWorld(world).IsOk());
        REQUIRE(!world.latch.hasError && world.rngSteps == 1u && world.transformCount == 1u);
        REQUIRE(world.lastTransform.x > 1.99f && world.lastTransform.x < 2.01f);
        REQUIRE(world.lastTransform.y > -1.01f && world.lastTransform.y < -0.99f);
        REQUIRE(world.lastUiBindI32 == expected);
        printf("WORLD actions=%u tail_move=1 score=%d\n", count, expected);
    }

    // Run the identical restore sequence through both production hosts. A
    // rejected final entry must not overwrite an earlier mutable field.
    schema.fields[3] = ScriptFieldDesc{4u, 1u, 42, ScriptFieldReadable | ScriptFieldObserve};
    schema.fieldCount = 4u;
    REQUIRE(host.BindFieldSchema(schema).IsOk());
    const ScriptFieldKV good[] = {{1u, 37}};
    const ScriptFieldKV rejected[] = {{1u, 99}, {4u, 42}};
    REQUIRE(host.ImportState(Span<const ScriptFieldKV>(good, 1u)).IsOk());
    REQUIRE(host.ImportState(Span<const ScriptFieldKV>(rejected, 2u)).Code() == ErrorCode::IncompatibleContent);
    ScriptFieldSchemaDesc narrowed = schema;
    narrowed.fields[0].flags &= ~ScriptFieldWritable;
    REQUIRE(host.BindFieldSchema(narrowed).Code() == ErrorCode::IncompatibleContent);
    ScriptFieldKV exported[kMaxScriptFields]{};
    uint32_t count = 0u;
    REQUIRE(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    REQUIRE(count == 1u && exported[0].fieldId == 1u && exported[0].value == 37);
    REQUIRE(host.ImportState(Span<const ScriptFieldKV>(rejected, 1u)).IsOk());
    REQUIRE(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    REQUIRE(count == 1u && exported[0].fieldId == 1u && exported[0].value == 99);

    // Wave 11 + CORE-28 U2/U3/U4: Spatial queries & Camera2D feel controls parity + fail-closed rejection.
    world.entityCount = 8u;
    // Entity 0: at (0, 0), 20x20, uuid (1, 100) — inside rect [-10, -10, 35, 35] & radius 25
    world.entities[0] = ScriptEntitySnapshot{};
    world.entities[0].uuid = ScriptEntityUuid{1u, 100u};
    world.entities[0].world = ScriptTransform2D{0.0f, 0.0f, 0.0f, 1.0f, 1.0f};
    world.entities[0].local = world.entities[0].world;
    world.entities[0].width = 20.0f;
    world.entities[0].height = 20.0f;
    world.entities[0].alive = true;
    // Entity 1: at (20, 0), 10x10, uuid (1, 200) — distance 20 from (0,0), equidistant with Entity 2
    world.entities[1] = ScriptEntitySnapshot{};
    world.entities[1].uuid = ScriptEntityUuid{1u, 200u};
    world.entities[1].world = ScriptTransform2D{20.0f, 0.0f, 0.0f, 1.0f, 1.0f};
    world.entities[1].local = world.entities[1].world;
    world.entities[1].width = 10.0f;
    world.entities[1].height = 10.0f;
    world.entities[1].alive = true;
    // Entity 2: at (-20, 0), 10x10, uuid (1, 150) — smaller UUID than 200 at same dist=20 from origin (tie-break test!)
    // Also AABB [-25,-5]..[-15,5] does NOT overlap rect [-10,-10,35,35], DOES overlap radius 25 from (0,0).
    world.entities[2] = ScriptEntitySnapshot{};
    world.entities[2].uuid = ScriptEntityUuid{1u, 150u};
    world.entities[2].world = ScriptTransform2D{-20.0f, 0.0f, 0.0f, 1.0f, 1.0f};
    world.entities[2].local = world.entities[2].world;
    world.entities[2].width = 10.0f;
    world.entities[2].height = 10.0f;
    world.entities[2].alive = true;
    // Entity 3: at (40, 0), 20x20, uuid (1, 300) — AABB [30,-10]..[50,10] overlaps rect [-10,-10,35,35] via bounds,
    // and closest point to (0,0) is (30,0) -> outside radius 25.
    world.entities[3] = ScriptEntitySnapshot{};
    world.entities[3].uuid = ScriptEntityUuid{1u, 300u};
    world.entities[3].world = ScriptTransform2D{40.0f, 0.0f, 0.0f, 1.0f, 1.0f};
    world.entities[3].local = world.entities[3].world;
    world.entities[3].width = 20.0f;
    world.entities[3].height = 20.0f;
    world.entities[3].alive = true;
    // Entity 4: dead entity at (5, 5), uuid (1, 50) — must be skipped by all spatial queries!
    world.entities[4] = ScriptEntitySnapshot{};
    world.entities[4].uuid = ScriptEntityUuid{1u, 50u};
    world.entities[4].world = ScriptTransform2D{5.0f, 5.0f, 0.0f, 1.0f, 1.0f};
    world.entities[4].local = world.entities[4].world;
    world.entities[4].width = 10.0f;
    world.entities[4].height = 10.0f;
    world.entities[4].alive = false;
    // Entity 5 (CORE-28 U2): live but INACTIVE entity at origin (0, 0), uuid (1, 55) — both VMs must skip!
    world.entities[5] = ScriptEntitySnapshot{};
    world.entities[5].uuid = ScriptEntityUuid{1u, 55u};
    world.entities[5].world = ScriptTransform2D{0.0f, 0.0f, 0.0f, 1.0f, 1.0f};
    world.entities[5].local = world.entities[5].world;
    world.entities[5].width = 20.0f;
    world.entities[5].height = 20.0f;
    world.entities[5].alive = true;
    world.entities[5].active = false;
    world.entities[5].layerMask = 1u;
    // Entity 6 (CORE-28 U3): live & active entity at origin with layerMask=0, uuid (1, 66) — both VMs must skip!
    world.entities[6] = ScriptEntitySnapshot{};
    world.entities[6].uuid = ScriptEntityUuid{1u, 66u};
    world.entities[6].world = ScriptTransform2D{0.0f, 0.0f, 0.0f, 1.0f, 1.0f};
    world.entities[6].local = world.entities[6].world;
    world.entities[6].width = 20.0f;
    world.entities[6].height = 20.0f;
    world.entities[6].alive = true;
    world.entities[6].active = true;
    world.entities[6].layerMask = 0u;
    // Entity 7 (CORE-28 U4): live & active off-center sprite at (36, 0), 40x20 pivot=(0,0.5) => AABB [36,76]x[-10,10].
    // Symmetric fallback [16,56] would falsely hit rect [-10,-10,35,35] and radius 25; authoritative AABB misses both!
    world.entities[7] = ScriptEntitySnapshot{};
    world.entities[7].uuid = ScriptEntityUuid{1u, 77u};
    world.entities[7].world = ScriptTransform2D{36.0f, 0.0f, 0.0f, 1.0f, 1.0f};
    world.entities[7].local = world.entities[7].world;
    world.entities[7].width = 40.0f;
    world.entities[7].height = 20.0f;
    world.entities[7].alive = true;
    world.entities[7].active = true;
    world.entities[7].layerMask = 1u;
    world.entities[7].hasWorldAabb = true;
    world.entities[7].aabbMinX = 36.0;
    world.entities[7].aabbMinY = -10.0;
    world.entities[7].aabbMaxX = 76.0;
    world.entities[7].aabbMaxY = 10.0;

    world.actionCount = 1u;
    world.actions[0] = ScriptActionState{1u, 0.0f, 0.0f, false, false, false, false};
    world.uiEventCount = 0u;

    // Tick 100: positive parity across all 7 Wave 11 gameplay APIs.
    world.ResetStepTelemetry();
    world.stepInfo.simTick = 100u;
    REQUIRE(host.StepWorld(world).IsOk());
    REQUIRE(!world.latch.hasError);
    // Expected: rect [-10,-10,35,35] matches Entity 0, 1, 3 (count=3).
    // Radius 25 around (0,0) matches Entity 0, 1, 2 (count=3).
    // Nearest to (0,0) within 50 is Entity 0 (uuidLo=100).
    // Nearest to (0, 20) within 30: dist to Entity 1 (20,0) = sqrt(800), Entity 2 (-20,0) = sqrt(800), Entity 0 (0,0) = 20 -> 100.
    // Nearest to (0, 100) within 105: Entity 1 (20,0) dist^2=10400, Entity 2 (-20,0) dist^2=10400, Entity 0 (0,0) dist^2=10000 -> 100.
    // Nearest to (0, 0) excluding nothing vs (0, 30) with maxRadius=50 -> Entity 0 (dist 30).
    // Nearest to (0, 0) vs (0, 10): wait, script tests exact tie-break between (20,0) uuid=200 and (-20,0) uuid=150 at (0, 20)
    // Wait: let's move Entity 0 away or query from (0, 20) with Entity 0 at (0, -100)? No, query from (0, 0) for Entity 0,
    // and query from (0, 25) -> Entity 0 dist^2=625, Entity 1 dist^2=1025, Entity 2 dist^2=1025.
    // To tie-break Entity 1 (20,0, uuid 200) and Entity 2 (-20,0, uuid 150) cleanly, query from (0, 100)? Entity 0 is closer.
    // Let's check what tick 100 binds in field 1 & uiBindI32 and camera telemetry:
    REQUIRE(world.cameraTraumaCount == 1u && fabs(world.lastCameraTrauma - 0.35f) < 1e-5f);
    REQUIRE(world.cameraBoundsCount == 1u && world.lastCameraBoundsEnabled &&
            fabs(world.lastCameraBounds.position.x - (-100.0f)) < 1e-5f &&
            fabs(world.lastCameraBounds.position.y - (-50.0f)) < 1e-5f &&
            fabs(world.lastCameraBounds.size.x - 400.0f) < 1e-5f &&
            fabs(world.lastCameraBounds.size.y - 300.0f) < 1e-5f);
    REQUIRE(world.cameraPixelSnapCount == 1u && world.lastCameraPixelSnapEnabled &&
            fabs(world.lastCameraPixelsPerUnit - 16.0f) < 1e-5f);
    REQUIRE(world.cameraResetShakeCount == 1u);
    printf("WORLD w11_tick100 packed=%d trauma=%.2f ppu=%.1f reset=%u\n",
           world.lastUiBindI32, world.lastCameraTrauma, world.lastCameraPixelsPerUnit, world.cameraResetShakeCount);

    // Tick 101: canonical UUID tie-break (Entity 1 at (20,0) uuid=200 vs Entity 2 at (-20,0) uuid=150 -> 150) + pixel snap disable (0.0f).
    world.entities[0].alive = false; // deactivate Entity 0 so (0,0) is equidistant from Entity 1 & Entity 2!
    world.ResetStepTelemetry();
    world.stepInfo.simTick = 101u;
    REQUIRE(host.StepWorld(world).IsOk());
    REQUIRE(!world.latch.hasError);
    REQUIRE(world.lastUiBindI32 == 150);
    REQUIRE(world.cameraPixelSnapCount == 1u && !world.lastCameraPixelSnapEnabled &&
            world.lastCameraPixelsPerUnit == 0.0f);
    printf("WORLD w11_tick101 tiebreak=%d snap_enabled=%d\n",
           world.lastUiBindI32, world.lastCameraPixelSnapEnabled ? 1 : 0);

    // Ticks 102..113: fail-closed rejection on NaN, negative, and inverted bounds across all bindings.
    for (uint32_t tick = 102u; tick <= 113u; ++tick) {
        world.ResetStepTelemetry();
        world.stepInfo.simTick = tick;
        world.actions[0].x = NAN;
        world.actions[0].y = -1.0f;
        const Result<void> badRes = host.StepWorld(world);
        REQUIRE(badRes.IsErr() && badRes.Code() == ErrorCode::InvalidArgument);
        REQUIRE(world.latch.hasError);
        REQUIRE(world.cameraTraumaCount == 0u && world.cameraBoundsCount == 0u &&
                world.cameraPixelSnapCount == 0u && world.cameraResetShakeCount == 0u);
    }

    // Tick 114: clean recovery after all 12 fail-closed rejections.
    world.ResetStepTelemetry();
    world.stepInfo.simTick = 114u;
    world.actions[0].x = 0.0f;
    world.actions[0].y = 0.0f;
    REQUIRE(host.StepWorld(world).IsOk());
    REQUIRE(!world.latch.hasError && world.cameraTraumaCount == 1u && world.lastUiBindI32 == 114);
    printf("PASS WORLD w11_gameplay_parity rejected=12 recovered=1\n");

    // Wave 12: Hitstop, Time-Scale, Haptics & Input Buffer/Combo 1:1 Interpreted + NanoAOT parity.
    world.ResetStepTelemetry();
    world.bufferedActionIds[0] = 10u;
    world.bufferedActionIds[1] = 20u;
    world.bufferedActionCount = 2u;
    world.comboMatchIds[0] = 7u;
    world.comboMatchCount = 1u;
    world.stepInfo.simTick = 200u;
    REQUIRE(host.StepWorld(world).IsOk());
    REQUIRE(!world.latch.hasError);
    REQUIRE(world.hitstopCount == 1u && fabs(world.lastHitstopSec - 0.15f) < 1e-5f);
    REQUIRE(world.timeScaleCount == 1u && fabs(world.lastTimeScale - 0.5f) < 1e-5f);
    REQUIRE(world.hapticsPulseCount == 1u && world.lastHapticsPadIndex == 2u &&
            fabs(world.lastHapticsLowFreq - 0.75f) < 1e-5f &&
            fabs(world.lastHapticsHighFreq - 0.25f) < 1e-5f &&
            world.lastHapticsDurationMs == 180u);
    REQUIRE(world.consumedBufferedCount == 1u && world.lastConsumedBufferedActionId == 10u);
    // Action 10 was consumed one-shot; action 20 remains available.
    REQUIRE(!world.ConsumeBufferedAction(10u));
    REQUIRE(world.ConsumeBufferedAction(20u));
    REQUIRE(world.lastUiBindI32 == 10110);
    printf("WORLD w12_tick200 packed=%d hitstop=%.3f scale=%.2f haptics=%u,%.2f,%.2f,%u\n",
           world.lastUiBindI32, world.lastHitstopSec, world.lastTimeScale,
           world.lastHapticsPadIndex, world.lastHapticsLowFreq, world.lastHapticsHighFreq,
           world.lastHapticsDurationMs);

    // Tick 201: boundary values [0, 4] + haptics clamping (>1.0f -> 1.0f, >5000ms -> 5000ms) + zero-ID queries.
    world.ResetStepTelemetry();
    world.bufferedActionCount = 0u;
    world.comboMatchCount = 0u;
    world.stepInfo.simTick = 201u;
    REQUIRE(host.StepWorld(world).IsOk());
    REQUIRE(!world.latch.hasError);
    REQUIRE(world.hitstopCount == 2u && fabs(world.lastHitstopSec - 4.0f) < 1e-5f);
    REQUIRE(world.timeScaleCount == 2u && fabs(world.lastTimeScale - 4.0f) < 1e-5f);
    REQUIRE(world.hapticsPulseCount == 1u && world.lastHapticsPadIndex == 3u &&
            fabs(world.lastHapticsLowFreq - 1.0f) < 1e-5f &&
            fabs(world.lastHapticsHighFreq - 1.0f) < 1e-5f &&
            world.lastHapticsDurationMs == 5000u);
    REQUIRE(world.lastUiBindI32 == 201);
    printf("WORLD w12_tick201 hitstop=%.1f scale=%.1f haptics_clamped=%.1f,%.1f,%u\n",
           world.lastHitstopSec, world.lastTimeScale, world.lastHapticsLowFreq,
           world.lastHapticsHighFreq, world.lastHapticsDurationMs);

    // Ticks 202..214: 13 fail-closed rejections (NaN/Inf/negative/out-of-range [0,4]/padIndex>=4) on BOTH VMs.
    world.actionCount = 2u;
    world.actions[0] = ScriptActionState{1u, NAN, -1.0f, false, false, false, false};
    world.actions[1] = ScriptActionState{2u, INFINITY, -INFINITY, false, false, false, false};
    for (uint32_t tick = 202u; tick <= 214u; ++tick) {
        world.ResetStepTelemetry();
        world.bufferedActionIds[0] = 10u;
        world.bufferedActionCount = 1u;
        world.stepInfo.simTick = tick;
        const Result<void> badRes = host.StepWorld(world);
        REQUIRE(badRes.IsErr() && badRes.Code() == ErrorCode::InvalidArgument);
        REQUIRE(world.latch.hasError);
        REQUIRE(world.hitstopCount == 0u && world.timeScaleCount == 0u &&
                world.hapticsPulseCount == 0u && world.consumedBufferedCount == 0u);
    }

    // Tick 215: clean recovery after all 13 Wave 12 rejections.
    world.ResetStepTelemetry();
    world.actionCount = 1u;
    world.actions[0] = ScriptActionState{1u, 0.0f, 0.0f, false, false, false, false};
    world.bufferedActionCount = 0u;
    world.comboMatchCount = 0u;
    world.stepInfo.simTick = 215u;
    REQUIRE(host.StepWorld(world).IsOk());
    REQUIRE(!world.latch.hasError && world.hitstopCount == 1u && world.timeScaleCount == 1u &&
            world.hapticsPulseCount == 1u && world.lastUiBindI32 == 215);
    printf("PASS WORLD w12_feel_input_parity rejected=13 recovered=1\n");

    // Tick 220..221: CORE-27 full dual-VM parity (64-bit dash_strike & ActionId, lossless f64 fixedDt,
    // all 29 SCRIPT_ERR_* constants, M01..M04 & O01/W05 receipt identity, UI feedback, Camera2D config/snapshot).
    {
        constexpr uint64_t kDashStrike64 = UINT64_C(0x8195bb05ae1bec18);
        constexpr uint64_t kHighAction64 = UINT64_C(0x123456789ABCDEF0);
        const uint64_t savedWorldKey = world.stepInfo.worldKey;
        world.ResetStepTelemetry();
        world.stepInfo.worldKey = nova::presentation::contract::WorldKey::Pack(1u, 17u).raw;
        world.stepInfo.fixedDt = 1.0 / 60.0;
        world.entities[1].world.scaleX = 2.5f;
        world.entities[1].world.scaleY = 3.25f;
        world.bufferedActionIds[0] = kHighAction64;
        world.bufferedActionIds[1] = 20u;
        world.bufferedActionCount = 2u;
        world.comboMatchIds[0] = kDashStrike64;
        world.comboMatchCount = 1u;
        world.activeCount = 1u;
        world.activeReceipts[0] = IScriptWorldContext::PresentationReceiptSummary{501u, 3, 0u, 42u, 2u, 1u};

        world.uiStateFeedback = ScriptUiStateFeedback{};
        memcpy(world.uiStateFeedback.activeThemeId, "nova-dark", sizeof("nova-dark"));
        world.uiStateFeedback.themeGeneration = 4u;
        world.uiStateFeedback.activeToastCount = 2u;
        world.uiStateFeedback.queuedToastCount = 1u;
        world.uiStateFeedback.activeVirtualListCount = 1u;
        world.uiStateFeedback.hasPendingThemeSwitch = true;
        world.uiStateFeedback.hasActiveConfirmDialog = true;
        world.uiStateFeedback.activeConfirmArmed = true;
        world.uiStateFeedback.lastConfirmResult.hasResult = true;
        world.uiStateFeedback.lastConfirmResult.outcome = ScriptUiConfirmOutcome::Confirmed;
        world.uiStateFeedback.lastConfirmResult.requestTag = 777u;
        memcpy(world.uiStateFeedback.lastConfirmResult.windowId, "confirm_quit", sizeof("confirm_quit"));
        world.uiStateFeedback.lastConfirmResult.guardBlockedPrematureConfirm = true;

        world.uiVirtualListCount = 1u;
        world.uiVirtualLists[0] = ScriptUiVirtualListRangeFeedback{};
        memcpy(world.uiVirtualLists[0].listId, "inv_list", sizeof("inv_list"));
        world.uiVirtualLists[0].totalItemCount = 120u;
        world.uiVirtualLists[0].firstVisible = 10u;
        world.uiVirtualLists[0].visibleCount = 8u;
        world.uiVirtualLists[0].selectedItemIndex = 12;
        world.uiVirtualLists[0].selectedItemKey = 9012u;
        world.uiVirtualLists[0].scrollOffsetPx = 160.0f;
        world.uiVirtualLists[0].maxScrollOffsetPx = 1920.0f;

        world.cameraSnapshot = ScriptCameraSnapshot{};
        world.cameraSnapshot.valid = true;
        world.cameraSnapshot.cameraGeneration = 9u;
        world.cameraSnapshot.fixedPosition = Vec2(12.0f, -8.0f);
        world.cameraSnapshot.fixedZoom = 1.5f;
        world.cameraSnapshot.visualZoom = 1.5f;
        world.cameraSnapshot.followEnabled = true;
        world.cameraSnapshot.reducedMotion = true;
        world.cameraSnapshot.pixelSnap = true;
        world.cameraSnapshot.clampToBounds = true;

        world.stepInfo.simTick = 220u;
        const Result<void> step220 = host.StepWorld(world);
        if (step220.IsErr()) {
            const auto diag = host.LastDiagnostic();
            fprintf(stderr, "Tick 220 failed: code=%u diag=%.*s\n", static_cast<unsigned>(step220.Code()),
                    static_cast<int>(diag.Size()), diag.Data());
        }
        REQUIRE(step220.IsOk());
        REQUIRE(!world.latch.hasError && world.lastUiBindI32 == 27220);
        REQUIRE(world.consumedBufferedCount == 1u && world.lastConsumedBufferedActionId == kHighAction64);
        REQUIRE(!world.ConsumeBufferedAction(kHighAction64));
        REQUIRE(world.ConsumeBufferedAction(20u));
        REQUIRE(world.cameraShakeConfigCount == 1u && world.lastCameraShakeConfig.reducedMotion &&
                world.lastCameraShakeConfig.traumaCurve == ScriptCameraTraumaCurve::Cubic);
        REQUIRE(world.cameraFollowConfigCount == 1u && world.lastCameraFollowConfig.enabled &&
                world.lastCameraFollowConfig.targetEntityUuid.low == 200u);

        // Tick 221: invalid shake config must fail closed on BOTH VMs with InvalidArgument.
        world.activeCount = 0u;
        world.ResetStepTelemetry();
        world.stepInfo.simTick = 221u;
        const Result<void> badShakeRes = host.StepWorld(world);
        REQUIRE(badShakeRes.IsErr() && badShakeRes.Code() == ErrorCode::InvalidArgument);
        REQUIRE(world.latch.hasError && world.cameraShakeConfigCount == 0u && world.uiBindI32Count == 0u);

        world.stepInfo.worldKey = savedWorldKey;
        world.bufferedActionCount = 0u;
        world.comboMatchCount = 0u;
        world.uiVirtualListCount = 0u;
        printf("PASS WORLD core27_dual_vm_parity dash_strike64=1 fixed_dt64=1 err29=1 m01_m04=1 o01_w05=1\n");
    }

#if !NOVA_TEST_NANO
    // CORE-08 + CORE-28 U1-U4 direct daScript interpreter verification of new Spine & spatial entrypoints.
    {
        static constexpr char kCore08And28Script[] = R"das(options gen2
require nova_runtime2d

[export]
def on_step(var world : Runtime2DWorldCtx) {
    let t = world_sim_tick(world)
    if (t == 1ul) {
        // U1: entity_custom(slot=4) MUST latch InvalidArgument and block subsequent ops.
        let bad = entity_custom(world, 0u, 4u)
        stage_ui_bind_i32(world, "hud", "score_text", int(bad) + 1001)
        return
    }
    if (t == 2ul) {
        // U2-U4: entity_active, entity_layer_mask, filtered rect/radius/nearest parity.
        let a5 = entity_active(world, 5u) ? 1 : 0
        let m6 = entity_layer_mask(world, 6u)
        let rMask0 = world_query_count_in_rect_filtered(world, -100.0f, -100.0f, 100.0f, 100.0f, 0u, true, 0u)
        let rIncInactive = world_query_count_in_radius_filtered(world, 0.0f, 0.0f, 1.0f, 1u, false, 0u)
        let rRight = world_query_count_in_rect_filtered(world, 52.0f, -5.0f, 60.0f, 5.0f, 1u, true, 0u)
        let nearHit = world_find_nearest_entity_filtered(world, 55.0f, 0.0f, 1.0f, 1u, true, 2u)
        if (a5 != 0 || m6 != 0u || rMask0 != 0u || rIncInactive != 1u || rRight != 1u || !nearHit ||
            world_nearest_entity_uuid_lo(world) != 77ul) {
            panic("core28 filtered spatial mismatch")
        }
        stage_ui_bind_i32(world, "hud", "score_text", 2802)
        return
    }
    if (t == 3ul) {
        // CORE-08: stage-time >UINT32_MAX rejection on pres_spine_set_skin must latch InvalidArgument.
        let ok = pres_spine_set_skin_by_uuid(world, 1ul, 100ul, 4294967297ul)
        if (ok) {
            panic("oob skin key accepted")
        }
        stage_ui_bind_i32(world, "hud", "score_text", 999)
        return
    }
    if (t == 4ul) {
        // CORE-08: cross-step UUID composite skin, mix rule, mix-table play, event VFX bind & event readback.
        if (!pres_spine_set_composite_skin_by_uuid(world, 1ul, 100ul, 1ul, 2ul, 0ul, 0ul) ||
            !pres_spine_set_mix_rule_by_uuid(world, 1ul, 100ul, 1ul, 2ul, 0.25f) ||
            !pres_spine_play_track_with_mix_table_by_uuid(world, 1ul, 100ul, 0u, 2ul, true) ||
            !pres_spine_bind_event_vfx_by_uuid(world, 1ul, 100ul, 9ul, uint64(0xE001u), 3ul, 4u, 0xFFFFFFFFu, 1.0f)) {
            panic("core08 spine entrypoints rejected")
        }
        if (spine_anim_event_count(world) != 1u || spine_anim_event_key(world, 0u) != 9u ||
            spine_anim_event_actor_uuid_lo(world, 0u) != 100ul || spine_anim_event_int_value(world, 0u) != 7) {
            panic("core08 spine anim event readback mismatch")
        }
        stage_ui_bind_i32(world, "hud", "score_text", 804)
        return
    }
}
)das";
        DasScriptHost2D coreHost;
        REQUIRE(coreHost.Initialize(alloc).IsOk());
        const auto loadCore = coreHost.LoadSource(
            StringView("core08_28.das"), StringView(kCore08And28Script, sizeof(kCore08And28Script) - 1u));
        if (loadCore.IsErr()) {
            const auto d = coreHost.LastDiagnostic();
            fprintf(stderr, "core08_28 LoadSource failed: %.*s\n", static_cast<int>(d.Size()), d.Data());
        }
        REQUIRE(loadCore.IsOk());

        // Tick 1: U1 entity_custom(slot=4) latches InvalidArgument & blocks subsequent UI bind.
        world.ResetStepTelemetry();
        world.stepInfo.simTick = 1u;
        const Result<void> u1Res = coreHost.StepWorld(world);
        REQUIRE(u1Res.IsErr() && u1Res.Code() == ErrorCode::InvalidArgument);
        REQUIRE(world.latch.hasError && world.uiBindI32Count == 0u);

        // Tick 2: U2-U4 filtered spatial queries.
        world.ResetStepTelemetry();
        world.stepInfo.simTick = 2u;
        REQUIRE(coreHost.StepWorld(world).IsOk());
        REQUIRE(!world.latch.hasError && world.lastUiBindI32 == 2802);

        // Tick 3: CORE-08 >UINT32_MAX skin key rejected at stage time.
        world.ResetStepTelemetry();
        world.stepInfo.simTick = 3u;
        const Result<void> oobRes = coreHost.StepWorld(world);
        REQUIRE(oobRes.IsErr() && oobRes.Code() == ErrorCode::InvalidArgument);
        REQUIRE(world.latch.hasError && world.stagedPresCmdCount == 0u && world.uiBindI32Count == 0u);

        // Tick 4: CORE-08 composite skin, mix rule, mix-table play, event VFX bind & animation event readback.
        world.ResetStepTelemetry();
        world.spineAnimEventCount = 1u;
        world.spineAnimEvents[0] = ScriptSpineAnimEventSummary{
            ScriptEntityUuid{1u, 100u}, 10u, 1u, 0u, 9u, 7, 0.5f, 0.1f};
        world.stepInfo.simTick = 4u;
        REQUIRE(coreHost.StepWorld(world).IsOk());
        REQUIRE(!world.latch.hasError && world.lastUiBindI32 == 804);
        REQUIRE(world.stagedPresCmdCount == 2u &&
                world.stagedPresCmds[0].opcode == ScriptUnifiedOpCode::PresSpineSetSkin &&
                world.stagedPresCmds[0].flags == 2u &&
                world.stagedPresCmds[0].keyB == (UINT64_C(1) | (UINT64_C(2) << 32u)) &&
                world.stagedPresCmds[1].opcode == ScriptUnifiedOpCode::PresSpinePlayTrack &&
                world.stagedPresCmds[1].flags == 3u);
        REQUIRE(world.stagedSpineMixRuleCount == 1u && world.stagedSpineMixRules[0].fromAnimKey == 1u &&
                world.stagedSpineMixRules[0].toAnimKey == 2u);
        REQUIRE(world.stagedSpineEventVfxRuleCount == 1u && world.stagedSpineEventVfxRules[0].eventKey == 9u &&
                world.stagedSpineEventVfxRules[0].vfxAssetGuid == 0xE001u);
        coreHost.Shutdown();
        printf("PASS WORLD core08_core28_interp u1_latch=1 u2_u4_filtered=1 spine_oob_rej=1 spine_ergonomics=1\n");
    }
#endif
    return true;
}
} // namespace

int main() {
    nova::HeapAllocator heap;
    if (!ExerciseWorld(heap.Context()) || heap.ActiveCount() || heap.ActiveBytes() ||
        heap.InvalidDeallocationCount() || heap.CrossContextDeallocationCount()) {
        return 1;
    }
    printf("PASS WORLD reload_rejected_continue=1 active=0 bytes=0\n");
    return 0;
}
