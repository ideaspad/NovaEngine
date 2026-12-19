#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "../draw_types.hpp"
#include "hash/hash.hpp"
#include "math/color.hpp"
#include "math/rect2.hpp"
#include "math/transform2d.hpp"
#include "math/vec2.hpp"
#include "memory/allocator.hpp"
#include "memory/capacity.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

namespace nova::render::geometry {

inline constexpr uint32_t kVertexStrideBytes = static_cast<uint32_t>(sizeof(Vertex2D));
static_assert(kVertexStrideBytes == 20u);

inline constexpr uint32_t kDefaultMaxBatchVertices = kDefaultMaxMeshVerticesPerBatch; // 65,535
inline constexpr uint32_t kDefaultMaxBatchIndices = kDefaultMaxMeshIndicesPerBatch;   // 196,605
inline constexpr uint32_t kBaseVertexLayoutId = 1u;                                   // 20B Vertex2D

inline constexpr double kPiD = 3.14159265358979323846;
inline constexpr double kTwoPiD = 6.28318530717958647692;
inline constexpr double kHalfPiD = 1.57079632679489661923;
inline constexpr float kPiF = 3.14159265358979323846f;
inline constexpr float kTwoPiF = 6.28318530717958647692f;
inline constexpr float kHalfPiF = 1.57079632679489661923f;

// Checked 64-bit arithmetic helpers (CPP_STYLE §4).
[[nodiscard]] constexpr bool CheckAddU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b > UINT64_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] constexpr bool CheckMulU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (a == 0u || b == 0u) {
        out = 0u;
        return true;
    }
    if (a > UINT64_MAX / b) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] constexpr bool CheckAddU32(uint32_t a, uint32_t b, uint32_t& out) noexcept {
    if (b > UINT32_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] inline bool IsFiniteDouble(double value) noexcept {
    return std::isfinite(value);
}

[[nodiscard]] inline bool IsFiniteTransform2D(const Transform2D& t) noexcept {
    return IsFiniteFloat(t.m00) && IsFiniteFloat(t.m01) && IsFiniteFloat(t.m02) &&
           IsFiniteFloat(t.m10) && IsFiniteFloat(t.m11) && IsFiniteFloat(t.m12);
}

[[nodiscard]] inline bool IsFiniteVertex2D(const Vertex2D& v) noexcept {
    return IsFiniteFloat(v.x) && IsFiniteFloat(v.y) && IsFiniteFloat(v.u) && IsFiniteFloat(v.v);
}

// Maximum singular value of the 2x2 linear part of an affine Transform2D (geometry.md §5.2).
// Used as the exact upper bound on circle radius magnification under rotation + non-uniform scale + shear.
[[nodiscard]] inline double MaxSingularValue2x2(const Transform2D& t) noexcept {
    const double a = static_cast<double>(t.m00);
    const double b = static_cast<double>(t.m01);
    const double c = static_cast<double>(t.m10);
    const double d = static_cast<double>(t.m11);
    const double s1 = a * a + b * b + c * c + d * d;
    const double det = a * d - b * c;
    const double diffSq = s1 * s1 - 4.0 * det * det;
    const double root = diffSq > 0.0 ? std::sqrt(diffSq) : 0.0;
    const double lambdaMax = 0.5 * (s1 + root);
    return lambdaMax > 0.0 ? std::sqrt(lambdaMax) : 0.0;
}

[[nodiscard]] inline double MaxSingularValue2x2(const Mat3& m) noexcept {
    return MaxSingularValue2x2(
        Transform2D(m.m[0][0], m.m[0][1], m.m[0][2], m.m[1][0], m.m[1][1], m.m[1][2]));
}

// Compute base geometry payload bytes: 20 * V + indexBytes * I (geometry.md §6.1).
[[nodiscard]] inline bool ComputeMeshPayloadBytes(uint64_t vertexCount, uint64_t indexCount,
                                                  rhi::IndexFormat indexFormat, uint64_t& outBytes) noexcept {
    const uint64_t indexBytes = (indexFormat == rhi::IndexFormat::Uint32) ? 4u : 2u;
    uint64_t vBytes = 0u;
    uint64_t iBytes = 0u;
    if (!CheckMulU64(vertexCount, kVertexStrideBytes, vBytes) || !CheckMulU64(indexCount, indexBytes, iBytes) ||
        !CheckAddU64(vBytes, iBytes, outBytes)) {
        return false;
    }
    return true;
}

// Premultiply straight RGBA8 or scale already-premultiplied RGBA8 by coverage * ancestorOpacity.
[[nodiscard]] inline uint32_t ScalePremultipliedRGBA8(uint32_t premulRgba, float factor) noexcept {
    float f = factor;
    if (!(f > 0.0f)) {
        return 0u;
    }
    if (f > 1.0f) {
        f = 1.0f;
    }
    auto scaleByte = [f](uint8_t c) noexcept -> uint8_t {
        const float scaled = static_cast<float>(c) * f + 0.5f;
        if (scaled >= 255.0f) {
            return 255u;
        }
        if (!(scaled > 0.0f)) {
            return 0u;
        }
        return static_cast<uint8_t>(scaled);
    };
    return PackRGBA8(scaleByte(UnpackColorR(premulRgba)), scaleByte(UnpackColorG(premulRgba)),
                     scaleByte(UnpackColorB(premulRgba)), scaleByte(UnpackColorA(premulRgba)));
}

[[nodiscard]] inline uint32_t LerpRGBA8(uint32_t a, uint32_t b, float t) noexcept {
    float clamped = t;
    if (!(clamped > 0.0f)) {
        clamped = 0.0f;
    } else if (clamped > 1.0f) {
        clamped = 1.0f;
    }
    auto lerpChan = [clamped](uint8_t ca, uint8_t cb) noexcept -> uint8_t {
        const float v = static_cast<float>(ca) + (static_cast<float>(cb) - static_cast<float>(ca)) * clamped + 0.5f;
        if (v >= 255.0f) {
            return 255u;
        }
        if (!(v > 0.0f)) {
            return 0u;
        }
        return static_cast<uint8_t>(v);
    };
    return PackRGBA8(lerpChan(UnpackColorR(a), UnpackColorR(b)), lerpChan(UnpackColorG(a), UnpackColorG(b)),
                     lerpChan(UnpackColorB(a), UnpackColorB(b)), lerpChan(UnpackColorA(a), UnpackColorA(b)));
}

struct PremulColorF {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    float a = 0.0f;
};

// Analytical premultiplied fragment effective color (geometry.md §5.3):
// effectiveColor = premultipliedColor * interpolatedCoverage * ancestorOpacity
[[nodiscard]] constexpr PremulColorF EvaluatePremultipliedEdgeColor(PremulColorF premulColor, float coverage,
                                                                    float ancestorOpacity) noexcept {
    const float c = coverage < 0.0f ? 0.0f : (coverage > 1.0f ? 1.0f : coverage);
    const float op = ancestorOpacity < 0.0f ? 0.0f : (ancestorOpacity > 1.0f ? 1.0f : ancestorOpacity);
    const float scale = c * op;
    return PremulColorF{premulColor.r * scale, premulColor.g * scale, premulColor.b * scale, premulColor.a * scale};
}

// Structured capacity & rejection diagnostics (geometry.md §6).
enum class GeometryRejectKind : uint8_t {
    None = 0,
    InvalidInput,
    NonFiniteValue,
    VersionMismatch,
    EmptyGeometry,
    CapacityExceeded,
    IndexOverflow,
    QuotaExceeded,
    SelfIntersecting,
    DegenerateTopology,
    SingularTransform,
    UnsupportedFeature,
    StaleGeneration,
    ExternalBufferInvalid,
};

struct GeometryRejectInfo {
    GeometryRejectKind kind = GeometryRejectKind::None;
    uint32_t pathIndex = 0u;
    uint32_t pointIndex = 0u;
    uint64_t requiredCount = 0u;
    uint64_t availableCount = 0u;
    uint64_t requiredBytes = 0u;
    uint64_t availableBytes = 0u;
    StringView detail{};
};

// Budget limits for batch splitting and atomic frame reservation (geometry.md §6.1).
struct GeometryBatchLimits {
    uint32_t maxVerticesPerBatch = kDefaultMaxBatchVertices;
    uint32_t maxIndicesPerBatch = kDefaultMaxBatchIndices;
    rhi::IndexFormat preferredIndexFormat = rhi::IndexFormat::Uint16;
    bool allowUint32Fallback = false;
    uint32_t maxBatchesPerSubmission = 1024u;
};

// Common draw metadata attached to every submitted geometry segment.
struct GeometrySubmitMeta {
    rhi::TextureHandle texture{};
    rhi::SamplerHandle sampler{};
    rhi::RenderPipelineHandle pipeline{};
    uint32_t materialSlot = 0u;
    uint32_t materialBindingId = 0u;
    uint8_t blendMode = static_cast<uint8_t>(BlendMode2D::Alpha);
    int16_t sortingLayer = 0;
    int16_t zIndex = 0;
    uint32_t groupOrder = 0u;
    DrawGroupMode groupMode = DrawGroupMode::NormalPainterOrder;
    uint32_t localOrder = 0u;
    uint64_t explicitStableOrder = 0u;
    uint64_t entityStableId = 0u;
    uint64_t targetLeaseToken = 0u;
    uint32_t deviceGeneration = 0u;
    float zDepth = 0.0f;
    bool isOpaque = false;
};

// Atomic reservation request computed BEFORE writing any batch (geometry.md §2.2, §6.1).
struct GeometryReservationRequest {
    uint32_t segmentCount = 0u;
    uint64_t totalVertices = 0u;
    uint64_t totalIndices16 = 0u;
    uint64_t totalIndices32 = 0u;
    uint64_t totalPayloadBytes = 0u;
    uint32_t deviceGeneration = 0u;
    uint64_t targetLeaseToken = 0u;
};

// One counted, valid mesh segment produced by P15 and handed to P11/sink.
struct GeometrySegmentView {
    Span<const Vertex2D> vertices{};
    Span<const uint16_t> indices16{};
    Span<const uint32_t> indices32{};
    rhi::IndexFormat indexFormat = rhi::IndexFormat::Uint16;
    Rect2 bounds{};
    GeometrySubmitMeta meta{};
    uint32_t segmentOrdinal = 0u;
};

// Abstract atomic multi-segment reservation & commit sink (P15 -> P11 contract boundary).
// Callers (P11 Graphics2D adapter, RmlUi bridge, VFX compute bridge, or unit tests) implement
// this interface so P15 NEVER writes partial batches when capacity runs out on the last segment.
class IGeometryReservationSink {
public:
    virtual ~IGeometryReservationSink() = default;

    // Step 1: Atomically verify & reserve capacity for the entire multi-segment submission.
    // Must perform ZERO visible state mutation on failure.
    [[nodiscard]] virtual Result<uint64_t> BeginAtomicReservation(const GeometryReservationRequest& request,
                                                                  GeometryRejectInfo* outReject = nullptr) noexcept = 0;

    // Step 2: Append one segment inside an active reservation token.
    [[nodiscard]] virtual Result<void> WriteReservedSegment(uint64_t reservationToken,
                                                            const GeometrySegmentView& segment) noexcept = 0;

    // Step 3: Commit all segments atomically.
    [[nodiscard]] virtual Result<void> CommitReservation(uint64_t reservationToken) noexcept = 0;

    // Rollback/discard a reservation if a late error occurs before Commit.
    virtual void CancelReservation(uint64_t reservationToken) noexcept = 0;
};

// Owned recorded segment stored by MemoryGeometrySink for verification, CPU reference & staging.
struct RecordedGeometrySegment {
    uint32_t firstVertex = 0u;
    uint32_t vertexCount = 0u;
    uint32_t firstIndex = 0u;
    uint32_t indexCount = 0u;
    rhi::IndexFormat indexFormat = rhi::IndexFormat::Uint16;
    Rect2 bounds{};
    GeometrySubmitMeta meta{};
    uint32_t segmentOrdinal = 0u;
};

struct MemoryGeometrySinkBudget {
    uint64_t maxSegments = 4096u;
    uint64_t maxVertices = 1048576u;
    uint64_t maxIndices16 = 3145728u;
    uint64_t maxIndices32 = 3145728u;
    uint64_t maxPayloadBytes = 64ull * 1024ull * 1024ull;
};

// Bounded atomic reservation sink backed by Nova Foundation Arrays (zero STL).
// Enforces explicit vertex, index, segment, and byte budgets so last-segment overflow
// fails atomically BEFORE writing the first batch (geometry.md §6.1, V07, V14).
class MemoryGeometrySink final : public IGeometryReservationSink {
public:
    using Budget = MemoryGeometrySinkBudget;

    MemoryGeometrySink() noexcept = default;
    ~MemoryGeometrySink() override = default;
    MemoryGeometrySink(const MemoryGeometrySink&) = delete;
    MemoryGeometrySink& operator=(const MemoryGeometrySink&) = delete;
    MemoryGeometrySink(MemoryGeometrySink&&) noexcept = default;
    MemoryGeometrySink& operator=(MemoryGeometrySink&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, const Budget& budget = Budget{}) noexcept {
        if (!allocator.IsValid()) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Geometry.Sink"),
                                               StringView("invalid allocator context"), 1u});
        }
        m_allocator = allocator;
        m_budget = budget;
        m_segments = Array<RecordedGeometrySegment>(allocator);
        m_vertices = Array<Vertex2D>(allocator);
        m_indices16 = Array<uint16_t>(allocator);
        m_indices32 = Array<uint32_t>(allocator);
        m_committedPayloadBytes = 0u;
        m_activeToken = 0u;
        m_nextToken = 1u;
        m_expectedDeviceGen = 0u;
        m_initialized = true;
        return Result<void>::Success();
    }

    void ResetFrame() noexcept {
        m_segments.Clear();
        m_vertices.Clear();
        m_indices16.Clear();
        m_indices32.Clear();
        m_committedPayloadBytes = 0u;
        m_activeToken = 0u;
        m_stagedSegmentsStart = 0u;
        m_stagedVertsStart = 0u;
        m_stagedIdx16Start = 0u;
        m_stagedIdx32Start = 0u;
        m_stagedPayloadBytes = 0u;
        m_stagedExpectedSegments = 0u;
        m_stagedWrittenSegments = 0u;
    }

    void SetBudget(const Budget& budget) noexcept { m_budget = budget; }
    [[nodiscard]] const Budget& GetBudget() const noexcept { return m_budget; }

    void SetDeviceGeneration(uint32_t gen) noexcept { m_expectedDeviceGen = gen; }
    [[nodiscard]] uint32_t DeviceGeneration() const noexcept { return m_expectedDeviceGen; }

    [[nodiscard]] Result<uint64_t> BeginAtomicReservation(const GeometryReservationRequest& request,
                                                          GeometryRejectInfo* outReject = nullptr) noexcept override {
        if (!m_initialized) {
            return Result<uint64_t>::Failure(Error{ErrorCode::InvalidState, StringView("Geometry.Sink"),
                                                   StringView("sink not initialized"), 1u});
        }
        if (m_activeToken != 0u) {
            return Result<uint64_t>::Failure(Error{ErrorCode::InvalidState, StringView("Geometry.Sink"),
                                                   StringView("nested reservation not allowed"), 2u});
        }
        if (m_expectedDeviceGen != 0u && request.deviceGeneration != 0u &&
            request.deviceGeneration != m_expectedDeviceGen) {
            if (outReject != nullptr) {
                *outReject = GeometryRejectInfo{};
                outReject->kind = GeometryRejectKind::StaleGeneration;
                outReject->detail = StringView("device generation mismatch");
            }
            return Result<uint64_t>::Failure(Error{ErrorCode::VersionMismatch, StringView("Geometry.Sink"),
                                                   StringView("device generation mismatch"), 3u});
        }

        uint64_t nextSegments = 0u;
        uint64_t nextVerts = 0u;
        uint64_t nextIdx16 = 0u;
        uint64_t nextIdx32 = 0u;
        uint64_t nextPayloadBytes = 0u;
        if (!CheckAddU64(static_cast<uint64_t>(m_segments.Size()), request.segmentCount, nextSegments) ||
            !CheckAddU64(static_cast<uint64_t>(m_vertices.Size()), request.totalVertices, nextVerts) ||
            !CheckAddU64(static_cast<uint64_t>(m_indices16.Size()), request.totalIndices16, nextIdx16) ||
            !CheckAddU64(static_cast<uint64_t>(m_indices32.Size()), request.totalIndices32, nextIdx32) ||
            !CheckAddU64(m_committedPayloadBytes, request.totalPayloadBytes, nextPayloadBytes)) {
            if (outReject != nullptr) {
                *outReject = GeometryRejectInfo{};
                outReject->kind = GeometryRejectKind::IndexOverflow;
                outReject->detail = StringView("reservation count overflow");
            }
            return Result<uint64_t>::Failure(Error{ErrorCode::SizeOverflow, StringView("Geometry.Sink"),
                                                   StringView("reservation count overflow"), 4u});
        }

        auto rejectCapacity = [&](uint64_t reqCount, uint64_t availCount, uint64_t reqBytes, uint64_t availBytes,
                                  const char* msg, uint32_t pos) noexcept -> Result<uint64_t> {
            if (outReject != nullptr) {
                *outReject = GeometryRejectInfo{};
                outReject->kind = GeometryRejectKind::CapacityExceeded;
                outReject->requiredCount = reqCount;
                outReject->availableCount = availCount;
                outReject->requiredBytes = reqBytes;
                outReject->availableBytes = availBytes;
                outReject->detail = StringView(msg);
            }
            return Result<uint64_t>::Failure(Error{ErrorCode::OutOfCapacity, StringView("Geometry.Sink"),
                                                   StringView(msg), pos});
        };

        if (nextSegments > m_budget.maxSegments) {
            return rejectCapacity(request.segmentCount, m_budget.maxSegments - m_segments.Size(),
                                  request.totalPayloadBytes, m_budget.maxPayloadBytes - m_committedPayloadBytes,
                                  "segment budget exceeded", 5u);
        }
        if (nextVerts > m_budget.maxVertices) {
            return rejectCapacity(request.totalVertices, m_budget.maxVertices - m_vertices.Size(),
                                  request.totalPayloadBytes, m_budget.maxPayloadBytes - m_committedPayloadBytes,
                                  "vertex budget exceeded", 6u);
        }
        if (nextIdx16 > m_budget.maxIndices16) {
            return rejectCapacity(request.totalIndices16, m_budget.maxIndices16 - m_indices16.Size(),
                                  request.totalPayloadBytes, m_budget.maxPayloadBytes - m_committedPayloadBytes,
                                  "uint16 index budget exceeded", 7u);
        }
        if (nextIdx32 > m_budget.maxIndices32) {
            return rejectCapacity(request.totalIndices32, m_budget.maxIndices32 - m_indices32.Size(),
                                  request.totalPayloadBytes, m_budget.maxPayloadBytes - m_committedPayloadBytes,
                                  "uint32 index budget exceeded", 8u);
        }
        if (nextPayloadBytes > m_budget.maxPayloadBytes) {
            return rejectCapacity(request.totalVertices, m_budget.maxVertices - m_vertices.Size(),
                                  request.totalPayloadBytes, m_budget.maxPayloadBytes - m_committedPayloadBytes,
                                  "payload byte budget exceeded", 9u);
        }

        // Guard against 64-bit to 32-bit size_t truncation on wasm32 before calling Reserve.
        if (nextSegments > SIZE_MAX || nextVerts > SIZE_MAX || nextIdx16 > SIZE_MAX || nextIdx32 > SIZE_MAX) {
            return rejectCapacity(request.totalVertices, m_budget.maxVertices - m_vertices.Size(),
                                  request.totalPayloadBytes, m_budget.maxPayloadBytes - m_committedPayloadBytes,
                                  "reservation exceeds platform size_t addressability", 10u);
        }

        // Pre-reserve all backing arrays BEFORE any write occurs so writes cannot fail mid-batch.
        if ((nextSegments > m_segments.Capacity() && !m_segments.Reserve(static_cast<size_t>(nextSegments))) ||
            (nextVerts > m_vertices.Capacity() && !m_vertices.Reserve(static_cast<size_t>(nextVerts))) ||
            (nextIdx16 > m_indices16.Capacity() && !m_indices16.Reserve(static_cast<size_t>(nextIdx16))) ||
            (nextIdx32 > m_indices32.Capacity() && !m_indices32.Reserve(static_cast<size_t>(nextIdx32)))) {
            if (outReject != nullptr) {
                *outReject = GeometryRejectInfo{};
                outReject->kind = GeometryRejectKind::CapacityExceeded;
                outReject->requiredBytes = request.totalPayloadBytes;
                outReject->detail = StringView("backing memory reservation failed");
            }
            return Result<uint64_t>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Sink"),
                                                   StringView("backing memory reservation failed"), 10u});
        }

        m_stagedSegmentsStart = m_segments.Size();
        m_stagedVertsStart = m_vertices.Size();
        m_stagedIdx16Start = m_indices16.Size();
        m_stagedIdx32Start = m_indices32.Size();
        m_stagedPayloadBytes = request.totalPayloadBytes;
        m_stagedExpectedSegments = request.segmentCount;
        m_stagedExpectedVerts = request.totalVertices;
        m_stagedExpectedIdx16 = request.totalIndices16;
        m_stagedExpectedIdx32 = request.totalIndices32;
        m_stagedWrittenSegments = 0u;
        m_activeToken = m_nextToken++;
        return Result<uint64_t>::Success(m_activeToken);
    }

    [[nodiscard]] Result<void> WriteReservedSegment(uint64_t reservationToken,
                                                    const GeometrySegmentView& segment) noexcept override {
        if (m_activeToken == 0u || reservationToken != m_activeToken) {
            return Result<void>::Failure(Error{ErrorCode::InvalidHandle, StringView("Geometry.Sink"),
                                               StringView("invalid reservation token"), 11u});
        }
        const bool isU16 = (segment.indexFormat == rhi::IndexFormat::Uint16);
        const size_t idxCount = isU16 ? segment.indices16.Size() : segment.indices32.Size();
        if (m_stagedWrittenSegments >= m_stagedExpectedSegments) {
            return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("Geometry.Sink"),
                                               StringView("segment write exceeds reserved segment count"), 12u});
        }
        if ((m_vertices.Size() - m_stagedVertsStart) + segment.vertices.Size() > m_stagedExpectedVerts ||
            (isU16 && (m_indices16.Size() - m_stagedIdx16Start) + idxCount > m_stagedExpectedIdx16) ||
            (!isU16 && (m_indices32.Size() - m_stagedIdx32Start) + idxCount > m_stagedExpectedIdx32)) {
            return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("Geometry.Sink"),
                                               StringView("segment write exceeds reserved vertex/index count"), 13u});
        }

        RecordedGeometrySegment rec{};
        rec.firstVertex = static_cast<uint32_t>(m_vertices.Size());
        rec.vertexCount = static_cast<uint32_t>(segment.vertices.Size());
        rec.firstIndex = static_cast<uint32_t>(isU16 ? m_indices16.Size() : m_indices32.Size());
        rec.indexCount = static_cast<uint32_t>(idxCount);
        rec.indexFormat = segment.indexFormat;
        rec.bounds = segment.bounds;
        rec.meta = segment.meta;
        rec.segmentOrdinal = segment.segmentOrdinal;

        for (size_t i = 0u; i < segment.vertices.Size(); ++i) {
            if (!m_vertices.TryPushBack(segment.vertices[i])) {
                return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("Geometry.Sink"),
                                                   StringView("unexpected vertex push failure"), 14u});
            }
        }
        if (isU16) {
            for (size_t i = 0u; i < idxCount; ++i) {
                if (!m_indices16.TryPushBack(segment.indices16[i])) {
                    return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("Geometry.Sink"),
                                                       StringView("unexpected index16 push failure"), 15u});
                }
            }
        } else {
            for (size_t i = 0u; i < idxCount; ++i) {
                if (!m_indices32.TryPushBack(segment.indices32[i])) {
                    return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("Geometry.Sink"),
                                                       StringView("unexpected index32 push failure"), 16u});
                }
            }
        }
        if (!m_segments.TryPushBack(rec)) {
            return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("Geometry.Sink"),
                                               StringView("unexpected segment push failure"), 17u});
        }
        ++m_stagedWrittenSegments;
        return Result<void>::Success();
    }

    [[nodiscard]] Result<void> CommitReservation(uint64_t reservationToken) noexcept override {
        if (m_activeToken == 0u || reservationToken != m_activeToken) {
            return Result<void>::Failure(Error{ErrorCode::InvalidHandle, StringView("Geometry.Sink"),
                                               StringView("invalid commit token"), 18u});
        }
        m_committedPayloadBytes += m_stagedPayloadBytes;
        m_activeToken = 0u;
        return Result<void>::Success();
    }

    void CancelReservation(uint64_t reservationToken) noexcept override {
        if (m_activeToken == 0u || reservationToken != m_activeToken) {
            return;
        }
        while (m_segments.Size() > m_stagedSegmentsStart) {
            m_segments.PopBack();
        }
        while (m_vertices.Size() > m_stagedVertsStart) {
            m_vertices.PopBack();
        }
        while (m_indices16.Size() > m_stagedIdx16Start) {
            m_indices16.PopBack();
        }
        while (m_indices32.Size() > m_stagedIdx32Start) {
            m_indices32.PopBack();
        }
        m_activeToken = 0u;
    }

    [[nodiscard]] Span<const RecordedGeometrySegment> Segments() const noexcept { return m_segments.AsSpan(); }
    [[nodiscard]] Span<const Vertex2D> Vertices() const noexcept { return m_vertices.AsSpan(); }
    [[nodiscard]] Span<const uint16_t> Indices16() const noexcept { return m_indices16.AsSpan(); }
    [[nodiscard]] Span<const uint32_t> Indices32() const noexcept { return m_indices32.AsSpan(); }
    [[nodiscard]] uint64_t CommittedPayloadBytes() const noexcept { return m_committedPayloadBytes; }
    [[nodiscard]] bool HasActiveReservation() const noexcept { return m_activeToken != 0u; }

private:
    AllocatorContext m_allocator{};
    Budget m_budget{};
    Array<RecordedGeometrySegment> m_segments;
    Array<Vertex2D> m_vertices;
    Array<uint16_t> m_indices16;
    Array<uint32_t> m_indices32;
    uint64_t m_committedPayloadBytes = 0u;
    uint64_t m_activeToken = 0u;
    uint64_t m_nextToken = 1u;
    uint32_t m_expectedDeviceGen = 0u;
    size_t m_stagedSegmentsStart = 0u;
    size_t m_stagedVertsStart = 0u;
    size_t m_stagedIdx16Start = 0u;
    size_t m_stagedIdx32Start = 0u;
    uint64_t m_stagedPayloadBytes = 0u;
    uint32_t m_stagedExpectedSegments = 0u;
    uint32_t m_stagedWrittenSegments = 0u;
    uint64_t m_stagedExpectedVerts = 0u;
    uint64_t m_stagedExpectedIdx16 = 0u;
    uint64_t m_stagedExpectedIdx32 = 0u;
    bool m_initialized = false;
};

// Geometry cache key & invalidation guard (geometry.md §6.2).
enum class AAMode2D : uint8_t {
    None = 0,
    Fringe1Px = 1,
    MsaaFallback = 2,
};

struct GeometryCacheKey {
    uint64_t sourceVersion = 0u;
    uint32_t segmentOrder = 0u;
    uint64_t styleVersion = 0u;
    uint32_t layoutId = kBaseVertexLayoutId;
    uint64_t transformHash = 0u;
    uint32_t targetWidthPx = 0u;
    uint32_t targetHeightPx = 0u;
    uint32_t dprMilli = 1000u;      // DPR * 1000 for exact deterministic hashing
    uint32_t toleranceMicroPx = 250000u; // tolerance in micro-pixels (0.25 px = 250,000)
    AAMode2D aaMode = AAMode2D::None;
    uint32_t deviceGeneration = 0u;
    uint32_t instanceGeneration = 0u;

    [[nodiscard]] bool operator==(const GeometryCacheKey&) const noexcept = default;
};

[[nodiscard]] inline uint64_t HashTransform2D(const Transform2D& t) noexcept {
    const float vals[6] = {t.m00, t.m01, t.m02, t.m10, t.m11, t.m12};
    return Hash64(vals, sizeof(vals), UINT64_C(0x54524E53));
}

[[nodiscard]] inline uint64_t HashGeometryCacheKey(const GeometryCacheKey& key) noexcept {
    const uint64_t words[9] = {
        key.sourceVersion,
        key.styleVersion,
        key.transformHash,
        (static_cast<uint64_t>(key.segmentOrder) << 32u) | static_cast<uint64_t>(key.layoutId),
        (static_cast<uint64_t>(key.targetWidthPx) << 32u) | static_cast<uint64_t>(key.targetHeightPx),
        (static_cast<uint64_t>(key.dprMilli) << 32u) | static_cast<uint64_t>(key.toleranceMicroPx),
        static_cast<uint64_t>(key.aaMode),
        key.deviceGeneration,
        key.instanceGeneration,
    };
    return Hash64(words, sizeof(words), UINT64_C(0x47454F4D));
}

} // namespace nova::render::geometry
