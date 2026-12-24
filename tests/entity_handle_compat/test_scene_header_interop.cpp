// Real-header interoperability probe against the current
// engine/scene/world/entity.hpp and engine/scene/world/entity.cpp.
// Zero-STL C++20 (ADR-0012).

#include <world/entity.hpp>

#include "unified_entity_handle.hpp"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <type_traits>

// Compile-time ABI, layout, and constant parity against live engine/scene/world/entity.hpp.
static_assert(std::is_same_v<nova::WorldKey, nova::compat::WorldKey>);
static_assert(sizeof(nova::WorldKey) == 8u && alignof(nova::WorldKey) == 8u);
static_assert(nova::kMaxWorldGeneration == nova::compat::kMaxWorldGeneration);
static_assert(nova::PackWorld(0u, 1u) == 0u && nova::PackWorld(1u, 0u) == 0u);
static_assert(nova::PackWorld(1u, nova::kMaxWorldGeneration + 1u) == 0u);
static_assert(nova::PackWorld(0xFFFFu, nova::kMaxWorldGeneration) ==
              nova::compat::PackWorld(0xFFFFu, nova::compat::kMaxWorldGeneration));

static_assert(sizeof(nova::EntityHandle) == sizeof(nova::compat::UnifiedEntityHandle));
static_assert(alignof(nova::EntityHandle) == alignof(nova::compat::UnifiedEntityHandle));
static_assert(offsetof(nova::EntityHandle, raw) == offsetof(nova::compat::UnifiedEntityHandle, raw));
static_assert(std::is_standard_layout_v<nova::EntityHandle>);
static_assert(std::is_trivially_copyable_v<nova::EntityHandle>);
static_assert(std::is_trivially_destructible_v<nova::EntityHandle>);

static_assert(sizeof(nova::EntityRef) == sizeof(nova::compat::UnifiedEntityRef));
static_assert(alignof(nova::EntityRef) == alignof(nova::compat::UnifiedEntityRef));
static_assert(offsetof(nova::EntityRef, world) == offsetof(nova::compat::UnifiedEntityRef, world));
static_assert(offsetof(nova::EntityRef, local) == offsetof(nova::compat::UnifiedEntityRef, local));
static_assert(std::is_standard_layout_v<nova::EntityRef>);
static_assert(std::is_trivially_copyable_v<nova::EntityRef>);
static_assert(std::is_trivially_destructible_v<nova::EntityRef>);

static_assert(sizeof(nova::EntityUUID) == sizeof(nova::compat::UnifiedEntityUuid));
static_assert(alignof(nova::EntityUUID) == alignof(nova::compat::UnifiedEntityUuid));
static_assert(offsetof(nova::EntityUUID, high) == offsetof(nova::compat::UnifiedEntityUuid, high));
static_assert(offsetof(nova::EntityUUID, low) == offsetof(nova::compat::UnifiedEntityUuid, low));
static_assert(std::is_standard_layout_v<nova::EntityUUID>);
static_assert(std::is_trivially_copyable_v<nova::EntityUUID>);
static_assert(std::is_trivially_destructible_v<nova::EntityUUID>);

static_assert(nova::EntityHandle::kMaxGeneration == nova::compat::UnifiedEntityHandle::kMaxGeneration);
static_assert(nova::EntityHandle::kMaxIndex == nova::compat::UnifiedEntityHandle::kMaxIndex);
static_assert(nova::EntityHandle::Pack(0u, 1u, 1u).raw == nova::compat::UnifiedEntityHandle::Pack(0u, 1u, 1u).raw);
static_assert(nova::EntityHandle::Pack(nova::EntityHandle::kMaxIndex, nova::EntityHandle::kMaxGeneration, 0xFFu).raw ==
              nova::compat::UnifiedEntityHandle::Pack(nova::compat::UnifiedEntityHandle::kMaxIndex,
                                                      nova::compat::UnifiedEntityHandle::kMaxGeneration, 0xFFu)
                      .raw);
static_assert(nova::EntityHandle::Pack(0u, 0u, 1u).raw == 0u);
static_assert(nova::EntityHandle::Pack(0u, nova::EntityHandle::kMaxGeneration + 1u, 1u).raw == 0u);
static_assert(nova::EntityHandle::Pack(0u, 0x01000001u, 1u).raw == 0u);
static_assert(nova::EntityHandle::Pack(0u, 1u, 0u).raw == 0u);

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
    Check(world == PackWorld(2u, 7u) && IsValidWorldKey(world) && WorldSlot(world) == 2u &&
                  WorldGeneration(world) == 7u,
          "PackWorld identical and decodable");

    // 1. Live EntityRegistry starting at slot 0 + lossless Unified/Packed round-trip.
    nova::EntityRegistry registry(4u, world, 1u);
    const nova::Result<nova::EntityHandle> r0 = registry.Create(1u);
    const nova::Result<nova::EntityHandle> r1 = registry.Create(5u);
    Check(r0.IsOk() && r1.IsOk(), "registry create");

    const nova::EntityHandle h0 = r0.Value();
    const nova::EntityHandle h1 = r1.Value();
    Check(h0.Index() == 0u && h0.Generation() == 1u && h0.TypeTag() == 1u, "live registry allocates slot 0");
    Check(h1.Index() == 1u && h1.Generation() == 1u && h1.TypeTag() == 5u, "live registry allocates slot 1");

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

    // 2. Multi-generation churn on slot 0 + stale handle rejection across all historical generations.
    nova::EntityHandle slot0History[6]{};
    UnifiedEntityHandle uHistory[6]{};
    slot0History[0] = h0;
    uHistory[0] = u0;
    for (uint32_t step = 0u; step < 5u; ++step) {
        Check(registry.MarkPendingDestroy(slot0History[step]).IsOk(), "mark pending destroy slot0");
        Check(registry.CommitDestroyImmediate(slot0History[step]).IsOk(), "commit destroy slot0");
        Check(!registry.IsAlive(slot0History[step]), "destroyed slot0 stale");

        const uint8_t nextTag = static_cast<uint8_t>(9u + step);
        const nova::Result<nova::EntityHandle> nextRes = registry.Create(nextTag);
        Check(nextRes.IsOk(), "reuse slot 0");
        const nova::EntityHandle nextH = nextRes.Value();
        Check(nextH.Index() == 0u && nextH.Generation() == step + 2u && nextH.TypeTag() == nextTag,
              "slot 0 generation increments monotonically");
        slot0History[step + 1u] = nextH;

        Check(FromLegacyScene(LegacySceneHandle{nextH.raw}, uHistory[step + 1u]) == CompatStatus::Ok,
              "reused slot0 -> unified");
        for (uint32_t prev = 0u; prev <= step; ++prev) {
            Check(!registry.IsAlive(slot0History[prev]) && uHistory[step + 1u] != uHistory[prev],
                  "historical slot0 generations stay stale and distinct");
        }
    }

    // 3. Malformed raw bit patterns fail closed in both EntityRegistry::IsAlive and FromLegacyScene.
    const uint64_t malformedRaws[] = {
        UINT64_C(0x0000000000000001),
        UINT64_C(0x0000000100000000),
        UINT64_C(0x0100000000000000),
        UINT64_C(0x0000000100000001),
        UINT64_C(0x0100000000000001),
    };
    for (size_t i = 0; i < sizeof(malformedRaws) / sizeof(malformedRaws[0]); ++i) {
        const nova::EntityHandle badScene{malformedRaws[i]};
        UnifiedEntityHandle badOut = u0;
        Check(!registry.IsAlive(badScene), "live registry rejects malformed raw handle");
        Check(FromLegacyScene(LegacySceneHandle{badScene.raw}, badOut) == CompatStatus::MalformedHandle &&
                      badOut.IsNull(),
              "FromLegacyScene rejects malformed raw handle and clears out");
    }

    // 4. Near-max generation -> kMaxGeneration retirement (anti-ABA, no wraparound).
    {
        nova::EntityRegistry nearMax(2u, world, nova::EntityHandle::kMaxGeneration - 1u);
        const nova::Result<nova::EntityHandle> rPrev = nearMax.Create(12u);
        Check(rPrev.IsOk() && rPrev.Value().Generation() == nova::EntityHandle::kMaxGeneration - 1u &&
                      !nearMax.WillRetireOnDestroy(rPrev.Value()),
              "create at kMaxGeneration - 1");
        Check(nearMax.MarkPendingDestroy(rPrev.Value()).IsOk() && nearMax.CommitDestroyImmediate(rPrev.Value()).IsOk(),
              "recycle at kMaxGeneration - 1");
        Check(nearMax.RetiredCount() == 0u && nearMax.AvailableCount() == 2u, "gen max-1 recycled without retire");

        const nova::Result<nova::EntityHandle> rMax = nearMax.Create(255u);
        Check(rMax.IsOk() && rMax.Value().Index() == 0u &&
                      rMax.Value().Generation() == nova::EntityHandle::kMaxGeneration &&
                      nearMax.WillRetireOnDestroy(rMax.Value()),
              "create at kMaxGeneration marks retirement");
        UnifiedEntityHandle uMax{};
        Check(FromLegacyScene(LegacySceneHandle{rMax.Value().raw}, uMax) == CompatStatus::Ok,
              "kMaxGeneration -> unified");
        Check(uMax.IsValid() && uMax.Generation() == UnifiedEntityHandle::kMaxGeneration && uMax.TypeTag() == 255u,
              "kMaxGeneration preserved");
        Check(nearMax.MarkPendingDestroy(rMax.Value()).IsOk() && nearMax.CommitDestroyImmediate(rMax.Value()).IsOk(),
              "destroy at kMaxGeneration");
        Check(!nearMax.IsAlive(rMax.Value()) && !nearMax.IsAlive(rPrev.Value()) && nearMax.RetiredCount() == 1u &&
                      nearMax.AvailableCount() == 1u,
              "kMaxGeneration retires slot 0 permanently");

        // Next allocation must land on slot 1, never wrapping slot 0.
        const nova::Result<nova::EntityHandle> rSlot1 = nearMax.Create(3u);
        Check(rSlot1.IsOk() && rSlot1.Value().Index() == 1u, "post-retire allocates slot 1");

        // Single-slot exhaustion at kMaxGeneration fails closed with OutOfCapacity.
        nova::EntityRegistry retireReg(1u, world, nova::EntityHandle::kMaxGeneration);
        const nova::Result<nova::EntityHandle> rOnly = retireReg.Create(255u);
        Check(rOnly.IsOk() && retireReg.MarkPendingDestroy(rOnly.Value()).IsOk() &&
                      retireReg.CommitDestroyImmediate(rOnly.Value()).IsOk(),
              "single-slot kMaxGeneration destroy");
        const nova::Result<nova::EntityHandle> rAfter = retireReg.Create(1u);
        Check(rAfter.IsErr() && rAfter.Code() == nova::ErrorCode::OutOfCapacity, "retired slot refuses reuse");
    }

    // 5. Cross-world EntityRef isolation, max WorldKey, null/partial/malformed WorldKey guards.
    {
        const nova::WorldKey worlds[] = {
            nova::PackWorld(1u, 1u),
            nova::PackWorld(1u, 2u),
            nova::PackWorld(2u, 1u),
            nova::PackWorld(0xFFFFu, nova::kMaxWorldGeneration),
        };
        Check(worlds[3] == UINT64_MAX, "max WorldKey fills 64 bits");

        UnifiedEntityRef captured[4]{};
        for (size_t i = 0; i < 4u; ++i) {
            nova::EntityRegistry wReg(2u, worlds[i], 1u);
            const nova::Result<nova::EntityHandle> created = wReg.Create(static_cast<uint8_t>(i + 1u));
            Check(created.IsOk() && created.Value().Index() == 0u, "cross-world slot 0 create");
            const nova::EntityRef sceneRef{worlds[i], created.Value()};
            UnifiedEntityRef uRef{};
            Check(FromLegacySceneRef(LegacySceneRef{sceneRef.world, LegacySceneHandle{sceneRef.local.raw}}, uRef) ==
                          CompatStatus::Ok &&
                      uRef.IsValid(),
                  "cross-world live EntityRef -> unified");

            PackedRefView packedRef{};
            UnifiedEntityRef fromPacked{};
            Check(ToPackedRefView(uRef, packedRef) == CompatStatus::Ok &&
                          FromPackedRefView(packedRef, fromPacked) == CompatStatus::Ok && fromPacked == uRef,
                  "cross-world EntityRef packed wire round-trip");

            LegacySceneRef backSceneRef{};
            Check(ToLegacySceneRef(uRef, backSceneRef) == CompatStatus::Ok && backSceneRef.world == sceneRef.world &&
                          backSceneRef.local.raw == sceneRef.local.raw,
                  "cross-world unified -> live EntityRef bit-identical");
            captured[i] = uRef;
            for (size_t j = 0; j < i; ++j) {
                Check(captured[i] != captured[j] && captured[i].world != captured[j].world,
                      "cross-world EntityRef instances remain distinct");
            }
        }

        // Null EntityRef round-trip.
        UnifiedEntityRef nullOut = captured[0];
        LegacySceneRef backNull{};
        Check(FromLegacySceneRef(LegacySceneRef{0u, LegacySceneHandle{0u}}, nullOut) == CompatStatus::Ok &&
                      nullOut.IsNull(),
              "null scene EntityRef -> unified");
        Check(ToLegacySceneRef(nullOut, backNull) == CompatStatus::Ok && backNull.world == 0u &&
                      backNull.local.raw == 0u,
              "null unified EntityRef -> scene");

        // Half-zero malformed WorldKey & partial EntityRef rejections across scene and packed bridges.
        const nova::WorldKey badWorlds[] = {UINT64_C(0x0000000000000001), UINT64_C(0x0000000100000000)};
        for (size_t i = 0; i < sizeof(badWorlds) / sizeof(badWorlds[0]); ++i) {
            UnifiedEntityRef rejOut = captured[0];
            LegacySceneRef rejScene{};
            PackedRefView rejPacked{};
            Check(IsMalformedWorldKey(badWorlds[i]), "half-zero WorldKey classified malformed");
            Check(FromLegacySceneRef(LegacySceneRef{badWorlds[i], LegacySceneHandle{slot0History[5].raw}}, rejOut) ==
                          CompatStatus::MalformedWorldKey &&
                      rejOut.IsNull(),
                  "FromLegacySceneRef rejects half-zero WorldKey");
            Check(ToLegacySceneRef(UnifiedEntityRef{badWorlds[i], uHistory[5]}, rejScene) ==
                          CompatStatus::MalformedWorldKey &&
                      rejScene.world == 0u && rejScene.local.raw == 0u,
                  "ToLegacySceneRef rejects half-zero WorldKey");
            Check(ToPackedRefView(UnifiedEntityRef{badWorlds[i], uHistory[5]}, rejPacked) ==
                          CompatStatus::MalformedWorldKey &&
                      rejPacked.world == 0u && rejPacked.local.index == 0u && rejPacked.local.packedMeta == 0u,
                  "ToPackedRefView rejects half-zero WorldKey");
        }
        UnifiedEntityRef partialOut = captured[0];
        Check(FromLegacySceneRef(LegacySceneRef{world, LegacySceneHandle{0u}}, partialOut) ==
                      CompatStatus::PartialEntityRef &&
                  partialOut.IsNull(),
              "FromLegacySceneRef rejects world-only partial ref");
        Check(FromLegacySceneRef(LegacySceneRef{0u, LegacySceneHandle{slot0History[5].raw}}, partialOut) ==
                      CompatStatus::PartialEntityRef &&
                  partialOut.IsNull(),
              "FromLegacySceneRef rejects local-only partial ref");
    }

    // 6. 128-bit nova::EntityUUID <-> UnifiedEntityUuid wire interop + cross-world FlatHashMap zero-leak.
    {
        const nova::EntityUUID samples[] = {
            {0u, 0u},
            {0u, 1u},
            {1u, 0u},
            {UINT64_C(0x0123456789ABCDEF), UINT64_C(0xFEDCBA9876543210)},
            {UINT64_C(0xFEDCBA9876543210), UINT64_C(0x0123456789ABCDEF)},
            {UINT64_MAX, 0u},
            {0u, UINT64_MAX},
            {UINT64_MAX, UINT64_MAX},
        };
        for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
            const UnifiedEntityUuid compatId{samples[i].high, samples[i].low};
            Check(samples[i].Valid() == compatId.IsValid() && (i == 0u ? compatId.IsNull() : !compatId.IsNull()),
                  "EntityUUID vs UnifiedEntityUuid validity parity");
            uint8_t wire[16]{};
            compatId.ToBytesLe(wire);
            const UnifiedEntityUuid decoded = UnifiedEntityUuid::FromBytesLe(wire);
            const nova::EntityUUID restoredScene{decoded.high, decoded.low};
            Check(decoded == compatId && restoredScene == samples[i] &&
                          nova::HashKey(restoredScene) == nova::HashKey(samples[i]),
                  "128-bit EntityUUID LE wire round-trip");
            if (i + 1u < sizeof(samples) / sizeof(samples[0]) && i < 3u) {
                Check(samples[i].Before(samples[i + 1u]) == compatId.Before({samples[i + 1u].high, samples[i + 1u].low}),
                      "EntityUUID vs UnifiedEntityUuid ordering parity");
            }
        }
        Check(nova::HashKey(samples[3]) != nova::HashKey(samples[4]) &&
                      nova::HashKey(samples[3]) != nova::HashKey(nova::EntityUUID{samples[3].high ^ 1u, samples[3].low}) &&
                      nova::HashKey(samples[3]) != nova::HashKey(nova::EntityUUID{samples[3].high, samples[3].low ^ 1u}),
              "EntityUUID HashKey sensitive to high/low swap and bit flips");

        nova::HeapAllocator heap;
        {
            const nova::WorldKey wA = nova::PackWorld(10u, 3u);
            const nova::WorldKey wB = nova::PackWorld(11u, 3u);
            nova::EntityRegistry regA(16u, wA, 1u);
            nova::EntityRegistry regB(16u, wB, 1u);
            nova::FlatHashMap<nova::EntityUUID, UnifiedEntityRef> uuidTable(heap.Context());
            Check(uuidTable.Reserve(32u), "scene uuid map reserve");

            nova::EntityUUID ids[16]{};
            UnifiedEntityRef targets[16]{};
            for (uint32_t i = 0u; i < 16u; ++i) {
                nova::EntityRegistry& owner = ((i & 1u) == 0u) ? regA : regB;
                const nova::Result<nova::EntityHandle> created = owner.Create(static_cast<uint8_t>((i % 4u) + 1u));
                Check(created.IsOk(), "scene uuid entity create");
                ids[i] = nova::EntityUUID{nova::Mix64(UINT64_C(0x3141592600000000) + i),
                                          nova::Mix64(UINT64_C(0x2718281800000000) + i * 29u)};
                UnifiedEntityHandle uLocal{};
                Check(FromLegacyScene(LegacySceneHandle{created.Value().raw}, uLocal) == CompatStatus::Ok,
                      "scene uuid local -> unified");
                targets[i] = UnifiedEntityRef{owner.Key(), uLocal};
                Check(uuidTable.TryInsert(ids[i], targets[i]) ==
                              nova::FlatHashMap<nova::EntityUUID, UnifiedEntityRef>::MapStatus::Ok,
                      "scene uuid map insert");
            }
            for (uint32_t i = 0u; i < 16u; ++i) {
                uint8_t wire[16]{};
                UnifiedEntityUuid{ids[i].high, ids[i].low}.ToBytesLe(wire);
                const UnifiedEntityUuid rebuilt = UnifiedEntityUuid::FromBytesLe(wire);
                const UnifiedEntityRef* found = uuidTable.Find(nova::EntityUUID{rebuilt.high, rebuilt.low});
                const nova::EntityRegistry& owner = ((i & 1u) == 0u) ? regA : regB;
                Check(found != nullptr && *found == targets[i] &&
                              owner.IsAlive(nova::EntityHandle{found->local.raw}),
                      "scene uuid wire lookup resolves live cross-world entity");
            }
            // Destroy entity 0 and prove UUID lookup detects stale local handle until rebound.
            const nova::EntityHandle old0{targets[0].local.raw};
            Check(regA.MarkPendingDestroy(old0).IsOk() && regA.CommitDestroyImmediate(old0).IsOk(),
                  "scene uuid destroy entity 0");
            const UnifiedEntityRef* stale = uuidTable.Find(ids[0]);
            Check(stale != nullptr && !regA.IsAlive(nova::EntityHandle{stale->local.raw}),
                  "scene uuid table detects stale entity");
            const nova::Result<nova::EntityHandle> reborn = regA.Create(7u);
            Check(reborn.IsOk() && reborn.Value().Index() == 0u && reborn.Value().Generation() == 2u,
                  "scene uuid slot 0 reborn");
            UnifiedEntityHandle uReborn{};
            Check(FromLegacyScene(LegacySceneHandle{reborn.Value().raw}, uReborn) == CompatStatus::Ok,
                  "reborn -> unified");
            Check(uuidTable.TryInsertOrAssign(ids[0], UnifiedEntityRef{wA, uReborn}) ==
                          nova::FlatHashMap<nova::EntityUUID, UnifiedEntityRef>::MapStatus::Ok,
                  "scene uuid rebind");
            const UnifiedEntityRef* rebound = uuidTable.Find(ids[0]);
            Check(rebound != nullptr && rebound->local == uReborn &&
                          regA.IsAlive(nova::EntityHandle{rebound->local.raw}),
                  "scene uuid rebound entry live");
        }
        Check(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u &&
                      heap.CrossContextDeallocationCount() == 0u && heap.FailureCount() == 0u,
              "scene uuid map zero leak");
    }

    printf("SCENE_INTEROP checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
