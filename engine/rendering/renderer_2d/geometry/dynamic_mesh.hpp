#pragma once

#include <cstddef>
#include <cstdint>

#include "geometry_types.hpp"

namespace nova::render::geometry {

// Ordered submesh slice referencing mesh vertices from zero-based index (geometry.md §2.1).
struct SubMeshRange {
    uint32_t firstIndex = 0u;
    uint32_t indexCount = 0u;
    uint32_t materialSlot = 0u;
    uint32_t localOrder = 0u;
};

// Partial vertex-range replacement entry applied in order on a candidate update (geometry.md §2.2).
struct VertexRangePatch {
    uint32_t firstVertex = 0u;
    Span<const Vertex2D> replacement{};
};

// Candidate update payload with source version check and optional topology/submesh replacement.
struct DynamicMeshUpdate {
    uint64_t expectedSourceVersion = 0u;
    Span<const VertexRangePatch> vertexPatches{};
    bool replaceTopology = false;
    rhi::IndexFormat indexFormat = rhi::IndexFormat::Uint16;
    Span<const uint16_t> newIndices16{};
    Span<const uint32_t> newIndices32{};
    Span<const SubMeshRange> newSubMeshes{};
};

// External GPU buffer mesh reference validation (geometry.md §1, §2.2).
// Never assumes an empty CPU array implies a valid GPU reference.
struct ExternalGpuMeshRef {
    rhi::BufferHandle vertexBuffer{};
    rhi::BufferHandle indexBuffer{};
    uint32_t producerId = 0u;
    uint32_t deviceGeneration = 0u;
    uint32_t vertexStrideBytes = kVertexStrideBytes;
    uint64_t vertexOffsetBytes = 0u;
    uint64_t vertexBufferSizeBytes = 0u;
    uint32_t vertexCount = 0u;
    rhi::IndexFormat indexFormat = rhi::IndexFormat::Uint16;
    uint64_t indexOffsetBytes = 0u;
    uint64_t indexBufferSizeBytes = 0u;
    uint32_t indexCount = 0u;
    bool barrierReady = false;
};

[[nodiscard]] Result<void> ValidateExternalGpuMeshRef(const ExternalGpuMeshRef& ref, uint32_t activeDeviceGeneration,
                                                      GeometryRejectInfo* outReject = nullptr) noexcept;

// 9-slice panel border margins (left, top, right, bottom).
struct NineSliceMargins {
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;
};

// Descriptor for building an exact 9-slice panel mesh (16 vertices, 54 indices).
struct NineSliceDesc {
    Rect2 targetRect{};
    Rect2 uvRect = Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f));
    NineSliceMargins margins{};   // Target-space border margins (left, top, right, bottom).
    NineSliceMargins uvMargins{}; // Explicit UV-space margins; if all 0, derived from margins & sourceSize (or targetRect).
    Vec2 sourceSize{};            // Optional source texture/sprite size used when uvMargins are all 0.
    uint32_t colorRGBA = 0xFFFFFFFFu;
    uint32_t materialSlot = 0u;
    uint32_t localOrder = 0u;
};

inline constexpr uint32_t kNineSliceVertexCount = 16u;
inline constexpr uint32_t kNineSliceIndexCount = 54u;

// Splits targetRect + uvRect by (left, top, right, bottom) margins into exact 9 non-overlapping quads
// (4x4 vertex grid = 16 vertices, 18 triangles = 54 indices with positive signed-area winding).
// Safely clamps margins proportionally when target size is smaller than margin sums; rejects NaN/Inf/negative inputs.
[[nodiscard]] Result<void> BuildNineSliceMesh(const NineSliceDesc& desc, FixedArray<Vertex2D, 16>& outVertices,
                                              FixedArray<uint16_t, 54>& outIndices,
                                              GeometryRejectInfo* outReject = nullptr) noexcept;

// Static / dynamic 2D mesh holder with atomic validation, partial vertex replacement,
// AABB recomputation, negative-determinant winding fixup, and counted batch extraction (geometry.md §2).
class DynamicMesh2D {
public:
    DynamicMesh2D() noexcept = default;
    ~DynamicMesh2D() = default;
    DynamicMesh2D(const DynamicMesh2D&) = delete;
    DynamicMesh2D& operator=(const DynamicMesh2D&) = delete;
    DynamicMesh2D(DynamicMesh2D&&) noexcept = default;
    DynamicMesh2D& operator=(DynamicMesh2D&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, uint32_t layoutId = kBaseVertexLayoutId) noexcept;

    // Explicit clear (empty arrays passed to Set/Update are rejected rather than interpreted as clear).
    void Clear() noexcept;

    // Atomically replaces full mesh data. On failure, previous version and data remain untouched.
    [[nodiscard]] Result<void> SetMeshData(Span<const Vertex2D> vertices, rhi::IndexFormat indexFormat,
                                           Span<const uint16_t> indices16, Span<const uint32_t> indices32,
                                           Span<const SubMeshRange> subMeshes, uint32_t availableMaterialSlots,
                                           GeometryRejectInfo* outReject = nullptr) noexcept;

    // Atomically populates this DynamicMesh2D with an exact 9-slice panel mesh (16 vertices, 54 uint16 indices).
    [[nodiscard]] Result<void> BuildNineSliceMesh(const NineSliceDesc& desc, uint32_t availableMaterialSlots = 1u,
                                                  GeometryRejectInfo* outReject = nullptr) noexcept;

    // Atomically applies version-checked partial vertex range patches (and optional topology update).
    // Later patches overwrite earlier ones; failure leaves prior version and buffers intact.
    [[nodiscard]] Result<void> ApplyPartialUpdate(const DynamicMeshUpdate& update, uint32_t availableMaterialSlots,
                                                  GeometryRejectInfo* outReject = nullptr) noexcept;

    // Extracts all submeshes in localOrder with atomic multi-segment capacity check & batch splitting.
    // Applies worldTransform, ancestorOpacity, negative-determinant triangle winding correction, and AABB.
    [[nodiscard]] Result<uint32_t> ExtractToSink(IGeometryReservationSink& sink, const Transform2D& worldTransform,
                                                 float ancestorOpacity, const GeometrySubmitMeta& baseMeta,
                                                 const GeometryBatchLimits& limits = GeometryBatchLimits{},
                                                 GeometryRejectInfo* outReject = nullptr) const noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] bool IsEmpty() const noexcept { return m_vertices.IsEmpty() || m_subMeshes.IsEmpty(); }
    [[nodiscard]] uint32_t LayoutId() const noexcept { return m_layoutId; }
    [[nodiscard]] uint64_t ContentVersion() const noexcept { return m_contentVersion; }
    [[nodiscard]] rhi::IndexFormat IndexFormat() const noexcept { return m_indexFormat; }
    [[nodiscard]] Rect2 LocalBounds() const noexcept { return m_localAabb; }
    [[nodiscard]] uint32_t MaxReferencedVertex() const noexcept { return m_maxReferencedVertex; }
    [[nodiscard]] uint64_t LastRewriteBytes() const noexcept { return m_lastRewriteBytes; }
    [[nodiscard]] uint64_t SourceMeshBytes() const noexcept;

    [[nodiscard]] Span<const Vertex2D> Vertices() const noexcept { return m_vertices.AsSpan(); }
    [[nodiscard]] Span<const uint16_t> Indices16() const noexcept { return m_indices16.AsSpan(); }
    [[nodiscard]] Span<const uint32_t> Indices32() const noexcept { return m_indices32.AsSpan(); }
    [[nodiscard]] Span<const SubMeshRange> SubMeshes() const noexcept { return m_subMeshes.AsSpan(); }

private:
    AllocatorContext m_allocator{};
    uint32_t m_layoutId = kBaseVertexLayoutId;
    uint64_t m_contentVersion = 0u;
    rhi::IndexFormat m_indexFormat = rhi::IndexFormat::Uint16;
    Array<Vertex2D> m_vertices;
    Array<uint16_t> m_indices16;
    Array<uint32_t> m_indices32;
    Array<SubMeshRange> m_subMeshes;
    Rect2 m_localAabb{};
    uint32_t m_maxReferencedVertex = 0u;
    uint64_t m_lastRewriteBytes = 0u;
    bool m_initialized = false;
};

} // namespace nova::render::geometry
