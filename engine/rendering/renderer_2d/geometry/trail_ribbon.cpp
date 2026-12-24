#include "trail_ribbon.hpp"

#include <cfloat>

namespace nova::render::geometry {

namespace {

[[nodiscard]] Result<void> SetTrailReject(GeometryRejectInfo* outReject, GeometryRejectKind kind, ErrorCode code,
                                          const char* msg, uint32_t pos, uint32_t ptIdx = 0u,
                                          uint64_t req = 0u, uint64_t avail = 0u) noexcept {
    if (outReject != nullptr) {
        *outReject = GeometryRejectInfo{};
        outReject->kind = kind;
        outReject->pointIndex = ptIdx;
        outReject->requiredCount = req;
        outReject->availableCount = avail;
        outReject->detail = StringView(msg);
    }
    return Result<void>::Failure(Error{code, StringView("Geometry.Strip"), StringView(msg), pos});
}

[[nodiscard]] double DistanceD(Vec2 a, Vec2 b) noexcept {
    const double dx = static_cast<double>(b.x) - static_cast<double>(a.x);
    const double dy = static_cast<double>(b.y) - static_cast<double>(a.y);
    return std::sqrt(dx * dx + dy * dy);
}

[[nodiscard]] Vec2 LerpVec2D(Vec2 a, Vec2 b, double f) noexcept {
    const double x = static_cast<double>(a.x) + (static_cast<double>(b.x) - static_cast<double>(a.x)) * f;
    const double y = static_cast<double>(a.y) + (static_cast<double>(b.y) - static_cast<double>(a.y)) * f;
    return Vec2(static_cast<float>(x), static_cast<float>(y));
}

[[nodiscard]] uint32_t ApplyColorOpacity(uint32_t rgba, float opacity, bool premultiplied) noexcept {
    if (premultiplied) {
        return ScalePremultipliedRGBA8(rgba, opacity);
    }
    return ApplyOpacityToRGBA8(rgba, opacity);
}

[[nodiscard]] uint32_t ComputeArcSegments(double radiusPx, double absSweepRad, double tolerancePx,
                                          uint32_t maxSegments) noexcept {
    if (!(radiusPx > 0.0) || !(absSweepRad > 0.0) || !(tolerancePx > 0.0)) {
        return 1u;
    }
    double ratio = 1.0 - (tolerancePx / radiusPx);
    if (ratio < -1.0) {
        ratio = -1.0;
    } else if (ratio > 1.0) {
        ratio = 1.0;
    }
    double step = 2.0 * std::acos(ratio);
    if (step > kHalfPiD) {
        step = kHalfPiD;
    }
    if (!(step > 1e-6)) {
        return maxSegments;
    }
    const double raw = std::ceil(absSweepRad / step);
    if (raw < 1.0) {
        return 1u;
    }
    if (raw >= static_cast<double>(maxSegments)) {
        return maxSegments;
    }
    return static_cast<uint32_t>(raw);
}

// Grow an Array cleanly with explicit capacity doubling.
template <typename T>
[[nodiscard]] bool EnsureArraySpace(Array<T>& arr, size_t extra) noexcept {
    const size_t needed = arr.Size() + extra;
    if (needed <= arr.Capacity()) {
        return true;
    }
    size_t nextCap = arr.Capacity() == 0u ? 64u : arr.Capacity() * 2u;
    while (nextCap < needed) {
        if (nextCap > (SIZE_MAX / 2u)) {
            nextCap = needed;
            break;
        }
        nextCap *= 2u;
    }
    return arr.Reserve(nextCap);
}

// Staged geometry batch ready for atomic sink submission.
struct StagedBatch {
    Array<Vertex2D> verts;
    Array<uint16_t> idx16;
    Array<uint32_t> idx32;
    rhi::IndexFormat format = rhi::IndexFormat::Uint16;
    Rect2 bounds{};
};

// Accumulates generated triangles/strips across one or more logical runs and splits cleanly into
// batches respecting maxVerticesPerBatch & maxIndicesPerBatch before committing atomically to sink.
class StripBatchAccumulator {
public:
    explicit StripBatchAccumulator(AllocatorContext allocator, const GeometryBatchLimits& limits) noexcept
        : m_allocator(allocator), m_limits(limits), m_batches(allocator) {
        m_format = (limits.preferredIndexFormat == rhi::IndexFormat::Uint32 && limits.allowUint32Fallback)
                       ? rhi::IndexFormat::Uint32
                       : rhi::IndexFormat::Uint16;
        m_maxVerts = limits.maxVerticesPerBatch >= 4u ? limits.maxVerticesPerBatch : kDefaultMaxBatchVertices;
        if (m_format == rhi::IndexFormat::Uint16 && m_maxVerts > 65535u) {
            m_maxVerts = 65535u;
        }
        m_maxIndices = limits.maxIndicesPerBatch >= 6u ? (limits.maxIndicesPerBatch - (limits.maxIndicesPerBatch % 3u))
                                                       : kDefaultMaxBatchIndices;
    }

    [[nodiscard]] Result<void> AppendQuadSectionRun(Span<const Vertex2D> leftVerts, Span<const Vertex2D> rightVerts,
                                                    bool flipWinding, GeometryRejectInfo* outReject) noexcept {
        if (leftVerts.Size() != rightVerts.Size() || leftVerts.Size() < 2u) {
            return Result<void>::Success();
        }
        const size_t sectionCount = leftVerts.Size();
        // Max sections that fit in a single empty batch:
        // verts = 2*S <= m_maxVerts, indices = 6*(S-1) <= m_maxIndices.
        const size_t maxSecByVerts = m_maxVerts / 2u;
        const size_t maxSecByIdx = (m_maxIndices / 6u) + 1u;
        const size_t maxSecPerBatch = maxSecByVerts < maxSecByIdx ? maxSecByVerts : maxSecByIdx;
        if (maxSecPerBatch < 2u) {
            return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfCapacity,
                                  "batch limits cannot fit a single strip segment", 100u);
        }

        size_t cursor = 0u;
        while (cursor + 1u < sectionCount) {
            // Check how many sections fit in the current open batch (or open a new batch).
            if (m_batches.IsEmpty() || !CanFitQuadSectionsInCurrentBatch(2u)) {
                const Result<void> nb = StartNewBatch(outReject);
                if (nb.IsErr()) {
                    return nb;
                }
            }
            StagedBatch& batch = m_batches[m_batches.Size() - 1u];
            const size_t remVerts = m_maxVerts - batch.verts.Size();
            const size_t curIdx = (m_format == rhi::IndexFormat::Uint16) ? batch.idx16.Size() : batch.idx32.Size();
            const size_t remIdx = m_maxIndices - curIdx;
            const size_t fitByVerts = remVerts / 2u;
            const size_t fitByIdx = (remIdx / 6u) + 1u;
            size_t takeSections = fitByVerts < fitByIdx ? fitByVerts : fitByIdx;
            const size_t remainingSections = sectionCount - cursor;
            if (takeSections > remainingSections) {
                takeSections = remainingSections;
            }
            if (takeSections < 2u) {
                const Result<void> nb = StartNewBatch(outReject);
                if (nb.IsErr()) {
                    return nb;
                }
                continue;
            }

            const uint32_t baseVertex = static_cast<uint32_t>(batch.verts.Size());
            const size_t addVerts = takeSections * 2u;
            const size_t addIndices = (takeSections - 1u) * 6u;
            if (!EnsureArraySpace(batch.verts, addVerts) ||
                (m_format == rhi::IndexFormat::Uint16 && !EnsureArraySpace(batch.idx16, addIndices)) ||
                (m_format == rhi::IndexFormat::Uint32 && !EnsureArraySpace(batch.idx32, addIndices))) {
                return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                      "strip batch vertex/index allocation failed", 101u);
            }

            for (size_t i = 0u; i < takeSections; ++i) {
                const Vertex2D& vl = leftVerts[cursor + i];
                const Vertex2D& vr = rightVerts[cursor + i];
                IncludeInBounds(batch, vl);
                IncludeInBounds(batch, vr);
                (void)batch.verts.TryPushBack(vl);
                (void)batch.verts.TryPushBack(vr);
            }

            for (size_t i = 0u; i + 1u < takeSections; ++i) {
                const uint32_t l0 = baseVertex + static_cast<uint32_t>(i * 2u);
                const uint32_t r0 = l0 + 1u;
                const uint32_t l1 = l0 + 2u;
                const uint32_t r1 = l0 + 3u;
                if (!flipWinding) {
                    PushTriRaw(batch, l0, r0, r1);
                    PushTriRaw(batch, l0, r1, l1);
                } else {
                    PushTriRaw(batch, l0, r1, r0);
                    PushTriRaw(batch, l0, l1, r1);
                }
            }

            // Advance by (takeSections - 1) so the seam cross-section is duplicated cleanly in the next batch!
            cursor += (takeSections - 1u);
        }
        return Result<void>::Success();
    }

    // Append an independent triangle (used for bevel/round joins and round/square caps).
    [[nodiscard]] Result<void> AppendTriangle(const Vertex2D& a, const Vertex2D& b, const Vertex2D& c,
                                              bool flipWinding, GeometryRejectInfo* outReject) noexcept {
        if (m_batches.IsEmpty() || !CanFitRaw(3u, 3u)) {
            const Result<void> nb = StartNewBatch(outReject);
            if (nb.IsErr()) {
                return nb;
            }
        }
        StagedBatch& batch = m_batches[m_batches.Size() - 1u];
        if (!EnsureArraySpace(batch.verts, 3u) ||
            (m_format == rhi::IndexFormat::Uint16 && !EnsureArraySpace(batch.idx16, 3u)) ||
            (m_format == rhi::IndexFormat::Uint32 && !EnsureArraySpace(batch.idx32, 3u))) {
            return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                  "strip triangle allocation failed", 102u);
        }
        const uint32_t base = static_cast<uint32_t>(batch.verts.Size());
        IncludeInBounds(batch, a);
        IncludeInBounds(batch, b);
        IncludeInBounds(batch, c);
        (void)batch.verts.TryPushBack(a);
        (void)batch.verts.TryPushBack(b);
        (void)batch.verts.TryPushBack(c);
        if (!flipWinding) {
            PushTriRaw(batch, base, base + 1u, base + 2u);
        } else {
            PushTriRaw(batch, base, base + 2u, base + 1u);
        }
        return Result<void>::Success();
    }

    // Append a quad (4 verts, 2 tris: 0-1-2, 0-2-3) cleanly within one batch.
    [[nodiscard]] Result<void> AppendQuad(const Vertex2D& v0, const Vertex2D& v1, const Vertex2D& v2,
                                          const Vertex2D& v3, bool flipWinding,
                                          GeometryRejectInfo* outReject) noexcept {
        if (m_batches.IsEmpty() || !CanFitRaw(4u, 6u)) {
            const Result<void> nb = StartNewBatch(outReject);
            if (nb.IsErr()) {
                return nb;
            }
        }
        StagedBatch& batch = m_batches[m_batches.Size() - 1u];
        if (!EnsureArraySpace(batch.verts, 4u) ||
            (m_format == rhi::IndexFormat::Uint16 && !EnsureArraySpace(batch.idx16, 6u)) ||
            (m_format == rhi::IndexFormat::Uint32 && !EnsureArraySpace(batch.idx32, 6u))) {
            return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                  "strip quad allocation failed", 103u);
        }
        const uint32_t base = static_cast<uint32_t>(batch.verts.Size());
        IncludeInBounds(batch, v0);
        IncludeInBounds(batch, v1);
        IncludeInBounds(batch, v2);
        IncludeInBounds(batch, v3);
        (void)batch.verts.TryPushBack(v0);
        (void)batch.verts.TryPushBack(v1);
        (void)batch.verts.TryPushBack(v2);
        (void)batch.verts.TryPushBack(v3);
        if (!flipWinding) {
            PushTriRaw(batch, base, base + 1u, base + 2u);
            PushTriRaw(batch, base, base + 2u, base + 3u);
        } else {
            PushTriRaw(batch, base, base + 2u, base + 1u);
            PushTriRaw(batch, base, base + 3u, base + 2u);
        }
        return Result<void>::Success();
    }

    // Append a triangle fan (center + rim points) cleanly within one batch.
    [[nodiscard]] Result<void> AppendFan(const Vertex2D& center, Span<const Vertex2D> rim, bool flipWinding,
                                         GeometryRejectInfo* outReject) noexcept {
        if (rim.Size() < 2u) {
            return Result<void>::Success();
        }
        const size_t segs = rim.Size() - 1u;
        const size_t needVerts = 1u + rim.Size();
        const size_t needIdx = segs * 3u;
        if (needVerts > m_maxVerts || needIdx > m_maxIndices) {
            // Fallback: emit triangle by triangle across batches.
            for (size_t i = 0u; i < segs; ++i) {
                const Result<void> tr = AppendTriangle(center, rim[i], rim[i + 1u], flipWinding, outReject);
                if (tr.IsErr()) {
                    return tr;
                }
            }
            return Result<void>::Success();
        }
        if (m_batches.IsEmpty() || !CanFitRaw(needVerts, needIdx)) {
            const Result<void> nb = StartNewBatch(outReject);
            if (nb.IsErr()) {
                return nb;
            }
        }
        StagedBatch& batch = m_batches[m_batches.Size() - 1u];
        if (!EnsureArraySpace(batch.verts, needVerts) ||
            (m_format == rhi::IndexFormat::Uint16 && !EnsureArraySpace(batch.idx16, needIdx)) ||
            (m_format == rhi::IndexFormat::Uint32 && !EnsureArraySpace(batch.idx32, needIdx))) {
            return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                  "strip fan allocation failed", 104u);
        }
        const uint32_t centerIdx = static_cast<uint32_t>(batch.verts.Size());
        IncludeInBounds(batch, center);
        (void)batch.verts.TryPushBack(center);
        for (size_t i = 0u; i < rim.Size(); ++i) {
            IncludeInBounds(batch, rim[i]);
            (void)batch.verts.TryPushBack(rim[i]);
        }
        for (size_t i = 0u; i < segs; ++i) {
            const uint32_t r0 = centerIdx + 1u + static_cast<uint32_t>(i);
            const uint32_t r1 = r0 + 1u;
            if (!flipWinding) {
                PushTriRaw(batch, centerIdx, r0, r1);
            } else {
                PushTriRaw(batch, centerIdx, r1, r0);
            }
        }
        return Result<void>::Success();
    }

    // Atomically reserve and commit all accumulated batches to sink.
    [[nodiscard]] Result<StripExtractionStats> CommitToSink(IGeometryReservationSink& sink,
                                                            const GeometrySubmitMeta& meta,
                                                            GeometryRejectInfo* outReject) noexcept {
        StripExtractionStats stats{};
        if (m_batches.IsEmpty()) {
            return Result<StripExtractionStats>::Success(stats);
        }

        GeometryReservationRequest req{};
        req.segmentCount = static_cast<uint32_t>(m_batches.Size());
        req.deviceGeneration = meta.deviceGeneration;
        req.targetLeaseToken = meta.targetLeaseToken;

        bool hasBounds = false;
        float minX = FLT_MAX;
        float minY = FLT_MAX;
        float maxX = -FLT_MAX;
        float maxY = -FLT_MAX;

        for (size_t i = 0u; i < m_batches.Size(); ++i) {
            const StagedBatch& b = m_batches[i];
            const uint64_t idxCount =
                (b.format == rhi::IndexFormat::Uint16) ? b.idx16.Size() : b.idx32.Size();
            uint64_t bytes = 0u;
            if (!ComputeMeshPayloadBytes(b.verts.Size(), idxCount, b.format, bytes) ||
                !CheckAddU64(req.totalVertices, b.verts.Size(), req.totalVertices) ||
                !CheckAddU64(b.format == rhi::IndexFormat::Uint16 ? req.totalIndices16 : req.totalIndices32,
                             idxCount,
                             b.format == rhi::IndexFormat::Uint16 ? req.totalIndices16 : req.totalIndices32) ||
                !CheckAddU64(req.totalPayloadBytes, bytes, req.totalPayloadBytes)) {
                const Result<void> err =
                    SetTrailReject(outReject, GeometryRejectKind::IndexOverflow, ErrorCode::SizeOverflow,
                                   "strip payload count overflow", 105u);
                return Result<StripExtractionStats>::Failure(err.GetError());
            }
            if (!b.verts.IsEmpty()) {
                const Vec2 bMin = b.bounds.position;
                const Vec2 bMax = b.bounds.End();
                if (!hasBounds) {
                    minX = bMin.x;
                    minY = bMin.y;
                    maxX = bMax.x;
                    maxY = bMax.y;
                    hasBounds = true;
                } else {
                    if (bMin.x < minX) minX = bMin.x;
                    if (bMin.y < minY) minY = bMin.y;
                    if (bMax.x > maxX) maxX = bMax.x;
                    if (bMax.y > maxY) maxY = bMax.y;
                }
            }
        }

        const Result<uint64_t> tokRes = sink.BeginAtomicReservation(req, outReject);
        if (tokRes.IsErr()) {
            return Result<StripExtractionStats>::Failure(tokRes.GetError());
        }
        const uint64_t token = tokRes.Value();

        for (size_t i = 0u; i < m_batches.Size(); ++i) {
            const StagedBatch& b = m_batches[i];
            GeometrySegmentView view{};
            view.vertices = b.verts.AsSpan();
            view.indices16 = b.idx16.AsSpan();
            view.indices32 = b.idx32.AsSpan();
            view.indexFormat = b.format;
            view.bounds = b.bounds;
            view.meta = meta;
            view.segmentOrdinal = static_cast<uint32_t>(i);
            const Result<void> wr = sink.WriteReservedSegment(token, view);
            if (wr.IsErr()) {
                sink.CancelReservation(token);
                return Result<StripExtractionStats>::Failure(wr.GetError());
            }
        }

        const Result<void> cm = sink.CommitReservation(token);
        if (cm.IsErr()) {
            sink.CancelReservation(token);
            return Result<StripExtractionStats>::Failure(cm.GetError());
        }

        stats.batchCount = req.segmentCount;
        stats.totalVertices = req.totalVertices;
        stats.totalIndices = req.totalIndices16 + req.totalIndices32;
        stats.totalPayloadBytes = req.totalPayloadBytes;
        stats.bounds = hasBounds ? Rect2::FromMinMax(Vec2(minX, minY), Vec2(maxX, maxY)) : Rect2{};
        return Result<StripExtractionStats>::Success(stats);
    }

private:
    [[nodiscard]] bool CanFitQuadSectionsInCurrentBatch(size_t sections) const noexcept {
        if (m_batches.IsEmpty()) {
            return false;
        }
        const StagedBatch& b = m_batches[m_batches.Size() - 1u];
        const size_t curIdx = (m_format == rhi::IndexFormat::Uint16) ? b.idx16.Size() : b.idx32.Size();
        return (b.verts.Size() + sections * 2u <= m_maxVerts) && (curIdx + (sections - 1u) * 6u <= m_maxIndices);
    }

    [[nodiscard]] bool CanFitRaw(size_t extraVerts, size_t extraIndices) const noexcept {
        if (m_batches.IsEmpty()) {
            return false;
        }
        const StagedBatch& b = m_batches[m_batches.Size() - 1u];
        const size_t curIdx = (m_format == rhi::IndexFormat::Uint16) ? b.idx16.Size() : b.idx32.Size();
        return (b.verts.Size() + extraVerts <= m_maxVerts) && (curIdx + extraIndices <= m_maxIndices);
    }

    [[nodiscard]] Result<void> StartNewBatch(GeometryRejectInfo* outReject) noexcept {
        if (m_batches.Size() >= m_limits.maxBatchesPerSubmission) {
            return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfCapacity,
                                  "strip exceeds maxBatchesPerSubmission", 106u, 0u, m_batches.Size() + 1u,
                                  m_limits.maxBatchesPerSubmission);
        }
        if (!EnsureArraySpace(m_batches, 1u)) {
            return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                  "strip batch list allocation failed", 107u);
        }
        StagedBatch b{Array<Vertex2D>(m_allocator), Array<uint16_t>(m_allocator), Array<uint32_t>(m_allocator),
                      m_format, Rect2{}};
        (void)m_batches.TryPushBack(std::move(b));
        return Result<void>::Success();
    }

    void PushTriRaw(StagedBatch& b, uint32_t i0, uint32_t i1, uint32_t i2) noexcept {
        if (m_format == rhi::IndexFormat::Uint16) {
            (void)b.idx16.TryPushBack(static_cast<uint16_t>(i0));
            (void)b.idx16.TryPushBack(static_cast<uint16_t>(i1));
            (void)b.idx16.TryPushBack(static_cast<uint16_t>(i2));
        } else {
            (void)b.idx32.TryPushBack(i0);
            (void)b.idx32.TryPushBack(i1);
            (void)b.idx32.TryPushBack(i2);
        }
    }

    static void IncludeInBounds(StagedBatch& b, const Vertex2D& v) noexcept {
        if (b.verts.IsEmpty()) {
            b.bounds = Rect2(Vec2(v.x, v.y), Vec2(0.0f, 0.0f));
            return;
        }
        const Vec2 curMin = b.bounds.position;
        const Vec2 curMax = b.bounds.End();
        const float minX = v.x < curMin.x ? v.x : curMin.x;
        const float minY = v.y < curMin.y ? v.y : curMin.y;
        const float maxX = v.x > curMax.x ? v.x : curMax.x;
        const float maxY = v.y > curMax.y ? v.y : curMax.y;
        b.bounds = Rect2::FromMinMax(Vec2(minX, minY), Vec2(maxX, maxY));
    }

    AllocatorContext m_allocator{};
    GeometryBatchLimits m_limits{};
    rhi::IndexFormat m_format = rhi::IndexFormat::Uint16;
    uint32_t m_maxVerts = kDefaultMaxBatchVertices;
    uint32_t m_maxIndices = kDefaultMaxBatchIndices;
    Array<StagedBatch> m_batches;
};

struct InternalRunPoint {
    Vec2 pos{};
    double cumLen = 0.0;
    float halfWidth = 1.0f;
    uint32_t colorRGBA = 0xFFFFFFFFu;
};

[[nodiscard]] Vertex2D MakeStripVertex(Vec2 pos, uint32_t rgba, float u, float v, const Transform2D* postXform) noexcept {
    Vec2 finalPos = pos;
    if (postXform != nullptr) {
        finalPos = postXform->Apply(pos);
    }
    Vertex2D out{};
    out.x = finalPos.x;
    out.y = finalPos.y;
    out.colorRGBA = rgba;
    out.u = u;
    out.v = v;
    return out;
}

// Emit one continuous (no-break) polyline run into StripBatchAccumulator.
[[nodiscard]] Result<void> EmitContinuousPolylineRun(AllocatorContext allocator, StripBatchAccumulator& acc,
                                                     Span<const InternalRunPoint> rawPts, bool closed,
                                                     const StripStyle& style, const Transform2D* postXform,
                                                     double pixelScaleForRound, bool flipWinding,
                                                     GeometryRejectInfo* outReject) noexcept {
    if (rawPts.Size() < 2u) {
        return Result<void>::Success();
    }

    // Merge consecutive coincident points.
    Array<InternalRunPoint> pts(allocator);
    if (!pts.Reserve(rawPts.Size() + (closed ? 1u : 0u))) {
        return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                              "polyline cleaned point buffer allocation failed", 110u);
    }
    constexpr double kCoincidentEps = 1e-6;
    for (size_t i = 0u; i < rawPts.Size(); ++i) {
        if (pts.IsEmpty() || DistanceD(pts[pts.Size() - 1u].pos, rawPts[i].pos) > kCoincidentEps) {
            (void)pts.TryPushBack(rawPts[i]);
        }
    }
    if (closed && pts.Size() >= 2u && DistanceD(pts[0].pos, pts[pts.Size() - 1u].pos) <= kCoincidentEps) {
        pts.PopBack();
    }
    if (pts.Size() < 2u) {
        return Result<void>::Success();
    }
    if (closed && pts.Size() < 3u) {
        closed = false;
    }

    const size_t n = pts.Size();
    const size_t segCount = closed ? n : (n - 1u);

    // Recompute cumulative lengths along cleaned run & U coordinates.
    Array<double> cumLens(allocator);
    Array<double> uCoords(allocator);
    Array<Vec2> segDirs(allocator);
    Array<Vec2> segNorms(allocator);
    Array<double> segLens(allocator);
    if (!cumLens.Reserve(n + 1u) || !uCoords.Reserve(n + 1u) || !segDirs.Reserve(segCount) ||
        !segNorms.Reserve(segCount) || !segLens.Reserve(segCount)) {
        return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                              "polyline segment buffers allocation failed", 111u);
    }

    double totalLen = 0.0;
    (void)cumLens.TryPushBack(0.0);
    for (size_t i = 0u; i < segCount; ++i) {
        const Vec2 p0 = pts[i].pos;
        const Vec2 p1 = pts[(i + 1u) % n].pos;
        const double dx = static_cast<double>(p1.x) - static_cast<double>(p0.x);
        const double dy = static_cast<double>(p1.y) - static_cast<double>(p0.y);
        const double len = std::sqrt(dx * dx + dy * dy);
        totalLen += len;
        (void)segLens.TryPushBack(len);
        const Vec2 d = (len > 1e-9) ? Vec2(static_cast<float>(dx / len), static_cast<float>(dy / len)) : Vec2(1.0f, 0.0f);
        (void)segDirs.TryPushBack(d);
        // Normal n = (-d.y, d.x) per geometry.md §4.1.
        (void)segNorms.TryPushBack(Vec2(-d.y, d.x));
        if (i + 1u < n || closed) {
            (void)cumLens.TryPushBack(totalLen);
        }
    }

    // Compute U coordinates (continuous unwrapped for Tile, normalized [0..1] for Stretch).
    const double basePhase = style.uvPhaseOffset;
    double tilePeriod = static_cast<double>(style.tilePeriod);
    if (!(tilePeriod > 0.0)) {
        tilePeriod = 1.0;
    }
    const double minPhaseLen = basePhase + pts[0].cumLen;
    const double integerShift = (style.uvMode == StripUvMode::Tile) ? std::floor(minPhaseLen / tilePeriod) : 0.0;

    for (size_t i = 0u; i < cumLens.Size(); ++i) {
        double u = 0.0;
        if (style.uvMode == StripUvMode::Stretch) {
            u = (totalLen > 1e-9) ? (cumLens[i] / totalLen) : 0.0;
        } else {
            const double rawLen = (i < n ? pts[i].cumLen : (pts[0].cumLen + totalLen)) + basePhase;
            u = (rawLen / tilePeriod) - integerShift;
        }
        (void)uCoords.TryPushBack(u);
    }

    // Fast path: pure miter/bevel open strip with Butt caps and NO foldbacks or bevel splits can use
    // AppendQuadSectionRun directly (exact 2N vertices, 6(N-1) indices, exact 32,767-section split!).
    bool canUsePureSectionRun = !closed && (style.capStyle == StripCapStyle::Butt);
    Array<Vertex2D> leftRun(allocator);
    Array<Vertex2D> rightRun(allocator);

    if (canUsePureSectionRun) {
        // Check if every interior join is a clean Miter within miterLimit and non-foldback.
        for (size_t i = 1u; i + 1u < n; ++i) {
            const Vec2 d0 = segDirs[i - 1u];
            const Vec2 d1 = segDirs[i];
            const double turnDot = static_cast<double>(d0.x) * d1.x + static_cast<double>(d0.y) * d1.y;
            if (turnDot < -0.999) {
                canUsePureSectionRun = false;
                break;
            }
            if (style.joinStyle != StripJoinStyle::Miter) {
                // Only collinear points stay simple when Bevel/Round requested.
                if (turnDot < 0.999999) {
                    canUsePureSectionRun = false;
                    break;
                }
            } else {
                const Vec2 n0 = segNorms[i - 1u];
                const Vec2 n1 = segNorms[i];
                const double mx = static_cast<double>(n0.x) + static_cast<double>(n1.x);
                const double my = static_cast<double>(n0.y) + static_cast<double>(n1.y);
                const double mLen = std::sqrt(mx * mx + my * my);
                if (mLen < 1e-5) {
                    canUsePureSectionRun = false;
                    break;
                }
                const double denom = (mx / mLen) * n1.x + (my / mLen) * n1.y;
                if (std::fabs(denom) < 1e-4) {
                    canUsePureSectionRun = false;
                    break;
                }
                const double miterRatio = 1.0 / std::fabs(denom);
                if (miterRatio > static_cast<double>(style.miterLimit)) {
                    canUsePureSectionRun = false;
                    break;
                }
                // Check inner miter overshoot on very short adjacent segments.
                const double h = static_cast<double>(pts[i].halfWidth);
                const double cross = static_cast<double>(d0.x) * d1.y - static_cast<double>(d0.y) * d1.x;
                const double tanHalf = std::sqrt((1.0 - turnDot) / (1.0 + turnDot + 1e-12));
                const double inset = h * tanHalf;
                if (std::fabs(cross) > 1e-6 && (inset > segLens[i - 1u] || inset > segLens[i])) {
                    canUsePureSectionRun = false;
                    break;
                }
            }
        }
    }

    if (canUsePureSectionRun) {
        if (!leftRun.Reserve(n) || !rightRun.Reserve(n)) {
            return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                  "strip section run allocation failed", 112u);
        }
        for (size_t i = 0u; i < n; ++i) {
            const Vec2 p = pts[i].pos;
            const float h = pts[i].halfWidth;
            const float u = static_cast<float>(uCoords[i]);
            const uint32_t col = pts[i].colorRGBA;
            Vec2 pPlus{};
            Vec2 pMinus{};
            if (i == 0u) {
                pPlus = p + segNorms[0] * h;
                pMinus = p - segNorms[0] * h;
            } else if (i + 1u == n) {
                pPlus = p + segNorms[n - 2u] * h;
                pMinus = p - segNorms[n - 2u] * h;
            } else {
                const Vec2 n0 = segNorms[i - 1u];
                const Vec2 n1 = segNorms[i];
                const double mx = static_cast<double>(n0.x) + static_cast<double>(n1.x);
                const double my = static_cast<double>(n0.y) + static_cast<double>(n1.y);
                const double mLen = std::sqrt(mx * mx + my * my);
                const double ux = mx / mLen;
                const double uy = my / mLen;
                const double denom = ux * n1.x + uy * n1.y;
                const double r = static_cast<double>(h) / denom;
                pPlus = Vec2(static_cast<float>(p.x + ux * r), static_cast<float>(p.y + uy * r));
                pMinus = Vec2(static_cast<float>(p.x - ux * r), static_cast<float>(p.y - uy * r));
            }
            // V = 0 on +n side, V = 1 on -n side (geometry.md §4.1).
            (void)leftRun.TryPushBack(MakeStripVertex(pPlus, col, u, 0.0f, postXform));
            (void)rightRun.TryPushBack(MakeStripVertex(pMinus, col, u, 1.0f, postXform));
        }
        return acc.AppendQuadSectionRun(leftRun.AsSpan(), rightRun.AsSpan(), flipWinding, outReject);
    }

    // General path: handles Miter / Bevel / Round joins, near-180° foldback breaks,
    // inner miter clamp, Butt / Square / Round caps, and closed loops without caps.
    struct SegEndpoints {
        Vec2 startPlus{};
        Vec2 startMinus{};
        Vec2 endPlus{};
        Vec2 endMinus{};
        float uStart = 0.0f;
        float uEnd = 0.0f;
        uint32_t colStart = 0xFFFFFFFFu;
        uint32_t colEnd = 0xFFFFFFFFu;
    };
    Array<SegEndpoints> segs(allocator);
    if (!segs.Reserve(segCount)) {
        return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                              "strip segment endpoints allocation failed", 113u);
    }
    for (size_t i = 0u; i < segCount; ++i) {
        const size_t iNext = (i + 1u) % n;
        const Vec2 p0 = pts[i].pos;
        const Vec2 p1 = pts[iNext].pos;
        const Vec2 nrm = segNorms[i];
        const float h0 = pts[i].halfWidth;
        const float h1 = pts[iNext].halfWidth;
        SegEndpoints se{};
        se.startPlus = p0 + nrm * h0;
        se.startMinus = p0 - nrm * h0;
        se.endPlus = p1 + nrm * h1;
        se.endMinus = p1 - nrm * h1;
        se.uStart = static_cast<float>(uCoords[i]);
        se.uEnd = static_cast<float>(uCoords[i + 1u]);
        se.colStart = pts[i].colorRGBA;
        se.colEnd = pts[iNext].colorRGBA;
        (void)segs.TryPushBack(se);
    }

    // Adjust start/end caps for open polylines (Square extends along tangent by half-width).
    if (!closed && style.capStyle == StripCapStyle::Square) {
        const Vec2 ext0 = segDirs[0] * pts[0].halfWidth;
        segs[0].startPlus = segs[0].startPlus - ext0;
        segs[0].startMinus = segs[0].startMinus - ext0;
        const Vec2 ext1 = segDirs[segCount - 1u] * pts[n - 1u].halfWidth;
        segs[segCount - 1u].endPlus = segs[segCount - 1u].endPlus + ext1;
        segs[segCount - 1u].endMinus = segs[segCount - 1u].endMinus + ext1;
    }

    // Emit round start cap if requested (open polyline only).
    auto emitRoundCap = [&](Vec2 center, Vec2 dirOut, float halfW, float u, uint32_t col) noexcept -> Result<void> {
        const double radiusPx = static_cast<double>(halfW) * pixelScaleForRound;
        const uint32_t steps = ComputeArcSegments(radiusPx, kPiD, static_cast<double>(style.tolerancePx), 128u);
        const double baseAngle = std::atan2(static_cast<double>(dirOut.y), static_cast<double>(dirOut.x)) - kHalfPiD;
        Array<Vertex2D> rim(allocator);
        if (!rim.Reserve(steps + 1u)) {
            return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                  "round cap rim allocation failed", 114u);
        }
        for (uint32_t k = 0u; k <= steps; ++k) {
            const double ang = baseAngle + kPiD * (static_cast<double>(k) / static_cast<double>(steps));
            const Vec2 rp(center.x + static_cast<float>(std::cos(ang) * halfW),
                          center.y + static_cast<float>(std::sin(ang) * halfW));
            const float v = static_cast<float>(k) / static_cast<float>(steps);
            (void)rim.TryPushBack(MakeStripVertex(rp, col, u, v, postXform));
        }
        const Vertex2D cVert = MakeStripVertex(center, col, u, 0.5f, postXform);
        return acc.AppendFan(cVert, rim.AsSpan(), flipWinding, outReject);
    };

    if (!closed && style.capStyle == StripCapStyle::Round) {
        const Result<void> rc = emitRoundCap(pts[0].pos, -segDirs[0], pts[0].halfWidth,
                                             static_cast<float>(uCoords[0]), pts[0].colorRGBA);
        if (rc.IsErr()) {
            return rc;
        }
    }

    // Resolve joins between adjacent segments (prevSeg -> nextSeg) at vertex idx.
    const size_t joinCount = closed ? n : (n - 2u);
    struct DeferredJoinTri {
        Vertex2D a{};
        Vertex2D b{};
        Vertex2D c{};
    };
    Array<DeferredJoinTri> joinTris(allocator);

    for (size_t j = 0u; j < joinCount; ++j) {
        const size_t prevSeg = closed ? ((j + n - 1u) % n) : j;
        const size_t nextSeg = closed ? j : (j + 1u);
        const size_t vIdx = closed ? j : (j + 1u);

        const Vec2 p = pts[vIdx].pos;
        const float h = pts[vIdx].halfWidth;
        const uint32_t col = pts[vIdx].colorRGBA;
        const float uCorner = static_cast<float>(uCoords[vIdx]);

        const Vec2 d0 = segDirs[prevSeg];
        const Vec2 d1 = segDirs[nextSeg];
        const Vec2 n0 = segNorms[prevSeg];
        const Vec2 n1 = segNorms[nextSeg];

        const double dotDir = static_cast<double>(d0.x) * d1.x + static_cast<double>(d0.y) * d1.y;
        const double crossDir = static_cast<double>(d0.x) * d1.y - static_cast<double>(d0.y) * d1.x;

        // Near-180° foldback: break cleanly and leave both segments capped.
        if (dotDir < -0.999) {
            continue;
        }

        const double mx = static_cast<double>(n0.x) + static_cast<double>(n1.x);
        const double my = static_cast<double>(n0.y) + static_cast<double>(n1.y);
        const double mLen = std::sqrt(mx * mx + my * my);
        if (mLen < 1e-5) {
            continue;
        }
        const double ux = mx / mLen;
        const double uy = my / mLen;
        const double denom = ux * n1.x + uy * n1.y;
        if (std::fabs(denom) < 1e-4) {
            continue;
        }
        const double r = static_cast<double>(h) / denom;
        const Vec2 miterPlus(static_cast<float>(p.x + ux * r), static_cast<float>(p.y + uy * r));
        const Vec2 miterMinus(static_cast<float>(p.x - ux * r), static_cast<float>(p.y - uy * r));

        // Check if inner miter falls outside adjacent short segment.
        const double tanHalf = std::sqrt((1.0 - dotDir) / (1.0 + dotDir + 1e-12));
        const double inset = static_cast<double>(h) * tanHalf;
        const bool innerOvershoot =
            (std::fabs(crossDir) > 1e-6) && (inset > segLens[prevSeg] || inset > segLens[nextSeg]);

        // Determine outer side:
        // If crossDir > 0 (turn from d0 toward +n0), +n side is INNER, -n side is OUTER.
        // If crossDir < 0 (turn from d0 toward -n0), -n side is INNER, +n side is OUTER.
        const bool plusIsInner = (crossDir >= 0.0);

        const bool useMiter = (style.joinStyle == StripJoinStyle::Miter) &&
                              (std::fabs(r) <= static_cast<double>(style.miterLimit) * static_cast<double>(h)) &&
                              !innerOvershoot;

        if (useMiter) {
            segs[prevSeg].endPlus = miterPlus;
            segs[prevSeg].endMinus = miterMinus;
            segs[nextSeg].startPlus = miterPlus;
            segs[nextSeg].startMinus = miterMinus;
            continue;
        }

        // Inner side shares the miter intersection (if no overshoot), while outer side keeps both offset
        // endpoints and bridges via Bevel or Round arc fan (NO overlapping full rects!).
        Vec2 innerAnchor = p;
        if (!innerOvershoot) {
            if (plusIsInner) {
                innerAnchor = miterPlus;
                segs[prevSeg].endPlus = miterPlus;
                segs[nextSeg].startPlus = miterPlus;
            } else {
                innerAnchor = miterMinus;
                segs[prevSeg].endMinus = miterMinus;
                segs[nextSeg].startMinus = miterMinus;
            }
        }

        const Vec2 outer0 = plusIsInner ? segs[prevSeg].endMinus : segs[prevSeg].endPlus;
        const Vec2 outer1 = plusIsInner ? segs[nextSeg].startMinus : segs[nextSeg].startPlus;
        const float vInner = plusIsInner ? 0.0f : 1.0f;
        const float vOuter = plusIsInner ? 1.0f : 0.0f;

        if (style.joinStyle == StripJoinStyle::Round) {
            const Vec2 rad0 = outer0 - p;
            const Vec2 rad1 = outer1 - p;
            double a0 = std::atan2(static_cast<double>(rad0.y), static_cast<double>(rad0.x));
            double a1 = std::atan2(static_cast<double>(rad1.y), static_cast<double>(rad1.x));
            double sweep = a1 - a0;
            while (sweep > kPiD) sweep -= kTwoPiD;
            while (sweep < -kPiD) sweep += kTwoPiD;
            const double radiusPx = static_cast<double>(h) * pixelScaleForRound;
            const uint32_t steps =
                ComputeArcSegments(radiusPx, std::fabs(sweep), static_cast<double>(style.tolerancePx), 64u);
            Vec2 prevPt = outer0;
            for (uint32_t s = 1u; s <= steps; ++s) {
                const double f = static_cast<double>(s) / static_cast<double>(steps);
                const Vec2 curPt =
                    (s == steps)
                        ? outer1
                        : Vec2(p.x + static_cast<float>(std::cos(a0 + sweep * f) * h),
                               p.y + static_cast<float>(std::sin(a0 + sweep * f) * h));
                if (!EnsureArraySpace(joinTris, 1u)) {
                    return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                          "round join triangle allocation failed", 115u);
                }
                DeferredJoinTri tri{};
                tri.a = MakeStripVertex(innerAnchor, col, uCorner, vInner, postXform);
                if (plusIsInner) {
                    tri.b = MakeStripVertex(prevPt, col, uCorner, vOuter, postXform);
                    tri.c = MakeStripVertex(curPt, col, uCorner, vOuter, postXform);
                } else {
                    tri.b = MakeStripVertex(curPt, col, uCorner, vOuter, postXform);
                    tri.c = MakeStripVertex(prevPt, col, uCorner, vOuter, postXform);
                }
                (void)joinTris.TryPushBack(tri);
                prevPt = curPt;
            }
        } else {
            // Bevel triangle: positive signed area for both left (plusIsInner) and right (!plusIsInner) turns.
            if (!EnsureArraySpace(joinTris, 1u)) {
                return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                      "bevel join triangle allocation failed", 116u);
            }
            DeferredJoinTri tri{};
            tri.a = MakeStripVertex(innerAnchor, col, uCorner, vInner, postXform);
            if (plusIsInner) {
                tri.b = MakeStripVertex(outer0, col, uCorner, vOuter, postXform);
                tri.c = MakeStripVertex(outer1, col, uCorner, vOuter, postXform);
            } else {
                tri.b = MakeStripVertex(outer1, col, uCorner, vOuter, postXform);
                tri.c = MakeStripVertex(outer0, col, uCorner, vOuter, postXform);
            }
            (void)joinTris.TryPushBack(tri);
        }
    }

    // Emit all segment quads.
    for (size_t i = 0u; i < segs.Size(); ++i) {
        const SegEndpoints& se = segs[i];
        const Vertex2D v0 = MakeStripVertex(se.startPlus, se.colStart, se.uStart, 0.0f, postXform);
        const Vertex2D v1 = MakeStripVertex(se.startMinus, se.colStart, se.uStart, 1.0f, postXform);
        const Vertex2D v2 = MakeStripVertex(se.endMinus, se.colEnd, se.uEnd, 1.0f, postXform);
        const Vertex2D v3 = MakeStripVertex(se.endPlus, se.colEnd, se.uEnd, 0.0f, postXform);
        const Result<void> qr = acc.AppendQuad(v0, v1, v2, v3, flipWinding, outReject);
        if (qr.IsErr()) {
            return qr;
        }
    }

    // Emit join fill triangles (bevel / round).
    for (size_t i = 0u; i < joinTris.Size(); ++i) {
        const DeferredJoinTri& t = joinTris[i];
        const Result<void> tr = acc.AppendTriangle(t.a, t.b, t.c, flipWinding, outReject);
        if (tr.IsErr()) {
            return tr;
        }
    }

    // Emit round end cap if requested (open polyline only).
    if (!closed && style.capStyle == StripCapStyle::Round) {
        const Result<void> rc = emitRoundCap(pts[n - 1u].pos, segDirs[segCount - 1u], pts[n - 1u].halfWidth,
                                             static_cast<float>(uCoords[n - 1u]), pts[n - 1u].colorRGBA);
        if (rc.IsErr()) {
            return rc;
        }
    }

    return Result<void>::Success();
}

// Check whether two 2D segments (a0,a1) and (b0,b1) cross each other (dual-edge crossover detection).
[[nodiscard]] bool DualEdgeCrosses(Vec2 prevA, Vec2 prevB, Vec2 curA, Vec2 curB) noexcept {
    // Check orientation of edge vectors: if the quad (prevA, prevB, curB, curA) twists, segments (prevA->curA)
    // and (prevB->curB) intersect strictly, or endpoints swapped relative to the spine direction.
    const double e0x = static_cast<double>(prevB.x) - static_cast<double>(prevA.x);
    const double e0y = static_cast<double>(prevB.y) - static_cast<double>(prevA.y);
    const double e1x = static_cast<double>(curB.x) - static_cast<double>(curA.x);
    const double e1y = static_cast<double>(curB.y) - static_cast<double>(curA.y);
    const double len0 = std::sqrt(e0x * e0x + e0y * e0y);
    const double len1 = std::sqrt(e1x * e1x + e1y * e1y);
    if (len0 <= 1e-6 || len1 <= 1e-6) {
        return true; // Degenerate zero-width edge.
    }
    // Check segment intersection between (prevA -> curA) and (prevB -> curB).
    auto orient = [](Vec2 p, Vec2 q, Vec2 r) noexcept -> double {
        return (static_cast<double>(q.x) - p.x) * (static_cast<double>(r.y) - p.y) -
               (static_cast<double>(q.y) - p.y) * (static_cast<double>(r.x) - p.x);
    };
    const double o1 = orient(prevA, curA, prevB);
    const double o2 = orient(prevA, curA, curB);
    const double o3 = orient(prevB, curB, prevA);
    const double o4 = orient(prevB, curB, curA);
    if (((o1 > 0.0 && o2 < 0.0) || (o1 < 0.0 && o2 > 0.0)) &&
        ((o3 > 0.0 && o4 < 0.0) || (o3 < 0.0 && o4 > 0.0))) {
        return true;
    }
    // Also detect direct 180° flip of root/tip without crossing (dot < -0.5 with tiny center motion).
    const double dotEdges = (e0x * e1x + e0y * e1y) / (len0 * len1);
    if (dotEdges < -0.95) {
        return true;
    }
    return false;
}

} // namespace

float ScalarCurve::Evaluate(float t, float fallback) const noexcept {
    if (keyCount == 0u) {
        return fallback;
    }
    const uint32_t count = keyCount <= kMaxKeys ? keyCount : static_cast<uint32_t>(kMaxKeys);
    if (count == 1u || t <= keys[0].t) {
        return keys[0].value;
    }
    if (t >= keys[count - 1u].t) {
        return keys[count - 1u].value;
    }
    for (uint32_t i = 0u; i + 1u < count; ++i) {
        if (t >= keys[i].t && t <= keys[i + 1u].t) {
            const float span = keys[i + 1u].t - keys[i].t;
            if (!(span > 0.0f)) {
                return keys[i + 1u].value;
            }
            const float f = (t - keys[i].t) / span;
            return keys[i].value + (keys[i + 1u].value - keys[i].value) * f;
        }
    }
    return keys[count - 1u].value;
}

// ---- TrailHistory2D --------------------------------------------------------

Result<void> TrailHistory2D::Initialize(AllocatorContext allocator, const TrailConfig& config, uint32_t slotId,
                                        uint32_t instanceGeneration, GeometryRejectInfo* outReject) noexcept {
    if (!allocator.IsValid()) {
        return SetTrailReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                              "invalid allocator for TrailHistory2D", 1u);
    }
    if (config.maxPoints < 2u || config.maxSubstepsPerStep == 0u) {
        return SetTrailReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                              "TrailConfig maxPoints must be >= 2 and maxSubstepsPerStep >= 1", 2u);
    }
    if (!IsFiniteDouble(config.pointLifetime) || !(config.pointLifetime > 0.0)) {
        return SetTrailReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                              "TrailConfig pointLifetime must be finite and positive", 3u);
    }
    if (config.samplingMode == TrailSamplingMode::Equidistant &&
        (!IsFiniteDouble(config.spacing) || !(config.spacing > 0.0))) {
        return SetTrailReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                              "equidistant sampling requires positive finite spacing", 4u);
    }
    if (config.samplingMode == TrailSamplingMode::Threshold &&
        (!IsFiniteDouble(config.minDistance) || config.minDistance < 0.0)) {
        return SetTrailReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                              "threshold sampling requires non-negative finite minDistance", 5u);
    }
    if (!IsFiniteDouble(config.maxSpeed) || config.maxSpeed < 0.0) {
        return SetTrailReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                              "maxSpeed must be non-negative and finite", 6u);
    }

    Array<TrailPointRecord> ring(allocator);
    if (!ring.Reserve(config.maxPoints)) {
        return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                              "trail ring allocation failed", 7u);
    }
    for (uint32_t i = 0u; i < config.maxPoints; ++i) {
        (void)ring.TryPushBack(TrailPointRecord{});
    }

    m_allocator = allocator;
    m_config = config;
    m_ring = std::move(ring);
    m_slotId = slotId;
    m_instanceGeneration = instanceGeneration;
    m_head = 0u;
    m_count = 0u;
    m_capacity = config.maxPoints;
    m_lastStepSeq = 0u;
    m_hasLastStepSeq = false;
    m_lastTime = 0.0;
    m_hasLastTime = false;
    m_carryDistance = 0.0;
    m_hasPrevRaw = false;
    m_widthScaleFactor = 1.0;
    m_activeSegmentCumLen = 0.0;
    m_emitting = true;
    m_paused = false;
    m_detachPending = false;
    m_sampleCount = 0u;
    m_evictedCount = 0u;
    m_initialized = true;
    return Result<void>::Success();
}

void TrailHistory2D::ReuseSlot(uint32_t newInstanceGeneration) noexcept {
    m_instanceGeneration = newInstanceGeneration;
    Clear();
    m_hasLastStepSeq = false;
    m_lastStepSeq = 0u;
    m_hasLastTime = false;
    m_lastTime = 0.0;
    m_emitting = true;
    m_paused = false;
    m_widthScaleFactor = 1.0;
    m_sampleCount = 0u;
    m_evictedCount = 0u;
}

void TrailHistory2D::Clear() noexcept {
    m_head = 0u;
    m_count = 0u;
    m_carryDistance = 0.0;
    m_hasPrevRaw = false;
    m_activeSegmentCumLen = 0.0;
    m_detachPending = false;
}

void TrailHistory2D::SetEmitting(bool emitting) noexcept {
    m_emitting = emitting;
    if (!emitting && m_config.stopPolicy == TrailStopPolicy::ImmediateClear) {
        Clear();
    }
}

void TrailHistory2D::SetPaused(bool paused, bool detachOnResume) noexcept {
    if (m_paused && !paused && detachOnResume) {
        Detach();
    }
    m_paused = paused;
}

void TrailHistory2D::Detach() noexcept {
    m_carryDistance = 0.0;
    m_hasPrevRaw = false;
    m_activeSegmentCumLen = 0.0;
    m_detachPending = true;
}

Result<void> TrailHistory2D::DetachFromLocalParent(const Transform2D& lastValidWorldMatrix, bool requireExactAppearance,
                                                   GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetTrailReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                              "TrailHistory2D not initialized", 10u);
    }
    if (!IsFiniteTransform2D(lastValidWorldMatrix)) {
        return SetTrailReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                              "non-finite parent world matrix", 11u);
    }
    if (m_config.space == CoordinateSpace2D::World) {
        return Result<void>::Success();
    }

    Transform2D inv{};
    if (!lastValidWorldMatrix.TryInverse(inv) && requireExactAppearance) {
        return SetTrailReject(outReject, GeometryRejectKind::SingularTransform, ErrorCode::SingularMatrix,
                              "cannot detach local trail with singular parent transform when exact appearance required",
                              12u);
    }

    // Validate all transformed coordinates BEFORE mutating state.
    const double scaleRef = MaxSingularValue2x2(lastValidWorldMatrix);
    if (!IsFiniteDouble(scaleRef)) {
        return SetTrailReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                              "non-finite width scale on detach", 13u);
    }
    for (uint32_t j = 0u; j < m_count; ++j) {
        const TrailPointRecord& rec = m_ring[(m_head + j) % m_capacity];
        if (!lastValidWorldMatrix.Apply(rec.posA).IsFinite() ||
            (m_config.dualEdge && !lastValidWorldMatrix.Apply(rec.posB).IsFinite())) {
            return SetTrailReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                  "transformed trail history point is non-finite", 14u, j);
        }
    }
    if (m_hasPrevRaw) {
        if (!lastValidWorldMatrix.Apply(m_prevRawA).IsFinite() ||
            (m_config.dualEdge && !lastValidWorldMatrix.Apply(m_prevRawB).IsFinite())) {
            return SetTrailReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                  "transformed previous raw sample is non-finite", 15u);
        }
    }

    // Commit conversion of entire history, previous raw sample, and width reference.
    for (uint32_t j = 0u; j < m_count; ++j) {
        TrailPointRecord& rec = m_ring[(m_head + j) % m_capacity];
        rec.posA = lastValidWorldMatrix.Apply(rec.posA);
        if (m_config.dualEdge) {
            rec.posB = lastValidWorldMatrix.Apply(rec.posB);
        }
        rec.cumulativeLength *= scaleRef;
    }
    if (m_hasPrevRaw) {
        m_prevRawA = lastValidWorldMatrix.Apply(m_prevRawA);
        if (m_config.dualEdge) {
            m_prevRawB = lastValidWorldMatrix.Apply(m_prevRawB);
        }
    }
    m_carryDistance *= scaleRef;
    m_activeSegmentCumLen *= scaleRef;
    m_widthScaleFactor *= scaleRef;
    m_config.space = CoordinateSpace2D::World;
    return Result<void>::Success();
}

const TrailPointRecord& TrailHistory2D::PointAt(uint32_t logicalIndex) const noexcept {
    return m_ring[(m_head + logicalIndex) % m_capacity];
}

Result<void> TrailHistory2D::StepSample(uint64_t stepSeq, double nowTime, Vec2 posA, Vec2 posB, uint32_t colorRGBA,
                                        bool hasExplicitColor, float widthOverride, uint64_t sourceBirthSeq,
                                        GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetTrailReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                              "TrailHistory2D not initialized", 20u);
    }
    // Deduplicate same stepSeq for this instance generation (multi-viewport / redraw safety).
    if (m_hasLastStepSeq && stepSeq == m_lastStepSeq) {
        return Result<void>::Success();
    }
    if (m_hasLastStepSeq && stepSeq < m_lastStepSeq) {
        return SetTrailReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                              "trail stepSeq must be monotonically non-decreasing", 21u);
    }
    if (!IsFiniteDouble(nowTime) || !posA.IsFinite() || (m_config.dualEdge && !posB.IsFinite()) ||
        !IsFiniteFloat(widthOverride) || widthOverride < 0.0f) {
        return SetTrailReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                              "non-finite or invalid trail sample input", 22u);
    }
    if (m_paused) {
        // Paused freezes point aging and does not write points.
        return Result<void>::Success();
    }
    if (m_hasLastTime && nowTime < m_lastTime) {
        return SetTrailReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                              "trail time must be monotonically non-decreasing", 23u);
    }

    // Validate speed limit if configured and a previous sample exists.
    if (m_emitting && m_hasPrevRaw && !m_detachPending && m_config.maxSpeed > 0.0) {
        const double dt = nowTime - m_prevRawTime;
        const double distA = DistanceD(m_prevRawA, posA);
        const double distB = m_config.dualEdge ? DistanceD(m_prevRawB, posB) : 0.0;
        const double d = distA > distB ? distA : distB;
        if (dt > 0.0 && (d / dt) > m_config.maxSpeed) {
            return SetTrailReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                  "trail sample exceeded maxSpeed", 24u);
        }
        if (dt == 0.0 && d > 0.0) {
            return SetTrailReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                  "non-zero displacement in zero dt exceeded maxSpeed", 25u);
        }
    }

    // Phase 1: compute aging candidate (head & count after expiring nowTime - born >= life).
    uint32_t candHead = m_head;
    uint32_t candCount = m_count;
    while (candCount > 0u) {
        const TrailPointRecord& oldest = m_ring[candHead];
        if ((nowTime - oldest.bornTime) >= m_config.pointLifetime) {
            candHead = (candHead + 1u) % m_capacity;
            --candCount;
        } else {
            break;
        }
    }

    // If not emitting, commit aging result only.
    if (!m_emitting) {
        m_head = candHead;
        m_count = candCount;
        m_lastStepSeq = stepSeq;
        m_hasLastStepSeq = true;
        m_lastTime = nowTime;
        m_hasLastTime = true;
        ++m_sampleCount;
        return Result<void>::Success();
    }

    // Phase 2: prepare candidate new points BEFORE mutating ring!
    Array<TrailPointRecord> toAppend(m_allocator);
    double nextCarry = m_carryDistance;
    double nextCumLen = m_activeSegmentCumLen;
    bool nextDetachPending = m_detachPending;

    const bool isNewSegment = !m_hasPrevRaw || m_detachPending;

    if (isNewSegment) {
        if (!toAppend.Reserve(1u)) {
            return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                  "candidate trail point allocation failed", 26u);
        }
        TrailPointRecord rec{};
        rec.posA = posA;
        rec.posB = posB;
        rec.bornTime = nowTime;
        rec.cumulativeLength = 0.0;
        rec.widthOverride = widthOverride;
        rec.colorRGBA = colorRGBA;
        rec.sourceBirthSeq = sourceBirthSeq;
        rec.hasExplicitColor = hasExplicitColor;
        rec.breakBefore = (candCount > 0u); // explicit disconnect from any surviving old segment
        (void)toAppend.TryPushBack(rec);
        nextCarry = 0.0;
        nextCumLen = 0.0;
        nextDetachPending = false;
    } else if (m_config.samplingMode == TrailSamplingMode::Threshold) {
        // Compare distance to last surviving recorded point (or previous raw if ring emptied by aging).
        Vec2 refA = m_prevRawA;
        Vec2 refB = m_prevRawB;
        if (candCount > 0u) {
            const TrailPointRecord& newest = m_ring[(candHead + candCount - 1u) % m_capacity];
            refA = newest.posA;
            refB = newest.posB;
        }
        const double distA = DistanceD(refA, posA);
        const double distB = m_config.dualEdge ? DistanceD(refB, posB) : 0.0;
        const double d = distA > distB ? distA : distB;

        // Even with minDistance == 0, coincident point is skipped (geometry.md §3.1).
        if (d > 0.0 && d >= m_config.minDistance) {
            if (!toAppend.Reserve(1u)) {
                return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                      "candidate trail point allocation failed", 27u);
            }
            nextCumLen += d;
            TrailPointRecord rec{};
            rec.posA = posA;
            rec.posB = posB;
            rec.bornTime = nowTime;
            rec.cumulativeLength = nextCumLen;
            rec.widthOverride = widthOverride;
            rec.colorRGBA = colorRGBA;
            rec.sourceBirthSeq = sourceBirthSeq;
            rec.hasExplicitColor = hasExplicitColor;
            rec.breakBefore = false;
            (void)toAppend.TryPushBack(rec);
        }
    } else {
        // Equidistant mode (exact algorithm from geometry.md §3.1).
        const double distA = DistanceD(m_prevRawA, posA);
        const double distB = m_config.dualEdge ? DistanceD(m_prevRawB, posB) : 0.0;
        const double d = distA > distB ? distA : distB;

        if (d > 0.0) {
            const double totalDist = nextCarry + d;
            const double rawCount = std::floor(totalDist / m_config.spacing);
            if (!IsFiniteDouble(rawCount) || rawCount < 0.0 ||
                rawCount > static_cast<double>(m_config.maxSubstepsPerStep)) {
                return SetTrailReject(outReject, GeometryRejectKind::QuotaExceeded, ErrorCode::QuotaExceeded,
                                      "equidistant trail resampling exceeded maxSubstepsPerStep", 28u, 0u,
                                      rawCount > 0.0 ? static_cast<uint64_t>(rawCount) : 0u,
                                      m_config.maxSubstepsPerStep);
            }
            const uint32_t subCount = static_cast<uint32_t>(rawCount);
            if (subCount > 0u && !toAppend.Reserve(subCount)) {
                return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                      "candidate equidistant points allocation failed", 29u);
            }

            for (uint32_t k = 1u; k <= subCount; ++k) {
                const double distAlong = static_cast<double>(k) * m_config.spacing - nextCarry;
                const double f = distAlong / d;
                const double t = m_prevRawTime + (nowTime - m_prevRawTime) * f;
                nextCumLen += m_config.spacing;
                if ((nowTime - t) < m_config.pointLifetime) {
                    TrailPointRecord rec{};
                    rec.posA = LerpVec2D(m_prevRawA, posA, f);
                    rec.posB = m_config.dualEdge ? LerpVec2D(m_prevRawB, posB, f) : Vec2{};
                    rec.bornTime = t;
                    rec.cumulativeLength = nextCumLen;
                    rec.widthOverride = widthOverride;
                    rec.colorRGBA = colorRGBA;
                    rec.sourceBirthSeq = sourceBirthSeq;
                    rec.hasExplicitColor = hasExplicitColor;
                    rec.breakBefore = false;
                    (void)toAppend.TryPushBack(rec);
                }
            }

            nextCarry = totalDist - static_cast<double>(subCount) * m_config.spacing;
            // Normalize carry into [0, spacing) tolerating rounding noise.
            if (nextCarry < 0.0 && nextCarry > -1e-12) {
                nextCarry = 0.0;
            } else if (nextCarry >= m_config.spacing) {
                nextCarry = std::fmod(nextCarry, m_config.spacing);
            }
        }
    }

    // Phase 3: check ring capacity BEFORE mutating ring!
    const uint32_t appendCount = static_cast<uint32_t>(toAppend.Size());
    if (m_config.overflowPolicy == TrailOverflowPolicy::StrictReject) {
        if (candCount + appendCount > m_capacity) {
            return SetTrailReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfCapacity,
                                  "trail ring capacity exceeded under StrictReject policy", 30u, 0u,
                                  static_cast<uint64_t>(candCount) + appendCount, m_capacity);
        }
    }

    // Phase 4: atomic commit of ring head, count, evicted count, carry, raw sample, stepSeq.
    uint32_t finalHead = candHead;
    uint32_t finalCount = candCount;
    uint64_t newlyEvicted = 0u;

    for (uint32_t i = 0u; i < appendCount; ++i) {
        if (finalCount == m_capacity) {
            // RollingWindow: evict oldest surviving point.
            finalHead = (finalHead + 1u) % m_capacity;
            --finalCount;
            ++newlyEvicted;
        }
        const uint32_t writePos = (finalHead + finalCount) % m_capacity;
        m_ring[writePos] = toAppend[i];
        ++finalCount;
    }

    m_head = finalHead;
    m_count = finalCount;
    m_evictedCount += newlyEvicted;
    m_carryDistance = nextCarry;
    m_activeSegmentCumLen = nextCumLen;
    m_detachPending = nextDetachPending;
    m_prevRawA = posA;
    m_prevRawB = posB;
    m_prevRawTime = nowTime;
    m_hasPrevRaw = true;
    m_lastStepSeq = stepSeq;
    m_hasLastStepSeq = true;
    m_lastTime = nowTime;
    m_hasLastTime = true;
    ++m_sampleCount;
    return Result<void>::Success();
}

Result<StripExtractionStats> TrailHistory2D::ExtractToSink(
    IGeometryReservationSink& sink, double evalTime, const StripStyle& style, const Transform2D& localToWorld,
    const Transform2D& worldToTarget, float ancestorOpacity, const GeometrySubmitMeta& meta,
    const GeometryBatchLimits& limits, const TrailTempHeadSample* tempHead,
    GeometryRejectInfo* outReject) const noexcept {
    if (!m_initialized) {
        const Result<void> err = SetTrailReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                                "TrailHistory2D not initialized", 40u);
        return Result<StripExtractionStats>::Failure(err.GetError());
    }
    if (!IsFiniteDouble(evalTime) || !IsFiniteTransform2D(localToWorld) || !IsFiniteTransform2D(worldToTarget) ||
        !IsFiniteFloat(ancestorOpacity)) {
        const Result<void> err = SetTrailReject(outReject, GeometryRejectKind::NonFiniteValue,
                                                ErrorCode::InvalidArgument, "non-finite trail extraction arguments",
                                                41u);
        return Result<StripExtractionStats>::Failure(err.GetError());
    }

    const bool hasTemp = (tempHead != nullptr && tempHead->enabled);
    const uint32_t totalPts = m_count + (hasTemp ? 1u : 0u);
    if (totalPts < 2u) {
        return Result<StripExtractionStats>::Success(StripExtractionStats{});
    }

    const Transform2D effectiveLocalToWorld =
        (m_config.space == CoordinateSpace2D::Local) ? localToWorld : Transform2D::Identity();

    if (m_config.dualEdge) {
        Array<DualEdgePoint> dualPts(m_allocator);
        if (!dualPts.Reserve(totalPts)) {
            return Result<StripExtractionStats>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Strip"),
                                                               StringView("dual-edge staging allocation failed"), 42u});
        }
        for (uint32_t i = 0u; i < m_count; ++i) {
            const TrailPointRecord& rec = PointAt(i);
            const float normAge =
                static_cast<float>((evalTime - rec.bornTime) / m_config.pointLifetime);
            const float clampedAge = normAge < 0.0f ? 0.0f : (normAge > 1.0f ? 1.0f : normAge);
            uint32_t col = rec.hasExplicitColor
                               ? rec.colorRGBA
                               : LerpRGBA8(style.colorStartRGBA, style.colorEndRGBA, clampedAge);
            if (style.ageAlphaCurve.keyCount > 0u) {
                col = ApplyColorOpacity(col, style.ageAlphaCurve.Evaluate(clampedAge, 1.0f), style.premultipliedColor);
            }
            DualEdgePoint dp{};
            dp.edgeA = rec.posA;
            dp.edgeB = rec.posB;
            dp.colorRGBA = col;
            dp.hasExplicitColor = true;
            dp.breakBefore = rec.breakBefore;
            (void)dualPts.TryPushBack(dp);
        }
        if (hasTemp) {
            DualEdgePoint dp{};
            dp.edgeA = tempHead->posA;
            dp.edgeB = tempHead->posB;
            dp.colorRGBA = tempHead->hasExplicitColor ? tempHead->colorRGBA : style.colorStartRGBA;
            dp.hasExplicitColor = true;
            dp.breakBefore = m_detachPending;
            (void)dualPts.TryPushBack(dp);
        }
        return StripMeshGenerator2D::ExtractDualEdgeStrip(m_allocator, sink, dualPts.AsSpan(), style,
                                                          effectiveLocalToWorld, worldToTarget, ancestorOpacity, meta,
                                                          limits, outReject);
    }

    // Single-edge trail -> convert to PolylinePoints with age-evaluated width & color and pass through shared generator.
    Array<PolylinePoint> polyPts(m_allocator);
    if (!polyPts.Reserve(totalPts)) {
        return Result<StripExtractionStats>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Strip"),
                                                           StringView("trail polyline staging allocation failed"), 43u});
    }
    for (uint32_t i = 0u; i < m_count; ++i) {
        const TrailPointRecord& rec = PointAt(i);
        const float normAge = static_cast<float>((evalTime - rec.bornTime) / m_config.pointLifetime);
        const float clampedAge = normAge < 0.0f ? 0.0f : (normAge > 1.0f ? 1.0f : normAge);

        float widthScale = static_cast<float>(m_widthScaleFactor);
        if (rec.widthOverride > 0.0f && style.widthStart > 0.0f) {
            widthScale *= (rec.widthOverride / style.widthStart);
        }
        if (style.ageWidthCurve.keyCount > 0u) {
            widthScale *= style.ageWidthCurve.Evaluate(clampedAge, 1.0f);
        }
        uint32_t col = rec.hasExplicitColor
                           ? rec.colorRGBA
                           : LerpRGBA8(style.colorStartRGBA, style.colorEndRGBA, clampedAge);
        if (style.ageAlphaCurve.keyCount > 0u) {
            col = ApplyColorOpacity(col, style.ageAlphaCurve.Evaluate(clampedAge, 1.0f), style.premultipliedColor);
        }

        PolylinePoint pp{};
        pp.position = rec.posA;
        pp.widthScale = widthScale;
        pp.colorRGBA = col;
        pp.hasExplicitColor = true;
        pp.breakBefore = rec.breakBefore;
        (void)polyPts.TryPushBack(pp);
    }
    if (hasTemp) {
        PolylinePoint pp{};
        pp.position = tempHead->posA;
        pp.widthScale = static_cast<float>(m_widthScaleFactor);
        pp.colorRGBA = tempHead->hasExplicitColor ? tempHead->colorRGBA : style.colorStartRGBA;
        pp.hasExplicitColor = true;
        pp.breakBefore = m_detachPending;
        (void)polyPts.TryPushBack(pp);
    }

    // Preserve continuous UV phase across expired points by seeding phase from oldest surviving point's cumulativeLength.
    StripStyle effectiveStyle = style;
    effectiveStyle.closed = false;
    if (m_count > 0u) {
        effectiveStyle.uvPhaseOffset = style.uvPhaseOffset + PointAt(0u).cumulativeLength;
    }

    return StripMeshGenerator2D::ExtractPolyline(m_allocator, sink, polyPts.AsSpan(), effectiveStyle,
                                                 effectiveLocalToWorld, worldToTarget, ancestorOpacity, meta, limits,
                                                 outReject);
}

// ---- StripMeshGenerator2D --------------------------------------------------

Result<void> StripMeshGenerator2D::SimplifyPolyline(AllocatorContext allocator, Span<const PolylinePoint> input,
                                                    float maxDeviation, Array<PolylinePoint>& outSimplified) noexcept {
    if (!allocator.IsValid() || !IsFiniteFloat(maxDeviation) || maxDeviation < 0.0f) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Geometry.Strip"),
                                           StringView("invalid polyline simplification arguments"), 50u});
    }
    outSimplified.Clear();
    if (input.Size() <= 2u) {
        if (!outSimplified.Reserve(input.Size())) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Strip"),
                                               StringView("simplify output reserve failed"), 51u});
        }
        for (size_t i = 0u; i < input.Size(); ++i) {
            (void)outSimplified.TryPushBack(input[i]);
        }
        return Result<void>::Success();
    }

    Array<uint8_t> keep(allocator);
    if (!keep.Reserve(input.Size())) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Strip"),
                                           StringView("simplify keep-mask reserve failed"), 52u});
    }
    for (size_t i = 0u; i < input.Size(); ++i) {
        const bool fixed = (i == 0u || i + 1u == input.Size() || input[i].isKeypoint || input[i].breakBefore ||
                            (i + 1u < input.Size() && input[i + 1u].breakBefore));
        (void)keep.TryPushBack(fixed ? 1u : 0u);
    }

    struct Range {
        size_t a = 0u;
        size_t b = 0u;
    };
    Array<Range> stack(allocator);
    if (!stack.Reserve(64u)) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Strip"),
                                           StringView("simplify stack reserve failed"), 53u});
    }

    // Push intervals split by fixed keypoints / break markers.
    size_t segStart = 0u;
    for (size_t i = 1u; i < input.Size(); ++i) {
        if (keep[i] != 0u) {
            if (!input[i].breakBefore && i > segStart + 1u) {
                if (!EnsureArraySpace(stack, 1u)) {
                    return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Strip"),
                                                       StringView("simplify stack grow failed"), 54u});
                }
                (void)stack.TryPushBack(Range{segStart, i});
            }
            segStart = i;
        }
    }

    const double maxDevSq = static_cast<double>(maxDeviation) * static_cast<double>(maxDeviation);
    while (!stack.IsEmpty()) {
        const Range r = stack[stack.Size() - 1u];
        stack.PopBack();
        if (r.b <= r.a + 1u) {
            continue;
        }
        const Vec2 pA = input[r.a].position;
        const Vec2 pB = input[r.b].position;
        const double abx = static_cast<double>(pB.x) - pA.x;
        const double aby = static_cast<double>(pB.y) - pA.y;
        const double abLenSq = abx * abx + aby * aby;

        size_t farthestIdx = r.a;
        double maxDistSq = -1.0;
        for (size_t i = r.a + 1u; i < r.b; ++i) {
            const Vec2 p = input[i].position;
            const double apx = static_cast<double>(p.x) - pA.x;
            const double apy = static_cast<double>(p.y) - pA.y;
            double distSq = 0.0;
            if (abLenSq <= 1e-12) {
                distSq = apx * apx + apy * apy;
            } else {
                double t = (apx * abx + apy * aby) / abLenSq;
                if (t < 0.0) t = 0.0;
                if (t > 1.0) t = 1.0;
                const double cx = pA.x + abx * t;
                const double cy = pA.y + aby * t;
                const double dx = static_cast<double>(p.x) - cx;
                const double dy = static_cast<double>(p.y) - cy;
                distSq = dx * dx + dy * dy;
            }
            if (distSq > maxDistSq) {
                maxDistSq = distSq;
                farthestIdx = i;
            }
        }

        if (maxDistSq > maxDevSq) {
            keep[farthestIdx] = 1u;
            if (!EnsureArraySpace(stack, 2u)) {
                return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Strip"),
                                                   StringView("simplify stack grow failed"), 55u});
            }
            (void)stack.TryPushBack(Range{r.a, farthestIdx});
            (void)stack.TryPushBack(Range{farthestIdx, r.b});
        }
    }

    size_t keptCount = 0u;
    for (size_t i = 0u; i < keep.Size(); ++i) {
        if (keep[i] != 0u) ++keptCount;
    }
    if (!outSimplified.Reserve(keptCount)) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Strip"),
                                           StringView("simplify output reserve failed"), 56u});
    }
    for (size_t i = 0u; i < input.Size(); ++i) {
        if (keep[i] != 0u) {
            (void)outSimplified.TryPushBack(input[i]);
        }
    }
    return Result<void>::Success();
}

Result<StripExtractionStats> StripMeshGenerator2D::ExtractPolyline(
    AllocatorContext allocator, IGeometryReservationSink& sink, Span<const PolylinePoint> points,
    const StripStyle& style, const Transform2D& localToWorld, const Transform2D& worldToTarget, float ancestorOpacity,
    const GeometrySubmitMeta& meta, const GeometryBatchLimits& limits, GeometryRejectInfo* outReject) noexcept {
    if (!allocator.IsValid() || !IsFiniteTransform2D(localToWorld) || !IsFiniteTransform2D(worldToTarget) ||
        !IsFiniteFloat(ancestorOpacity)) {
        const Result<void> err = SetTrailReject(outReject, GeometryRejectKind::NonFiniteValue,
                                                ErrorCode::InvalidArgument, "invalid ExtractPolyline arguments", 60u);
        return Result<StripExtractionStats>::Failure(err.GetError());
    }
    if (!IsFiniteFloat(style.widthStart) || !IsFiniteFloat(style.widthEnd) || style.widthStart < 0.0f ||
        style.widthEnd < 0.0f || !IsFiniteFloat(style.miterLimit) || style.miterLimit < 1.0f ||
        !IsFiniteFloat(style.tolerancePx) || !(style.tolerancePx > 0.0f)) {
        const Result<void> err = SetTrailReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                                "invalid StripStyle parameters", 61u);
        return Result<StripExtractionStats>::Failure(err.GetError());
    }
    if (style.uvMode == StripUvMode::Tile && (!IsFiniteFloat(style.tilePeriod) || !(style.tilePeriod > 0.0f))) {
        const Result<void> err = SetTrailReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                                "tile UV mode requires positive tilePeriod", 62u);
        return Result<StripExtractionStats>::Failure(err.GetError());
    }
    if (points.Size() < 2u) {
        return Result<StripExtractionStats>::Success(StripExtractionStats{});
    }

    // Validate pixel-width projection contract (geometry.md §4.1).
    const Transform2D localToTarget = worldToTarget.Compose(localToWorld);
    if (style.widthSpace == StripWidthSpace::TargetPixels) {
        Transform2D invCheck{};
        if (!worldToTarget.TryInverse(invCheck)) {
            const Result<void> err =
                SetTrailReject(outReject, GeometryRejectKind::SingularTransform, ErrorCode::SingularMatrix,
                               "singular target projection rejected for TargetPixels width mode", 63u);
            return Result<StripExtractionStats>::Failure(err.GetError());
        }
    }

    const bool expandInTarget = (style.widthSpace == StripWidthSpace::TargetPixels);
    const Transform2D expandTransform = expandInTarget ? localToTarget : localToWorld;
    const Transform2D* postXform = expandInTarget ? nullptr : &worldToTarget;
    const bool flipWinding = expandInTarget ? false : (worldToTarget.Determinant() < 0.0f);
    const double pixelScaleForRound = expandInTarget ? 1.0 : MaxSingularValue2x2(worldToTarget);

    for (size_t i = 0u; i < points.Size(); ++i) {
        if (!points[i].position.IsFinite() || !IsFiniteFloat(points[i].widthScale) || points[i].widthScale < 0.0f) {
            const Result<void> err = SetTrailReject(outReject, GeometryRejectKind::NonFiniteValue,
                                                    ErrorCode::InvalidArgument, "non-finite polyline point", 64u,
                                                    static_cast<uint32_t>(i));
            return Result<StripExtractionStats>::Failure(err.GetError());
        }
    }

    StripBatchAccumulator acc(allocator, limits);
    Array<InternalRunPoint> run(allocator);

    size_t idx = 0u;
    while (idx < points.Size()) {
        run.Clear();
        size_t runEnd = idx + 1u;
        while (runEnd < points.Size() && !points[runEnd].breakBefore) {
            ++runEnd;
        }
        const size_t runLen = runEnd - idx;
        if (runLen >= 2u) {
            if (!run.Reserve(runLen)) {
                return Result<StripExtractionStats>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Strip"),
                                                                   StringView("polyline run staging failed"), 65u});
            }
            // Precompute arc length along this run for width/color interpolation.
            double totalRunLen = 0.0;
            Vec2 prevP = expandTransform.Apply(points[idx].position);
            for (size_t k = 0u; k < runLen; ++k) {
                const Vec2 curP = expandTransform.Apply(points[idx + k].position);
                if (!curP.IsFinite()) {
                    const Result<void> err =
                        SetTrailReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                       "transformed polyline point is non-finite", 66u,
                                       static_cast<uint32_t>(idx + k));
                    return Result<StripExtractionStats>::Failure(err.GetError());
                }
                if (k > 0u) {
                    totalRunLen += DistanceD(prevP, curP);
                }
                InternalRunPoint rp{};
                rp.pos = curP;
                rp.cumLen = totalRunLen;
                (void)run.TryPushBack(rp);
                prevP = curP;
            }
            for (size_t k = 0u; k < runLen; ++k) {
                const float normT = totalRunLen > 1e-9 ? static_cast<float>(run[k].cumLen / totalRunLen)
                                                       : static_cast<float>(k) / static_cast<float>(runLen - 1u);
                const float baseW = style.widthStart + (style.widthEnd - style.widthStart) * normT;
                const float curveW = style.widthCurve.Evaluate(normT, 1.0f);
                run[k].halfWidth = 0.5f * baseW * curveW * points[idx + k].widthScale;
                const uint32_t rawCol = points[idx + k].hasExplicitColor
                                            ? points[idx + k].colorRGBA
                                            : LerpRGBA8(style.colorStartRGBA, style.colorEndRGBA, normT);
                run[k].colorRGBA = ApplyColorOpacity(rawCol, ancestorOpacity, style.premultipliedColor);
            }

            const bool runClosed = style.closed && (idx == 0u && runEnd == points.Size());
            const Result<void> er = EmitContinuousPolylineRun(allocator, acc, run.AsSpan(), runClosed, style, postXform,
                                                              pixelScaleForRound, flipWinding, outReject);
            if (er.IsErr()) {
                return Result<StripExtractionStats>::Failure(er.GetError());
            }
        }
        idx = runEnd;
    }

    return acc.CommitToSink(sink, meta, outReject);
}

Result<StripExtractionStats> StripMeshGenerator2D::ExtractBeam(
    AllocatorContext allocator, IGeometryReservationSink& sink, Vec2 anchorA, bool validA, Vec2 anchorB, bool validB,
    const StripStyle& style, const Transform2D& localToWorld, const Transform2D& worldToTarget, float ancestorOpacity,
    const GeometrySubmitMeta& meta, const GeometryBatchLimits& limits, GeometryRejectInfo* outReject) noexcept {
    // Beam reads both anchors; if either is invalid, immediately hide (0 segments) (geometry.md §3).
    if (!validA || !validB) {
        return Result<StripExtractionStats>::Success(StripExtractionStats{});
    }
    FixedArray<PolylinePoint, 2> pts{};
    pts[0].position = anchorA;
    pts[1].position = anchorB;
    StripStyle beamStyle = style;
    beamStyle.closed = false;
    return ExtractPolyline(allocator, sink, pts.AsSpan(), beamStyle, localToWorld, worldToTarget, ancestorOpacity, meta,
                           limits, outReject);
}

Result<StripExtractionStats> StripMeshGenerator2D::ExtractDualEdgeStrip(
    AllocatorContext allocator, IGeometryReservationSink& sink, Span<const DualEdgePoint> points,
    const StripStyle& style, const Transform2D& localToWorld, const Transform2D& worldToTarget, float ancestorOpacity,
    const GeometrySubmitMeta& meta, const GeometryBatchLimits& limits, GeometryRejectInfo* outReject) noexcept {
    if (!allocator.IsValid() || !IsFiniteTransform2D(localToWorld) || !IsFiniteTransform2D(worldToTarget) ||
        !IsFiniteFloat(ancestorOpacity)) {
        const Result<void> err =
            SetTrailReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                           "invalid ExtractDualEdgeStrip arguments", 70u);
        return Result<StripExtractionStats>::Failure(err.GetError());
    }
    if (points.Size() < 2u) {
        return Result<StripExtractionStats>::Success(StripExtractionStats{});
    }

    const Transform2D fullXform = worldToTarget.Compose(localToWorld);
    const bool flipWinding = (fullXform.Determinant() < 0.0f);

    for (size_t i = 0u; i < points.Size(); ++i) {
        if (!points[i].edgeA.IsFinite() || !points[i].edgeB.IsFinite()) {
            const Result<void> err = SetTrailReject(outReject, GeometryRejectKind::NonFiniteValue,
                                                    ErrorCode::InvalidArgument, "non-finite dual-edge point", 71u,
                                                    static_cast<uint32_t>(i));
            return Result<StripExtractionStats>::Failure(err.GetError());
        }
    }

    StripBatchAccumulator acc(allocator, limits);
    Array<Vertex2D> sideA(allocator);
    Array<Vertex2D> sideB(allocator);

    double tilePeriod = static_cast<double>(style.tilePeriod);
    if (!(tilePeriod > 0.0)) {
        tilePeriod = 1.0;
    }

    // Split runs on explicit breakBefore OR detected endpoint crossover/degeneracy (geometry.md §4.1).
    size_t idx = 0u;
    while (idx < points.Size()) {
        size_t runEnd = idx + 1u;
        while (runEnd < points.Size()) {
            if (points[runEnd].breakBefore) {
                break;
            }
            const Vec2 pA0 = fullXform.Apply(points[runEnd - 1u].edgeA);
            const Vec2 pB0 = fullXform.Apply(points[runEnd - 1u].edgeB);
            const Vec2 pA1 = fullXform.Apply(points[runEnd].edgeA);
            const Vec2 pB1 = fullXform.Apply(points[runEnd].edgeB);
            if (DualEdgeCrosses(pA0, pB0, pA1, pB1)) {
                break;
            }
            ++runEnd;
        }

        const size_t runLen = runEnd - idx;
        if (runLen >= 2u) {
            sideA.Clear();
            sideB.Clear();
            if (!sideA.Reserve(runLen) || !sideB.Reserve(runLen)) {
                return Result<StripExtractionStats>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Strip"),
                                                                   StringView("dual-edge vertex staging failed"), 72u});
            }

            // Compute cumulative center-line length for UV.
            Array<double> cumLens(allocator);
            if (!cumLens.Reserve(runLen)) {
                return Result<StripExtractionStats>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Strip"),
                                                                   StringView("dual-edge length staging failed"), 73u});
            }
            double totalLen = 0.0;
            Vec2 prevMid{};
            for (size_t k = 0u; k < runLen; ++k) {
                const Vec2 a = fullXform.Apply(points[idx + k].edgeA);
                const Vec2 b = fullXform.Apply(points[idx + k].edgeB);
                const Vec2 mid((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
                if (k > 0u) {
                    totalLen += DistanceD(prevMid, mid);
                }
                (void)cumLens.TryPushBack(totalLen);
                prevMid = mid;
            }

            const double integerShift =
                (style.uvMode == StripUvMode::Tile) ? std::floor(style.uvPhaseOffset / tilePeriod) : 0.0;

            for (size_t k = 0u; k < runLen; ++k) {
                const Vec2 a = fullXform.Apply(points[idx + k].edgeA);
                const Vec2 b = fullXform.Apply(points[idx + k].edgeB);
                const float normT = totalLen > 1e-9 ? static_cast<float>(cumLens[k] / totalLen)
                                                    : static_cast<float>(k) / static_cast<float>(runLen - 1u);
                const double u = (style.uvMode == StripUvMode::Stretch)
                                     ? static_cast<double>(normT)
                                     : ((cumLens[k] + style.uvPhaseOffset) / tilePeriod - integerShift);
                const uint32_t rawCol = points[idx + k].hasExplicitColor
                                            ? points[idx + k].colorRGBA
                                            : LerpRGBA8(style.colorStartRGBA, style.colorEndRGBA, normT);
                const uint32_t col = ApplyColorOpacity(rawCol, ancestorOpacity, style.premultipliedColor);
                (void)sideA.TryPushBack(MakeStripVertex(a, col, static_cast<float>(u), 0.0f, nullptr));
                (void)sideB.TryPushBack(MakeStripVertex(b, col, static_cast<float>(u), 1.0f, nullptr));
            }
            const Result<void> qr = acc.AppendQuadSectionRun(sideA.AsSpan(), sideB.AsSpan(), flipWinding, outReject);
            if (qr.IsErr()) {
                return Result<StripExtractionStats>::Failure(qr.GetError());
            }
        }
        idx = runEnd;
    }

    return acc.CommitToSink(sink, meta, outReject);
}

Result<StripExtractionStats> StripMeshGenerator2D::ExtractParticleRibbons(
    AllocatorContext allocator, IGeometryReservationSink& sink, Span<const ParticleRibbonSample> samples,
    const RibbonGroupingOptions& grouping, const StripStyle& style, const Transform2D& localToWorld,
    const Transform2D& worldToTarget, float ancestorOpacity, const GeometrySubmitMeta& meta,
    const GeometryBatchLimits& limits, GeometryRejectInfo* outReject) noexcept {
    if (!allocator.IsValid() || !IsFiniteTransform2D(localToWorld) || !IsFiniteTransform2D(worldToTarget) ||
        !IsFiniteFloat(ancestorOpacity)) {
        const Result<void> err =
            SetTrailReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                           "invalid ExtractParticleRibbons arguments", 80u);
        return Result<StripExtractionStats>::Failure(err.GetError());
    }
    if (samples.IsEmpty()) {
        return Result<StripExtractionStats>::Success(StripExtractionStats{});
    }

    // Build index array sorted deterministically by:
    // (emitterInstanceGen, ribbonId, [parentBirthSeq], birthSeq, stableLocalKey) — NEVER by input slot index!
    Array<uint32_t> order(allocator);
    if (!order.Reserve(samples.Size())) {
        return Result<StripExtractionStats>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Strip"),
                                                           StringView("ribbon sort index allocation failed"), 81u});
    }
    for (uint32_t i = 0u; i < static_cast<uint32_t>(samples.Size()); ++i) {
        if (!samples[i].position.IsFinite() || !IsFiniteFloat(samples[i].width) || samples[i].width < 0.0f) {
            const Result<void> err = SetTrailReject(outReject, GeometryRejectKind::NonFiniteValue,
                                                    ErrorCode::InvalidArgument, "non-finite particle ribbon sample",
                                                    82u, i);
            return Result<StripExtractionStats>::Failure(err.GetError());
        }
        (void)order.TryPushBack(i);
    }

    auto compareSamples = [&](uint32_t ia, uint32_t ib) noexcept -> bool {
        const ParticleRibbonSample& a = samples[ia];
        const ParticleRibbonSample& b = samples[ib];
        if (a.emitterInstanceGen != b.emitterInstanceGen) return a.emitterInstanceGen < b.emitterInstanceGen;
        if (a.ribbonId != b.ribbonId) return a.ribbonId < b.ribbonId;
        if (grouping.isolateByParentBirthSeq && a.parentBirthSeq != b.parentBirthSeq) {
            return a.parentBirthSeq < b.parentBirthSeq;
        }
        if (a.birthSeq != b.birthSeq) return a.birthSeq < b.birthSeq;
        return a.stableLocalKey < b.stableLocalKey;
    };

    // Deterministic stable merge sort (zero STL, O(N log N)).
    Array<uint32_t> scratch(allocator);
    if (!scratch.Reserve(order.Size())) {
        return Result<StripExtractionStats>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Strip"),
                                                           StringView("ribbon sort scratch allocation failed"), 83u});
    }
    for (size_t i = 0u; i < order.Size(); ++i) {
        (void)scratch.TryPushBack(0u);
    }
    const size_t n = order.Size();
    for (size_t width = 1u; width < n; width *= 2u) {
        for (size_t left = 0u; left < n; left += 2u * width) {
            const size_t mid = (left + width < n) ? (left + width) : n;
            const size_t right = (left + 2u * width < n) ? (left + 2u * width) : n;
            size_t i = left;
            size_t j = mid;
            size_t k = left;
            while (i < mid && j < right) {
                if (!compareSamples(order[j], order[i])) {
                    scratch[k++] = order[i++];
                } else {
                    scratch[k++] = order[j++];
                }
            }
            while (i < mid) scratch[k++] = order[i++];
            while (j < right) scratch[k++] = order[j++];
            for (size_t t = left; t < right; ++t) {
                order[t] = scratch[t];
            }
        }
    }

    // Flatten grouped ribbons into one PolylinePoint array with explicit breakBefore at group/death boundaries,
    // so all ribbons share a single atomic multi-segment reservation!
    Array<PolylinePoint> combined(allocator);
    if (!combined.Reserve(order.Size())) {
        return Result<StripExtractionStats>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Strip"),
                                                           StringView("ribbon combined polyline reserve failed"), 84u});
    }

    auto sameGroup = [&](const ParticleRibbonSample& a, const ParticleRibbonSample& b) noexcept -> bool {
        if (a.emitterInstanceGen != b.emitterInstanceGen || a.ribbonId != b.ribbonId) {
            return false;
        }
        if (grouping.isolateByParentBirthSeq && a.parentBirthSeq != b.parentBirthSeq) {
            return false;
        }
        return true;
    };

    size_t cursor = 0u;
    while (cursor < n) {
        size_t groupEnd = cursor + 1u;
        while (groupEnd < n && sameGroup(samples[order[cursor]], samples[order[groupEnd]])) {
            ++groupEnd;
        }

        bool pendingBreak = !combined.IsEmpty();
        size_t groupPtsAdded = 0u;
        for (size_t g = cursor; g < groupEnd; ++g) {
            const ParticleRibbonSample& s = samples[order[g]];
            if (!s.alive) {
                if (grouping.deathPolicy == ParticleDeathPolicy::ImmediateRemoveBreak) {
                    if (groupPtsAdded > 0u) {
                        pendingBreak = true;
                    }
                    continue;
                }
                if (grouping.deathPolicy == ParticleDeathPolicy::ImmediateRemoveReconnect) {
                    continue;
                }
                // FreezeLastPositionUntilExpiry: keep if age < lifetime.
                if (s.lifetime <= 0.0f || s.age >= s.lifetime) {
                    if (groupPtsAdded > 0u) {
                        pendingBreak = true;
                    }
                    continue;
                }
            }

            PolylinePoint pp{};
            pp.position = s.position;
            pp.widthScale = (style.widthStart > 0.0f) ? (s.width / style.widthStart) : s.width;
            pp.colorRGBA = s.colorRGBA;
            pp.hasExplicitColor = true;
            pp.breakBefore = pendingBreak;
            (void)combined.TryPushBack(pp);
            pendingBreak = false;
            ++groupPtsAdded;
        }
        cursor = groupEnd;
    }

    StripStyle ribbonStyle = style;
    ribbonStyle.closed = false;
    return ExtractPolyline(allocator, sink, combined.AsSpan(), ribbonStyle, localToWorld, worldToTarget,
                           ancestorOpacity, meta, limits, outReject);
}

} // namespace nova::render::geometry
