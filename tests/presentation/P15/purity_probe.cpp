#include "geometry.hpp"
#include "../../../engine/runtime_2d/presentation/sprites/sprite_geometry.hpp"

#include <limits>
#include <stdio.h>
#include <type_traits>

namespace {

constexpr bool VerifyP15PurityCompileTimeGuards() noexcept {
    namespace geom = nova::render::geometry;
    namespace spr = nova::presentation::sprites;

    // P15 geometry arithmetic & premultiplied edge color compile-time proofs.
    uint64_t u64Out = 0u;
    uint32_t u32Out = 0u;
    if (geom::CheckAddU64(UINT64_MAX, 1u, u64Out) || geom::CheckMulU64(UINT64_MAX, 2u, u64Out) ||
        geom::CheckAddU32(UINT32_MAX, 1u, u32Out)) {
        return false;
    }
    if (!geom::CheckAddU64(100u, 200u, u64Out) || u64Out != 300u ||
        !geom::CheckMulU64(16u, 20u, u64Out) || u64Out != 320u) {
        return false;
    }
    const geom::PremulColorF edge = geom::EvaluatePremultipliedEdgeColor(geom::PremulColorF{0.4f, 0.2f, 0.1f, 0.5f},
                                                                         0.5f, 0.5f);
    if (edge.r != 0.1f || edge.a != 0.125f) {
        return false;
    }

    // Round 8 sprite_geometry.hpp compile-time invariant suite & extra edge proofs.
    if (!spr::sprite_geometry_invariants::VerifyGeometryHardeningInvariants()) {
        return false;
    }
    // 9-slice proportional compression with PPU = 2.0: src=40, borders=(10, 10) -> natural=(5, 5) > target=6 -> (3, 3).
    const spr::NineSliceAxisLayout ppuCompressed = spr::ComputeSafeNineSliceAxisLayout(40.0f, 10.0f, 10.0f, 2.0f, 6.0f);
    if (!ppuCompressed.valid || !ppuCompressed.bordersCompressed || ppuCompressed.dstBounds[1] != 3.0f ||
        ppuCompressed.dstBounds[2] != 3.0f || ppuCompressed.dstBounds[3] != 6.0f) {
        return false;
    }
    // Degenerate / negative-determinant transform check: reflection is non-degenerate, zero-row is degenerate.
    const nova::Transform2D mirror = nova::Transform2D::Scaling(nova::Vec2(-1.0f, 1.0f));
    const nova::Transform2D zeroRow(0.0f, 0.0f, 5.0f, 1.0f, 2.0f, 3.0f);
    if (spr::IsDegenerateTransform2D(mirror) || !spr::IsDegenerateTransform2D(zeroRow)) {
        return false;
    }
    // Quad count & polygon index overflow guards.
    spr::SpriteQuadGeometryCounts qCounts{};
    if (spr::TryComputeQuadMeshCounts(UINT32_MAX, 2u, spr::SpriteGeometryBudget{}, qCounts)) {
        return false;
    }
    uint32_t polyIdx = 0u;
    if (spr::TryComputePolygonTriangleIndexCount(static_cast<size_t>(0x55555558u), polyIdx)) {
        return false;
    }
    return true;
}

static_assert(VerifyP15PurityCompileTimeGuards(), "P15 compile-time geometry/sprite purity invariants failed");

} // namespace

int main() {
    static_assert(sizeof(nova::render::Vertex2D) == 20u);
    static_assert(nova::render::geometry::kVertexStrideBytes == 20u);
    static_assert(nova::render::geometry::kDefaultMaxBatchVertices == 65535u);
    static_assert(nova::render::geometry::kDefaultMaxBatchIndices == 196605u);
    static_assert(nova::render::geometry::kNineSliceVertexCount == 16u);
    static_assert(nova::render::geometry::kNineSliceIndexCount == 54u);
    static_assert(std::is_trivially_copyable_v<nova::render::geometry::NineSliceDesc>);
    static_assert(std::is_trivially_copyable_v<nova::presentation::sprites::NineSliceAxisLayout>);
    static_assert(std::is_trivially_copyable_v<nova::presentation::sprites::SpriteQuadGeometryCounts>);
    static_assert(std::is_trivially_copyable_v<nova::presentation::sprites::SpriteMeshChunk>);

    nova::HeapAllocator heap;
    {
        nova::render::geometry::MemoryGeometrySink sink;
        const nova::Result<void> initRes = sink.Initialize(heap.Context());
        if (initRes.IsErr()) {
            return 1;
        }

        // Runtime verification of ValidateResolvedSpriteSourceGeometry (valid + invalid rejection).
        nova::presentation::sprites::ResolvedSpriteSource src{};
        src.sourceWidth = 64u;
        src.sourceHeight = 64u;
        src.cropX = 0u;
        src.cropY = 0u;
        src.cropW = 64u;
        src.cropH = 64u;
        src.pixelsPerUnit = 1.0f;
        src.uvMin = nova::Vec2(0.0f, 0.0f);
        src.uvMax = nova::Vec2(1.0f, 1.0f);
        if (nova::presentation::sprites::ValidateResolvedSpriteSourceGeometry(src).IsErr()) {
            return 2;
        }
        src.borderLeft = 40u;
        src.borderRight = 30u; // 70 > 64 -> must reject!
        if (nova::presentation::sprites::ValidateResolvedSpriteSourceGeometry(src).IsOk()) {
            return 3;
        }
    }
    if (heap.ActiveCount() != 0u) {
        return 4;
    }
    printf("P15 purity_probe OK\n");
    return 0;
}
