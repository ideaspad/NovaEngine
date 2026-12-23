#include "presentation/material_override/live_material_override.hpp"
#include "sprite_geometry.hpp"

#include <math.h>
#include <stdio.h>

namespace {
using namespace nova;
using namespace nova::runtime2d::internal;
using namespace nova::presentation::sprites;

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d %s\n", __LINE__, #x); return false; } } while (false)

bool CheckLiveTint(HeapAllocator& heap) noexcept {
    const auto alloc = heap.Context();
    scene::ComponentRegistry registry(alloc);
    scene::PresentationScene scene(PackWorld(2u, 41u), 4u, registry, alloc);
    CHECK(scene.Initialize().IsOk());
    const auto root = scene.SpawnEntity({1u, 1u}, Transform2D::Identity());
    const auto other = scene.SpawnEntity({1u, 2u}, Transform2D::Identity());
    CHECK(root.IsOk() && other.IsOk());
    const EntityRef target = root.Value();
    constexpr size_t count = kMaxLiveSpriteTints + 1u;
    BoundSpritePose poses[count]{};
    SpriteDrawRequest draws[count]{};
    for (size_t i = 0u; i < count; ++i) {
        poses[i] = {i ? other.Value() : target, Transform2D::Identity(), i ? i + 6u : 7u};
        CHECK(ResolveSpritePose(scene, poses[i], draws[i]));
    }
    const auto apply = [&](EntityRef ref, const SpriteTintWrite& input) noexcept {
        return ApplySpriteTint(scene, ref, {poses, count}, {draws, count}, input);
    };
    SpriteTintWrite write{0u, 7u, 1001u, 1u, {1.0f, 0.5f, 0.25f, 1.0f}, false};
    const auto allocations = heap.TotalAllocationCount();
    CHECK(apply(target, write) == ErrorCode::Ok);
    CHECK(draws[0].style.colorRgba == UINT32_C(0xff4080ff));
    CHECK(draws[1].style.colorRgba == UINT32_C(0xffffffff));
    write.rgba[3] = NAN;
    CHECK(apply(target, write) == ErrorCode::InvalidArgument);
    write.rgba[3] = 2.0f;
    CHECK(apply(target, write) == ErrorCode::InvalidArgument);
    write.rgba[3] = 0.5f;
    write.type = 0u;
    CHECK(apply(target, write) == ErrorCode::UnsupportedPlatform);
    write.type = 1u;
    write.parameter = 111u;
    CHECK(apply(target, write) == ErrorCode::UnsupportedPlatform);
    write.parameter = 1001u;
    write.slotKey = 8u;
    CHECK(apply(target, write) == ErrorCode::InvalidArgument);
    write.slotKey = UINT64_C(0x100000007);
    CHECK(apply(target, write) == ErrorCode::InvalidArgument);
    write.slotKey = 0u;
    write.slotId = 8u;
    CHECK(apply(target, write) == ErrorCode::NotFound);
    write.slotId = 7u;
    CHECK(apply({}, write) == ErrorCode::InvalidHandle);
    CHECK(draws[0].style.colorRgba == UINT32_C(0xff4080ff));
    CHECK(ResolveSpritePose(scene, poses[0], draws[0]));
    CHECK(draws[0].style.colorRgba == UINT32_C(0xff4080ff));
    CHECK(apply(target, write) == ErrorCode::Ok);
    CHECK(draws[0].style.colorRgba == UINT32_C(0x804080ff));
    CHECK(heap.TotalAllocationCount() == allocations);

    scene::VisualScalarWrite alpha{target, scene::VisualScalar::Opacity, 0.5f};
    CHECK(scene.ApplyVisualScalars({&alpha, 1u}) == ErrorCode::Ok);
    CHECK(ResolveSpritePose(scene, poses[0], draws[0]));
    CHECK(ResolveSpritePose(scene, poses[0], draws[0]));
    CHECK(draws[0].style.colorRgba == UINT32_C(0x404080ff));
    ResolvedSpriteSource src{};
    src.tag = SpriteImageTag::Texture;
    src.guid = 1u;
    src.cropW = src.sourceWidth = 4u;
    src.cropH = src.sourceHeight = 4u;
    SpriteGeometryOutput geometry{};
    CHECK(ExtractSpriteGeometry(src, draws[0].worldTransform, draws[0].style, {}, alloc, geometry).IsOk());
    CHECK(geometry.path == SpriteGeometryPath::InstancedQuad48B);
    CHECK(geometry.instance.colorRGBA == UINT32_C(0x404080ff));
    auto sheared = draws[0].worldTransform;
    sheared.m01 = 0.25f;
    CHECK(ExtractSpriteGeometry(src, sheared, draws[0].style, {}, alloc, geometry).IsOk());
    CHECK(geometry.path == SpriteGeometryPath::IndexedMesh20B && geometry.vertices.Size() == 4u);
    for (size_t i = 0u; i < geometry.vertices.Size(); ++i) {
        CHECK(geometry.vertices[i].colorRGBA == UINT32_C(0x404080ff));
    }

    for (size_t i = 1u; i < count; ++i) {
        write.slotId = static_cast<uint32_t>(poses[i].componentKey);
        CHECK(apply(other.Value(), write) == (i == count - 1u ? ErrorCode::OutOfCapacity : ErrorCode::Ok));
    }
    CHECK(!poses[count - 1u].tint.active);
    write.slotId = 7u;
    CHECK(apply(target, write) == ErrorCode::Ok);
    write.clear = true;
    CHECK(apply(target, write) == ErrorCode::Ok);
    CHECK(draws[0].style.colorRgba == UINT32_C(0x80ffffff));
    CHECK(apply(target, write) == ErrorCode::NotFound);
    write.clear = false;
    write.slotId = static_cast<uint32_t>(poses[count - 1u].componentKey);
    CHECK(apply(other.Value(), write) == ErrorCode::Ok);
    return true;
}
} // namespace

int main() {
    nova::HeapAllocator heap;
    if (!CheckLiveTint(heap)) return 1;
    if (heap.ActiveBytes() || heap.ActiveCount() || heap.InvalidDeallocationCount()) return 2;
    puts("PASS sprite tint: RGBA8 geometry, rejection/retry, alpha, capacity, isolation, no leaks");
    return 0;
}
