#pragma once

#include <stddef.h>
#include <stdint.h>

#include "math/vec2.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::vfx::compute {

inline constexpr uint64_t kNoPredecessorBirthSeq = UINT64_MAX;

enum class ComputeTrailMode : uint8_t {
    TrailPerParticle = 0u, // Connect consecutive sampleOrdinals of the same ownerBirthSeq
    RibbonChain = 1u,      // Connect by explicit predecessorBirthSeq within the same ribbon band
};

enum class ComputeTrailUvMode : uint8_t {
    Stretch = 0u,
    TileArcLength = 1u,
};

// Resident GPU-compatible trail/ribbon history record (particle-compute.md §5.1).
// Uses stable birthSeq & predecessorBirthSeq / sampleOrdinal, NEVER compacted array slot index.
struct ComputeTrailPointRecord {
    uint32_t ownerInstanceGen = 0u;
    uint32_t playGeneration = 0u;
    uint32_t emitterId = 0u;
    uint32_t bandId = 0u;

    uint64_t ownerBirthSeq = 0u;
    uint64_t predecessorBirthSeq = kNoPredecessorBirthSeq;
    uint32_t sampleOrdinal = 0u;
    uint32_t referenceFrameGen = 0u;

    bool breakSegment = false;
    bool alive = false;
    uint64_t sampleStep = 0u;
    uint64_t expireStep = 0u;

    Vec2 position{0.0f, 0.0f};
    float cumulativeArcLength = 0.0f;
    float width = 2.0f;
    uint32_t colorRGBA = 0xFFFFFFFFu;
};

struct ComputeTrailConfig {
    ComputeTrailMode mode = ComputeTrailMode::TrailPerParticle;
    ComputeTrailUvMode uvMode = ComputeTrailUvMode::TileArcLength;
    uint32_t capacity = 32u;
    float minSpacing = 1.0f;
    float pointLifetimeSeconds = 0.125f;
    float defaultWidth = 2.0f;
    float uvTilePeriod = 1.0f;
    bool keepTailOnDeath = true;
    bool allowRollingEviction = true;
};

struct ComputeTrailCounters {
    uint64_t samplesAppended = 0u;
    uint64_t samplesExpired = 0u;
    uint64_t samplesEvicted = 0u;
    uint64_t zeroLengthSkipped = 0u;
    uint64_t nonFiniteRejected = 0u;
    uint64_t capacityOverflowCount = 0u;
    uint64_t segmentBreaksRecorded = 0u;
    uint64_t stripBudgetRejections = 0u;
};

// 20-byte vertex matching Renderer2D Vertex2D & P15 geometry.md §2.1 layout:
//   position (f32x2 = 8 B), colorRGBA (u32 = 4 B), uv (f32x2 = 8 B).
struct ComputeTrailVertex20 {
    float x = 0.0f;
    float y = 0.0f;
    uint32_t colorRGBA = 0xFFFFFFFFu;
    float u = 0.0f;
    float v = 0.0f;
};

static_assert(sizeof(ComputeTrailVertex20) == 20u, "ComputeTrailVertex20 must be exactly 20 bytes");

// Instanced triangle record for GPU compute trail drawing (particle-compute.md §5.1 item 3).
// Indirect draw writes (3, validTriangleCount, 0, 0, 0).
struct ComputeTrailTriangleRecord {
    ComputeTrailVertex20 v0{};
    ComputeTrailVertex20 v1{};
    ComputeTrailVertex20 v2{};
};

// Export point struct aligned with P15 geometry strip input for cross-checking.
struct ComputeTrailP15Point {
    Vec2 position{0.0f, 0.0f};
    float width = 2.0f;
    uint32_t colorRGBA = 0xFFFFFFFFu;
    float cumulativeArcLength = 0.0f;
    uint64_t ownerBirthSeq = 0u;
    bool breakSegment = false;
};

struct ComputeViewportRect2D {
    float minX = -1.0e6f;
    float minY = -1.0e6f;
    float maxX = 1.0e6f;
    float maxY = 1.0e6f;
    bool enabled = false;
};

// Single DrawIndexedIndirect argument block (20 bytes = 5 u32 words, particle-compute.md §5).
struct DrawIndexedIndirectArgs {
    uint32_t indexCount = 0u;
    uint32_t instanceCount = 0u;
    uint32_t firstIndex = 0u;
    int32_t vertexOffset = 0;
    uint32_t firstInstance = 0u;
};

static_assert(sizeof(DrawIndexedIndirectArgs) == 20u, "DrawIndexedIndirectArgs must be exactly 20 bytes");

struct ComputeTrailStripOutput {
    Array<ComputeTrailTriangleRecord> triangles;
    Array<ComputeTrailVertex20> vertices;
    Array<uint32_t> indices;
    uint32_t qualifiedSegmentCount = 0u;
    uint32_t visibleSegmentCount = 0u;
    uint32_t triangleCount = 0u;
    uint32_t directUpperBoundTriangles = 0u;
    DrawIndexedIndirectArgs indirectTriangleArgs{}; // (3, validTriangleCount, 0, 0, 0)
    bool budgetExceeded = false;

    ComputeTrailStripOutput() noexcept = default;
    ~ComputeTrailStripOutput() = default;
    ComputeTrailStripOutput(const ComputeTrailStripOutput&) = delete;
    ComputeTrailStripOutput& operator=(const ComputeTrailStripOutput&) = delete;
    ComputeTrailStripOutput(ComputeTrailStripOutput&&) noexcept = default;
    ComputeTrailStripOutput& operator=(ComputeTrailStripOutput&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator) noexcept;
    void Clear() noexcept;
};

// Resident compute trail/ribbon history page.
// Single simulation sampling is shared read-only across any number of viewports (V07).
class ComputeTrailHistoryPage {
public:
    ComputeTrailHistoryPage() noexcept = default;
    ~ComputeTrailHistoryPage() = default;
    ComputeTrailHistoryPage(const ComputeTrailHistoryPage&) = delete;
    ComputeTrailHistoryPage& operator=(const ComputeTrailHistoryPage&) = delete;
    ComputeTrailHistoryPage(ComputeTrailHistoryPage&&) noexcept = default;
    ComputeTrailHistoryPage& operator=(ComputeTrailHistoryPage&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, const ComputeTrailConfig& config,
                                          float stepDtSeconds) noexcept;
    void Reset() noexcept;
    void ClearHistory() noexcept;
    [[nodiscard]] Result<void> CopyFrom(const ComputeTrailHistoryPage& src) noexcept;

    // Expires all records where currentStep >= expireStep. Runs even when source particle is dead
    // or when current segment count is zero so history finishes aging cleanly.
    void ExpireAtStep(uint64_t currentStep) noexcept;

    // Appends a Trail sample for one particle identity. Enforces minSpacing (except first sample or break),
    // rejects non-finite coordinates, handles rolling eviction (promoting successor to new segment head),
    // and never cross-links different ownerBirthSeq values even if a particle slot was reused.
    [[nodiscard]] Result<bool> AppendTrailSample(uint32_t ownerInstanceGen, uint32_t playGeneration,
                                                 uint32_t emitterId, uint64_t ownerBirthSeq, uint64_t currentStep,
                                                 Vec2 position, float width, uint32_t colorRGBA,
                                                 uint32_t referenceFrameGen = 0u,
                                                 bool forceBreak = false) noexcept;

    // Appends a Ribbon node referencing an explicit predecessorBirthSeq within the same band.
    [[nodiscard]] Result<bool> AppendRibbonPoint(uint32_t ownerInstanceGen, uint32_t playGeneration,
                                                 uint32_t emitterId, uint32_t bandId, uint64_t ownerBirthSeq,
                                                 uint64_t predecessorBirthSeq, uint64_t currentStep, Vec2 position,
                                                 float width, uint32_t colorRGBA, uint32_t referenceFrameGen = 0u,
                                                 bool forceBreak = false) noexcept;

    // Removes a specific particle's record(s) (e.g. middle particle death in Ribbon).
    // Does NOT reconnect predecessor to successor: removing B from A->B, C->D leaves only C->D (never A->C).
    void RemoveParticleRecords(uint32_t ownerInstanceGen, uint32_t playGeneration, uint32_t emitterId,
                               uint64_t ownerBirthSeq) noexcept;

    // Marks explicit discontinuity on next append (teleport / detach / reference frame change).
    void MarkBreakAll() noexcept;

    // Pure read-only per-viewport strip generation (never mutates history or sample count!).
    // Atomic budget check: if needed triangles/vertices/indices exceed budgets, rejects atomically with 0 output.
    [[nodiscard]] Result<void> BuildStripForViewport(const ComputeViewportRect2D& viewport, uint32_t maxTriangleBudget,
                                                     ComputeTrailStripOutput& outStrip,
                                                     uint32_t maxVertexBudget = 65535u,
                                                     uint32_t maxIndexBudget = 196605u) const noexcept;

    // Pure read-only per-viewport strip generation filtered to a single emitterId in a shared multi-emitter page.
    [[nodiscard]] Result<void> BuildStripForEmitterViewport(uint32_t emitterId, const ComputeViewportRect2D& viewport,
                                                            uint32_t maxTriangleBudget,
                                                            ComputeTrailStripOutput& outStrip,
                                                            uint32_t maxVertexBudget = 65535u,
                                                            uint32_t maxIndexBudget = 196605u) const noexcept;

    // Exports live ordered points for cross-checking against P15 geometry strip builder.
    [[nodiscard]] Result<void> ExportP15Points(Array<ComputeTrailP15Point>& outPoints) const noexcept;

    // Multi-emitter & playGeneration isolation helpers (preventing stale trail history leaking across reused slots).
    [[nodiscard]] uint32_t LivePointCountForEmitter(uint32_t emitterId) const noexcept;
    [[nodiscard]] uint32_t LivePointCountForPlayGeneration(uint32_t playGeneration) const noexcept;
    [[nodiscard]] bool HasStalePlayGenerationRecords(uint32_t activePlayGeneration) const noexcept;
    [[nodiscard]] uint32_t PurgeStalePlayGenerations(uint32_t activePlayGeneration) noexcept;

    [[nodiscard]] uint32_t LivePointCount() const noexcept { return static_cast<uint32_t>(m_records.Size()); }
    [[nodiscard]] uint32_t Capacity() const noexcept { return m_config.capacity; }
    [[nodiscard]] uint32_t ExpireStepDelta() const noexcept { return m_expireStepDelta; }
    [[nodiscard]] const ComputeTrailConfig& Config() const noexcept { return m_config; }
    [[nodiscard]] const ComputeTrailCounters& Counters() const noexcept { return m_counters; }
    [[nodiscard]] Span<const ComputeTrailPointRecord> Records() const noexcept { return m_records.AsSpan(); }
    [[nodiscard]] uint64_t ComputeDigest(uint64_t seed = 0u) const noexcept;

private:
    [[nodiscard]] bool ShouldConnect(const ComputeTrailPointRecord& a, const ComputeTrailPointRecord& b) const noexcept;

    AllocatorContext m_allocator{};
    ComputeTrailConfig m_config{};
    uint32_t m_expireStepDelta = 1u;
    bool m_initialized = false;
    bool m_pendingBreakAll = false;
    Array<ComputeTrailPointRecord> m_records;
    ComputeTrailCounters m_counters{};
};

} // namespace nova::vfx::compute
