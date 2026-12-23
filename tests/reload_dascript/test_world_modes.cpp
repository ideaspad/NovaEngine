// Link this consumer independently against each production bridge. Only the world is a test double.
#include "mock_script_world.hpp"
#include "script_host_2d.hpp"
#if NOVA_TEST_NANO
#include "runtime2d_nano_aot_host.hpp"
#else
#include "world_fixture.hpp"
#endif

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
