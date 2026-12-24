#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

#include "sprite_binding_cache.hpp"

namespace nova::presentation::sprites {

struct SpriteGeometryBudget {
    uint32_t maxVerticesPerDraw = render::kDefaultMaxMeshVerticesPerBatch;
    uint32_t maxIndicesPerDraw = render::kDefaultMaxMeshIndicesPerBatch;
    uint32_t maxTiledCells = kDefaultMaxTiledCells;
    uint32_t remainingFrameVertices = 1024u * 1024u;
    uint32_t remainingFrameIndices = 2u * 1024u * 1024u;
};
static_assert(std::is_trivially_copyable_v<SpriteGeometryBudget>);
static_assert(std::is_standard_layout_v<SpriteGeometryBudget>);

struct MappedSourceVertex {
    Vec2 localPos{};
    Vec2 uv{};
};
static_assert(std::is_trivially_copyable_v<MappedSourceVertex>);
static_assert(std::is_standard_layout_v<MappedSourceVertex>);
static_assert(sizeof(MappedSourceVertex) == 4u * sizeof(float));

struct SpriteMeshChunk {
    uint32_t firstVertex = 0u;
    uint32_t vertexCount = 0u;
    uint32_t firstIndex = 0u;
    uint32_t indexCount = 0u;
};
static_assert(std::is_trivially_copyable_v<SpriteMeshChunk>);
static_assert(std::is_standard_layout_v<SpriteMeshChunk>);
static_assert(sizeof(SpriteMeshChunk) == 4u * sizeof(uint32_t));

struct SpriteQuadGeometryCounts {
    uint32_t cellCount = 0u;
    uint32_t vertexCount = 0u;
    uint32_t indexCount = 0u;
};
static_assert(std::is_trivially_copyable_v<SpriteQuadGeometryCounts>);
static_assert(std::is_standard_layout_v<SpriteQuadGeometryCounts>);

struct NineSliceAxisLayout {
    float srcBounds[4]{};
    float dstBounds[4]{};
    bool bordersCompressed = false;
    bool valid = false;
};
static_assert(std::is_trivially_copyable_v<NineSliceAxisLayout>);
static_assert(std::is_standard_layout_v<NineSliceAxisLayout>);

// ---- Checked arithmetic & geometric invariant guards (zero-STL, constexpr) --

[[nodiscard]] constexpr bool IsFiniteDoubleGeom(double value) noexcept {
    return value >= -std::numeric_limits<double>::max() && value <= std::numeric_limits<double>::max();
}

[[nodiscard]] constexpr double AbsDoubleGeom(double value) noexcept {
    return value < 0.0 ? -value : (value == 0.0 ? 0.0 : value);
}

[[nodiscard]] constexpr bool CheckedAddGeomU32(uint32_t a, uint32_t b, uint32_t& out) noexcept {
    if (b > UINT32_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] constexpr bool CheckedMulGeomU32(uint32_t a, uint32_t b, uint32_t& out) noexcept {
    if (a != 0u && b > UINT32_MAX / a) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] constexpr bool CheckedAddGeomU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b > UINT64_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] constexpr bool CheckedMulGeomU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (a != 0u && b > UINT64_MAX / a) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] constexpr bool IsValidSpriteGeometryBudget(const SpriteGeometryBudget& budget) noexcept {
    return budget.maxVerticesPerDraw >= 3u && budget.maxIndicesPerDraw >= 3u;
}

// Overflow-safe vertex/index count preflight for quad/9-slice/tiled meshes.
// Rejects 32-bit/64-bit multiplication overflow and enforces cell and frame budgets.
[[nodiscard]] constexpr bool TryComputeQuadMeshCounts(uint32_t cellCountX, uint32_t cellCountY,
                                                      const SpriteGeometryBudget& budget,
                                                      SpriteQuadGeometryCounts& out) noexcept {
    out = SpriteQuadGeometryCounts{};
    uint64_t cells64 = 0u;
    uint64_t verts64 = 0u;
    uint64_t indices64 = 0u;
    if (!CheckedMulGeomU64(static_cast<uint64_t>(cellCountX), static_cast<uint64_t>(cellCountY), cells64) ||
        !CheckedMulGeomU64(cells64, 4u, verts64) || !CheckedMulGeomU64(cells64, 6u, indices64)) {
        return false;
    }
    if (cells64 > UINT32_MAX || verts64 > UINT32_MAX || indices64 > UINT32_MAX) {
        return false;
    }
    if (cells64 > static_cast<uint64_t>(budget.maxTiledCells) ||
        verts64 > static_cast<uint64_t>(budget.remainingFrameVertices) ||
        indices64 > static_cast<uint64_t>(budget.remainingFrameIndices)) {
        return false;
    }
    out.cellCount = static_cast<uint32_t>(cells64);
    out.vertexCount = static_cast<uint32_t>(verts64);
    out.indexCount = static_cast<uint32_t>(indices64);
    return true;
}

// Overflow-safe (N - 2) * 3 index count for simple polygon triangulation on 32-bit and 64-bit targets.
[[nodiscard]] constexpr bool TryComputePolygonTriangleIndexCount(size_t vertexCount,
                                                                 uint32_t& outIndexCount) noexcept {
    outIndexCount = 0u;
    if (vertexCount < 3u || vertexCount > static_cast<size_t>(UINT32_MAX)) {
        return false;
    }
    const uint64_t triCount = static_cast<uint64_t>(vertexCount - 2u);
    uint64_t idx64 = 0u;
    if (!CheckedMulGeomU64(triCount, 3u, idx64) || idx64 > static_cast<uint64_t>(UINT32_MAX) ||
        idx64 > static_cast<uint64_t>(SIZE_MAX)) {
        return false;
    }
    outIndexCount = static_cast<uint32_t>(idx64);
    return true;
}

// Overflow-safe validation of one emitted mesh chunk against output vertex/index buffers.
[[nodiscard]] constexpr bool IsValidSpriteMeshChunk(const SpriteMeshChunk& chunk, size_t totalVertices,
                                                    size_t totalIndices) noexcept {
    if (chunk.vertexCount < 3u || chunk.indexCount < 3u || (chunk.indexCount % 3u) != 0u) {
        return false;
    }
    if (static_cast<size_t>(chunk.firstVertex) > totalVertices ||
        static_cast<size_t>(chunk.vertexCount) > totalVertices - static_cast<size_t>(chunk.firstVertex)) {
        return false;
    }
    if (static_cast<size_t>(chunk.firstIndex) > totalIndices ||
        static_cast<size_t>(chunk.indexCount) > totalIndices - static_cast<size_t>(chunk.firstIndex)) {
        return false;
    }
    return true;
}

// Extent, transform, crop, atlas, UV, and 9-slice border guards.
[[nodiscard]] constexpr bool IsFiniteTransform2D(const Transform2D& t) noexcept {
    return IsFiniteFloat(t.m00) && IsFiniteFloat(t.m01) && IsFiniteFloat(t.m02) && IsFiniteFloat(t.m10) &&
           IsFiniteFloat(t.m11) && IsFiniteFloat(t.m12);
}

[[nodiscard]] constexpr bool IsDegenerateTransform2D(const Transform2D& t, double detEps = 1e-12) noexcept {
    if (!IsFiniteTransform2D(t) || !IsFiniteDoubleGeom(detEps) || detEps < 0.0) {
        return true;
    }
    const double det =
        static_cast<double>(t.m00) * static_cast<double>(t.m11) - static_cast<double>(t.m01) * static_cast<double>(t.m10);
    return !IsFiniteDoubleGeom(det) || !(AbsDoubleGeom(det) > detEps);
}

[[nodiscard]] constexpr bool IsValidPositiveExtent(Vec2 extent) noexcept {
    return extent.IsFinite() && extent.x > 0.0f && extent.y > 0.0f;
}

[[nodiscard]] constexpr bool IsValidNonNegativeExtent(Vec2 extent) noexcept {
    return extent.IsFinite() && extent.x >= 0.0f && extent.y >= 0.0f;
}

[[nodiscard]] constexpr bool IsValidNormalizedUvBounds(Vec2 uvMin, Vec2 uvMax) noexcept {
    return uvMin.IsFinite() && uvMax.IsFinite() && uvMin.x >= 0.0f && uvMax.x <= 1.0f && uvMin.x < uvMax.x &&
           uvMin.y >= 0.0f && uvMax.y <= 1.0f && uvMin.y < uvMax.y;
}

[[nodiscard]] constexpr bool IsValidSourceCropRect(uint32_t sourceWidth, uint32_t sourceHeight, uint32_t cropX,
                                                   uint32_t cropY, uint32_t cropW, uint32_t cropH) noexcept {
    if (sourceWidth == 0u || sourceHeight == 0u) {
        return false;
    }
    if (cropX > sourceWidth || cropW > sourceWidth - cropX) {
        return false;
    }
    if (cropY > sourceHeight || cropH > sourceHeight - cropY) {
        return false;
    }
    return true;
}

[[nodiscard]] constexpr bool IsValidAtlasPhysicalRect(uint16_t pageWidth, uint16_t pageHeight, uint16_t physX,
                                                      uint16_t physY, uint16_t physW, uint16_t physH) noexcept {
    if (pageWidth < kMinAtlasDimension || pageHeight < kMinAtlasDimension || pageWidth > kMaxAtlasDimension ||
        pageHeight > kMaxAtlasDimension) {
        return false;
    }
    if (physW == 0u || physH == 0u) {
        return false;
    }
    if (static_cast<uint32_t>(physX) > static_cast<uint32_t>(pageWidth) ||
        static_cast<uint32_t>(physW) > static_cast<uint32_t>(pageWidth) - static_cast<uint32_t>(physX)) {
        return false;
    }
    if (static_cast<uint32_t>(physY) > static_cast<uint32_t>(pageHeight) ||
        static_cast<uint32_t>(physH) > static_cast<uint32_t>(pageHeight) - static_cast<uint32_t>(physY)) {
        return false;
    }
    return true;
}

[[nodiscard]] constexpr bool IsValidNineSliceSourceBorders(uint32_t sourceWidth, uint32_t sourceHeight,
                                                           uint16_t borderLeft, uint16_t borderRight,
                                                           uint16_t borderTop, uint16_t borderBottom) noexcept {
    if (sourceWidth == 0u || sourceHeight == 0u) {
        return false;
    }
    const uint32_t sumX = static_cast<uint32_t>(borderLeft) + static_cast<uint32_t>(borderRight);
    const uint32_t sumY = static_cast<uint32_t>(borderTop) + static_cast<uint32_t>(borderBottom);
    return sumX <= sourceWidth && sumY <= sourceHeight;
}

// Computes safe monotonic 9-slice axis partition (sprite.md §4.3):
// - Rejects non-finite, zero/negative source/target/ppu, negative borders, or borderStart + borderEnd > srcTotal.
// - When natural border sum exceeds targetTotal, proportionally compresses borders in double precision and collapses
//   the center segment to zero width while guaranteeing 0 <= dstBounds[1] <= dstBounds[2] <= targetTotal.
[[nodiscard]] constexpr NineSliceAxisLayout ComputeSafeNineSliceAxisLayout(float srcTotal, float borderStart,
                                                                           float borderEnd, float ppu,
                                                                           float targetTotal) noexcept {
    NineSliceAxisLayout layout{};
    if (!IsFiniteFloat(srcTotal) || !IsFiniteFloat(borderStart) || !IsFiniteFloat(borderEnd) || !IsFiniteFloat(ppu) ||
        !IsFiniteFloat(targetTotal)) {
        return layout;
    }
    if (!(srcTotal > 0.0f) || !(ppu > 0.0f) || !(targetTotal > 0.0f) || borderStart < 0.0f || borderEnd < 0.0f) {
        return layout;
    }
    const double srcTotalD = static_cast<double>(srcTotal);
    const double bStartD = static_cast<double>(borderStart);
    const double bEndD = static_cast<double>(borderEnd);
    if (bStartD + bEndD > srcTotalD) {
        return layout;
    }

    const double srcMidEndD = srcTotalD - bEndD;
    const float srcMidEnd = srcMidEndD < bStartD ? borderStart : static_cast<float>(srcMidEndD);
    layout.srcBounds[0] = 0.0f;
    layout.srcBounds[1] = borderStart;
    layout.srcBounds[2] = srcMidEnd;
    layout.srcBounds[3] = srcTotal;

    const double ppuD = static_cast<double>(ppu);
    const double targetD = static_cast<double>(targetTotal);
    const double natStartD = bStartD / ppuD;
    const double natEndD = bEndD / ppuD;
    const double borderSumD = natStartD + natEndD;
    if (!IsFiniteDoubleGeom(natStartD) || !IsFiniteDoubleGeom(natEndD) || !IsFiniteDoubleGeom(borderSumD)) {
        return layout;
    }

    if (borderSumD <= targetD || !(borderSumD > 0.0)) {
        const double dstMidEndD = targetD - natEndD;
        const float d1 = static_cast<float>(natStartD);
        const float d2 = dstMidEndD < natStartD ? d1 : static_cast<float>(dstMidEndD);
        layout.dstBounds[0] = 0.0f;
        layout.dstBounds[1] = d1;
        layout.dstBounds[2] = d2;
        layout.dstBounds[3] = targetTotal;
        layout.bordersCompressed = false;
    } else {
        const double scale = targetD / borderSumD;
        double compressedStartD = natStartD * scale;
        if (compressedStartD < 0.0) {
            compressedStartD = 0.0;
        } else if (compressedStartD > targetD) {
            compressedStartD = targetD;
        }
        const float compressedStart = static_cast<float>(compressedStartD);
        layout.dstBounds[0] = 0.0f;
        layout.dstBounds[1] = compressedStart;
        layout.dstBounds[2] = compressedStart;
        layout.dstBounds[3] = targetTotal;
        layout.bordersCompressed = true;
    }

    for (uint32_t i = 0u; i < 4u; ++i) {
        if (!IsFiniteFloat(layout.srcBounds[i]) || !IsFiniteFloat(layout.dstBounds[i])) {
            return NineSliceAxisLayout{};
        }
    }
    if (layout.srcBounds[0] > layout.srcBounds[1] || layout.srcBounds[1] > layout.srcBounds[2] ||
        layout.srcBounds[2] > layout.srcBounds[3] || layout.dstBounds[0] > layout.dstBounds[1] ||
        layout.dstBounds[1] > layout.dstBounds[2] || layout.dstBounds[2] > layout.dstBounds[3]) {
        return NineSliceAxisLayout{};
    }
    layout.valid = true;
    return layout;
}

// Signed 2x triangle area computed in double precision BEFORE coordinate subtraction
// so large finite float coordinates never overflow intermediate float deltas.
[[nodiscard]] constexpr double ComputeTriangleDoubleArea64(Vec2 a, Vec2 b, Vec2 c) noexcept {
    const double abx = static_cast<double>(b.x) - static_cast<double>(a.x);
    const double aby = static_cast<double>(b.y) - static_cast<double>(a.y);
    const double acx = static_cast<double>(c.x) - static_cast<double>(a.x);
    const double acy = static_cast<double>(c.y) - static_cast<double>(a.y);
    return abx * acy - aby * acx;
}

// Returns true if a quad has any non-finite vertex or zero/degenerate area.
[[nodiscard]] constexpr bool IsDegenerateQuad(Vec2 p0, Vec2 p1, Vec2 p2, Vec2 p3, double areaEps = 1e-6) noexcept {
    if (!p0.IsFinite() || !p1.IsFinite() || !p2.IsFinite() || !p3.IsFinite() || !IsFiniteDoubleGeom(areaEps) ||
        areaEps < 0.0) {
        return true;
    }
    const double a0 = AbsDoubleGeom(ComputeTriangleDoubleArea64(p0, p1, p2));
    const double a1 = AbsDoubleGeom(ComputeTriangleDoubleArea64(p0, p2, p3));
    if (!IsFiniteDoubleGeom(a0) || !IsFiniteDoubleGeom(a1)) {
        return true;
    }
    const double totalDoubleArea = a0 + a1;
    return !IsFiniteDoubleGeom(totalDoubleArea) || !(totalDoubleArea > 2.0 * areaEps);
}

// Validates tight-mesh contour topology: finite vertices, in-bounds non-degenerate triangle indices,
// and strictly positive total mesh area (rejecting zero-area / collapsed contours).
[[nodiscard]] constexpr bool IsValidContourMeshTopology(Span<const Vec2> vertices, Span<const uint32_t> indices,
                                                        double areaEps = 1e-6) noexcept {
    if (vertices.Size() < 3u || vertices.Size() > static_cast<size_t>(UINT32_MAX) || indices.Size() < 3u ||
        (indices.Size() % 3u) != 0u || !IsFiniteDoubleGeom(areaEps) || areaEps < 0.0) {
        return false;
    }
    for (size_t i = 0u; i < vertices.Size(); ++i) {
        if (!vertices[i].IsFinite()) {
            return false;
        }
    }
    double totalAbsDoubleArea = 0.0;
    for (size_t t = 0u; t < indices.Size(); t += 3u) {
        const uint32_t i0 = indices[t + 0u];
        const uint32_t i1 = indices[t + 1u];
        const uint32_t i2 = indices[t + 2u];
        if (i0 >= vertices.Size() || i1 >= vertices.Size() || i2 >= vertices.Size()) {
            return false;
        }
        if (i0 == i1 || i1 == i2 || i2 == i0) {
            return false;
        }
        const double area2 = AbsDoubleGeom(ComputeTriangleDoubleArea64(vertices[i0], vertices[i1], vertices[i2]));
        if (!IsFiniteDoubleGeom(area2)) {
            return false;
        }
        totalAbsDoubleArea += area2;
        if (!IsFiniteDoubleGeom(totalAbsDoubleArea)) {
            return false;
        }
    }
    return totalAbsDoubleArea > 2.0 * areaEps;
}

// Validates geometric source invariants (dimensions, ppu, pivot, crop rect, 9-slice borders, and UV/atlas rect).
[[nodiscard]] inline Result<void> ValidateResolvedSpriteSourceGeometry(const ResolvedSpriteSource& src) noexcept {
    if (src.sourceWidth == 0u || src.sourceHeight == 0u || !IsFiniteFloat(src.pixelsPerUnit) ||
        !(src.pixelsPerUnit > 0.0f)) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("P14.Geometry"),
                                           StringView("invalid source dimensions or pixelsPerUnit"), 0u});
    }
    if (!src.defaultPivot.IsFinite()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("P14.Geometry"),
                                           StringView("non-finite defaultPivot"), 1u});
    }
    if (!IsValidSourceCropRect(src.sourceWidth, src.sourceHeight, src.cropX, src.cropY, src.cropW, src.cropH)) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("P14.Geometry"),
                                           StringView("source crop rectangle out of bounds or overflows"), 2u});
    }
    if (!IsValidNineSliceSourceBorders(src.sourceWidth, src.sourceHeight, src.borderLeft, src.borderRight,
                                       src.borderTop, src.borderBottom)) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("P14.Geometry"),
                                           StringView("9-slice source borders exceed source dimensions"), 3u});
    }
    if (!src.fullyTransparent && src.cropW > 0u && src.cropH > 0u) {
        if (src.usesAtlasPixels) {
            if (!IsValidAtlasPhysicalRect(src.pageWidth, src.pageHeight, src.physX, src.physY, src.physW, src.physH)) {
                return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("P14.Geometry"),
                                                   StringView("atlas physical tile rectangle out of page bounds"), 4u});
            }
        } else if (!IsValidNormalizedUvBounds(src.uvMin, src.uvMax)) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("P14.Geometry"),
                                               StringView("standalone UV bounds must be finite with 0 <= min < max <= 1"),
                                               5u});
        }
    }
    return Result<void>::Success();
}

// Compile-time proofs of geometry hardening invariants.
namespace sprite_geometry_invariants {

[[nodiscard]] constexpr bool VerifyGeometryHardeningInvariants() noexcept {
    constexpr SpriteGeometryBudget kDefaultBudget{};
    if (!IsValidSpriteGeometryBudget(kDefaultBudget)) {
        return false;
    }
    if (kDefaultBudget.maxVerticesPerDraw < 3u || kDefaultBudget.maxIndicesPerDraw < 3u ||
        kDefaultBudget.maxTiledCells == 0u ||
        kDefaultBudget.remainingFrameVertices < kDefaultBudget.maxVerticesPerDraw ||
        kDefaultBudget.remainingFrameIndices < kDefaultBudget.maxIndicesPerDraw) {
        return false;
    }

    // 1. 9-slice border sum > target rect size compresses proportionally with zero-width center.
    const NineSliceAxisLayout compressed = ComputeSafeNineSliceAxisLayout(40.0f, 6.0f, 10.0f, 1.0f, 8.0f);
    if (!compressed.valid || !compressed.bordersCompressed || compressed.dstBounds[0] != 0.0f ||
        compressed.dstBounds[1] != 3.0f || compressed.dstBounds[2] != 3.0f || compressed.dstBounds[3] != 8.0f) {
        return false;
    }
    // 9-slice border sum > source rect size is rejected.
    if (ComputeSafeNineSliceAxisLayout(10.0f, 6.0f, 6.0f, 1.0f, 20.0f).valid) {
        return false;
    }
    if (IsValidNineSliceSourceBorders(10u, 10u, 6u, 5u, 0u, 0u)) {
        return false;
    }

    // 2. NaN / Inf / zero / negative extents rejected.
    constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
    constexpr float kInf = std::numeric_limits<float>::infinity();
    if (IsValidPositiveExtent(Vec2(0.0f, 10.0f)) || IsValidPositiveExtent(Vec2(-1.0f, 10.0f)) ||
        IsValidPositiveExtent(Vec2(kNaN, 10.0f)) || IsValidPositiveExtent(Vec2(kInf, 10.0f))) {
        return false;
    }
    if (!IsValidNonNegativeExtent(Vec2(0.0f, 10.0f)) || IsValidNonNegativeExtent(Vec2(-0.01f, 10.0f)) ||
        IsValidNonNegativeExtent(Vec2(kNaN, 0.0f))) {
        return false;
    }
    if (ComputeSafeNineSliceAxisLayout(40.0f, 6.0f, 10.0f, kNaN, 20.0f).valid ||
        ComputeSafeNineSliceAxisLayout(40.0f, 6.0f, 10.0f, 1.0f, -5.0f).valid ||
        ComputeSafeNineSliceAxisLayout(40.0f, 6.0f, 10.0f, 1.0f, kInf).valid) {
        return false;
    }

    // 3. UV bounds & crop/atlas overflow guards.
    if (!IsValidNormalizedUvBounds(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)) ||
        IsValidNormalizedUvBounds(Vec2(0.5f, 0.0f), Vec2(0.5f, 1.0f)) ||
        IsValidNormalizedUvBounds(Vec2(-0.01f, 0.0f), Vec2(1.0f, 1.0f)) ||
        IsValidNormalizedUvBounds(Vec2(0.0f, 0.0f), Vec2(1.01f, 1.0f)) ||
        IsValidNormalizedUvBounds(Vec2(kNaN, 0.0f), Vec2(1.0f, 1.0f))) {
        return false;
    }
    if (IsValidSourceCropRect(100u, 100u, UINT32_MAX, 0u, 2u, 10u) ||
        IsValidSourceCropRect(100u, 100u, 50u, 0u, 51u, 10u) ||
        !IsValidSourceCropRect(100u, 100u, 10u, 8u, 40u, 20u)) {
        return false;
    }
    if (IsValidAtlasPhysicalRect(64u, 64u, 60u, 0u, 8u, 8u) || !IsValidAtlasPhysicalRect(64u, 64u, 4u, 4u, 10u, 20u)) {
        return false;
    }

    // 4. Degenerate / zero-area quad, transform, and contour guards.
    if (!IsDegenerateQuad(Vec2(0.0f, 0.0f), Vec2(10.0f, 0.0f), Vec2(20.0f, 0.0f), Vec2(30.0f, 0.0f)) ||
        !IsDegenerateQuad(Vec2(0.0f, 0.0f), Vec2(kNaN, 0.0f), Vec2(1.0f, 1.0f), Vec2(0.0f, 1.0f)) ||
        IsDegenerateQuad(Vec2(0.0f, 0.0f), Vec2(10.0f, 0.0f), Vec2(10.0f, 5.0f), Vec2(0.0f, 5.0f))) {
        return false;
    }
    Transform2D singular = Transform2D::Identity();
    singular.m00 = 0.0f;
    if (!IsDegenerateTransform2D(singular) || IsDegenerateTransform2D(Transform2D::Identity())) {
        return false;
    }
    constexpr Vec2 kTriVerts[3] = {Vec2(0.0f, 0.0f), Vec2(4.0f, 0.0f), Vec2(0.0f, 4.0f)};
    constexpr Vec2 kCollinearVerts[3] = {Vec2(0.0f, 0.0f), Vec2(2.0f, 2.0f), Vec2(4.0f, 4.0f)};
    constexpr uint32_t kGoodIdx[3] = {0u, 1u, 2u};
    constexpr uint32_t kDupIdx[3] = {0u, 1u, 1u};
    constexpr uint32_t kOobIdx[3] = {0u, 1u, 3u};
    if (!IsValidContourMeshTopology(Span<const Vec2>(kTriVerts, 3u), Span<const uint32_t>(kGoodIdx, 3u)) ||
        IsValidContourMeshTopology(Span<const Vec2>(kCollinearVerts, 3u), Span<const uint32_t>(kGoodIdx, 3u)) ||
        IsValidContourMeshTopology(Span<const Vec2>(kTriVerts, 3u), Span<const uint32_t>(kDupIdx, 3u)) ||
        IsValidContourMeshTopology(Span<const Vec2>(kTriVerts, 3u), Span<const uint32_t>(kOobIdx, 3u))) {
        return false;
    }

    // 5. Integer overflow guards in vertex / index / tile counts & chunk ranges.
    uint32_t u32Out = 0u;
    if (CheckedAddGeomU32(UINT32_MAX, 1u, u32Out) || CheckedMulGeomU32(0x10000u, 0x10000u, u32Out)) {
        return false;
    }
    SpriteQuadGeometryCounts counts{};
    if (TryComputeQuadMeshCounts(0x10000u, 0x10000u, kDefaultBudget, counts) ||
        !TryComputeQuadMeshCounts(3u, 3u, kDefaultBudget, counts) || counts.cellCount != 9u ||
        counts.vertexCount != 36u || counts.indexCount != 54u) {
        return false;
    }
    uint32_t polyIdx = 0u;
    if (TryComputePolygonTriangleIndexCount(2u, polyIdx) ||
        TryComputePolygonTriangleIndexCount(static_cast<size_t>(0x60000000u), polyIdx) ||
        !TryComputePolygonTriangleIndexCount(6u, polyIdx) || polyIdx != 12u) {
        return false;
    }
    if (IsValidSpriteMeshChunk(SpriteMeshChunk{UINT32_MAX, 4u, 0u, 6u}, 16u, 24u) ||
        IsValidSpriteMeshChunk(SpriteMeshChunk{0u, 4u, 0u, 5u}, 16u, 24u) ||
        !IsValidSpriteMeshChunk(SpriteMeshChunk{4u, 4u, 6u, 6u}, 16u, 24u)) {
        return false;
    }
    return true;
}

static_assert(VerifyGeometryHardeningInvariants());

} // namespace sprite_geometry_invariants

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
