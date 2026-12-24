#pragma once

#include <cstddef>
#include <cstdint>

#include "dynamic_mesh.hpp"
#include "geometry_types.hpp"
#include "trail_ribbon.hpp"

namespace nova::render::geometry {

enum class AAFallbackPolicy : uint8_t {
    FallbackToNone = 0,
    FallbackToMsaa = 1,
    StrictReject = 2,
};

struct TessellationBudget {
    float primaryTolerancePx = 0.25f;
    float fallbackTolerancePx = 1.0f;
    bool allowFallbackTier = false;
    uint32_t maxSubdivisionDepth = 16u;
    uint32_t maxCurveSegments = 1024u;
    uint32_t maxArcSegments = 512u;
    uint32_t maxTotalWorkQuota = 65536u;
    uint32_t maxIntersectionTests = 32768u;
    uint32_t maxPointInTriangleTests = 65536u;
};

struct TriangulationOptions {
    double maxCoordAbs = 1e6;
    double coincidentEps = 1e-6;
    double collinearEps = 1e-7;
    double ambiguousOrientEps = 1e-9;
    double areaEps = 1e-9;
    bool rejectAmbiguousNearCollinear = true;
    uint32_t maxWorkQuota = 65536u;
    uint32_t maxIntersectionTests = 32768u;
    uint32_t maxPointInTriangleTests = 65536u;
};

struct TriangulationStats {
    uint32_t inputVertexCount = 0u;
    uint32_t cleanedVertexCount = 0u;
    uint32_t triangleCount = 0u;
    uint32_t intersectionTests = 0u;
    uint32_t pointInTriangleTests = 0u;
    double originalArea = 0.0;
    double triangulatedArea = 0.0;
    bool usedConvexFastPath = false;
    bool inputWasReversed = false;
};

struct FillStyle2D {
    uint32_t colorRGBA = 0xFFFFFFFFu;
    AAMode2D aaMode = AAMode2D::None;
    AAFallbackPolicy aaFallback = AAFallbackPolicy::FallbackToNone;
    bool premultipliedColor = false;
    uint64_t styleVersion = 1u;
};

struct StrokeStyle2D {
    StripStyle strip{};
    AAMode2D aaMode = AAMode2D::None;
    AAFallbackPolicy aaFallback = AAFallbackPolicy::FallbackToNone;
    uint64_t styleVersion = 1u;
};

// Alternating [dash0, gap0, dash1, gap1, ...] pattern with arc-length phase offset.
// If count is odd, the pattern repeats doubled (standard SVG/Canvas2D dash semantics).
struct DashPattern2D {
    static constexpr size_t kMaxEntries = 8u;
    FixedArray<float, kMaxEntries> lengths{};
    uint32_t count = 0u;
    float phaseOffset = 0.0f;
};

struct PainterStats {
    uint32_t commandCount = 0u;
    uint32_t batchCount = 0u;
    uint64_t totalVertices = 0u;
    uint64_t totalIndices = 0u;
    uint64_t totalPayloadBytes = 0u;
    uint32_t curveSplits = 0u;
    uint32_t intersectionTests = 0u;
    uint32_t pointInTriangleTests = 0u;
    uint32_t workQuotaUsed = 0u;
    uint32_t actualToleranceTier = 0u; // 0 = primary, 1 = coarser fallback
    AAMode2D actualAAMode = AAMode2D::None;
    double maxArcSagittaPx = 0.0;
    Rect2 bounds{};
};

// Standalone geometry algorithms exposed for direct analytical testing & reuse.
class GeometryTessellator2D {
public:
    // Exact arc subdivision formula (geometry.md §5.2):
    // R = radiusLocal * MaxSingularValue2x2(targetTransform),
    // step = min(pi/2, 2*acos(clamp(1 - eps/R, -1, 1))), n = ceil(|sweep|/step).
    [[nodiscard]] static Result<uint32_t> ComputeArcSegments(double radiusLocal, double absSweepRad,
                                                             const Transform2D& targetTransform, double tolerancePx,
                                                             uint32_t maxSegments, double* outMaxSagittaPx = nullptr,
                                                             GeometryRejectInfo* outReject = nullptr) noexcept;

    // Iterative de Casteljau Quadratic & Cubic Bezier tessellation checking BOTH chord deviation D
    // and control-polygon length excess E (geometry.md §5.2).
    [[nodiscard]] static Result<void> TessellateQuadBezier(
        AllocatorContext allocator, Vec2 p0, Vec2 c, Vec2 p1, const Transform2D& targetTransform,
        double tolerancePx, uint32_t maxDepth, uint32_t maxSegments, uint32_t& ioWorkQuotaRemaining,
        Array<Vec2>& outPoints, uint32_t* outSplitCount = nullptr, GeometryRejectInfo* outReject = nullptr) noexcept;

    [[nodiscard]] static Result<void> TessellateCubicBezier(
        AllocatorContext allocator, Vec2 p0, Vec2 c1, Vec2 c2, Vec2 p1, const Transform2D& targetTransform,
        double tolerancePx, uint32_t maxDepth, uint32_t maxSegments, uint32_t& ioWorkQuotaRemaining,
        Array<Vec2>& outPoints, uint32_t* outSplitCount = nullptr, GeometryRejectInfo* outReject = nullptr) noexcept;

    // Simple single-ring concave polygon ear-clipping triangulation (geometry.md §5.3, V14).
    // Shifts to local origin and evaluates all predicates in double precision.
    // Preserves area conservation, mirror consistency, and atomically rejects bow-tie / self-intersecting /
    // touching / foldback / degenerate / over-quota polygons.
    [[nodiscard]] static Result<void> TriangulateSimplePolygon(
        AllocatorContext allocator, Span<const Vec2> inputRing, const TriangulationOptions& options,
        Array<Vec2>& outCleanedVerts, Array<uint32_t>& outTriangleIndices, TriangulationStats* outStats = nullptr,
        GeometryRejectInfo* outReject = nullptr) noexcept;
};

// Runtime 2D dynamic drawing command packet & state machine (geometry.md §5.1, V14).
// World and RmlUi share this generator; styles, transforms, and point arrays are copied by value
// at record time so later script/caller mutation never alters the frozen packet.
class Painter2D {
public:
    Painter2D() noexcept = default;
    ~Painter2D() noexcept;
    Painter2D(const Painter2D&) = delete;
    Painter2D& operator=(const Painter2D&) = delete;
    Painter2D(Painter2D&& other) noexcept;
    Painter2D& operator=(Painter2D&& other) noexcept;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator,
                                          const TessellationBudget& budget = TessellationBudget{}) noexcept;

    // Reset/cancel current packet cleanly, discarding all recorded commands and active path.
    void Cancel() noexcept;

    void SetTargetTransform(const Transform2D& localToTarget) noexcept { m_targetTransform = localToTarget; }
    void SetAncestorOpacity(float opacity) noexcept { m_ancestorOpacity = opacity; }
    void SetBudget(const TessellationBudget& budget) noexcept { m_budget = budget; }
    void SetTargetLease(uint64_t targetLeaseToken, uint32_t deviceGeneration) noexcept {
        m_targetLeaseToken = targetLeaseToken;
        m_deviceGeneration = deviceGeneration;
    }

    // ---- Path State Machine (geometry.md §5.1) ----
    [[nodiscard]] Result<void> BeginPath(GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> MoveTo(Vec2 point, GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> LineTo(Vec2 point, GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> QuadTo(Vec2 control, Vec2 end, GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> CubicTo(Vec2 control1, Vec2 control2, Vec2 end,
                                       GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> ClosePath(GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> Stroke(const StrokeStyle2D& style, GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> Fill(const FillStyle2D& style, GeometryRejectInfo* outReject = nullptr) noexcept;

    // ---- High-level Primitives ----
    [[nodiscard]] Result<void> DrawLine(Vec2 a, Vec2 b, const StrokeStyle2D& style,
                                        GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> DrawPolyline(Span<const Vec2> points, bool closed, const StrokeStyle2D& style,
                                            GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> DrawPolygon(Span<const Vec2> points, const FillStyle2D& style,
                                           GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> DrawCircle(Vec2 center, float radius, const FillStyle2D& style,
                                          GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> DrawCircleStroke(Vec2 center, float radius, const StrokeStyle2D& style,
                                                GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> DrawArc(Vec2 center, float radius, float startAngleRad, float sweepAngleRad,
                                       const StrokeStyle2D& style, GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> DrawSector(Vec2 center, float radius, float startAngleRad, float sweepAngleRad,
                                          const FillStyle2D& style, GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> DrawRing(Vec2 center, float innerRadius, float outerRadius, float startAngleRad,
                                        float sweepAngleRad, const FillStyle2D& style,
                                        GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> DrawRoundedRect(Rect2 rect, const FixedArray<float, 4>& cornerRadii,
                                               const FillStyle2D& style,
                                               GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> DrawRoundedRectStroke(Rect2 rect, const FixedArray<float, 4>& cornerRadii,
                                                     const StrokeStyle2D& style,
                                                     GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> DrawGradientRect(Rect2 rect, uint32_t colorStartRGBA, uint32_t colorEndRGBA,
                                                Vec2 axisStart, Vec2 axisEnd, bool premultipliedColor = false,
                                                AAMode2D aaMode = AAMode2D::None,
                                                AAFallbackPolicy aaFallback = AAFallbackPolicy::FallbackToNone,
                                                GeometryRejectInfo* outReject = nullptr) noexcept;

    // ---- Procedural Game Shapes (AA Rounded Rects, Radial Cooldown / Annular Sectors, Beziers, Dashes, 9-Slice) ----
    // Anti-aliased filled rounded rectangle with 1px (default) alpha-feathered fringe skirt.
    // Corner radii are clamped to min(r, min(w, h) / 2); non-finite or negative dimensions/radii fail closed.
    [[nodiscard]] Result<void> FillRoundedRectAA(Rect2 rect, float cornerRadius, const FillStyle2D& style,
                                                 float fringeWidthPx = 1.0f,
                                                 GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> FillRoundedRectAA(Rect2 rect, const FixedArray<float, 4>& cornerRadii,
                                                 const FillStyle2D& style, float fringeWidthPx = 1.0f,
                                                 GeometryRejectInfo* outReject = nullptr) noexcept;

    // Anti-aliased stroked rounded rectangle with alpha-feathered outer (and inner hole) fringe skirts.
    [[nodiscard]] Result<void> StrokeRoundedRectAA(Rect2 rect, float cornerRadius, const StrokeStyle2D& style,
                                                   float fringeWidthPx = 1.0f,
                                                   GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> StrokeRoundedRectAA(Rect2 rect, const FixedArray<float, 4>& cornerRadii,
                                                   const StrokeStyle2D& style, float fringeWidthPx = 1.0f,
                                                   GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> StrokeRoundedRectAA(Rect2 rect, float cornerRadius, float strokeWidth,
                                                   const FillStyle2D& style, float fringeWidthPx = 1.0f,
                                                   GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> StrokeRoundedRectAA(Rect2 rect, const FixedArray<float, 4>& cornerRadii,
                                                   float strokeWidth, const FillStyle2D& style,
                                                   float fringeWidthPx = 1.0f,
                                                   GeometryRejectInfo* outReject = nullptr) noexcept;

    // Unified pie (innerRadius == 0) / annular ring sector (0 < innerRadius < outerRadius) fill
    // with deterministic segmentCount (0 = adaptive via ComputeArcSegments) and clean polar/disc UV mapping.
    [[nodiscard]] Result<void> FillAnnularSector(Vec2 center, float innerRadius, float outerRadius,
                                                 float startAngleRad, float sweepAngleRad, const FillStyle2D& style,
                                                 uint32_t segmentCount = 0u,
                                                 GeometryRejectInfo* outReject = nullptr) noexcept;

    // Radial cooldown / circular progress sweep (progress01 in [0, 1]).
    // In Y-down 2D screen space, startAngleRad = -kHalfPiF is 12 o'clock and clockwise=true sweeps +2*pi*progress.
    [[nodiscard]] Result<void> FillRadialCooldown(Vec2 center, float innerRadius, float outerRadius, float progress01,
                                                  const FillStyle2D& style, float startAngleRad = -kHalfPiF,
                                                  bool clockwise = true, uint32_t segmentCount = 0u,
                                                  GeometryRejectInfo* outReject = nullptr) noexcept;

    // Quadratic & Cubic Bezier curve strokes (fixedSegments == 0 uses adaptive de Casteljau subdivision;
    // fixedSegments > 0 uses deterministic bounded uniform subdivision; joins/caps follow style.strip).
    [[nodiscard]] Result<void> StrokeQuadraticBezier(Vec2 p0, Vec2 control, Vec2 p1, const StrokeStyle2D& style,
                                                     uint32_t fixedSegments = 0u,
                                                     GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> StrokeCubicBezier(Vec2 p0, Vec2 control1, Vec2 control2, Vec2 p1,
                                                 const StrokeStyle2D& style, uint32_t fixedSegments = 0u,
                                                 GeometryRejectInfo* outReject = nullptr) noexcept;

    // Dashed open or closed polyline with alternating dash/gap pattern and phase offset.
    // Dashes spanning polyline corners emit multi-point subpaths so miter/bevel/round joins stay intact.
    [[nodiscard]] Result<void> StrokeDashedPolyline(Span<const Vec2> points, bool closed,
                                                    const DashPattern2D& pattern, const StrokeStyle2D& style,
                                                    GeometryRejectInfo* outReject = nullptr) noexcept;
    [[nodiscard]] Result<void> StrokeDashedPolyline(Span<const Vec2> points, bool closed, float dashLength,
                                                    float gapLength, float phaseOffset, const StrokeStyle2D& style,
                                                    GeometryRejectInfo* outReject = nullptr) noexcept;

    // Records a 9-slice panel mesh (16 vertices, 54 indices) directly into the Painter2D command stream.
    [[nodiscard]] Result<void> DrawNineSlice(const NineSliceDesc& desc,
                                             GeometryRejectInfo* outReject = nullptr) noexcept;

    // Validate & tessellate entire recorded packet and submit atomically to sink.
    // Fails if an unconsumed active path remains, or if ANY command/capacity check fails (zero partial commits).
    [[nodiscard]] Result<PainterStats> Submit(IGeometryReservationSink& sink, const GeometrySubmitMeta& baseMeta,
                                              const GeometryBatchLimits& limits = GeometryBatchLimits{},
                                              GeometryRejectInfo* outReject = nullptr) noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] bool HasUnconsumedActivePath() const noexcept { return m_pathActive && !m_pathConsumed; }
    [[nodiscard]] uint32_t RecordedCommandCount() const noexcept { return static_cast<uint32_t>(m_commands.Size()); }

private:
    enum class PathOpKind : uint8_t {
        MoveTo = 0,
        LineTo = 1,
        QuadTo = 2,
        CubicTo = 3,
        Close = 4,
    };

    struct PathOp {
        PathOpKind kind = PathOpKind::MoveTo;
        uint32_t firstPoint = 0u;
        uint32_t pointCount = 0u;
    };

    enum class DrawCmdKind : uint8_t {
        PathStroke = 0,
        PathFill = 1,
        ArcStroke = 2,
        SectorFill = 3,
        RingFill = 4,
        GradientRect = 5,
        RoundedRectFillAA = 6,
        RoundedRectStrokeAA = 7,
        NineSlice = 8,
    };

    struct RecordedCommand {
        DrawCmdKind kind = DrawCmdKind::PathFill;
        Transform2D targetTransform = Transform2D::Identity();
        float ancestorOpacity = 1.0f;
        uint32_t firstOp = 0u;
        uint32_t opCount = 0u;
        FillStyle2D fillStyle{};
        StrokeStyle2D strokeStyle{};
        // Primitive parameters (Arc / Sector / Ring / GradientRect / RoundedRectAA / NineSlice).
        Vec2 centerOrMin{};
        Vec2 sizeOrAxisStart{};
        Vec2 axisEnd{};
        float innerRadius = 0.0f;
        float outerRadius = 0.0f;
        float startAngle = 0.0f;
        float sweepAngle = 0.0f;
        uint32_t colorStartRGBA = 0xFFFFFFFFu;
        uint32_t colorEndRGBA = 0xFFFFFFFFu;
        uint32_t explicitSegments = 0u;
        FixedArray<float, 4> cornerRadii{};
        float fringeWidthPx = 1.0f;
        float strokeWidth = 0.0f;
        NineSliceDesc nineSlice{};
    };

    [[nodiscard]] Result<void> PushActiveOp(PathOpKind kind, Span<const Vec2> pts,
                                            GeometryRejectInfo* outReject) noexcept;
    [[nodiscard]] Result<void> CaptureActivePathToFrozen(uint32_t& outFirstOp, uint32_t& outOpCount,
                                                         GeometryRejectInfo* outReject) noexcept;
    void DestroyWorkspace() noexcept;

    struct SubmitWorkspace;

    AllocatorContext m_allocator{};
    TessellationBudget m_budget{};
    Transform2D m_targetTransform = Transform2D::Identity();
    float m_ancestorOpacity = 1.0f;
    uint64_t m_targetLeaseToken = 0u;
    uint32_t m_deviceGeneration = 0u;

    // Active path builder storage.
    Array<PathOp> m_activeOps;
    Array<Vec2> m_activePoints;
    bool m_pathActive = false;
    bool m_pathConsumed = false;
    bool m_hasCurrentPoint = false;
    uint32_t m_activeSubpathCount = 0u;

    // Frozen recorded packet storage (immutable after record).
    Array<PathOp> m_frozenOps;
    Array<Vec2> m_frozenPoints;
    Array<RecordedCommand> m_commands;
    SubmitWorkspace* m_workspace = nullptr;
    bool m_initialized = false;
};

struct GeometryCacheStats {
    uint32_t capacity = 0u;
    uint32_t liveCount = 0u;
    uint64_t hits = 0u;
    uint64_t misses = 0u;
    uint64_t inserts = 0u;
    uint64_t invalidations = 0u;
};

// Bounded geometry cache with explicit device/instance generation & lease invalidation (geometry.md §6.2).
class GeometryCache2D {
public:
    struct Entry {
        GeometryCacheKey key{};
        uint64_t keyHash = 0u;
        uint64_t targetLeaseToken = 0u;
        uint32_t vertexCount = 0u;
        uint32_t indexCount = 0u;
        uint32_t firstVertex = 0u;
        uint32_t firstIndex = 0u;
        Rect2 bounds{};
        bool occupied = false;
    };

    GeometryCache2D() noexcept = default;
    ~GeometryCache2D() = default;
    GeometryCache2D(const GeometryCache2D&) = delete;
    GeometryCache2D& operator=(const GeometryCache2D&) = delete;
    GeometryCache2D(GeometryCache2D&&) noexcept = default;
    GeometryCache2D& operator=(GeometryCache2D&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, uint32_t maxEntries = 256u) noexcept;
    void Clear() noexcept;
    void InvalidateDeviceGeneration(uint32_t activeDeviceGeneration) noexcept;
    void InvalidateInstanceGeneration(uint32_t recycledInstanceGeneration) noexcept;

    [[nodiscard]] const Entry* Find(const GeometryCacheKey& key, uint64_t activeLeaseToken,
                                    uint32_t activeDeviceGeneration) const noexcept;
    [[nodiscard]] Result<void> Insert(const Entry& entry) noexcept;
    [[nodiscard]] uint32_t LiveCount() const noexcept { return m_liveCount; }
    [[nodiscard]] uint32_t Capacity() const noexcept { return static_cast<uint32_t>(m_entries.Size()); }
    [[nodiscard]] GeometryCacheStats Stats() const noexcept {
        return GeometryCacheStats{Capacity(), m_liveCount, m_hits, m_misses, m_inserts, m_invalidations};
    }
    void ResetStats() noexcept {
        m_hits = 0u;
        m_misses = 0u;
        m_inserts = 0u;
        m_invalidations = 0u;
    }

private:
    Array<Entry> m_entries;
    uint32_t m_liveCount = 0u;
    mutable uint64_t m_hits = 0u;
    mutable uint64_t m_misses = 0u;
    uint64_t m_inserts = 0u;
    uint64_t m_invalidations = 0u;
    bool m_initialized = false;
};

} // namespace nova::render::geometry
