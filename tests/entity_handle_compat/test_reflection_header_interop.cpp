// Real-header interoperability probe against the current
// engine/reflection/value/value_types.hpp and engine/reflection/value/variant.hpp.
// Zero-STL C++20 (ADR-0012).

#include <value/value_types.hpp>
#include <value/variant.hpp>

#include "unified_entity_handle.hpp"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <type_traits>

static_assert(sizeof(nova::ReflectionEntityHandle) == sizeof(nova::compat::UnifiedEntityHandle));
static_assert(sizeof(nova::ReflectionEntityRef) == sizeof(nova::compat::UnifiedEntityRef));
static_assert(alignof(nova::ReflectionEntityRef) == alignof(nova::compat::UnifiedEntityRef));
static_assert(sizeof(nova::CallableRef) == sizeof(nova::compat::UnifiedCallableRef));
static_assert(alignof(nova::CallableRef) == alignof(nova::compat::UnifiedCallableRef));
static_assert(sizeof(nova::Variant) == 32u && alignof(nova::Variant) == 8u);
static_assert(std::is_trivially_copyable_v<nova::ReflectionEntityHandle>);
static_assert(std::is_trivially_copyable_v<nova::ReflectionEntityRef>);
static_assert(std::is_trivially_copyable_v<nova::CallableRef>);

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
        Check(vHandle.TryGetEntityHandle(extracted) && extracted == liveRefl, "live Variant ReflectionEntityHandle extract");

        const nova::ReflectionEntityRef liveRef{PackWorld(1u, 1u), restoredLive};
        const nova::CallableRef liveCallable{liveRef, 42u, 9u};
        const nova::Variant vCallable = nova::Variant::FromCallable(liveCallable);
        Check(vCallable.Validate().IsOk(), "live Variant CallableRef valid");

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

    // 3. Demonstrate why legacy reflection IsValid() rejects slot 0 (proving RFC-0005 §2.2 anti-example A)
    //    and why PackedHandleView preserves slot 0 losslessly while semantic bridge refuses silent drop.
    const nova::ReflectionEntityHandle liveSlot0{0u, 1u};
    Check(!liveSlot0.IsValid(), "live reflection rejects index==0 (reserved transport sentinel)");
    const UnifiedEntityHandle unifiedSlot0 = UnifiedEntityHandle::Pack(0u, 1u, 4u);
    Check(ToLegacyReflection(unifiedSlot0, backLegacy, &outTag) == CompatStatus::ZeroIndexIncompatible,
          "semantic bridge refuses dropping slot 0");
    PackedHandleView packed{};
    UnifiedEntityHandle slot0Back{};
    Check(ToPackedView(unifiedSlot0, packed) == CompatStatus::Ok &&
                  FromPackedView(packed, slot0Back) == CompatStatus::Ok && slot0Back == unifiedSlot0,
          "packed view preserves slot 0 losslessly");

    // 4. Prove half-zero legacy sentinel {0, 3} is invalid in live reflection and rejected by bridge.
    const nova::ReflectionEntityHandle liveHalfZero{0u, 3u};
    Check(!liveHalfZero.IsValid(), "live reflection {0,3} invalid");
    Check(FromLegacyReflection(LegacyReflectionHandle{liveHalfZero.index, liveHalfZero.generation}, unified) ==
                  CompatStatus::LegacyHalfZeroSentinel,
          "bridge rejects live {0,3} sentinel");

    printf("REFLECTION_INTEROP checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
