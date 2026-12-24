#include "painter_2d.hpp"

#include <cfloat>
#include <new>

namespace nova::render::geometry {

namespace {

[[nodiscard]] Result<void> SetPainterReject(GeometryRejectInfo* outReject, GeometryRejectKind kind, ErrorCode code,
                                            const char* msg, uint32_t pos, uint32_t pathIdx = 0u,
                                            uint32_t ptIdx = 0u, uint64_t req = 0u, uint64_t avail = 0u) noexcept {
    if (outReject != nullptr) {
        *outReject = GeometryRejectInfo{};
        outReject->kind = kind;
        outReject->pathIndex = pathIdx;
        outReject->pointIndex = ptIdx;
        outReject->requiredCount = req;
        outReject->availableCount = avail;
        outReject->detail = StringView(msg);
    }
    return Result<void>::Failure(Error{code, StringView("Geometry.Painter"), StringView(msg), pos});
}

template <typename T>
[[nodiscard]] bool EnsureSpace(Array<T>& arr, size_t extra) noexcept {
    const size_t needed = arr.Size() + extra;
    if (needed <= arr.Capacity()) {
        return true;
    }
    size_t nextCap = arr.Capacity() == 0u ? 32u : arr.Capacity() * 2u;
    while (nextCap < needed) {
        if (nextCap > (SIZE_MAX / 2u)) {
            nextCap = needed;
            break;
        }
        nextCap *= 2u;
    }
    return arr.Reserve(nextCap);
}

struct Vec2D {
    double x = 0.0;
    double y = 0.0;
};

[[nodiscard]] double CrossD(Vec2D a, Vec2D b, Vec2D c) noexcept {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

[[nodiscard]] double DistD(Vec2D a, Vec2D b) noexcept {
    const double dx = b.x - a.x;
    const double dy = b.y - a.y;
    return std::sqrt(dx * dx + dy * dy);
}

[[nodiscard]] double PointToSegmentDistD(Vec2D p, Vec2D a, Vec2D b) noexcept {
    const double abx = b.x - a.x;
    const double aby = b.y - a.y;
    const double lenSq = abx * abx + aby * aby;
    if (lenSq <= 1e-18) {
        return DistD(p, a);
    }
    double t = ((p.x - a.x) * abx + (p.y - a.y) * aby) / lenSq;
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    const Vec2D proj{a.x + abx * t, a.y + aby * t};
    return DistD(p, proj);
}

[[nodiscard]] bool PointOnSegmentInclusiveD(Vec2D a, Vec2D b, Vec2D p, double eps) noexcept {
    const double minX = (a.x < b.x ? a.x : b.x) - eps;
    const double maxX = (a.x > b.x ? a.x : b.x) + eps;
    const double minY = (a.y < b.y ? a.y : b.y) - eps;
    const double maxY = (a.y > b.y ? a.y : b.y) + eps;
    if (p.x < minX || p.x > maxX || p.y < minY || p.y > maxY) {
        return false;
    }
    const double len = DistD(a, b);
    if (len <= eps) {
        return DistD(a, p) <= eps;
    }
    return std::fabs(CrossD(a, b, p)) <= eps * len;
}

// Strict or touching intersection between two segments (a, b) and (c, d) in double precision.
[[nodiscard]] bool SegmentsIntersectOrTouchD(Vec2D a, Vec2D b, Vec2D c, Vec2D d, double eps) noexcept {
    const double minABx = (a.x < b.x ? a.x : b.x) - eps;
    const double maxABx = (a.x > b.x ? a.x : b.x) + eps;
    const double minCDx = (c.x < d.x ? c.x : d.x) - eps;
    const double maxCDx = (c.x > d.x ? c.x : d.x) + eps;
    if (maxABx < minCDx || maxCDx < minABx) {
        return false;
    }
    const double minABy = (a.y < b.y ? a.y : b.y) - eps;
    const double maxABy = (a.y > b.y ? a.y : b.y) + eps;
    const double minCDy = (c.y < d.y ? c.y : d.y) - eps;
    const double maxCDy = (c.y > d.y ? c.y : d.y) + eps;
    if (maxABy < minCDy || maxCDy < minABy) {
        return false;
    }

    const double lenAB = DistD(a, b);
    const double lenCD = DistD(c, d);
    const double tolAB = eps * (lenAB > 1.0 ? lenAB : 1.0);
    const double tolCD = eps * (lenCD > 1.0 ? lenCD : 1.0);

    const double o1 = CrossD(a, b, c);
    const double o2 = CrossD(a, b, d);
    const double o3 = CrossD(c, d, a);
    const double o4 = CrossD(c, d, b);

    const bool straddleAB = (o1 > tolAB && o2 < -tolAB) || (o1 < -tolAB && o2 > tolAB);
    const bool straddleCD = (o3 > tolCD && o4 < -tolCD) || (o3 < -tolCD && o4 > tolCD);
    if (straddleAB && straddleCD) {
        return true;
    }

    if (std::fabs(o1) <= tolAB && PointOnSegmentInclusiveD(a, b, c, eps)) return true;
    if (std::fabs(o2) <= tolAB && PointOnSegmentInclusiveD(a, b, d, eps)) return true;
    if (std::fabs(o3) <= tolCD && PointOnSegmentInclusiveD(c, d, a, eps)) return true;
    if (std::fabs(o4) <= tolCD && PointOnSegmentInclusiveD(c, d, b, eps)) return true;
    return false;
}

// Point-in-triangle (including boundary!) for positively oriented triangle (a, b, c).
[[nodiscard]] bool PointInOrOnTriangleD(Vec2D p, Vec2D a, Vec2D b, Vec2D c, double eps) noexcept {
    const double c1 = CrossD(a, b, p);
    const double c2 = CrossD(b, c, p);
    const double c3 = CrossD(c, a, p);
    return (c1 >= -eps) && (c2 >= -eps) && (c3 >= -eps);
}

[[nodiscard]] uint32_t EffectiveColorRGBA8(uint32_t rgba, float opacity, bool premultiplied) noexcept {
    if (premultiplied) {
        return ScalePremultipliedRGBA8(rgba, opacity);
    }
    return ApplyOpacityToRGBA8(rgba, opacity);
}

[[nodiscard]] uint32_t ToPremulWithOpacity(uint32_t rgba, float opacity, bool alreadyPremultiplied) noexcept {
    uint32_t premul = rgba;
    if (!alreadyPremultiplied) {
        const ColorRGBA8 c = ColorRGBA8::UnpackRGBA(rgba).Premultiplied();
        premul = c.PackRGBA();
    }
    return ScalePremultipliedRGBA8(premul, opacity);
}

// Reusable bump-pointer scratch allocator for external tessellation helpers (e.g. StripMeshGenerator2D,
// de Casteljau stacks, ear-clipping tables) so repeated Painter2D::Submit() runs with 0 parent heap allocations.
class PainterScratchAllocator final : public IAllocator {
public:
    static constexpr size_t kInitialSlabBytes = 65536u;
    static constexpr size_t kMaxAutoGrowBytes = 8u * 1024u * 1024u;

    explicit PainterScratchAllocator(AllocatorContext parent) noexcept
        : m_parent(parent), m_instanceId(NextAllocatorInstanceId()), m_fallbacks(parent) {}

    ~PainterScratchAllocator() override { ReleaseAll(); }

    PainterScratchAllocator(const PainterScratchAllocator&) = delete;
    PainterScratchAllocator& operator=(const PainterScratchAllocator&) = delete;

    [[nodiscard]] bool ReserveInitial(size_t bytes = kInitialSlabBytes) noexcept {
        if (m_slab != nullptr && m_slabCap >= bytes) {
            return true;
        }
        if (m_slab != nullptr) {
            (void)m_parent.deallocate(m_parent.state, m_slab, m_slabCap, kSlabAlign);
            m_slab = nullptr;
            m_slabCap = 0u;
        }
        if (bytes == 0u) {
            return true;
        }
        void* mem = m_parent.allocate(m_parent.state, bytes, kSlabAlign);
        if (mem == nullptr) {
            return false;
        }
        m_slab = static_cast<uint8_t*>(mem);
        m_slabCap = bytes;
        m_offset = 0u;
        return true;
    }

    void Reset() noexcept {
        for (size_t i = 0u; i < m_fallbacks.Size(); ++i) {
            const FallbackBlock& fb = m_fallbacks[i];
            if (fb.ptr != nullptr) {
                (void)m_parent.deallocate(m_parent.state, fb.ptr, fb.size, fb.align);
            }
        }
        m_fallbacks.Clear();
        const size_t needed = m_highWaterBytes;
        m_offset = 0u;
        m_currentLiveBytes = 0u;
        m_highWaterBytes = 0u;
        if (needed > m_slabCap && needed <= kMaxAutoGrowBytes) {
            size_t target = m_slabCap > 0u ? m_slabCap : kInitialSlabBytes;
            while (target < needed && target < kMaxAutoGrowBytes) {
                target = (target <= kMaxAutoGrowBytes / 2u) ? (target * 2u) : kMaxAutoGrowBytes;
            }
            if (target > m_slabCap) {
                void* nextSlab = m_parent.allocate(m_parent.state, target, kSlabAlign);
                if (nextSlab != nullptr) {
                    if (m_slab != nullptr) {
                        (void)m_parent.deallocate(m_parent.state, m_slab, m_slabCap, kSlabAlign);
                    }
                    m_slab = static_cast<uint8_t*>(nextSlab);
                    m_slabCap = target;
                }
            }
        }
    }

    void ReleaseAll() noexcept {
        for (size_t i = 0u; i < m_fallbacks.Size(); ++i) {
            const FallbackBlock& fb = m_fallbacks[i];
            if (fb.ptr != nullptr) {
                (void)m_parent.deallocate(m_parent.state, fb.ptr, fb.size, fb.align);
            }
        }
        m_fallbacks.Reset();
        if (m_slab != nullptr) {
            (void)m_parent.deallocate(m_parent.state, m_slab, m_slabCap, kSlabAlign);
            m_slab = nullptr;
            m_slabCap = 0u;
        }
        m_offset = 0u;
        m_currentLiveBytes = 0u;
        m_highWaterBytes = 0u;
    }

    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        if (sizeBytes == 0u) {
            return nullptr;
        }
        const size_t effAlign = alignment > 0u ? alignment : alignof(max_align_t);
        const bool pow2Align = (effAlign != 0u) && ((effAlign & (effAlign - 1u)) == 0u);
        if (m_slab != nullptr && pow2Align && effAlign <= kSlabAlign) {
            const size_t alignedOff = (m_offset + (effAlign - 1u)) & ~(effAlign - 1u);
            if (alignedOff >= m_offset && sizeBytes <= m_slabCap - alignedOff) {
                void* ptr = m_slab + alignedOff;
                m_offset = alignedOff + sizeBytes;
                m_currentLiveBytes += sizeBytes + effAlign;
                if (m_currentLiveBytes > m_highWaterBytes) {
                    m_highWaterBytes = m_currentLiveBytes;
                }
                return ptr;
            }
        }
        void* ptr = m_parent.allocate(m_parent.state, sizeBytes, effAlign);
        if (ptr != nullptr) {
            m_currentLiveBytes += sizeBytes + effAlign;
            if (m_currentLiveBytes > m_highWaterBytes) {
                m_highWaterBytes = m_currentLiveBytes;
            }
            if (EnsureSpace(m_fallbacks, 1u)) {
                (void)m_fallbacks.TryPushBack(FallbackBlock{ptr, sizeBytes, effAlign});
            } else {
                (void)m_parent.deallocate(m_parent.state, ptr, sizeBytes, effAlign);
                return nullptr;
            }
        }
        return ptr;
    }

    bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        if (ptr == nullptr) {
            return true;
        }
        if (m_slab != nullptr) {
            const uintptr_t p = reinterpret_cast<uintptr_t>(ptr);
            const uintptr_t lo = reinterpret_cast<uintptr_t>(m_slab);
            const uintptr_t hi = lo + m_slabCap;
            if (p >= lo && p < hi) {
                return true;
            }
        }
        for (size_t i = m_fallbacks.Size(); i > 0u; --i) {
            const size_t idx = i - 1u;
            if (m_fallbacks[idx].ptr == ptr) {
                const FallbackBlock fb = m_fallbacks[idx];
                m_fallbacks[idx] = m_fallbacks[m_fallbacks.Size() - 1u];
                m_fallbacks.PopBack();
                return m_parent.deallocate(m_parent.state, fb.ptr, fb.size, fb.align);
            }
        }
        return m_parent.deallocate(m_parent.state, ptr, sizeBytes, alignment);
    }

    uint64_t InstanceId() const noexcept override { return m_instanceId; }

private:
    static constexpr size_t kSlabAlign = 64u;
    struct FallbackBlock {
        void* ptr = nullptr;
        size_t size = 0u;
        size_t align = 0u;
    };

    AllocatorContext m_parent{};
    uint64_t m_instanceId = 0u;
    uint8_t* m_slab = nullptr;
    size_t m_slabCap = 0u;
    size_t m_offset = 0u;
    size_t m_currentLiveBytes = 0u;
    size_t m_highWaterBytes = 0u;
    Array<FallbackBlock> m_fallbacks;
};

// Helper for collecting painter batches cleanly before atomic commit (reusable across Submit calls).
struct PainterBatch {
    Array<Vertex2D> verts;
    Array<uint16_t> idx16;
    Array<uint32_t> idx32;
    rhi::IndexFormat format = rhi::IndexFormat::Uint16;
    Rect2 bounds{};
};

class PainterBatchBuilder {
public:
    explicit PainterBatchBuilder(AllocatorContext allocator,
                                 const GeometryBatchLimits& limits = GeometryBatchLimits{}) noexcept
        : m_allocator(allocator),
          m_batches(allocator),
          m_remap(allocator),
          m_stampArr(allocator),
          m_segIdx32(allocator) {
        Reset(limits);
    }

    void Reset(const GeometryBatchLimits& limits) noexcept {
        m_limits = limits;
        m_format = (limits.preferredIndexFormat == rhi::IndexFormat::Uint32 && limits.allowUint32Fallback)
                       ? rhi::IndexFormat::Uint32
                       : rhi::IndexFormat::Uint16;
        m_maxVerts = limits.maxVerticesPerBatch >= 3u ? limits.maxVerticesPerBatch : kDefaultMaxBatchVertices;
        if (m_format == rhi::IndexFormat::Uint16 && m_maxVerts > 65535u) {
            m_maxVerts = 65535u;
        }
        m_maxIdx = limits.maxIndicesPerBatch >= 3u ? (limits.maxIndicesPerBatch - (limits.maxIndicesPerBatch % 3u))
                                                   : kDefaultMaxBatchIndices;
        for (size_t i = 0u; i < m_activeBatchCount; ++i) {
            m_batches[i].verts.Clear();
            m_batches[i].idx16.Clear();
            m_batches[i].idx32.Clear();
            m_batches[i].bounds = Rect2{};
        }
        m_activeBatchCount = 0u;
        m_remap.Clear();
        m_stampArr.Clear();
        m_segIdx32.Clear();
    }

    [[nodiscard]] Result<void> AppendIndexedMesh(Span<const Vertex2D> verts, Span<const uint32_t> indices,
                                                 bool flipWinding, GeometryRejectInfo* outReject) noexcept {
        if (verts.IsEmpty() || indices.IsEmpty() || (indices.Size() % 3u) != 0u) {
            return Result<void>::Success();
        }
        // Fast path: whole mesh fits in current or new single batch without remapping.
        if (verts.Size() <= m_maxVerts && indices.Size() <= m_maxIdx) {
            if (m_activeBatchCount == 0u || !CanFit(verts.Size(), indices.Size())) {
                const Result<void> nb = StartBatch(outReject);
                if (nb.IsErr()) {
                    return nb;
                }
            }
            PainterBatch& b = m_batches[m_activeBatchCount - 1u];
            if (!EnsureSpace(b.verts, verts.Size()) ||
                (m_format == rhi::IndexFormat::Uint16 && !EnsureSpace(b.idx16, indices.Size())) ||
                (m_format == rhi::IndexFormat::Uint32 && !EnsureSpace(b.idx32, indices.Size()))) {
                return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                        "painter batch allocation failed", 200u);
            }
            const uint32_t base = static_cast<uint32_t>(b.verts.Size());
            for (size_t i = 0u; i < verts.Size(); ++i) {
                IncludeBounds(b, verts[i]);
                (void)b.verts.TryPushBack(verts[i]);
            }
            for (size_t i = 0u; i < indices.Size(); i += 3u) {
                const uint32_t i0 = base + indices[i];
                const uint32_t i1 = base + indices[i + (flipWinding ? 2u : 1u)];
                const uint32_t i2 = base + indices[i + (flipWinding ? 1u : 2u)];
                PushTri(b, i0, i1, i2);
            }
            return Result<void>::Success();
        }

        // General path: split across multiple batches with per-batch vertex remapping.
        m_remap.Clear();
        m_stampArr.Clear();
        if (!EnsureSpace(m_remap, verts.Size()) || !EnsureSpace(m_stampArr, verts.Size())) {
            return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                    "painter remap allocation failed", 201u);
        }
        for (size_t i = 0u; i < verts.Size(); ++i) {
            (void)m_remap.TryPushBack(0u);
            (void)m_stampArr.TryPushBack(0u);
        }

        uint32_t stamp = 1u;
        const size_t totalTris = indices.Size() / 3u;
        size_t tri = 0u;
        while (tri < totalTris) {
            const Result<void> nb = StartBatch(outReject);
            if (nb.IsErr()) {
                return nb;
            }
            PainterBatch& b = m_batches[m_activeBatchCount - 1u];
            ++stamp;
            if (stamp == 0u) {
                for (size_t k = 0u; k < m_stampArr.Size(); ++k) m_stampArr[k] = 0u;
                stamp = 1u;
            }
            while (tri < totalTris) {
                uint32_t s[3] = {indices[tri * 3u], indices[tri * 3u + (flipWinding ? 2u : 1u)],
                                 indices[tri * 3u + (flipWinding ? 1u : 2u)]};
                uint32_t needV = 0u;
                for (uint32_t k = 0u; k < 3u; ++k) {
                    bool dup = false;
                    for (uint32_t p = 0u; p < k; ++p) {
                        if (s[p] == s[k]) {
                            dup = true;
                            break;
                        }
                    }
                    if (!dup && m_stampArr[s[k]] != stamp) ++needV;
                }
                const size_t curI = (m_format == rhi::IndexFormat::Uint16) ? b.idx16.Size() : b.idx32.Size();
                if (b.verts.Size() + needV > m_maxVerts || curI + 3u > m_maxIdx) {
                    break;
                }
                if (!EnsureSpace(b.verts, needV) ||
                    (m_format == rhi::IndexFormat::Uint16 && !EnsureSpace(b.idx16, 3u)) ||
                    (m_format == rhi::IndexFormat::Uint32 && !EnsureSpace(b.idx32, 3u))) {
                    return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                            "painter split batch allocation failed", 202u);
                }
                uint32_t mapped[3];
                for (uint32_t k = 0u; k < 3u; ++k) {
                    if (m_stampArr[s[k]] != stamp) {
                        m_stampArr[s[k]] = stamp;
                        m_remap[s[k]] = static_cast<uint32_t>(b.verts.Size());
                        IncludeBounds(b, verts[s[k]]);
                        (void)b.verts.TryPushBack(verts[s[k]]);
                    }
                    mapped[k] = m_remap[s[k]];
                }
                PushTri(b, mapped[0], mapped[1], mapped[2]);
                ++tri;
            }
            if (b.verts.IsEmpty()) {
                return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfCapacity,
                                        "batch limits cannot fit a single triangle", 203u);
            }
        }
        return Result<void>::Success();
    }

    // Append already-built segments captured from MemoryGeometrySink (e.g. from StripMeshGenerator2D).
    [[nodiscard]] Result<void> AppendMemorySink(const MemoryGeometrySink& tempSink,
                                                GeometryRejectInfo* outReject) noexcept {
        const Span<const RecordedGeometrySegment> segs = tempSink.Segments();
        const Span<const Vertex2D> allVerts = tempSink.Vertices();
        const Span<const uint16_t> allIdx16 = tempSink.Indices16();
        const Span<const uint32_t> allIdx32 = tempSink.Indices32();
        for (size_t i = 0u; i < segs.Size(); ++i) {
            const RecordedGeometrySegment& seg = segs[i];
            m_segIdx32.Clear();
            if (!EnsureSpace(m_segIdx32, seg.indexCount)) {
                return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                        "stroke segment index bridge allocation failed", 204u);
            }
            if (seg.indexFormat == rhi::IndexFormat::Uint16) {
                for (uint32_t k = 0u; k < seg.indexCount; ++k) {
                    (void)m_segIdx32.TryPushBack(static_cast<uint32_t>(allIdx16[seg.firstIndex + k]));
                }
            } else {
                for (uint32_t k = 0u; k < seg.indexCount; ++k) {
                    (void)m_segIdx32.TryPushBack(allIdx32[seg.firstIndex + k]);
                }
            }
            const Span<const Vertex2D> segVerts(allVerts.Data() + seg.firstVertex, seg.vertexCount);
            const Result<void> r = AppendIndexedMesh(segVerts, m_segIdx32.AsSpan(), false, outReject);
            if (r.IsErr()) {
                return r;
            }
        }
        return Result<void>::Success();
    }

    [[nodiscard]] Result<void> CommitToSink(IGeometryReservationSink& sink, const GeometrySubmitMeta& meta,
                                            PainterStats& ioStats, GeometryRejectInfo* outReject) noexcept {
        if (m_activeBatchCount == 0u) {
            return Result<void>::Success();
        }
        GeometryReservationRequest req{};
        req.segmentCount = static_cast<uint32_t>(m_activeBatchCount);
        req.deviceGeneration = meta.deviceGeneration;
        req.targetLeaseToken = meta.targetLeaseToken;

        bool hasBounds = false;
        float minX = FLT_MAX;
        float minY = FLT_MAX;
        float maxX = -FLT_MAX;
        float maxY = -FLT_MAX;

        for (size_t i = 0u; i < m_activeBatchCount; ++i) {
            const PainterBatch& b = m_batches[i];
            const uint64_t idxCount =
                (b.format == rhi::IndexFormat::Uint16) ? b.idx16.Size() : b.idx32.Size();
            uint64_t bytes = 0u;
            if (!ComputeMeshPayloadBytes(b.verts.Size(), idxCount, b.format, bytes) ||
                !CheckAddU64(req.totalVertices, b.verts.Size(), req.totalVertices) ||
                !CheckAddU64(b.format == rhi::IndexFormat::Uint16 ? req.totalIndices16 : req.totalIndices32,
                             idxCount,
                             b.format == rhi::IndexFormat::Uint16 ? req.totalIndices16 : req.totalIndices32) ||
                !CheckAddU64(req.totalPayloadBytes, bytes, req.totalPayloadBytes)) {
                return SetPainterReject(outReject, GeometryRejectKind::IndexOverflow, ErrorCode::SizeOverflow,
                                        "painter payload byte overflow", 205u);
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
            return Result<void>::Failure(tokRes.GetError());
        }
        const uint64_t token = tokRes.Value();

        for (size_t i = 0u; i < m_activeBatchCount; ++i) {
            const PainterBatch& b = m_batches[i];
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
                return wr;
            }
        }
        const Result<void> cm = sink.CommitReservation(token);
        if (cm.IsErr()) {
            sink.CancelReservation(token);
            return cm;
        }

        ioStats.batchCount = req.segmentCount;
        ioStats.totalVertices = req.totalVertices;
        ioStats.totalIndices = req.totalIndices16 + req.totalIndices32;
        ioStats.totalPayloadBytes = req.totalPayloadBytes;
        ioStats.bounds = hasBounds ? Rect2::FromMinMax(Vec2(minX, minY), Vec2(maxX, maxY)) : Rect2{};
        return Result<void>::Success();
    }

private:
    [[nodiscard]] bool CanFit(size_t extraV, size_t extraI) const noexcept {
        if (m_activeBatchCount == 0u) return false;
        const PainterBatch& b = m_batches[m_activeBatchCount - 1u];
        const size_t curI = (m_format == rhi::IndexFormat::Uint16) ? b.idx16.Size() : b.idx32.Size();
        return (b.verts.Size() + extraV <= m_maxVerts) && (curI + extraI <= m_maxIdx);
    }

    [[nodiscard]] Result<void> StartBatch(GeometryRejectInfo* outReject) noexcept {
        if (m_activeBatchCount >= m_limits.maxBatchesPerSubmission) {
            return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfCapacity,
                                    "painter batch count exceeded maxBatchesPerSubmission", 206u, 0u, 0u,
                                    m_activeBatchCount + 1u, m_limits.maxBatchesPerSubmission);
        }
        if (m_activeBatchCount < m_batches.Size()) {
            PainterBatch& reused = m_batches[m_activeBatchCount++];
            reused.verts.Clear();
            reused.idx16.Clear();
            reused.idx32.Clear();
            reused.format = m_format;
            reused.bounds = Rect2{};
            return Result<void>::Success();
        }
        if (!EnsureSpace(m_batches, 1u)) {
            return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                    "painter batch list grow failed", 207u);
        }
        PainterBatch b{Array<Vertex2D>(m_allocator), Array<uint16_t>(m_allocator), Array<uint32_t>(m_allocator),
                       m_format, Rect2{}};
        (void)m_batches.TryPushBack(std::move(b));
        ++m_activeBatchCount;
        return Result<void>::Success();
    }

    void PushTri(PainterBatch& b, uint32_t i0, uint32_t i1, uint32_t i2) noexcept {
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

    static void IncludeBounds(PainterBatch& b, const Vertex2D& v) noexcept {
        if (b.verts.IsEmpty()) {
            b.bounds = Rect2(Vec2(v.x, v.y), Vec2(0.0f, 0.0f));
            return;
        }
        const Vec2 curMin = b.bounds.position;
        const Vec2 curMax = b.bounds.End();
        b.bounds = Rect2::FromMinMax(Vec2(v.x < curMin.x ? v.x : curMin.x, v.y < curMin.y ? v.y : curMin.y),
                                     Vec2(v.x > curMax.x ? v.x : curMax.x, v.y > curMax.y ? v.y : curMax.y));
    }

    AllocatorContext m_allocator{};
    GeometryBatchLimits m_limits{};
    rhi::IndexFormat m_format = rhi::IndexFormat::Uint16;
    uint32_t m_maxVerts = kDefaultMaxBatchVertices;
    uint32_t m_maxIdx = kDefaultMaxBatchIndices;
    Array<PainterBatch> m_batches;
    size_t m_activeBatchCount = 0u;
    Array<uint32_t> m_remap;
    Array<uint32_t> m_stampArr;
    Array<uint32_t> m_segIdx32;
};

// Build 1-pixel AA fringe along an exposed closed contour in target pixel space (geometry.md §5.3).
// outwardSign = +1.0 for positive-winding outer contour (outward is right of edge: (+dy, -dx)),
// outwardSign = -1.0 for inner hole contour (extrude inward into the hole: (-dy, +dx)).
// Appends n extra vertices (coverage=0, reusing contour UV) and 6n extra indices.
// Returns false if ANY edge produces an invalid/flipped/self-intersecting fringe (caller must
// apply whole-path fallback or strict rejection, never skipping a single edge).
[[nodiscard]] bool TryAppendAAFringeClosedContour(AllocatorContext allocator, Array<Vertex2D>& ioVerts,
                                                  Array<uint32_t>& ioIndices, Span<const uint32_t> contourVertIndices,
                                                  double outwardSign, double maxMiterPx = 4.0,
                                                  double fringeWidthPx = 1.0) noexcept {
    const size_t n = contourVertIndices.Size();
    if (n < 3u || !IsFiniteDouble(fringeWidthPx) || !(fringeWidthPx > 0.0)) {
        return false;
    }

    Array<Vec2D> edgeNormals(allocator);
    Array<Vec2D> edgeDirs(allocator);
    Array<Vec2D> outerPts(allocator);
    if (!edgeNormals.Reserve(n) || !edgeDirs.Reserve(n) || !outerPts.Reserve(n)) {
        return false;
    }

    for (size_t i = 0u; i < n; ++i) {
        const Vertex2D& v0 = ioVerts[contourVertIndices[i]];
        const Vertex2D& v1 = ioVerts[contourVertIndices[(i + 1u) % n]];
        const double dx = static_cast<double>(v1.x) - static_cast<double>(v0.x);
        const double dy = static_cast<double>(v1.y) - static_cast<double>(v0.y);
        const double len = std::sqrt(dx * dx + dy * dy);
        if (!(len > 1e-6)) {
            return false;
        }
        const Vec2D dir{dx / len, dy / len};
        // For positive winding (CCW), outward normal is (+dir.y, -dir.x) * outwardSign * fringeWidthPx.
        const Vec2D nrm{dir.y * outwardSign * fringeWidthPx, -dir.x * outwardSign * fringeWidthPx};
        (void)edgeDirs.TryPushBack(dir);
        (void)edgeNormals.TryPushBack(nrm);
    }

    // Intersect adjacent fringe-offset lines at each contour vertex.
    for (size_t i = 0u; i < n; ++i) {
        const size_t prev = (i + n - 1u) % n;
        const Vertex2D& vp = ioVerts[contourVertIndices[i]];
        const Vec2D p{static_cast<double>(vp.x), static_cast<double>(vp.y)};
        const Vec2D n0 = edgeNormals[prev];
        const Vec2D n1 = edgeNormals[i];
        const Vec2D d0 = edgeDirs[prev];
        const Vec2D d1 = edgeDirs[i];

        const double det = d0.x * d1.y - d0.y * d1.x;
        Vec2D outP{};
        if (std::fabs(det) < 1e-6) {
            const double dotN = n0.x * n1.x + n0.y * n1.y;
            if (dotN < -0.5 * fringeWidthPx * fringeWidthPx) {
                return false; // 180° hairpin spike cannot expand cleanly
            }
            outP = Vec2D{p.x + n1.x, p.y + n1.y};
        } else {
            // Solve: (p + n0) + t * d0 = (p + n1) + s * d1 -> t * d0 - s * d1 = n1 - n0.
            const double rx = n1.x - n0.x;
            const double ry = n1.y - n0.y;
            const double t = (rx * d1.y - ry * d1.x) / det;
            outP = Vec2D{p.x + n0.x + t * d0.x, p.y + n0.y + t * d0.y};
        }
        if (!IsFiniteDouble(outP.x) || !IsFiniteDouble(outP.y)) {
            return false;
        }
        const double offsetDist = DistD(p, outP);
        if (offsetDist > maxMiterPx * fringeWidthPx || offsetDist < 0.25 * fringeWidthPx) {
            return false; // Excessive spike or collapsed inward self-penetration
        }
        (void)outerPts.TryPushBack(outP);
    }

    // Validate every fringe quad has consistent non-flipped orientation and outer ring does not self-intersect.
    for (size_t i = 0u; i < n; ++i) {
        const size_t iNext = (i + 1u) % n;
        const Vertex2D& va = ioVerts[contourVertIndices[i]];
        const Vertex2D& vb = ioVerts[contourVertIndices[iNext]];
        const Vec2D a{static_cast<double>(va.x), static_cast<double>(va.y)};
        const Vec2D b{static_cast<double>(vb.x), static_cast<double>(vb.y)};
        const Vec2D oa = outerPts[i];
        const Vec2D ob = outerPts[iNext];

        // Check outer edge moves in same direction as inner edge (not inverted/crossed).
        const double innerDx = b.x - a.x;
        const double innerDy = b.y - a.y;
        const double outerDx = ob.x - oa.x;
        const double outerDy = ob.y - oa.y;
        if ((innerDx * outerDx + innerDy * outerDy) <= 1e-6) {
            return false; // Edge flipped (narrow/concave squeeze!)
        }
        // Check quad triangles have non-zero area with expected outward sign.
        const double a1 = CrossD(a, oa, ob) * outwardSign;
        const double a2 = CrossD(a, ob, b) * outwardSign;
        if (!(a1 > 1e-6) || !(a2 > 1e-6)) {
            return false;
        }
    }

    // Check non-adjacent outer fringe edges for self-intersection / penetration.
    for (size_t i = 0u; i < n; ++i) {
        const Vec2D a = outerPts[i];
        const Vec2D b = outerPts[(i + 1u) % n];
        for (size_t j = i + 2u; j < n; ++j) {
            if (i == 0u && j == n - 1u) {
                continue;
            }
            const Vec2D c = outerPts[j];
            const Vec2D d = outerPts[(j + 1u) % n];
            if (SegmentsIntersectOrTouchD(a, b, c, d, 1e-6)) {
                return false;
            }
        }
    }

    // Commit n outer vertices (coverage = 0 -> colorRGBA = 0, UV preserved) and 6n indices.
    if (!EnsureSpace(ioVerts, n) || !EnsureSpace(ioIndices, n * 6u)) {
        return false;
    }
    const uint32_t outerBase = static_cast<uint32_t>(ioVerts.Size());
    for (size_t i = 0u; i < n; ++i) {
        const Vertex2D& inner = ioVerts[contourVertIndices[i]];
        Vertex2D ov{};
        ov.x = static_cast<float>(outerPts[i].x);
        ov.y = static_cast<float>(outerPts[i].y);
        ov.colorRGBA = 0u; // coverage = 0
        ov.u = inner.u;
        ov.v = inner.v;
        (void)ioVerts.TryPushBack(ov);
    }
    for (size_t i = 0u; i < n; ++i) {
        const size_t iNext = (i + 1u) % n;
        const uint32_t in0 = contourVertIndices[i];
        const uint32_t in1 = contourVertIndices[iNext];
        const uint32_t out0 = outerBase + static_cast<uint32_t>(i);
        const uint32_t out1 = outerBase + static_cast<uint32_t>(iNext);
        if (outwardSign > 0.0) {
            (void)ioIndices.TryPushBack(in0);
            (void)ioIndices.TryPushBack(out0);
            (void)ioIndices.TryPushBack(out1);
            (void)ioIndices.TryPushBack(in0);
            (void)ioIndices.TryPushBack(out1);
            (void)ioIndices.TryPushBack(in1);
        } else {
            (void)ioIndices.TryPushBack(in0);
            (void)ioIndices.TryPushBack(out1);
            (void)ioIndices.TryPushBack(out0);
            (void)ioIndices.TryPushBack(in0);
            (void)ioIndices.TryPushBack(in1);
            (void)ioIndices.TryPushBack(out1);
        }
    }
    return true;
}

// Clip a convex polygon against half-plane: dot(p - origin, dir) <= maxVal (if keepBelow) or >= minVal.
void ClipConvexPolygonHalfPlane(AllocatorContext allocator, Span<const Vec2> poly, Vec2 origin, Vec2 axisUnit,
                                double limit, bool keepGreaterOrEqual, Array<Vec2>& outPoly) noexcept {
    outPoly.Clear();
    if (poly.IsEmpty()) {
        return;
    }
    auto eval = [&](Vec2 p) noexcept -> double {
        const double proj = (static_cast<double>(p.x) - origin.x) * axisUnit.x +
                            (static_cast<double>(p.y) - origin.y) * axisUnit.y;
        return keepGreaterOrEqual ? (proj - limit) : (limit - proj);
    };
    const size_t n = poly.Size();
    (void)allocator;
    for (size_t i = 0u; i < n; ++i) {
        const Vec2 a = poly[i];
        const Vec2 b = poly[(i + 1u) % n];
        const double da = eval(a);
        const double db = eval(b);
        const bool inA = (da >= -1e-9);
        const bool inB = (db >= -1e-9);
        if (inA && inB) {
            if (EnsureSpace(outPoly, 1u)) (void)outPoly.TryPushBack(b);
        } else if (inA && !inB) {
            const double denom = da - db;
            const double t = (std::fabs(denom) > 1e-12) ? (da / denom) : 0.0;
            const Vec2 inter(static_cast<float>(a.x + (b.x - a.x) * t),
                             static_cast<float>(a.y + (b.y - a.y) * t));
            if (EnsureSpace(outPoly, 1u)) (void)outPoly.TryPushBack(inter);
        } else if (!inA && inB) {
            const double denom = da - db;
            const double t = (std::fabs(denom) > 1e-12) ? (da / denom) : 0.0;
            const Vec2 inter(static_cast<float>(a.x + (b.x - a.x) * t),
                             static_cast<float>(a.y + (b.y - a.y) * t));
            if (EnsureSpace(outPoly, 2u)) {
                (void)outPoly.TryPushBack(inter);
                (void)outPoly.TryPushBack(b);
            }
        }
    }
}

} // namespace

// ---- GeometryTessellator2D -------------------------------------------------

Result<uint32_t> GeometryTessellator2D::ComputeArcSegments(double radiusLocal, double absSweepRad,
                                                           const Transform2D& targetTransform, double tolerancePx,
                                                           uint32_t maxSegments, double* outMaxSagittaPx,
                                                           GeometryRejectInfo* outReject) noexcept {
    if (!IsFiniteDouble(radiusLocal) || radiusLocal < 0.0 || !IsFiniteDouble(absSweepRad) || absSweepRad < 0.0 ||
        !IsFiniteTransform2D(targetTransform) || !IsFiniteDouble(tolerancePx) || !(tolerancePx > 0.0) ||
        maxSegments == 0u) {
        const Result<void> err =
            SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                             "invalid ComputeArcSegments parameters", 1u);
        return Result<uint32_t>::Failure(err.GetError());
    }
    if (outMaxSagittaPx != nullptr) {
        *outMaxSagittaPx = 0.0;
    }
    if (!(absSweepRad > 0.0)) {
        return Result<uint32_t>::Success(0u);
    }
    const double R = radiusLocal * MaxSingularValue2x2(targetTransform);
    if (!(R > 0.0)) {
        return Result<uint32_t>::Success(0u);
    }

    double cosArg = 1.0 - (tolerancePx / R);
    if (cosArg < -1.0) cosArg = -1.0;
    if (cosArg > 1.0) cosArg = 1.0;
    double step = 2.0 * std::acos(cosArg);
    if (step > kHalfPiD) {
        step = kHalfPiD;
    }
    if (!(step > 1e-9)) {
        const Result<void> err =
            SetPainterReject(outReject, GeometryRejectKind::QuotaExceeded, ErrorCode::QuotaExceeded,
                             "arc tolerance too small causing zero angular step", 2u);
        return Result<uint32_t>::Failure(err.GetError());
    }
    const double rawN = std::ceil(absSweepRad / step);
    if (!IsFiniteDouble(rawN) || rawN > static_cast<double>(maxSegments)) {
        const Result<void> err =
            SetPainterReject(outReject, GeometryRejectKind::QuotaExceeded, ErrorCode::QuotaExceeded,
                             "arc segment count exceeds maxSegments", 3u, 0u, 0u,
                             IsFiniteDouble(rawN) ? static_cast<uint64_t>(rawN) : UINT64_MAX, maxSegments);
        return Result<uint32_t>::Failure(err.GetError());
    }
    const uint32_t n = rawN < 1.0 ? 1u : static_cast<uint32_t>(rawN);
    if (outMaxSagittaPx != nullptr) {
        const double halfAngle = absSweepRad / (2.0 * static_cast<double>(n));
        *outMaxSagittaPx = R * (1.0 - std::cos(halfAngle));
    }
    return Result<uint32_t>::Success(n);
}

Result<void> GeometryTessellator2D::TessellateQuadBezier(
    AllocatorContext allocator, Vec2 p0, Vec2 c, Vec2 p1, const Transform2D& targetTransform, double tolerancePx,
    uint32_t maxDepth, uint32_t maxSegments, uint32_t& ioWorkQuotaRemaining, Array<Vec2>& outPoints,
    uint32_t* outSplitCount, GeometryRejectInfo* outReject) noexcept {
    if (!allocator.IsValid() || !p0.IsFinite() || !c.IsFinite() || !p1.IsFinite() ||
        !IsFiniteTransform2D(targetTransform) || !IsFiniteDouble(tolerancePx) || !(tolerancePx > 0.0)) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "invalid TessellateQuadBezier arguments", 10u);
    }

    struct QuadFrame {
        Vec2D p0{};
        Vec2D c{};
        Vec2D p1{};
        Vec2D lp0{};
        Vec2D lc{};
        Vec2D lp1{};
        uint32_t depth = 0u;
    };

    const uint32_t stackCap = maxDepth + 4u;
    Array<QuadFrame> stack(allocator);
    if (!stack.Reserve(stackCap)) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "quad bezier stack allocation failed", 11u);
    }

    auto toTarget = [&](Vec2 p) noexcept -> Vec2D {
        const Vec2 tp = targetTransform.Apply(p);
        return Vec2D{static_cast<double>(tp.x), static_cast<double>(tp.y)};
    };
    QuadFrame root{};
    root.p0 = toTarget(p0);
    root.c = toTarget(c);
    root.p1 = toTarget(p1);
    root.lp0 = Vec2D{p0.x, p0.y};
    root.lc = Vec2D{c.x, c.y};
    root.lp1 = Vec2D{p1.x, p1.y};
    root.depth = 0u;
    (void)stack.TryPushBack(root);

    uint32_t produced = 0u;
    uint32_t splits = 0u;

    while (!stack.IsEmpty()) {
        if (ioWorkQuotaRemaining == 0u) {
            return SetPainterReject(outReject, GeometryRejectKind::QuotaExceeded, ErrorCode::QuotaExceeded,
                                    "quad bezier work quota exhausted", 12u);
        }
        --ioWorkQuotaRemaining;

        const QuadFrame f = stack[stack.Size() - 1u];
        stack.PopBack();

        const double D = PointToSegmentDistD(f.c, f.p0, f.p1);
        const double E = (DistD(f.p0, f.c) + DistD(f.c, f.p1)) - DistD(f.p0, f.p1);

        if (D <= tolerancePx && E <= tolerancePx) {
            if (produced >= maxSegments) {
                return SetPainterReject(outReject, GeometryRejectKind::QuotaExceeded, ErrorCode::QuotaExceeded,
                                        "quad bezier exceeded maxSegments", 13u, 0u, 0u, produced + 1u, maxSegments);
            }
            if (!EnsureSpace(outPoints, 1u)) {
                return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                        "quad bezier output allocation failed", 14u);
            }
            (void)outPoints.TryPushBack(Vec2(static_cast<float>(f.lp1.x), static_cast<float>(f.lp1.y)));
            ++produced;
            continue;
        }

        if (f.depth >= maxDepth || stack.Size() + 2u > stack.Capacity()) {
            return SetPainterReject(outReject, GeometryRejectKind::QuotaExceeded, ErrorCode::QuotaExceeded,
                                    "quad bezier exceeded maxSubdivisionDepth", 15u, 0u, 0u, f.depth + 1u, maxDepth);
        }

        auto mid = [](Vec2D a, Vec2D b) noexcept -> Vec2D { return Vec2D{0.5 * (a.x + b.x), 0.5 * (a.y + b.y)}; };
        const Vec2D q0 = mid(f.p0, f.c);
        const Vec2D q1 = mid(f.c, f.p1);
        const Vec2D r = mid(q0, q1);
        const Vec2D lq0 = mid(f.lp0, f.lc);
        const Vec2D lq1 = mid(f.lc, f.lp1);
        const Vec2D lr = mid(lq0, lq1);

        // Push right half first, then left half so output stays ordered from start to end.
        QuadFrame right{r, q1, f.p1, lr, lq1, f.lp1, f.depth + 1u};
        QuadFrame left{f.p0, q0, r, f.lp0, lq0, lr, f.depth + 1u};
        (void)stack.TryPushBack(right);
        (void)stack.TryPushBack(left);
        ++splits;
    }

    if (outSplitCount != nullptr) {
        *outSplitCount += splits;
    }
    return Result<void>::Success();
}

Result<void> GeometryTessellator2D::TessellateCubicBezier(
    AllocatorContext allocator, Vec2 p0, Vec2 c1, Vec2 c2, Vec2 p1, const Transform2D& targetTransform,
    double tolerancePx, uint32_t maxDepth, uint32_t maxSegments, uint32_t& ioWorkQuotaRemaining,
    Array<Vec2>& outPoints, uint32_t* outSplitCount, GeometryRejectInfo* outReject) noexcept {
    if (!allocator.IsValid() || !p0.IsFinite() || !c1.IsFinite() || !c2.IsFinite() || !p1.IsFinite() ||
        !IsFiniteTransform2D(targetTransform) || !IsFiniteDouble(tolerancePx) || !(tolerancePx > 0.0)) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "invalid TessellateCubicBezier arguments", 20u);
    }

    struct CubicFrame {
        Vec2D p0{};
        Vec2D c1{};
        Vec2D c2{};
        Vec2D p1{};
        Vec2D lp0{};
        Vec2D lc1{};
        Vec2D lc2{};
        Vec2D lp1{};
        uint32_t depth = 0u;
    };

    const uint32_t stackCap = maxDepth + 4u;
    Array<CubicFrame> stack(allocator);
    if (!stack.Reserve(stackCap)) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "cubic bezier stack allocation failed", 21u);
    }

    auto toTarget = [&](Vec2 p) noexcept -> Vec2D {
        const Vec2 tp = targetTransform.Apply(p);
        return Vec2D{static_cast<double>(tp.x), static_cast<double>(tp.y)};
    };

    CubicFrame root{};
    root.p0 = toTarget(p0);
    root.c1 = toTarget(c1);
    root.c2 = toTarget(c2);
    root.p1 = toTarget(p1);
    root.lp0 = Vec2D{p0.x, p0.y};
    root.lc1 = Vec2D{c1.x, c1.y};
    root.lc2 = Vec2D{c2.x, c2.y};
    root.lp1 = Vec2D{p1.x, p1.y};
    root.depth = 0u;
    (void)stack.TryPushBack(root);

    uint32_t produced = 0u;
    uint32_t splits = 0u;

    while (!stack.IsEmpty()) {
        if (ioWorkQuotaRemaining == 0u) {
            return SetPainterReject(outReject, GeometryRejectKind::QuotaExceeded, ErrorCode::QuotaExceeded,
                                    "cubic bezier work quota exhausted", 22u);
        }
        --ioWorkQuotaRemaining;

        const CubicFrame f = stack[stack.Size() - 1u];
        stack.PopBack();

        const double d1 = PointToSegmentDistD(f.c1, f.p0, f.p1);
        const double d2 = PointToSegmentDistD(f.c2, f.p0, f.p1);
        const double D = d1 > d2 ? d1 : d2;
        const double E = (DistD(f.p0, f.c1) + DistD(f.c1, f.c2) + DistD(f.c2, f.p1)) - DistD(f.p0, f.p1);

        if (D <= tolerancePx && E <= tolerancePx) {
            if (produced >= maxSegments) {
                return SetPainterReject(outReject, GeometryRejectKind::QuotaExceeded, ErrorCode::QuotaExceeded,
                                        "cubic bezier exceeded maxSegments", 23u, 0u, 0u, produced + 1u, maxSegments);
            }
            if (!EnsureSpace(outPoints, 1u)) {
                return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                        "cubic bezier output allocation failed", 24u);
            }
            (void)outPoints.TryPushBack(Vec2(static_cast<float>(f.lp1.x), static_cast<float>(f.lp1.y)));
            ++produced;
            continue;
        }

        if (f.depth >= maxDepth || stack.Size() + 2u > stack.Capacity()) {
            return SetPainterReject(outReject, GeometryRejectKind::QuotaExceeded, ErrorCode::QuotaExceeded,
                                    "cubic bezier exceeded maxSubdivisionDepth", 25u, 0u, 0u, f.depth + 1u, maxDepth);
        }

        auto mid = [](Vec2D a, Vec2D b) noexcept -> Vec2D { return Vec2D{0.5 * (a.x + b.x), 0.5 * (a.y + b.y)}; };
        const Vec2D p01 = mid(f.p0, f.c1);
        const Vec2D p12 = mid(f.c1, f.c2);
        const Vec2D p23 = mid(f.c2, f.p1);
        const Vec2D p012 = mid(p01, p12);
        const Vec2D p123 = mid(p12, p23);
        const Vec2D p0123 = mid(p012, p123);

        const Vec2D lp01 = mid(f.lp0, f.lc1);
        const Vec2D lp12 = mid(f.lc1, f.lc2);
        const Vec2D lp23 = mid(f.lc2, f.lp1);
        const Vec2D lp012 = mid(lp01, lp12);
        const Vec2D lp123 = mid(lp12, lp23);
        const Vec2D lp0123 = mid(lp012, lp123);

        CubicFrame right{p0123, p123, p23, f.p1, lp0123, lp123, lp23, f.lp1, f.depth + 1u};
        CubicFrame left{f.p0, p01, p012, p0123, f.lp0, lp01, lp012, lp0123, f.depth + 1u};
        (void)stack.TryPushBack(right);
        (void)stack.TryPushBack(left);
        ++splits;
    }

    if (outSplitCount != nullptr) {
        *outSplitCount += splits;
    }
    return Result<void>::Success();
}

Result<void> GeometryTessellator2D::TriangulateSimplePolygon(
    AllocatorContext allocator, Span<const Vec2> inputRing, const TriangulationOptions& options,
    Array<Vec2>& outCleanedVerts, Array<uint32_t>& outTriangleIndices, TriangulationStats* outStats,
    GeometryRejectInfo* outReject) noexcept {
    if (!allocator.IsValid()) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "invalid allocator for TriangulateSimplePolygon", 30u);
    }
    if (inputRing.Size() < 3u) {
        return SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InvalidArgument,
                                "polygon requires at least 3 vertices", 31u);
    }

    TriangulationStats stats{};
    stats.inputVertexCount = static_cast<uint32_t>(inputRing.Size());

    // 1. Validate finite coordinates & range, remove duplicate closing endpoint and consecutive coincident points.
    Array<Vec2> dedup(allocator);
    if (!dedup.Reserve(inputRing.Size())) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "polygon dedup allocation failed", 32u);
    }
    for (size_t i = 0u; i < inputRing.Size(); ++i) {
        const Vec2 p = inputRing[i];
        if (!p.IsFinite() || std::fabs(static_cast<double>(p.x)) > options.maxCoordAbs ||
            std::fabs(static_cast<double>(p.y)) > options.maxCoordAbs) {
            return SetPainterReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                    "polygon vertex non-finite or out of coordinate range", 33u, 0u,
                                    static_cast<uint32_t>(i));
        }
        if (dedup.IsEmpty() || DistD(Vec2D{dedup[dedup.Size() - 1u].x, dedup[dedup.Size() - 1u].y},
                                     Vec2D{p.x, p.y}) > options.coincidentEps) {
            (void)dedup.TryPushBack(p);
        }
    }
    while (dedup.Size() >= 2u &&
           DistD(Vec2D{dedup[0].x, dedup[0].y}, Vec2D{dedup[dedup.Size() - 1u].x, dedup[dedup.Size() - 1u].y}) <=
               options.coincidentEps) {
        dedup.PopBack();
    }
    if (dedup.Size() < 3u) {
        return SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InvalidArgument,
                                "fewer than 3 unique polygon vertices after cleanup", 34u);
    }

    // 2. Remove collinear intermediate points strictly between neighbors; reject 180° foldbacks!
    Array<Vec2> cleaned(allocator);
    if (!cleaned.Reserve(dedup.Size())) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "polygon cleaned allocation failed", 35u);
    }
    const size_t dn = dedup.Size();
    for (size_t i = 0u; i < dn; ++i) {
        const Vec2 pPrev = dedup[(i + dn - 1u) % dn];
        const Vec2 pCur = dedup[i];
        const Vec2 pNext = dedup[(i + 1u) % dn];
        const Vec2D v1{static_cast<double>(pCur.x) - pPrev.x, static_cast<double>(pCur.y) - pPrev.y};
        const Vec2D v2{static_cast<double>(pNext.x) - pCur.x, static_cast<double>(pNext.y) - pCur.y};
        const double l1 = std::sqrt(v1.x * v1.x + v1.y * v1.y);
        const double l2 = std::sqrt(v2.x * v2.x + v2.y * v2.y);
        const double cross = v1.x * v2.y - v1.y * v2.x;
        const double dot = v1.x * v2.x + v1.y * v2.y;
        const double scale = l1 * l2;
        if (scale > 0.0 && std::fabs(cross) <= options.collinearEps * scale) {
            if (dot < 0.0) {
                return SetPainterReject(outReject, GeometryRejectKind::SelfIntersecting, ErrorCode::InvalidArgument,
                                        "overlapping 180-degree foldback edge rejected", 36u, 0u,
                                        static_cast<uint32_t>(i));
            }
            // Collinear intermediate point along straight edge: skip cleanly.
            continue;
        }
        if (options.rejectAmbiguousNearCollinear && scale > 0.0 &&
            std::fabs(cross) <= options.ambiguousOrientEps * scale) {
            return SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InvalidArgument,
                                    "ambiguous near-collinear vertex rejected", 37u, 0u, static_cast<uint32_t>(i));
        }
        (void)cleaned.TryPushBack(pCur);
    }
    if (cleaned.Size() < 3u) {
        return SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InvalidArgument,
                                "fewer than 3 non-collinear polygon vertices", 38u);
    }

    const size_t n = cleaned.Size();
    stats.cleanedVertexCount = static_cast<uint32_t>(n);

    // 3. Shift to local origin in double precision (geometry.md §5.3).
    Array<Vec2D> shifted(allocator);
    if (!shifted.Reserve(n)) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "polygon shifted buffer allocation failed", 39u);
    }
    const double ox = static_cast<double>(cleaned[0].x);
    const double oy = static_cast<double>(cleaned[0].y);
    for (size_t i = 0u; i < n; ++i) {
        (void)shifted.TryPushBack(Vec2D{static_cast<double>(cleaned[i].x) - ox, static_cast<double>(cleaned[i].y) - oy});
    }

    // 4. Verify simple polygon: no non-consecutive duplicate vertices and no non-adjacent edge intersections/touching.
    uint32_t workUsed = 0u;
    for (size_t i = 0u; i < n; ++i) {
        for (size_t j = i + 2u; j < n; ++j) {
            if (i == 0u && j == n - 1u) {
                continue;
            }
            ++stats.intersectionTests;
            ++workUsed;
            if (stats.intersectionTests > options.maxIntersectionTests || workUsed > options.maxWorkQuota) {
                return SetPainterReject(outReject, GeometryRejectKind::QuotaExceeded, ErrorCode::QuotaExceeded,
                                        "polygon self-intersection check exceeded work quota", 40u, 0u,
                                        static_cast<uint32_t>(i), stats.intersectionTests,
                                        options.maxIntersectionTests);
            }
            const Vec2D a = shifted[i];
            const Vec2D b = shifted[(i + 1u) % n];
            const Vec2D c = shifted[j];
            const Vec2D d = shifted[(j + 1u) % n];
            if (SegmentsIntersectOrTouchD(a, b, c, d, options.coincidentEps)) {
                return SetPainterReject(outReject, GeometryRejectKind::SelfIntersecting, ErrorCode::InvalidArgument,
                                        "self-intersecting or self-touching polygon rejected", 41u, 0u,
                                        static_cast<uint32_t>(i));
            }
        }
    }

    // 5. Shoelace signed area -> normalize to positive winding while preserving original vertex indices.
    double signedArea2 = 0.0;
    for (size_t i = 0u; i < n; ++i) {
        const Vec2D a = shifted[i];
        const Vec2D b = shifted[(i + 1u) % n];
        signedArea2 += (a.x * b.y - b.x * a.y);
    }
    if (std::fabs(signedArea2) <= options.areaEps * 2.0) {
        return SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InvalidArgument,
                                "degenerate zero-area polygon rejected", 42u);
    }

    stats.inputWasReversed = (signedArea2 < 0.0);
    stats.originalArea = 0.5 * std::fabs(signedArea2);

    // Build positive-winding working ring mapping to indices in `cleaned`.
    Array<uint32_t> ringOrigIdx(allocator);
    Array<Vec2D> ringPts(allocator);
    if (!ringOrigIdx.Reserve(n) || !ringPts.Reserve(n)) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "polygon working ring allocation failed", 43u);
    }
    if (!stats.inputWasReversed) {
        for (size_t i = 0u; i < n; ++i) {
            (void)ringOrigIdx.TryPushBack(static_cast<uint32_t>(i));
            (void)ringPts.TryPushBack(shifted[i]);
        }
    } else {
        for (size_t i = 0u; i < n; ++i) {
            const size_t src = n - 1u - i;
            (void)ringOrigIdx.TryPushBack(static_cast<uint32_t>(src));
            (void)ringPts.TryPushBack(shifted[src]);
        }
    }

    Array<uint32_t> candIndices(allocator);
    if (!candIndices.Reserve((n - 2u) * 3u)) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "triangle index output allocation failed", 44u);
    }

    // 6. Fast path: strictly convex polygon -> fan from vertex 0.
    bool allStrictlyConvex = true;
    for (size_t i = 0u; i < n; ++i) {
        const Vec2D a = ringPts[(i + n - 1u) % n];
        const Vec2D b = ringPts[i];
        const Vec2D c = ringPts[(i + 1u) % n];
        if (!(CrossD(a, b, c) > options.areaEps)) {
            allStrictlyConvex = false;
            break;
        }
    }

    if (allStrictlyConvex) {
        stats.usedConvexFastPath = true;
        for (size_t k = 1u; k + 1u < n; ++k) {
            (void)candIndices.TryPushBack(ringOrigIdx[0]);
            (void)candIndices.TryPushBack(ringOrigIdx[k]);
            (void)candIndices.TryPushBack(ringOrigIdx[k + 1u]);
        }
    } else {
        // 7. General concave ear-clipping (exact §5.3 algorithm).
        Array<uint32_t> prevIdx(allocator);
        Array<uint32_t> nextIdx(allocator);
        Array<uint8_t> alive(allocator);
        if (!prevIdx.Reserve(n) || !nextIdx.Reserve(n) || !alive.Reserve(n)) {
            return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                    "ear-clipping link tables allocation failed", 45u);
        }
        for (size_t i = 0u; i < n; ++i) {
            (void)prevIdx.TryPushBack(static_cast<uint32_t>((i + n - 1u) % n));
            (void)nextIdx.TryPushBack(static_cast<uint32_t>((i + 1u) % n));
            (void)alive.TryPushBack(1u);
        }

        uint32_t remaining = static_cast<uint32_t>(n);
        while (remaining > 3u) {
            // Find surviving vertex with smallest original index (geometry.md §5.3).
            uint32_t startNode = UINT32_MAX;
            uint32_t bestOrig = UINT32_MAX;
            for (uint32_t i = 0u; i < static_cast<uint32_t>(n); ++i) {
                if (alive[i] != 0u && ringOrigIdx[i] < bestOrig) {
                    bestOrig = ringOrigIdx[i];
                    startNode = i;
                }
            }
            if (startNode == UINT32_MAX) {
                return SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InternalError,
                                        "ear-clipping lost surviving vertices", 46u);
            }

            bool clippedEar = false;
            uint32_t cur = startNode;
            for (uint32_t step = 0u; step < remaining; ++step) {
                const uint32_t a = prevIdx[cur];
                const uint32_t b = cur;
                const uint32_t c = nextIdx[cur];

                const double earCross = CrossD(ringPts[a], ringPts[b], ringPts[c]);
                if (earCross > options.areaEps) {
                    bool blocked = false;
                    // Test all other surviving vertices against triangle (a, b, c) including boundary.
                    uint32_t v = nextIdx[c];
                    while (v != a) {
                        ++stats.pointInTriangleTests;
                        ++workUsed;
                        if (stats.pointInTriangleTests > options.maxPointInTriangleTests ||
                            workUsed > options.maxWorkQuota) {
                            return SetPainterReject(outReject, GeometryRejectKind::QuotaExceeded,
                                                    ErrorCode::QuotaExceeded,
                                                    "ear-clipping point-in-triangle quota exhausted", 47u, 0u, b,
                                                    stats.pointInTriangleTests, options.maxPointInTriangleTests);
                        }
                        if (PointInOrOnTriangleD(ringPts[v], ringPts[a], ringPts[b], ringPts[c],
                                                 options.coincidentEps)) {
                            blocked = true;
                            break;
                        }
                        v = nextIdx[v];
                    }

                    // Explicitly verify diagonal (a, c) does not intersect any unrelated surviving edge.
                    if (!blocked) {
                        uint32_t e0 = nextIdx[c];
                        while (e0 != a) {
                            const uint32_t e1 = nextIdx[e0];
                            if (e1 == a) {
                                break;
                            }
                            ++stats.intersectionTests;
                            ++workUsed;
                            if (stats.intersectionTests > options.maxIntersectionTests ||
                                workUsed > options.maxWorkQuota) {
                                return SetPainterReject(outReject, GeometryRejectKind::QuotaExceeded,
                                                        ErrorCode::QuotaExceeded,
                                                        "ear-clipping diagonal intersection quota exhausted", 48u, 0u,
                                                        b, stats.intersectionTests, options.maxIntersectionTests);
                            }
                            if (SegmentsIntersectOrTouchD(ringPts[a], ringPts[c], ringPts[e0], ringPts[e1],
                                                          options.coincidentEps)) {
                                blocked = true;
                                break;
                            }
                            e0 = e1;
                        }
                    }

                    if (!blocked) {
                        (void)candIndices.TryPushBack(ringOrigIdx[a]);
                        (void)candIndices.TryPushBack(ringOrigIdx[b]);
                        (void)candIndices.TryPushBack(ringOrigIdx[c]);
                        nextIdx[a] = c;
                        prevIdx[c] = a;
                        alive[b] = 0u;
                        --remaining;
                        clippedEar = true;
                        break;
                    }
                }
                cur = nextIdx[cur];
            }

            if (!clippedEar) {
                return SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InvalidArgument,
                                        "ear-clipping found no valid ear", 49u);
            }
        }

        // Emit final remaining positive-area triangle.
        uint32_t lastStart = UINT32_MAX;
        uint32_t bestOrig = UINT32_MAX;
        for (uint32_t i = 0u; i < static_cast<uint32_t>(n); ++i) {
            if (alive[i] != 0u && ringOrigIdx[i] < bestOrig) {
                bestOrig = ringOrigIdx[i];
                lastStart = i;
            }
        }
        const uint32_t a = lastStart;
        const uint32_t b = nextIdx[a];
        const uint32_t c = nextIdx[b];
        if (!(CrossD(ringPts[a], ringPts[b], ringPts[c]) > options.areaEps)) {
            return SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InvalidArgument,
                                    "final ear-clipping triangle has non-positive area", 50u);
        }
        (void)candIndices.TryPushBack(ringOrigIdx[a]);
        (void)candIndices.TryPushBack(ringOrigIdx[b]);
        (void)candIndices.TryPushBack(ringOrigIdx[c]);
    }

    // 8. Post-verification: triangle count == n - 2, valid indices, and area conservation!
    const uint32_t expectedTris = static_cast<uint32_t>(n - 2u);
    if (candIndices.Size() != static_cast<size_t>(expectedTris) * 3u) {
        return SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InternalError,
                                "triangulation count mismatch", 51u);
    }
    double sumArea = 0.0;
    for (size_t i = 0u; i < candIndices.Size(); i += 3u) {
        const uint32_t ia = candIndices[i];
        const uint32_t ib = candIndices[i + 1u];
        const uint32_t ic = candIndices[i + 2u];
        if (ia >= n || ib >= n || ic >= n) {
            return SetPainterReject(outReject, GeometryRejectKind::IndexOverflow, ErrorCode::InternalError,
                                    "triangulation index out of bounds", 52u);
        }
        const double triArea = 0.5 * CrossD(shifted[ia], shifted[ib], shifted[ic]);
        if (!(triArea > 0.0)) {
            return SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InternalError,
                                    "triangulated triangle has non-positive area", 53u);
        }
        sumArea += triArea;
    }
    const double areaTol = 1e-4 * (stats.originalArea > 1.0 ? stats.originalArea : 1.0);
    if (std::fabs(sumArea - stats.originalArea) > areaTol) {
        return SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InternalError,
                                "triangulated area failed conservation check", 54u);
    }

    stats.triangleCount = expectedTris;
    stats.triangulatedArea = sumArea;

    // Atomic output publish.
    outCleanedVerts.Clear();
    outTriangleIndices.Clear();
    if (!outCleanedVerts.Reserve(cleaned.Size()) || !outTriangleIndices.Reserve(candIndices.Size())) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "triangulation output reserve failed", 55u);
    }
    for (size_t i = 0u; i < cleaned.Size(); ++i) {
        (void)outCleanedVerts.TryPushBack(cleaned[i]);
    }
    for (size_t i = 0u; i < candIndices.Size(); ++i) {
        (void)outTriangleIndices.TryPushBack(candIndices[i]);
    }
    if (outStats != nullptr) {
        *outStats = stats;
    }
    return Result<void>::Success();
}

// ---- Painter2D -------------------------------------------------------------

struct Painter2D::SubmitWorkspace {
    explicit SubmitWorkspace(AllocatorContext allocator) noexcept
        : batchBuilder(allocator),
          scratch(allocator),
          dashPoints(allocator),
          dashStarts(allocator),
          dashCounts(allocator),
          dashCur(allocator),
          dashMerged(allocator),
          subpathPoints(allocator),
          subpathStarts(allocator),
          subpathCounts(allocator),
          closedFlags(allocator),
          cleaned(allocator),
          triIndices(allocator),
          verts(allocator),
          indices(allocator),
          contour(allocator),
          outerContour(allocator),
          innerContour(allocator),
          poly(allocator),
          localPts(allocator),
          localOuter(allocator),
          localInner(allocator),
          pairOutIdx(allocator),
          pairInIdx(allocator),
          regionBefore(allocator),
          regionMidTmp(allocator),
          regionMid(allocator),
          regionAfter(allocator),
          cleanPoly(allocator) {}

    PainterBatchBuilder batchBuilder;
    PainterScratchAllocator scratch;
    MemoryGeometrySink tempSink;

    Array<Vec2> dashPoints;
    Array<uint32_t> dashStarts;
    Array<uint32_t> dashCounts;
    Array<Vec2> dashCur;
    Array<Vec2> dashMerged;

    Array<Vec2> subpathPoints;
    Array<uint32_t> subpathStarts;
    Array<uint32_t> subpathCounts;
    Array<uint8_t> closedFlags;

    Array<Vec2> cleaned;
    Array<uint32_t> triIndices;
    Array<Vertex2D> verts;
    Array<uint32_t> indices;
    Array<uint32_t> contour;
    Array<uint32_t> outerContour;
    Array<uint32_t> innerContour;
    Array<PolylinePoint> poly;
    Array<Vec2> localPts;
    Array<Vec2> localOuter;
    Array<Vec2> localInner;
    Array<uint32_t> pairOutIdx;
    Array<uint32_t> pairInIdx;
    Array<Vec2> regionBefore;
    Array<Vec2> regionMidTmp;
    Array<Vec2> regionMid;
    Array<Vec2> regionAfter;
    Array<Vec2> cleanPoly;
};

void Painter2D::DestroyWorkspace() noexcept {
    if (m_workspace != nullptr) {
        m_workspace->~SubmitWorkspace();
        if (m_allocator.IsValid()) {
            (void)m_allocator.deallocate(m_allocator.state, m_workspace, sizeof(SubmitWorkspace),
                                         alignof(SubmitWorkspace));
        }
        m_workspace = nullptr;
    }
}

Painter2D::~Painter2D() noexcept { DestroyWorkspace(); }

Painter2D::Painter2D(Painter2D&& other) noexcept
    : m_allocator(other.m_allocator),
      m_budget(other.m_budget),
      m_targetTransform(other.m_targetTransform),
      m_ancestorOpacity(other.m_ancestorOpacity),
      m_targetLeaseToken(other.m_targetLeaseToken),
      m_deviceGeneration(other.m_deviceGeneration),
      m_activeOps(std::move(other.m_activeOps)),
      m_activePoints(std::move(other.m_activePoints)),
      m_pathActive(other.m_pathActive),
      m_pathConsumed(other.m_pathConsumed),
      m_hasCurrentPoint(other.m_hasCurrentPoint),
      m_activeSubpathCount(other.m_activeSubpathCount),
      m_frozenOps(std::move(other.m_frozenOps)),
      m_frozenPoints(std::move(other.m_frozenPoints)),
      m_commands(std::move(other.m_commands)),
      m_workspace(other.m_workspace),
      m_initialized(other.m_initialized) {
    other.m_workspace = nullptr;
    other.m_initialized = false;
    other.m_pathActive = false;
    other.m_pathConsumed = false;
    other.m_hasCurrentPoint = false;
    other.m_activeSubpathCount = 0u;
}

Painter2D& Painter2D::operator=(Painter2D&& other) noexcept {
    if (this != &other) {
        DestroyWorkspace();
        m_allocator = other.m_allocator;
        m_budget = other.m_budget;
        m_targetTransform = other.m_targetTransform;
        m_ancestorOpacity = other.m_ancestorOpacity;
        m_targetLeaseToken = other.m_targetLeaseToken;
        m_deviceGeneration = other.m_deviceGeneration;
        m_activeOps = std::move(other.m_activeOps);
        m_activePoints = std::move(other.m_activePoints);
        m_pathActive = other.m_pathActive;
        m_pathConsumed = other.m_pathConsumed;
        m_hasCurrentPoint = other.m_hasCurrentPoint;
        m_activeSubpathCount = other.m_activeSubpathCount;
        m_frozenOps = std::move(other.m_frozenOps);
        m_frozenPoints = std::move(other.m_frozenPoints);
        m_commands = std::move(other.m_commands);
        m_workspace = other.m_workspace;
        m_initialized = other.m_initialized;
        other.m_workspace = nullptr;
        other.m_initialized = false;
        other.m_pathActive = false;
        other.m_pathConsumed = false;
        other.m_hasCurrentPoint = false;
        other.m_activeSubpathCount = 0u;
    }
    return *this;
}

Result<void> Painter2D::Initialize(AllocatorContext allocator, const TessellationBudget& budget) noexcept {
    if (!allocator.IsValid() || !IsFiniteFloat(budget.primaryTolerancePx) || !(budget.primaryTolerancePx > 0.0f) ||
        !IsFiniteFloat(budget.fallbackTolerancePx) || !(budget.fallbackTolerancePx >= budget.primaryTolerancePx)) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Geometry.Painter"),
                                           StringView("invalid Painter2D allocator or budget"), 60u});
    }
    DestroyWorkspace();
    void* wsMem = allocator.allocate(allocator.state, sizeof(SubmitWorkspace), alignof(SubmitWorkspace));
    if (wsMem == nullptr) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Painter"),
                                           StringView("Painter2D workspace allocation failed"), 60u});
    }
    SubmitWorkspace* ws = ::new (wsMem) SubmitWorkspace(allocator);
    const Result<void> sinkInit = ws->tempSink.Initialize(allocator);
    if (sinkInit.IsErr() || !ws->scratch.ReserveInitial()) {
        ws->~SubmitWorkspace();
        (void)allocator.deallocate(allocator.state, ws, sizeof(SubmitWorkspace), alignof(SubmitWorkspace));
        return Result<void>::Failure(sinkInit.IsErr()
                                         ? sinkInit.GetError()
                                         : Error{ErrorCode::OutOfMemory, StringView("Geometry.Painter"),
                                                 StringView("Painter2D scratch slab allocation failed"), 60u});
    }

    m_allocator = allocator;
    m_budget = budget;
    m_activeOps = Array<PathOp>(allocator);
    m_activePoints = Array<Vec2>(allocator);
    m_frozenOps = Array<PathOp>(allocator);
    m_frozenPoints = Array<Vec2>(allocator);
    m_commands = Array<RecordedCommand>(allocator);
    m_workspace = ws;
    m_targetTransform = Transform2D::Identity();
    m_ancestorOpacity = 1.0f;
    m_targetLeaseToken = 0u;
    m_deviceGeneration = 0u;
    m_pathActive = false;
    m_pathConsumed = false;
    m_hasCurrentPoint = false;
    m_activeSubpathCount = 0u;
    m_initialized = true;
    return Result<void>::Success();
}

void Painter2D::Cancel() noexcept {
    m_activeOps.Clear();
    m_activePoints.Clear();
    m_frozenOps.Clear();
    m_frozenPoints.Clear();
    m_commands.Clear();
    m_pathActive = false;
    m_pathConsumed = false;
    m_hasCurrentPoint = false;
    m_activeSubpathCount = 0u;
}

Result<void> Painter2D::PushActiveOp(PathOpKind kind, Span<const Vec2> pts, GeometryRejectInfo* outReject) noexcept {
    for (size_t i = 0u; i < pts.Size(); ++i) {
        if (!pts[i].IsFinite()) {
            return SetPainterReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                    "non-finite path point", 61u, static_cast<uint32_t>(m_commands.Size()),
                                    static_cast<uint32_t>(i));
        }
    }
    if (!EnsureSpace(m_activeOps, 1u) || !EnsureSpace(m_activePoints, pts.Size())) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "active path buffer allocation failed", 62u);
    }
    PathOp op{};
    op.kind = kind;
    op.firstPoint = static_cast<uint32_t>(m_activePoints.Size());
    op.pointCount = static_cast<uint32_t>(pts.Size());
    for (size_t i = 0u; i < pts.Size(); ++i) {
        (void)m_activePoints.TryPushBack(pts[i]);
    }
    (void)m_activeOps.TryPushBack(op);
    return Result<void>::Success();
}

Result<void> Painter2D::CaptureActivePathToFrozen(uint32_t& outFirstOp, uint32_t& outOpCount,
                                                  GeometryRejectInfo* outReject) noexcept {
    if (!EnsureSpace(m_frozenOps, m_activeOps.Size()) || !EnsureSpace(m_frozenPoints, m_activePoints.Size())) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "frozen path capture allocation failed", 63u);
    }
    const uint32_t baseOp = static_cast<uint32_t>(m_frozenOps.Size());
    const uint32_t basePt = static_cast<uint32_t>(m_frozenPoints.Size());
    for (size_t i = 0u; i < m_activePoints.Size(); ++i) {
        (void)m_frozenPoints.TryPushBack(m_activePoints[i]);
    }
    for (size_t i = 0u; i < m_activeOps.Size(); ++i) {
        PathOp op = m_activeOps[i];
        op.firstPoint += basePt;
        (void)m_frozenOps.TryPushBack(op);
    }
    outFirstOp = baseOp;
    outOpCount = static_cast<uint32_t>(m_activeOps.Size());
    return Result<void>::Success();
}

Result<void> Painter2D::BeginPath(GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "Painter2D not initialized", 64u);
    }
    // Non-empty unconsumed active path must not be silently overwritten (geometry.md §5.1).
    if (m_pathActive && !m_pathConsumed && !m_activeOps.IsEmpty()) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "cannot BeginPath over an unconsumed non-empty path", 65u);
    }
    m_activeOps.Clear();
    m_activePoints.Clear();
    m_pathActive = true;
    m_pathConsumed = false;
    m_hasCurrentPoint = false;
    m_activeSubpathCount = 0u;
    return Result<void>::Success();
}

Result<void> Painter2D::MoveTo(Vec2 point, GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "Painter2D not initialized", 66u);
    }
    if (!m_pathActive) {
        m_activeOps.Clear();
        m_activePoints.Clear();
        m_pathActive = true;
        m_pathConsumed = false;
        m_activeSubpathCount = 0u;
    } else if (m_pathConsumed) {
        // Starting a fresh path after previous path was already consumed by Fill/Stroke.
        m_activeOps.Clear();
        m_activePoints.Clear();
        m_pathConsumed = false;
        m_activeSubpathCount = 0u;
    }
    const Result<void> r = PushActiveOp(PathOpKind::MoveTo, Span<const Vec2>(&point, 1u), outReject);
    if (r.IsErr()) {
        return r;
    }
    m_hasCurrentPoint = true;
    ++m_activeSubpathCount;
    return Result<void>::Success();
}

Result<void> Painter2D::LineTo(Vec2 point, GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized || !m_pathActive || !m_hasCurrentPoint) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "LineTo requires an active path with a MoveTo starting point", 67u);
    }
    m_pathConsumed = false;
    return PushActiveOp(PathOpKind::LineTo, Span<const Vec2>(&point, 1u), outReject);
}

Result<void> Painter2D::QuadTo(Vec2 control, Vec2 end, GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized || !m_pathActive || !m_hasCurrentPoint) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "QuadTo requires an active path with a MoveTo starting point", 68u);
    }
    const FixedArray<Vec2, 2> pts = {control, end};
    m_pathConsumed = false;
    return PushActiveOp(PathOpKind::QuadTo, pts.AsSpan(), outReject);
}

Result<void> Painter2D::CubicTo(Vec2 control1, Vec2 control2, Vec2 end, GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized || !m_pathActive || !m_hasCurrentPoint) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "CubicTo requires an active path with a MoveTo starting point", 69u);
    }
    const FixedArray<Vec2, 3> pts = {control1, control2, end};
    m_pathConsumed = false;
    return PushActiveOp(PathOpKind::CubicTo, pts.AsSpan(), outReject);
}

Result<void> Painter2D::ClosePath(GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized || !m_pathActive || !m_hasCurrentPoint) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "ClosePath requires an active subpath", 70u);
    }
    m_pathConsumed = false;
    return PushActiveOp(PathOpKind::Close, Span<const Vec2>{}, outReject);
}

Result<void> Painter2D::Stroke(const StrokeStyle2D& style, GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized || !m_pathActive || m_activeOps.IsEmpty()) {
        return SetPainterReject(outReject, GeometryRejectKind::EmptyGeometry, ErrorCode::InvalidState,
                                "Stroke requires a non-empty active path", 71u);
    }
    if (!IsFiniteTransform2D(m_targetTransform) || !IsFiniteFloat(m_ancestorOpacity)) {
        return SetPainterReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                "non-finite transform or opacity on Stroke", 72u);
    }
    uint32_t firstOp = 0u;
    uint32_t opCount = 0u;
    const Result<void> cap = CaptureActivePathToFrozen(firstOp, opCount, outReject);
    if (cap.IsErr()) {
        return cap;
    }
    if (!EnsureSpace(m_commands, 1u)) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "command list allocation failed", 73u);
    }
    RecordedCommand cmd{};
    cmd.kind = DrawCmdKind::PathStroke;
    cmd.targetTransform = m_targetTransform;
    cmd.ancestorOpacity = m_ancestorOpacity;
    cmd.firstOp = firstOp;
    cmd.opCount = opCount;
    cmd.strokeStyle = style;
    (void)m_commands.TryPushBack(cmd);
    m_pathConsumed = true;
    return Result<void>::Success();
}

Result<void> Painter2D::Fill(const FillStyle2D& style, GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized || !m_pathActive || m_activeOps.IsEmpty()) {
        return SetPainterReject(outReject, GeometryRejectKind::EmptyGeometry, ErrorCode::InvalidState,
                                "Fill requires a non-empty active path", 74u);
    }
    // Single closed loop required for Fill in v1 (geometry.md §5.1).
    if (m_activeSubpathCount != 1u) {
        return SetPainterReject(outReject, GeometryRejectKind::UnsupportedFeature, ErrorCode::InvalidArgument,
                                "multi-subpath Fill is rejected; single closed loop required", 75u,
                                static_cast<uint32_t>(m_commands.Size()));
    }
    const bool closed = (m_activeOps[m_activeOps.Size() - 1u].kind == PathOpKind::Close);
    if (!closed) {
        return SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InvalidArgument,
                                "open path Fill is rejected; call ClosePath first", 76u,
                                static_cast<uint32_t>(m_commands.Size()));
    }
    if (!IsFiniteTransform2D(m_targetTransform) || !IsFiniteFloat(m_ancestorOpacity)) {
        return SetPainterReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                "non-finite transform or opacity on Fill", 77u);
    }
    uint32_t firstOp = 0u;
    uint32_t opCount = 0u;
    const Result<void> cap = CaptureActivePathToFrozen(firstOp, opCount, outReject);
    if (cap.IsErr()) {
        return cap;
    }
    if (!EnsureSpace(m_commands, 1u)) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "command list allocation failed", 78u);
    }
    RecordedCommand cmd{};
    cmd.kind = DrawCmdKind::PathFill;
    cmd.targetTransform = m_targetTransform;
    cmd.ancestorOpacity = m_ancestorOpacity;
    cmd.firstOp = firstOp;
    cmd.opCount = opCount;
    cmd.fillStyle = style;
    (void)m_commands.TryPushBack(cmd);
    m_pathConsumed = true;
    return Result<void>::Success();
}

Result<void> Painter2D::DrawLine(Vec2 a, Vec2 b, const StrokeStyle2D& style, GeometryRejectInfo* outReject) noexcept {
    const FixedArray<Vec2, 2> pts = {a, b};
    return DrawPolyline(pts.AsSpan(), false, style, outReject);
}

Result<void> Painter2D::DrawPolyline(Span<const Vec2> points, bool closed, const StrokeStyle2D& style,
                                     GeometryRejectInfo* outReject) noexcept {
    if (points.Size() < 2u) {
        return SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InvalidArgument,
                                "DrawPolyline requires at least 2 points", 80u);
    }
    const Result<void> bp = BeginPath(outReject);
    if (bp.IsErr()) return bp;
    const Result<void> mv = MoveTo(points[0], outReject);
    if (mv.IsErr()) return mv;
    for (size_t i = 1u; i < points.Size(); ++i) {
        const Result<void> lt = LineTo(points[i], outReject);
        if (lt.IsErr()) return lt;
    }
    if (closed) {
        const Result<void> cp = ClosePath(outReject);
        if (cp.IsErr()) return cp;
    }
    return Stroke(style, outReject);
}

Result<void> Painter2D::DrawPolygon(Span<const Vec2> points, const FillStyle2D& style,
                                    GeometryRejectInfo* outReject) noexcept {
    if (points.Size() < 3u) {
        return SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InvalidArgument,
                                "DrawPolygon requires at least 3 points", 81u);
    }
    const Result<void> bp = BeginPath(outReject);
    if (bp.IsErr()) return bp;
    const Result<void> mv = MoveTo(points[0], outReject);
    if (mv.IsErr()) return mv;
    for (size_t i = 1u; i < points.Size(); ++i) {
        const Result<void> lt = LineTo(points[i], outReject);
        if (lt.IsErr()) return lt;
    }
    const Result<void> cp = ClosePath(outReject);
    if (cp.IsErr()) return cp;
    return Fill(style, outReject);
}

Result<void> Painter2D::DrawCircle(Vec2 center, float radius, const FillStyle2D& style,
                                   GeometryRejectInfo* outReject) noexcept {
    return DrawSector(center, radius, 0.0f, kTwoPiF, style, outReject);
}

Result<void> Painter2D::DrawCircleStroke(Vec2 center, float radius, const StrokeStyle2D& style,
                                         GeometryRejectInfo* outReject) noexcept {
    return DrawArc(center, radius, 0.0f, kTwoPiF, style, outReject);
}

Result<void> Painter2D::DrawArc(Vec2 center, float radius, float startAngleRad, float sweepAngleRad,
                                const StrokeStyle2D& style, GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "Painter2D not initialized", 82u);
    }
    if (!center.IsFinite() || !IsFiniteFloat(radius) || !(radius > 0.0f) || !IsFiniteFloat(startAngleRad) ||
        !IsFiniteFloat(sweepAngleRad) || std::fabs(static_cast<double>(sweepAngleRad)) > kTwoPiD + 1e-4) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "invalid DrawArc parameters (positive radius, |sweep| <= 2*pi)", 83u);
    }
    if (sweepAngleRad == 0.0f) {
        return Result<void>::Success(); // zero sweep -> no output (geometry.md §5.1)
    }
    if (!EnsureSpace(m_commands, 1u)) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "DrawArc command allocation failed", 84u);
    }
    RecordedCommand cmd{};
    cmd.kind = DrawCmdKind::ArcStroke;
    cmd.targetTransform = m_targetTransform;
    cmd.ancestorOpacity = m_ancestorOpacity;
    cmd.strokeStyle = style;
    cmd.centerOrMin = center;
    cmd.outerRadius = radius;
    cmd.startAngle = startAngleRad;
    cmd.sweepAngle = sweepAngleRad;
    (void)m_commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<void> Painter2D::DrawSector(Vec2 center, float radius, float startAngleRad, float sweepAngleRad,
                                   const FillStyle2D& style, GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "Painter2D not initialized", 85u);
    }
    if (!center.IsFinite() || !IsFiniteFloat(radius) || !(radius > 0.0f) || !IsFiniteFloat(startAngleRad) ||
        !IsFiniteFloat(sweepAngleRad) || std::fabs(static_cast<double>(sweepAngleRad)) > kTwoPiD + 1e-4) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "invalid DrawSector parameters", 86u);
    }
    if (sweepAngleRad == 0.0f) {
        return Result<void>::Success();
    }
    if (!EnsureSpace(m_commands, 1u)) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "DrawSector command allocation failed", 87u);
    }
    RecordedCommand cmd{};
    cmd.kind = DrawCmdKind::SectorFill;
    cmd.targetTransform = m_targetTransform;
    cmd.ancestorOpacity = m_ancestorOpacity;
    cmd.fillStyle = style;
    cmd.centerOrMin = center;
    cmd.outerRadius = radius;
    cmd.startAngle = startAngleRad;
    cmd.sweepAngle = sweepAngleRad;
    (void)m_commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<void> Painter2D::DrawRing(Vec2 center, float innerRadius, float outerRadius, float startAngleRad,
                                 float sweepAngleRad, const FillStyle2D& style,
                                 GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "Painter2D not initialized", 88u);
    }
    if (!center.IsFinite() || !IsFiniteFloat(innerRadius) || !IsFiniteFloat(outerRadius) || !(innerRadius > 0.0f) ||
        !(outerRadius > innerRadius) || !IsFiniteFloat(startAngleRad) || !IsFiniteFloat(sweepAngleRad) ||
        std::fabs(static_cast<double>(sweepAngleRad)) > kTwoPiD + 1e-4) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "invalid DrawRing parameters (0 < innerRadius < outerRadius, |sweep| <= 2*pi)", 89u);
    }
    if (sweepAngleRad == 0.0f) {
        return Result<void>::Success();
    }
    if (!EnsureSpace(m_commands, 1u)) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "DrawRing command allocation failed", 90u);
    }
    RecordedCommand cmd{};
    cmd.kind = DrawCmdKind::RingFill;
    cmd.targetTransform = m_targetTransform;
    cmd.ancestorOpacity = m_ancestorOpacity;
    cmd.fillStyle = style;
    cmd.centerOrMin = center;
    cmd.innerRadius = innerRadius;
    cmd.outerRadius = outerRadius;
    cmd.startAngle = startAngleRad;
    cmd.sweepAngle = sweepAngleRad;
    (void)m_commands.TryPushBack(cmd);
    return Result<void>::Success();
}

namespace {

[[nodiscard]] Result<void> BuildRoundedRectPath(Painter2D& painter, Rect2 rect,
                                                const FixedArray<float, 4>& cornerRadii,
                                                const Transform2D& targetTransform, const TessellationBudget& budget,
                                                GeometryRejectInfo* outReject) noexcept {
    if (!rect.IsFinite() || !(rect.size.x > 0.0f) || !(rect.size.y > 0.0f)) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "RoundedRect requires positive finite dimensions", 91u);
    }
    double r[4];
    for (size_t i = 0u; i < 4u; ++i) {
        if (!IsFiniteFloat(cornerRadii[i]) || cornerRadii[i] < 0.0f) {
            return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                    "RoundedRect corner radii must be finite and non-negative", 92u);
        }
        r[i] = static_cast<double>(cornerRadii[i]);
    }

    // Proportional scaling when adjacent corner radii exceed edge length (geometry.md §5.1).
    const double w = static_cast<double>(rect.size.x);
    const double h = static_cast<double>(rect.size.y);
    double scale = 1.0;
    auto checkPair = [&](double sum, double edge) noexcept {
        if (sum > edge && sum > 0.0) {
            const double s = edge / sum;
            if (s < scale) scale = s;
        }
    };
    checkPair(r[0] + r[1], w); // top: TL + TR
    checkPair(r[3] + r[2], w); // bottom: BL + BR
    checkPair(r[0] + r[3], h); // left: TL + BL
    checkPair(r[1] + r[2], h); // right: TR + BR
    for (size_t i = 0u; i < 4u; ++i) {
        r[i] *= scale;
    }

    const double x0 = rect.position.x;
    const double y0 = rect.position.y;
    const double x1 = x0 + w;
    const double y1 = y0 + h;

    // Corners in positive mathematical order:
    // TL (x0+r0, y0+r0) angle [pi, 1.5*pi], TR (x1-r1, y0+r1) [1.5*pi, 2*pi],
    // BR (x1-r2, y1-r2) [0, 0.5*pi], BL (x0+r3, y1-r3) [0.5*pi, pi].
    const double cx[4] = {x0 + r[0], x1 - r[1], x1 - r[2], x0 + r[3]};
    const double cy[4] = {y0 + r[0], y0 + r[1], y1 - r[2], y1 - r[3]};
    const double startA[4] = {kPiD, 1.5 * kPiD, 0.0, 0.5 * kPiD};

    const Result<void> bp = painter.BeginPath(outReject);
    if (bp.IsErr()) return bp;

    bool started = false;
    auto emitPt = [&](Vec2 pt) noexcept -> Result<void> {
        if (!started) {
            started = true;
            return painter.MoveTo(pt, outReject);
        }
        return painter.LineTo(pt, outReject);
    };

    for (size_t c = 0u; c < 4u; ++c) {
        if (r[c] <= 1e-6) {
            const Vec2 cornerPt(static_cast<float>(cx[c]), static_cast<float>(cy[c]));
            const Result<void> er = emitPt(cornerPt);
            if (er.IsErr()) return er;
        } else {
            const Result<uint32_t> segRes = GeometryTessellator2D::ComputeArcSegments(
                r[c], kHalfPiD, targetTransform, static_cast<double>(budget.primaryTolerancePx),
                budget.maxArcSegments, nullptr, outReject);
            const uint32_t segs = segRes.IsOk() && segRes.Value() > 0u ? segRes.Value() : 4u;
            for (uint32_t k = 0u; k <= segs; ++k) {
                const double a = startA[c] + kHalfPiD * (static_cast<double>(k) / static_cast<double>(segs));
                const Vec2 pt(static_cast<float>(cx[c] + std::cos(a) * r[c]),
                              static_cast<float>(cy[c] + std::sin(a) * r[c]));
                const Result<void> er = emitPt(pt);
                if (er.IsErr()) return er;
            }
        }
    }
    return painter.ClosePath(outReject);
}

} // namespace

Result<void> Painter2D::DrawRoundedRect(Rect2 rect, const FixedArray<float, 4>& cornerRadii, const FillStyle2D& style,
                                        GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "Painter2D not initialized", 93u);
    }
    const Result<void> r = BuildRoundedRectPath(*this, rect, cornerRadii, m_targetTransform, m_budget, outReject);
    if (r.IsErr()) return r;
    return Fill(style, outReject);
}

Result<void> Painter2D::DrawRoundedRectStroke(Rect2 rect, const FixedArray<float, 4>& cornerRadii,
                                              const StrokeStyle2D& style, GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "Painter2D not initialized", 94u);
    }
    const Result<void> r = BuildRoundedRectPath(*this, rect, cornerRadii, m_targetTransform, m_budget, outReject);
    if (r.IsErr()) return r;
    return Stroke(style, outReject);
}

Result<void> Painter2D::DrawGradientRect(Rect2 rect, uint32_t colorStartRGBA, uint32_t colorEndRGBA, Vec2 axisStart,
                                         Vec2 axisEnd, bool premultipliedColor, AAMode2D aaMode,
                                         AAFallbackPolicy aaFallback, GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "Painter2D not initialized", 95u);
    }
    if (!rect.IsFinite() || !(rect.size.x > 0.0f) || !(rect.size.y > 0.0f) || !axisStart.IsFinite() ||
        !axisEnd.IsFinite()) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "invalid DrawGradientRect parameters", 96u);
    }
    const double axisLen = DistD(Vec2D{axisStart.x, axisStart.y}, Vec2D{axisEnd.x, axisEnd.y});
    if (!(axisLen > 1e-6)) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "DrawGradientRect requires non-zero gradient axis", 97u);
    }
    if (!EnsureSpace(m_commands, 1u)) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "DrawGradientRect command allocation failed", 98u);
    }
    RecordedCommand cmd{};
    cmd.kind = DrawCmdKind::GradientRect;
    cmd.targetTransform = m_targetTransform;
    cmd.ancestorOpacity = m_ancestorOpacity;
    cmd.centerOrMin = rect.position;
    cmd.sizeOrAxisStart = rect.size;
    // Reuse innerRadius/outerRadius for axisStart, axisEnd stored in axisEnd.
    cmd.innerRadius = axisStart.x;
    cmd.outerRadius = axisStart.y;
    cmd.axisEnd = axisEnd;
    cmd.colorStartRGBA = colorStartRGBA;
    cmd.colorEndRGBA = colorEndRGBA;
    cmd.fillStyle.premultipliedColor = premultipliedColor;
    cmd.fillStyle.aaMode = aaMode;
    cmd.fillStyle.aaFallback = aaFallback;
    (void)m_commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<void> Painter2D::FillRoundedRectAA(Rect2 rect, float cornerRadius, const FillStyle2D& style,
                                          float fringeWidthPx, GeometryRejectInfo* outReject) noexcept {
    const FixedArray<float, 4> radii = {cornerRadius, cornerRadius, cornerRadius, cornerRadius};
    return FillRoundedRectAA(rect, radii, style, fringeWidthPx, outReject);
}

Result<void> Painter2D::FillRoundedRectAA(Rect2 rect, const FixedArray<float, 4>& cornerRadii,
                                          const FillStyle2D& style, float fringeWidthPx,
                                          GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "Painter2D not initialized", 140u);
    }
    if (!rect.IsFinite() || !IsFiniteFloat(fringeWidthPx) || !IsFiniteTransform2D(m_targetTransform) ||
        !IsFiniteFloat(m_ancestorOpacity)) {
        return SetPainterReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                "FillRoundedRectAA requires finite rect, fringe width, transform, and opacity", 141u);
    }
    if (!(rect.size.x > 0.0f) || !(rect.size.y > 0.0f) || !(fringeWidthPx > 0.0f)) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "FillRoundedRectAA requires positive dimensions and fringe width", 142u);
    }
    for (size_t i = 0u; i < 4u; ++i) {
        if (!IsFiniteFloat(cornerRadii[i])) {
            return SetPainterReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                    "FillRoundedRectAA corner radius must be finite", 143u, 0u,
                                    static_cast<uint32_t>(i));
        }
        if (cornerRadii[i] < 0.0f) {
            return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                    "FillRoundedRectAA corner radius must be non-negative", 144u, 0u,
                                    static_cast<uint32_t>(i));
        }
    }
    if (!EnsureSpace(m_commands, 1u)) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "FillRoundedRectAA command allocation failed", 145u);
    }

    RecordedCommand cmd{};
    cmd.kind = DrawCmdKind::RoundedRectFillAA;
    cmd.targetTransform = m_targetTransform;
    cmd.ancestorOpacity = m_ancestorOpacity;
    cmd.fillStyle = style;
    cmd.fillStyle.aaMode = AAMode2D::Fringe1Px;
    cmd.centerOrMin = rect.position;
    cmd.sizeOrAxisStart = rect.size;
    cmd.cornerRadii = cornerRadii;
    cmd.fringeWidthPx = fringeWidthPx;
    (void)m_commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<void> Painter2D::StrokeRoundedRectAA(Rect2 rect, float cornerRadius, const StrokeStyle2D& style,
                                            float fringeWidthPx, GeometryRejectInfo* outReject) noexcept {
    const FixedArray<float, 4> radii = {cornerRadius, cornerRadius, cornerRadius, cornerRadius};
    return StrokeRoundedRectAA(rect, radii, style, fringeWidthPx, outReject);
}

Result<void> Painter2D::StrokeRoundedRectAA(Rect2 rect, const FixedArray<float, 4>& cornerRadii,
                                            const StrokeStyle2D& style, float fringeWidthPx,
                                            GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "Painter2D not initialized", 146u);
    }
    if (!IsFiniteFloat(style.strip.widthStart)) {
        return SetPainterReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                "StrokeRoundedRectAA requires finite stroke width", 147u);
    }
    if (!(style.strip.widthStart > 0.0f)) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "StrokeRoundedRectAA requires positive stroke width", 148u);
    }
    FillStyle2D fill{};
    fill.colorRGBA = style.strip.colorStartRGBA;
    fill.aaMode = AAMode2D::Fringe1Px;
    fill.aaFallback = style.aaFallback;
    fill.premultipliedColor = style.strip.premultipliedColor;
    fill.styleVersion = style.styleVersion;
    const Result<void> rec = StrokeRoundedRectAA(rect, cornerRadii, style.strip.widthStart, fill, fringeWidthPx,
                                                 outReject);
    if (rec.IsOk() && !m_commands.IsEmpty()) {
        m_commands[m_commands.Size() - 1u].strokeStyle = style;
    }
    return rec;
}

Result<void> Painter2D::StrokeRoundedRectAA(Rect2 rect, float cornerRadius, float strokeWidth,
                                            const FillStyle2D& style, float fringeWidthPx,
                                            GeometryRejectInfo* outReject) noexcept {
    const FixedArray<float, 4> radii = {cornerRadius, cornerRadius, cornerRadius, cornerRadius};
    return StrokeRoundedRectAA(rect, radii, strokeWidth, style, fringeWidthPx, outReject);
}

Result<void> Painter2D::StrokeRoundedRectAA(Rect2 rect, const FixedArray<float, 4>& cornerRadii, float strokeWidth,
                                            const FillStyle2D& style, float fringeWidthPx,
                                            GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "Painter2D not initialized", 149u);
    }
    if (!rect.IsFinite() || !IsFiniteFloat(strokeWidth) || !IsFiniteFloat(fringeWidthPx) ||
        !IsFiniteTransform2D(m_targetTransform) || !IsFiniteFloat(m_ancestorOpacity)) {
        return SetPainterReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                "StrokeRoundedRectAA requires finite rect, stroke width, fringe width, and transform",
                                150u);
    }
    if (!(rect.size.x > 0.0f) || !(rect.size.y > 0.0f) || !(strokeWidth > 0.0f) || !(fringeWidthPx > 0.0f)) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "StrokeRoundedRectAA requires positive dimensions, stroke width, and fringe width",
                                151u);
    }
    for (size_t i = 0u; i < 4u; ++i) {
        if (!IsFiniteFloat(cornerRadii[i])) {
            return SetPainterReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                    "StrokeRoundedRectAA corner radius must be finite", 152u, 0u,
                                    static_cast<uint32_t>(i));
        }
        if (cornerRadii[i] < 0.0f) {
            return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                    "StrokeRoundedRectAA corner radius must be non-negative", 153u, 0u,
                                    static_cast<uint32_t>(i));
        }
    }
    if (!EnsureSpace(m_commands, 1u)) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "StrokeRoundedRectAA command allocation failed", 154u);
    }

    RecordedCommand cmd{};
    cmd.kind = DrawCmdKind::RoundedRectStrokeAA;
    cmd.targetTransform = m_targetTransform;
    cmd.ancestorOpacity = m_ancestorOpacity;
    cmd.fillStyle = style;
    cmd.fillStyle.aaMode = AAMode2D::Fringe1Px;
    cmd.strokeStyle.strip.widthSpace = StripWidthSpace::WorldUnits;
    cmd.centerOrMin = rect.position;
    cmd.sizeOrAxisStart = rect.size;
    cmd.cornerRadii = cornerRadii;
    cmd.strokeWidth = strokeWidth;
    cmd.fringeWidthPx = fringeWidthPx;
    (void)m_commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<void> Painter2D::FillAnnularSector(Vec2 center, float innerRadius, float outerRadius, float startAngleRad,
                                          float sweepAngleRad, const FillStyle2D& style, uint32_t segmentCount,
                                          GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "Painter2D not initialized", 155u);
    }
    if (!center.IsFinite() || !IsFiniteFloat(innerRadius) || !IsFiniteFloat(outerRadius) ||
        !IsFiniteFloat(startAngleRad) || !IsFiniteFloat(sweepAngleRad) || !IsFiniteTransform2D(m_targetTransform) ||
        !IsFiniteFloat(m_ancestorOpacity)) {
        return SetPainterReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                "FillAnnularSector requires finite parameters", 156u);
    }
    const double absSweep = std::fabs(static_cast<double>(sweepAngleRad));
    if (innerRadius < 0.0f || !(outerRadius > innerRadius) || absSweep > kTwoPiD + 1e-4) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "FillAnnularSector requires 0 <= innerRadius < outerRadius and |sweep| <= 2*pi", 157u);
    }
    if (segmentCount > m_budget.maxArcSegments) {
        return SetPainterReject(outReject, GeometryRejectKind::QuotaExceeded, ErrorCode::QuotaExceeded,
                                "FillAnnularSector segmentCount exceeds maxArcSegments", 158u, 0u, 0u, segmentCount,
                                m_budget.maxArcSegments);
    }
    if (sweepAngleRad == 0.0f) {
        return Result<void>::Success();
    }
    const bool isFullCircle = (absSweep >= kTwoPiD - 1e-4);
    if (segmentCount > 0u && isFullCircle && segmentCount < 3u) {
        return SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InvalidArgument,
                                "FillAnnularSector full circle requires at least 3 segments", 159u);
    }
    if (!EnsureSpace(m_commands, 1u)) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "FillAnnularSector command allocation failed", 160u);
    }

    RecordedCommand cmd{};
    cmd.kind = (innerRadius == 0.0f) ? DrawCmdKind::SectorFill : DrawCmdKind::RingFill;
    cmd.targetTransform = m_targetTransform;
    cmd.ancestorOpacity = m_ancestorOpacity;
    cmd.fillStyle = style;
    cmd.centerOrMin = center;
    cmd.innerRadius = innerRadius;
    cmd.outerRadius = outerRadius;
    cmd.startAngle = startAngleRad;
    cmd.sweepAngle = sweepAngleRad;
    cmd.explicitSegments = segmentCount;
    (void)m_commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<void> Painter2D::FillRadialCooldown(Vec2 center, float innerRadius, float outerRadius, float progress01,
                                           const FillStyle2D& style, float startAngleRad, bool clockwise,
                                           uint32_t segmentCount, GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "Painter2D not initialized", 161u);
    }
    if (!IsFiniteFloat(progress01)) {
        return SetPainterReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                "FillRadialCooldown progress01 must be finite", 162u);
    }
    if (!center.IsFinite() || !IsFiniteFloat(innerRadius) || !IsFiniteFloat(outerRadius) ||
        !IsFiniteFloat(startAngleRad)) {
        return SetPainterReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                "FillRadialCooldown requires finite geometry parameters", 163u);
    }
    if (innerRadius < 0.0f || !(outerRadius > innerRadius)) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "FillRadialCooldown requires 0 <= innerRadius < outerRadius", 164u);
    }
    float clamped = progress01;
    if (clamped <= 0.0f) {
        return Result<void>::Success();
    }
    if (clamped > 1.0f) {
        clamped = 1.0f;
    }
    const float sweep = (clockwise ? 1.0f : -1.0f) * kTwoPiF * clamped;
    return FillAnnularSector(center, innerRadius, outerRadius, startAngleRad, sweep, style, segmentCount, outReject);
}

Result<void> Painter2D::StrokeQuadraticBezier(Vec2 p0, Vec2 control, Vec2 p1, const StrokeStyle2D& style,
                                              uint32_t fixedSegments, GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "Painter2D not initialized", 165u);
    }
    if (!p0.IsFinite() || !control.IsFinite() || !p1.IsFinite() || !IsFiniteTransform2D(m_targetTransform) ||
        !IsFiniteFloat(m_ancestorOpacity) || !IsFiniteFloat(style.strip.widthStart) ||
        !IsFiniteFloat(style.strip.widthEnd)) {
        return SetPainterReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                "StrokeQuadraticBezier requires finite control points, transform, and widths", 166u);
    }
    if (style.strip.widthStart < 0.0f || style.strip.widthEnd < 0.0f ||
        !(style.strip.widthStart > 0.0f || style.strip.widthEnd > 0.0f)) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "StrokeQuadraticBezier requires positive stroke width", 167u);
    }
    if (fixedSegments > m_budget.maxCurveSegments) {
        return SetPainterReject(outReject, GeometryRejectKind::QuotaExceeded, ErrorCode::QuotaExceeded,
                                "StrokeQuadraticBezier fixedSegments exceeds maxCurveSegments", 168u, 0u, 0u,
                                fixedSegments, m_budget.maxCurveSegments);
    }

    const uint32_t baseOp = static_cast<uint32_t>(m_frozenOps.Size());
    if (fixedSegments == 0u) {
        if (!EnsureSpace(m_frozenOps, 2u) || !EnsureSpace(m_frozenPoints, 3u) || !EnsureSpace(m_commands, 1u)) {
            return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                    "StrokeQuadraticBezier buffer allocation failed", 169u);
        }
        const uint32_t ptBase = static_cast<uint32_t>(m_frozenPoints.Size());
        (void)m_frozenPoints.TryPushBack(p0);
        (void)m_frozenPoints.TryPushBack(control);
        (void)m_frozenPoints.TryPushBack(p1);
        (void)m_frozenOps.TryPushBack(PathOp{PathOpKind::MoveTo, ptBase, 1u});
        (void)m_frozenOps.TryPushBack(PathOp{PathOpKind::QuadTo, ptBase + 1u, 2u});
    } else {
        const size_t ptCount = static_cast<size_t>(fixedSegments) + 1u;
        if (!EnsureSpace(m_frozenOps, ptCount) || !EnsureSpace(m_frozenPoints, ptCount) ||
            !EnsureSpace(m_commands, 1u)) {
            return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                    "StrokeQuadraticBezier fixed buffer allocation failed", 170u);
        }
        for (uint32_t k = 0u; k <= fixedSegments; ++k) {
            const double t = static_cast<double>(k) / static_cast<double>(fixedSegments);
            const double u = 1.0 - t;
            const double x = u * u * p0.x + 2.0 * u * t * control.x + t * t * p1.x;
            const double y = u * u * p0.y + 2.0 * u * t * control.y + t * t * p1.y;
            const uint32_t ptIdx = static_cast<uint32_t>(m_frozenPoints.Size());
            (void)m_frozenPoints.TryPushBack(Vec2(static_cast<float>(x), static_cast<float>(y)));
            (void)m_frozenOps.TryPushBack(PathOp{k == 0u ? PathOpKind::MoveTo : PathOpKind::LineTo, ptIdx, 1u});
        }
    }

    RecordedCommand cmd{};
    cmd.kind = DrawCmdKind::PathStroke;
    cmd.targetTransform = m_targetTransform;
    cmd.ancestorOpacity = m_ancestorOpacity;
    cmd.firstOp = baseOp;
    cmd.opCount = static_cast<uint32_t>(m_frozenOps.Size()) - baseOp;
    cmd.strokeStyle = style;
    (void)m_commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<void> Painter2D::StrokeCubicBezier(Vec2 p0, Vec2 control1, Vec2 control2, Vec2 p1, const StrokeStyle2D& style,
                                          uint32_t fixedSegments, GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "Painter2D not initialized", 171u);
    }
    if (!p0.IsFinite() || !control1.IsFinite() || !control2.IsFinite() || !p1.IsFinite() ||
        !IsFiniteTransform2D(m_targetTransform) || !IsFiniteFloat(m_ancestorOpacity) ||
        !IsFiniteFloat(style.strip.widthStart) || !IsFiniteFloat(style.strip.widthEnd)) {
        return SetPainterReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                "StrokeCubicBezier requires finite control points, transform, and widths", 172u);
    }
    if (style.strip.widthStart < 0.0f || style.strip.widthEnd < 0.0f ||
        !(style.strip.widthStart > 0.0f || style.strip.widthEnd > 0.0f)) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "StrokeCubicBezier requires positive stroke width", 173u);
    }
    if (fixedSegments > m_budget.maxCurveSegments) {
        return SetPainterReject(outReject, GeometryRejectKind::QuotaExceeded, ErrorCode::QuotaExceeded,
                                "StrokeCubicBezier fixedSegments exceeds maxCurveSegments", 174u, 0u, 0u,
                                fixedSegments, m_budget.maxCurveSegments);
    }

    const uint32_t baseOp = static_cast<uint32_t>(m_frozenOps.Size());
    if (fixedSegments == 0u) {
        if (!EnsureSpace(m_frozenOps, 2u) || !EnsureSpace(m_frozenPoints, 4u) || !EnsureSpace(m_commands, 1u)) {
            return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                    "StrokeCubicBezier buffer allocation failed", 175u);
        }
        const uint32_t ptBase = static_cast<uint32_t>(m_frozenPoints.Size());
        (void)m_frozenPoints.TryPushBack(p0);
        (void)m_frozenPoints.TryPushBack(control1);
        (void)m_frozenPoints.TryPushBack(control2);
        (void)m_frozenPoints.TryPushBack(p1);
        (void)m_frozenOps.TryPushBack(PathOp{PathOpKind::MoveTo, ptBase, 1u});
        (void)m_frozenOps.TryPushBack(PathOp{PathOpKind::CubicTo, ptBase + 1u, 3u});
    } else {
        const size_t ptCount = static_cast<size_t>(fixedSegments) + 1u;
        if (!EnsureSpace(m_frozenOps, ptCount) || !EnsureSpace(m_frozenPoints, ptCount) ||
            !EnsureSpace(m_commands, 1u)) {
            return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                    "StrokeCubicBezier fixed buffer allocation failed", 176u);
        }
        for (uint32_t k = 0u; k <= fixedSegments; ++k) {
            const double t = static_cast<double>(k) / static_cast<double>(fixedSegments);
            const double u = 1.0 - t;
            const double u2 = u * u;
            const double t2 = t * t;
            const double x = u2 * u * p0.x + 3.0 * u2 * t * control1.x + 3.0 * u * t2 * control2.x + t2 * t * p1.x;
            const double y = u2 * u * p0.y + 3.0 * u2 * t * control1.y + 3.0 * u * t2 * control2.y + t2 * t * p1.y;
            const uint32_t ptIdx = static_cast<uint32_t>(m_frozenPoints.Size());
            (void)m_frozenPoints.TryPushBack(Vec2(static_cast<float>(x), static_cast<float>(y)));
            (void)m_frozenOps.TryPushBack(PathOp{k == 0u ? PathOpKind::MoveTo : PathOpKind::LineTo, ptIdx, 1u});
        }
    }

    RecordedCommand cmd{};
    cmd.kind = DrawCmdKind::PathStroke;
    cmd.targetTransform = m_targetTransform;
    cmd.ancestorOpacity = m_ancestorOpacity;
    cmd.firstOp = baseOp;
    cmd.opCount = static_cast<uint32_t>(m_frozenOps.Size()) - baseOp;
    cmd.strokeStyle = style;
    (void)m_commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<void> Painter2D::StrokeDashedPolyline(Span<const Vec2> points, bool closed, float dashLength, float gapLength,
                                             float phaseOffset, const StrokeStyle2D& style,
                                             GeometryRejectInfo* outReject) noexcept {
    DashPattern2D pattern{};
    pattern.lengths[0] = dashLength;
    pattern.lengths[1] = gapLength;
    pattern.count = 2u;
    pattern.phaseOffset = phaseOffset;
    return StrokeDashedPolyline(points, closed, pattern, style, outReject);
}

Result<void> Painter2D::StrokeDashedPolyline(Span<const Vec2> points, bool closed, const DashPattern2D& pattern,
                                             const StrokeStyle2D& style, GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "Painter2D not initialized", 177u);
    }
    if (points.Size() < 2u) {
        return SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InvalidArgument,
                                "StrokeDashedPolyline requires at least 2 points", 178u);
    }
    if (!IsFiniteTransform2D(m_targetTransform) || !IsFiniteFloat(m_ancestorOpacity) ||
        !IsFiniteFloat(pattern.phaseOffset) || !IsFiniteFloat(style.strip.widthStart) ||
        !IsFiniteFloat(style.strip.widthEnd)) {
        return SetPainterReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                "StrokeDashedPolyline requires finite transform, opacity, phase, and widths", 179u);
    }
    if (style.strip.widthStart < 0.0f || style.strip.widthEnd < 0.0f ||
        !(style.strip.widthStart > 0.0f || style.strip.widthEnd > 0.0f)) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "StrokeDashedPolyline requires positive stroke width", 180u);
    }
    for (size_t i = 0u; i < points.Size(); ++i) {
        if (!points[i].IsFinite()) {
            return SetPainterReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                    "StrokeDashedPolyline contains non-finite vertex", 181u, 0u,
                                    static_cast<uint32_t>(i));
        }
    }
    if (pattern.count == 0u || pattern.count > DashPattern2D::kMaxEntries) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "StrokeDashedPolyline requires 1..8 dash pattern entries", 182u);
    }

    double eff[DashPattern2D::kMaxEntries * 2u] = {};
    uint32_t effCount = pattern.count;
    double period = 0.0;
    for (uint32_t i = 0u; i < pattern.count; ++i) {
        const float v = pattern.lengths[i];
        if (!IsFiniteFloat(v) || v < 0.0f) {
            return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                    "StrokeDashedPolyline pattern entries must be finite and non-negative", 183u, 0u,
                                    i);
        }
        eff[i] = static_cast<double>(v);
        period += eff[i];
    }
    if ((pattern.count % 2u) != 0u) {
        for (uint32_t i = 0u; i < pattern.count; ++i) {
            eff[pattern.count + i] = eff[i];
        }
        effCount = pattern.count * 2u;
        period *= 2.0;
    }
    if (!(period > 1e-6)) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                "StrokeDashedPolyline pattern total length must be positive", 184u);
    }

    // Check if there is any positive dash entry at all (e.g., dash=0, gap=10 -> empty output).
    bool hasAnyDash = false;
    bool hasAnyGap = false;
    for (uint32_t i = 0u; i < effCount; ++i) {
        if ((i % 2u) == 0u && eff[i] > 1e-9) hasAnyDash = true;
        if ((i % 2u) == 1u && eff[i] > 1e-9) hasAnyGap = true;
    }
    if (!hasAnyDash) {
        return Result<void>::Success();
    }

    // Solid fallback when no positive gap exists: preserve full polyline/closed loop cleanly.
    if (!hasAnyGap) {
        const uint32_t baseOp = static_cast<uint32_t>(m_frozenOps.Size());
        const size_t opExtra = points.Size() + (closed ? 1u : 0u);
        if (!EnsureSpace(m_frozenOps, opExtra) || !EnsureSpace(m_frozenPoints, points.Size()) ||
            !EnsureSpace(m_commands, 1u)) {
            return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                    "StrokeDashedPolyline solid allocation failed", 185u);
        }
        for (size_t i = 0u; i < points.Size(); ++i) {
            const uint32_t ptIdx = static_cast<uint32_t>(m_frozenPoints.Size());
            (void)m_frozenPoints.TryPushBack(points[i]);
            (void)m_frozenOps.TryPushBack(PathOp{i == 0u ? PathOpKind::MoveTo : PathOpKind::LineTo, ptIdx, 1u});
        }
        if (closed) {
            (void)m_frozenOps.TryPushBack(PathOp{PathOpKind::Close, 0u, 0u});
        }
        RecordedCommand cmd{};
        cmd.kind = DrawCmdKind::PathStroke;
        cmd.targetTransform = m_targetTransform;
        cmd.ancestorOpacity = m_ancestorOpacity;
        cmd.firstOp = baseOp;
        cmd.opCount = static_cast<uint32_t>(m_frozenOps.Size()) - baseOp;
        cmd.strokeStyle = style;
        (void)m_commands.TryPushBack(cmd);
        return Result<void>::Success();
    }

    // Normalize phase into [0, period) and advance pattern cursor.
    double phase = std::fmod(static_cast<double>(pattern.phaseOffset), period);
    if (phase < 0.0) {
        phase += period;
    }
    uint32_t patIdx = 0u;
    while (eff[patIdx] <= 1e-12) {
        patIdx = (patIdx + 1u) % effCount;
    }
    double patRem = eff[patIdx];
    double remPhase = phase;
    while (remPhase >= patRem - 1e-12) {
        remPhase -= patRem;
        if (remPhase < 0.0) remPhase = 0.0;
        patIdx = (patIdx + 1u) % effCount;
        while (eff[patIdx] <= 1e-12) {
            patIdx = (patIdx + 1u) % effCount;
        }
        patRem = eff[patIdx];
        if (remPhase <= 1e-12) {
            remPhase = 0.0;
            break;
        }
    }
    patRem -= remPhase;

    // Stage dash sub-polylines into flat reusable workspace buffers (0 steady-state heap allocations).
    SubmitWorkspace& ws = *m_workspace;
    ws.dashPoints.Clear();
    ws.dashStarts.Clear();
    ws.dashCounts.Clear();
    ws.dashCur.Clear();
    ws.dashMerged.Clear();
    Array<Vec2>& dashPoints = ws.dashPoints;
    Array<uint32_t>& dashStarts = ws.dashStarts;
    Array<uint32_t>& dashCounts = ws.dashCounts;
    Array<Vec2>& curDash = ws.dashCur;
    uint32_t stepBudget = m_budget.maxTotalWorkQuota;
    const size_t edgeCount = closed ? points.Size() : (points.Size() - 1u);

    auto pushDashPoint = [&](Vec2 p) noexcept -> bool {
        if (!curDash.IsEmpty()) {
            const Vec2& last = curDash[curDash.Size() - 1u];
            if (DistD(Vec2D{last.x, last.y}, Vec2D{p.x, p.y}) <= 1e-6) {
                return true;
            }
        }
        if (!EnsureSpace(curDash, 1u)) {
            return false;
        }
        (void)curDash.TryPushBack(p);
        return true;
    };

    auto flushCurrentDash = [&]() noexcept -> bool {
        if (curDash.Size() >= 2u) {
            if (!EnsureSpace(dashStarts, 1u) || !EnsureSpace(dashCounts, 1u) ||
                !EnsureSpace(dashPoints, curDash.Size())) {
                return false;
            }
            const uint32_t startIdx = static_cast<uint32_t>(dashPoints.Size());
            for (size_t k = 0u; k < curDash.Size(); ++k) {
                (void)dashPoints.TryPushBack(curDash[k]);
            }
            (void)dashStarts.TryPushBack(startIdx);
            (void)dashCounts.TryPushBack(static_cast<uint32_t>(curDash.Size()));
        }
        curDash.Clear();
        return true;
    };

    for (size_t e = 0u; e < edgeCount; ++e) {
        const Vec2 a = points[e];
        const Vec2 b = points[(e + 1u) % points.Size()];
        const double segLen = DistD(Vec2D{a.x, a.y}, Vec2D{b.x, b.y});
        if (!(segLen > 1e-9)) {
            continue;
        }
        double cursor = 0.0;
        if ((patIdx % 2u) == 0u) {
            if (!pushDashPoint(a)) {
                return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                        "StrokeDashedPolyline dash point allocation failed", 186u);
            }
        }
        while (cursor < segLen - 1e-9) {
            if (stepBudget == 0u) {
                return SetPainterReject(outReject, GeometryRejectKind::QuotaExceeded, ErrorCode::QuotaExceeded,
                                        "StrokeDashedPolyline exceeded work quota (dash pattern too fine)", 187u);
            }
            --stepBudget;

            const double remainingEdge = segLen - cursor;
            const double step = (patRem < remainingEdge) ? patRem : remainingEdge;
            const double nextCursor = cursor + step;
            const double t = nextCursor / segLen;
            const Vec2 pt(static_cast<float>(static_cast<double>(a.x) + (static_cast<double>(b.x) - a.x) * t),
                          static_cast<float>(static_cast<double>(a.y) + (static_cast<double>(b.y) - a.y) * t));

            if ((patIdx % 2u) == 0u) {
                if (!pushDashPoint(pt)) {
                    return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                            "StrokeDashedPolyline dash point allocation failed", 188u);
                }
            }

            cursor = nextCursor;
            patRem -= step;

            if (patRem <= 1e-9) {
                const bool wasDash = ((patIdx % 2u) == 0u);
                patIdx = (patIdx + 1u) % effCount;
                while (eff[patIdx] <= 1e-12) {
                    patIdx = (patIdx + 1u) % effCount;
                }
                patRem = eff[patIdx];
                const bool isDashNow = ((patIdx % 2u) == 0u);
                if (wasDash && !isDashNow) {
                    if (!flushCurrentDash()) {
                        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded,
                                                ErrorCode::OutOfMemory, "StrokeDashedPolyline dash commit failed",
                                                189u);
                    }
                } else if (!wasDash && isDashNow && cursor < segLen - 1e-9) {
                    if (!pushDashPoint(pt)) {
                        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded,
                                                ErrorCode::OutOfMemory, "StrokeDashedPolyline dash start failed",
                                                190u);
                    }
                }
            }
        }
    }

    if (!flushCurrentDash()) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "StrokeDashedPolyline final dash flush failed", 191u);
    }

    if (dashStarts.IsEmpty()) {
        return Result<void>::Success();
    }

    // If closed polyline has a dash wrapping across points[0], merge last dash + first dash to preserve join!
    bool wrappedFirst = false;
    if (closed && dashStarts.Size() >= 2u) {
        const uint32_t firstStart = dashStarts[0];
        const uint32_t firstCount = dashCounts[0];
        const size_t lastIdx = dashStarts.Size() - 1u;
        const uint32_t lastStart = dashStarts[lastIdx];
        const uint32_t lastCount = dashCounts[lastIdx];
        const Vec2& lastEnd = dashPoints[lastStart + lastCount - 1u];
        const Vec2& firstStartPt = dashPoints[firstStart];
        if (DistD(Vec2D{lastEnd.x, lastEnd.y}, Vec2D{firstStartPt.x, firstStartPt.y}) <= 1e-5) {
            if (!EnsureSpace(ws.dashMerged, static_cast<size_t>(lastCount) + static_cast<size_t>(firstCount))) {
                return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                        "StrokeDashedPolyline wrap merge allocation failed", 192u);
            }
            for (uint32_t k = 0u; k < lastCount; ++k) (void)ws.dashMerged.TryPushBack(dashPoints[lastStart + k]);
            for (uint32_t k = 1u; k < firstCount; ++k) (void)ws.dashMerged.TryPushBack(dashPoints[firstStart + k]);
            dashStarts.PopBack();
            dashCounts.PopBack();
            wrappedFirst = true;
        }
    }

    size_t totalOps = 0u;
    for (size_t d = 0u; d < dashStarts.Size(); ++d) {
        totalOps += (d == 0u && wrappedFirst) ? ws.dashMerged.Size() : static_cast<size_t>(dashCounts[d]);
    }
    if (!EnsureSpace(m_frozenOps, totalOps) || !EnsureSpace(m_frozenPoints, totalOps) || !EnsureSpace(m_commands, 1u)) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "StrokeDashedPolyline frozen path allocation failed", 193u);
    }

    const uint32_t baseOp = static_cast<uint32_t>(m_frozenOps.Size());
    for (size_t d = 0u; d < dashStarts.Size(); ++d) {
        const Vec2* spData = (d == 0u && wrappedFirst) ? ws.dashMerged.Data() : (dashPoints.Data() + dashStarts[d]);
        const size_t spSize = (d == 0u && wrappedFirst) ? ws.dashMerged.Size() : static_cast<size_t>(dashCounts[d]);
        for (size_t k = 0u; k < spSize; ++k) {
            const uint32_t ptIdx = static_cast<uint32_t>(m_frozenPoints.Size());
            (void)m_frozenPoints.TryPushBack(spData[k]);
            (void)m_frozenOps.TryPushBack(PathOp{k == 0u ? PathOpKind::MoveTo : PathOpKind::LineTo, ptIdx, 1u});
        }
    }

    RecordedCommand cmd{};
    cmd.kind = DrawCmdKind::PathStroke;
    cmd.targetTransform = m_targetTransform;
    cmd.ancestorOpacity = m_ancestorOpacity;
    cmd.firstOp = baseOp;
    cmd.opCount = static_cast<uint32_t>(m_frozenOps.Size()) - baseOp;
    cmd.strokeStyle = style;
    (void)m_commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<void> Painter2D::DrawNineSlice(const NineSliceDesc& desc, GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                "Painter2D not initialized", 194u);
    }
    if (!IsFiniteTransform2D(m_targetTransform) || !IsFiniteFloat(m_ancestorOpacity)) {
        return SetPainterReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                "DrawNineSlice requires finite transform and opacity", 195u);
    }
    // Validate descriptor eagerly so invalid calls fail closed immediately at record time.
    FixedArray<Vertex2D, 16> probeVerts{};
    FixedArray<uint16_t, 54> probeIdx{};
    const Result<void> valid = BuildNineSliceMesh(desc, probeVerts, probeIdx, outReject);
    if (valid.IsErr()) {
        return valid;
    }
    if (!EnsureSpace(m_commands, 1u)) {
        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                "DrawNineSlice command allocation failed", 196u);
    }
    RecordedCommand cmd{};
    cmd.kind = DrawCmdKind::NineSlice;
    cmd.targetTransform = m_targetTransform;
    cmd.ancestorOpacity = m_ancestorOpacity;
    cmd.nineSlice = desc;
    (void)m_commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<PainterStats> Painter2D::Submit(IGeometryReservationSink& sink, const GeometrySubmitMeta& baseMeta,
                                       const GeometryBatchLimits& limits, GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        const Result<void> err =
            SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                             "Painter2D not initialized", 100u);
        return Result<PainterStats>::Failure(err.GetError());
    }
    // Unconsumed active path causes Submit failure (geometry.md §5.1).
    if (m_pathActive && !m_pathConsumed && !m_activeOps.IsEmpty()) {
        const Result<void> err =
            SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                             "unconsumed active path at Submit; call Fill, Stroke, or Cancel", 101u);
        return Result<PainterStats>::Failure(err.GetError());
    }
    if (m_commands.IsEmpty()) {
        return Result<PainterStats>::Success(PainterStats{});
    }

    PainterStats stats{};
    stats.commandCount = static_cast<uint32_t>(m_commands.Size());
    SubmitWorkspace& ws = *m_workspace;
    PainterBatchBuilder& builder = ws.batchBuilder;
    builder.Reset(limits);
    ws.scratch.Reset();
    struct ScratchResetGuard {
        PainterScratchAllocator& arena;
        ~ScratchResetGuard() { arena.Reset(); }
    } scratchGuard{ws.scratch};
    const AllocatorContext scratchAlloc = ws.scratch.Context();

    uint32_t remainingQuota = m_budget.maxTotalWorkQuota;

    // Helper: flatten frozen ops of a command into flat reusable subpath arrays (0 steady-state allocations).
    auto flattenFrozenOps = [&](const RecordedCommand& cmd, double tolerancePx, Array<Vec2>& outSubpathPoints,
                                Array<uint32_t>& outSubpathStarts, Array<uint32_t>& outSubpathCounts,
                                Array<uint8_t>& outClosedFlags, uint32_t& ioSplits,
                                uint32_t cmdIdx) noexcept -> Result<void> {
        outSubpathPoints.Clear();
        outSubpathStarts.Clear();
        outSubpathCounts.Clear();
        outClosedFlags.Clear();
        Vec2 currentPt{};
        Vec2 subpathStart{};
        bool hasCur = false;

        for (uint32_t i = 0u; i < cmd.opCount; ++i) {
            const PathOp& op = m_frozenOps[cmd.firstOp + i];
            switch (op.kind) {
                case PathOpKind::MoveTo: {
                    if (!EnsureSpace(outSubpathStarts, 1u) || !EnsureSpace(outSubpathCounts, 1u) ||
                        !EnsureSpace(outClosedFlags, 1u) || !EnsureSpace(outSubpathPoints, 1u)) {
                        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                                "subpath list allocation failed", 110u, cmdIdx);
                    }
                    const Vec2 p = m_frozenPoints[op.firstPoint];
                    const uint32_t spStart = static_cast<uint32_t>(outSubpathPoints.Size());
                    (void)outSubpathPoints.TryPushBack(p);
                    (void)outSubpathStarts.TryPushBack(spStart);
                    (void)outSubpathCounts.TryPushBack(1u);
                    (void)outClosedFlags.TryPushBack(0u);
                    currentPt = p;
                    subpathStart = p;
                    hasCur = true;
                    break;
                }
                case PathOpKind::LineTo: {
                    if (!hasCur || outSubpathStarts.IsEmpty()) {
                        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                                "LineTo missing subpath", 112u, cmdIdx);
                    }
                    const Vec2 p = m_frozenPoints[op.firstPoint];
                    if (!EnsureSpace(outSubpathPoints, 1u)) {
                        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                                "subpath LineTo allocation failed", 113u, cmdIdx);
                    }
                    (void)outSubpathPoints.TryPushBack(p);
                    ++outSubpathCounts[outSubpathCounts.Size() - 1u];
                    currentPt = p;
                    break;
                }
                case PathOpKind::QuadTo: {
                    if (!hasCur || outSubpathStarts.IsEmpty()) {
                        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                                "QuadTo missing subpath", 114u, cmdIdx);
                    }
                    const Vec2 c = m_frozenPoints[op.firstPoint];
                    const Vec2 e = m_frozenPoints[op.firstPoint + 1u];
                    const size_t beforeSz = outSubpathPoints.Size();
                    const Result<void> tr = GeometryTessellator2D::TessellateQuadBezier(
                        scratchAlloc, currentPt, c, e, cmd.targetTransform, tolerancePx, m_budget.maxSubdivisionDepth,
                        m_budget.maxCurveSegments, remainingQuota, outSubpathPoints, &ioSplits, outReject);
                    if (tr.IsErr()) {
                        if (outReject != nullptr) outReject->pathIndex = cmdIdx;
                        return tr;
                    }
                    outSubpathCounts[outSubpathCounts.Size() - 1u] +=
                        static_cast<uint32_t>(outSubpathPoints.Size() - beforeSz);
                    currentPt = e;
                    break;
                }
                case PathOpKind::CubicTo: {
                    if (!hasCur || outSubpathStarts.IsEmpty()) {
                        return SetPainterReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                                "CubicTo missing subpath", 115u, cmdIdx);
                    }
                    const Vec2 c1 = m_frozenPoints[op.firstPoint];
                    const Vec2 c2 = m_frozenPoints[op.firstPoint + 1u];
                    const Vec2 e = m_frozenPoints[op.firstPoint + 2u];
                    const size_t beforeSz = outSubpathPoints.Size();
                    const Result<void> tr = GeometryTessellator2D::TessellateCubicBezier(
                        scratchAlloc, currentPt, c1, c2, e, cmd.targetTransform, tolerancePx,
                        m_budget.maxSubdivisionDepth, m_budget.maxCurveSegments, remainingQuota, outSubpathPoints,
                        &ioSplits, outReject);
                    if (tr.IsErr()) {
                        if (outReject != nullptr) outReject->pathIndex = cmdIdx;
                        return tr;
                    }
                    outSubpathCounts[outSubpathCounts.Size() - 1u] +=
                        static_cast<uint32_t>(outSubpathPoints.Size() - beforeSz);
                    currentPt = e;
                    break;
                }
                case PathOpKind::Close: {
                    if (!outClosedFlags.IsEmpty()) {
                        outClosedFlags[outClosedFlags.Size() - 1u] = 1u;
                        currentPt = subpathStart;
                    }
                    break;
                }
            }
        }
        return Result<void>::Success();
    };

    // Helper: execute a tessellation function with optional declared coarser tolerance fallback sharing total quota.
    auto runWithToleranceFallback = [&](auto&& fn, uint32_t& outTier) noexcept -> Result<void> {
        outTier = 0u;
        const Result<void> primary = fn(static_cast<double>(m_budget.primaryTolerancePx));
        if (primary.IsOk()) {
            return primary;
        }
        if (m_budget.allowFallbackTier && primary.GetError().code == ErrorCode::QuotaExceeded &&
            remainingQuota > 0u) {
            outTier = 1u;
            return fn(static_cast<double>(m_budget.fallbackTolerancePx));
        }
        return primary;
    };

    for (uint32_t cmdIdx = 0u; cmdIdx < static_cast<uint32_t>(m_commands.Size()); ++cmdIdx) {
        ws.scratch.Reset();
        const RecordedCommand& cmd = m_commands[cmdIdx];
        const bool negDet = (cmd.targetTransform.Determinant() < 0.0f);

        switch (cmd.kind) {
            case DrawCmdKind::PathFill: {
                uint32_t tier = 0u;
                const Result<void> fl = runWithToleranceFallback(
                    [&](double tol) noexcept {
                        return flattenFrozenOps(cmd, tol, ws.subpathPoints, ws.subpathStarts, ws.subpathCounts,
                                                ws.closedFlags, stats.curveSplits, cmdIdx);
                    },
                    tier);
                if (fl.IsErr()) {
                    return Result<PainterStats>::Failure(fl.GetError());
                }
                if (tier > stats.actualToleranceTier) stats.actualToleranceTier = tier;

                if (ws.subpathStarts.Size() != 1u || ws.closedFlags[0] == 0u) {
                    const Result<void> err =
                        SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InvalidArgument,
                                         "PathFill requires single closed subpath", 120u, cmdIdx);
                    return Result<PainterStats>::Failure(err.GetError());
                }

                TriangulationOptions triOpts{};
                triOpts.maxWorkQuota = remainingQuota;
                triOpts.maxIntersectionTests = m_budget.maxIntersectionTests;
                triOpts.maxPointInTriangleTests = m_budget.maxPointInTriangleTests;

                Array<Vec2>& cleaned = ws.cleaned;
                Array<uint32_t>& triIndices = ws.triIndices;
                cleaned.Clear();
                triIndices.Clear();
                TriangulationStats triStats{};
                const Span<const Vec2> sp0(ws.subpathPoints.Data() + ws.subpathStarts[0], ws.subpathCounts[0]);
                const Result<void> tri = GeometryTessellator2D::TriangulateSimplePolygon(
                    scratchAlloc, sp0, triOpts, cleaned, triIndices, &triStats, outReject);
                if (tri.IsErr()) {
                    if (outReject != nullptr) outReject->pathIndex = cmdIdx;
                    return Result<PainterStats>::Failure(tri.GetError());
                }

                const uint32_t triWork = triStats.intersectionTests + triStats.pointInTriangleTests;
                remainingQuota = (triWork < remainingQuota) ? (remainingQuota - triWork) : 0u;
                stats.intersectionTests += triStats.intersectionTests;
                stats.pointInTriangleTests += triStats.pointInTriangleTests;

                // Build target-space vertices.
                const bool useAA = (cmd.fillStyle.aaMode == AAMode2D::Fringe1Px);
                const uint32_t col =
                    useAA ? ToPremulWithOpacity(cmd.fillStyle.colorRGBA, cmd.ancestorOpacity,
                                                cmd.fillStyle.premultipliedColor)
                          : EffectiveColorRGBA8(cmd.fillStyle.colorRGBA, cmd.ancestorOpacity,
                                                cmd.fillStyle.premultipliedColor);

                Array<Vertex2D>& verts = ws.verts;
                verts.Clear();
                if (!EnsureSpace(verts, cleaned.Size() * (useAA ? 2u : 1u))) {
                    return Result<PainterStats>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Painter"),
                                                               StringView("fill vertex allocation failed"), 121u});
                }
                for (size_t i = 0u; i < cleaned.Size(); ++i) {
                    const Vec2 tp = cmd.targetTransform.Apply(cleaned[i]);
                    Vertex2D v{};
                    v.x = tp.x;
                    v.y = tp.y;
                    v.colorRGBA = col;
                    v.u = 0.0f;
                    v.v = 0.0f;
                    (void)verts.TryPushBack(v);
                }

                // Determine contour winding in target space for AA fringe.
                AAMode2D resolvedAA = cmd.fillStyle.aaMode;
                if (useAA) {
                    Array<uint32_t>& contour = ws.contour;
                    contour.Clear();
                    if (!EnsureSpace(contour, cleaned.Size())) {
                        return Result<PainterStats>::Failure(Error{ErrorCode::OutOfMemory,
                                                                   StringView("Geometry.Painter"),
                                                                   StringView("AA contour allocation failed"), 122u});
                    }
                    // Order contour with positive target-space signed area.
                    const bool targetContourReversed = (triStats.inputWasReversed != negDet);
                    for (size_t i = 0u; i < cleaned.Size(); ++i) {
                        const uint32_t idx = targetContourReversed
                                                 ? static_cast<uint32_t>(cleaned.Size() - 1u - i)
                                                 : static_cast<uint32_t>(i);
                        (void)contour.TryPushBack(idx);
                    }
                    if (!TryAppendAAFringeClosedContour(scratchAlloc, verts, triIndices, contour.AsSpan(), 1.0)) {
                        if (cmd.fillStyle.aaFallback == AAFallbackPolicy::StrictReject) {
                            const Result<void> err =
                                SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology,
                                                 ErrorCode::InvalidState,
                                                 "1px AA fringe self-intersected or flipped under StrictReject", 123u,
                                                 cmdIdx);
                            return Result<PainterStats>::Failure(err.GetError());
                        }
                        resolvedAA = (cmd.fillStyle.aaFallback == AAFallbackPolicy::FallbackToMsaa)
                                         ? AAMode2D::MsaaFallback
                                         : AAMode2D::None;
                    }
                }
                stats.actualAAMode = resolvedAA;

                const Result<void> ar = builder.AppendIndexedMesh(verts.AsSpan(), triIndices.AsSpan(), negDet, outReject);
                if (ar.IsErr()) return Result<PainterStats>::Failure(ar.GetError());
                break;
            }

            case DrawCmdKind::PathStroke: {
                uint32_t tier = 0u;
                const Result<void> fl = runWithToleranceFallback(
                    [&](double tol) noexcept {
                        return flattenFrozenOps(cmd, tol, ws.subpathPoints, ws.subpathStarts, ws.subpathCounts,
                                                ws.closedFlags, stats.curveSplits, cmdIdx);
                    },
                    tier);
                if (fl.IsErr()) return Result<PainterStats>::Failure(fl.GetError());
                if (tier > stats.actualToleranceTier) stats.actualToleranceTier = tier;

                for (size_t spIdx = 0u; spIdx < ws.subpathStarts.Size(); ++spIdx) {
                    const uint32_t spCount = ws.subpathCounts[spIdx];
                    if (spCount < 2u) continue;
                    const Vec2* spData = ws.subpathPoints.Data() + ws.subpathStarts[spIdx];
                    Array<PolylinePoint>& poly = ws.poly;
                    poly.Clear();
                    if (!EnsureSpace(poly, spCount)) {
                        return Result<PainterStats>::Failure(Error{ErrorCode::OutOfMemory,
                                                                   StringView("Geometry.Painter"),
                                                                   StringView("stroke polyline allocation failed"),
                                                                   125u});
                    }
                    for (uint32_t k = 0u; k < spCount; ++k) {
                        PolylinePoint pp{};
                        pp.position = spData[k];
                        (void)poly.TryPushBack(pp);
                    }
                    StripStyle ss = cmd.strokeStyle.strip;
                    ss.closed = (ws.closedFlags[spIdx] != 0u);
                    ss.tolerancePx =
                        (tier == 0u) ? m_budget.primaryTolerancePx : m_budget.fallbackTolerancePx;

                    ws.tempSink.ResetFrame();
                    ws.scratch.Reset();
                    const Result<StripExtractionStats> sr = StripMeshGenerator2D::ExtractPolyline(
                        scratchAlloc, ws.tempSink, poly.AsSpan(), ss, Transform2D::Identity(), cmd.targetTransform,
                        cmd.ancestorOpacity, baseMeta, limits, outReject);
                    if (sr.IsErr()) return Result<PainterStats>::Failure(sr.GetError());

                    const Result<void> am = builder.AppendMemorySink(ws.tempSink, outReject);
                    if (am.IsErr()) return Result<PainterStats>::Failure(am.GetError());
                }
                break;
            }

            case DrawCmdKind::ArcStroke: {
                const double absSweep = std::fabs(static_cast<double>(cmd.sweepAngle));
                uint32_t segs = 0u;
                double sagitta = 0.0;
                uint32_t tier = 0u;
                const Result<void> arRes = runWithToleranceFallback(
                    [&](double tol) noexcept -> Result<void> {
                        const Result<uint32_t> sr = GeometryTessellator2D::ComputeArcSegments(
                            static_cast<double>(cmd.outerRadius), absSweep, cmd.targetTransform, tol,
                            m_budget.maxArcSegments, &sagitta, outReject);
                        if (sr.IsErr()) return Result<void>::Failure(sr.GetError());
                        segs = sr.Value();
                        return Result<void>::Success();
                    },
                    tier);
                if (arRes.IsErr()) return Result<PainterStats>::Failure(arRes.GetError());
                if (tier > stats.actualToleranceTier) stats.actualToleranceTier = tier;
                if (sagitta > stats.maxArcSagittaPx) stats.maxArcSagittaPx = sagitta;
                if (segs == 0u) break;

                const bool isFullCircle = (absSweep >= kTwoPiD - 1e-4);
                const uint32_t ptCount = isFullCircle ? segs : (segs + 1u);
                Array<PolylinePoint>& poly = ws.poly;
                poly.Clear();
                if (!EnsureSpace(poly, ptCount)) {
                    return Result<PainterStats>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Painter"),
                                                               StringView("arc polyline allocation failed"), 126u});
                }
                for (uint32_t k = 0u; k < ptCount; ++k) {
                    const double ang = static_cast<double>(cmd.startAngle) +
                                       static_cast<double>(cmd.sweepAngle) *
                                           (static_cast<double>(k) / static_cast<double>(segs));
                    PolylinePoint pp{};
                    pp.position = Vec2(
                        cmd.centerOrMin.x + static_cast<float>(std::cos(ang) * cmd.outerRadius),
                        cmd.centerOrMin.y + static_cast<float>(std::sin(ang) * cmd.outerRadius));
                    (void)poly.TryPushBack(pp);
                }

                StripStyle ss = cmd.strokeStyle.strip;
                ss.closed = isFullCircle;
                ws.tempSink.ResetFrame();

                const Result<StripExtractionStats> sr = StripMeshGenerator2D::ExtractPolyline(
                    scratchAlloc, ws.tempSink, poly.AsSpan(), ss, Transform2D::Identity(), cmd.targetTransform,
                    cmd.ancestorOpacity, baseMeta, limits, outReject);
                if (sr.IsErr()) return Result<PainterStats>::Failure(sr.GetError());

                const Result<void> am = builder.AppendMemorySink(ws.tempSink, outReject);
                if (am.IsErr()) return Result<PainterStats>::Failure(am.GetError());
                break;
            }

            case DrawCmdKind::SectorFill: {
                const double absSweep = std::fabs(static_cast<double>(cmd.sweepAngle));
                uint32_t segs = 0u;
                double sagitta = 0.0;
                uint32_t tier = 0u;
                if (cmd.explicitSegments > 0u) {
                    segs = cmd.explicitSegments;
                    const double R = static_cast<double>(cmd.outerRadius) * MaxSingularValue2x2(cmd.targetTransform);
                    const double halfAngle = absSweep / (2.0 * static_cast<double>(segs));
                    sagitta = R * (1.0 - std::cos(halfAngle));
                } else {
                    const Result<void> arRes = runWithToleranceFallback(
                        [&](double tol) noexcept -> Result<void> {
                            const Result<uint32_t> sr = GeometryTessellator2D::ComputeArcSegments(
                                static_cast<double>(cmd.outerRadius), absSweep, cmd.targetTransform, tol,
                                m_budget.maxArcSegments, &sagitta, outReject);
                            if (sr.IsErr()) return Result<void>::Failure(sr.GetError());
                            segs = sr.Value();
                            return Result<void>::Success();
                        },
                        tier);
                    if (arRes.IsErr()) return Result<PainterStats>::Failure(arRes.GetError());
                }
                if (tier > stats.actualToleranceTier) stats.actualToleranceTier = tier;
                if (sagitta > stats.maxArcSagittaPx) stats.maxArcSagittaPx = sagitta;
                if (segs == 0u) break;

                const bool isFullCircle = (absSweep >= kTwoPiD - 1e-4);
                const bool useAA = (cmd.fillStyle.aaMode == AAMode2D::Fringe1Px);
                const uint32_t col =
                    useAA ? ToPremulWithOpacity(cmd.fillStyle.colorRGBA, cmd.ancestorOpacity,
                                                cmd.fillStyle.premultipliedColor)
                          : EffectiveColorRGBA8(cmd.fillStyle.colorRGBA, cmd.ancestorOpacity,
                                                cmd.fillStyle.premultipliedColor);

                const uint32_t rimCount = isFullCircle ? segs : (segs + 1u);
                Array<Vertex2D>& verts = ws.verts;
                Array<uint32_t>& indices = ws.indices;
                verts.Clear();
                indices.Clear();
                if (!EnsureSpace(verts, 1u + rimCount * 2u) || !EnsureSpace(indices, segs * 3u + (rimCount + 1u) * 6u)) {
                    return Result<PainterStats>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Painter"),
                                                               StringView("sector mesh allocation failed"), 127u});
                }

                // Vertex 0: center.
                const Vec2 cTarget = cmd.targetTransform.Apply(cmd.centerOrMin);
                (void)verts.TryPushBack(Vertex2D{cTarget.x, cTarget.y, col, 0.5f, 0.5f});

                for (uint32_t k = 0u; k < rimCount; ++k) {
                    const double ang = static_cast<double>(cmd.startAngle) +
                                       static_cast<double>(cmd.sweepAngle) *
                                           (static_cast<double>(k) / static_cast<double>(segs));
                    const Vec2 localPt(
                        cmd.centerOrMin.x + static_cast<float>(std::cos(ang) * cmd.outerRadius),
                        cmd.centerOrMin.y + static_cast<float>(std::sin(ang) * cmd.outerRadius));
                    const Vec2 tp = cmd.targetTransform.Apply(localPt);
                    (void)verts.TryPushBack(Vertex2D{tp.x, tp.y, col,
                                                     0.5f + 0.5f * static_cast<float>(std::cos(ang)),
                                                     0.5f + 0.5f * static_cast<float>(std::sin(ang))});
                }

                const bool sweepNeg = (cmd.sweepAngle < 0.0f);
                const bool flipTri = (sweepNeg != negDet);
                for (uint32_t k = 0u; k < segs; ++k) {
                    const uint32_t r0 = 1u + k;
                    const uint32_t r1 = isFullCircle ? (1u + ((k + 1u) % segs)) : (1u + k + 1u);
                    if (!flipTri) {
                        (void)indices.TryPushBack(0u);
                        (void)indices.TryPushBack(r0);
                        (void)indices.TryPushBack(r1);
                    } else {
                        (void)indices.TryPushBack(0u);
                        (void)indices.TryPushBack(r1);
                        (void)indices.TryPushBack(r0);
                    }
                }

                AAMode2D resolvedAA = cmd.fillStyle.aaMode;
                if (useAA) {
                    // Build exposed outer contour in positive target-space winding.
                    Array<uint32_t>& contour = ws.contour;
                    contour.Clear();
                    const uint32_t contourLen = isFullCircle ? rimCount : (1u + rimCount);
                    if (!EnsureSpace(contour, contourLen)) {
                        return Result<PainterStats>::Failure(Error{ErrorCode::OutOfMemory,
                                                                   StringView("Geometry.Painter"),
                                                                   StringView("sector AA contour failed"), 128u});
                    }
                    if (!flipTri) {
                        if (!isFullCircle) (void)contour.TryPushBack(0u);
                        for (uint32_t k = 0u; k < rimCount; ++k) (void)contour.TryPushBack(1u + k);
                    } else {
                        if (!isFullCircle) (void)contour.TryPushBack(0u);
                        for (uint32_t k = 0u; k < rimCount; ++k) (void)contour.TryPushBack(1u + rimCount - 1u - k);
                    }
                    if (!TryAppendAAFringeClosedContour(scratchAlloc, verts, indices, contour.AsSpan(), 1.0)) {
                        if (cmd.fillStyle.aaFallback == AAFallbackPolicy::StrictReject) {
                            const Result<void> err = SetPainterReject(
                                outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InvalidState,
                                "sector AA fringe failed under StrictReject", 129u, cmdIdx);
                            return Result<PainterStats>::Failure(err.GetError());
                        }
                        resolvedAA = (cmd.fillStyle.aaFallback == AAFallbackPolicy::FallbackToMsaa)
                                         ? AAMode2D::MsaaFallback
                                         : AAMode2D::None;
                    }
                }
                stats.actualAAMode = resolvedAA;

                const Result<void> am = builder.AppendIndexedMesh(verts.AsSpan(), indices.AsSpan(), false, outReject);
                if (am.IsErr()) return Result<PainterStats>::Failure(am.GetError());
                break;
            }

            case DrawCmdKind::RingFill: {
                const double absSweep = std::fabs(static_cast<double>(cmd.sweepAngle));
                uint32_t segs = 0u;
                double sagitta = 0.0;
                uint32_t tier = 0u;
                if (cmd.explicitSegments > 0u) {
                    segs = cmd.explicitSegments;
                    const double R = static_cast<double>(cmd.outerRadius) * MaxSingularValue2x2(cmd.targetTransform);
                    const double halfAngle = absSweep / (2.0 * static_cast<double>(segs));
                    sagitta = R * (1.0 - std::cos(halfAngle));
                } else {
                    // Ring uniformly uses outer radius for subdivision count (geometry.md §5.2).
                    const Result<void> arRes = runWithToleranceFallback(
                        [&](double tol) noexcept -> Result<void> {
                            const Result<uint32_t> sr = GeometryTessellator2D::ComputeArcSegments(
                                static_cast<double>(cmd.outerRadius), absSweep, cmd.targetTransform, tol,
                                m_budget.maxArcSegments, &sagitta, outReject);
                            if (sr.IsErr()) return Result<void>::Failure(sr.GetError());
                            segs = sr.Value();
                            return Result<void>::Success();
                        },
                        tier);
                    if (arRes.IsErr()) return Result<PainterStats>::Failure(arRes.GetError());
                }
                if (tier > stats.actualToleranceTier) stats.actualToleranceTier = tier;
                if (sagitta > stats.maxArcSagittaPx) stats.maxArcSagittaPx = sagitta;
                if (segs == 0u) break;

                const bool isFullCircle = (absSweep >= kTwoPiD - 1e-4);
                const bool useAA = (cmd.fillStyle.aaMode == AAMode2D::Fringe1Px);
                const uint32_t col =
                    useAA ? ToPremulWithOpacity(cmd.fillStyle.colorRGBA, cmd.ancestorOpacity,
                                                cmd.fillStyle.premultipliedColor)
                          : EffectiveColorRGBA8(cmd.fillStyle.colorRGBA, cmd.ancestorOpacity,
                                                cmd.fillStyle.premultipliedColor);

                // Paired inner/outer vertices preserving UV seam: 2*(segs+1) verts, 6*segs indices (geometry.md §6.1).
                const uint32_t pairCount = segs + 1u;
                Array<Vertex2D>& verts = ws.verts;
                Array<uint32_t>& indices = ws.indices;
                verts.Clear();
                indices.Clear();
                if (!EnsureSpace(verts, pairCount * 4u) || !EnsureSpace(indices, segs * 18u + 12u)) {
                    return Result<PainterStats>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Painter"),
                                                               StringView("ring mesh allocation failed"), 130u});
                }

                for (uint32_t k = 0u; k < pairCount; ++k) {
                    const float u = static_cast<float>(k) / static_cast<float>(segs);
                    const double ang = static_cast<double>(cmd.startAngle) +
                                       static_cast<double>(cmd.sweepAngle) * static_cast<double>(u);
                    const double cs = std::cos(ang);
                    const double sn = std::sin(ang);
                    const Vec2 pIn = cmd.targetTransform.Apply(
                        Vec2(cmd.centerOrMin.x + static_cast<float>(cs * cmd.innerRadius),
                             cmd.centerOrMin.y + static_cast<float>(sn * cmd.innerRadius)));
                    const Vec2 pOut = cmd.targetTransform.Apply(
                        Vec2(cmd.centerOrMin.x + static_cast<float>(cs * cmd.outerRadius),
                             cmd.centerOrMin.y + static_cast<float>(sn * cmd.outerRadius)));
                    (void)verts.TryPushBack(Vertex2D{pIn.x, pIn.y, col, u, 0.0f});
                    (void)verts.TryPushBack(Vertex2D{pOut.x, pOut.y, col, u, 1.0f});
                }

                const bool sweepNeg = (cmd.sweepAngle < 0.0f);
                const bool flipTri = (sweepNeg != negDet);
                for (uint32_t k = 0u; k < segs; ++k) {
                    const uint32_t in0 = k * 2u;
                    const uint32_t out0 = in0 + 1u;
                    const uint32_t in1 = (k + 1u) * 2u;
                    const uint32_t out1 = in1 + 1u;
                    if (!flipTri) {
                        (void)indices.TryPushBack(in0);
                        (void)indices.TryPushBack(out0);
                        (void)indices.TryPushBack(out1);
                        (void)indices.TryPushBack(in0);
                        (void)indices.TryPushBack(out1);
                        (void)indices.TryPushBack(in1);
                    } else {
                        (void)indices.TryPushBack(in0);
                        (void)indices.TryPushBack(out1);
                        (void)indices.TryPushBack(out0);
                        (void)indices.TryPushBack(in0);
                        (void)indices.TryPushBack(in1);
                        (void)indices.TryPushBack(out1);
                    }
                }

                AAMode2D resolvedAA = cmd.fillStyle.aaMode;
                if (useAA) {
                    const size_t savedVerts = verts.Size();
                    const size_t savedIndices = indices.Size();
                    bool aaOk = false;
                    if (isFullCircle) {
                        Array<uint32_t>& outerContour = ws.outerContour;
                        Array<uint32_t>& innerContour = ws.innerContour;
                        outerContour.Clear();
                        innerContour.Clear();
                        if (EnsureSpace(outerContour, segs) && EnsureSpace(innerContour, segs)) {
                            for (uint32_t k = 0u; k < segs; ++k) {
                                const uint32_t idx = flipTri ? (segs - 1u - k) : k;
                                (void)outerContour.TryPushBack(idx * 2u + 1u);
                                (void)innerContour.TryPushBack(idx * 2u);
                            }
                            aaOk = TryAppendAAFringeClosedContour(scratchAlloc, verts, indices, outerContour.AsSpan(),
                                                                  1.0) &&
                                   TryAppendAAFringeClosedContour(scratchAlloc, verts, indices, innerContour.AsSpan(),
                                                                  -1.0);
                        }
                    } else {
                        Array<uint32_t>& contour = ws.contour;
                        contour.Clear();
                        if (EnsureSpace(contour, pairCount * 2u)) {
                            if (!flipTri) {
                                for (uint32_t k = 0u; k < pairCount; ++k) (void)contour.TryPushBack(k * 2u + 1u);
                                for (uint32_t k = pairCount; k > 0u; --k) (void)contour.TryPushBack((k - 1u) * 2u);
                            } else {
                                for (uint32_t k = pairCount; k > 0u; --k) (void)contour.TryPushBack((k - 1u) * 2u + 1u);
                                for (uint32_t k = 0u; k < pairCount; ++k) (void)contour.TryPushBack(k * 2u);
                            }
                            aaOk = TryAppendAAFringeClosedContour(scratchAlloc, verts, indices, contour.AsSpan(), 1.0);
                        }
                    }
                    if (!aaOk) {
                        while (verts.Size() > savedVerts) verts.PopBack();
                        while (indices.Size() > savedIndices) indices.PopBack();
                        if (cmd.fillStyle.aaFallback == AAFallbackPolicy::StrictReject) {
                            const Result<void> err = SetPainterReject(
                                outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InvalidState,
                                "ring AA fringe failed under StrictReject", 131u, cmdIdx);
                            return Result<PainterStats>::Failure(err.GetError());
                        }
                        resolvedAA = (cmd.fillStyle.aaFallback == AAFallbackPolicy::FallbackToMsaa)
                                         ? AAMode2D::MsaaFallback
                                         : AAMode2D::None;
                    }
                }
                stats.actualAAMode = resolvedAA;

                const Result<void> am = builder.AppendIndexedMesh(verts.AsSpan(), indices.AsSpan(), false, outReject);
                if (am.IsErr()) return Result<PainterStats>::Failure(am.GetError());
                break;
            }

            case DrawCmdKind::GradientRect: {
                const Vec2 p0 = cmd.centerOrMin;
                const Vec2 sz = cmd.sizeOrAxisStart;
                const FixedArray<Vec2, 4> baseRect = {
                    p0,
                    Vec2(p0.x + sz.x, p0.y),
                    Vec2(p0.x + sz.x, p0.y + sz.y),
                    Vec2(p0.x, p0.y + sz.y),
                };

                const Vec2 axisStart(cmd.innerRadius, cmd.outerRadius);
                const Vec2 axisEnd = cmd.axisEnd;
                const double dx = static_cast<double>(axisEnd.x) - axisStart.x;
                const double dy = static_cast<double>(axisEnd.y) - axisStart.y;
                const double axisLen = std::sqrt(dx * dx + dy * dy);
                const Vec2 axisUnit(static_cast<float>(dx / axisLen), static_cast<float>(dy / axisLen));

                // 3 regions: (-inf, 0], [0, axisLen], [axisLen, +inf)
                Array<Vec2>& regionBefore = ws.regionBefore;
                Array<Vec2>& regionMidTmp = ws.regionMidTmp;
                Array<Vec2>& regionMid = ws.regionMid;
                Array<Vec2>& regionAfter = ws.regionAfter;
                ClipConvexPolygonHalfPlane(m_allocator, baseRect.AsSpan(), axisStart, axisUnit, 0.0, false,
                                           regionBefore);
                ClipConvexPolygonHalfPlane(m_allocator, baseRect.AsSpan(), axisStart, axisUnit, 0.0, true, regionMidTmp);
                ClipConvexPolygonHalfPlane(m_allocator, regionMidTmp.AsSpan(), axisStart, axisUnit, axisLen, false,
                                           regionMid);
                ClipConvexPolygonHalfPlane(m_allocator, baseRect.AsSpan(), axisStart, axisUnit, axisLen, true,
                                           regionAfter);

                const Span<const Vec2> regions[3] = {
                    regionBefore.AsSpan(),
                    regionMid.AsSpan(),
                    regionAfter.AsSpan(),
                };

                for (size_t r = 0u; r < 3u; ++r) {
                    const Span<const Vec2> poly = regions[r];
                    if (poly.Size() < 3u) continue;
                    Array<Vec2>& cleanPoly = ws.cleanPoly;
                    cleanPoly.Clear();
                    if (!EnsureSpace(cleanPoly, poly.Size())) {
                        return Result<PainterStats>::Failure(Error{ErrorCode::OutOfMemory,
                                                                   StringView("Geometry.Painter"),
                                                                   StringView("gradient clip poly alloc failed"),
                                                                   135u});
                    }
                    for (size_t k = 0u; k < poly.Size(); ++k) {
                        if (cleanPoly.IsEmpty() ||
                            DistD(Vec2D{cleanPoly[cleanPoly.Size() - 1u].x, cleanPoly[cleanPoly.Size() - 1u].y},
                                  Vec2D{poly[k].x, poly[k].y}) > 1e-5) {
                            (void)cleanPoly.TryPushBack(poly[k]);
                        }
                    }
                    if (cleanPoly.Size() >= 2u &&
                        DistD(Vec2D{cleanPoly[0].x, cleanPoly[0].y},
                              Vec2D{cleanPoly[cleanPoly.Size() - 1u].x, cleanPoly[cleanPoly.Size() - 1u].y}) <= 1e-5) {
                        cleanPoly.PopBack();
                    }
                    if (cleanPoly.Size() < 3u) continue;

                    Array<Vertex2D>& verts = ws.verts;
                    Array<uint32_t>& indices = ws.indices;
                    verts.Clear();
                    indices.Clear();
                    if (!EnsureSpace(verts, cleanPoly.Size()) || !EnsureSpace(indices, (cleanPoly.Size() - 2u) * 3u)) {
                        return Result<PainterStats>::Failure(Error{ErrorCode::OutOfMemory,
                                                                   StringView("Geometry.Painter"),
                                                                   StringView("gradient mesh alloc failed"), 136u});
                    }
                    for (size_t k = 0u; k < cleanPoly.Size(); ++k) {
                        const double proj = ((static_cast<double>(cleanPoly[k].x) - axisStart.x) * axisUnit.x +
                                             (static_cast<double>(cleanPoly[k].y) - axisStart.y) * axisUnit.y) /
                                            axisLen;
                        float t = static_cast<float>(proj);
                        if (t < 0.0f) t = 0.0f;
                        if (t > 1.0f) t = 1.0f;
                        const uint32_t rawCol = LerpRGBA8(cmd.colorStartRGBA, cmd.colorEndRGBA, t);
                        const uint32_t col = EffectiveColorRGBA8(rawCol, cmd.ancestorOpacity,
                                                                 cmd.fillStyle.premultipliedColor);
                        const Vec2 tp = cmd.targetTransform.Apply(cleanPoly[k]);
                        const float u = (cleanPoly[k].x - p0.x) / sz.x;
                        const float v = (cleanPoly[k].y - p0.y) / sz.y;
                        (void)verts.TryPushBack(Vertex2D{tp.x, tp.y, col, u, v});
                    }
                    for (size_t k = 1u; k + 1u < cleanPoly.Size(); ++k) {
                        (void)indices.TryPushBack(0u);
                        (void)indices.TryPushBack(static_cast<uint32_t>(k));
                        (void)indices.TryPushBack(static_cast<uint32_t>(k + 1u));
                    }
                    const Result<void> am =
                        builder.AppendIndexedMesh(verts.AsSpan(), indices.AsSpan(), negDet, outReject);
                    if (am.IsErr()) return Result<PainterStats>::Failure(am.GetError());
                }
                break;
            }

            case DrawCmdKind::RoundedRectFillAA: {
                auto emitFilledRoundedRectAA = [&](double rx0, double ry0, double rw, double rh,
                                                   const double clampedR[4], const FillStyle2D& fillStyle,
                                                   double fringePx) noexcept -> Result<void> {
                    const double rx1 = rx0 + rw;
                    const double ry1 = ry0 + rh;
                    const double cx[4] = {rx0 + clampedR[0], rx1 - clampedR[1], rx1 - clampedR[2], rx0 + clampedR[3]};
                    const double cy[4] = {ry0 + clampedR[0], ry0 + clampedR[1], ry1 - clampedR[2], ry1 - clampedR[3]};
                    const double startA[4] = {kPiD, 1.5 * kPiD, 0.0, 0.5 * kPiD};

                    Array<Vec2>& localPts = ws.localPts;
                    localPts.Clear();
                    if (!EnsureSpace(localPts, 32u)) {
                        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                                "RoundedRectFillAA contour allocation failed", 210u, cmdIdx);
                    }
                    for (size_t c = 0u; c < 4u; ++c) {
                        if (clampedR[c] <= 1e-6) {
                            if (!EnsureSpace(localPts, 1u)) {
                                return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded,
                                                        ErrorCode::OutOfMemory, "RoundedRectFillAA point alloc failed",
                                                        211u, cmdIdx);
                            }
                            (void)localPts.TryPushBack(Vec2(static_cast<float>(cx[c]), static_cast<float>(cy[c])));
                        } else {
                            uint32_t segs = 0u;
                            double sagitta = 0.0;
                            uint32_t tier = 0u;
                            const Result<void> arRes = runWithToleranceFallback(
                                [&](double tol) noexcept -> Result<void> {
                                    const Result<uint32_t> sr = GeometryTessellator2D::ComputeArcSegments(
                                        clampedR[c], kHalfPiD, cmd.targetTransform, tol, m_budget.maxArcSegments,
                                        &sagitta, outReject);
                                    if (sr.IsErr()) return Result<void>::Failure(sr.GetError());
                                    segs = sr.Value();
                                    return Result<void>::Success();
                                },
                                tier);
                            if (arRes.IsErr()) return arRes;
                            if (tier > stats.actualToleranceTier) stats.actualToleranceTier = tier;
                            if (sagitta > stats.maxArcSagittaPx) stats.maxArcSagittaPx = sagitta;
                            if (segs == 0u) segs = 1u;
                            if (!EnsureSpace(localPts, static_cast<size_t>(segs) + 1u)) {
                                return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded,
                                                        ErrorCode::OutOfMemory, "RoundedRectFillAA arc alloc failed",
                                                        212u, cmdIdx);
                            }
                            for (uint32_t k = 0u; k <= segs; ++k) {
                                const double a =
                                    startA[c] + kHalfPiD * (static_cast<double>(k) / static_cast<double>(segs));
                                (void)localPts.TryPushBack(
                                    Vec2(static_cast<float>(cx[c] + std::cos(a) * clampedR[c]),
                                         static_cast<float>(cy[c] + std::sin(a) * clampedR[c])));
                            }
                        }
                    }

                    const uint32_t colPremul = ToPremulWithOpacity(fillStyle.colorRGBA, cmd.ancestorOpacity,
                                                                   fillStyle.premultipliedColor);
                    Array<Vertex2D>& verts = ws.verts;
                    verts.Clear();
                    if (!EnsureSpace(verts, localPts.Size() * 2u)) {
                        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                                "RoundedRectFillAA vertex alloc failed", 213u, cmdIdx);
                    }
                    for (size_t i = 0u; i < localPts.Size(); ++i) {
                        const size_t srcIdx = negDet ? (localPts.Size() - 1u - i) : i;
                        const Vec2 lp = localPts[srcIdx];
                        const Vec2 tp = cmd.targetTransform.Apply(lp);
                        if (!tp.IsFinite()) {
                            return SetPainterReject(outReject, GeometryRejectKind::NonFiniteValue,
                                                    ErrorCode::InvalidArgument,
                                                    "RoundedRectFillAA transformed vertex non-finite", 214u, cmdIdx);
                        }
                        if (!verts.IsEmpty()) {
                            const Vertex2D& prev = verts[verts.Size() - 1u];
                            if (DistD(Vec2D{prev.x, prev.y}, Vec2D{tp.x, tp.y}) <= 1e-4) {
                                continue;
                            }
                        }
                        const float u = static_cast<float>((static_cast<double>(lp.x) - rx0) / rw);
                        const float v = static_cast<float>((static_cast<double>(lp.y) - ry0) / rh);
                        (void)verts.TryPushBack(Vertex2D{tp.x, tp.y, colPremul, u, v});
                    }
                    if (verts.Size() >= 2u && DistD(Vec2D{verts[0].x, verts[0].y},
                                                    Vec2D{verts[verts.Size() - 1u].x, verts[verts.Size() - 1u].y}) <=
                                                  1e-4) {
                        verts.PopBack();
                    }
                    const size_t n = verts.Size();
                    if (n < 3u) {
                        return SetPainterReject(outReject, GeometryRejectKind::SingularTransform,
                                                ErrorCode::InvalidArgument,
                                                "RoundedRectFillAA collapsed under singular transform", 215u, cmdIdx);
                    }

                    Array<uint32_t>& indices = ws.indices;
                    Array<uint32_t>& contour = ws.contour;
                    indices.Clear();
                    contour.Clear();
                    if (!EnsureSpace(indices, (n - 2u) * 3u + n * 6u) || !EnsureSpace(contour, n)) {
                        return SetPainterReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                                                "RoundedRectFillAA index alloc failed", 216u, cmdIdx);
                    }
                    for (size_t k = 1u; k + 1u < n; ++k) {
                        (void)indices.TryPushBack(0u);
                        (void)indices.TryPushBack(static_cast<uint32_t>(k));
                        (void)indices.TryPushBack(static_cast<uint32_t>(k + 1u));
                    }
                    for (size_t i = 0u; i < n; ++i) {
                        (void)contour.TryPushBack(static_cast<uint32_t>(i));
                    }

                    AAMode2D resolvedAA = AAMode2D::Fringe1Px;
                    if (!TryAppendAAFringeClosedContour(scratchAlloc, verts, indices, contour.AsSpan(), 1.0, 4.0,
                                                        fringePx)) {
                        if (fillStyle.aaFallback == AAFallbackPolicy::StrictReject) {
                            return SetPainterReject(outReject, GeometryRejectKind::DegenerateTopology,
                                                    ErrorCode::InvalidState,
                                                    "RoundedRectFillAA fringe failed under StrictReject", 217u, cmdIdx);
                        }
                        resolvedAA = (fillStyle.aaFallback == AAFallbackPolicy::FallbackToMsaa)
                                         ? AAMode2D::MsaaFallback
                                         : AAMode2D::None;
                        const uint32_t fallbackCol = EffectiveColorRGBA8(fillStyle.colorRGBA, cmd.ancestorOpacity,
                                                                         fillStyle.premultipliedColor);
                        for (size_t i = 0u; i < n; ++i) {
                            verts[i].colorRGBA = fallbackCol;
                        }
                    }
                    stats.actualAAMode = resolvedAA;
                    return builder.AppendIndexedMesh(verts.AsSpan(), indices.AsSpan(), false, outReject);
                };

                const double rw = static_cast<double>(cmd.sizeOrAxisStart.x);
                const double rh = static_cast<double>(cmd.sizeOrAxisStart.y);
                const double maxR = 0.5 * (rw < rh ? rw : rh);
                double clampedR[4];
                for (size_t i = 0u; i < 4u; ++i) {
                    const double ri = static_cast<double>(cmd.cornerRadii[i]);
                    clampedR[i] = ri > maxR ? maxR : ri;
                }
                const Result<void> rr = emitFilledRoundedRectAA(
                    static_cast<double>(cmd.centerOrMin.x), static_cast<double>(cmd.centerOrMin.y), rw, rh, clampedR,
                    cmd.fillStyle, static_cast<double>(cmd.fringeWidthPx));
                if (rr.IsErr()) return Result<PainterStats>::Failure(rr.GetError());
                break;
            }

            case DrawCmdKind::RoundedRectStrokeAA: {
                const double x0 = static_cast<double>(cmd.centerOrMin.x);
                const double y0 = static_cast<double>(cmd.centerOrMin.y);
                const double rw = static_cast<double>(cmd.sizeOrAxisStart.x);
                const double rh = static_cast<double>(cmd.sizeOrAxisStart.y);
                const double x1 = x0 + rw;
                const double y1 = y0 + rh;
                double strokeW = static_cast<double>(cmd.strokeWidth);
                if (cmd.strokeStyle.strip.widthSpace == StripWidthSpace::TargetPixels) {
                    const double sv = MaxSingularValue2x2(cmd.targetTransform);
                    if (!(sv > 1e-6)) {
                        const Result<void> err = SetPainterReject(
                            outReject, GeometryRejectKind::SingularTransform, ErrorCode::InvalidArgument,
                            "RoundedRectStrokeAA singular transform for TargetPixels width", 220u, cmdIdx);
                        return Result<PainterStats>::Failure(err.GetError());
                    }
                    strokeW /= sv;
                }
                const double minDim = rw < rh ? rw : rh;
                const double maxR = 0.5 * minDim;
                double r[4];
                for (size_t i = 0u; i < 4u; ++i) {
                    const double ri = static_cast<double>(cmd.cornerRadii[i]);
                    r[i] = ri > maxR ? maxR : ri;
                }
                const double hw = 0.5 * strokeW;
                const double ox0 = x0 - hw;
                const double oy0 = y0 - hw;
                const double ow = rw + strokeW;
                const double oh = rh + strokeW;
                const double cxOut[4] = {x0 + r[0], x1 - r[1], x1 - r[2], x0 + r[3]};
                const double cyOut[4] = {y0 + r[0], y0 + r[1], y1 - r[2], y1 - r[3]};
                const double startA[4] = {kPiD, 1.5 * kPiD, 0.0, 0.5 * kPiD};
                const uint32_t colPremul = ToPremulWithOpacity(cmd.fillStyle.colorRGBA, cmd.ancestorOpacity,
                                                               cmd.fillStyle.premultipliedColor);

                if (strokeW >= minDim - 1e-5) {
                    Array<Vec2>& localPts = ws.localPts;
                    localPts.Clear();
                    if (!EnsureSpace(localPts, 32u)) {
                        return Result<PainterStats>::Failure(Error{ErrorCode::OutOfMemory,
                                                                   StringView("Geometry.Painter"),
                                                                   StringView("RoundedRectStrokeAA solid alloc failed"),
                                                                   221u});
                    }
                    for (size_t c = 0u; c < 4u; ++c) {
                        const double ro = r[c] + hw;
                        uint32_t segs = 0u;
                        double sagitta = 0.0;
                        uint32_t tier = 0u;
                        const Result<void> arRes = runWithToleranceFallback(
                            [&](double tol) noexcept -> Result<void> {
                                const Result<uint32_t> sr = GeometryTessellator2D::ComputeArcSegments(
                                    ro, kHalfPiD, cmd.targetTransform, tol, m_budget.maxArcSegments, &sagitta,
                                    outReject);
                                if (sr.IsErr()) return Result<void>::Failure(sr.GetError());
                                segs = sr.Value();
                                return Result<void>::Success();
                            },
                            tier);
                        if (arRes.IsErr()) return Result<PainterStats>::Failure(arRes.GetError());
                        if (tier > stats.actualToleranceTier) stats.actualToleranceTier = tier;
                        if (sagitta > stats.maxArcSagittaPx) stats.maxArcSagittaPx = sagitta;
                        if (segs == 0u) segs = 1u;
                        if (!EnsureSpace(localPts, static_cast<size_t>(segs) + 1u)) {
                            return Result<PainterStats>::Failure(Error{ErrorCode::OutOfMemory,
                                                                       StringView("Geometry.Painter"),
                                                                       StringView("RoundedRectStrokeAA arc alloc"),
                                                                       222u});
                        }
                        for (uint32_t k = 0u; k <= segs; ++k) {
                            const double a =
                                startA[c] + kHalfPiD * (static_cast<double>(k) / static_cast<double>(segs));
                            (void)localPts.TryPushBack(Vec2(static_cast<float>(cxOut[c] + std::cos(a) * ro),
                                                            static_cast<float>(cyOut[c] + std::sin(a) * ro)));
                        }
                    }

                    Array<Vertex2D>& verts = ws.verts;
                    verts.Clear();
                    if (!EnsureSpace(verts, localPts.Size() * 2u)) {
                        return Result<PainterStats>::Failure(Error{ErrorCode::OutOfMemory,
                                                                   StringView("Geometry.Painter"),
                                                                   StringView("RoundedRectStrokeAA vert alloc"), 223u});
                    }
                    for (size_t i = 0u; i < localPts.Size(); ++i) {
                        const size_t srcIdx = negDet ? (localPts.Size() - 1u - i) : i;
                        const Vec2 lp = localPts[srcIdx];
                        const Vec2 tp = cmd.targetTransform.Apply(lp);
                        if (!verts.IsEmpty()) {
                            const Vertex2D& prev = verts[verts.Size() - 1u];
                            if (DistD(Vec2D{prev.x, prev.y}, Vec2D{tp.x, tp.y}) <= 1e-4) continue;
                        }
                        const float u = static_cast<float>((static_cast<double>(lp.x) - ox0) / ow);
                        const float v = static_cast<float>((static_cast<double>(lp.y) - oy0) / oh);
                        (void)verts.TryPushBack(Vertex2D{tp.x, tp.y, colPremul, u, v});
                    }
                    if (verts.Size() >= 2u && DistD(Vec2D{verts[0].x, verts[0].y},
                                                    Vec2D{verts[verts.Size() - 1u].x, verts[verts.Size() - 1u].y}) <=
                                                  1e-4) {
                        verts.PopBack();
                    }
                    const size_t n = verts.Size();
                    if (n < 3u) {
                        const Result<void> err = SetPainterReject(
                            outReject, GeometryRejectKind::SingularTransform, ErrorCode::InvalidArgument,
                            "RoundedRectStrokeAA collapsed under singular transform", 224u, cmdIdx);
                        return Result<PainterStats>::Failure(err.GetError());
                    }
                    Array<uint32_t>& indices = ws.indices;
                    Array<uint32_t>& contour = ws.contour;
                    indices.Clear();
                    contour.Clear();
                    if (!EnsureSpace(indices, (n - 2u) * 3u + n * 6u) || !EnsureSpace(contour, n)) {
                        return Result<PainterStats>::Failure(Error{ErrorCode::OutOfMemory,
                                                                   StringView("Geometry.Painter"),
                                                                   StringView("RoundedRectStrokeAA idx alloc"), 225u});
                    }
                    for (size_t k = 1u; k + 1u < n; ++k) {
                        (void)indices.TryPushBack(0u);
                        (void)indices.TryPushBack(static_cast<uint32_t>(k));
                        (void)indices.TryPushBack(static_cast<uint32_t>(k + 1u));
                    }
                    for (size_t i = 0u; i < n; ++i) (void)contour.TryPushBack(static_cast<uint32_t>(i));

                    AAMode2D resolvedAA = AAMode2D::Fringe1Px;
                    if (!TryAppendAAFringeClosedContour(scratchAlloc, verts, indices, contour.AsSpan(), 1.0, 4.0,
                                                        static_cast<double>(cmd.fringeWidthPx))) {
                        if (cmd.fillStyle.aaFallback == AAFallbackPolicy::StrictReject) {
                            const Result<void> err = SetPainterReject(
                                outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InvalidState,
                                "RoundedRectStrokeAA solid fringe failed under StrictReject", 226u, cmdIdx);
                            return Result<PainterStats>::Failure(err.GetError());
                        }
                        resolvedAA = (cmd.fillStyle.aaFallback == AAFallbackPolicy::FallbackToMsaa)
                                         ? AAMode2D::MsaaFallback
                                         : AAMode2D::None;
                    }
                    stats.actualAAMode = resolvedAA;
                    const Result<void> am =
                        builder.AppendIndexedMesh(verts.AsSpan(), indices.AsSpan(), false, outReject);
                    if (am.IsErr()) return Result<PainterStats>::Failure(am.GetError());
                    break;
                }

                // Annular rounded-rect stroke: paired outer & inner rings + outer and inner AA fringes.
                const double sharpInX[4] = {x0 + hw, x1 - hw, x1 - hw, x0 + hw};
                const double sharpInY[4] = {y0 + hw, y0 + hw, y1 - hw, y1 - hw};

                Array<Vec2>& localOuter = ws.localOuter;
                Array<Vec2>& localInner = ws.localInner;
                localOuter.Clear();
                localInner.Clear();
                if (!EnsureSpace(localOuter, 32u) || !EnsureSpace(localInner, 32u)) {
                    return Result<PainterStats>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Painter"),
                                                               StringView("RoundedRectStrokeAA pair alloc failed"),
                                                               227u});
                }

                for (size_t c = 0u; c < 4u; ++c) {
                    const double ro = r[c] + hw;
                    const bool hasInnerArc = (r[c] > hw + 1e-6);
                    const double ri = hasInnerArc ? (r[c] - hw) : 0.0;
                    const double cxIn = hasInnerArc ? cxOut[c] : sharpInX[c];
                    const double cyIn = hasInnerArc ? cyOut[c] : sharpInY[c];

                    uint32_t segs = 0u;
                    double sagitta = 0.0;
                    uint32_t tier = 0u;
                    const Result<void> arRes = runWithToleranceFallback(
                        [&](double tol) noexcept -> Result<void> {
                            const Result<uint32_t> sr = GeometryTessellator2D::ComputeArcSegments(
                                ro, kHalfPiD, cmd.targetTransform, tol, m_budget.maxArcSegments, &sagitta, outReject);
                            if (sr.IsErr()) return Result<void>::Failure(sr.GetError());
                            segs = sr.Value();
                            return Result<void>::Success();
                        },
                        tier);
                    if (arRes.IsErr()) return Result<PainterStats>::Failure(arRes.GetError());
                    if (tier > stats.actualToleranceTier) stats.actualToleranceTier = tier;
                    if (sagitta > stats.maxArcSagittaPx) stats.maxArcSagittaPx = sagitta;
                    if (segs == 0u) segs = 1u;

                    if (!EnsureSpace(localOuter, static_cast<size_t>(segs) + 1u) ||
                        !EnsureSpace(localInner, static_cast<size_t>(segs) + 1u)) {
                        return Result<PainterStats>::Failure(Error{ErrorCode::OutOfMemory,
                                                                   StringView("Geometry.Painter"),
                                                                   StringView("RoundedRectStrokeAA arc grow failed"),
                                                                   228u});
                    }
                    for (uint32_t k = 0u; k <= segs; ++k) {
                        const double a = startA[c] + kHalfPiD * (static_cast<double>(k) / static_cast<double>(segs));
                        const double cs = std::cos(a);
                        const double sn = std::sin(a);
                        (void)localOuter.TryPushBack(
                            Vec2(static_cast<float>(cxOut[c] + cs * ro), static_cast<float>(cyOut[c] + sn * ro)));
                        (void)localInner.TryPushBack(
                            Vec2(static_cast<float>(cxIn + cs * ri), static_cast<float>(cyIn + sn * ri)));
                    }
                }

                // Deduplicate outer and inner rings into unique target-space vertices while keeping exact pairing.
                const size_t pairCount = localOuter.Size();
                Array<Vertex2D>& verts = ws.verts;
                Array<uint32_t>& outerContour = ws.outerContour;
                Array<uint32_t>& innerContour = ws.innerContour;
                Array<uint32_t>& pairOutIdx = ws.pairOutIdx;
                Array<uint32_t>& pairInIdx = ws.pairInIdx;
                verts.Clear();
                outerContour.Clear();
                innerContour.Clear();
                pairOutIdx.Clear();
                pairInIdx.Clear();
                if (!EnsureSpace(verts, pairCount * 4u) || !EnsureSpace(outerContour, pairCount) ||
                    !EnsureSpace(innerContour, pairCount) || !EnsureSpace(pairOutIdx, pairCount) ||
                    !EnsureSpace(pairInIdx, pairCount)) {
                    return Result<PainterStats>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Painter"),
                                                               StringView("RoundedRectStrokeAA ring alloc failed"),
                                                               229u});
                }

                auto internRingVert = [&](Vec2 lp, Array<uint32_t>& ringContour, uint32_t& outIndex) noexcept -> bool {
                    const Vec2 tp = cmd.targetTransform.Apply(lp);
                    if (!tp.IsFinite()) return false;
                    if (!ringContour.IsEmpty()) {
                        const Vertex2D& lastV = verts[ringContour[ringContour.Size() - 1u]];
                        if (DistD(Vec2D{lastV.x, lastV.y}, Vec2D{tp.x, tp.y}) <= 1e-4) {
                            outIndex = ringContour[ringContour.Size() - 1u];
                            return true;
                        }
                        const Vertex2D& firstV = verts[ringContour[0]];
                        if (ringContour.Size() >= 2u && DistD(Vec2D{firstV.x, firstV.y}, Vec2D{tp.x, tp.y}) <= 1e-4) {
                            outIndex = ringContour[0];
                            return true;
                        }
                    }
                    const uint32_t idx = static_cast<uint32_t>(verts.Size());
                    const float u = static_cast<float>((static_cast<double>(lp.x) - ox0) / ow);
                    const float v = static_cast<float>((static_cast<double>(lp.y) - oy0) / oh);
                    if (!EnsureSpace(verts, 1u) || !EnsureSpace(ringContour, 1u)) return false;
                    (void)verts.TryPushBack(Vertex2D{tp.x, tp.y, colPremul, u, v});
                    (void)ringContour.TryPushBack(idx);
                    outIndex = idx;
                    return true;
                };

                for (size_t k = 0u; k < pairCount; ++k) {
                    uint32_t oIdx = 0u;
                    uint32_t iIdx = 0u;
                    if (!internRingVert(localOuter[k], outerContour, oIdx) ||
                        !internRingVert(localInner[k], innerContour, iIdx)) {
                        const Result<void> err = SetPainterReject(
                            outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                            "RoundedRectStrokeAA transformed vertex invalid", 230u, cmdIdx);
                        return Result<PainterStats>::Failure(err.GetError());
                    }
                    (void)pairOutIdx.TryPushBack(oIdx);
                    (void)pairInIdx.TryPushBack(iIdx);
                }

                if (outerContour.Size() < 3u || innerContour.Size() < 3u) {
                    const Result<void> err = SetPainterReject(
                        outReject, GeometryRejectKind::SingularTransform, ErrorCode::InvalidArgument,
                        "RoundedRectStrokeAA contour collapsed under singular transform", 231u, cmdIdx);
                    return Result<PainterStats>::Failure(err.GetError());
                }

                Array<uint32_t>& indices = ws.indices;
                indices.Clear();
                if (!EnsureSpace(indices, pairCount * 6u + (outerContour.Size() + innerContour.Size()) * 6u)) {
                    return Result<PainterStats>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Painter"),
                                                               StringView("RoundedRectStrokeAA indices alloc failed"),
                                                               232u});
                }

                for (size_t k = 0u; k < pairCount; ++k) {
                    const size_t kNext = (k + 1u) % pairCount;
                    const uint32_t o0 = pairOutIdx[k];
                    const uint32_t o1 = pairOutIdx[kNext];
                    const uint32_t i0 = pairInIdx[k];
                    const uint32_t i1 = pairInIdx[kNext];
                    if (o0 != o1) {
                        if (!negDet) {
                            (void)indices.TryPushBack(i0);
                            (void)indices.TryPushBack(o0);
                            (void)indices.TryPushBack(o1);
                        } else {
                            (void)indices.TryPushBack(i0);
                            (void)indices.TryPushBack(o1);
                            (void)indices.TryPushBack(o0);
                        }
                    }
                    if (i0 != i1) {
                        if (!negDet) {
                            (void)indices.TryPushBack(i0);
                            (void)indices.TryPushBack(o1);
                            (void)indices.TryPushBack(i1);
                        } else {
                            (void)indices.TryPushBack(i0);
                            (void)indices.TryPushBack(i1);
                            (void)indices.TryPushBack(o1);
                        }
                    }
                }

                if (negDet) {
                    for (size_t a = 0u, b = outerContour.Size() - 1u; a < b; ++a, --b) {
                        const uint32_t tmp = outerContour[a];
                        outerContour[a] = outerContour[b];
                        outerContour[b] = tmp;
                    }
                    for (size_t a = 0u, b = innerContour.Size() - 1u; a < b; ++a, --b) {
                        const uint32_t tmp = innerContour[a];
                        innerContour[a] = innerContour[b];
                        innerContour[b] = tmp;
                    }
                }

                const size_t savedVerts = verts.Size();
                const size_t savedIndices = indices.Size();
                const double fringePx = static_cast<double>(cmd.fringeWidthPx);
                const bool aaOk =
                    TryAppendAAFringeClosedContour(scratchAlloc, verts, indices, outerContour.AsSpan(), 1.0, 4.0,
                                                   fringePx) &&
                    TryAppendAAFringeClosedContour(scratchAlloc, verts, indices, innerContour.AsSpan(), -1.0, 4.0,
                                                   fringePx);
                AAMode2D resolvedAA = AAMode2D::Fringe1Px;
                if (!aaOk) {
                    while (verts.Size() > savedVerts) verts.PopBack();
                    while (indices.Size() > savedIndices) indices.PopBack();
                    if (cmd.fillStyle.aaFallback == AAFallbackPolicy::StrictReject) {
                        const Result<void> err = SetPainterReject(
                            outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InvalidState,
                            "RoundedRectStrokeAA fringe failed under StrictReject", 233u, cmdIdx);
                        return Result<PainterStats>::Failure(err.GetError());
                    }
                    resolvedAA = (cmd.fillStyle.aaFallback == AAFallbackPolicy::FallbackToMsaa)
                                     ? AAMode2D::MsaaFallback
                                     : AAMode2D::None;
                }
                stats.actualAAMode = resolvedAA;
                const Result<void> am = builder.AppendIndexedMesh(verts.AsSpan(), indices.AsSpan(), false, outReject);
                if (am.IsErr()) return Result<PainterStats>::Failure(am.GetError());
                break;
            }

            case DrawCmdKind::NineSlice: {
                FixedArray<Vertex2D, 16> nsVerts{};
                FixedArray<uint16_t, 54> nsIdx16{};
                const Result<void> built = BuildNineSliceMesh(cmd.nineSlice, nsVerts, nsIdx16, outReject);
                if (built.IsErr()) return Result<PainterStats>::Failure(built.GetError());

                FixedArray<uint32_t, 54> nsIdx32{};
                for (size_t i = 0u; i < kNineSliceVertexCount; ++i) {
                    const Vec2 tp = cmd.targetTransform.Apply(Vec2(nsVerts[i].x, nsVerts[i].y));
                    if (!tp.IsFinite()) {
                        const Result<void> err = SetPainterReject(
                            outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                            "NineSlice transformed vertex is non-finite", 235u, cmdIdx, static_cast<uint32_t>(i));
                        return Result<PainterStats>::Failure(err.GetError());
                    }
                    nsVerts[i].x = tp.x;
                    nsVerts[i].y = tp.y;
                    nsVerts[i].colorRGBA = ApplyOpacityToRGBA8(nsVerts[i].colorRGBA, cmd.ancestorOpacity);
                }
                for (size_t i = 0u; i < kNineSliceIndexCount; ++i) {
                    nsIdx32[i] = static_cast<uint32_t>(nsIdx16[i]);
                }
                const Result<void> am =
                    builder.AppendIndexedMesh(nsVerts.AsSpan(), nsIdx32.AsSpan(), negDet, outReject);
                if (am.IsErr()) return Result<PainterStats>::Failure(am.GetError());
                break;
            }
        }
    }

    stats.workQuotaUsed = m_budget.maxTotalWorkQuota - remainingQuota;

    GeometrySubmitMeta finalMeta = baseMeta;
    if (m_targetLeaseToken != 0u) finalMeta.targetLeaseToken = m_targetLeaseToken;
    if (m_deviceGeneration != 0u) finalMeta.deviceGeneration = m_deviceGeneration;

    const Result<void> cm = builder.CommitToSink(sink, finalMeta, stats, outReject);
    if (cm.IsErr()) {
        return Result<PainterStats>::Failure(cm.GetError());
    }

    // Consume packet upon successful commit.
    Cancel();
    return Result<PainterStats>::Success(stats);
}

// ---- GeometryCache2D -------------------------------------------------------

Result<void> GeometryCache2D::Initialize(AllocatorContext allocator, uint32_t maxEntries) noexcept {
    if (!allocator.IsValid() || maxEntries == 0u) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Geometry.Cache"),
                                           StringView("invalid GeometryCache2D arguments"), 1u});
    }
    Array<Entry> entries(allocator);
    if (!entries.Reserve(maxEntries)) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Cache"),
                                           StringView("GeometryCache2D allocation failed"), 2u});
    }
    for (uint32_t i = 0u; i < maxEntries; ++i) {
        (void)entries.TryPushBack(Entry{});
    }
    m_entries = std::move(entries);
    m_liveCount = 0u;
    m_hits = 0u;
    m_misses = 0u;
    m_inserts = 0u;
    m_invalidations = 0u;
    m_initialized = true;
    return Result<void>::Success();
}

void GeometryCache2D::Clear() noexcept {
    for (size_t i = 0u; i < m_entries.Size(); ++i) {
        if (m_entries[i].occupied) {
            m_entries[i].occupied = false;
            ++m_invalidations;
        }
    }
    m_liveCount = 0u;
}

void GeometryCache2D::InvalidateDeviceGeneration(uint32_t activeDeviceGeneration) noexcept {
    for (size_t i = 0u; i < m_entries.Size(); ++i) {
        if (m_entries[i].occupied && m_entries[i].key.deviceGeneration != activeDeviceGeneration) {
            m_entries[i].occupied = false;
            if (m_liveCount > 0u) --m_liveCount;
            ++m_invalidations;
        }
    }
}

void GeometryCache2D::InvalidateInstanceGeneration(uint32_t recycledInstanceGeneration) noexcept {
    for (size_t i = 0u; i < m_entries.Size(); ++i) {
        if (m_entries[i].occupied && m_entries[i].key.instanceGeneration == recycledInstanceGeneration) {
            m_entries[i].occupied = false;
            if (m_liveCount > 0u) --m_liveCount;
            ++m_invalidations;
        }
    }
}

const GeometryCache2D::Entry* GeometryCache2D::Find(const GeometryCacheKey& key, uint64_t activeLeaseToken,
                                                    uint32_t activeDeviceGeneration) const noexcept {
    if (!m_initialized) {
        ++m_misses;
        return nullptr;
    }
    if (activeDeviceGeneration != 0u && key.deviceGeneration != activeDeviceGeneration) {
        ++m_misses;
        return nullptr;
    }
    const uint64_t h = HashGeometryCacheKey(key);
    for (size_t i = 0u; i < m_entries.Size(); ++i) {
        const Entry& e = m_entries[i];
        if (!e.occupied || e.keyHash != h) continue;
        if (e.key == key && (activeLeaseToken == 0u || e.targetLeaseToken == activeLeaseToken) &&
            (activeDeviceGeneration == 0u || e.key.deviceGeneration == activeDeviceGeneration)) {
            ++m_hits;
            return &e;
        }
    }
    ++m_misses;
    return nullptr;
}

Result<void> GeometryCache2D::Insert(const Entry& entry) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Geometry.Cache"),
                                           StringView("GeometryCache2D not initialized"), 3u});
    }
    Entry stored = entry;
    stored.keyHash = HashGeometryCacheKey(entry.key);
    stored.occupied = true;

    size_t freeIdx = m_entries.Size();
    for (size_t i = 0u; i < m_entries.Size(); ++i) {
        if (m_entries[i].occupied && m_entries[i].keyHash == stored.keyHash && m_entries[i].key == stored.key) {
            m_entries[i] = stored;
            ++m_inserts;
            return Result<void>::Success();
        }
        if (!m_entries[i].occupied && freeIdx == m_entries.Size()) {
            freeIdx = i;
        }
    }
    if (freeIdx == m_entries.Size()) {
        return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("Geometry.Cache"),
                                           StringView("GeometryCache2D full"), 4u});
    }
    m_entries[freeIdx] = stored;
    ++m_liveCount;
    ++m_inserts;
    return Result<void>::Success();
}

} // namespace nova::render::geometry
