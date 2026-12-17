// Real-header interoperability probe against the current
// engine/scene/world/entity.hpp and engine/scene/world/entity.cpp.
// Zero-STL C++20 (ADR-0012).

#include <world/entity.hpp>

#include "unified_entity_handle.hpp"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <type_traits>

static_assert(sizeof(nova::EntityHandle) == sizeof(nova::compat::UnifiedEntityHandle));
static_assert(alignof(nova::EntityHandle) == alignof(nova::compat::UnifiedEntityHandle));
static_assert(sizeof(nova::EntityRef) == sizeof(nova::compat::UnifiedEntityRef));
static_assert(alignof(nova::EntityRef) == alignof(nova::compat::UnifiedEntityRef));
static_assert(offsetof(nova::EntityRef, world) == offsetof(nova::compat::UnifiedEntityRef, world));
static_assert(offsetof(nova::EntityRef, local) == offsetof(nova::compat::UnifiedEntityRef, local));
static_assert(nova::EntityHandle::kMaxGeneration == nova::compat::UnifiedEntityHandle::kMaxGeneration);
static_assert(nova::EntityHandle::kMaxIndex == nova::compat::UnifiedEntityHandle::kMaxIndex);
static_assert(std::is_trivially_copyable_v<nova::EntityHandle>);
static_assert(std::is_trivially_copyable_v<nova::EntityRef>);

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool cond, const char* label) noexcept {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        printf("FAIL: %s\n", label);
    }
}

} // namespace

int main() {
    using namespace nova::compat;

    const nova::WorldKey world = nova::PackWorld(2u, 7u);
    Check(world == PackWorld(2u, 7u) && world != 0u, "PackWorld identical");

    // Exercise live EntityRegistry starting at slot 0.
    nova::EntityRegistry registry(4u, world, 1u);
    const nova::Result<nova::EntityHandle> r0 = registry.Create(1u);
    const nova::Result<nova::EntityHandle> r1 = registry.Create(5u);
    Check(r0.IsOk() && r1.IsOk(), "registry create");

    const nova::EntityHandle h0 = r0.Value();
    const nova::EntityHandle h1 = r1.Value();
    Check(h0.Index() == 0u && h0.Generation() == 1u && h0.TypeTag() == 1u, "live registry allocates slot 0");
    Check(h1.Index() == 1u && h1.Generation() == 1u && h1.TypeTag() == 5u, "live registry allocates slot 1");

    // Lossless round-trip: real scene EntityHandle -> Unified -> PackedView -> Unified -> real scene EntityHandle.
    UnifiedEntityHandle u0{};
    Check(FromLegacyScene(LegacySceneHandle{h0.raw}, u0) == CompatStatus::Ok, "h0 -> unified");
    Check(u0.IsValid() && u0.Index() == 0u && u0.Generation() == 1u && u0.TypeTag() == 1u && u0.raw == h0.raw,
          "u0 bit-identical to live h0");

    PackedHandleView pv0{};
    UnifiedEntityHandle u0Back{};
    Check(ToPackedView(u0, pv0) == CompatStatus::Ok && FromPackedView(pv0, u0Back) == CompatStatus::Ok && u0Back == u0,
          "h0 packed wire round-trip");
    const nova::EntityHandle restored0{u0Back.raw};
    Check(restored0 == h0 && registry.IsAlive(restored0), "restored h0 alive in live EntityRegistry");

    // Slot 0 destroy + generation increment + slot reuse.
    Check(registry.MarkPendingDestroy(h0).IsOk(), "mark pending destroy h0");
    Check(registry.CommitDestroyImmediate(h0).IsOk(), "commit destroy h0");
    Check(!registry.IsAlive(h0), "old h0 stale");

    const nova::Result<nova::EntityHandle> r0Gen2 = registry.Create(9u);
    Check(r0Gen2.IsOk(), "reuse slot 0");
    const nova::EntityHandle h0Gen2 = r0Gen2.Value();
    Check(h0Gen2.Index() == 0u && h0Gen2.Generation() == 2u && h0Gen2.TypeTag() == 9u, "slot 0 gen=2 tag=9");

    UnifiedEntityHandle u0Gen2{};
    Check(FromLegacyScene(LegacySceneHandle{h0Gen2.raw}, u0Gen2) == CompatStatus::Ok, "h0Gen2 -> unified");
    Check(u0Gen2 != u0 && u0Gen2.Index() == 0u && u0Gen2.Generation() == 2u && u0Gen2.TypeTag() == 9u,
          "unified distinguishes reused slot 0 generation");

    // Retirement at kMaxGeneration (anti-ABA).
    nova::EntityRegistry retireReg(1u, world, nova::EntityHandle::kMaxGeneration);
    const nova::Result<nova::EntityHandle> rMax = retireReg.Create(255u);
    Check(rMax.IsOk(), "create at kMaxGeneration");
    UnifiedEntityHandle uMax{};
    Check(FromLegacyScene(LegacySceneHandle{rMax.Value().raw}, uMax) == CompatStatus::Ok, "kMaxGeneration -> unified");
    Check(uMax.IsValid() && uMax.Generation() == UnifiedEntityHandle::kMaxGeneration && uMax.TypeTag() == 255u,
          "kMaxGeneration preserved");
    Check(retireReg.MarkPendingDestroy(rMax.Value()).IsOk() && retireReg.CommitDestroyImmediate(rMax.Value()).IsOk(),
          "destroy at kMaxGeneration");
    Check(retireReg.Create(1u).IsErr(), "retired slot refuses reuse");

    // Real scene EntityRef round-trip.
    const nova::EntityRef sceneRef{world, h0Gen2};
    UnifiedEntityRef uRef{};
    Check(FromLegacySceneRef(LegacySceneRef{sceneRef.world, LegacySceneHandle{sceneRef.local.raw}}, uRef) ==
                  CompatStatus::Ok,
          "live EntityRef -> unified");
    LegacySceneRef backSceneRef{};
    Check(ToLegacySceneRef(uRef, backSceneRef) == CompatStatus::Ok && backSceneRef.world == sceneRef.world &&
                  backSceneRef.local.raw == sceneRef.local.raw,
          "unified -> live EntityRef bit-identical");

    printf("SCENE_INTEROP checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
