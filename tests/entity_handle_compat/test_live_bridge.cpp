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
    printf("LIVE_BRIDGE checks=%d failures=%d\n", checks, failures);
    return failures ? 1 : 0;
}
