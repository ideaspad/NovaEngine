#pragma once

#include "sprite_geometry.hpp"

namespace nova::presentation::sprites {

// Private to the two P14 translation units. All arrays use the extractor's
// accounting domain. Logical lengths are reset for every sprite, even after
// errors or a geometry path change.
struct SpriteGeometryScratch {
    struct AxisSpanPair {
        float srcMin = 0.0f;
        float srcMax = 0.0f;
        float dstMin = 0.0f;
        float dstMax = 0.0f;
    };

    explicit SpriteGeometryScratch(AllocatorContext alloc) noexcept
        : rawVertices(alloc), rawIndices(alloc), horizontal(alloc), vertical(alloc),
          remap(alloc), remapEpoch(alloc) {}

    Array<render::Vertex2D> rawVertices;
    Array<uint32_t> rawIndices;
    Array<AxisSpanPair> horizontal;
    Array<AxisSpanPair> vertical;
    Array<uint32_t> remap;
    Array<uint32_t> remapEpoch;
};

[[nodiscard]] Result<void> ExtractSpriteGeometryStaged(
    const ResolvedSpriteSource& src, const Transform2D& worldTransform, const SpriteStyle& style,
    const SpriteGeometryBudget& budget, AllocatorContext allocator, SpriteGeometryOutput& out,
    SpriteGeometryScratch& scratch, bool reuseOutput) noexcept;

} // namespace nova::presentation::sprites
