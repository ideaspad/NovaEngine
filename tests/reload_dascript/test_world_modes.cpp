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
    world.stepInfo.phase = ScriptCallPhase::ResetCandidate;
    REQUIRE(host.ResetWorld(world).IsOk());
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
        REQUIRE(host.StepWorld(world).IsOk());
        REQUIRE(!world.latch.hasError && world.rngSteps == 1u && world.transformCount == 1u);
        REQUIRE(world.propsCount == 1u && world.cameraCount == 1u && world.vfxCount == 1u);
        REQUIRE(world.lastUiBindI32 == static_cast<int32_t>(tick * 10u));
        REQUIRE(world.ReadFieldI64(world.typeGuid, 1u, -1).Value() == world.lastUiBindI32);
        uint32_t xBits = 0u;
        memcpy(&xBits, &world.lastTransform.x, sizeof(xBits));
        printf("WORLD tick=%u score=%d x=%08x rng=%llu\n", tick, world.lastUiBindI32, xBits,
               static_cast<unsigned long long>(world.rng.State()));
    }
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
