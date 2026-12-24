#include "dynamic_mesh.hpp"

#include <cfloat>

namespace nova::render::geometry {

namespace {

[[nodiscard]] Result<void> SetReject(GeometryRejectInfo* outReject, GeometryRejectKind kind, ErrorCode code,
                                     const char* msg, uint32_t pos, uint32_t pointIdx = 0u,
                                     uint64_t req = 0u, uint64_t avail = 0u) noexcept {
    if (outReject != nullptr) {
        *outReject = GeometryRejectInfo{};
        outReject->kind = kind;
        outReject->pointIndex = pointIdx;
        outReject->requiredCount = req;
        outReject->availableCount = avail;
        outReject->detail = StringView(msg);
    }
    return Result<void>::Failure(Error{code, StringView("Geometry.Mesh"), StringView(msg), pos});
}

[[nodiscard]] Rect2 ComputeVerticesAabb(Span<const Vertex2D> verts) noexcept {
    if (verts.IsEmpty()) {
        return Rect2{};
    }
    float minX = verts[0].x;
    float minY = verts[0].y;
    float maxX = verts[0].x;
    float maxY = verts[0].y;
    for (size_t i = 1u; i < verts.Size(); ++i) {
        const Vertex2D& v = verts[i];
        if (v.x < minX) minX = v.x;
        if (v.y < minY) minY = v.y;
        if (v.x > maxX) maxX = v.x;
        if (v.y > maxY) maxY = v.y;
    }
    return Rect2::FromMinMax(Vec2(minX, minY), Vec2(maxX, maxY));
}

[[nodiscard]] Result<uint32_t> ValidateTopology(uint32_t vertexCount, rhi::IndexFormat indexFormat,
                                                Span<const uint16_t> indices16, Span<const uint32_t> indices32,
                                                Span<const SubMeshRange> subMeshes, uint32_t availableMaterialSlots,
                                                GeometryRejectInfo* outReject) noexcept {
    const size_t totalIndices = (indexFormat == rhi::IndexFormat::Uint16) ? indices16.Size() : indices32.Size();
    if (totalIndices == 0u || (totalIndices % 3u) != 0u) {
        const Result<void> err = SetReject(outReject, GeometryRejectKind::DegenerateTopology,
                                           ErrorCode::InvalidArgument, "index count must be positive multiple of 3",
                                           10u);
        return Result<uint32_t>::Failure(err.GetError());
    }
    if (subMeshes.IsEmpty()) {
        const Result<void> err = SetReject(outReject, GeometryRejectKind::EmptyGeometry, ErrorCode::InvalidArgument,
                                           "mesh must contain at least one submesh", 11u);
        return Result<uint32_t>::Failure(err.GetError());
    }

    uint64_t totalBytes = 0u;
    if (!ComputeMeshPayloadBytes(vertexCount, totalIndices, indexFormat, totalBytes)) {
        const Result<void> err = SetReject(outReject, GeometryRejectKind::IndexOverflow, ErrorCode::SizeOverflow,
                                           "mesh payload byte calculation overflow", 12u);
        return Result<uint32_t>::Failure(err.GetError());
    }

    uint32_t maxRef = 0u;
    for (size_t s = 0u; s < subMeshes.Size(); ++s) {
        const SubMeshRange& sm = subMeshes[s];
        if (sm.indexCount == 0u || (sm.indexCount % 3u) != 0u) {
            const Result<void> err = SetReject(outReject, GeometryRejectKind::DegenerateTopology,
                                               ErrorCode::InvalidArgument,
                                               "submesh indexCount must be positive multiple of 3", 13u,
                                               static_cast<uint32_t>(s));
            return Result<uint32_t>::Failure(err.GetError());
        }
        uint64_t endIndex = 0u;
        if (!CheckAddU64(sm.firstIndex, sm.indexCount, endIndex) || endIndex > totalIndices) {
            const Result<void> err = SetReject(outReject, GeometryRejectKind::IndexOverflow, ErrorCode::InvalidArgument,
                                               "submesh index range exceeds index buffer", 14u,
                                               static_cast<uint32_t>(s), endIndex, totalIndices);
            return Result<uint32_t>::Failure(err.GetError());
        }
        if (availableMaterialSlots > 0u && sm.materialSlot >= availableMaterialSlots) {
            const Result<void> err = SetReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                                               "submesh materialSlot out of range", 15u, static_cast<uint32_t>(s),
                                               sm.materialSlot, availableMaterialSlots);
            return Result<uint32_t>::Failure(err.GetError());
        }
        for (uint32_t k = 0u; k < sm.indexCount; ++k) {
            const uint32_t idx = (indexFormat == rhi::IndexFormat::Uint16)
                                     ? static_cast<uint32_t>(indices16[sm.firstIndex + k])
                                     : indices32[sm.firstIndex + k];
            if (idx >= vertexCount) {
                const Result<void> err = SetReject(outReject, GeometryRejectKind::IndexOverflow,
                                                   ErrorCode::InvalidArgument, "mesh vertex index out of bounds", 16u,
                                                   sm.firstIndex + k, idx, vertexCount);
                return Result<uint32_t>::Failure(err.GetError());
            }
            if (idx > maxRef) {
                maxRef = idx;
            }
        }
    }
    return Result<uint32_t>::Success(maxRef);
}

// Helper to split a single submesh's triangles into batches obeying maxVerticesPerBatch & maxIndicesPerBatch,
// remapping vertices per batch cleanly so 16-bit addressing stays exact.
struct PlannedSubMeshBatch {
    uint32_t subMeshIndex = 0u;
    uint32_t firstTri = 0u;
    uint32_t triCount = 0u;
    uint32_t remappedVertexCount = 0u;
    rhi::IndexFormat format = rhi::IndexFormat::Uint16;
};

} // namespace

Result<void> ValidateExternalGpuMeshRef(const ExternalGpuMeshRef& ref, uint32_t activeDeviceGeneration,
                                        GeometryRejectInfo* outReject) noexcept {
    if (!ref.vertexBuffer.IsValid() || !ref.indexBuffer.IsValid()) {
        return SetReject(outReject, GeometryRejectKind::ExternalBufferInvalid, ErrorCode::InvalidHandle,
                         "external GPU vertex or index buffer handle invalid", 1u);
    }
    if (ref.producerId == 0u) {
        return SetReject(outReject, GeometryRejectKind::ExternalBufferInvalid, ErrorCode::InvalidArgument,
                         "external GPU mesh missing producer identity", 2u);
    }
    if (activeDeviceGeneration != 0u && ref.deviceGeneration != activeDeviceGeneration) {
        return SetReject(outReject, GeometryRejectKind::StaleGeneration, ErrorCode::VersionMismatch,
                         "external GPU mesh device generation mismatch", 3u);
    }
    if (!ref.barrierReady) {
        return SetReject(outReject, GeometryRejectKind::ExternalBufferInvalid, ErrorCode::InvalidState,
                         "external GPU mesh missing read/write barrier", 4u);
    }
    if (ref.vertexStrideBytes < kVertexStrideBytes) {
        return SetReject(outReject, GeometryRejectKind::ExternalBufferInvalid, ErrorCode::InvalidArgument,
                         "external GPU mesh vertex stride smaller than 20B Vertex2D", 5u);
    }
    if (ref.vertexCount == 0u || ref.indexCount == 0u || (ref.indexCount % 3u) != 0u) {
        return SetReject(outReject, GeometryRejectKind::DegenerateTopology, ErrorCode::InvalidArgument,
                         "external GPU mesh vertex/index count invalid", 6u);
    }
    uint64_t vertexBytes = 0u;
    uint64_t vertexEnd = 0u;
    if (!CheckMulU64(ref.vertexCount, ref.vertexStrideBytes, vertexBytes) ||
        !CheckAddU64(ref.vertexOffsetBytes, vertexBytes, vertexEnd) || vertexEnd > ref.vertexBufferSizeBytes) {
        return SetReject(outReject, GeometryRejectKind::ExternalBufferInvalid, ErrorCode::OutOfCapacity,
                         "external GPU vertex range exceeds buffer size", 7u, 0u, vertexEnd,
                         ref.vertexBufferSizeBytes);
    }
    const uint64_t idxElemBytes = (ref.indexFormat == rhi::IndexFormat::Uint32) ? 4u : 2u;
    uint64_t indexBytes = 0u;
    uint64_t indexEnd = 0u;
    if (!CheckMulU64(ref.indexCount, idxElemBytes, indexBytes) ||
        !CheckAddU64(ref.indexOffsetBytes, indexBytes, indexEnd) || indexEnd > ref.indexBufferSizeBytes) {
        return SetReject(outReject, GeometryRejectKind::ExternalBufferInvalid, ErrorCode::OutOfCapacity,
                         "external GPU index range exceeds buffer size", 8u, 0u, indexEnd, ref.indexBufferSizeBytes);
    }
    if (ref.indexFormat == rhi::IndexFormat::Uint16 && ref.vertexCount > 65536u) {
        return SetReject(outReject, GeometryRejectKind::IndexOverflow, ErrorCode::InvalidArgument,
                         "external GPU uint16 mesh exceeds 16-bit vertex range", 9u, 0u, ref.vertexCount, 65536u);
    }
    return Result<void>::Success();
}

Result<void> BuildNineSliceMesh(const NineSliceDesc& desc, FixedArray<Vertex2D, 16>& outVertices,
                                FixedArray<uint16_t, 54>& outIndices, GeometryRejectInfo* outReject) noexcept {
    if (!desc.targetRect.IsFinite() || !desc.uvRect.IsFinite() || !desc.sourceSize.IsFinite() ||
        !IsFiniteFloat(desc.margins.left) || !IsFiniteFloat(desc.margins.top) ||
        !IsFiniteFloat(desc.margins.right) || !IsFiniteFloat(desc.margins.bottom) ||
        !IsFiniteFloat(desc.uvMargins.left) || !IsFiniteFloat(desc.uvMargins.top) ||
        !IsFiniteFloat(desc.uvMargins.right) || !IsFiniteFloat(desc.uvMargins.bottom)) {
        return SetReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                         "BuildNineSliceMesh requires finite rect, UV, and margin values", 50u);
    }
    if (!(desc.targetRect.size.x > 0.0f) || !(desc.targetRect.size.y > 0.0f) || desc.uvRect.size.x < 0.0f ||
        desc.uvRect.size.y < 0.0f || desc.sourceSize.x < 0.0f || desc.sourceSize.y < 0.0f ||
        desc.margins.left < 0.0f || desc.margins.top < 0.0f || desc.margins.right < 0.0f ||
        desc.margins.bottom < 0.0f || desc.uvMargins.left < 0.0f || desc.uvMargins.top < 0.0f ||
        desc.uvMargins.right < 0.0f || desc.uvMargins.bottom < 0.0f) {
        return SetReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidArgument,
                         "BuildNineSliceMesh requires positive target dimensions and non-negative margins", 51u);
    }

    const double x0 = static_cast<double>(desc.targetRect.position.x);
    const double y0 = static_cast<double>(desc.targetRect.position.y);
    const double w = static_cast<double>(desc.targetRect.size.x);
    const double h = static_cast<double>(desc.targetRect.size.y);

    double mL = static_cast<double>(desc.margins.left);
    double mR = static_cast<double>(desc.margins.right);
    double mT = static_cast<double>(desc.margins.top);
    double mB = static_cast<double>(desc.margins.bottom);

    // Proportionally clamp margins when target size is smaller than margin sums so quads never overlap.
    if (mL + mR > w && (mL + mR) > 0.0) {
        const double sx = w / (mL + mR);
        mL *= sx;
        mR *= sx;
    }
    if (mT + mB > h && (mT + mB) > 0.0) {
        const double sy = h / (mT + mB);
        mT *= sy;
        mB *= sy;
    }

    double xs[4] = {x0, x0 + mL, x0 + w - mR, x0 + w};
    double ys[4] = {y0, y0 + mT, y0 + h - mB, y0 + h};
    if (xs[1] < xs[0]) xs[1] = xs[0];
    if (xs[2] < xs[1]) xs[2] = xs[1];
    if (xs[2] > xs[3]) xs[2] = xs[3];
    if (ys[1] < ys[0]) ys[1] = ys[0];
    if (ys[2] < ys[1]) ys[2] = ys[1];
    if (ys[2] > ys[3]) ys[2] = ys[3];

    const double u0 = static_cast<double>(desc.uvRect.position.x);
    const double v0 = static_cast<double>(desc.uvRect.position.y);
    const double uvW = static_cast<double>(desc.uvRect.size.x);
    const double uvH = static_cast<double>(desc.uvRect.size.y);

    double uL = static_cast<double>(desc.uvMargins.left);
    double uR = static_cast<double>(desc.uvMargins.right);
    double uT = static_cast<double>(desc.uvMargins.top);
    double uB = static_cast<double>(desc.uvMargins.bottom);
    const bool hasExplicitUvMargins = (uL > 0.0 || uR > 0.0 || uT > 0.0 || uB > 0.0);

    if (!hasExplicitUvMargins) {
        if (desc.sourceSize.x > 0.0f && desc.sourceSize.y > 0.0f) {
            uL = uvW * (static_cast<double>(desc.margins.left) / static_cast<double>(desc.sourceSize.x));
            uR = uvW * (static_cast<double>(desc.margins.right) / static_cast<double>(desc.sourceSize.x));
            uT = uvH * (static_cast<double>(desc.margins.top) / static_cast<double>(desc.sourceSize.y));
            uB = uvH * (static_cast<double>(desc.margins.bottom) / static_cast<double>(desc.sourceSize.y));
        } else {
            uL = uvW * (mL / w);
            uR = uvW * (mR / w);
            uT = uvH * (mT / h);
            uB = uvH * (mB / h);
        }
    }

    if (uL + uR > uvW && (uL + uR) > 0.0) {
        const double su = uvW / (uL + uR);
        uL *= su;
        uR *= su;
    }
    if (uT + uB > uvH && (uT + uB) > 0.0) {
        const double sv = uvH / (uT + uB);
        uT *= sv;
        uB *= sv;
    }

    double us[4] = {u0, u0 + uL, u0 + uvW - uR, u0 + uvW};
    double vs[4] = {v0, v0 + uT, v0 + uvH - uB, v0 + uvH};
    if (us[1] < us[0]) us[1] = us[0];
    if (us[2] < us[1]) us[2] = us[1];
    if (us[2] > us[3]) us[2] = us[3];
    if (vs[1] < vs[0]) vs[1] = vs[0];
    if (vs[2] < vs[1]) vs[2] = vs[1];
    if (vs[2] > vs[3]) vs[2] = vs[3];

    for (uint32_t row = 0u; row < 4u; ++row) {
        for (uint32_t col = 0u; col < 4u; ++col) {
            Vertex2D v{};
            v.x = static_cast<float>(xs[col]);
            v.y = static_cast<float>(ys[row]);
            v.colorRGBA = desc.colorRGBA;
            v.u = static_cast<float>(us[col]);
            v.v = static_cast<float>(vs[row]);
            if (!IsFiniteVertex2D(v)) {
                return SetReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                 "BuildNineSliceMesh produced non-finite vertex", 52u, row * 4u + col);
            }
            outVertices[row * 4u + col] = v;
        }
    }

    uint32_t idxPos = 0u;
    for (uint32_t row = 0u; row < 3u; ++row) {
        for (uint32_t col = 0u; col < 3u; ++col) {
            const uint16_t tl = static_cast<uint16_t>(row * 4u + col);
            const uint16_t tr = static_cast<uint16_t>(tl + 1u);
            const uint16_t bl = static_cast<uint16_t>((row + 1u) * 4u + col);
            const uint16_t br = static_cast<uint16_t>(bl + 1u);
            outIndices[idxPos++] = tl;
            outIndices[idxPos++] = tr;
            outIndices[idxPos++] = br;
            outIndices[idxPos++] = tl;
            outIndices[idxPos++] = br;
            outIndices[idxPos++] = bl;
        }
    }
    return Result<void>::Success();
}

Result<void> DynamicMesh2D::Initialize(AllocatorContext allocator, uint32_t layoutId) noexcept {
    if (!allocator.IsValid() || layoutId == 0u) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Geometry.Mesh"),
                                           StringView("invalid allocator or layoutId"), 1u});
    }
    m_allocator = allocator;
    m_layoutId = layoutId;
    m_vertices = Array<Vertex2D>(allocator);
    m_indices16 = Array<uint16_t>(allocator);
    m_indices32 = Array<uint32_t>(allocator);
    m_subMeshes = Array<SubMeshRange>(allocator);
    m_contentVersion = 0u;
    m_localAabb = Rect2{};
    m_maxReferencedVertex = 0u;
    m_lastRewriteBytes = 0u;
    m_initialized = true;
    return Result<void>::Success();
}

void DynamicMesh2D::Clear() noexcept {
    m_vertices.Clear();
    m_indices16.Clear();
    m_indices32.Clear();
    m_subMeshes.Clear();
    m_localAabb = Rect2{};
    m_maxReferencedVertex = 0u;
    m_lastRewriteBytes = 0u;
    ++m_contentVersion;
}

uint64_t DynamicMesh2D::SourceMeshBytes() const noexcept {
    const size_t idxCount =
        (m_indexFormat == rhi::IndexFormat::Uint16) ? m_indices16.Size() : m_indices32.Size();
    uint64_t bytes = 0u;
    if (!ComputeMeshPayloadBytes(m_vertices.Size(), idxCount, m_indexFormat, bytes)) {
        return 0u;
    }
    return bytes;
}

Result<void> DynamicMesh2D::SetMeshData(Span<const Vertex2D> vertices, rhi::IndexFormat indexFormat,
                                        Span<const uint16_t> indices16, Span<const uint32_t> indices32,
                                        Span<const SubMeshRange> subMeshes, uint32_t availableMaterialSlots,
                                        GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                         "DynamicMesh2D not initialized", 1u);
    }
    if (vertices.IsEmpty()) {
        return SetReject(outReject, GeometryRejectKind::EmptyGeometry, ErrorCode::InvalidArgument,
                         "empty vertex array rejected; use Clear() explicitly", 2u);
    }
    if (vertices.Size() > UINT32_MAX) {
        return SetReject(outReject, GeometryRejectKind::IndexOverflow, ErrorCode::SizeOverflow,
                         "vertex count exceeds uint32", 3u);
    }
    for (size_t i = 0u; i < vertices.Size(); ++i) {
        if (!IsFiniteVertex2D(vertices[i])) {
            return SetReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                             "non-finite vertex position or UV", 4u, static_cast<uint32_t>(i));
        }
    }

    const Result<uint32_t> topo = ValidateTopology(static_cast<uint32_t>(vertices.Size()), indexFormat, indices16,
                                                   indices32, subMeshes, availableMaterialSlots, outReject);
    if (topo.IsErr()) {
        return Result<void>::Failure(topo.GetError());
    }

    // Build candidate buffers first so allocation failure leaves existing mesh untouched.
    Array<Vertex2D> candVerts(m_allocator);
    Array<uint16_t> candIdx16(m_allocator);
    Array<uint32_t> candIdx32(m_allocator);
    Array<SubMeshRange> candSubMeshes(m_allocator);

    if (!candVerts.Reserve(vertices.Size()) || !candSubMeshes.Reserve(subMeshes.Size()) ||
        (indexFormat == rhi::IndexFormat::Uint16 && !candIdx16.Reserve(indices16.Size())) ||
        (indexFormat == rhi::IndexFormat::Uint32 && !candIdx32.Reserve(indices32.Size()))) {
        return SetReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                         "mesh candidate allocation failed", 5u);
    }

    for (size_t i = 0u; i < vertices.Size(); ++i) {
        (void)candVerts.TryPushBack(vertices[i]);
    }
    if (indexFormat == rhi::IndexFormat::Uint16) {
        for (size_t i = 0u; i < indices16.Size(); ++i) {
            (void)candIdx16.TryPushBack(indices16[i]);
        }
    } else {
        for (size_t i = 0u; i < indices32.Size(); ++i) {
            (void)candIdx32.TryPushBack(indices32[i]);
        }
    }
    for (size_t i = 0u; i < subMeshes.Size(); ++i) {
        (void)candSubMeshes.TryPushBack(subMeshes[i]);
    }

    const Rect2 newAabb = ComputeVerticesAabb(candVerts.AsSpan());
    uint64_t rewriteBytes = 0u;
    (void)ComputeMeshPayloadBytes(candVerts.Size(),
                                  indexFormat == rhi::IndexFormat::Uint16 ? candIdx16.Size() : candIdx32.Size(),
                                  indexFormat, rewriteBytes);

    // Atomic commit.
    m_vertices = std::move(candVerts);
    m_indices16 = std::move(candIdx16);
    m_indices32 = std::move(candIdx32);
    m_subMeshes = std::move(candSubMeshes);
    m_indexFormat = indexFormat;
    m_localAabb = newAabb;
    m_maxReferencedVertex = topo.Value();
    m_lastRewriteBytes = rewriteBytes;
    ++m_contentVersion;
    return Result<void>::Success();
}

Result<void> DynamicMesh2D::BuildNineSliceMesh(const NineSliceDesc& desc, uint32_t availableMaterialSlots,
                                               GeometryRejectInfo* outReject) noexcept {
    FixedArray<Vertex2D, 16> verts{};
    FixedArray<uint16_t, 54> indices{};
    const Result<void> built = ::nova::render::geometry::BuildNineSliceMesh(desc, verts, indices, outReject);
    if (built.IsErr()) {
        return built;
    }
    const SubMeshRange subMesh{0u, kNineSliceIndexCount, desc.materialSlot, desc.localOrder};
    return SetMeshData(verts.AsSpan(), rhi::IndexFormat::Uint16, indices.AsSpan(), Span<const uint32_t>{},
                       Span<const SubMeshRange>(&subMesh, 1u), availableMaterialSlots, outReject);
}

Result<void> DynamicMesh2D::ApplyPartialUpdate(const DynamicMeshUpdate& update, uint32_t availableMaterialSlots,
                                               GeometryRejectInfo* outReject) noexcept {
    if (!m_initialized) {
        return SetReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                         "DynamicMesh2D not initialized", 20u);
    }
    if (update.expectedSourceVersion != m_contentVersion) {
        return SetReject(outReject, GeometryRejectKind::VersionMismatch, ErrorCode::VersionMismatch,
                         "dynamic mesh update source version mismatch", 21u, 0u, update.expectedSourceVersion,
                         m_contentVersion);
    }
    if (m_vertices.IsEmpty()) {
        return SetReject(outReject, GeometryRejectKind::EmptyGeometry, ErrorCode::InvalidState,
                         "cannot partially update an empty mesh", 22u);
    }
    if (update.vertexPatches.IsEmpty() && !update.replaceTopology) {
        return SetReject(outReject, GeometryRejectKind::EmptyGeometry, ErrorCode::InvalidArgument,
                         "empty partial update rejected", 23u);
    }

    // Stage copy of vertices so overlapping/sequential patches can be validated atomically.
    Array<Vertex2D> stagedVerts(m_allocator);
    if (!stagedVerts.Reserve(m_vertices.Size())) {
        return SetReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                         "staged vertex buffer allocation failed", 24u);
    }
    for (size_t i = 0u; i < m_vertices.Size(); ++i) {
        (void)stagedVerts.TryPushBack(m_vertices[i]);
    }

    uint64_t rewriteBytes = 0u;
    for (size_t p = 0u; p < update.vertexPatches.Size(); ++p) {
        const VertexRangePatch& patch = update.vertexPatches[p];
        if (patch.replacement.IsEmpty()) {
            return SetReject(outReject, GeometryRejectKind::EmptyGeometry, ErrorCode::InvalidArgument,
                             "empty vertex patch rejected", 25u, static_cast<uint32_t>(p));
        }
        uint64_t endVert = 0u;
        if (!CheckAddU64(patch.firstVertex, patch.replacement.Size(), endVert) || endVert > stagedVerts.Size()) {
            return SetReject(outReject, GeometryRejectKind::IndexOverflow, ErrorCode::InvalidArgument,
                             "vertex patch range exceeds mesh vertex count", 26u, static_cast<uint32_t>(p), endVert,
                             stagedVerts.Size());
        }
        for (size_t i = 0u; i < patch.replacement.Size(); ++i) {
            if (!IsFiniteVertex2D(patch.replacement[i])) {
                return SetReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                 "non-finite vertex in partial patch", 27u,
                                 patch.firstVertex + static_cast<uint32_t>(i));
            }
            stagedVerts[patch.firstVertex + i] = patch.replacement[i];
        }
        uint64_t patchBytes = 0u;
        if (CheckMulU64(patch.replacement.Size(), kVertexStrideBytes, patchBytes)) {
            (void)CheckAddU64(rewriteBytes, patchBytes, rewriteBytes);
        }
    }

    Array<uint16_t> stagedIdx16(m_allocator);
    Array<uint32_t> stagedIdx32(m_allocator);
    Array<SubMeshRange> stagedSubMeshes(m_allocator);
    rhi::IndexFormat finalFormat = m_indexFormat;
    uint32_t newMaxRef = m_maxReferencedVertex;

    if (update.replaceTopology) {
        const Result<uint32_t> topo =
            ValidateTopology(static_cast<uint32_t>(stagedVerts.Size()), update.indexFormat, update.newIndices16,
                             update.newIndices32, update.newSubMeshes, availableMaterialSlots, outReject);
        if (topo.IsErr()) {
            return Result<void>::Failure(topo.GetError());
        }
        newMaxRef = topo.Value();
        finalFormat = update.indexFormat;

        if (!stagedSubMeshes.Reserve(update.newSubMeshes.Size()) ||
            (finalFormat == rhi::IndexFormat::Uint16 && !stagedIdx16.Reserve(update.newIndices16.Size())) ||
            (finalFormat == rhi::IndexFormat::Uint32 && !stagedIdx32.Reserve(update.newIndices32.Size()))) {
            return SetReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfMemory,
                             "staged topology allocation failed", 28u);
        }
        for (size_t i = 0u; i < update.newSubMeshes.Size(); ++i) {
            (void)stagedSubMeshes.TryPushBack(update.newSubMeshes[i]);
        }
        if (finalFormat == rhi::IndexFormat::Uint16) {
            for (size_t i = 0u; i < update.newIndices16.Size(); ++i) {
                (void)stagedIdx16.TryPushBack(update.newIndices16[i]);
            }
            uint64_t ibBytes = 0u;
            if (CheckMulU64(stagedIdx16.Size(), 2u, ibBytes)) {
                (void)CheckAddU64(rewriteBytes, ibBytes, rewriteBytes);
            }
        } else {
            for (size_t i = 0u; i < update.newIndices32.Size(); ++i) {
                (void)stagedIdx32.TryPushBack(update.newIndices32[i]);
            }
            uint64_t ibBytes = 0u;
            if (CheckMulU64(stagedIdx32.Size(), 4u, ibBytes)) {
                (void)CheckAddU64(rewriteBytes, ibBytes, rewriteBytes);
            }
        }
    }

    // Recompute full AABB (handles cases where former extreme vertex moved inward).
    const Rect2 newAabb = ComputeVerticesAabb(stagedVerts.AsSpan());

    // Atomic commit.
    m_vertices = std::move(stagedVerts);
    if (update.replaceTopology) {
        m_indices16 = std::move(stagedIdx16);
        m_indices32 = std::move(stagedIdx32);
        m_subMeshes = std::move(stagedSubMeshes);
        m_indexFormat = finalFormat;
        m_maxReferencedVertex = newMaxRef;
    }
    m_localAabb = newAabb;
    m_lastRewriteBytes = rewriteBytes;
    ++m_contentVersion;
    return Result<void>::Success();
}

Result<uint32_t> DynamicMesh2D::ExtractToSink(IGeometryReservationSink& sink, const Transform2D& worldTransform,
                                              float ancestorOpacity, const GeometrySubmitMeta& baseMeta,
                                              const GeometryBatchLimits& limits,
                                              GeometryRejectInfo* outReject) const noexcept {
    if (!m_initialized) {
        const Result<void> err = SetReject(outReject, GeometryRejectKind::InvalidInput, ErrorCode::InvalidState,
                                           "DynamicMesh2D not initialized", 30u);
        return Result<uint32_t>::Failure(err.GetError());
    }
    if (!IsFiniteTransform2D(worldTransform) || !IsFiniteFloat(ancestorOpacity)) {
        const Result<void> err = SetReject(outReject, GeometryRejectKind::NonFiniteValue, ErrorCode::InvalidArgument,
                                           "non-finite transform or opacity", 31u);
        return Result<uint32_t>::Failure(err.GetError());
    }
    if (IsEmpty()) {
        return Result<uint32_t>::Success(0u);
    }

    const bool flipWinding = (worldTransform.Determinant() < 0.0f);
    const uint32_t maxVertsPerBatch =
        limits.maxVerticesPerBatch >= 3u ? limits.maxVerticesPerBatch : kDefaultMaxBatchVertices;
    const uint32_t maxIdxPerBatch =
        limits.maxIndicesPerBatch >= 3u ? (limits.maxIndicesPerBatch - (limits.maxIndicesPerBatch % 3u))
                                        : kDefaultMaxBatchIndices;

    // Sort submesh indices stably by localOrder.
    Array<uint32_t> order(m_allocator);
    if (!order.Reserve(m_subMeshes.Size())) {
        return Result<uint32_t>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Mesh"),
                                               StringView("submesh order allocation failed"), 32u});
    }
    for (uint32_t i = 0u; i < static_cast<uint32_t>(m_subMeshes.Size()); ++i) {
        (void)order.TryPushBack(i);
    }
    for (size_t i = 1u; i < order.Size(); ++i) {
        const uint32_t keyIdx = order[i];
        const uint32_t keyOrder = m_subMeshes[keyIdx].localOrder;
        size_t j = i;
        while (j > 0u && m_subMeshes[order[j - 1u]].localOrder > keyOrder) {
            order[j] = order[j - 1u];
            --j;
        }
        order[j] = keyIdx;
    }

    // Build all transformed vertices once into temporary staging (preserving opacity & transform).
    Array<Vertex2D> xformedVerts(m_allocator);
    if (!xformedVerts.Reserve(m_vertices.Size())) {
        return Result<uint32_t>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Mesh"),
                                               StringView("transformed vertex staging failed"), 33u});
    }
    for (size_t i = 0u; i < m_vertices.Size(); ++i) {
        Vertex2D v = m_vertices[i];
        const Vec2 p = worldTransform.Apply(Vec2(v.x, v.y));
        if (!p.IsFinite()) {
            const Result<void> err = SetReject(outReject, GeometryRejectKind::NonFiniteValue,
                                               ErrorCode::InvalidArgument, "transformed mesh vertex is non-finite",
                                               34u, static_cast<uint32_t>(i));
            return Result<uint32_t>::Failure(err.GetError());
        }
        v.x = p.x;
        v.y = p.y;
        v.colorRGBA = ApplyOpacityToRGBA8(v.colorRGBA, ancestorOpacity);
        (void)xformedVerts.TryPushBack(v);
    }

    // Plan all split batches with remapped vertices BEFORE touching the reservation sink.
    struct BuiltBatch {
        Array<Vertex2D> verts;
        Array<uint16_t> idx16;
        Array<uint32_t> idx32;
        rhi::IndexFormat format = rhi::IndexFormat::Uint16;
        Rect2 bounds{};
        uint32_t materialSlot = 0u;
        uint32_t localOrder = 0u;
    };

    Array<BuiltBatch> batches(m_allocator);
    Array<uint32_t> remapTable(m_allocator);
    Array<uint32_t> remapStamp(m_allocator);
    if (!remapTable.Reserve(m_vertices.Size()) || !remapStamp.Reserve(m_vertices.Size())) {
        return Result<uint32_t>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Mesh"),
                                               StringView("remap table allocation failed"), 35u});
    }
    for (size_t i = 0u; i < m_vertices.Size(); ++i) {
        (void)remapTable.TryPushBack(0u);
        (void)remapStamp.TryPushBack(0u);
    }

    uint32_t stamp = 1u;
    GeometryReservationRequest req{};
    req.deviceGeneration = baseMeta.deviceGeneration;
    req.targetLeaseToken = baseMeta.targetLeaseToken;

    const rhi::IndexFormat outFmt =
        (limits.preferredIndexFormat == rhi::IndexFormat::Uint32 && limits.allowUint32Fallback)
            ? rhi::IndexFormat::Uint32
            : rhi::IndexFormat::Uint16;
    const uint32_t effectiveMaxVerts =
        (outFmt == rhi::IndexFormat::Uint16 && maxVertsPerBatch > 65535u) ? 65535u : maxVertsPerBatch;

    for (size_t oi = 0u; oi < order.Size(); ++oi) {
        const SubMeshRange& sm = m_subMeshes[order[oi]];
        const uint32_t totalTris = sm.indexCount / 3u;
        uint32_t triCursor = 0u;

        while (triCursor < totalTris) {
            if (batches.Size() >= limits.maxBatchesPerSubmission) {
                const Result<void> err =
                    SetReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfCapacity,
                              "mesh batch split exceeds maxBatchesPerSubmission", 36u, triCursor,
                              batches.Size() + 1u, limits.maxBatchesPerSubmission);
                return Result<uint32_t>::Failure(err.GetError());
            }

            BuiltBatch batch{Array<Vertex2D>(m_allocator), Array<uint16_t>(m_allocator),
                             Array<uint32_t>(m_allocator), outFmt, Rect2{}, sm.materialSlot, sm.localOrder};
            ++stamp;
            if (stamp == 0u) {
                for (size_t k = 0u; k < remapStamp.Size(); ++k) {
                    remapStamp[k] = 0u;
                }
                stamp = 1u;
            }

            float minX = FLT_MAX;
            float minY = FLT_MAX;
            float maxX = -FLT_MAX;
            float maxY = -FLT_MAX;

            while (triCursor < totalTris) {
                const uint32_t baseIdx = sm.firstIndex + triCursor * 3u;
                uint32_t srcIdx[3];
                for (uint32_t k = 0u; k < 3u; ++k) {
                    srcIdx[k] = (m_indexFormat == rhi::IndexFormat::Uint16)
                                    ? static_cast<uint32_t>(m_indices16[baseIdx + k])
                                    : m_indices32[baseIdx + k];
                }
                if (flipWinding) {
                    const uint32_t tmp = srcIdx[1];
                    srcIdx[1] = srcIdx[2];
                    srcIdx[2] = tmp;
                }

                // Count how many new unique vertices this triangle requires.
                uint32_t neededNewVerts = 0u;
                for (uint32_t k = 0u; k < 3u; ++k) {
                    bool seenInTri = false;
                    for (uint32_t prev = 0u; prev < k; ++prev) {
                        if (srcIdx[prev] == srcIdx[k]) {
                            seenInTri = true;
                            break;
                        }
                    }
                    if (!seenInTri && remapStamp[srcIdx[k]] != stamp) {
                        ++neededNewVerts;
                    }
                }

                const size_t currentIdxCount =
                    (outFmt == rhi::IndexFormat::Uint16) ? batch.idx16.Size() : batch.idx32.Size();
                if (batch.verts.Size() + neededNewVerts > effectiveMaxVerts ||
                    currentIdxCount + 3u > maxIdxPerBatch) {
                    break;
                }

                if (batch.verts.Size() + neededNewVerts > batch.verts.Capacity()) {
                    const size_t nextCap =
                        batch.verts.Capacity() == 0u ? 64u : batch.verts.Capacity() * 2u;
                    const size_t targetCap =
                        nextCap >= batch.verts.Size() + neededNewVerts ? nextCap : (batch.verts.Size() + neededNewVerts);
                    if (!batch.verts.Reserve(targetCap)) {
                        return Result<uint32_t>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Mesh"),
                                                               StringView("batch vertex grow failed"), 37u});
                    }
                }
                if (outFmt == rhi::IndexFormat::Uint16) {
                    if (batch.idx16.Size() + 3u > batch.idx16.Capacity()) {
                        const size_t nextCap = batch.idx16.Capacity() == 0u ? 96u : batch.idx16.Capacity() * 2u;
                        if (!batch.idx16.Reserve(nextCap >= batch.idx16.Size() + 3u ? nextCap : batch.idx16.Size() + 3u)) {
                            return Result<uint32_t>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Mesh"),
                                                                   StringView("batch index16 grow failed"), 38u});
                        }
                    }
                } else {
                    if (batch.idx32.Size() + 3u > batch.idx32.Capacity()) {
                        const size_t nextCap = batch.idx32.Capacity() == 0u ? 96u : batch.idx32.Capacity() * 2u;
                        if (!batch.idx32.Reserve(nextCap >= batch.idx32.Size() + 3u ? nextCap : batch.idx32.Size() + 3u)) {
                            return Result<uint32_t>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Mesh"),
                                                                   StringView("batch index32 grow failed"), 39u});
                        }
                    }
                }

                for (uint32_t k = 0u; k < 3u; ++k) {
                    const uint32_t orig = srcIdx[k];
                    if (remapStamp[orig] != stamp) {
                        const uint32_t mapped = static_cast<uint32_t>(batch.verts.Size());
                        remapStamp[orig] = stamp;
                        remapTable[orig] = mapped;
                        const Vertex2D& v = xformedVerts[orig];
                        if (v.x < minX) minX = v.x;
                        if (v.y < minY) minY = v.y;
                        if (v.x > maxX) maxX = v.x;
                        if (v.y > maxY) maxY = v.y;
                        (void)batch.verts.TryPushBack(v);
                    }
                    const uint32_t mappedIdx = remapTable[orig];
                    if (outFmt == rhi::IndexFormat::Uint16) {
                        (void)batch.idx16.TryPushBack(static_cast<uint16_t>(mappedIdx));
                    } else {
                        (void)batch.idx32.TryPushBack(mappedIdx);
                    }
                }
                ++triCursor;
            }

            if (batch.verts.IsEmpty()) {
                const Result<void> err =
                    SetReject(outReject, GeometryRejectKind::CapacityExceeded, ErrorCode::OutOfCapacity,
                              "batch limits too small for a single triangle", 40u);
                return Result<uint32_t>::Failure(err.GetError());
            }
            batch.bounds = Rect2::FromMinMax(Vec2(minX, minY), Vec2(maxX, maxY));

            const uint64_t batchIdxCount =
                (outFmt == rhi::IndexFormat::Uint16) ? batch.idx16.Size() : batch.idx32.Size();
            uint64_t batchBytes = 0u;
            if (!ComputeMeshPayloadBytes(batch.verts.Size(), batchIdxCount, outFmt, batchBytes) ||
                !CheckAddU64(req.totalVertices, batch.verts.Size(), req.totalVertices) ||
                !CheckAddU64(outFmt == rhi::IndexFormat::Uint16 ? req.totalIndices16 : req.totalIndices32,
                             batchIdxCount,
                             outFmt == rhi::IndexFormat::Uint16 ? req.totalIndices16 : req.totalIndices32) ||
                !CheckAddU64(req.totalPayloadBytes, batchBytes, req.totalPayloadBytes)) {
                const Result<void> err =
                    SetReject(outReject, GeometryRejectKind::IndexOverflow, ErrorCode::SizeOverflow,
                              "mesh extraction totals overflow", 41u);
                return Result<uint32_t>::Failure(err.GetError());
            }

            if (batches.Size() == batches.Capacity()) {
                const size_t nextCap = batches.Capacity() == 0u ? 8u : batches.Capacity() * 2u;
                if (!batches.Reserve(nextCap)) {
                    return Result<uint32_t>::Failure(Error{ErrorCode::OutOfMemory, StringView("Geometry.Mesh"),
                                                           StringView("batch list allocation failed"), 42u});
                }
            }
            (void)batches.TryPushBack(std::move(batch));
            ++req.segmentCount;
        }
    }

    // Atomic reservation BEFORE writing any segment.
    const Result<uint64_t> tokenRes = sink.BeginAtomicReservation(req, outReject);
    if (tokenRes.IsErr()) {
        return Result<uint32_t>::Failure(tokenRes.GetError());
    }
    const uint64_t token = tokenRes.Value();

    for (size_t i = 0u; i < batches.Size(); ++i) {
        const BuiltBatch& b = batches[i];
        GeometrySegmentView view{};
        view.vertices = b.verts.AsSpan();
        view.indices16 = b.idx16.AsSpan();
        view.indices32 = b.idx32.AsSpan();
        view.indexFormat = b.format;
        view.bounds = b.bounds;
        view.meta = baseMeta;
        view.meta.materialSlot = b.materialSlot;
        view.meta.localOrder = b.localOrder;
        view.segmentOrdinal = static_cast<uint32_t>(i);

        const Result<void> wr = sink.WriteReservedSegment(token, view);
        if (wr.IsErr()) {
            sink.CancelReservation(token);
            return Result<uint32_t>::Failure(wr.GetError());
        }
    }

    const Result<void> cm = sink.CommitReservation(token);
    if (cm.IsErr()) {
        sink.CancelReservation(token);
        return Result<uint32_t>::Failure(cm.GetError());
    }
    return Result<uint32_t>::Success(req.segmentCount);
}

} // namespace nova::render::geometry
