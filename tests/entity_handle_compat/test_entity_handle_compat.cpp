#include "unified_entity_handle.hpp"

#include <new>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <type_traits>
#include <utility>

#include <foundation.hpp>

namespace nova::compat::test {

namespace {

// Prototype 32-byte Variant mirroring engine/reflection/value/variant.hpp with
// unified 64-bit EntityHandle / 16-byte EntityRef / 24-byte CallableRef inside
// the 24-byte Payload union, plus COW String payload backed by HeapAllocator.
enum class CompatVariantType : uint8_t {
    Nil = 0,
    Int64,
    EntityHandle,
    EntityRef,
    Callable,
    String,
};

struct CompatStringPayload {
    SharedCount count;
    AllocatorContext allocator;
    String value;

    explicit CompatStringPayload(AllocatorContext context) noexcept : count(1), allocator(context), value(context) {}
    CompatStringPayload(const CompatStringPayload&) = delete;
    CompatStringPayload& operator=(const CompatStringPayload&) = delete;
};

struct alignas(8) CompatVariant {
    union Payload {
        bool b;
        int64_t i64;
        double f64;
        float vec4[4];
        uint64_t handle64;
        UnifiedEntityHandle entityHandle;
        UnifiedEntityRef entityRef;
        UnifiedCallableRef callable;
        void* refCountedPtr;
        unsigned char raw[24];
    };
    static_assert(sizeof(Payload) == 24u);
    static_assert(alignof(Payload) == 8u);
    static_assert(std::is_trivially_copyable_v<Payload>);
    static_assert(std::is_trivially_destructible_v<Payload>);

    CompatVariant() noexcept : m_type(CompatVariantType::Nil), m_reserved{}, m_data{} {}

    CompatVariant(const CompatVariant& other) noexcept : m_type(CompatVariantType::Nil), m_reserved{}, m_data{} {
        CopyFrom(other);
    }

    CompatVariant(CompatVariant&& other) noexcept : m_type(other.m_type), m_reserved{}, m_data(other.m_data) {
        other.m_type = CompatVariantType::Nil;
        other.m_data = Payload{};
    }

    CompatVariant& operator=(const CompatVariant& other) noexcept {
        if (this != &other) {
            CompatVariant temp(other);
            Reset();
            m_type = temp.m_type;
            m_data = temp.m_data;
            temp.m_type = CompatVariantType::Nil;
            temp.m_data = Payload{};
        }
        return *this;
    }

    CompatVariant& operator=(CompatVariant&& other) noexcept {
        if (this != &other) {
            Reset();
            m_type = other.m_type;
            m_data = other.m_data;
            other.m_type = CompatVariantType::Nil;
            other.m_data = Payload{};
        }
        return *this;
    }

    ~CompatVariant() { Reset(); }

    void Reset() noexcept {
        if (m_type == CompatVariantType::String) {
            CompatStringPayload* payload = static_cast<CompatStringPayload*>(m_data.refCountedPtr);
            if (payload != nullptr && payload->count.TryRelease() == RefReleaseResult::DroppedToZero) {
                const AllocatorContext allocator = payload->allocator;
                payload->~CompatStringPayload();
                (void)allocator.DeallocateRaw(payload, sizeof(CompatStringPayload), alignof(CompatStringPayload));
            }
        }
        m_type = CompatVariantType::Nil;
        for (size_t i = 0; i < sizeof(m_reserved); ++i) {
            m_reserved[i] = 0u;
        }
        m_data = Payload{};
    }

    void SetEntityHandle(UnifiedEntityHandle value) noexcept {
        Reset();
        m_type = CompatVariantType::EntityHandle;
        m_data.entityHandle = value;
    }

    void SetEntityRef(UnifiedEntityRef value) noexcept {
        Reset();
        m_type = CompatVariantType::EntityRef;
        m_data.entityRef = value;
    }

    void SetCallable(UnifiedCallableRef value) noexcept {
        Reset();
        m_type = CompatVariantType::Callable;
        m_data.callable = value;
    }

    [[nodiscard]] bool TrySetString(AllocatorContext allocator, StringView text) noexcept {
        if (!allocator.IsValid()) {
            return false;
        }
        void* mem = allocator.AllocateRaw(sizeof(CompatStringPayload), alignof(CompatStringPayload));
        if (mem == nullptr) {
            return false;
        }
        CompatStringPayload* payload = ::new (mem) CompatStringPayload(allocator);
        if (!payload->value.TryAssign(text)) {
            payload->~CompatStringPayload();
            (void)allocator.DeallocateRaw(mem, sizeof(CompatStringPayload), alignof(CompatStringPayload));
            return false;
        }
        Reset();
        m_type = CompatVariantType::String;
        m_data.refCountedPtr = payload;
        return true;
    }

    [[nodiscard]] CompatVariantType Type() const noexcept { return m_type; }

    [[nodiscard]] bool TryGetEntityHandle(UnifiedEntityHandle& out) const noexcept {
        if (m_type != CompatVariantType::EntityHandle) {
            return false;
        }
        out = m_data.entityHandle;
        return true;
    }

    [[nodiscard]] bool TryGetEntityRef(UnifiedEntityRef& out) const noexcept {
        if (m_type != CompatVariantType::EntityRef) {
            return false;
        }
        out = m_data.entityRef;
        return true;
    }

    [[nodiscard]] bool TryGetCallable(UnifiedCallableRef& out) const noexcept {
        if (m_type != CompatVariantType::Callable) {
            return false;
        }
        out = m_data.callable;
        return true;
    }

    [[nodiscard]] StringView AsStringView() const noexcept {
        if (m_type != CompatVariantType::String || m_data.refCountedPtr == nullptr) {
            return StringView();
        }
        return static_cast<const CompatStringPayload*>(m_data.refCountedPtr)->value.View();
    }

    [[nodiscard]] uint32_t StringUseCount() const noexcept {
        if (m_type != CompatVariantType::String || m_data.refCountedPtr == nullptr) {
            return 0u;
        }
        return static_cast<const CompatStringPayload*>(m_data.refCountedPtr)->count.Count();
    }

    [[nodiscard]] bool Validate() const noexcept {
        switch (m_type) {
            case CompatVariantType::Nil:
            case CompatVariantType::Int64:
                return true;
            case CompatVariantType::EntityHandle:
                return !m_data.entityHandle.IsMalformed();
            case CompatVariantType::EntityRef:
                return !m_data.entityRef.IsMalformed();
            case CompatVariantType::Callable:
                return m_data.callable.IsValid();
            case CompatVariantType::String: {
                const CompatStringPayload* p = static_cast<const CompatStringPayload*>(m_data.refCountedPtr);
                return p != nullptr && p->count.Count() > 0u;
            }
        }
        return false;
    }

private:
    void CopyFrom(const CompatVariant& other) noexcept {
        m_type = other.m_type;
        if (other.m_type == CompatVariantType::String) {
            CompatStringPayload* payload = static_cast<CompatStringPayload*>(other.m_data.refCountedPtr);
            if (payload != nullptr) {
                (void)payload->count.TryRetain();
            }
            m_data.refCountedPtr = payload;
        } else {
            m_data = other.m_data;
        }
    }

    CompatVariantType m_type = CompatVariantType::Nil;
    uint8_t m_reserved[7] = {};
    Payload m_data{};
};

static_assert(sizeof(CompatVariant) == 32u);
static_assert(alignof(CompatVariant) == 8u);

// Compile-time bridge constexpr checks.
constexpr bool CheckConstexprBridges() noexcept {
    const UnifiedEntityHandle slot0 = UnifiedEntityHandle::Pack(0u, 1u, 1u);
    LegacySceneHandle sceneH{};
    if (ToLegacyScene(slot0, sceneH) != CompatStatus::Ok || sceneH.raw != slot0.raw) {
        return false;
    }
    UnifiedEntityHandle backScene{};
    if (FromLegacyScene(sceneH, backScene) != CompatStatus::Ok || backScene != slot0) {
        return false;
    }
    PackedHandleView packed{};
    if (ToPackedView(slot0, packed) != CompatStatus::Ok || packed.index != 0u || packed.packedMeta != 0x01000001u) {
        return false;
    }
    UnifiedEntityHandle backPacked{};
    if (FromPackedView(packed, backPacked) != CompatStatus::Ok || backPacked != slot0) {
        return false;
    }
    LegacyReflectionHandle refl{};
    if (ToLegacyReflection(slot0, refl) != CompatStatus::ZeroIndexIncompatible) {
        return false;
    }
    UnifiedEntityHandle halfZeroOut{};
    if (FromLegacyReflection(LegacyReflectionHandle{0u, 3u}, halfZeroOut) != CompatStatus::LegacyHalfZeroSentinel) {
        return false;
    }
    if (FromLegacyReflection(LegacyReflectionHandle{7u, 0x01000000u}, halfZeroOut) !=
        CompatStatus::GenerationOverflow) {
        return false;
    }
    return true;
}
static_assert(CheckConstexprBridges());

int g_checks = 0;
int g_failures = 0;

void Check(bool cond, const char* label) noexcept {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        printf("FAIL: %s\n", label);
    }
}

void RunLayoutAndSentinelTests() noexcept {
    const UnifiedEntityHandle nullH = UnifiedEntityHandle::Null();
    Check(nullH.raw == 0u && nullH.IsNull() && !nullH.IsValid() && !nullH.IsMalformed(), "null sentinel tri-state");

    const UnifiedEntityHandle slot0 = UnifiedEntityHandle::Pack(0u, 1u, 1u);
    Check(!slot0.IsNull() && slot0.IsValid() && !slot0.IsMalformed(), "slot0 valid");
    Check(slot0.Index() == 0u && slot0.Generation() == 1u && slot0.TypeTag() == 1u, "slot0 fields");
    Check(slot0 != nullH, "slot0 distinct from null");

    const UnifiedEntityHandle maxH =
            UnifiedEntityHandle::Pack(UnifiedEntityHandle::kMaxIndex, UnifiedEntityHandle::kMaxGeneration, 255u);
    Check(maxH.IsValid() && maxH.Index() == 0xFFFFFFFFu && maxH.Generation() == 0x00FFFFFFu && maxH.TypeTag() == 255u,
          "max boundary pack");

    const uint64_t malformedBits[] = {
            UINT64_C(0x0000000000000001),
            UINT64_C(0x0000000000000007),
            UINT64_C(0x0100000000000000),
            UINT64_C(0xFF000000FFFFFFFF),
            UINT64_C(0x0000000100000000),
            UINT64_C(0x00FFFFFF00000005),
    };
    for (size_t i = 0; i < sizeof(malformedBits) / sizeof(malformedBits[0]); ++i) {
        const UnifiedEntityHandle bad = UnifiedEntityHandle::FromRaw(malformedBits[i]);
        Check(!bad.IsNull() && !bad.IsValid() && bad.IsMalformed(), "malformed bit pattern detected");
    }
    printf("CASE layout_and_sentinels OK\n");
}

void RunSceneAndPackedBridgeTests() noexcept {
    const uint32_t indices[] = {0u, 1u, 7u, 255u, 65536u, 0x7FFFFFFFu, 0xFFFFFFFFu};
    const uint32_t gens[] = {1u, 2u, 3u, 0x0000FFFFu, 0x00FFFFFEu, 0x00FFFFFFu};
    const uint8_t tags[] = {1u, 2u, 42u, 127u, 255u};

    for (size_t i = 0; i < sizeof(indices) / sizeof(indices[0]); ++i) {
        for (size_t g = 0; g < sizeof(gens) / sizeof(gens[0]); ++g) {
            for (size_t t = 0; t < sizeof(tags) / sizeof(tags[0]); ++t) {
                const UnifiedEntityHandle u = UnifiedEntityHandle::Pack(indices[i], gens[g], tags[t]);
                LegacySceneHandle s{};
                UnifiedEntityHandle uBackS{};
                Check(ToLegacyScene(u, s) == CompatStatus::Ok && s.raw == u.raw, "scene forward lossless");
                Check(FromLegacyScene(s, uBackS) == CompatStatus::Ok && uBackS == u, "scene backward lossless");

                PackedHandleView p{};
                UnifiedEntityHandle uBackP{};
                Check(ToPackedView(u, p) == CompatStatus::Ok, "packed forward ok");
                Check(p.index == indices[i], "packed index preserved");
                Check(FromPackedView(p, uBackP) == CompatStatus::Ok && uBackP == u, "packed backward lossless");
            }
        }
    }

    // Null round-trip on both bridges.
    LegacySceneHandle sNull{};
    UnifiedEntityHandle uNull{};
    Check(ToLegacyScene(UnifiedEntityHandle::Null(), sNull) == CompatStatus::Ok && sNull.raw == 0u, "scene null fwd");
    Check(FromLegacyScene(sNull, uNull) == CompatStatus::Ok && uNull.IsNull(), "scene null back");

    PackedHandleView pNull{};
    Check(ToPackedView(UnifiedEntityHandle::Null(), pNull) == CompatStatus::Ok && pNull.index == 0u &&
                  pNull.packedMeta == 0u,
          "packed null fwd");
    Check(FromPackedView(pNull, uNull) == CompatStatus::Ok && uNull.IsNull(), "packed null back");

    // Malformed rejection on both bridges.
    const UnifiedEntityHandle malformed = UnifiedEntityHandle::FromRaw(UINT64_C(0x0000000100000007));
    Check(ToLegacyScene(malformed, sNull) == CompatStatus::MalformedHandle, "scene rejects malformed unified");
    Check(FromLegacyScene(LegacySceneHandle{UINT64_C(0x0100000000000005)}, uNull) == CompatStatus::MalformedHandle,
          "scene rejects malformed legacy");
    Check(ToPackedView(malformed, pNull) == CompatStatus::MalformedHandle, "packed rejects malformed unified");
    Check(FromPackedView(PackedHandleView{5u, 0x00000003u}, uNull) == CompatStatus::MalformedHandle,
          "packed rejects zero tag");
    Check(FromPackedView(PackedHandleView{5u, 0x01000000u}, uNull) == CompatStatus::MalformedHandle,
          "packed rejects zero gen");
    printf("CASE scene_and_packed_bridges OK\n");
}

void RunLegacyReflectionBridgeTests() noexcept {
    // Valid non-zero index round-trip preserving typeTag via outTypeTag.
    const UnifiedEntityHandle h = UnifiedEntityHandle::Pack(7u, 3u, 19u);
    LegacyReflectionHandle r{};
    uint8_t outTag = 0u;
    Check(ToLegacyReflection(h, r, &outTag) == CompatStatus::Ok, "legacy refl fwd ok");
    Check(r.IsValid() && r.index == 7u && r.generation == 3u && outTag == 19u, "legacy refl fields & tag");

    UnifiedEntityHandle hBack{};
    Check(FromLegacyReflection(r, hBack, outTag) == CompatStatus::Ok && hBack == h, "legacy refl roundtrip");

    // Null sentinel round-trip.
    Check(ToLegacyReflection(UnifiedEntityHandle::Null(), r, &outTag) == CompatStatus::Ok && r.index == 0u &&
                  r.generation == 0u && outTag == 0u,
          "legacy refl null fwd");
    Check(FromLegacyReflection(LegacyReflectionHandle{0u, 0u}, hBack) == CompatStatus::Ok && hBack.IsNull(),
          "legacy refl null back");

    // Negative cases: slot 0 incompatible, half-zero sentinels, generation overflow, invalid tag.
    const UnifiedEntityHandle slot0 = UnifiedEntityHandle::Pack(0u, 1u, 1u);
    Check(ToLegacyReflection(slot0, r, &outTag) == CompatStatus::ZeroIndexIncompatible,
          "legacy refl rejects slot0 without silent loss");
    Check(FromLegacyReflection(LegacyReflectionHandle{0u, 3u}, hBack) == CompatStatus::LegacyHalfZeroSentinel,
          "legacy refl rejects {0,3} half-zero sentinel");
    Check(FromLegacyReflection(LegacyReflectionHandle{7u, 0u}, hBack) == CompatStatus::LegacyHalfZeroSentinel,
          "legacy refl rejects {7,0} half-zero sentinel");
    Check(FromLegacyReflection(LegacyReflectionHandle{7u, 0x01000000u}, hBack) == CompatStatus::GenerationOverflow,
          "legacy refl rejects 25-bit generation overflow");
    Check(FromLegacyReflection(LegacyReflectionHandle{7u, 0xFFFFFFFFu}, hBack) == CompatStatus::GenerationOverflow,
          "legacy refl rejects max uint32 generation overflow");
    Check(FromLegacyReflection(LegacyReflectionHandle{7u, 3u}, hBack, 0u) == CompatStatus::InvalidTypeTag,
          "legacy refl rejects tag=0");
    printf("CASE legacy_reflection_bridge OK\n");
}

void RunEntityRefAndCallableTests() noexcept {
    const WorldKey w1 = PackWorld(1u, 1u);
    const WorldKey w2 = PackWorld(1u, 2u);
    Check(w1 != 0u && w2 != 0u && w1 != w2, "distinct world keys");

    const UnifiedEntityRef refSlot0{w1, UnifiedEntityHandle::Pack(0u, 1u, 5u)};
    const UnifiedEntityRef refOtherWorld{w2, UnifiedEntityHandle::Pack(0u, 1u, 5u)};
    Check(refSlot0.IsValid() && refOtherWorld.IsValid() && refSlot0 != refOtherWorld, "cross-world distinction");

    // Packed ref lossless round-trip for slot 0.
    PackedRefView pv{};
    UnifiedEntityRef backRef{};
    Check(ToPackedRefView(refSlot0, pv) == CompatStatus::Ok, "packed ref slot0 fwd");
    Check(FromPackedRefView(pv, backRef) == CompatStatus::Ok && backRef == refSlot0, "packed ref slot0 back");

    // Scene ref lossless round-trip for slot 0.
    LegacySceneRef sv{};
    Check(ToLegacySceneRef(refSlot0, sv) == CompatStatus::Ok, "scene ref slot0 fwd");
    Check(FromLegacySceneRef(sv, backRef) == CompatStatus::Ok && backRef == refSlot0, "scene ref slot0 back");

    // Partial/malformed EntityRef rejections.
    const UnifiedEntityRef partialWorldOnly{w1, UnifiedEntityHandle::Null()};
    const UnifiedEntityRef partialLocalOnly{0u, UnifiedEntityHandle::Pack(7u, 3u, 1u)};
    const UnifiedEntityRef badLocal{w1, UnifiedEntityHandle::FromRaw(UINT64_C(0x0000000000000007))};
    Check(partialWorldOnly.IsMalformed() && partialLocalOnly.IsMalformed() && badLocal.IsMalformed(),
          "partial/bad refs malformed");
    Check(ToPackedRefView(partialWorldOnly, pv) == CompatStatus::PartialEntityRef, "reject world-only ref");
    Check(ToPackedRefView(partialLocalOnly, pv) == CompatStatus::PartialEntityRef, "reject local-only ref");
    Check(ToPackedRefView(badLocal, pv) == CompatStatus::MalformedHandle, "reject bad-local ref");

    LegacyReflectionRef rv{};
    Check(ToLegacyReflectionRef(refSlot0, rv) == CompatStatus::ZeroIndexIncompatible,
          "legacy refl ref rejects slot0");
    const UnifiedEntityRef refSlot7{w1, UnifiedEntityHandle::Pack(7u, 3u, 9u)};
    uint8_t tagOut = 0u;
    Check(ToLegacyReflectionRef(refSlot7, rv, &tagOut) == CompatStatus::Ok && rv.IsValid() && tagOut == 9u,
          "legacy refl ref slot7 ok");
    Check(FromLegacyReflectionRef(rv, backRef, tagOut) == CompatStatus::Ok && backRef == refSlot7,
          "legacy refl ref slot7 roundtrip");
    printf("CASE entity_ref_and_callable OK\n");
}

void RunVariantLayoutAndZeroLeakTests() noexcept {
    HeapAllocator heap;
    const AllocatorContext ctx = heap.Context();
    const WorldKey world = PackWorld(3u, 42u);
    const UnifiedEntityHandle slot0 = UnifiedEntityHandle::Pack(0u, 1u, 11u);
    const UnifiedCallableRef callable{UnifiedEntityRef{world, slot0}, 99u, 4u};

    {
        CompatVariant v;
        Check(v.Type() == CompatVariantType::Nil && v.Validate(), "default nil");

        // String -> EntityHandle (slot 0) -> CallableRef -> String -> Copy/Move -> Reset.
        Check(v.TrySetString(ctx, StringView("nova-entity-handle-cow-payload")), "set string");
        Check(heap.ActiveCount() > 0u && v.StringUseCount() == 1u, "string allocated");

        CompatVariant cowCopy(v);
        Check(v.StringUseCount() == 2u && cowCopy.StringUseCount() == 2u, "cow retain count == 2");

        // Overwrite cowCopy with slot0 handle: original string remains alive with count 1.
        cowCopy.SetEntityHandle(slot0);
        Check(v.StringUseCount() == 1u, "overwrite releases cow ref");
        UnifiedEntityHandle readH{};
        Check(cowCopy.TryGetEntityHandle(readH) && readH == slot0 && cowCopy.Validate(), "variant holds slot0");

        // Overwrite with 24-byte CallableRef containing slot0 EntityRef.
        cowCopy.SetCallable(callable);
        UnifiedCallableRef readC{};
        Check(cowCopy.TryGetCallable(readC) && readC == callable && cowCopy.Validate(), "variant holds 24B callable");

        // Copy and move CallableRef variant, then swap with String variant.
        CompatVariant movedC(std::move(cowCopy));
        Check(cowCopy.Type() == CompatVariantType::Nil, "moved-from is nil");
        Check(movedC.TryGetCallable(readC) && readC == callable, "moved-to preserves callable");

        // Self-assignment safety.
        CompatVariant* selfAlias = &v;
        v = *selfAlias;
        Check(v.StringUseCount() == 1u && v.AsStringView() == StringView("nova-entity-handle-cow-payload"),
              "self copy assignment safe");

        // Stress loop mixing COW Strings, UnifiedEntityHandle, UnifiedEntityRef, UnifiedCallableRef.
        for (uint32_t i = 0; i < 128u; ++i) {
            CompatVariant scratch;
            Check(scratch.TrySetString(ctx, StringView("transient-string-slot")), "loop alloc string");
            CompatVariant alias(scratch);
            scratch.SetEntityRef(UnifiedEntityRef{world, UnifiedEntityHandle::Pack(i, (i % 100u) + 1u, 2u)});
            alias = std::move(scratch);
            UnifiedEntityRef checkRef{};
            Check(alias.TryGetEntityRef(checkRef) && checkRef.local.Index() == i && alias.Validate(),
                  "loop entity ref valid");
        }

        // Malformed handle stored in Variant fails Validate().
        CompatVariant malformedV;
        malformedV.SetEntityHandle(UnifiedEntityHandle::FromRaw(UINT64_C(0x0000000000000009)));
        Check(!malformedV.Validate(), "variant detects malformed handle");
    }

    Check(heap.ActiveCount() == 0u, "zero live allocations");
    Check(heap.ActiveBytes() == 0u, "zero live bytes");
    Check(heap.TotalAllocationCount() == heap.TotalDeallocationCount(), "alloc == dealloc count");
    Check(heap.TotalAllocationCount() > 0u, "allocations actually exercised");
    Check(heap.InvalidDeallocationCount() == 0u, "zero invalid deallocations");
    Check(heap.CrossContextDeallocationCount() == 0u, "zero cross-context deallocations");
    Check(heap.FailureCount() == 0u, "zero allocator failures");
    printf("CASE variant_24b_zero_leak OK allocs=%llu\n", static_cast<unsigned long long>(heap.TotalAllocationCount()));
}

} // namespace

} // namespace nova::compat::test

int main() {
    nova::compat::test::RunLayoutAndSentinelTests();
    nova::compat::test::RunSceneAndPackedBridgeTests();
    nova::compat::test::RunLegacyReflectionBridgeTests();
    nova::compat::test::RunEntityRefAndCallableTests();
    nova::compat::test::RunVariantLayoutAndZeroLeakTests();
    printf("SUMMARY checks=%d failures=%d foundation=%s\n", nova::compat::test::g_checks,
           nova::compat::test::g_failures, nova::FoundationVersionTag());
    return nova::compat::test::g_failures == 0 ? 0 : 1;
}
