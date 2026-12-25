// Pure Foundation C++20 G14 / WP-12 contract test:
// 1. Unified process-wide DasRuntimeLease / DasRuntimeLifecycle refcounting (0->1->N->0 + re-init).
// 2. Rendered NanoAotScriptHost2D IScriptWorldContext 5-group unified world bridge contract:
//    - All 5 core primitive groups (actions, W3C keys, pointers, UI events, PCG32 RNG lockstep,
//      256 entities breaking 64-actor / Web actorCount=0 limits, radians transforms, parent-child,
//      sprite/SDF/blend/sampler/material, camera, VFX, typed i64/f64/bool fields across ticks,
//      UI DataModel binds, WindowStack push/pop/close/pop_to, locale switch, lifecycle requests).
//    - Transactional panic rollback after field write + spawn + level switch.
//    - Dual-mode read/query fault latching parity (NotFound/OutOfRange/InvalidArgument/IncompatibleContent/InvalidState).
//    - NanoAOT hot-reload rejection (UnsupportedPlatform) + old-logic continuity + full-bundle replacement gate.
// Zero STL, zero daScript headers, zero exceptions (ADR-0012).

#include "foundation.hpp"
#include "script_host_2d.hpp"
#include "script_world_api.hpp"
#include "dascript_runtime_lease.hpp"
#include "mock_script_world.hpp"
#include "runtime2d_nano_aot_host.hpp"

#include <math.h>
#include <new>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace {

using namespace nova;
using namespace nova::runtime2d;
using namespace nova::web_r2d;

uint32_t g_checks = 0u;

#define CHECK(expr)                                                               \
    do {                                                                          \
        ++g_checks;                                                               \
        if (!(expr)) {                                                            \
            printf("FAIL line=%d expr=%s\n", __LINE__, #expr);                    \
            return false;                                                         \
        }                                                                         \
    } while (0)

// ----------------------------------------------------------------------------
// Suite 1: Unified DasRuntimeLease / DasRuntimeLifecycle Refcounting
// ----------------------------------------------------------------------------

uint32_t g_initCoreCalls = 0u;
uint32_t g_modACalls = 0u;
uint32_t g_modBCalls = 0u;
uint32_t g_finalizeCalls = 0u;
uint32_t g_shutdownCalls = 0u;
uint32_t g_orderLog[16]{};
uint32_t g_orderCount = 0u;

void RecordEvent(uint32_t ev) noexcept {
    if (g_orderCount < 16u) {
        g_orderLog[g_orderCount++] = ev;
    }
}

void MockInitCore() {
    ++g_initCoreCalls;
    RecordEvent(1u);
}
void MockRegModA() {
    ++g_modACalls;
    RecordEvent(2u);
}
void MockRegModB() {
    ++g_modBCalls;
    RecordEvent(3u);
}
void MockFinalize() {
    ++g_finalizeCalls;
    RecordEvent(4u);
}
void MockShutdown() {
    ++g_shutdownCalls;
    RecordEvent(5u);
}

bool TestDasRuntimeLeaseRefcounting() {
    using nova::dascript::DasRuntimeLease;
    g_initCoreCalls = 0u;
    g_modACalls = 0u;
    g_modBCalls = 0u;
    g_finalizeCalls = 0u;
    g_shutdownCalls = 0u;
    g_orderCount = 0u;

    CHECK(!DasRuntimeLease::IsManagedActive());
    CHECK(DasRuntimeLease::ActiveLeaseCount() == 0u);

    {
        // 0 -> 1: initCore -> registerModA -> finalizeInit.
        DasRuntimeLease lease1(&MockInitCore, &MockRegModA, &MockFinalize, &MockShutdown);
        CHECK(lease1.IsActive());
        CHECK(DasRuntimeLease::IsManagedActive());
        CHECK(DasRuntimeLease::ActiveLeaseCount() == 1u);
        CHECK(g_initCoreCalls == 1u && g_modACalls == 1u && g_finalizeCalls == 1u && g_shutdownCalls == 0u);
        CHECK(g_orderCount == 3u && g_orderLog[0] == 1u && g_orderLog[1] == 2u && g_orderLog[2] == 4u);

        // Idempotent Acquire on already-active lease does not bump refCount.
        lease1.Acquire(&MockInitCore, &MockRegModA, &MockFinalize, &MockShutdown);
        CHECK(DasRuntimeLease::ActiveLeaseCount() == 1u);

        {
            // 1 -> 2 with same module: deduplicated, no re-init or duplicate module registration.
            DasRuntimeLease lease2(&MockInitCore, &MockRegModA, &MockFinalize, &MockShutdown);
            CHECK(DasRuntimeLease::ActiveLeaseCount() == 2u);
            CHECK(g_initCoreCalls == 1u && g_modACalls == 1u && g_modBCalls == 0u && g_finalizeCalls == 1u);

            {
                // 2 -> 3 with distinct bridge module (e.g. Runtime2D + Reload coexisting): registers ModB once.
                DasRuntimeLease lease3(&MockInitCore, &MockRegModB, &MockFinalize, &MockShutdown);
                CHECK(DasRuntimeLease::ActiveLeaseCount() == 3u);
                CHECK(g_initCoreCalls == 1u && g_modACalls == 1u && g_modBCalls == 1u && g_finalizeCalls == 1u);
                CHECK(g_shutdownCalls == 0u);
            }
            CHECK(DasRuntimeLease::ActiveLeaseCount() == 2u);
            CHECK(g_shutdownCalls == 0u);
        }
        CHECK(DasRuntimeLease::ActiveLeaseCount() == 1u);
        CHECK(g_shutdownCalls == 0u);
    }

    // 1 -> 0: shutdown runs exactly once.
    CHECK(!DasRuntimeLease::IsManagedActive());
    CHECK(DasRuntimeLease::ActiveLeaseCount() == 0u);
    CHECK(g_shutdownCalls == 1u);

    // Second lifecycle epoch cleanly re-initializes core + modules.
    {
        DasRuntimeLease leaseEpoch2(&MockInitCore, &MockRegModB, &MockFinalize, &MockShutdown);
        CHECK(DasRuntimeLease::IsManagedActive());
        CHECK(DasRuntimeLease::ActiveLeaseCount() == 1u);
        CHECK(g_initCoreCalls == 2u && g_modBCalls == 2u && g_finalizeCalls == 2u && g_shutdownCalls == 1u);
    }
    CHECK(!DasRuntimeLease::IsManagedActive());
    CHECK(DasRuntimeLease::ActiveLeaseCount() == 0u);
    CHECK(g_shutdownCalls == 2u);

    printf("PASS DAS-LEASE refcount_0_1_3_0=1 mod_dedup=1 reinit_epoch=1\n");
    return true;
}

// ----------------------------------------------------------------------------
// Suite 2: Unified IScriptWorldContext Mock & NanoAotScriptHost2D Contract
// ----------------------------------------------------------------------------

using nova::runtime2d::test::MockScriptWorldContext;

bool TestNanoAotWorldBridgeContract(AllocatorContext allocator) {
    NanoAotScriptHost2D host;
    CHECK(host.Initialize(allocator).IsOk());
    CHECK(host.IsInitialized());
    CHECK(host.SupportsWorldContext());

    // 1. Full-bundle replacement static identity gate (VerifyStaticProgramIdentity).
    CHECK(host.VerifyStaticProgramIdentity(StringView("world_bridge_test_v1"),
                                           StringView("1111111111111111111111111111111111111111111111111111111111111111"),
                                           StringView("2222222222222222222222222222222222222222222222222222222222222222")).IsOk());
    CHECK(host.VerifyStaticProgramIdentity(StringView("world_bridge_test_v2"),
                                           StringView("1111111111111111111111111111111111111111111111111111111111111111"),
                                           StringView("2222222222222222222222222222222222222222222222222222222222222222")).Code() ==
          ErrorCode::IncompatibleContent);
    CHECK(host.VerifyStaticProgramIdentity(StringView("world_bridge_test_v1"),
                                           StringView("1111111111111111111111111111111111111111111111111111111111111111"),
                                           StringView("3333333333333333333333333333333333333333333333333333333333333333")).Code() ==
          ErrorCode::IncompatibleContent);

    // 2. NanoAOT source hot-reload rejection + old-logic continuity.
    CHECK(host.LoadSource(StringView("rules.das"), StringView("")).IsOk());
    const uint32_t failsBefore = host.BindingFailureCount();
    CHECK(host.TryReload(StringView("v2.das"), StringView("options gen2\n")).Code() == ErrorCode::UnsupportedPlatform);
    CHECK(host.LoadSource(StringView("v2.das"), StringView("options gen2\n")).Code() == ErrorCode::UnsupportedPlatform);
    CHECK(host.BindingFailureCount() == failsBefore + 2u);

    // 3. Populate MockScriptWorldContext with 256 entities (lifting 64-actor / Web actorCount=0 limits!),
    //    declared actions, W3C keys (KeyP=80, ShiftLeft=160, MouseLeft=256, TouchPrimary=272), pointers, UI events.
    MockScriptWorldContext world{};
    world.stepInfo.worldKey = 0xAA55ULL;
    world.stepInfo.simTick = 1u;
    world.stepInfo.fixedDt = 1.0 / 60.0;
    world.stepInfo.levelId = 1u;
    world.stepInfo.scriptVersion = 1u;
    world.stepInfo.phase = ScriptCallPhase::ResetCandidate;
    world.stepInfo.viewportWidth = 1280u;
    world.stepInfo.viewportHeight = 720u;
    world.stepInfo.dpr = 2.0f;

    world.actionCount = 2u;
    world.actions[0] = ScriptActionState{1u, 0.75f, -0.5f, true, true, false, false};
    world.actions[1] = ScriptActionState{2u, 0.0f, 0.0f, false, false, false, true};
    world.keyHeld[80u] = true;  // KeyP (unhijacked!)
    world.keyHeld[160u] = true; // ShiftLeft
    world.keyHeld[256u] = true; // MouseLeft
    world.keyHeld[272u] = true; // TouchPrimary
    world.pointerCount = 1u;
    world.pointers[0] = ScriptPointerState{101u, 320.0f, 180.0f, 64.0f, -32.0f, 0.0f, 1.0f, true, true, false, false, false, true, true, true};
    world.uiEventCount = 1u;
    world.uiEvents[0].sequence = 7u;
    world.uiEvents[0].actionId = 42u;
    memcpy(world.uiEvents[0].windowId, "hud_base", 9u);
    memcpy(world.uiEvents[0].actionName, "ui_action", 10u);
    memcpy(world.uiEvents[0].sourceId, "btn_fire", 9u);
    memcpy(world.uiEvents[0].argUtf8, "burst", 6u);

    world.entityCount = 256u;
    for (uint32_t i = 0u; i < 256u; ++i) {
        world.entities[i].uuid = ScriptEntityUuid{1u, static_cast<uint64_t>(i + 1u)};
        world.entities[i].kind = (i == 0u) ? 1u : 2u;
        world.entities[i].local = ScriptTransform2D{static_cast<float>(i) * 2.0f, -1.0f, 0.5f, 1.0f, 1.0f};
        world.entities[i].world = world.entities[i].local;
        world.entities[i].width = 24.0f;
        world.entities[i].height = 24.0f;
        world.entities[i].hp = 100;
        world.entities[i].alive = true;
    }

    // 4. ResetWorld executes on_reset, writes initial i64/f64/bool fields cleanly.
    CHECK(host.ResetWorld(world).IsOk());
    CHECK(!world.ErrorLatch().hasError);
    CHECK(world.ReadFieldI64(world.typeGuid, 10u, 0).Value() == 100);
    CHECK(fabs(world.ReadFieldF64(world.typeGuid, 11u, 0.0).Value() - 1.5) < 1e-9);
    CHECK(world.ReadFieldBool(world.typeGuid, 12u, false).Value() == true);

    // 5. StepWorld (mode=1: full 5-group execution with 256 entities + PCG32 RNG lockstep).
    world.ResetStepTelemetry();
    world.stepInfo.phase = ScriptCallPhase::FixedStep;
    world.stepInfo.simTick = 1u; // mode 1 = normal full 5-group tick
    Pcg32 expectedRng = world.rng;
    const uint32_t expectedR0 = expectedRng.NextU32();
    const uint32_t expectedR1 = expectedRng.NextU32();
    CHECK(host.StepWorld(world).IsOk());
    CHECK(!world.ErrorLatch().hasError);
    CHECK(world.rngSteps == 2u);
    CHECK(world.rng.State() == expectedRng.State());
    // Script wrote (expectedR0 ^ expectedR1) into field 13 to prove bit-exact PCG32 parity!
    CHECK(world.ReadFieldI64(world.typeGuid, 13u, 0).Value() == static_cast<int64_t>(expectedR0 ^ expectedR1));
    // Verify cross-tick persistence of i64/f64/bool fields!
    CHECK(world.ReadFieldI64(world.typeGuid, 10u, 0).Value() == 100 + 256); // added entityCount=256!
    CHECK(fabs(world.ReadFieldF64(world.typeGuid, 11u, 0.0).Value() - 2.25) < 1e-9);
    CHECK(world.ReadFieldBool(world.typeGuid, 12u, true).Value() == false);
    // Verify all 5 primitive groups replayed into IScriptWorldContext:
    CHECK(world.spawnCount == 1u && world.lastSpawn.uuid.low == 9001u);
    CHECK(world.destroyCount == 1u && world.lastDestroy.low == 256u);
    CHECK(world.parentCount == 1u);
    CHECK(world.transformCount == 1u && fabs(world.lastTransform.rotation - 1.5707963f) < 1e-5f);
    CHECK(world.propsCount == 1u);
    CHECK(world.spriteCount == 1u && world.lastSprite.shape == ScriptShapeKind::SdfRect &&
          world.lastSprite.blend == ScriptBlendMode::Additive &&
          world.lastSprite.sampler == ScriptSamplerMode::Nearest &&
          fabs(world.lastSprite.cornerRadius - 6.0f) < 1e-5f);
    CHECK(world.cameraCount == 1u && fabs(world.lastCamera.zoom - 1.25f) < 1e-5f);
    CHECK(world.vfxCount == 1u && world.lastVfx.burstCount == 12u);
    CHECK(world.uiBindI32Count == 1u && world.lastUiBindI32 == 356);
    CHECK(world.uiBindF32Count == 1u && fabs(world.lastUiBindF32 - 2.25f) < 1e-5f);
    CHECK(world.uiBindBoolCount == 1u && world.lastUiBindBool == false);
    CHECK(world.uiBindTextCount == 1u && strcmp(world.lastUiBindText, "hud_base:ui_action:burst") == 0);
    CHECK(world.uiWindowCount == 1u && world.lastWindowKind == ScriptUiWindowCommandKind::Push);
    CHECK(world.localeSwitchCount == 1u && strcmp(world.lastLocaleSwitch, "zh-Hans") == 0);
    CHECK(world.levelSwitchCount == 1u && world.lastLevelId == 2u && world.HasPendingLifecycleRequest());

    // 6. StepWorld (mode=2: mutate field + spawn + request_level_switch + PANIC -> full rollback!).
    world.ResetStepTelemetry();
    world.stepInfo.simTick = 2u; // mode 2 = mutate + level_switch + panic
    const uint64_t rngBeforePanic = world.rng.State();
    const Result<void> panicRes = host.StepWorld(world);
    CHECK(panicRes.IsErr() && panicRes.Code() == ErrorCode::InvalidState);
    CHECK(world.ErrorLatch().hasError);
    CHECK(world.spawnCount == 0u && world.levelSwitchCount == 0u && world.uiBindI32Count == 0u);
    CHECK(world.rngSteps == 0u && world.rng.State() == rngBeforePanic);
    CHECK(world.ReadFieldI64(world.typeGuid, 10u, 0).Value() == 356); // unchanged!

    // 7. StepWorld (mode=3: NanoAOT read/query fault latch parity -> undeclared actionId -> NotFound, 0 ops replayed!).
    world.ResetStepTelemetry();
    world.stepInfo.simTick = 3u; // mode 3 = undeclared actionId fault
    const Result<void> faultRes = host.StepWorld(world);
    CHECK(faultRes.IsErr() && faultRes.Code() == ErrorCode::NotFound);
    CHECK(world.ErrorLatch().hasError && world.ErrorLatch().firstError.code == ErrorCode::NotFound);
    CHECK(world.spawnCount == 0u && world.levelSwitchCount == 0u);

    // 8. StepWorld (mode=4: op-replay rejection on IScriptWorldContext aborts before committing fields!).
    world.ResetStepTelemetry();
    world.stepInfo.simTick = 1u;
    world.rejectNextSpawn = true;
    const Result<void> rejectRes = host.StepWorld(world);
    CHECK(rejectRes.IsErr() && rejectRes.Code() == ErrorCode::AlreadyExists);
    CHECK(world.ErrorLatch().hasError);
    CHECK(world.levelSwitchCount == 0u); // later op never ran!

    // 9. Recovery: after panic + fault + rejection + rejected TryReload, normal tick still succeeds cleanly!
    world.ResetStepTelemetry();
    world.stepInfo.simTick = 4u; // mode 4 = clean recovery check reading persisted f64/bool/i64
    CHECK(host.StepWorld(world).IsOk());
    CHECK(!world.ErrorLatch().hasError);
    CHECK(world.ReadFieldI64(world.typeGuid, 10u, 0).Value() == 357);

    // No silent truncation or partial command replay when the static snapshot is full.
    for (uint32_t i = 0; i < 3u; ++i) {
        world.ResetStepTelemetry();
        world.actionCount = i == 0u ? 65u : 2u;
        world.pointerCount = i == 1u ? 17u : 1u;
        world.uiEventCount = i == 2u ? 33u : 1u;
        CHECK(host.StepWorld(world).Code() == ErrorCode::OutOfCapacity);
        CHECK(world.ErrorLatch().hasError && world.rngSteps == 0u && world.spawnCount == 0u);
        CHECK(world.ReadFieldI64(world.typeGuid, 10u, 0).Value() == 357);
    }
    world.uiEventCount = 1u;
    world.ResetStepTelemetry();
    ScriptFieldKV snapshot[kMaxScriptFields]{};
    uint32_t snapshotCount = 0u;
    CHECK(host.ExportState(Span<ScriptFieldKV>(snapshot, kMaxScriptFields), snapshotCount).IsOk());
    CHECK(snapshotCount == 4u && snapshot[1].fieldId == 11u);
    double restored = 0.0;
    memcpy(&restored, &snapshot[1].value, sizeof(restored));
    CHECK(restored == 2.25);
    CHECK(host.ImportState(Span<const ScriptFieldKV>(snapshot, snapshotCount)).IsOk());
    world.fieldCount = 0u;
    world.stepInfo.simTick = 5u;
    CHECK(host.StepWorld(world).IsOk());
    CHECK(world.ReadFieldF64(world.typeGuid, 11u, 0.0).Value() == 3.0);
    CHECK(world.ReadFieldI64(world.typeGuid, 10u, 0).Value() == 358);

    // Locale changes and same-locale reloads both use the current world, even after a failed snapshot.
    world.stepInfo.simTick = 6u;
    memcpy(world.localeTag, "zh-Hans", sizeof("zh-Hans"));
    world.ResetStepTelemetry();
    world.localizedTitle = StringView("发射!", 6u);
    CHECK(host.StepWorld(world).IsOk());
    CHECK(world.uiBindTextCount == 1u && strcmp(world.lastUiBindText, "发射") == 0);
    world.ResetStepTelemetry();
    world.localizedTitle = StringView("1234567");
    CHECK(host.StepWorld(world).Code() == ErrorCode::OutOfCapacity);
    CHECK(world.ErrorLatch().hasError && world.uiBindTextCount == 0u);
    world.ResetStepTelemetry();
    world.localizedTitle = StringView("a\0b", 3u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::IncompatibleContent);
    CHECK(world.ErrorLatch().hasError && world.uiBindTextCount == 0u);
    world.ResetStepTelemetry();
    world.localizedTitle = StringView("\xc0\x80", 2u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::IncompatibleContent);
    CHECK(world.ErrorLatch().hasError && world.uiBindTextCount == 0u);
    world.ResetStepTelemetry();
    world.localizedTitle = StringView("启航");
    CHECK(host.StepWorld(world).IsOk());
    CHECK(world.uiBindTextCount == 1u && strcmp(world.lastUiBindText, "启航") == 0);
    world.stepInfo.simTick = 7u;
    for (uint32_t i = 0u; i < kScriptMaxUiEventsPerStep; ++i) {
        ScriptUiActionEvent& ev = world.uiEvents[i];
        ev.sequence = 77u + i;
        ev.actionId = 123u + i;
        memcpy(ev.windowId, "hud", sizeof("hud"));
        memcpy(ev.actionName, "ui_action", sizeof("ui_action"));
        snprintf(ev.sourceId, sizeof(ev.sourceId), "btn_%u", i);
        snprintf(ev.argUtf8, sizeof(ev.argUtf8), "事件%u", i);
    }
    const uint32_t sizes[] = {0u, 16u, 17u, 32u, 1u};
    for (uint32_t count : sizes) {
        world.uiEventCount = count;
        world.ResetStepTelemetry();
        CHECK(host.StepWorld(world).IsOk());
        CHECK(!world.ErrorLatch().hasError && world.uiBindI32Count == 1u);
        CHECK(world.lastUiBindI32 == static_cast<int32_t>(count));
    }
    world.uiEventCount = 0u;
    world.localizedTitle = StringView("Launch");
    memcpy(world.localeTag, "en-US", sizeof("en-US"));

    // Wave 11: Camera2D feel replay & fail-closed forged-op rejection under Release + ASan/UBSan.
    world.ResetStepTelemetry();
    world.stepInfo.simTick = 8u;
    CHECK(host.StepWorld(world).IsOk());
    CHECK(!world.ErrorLatch().hasError);
    CHECK(world.cameraTraumaCount == 1u && fabs(world.lastCameraTrauma - 0.4f) < 1e-5f);
    CHECK(world.cameraBoundsCount == 1u && world.lastCameraBoundsEnabled &&
          fabs(world.lastCameraBounds.position.x - (-50.0f)) < 1e-5f &&
          fabs(world.lastCameraBounds.size.x - 300.0f) < 1e-5f &&
          fabs(world.lastCameraBounds.size.y - 200.0f) < 1e-5f);
    CHECK(world.cameraPixelSnapCount == 1u && world.lastCameraPixelSnapEnabled &&
          fabs(world.lastCameraPixelsPerUnit - 32.0f) < 1e-5f);
    CHECK(world.cameraResetShakeCount == 1u);

    world.ResetStepTelemetry();
    world.stepInfo.simTick = 9u;
    CHECK(host.StepWorld(world).Code() == ErrorCode::InvalidArgument);
    CHECK(world.ErrorLatch().hasError && world.cameraTraumaCount == 0u);

    world.ResetStepTelemetry();
    world.stepInfo.simTick = 10u;
    CHECK(host.StepWorld(world).Code() == ErrorCode::InvalidArgument);
    CHECK(world.ErrorLatch().hasError && world.cameraBoundsCount == 0u);

    // Wave 12: Direct IScriptWorldContext non-virtual feel/input helpers + NanoAOT host replay & fail-closed checks.
    world.ResetStepTelemetry();
    world.bufferedActionIds[0] = 10u;
    world.bufferedActionCount = 1u;
    world.comboMatchIds[0] = 77u;
    world.comboMatchCount = 1u;
    world.stepInfo.simTick = 11u;
    CHECK(host.StepWorld(world).IsOk());
    CHECK(!world.ErrorLatch().hasError);
    CHECK(world.hitstopCount == 1u && fabs(world.lastHitstopSec - 0.125f) < 1e-5f);
    CHECK(world.timeScaleCount == 1u && fabs(world.lastTimeScale - 0.5f) < 1e-5f);
    CHECK(world.hapticsPulseCount == 1u && world.lastHapticsPadIndex == 1u &&
          fabs(world.lastHapticsLowFreq - 0.8f) < 1e-5f && fabs(world.lastHapticsHighFreq - 0.4f) < 1e-5f &&
          world.lastHapticsDurationMs == 150u);
    CHECK(world.consumedBufferedCount == 1u && world.lastConsumedBufferedActionId == 10u);
    CHECK(!world.ConsumeBufferedAction(10u));
    CHECK(world.HasComboMatch(77u) && !world.HasComboMatch(88u));

    // Forged NanoAOT payloads for Wave 12 must fail closed without mutating world state.
    for (uint32_t forgedTick = 12u; forgedTick <= 15u; ++forgedTick) {
        world.ResetStepTelemetry();
        world.stepInfo.simTick = forgedTick;
        CHECK(host.StepWorld(world).Code() == ErrorCode::InvalidArgument);
        CHECK(world.ErrorLatch().hasError && world.hitstopCount == 0u &&
              world.timeScaleCount == 0u && world.hapticsPulseCount == 0u);
    }
    world.ResetStepTelemetry();
    world.stepInfo.simTick = 16u;
    CHECK(host.StepWorld(world).Code() == ErrorCode::OutOfCapacity);
    CHECK(world.ErrorLatch().hasError && world.consumedBufferedCount == 0u);

    // Direct IScriptWorldContext non-virtual helper validation & optional-provider fallback.
    world.ResetStepTelemetry();
    CHECK(world.TriggerHitstop(NAN).Code() == ErrorCode::InvalidArgument);
    CHECK(world.TriggerHitstop(INFINITY).Code() == ErrorCode::InvalidArgument);
    CHECK(world.TriggerHitstop(-0.01f).Code() == ErrorCode::InvalidArgument);
    CHECK(world.TriggerHitstop(4.01f).Code() == ErrorCode::InvalidArgument);
    CHECK(world.SetTimeScale(NAN).Code() == ErrorCode::InvalidArgument);
    CHECK(world.SetTimeScale(-INFINITY).Code() == ErrorCode::InvalidArgument);
    CHECK(world.SetTimeScale(-0.1f).Code() == ErrorCode::InvalidArgument);
    CHECK(world.SetTimeScale(4.5f).Code() == ErrorCode::InvalidArgument);
    CHECK(world.TriggerHapticsPulse(4u, 0.5f, 0.5f, 100u).Code() == ErrorCode::InvalidArgument);
    CHECK(world.TriggerHapticsPulse(0u, NAN, 0.5f, 100u).Code() == ErrorCode::InvalidArgument);
    CHECK(world.TriggerHapticsPulse(0u, 0.5f, INFINITY, 100u).Code() == ErrorCode::InvalidArgument);
    CHECK(world.TriggerHapticsPulse(0u, -0.1f, 0.5f, 100u).Code() == ErrorCode::InvalidArgument);
    CHECK(world.hitstopCount == 0u && world.timeScaleCount == 0u && world.hapticsPulseCount == 0u);
    world.ResetStepTelemetry();
    CHECK(world.TriggerHapticsPulse(3u, 1.5f, 2.0f, 9999u).IsOk());
    CHECK(world.hapticsPulseCount == 1u && world.lastHapticsPadIndex == 3u &&
          fabs(world.lastHapticsLowFreq - 1.0f) < 1e-5f && fabs(world.lastHapticsHighFreq - 1.0f) < 1e-5f &&
          world.lastHapticsDurationMs == 5000u);
    world.DetachFeelInputProviderForTest();
    CHECK(world.TriggerHitstop(0.1f).Code() == ErrorCode::InvalidState);
    CHECK(world.SetTimeScale(1.0f).Code() == ErrorCode::InvalidState);
    CHECK(world.TriggerHapticsPulse(0u, 0.5f, 0.5f, 100u).Code() == ErrorCode::InvalidState);
    CHECK(!world.ConsumeBufferedAction(10u) && !world.HasComboMatch(77u));
    CHECK(world.BufferedActionCount() == 0u && world.ActiveComboMatchCount() == 0u);
    world.ReattachFeelInputProviderForTest();
    world.bufferedActionCount = 0u;
    world.comboMatchCount = 0u;

    world.ResetStepTelemetry();
    world.stepInfo.phase = ScriptCallPhase::ResetCandidate;
    CHECK(host.ResetWorld(world).IsOk());
    CHECK(host.ExportState(Span<ScriptFieldKV>(snapshot, kMaxScriptFields), snapshotCount).IsOk());
    CHECK(snapshotCount == 3u);
    host.Shutdown();
    printf("PASS WORLD-BRIDGE-NANO entities=256 groups=5 pcg32_lockstep=1 panic_rollback=1 fault_parity=1 reload_rejected_continue=1 identity_gate=1\n");
    return true;
}

bool TestCore08SpineAndCore28SpatialContracts(AllocatorContext allocator) {
    using namespace nova::presentation::contract;

    // 1. CORE-08 stage-time >UINT32_MAX, misplaced-lane, mixed localRef+UUID, and composite-skin validation.
    ScriptPresentationCmd oobSkin{};
    oobSkin.opcode = ScriptUnifiedOpCode::PresSpineSetSkin;
    oobSkin.targetLocalRef = 1u;
    oobSkin.keyB = UINT64_C(0x100000001);
    CHECK(ValidatePresentationCommand(oobSkin, 1u, 1u).code == ContractError::InvalidArgument);

    ScriptPresentationCmd misplacedSkin{};
    misplacedSkin.opcode = ScriptUnifiedOpCode::PresSpineSetSkin;
    misplacedSkin.targetLocalRef = 1u;
    misplacedSkin.keyA = 1u;
    misplacedSkin.keyB = 0u;
    CHECK(ValidatePresentationCommand(misplacedSkin, 1u, 1u).code == ContractError::InvalidArgument);

    ScriptPresentationCmd mixedSkin{};
    mixedSkin.opcode = ScriptUnifiedOpCode::PresSpineSetSkin;
    mixedSkin.targetLocalRef = 1u;
    mixedSkin.uuidLow = 100u;
    mixedSkin.keyB = 2u;
    CHECK(ValidatePresentationCommand(mixedSkin, 1u, 1u).code == ContractError::InvalidArgument);

    ScriptPresentationCmd uuidCompositeSkin{};
    uuidCompositeSkin.opcode = ScriptUnifiedOpCode::PresSpineSetSkin;
    uuidCompositeSkin.uuidHigh = 1u;
    uuidCompositeSkin.uuidLow = 100u;
    uuidCompositeSkin.flags = 2u;
    uuidCompositeSkin.keyB = UINT64_C(1) | (UINT64_C(2) << 32u);
    CHECK(!ValidatePresentationCommand(uuidCompositeSkin, 1u, 0u).HasError());

    ScriptPresentationCmd badCompositeUnused{};
    badCompositeUnused = uuidCompositeSkin;
    badCompositeUnused.keyA = 9u; // unused lane 2 non-zero when flags==2
    CHECK(ValidatePresentationCommand(badCompositeUnused, 1u, 0u).code == ContractError::InvalidArgument);

    ScriptPresentationCmd badCompositeCount{};
    badCompositeCount = uuidCompositeSkin;
    badCompositeCount.flags = 5u;
    CHECK(ValidatePresentationCommand(badCompositeCount, 1u, 0u).code == ContractError::InvalidArgument);

    ScriptPresentationCmd oobPlay{};
    oobPlay.opcode = ScriptUnifiedOpCode::PresSpinePlayTrack;
    oobPlay.targetLocalRef = 1u;
    oobPlay.keyB = UINT64_C(0x100000001);
    CHECK(ValidatePresentationCommand(oobPlay, 1u, 1u).code == ContractError::InvalidArgument);

    ScriptPresentationCmd badTrackPlay{};
    badTrackPlay.opcode = ScriptUnifiedOpCode::PresSpinePlayTrack;
    badTrackPlay.targetLocalRef = 1u;
    badTrackPlay.u32A = 16u;
    badTrackPlay.keyB = 1u;
    CHECK(ValidatePresentationCommand(badTrackPlay, 1u, 1u).code == ContractError::InvalidArgument);

    ScriptPresentationCmd uuidMixPlay{};
    uuidMixPlay.opcode = ScriptUnifiedOpCode::PresSpinePlayTrack;
    uuidMixPlay.uuidHigh = 1u;
    uuidMixPlay.uuidLow = 100u;
    uuidMixPlay.u32A = 0u;
    uuidMixPlay.keyB = 3u;
    uuidMixPlay.flags = 3u; // loop | useMixRuleTable
    CHECK(!ValidatePresentationCommand(uuidMixPlay, 1u, 0u).HasError());

    ScriptPresentationCmd oobSocket{};
    oobSocket.opcode = ScriptUnifiedOpCode::PresSpineBindSocket;
    oobSocket.targetLocalRef = 1u;
    oobSocket.keyA = UINT64_C(0x100000001);
    CHECK(ValidatePresentationCommand(oobSocket, 1u, 1u).code == ContractError::InvalidArgument);

    ScriptPresentationCmd misplacedSocket{};
    misplacedSocket.opcode = ScriptUnifiedOpCode::PresSpineBindSocket;
    misplacedSocket.targetLocalRef = 1u;
    misplacedSocket.keyA = 2u;
    misplacedSocket.keyB = 1u;
    CHECK(ValidatePresentationCommand(misplacedSocket, 1u, 1u).code == ContractError::InvalidArgument);

    ScriptPresentationCmd oobSplit{};
    oobSplit.opcode = ScriptUnifiedOpCode::PresSpineSplitSlot;
    oobSplit.targetLocalRef = 1u;
    oobSplit.keyA = UINT64_C(0x100000001);
    CHECK(ValidatePresentationCommand(oobSplit, 1u, 1u).code == ContractError::InvalidArgument);

    ScriptPresentationCmd oobOrder{};
    oobOrder.opcode = ScriptUnifiedOpCode::PresOrderInsertAtSlot;
    oobOrder.targetLocalRef = 2u;
    oobOrder.secondaryLocalRef = 1u;
    oobOrder.keyA = UINT64_C(0x100000001);
    CHECK(ValidatePresentationCommand(oobOrder, 1u, 2u).code == ContractError::InvalidArgument);

    // 2. CORE-08 ValidateSpineMixRuleCmd & ValidateSpineEventVfxRuleCmd contracts.
    ScriptSpineMixRuleCmd defaultMix{ScriptEntityUuid{1u, 100u}, 0u, 0u, 0u, 0.25f};
    CHECK(!ValidateSpineMixRuleCmd(defaultMix, 1u, 0u).HasError());
    ScriptSpineMixRuleCmd pairMix{ScriptEntityUuid{}, 1u, 1u, 2u, 0.15f};
    CHECK(!ValidateSpineMixRuleCmd(pairMix, 1u, 1u).HasError());
    ScriptSpineMixRuleCmd badHalfMix{ScriptEntityUuid{1u, 100u}, 0u, 1u, 0u, 0.15f};
    CHECK(ValidateSpineMixRuleCmd(badHalfMix, 1u, 0u).code == ContractError::InvalidArgument);
    ScriptSpineMixRuleCmd badMixedTargetMix{ScriptEntityUuid{1u, 100u}, 1u, 1u, 2u, 0.15f};
    CHECK(ValidateSpineMixRuleCmd(badMixedTargetMix, 1u, 1u).code == ContractError::InvalidArgument);
    ScriptSpineMixRuleCmd badNegMix{ScriptEntityUuid{1u, 100u}, 0u, 1u, 2u, -0.1f};
    CHECK(ValidateSpineMixRuleCmd(badNegMix, 1u, 0u).code == ContractError::InvalidArgument);

    ScriptSpineEventVfxRuleCmd goodEvt{ScriptEntityUuid{1u, 100u}, 0u, 7u, 0xE001u, 3u, 4u, 0xFFFFFFFFu, 1.0f};
    CHECK(!ValidateSpineEventVfxRuleCmd(goodEvt, 1u, 0u).HasError());
    ScriptSpineEventVfxRuleCmd badEvtZero{ScriptEntityUuid{1u, 100u}, 0u, 0u, 0xE001u, 3u, 4u, 0xFFFFFFFFu, 1.0f};
    CHECK(ValidateSpineEventVfxRuleCmd(badEvtZero, 1u, 0u).code == ContractError::InvalidArgument);
    ScriptSpineEventVfxRuleCmd badEvtScale{ScriptEntityUuid{1u, 100u}, 0u, 7u, 0xE001u, 3u, 4u, 0xFFFFFFFFu, 0.0f};
    CHECK(ValidateSpineEventVfxRuleCmd(badEvtScale, 1u, 0u).code == ContractError::InvalidArgument);

    // 3. CORE-28 U2-U4 spatial filter parity on ScriptEntitySnapshot (active, layerMask, hasWorldAabb).
    void* worldMem = allocator.allocate(allocator.state, sizeof(MockScriptWorldContext), alignof(MockScriptWorldContext));
    CHECK(worldMem != nullptr);
    auto* worldPtr = new (worldMem) MockScriptWorldContext();
    auto destroyWorld = [&]() noexcept {
        worldPtr->~MockScriptWorldContext();
        allocator.deallocate(allocator.state, worldMem, sizeof(MockScriptWorldContext), alignof(MockScriptWorldContext));
    };
    MockScriptWorldContext& world = *worldPtr;
    world.entityCount = 3u;
    world.entities[0].uuid = ScriptEntityUuid{1u, 10u};
    world.entities[0].alive = true;
    world.entities[0].active = false; // U2: inactive at origin
    world.entities[0].layerMask = 1u;

    world.entities[1].uuid = ScriptEntityUuid{1u, 20u};
    world.entities[1].alive = true;
    world.entities[1].active = true;
    world.entities[1].layerMask = 0u; // U3: zero layerMask at origin

    world.entities[2].uuid = ScriptEntityUuid{1u, 30u};
    world.entities[2].alive = true;
    world.entities[2].active = true;
    world.entities[2].layerMask = 2u;
    world.entities[2].world = ScriptTransform2D{0.0f, 0.0f, 0.0f, 1.0f, 1.0f};
    world.entities[2].width = 40.0f;
    world.entities[2].height = 20.0f;
    world.entities[2].hasWorldAabb = true; // U4: off-center [0, 40] x [-10, 10]
    world.entities[2].aabbMinX = 0.0;
    world.entities[2].aabbMinY = -10.0;
    world.entities[2].aabbMaxX = 40.0;
    world.entities[2].aabbMaxY = 10.0;

    // Right wing [25, -5]..[35, 5] hits entity 2; left wing [-15, -5]..[-5, 5] misses entity 2!
    const bool rRightOk = world.QueryEntitiesInRect(Rect2(Vec2(25.0f, -5.0f), Vec2(10.0f, 10.0f)), {}).Value().totalMatched == 1u;
    const bool rLeftOk = world.QueryEntitiesInRect(Rect2(Vec2(-15.0f, -5.0f), Vec2(10.0f, 10.0f)), {}).Value().totalMatched == 0u;
    ScriptSpatialQueryFilter mask0{};
    mask0.layerMask = 0u;
    const bool rMask0Ok = world.QueryEntitiesInRect(Rect2(Vec2(-100.0f, -100.0f), Vec2(200.0f, 200.0f)), {}, mask0).Value().totalMatched == 0u;
    ScriptSpatialQueryFilter includeInactive{};
    includeInactive.activeOnly = false;
    includeInactive.layerMask = 1u;
    const bool rInactiveOk = world.QueryEntitiesInRadius(Vec2(0.0f, 0.0f), 1.0f, {}, includeInactive).Value().totalMatched == 1u;

    // CORE-27: 64-bit ActionId / ComboId lossless round-trip + UI feedback + Camera2D config/snapshot + ticket validation.
    bool core27Ok = false;
    {
        constexpr uint64_t kDashStrike64 = UINT64_C(0x8195bb05ae1bec18);
        constexpr uint64_t kHighAction64 = UINT64_C(0xCAFEBABE12345678);
        world.ResetStepTelemetry();
        world.stepInfo.fixedDt = 1.0 / 60.0;
        const bool dtOk = (world.StepInfo().fixedDt == (1.0 / 60.0)) &&
                          (world.StepInfo().fixedDt != static_cast<double>(static_cast<float>(1.0 / 60.0)));

        world.bufferedActionIds[0] = kHighAction64;
        world.bufferedActionCount = 1u;
        world.comboMatchIds[0] = kDashStrike64;
        world.comboMatchCount = 1u;
        const bool bufOk = (world.BufferedActionCount() == 1u) && (world.BufferedActionIdAt(0u) == kHighAction64) &&
                           !world.ConsumeBufferedAction(kHighAction64 & UINT64_C(0xFFFFFFFF)) &&
                           world.ConsumeBufferedAction(kHighAction64) &&
                           !world.ConsumeBufferedAction(kHighAction64) && (world.BufferedActionCount() == 0u);
        const bool comboOk = (world.ActiveComboMatchCount() == 1u) && (world.ActiveComboMatchIdAt(0u) == kDashStrike64) &&
                             world.HasComboMatch(kDashStrike64) &&
                             !world.HasComboMatch(kDashStrike64 & UINT64_C(0xFFFFFFFF));

        ScriptCameraShakeConfig shakeCfg{};
        shakeCfg.maxOffsetX = 12.0f;
        shakeCfg.maxOffsetY = 8.0f;
        shakeCfg.maxRotationRadians = 0.04f;
        shakeCfg.traumaDecayPerSecond = 2.0f;
        shakeCfg.frequencyHz = 22.0f;
        shakeCfg.reducedMotion = true;
        shakeCfg.traumaCurve = ScriptCameraTraumaCurve::Cubic;
        const bool shakeOk = world.ConfigureCameraShake(shakeCfg).IsOk() && world.cameraShakeConfigCount == 1u &&
                             world.lastCameraShakeConfig.reducedMotion;

        ScriptCameraFollowDeadzoneConfig followCfg{};
        followCfg.enabled = true;
        followCfg.dampingTauSeconds = 0.15f;
        followCfg.deadzoneHalfSize = Vec2(24.0f, 16.0f);
        followCfg.targetEntityUuid = ScriptEntityUuid{1u, 10u};
        const bool followOk = world.ConfigureCameraFollowDeadzone(followCfg).IsOk() &&
                              world.cameraFollowConfigCount == 1u && world.lastCameraFollowConfig.enabled;

        world.cameraSnapshot.valid = true;
        world.cameraSnapshot.cameraGeneration = 7u;
        world.cameraSnapshot.fixedPosition = Vec2(33.0f, -44.0f);
        const bool snapOk = world.QueryCameraSnapshot().valid && world.QueryCameraSnapshot().cameraGeneration == 7u;

        memcpy(world.uiStateFeedback.activeThemeId, "nova-dark", sizeof("nova-dark"));
        world.uiStateFeedback.themeGeneration = 4u;
        world.uiStateFeedback.activeToastCount = 2u;
        world.uiVirtualListCount = 1u;
        memcpy(world.uiVirtualLists[0].listId, "inv", sizeof("inv"));
        world.uiVirtualLists[0].totalItemCount = 50u;
        ScriptUiVirtualListRangeFeedback vlAt{};
        const bool uiOk = (world.ActiveUiToastCount() == 2u) &&
                          world.QueryUiVirtualListRange(StringView("inv")).IsOk() &&
                          ReadScriptUiVirtualListAt(world, 0u, vlAt) && (vlAt.totalItemCount == 50u);

        world.bufferedActionCount = 0u;
        world.comboMatchCount = 0u;
        world.uiVirtualListCount = 0u;
        core27Ok = dtOk && bufOk && comboOk && shakeOk && followOk && snapOk && uiOk;
    }

    destroyWorld();
    CHECK(rRightOk && rLeftOk && rMask0Ok && rInactiveOk && core27Ok);

    printf("PASS CORE08-CORE28-CONTRACTS spine_preflight=1 mix_event=1 spatial_u2_u4=1 core27_64bit=1\n");
    return true;
}

} // namespace

int main() {
    HeapAllocator heap;
    const bool ok = TestDasRuntimeLeaseRefcounting() &&
                    TestNanoAotWorldBridgeContract(heap.Context()) &&
                    TestCore08SpineAndCore28SpatialContracts(heap.Context());
    const bool clean = heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u &&
                       heap.InvalidDeallocationCount() == 0u && heap.CrossContextDeallocationCount() == 0u;
    printf("g14_world_bridge_checks=%u active=%llu bytes=%llu clean=%d\n", g_checks,
           static_cast<unsigned long long>(heap.ActiveCount()),
           static_cast<unsigned long long>(heap.ActiveBytes()), clean ? 1 : 0);
    return (ok && clean) ? 0 : 1;
}
