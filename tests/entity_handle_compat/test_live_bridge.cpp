#include <value/variant.hpp>
#include <bridges/scene_reflection.hpp>
#include <stdio.h>

using namespace nova;
using namespace nova::scene_reflection;

static_assert(sizeof(ReflectionEntityHandle) == 8 && alignof(ReflectionEntityHandle) == 4);
static_assert(offsetof(ReflectionEntityHandle, generation) == 4);
static_assert(sizeof(ReflectionEntityRef) == 16 && offsetof(ReflectionEntityRef, handle) == 8);
static_assert(sizeof(CallableRef) == 24 && sizeof(Variant) == 32);

int main() {
    int checks = 0;
    int failures = 0;
    const auto check = [&](bool ok, const char* name) {
        ++checks;
        if (!ok) {
            ++failures;
            printf("FAIL %s\n", name);
        }
    };
    constexpr WorldKey world = PackWorld(1, kMaxWorldGeneration);
    EntityRegistry registry(3, world);
    const auto first = registry.Create();
    const auto second = registry.Create();
    const auto tagged = registry.Create(2);
    if (!first || !second || !tagged) {
        return 1;
    }
    const EntityRef actor{world, first.Value()};
    const EntityRef peer{world, second.Value()};
    ReflectionEntityRef wire{};
    check(actor.local.Index() == 0 && Encode(registry, actor, wire) == Conversion::Ok &&
              wire == ReflectionEntityRef{world, {1, 1}}, "slot zero to one");
    const Variant boxed = Variant::FromCallable({wire, 7, 1});
    CallableRef unboxed{};
    EntityRef restored{};
    check(boxed.Validate().IsOk() && boxed.TryGetCallable(unboxed) &&
              Decode(registry, unboxed.target, restored) == Conversion::Ok && restored == actor, "Variant round trip");
    ReflectionEntityRef other{};
    check(Encode(registry, peer, other) == Conversion::Ok && other.handle.index == 2 &&
              Decode(registry, other, restored) == Conversion::Ok && restored == peer, "adjacent reference");

    const ReflectionEntityRef saved = wire;
    check(Encode(registry, {world, tagged.Value()}, wire) == Conversion::UnsupportedTag, "tag loss");
    check(Encode(registry, {world, EntityHandle::Pack(UINT32_MAX, 1)}, wire) == Conversion::IndexOverflow,
          "one-based overflow");
    check(Encode(registry, {world, {}}, wire) == Conversion::InvalidHandle, "null local");
    check(Encode(registry, {PackWorld(1, 1), actor.local}, wire) == Conversion::InvalidWorld, "foreign world");
    check(wire == saved, "failed encode unchanged");
    check(Decode(registry, {world, {0, 1}}, restored) == Conversion::InvalidHandle, "reserved slot");
    check(Decode(registry, {world, {1, 0}}, restored) == Conversion::InvalidHandle, "zero generation");
    check(Decode(registry, {world, {1, 0x01000001}}, restored) == Conversion::GenerationOverflow, "generation alias");
    check(Decode(registry, {PackWorld(1, 1), saved.handle}, restored) == Conversion::InvalidWorld, "old world");
    check(Decode(registry, {world, {3, 1}}, restored) == Conversion::StaleEntity, "tag mismatch");
    check(registry.MarkPendingDestroy(actor.local).IsOk() && registry.CommitDestroyImmediate(actor.local).IsOk(),
          "retire");
    const auto replacement = registry.Create();
    check(replacement && replacement.Value().Index() == 0 && replacement.Value().Generation() == 2, "slot reuse");
    check(Decode(registry, saved, restored) == Conversion::StaleEntity && restored == peer, "stale decode unchanged");
    check(Encode(registry, actor, wire) == Conversion::StaleEntity && wire == saved, "stale encode unchanged");

    // Generation max / retirement without wraparound (CORE-05).
    {
        constexpr WorldKey worldGen = PackWorld(2, 7);
        EntityRegistry nearMax(2, worldGen, EntityHandle::kMaxGeneration - 1u);
        check(nearMax.Capacity() == 2u && nearMax.AvailableCount() == 2u && nearMax.RetiredCount() == 0u,
              "nearMax initial counts");
        const auto hPrevRes = nearMax.Create();
        check(hPrevRes.IsOk() && hPrevRes.Value().Index() == 0u &&
                  hPrevRes.Value().Generation() == EntityHandle::kMaxGeneration - 1u,
              "nearMax slot0 gen max-1");
        const EntityHandle hPrev = hPrevRes.Value();
        check(!nearMax.WillRetireOnDestroy(hPrev), "gen max-1 will not retire yet");

        ReflectionEntityRef prevWire{};
        check(Encode(nearMax, {worldGen, hPrev}, prevWire) == Conversion::Ok &&
                  prevWire.handle.generation == EntityHandle::kMaxGeneration - 1u,
              "encode gen max-1");
        check(nearMax.MarkPendingDestroy(hPrev).IsOk() && nearMax.CommitDestroyImmediate(hPrev).IsOk(),
              "destroy gen max-1");
        check(!nearMax.IsAlive(hPrev) && nearMax.RetiredCount() == 0u && nearMax.AvailableCount() == 2u,
              "gen max-1 recycled");

        const auto hMaxRes = nearMax.Create();
        check(hMaxRes.IsOk() && hMaxRes.Value().Index() == 0u &&
                  hMaxRes.Value().Generation() == EntityHandle::kMaxGeneration,
              "slot0 reaches kMaxGeneration");
        const EntityHandle hMax = hMaxRes.Value();
        check(nearMax.WillRetireOnDestroy(hMax), "kMaxGeneration will retire on destroy");

        ReflectionEntityRef maxWire{};
        EntityRef maxRestored{};
        check(Encode(nearMax, {worldGen, hMax}, maxWire) == Conversion::Ok &&
                  maxWire == ReflectionEntityRef{worldGen, {1u, EntityHandle::kMaxGeneration}},
              "encode kMaxGeneration");
        check(Decode(nearMax, maxWire, maxRestored) == Conversion::Ok &&
                  maxRestored == EntityRef{worldGen, hMax},
              "decode kMaxGeneration");

        // Stale gen max-1 must not alias gen max.
        check(!nearMax.IsAlive(hPrev) && nearMax.MarkPendingDestroy(hPrev).IsErr(), "stale max-1 rejected");
        check(Encode(nearMax, {worldGen, hPrev}, prevWire) == Conversion::StaleEntity, "stale max-1 encode");
        check(Decode(nearMax, {worldGen, {1u, EntityHandle::kMaxGeneration - 1u}}, maxRestored) ==
                  Conversion::StaleEntity,
              "stale max-1 decode");

        // Destroying at kMaxGeneration retires slot 0 permanently instead of wrapping generation.
        check(nearMax.MarkPendingDestroy(hMax).IsOk() && nearMax.CommitDestroyImmediate(hMax).IsOk(),
              "destroy kMaxGeneration");
        check(!nearMax.IsAlive(hMax) && !nearMax.At(0u).IsValid() && nearMax.RetiredCount() == 1u &&
                  nearMax.AliveCount() == 0u && nearMax.AvailableCount() == 1u,
              "kMaxGeneration retires slot without wrap");
        check(Encode(nearMax, {worldGen, hMax}, maxWire) == Conversion::StaleEntity, "retired encode stale");
        check(Decode(nearMax, maxWire, maxRestored) == Conversion::StaleEntity, "retired decode stale");

        // Next Create() must allocate slot 1, never reusing retired slot 0.
        const auto hSlot1Res = nearMax.Create();
        check(hSlot1Res.IsOk() && hSlot1Res.Value().Index() == 1u &&
                  hSlot1Res.Value().Generation() == EntityHandle::kMaxGeneration - 1u,
              "post-retire allocates slot1");

        // Single-slot registry at kMaxGeneration exhausts cleanly to OutOfCapacity after retirement.
        EntityRegistry singleMax(1, PackWorld(3, 1), EntityHandle::kMaxGeneration);
        const auto only = singleMax.Create();
        check(only.IsOk() && singleMax.WillRetireOnDestroy(only.Value()), "singleMax created at max gen");
        check(singleMax.MarkPendingDestroy(only.Value()).IsOk() &&
                  singleMax.CommitDestroyImmediate(only.Value()).IsOk(),
              "singleMax retired");
        const auto afterRetire = singleMax.Create();
        check(afterRetire.IsErr() && afterRetire.Code() == ErrorCode::OutOfCapacity &&
                  singleMax.RetiredCount() == 1u && singleMax.AvailableCount() == 0u,
              "singleMax refuses wraparound reuse");

        // Invalid initial generations and overflow Pack() must fail closed.
        EntityRegistry badGenZero(4, worldGen, 0u);
        EntityRegistry badGenOver(4, worldGen, EntityHandle::kMaxGeneration + 1u);
        check(badGenZero.Capacity() == 0u && badGenZero.Create().IsErr(), "initialGeneration=0 rejected");
        check(badGenOver.Capacity() == 0u && badGenOver.Create().IsErr(), "initialGeneration overflow rejected");
        check(!EntityHandle::Pack(0u, 0u, 1u).IsValid() &&
                  !EntityHandle::Pack(0u, EntityHandle::kMaxGeneration + 1u, 1u).IsValid() &&
                  !EntityHandle::Pack(0u, 0x01000001u, 1u).IsValid() &&
                  !EntityHandle::Pack(0u, 1u, 0u).IsValid(),
              "EntityHandle::Pack rejects zero and overflow generations");
    }

    // Multi-generation stale handle history + pending/double-destroy guards.
    {
        constexpr WorldKey worldHist = PackWorld(4, 9);
        EntityRegistry histReg(4, worldHist);
        EntityHandle history[8]{};
        ReflectionEntityRef histWire[8]{};
        for (uint32_t g = 0u; g < 8u; ++g) {
            const auto created = histReg.Create();
            check(created.IsOk() && created.Value().Index() == 0u && created.Value().Generation() == g + 1u,
                  "churn slot0 generation increments monotonically");
            history[g] = created.Value();
            check(Encode(histReg, {worldHist, history[g]}, histWire[g]) == Conversion::Ok, "churn encode live");
            // CommitDestroyImmediate without MarkPendingDestroy must fail and keep entity alive.
            check(histReg.CommitDestroyImmediate(history[g]).IsErr() && histReg.IsAlive(history[g]),
                  "commit without pending rejected");
            for (uint32_t prev = 0u; prev < g; ++prev) {
                ReflectionEntityRef scratchWire{};
                EntityRef scratchOut{};
                check(!histReg.IsAlive(history[prev]) &&
                          Encode(histReg, {worldHist, history[prev]}, scratchWire) == Conversion::StaleEntity &&
                          Decode(histReg, histWire[prev], scratchOut) == Conversion::StaleEntity,
                      "all historical generations stay stale");
            }
            check(histReg.MarkPendingDestroy(history[g]).IsOk() && histReg.Pending(history[g]) &&
                      histReg.IsAlive(history[g]),
                  "pending entity remains alive until commit");
            check(histReg.CommitDestroyImmediate(history[g]).IsOk() &&
                      histReg.CommitDestroyImmediate(history[g]).IsErr(),
                  "double commit destroy rejected");
        }
    }

    // Cross-world handle isolation and WorldKey boundary matrix.
    {
        constexpr WorldKey wA = PackWorld(1u, 1u);
        constexpr WorldKey wB = PackWorld(1u, 2u);
        constexpr WorldKey wC = PackWorld(2u, 1u);
        constexpr WorldKey wMax = PackWorld(0xFFFFu, kMaxWorldGeneration);
        check(wMax == UINT64_MAX && PackWorld(0u, 1u) == 0u && PackWorld(1u, 0u) == 0u &&
                  PackWorld(1u, kMaxWorldGeneration + 1u) == 0u,
              "WorldKey PackWorld boundaries");

        EntityRegistry regA(4, wA);
        EntityRegistry regB(4, wB);
        EntityRegistry regC(4, wC);
        EntityRegistry regMax(4, wMax);
        const auto hA = regA.Create();
        const auto hB = regB.Create();
        const auto hC = regC.Create();
        const auto hM = regMax.Create();
        check(hA.IsOk() && hB.IsOk() && hC.IsOk() && hM.IsOk(), "multi-world creates ok");
        check(hA.Value() == hB.Value() && hA.Value() == hC.Value() &&
                  EntityRef{wA, hA.Value()} != EntityRef{wB, hB.Value()} &&
                  EntityRef{wA, hA.Value()} != EntityRef{wC, hC.Value()},
              "identical local handles distinguished by WorldKey");

        ReflectionEntityRef wireA{};
        ReflectionEntityRef wireMax{};
        EntityRef outRef{};
        check(Encode(regA, {wA, hA.Value()}, wireA) == Conversion::Ok, "encode regA");
        check(Encode(regMax, {wMax, hM.Value()}, wireMax) == Conversion::Ok, "encode regMax");
        check(Decode(regMax, wireMax, outRef) == Conversion::Ok && outRef == EntityRef{wMax, hM.Value()},
              "decode regMax");
        const Variant boxedMax = Variant::FromCallable({wireMax, 13u, 2u});
        CallableRef unboxedMax{};
        check(boxedMax.Validate().IsOk() && boxedMax.TryGetCallable(unboxedMax) &&
                  Decode(regMax, unboxedMax.target, outRef) == Conversion::Ok &&
                  outRef == EntityRef{wMax, hM.Value()},
              "Variant callable round-trip with max WorldKey");

        const ReflectionEntityRef sentinelWire = wireA;
        const EntityRef sentinelRef = outRef;
        check(Encode(regA, {wB, hB.Value()}, wireA) == Conversion::InvalidWorld && wireA == sentinelWire,
              "cross-world same-slot diff-gen encode rejected");
        check(Encode(regA, {wC, hC.Value()}, wireA) == Conversion::InvalidWorld && wireA == sentinelWire,
              "cross-world diff-slot same-gen encode rejected");
        check(Decode(regB, wireA, outRef) == Conversion::InvalidWorld && outRef == sentinelRef,
              "cross-world same-slot diff-gen decode rejected");
        check(Decode(regC, wireA, outRef) == Conversion::InvalidWorld && outRef == sentinelRef,
              "cross-world diff-slot same-gen decode rejected");

        // Half-zero / zero world keys rejected.
        const WorldKey badWorlds[] = {0u, UINT64_C(0x0000000000000001), UINT64_C(0x0000000100000000)};
        for (size_t i = 0; i < sizeof(badWorlds) / sizeof(badWorlds[0]); ++i) {
            check(Encode(regA, {badWorlds[i], hA.Value()}, wireA) == Conversion::InvalidWorld,
                  "malformed worldKey encode rejected");
            check(Decode(regA, {badWorlds[i], sentinelWire.handle}, outRef) == Conversion::InvalidWorld,
                  "malformed worldKey decode rejected");
        }
    }

    // 128-bit EntityUUID layout, byte-wire round-trip, ordering, HashKey, and HashMap<EntityUUID, EntityRef>.
    {
        static_assert(sizeof(EntityUUID) == 16u && alignof(EntityUUID) == 8u);
        const EntityUUID nullUuid{0u, 0u};
        const EntityUUID lowOnly{0u, 1u};
        const EntityUUID highOnly{1u, 0u};
        const EntityUUID pattern{UINT64_C(0x0123456789ABCDEF), UINT64_C(0xFEDCBA9876543210)};
        const EntityUUID swapped{pattern.low, pattern.high};
        const EntityUUID maxUuid{UINT64_MAX, UINT64_MAX};
        check(!nullUuid.Valid() && lowOnly.Valid() && highOnly.Valid() && pattern.Valid() && maxUuid.Valid(),
              "EntityUUID Valid() semantics");
        check(nullUuid.Before(lowOnly) && lowOnly.Before(highOnly) && highOnly.Before(maxUuid) &&
                  !lowOnly.Before(lowOnly) && !highOnly.Before(lowOnly),
              "EntityUUID strict weak ordering");
        check(HashKey(pattern) == HashKey(EntityUUID{pattern.high, pattern.low}) &&
                  HashKey(pattern) != HashKey(swapped) &&
                  HashKey(pattern) != HashKey(EntityUUID{pattern.high ^ 1u, pattern.low}) &&
                  HashKey(pattern) != HashKey(EntityUUID{pattern.high, pattern.low ^ 1u}),
              "EntityUUID HashKey deterministic and sensitive to both 64-bit halves");

        // Exact 16-byte little-endian wire serialization round-trip.
        const EntityUUID wireSamples[] = {
            nullUuid,
            lowOnly,
            highOnly,
            pattern,
            swapped,
            {UINT64_MAX, 0u},
            {0u, UINT64_MAX},
            maxUuid,
        };
        for (size_t i = 0; i < sizeof(wireSamples) / sizeof(wireSamples[0]); ++i) {
            uint8_t bytes[16]{};
            for (unsigned b = 0; b < 8u; ++b) {
                bytes[b] = static_cast<uint8_t>((wireSamples[i].low >> (b * 8u)) & 0xFFu);
                bytes[8u + b] = static_cast<uint8_t>((wireSamples[i].high >> (b * 8u)) & 0xFFu);
            }
            uint64_t lo = 0u;
            uint64_t hi = 0u;
            for (unsigned b = 0; b < 8u; ++b) {
                lo |= static_cast<uint64_t>(bytes[b]) << (b * 8u);
                hi |= static_cast<uint64_t>(bytes[8u + b]) << (b * 8u);
            }
            const EntityUUID decoded{hi, lo};
            check(decoded == wireSamples[i] && HashKey(decoded) == HashKey(wireSamples[i]),
                  "128-bit EntityUUID byte wire round-trip");
        }

        // Cross-world EntityUUID -> EntityRef table with zero-leak allocator verification.
        HeapAllocator heap;
        {
            constexpr WorldKey w1 = PackWorld(5u, 11u);
            constexpr WorldKey w2 = PackWorld(6u, 11u);
            EntityRegistry reg1(64, w1);
            EntityRegistry reg2(64, w2);
            FlatHashMap<EntityUUID, EntityRef> table(heap.Context());
            check(table.Reserve(128u), "uuid table reserve");

            EntityUUID uuids[64]{};
            EntityRef refs[64]{};
            for (uint32_t i = 0u; i < 64u; ++i) {
                const bool useFirst = (i & 1u) == 0u;
                EntityRegistry& owner = useFirst ? reg1 : reg2;
                const auto created = owner.Create(static_cast<uint8_t>((i % 5u) + 1u));
                check(created.IsOk(), "uuid table create entity");
                const uint64_t hi = Mix64(UINT64_C(0xA5A5000000000000) + i);
                const uint64_t lo = Mix64(UINT64_C(0x5A5A000000000000) + (i * 131u + 17u));
                uuids[i] = EntityUUID{hi, lo};
                refs[i] = EntityRef{owner.Key(), created.Value()};
                check(table.TryInsert(uuids[i], refs[i]) == FlatHashMap<EntityUUID, EntityRef>::MapStatus::Ok,
                      "uuid table insert");
            }
            for (uint32_t i = 0u; i < 64u; ++i) {
                const EntityRef* found = table.Find(uuids[i]);
                const EntityRegistry& owner = ((i & 1u) == 0u) ? reg1 : reg2;
                check(found != nullptr && *found == refs[i] && owner.IsAlive(found->local),
                      "uuid table round-trip resolves live cross-world EntityRef");
            }
            check(table.Find(EntityUUID{uuids[0].high, uuids[0].low ^ UINT64_C(1)}) == nullptr,
                  "uuid single-bit flip misses");

            // Destroy entity 0; UUID entry detects stale handle until explicitly rebound.
            check(reg1.MarkPendingDestroy(refs[0].local).IsOk() && reg1.CommitDestroyImmediate(refs[0].local).IsOk(),
                  "uuid table destroy entity 0");
            const EntityRef* staleEntry = table.Find(uuids[0]);
            check(staleEntry != nullptr && !reg1.IsAlive(staleEntry->local), "uuid detects stale entity");
            const auto reborn = reg1.Create();
            check(reborn.IsOk() && reborn.Value().Index() == refs[0].local.Index() &&
                      reborn.Value().Generation() == refs[0].local.Generation() + 1u,
                  "uuid entity slot reborn");
            check(table.TryInsertOrAssign(uuids[0], EntityRef{w1, reborn.Value()}) ==
                      FlatHashMap<EntityUUID, EntityRef>::MapStatus::Ok,
                  "uuid rebind");
            const EntityRef* reboundEntry = table.Find(uuids[0]);
            check(reboundEntry != nullptr && reboundEntry->local == reborn.Value() &&
                      reg1.IsAlive(reboundEntry->local),
                  "uuid rebound entry live");
        }
        check(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u &&
                  heap.InvalidDeallocationCount() == 0u && heap.CrossContextDeallocationCount() == 0u,
              "uuid table zero leak");
    }

    printf("LIVE_BRIDGE checks=%d failures=%d\n", checks, failures);
    return failures ? 1 : 0;
}
