#pragma once

#include <cstddef>
#include <cstdint>

#include "sprite_binding_cache.hpp"

namespace nova::presentation::sprites {

struct SpriteGeometryBudget {
    uint32_t maxVerticesPerDraw = render::kDefaultMaxMeshVerticesPerBatch;
    uint32_t maxIndicesPerDraw = render::kDefaultMaxMeshIndicesPerBatch;
    uint32_t maxTiledCells = kDefaultMaxTiledCells;
    uint32_t remainingFrameVertices = 1024u * 1024u;
    uint32_t remainingFrameIndices = 2u * 1024u * 1024u;
};

struct MappedSourceVertex {
    Vec2 localPos{};
    Vec2 uv{};
};

struct SpriteMeshChunk {
    uint32_t firstVertex = 0u;
    uint32_t vertexCount = 0u;
    uint32_t firstIndex = 0u;
    uint32_t indexCount = 0u;
};

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324) // Padding due to alignas(16) render::Instance2D member
#endif
struct SpriteGeometryOutput {
    SpriteGeometryPath path = SpriteGeometryPath::None;
    bool skippedEmpty = false;
    bool disableFineCull = false;
    Rect2 worldBounds{};
    render::Instance2D instance{};
    Array<render::Vertex2D> vertices;
    Array<uint32_t> indices; // Relative to each chunk's firstVertex when chunked.
    Array<SpriteMeshChunk> chunks;
    uint32_t tileCellCount = 0u;

    void Clear() noexcept {
        path = SpriteGeometryPath::None;
        skippedEmpty = false;
        disableFineCull = false;
        worldBounds = Rect2{};
        instance = render::Instance2D{};
        vertices.Clear();
        indices.Clear();
        chunks.Clear();
        tileCellCount = 0u;
    }
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

// Maps one source-space point q in [0, W] x [0, H] to local coordinates and physical UV (sprite.md §4):
//   local(q) = ((q.x / W - pivot.x) * D.x * flipSignX, (q.y / H - pivot.y) * D.y * flipSignY)
//   (s, t) = ((q.x - cropX) / cropW, (q.y - cropY) / cropH)
//   rotated90CW -> (1 - t, s), else (s, t)
[[nodiscard]] MappedSourceVertex EvaluateSourcePoint(const ResolvedSpriteSource& src, Vec2 targetSize, Vec2 pivot,
                                                     bool flipX, bool flipY, Vec2 sourcePoint) noexcept;

// Computes the world-space AABB from final world-space vertices (+ maxOutlineExpansion).
[[nodiscard]] Result<void> ComputeSpriteWorldBounds(const ResolvedSpriteSource& src, const Transform2D& worldTransform,
                                                    const SpriteStyle& style, Rect2& outBounds) noexcept;

// Extracts exact geometry (48B Instance2D or 20B Vertex2D + indices) for Simple, TightMesh, Sliced9, or Tiled.
// Checks all budgets & finite invariants atomically before writing output.
[[nodiscard]] Result<void> ExtractSpriteGeometry(const ResolvedSpriteSource& src, const Transform2D& worldTransform,
                                                 const SpriteStyle& style, const SpriteGeometryBudget& budget,
                                                 AllocatorContext allocator, SpriteGeometryOutput& out) noexcept;

// Deterministic ear-clipping triangulation of a simple polygon (sprite.md §4.2).
// Cleans duplicate/collinear vertices, rejects self-intersection/zero-area, and produces (N-2)*3 triangle indices.
[[nodiscard]] Result<void> TriangulateSimplePolygonEarClip(Span<const Vec2> polygon, AllocatorContext allocator,
                                                           Array<Vec2>& outCleanVertices,
                                                           Array<uint32_t>& outIndices,
                                                           double* outTotalArea = nullptr) noexcept;

// Point-in-triangulated-mesh test (for tight contour verification such as L-shape point (6,6) outside).
[[nodiscard]] bool IsPointInsideMesh(Span<const Vec2> vertices, Span<const uint32_t> indices, Vec2 point) noexcept;

} // namespace nova::presentation::sprites
