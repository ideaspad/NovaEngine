#pragma once

#include <cstdint>

#include "../graphics2d.hpp"
#include "geometry_types.hpp"

namespace nova::render::geometry {

// Direct P15 -> P11 atomic multi-segment reservation adapter over Graphics2D.
// Bridges IGeometryReservationSink to Graphics2D::ReserveMultiSegment / DrawMeshWithOptions /
// CommitMultiSegment / RollbackMultiSegment so multi-batch strips, trails, dynamic meshes, and
// Painter2D packets never submit partial geometry when capacity runs out on the last segment.
class Graphics2DGeometrySink final : public IGeometryReservationSink {
public:
    explicit Graphics2DGeometrySink(Graphics2D& graphics,
                                    const DrawSubmitOptions& baseOptions = DrawSubmitOptions{}) noexcept
        : m_graphics(&graphics), m_baseOptions(baseOptions) {}
    ~Graphics2DGeometrySink() override = default;

    Graphics2DGeometrySink(const Graphics2DGeometrySink&) = delete;
    Graphics2DGeometrySink& operator=(const Graphics2DGeometrySink&) = delete;

    void SetBaseOptions(const DrawSubmitOptions& options) noexcept { m_baseOptions = options; }

    [[nodiscard]] Result<uint64_t> BeginAtomicReservation(const GeometryReservationRequest& request,
                                                          GeometryRejectInfo* outReject = nullptr) noexcept override {
        if (m_graphics == nullptr || !m_graphics->IsInitialized()) {
            return Result<uint64_t>::Failure(Error{ErrorCode::InvalidState, StringView("Geometry.G2DSink"),
                                                   StringView("Graphics2D is null or uninitialized"), 1u});
        }
        if (m_activeToken != 0u) {
            return Result<uint64_t>::Failure(Error{ErrorCode::InvalidState, StringView("Geometry.G2DSink"),
                                                   StringView("nested reservation on Graphics2DGeometrySink"), 2u});
        }
        if (request.totalVertices > UINT32_MAX || request.totalIndices16 > UINT32_MAX ||
            request.totalIndices32 > UINT32_MAX) {
            if (outReject != nullptr) {
                *outReject = GeometryRejectInfo{};
                outReject->kind = GeometryRejectKind::IndexOverflow;
                outReject->requiredCount = request.totalVertices;
                outReject->detail = StringView("reservation count exceeds uint32");
            }
            return Result<uint64_t>::Failure(Error{ErrorCode::SizeOverflow, StringView("Geometry.G2DSink"),
                                                   StringView("reservation count exceeds uint32"), 3u});
        }

        MultiSegmentBudget2D budget{};
        budget.itemCount = request.segmentCount;
        budget.meshPayloadCount = request.segmentCount;
        budget.vertexCount = static_cast<uint32_t>(request.totalVertices);
        budget.index16Count = static_cast<uint32_t>(request.totalIndices16);
        budget.index32Count = static_cast<uint32_t>(request.totalIndices32);

        const Result<MultiSegmentReservation2D> res = m_graphics->ReserveMultiSegment(budget);
        if (res.IsErr()) {
            if (outReject != nullptr) {
                *outReject = GeometryRejectInfo{};
                outReject->kind = GeometryRejectKind::CapacityExceeded;
                outReject->requiredCount = request.totalVertices;
                outReject->requiredBytes = request.totalPayloadBytes;
                outReject->detail = res.GetError().message;
            }
            return Result<uint64_t>::Failure(res.GetError());
        }

        m_reservation = res.Value();
        m_activeToken = m_nextToken++;
        return Result<uint64_t>::Success(m_activeToken);
    }

    [[nodiscard]] Result<void> WriteReservedSegment(uint64_t reservationToken,
                                                    const GeometrySegmentView& segment) noexcept override {
        if (m_activeToken == 0u || reservationToken != m_activeToken || !m_reservation.active) {
            return Result<void>::Failure(Error{ErrorCode::InvalidHandle, StringView("Geometry.G2DSink"),
                                               StringView("invalid Graphics2D reservation token"), 4u});
        }
        Mesh2DData mesh{};
        mesh.vertices = segment.vertices;
        mesh.indices16 = segment.indices16;
        mesh.indices32 = segment.indices32;
        mesh.indexFormat = segment.indexFormat;
        mesh.vertexCount = static_cast<uint32_t>(segment.vertices.Size());
        mesh.indexCount = static_cast<uint32_t>(segment.indexFormat == rhi::IndexFormat::Uint16
                                                    ? segment.indices16.Size()
                                                    : segment.indices32.Size());
        mesh.texture = segment.meta.texture;
        mesh.sampler = segment.meta.sampler;
        mesh.pipeline = segment.meta.pipeline;
        mesh.materialBindingId = segment.meta.materialBindingId;
        mesh.blendMode = segment.meta.blendMode;
        mesh.transform = Mat3::Identity(); // P15 vertices are already transformed in target space.
        mesh.zDepth = segment.meta.zDepth;
        mesh.isOpaque = segment.meta.isOpaque;

        DrawSubmitOptions opts = m_baseOptions;
        if (segment.meta.pipeline.IsValid()) opts.pipeline = segment.meta.pipeline;
        if (segment.meta.sampler.IsValid()) opts.sampler = segment.meta.sampler;
        if (segment.meta.materialBindingId != 0u) opts.materialBindingId = segment.meta.materialBindingId;
        opts.blendMode = segment.meta.blendMode;
        opts.sortingLayer = segment.meta.sortingLayer;
        opts.zIndex = segment.meta.zIndex;
        opts.groupOrder = segment.meta.groupOrder;
        opts.groupMode = segment.meta.groupMode;
        opts.explicitStableOrder = segment.meta.explicitStableOrder;
        opts.entityStableId = segment.meta.entityStableId;
        opts.isOpaque = segment.meta.isOpaque;
        opts.partOrder = segment.segmentOrdinal;
        opts.componentLocalOrder = segment.meta.localOrder;

        return m_graphics->DrawMeshWithOptions(mesh, opts);
    }

    [[nodiscard]] Result<void> CommitReservation(uint64_t reservationToken) noexcept override {
        if (m_activeToken == 0u || reservationToken != m_activeToken || !m_reservation.active) {
            return Result<void>::Failure(Error{ErrorCode::InvalidHandle, StringView("Geometry.G2DSink"),
                                               StringView("invalid Graphics2D commit token"), 5u});
        }
        m_graphics->CommitMultiSegment(m_reservation);
        m_activeToken = 0u;
        return Result<void>::Success();
    }

    void CancelReservation(uint64_t reservationToken) noexcept override {
        if (m_activeToken == 0u || reservationToken != m_activeToken || !m_reservation.active) {
            return;
        }
        m_graphics->RollbackMultiSegment(m_reservation);
        m_activeToken = 0u;
    }

private:
    Graphics2D* m_graphics = nullptr;
    DrawSubmitOptions m_baseOptions{};
    MultiSegmentReservation2D m_reservation{};
    uint64_t m_activeToken = 0u;
    uint64_t m_nextToken = 1u;
};

} // namespace nova::render::geometry
