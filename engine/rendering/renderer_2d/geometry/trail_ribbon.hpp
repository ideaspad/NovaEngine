#pragma once

#include <cstddef>
#include <cstdint>

#include "geometry_types.hpp"

namespace nova::render::geometry {

enum class CoordinateSpace2D : uint8_t {
    World = 0,
    Local = 1,
};

enum class TrailSamplingMode : uint8_t {
    Threshold = 0,
    Equidistant = 1,
};

enum class TrailOverflowPolicy : uint8_t {
    StrictReject = 0,
    RollingWindow = 1,
};

enum class TrailStopPolicy : uint8_t {
    AgeOut = 0,
    ImmediateClear = 1,
};

enum class StripWidthSpace : uint8_t {
    WorldUnits = 0,
    TargetPixels = 1,
};

enum class StripJoinStyle : uint8_t {
    Miter = 0,
    Bevel = 1,
    Round = 2,
};

enum class StripCapStyle : uint8_t {
    Butt = 0,
    Square = 1,
    Round = 2,
};

enum class StripUvMode : uint8_t {
    Stretch = 0,
    Tile = 1,
};

enum class ParticleDeathPolicy : uint8_t {
    ImmediateRemoveBreak = 0,
    ImmediateRemoveReconnect = 1,
    FreezeLastPositionUntilExpiry = 2,
};

// Optional piecewise-linear curve over normalized [0..1] parameter (width or alpha vs arc length / age).
struct ScalarCurveKey {
    float t = 0.0f;
    float value = 1.0f;
};

struct ScalarCurve {
    static constexpr size_t kMaxKeys = 8u;
    FixedArray<ScalarCurveKey, kMaxKeys> keys{};
    uint32_t keyCount = 0u;

    [[nodiscard]] float Evaluate(float t, float fallback = 1.0f) const noexcept;
};

// Shared styling for Line / Beam / Trail / Ribbon / Stroke generation (geometry.md §4).
struct StripStyle {
    float widthStart = 2.0f;
    float widthEnd = 2.0f;
    ScalarCurve widthCurve{};
    ScalarCurve ageWidthCurve{};
    uint32_t colorStartRGBA = 0xFFFFFFFFu;
    uint32_t colorEndRGBA = 0xFFFFFFFFu;
    ScalarCurve ageAlphaCurve{};
    StripWidthSpace widthSpace = StripWidthSpace::WorldUnits;
    StripJoinStyle joinStyle = StripJoinStyle::Miter;
    StripCapStyle capStyle = StripCapStyle::Butt;
    float miterLimit = 2.0f;
    StripUvMode uvMode = StripUvMode::Stretch;
    float tilePeriod = 1.0f;
    double uvPhaseOffset = 0.0;
    float tolerancePx = 0.25f;
    bool closed = false;
    bool premultipliedColor = false;
};

// Input vertex for Polyline / Line with optional per-point width/color/keypoint/break flags.
struct PolylinePoint {
    Vec2 position{};
    float widthScale = 1.0f;
    uint32_t colorRGBA = 0xFFFFFFFFu;
    bool hasExplicitColor = false;
    bool isKeypoint = false;
    bool breakBefore = false;
};

// Input pair for dual-edge sword slash strips (root & tip).
struct DualEdgePoint {
    Vec2 edgeA{};
    Vec2 edgeB{};
    uint32_t colorRGBA = 0xFFFFFFFFu;
    bool hasExplicitColor = false;
    bool breakBefore = false;
};

// Configuration for a bounded ring Trail / Sword Slash history (geometry.md §3.1).
struct TrailConfig {
    CoordinateSpace2D space = CoordinateSpace2D::World;
    uint32_t clockDomainId = 0u;
    TrailSamplingMode samplingMode = TrailSamplingMode::Threshold;
    TrailOverflowPolicy overflowPolicy = TrailOverflowPolicy::RollingWindow;
    TrailStopPolicy stopPolicy = TrailStopPolicy::AgeOut;
    bool dualEdge = false;
    double minDistance = 0.0;  // threshold mode distance
    double spacing = 1.0;      // equidistant mode positive spacing
    double pointLifetime = 0.5;
    double maxSpeed = 0.0;     // 0 = disabled; >0 rejects steps exceeding maxSpeed
    uint32_t maxPoints = 256u;
    uint32_t maxSubstepsPerStep = 64u;
};

// Stored ring entry (geometry.md §2.1).
struct TrailPointRecord {
    Vec2 posA{};               // center in single-edge mode, edgeA in dual-edge mode
    Vec2 posB{};               // unused in single-edge mode, edgeB in dual-edge mode
    double bornTime = 0.0;
    double cumulativeLength = 0.0;
    float widthOverride = 0.0f;
    uint32_t colorRGBA = 0xFFFFFFFFu;
    uint64_t sourceBirthSeq = 0u;
    bool hasExplicitColor = false;
    bool breakBefore = false;
};

// Optional temporary head point appended during read-only extraction (NEVER written back to history).
struct TrailTempHeadSample {
    bool enabled = false;
    Vec2 posA{};
    Vec2 posB{};
    double time = 0.0;
    float widthOverride = 0.0f;
    uint32_t colorRGBA = 0xFFFFFFFFu;
    bool hasExplicitColor = false;
};

// Diagnostic summary of a strip/trail extraction.
struct StripExtractionStats {
    uint32_t batchCount = 0u;
    uint64_t totalVertices = 0u;
    uint64_t totalIndices = 0u;
    uint64_t totalPayloadBytes = 0u;
    Rect2 bounds{};
};

// Bounded ring-buffer trail history with exact aging, equidistant resampling, detach,
// slot reuse isolation, and read-only multi-viewport extraction (geometry.md §3.1, V07).
class TrailHistory2D {
public:
    TrailHistory2D() noexcept = default;
    ~TrailHistory2D() = default;
    TrailHistory2D(const TrailHistory2D&) = delete;
    TrailHistory2D& operator=(const TrailHistory2D&) = delete;
    TrailHistory2D(TrailHistory2D&&) noexcept = default;
    TrailHistory2D& operator=(TrailHistory2D&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, const TrailConfig& config,
                                          uint32_t slotId = 0u, uint32_t instanceGeneration = 1u,
                                          GeometryRejectInfo* outReject = nullptr) noexcept;

    // Pool slot reuse: clears all points, resets carry/raw samples/step sequence and bumps generation
    // so the new occupant's first point NEVER links to the previous occupant's tail (V07).
    void ReuseSlot(uint32_t newInstanceGeneration) noexcept;

    // Immediate discard of all points (unlike StopEmitting which lets tail age out).
    void Clear() noexcept;

    // Stop/resume emission. Stopping prevents adding new points while existing tail ages out.
    void SetEmitting(bool emitting) noexcept;

    // Pause freezes point aging and ignores samples until resumed.
    // Resuming with a jump detaches cleanly if detachOnResume is true.
    void SetPaused(bool paused, bool detachOnResume = false) noexcept;

    // Explicit teleport/discontinuity: resets carry & local UV origin; old segment fades independently.
    void Detach() noexcept;

    // Detach local-space trail from parent by transforming entire history + previous raw sample
    // + width scale into world space using lastValidWorldMatrix.
    // Rejects atomically when matrix is singular and requireExactAppearance is true.
    [[nodiscard]] Result<void> DetachFromLocalParent(const Transform2D& lastValidWorldMatrix,
                                                     bool requireExactAppearance = true,
                                                     GeometryRejectInfo* outReject = nullptr) noexcept;

    // Advances trail by one simulation/presentation step.
    // Deduplicates by (instanceGeneration, stepSeq). Atomic on failure: ring, carry, raw sample
    // and lastStepSeq are untouched when rejected.
    [[nodiscard]] Result<void> StepSample(uint64_t stepSeq, double nowTime, Vec2 posA,
                                          Vec2 posB = Vec2{}, uint32_t colorRGBA = 0xFFFFFFFFu,
                                          bool hasExplicitColor = false, float widthOverride = 0.0f,
                                          uint64_t sourceBirthSeq = 0u,
                                          GeometryRejectInfo* outReject = nullptr) noexcept;

    // Read-only accessors (safe for multi-viewport / multi-camera extraction without mutation).
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] const TrailConfig& Config() const noexcept { return m_config; }
    [[nodiscard]] uint32_t SlotId() const noexcept { return m_slotId; }
    [[nodiscard]] uint32_t InstanceGeneration() const noexcept { return m_instanceGeneration; }
    [[nodiscard]] bool IsEmitting() const noexcept { return m_emitting; }
    [[nodiscard]] bool IsPaused() const noexcept { return m_paused; }
    [[nodiscard]] uint32_t PointCount() const noexcept { return m_count; }
    [[nodiscard]] uint32_t Capacity() const noexcept { return m_capacity; }
    [[nodiscard]] bool IsEmpty() const noexcept { return m_count == 0u; }
    [[nodiscard]] double CarryDistance() const noexcept { return m_carryDistance; }
    [[nodiscard]] double LastTime() const noexcept { return m_lastTime; }
    [[nodiscard]] uint64_t LastStepSeq() const noexcept { return m_lastStepSeq; }
    [[nodiscard]] uint64_t SampleCount() const noexcept { return m_sampleCount; }
    [[nodiscard]] uint64_t EvictedCount() const noexcept { return m_evictedCount; }
    [[nodiscard]] double WidthScaleFactor() const noexcept { return m_widthScaleFactor; }

    // Logical index j in [0, PointCount()): stored at (head + j) % capacity.
    [[nodiscard]] const TrailPointRecord& PointAt(uint32_t logicalIndex) const noexcept;

    // Read-only extraction into a reservation sink for any camera/viewport (V07).
    // Does NOT mutate this TrailHistory2D; safe to invoke repeatedly across viewports in any order.
    [[nodiscard]] Result<StripExtractionStats> ExtractToSink(
        IGeometryReservationSink& sink, double evalTime, const StripStyle& style,
        const Transform2D& localToWorld, const Transform2D& worldToTarget, float ancestorOpacity,
        const GeometrySubmitMeta& meta, const GeometryBatchLimits& limits = GeometryBatchLimits{},
        const TrailTempHeadSample* tempHead = nullptr,
        GeometryRejectInfo* outReject = nullptr) const noexcept;

private:
    AllocatorContext m_allocator{};
    TrailConfig m_config{};
    Array<TrailPointRecord> m_ring;
    uint32_t m_slotId = 0u;
    uint32_t m_instanceGeneration = 1u;
    uint32_t m_head = 0u;
    uint32_t m_count = 0u;
    uint32_t m_capacity = 0u;
    uint64_t m_lastStepSeq = 0u;
    bool m_hasLastStepSeq = false;
    double m_lastTime = 0.0;
    bool m_hasLastTime = false;
    double m_carryDistance = 0.0;
    Vec2 m_prevRawA{};
    Vec2 m_prevRawB{};
    double m_prevRawTime = 0.0;
    bool m_hasPrevRaw = false;
    double m_widthScaleFactor = 1.0;
    double m_activeSegmentCumLen = 0.0;
    bool m_emitting = true;
    bool m_paused = false;
    bool m_detachPending = false;
    uint64_t m_sampleCount = 0u;
    uint64_t m_evictedCount = 0u;
    bool m_initialized = false;
};

// Read-only particle ribbon sample input (geometry.md §3.2).
// P15 never queries VFX internals; callers supply frozen sorted or unsorted particle samples.
struct ParticleRibbonSample {
    uint32_t emitterInstanceGen = 0u;
    uint32_t ribbonId = 0u;
    uint64_t parentBirthSeq = 0u;
    uint64_t birthSeq = 0u;
    uint64_t stableLocalKey = 0u;
    Vec2 position{};
    float width = 1.0f;
    uint32_t colorRGBA = 0xFFFFFFFFu;
    float age = 0.0f;
    float lifetime = 1.0f;
    bool alive = true;
};

struct RibbonGroupingOptions {
    bool isolateByParentBirthSeq = true;
    ParticleDeathPolicy deathPolicy = ParticleDeathPolicy::ImmediateRemoveBreak;
};

// Shared strip / polyline / beam / dual-edge / particle-ribbon mesh generator (geometry.md §4).
class StripMeshGenerator2D {
public:
    // Douglas-Peucker polyline simplification preserving endpoints, break markers, and keypoints.
    [[nodiscard]] static Result<void> SimplifyPolyline(AllocatorContext allocator,
                                                       Span<const PolylinePoint> input, float maxDeviation,
                                                       Array<PolylinePoint>& outSimplified) noexcept;

    // Extract a single polyline (open or closed, optional breaks) with full join/cap/UV/batching.
    [[nodiscard]] static Result<StripExtractionStats> ExtractPolyline(
        AllocatorContext allocator, IGeometryReservationSink& sink, Span<const PolylinePoint> points,
        const StripStyle& style, const Transform2D& localToWorld, const Transform2D& worldToTarget,
        float ancestorOpacity, const GeometrySubmitMeta& meta,
        const GeometryBatchLimits& limits = GeometryBatchLimits{},
        GeometryRejectInfo* outReject = nullptr) noexcept;

    // Extract a two-anchor Beam; if either anchor is invalid, immediately outputs 0 segments.
    [[nodiscard]] static Result<StripExtractionStats> ExtractBeam(
        AllocatorContext allocator, IGeometryReservationSink& sink, Vec2 anchorA, bool validA, Vec2 anchorB,
        bool validB, const StripStyle& style, const Transform2D& localToWorld, const Transform2D& worldToTarget,
        float ancestorOpacity, const GeometrySubmitMeta& meta,
        const GeometryBatchLimits& limits = GeometryBatchLimits{},
        GeometryRejectInfo* outReject = nullptr) noexcept;

    // Extract a dual-edge sword slash strip (root & tip), detecting crossover/degenerate edges.
    [[nodiscard]] static Result<StripExtractionStats> ExtractDualEdgeStrip(
        AllocatorContext allocator, IGeometryReservationSink& sink, Span<const DualEdgePoint> points,
        const StripStyle& style, const Transform2D& localToWorld, const Transform2D& worldToTarget,
        float ancestorOpacity, const GeometrySubmitMeta& meta,
        const GeometryBatchLimits& limits = GeometryBatchLimits{},
        GeometryRejectInfo* outReject = nullptr) noexcept;

    // Group & sort particle ribbon samples deterministically by (emitterInstanceGen, ribbonId, [parentBirthSeq])
    // and (birthSeq, stableLocalKey) -- NEVER by array index -- then extract all groups atomically.
    [[nodiscard]] static Result<StripExtractionStats> ExtractParticleRibbons(
        AllocatorContext allocator, IGeometryReservationSink& sink, Span<const ParticleRibbonSample> samples,
        const RibbonGroupingOptions& grouping, const StripStyle& style, const Transform2D& localToWorld,
        const Transform2D& worldToTarget, float ancestorOpacity, const GeometrySubmitMeta& meta,
        const GeometryBatchLimits& limits = GeometryBatchLimits{},
        GeometryRejectInfo* outReject = nullptr) noexcept;
};

} // namespace nova::render::geometry
