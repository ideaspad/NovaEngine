// Real-header interoperability probe against the current
// engine/reflection/value/value_types.hpp and engine/reflection/value/variant.hpp.
// Zero-STL C++20 (ADR-0012).

#include <foundation.hpp>
#include <value/value_types.hpp>
#include <value/variant.hpp>

#include "unified_entity_handle.hpp"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <type_traits>
#include <utility>

// Compile-time ABI, layout, and offset parity against live engine/reflection headers.
static_assert(sizeof(nova::ReflectionEntityHandle) == sizeof(nova::compat::UnifiedEntityHandle));
static_assert(sizeof(nova::ReflectionEntityHandle) == sizeof(nova::compat::LegacyReflectionHandle));
static_assert(alignof(nova::ReflectionEntityHandle) == alignof(nova::compat::LegacyReflectionHandle));
static_assert(offsetof(nova::ReflectionEntityHandle, index) == offsetof(nova::compat::LegacyReflectionHandle, index));
static_assert(offsetof(nova::ReflectionEntityHandle, generation) ==
              offsetof(nova::compat::LegacyReflectionHandle, generation));
static_assert(std::is_standard_layout_v<nova::ReflectionEntityHandle>);
static_assert(std::is_trivially_copyable_v<nova::ReflectionEntityHandle>);
static_assert(std::is_trivially_destructible_v<nova::ReflectionEntityHandle>);

static_assert(sizeof(nova::ReflectionEntityRef) == sizeof(nova::compat::UnifiedEntityRef));
static_assert(alignof(nova::ReflectionEntityRef) == alignof(nova::compat::UnifiedEntityRef));
static_assert(offsetof(nova::ReflectionEntityRef, worldKey) == offsetof(nova::compat::UnifiedEntityRef, world));
static_assert(offsetof(nova::ReflectionEntityRef, handle) == offsetof(nova::compat::UnifiedEntityRef, local));
static_assert(offsetof(nova::ReflectionEntityRef, worldKey) == offsetof(nova::compat::LegacyReflectionRef, worldKey));
static_assert(offsetof(nova::ReflectionEntityRef, handle) == offsetof(nova::compat::LegacyReflectionRef, handle));
static_assert(std::is_standard_layout_v<nova::ReflectionEntityRef>);
static_assert(std::is_trivially_copyable_v<nova::ReflectionEntityRef>);
static_assert(std::is_trivially_destructible_v<nova::ReflectionEntityRef>);

static_assert(sizeof(nova::CallableRef) == sizeof(nova::compat::UnifiedCallableRef));
static_assert(alignof(nova::CallableRef) == alignof(nova::compat::UnifiedCallableRef));
static_assert(offsetof(nova::CallableRef, target) == offsetof(nova::compat::UnifiedCallableRef, target));
static_assert(offsetof(nova::CallableRef, methodId) == offsetof(nova::compat::UnifiedCallableRef, methodId));
static_assert(offsetof(nova::CallableRef, scriptSlot) == offsetof(nova::compat::UnifiedCallableRef, scriptSlot));
static_assert(std::is_standard_layout_v<nova::CallableRef>);
static_assert(std::is_trivially_copyable_v<nova::CallableRef>);
static_assert(std::is_trivially_destructible_v<nova::CallableRef>);

static_assert(sizeof(nova::Variant) == 32u && alignof(nova::Variant) == 8u);
static_assert(sizeof(nova::VariantType) == 1u && alignof(nova::VariantType) == 1u);
static_assert(nova::VariantType::EntityHandle != nova::VariantType::Callable);
static_assert(sizeof(nova::compat::UnifiedEntityUuid) == 16u && alignof(nova::compat::UnifiedEntityUuid) == 8u);

namespace nova::compat {

[[nodiscard]] inline uint64_t HashKey(const UnifiedEntityUuid& id) noexcept {
    return nova::Mix64(id.high ^ nova::Mix64(id.low + UINT64_C(0x9E3779B97F4A7C15)));
}

} // namespace nova::compat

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

    // 1. Live reflection ReflectionEntityHandle{7, 3} -> Unified -> live reflection Variant -> round-trip.
    const nova::ReflectionEntityHandle liveRefl{7u, 3u};
    Check(liveRefl.IsValid(), "live reflection {7,3} valid");

    UnifiedEntityHandle unified{};
    Check(FromLegacyReflection(LegacyReflectionHandle{liveRefl.index, liveRefl.generation}, unified, 12u) ==
                  CompatStatus::Ok,
          "live reflection -> unified");
    Check(unified.IsValid() && unified.Index() == 7u && unified.Generation() == 3u && unified.TypeTag() == 12u,
          "unified preserves live reflection fields + tag");

    LegacyReflectionHandle backLegacy{};
    uint8_t outTag = 0u;
    Check(ToLegacyReflection(unified, backLegacy, &outTag) == CompatStatus::Ok && outTag == 12u,
          "unified -> legacy reflection");
    const nova::ReflectionEntityHandle restoredLive{backLegacy.index, backLegacy.generation};
    Check(restoredLive == liveRefl, "live reflection round-trip equal");

    // 2. Live reflection Variant + CallableRef + COW String zero-leak check.
    nova::HeapAllocator heap;
    const nova::AllocatorContext ctx = heap.Context();
    {
        const nova::Variant vHandle = nova::Variant::FromEntityHandle(restoredLive);
        Check(vHandle.Validate().IsOk(), "live Variant ReflectionEntityHandle valid");
        nova::ReflectionEntityHandle extracted{};
        Check(vHandle.TryGetEntityHandle(extracted) && extracted == liveRefl,
              "live Variant ReflectionEntityHandle extract");

        const nova::ReflectionEntityRef liveRef{PackWorld(1u, 1u), restoredLive};
        const nova::CallableRef liveCallable{liveRef, 42u, 9u};
        const nova::Variant vCallable = nova::Variant::FromCallable(liveCallable);
        Check(vCallable.Validate().IsOk(), "live Variant CallableRef valid");
        nova::CallableRef extractedCallable{};
        Check(vCallable.TryGetCallable(extractedCallable) && extractedCallable.target == liveRef &&
                      extractedCallable.methodId == 42u && extractedCallable.scriptSlot == 9u,
              "live Variant CallableRef extract");

        nova::Result<nova::Variant> vStr = nova::Variant::TryFromString(ctx, nova::StringView("live-refl-cow"));
        Check(vStr.IsOk() && vStr.Value().Validate().IsOk(), "live Variant String ok");
        nova::Variant copyStr(vStr.Value());
        Check(copyStr.StringUseCount() == 2u, "live Variant COW count == 2");
        copyStr.SetCallable(liveCallable);
        Check(vStr.Value().StringUseCount() == 1u, "live Variant switch to Callable releases String ref");
    }
    Check(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u &&
                  heap.TotalAllocationCount() == heap.TotalDeallocationCount(),
          "live reflection Variant zero leak");

    // 3. Slot 0 incompatibility vs lossless PackedHandleView (RFC-0005 §2.2 anti-example A).
    const nova::ReflectionEntityHandle liveSlot0{0u, 1u};
    Check(!liveSlot0.IsValid(), "live reflection rejects index==0 (reserved transport sentinel)");
    const UnifiedEntityHandle unifiedSlot0 = UnifiedEntityHandle::Pack(0u, 1u, 4u);
    outTag = 0xAAu;
    Check(ToLegacyReflection(unifiedSlot0, backLegacy, &outTag) == CompatStatus::ZeroIndexIncompatible &&
                  backLegacy.index == 0u && backLegacy.generation == 0u && outTag == 0u,
          "semantic bridge refuses dropping slot 0 and clears outputs");
    PackedHandleView packed{};
    UnifiedEntityHandle slot0Back{};
    Check(ToPackedView(unifiedSlot0, packed) == CompatStatus::Ok &&
                  FromPackedView(packed, slot0Back) == CompatStatus::Ok && slot0Back == unifiedSlot0,
          "packed view preserves slot 0 losslessly");

    // 4. Generation boundaries, overflow wraparound guards, half-zero sentinels, and malformed inputs.
    {
        const nova::ReflectionEntityHandle maxLive{UnifiedEntityHandle::kMaxIndex,
                                                   UnifiedEntityHandle::kMaxGeneration};
        Check(maxLive.IsValid(), "max live reflection handle valid");
        UnifiedEntityHandle uMax{};
        Check(FromLegacyReflection(LegacyReflectionHandle{maxLive.index, maxLive.generation}, uMax, 0xFFu) ==
                      CompatStatus::Ok &&
                  uMax.raw == UINT64_MAX,
              "max live reflection handle packs to UINT64_MAX");
        LegacyReflectionHandle maxBack{};
        uint8_t maxTag = 0u;
        Check(ToLegacyReflection(uMax, maxBack, &maxTag) == CompatStatus::Ok && maxBack.index == maxLive.index &&
                      maxBack.generation == maxLive.generation && maxTag == 0xFFu,
              "max unified handle round-trips to live reflection");
        const nova::Variant vMax = nova::Variant::FromEntityHandle({maxBack.index, maxBack.generation});
        nova::ReflectionEntityHandle vMaxOut{};
        Check(vMax.Validate().IsOk() && vMax.TryGetEntityHandle(vMaxOut) && vMaxOut == maxLive,
              "live Variant preserves max index/generation");

        // Null sentinel round-trip.
        UnifiedEntityHandle uNull = uMax;
        Check(FromLegacyReflection(LegacyReflectionHandle{0u, 0u}, uNull) == CompatStatus::Ok && uNull.IsNull(),
              "null reflection handle -> unified null");
        outTag = 0x55u;
        Check(ToLegacyReflection(uNull, backLegacy, &outTag) == CompatStatus::Ok && backLegacy.index == 0u &&
                      backLegacy.generation == 0u && outTag == 0u,
              "unified null -> reflection null");

        // Half-zero sentinels {0, 3} and {7, 0}.
        const nova::ReflectionEntityHandle liveHalfZeroA{0u, 3u};
        const nova::ReflectionEntityHandle liveHalfZeroB{7u, 0u};
        Check(!liveHalfZeroA.IsValid() && !liveHalfZeroB.IsValid(), "live reflection half-zero sentinels invalid");
        UnifiedEntityHandle rejOut = uMax;
        Check(FromLegacyReflection(LegacyReflectionHandle{liveHalfZeroA.index, liveHalfZeroA.generation}, rejOut) ==
                      CompatStatus::LegacyHalfZeroSentinel &&
                  rejOut.IsNull(),
              "bridge rejects live {0,3} sentinel");
        rejOut = uMax;
        Check(FromLegacyReflection(LegacyReflectionHandle{liveHalfZeroB.index, liveHalfZeroB.generation}, rejOut) ==
                      CompatStatus::LegacyHalfZeroSentinel &&
                  rejOut.IsNull(),
              "bridge rejects live {7,0} sentinel");

        // 24-bit generation overflow (no wraparound to 0 or 1).
        const uint32_t overflowGens[] = {0x01000000u, 0x01000001u, 0xFFFFFFFFu};
        for (size_t i = 0; i < sizeof(overflowGens) / sizeof(overflowGens[0]); ++i) {
            rejOut = uMax;
            Check(FromLegacyReflection(LegacyReflectionHandle{7u, overflowGens[i]}, rejOut) ==
                          CompatStatus::GenerationOverflow &&
                      rejOut.IsNull(),
                  "bridge rejects 24-bit generation overflow");
        }

        // Invalid typeTag == 0 and malformed UnifiedEntityHandle.
        rejOut = uMax;
        Check(FromLegacyReflection(LegacyReflectionHandle{7u, 3u}, rejOut, 0u) == CompatStatus::InvalidTypeTag &&
                  rejOut.IsNull(),
              "bridge rejects zero typeTag");
        outTag = 0x77u;
        Check(ToLegacyReflection(UnifiedEntityHandle::FromRaw(UINT64_C(0x0000000100000007)), backLegacy, &outTag) ==
                      CompatStatus::MalformedHandle &&
                  backLegacy.index == 0u && backLegacy.generation == 0u && outTag == 0u,
              "ToLegacyReflection rejects malformed handle and clears outputs");
    }

    // 5. Cross-world ReflectionEntityRef & CallableRef isolation + half-zero WorldKey guards.
    {
        const WorldKey worlds[] = {
            PackWorld(1u, 1u),
            PackWorld(1u, 2u),
            PackWorld(2u, 1u),
            PackWorld(0xFFFFu, kMaxWorldGeneration),
        };
        const nova::ReflectionEntityHandle sharedHandle{11u, 5u};
        UnifiedEntityRef unifiedRefs[4]{};
        for (size_t i = 0; i < 4u; ++i) {
            const nova::ReflectionEntityRef wRef{worlds[i], sharedHandle};
            Check(wRef.IsValid(), "cross-world live ReflectionEntityRef valid");
            Check(FromLegacyReflectionRef(LegacyReflectionRef{wRef.worldKey, {wRef.handle.index, wRef.handle.generation}},
                                          unifiedRefs[i], static_cast<uint8_t>(i + 2u)) == CompatStatus::Ok &&
                      unifiedRefs[i].IsValid(),
                  "cross-world live ReflectionEntityRef -> unified");

            LegacyReflectionRef backRef{};
            uint8_t tagOut = 0u;
            Check(ToLegacyReflectionRef(unifiedRefs[i], backRef, &tagOut) == CompatStatus::Ok &&
                          tagOut == static_cast<uint8_t>(i + 2u) && backRef.worldKey == wRef.worldKey &&
                          backRef.handle.index == sharedHandle.index &&
                          backRef.handle.generation == sharedHandle.generation,
                  "cross-world unified -> live ReflectionEntityRef");

            const nova::CallableRef call{{backRef.worldKey, {backRef.handle.index, backRef.handle.generation}},
                                         100u + static_cast<uint32_t>(i), static_cast<uint32_t>(i + 1u)};
            nova::Variant vCall = nova::Variant::FromCallable(call);
            nova::Variant vMoved(std::move(vCall));
            nova::CallableRef gotCall{};
            Check(vCall.IsNil() && vMoved.Validate().IsOk() && vMoved.TryGetCallable(gotCall) &&
                          gotCall.target == wRef && gotCall.methodId == call.methodId &&
                          gotCall.scriptSlot == call.scriptSlot,
                  "cross-world Variant CallableRef move round-trip");

            for (size_t j = 0; j < i; ++j) {
                Check(unifiedRefs[i] != unifiedRefs[j], "same handle in different worlds must not compare equal");
            }
        }

        // Slot 0 cross-world ref: rejected by legacy reflection bridge, preserved by PackedRefView.
        const UnifiedEntityRef slot0WorldRef{worlds[3], UnifiedEntityHandle::Pack(0u, 9u, 6u)};
        LegacyReflectionRef slot0BackRef{};
        outTag = 0x33u;
        Check(ToLegacyReflectionRef(slot0WorldRef, slot0BackRef, &outTag) == CompatStatus::ZeroIndexIncompatible &&
                      slot0BackRef.worldKey == 0u && slot0BackRef.handle.index == 0u && outTag == 0u,
              "ToLegacyReflectionRef rejects slot 0");
        PackedRefView packedWorldRef{};
        UnifiedEntityRef unpackedWorldRef{};
        Check(ToPackedRefView(slot0WorldRef, packedWorldRef) == CompatStatus::Ok &&
                      FromPackedRefView(packedWorldRef, unpackedWorldRef) == CompatStatus::Ok &&
                      unpackedWorldRef == slot0WorldRef,
              "PackedRefView preserves cross-world slot 0 losslessly");

        // Half-zero malformed WorldKey and partial ReflectionEntityRef rejections.
        const WorldKey badWorlds[] = {UINT64_C(0x0000000000000001), UINT64_C(0x0000000100000000)};
        for (size_t i = 0; i < sizeof(badWorlds) / sizeof(badWorlds[0]); ++i) {
            UnifiedEntityRef rejRef = unifiedRefs[0];
            LegacyReflectionRef rejLegacy{};
            outTag = 0x44u;
            Check(FromLegacyReflectionRef(LegacyReflectionRef{badWorlds[i], {7u, 3u}}, rejRef) ==
                          CompatStatus::MalformedWorldKey &&
                      rejRef.IsNull(),
                  "FromLegacyReflectionRef rejects half-zero WorldKey");
            Check(ToLegacyReflectionRef(UnifiedEntityRef{badWorlds[i], unified}, rejLegacy, &outTag) ==
                          CompatStatus::MalformedWorldKey &&
                      rejLegacy.worldKey == 0u && rejLegacy.handle.index == 0u && outTag == 0u,
                  "ToLegacyReflectionRef rejects half-zero WorldKey");
        }
        UnifiedEntityRef partialOut = unifiedRefs[0];
        Check(FromLegacyReflectionRef(LegacyReflectionRef{worlds[0], {0u, 0u}}, partialOut) ==
                      CompatStatus::PartialEntityRef &&
                  partialOut.IsNull(),
              "FromLegacyReflectionRef rejects world-only partial ref");
        Check(FromLegacyReflectionRef(LegacyReflectionRef{0u, {7u, 3u}}, partialOut) ==
                      CompatStatus::PartialEntityRef &&
                  partialOut.IsNull(),
              "FromLegacyReflectionRef rejects local-only partial ref");
    }

    // 6. 128-bit UnifiedEntityUuid LE wire round-trip + FlatHashMap<UnifiedEntityUuid, nova::Variant> zero-leak.
    {
        nova::HeapAllocator uuidHeap;
        const nova::AllocatorContext uuidCtx = uuidHeap.Context();
        {
            nova::FlatHashMap<UnifiedEntityUuid, nova::Variant> map(uuidCtx);
            Check(map.Reserve(32u), "reflection uuid map reserve");
            const WorldKey world = PackWorld(4u, 8u);
            for (uint32_t i = 0u; i < 16u; ++i) {
                const UnifiedEntityUuid id{nova::Mix64(UINT64_C(0xCAFE000000000000) + i),
                                           nova::Mix64(UINT64_C(0xBABE000000000000) + i * 19u)};
                Check(id.IsValid(), "reflection uuid valid");

                nova::Variant val;
                if ((i % 3u) == 0u) {
                    const nova::Result<nova::Variant> strRes =
                            nova::Variant::TryFromString(uuidCtx, nova::StringView("uuid-reflection-cow-entry"));
                    Check(strRes.IsOk(), "uuid map string variant");
                    val = strRes.Value();
                } else if ((i % 3u) == 1u) {
                    val = nova::Variant::FromEntityHandle({i + 1u, (i % 7u) + 1u});
                } else {
                    val = nova::Variant::FromCallable({{world, {i + 1u, (i % 5u) + 1u}}, 200u + i, i});
                }
                Check(map.TryInsert(id, val) == nova::FlatHashMap<UnifiedEntityUuid, nova::Variant>::MapStatus::Ok,
                      "reflection uuid map insert");

                uint8_t wire[16]{};
                id.ToBytesLe(wire);
                const UnifiedEntityUuid decoded = UnifiedEntityUuid::FromBytesLe(wire);
                const nova::Variant* found = map.Find(decoded);
                Check(found != nullptr && found->Validate().IsOk() && found->Type() == val.Type(),
                      "reflection uuid LE wire lookup matches Variant");
            }
            // Single-bit flip misses.
            const UnifiedEntityUuid sampleId{nova::Mix64(UINT64_C(0xCAFE000000000000)),
                                             nova::Mix64(UINT64_C(0xBABE000000000000))};
            Check(map.Find(UnifiedEntityUuid{sampleId.high, sampleId.low ^ 1u}) == nullptr,
                  "reflection uuid bit flip misses");
        }
        Check(uuidHeap.ActiveCount() == 0u && uuidHeap.ActiveBytes() == 0u &&
                      uuidHeap.InvalidDeallocationCount() == 0u &&
                      uuidHeap.CrossContextDeallocationCount() == 0u && uuidHeap.FailureCount() == 0u,
              "reflection uuid Variant map zero leak");
    }

    printf("REFLECTION_INTEROP checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
