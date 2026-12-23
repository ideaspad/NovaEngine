#include "sprite_geometry.hpp"
#include "sprite_geometry_scratch.hpp"

#include <cmath>

namespace nova::presentation::sprites {

namespace {

[[nodiscard]] Error MakeGeomError(ErrorCode code, const char* msg, uint32_t pos = 0u) noexcept {
    return Error{code, StringView("P14.Geometry"), StringView(msg), pos};
}

[[nodiscard]] bool IsFiniteTransform(const Transform2D& t) noexcept {
    return IsFiniteFloat(t.m00) && IsFiniteFloat(t.m01) && IsFiniteFloat(t.m02) && IsFiniteFloat(t.m10) &&
           IsFiniteFloat(t.m11) && IsFiniteFloat(t.m12);
}

[[nodiscard]] bool CheckedMulU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (a != 0u && b > UINT64_MAX / a) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] Vec2 EvaluateSourceUV(const ResolvedSpriteSource& src, Vec2 sourcePoint) noexcept {
    const float cw = static_cast<float>(src.cropW);
    const float ch = static_cast<float>(src.cropH);
    const float s = cw > 0.0f ? (sourcePoint.x - static_cast<float>(src.cropX)) / cw : 0.0f;
    const float t = ch > 0.0f ? (sourcePoint.y - static_cast<float>(src.cropY)) / ch : 0.0f;

    if (!src.usesAtlasPixels) {
        const float u = src.uvMin.x + s * (src.uvMax.x - src.uvMin.x);
        const float v = src.uvMin.y + t * (src.uvMax.y - src.uvMin.y);
        return Vec2(u, v);
    }

    const float uNorm = src.rotated90CW ? (1.0f - t) : s;
    const float vNorm = src.rotated90CW ? s : t;
    const float px = static_cast<float>(src.physX) + uNorm * static_cast<float>(src.physW);
    const float py = static_cast<float>(src.physY) + vNorm * static_cast<float>(src.physH);
    const float invPageW = src.pageWidth > 0u ? (1.0f / static_cast<float>(src.pageWidth)) : 0.0f;
    const float invPageH = src.pageHeight > 0u ? (1.0f / static_cast<float>(src.pageHeight)) : 0.0f;
    return Vec2(px * invPageW, py * invPageH);
}

using AxisSpanPair = SpriteGeometryScratch::AxisSpanPair;

// Computes up to 3 clipped 9-slice axis segments along a single axis (sprite.md §4.3).
uint32_t BuildNineSliceAxisSegments(float srcTotal, float borderStart, float borderEnd, float ppu, float targetTotal,
                                    float cropMin, float cropMax, AxisSpanPair outSegs[3]) noexcept {
    const float srcBounds[4] = {0.0f, borderStart, srcTotal - borderEnd, srcTotal};
    const float natStart = borderStart / ppu;
    const float natEnd = borderEnd / ppu;
    const float borderSum = natStart + natEnd;

    float dstBounds[4]{};
    if (borderSum <= targetTotal || !(borderSum > 0.0f)) {
        dstBounds[0] = 0.0f;
        dstBounds[1] = natStart;
        dstBounds[2] = targetTotal - natEnd;
        dstBounds[3] = targetTotal;
    } else {
        // Target smaller than sum of borders: proportional compression, center skipped.
        const float scale = targetTotal / borderSum;
        const float compressedStart = natStart * scale;
        dstBounds[0] = 0.0f;
        dstBounds[1] = compressedStart;
        dstBounds[2] = compressedStart;
        dstBounds[3] = targetTotal;
    }

    uint32_t count = 0u;
    for (uint32_t s = 0u; s < 3u; ++s) {
        const float a = srcBounds[s];
        const float b = srcBounds[s + 1u];
        const float c = dstBounds[s];
        const float d = dstBounds[s + 1u];
        if (!(b > a) || !(d > c)) {
            continue;
        }
        const float ia = a > cropMin ? a : cropMin;
        const float ib = b < cropMax ? b : cropMax;
        if (!(ib > ia)) {
            continue;
        }
        const float invSrc = 1.0f / (b - a);
        const float ic = c + (ia - a) * (d - c) * invSrc;
        const float id = c + (ib - a) * (d - c) * invSrc;
        if (!(id > ic)) {
            continue;
        }
        outSegs[count++] = AxisSpanPair{ia, ib, ic, id};
    }
    return count;
}

// Counts tiled spans along one axis (corners + repeated center) without allocating.
[[nodiscard]] Result<uint32_t> CountTiledAxisSpans(float srcTotal, float borderStart, float borderEnd, float ppu,
                                                   float targetTotal, float cropMin, float cropMax,
                                                   SpriteTileMode tileMode, float adaptiveThreshold) noexcept {
    const float srcBounds[4] = {0.0f, borderStart, srcTotal - borderEnd, srcTotal};
    const float natStart = borderStart / ppu;
    const float natEnd = borderEnd / ppu;
    const float borderSum = natStart + natEnd;

    float dstBounds[4]{};
    if (borderSum <= targetTotal || !(borderSum > 0.0f)) {
        dstBounds[0] = 0.0f;
        dstBounds[1] = natStart;
        dstBounds[2] = targetTotal - natEnd;
        dstBounds[3] = targetTotal;
    } else {
        const float scale = targetTotal / borderSum;
        const float compressedStart = natStart * scale;
        dstBounds[0] = 0.0f;
        dstBounds[1] = compressedStart;
        dstBounds[2] = compressedStart;
        dstBounds[3] = targetTotal;
    }

    uint64_t totalCount = 0u;
    for (uint32_t s = 0u; s < 3u; ++s) {
        const float a = srcBounds[s];
        const float b = srcBounds[s + 1u];
        const float c = dstBounds[s];
        const float d = dstBounds[s + 1u];
        if (!(b > a) || !(d > c)) {
            continue;
        }
        if (s != 1u) {
            // Corner segments use 9-slice rule.
            const float ia = a > cropMin ? a : cropMin;
            const float ib = b < cropMax ? b : cropMax;
            if (ib > ia) {
                ++totalCount;
            }
            continue;
        }

        // Center segment repeats along this axis.
        const float natTile = (b - a) / ppu;
        const float targetLen = d - c;
        if (!(natTile > 0.0f) || !(targetLen > 0.0f)) {
            continue;
        }

        // Check whether center source range overlaps crop at all.
        if (!(b > cropMin && a < cropMax)) {
            continue;
        }

        uint64_t tileCount = 0u;
        if (tileMode == SpriteTileMode::Continuous) {
            const double ratio = static_cast<double>(targetLen) / static_cast<double>(natTile);
            if (!IsFiniteFloat(static_cast<float>(ratio)) || ratio > 1e7) {
                return Result<uint32_t>::Failure(
                    MakeGeomError(ErrorCode::OutOfCapacity, "continuous tile count exceeds safe bound", s));
            }
            const uint64_t full = static_cast<uint64_t>(std::floor(ratio));
            const double rem = static_cast<double>(targetLen) - static_cast<double>(full) * static_cast<double>(natTile);
            tileCount = full + (rem > 1e-5 ? UINT64_C(1) : UINT64_C(0));
            if (tileCount == 0u) {
                tileCount = 1u;
            }
        } else {
            const double ratio = static_cast<double>(targetLen) / static_cast<double>(natTile);
            if (!IsFiniteFloat(static_cast<float>(ratio)) || ratio > 1e7) {
                return Result<uint32_t>::Failure(
                    MakeGeomError(ErrorCode::OutOfCapacity, "adaptive tile count exceeds safe bound", s));
            }
            const double fl = std::floor(ratio);
            const double frac = ratio - fl;
            uint64_t count = static_cast<uint64_t>(fl);
            if (frac > static_cast<double>(adaptiveThreshold)) {
                ++count;
            }
            if (count == 0u) {
                count = 1u;
            }
            tileCount = count;
        }
        totalCount += tileCount;
        if (totalCount > UINT32_MAX) {
            return Result<uint32_t>::Failure(MakeGeomError(ErrorCode::OutOfCapacity, "tiled span count overflow", s));
        }
    }

    return Result<uint32_t>(static_cast<uint32_t>(totalCount));
}

void EmitTiledAxisSpans(float srcTotal, float borderStart, float borderEnd, float ppu, float targetTotal, float cropMin,
                        float cropMax, SpriteTileMode tileMode, float adaptiveThreshold,
                        Array<AxisSpanPair>& outSpans) noexcept {
    const float srcBounds[4] = {0.0f, borderStart, srcTotal - borderEnd, srcTotal};
    const float natStart = borderStart / ppu;
    const float natEnd = borderEnd / ppu;
    const float borderSum = natStart + natEnd;

    float dstBounds[4]{};
    if (borderSum <= targetTotal || !(borderSum > 0.0f)) {
        dstBounds[0] = 0.0f;
        dstBounds[1] = natStart;
        dstBounds[2] = targetTotal - natEnd;
        dstBounds[3] = targetTotal;
    } else {
        const float scale = targetTotal / borderSum;
        const float compressedStart = natStart * scale;
        dstBounds[0] = 0.0f;
        dstBounds[1] = compressedStart;
        dstBounds[2] = compressedStart;
        dstBounds[3] = targetTotal;
    }

    for (uint32_t s = 0u; s < 3u; ++s) {
        const float a = srcBounds[s];
        const float b = srcBounds[s + 1u];
        const float c = dstBounds[s];
        const float d = dstBounds[s + 1u];
        if (!(b > a) || !(d > c)) {
            continue;
        }
        if (s != 1u) {
            const float ia = a > cropMin ? a : cropMin;
            const float ib = b < cropMax ? b : cropMax;
            if (ib > ia) {
                const float invSrc = 1.0f / (b - a);
                const float ic = c + (ia - a) * (d - c) * invSrc;
                const float id = c + (ib - a) * (d - c) * invSrc;
                if (id > ic) {
                    (void)outSpans.TryPushBack(AxisSpanPair{ia, ib, ic, id});
                }
            }
            continue;
        }

        const float natTile = (b - a) / ppu;
        const float targetLen = d - c;
        if (!(natTile > 0.0f) || !(targetLen > 0.0f) || !(b > cropMin && a < cropMax)) {
            continue;
        }

        if (tileMode == SpriteTileMode::Continuous) {
            const double ratio = static_cast<double>(targetLen) / static_cast<double>(natTile);
            const uint32_t full = static_cast<uint32_t>(std::floor(ratio));
            const double rem = static_cast<double>(targetLen) - static_cast<double>(full) * static_cast<double>(natTile);
            const uint32_t count = full + (rem > 1e-5 ? 1u : 0u);
            const uint32_t safeCount = count == 0u ? 1u : count;
            for (uint32_t k = 0u; k < safeCount; ++k) {
                const float tileDstMin = c + static_cast<float>(k) * natTile;
                const float tileDstMax = (k + 1u == safeCount) ? d : (c + static_cast<float>(k + 1u) * natTile);
                const float tileLen = tileDstMax - tileDstMin;
                if (!(tileLen > 1e-6f)) {
                    continue;
                }
                const float frac = tileLen < natTile ? (tileLen / natTile) : 1.0f;
                const float tileSrcMin = a;
                const float tileSrcMax = a + (b - a) * frac;
                const float ia = tileSrcMin > cropMin ? tileSrcMin : cropMin;
                const float ib = tileSrcMax < cropMax ? tileSrcMax : cropMax;
                if (!(ib > ia)) {
                    continue;
                }
                const float invTileSrc = 1.0f / (tileSrcMax - tileSrcMin);
                const float ic = tileDstMin + (ia - tileSrcMin) * tileLen * invTileSrc;
                const float id = tileDstMin + (ib - tileSrcMin) * tileLen * invTileSrc;
                if (id > ic) {
                    (void)outSpans.TryPushBack(AxisSpanPair{ia, ib, ic, id});
                }
            }
        } else {
            const double ratio = static_cast<double>(targetLen) / static_cast<double>(natTile);
            const double fl = std::floor(ratio);
            const double frac = ratio - fl;
            uint32_t count = static_cast<uint32_t>(fl);
            if (frac > static_cast<double>(adaptiveThreshold)) {
                ++count;
            }
            if (count == 0u) {
                count = 1u;
            }
            const float step = targetLen / static_cast<float>(count);
            for (uint32_t k = 0u; k < count; ++k) {
                const float tileDstMin = c + static_cast<float>(k) * step;
                const float tileDstMax = (k + 1u == count) ? d : (c + static_cast<float>(k + 1u) * step);
                const float ia = a > cropMin ? a : cropMin;
                const float ib = b < cropMax ? b : cropMax;
                if (!(ib > ia)) {
                    continue;
                }
                const float invSrc = 1.0f / (b - a);
                const float tileLen = tileDstMax - tileDstMin;
                const float ic = tileDstMin + (ia - a) * tileLen * invSrc;
                const float id = tileDstMin + (ib - a) * tileLen * invSrc;
                if (id > ic) {
                    (void)outSpans.TryPushBack(AxisSpanPair{ia, ib, ic, id});
                }
            }
        }
    }
}

[[nodiscard]] Vec2 ApplyPixelSnapOffset(const Transform2D& worldTransform, const SpriteStyle& style) noexcept {
    if (!style.pixelSnap || !(style.pixelGridScale > 0.0f) || !IsFiniteFloat(style.pixelGridScale)) {
        return Vec2(0.0f, 0.0f);
    }
    // Only snap when axis-aligned (no rotation or shear) per sprite.md §4.1.
    if (AbsFloat(worldTransform.m01) > 1e-5f || AbsFloat(worldTransform.m10) > 1e-5f) {
        return Vec2(0.0f, 0.0f);
    }
    const float sx = worldTransform.m02 * style.pixelGridScale;
    const float sy = worldTransform.m12 * style.pixelGridScale;
    const float snappedX = std::floor(sx + 0.5f) / style.pixelGridScale;
    const float snappedY = std::floor(sy + 0.5f) / style.pixelGridScale;
    return Vec2(snappedX - worldTransform.m02, snappedY - worldTransform.m12);
}

[[nodiscard]] Result<void> BuildChunkedMesh(Span<const render::Vertex2D> rawVerts, Span<const uint32_t> rawIndices,
                                            const SpriteGeometryBudget& budget, SpriteGeometryScratch& scratch,
                                            SpriteGeometryOutput& out) noexcept {
    if (rawIndices.IsEmpty() || (rawIndices.Size() % 3u) != 0u) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "mesh indices must be non-empty triangles", 0u));
    }
    if (budget.maxVerticesPerDraw < 3u || budget.maxIndicesPerDraw < 3u) {
        return Result<void>::Failure(
            MakeGeomError(ErrorCode::OutOfCapacity, "device vertex/index per-draw limit cannot fit a single triangle", 1u));
    }

    // Fast path: entire mesh fits in a single draw chunk.
    if (rawVerts.Size() <= budget.maxVerticesPerDraw && rawIndices.Size() <= budget.maxIndicesPerDraw) {
        if (rawVerts.Size() > budget.remainingFrameVertices || rawIndices.Size() > budget.remainingFrameIndices) {
            return Result<void>::Failure(
                MakeGeomError(ErrorCode::OutOfCapacity, "mesh exceeds remaining frame vertex/index budget", 2u));
        }
        if (!out.vertices.Reserve(rawVerts.Size()) || !out.indices.Reserve(rawIndices.Size()) || !out.chunks.Reserve(1u)) {
            return Result<void>::Failure(MakeGeomError(ErrorCode::OutOfMemory, "mesh output allocation failed", 0u));
        }
        for (size_t i = 0u; i < rawVerts.Size(); ++i) {
            (void)out.vertices.TryPushBack(rawVerts[i]);
        }
        for (size_t i = 0u; i < rawIndices.Size(); ++i) {
            (void)out.indices.TryPushBack(rawIndices[i]);
        }
        (void)out.chunks.TryPushBack(SpriteMeshChunk{0u, static_cast<uint32_t>(rawVerts.Size()), 0u,
                                                     static_cast<uint32_t>(rawIndices.Size())});
        return Result<void>::Success();
    }

    // Triangle-boundary splitting with local vertex remapping (sprite.md §5).
    auto& remap = scratch.remap;
    remap.Clear();
    auto& remapEpoch = scratch.remapEpoch;
    remapEpoch.Clear();
    if (!remap.Reserve(rawVerts.Size()) || !remapEpoch.Reserve(rawVerts.Size())) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::OutOfMemory, "mesh remap table alloc failed", 0u));
    }
    for (size_t i = 0u; i < rawVerts.Size(); ++i) {
        (void)remap.TryPushBack(0u);
        (void)remapEpoch.TryPushBack(0u);
    }

    // Pass 1: pre-count total vertices, indices, and chunks to verify frame budget atomically.
    uint32_t epoch = 1u;
    uint32_t chunkVerts = 0u;
    uint32_t chunkIndices = 0u;
    uint64_t totalVerts = 0u;
    uint64_t totalIndices = 0u;
    uint32_t totalChunks = 0u;

    for (size_t t = 0u; t < rawIndices.Size(); t += 3u) {
        const uint32_t tri[3] = {rawIndices[t + 0u], rawIndices[t + 1u], rawIndices[t + 2u]};
        uint32_t newVerts = 0u;
        for (uint32_t k = 0u; k < 3u; ++k) {
            if (remapEpoch[tri[k]] != epoch) {
                bool dupInTri = false;
                for (uint32_t p = 0u; p < k; ++p) {
                    if (tri[p] == tri[k]) {
                        dupInTri = true;
                        break;
                    }
                }
                if (!dupInTri) {
                    ++newVerts;
                }
            }
        }
        if (chunkIndices > 0u &&
            (chunkVerts + newVerts > budget.maxVerticesPerDraw || chunkIndices + 3u > budget.maxIndicesPerDraw)) {
            totalVerts += chunkVerts;
            totalIndices += chunkIndices;
            ++totalChunks;
            ++epoch;
            chunkVerts = 0u;
            chunkIndices = 0u;
            newVerts = 0u;
            for (uint32_t k = 0u; k < 3u; ++k) {
                bool dupInTri = false;
                for (uint32_t p = 0u; p < k; ++p) {
                    if (tri[p] == tri[k]) {
                        dupInTri = true;
                        break;
                    }
                }
                if (!dupInTri) {
                    ++newVerts;
                }
            }
        }
        if (newVerts > budget.maxVerticesPerDraw || 3u > budget.maxIndicesPerDraw) {
            return Result<void>::Failure(
                MakeGeomError(ErrorCode::OutOfCapacity, "single triangle exceeds device draw limit", 3u));
        }
        for (uint32_t k = 0u; k < 3u; ++k) {
            if (remapEpoch[tri[k]] != epoch) {
                remapEpoch[tri[k]] = epoch;
                remap[tri[k]] = chunkVerts++;
            }
        }
        chunkIndices += 3u;
    }
    if (chunkIndices > 0u) {
        totalVerts += chunkVerts;
        totalIndices += chunkIndices;
        ++totalChunks;
    }

    if (totalVerts > budget.remainingFrameVertices || totalIndices > budget.remainingFrameIndices) {
        return Result<void>::Failure(
            MakeGeomError(ErrorCode::OutOfCapacity, "split mesh exceeds remaining frame vertex/index budget", 4u));
    }

    if (!out.vertices.Reserve(static_cast<size_t>(totalVerts)) ||
        !out.indices.Reserve(static_cast<size_t>(totalIndices)) || !out.chunks.Reserve(totalChunks)) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::OutOfMemory, "split mesh output alloc failed", 0u));
    }

    // Pass 2: emit chunks with local vertex indices.
    for (size_t i = 0u; i < remapEpoch.Size(); ++i) {
        remapEpoch[i] = 0u;
    }
    epoch = 1u;
    uint32_t curFirstVert = 0u;
    uint32_t curFirstIdx = 0u;
    chunkVerts = 0u;
    chunkIndices = 0u;

    for (size_t t = 0u; t < rawIndices.Size(); t += 3u) {
        const uint32_t tri[3] = {rawIndices[t + 0u], rawIndices[t + 1u], rawIndices[t + 2u]};
        uint32_t newVerts = 0u;
        for (uint32_t k = 0u; k < 3u; ++k) {
            if (remapEpoch[tri[k]] != epoch) {
                bool dupInTri = false;
                for (uint32_t p = 0u; p < k; ++p) {
                    if (tri[p] == tri[k]) {
                        dupInTri = true;
                        break;
                    }
                }
                if (!dupInTri) {
                    ++newVerts;
                }
            }
        }
        if (chunkIndices > 0u &&
            (chunkVerts + newVerts > budget.maxVerticesPerDraw || chunkIndices + 3u > budget.maxIndicesPerDraw)) {
            (void)out.chunks.TryPushBack(SpriteMeshChunk{curFirstVert, chunkVerts, curFirstIdx, chunkIndices});
            curFirstVert = static_cast<uint32_t>(out.vertices.Size());
            curFirstIdx = static_cast<uint32_t>(out.indices.Size());
            ++epoch;
            chunkVerts = 0u;
            chunkIndices = 0u;
        }
        for (uint32_t k = 0u; k < 3u; ++k) {
            if (remapEpoch[tri[k]] != epoch) {
                remapEpoch[tri[k]] = epoch;
                remap[tri[k]] = chunkVerts++;
                (void)out.vertices.TryPushBack(rawVerts[tri[k]]);
            }
            (void)out.indices.TryPushBack(remap[tri[k]]);
        }
        chunkIndices += 3u;
    }
    if (chunkIndices > 0u) {
        (void)out.chunks.TryPushBack(SpriteMeshChunk{curFirstVert, chunkVerts, curFirstIdx, chunkIndices});
    }

    return Result<void>::Success();
}

[[nodiscard]] bool ExpandBoundsWithPoint(Vec2 p, bool& hasPoint, Vec2& minPt, Vec2& maxPt) noexcept {
    if (!p.IsFinite()) {
        return false;
    }
    if (!hasPoint) {
        minPt = p;
        maxPt = p;
        hasPoint = true;
    } else {
        if (p.x < minPt.x) minPt.x = p.x;
        if (p.y < minPt.y) minPt.y = p.y;
        if (p.x > maxPt.x) maxPt.x = p.x;
        if (p.y > maxPt.y) maxPt.y = p.y;
    }
    return true;
}

// Finite endpoints can still produce an unrepresentable extent. Publish only a
// complete rectangle, including any outline expansion used by culling.
[[nodiscard]] Result<void> StoreWorldBounds(Vec2 minPt, Vec2 maxPt, float pad, Rect2& out) noexcept {
    const Vec2 padding(pad, pad);
    const Rect2 candidate = Rect2::FromMinMax(minPt - padding, maxPt + padding);
    if (!candidate.IsFinite()) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::Overflow, "sprite world bounds overflow"));
    }
    out = candidate;
    return Result<void>::Success();
}

[[nodiscard]] double Cross2D(Vec2 a, Vec2 b, Vec2 c) noexcept {
    return static_cast<double>(b.x - a.x) * static_cast<double>(c.y - a.y) -
           static_cast<double>(b.y - a.y) * static_cast<double>(c.x - a.x);
}

[[nodiscard]] bool PointOnSegment(Vec2 p, Vec2 a, Vec2 b, double eps = 1e-6) noexcept {
    const double cross = Cross2D(a, b, p);
    if (cross > eps || cross < -eps) {
        return false;
    }
    const double minX = static_cast<double>(a.x < b.x ? a.x : b.x) - eps;
    const double maxX = static_cast<double>(a.x > b.x ? a.x : b.x) + eps;
    const double minY = static_cast<double>(a.y < b.y ? a.y : b.y) - eps;
    const double maxY = static_cast<double>(a.y > b.y ? a.y : b.y) + eps;
    return static_cast<double>(p.x) >= minX && static_cast<double>(p.x) <= maxX && static_cast<double>(p.y) >= minY &&
           static_cast<double>(p.y) <= maxY;
}

[[nodiscard]] bool SegmentsProperlyOrTouchingIntersect(Vec2 a, Vec2 b, Vec2 c, Vec2 d) noexcept {
    const double d1 = Cross2D(a, b, c);
    const double d2 = Cross2D(a, b, d);
    const double d3 = Cross2D(c, d, a);
    const double d4 = Cross2D(c, d, b);
    if (((d1 > 1e-6 && d2 < -1e-6) || (d1 < -1e-6 && d2 > 1e-6)) &&
        ((d3 > 1e-6 && d4 < -1e-6) || (d3 < -1e-6 && d4 > 1e-6))) {
        return true;
    }
    if (PointOnSegment(c, a, b) || PointOnSegment(d, a, b) || PointOnSegment(a, c, d) || PointOnSegment(b, c, d)) {
        return true;
    }
    return false;
}

[[nodiscard]] bool PointInTriangleInclusive(Vec2 p, Vec2 a, Vec2 b, Vec2 c) noexcept {
    const double c1 = Cross2D(a, b, p);
    const double c2 = Cross2D(b, c, p);
    const double c3 = Cross2D(c, a, p);
    const bool hasNeg = (c1 < -1e-6) || (c2 < -1e-6) || (c3 < -1e-6);
    const bool hasPos = (c1 > 1e-6) || (c2 > 1e-6) || (c3 > 1e-6);
    return !(hasNeg && hasPos);
}

} // namespace

MappedSourceVertex EvaluateSourcePoint(const ResolvedSpriteSource& src, Vec2 targetSize, Vec2 pivot, bool flipX,
                                       bool flipY, Vec2 sourcePoint) noexcept {
    const float invW = src.sourceWidth > 0u ? (1.0f / static_cast<float>(src.sourceWidth)) : 0.0f;
    const float invH = src.sourceHeight > 0u ? (1.0f / static_cast<float>(src.sourceHeight)) : 0.0f;
    const float flipSignX = flipX ? -1.0f : 1.0f;
    const float flipSignY = flipY ? -1.0f : 1.0f;

    // sprite.md §4: local(q) = (q / (W, H) - Pivot) * D * FlipSign
    const float lx = (sourcePoint.x * invW - pivot.x) * targetSize.x * flipSignX;
    const float ly = (sourcePoint.y * invH - pivot.y) * targetSize.y * flipSignY;

    MappedSourceVertex out{};
    out.localPos = Vec2(NormalizeZeroFloat(lx), NormalizeZeroFloat(ly));
    out.uv = EvaluateSourceUV(src, sourcePoint);
    return out;
}

Result<void> ComputeSpriteWorldBounds(const ResolvedSpriteSource& src, const Transform2D& worldTransform,
                                      const SpriteStyle& style, Rect2& outBounds) noexcept {
    if (!IsFiniteTransform(worldTransform)) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "non-finite worldTransform", 0u));
    }
    if (src.sourceWidth == 0u || src.sourceHeight == 0u || !(src.pixelsPerUnit > 0.0f)) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "invalid source dimensions", 1u));
    }
    const Vec2 targetSize = style.useExplicitSize
                                ? style.explicitSize
                                : Vec2(static_cast<float>(src.sourceWidth) / src.pixelsPerUnit,
                                       static_cast<float>(src.sourceHeight) / src.pixelsPerUnit);
    if (!targetSize.IsFinite() || targetSize.x < 0.0f || targetSize.y < 0.0f) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "invalid target size", 2u));
    }
    const Vec2 pivot = style.usePivotOverride ? style.pivotOverride : src.defaultPivot;
    if (!pivot.IsFinite()) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "non-finite pivot", 3u));
    }
    if (!IsFiniteFloat(style.maxOutlineExpansion) || style.maxOutlineExpansion < 0.0f) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "invalid maxOutlineExpansion", 4u));
    }
    if (src.fullyTransparent || !(targetSize.x > 0.0f) || !(targetSize.y > 0.0f) || src.cropW == 0u || src.cropH == 0u) {
        outBounds = Rect2{};
        return Result<void>::Success();
    }

    const Vec2 snapOffset = ApplyPixelSnapOffset(worldTransform, style);
    const Vec2 q[4] = {
        Vec2(static_cast<float>(src.cropX), static_cast<float>(src.cropY)),
        Vec2(static_cast<float>(src.cropX + src.cropW), static_cast<float>(src.cropY)),
        Vec2(static_cast<float>(src.cropX + src.cropW), static_cast<float>(src.cropY + src.cropH)),
        Vec2(static_cast<float>(src.cropX), static_cast<float>(src.cropY + src.cropH)),
    };

    bool hasPt = false;
    Vec2 minPt{};
    Vec2 maxPt{};
    for (uint32_t i = 0u; i < 4u; ++i) {
        const MappedSourceVertex mv = EvaluateSourcePoint(src, targetSize, pivot, style.flipX, style.flipY, q[i]);
        const Vec2 wp = worldTransform.Apply(mv.localPos) + snapOffset;
        if (!ExpandBoundsWithPoint(wp, hasPt, minPt, maxPt)) {
            return Result<void>::Failure(MakeGeomError(ErrorCode::Overflow, "sprite world vertex overflow"));
        }
    }

    return StoreWorldBounds(minPt, maxPt, style.maxOutlineExpansion, outBounds);
}

Result<void> ExtractSpriteGeometry(const ResolvedSpriteSource& src, const Transform2D& worldTransform,
                                   const SpriteStyle& style, const SpriteGeometryBudget& budget,
                                   AllocatorContext allocator, SpriteGeometryOutput& out) noexcept {
    SpriteGeometryScratch scratch(allocator);
    return ExtractSpriteGeometryStaged(src, worldTransform, style, budget, allocator, out, scratch, false);
}

Result<void> ExtractSpriteGeometryStaged(
    const ResolvedSpriteSource& src, const Transform2D& worldTransform, const SpriteStyle& style,
    const SpriteGeometryBudget& budget, AllocatorContext allocator, SpriteGeometryOutput& out,
    SpriteGeometryScratch& scratch, bool reuseOutput) noexcept {
    out.Clear();
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "invalid allocator", 0u));
    }
    if (!IsFiniteTransform(worldTransform)) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "worldTransform contains NaN/Inf", 1u));
    }
    if (src.sourceWidth == 0u || src.sourceHeight == 0u || !IsFiniteFloat(src.pixelsPerUnit) ||
        !(src.pixelsPerUnit > 0.0f)) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "invalid sprite source metadata", 2u));
    }
    if (!IsFiniteFloat(style.parentOpacity) || style.parentOpacity < 0.0f || style.parentOpacity > 1.0f) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "parentOpacity out of [0..1]", 3u));
    }
    if (!IsFiniteFloat(style.maxOutlineExpansion) || style.maxOutlineExpansion < 0.0f) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "invalid maxOutlineExpansion", 4u));
    }
    if (!IsFiniteFloat(style.zDepth)) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "non-finite zDepth", 5u));
    }

    const Vec2 targetSize = style.useExplicitSize
                                ? style.explicitSize
                                : Vec2(static_cast<float>(src.sourceWidth) / src.pixelsPerUnit,
                                       static_cast<float>(src.sourceHeight) / src.pixelsPerUnit);
    if (!targetSize.IsFinite()) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "targetSize must be finite", 6u));
    }
    if (targetSize.x < 0.0f || targetSize.y < 0.0f) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "explicit negative size rejected", 7u));
    }

    const Vec2 pivot = style.usePivotOverride ? style.pivotOverride : src.defaultPivot;
    if (!pivot.IsFinite()) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "pivot must be finite", 8u));
    }

    // Modes requiring sub-sprite metadata (sprite.md §1.1).
    if (style.drawMode != SpriteDrawMode::Simple && !src.hasSubSpriteMeta) {
        return Result<void>::Failure(
            MakeGeomError(ErrorCode::InvalidArgument, "9-slice, tiled, and tight-mesh require sub-sprite metadata", 9u));
    }
    if (style.drawMode == SpriteDrawMode::Tiled) {
        if (!IsFiniteFloat(style.adaptiveTileThreshold) || style.adaptiveTileThreshold < 0.0f ||
            style.adaptiveTileThreshold > 1.0f) {
            return Result<void>::Failure(
                MakeGeomError(ErrorCode::InvalidArgument, "adaptiveTileThreshold must be finite in [0..1]", 10u));
        }
    }

    out.disableFineCull = style.unknownDisplacement;

    // Invisible, fully transparent, zero-area, or empty crop -> skip draw cleanly (sprite.md §1.1 & §4).
    if (!style.visible || src.fullyTransparent || !(targetSize.x > 0.0f) || !(targetSize.y > 0.0f) ||
        src.cropW == 0u || src.cropH == 0u) {
        out.skippedEmpty = true;
        out.path = SpriteGeometryPath::None;
        return Result<void>::Success();
    }

    const uint32_t finalColor = MultiplyRgbaOpacity(style.colorRgba, style.parentOpacity);
    const Vec2 snapOffset = ApplyPixelSnapOffset(worldTransform, style);
    const float flipDet = (style.flipX ? -1.0f : 1.0f) * (style.flipY ? -1.0f : 1.0f);
    const float effectiveDet = worldTransform.Determinant() * flipDet;
    const bool reverseWinding = (effectiveDet < 0.0f);

    if (!reuseOutput || !out.vertices.GetAllocator().IsValid()) {
        out.vertices = Array<render::Vertex2D>(allocator);
        out.indices = Array<uint32_t>(allocator);
        out.chunks = Array<SpriteMeshChunk>(allocator);
    }

    // -------------------------------------------------------------------------
    // Mode 1: Simple Quad (48B Instance2D when orthogonal & non-rotated UV, else 20B indexed quad)
    // -------------------------------------------------------------------------
    if (style.drawMode == SpriteDrawMode::Simple) {
        const Vec2 q[4] = {
            Vec2(static_cast<float>(src.cropX), static_cast<float>(src.cropY)),
            Vec2(static_cast<float>(src.cropX + src.cropW), static_cast<float>(src.cropY)),
            Vec2(static_cast<float>(src.cropX + src.cropW), static_cast<float>(src.cropY + src.cropH)),
            Vec2(static_cast<float>(src.cropX), static_cast<float>(src.cropY + src.cropH)),
        };

        MappedSourceVertex mv[4]{};
        Vec2 worldPos[4]{};
        bool hasPt = false;
        Vec2 minPt{};
        Vec2 maxPt{};
        for (uint32_t i = 0u; i < 4u; ++i) {
            mv[i] = EvaluateSourcePoint(src, targetSize, pivot, style.flipX, style.flipY, q[i]);
            worldPos[i] = worldTransform.Apply(mv[i].localPos) + snapOffset;
            if (!ExpandBoundsWithPoint(worldPos[i], hasPt, minPt, maxPt)) {
                return Result<void>::Failure(MakeGeomError(ErrorCode::Overflow, "sprite world vertex overflow"));
            }
        }
        const auto bounds = StoreWorldBounds(minPt, maxPt, style.maxOutlineExpansion, out.worldBounds);
        if (!bounds) {
            return bounds;
        }

        const Mat3 mat = Mat3::FromTransform2D(worldTransform);
        const render::DecomposedAffine2D decomp = render::DecomposeAffine2D(mat);

        // 48B instanced path requires orthogonal basis AND non-rotated atlas UV (sprite.md §5).
        if (!src.rotated90CW && !decomp.sheared && decomp.scale.IsFinite() && IsFiniteFloat(decomp.rotation)) {
            // Compute local cropped center and transform by FULL affine matrix (preserves pivot rotation!).
            const Vec2 localCenter = mv[0].localPos * 0.5f + mv[2].localPos * 0.5f;
            const Vec2 worldCenter = worldTransform.Apply(localCenter) + snapOffset;

            const float cropFracW = static_cast<float>(src.cropW) / static_cast<float>(src.sourceWidth);
            const float cropFracH = static_cast<float>(src.cropH) / static_cast<float>(src.sourceHeight);
            const float sx = AbsFloat(targetSize.x * cropFracW * decomp.scale.x);
            const float sy = AbsFloat(targetSize.y * cropFracH * decomp.scale.y);

            if (!worldCenter.IsFinite() || !IsFiniteFloat(sx) || !IsFiniteFloat(sy)) {
                out.Clear();
                return Result<void>::Failure(MakeGeomError(ErrorCode::Overflow, "sprite instance overflow"));
            }

            // Express mirror purely via UV endpoint swap (never double-flip size & UV, sprite.md §5).
            const bool mirrorX = style.flipX;
            const bool mirrorY = style.flipY ^ (decomp.scale.y < 0.0f);
            float u0 = mv[0].uv.x;
            float v0 = mv[0].uv.y;
            float u1 = mv[2].uv.x;
            float v1 = mv[2].uv.y;
            if (mirrorX) {
                const float tmp = u0;
                u0 = u1;
                u1 = tmp;
            }
            if (mirrorY) {
                const float tmp = v0;
                v0 = v1;
                v1 = tmp;
            }

            render::Instance2D inst{};
            inst.x = NormalizeZeroFloat(worldCenter.x);
            inst.y = NormalizeZeroFloat(worldCenter.y);
            inst.sx = sx;
            inst.sy = sy;
            inst.rotation = NormalizeZeroFloat(decomp.rotation);
            inst.zDepth = style.zDepth;
            inst.colorRGBA = finalColor;
            inst.packedFlags = render::PackInstanceFlags(0u, render::ShapeType2D::Sprite, style.blendMode, 0u);
            inst.u0 = u0;
            inst.v0 = v0;
            inst.u1 = u1;
            inst.v1 = v1;

            out.path = SpriteGeometryPath::InstancedQuad48B;
            out.instance = inst;
            return Result<void>::Success();
        }

        // Indexed 20B quad path (rotated atlas or sheared transform).
        render::Vertex2D quadVerts[4]{};
        for (uint32_t i = 0u; i < 4u; ++i) {
            quadVerts[i].x = NormalizeZeroFloat(worldPos[i].x);
            quadVerts[i].y = NormalizeZeroFloat(worldPos[i].y);
            quadVerts[i].colorRGBA = finalColor;
            quadVerts[i].u = mv[i].uv.x;
            quadVerts[i].v = mv[i].uv.y;
        }
        uint32_t quadIdx[6] = {0u, 1u, 2u, 0u, 2u, 3u};
        if (reverseWinding) {
            quadIdx[1] = 2u;
            quadIdx[2] = 1u;
            quadIdx[4] = 3u;
            quadIdx[5] = 2u;
        }

        const Result<void> chunkRes = BuildChunkedMesh(Span<const render::Vertex2D>(quadVerts, 4u),
                                                       Span<const uint32_t>(quadIdx, 6u), budget, scratch, out);
        if (chunkRes.IsErr()) {
            return chunkRes;
        }
        out.path = SpriteGeometryPath::IndexedMesh20B;
        return Result<void>::Success();
    }

    // -------------------------------------------------------------------------
    // Mode 2: Tight-Mesh Contour (sprite.md §4.2)
    // -------------------------------------------------------------------------
    if (style.drawMode == SpriteDrawMode::TightMesh) {
        if (src.contourVertices.Size() < 3u || src.contourIndices.Size() < 3u || (src.contourIndices.Size() % 3u) != 0u) {
            return Result<void>::Failure(
                MakeGeomError(ErrorCode::MissingDependency, "TightMesh mode requires valid contour vertices & indices", 11u));
        }

        auto& rawVerts = scratch.rawVertices;
        rawVerts.Clear();
        auto& rawIdx = scratch.rawIndices;
        rawIdx.Clear();
        if (!rawVerts.Reserve(src.contourVertices.Size()) || !rawIdx.Reserve(src.contourIndices.Size())) {
            return Result<void>::Failure(MakeGeomError(ErrorCode::OutOfMemory, "tight mesh temp alloc failed", 0u));
        }

        bool hasPt = false;
        Vec2 minPt{};
        Vec2 maxPt{};
        for (size_t i = 0u; i < src.contourVertices.Size(); ++i) {
            const MappedSourceVertex mv =
                EvaluateSourcePoint(src, targetSize, pivot, style.flipX, style.flipY, src.contourVertices[i]);
            const Vec2 wp = worldTransform.Apply(mv.localPos) + snapOffset;
            if (!ExpandBoundsWithPoint(wp, hasPt, minPt, maxPt)) {
                return Result<void>::Failure(MakeGeomError(ErrorCode::Overflow, "sprite world vertex overflow"));
            }
            render::Vertex2D v{};
            v.x = NormalizeZeroFloat(wp.x);
            v.y = NormalizeZeroFloat(wp.y);
            v.colorRGBA = finalColor;
            v.u = mv.uv.x;
            v.v = mv.uv.y;
            (void)rawVerts.TryPushBack(v);
        }

        for (size_t t = 0u; t < src.contourIndices.Size(); t += 3u) {
            const uint32_t i0 = src.contourIndices[t + 0u];
            const uint32_t i1 = src.contourIndices[t + 1u];
            const uint32_t i2 = src.contourIndices[t + 2u];
            if (i0 >= rawVerts.Size() || i1 >= rawVerts.Size() || i2 >= rawVerts.Size()) {
                return Result<void>::Failure(
                    MakeGeomError(ErrorCode::InvalidEncoding, "contour triangle index out of bounds",
                                  static_cast<uint32_t>(t)));
            }
            (void)rawIdx.TryPushBack(i0);
            if (reverseWinding) {
                (void)rawIdx.TryPushBack(i2);
                (void)rawIdx.TryPushBack(i1);
            } else {
                (void)rawIdx.TryPushBack(i1);
                (void)rawIdx.TryPushBack(i2);
            }
        }

        const auto bounds = StoreWorldBounds(minPt, maxPt, style.maxOutlineExpansion, out.worldBounds);
        if (!bounds) {
            return bounds;
        }

        const Result<void> chunkRes = BuildChunkedMesh(rawVerts.AsSpan(), rawIdx.AsSpan(), budget, scratch, out);
        if (chunkRes.IsErr()) {
            return chunkRes;
        }
        out.path = SpriteGeometryPath::IndexedMesh20B;
        return Result<void>::Success();
    }

    // -------------------------------------------------------------------------
    // Mode 3: 9-Slice (sprite.md §4.3)
    // -------------------------------------------------------------------------
    if (style.drawMode == SpriteDrawMode::Sliced9) {
        const float cropMinX = static_cast<float>(src.cropX);
        const float cropMaxX = static_cast<float>(src.cropX + src.cropW);
        const float cropMinY = static_cast<float>(src.cropY);
        const float cropMaxY = static_cast<float>(src.cropY + src.cropH);

        AxisSpanPair xSegs[3]{};
        AxisSpanPair ySegs[3]{};
        const uint32_t xCount = BuildNineSliceAxisSegments(static_cast<float>(src.sourceWidth),
                                                           static_cast<float>(src.borderLeft),
                                                           static_cast<float>(src.borderRight), src.pixelsPerUnit,
                                                           targetSize.x, cropMinX, cropMaxX, xSegs);
        const uint32_t yCount = BuildNineSliceAxisSegments(static_cast<float>(src.sourceHeight),
                                                           static_cast<float>(src.borderTop),
                                                           static_cast<float>(src.borderBottom), src.pixelsPerUnit,
                                                           targetSize.y, cropMinY, cropMaxY, ySegs);

        const uint32_t cellCount = xCount * yCount;
        if (cellCount == 0u) {
            out.skippedEmpty = true;
            out.path = SpriteGeometryPath::None;
            return Result<void>::Success();
        }

        const uint32_t vertCount = cellCount * 4u;
        const uint32_t idxCount = cellCount * 6u;
        if (vertCount > budget.remainingFrameVertices || idxCount > budget.remainingFrameIndices) {
            return Result<void>::Failure(
                MakeGeomError(ErrorCode::OutOfCapacity, "9-slice exceeds remaining frame vertex/index budget", 12u));
        }

        auto& rawVerts = scratch.rawVertices;
        rawVerts.Clear();
        auto& rawIdx = scratch.rawIndices;
        rawIdx.Clear();
        if (!rawVerts.Reserve(vertCount) || !rawIdx.Reserve(idxCount)) {
            return Result<void>::Failure(MakeGeomError(ErrorCode::OutOfMemory, "9-slice temp alloc failed", 0u));
        }

        const float flipSignX = style.flipX ? -1.0f : 1.0f;
        const float flipSignY = style.flipY ? -1.0f : 1.0f;
        bool hasPt = false;
        Vec2 minPt{};
        Vec2 maxPt{};

        for (uint32_t yi = 0u; yi < yCount; ++yi) {
            const AxisSpanPair& ys = ySegs[yi];
            for (uint32_t xi = 0u; xi < xCount; ++xi) {
                const AxisSpanPair& xs = xSegs[xi];
                const uint32_t baseV = static_cast<uint32_t>(rawVerts.Size());
                const Vec2 srcCorners[4] = {
                    Vec2(xs.srcMin, ys.srcMin),
                    Vec2(xs.srcMax, ys.srcMin),
                    Vec2(xs.srcMax, ys.srcMax),
                    Vec2(xs.srcMin, ys.srcMax),
                };
                const Vec2 dstCorners[4] = {
                    Vec2(xs.dstMin, ys.dstMin),
                    Vec2(xs.dstMax, ys.dstMin),
                    Vec2(xs.dstMax, ys.dstMax),
                    Vec2(xs.dstMin, ys.dstMax),
                };
                for (uint32_t c = 0u; c < 4u; ++c) {
                    const Vec2 local((dstCorners[c].x - pivot.x * targetSize.x) * flipSignX,
                                     (dstCorners[c].y - pivot.y * targetSize.y) * flipSignY);
                    const Vec2 wp = worldTransform.Apply(local) + snapOffset;
                    if (!ExpandBoundsWithPoint(wp, hasPt, minPt, maxPt)) {
                        return Result<void>::Failure(MakeGeomError(ErrorCode::Overflow, "sprite world vertex overflow"));
                    }
                    const Vec2 uv = EvaluateSourceUV(src, srcCorners[c]);
                    render::Vertex2D v{};
                    v.x = NormalizeZeroFloat(wp.x);
                    v.y = NormalizeZeroFloat(wp.y);
                    v.colorRGBA = finalColor;
                    v.u = uv.x;
                    v.v = uv.y;
                    (void)rawVerts.TryPushBack(v);
                }
                if (reverseWinding) {
                    (void)rawIdx.TryPushBack(baseV + 0u);
                    (void)rawIdx.TryPushBack(baseV + 2u);
                    (void)rawIdx.TryPushBack(baseV + 1u);
                    (void)rawIdx.TryPushBack(baseV + 0u);
                    (void)rawIdx.TryPushBack(baseV + 3u);
                    (void)rawIdx.TryPushBack(baseV + 2u);
                } else {
                    (void)rawIdx.TryPushBack(baseV + 0u);
                    (void)rawIdx.TryPushBack(baseV + 1u);
                    (void)rawIdx.TryPushBack(baseV + 2u);
                    (void)rawIdx.TryPushBack(baseV + 0u);
                    (void)rawIdx.TryPushBack(baseV + 2u);
                    (void)rawIdx.TryPushBack(baseV + 3u);
                }
            }
        }

        const auto bounds = StoreWorldBounds(minPt, maxPt, style.maxOutlineExpansion, out.worldBounds);
        if (!bounds) {
            return bounds;
        }
        out.tileCellCount = cellCount;

        const Result<void> chunkRes = BuildChunkedMesh(rawVerts.AsSpan(), rawIdx.AsSpan(), budget, scratch, out);
        if (chunkRes.IsErr()) {
            return chunkRes;
        }
        out.path = SpriteGeometryPath::IndexedMesh20B;
        return Result<void>::Success();
    }

    // -------------------------------------------------------------------------
    // Mode 4: Tiled (Continuous & Adaptive, sprite.md §4.3)
    // -------------------------------------------------------------------------
    const float cropMinX = static_cast<float>(src.cropX);
    const float cropMaxX = static_cast<float>(src.cropX + src.cropW);
    const float cropMinY = static_cast<float>(src.cropY);
    const float cropMaxY = static_cast<float>(src.cropY + src.cropH);

    const Result<uint32_t> countXRes =
        CountTiledAxisSpans(static_cast<float>(src.sourceWidth), static_cast<float>(src.borderLeft),
                            static_cast<float>(src.borderRight), src.pixelsPerUnit, targetSize.x, cropMinX, cropMaxX,
                            style.tileMode, style.adaptiveTileThreshold);
    if (countXRes.IsErr()) {
        return Result<void>::Failure(countXRes.GetError());
    }
    const Result<uint32_t> countYRes =
        CountTiledAxisSpans(static_cast<float>(src.sourceHeight), static_cast<float>(src.borderTop),
                            static_cast<float>(src.borderBottom), src.pixelsPerUnit, targetSize.y, cropMinY, cropMaxY,
                            style.tileMode, style.adaptiveTileThreshold);
    if (countYRes.IsErr()) {
        return Result<void>::Failure(countYRes.GetError());
    }

    // Preflight 2D tile product, 4*tiles vertices, 6*tiles indices, and remaining frame budget BEFORE allocation!
    uint64_t totalCells = 0u;
    uint64_t totalVerts = 0u;
    uint64_t totalIndices = 0u;
    if (!CheckedMulU64(countXRes.Value(), countYRes.Value(), totalCells) ||
        !CheckedMulU64(totalCells, 4u, totalVerts) || !CheckedMulU64(totalCells, 6u, totalIndices)) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::Overflow, "tiled geometry count overflow", 13u));
    }
    if (totalCells == 0u) {
        out.skippedEmpty = true;
        out.path = SpriteGeometryPath::None;
        return Result<void>::Success();
    }
    if (totalCells > budget.maxTiledCells || totalVerts > budget.remainingFrameVertices ||
        totalIndices > budget.remainingFrameIndices) {
        return Result<void>::Failure(
            MakeGeomError(ErrorCode::OutOfCapacity, "tiled sprite exceeds cell or frame vertex/index budget",
                          static_cast<uint32_t>(totalCells > UINT32_MAX ? UINT32_MAX : totalCells)));
    }

    auto& xSpans = scratch.horizontal;
    xSpans.Clear();
    auto& ySpans = scratch.vertical;
    ySpans.Clear();
    if (!xSpans.Reserve(countXRes.Value()) || !ySpans.Reserve(countYRes.Value())) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::OutOfMemory, "tiled axis span alloc failed", 0u));
    }
    EmitTiledAxisSpans(static_cast<float>(src.sourceWidth), static_cast<float>(src.borderLeft),
                       static_cast<float>(src.borderRight), src.pixelsPerUnit, targetSize.x, cropMinX, cropMaxX,
                       style.tileMode, style.adaptiveTileThreshold, xSpans);
    EmitTiledAxisSpans(static_cast<float>(src.sourceHeight), static_cast<float>(src.borderTop),
                       static_cast<float>(src.borderBottom), src.pixelsPerUnit, targetSize.y, cropMinY, cropMaxY,
                       style.tileMode, style.adaptiveTileThreshold, ySpans);

    const uint64_t actualCells = static_cast<uint64_t>(xSpans.Size()) * static_cast<uint64_t>(ySpans.Size());
    if (actualCells == 0u) {
        out.skippedEmpty = true;
        out.path = SpriteGeometryPath::None;
        return Result<void>::Success();
    }

    auto& rawVerts = scratch.rawVertices;
    rawVerts.Clear();
    auto& rawIdx = scratch.rawIndices;
    rawIdx.Clear();
    if (!rawVerts.Reserve(static_cast<size_t>(actualCells * 4u)) ||
        !rawIdx.Reserve(static_cast<size_t>(actualCells * 6u))) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::OutOfMemory, "tiled mesh temp alloc failed", 0u));
    }

    const float flipSignX = style.flipX ? -1.0f : 1.0f;
    const float flipSignY = style.flipY ? -1.0f : 1.0f;
    bool hasPt = false;
    Vec2 minPt{};
    Vec2 maxPt{};

    // Row-major expansion (sprite.md §4.3).
    for (size_t yi = 0u; yi < ySpans.Size(); ++yi) {
        const AxisSpanPair& ys = ySpans[yi];
        for (size_t xi = 0u; xi < xSpans.Size(); ++xi) {
            const AxisSpanPair& xs = xSpans[xi];
            const uint32_t baseV = static_cast<uint32_t>(rawVerts.Size());
            const Vec2 srcCorners[4] = {
                Vec2(xs.srcMin, ys.srcMin),
                Vec2(xs.srcMax, ys.srcMin),
                Vec2(xs.srcMax, ys.srcMax),
                Vec2(xs.srcMin, ys.srcMax),
            };
            const Vec2 dstCorners[4] = {
                Vec2(xs.dstMin, ys.dstMin),
                Vec2(xs.dstMax, ys.dstMin),
                Vec2(xs.dstMax, ys.dstMax),
                Vec2(xs.dstMin, ys.dstMax),
            };
            for (uint32_t c = 0u; c < 4u; ++c) {
                const Vec2 local((dstCorners[c].x - pivot.x * targetSize.x) * flipSignX,
                                 (dstCorners[c].y - pivot.y * targetSize.y) * flipSignY);
                const Vec2 wp = worldTransform.Apply(local) + snapOffset;
                if (!ExpandBoundsWithPoint(wp, hasPt, minPt, maxPt)) {
                    return Result<void>::Failure(MakeGeomError(ErrorCode::Overflow, "sprite world vertex overflow"));
                }
                const Vec2 uv = EvaluateSourceUV(src, srcCorners[c]);
                render::Vertex2D v{};
                v.x = NormalizeZeroFloat(wp.x);
                v.y = NormalizeZeroFloat(wp.y);
                v.colorRGBA = finalColor;
                v.u = uv.x;
                v.v = uv.y;
                (void)rawVerts.TryPushBack(v);
            }
            if (reverseWinding) {
                (void)rawIdx.TryPushBack(baseV + 0u);
                (void)rawIdx.TryPushBack(baseV + 2u);
                (void)rawIdx.TryPushBack(baseV + 1u);
                (void)rawIdx.TryPushBack(baseV + 0u);
                (void)rawIdx.TryPushBack(baseV + 3u);
                (void)rawIdx.TryPushBack(baseV + 2u);
            } else {
                (void)rawIdx.TryPushBack(baseV + 0u);
                (void)rawIdx.TryPushBack(baseV + 1u);
                (void)rawIdx.TryPushBack(baseV + 2u);
                (void)rawIdx.TryPushBack(baseV + 0u);
                (void)rawIdx.TryPushBack(baseV + 2u);
                (void)rawIdx.TryPushBack(baseV + 3u);
            }
        }
    }

    const auto bounds = StoreWorldBounds(minPt, maxPt, style.maxOutlineExpansion, out.worldBounds);
    if (!bounds) {
        return bounds;
    }
    out.tileCellCount = static_cast<uint32_t>(actualCells);

    const Result<void> chunkRes = BuildChunkedMesh(rawVerts.AsSpan(), rawIdx.AsSpan(), budget, scratch, out);
    if (chunkRes.IsErr()) {
        return chunkRes;
    }
    out.path = SpriteGeometryPath::IndexedMesh20B;
    return Result<void>::Success();
}

Result<void> TriangulateSimplePolygonEarClip(Span<const Vec2> polygon, AllocatorContext allocator,
                                             Array<Vec2>& outCleanVertices, Array<uint32_t>& outIndices,
                                             double* outTotalArea) noexcept {
    outCleanVertices = Array<Vec2>(allocator);
    outIndices = Array<uint32_t>(allocator);
    if (!allocator.IsValid() || polygon.Size() < 3u) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "polygon requires >= 3 vertices", 0u));
    }

    // 1. Validate finite points and strip adjacent duplicates.
    Array<Vec2> dedup(allocator);
    if (!dedup.Reserve(polygon.Size())) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::OutOfMemory, "ear-clip dedup alloc failed", 0u));
    }
    for (size_t i = 0u; i < polygon.Size(); ++i) {
        if (!polygon[i].IsFinite()) {
            return Result<void>::Failure(
                MakeGeomError(ErrorCode::InvalidArgument, "polygon vertex is non-finite", static_cast<uint32_t>(i)));
        }
        if (dedup.IsEmpty() || !dedup[dedup.Size() - 1u].ApproxEquals(polygon[i], 1e-6f)) {
            (void)dedup.TryPushBack(polygon[i]);
        }
    }
    while (dedup.Size() >= 2u && dedup[0].ApproxEquals(dedup[dedup.Size() - 1u], 1e-6f)) {
        dedup.PopBack();
    }
    if (dedup.Size() < 3u) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "degenerate polygon after dedup", 1u));
    }

    // 2. Remove strictly collinear intermediate vertices.
    if (!outCleanVertices.Reserve(dedup.Size())) {
        return Result<void>::Failure(MakeGeomError(ErrorCode::OutOfMemory, "ear-clip clean alloc failed", 0u));
    }
    for (size_t i = 0u; i < dedup.Size(); ++i) {
        const Vec2 prev = dedup[(i + dedup.Size() - 1u) % dedup.Size()];
        const Vec2 cur = dedup[i];
        const Vec2 next = dedup[(i + 1u) % dedup.Size()];
        const double cross = Cross2D(prev, cur, next);
        if (cross > 1e-6 || cross < -1e-6) {
            (void)outCleanVertices.TryPushBack(cur);
        }
    }
    const size_t n = outCleanVertices.Size();
    if (n < 3u) {
        outCleanVertices.Clear();
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "polygon is collinear/zero-area", 2u));
    }

    // 3. Reject self-intersecting non-adjacent edges.
    for (size_t i = 0u; i < n; ++i) {
        const Vec2 a = outCleanVertices[i];
        const Vec2 b = outCleanVertices[(i + 1u) % n];
        for (size_t j = i + 2u; j < n; ++j) {
            if (i == 0u && j + 1u == n) {
                continue; // Adjacent closing edge
            }
            const Vec2 c = outCleanVertices[j];
            const Vec2 d = outCleanVertices[(j + 1u) % n];
            if (SegmentsProperlyOrTouchingIntersect(a, b, c, d)) {
                outCleanVertices.Clear();
                return Result<void>::Failure(
                    MakeGeomError(ErrorCode::InvalidArgument, "self-intersecting polygon rejected",
                                  static_cast<uint32_t>(i)));
            }
        }
    }

    // 4. Signed area and unified winding (positive signed area in +Y-down -> CW visual, consistent orientation).
    double signedArea2 = 0.0;
    for (size_t i = 0u; i < n; ++i) {
        const Vec2& p0 = outCleanVertices[i];
        const Vec2& p1 = outCleanVertices[(i + 1u) % n];
        signedArea2 += static_cast<double>(p0.x) * static_cast<double>(p1.y) -
                       static_cast<double>(p1.x) * static_cast<double>(p0.y);
    }
    if (signedArea2 > -1e-6 && signedArea2 < 1e-6) {
        outCleanVertices.Clear();
        return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "zero-area polygon rejected", 3u));
    }

    Array<uint32_t> active(allocator);
    if (!active.Reserve(n) || !outIndices.Reserve((n - 2u) * 3u)) {
        outCleanVertices.Clear();
        return Result<void>::Failure(MakeGeomError(ErrorCode::OutOfMemory, "ear-clip index alloc failed", 0u));
    }
    if (signedArea2 > 0.0) {
        for (size_t i = 0u; i < n; ++i) {
            (void)active.TryPushBack(static_cast<uint32_t>(i));
        }
    } else {
        for (size_t i = n; i > 0u; --i) {
            (void)active.TryPushBack(static_cast<uint32_t>(i - 1u));
        }
    }

    // 5. Deterministic ear clipping: always pick earliest legal ear vertex in active order (sprite.md §4.2).
    double accumArea = 0.0;
    while (active.Size() > 3u) {
        const size_t m = active.Size();
        size_t earPos = m;
        for (size_t i = 0u; i < m; ++i) {
            const uint32_t idxPrev = active[(i + m - 1u) % m];
            const uint32_t idxCur = active[i];
            const uint32_t idxNext = active[(i + 1u) % m];
            const Vec2 a = outCleanVertices[idxPrev];
            const Vec2 b = outCleanVertices[idxCur];
            const Vec2 c = outCleanVertices[idxNext];

            // Must be strictly convex under unified positive winding.
            if (!(Cross2D(a, b, c) > 1e-6)) {
                continue;
            }
            bool containsOther = false;
            for (size_t j = 0u; j < m; ++j) {
                const uint32_t idxOther = active[j];
                if (idxOther == idxPrev || idxOther == idxCur || idxOther == idxNext) {
                    continue;
                }
                if (PointInTriangleInclusive(outCleanVertices[idxOther], a, b, c)) {
                    containsOther = true;
                    break;
                }
            }
            if (!containsOther) {
                earPos = i;
                break;
            }
        }
        if (earPos == m) {
            outCleanVertices.Clear();
            outIndices.Clear();
            return Result<void>::Failure(MakeGeomError(ErrorCode::InvalidArgument, "no valid ear found in polygon", 4u));
        }
        const uint32_t i0 = active[(earPos + m - 1u) % m];
        const uint32_t i1 = active[earPos];
        const uint32_t i2 = active[(earPos + 1u) % m];
        (void)outIndices.TryPushBack(i0);
        (void)outIndices.TryPushBack(i1);
        (void)outIndices.TryPushBack(i2);
        accumArea += 0.5 * Cross2D(outCleanVertices[i0], outCleanVertices[i1], outCleanVertices[i2]);

        // Preserve cyclic order when removing earPos.
        for (size_t k = earPos; k + 1u < m; ++k) {
            active[k] = active[k + 1u];
        }
        active.PopBack();
    }

    (void)outIndices.TryPushBack(active[0]);
    (void)outIndices.TryPushBack(active[1]);
    (void)outIndices.TryPushBack(active[2]);
    accumArea += 0.5 * Cross2D(outCleanVertices[active[0]], outCleanVertices[active[1]], outCleanVertices[active[2]]);
    if (outTotalArea != nullptr) {
        *outTotalArea = accumArea;
    }
    return Result<void>::Success();
}

bool IsPointInsideMesh(Span<const Vec2> vertices, Span<const uint32_t> indices, Vec2 point) noexcept {
    if (!point.IsFinite() || (indices.Size() % 3u) != 0u) {
        return false;
    }
    for (size_t t = 0u; t < indices.Size(); t += 3u) {
        const uint32_t i0 = indices[t + 0u];
        const uint32_t i1 = indices[t + 1u];
        const uint32_t i2 = indices[t + 2u];
        if (i0 >= vertices.Size() || i1 >= vertices.Size() || i2 >= vertices.Size()) {
            continue;
        }
        if (PointInTriangleInclusive(point, vertices[i0], vertices[i1], vertices[i2])) {
            return true;
        }
    }
    return false;
}

} // namespace nova::presentation::sprites
