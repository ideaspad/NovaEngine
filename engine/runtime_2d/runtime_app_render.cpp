#include "runtime_app_internal.hpp"
#include "presentation/ui_slot/live_ui_slot.hpp"
#include "presentation/assembly/material_pipeline_registry.hpp"
#include "presentation/targets/target_graph_preflight.hpp"
#include "graphics2d_sink.hpp"
#include "painter_2d.hpp"

namespace nova::runtime2d {

using namespace internal;

namespace {

[[nodiscard]] rhi::RenderPipelineHandle ResolveSpritePipeline(const Renderer2D& renderer,
                                                              SpriteBlendMode2D blend) noexcept {
    switch (blend) {
        case SpriteBlendMode2D::Opaque:
            return renderer.QuadOpaquePipeline();
        case SpriteBlendMode2D::Additive:
            return renderer.QuadAdditivePipeline();
        case SpriteBlendMode2D::PremultipliedAlpha:
            return renderer.QuadPremulPipeline();
        case SpriteBlendMode2D::Multiply:
            return renderer.QuadMultiplyPipeline();
        case SpriteBlendMode2D::Alpha:
        default:
            return renderer.QuadAlphaPipeline();
    }
}

[[nodiscard]] Result<rhi::RenderPipelineHandle> ResolveSpriteMaterialPipeline(
    const void* appKey, const Renderer2D& renderer, SpriteBlendMode2D blend, uint32_t materialSlotId,
    bool isMesh) noexcept {
    if (materialSlotId != 0u) {
        const presentation::MaterialPipelineRegistry* registry = presentation::LookupAppMaterialRegistry(appKey);
        if (registry == nullptr || !registry->IsInitialized()) {
            registry = presentation::LookupAppMaterialRegistry(&renderer);
        }
        if (registry == nullptr || !registry->IsInitialized()) {
            return Result<rhi::RenderPipelineHandle>::Failure(MakeRuntimeError(
                ErrorCode::NotFound, "project material slot requested without active MaterialPipelineRegistry",
                materialSlotId));
        }
        return registry->ResolvePipeline(materialSlotId, renderer.DeviceGeneration(), isMesh);
    }
    return Result<rhi::RenderPipelineHandle>::Success(ResolveSpritePipeline(renderer, blend));
}

[[nodiscard]] uint8_t ToRenderBlendMode(SpriteBlendMode2D blend) noexcept {
    switch (blend) {
        case SpriteBlendMode2D::Opaque:
            return static_cast<uint8_t>(render::BlendMode2D::Opaque);
        case SpriteBlendMode2D::Additive:
            return static_cast<uint8_t>(render::BlendMode2D::Additive);
        case SpriteBlendMode2D::PremultipliedAlpha:
            return static_cast<uint8_t>(render::BlendMode2D::PremultipliedAlpha);
        case SpriteBlendMode2D::Multiply:
            return static_cast<uint8_t>(render::BlendMode2D::Multiply);
        case SpriteBlendMode2D::Alpha:
        default:
            return static_cast<uint8_t>(render::BlendMode2D::Alpha);
    }
}

void DecomposeTransform2D(const Transform2D& tr, Vec2& outPos, float& outRot, Vec2& outScale) noexcept {
    outPos = Vec2(tr.m02, tr.m12);
    const float sx = sqrtf(tr.m00 * tr.m00 + tr.m10 * tr.m10);
    const float sy = sqrtf(tr.m01 * tr.m01 + tr.m11 * tr.m11);
    const float det = tr.m00 * tr.m11 - tr.m01 * tr.m10;
    outScale = Vec2(sx > 1e-6f ? sx : 1.0f, sy > 1e-6f ? (det < 0.0f ? -sy : sy) : 1.0f);
    outRot = sx > 1e-6f ? atan2f(tr.m10, tr.m00) : 0.0f;
}

inline constexpr size_t kMaxCoordinatedApps = 16u;
inline constexpr size_t kMaxOffscreenCameraSlots = internal::LivePresentationBundle::kMaxOffscreenTargets;

struct OffscreenTargetCameraState {
    bool configured = false;
    uint32_t targetSlot = 0u;
    OffscreenCameraConfig config{};
    uint64_t cameraGeneration = 0u;
    uint64_t lastCommittedWorldHash = 0u;
    uint64_t lastMetricsRevision = 0u;
    uint32_t renderedDeviceGeneration = 0u;
    bool dirty = false;
    render::Graphics2D candidateGraphics{};
    OffscreenTargetRenderStatus status{};
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    bool failNextUploadForTest = false;
    bool failNextRebuildForTest = false;
#endif
};

namespace targets = nova::presentation::targets;

// Published handles live on LiveOffscreenTargetRecord. Every other backing stays with its
// physical allocation while that allocation is a candidate, retiring, or available for reuse.
struct OffscreenBacking {
    targets::PhysicalAllocationId allocation{};
    rhi::TextureHandle texture{};
    rhi::SubmissionToken lastUse{};
    bool transferred = false;
};

struct OffscreenCandidateWork {
    uint32_t recordIndex = 0u;
    uint32_t targetSlot = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;
    Mat3 worldToTargetPixel = Mat3::Identity();
    rhi::Rect2D clampedViewport{};
    rhi::ColorF clearColor{0.08f, 0.12f, 0.20f, 1.0f};
    bool emptyViewport = false;
    uint64_t cameraGeneration = 0u;
    uint64_t worldHash = 0u;
    uint64_t extractedSceneHash = 0u;
    uint64_t metricsRevision = 0u;
    uint32_t extractedDrawCount = 0u;
    uint64_t attempt = 0u;
    bool poolWriteBegun = false;
    rhi::SubmissionToken submittedToken{};
    OffscreenBacking* backing = nullptr;
    targets::PhysicalAllocationId previousAllocation{};
    uint64_t contentVersion = 0u;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    ui_presentation::CameraInverseToken candidateCameraToken{};
    bool hadPrevTargetState = false;
    uint64_t prevContentVersion = 0u;
    uint64_t prevDeviceEpoch = 0u;
    rhi::TextureHandle prevTexture{};
    bool prevHasCameraInverse = false;
    ui_presentation::CameraInverseToken prevCameraToken{};
#endif
};

inline constexpr size_t kMaxProceduralOverlays = 128u;
inline constexpr size_t kMaxDashedOverlayPoints = 64u;

enum class ProceduralOverlayKind : uint8_t {
    RoundedRectAA = 0u,
    StrokeRoundedRectAA = 1u,
    AnnularSector = 2u,
    RadialCooldown = 3u,
    CubicBezier = 4u,
    DashedPolyline = 5u,
    NineSlice = 6u,
};

struct ProceduralOverlayEntry {
    ProceduralOverlayKind kind = ProceduralOverlayKind::RoundedRectAA;
    bool screenSpace = false;
    int16_t sortingLayer = 4;
    int16_t zIndex = 0;
    float zDepth = 0.0f;
    float opacity = 1.0f;
    Transform2D transform = Transform2D::Identity();
    uint64_t textureAssetId = 0u;
    bool linearSampler = true;

    Rect2 rect{};
    FixedArray<float, 4> cornerRadii{};
    float fringeWidthPx = 1.0f;
    Vec2 center{};
    float innerRadius = 0.0f;
    float outerRadius = 0.0f;
    float startAngleRad = 0.0f;
    float sweepOrProgress = 0.0f;
    bool clockwise = true;
    uint32_t segmentCount = 0u;
    Vec2 p0{};
    Vec2 c1{};
    Vec2 c2{};
    Vec2 p1{};
    render::geometry::FillStyle2D fillStyle{};
    render::geometry::StrokeStyle2D strokeStyle{};
    render::geometry::DashPattern2D dashPattern{};
    bool closed = false;
    uint32_t pointCount = 0u;
    FixedArray<Vec2, kMaxDashedOverlayPoints> points{};
    render::geometry::NineSliceDesc nineSlice{};
    uint64_t contentHash = 0u;
    uint32_t instanceGeneration = 0u;
};

struct CachedProceduralOverlayMeta {
    rhi::IndexFormat indexFormat = rhi::IndexFormat::Uint16;
    render::geometry::PainterStats stats{};
    uint32_t instanceGeneration = 0u;
    bool valid = false;
};

[[nodiscard]] uint64_t HashProceduralOverlayEntry(const ProceduralOverlayEntry& e) noexcept {
    HashBuilder h{};
    h.U8(static_cast<uint8_t>(e.kind));
    h.U8(e.screenSpace ? 1u : 0u);
    h.I32(e.sortingLayer);
    h.I32(e.zIndex);
    h.F32(e.zDepth);
    h.F32(e.opacity);
    h.U64(render::geometry::HashTransform2D(e.transform));
    h.U64(e.textureAssetId);
    h.U8(e.linearSampler ? 1u : 0u);
    h.F32(e.rect.position.x);
    h.F32(e.rect.position.y);
    h.F32(e.rect.size.x);
    h.F32(e.rect.size.y);
    for (size_t i = 0u; i < 4u; ++i) h.F32(e.cornerRadii[i]);
    h.F32(e.fringeWidthPx);
    h.F32(e.center.x);
    h.F32(e.center.y);
    h.F32(e.innerRadius);
    h.F32(e.outerRadius);
    h.F32(e.startAngleRad);
    h.F32(e.sweepOrProgress);
    h.U8(e.clockwise ? 1u : 0u);
    h.U32(e.segmentCount);
    h.F32(e.p0.x);
    h.F32(e.p0.y);
    h.F32(e.c1.x);
    h.F32(e.c1.y);
    h.F32(e.c2.x);
    h.F32(e.c2.y);
    h.F32(e.p1.x);
    h.F32(e.p1.y);
    h.U32(e.fillStyle.colorRGBA);
    h.U8(static_cast<uint8_t>(e.fillStyle.aaMode));
    h.U8(e.fillStyle.premultipliedColor ? 1u : 0u);
    h.U64(e.fillStyle.styleVersion);
    h.F32(e.strokeStyle.strip.widthStart);
    h.F32(e.strokeStyle.strip.widthEnd);
    h.U32(e.strokeStyle.strip.colorStartRGBA);
    h.U32(e.strokeStyle.strip.colorEndRGBA);
    h.U8(static_cast<uint8_t>(e.strokeStyle.aaMode));
    h.U64(e.strokeStyle.styleVersion);
    h.U32(e.dashPattern.count);
    h.F32(e.dashPattern.phaseOffset);
    for (uint32_t i = 0u; i < e.dashPattern.count && i < render::geometry::DashPattern2D::kMaxEntries; ++i) {
        h.F32(e.dashPattern.lengths[i]);
    }
    h.U8(e.closed ? 1u : 0u);
    h.U32(e.pointCount);
    for (uint32_t i = 0u; i < e.pointCount && i < kMaxDashedOverlayPoints; ++i) {
        h.F32(e.points[i].x);
        h.F32(e.points[i].y);
    }
    h.F32(e.nineSlice.targetRect.position.x);
    h.F32(e.nineSlice.targetRect.position.y);
    h.F32(e.nineSlice.targetRect.size.x);
    h.F32(e.nineSlice.targetRect.size.y);
    h.F32(e.nineSlice.uvRect.position.x);
    h.F32(e.nineSlice.uvRect.position.y);
    h.F32(e.nineSlice.uvRect.size.x);
    h.F32(e.nineSlice.uvRect.size.y);
    h.F32(e.nineSlice.margins.left);
    h.F32(e.nineSlice.margins.top);
    h.F32(e.nineSlice.margins.right);
    h.F32(e.nineSlice.margins.bottom);
    h.F32(e.nineSlice.uvMargins.left);
    h.F32(e.nineSlice.uvMargins.top);
    h.F32(e.nineSlice.uvMargins.right);
    h.F32(e.nineSlice.uvMargins.bottom);
    h.F32(e.nineSlice.sourceSize.x);
    h.F32(e.nineSlice.sourceSize.y);
    h.U32(e.nineSlice.colorRGBA);
    h.U32(e.nineSlice.materialSlot);
    h.U32(e.nineSlice.localOrder);
    return h.Finish();
}

template <typename T>
[[nodiscard]] bool EnsureOverlayBufferSpace(Array<T>& arr, size_t extra) noexcept {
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

void AccumulatePainterStats(render::geometry::PainterStats& dst, const render::geometry::PainterStats& src,
                            bool& ioHasBounds) noexcept {
    dst.commandCount += src.commandCount;
    dst.batchCount += src.batchCount;
    dst.totalVertices += src.totalVertices;
    dst.totalIndices += src.totalIndices;
    dst.totalPayloadBytes += src.totalPayloadBytes;
    dst.curveSplits += src.curveSplits;
    dst.intersectionTests += src.intersectionTests;
    dst.pointInTriangleTests += src.pointInTriangleTests;
    dst.workQuotaUsed += src.workQuotaUsed;
    if (src.actualToleranceTier > dst.actualToleranceTier) {
        dst.actualToleranceTier = src.actualToleranceTier;
    }
    if (src.actualAAMode != render::geometry::AAMode2D::None) {
        dst.actualAAMode = src.actualAAMode;
    }
    if (src.maxArcSagittaPx > dst.maxArcSagittaPx) {
        dst.maxArcSagittaPx = src.maxArcSagittaPx;
    }
    if (src.totalVertices > 0u) {
        if (!ioHasBounds) {
            dst.bounds = src.bounds;
            ioHasBounds = true;
        } else {
            const float minX = fminf(dst.bounds.position.x, src.bounds.position.x);
            const float minY = fminf(dst.bounds.position.y, src.bounds.position.y);
            const float maxX = fmaxf(dst.bounds.End().x, src.bounds.End().x);
            const float maxY = fmaxf(dst.bounds.End().y, src.bounds.End().y);
            dst.bounds = Rect2(Vec2(minX, minY), Vec2(maxX - minX, maxY - minY));
        }
    }
}

[[nodiscard]] Result<void> RecordProceduralOverlayIntoPainter(render::geometry::Painter2D& painter,
                                                              const ProceduralOverlayEntry& entry,
                                                              render::geometry::GeometryRejectInfo* outReject) noexcept {
    painter.Cancel();
    painter.SetTargetTransform(entry.transform);
    painter.SetAncestorOpacity(entry.opacity);
    switch (entry.kind) {
        case ProceduralOverlayKind::RoundedRectAA:
            return painter.FillRoundedRectAA(entry.rect, entry.cornerRadii, entry.fillStyle, entry.fringeWidthPx,
                                             outReject);
        case ProceduralOverlayKind::StrokeRoundedRectAA:
            return painter.StrokeRoundedRectAA(entry.rect, entry.cornerRadii, entry.strokeStyle, entry.fringeWidthPx,
                                               outReject);
        case ProceduralOverlayKind::AnnularSector:
            return painter.FillAnnularSector(entry.center, entry.innerRadius, entry.outerRadius, entry.startAngleRad,
                                             entry.sweepOrProgress, entry.fillStyle, entry.segmentCount, outReject);
        case ProceduralOverlayKind::RadialCooldown:
            return painter.FillRadialCooldown(entry.center, entry.innerRadius, entry.outerRadius, entry.sweepOrProgress,
                                              entry.fillStyle, entry.startAngleRad, entry.clockwise, entry.segmentCount,
                                              outReject);
        case ProceduralOverlayKind::CubicBezier:
            return painter.StrokeCubicBezier(entry.p0, entry.c1, entry.c2, entry.p1, entry.strokeStyle,
                                             entry.segmentCount, outReject);
        case ProceduralOverlayKind::DashedPolyline:
            return painter.StrokeDashedPolyline(Span<const Vec2>(entry.points.Data(), entry.pointCount), entry.closed,
                                                entry.dashPattern, entry.strokeStyle, outReject);
        case ProceduralOverlayKind::NineSlice:
            return painter.DrawNineSlice(entry.nineSlice, outReject);
    }
    return MakeRuntimeError(ErrorCode::InvalidArgument, "unknown procedural overlay kind", 180u);
}

struct OffscreenCoordinator {
    bool active = false;
    const Renderer2D* rendererKey = nullptr;
    Runtime2DAppImpl* impl = nullptr;
    OffscreenTargetCameraState cameras[kMaxOffscreenCameraSlots]{};
    OffscreenCandidateWork candidates[kMaxOffscreenCameraSlots]{};
    OffscreenBacking backings[targets::RenderTexturePool::kMaxPhysicalSlots]{};
    Array<targets::TargetPassDecl> targetPasses{};
    uint32_t candidateCount = 0u;
    uint64_t prepareNs = 0u;
    render::Batcher2D offscreenBatcher{};
    OffscreenRecoveryReport lastRecoveryReport{};
    Array<ProceduralOverlayEntry> proceduralOverlays{};
    WorldKey proceduralOverlayWorldKey = 0u;
    render::geometry::Painter2D proceduralPainter{};
    render::geometry::GeometryCache2D proceduralCache{};
    render::geometry::MemoryGeometrySink overlayCaptureSink{};
    bool overlayCaptureSinkReady = false;
    Array<render::Vertex2D> cachedOverlayVerts{};
    Array<uint16_t> cachedOverlayIdx16{};
    Array<uint32_t> cachedOverlayIdx32{};
    FixedArray<CachedProceduralOverlayMeta, kMaxProceduralOverlays> cachedOverlayMeta{};
    uint32_t nextOverlayInstanceGen = 1u;
    render::geometry::PainterStats lastWorldOverlayStats{};
    render::geometry::PainterStats lastScreenOverlayStats{};
    render::geometry::PainterStats lastCombinedOverlayStats{};
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    uint32_t failRebuildOrdinalForTest = UINT32_MAX;
    uint32_t failPublishOrdinalForTest = UINT32_MAX;
#endif

    void ReleaseBackings() noexcept {
        for (OffscreenBacking& backing : backings) {
            if (!backing.transferred && backing.texture.IsValid() && impl != nullptr &&
                impl->device != nullptr && !impl->device->IsLost()) {
                (void)impl->device->RetireOffscreenTexture(backing.texture);
            }
            backing = {};
        }
    }

    void ClearProceduralCacheEntries(uint32_t invalidateDeviceGen = UINT32_MAX) noexcept {
        if (invalidateDeviceGen != UINT32_MAX) {
            proceduralCache.InvalidateDeviceGeneration(invalidateDeviceGen);
        } else {
            proceduralCache.Clear();
        }
        if (proceduralCache.LiveCount() == 0u) {
            cachedOverlayVerts.Clear();
            cachedOverlayIdx16.Clear();
            cachedOverlayIdx32.Clear();
            for (size_t i = 0u; i < kMaxProceduralOverlays; ++i) {
                cachedOverlayMeta[i] = CachedProceduralOverlayMeta{};
            }
        }
    }

    void ClearProceduralOverlays() noexcept {
        proceduralOverlays.Clear();
        proceduralOverlayWorldKey = 0u;
        if (proceduralPainter.IsInitialized()) {
            proceduralPainter.Cancel();
        }
        ClearProceduralCacheEntries();
        lastWorldOverlayStats = {};
        lastScreenOverlayStats = {};
        lastCombinedOverlayStats = {};
    }

    void RetireWorld() noexcept {
        ReleaseBackings();
        targetPasses.Clear();
        ClearProceduralOverlays();
        for (size_t i = 0u; i < kMaxOffscreenCameraSlots; ++i) {
            cameras[i].candidateGraphics = render::Graphics2D{};
            cameras[i] = OffscreenTargetCameraState{};
            candidates[i] = OffscreenCandidateWork{};
        }
        candidateCount = 0u;
        offscreenBatcher = render::Batcher2D{};
        lastRecoveryReport = OffscreenRecoveryReport{};
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
        failRebuildOrdinalForTest = UINT32_MAX;
        failPublishOrdinalForTest = UINT32_MAX;
#endif
    }

    void ResetAll() noexcept {
        RetireWorld();
        targetPasses.Reset();
        proceduralOverlays.Reset();
        proceduralPainter = render::geometry::Painter2D{};
        proceduralCache = render::geometry::GeometryCache2D{};
        overlayCaptureSink = render::geometry::MemoryGeometrySink{};
        overlayCaptureSinkReady = false;
        cachedOverlayVerts.Reset();
        cachedOverlayIdx16.Reset();
        cachedOverlayIdx32.Reset();
        nextOverlayInstanceGen = 1u;
        active = false;
        rendererKey = nullptr;
        impl = nullptr;
    }
};

OffscreenCoordinator g_offscreenCoordinators[kMaxCoordinatedApps]{};

[[nodiscard]] OffscreenCoordinator* FindCoordinatorByRenderer(const Renderer2D* key) noexcept {
    if (key == nullptr) {
        return nullptr;
    }
    for (size_t i = 0u; i < kMaxCoordinatedApps; ++i) {
        if (g_offscreenCoordinators[i].active && g_offscreenCoordinators[i].rendererKey == key) {
            return &g_offscreenCoordinators[i];
        }
    }
    return nullptr;
}

[[nodiscard]] OffscreenCoordinator* FindCoordinatorByImpl(const Runtime2DAppImpl* impl) noexcept {
    if (impl == nullptr) {
        return nullptr;
    }
    for (size_t i = 0u; i < kMaxCoordinatedApps; ++i) {
        if (g_offscreenCoordinators[i].active && g_offscreenCoordinators[i].impl == impl) {
            return &g_offscreenCoordinators[i];
        }
    }
    return nullptr;
}

[[nodiscard]] OffscreenTargetCameraState* FindCameraStateBySlot(OffscreenCoordinator& coord,
                                                                uint32_t targetSlot) noexcept {
    if (targetSlot == 0u) {
        return nullptr;
    }
    for (size_t i = 0u; i < kMaxOffscreenCameraSlots; ++i) {
        if (coord.cameras[i].targetSlot == targetSlot &&
            (coord.cameras[i].configured || coord.cameras[i].status.targetSlot == targetSlot)) {
            return &coord.cameras[i];
        }
    }
    return nullptr;
}

[[nodiscard]] OffscreenTargetCameraState* FindOrCreateCameraState(OffscreenCoordinator& coord,
                                                                  uint32_t targetSlot) noexcept {
    if (OffscreenTargetCameraState* existing = FindCameraStateBySlot(coord, targetSlot); existing != nullptr) {
        return existing;
    }
    for (size_t i = 0u; i < kMaxOffscreenCameraSlots; ++i) {
        if (!coord.cameras[i].configured && coord.cameras[i].targetSlot == 0u) {
            coord.cameras[i].targetSlot = targetSlot;
            coord.cameras[i].status.targetSlot = targetSlot;
            return &coord.cameras[i];
        }
    }
    return nullptr;
}

[[nodiscard]] int32_t FindOffscreenRecordIndex(const internal::LivePresentationBundle& b,
                                               uint32_t targetSlot) noexcept {
    for (size_t i = 0u; i < b.offscreenTargets.Size(); ++i) {
        const auto& rec = b.offscreenTargets[i];
        if (rec.active && rec.handle.IsValid() && rec.handle.slot == targetSlot) {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

void ComputeClampedViewport(const OffscreenCameraConfig& cam, uint32_t targetW, uint32_t targetH,
                            rhi::Rect2D& outClamped, bool& outEmpty) noexcept {
    if (!cam.hasViewportRect) {
        outClamped = rhi::Rect2D{0, 0, targetW, targetH};
        outEmpty = (targetW == 0u || targetH == 0u);
        return;
    }
    const float rawX0 = cam.viewportRect.position.x;
    const float rawY0 = cam.viewportRect.position.y;
    const float rawW = cam.viewportRect.size.x;
    const float rawH = cam.viewportRect.size.y;
    if (!isfinite(rawX0) || !isfinite(rawY0) || !isfinite(rawW) || !isfinite(rawH) || rawW <= 0.0f || rawH <= 0.0f) {
        outClamped = rhi::Rect2D{0, 0, 0u, 0u};
        outEmpty = true;
        return;
    }
    const float maxW = static_cast<float>(targetW);
    const float maxH = static_cast<float>(targetH);
    const float x0 = fmaxf(0.0f, fminf(maxW, rawX0));
    const float y0 = fmaxf(0.0f, fminf(maxH, rawY0));
    const float x1 = fmaxf(0.0f, fminf(maxW, rawX0 + rawW));
    const float y1 = fmaxf(0.0f, fminf(maxH, rawY0 + rawH));
    const int32_t ix0 = static_cast<int32_t>(floorf(x0));
    const int32_t iy0 = static_cast<int32_t>(floorf(y0));
    const int32_t ix1 = static_cast<int32_t>(ceilf(x1));
    const int32_t iy1 = static_cast<int32_t>(ceilf(y1));
    if (ix1 <= ix0 || iy1 <= iy0) {
        outClamped = rhi::Rect2D{ix0 < 0 ? 0 : ix0, iy0 < 0 ? 0 : iy0, 0u, 0u};
        outEmpty = true;
        return;
    }
    const uint32_t cw = static_cast<uint32_t>(ix1 - ix0);
    const uint32_t ch = static_cast<uint32_t>(iy1 - iy0);
    outClamped = rhi::Rect2D{ix0, iy0, (static_cast<uint32_t>(ix0) + cw > targetW) ? (targetW - static_cast<uint32_t>(ix0)) : cw,
                             (static_cast<uint32_t>(iy0) + ch > targetH) ? (targetH - static_cast<uint32_t>(iy0)) : ch};
    outEmpty = (outClamped.width == 0u || outClamped.height == 0u);
}

[[nodiscard]] Result<camera::ViewProj2D> BuildOffscreenCameraTransforms(const OffscreenCameraConfig& cam,
                                                                         rhi::Rect2D vp) noexcept {
    camera::Camera2DState state{};
    state.zoom = cam.zoom;
    state.rotation = cam.rotationRad;
    state.position = cam.position;
    return camera::BuildTargetViewProj2D({vp.x, vp.y, vp.width, vp.height}, state);
}

// Pool eviction ends the allocation identity. An external view can still pin
// the retired texture. Keep a non-owning handle until RHI releases that record,
// and refuse replacement rather than allocating a second copy while it is live.
[[nodiscard]] Result<void> ReleaseEvictedBackings(OffscreenCoordinator& coord, internal::LivePresentationBundle& b,
                                                  rhi::IDevice& device) noexcept {
    for (auto& slot : coord.backings) {
        if (!slot.texture.IsValid()) continue;
        if (!slot.transferred) {
            if (b.renderTexturePool.GetPhysicalSlotState(slot.allocation) != targets::PhysicalSlotState::Free) continue;
            coord.impl->renderer.InvalidateExternalTextureView(slot.texture);
            const auto dropped = device.RetireOffscreenTexture(slot.texture);
            if (!dropped) return dropped.GetError();
            slot.transferred = true;
        } else {
            // Invalidation may have met a full deletion queue. A creation retry
            // must also drain renderer-owned views without waiting for a new frame.
            coord.impl->renderer.ReclaimRetiredExternalViews();
            device.CollectGarbage();
        }
        if (device.GetTextureDesc(slot.texture).IsOk()) {
            return MakeRuntimeError(ErrorCode::OutOfCapacity, "offscreen texture still referenced", 118u);
        }
        slot = {};
    }
    return {};
}

void PollOffscreenBackings(OffscreenCoordinator& coord, internal::LivePresentationBundle& b,
                           rhi::IDevice& device) noexcept {
    device.Poll();
    for (OffscreenBacking& backing : coord.backings) {
        if (backing.lastUse.IsValid() && backing.lastUse.epoch == device.GetEpoch() &&
            device.IsComplete(backing.lastUse)) {
            b.targetFences.MarkQueueCompleted(b.renderTexturePool.CurrentDeviceEpoch(), 0u, backing.lastUse.value);
            backing.lastUse = {};
        }
    }
    b.renderTexturePool.PollCompletions(b.targetFences);
}

// Only one initial clear can run at a time. While its failed parent still
// exists the pool no longer accounts for that image. Admit no replacement
// (including camera candidates) until the RHI has reclaimed the parent.
[[nodiscard]] Result<void> CheckUnpublishedOffscreenTexture(internal::LivePresentationBundle& b,
                                                            rhi::IDevice& device) noexcept {
    auto& texture = b.unpublishedOffscreenTexture;
    if (!texture.IsValid()) return {};
    if (texture.DeviceEpoch() == device.GetEpoch()) {
        device.Poll();
        if (device.IsLost()) return MakeRuntimeError(ErrorCode::DeviceLost, "offscreen device unavailable", 118u);
        if (device.GetTextureDesc(texture).IsOk()) {
            return MakeRuntimeError(ErrorCode::OutOfCapacity, "offscreen clear retirement pending", 118u);
        }
    }
    texture = {};
    return {};
}

[[nodiscard]] Result<void> ReserveOffscreenBacking(OffscreenCoordinator& coord, OffscreenCandidateWork& cand,
                                                    uint64_t worldKey, internal::LivePresentationBundle& b,
                                                    rhi::IDevice& device) noexcept {
    const auto ready = CheckUnpublishedOffscreenTexture(b, device);
    if (!ready) return ready.GetError();
    auto& rec = b.offscreenTargets[cand.recordIndex];
    const auto published = b.renderTexturePool.QueryPublishedVersion(worldKey, rec.handle);
    if (published.IsErr()) {
        return published.GetError();
    }
    cand.previousAllocation = published.Value().physicalAllocId;
    cand.attempt = b.nextPresentationFrameId++;
    const auto begin = b.renderTexturePool.BeginCandidateWrite(worldKey, rec.handle, cand.attempt, nullptr,
                                                               &b.targetFences);
    if (begin.IsErr()) {
        return begin.GetError();
    }
    cand.poolWriteBegun = true;
    cand.contentVersion = begin.Value().contentVersion;
    const auto released = ReleaseEvictedBackings(coord, b, device);
    if (!released) return released.GetError();
    OffscreenBacking* available = nullptr;
    for (OffscreenBacking& slot : coord.backings) {
        if (slot.allocation == begin.Value().physicalAllocId) {
            cand.backing = &slot;
        } else if (!slot.texture.IsValid()) {
            available = &slot;
        }
    }
    if (cand.backing == nullptr) {
        if (available == nullptr) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfCapacity,
                                                         "offscreen physical cache full", cand.targetSlot));
        }
        const auto desc = device.GetTextureDesc(rec.gpuTexture);
        if (desc.IsErr()) {
            return desc.GetError();
        }
        rhi::TextureDesc textureDesc{};
        textureDesc.label = StringView("nova.presentation.offscreen.candidate");
        textureDesc.dimension = desc.Value().dimension;
        textureDesc.format = desc.Value().format;
        textureDesc.extent = desc.Value().extent;
        textureDesc.mipLevels = desc.Value().mipLevels;
        textureDesc.arrayLayers = desc.Value().arrayLayers;
        textureDesc.sampleCount = desc.Value().sampleCount;
        textureDesc.usage = desc.Value().usage;
        const auto created = device.CreateTexture(textureDesc);
        if (created.IsErr()) {
            return created.GetError();
        }
        available->texture = created.Value();
        available->allocation = begin.Value().physicalAllocId;
        cand.backing = available;
    }
    return Result<void>::Success();
}

// Freeze the logical graph from the same extracted draw items that will be encoded. The RHI
// preflight later checks the concrete command buffers, upload ranges and underlying views.
[[nodiscard]] Result<void> ValidateOffscreenGraph(OffscreenCoordinator& coord, uint64_t worldKey,
                                                  internal::LivePresentationBundle& b,
                                                  const render::Graphics2D& mainGraphics,
                                                  bool writesSurface) noexcept {
    auto& passes = coord.targetPasses;
    passes.Clear();
    const uint32_t count = coord.candidateCount;
    if (!passes.Reserve(count + 1u)) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "offscreen pass storage", count));
    }
    for (uint32_t i = 0; i <= count; ++i) {
        if (!passes.TryEmplaceBack()) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfCapacity, "offscreen pass limit", i));
        }
        auto& pass = passes[i];
        pass.passId = i + 1u;
        pass.writesMainSurface = i == count && writesSurface;
        pass.isPersistentOutputRoot = !pass.writesMainSurface;
        if (i == count) {
            continue;
        }
        const auto& c = coord.candidates[i];
        const auto& rec = b.offscreenTargets[c.recordIndex];
        const auto version = b.renderTexturePool.QueryCandidateVersion(worldKey, rec.handle);
        if (version.IsErr()) {
            return version.GetError();
        }
        if (c.backing == nullptr || c.backing->allocation != version.Value().physicalAllocId ||
            c.contentVersion != version.Value().contentVersion || c.backing->texture == rec.gpuTexture) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::StaleLease, "offscreen allocation changed",
                                                          c.targetSlot));
        }
        targets::PassResourceDecl write{};
        write.logicalHandle = rec.handle;
        write.physicalAllocId = c.backing->allocation;
        write.contentVersion = c.contentVersion;
        write.deviceEpoch = version.Value().deviceEpoch;
        write.subresource = version.Value().viewRange;
        write.access = targets::PassResourceAccess::WriteAttachment;
        write.declaredTargetUsage = targets::TargetUsageFlags::ColorAttachment | targets::TargetUsageFlags::Sampled;
        if (!pass.TryAddResource(write)) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfCapacity, "offscreen attachment", c.targetSlot));
        }
    }
    for (uint32_t i = 0; i <= count; ++i) {
        const auto* cam = i < count ? FindCameraStateBySlot(coord, coord.candidates[i].targetSlot) : nullptr;
        if (i < count && (cam == nullptr || cam->cameraGeneration != coord.candidates[i].cameraGeneration)) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::StaleLease, "offscreen camera expired", i));
        }
        const auto items = cam != nullptr ? cam->candidateGraphics.Items() : mainGraphics.Items();
        for (uint32_t j = 0; j < count; ++j) {
            const auto& c = coord.candidates[j];
            for (size_t item = 0u; item < items.Size(); ++item) {
                if (items[item].sourceTexture != c.backing->texture) {
                    continue;
                }
                auto read = passes[j].resources[0];
                read.access = targets::PassResourceAccess::ReadSampled;
                if (!passes[i].TryAddResource(read)) {
                    return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfCapacity, "offscreen sampled targets",
                                                                  c.targetSlot));
                }
                break;
            }
        }
    }
    const auto result = targets::PreflightTargetGraph(passes.AsSpan(), b.renderTexturePool.CurrentDeviceEpoch());
    if (result.IsErr()) {
        return result.GetError();
    }
    return Result<void>::Success();
}

void RestoreCandidateUiTargets(OffscreenCoordinator& coord, Runtime2DAppImpl& impl) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (!impl.livePresentation.bundle) {
        return;
    }
    auto& b = *impl.livePresentation.bundle;
    for (uint32_t i = 0u; i < coord.candidateCount; ++i) {
        const OffscreenCandidateWork& c = coord.candidates[i];
        if (c.hadPrevTargetState) {
            (void)b.uiBridge.UpdateTargetContent(c.targetSlot, c.prevContentVersion, c.prevDeviceEpoch, c.prevTexture,
                                                 c.prevHasCameraInverse, c.prevCameraToken);
        }
    }
#else
    (void)coord;
    (void)impl;
#endif
}

// The main queue can accept a prefix before failing. The pool validates
// every publication together, before swapping any logical or UI-visible data.
[[nodiscard]] Result<void> PublishOffscreenCandidates(OffscreenCoordinator& coord, uint64_t worldKey,
                                                       internal::LivePresentationBundle& b) noexcept {
    FixedArray<targets::TargetPublishRequest, kMaxOffscreenCameraSlots> requests{};
    const uint32_t poolEpoch = b.renderTexturePool.CurrentDeviceEpoch();
    for (uint32_t i = 0u; i < coord.candidateCount; ++i) {
        const auto& cand = coord.candidates[i];
        if (!cand.poolWriteBegun || !cand.backing || !cand.submittedToken.IsValid() ||
            !cand.backing->lastUse.IsValid() || cand.recordIndex >= b.offscreenTargets.Size()) {
            return MakeRuntimeError(ErrorCode::StaleLease, "incomplete offscreen submission", cand.targetSlot);
        }
        const auto& rec = b.offscreenTargets[cand.recordIndex];
        if (!rec.active || !rec.handle.IsValid() || rec.handle.slot != cand.targetSlot) {
            return MakeRuntimeError(ErrorCode::StaleLease, "offscreen target changed", cand.targetSlot);
        }
        auto& req = requests[i];
        req.handle = rec.handle;
        req.frameAttempt = cand.attempt;
        req.submitToken = {poolEpoch, 0u, cand.backing->lastUse.value};
        req.physicalAllocId = cand.backing->allocation;
        req.contentVersion = cand.contentVersion;
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
        if (coord.failPublishOrdinalForTest == i) {
            coord.failPublishOrdinalForTest = UINT32_MAX;
            ++req.frameAttempt;
        }
#endif
    }
    return b.renderTexturePool.PublishCandidateBatch(
        worldKey, Span<const targets::TargetPublishRequest>(requests.Data(), coord.candidateCount), &b.targetFences);
}

void AbortBegunOffscreenPoolWrites(OffscreenCoordinator& coord, Runtime2DAppImpl& impl) noexcept {
    impl.renderer.DiscardPreparedOffscreenTargets();
    if (!impl.livePresentation.bundle) {
        return;
    }
    auto& b = *impl.livePresentation.bundle;
    const uint64_t worldKey = impl.activeWorldKey != 0u ? impl.activeWorldKey : 1u;
    for (uint32_t i = 0u; i < coord.candidateCount; ++i) {
        OffscreenCandidateWork& c = coord.candidates[i];
        if (!c.poolWriteBegun) {
            continue;
        }
        if (c.recordIndex < b.offscreenTargets.Size()) {
            const auto& rec = b.offscreenTargets[c.recordIndex];
            if (rec.active && rec.handle.IsValid()) {
                const uint64_t lastUse = c.backing != nullptr ? c.backing->lastUse.value : 0u;
                const targets::SubmissionFenceToken token{b.renderTexturePool.CurrentDeviceEpoch(), 0u, lastUse};
                (void)b.renderTexturePool.PublishCandidate(worldKey, rec.handle, c.attempt, token, false, &b.targetFences);
            }
        }
        c.poolWriteBegun = false;
    }
}

void OnCoordinatorDeviceLost(void* rawCtx) noexcept {
    auto* coord = static_cast<OffscreenCoordinator*>(rawCtx);
    if (coord == nullptr || !coord->active) {
        return;
    }
    coord->ReleaseBackings();
    coord->ClearProceduralCacheEntries(0u);
    coord->candidateCount = 0u;
    for (size_t i = 0u; i < kMaxOffscreenCameraSlots; ++i) {
        if (coord->cameras[i].configured) {
            coord->cameras[i].dirty = true;
            coord->cameras[i].renderedDeviceGeneration = 0u;
        }
    }
}

Result<void> OnCoordinatorDeviceRebound(void* rawCtx, uint32_t newGeneration, rhi::IDevice* activeDevice) noexcept {
    auto* coord = static_cast<OffscreenCoordinator*>(rawCtx);
    if (coord == nullptr || !coord->active || coord->impl == nullptr) {
        return Result<void>::Success();
    }
    Runtime2DAppImpl& impl = *coord->impl;
    coord->lastRecoveryReport = OffscreenRecoveryReport{};
    if (!impl.livePresentation.bundle) {
        return Result<void>::Success();
    }
    auto& b = *impl.livePresentation.bundle;
    OffscreenRecoveryReport& rep = coord->lastRecoveryReport;

    uint32_t activeOrdinal = 0u;
    for (size_t i = 0u; i < b.offscreenTargets.Size(); ++i) {
        auto& rec = b.offscreenTargets[i];
        if (!rec.active || !rec.handle.IsValid()) {
            continue;
        }
        const uint32_t ord = activeOrdinal++;
        ++rep.totalActiveTargets;

        bool targetFailed = false;
        Error targetErr{};
        if (!rec.gpuTexture.IsValid() || activeDevice == nullptr || activeDevice->GetTextureDesc(rec.gpuTexture).IsErr()) {
            targetFailed = true;
            targetErr = MakeRuntimeError(ErrorCode::OutOfMemory, "offscreen target backing texture allocation failed on rebuild",
                                         rec.handle.slot);
        }
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
        OffscreenTargetCameraState* cam = FindCameraStateBySlot(*coord, rec.handle.slot);
        if (!targetFailed && cam != nullptr && cam->failNextRebuildForTest) {
            cam->failNextRebuildForTest = false;
            targetFailed = true;
            targetErr = MakeRuntimeError(ErrorCode::OutOfMemory, "injected offscreen target rebuild allocation failure",
                                         rec.handle.slot);
        }
#endif
        if (targetFailed) {
            ++rep.failedTargetCount;
            if (rep.allRecovered) {
                rep.allRecovered = false;
                rep.firstFailedTargetSlot = rec.handle.slot;
                rep.firstFailedTargetOrdinal = ord;
                rep.firstError = targetErr;
            }
            if (OffscreenTargetCameraState* camSt = FindOrCreateCameraState(*coord, rec.handle.slot); camSt != nullptr) {
                camSt->status.targetSlot = rec.handle.slot;
                camSt->status.lastError = targetErr;
                ++camSt->status.failureCount;
            }
        } else {
            ++rep.recoveredTargetCount;
            if (OffscreenTargetCameraState* camSt = FindCameraStateBySlot(*coord, rec.handle.slot); camSt != nullptr) {
                camSt->dirty = true;
                camSt->renderedDeviceGeneration = 0u;
                camSt->status.lastError = Error{};
            }
        }
    }

    if (b.lastReboundHadError && rep.allRecovered) {
        rep.allRecovered = false;
        rep.firstError = b.lastReboundError;
        if (rep.failedTargetCount == 0u) {
            rep.failedTargetCount = 1u;
        }
    }

    if (!rep.allRecovered) {
        // Atomic rollback of ALL partially recreated offscreen target textures on activeDevice so ZERO GPU handles leak
        // and subsequent retry RebindDevice() rebuilds cleanly from a consistent lost state!
        for (size_t i = 0u; i < b.offscreenTargets.Size(); ++i) {
            auto& rec = b.offscreenTargets[i];
            if (rec.gpuTexture.IsValid()) {
                if (activeDevice != nullptr && !activeDevice->IsLost()) {
                    (void)activeDevice->RetireOffscreenTexture(rec.gpuTexture);
                }
                rec.gpuTexture = rhi::TextureHandle{};
            }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
            if (rec.active && rec.handle.IsValid()) {
                b.uiBridge.MarkTargetUnwritten(rec.handle.slot);
            }
#endif
        }
        const uint32_t nextEpoch = b.renderTexturePool.CurrentDeviceEpoch() + 1u;
        (void)b.renderTexturePool.OnDeviceLost(nextEpoch, &b.targetFences);
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        b.uiBridge.OnDeviceLost(b.uiBridge.DeviceEpoch() + 1u);
#endif
        b.lastReboundHadError = true;
        b.lastReboundError = rep.firstError;
        (void)newGeneration;
        return Result<void>::Failure(rep.firstError);
    }

    (void)newGeneration;
    return Result<void>::Success();
}

void OnCoordinatorShutdown(void* rawCtx) noexcept {
    auto* coord = static_cast<OffscreenCoordinator*>(rawCtx);
    if (coord != nullptr) {
        coord->ResetAll();
    }
}

[[nodiscard]] OffscreenCoordinator* EnsureCoordinatorRegistered(Runtime2DAppImpl& impl) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByImpl(&impl);
    if (coord == nullptr) {
        for (size_t i = 0u; i < kMaxCoordinatedApps; ++i) {
            if (!g_offscreenCoordinators[i].active) {
                coord = &g_offscreenCoordinators[i];
                coord->ResetAll();
                coord->active = true;
                coord->rendererKey = &impl.renderer;
                coord->impl = &impl;
                coord->targetPasses = Array<targets::TargetPassDecl>(impl.renderAllocator);
                coord->proceduralOverlays = Array<ProceduralOverlayEntry>(impl.renderAllocator);
                coord->cachedOverlayVerts = Array<render::Vertex2D>(impl.renderAllocator);
                coord->cachedOverlayIdx16 = Array<uint16_t>(impl.renderAllocator);
                coord->cachedOverlayIdx32 = Array<uint32_t>(impl.renderAllocator);
                break;
            }
        }
    }
    return coord;
}

[[nodiscard]] Result<void> EnsureCoordinatorPainterReady(OffscreenCoordinator& coord) noexcept {
    if (coord.impl == nullptr) {
        return MakeRuntimeError(ErrorCode::InvalidState, "procedural overlay coordinator unbound", 181u);
    }
    if (!coord.proceduralPainter.IsInitialized()) {
        Result<void> pInit = coord.proceduralPainter.Initialize(coord.impl->renderAllocator);
        if (pInit.IsErr()) {
            return pInit;
        }
    }
    if (coord.proceduralCache.Capacity() == 0u) {
        Result<void> cInit = coord.proceduralCache.Initialize(coord.impl->renderAllocator,
                                                              static_cast<uint32_t>(kMaxProceduralOverlays));
        if (cInit.IsErr()) {
            return cInit;
        }
    }
    if (!coord.overlayCaptureSinkReady) {
        Result<void> sInit = coord.overlayCaptureSink.Initialize(coord.impl->renderAllocator);
        if (sInit.IsErr()) {
            return sInit;
        }
        coord.overlayCaptureSinkReady = true;
    }
    return Result<void>::Success();
}

[[nodiscard]] Result<void> EnqueueValidatedProceduralOverlay(Runtime2DApp& app,
                                                             const ProceduralOverlayEntry& entry) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr || coord->impl == nullptr || !app.IsInitialized()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 182u);
    }
    Runtime2DAppImpl& impl = *coord->impl;
    if (coord->proceduralOverlayWorldKey != 0u && coord->proceduralOverlayWorldKey != impl.activeWorldKey) {
        coord->ClearProceduralOverlays();
    }
    if (!isfinite(entry.opacity) || entry.opacity < 0.0f || entry.opacity > 1.0f || !isfinite(entry.zDepth) ||
        !render::geometry::IsFiniteTransform2D(entry.transform)) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid procedural overlay transform or opacity", 183u);
    }
    if (entry.textureAssetId != 0u && !impl.ResolveSpriteTexture(entry.textureAssetId).IsValid()) {
        return MakeRuntimeError(ErrorCode::NotFound, "procedural overlay texture asset not registered", 184u);
    }
    if (coord->proceduralOverlays.Size() >= kMaxProceduralOverlays) {
        return MakeRuntimeError(ErrorCode::OutOfCapacity, "procedural overlay queue full", 185u);
    }
    Result<void> pInit = EnsureCoordinatorPainterReady(*coord);
    if (pInit.IsErr()) {
        return pInit;
    }
    // Dry-record into Painter2D to enforce Wave 9 fail-closed validation BEFORE mutating the queue.
    render::geometry::GeometryRejectInfo reject{};
    Result<void> rec = RecordProceduralOverlayIntoPainter(coord->proceduralPainter, entry, &reject);
    coord->proceduralPainter.Cancel();
    if (rec.IsErr()) {
        return rec;
    }
    if (coord->proceduralOverlays.Size() == coord->proceduralOverlays.Capacity()) {
        const size_t nextCap =
            coord->proceduralOverlays.Capacity() == 0u ? 16u : coord->proceduralOverlays.Capacity() * 2u;
        if (!coord->proceduralOverlays.Reserve(nextCap > kMaxProceduralOverlays ? kMaxProceduralOverlays : nextCap)) {
            return MakeRuntimeError(ErrorCode::OutOfMemory, "procedural overlay queue reserve failed", 186u);
        }
    }
    ProceduralOverlayEntry stamped = entry;
    stamped.contentHash = HashProceduralOverlayEntry(entry);
    uint32_t instGen = coord->nextOverlayInstanceGen++;
    if (instGen == 0u) {
        instGen = coord->nextOverlayInstanceGen++;
    }
    stamped.instanceGeneration = instGen;
    if (!coord->proceduralOverlays.TryPushBack(stamped)) {
        return MakeRuntimeError(ErrorCode::OutOfMemory, "procedural overlay queue push failed", 187u);
    }
    coord->proceduralOverlayWorldKey = impl.activeWorldKey;
    return Result<void>::Success();
}

[[nodiscard]] Result<void> SubmitCapturedSegmentsToGraphics2D(
    const render::geometry::MemoryGeometrySink& capture, render::Graphics2D& graphics,
    const render::geometry::GeometrySubmitMeta& meta, render::geometry::GeometryRejectInfo* outReject) noexcept {
    const Span<const render::geometry::RecordedGeometrySegment> segs = capture.Segments();
    if (segs.IsEmpty()) {
        return Result<void>::Success();
    }
    const Span<const render::Vertex2D> allVerts = capture.Vertices();
    const Span<const uint16_t> allIdx16 = capture.Indices16();
    const Span<const uint32_t> allIdx32 = capture.Indices32();

    render::geometry::GeometryReservationRequest req{};
    req.segmentCount = static_cast<uint32_t>(segs.Size());
    req.deviceGeneration = meta.deviceGeneration;
    req.targetLeaseToken = meta.targetLeaseToken;
    for (size_t s = 0u; s < segs.Size(); ++s) {
        const render::geometry::RecordedGeometrySegment& seg = segs[s];
        uint64_t bytes = 0u;
        if (!render::geometry::ComputeMeshPayloadBytes(seg.vertexCount, seg.indexCount, seg.indexFormat, bytes) ||
            !render::geometry::CheckAddU64(req.totalVertices, seg.vertexCount, req.totalVertices) ||
            !render::geometry::CheckAddU64(seg.indexFormat == rhi::IndexFormat::Uint16 ? req.totalIndices16
                                                                                       : req.totalIndices32,
                                           seg.indexCount,
                                           seg.indexFormat == rhi::IndexFormat::Uint16 ? req.totalIndices16
                                                                                       : req.totalIndices32) ||
            !render::geometry::CheckAddU64(req.totalPayloadBytes, bytes, req.totalPayloadBytes)) {
            return MakeRuntimeError(ErrorCode::SizeOverflow, "procedural overlay payload overflow", 188u);
        }
    }

    render::geometry::Graphics2DGeometrySink sink(graphics);
    const Result<uint64_t> tokRes = sink.BeginAtomicReservation(req, outReject);
    if (tokRes.IsErr()) {
        return tokRes.GetError();
    }
    const uint64_t token = tokRes.Value();
    for (size_t s = 0u; s < segs.Size(); ++s) {
        const render::geometry::RecordedGeometrySegment& seg = segs[s];
        render::geometry::GeometrySegmentView view{};
        view.vertices = Span<const render::Vertex2D>(allVerts.Data() + seg.firstVertex, seg.vertexCount);
        if (seg.indexFormat == rhi::IndexFormat::Uint16) {
            view.indices16 = Span<const uint16_t>(allIdx16.Data() + seg.firstIndex, seg.indexCount);
        } else {
            view.indices32 = Span<const uint32_t>(allIdx32.Data() + seg.firstIndex, seg.indexCount);
        }
        view.indexFormat = seg.indexFormat;
        view.bounds = seg.bounds;
        view.meta = meta;
        view.segmentOrdinal = static_cast<uint32_t>(s);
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
    return Result<void>::Success();
}

[[nodiscard]] Result<void> EmitProceduralOverlaysForCanvas(OffscreenCoordinator& coord, Runtime2DAppImpl& impl,
                                                           render::Graphics2D& graphics, bool screenSpace,
                                                           render::geometry::PainterStats& outStats) noexcept {
    outStats = render::geometry::PainterStats{};
    if (coord.proceduralOverlays.IsEmpty()) {
        return Result<void>::Success();
    }
    bool hasAny = false;
    for (size_t i = 0u; i < coord.proceduralOverlays.Size(); ++i) {
        if (coord.proceduralOverlays[i].screenSpace == screenSpace) {
            hasAny = true;
            break;
        }
    }
    if (!hasAny) {
        return Result<void>::Success();
    }
    Result<void> pInit = EnsureCoordinatorPainterReady(coord);
    if (pInit.IsErr()) {
        return pInit;
    }

    const uint32_t deviceGen = impl.renderer.DeviceGeneration();
    coord.ClearProceduralCacheEntries(deviceGen);

    const render::Graphics2DWatermark wm = graphics.CaptureWatermark();
    Result<void> act = impl.composer.ActivateCanvas(graphics, screenSpace ? kScreenCanvasId : kWorldCanvasId);
    if (act.IsErr()) {
        graphics.RollbackToWatermark(wm);
        return act;
    }

    const float effDpr = impl.dpr > 0.0f ? impl.dpr : 1.0f;
    const uint32_t dprMilli = static_cast<uint32_t>(effDpr * 1000.0f + 0.5f);
    bool hasBounds = false;
    for (size_t i = 0u; i < coord.proceduralOverlays.Size(); ++i) {
        const ProceduralOverlayEntry& entry = coord.proceduralOverlays[i];
        if (entry.screenSpace != screenSpace) {
            continue;
        }
        rhi::TextureHandle tex = impl.renderer.WhiteTexture();
        if (entry.textureAssetId != 0u) {
            tex = impl.ResolveSpriteTexture(entry.textureAssetId);
            if (!tex.IsValid()) {
                graphics.RollbackToWatermark(wm);
                return MakeRuntimeError(ErrorCode::NotFound, "procedural overlay texture unavailable during extract",
                                        static_cast<uint32_t>(i + 1u));
            }
        }

        const bool usesPremul =
            entry.kind == ProceduralOverlayKind::RoundedRectAA ||
            entry.kind == ProceduralOverlayKind::StrokeRoundedRectAA ||
            ((entry.kind == ProceduralOverlayKind::AnnularSector ||
              entry.kind == ProceduralOverlayKind::RadialCooldown) &&
             (entry.fillStyle.premultipliedColor || entry.fillStyle.aaMode == render::geometry::AAMode2D::Fringe1Px)) ||
            ((entry.kind == ProceduralOverlayKind::CubicBezier ||
              entry.kind == ProceduralOverlayKind::DashedPolyline) &&
             entry.strokeStyle.aaMode == render::geometry::AAMode2D::Fringe1Px);

        render::geometry::GeometrySubmitMeta meta{};
        meta.texture = tex;
        meta.sampler = entry.linearSampler ? impl.renderer.LinearSampler() : impl.renderer.NearestSampler();
        meta.pipeline = usesPremul ? impl.renderer.MeshPremulPipeline() : impl.renderer.MeshAlphaPipeline();
        meta.blendMode = static_cast<uint8_t>(usesPremul ? render::BlendMode2D::PremultipliedAlpha
                                                         : render::BlendMode2D::Alpha);
        meta.sortingLayer = entry.sortingLayer;
        meta.zIndex = entry.zIndex;
        meta.zDepth = entry.zDepth;
        meta.explicitStableOrder =
            (screenSpace ? UINT64_C(900000) : UINT64_C(700000)) + static_cast<uint64_t>(i) * 16u;
        meta.deviceGeneration = deviceGen;
        meta.targetLeaseToken = impl.activeWorldKey;

        render::geometry::AAMode2D keyAA = render::geometry::AAMode2D::None;
        uint64_t keyStyleVer = 1u;
        if (entry.kind == ProceduralOverlayKind::RoundedRectAA ||
            entry.kind == ProceduralOverlayKind::StrokeRoundedRectAA) {
            keyAA = render::geometry::AAMode2D::Fringe1Px;
            keyStyleVer = entry.kind == ProceduralOverlayKind::RoundedRectAA ? entry.fillStyle.styleVersion
                                                                             : entry.strokeStyle.styleVersion;
        } else if (entry.kind == ProceduralOverlayKind::AnnularSector ||
                   entry.kind == ProceduralOverlayKind::RadialCooldown) {
            keyAA = entry.fillStyle.aaMode;
            keyStyleVer = entry.fillStyle.styleVersion;
        } else if (entry.kind == ProceduralOverlayKind::CubicBezier ||
                   entry.kind == ProceduralOverlayKind::DashedPolyline) {
            keyAA = entry.strokeStyle.aaMode;
            keyStyleVer = entry.strokeStyle.styleVersion;
        }

        render::geometry::GeometryCacheKey cacheKey{};
        cacheKey.sourceVersion = entry.contentHash;
        cacheKey.styleVersion = keyStyleVer;
        cacheKey.transformHash = render::geometry::HashTransform2D(entry.transform);
        cacheKey.targetWidthPx = impl.width;
        cacheKey.targetHeightPx = impl.height;
        cacheKey.dprMilli = dprMilli;
        cacheKey.toleranceMicroPx = 250000u;
        cacheKey.aaMode = keyAA;
        cacheKey.deviceGeneration = deviceGen;
        cacheKey.instanceGeneration = entry.instanceGeneration;

        render::geometry::GeometryRejectInfo reject{};
        const render::geometry::GeometryCache2D::Entry* cached =
            coord.proceduralCache.Find(cacheKey, impl.activeWorldKey, deviceGen);
        if (cached != nullptr && i < kMaxProceduralOverlays && coord.cachedOverlayMeta[i].valid &&
            coord.cachedOverlayMeta[i].instanceGeneration == entry.instanceGeneration) {
            const CachedProceduralOverlayMeta& cmeta = coord.cachedOverlayMeta[i];
            render::geometry::GeometryReservationRequest req{};
            req.segmentCount = 1u;
            req.totalVertices = cached->vertexCount;
            if (cmeta.indexFormat == rhi::IndexFormat::Uint16) {
                req.totalIndices16 = cached->indexCount;
            } else {
                req.totalIndices32 = cached->indexCount;
            }
            uint64_t payloadBytes = 0u;
            if (!render::geometry::ComputeMeshPayloadBytes(cached->vertexCount, cached->indexCount, cmeta.indexFormat,
                                                           payloadBytes)) {
                graphics.RollbackToWatermark(wm);
                return MakeRuntimeError(ErrorCode::SizeOverflow, "cached procedural overlay payload overflow", 188u);
            }
            req.totalPayloadBytes = payloadBytes;
            req.deviceGeneration = deviceGen;
            req.targetLeaseToken = impl.activeWorldKey;

            render::geometry::Graphics2DGeometrySink sink(graphics);
            const Result<uint64_t> tokRes = sink.BeginAtomicReservation(req, &reject);
            if (tokRes.IsErr()) {
                graphics.RollbackToWatermark(wm);
                return tokRes.GetError();
            }
            const uint64_t token = tokRes.Value();
            render::geometry::GeometrySegmentView view{};
            view.vertices =
                Span<const render::Vertex2D>(coord.cachedOverlayVerts.Data() + cached->firstVertex, cached->vertexCount);
            if (cmeta.indexFormat == rhi::IndexFormat::Uint16) {
                view.indices16 =
                    Span<const uint16_t>(coord.cachedOverlayIdx16.Data() + cached->firstIndex, cached->indexCount);
            } else {
                view.indices32 =
                    Span<const uint32_t>(coord.cachedOverlayIdx32.Data() + cached->firstIndex, cached->indexCount);
            }
            view.indexFormat = cmeta.indexFormat;
            view.bounds = cached->bounds;
            view.meta = meta;
            view.segmentOrdinal = 0u;
            const Result<void> wr = sink.WriteReservedSegment(token, view);
            if (wr.IsErr()) {
                sink.CancelReservation(token);
                graphics.RollbackToWatermark(wm);
                return wr;
            }
            const Result<void> cm = sink.CommitReservation(token);
            if (cm.IsErr()) {
                sink.CancelReservation(token);
                graphics.RollbackToWatermark(wm);
                return cm;
            }
            AccumulatePainterStats(outStats, cmeta.stats, hasBounds);
            continue;
        }

        // Cache miss: tessellate into reusable capture sink (0 steady-state allocs), forward atomically, and cache.
        coord.proceduralPainter.SetTargetLease(impl.activeWorldKey, deviceGen);
        Result<void> rec = RecordProceduralOverlayIntoPainter(coord.proceduralPainter, entry, &reject);
        if (rec.IsErr()) {
            coord.proceduralPainter.Cancel();
            graphics.RollbackToWatermark(wm);
            return rec;
        }
        if (coord.proceduralPainter.RecordedCommandCount() == 0u) {
            continue;
        }

        coord.overlayCaptureSink.ResetFrame();
        Result<render::geometry::PainterStats> sub =
            coord.proceduralPainter.Submit(coord.overlayCaptureSink, meta, render::geometry::GeometryBatchLimits{},
                                           &reject);
        if (sub.IsErr()) {
            coord.proceduralPainter.Cancel();
            graphics.RollbackToWatermark(wm);
            return sub.GetError();
        }
        const Result<void> forwarded =
            SubmitCapturedSegmentsToGraphics2D(coord.overlayCaptureSink, graphics, meta, &reject);
        if (forwarded.IsErr()) {
            graphics.RollbackToWatermark(wm);
            return forwarded;
        }

        // Populate GeometryCache2D for single-segment meshes (all 7 procedural game shapes in steady state).
        if (coord.overlayCaptureSink.Segments().Size() == 1u && i < kMaxProceduralOverlays) {
            const render::geometry::RecordedGeometrySegment& seg = coord.overlayCaptureSink.Segments()[0];
            if (coord.proceduralCache.LiveCount() >= coord.proceduralCache.Capacity()) {
                coord.ClearProceduralCacheEntries();
            }
            const bool is16 = (seg.indexFormat == rhi::IndexFormat::Uint16);
            const bool spaceOk = EnsureOverlayBufferSpace(coord.cachedOverlayVerts, seg.vertexCount) &&
                                 (is16 ? EnsureOverlayBufferSpace(coord.cachedOverlayIdx16, seg.indexCount)
                                       : EnsureOverlayBufferSpace(coord.cachedOverlayIdx32, seg.indexCount));
            if (spaceOk) {
                const uint32_t firstV = static_cast<uint32_t>(coord.cachedOverlayVerts.Size());
                const uint32_t firstI = static_cast<uint32_t>(is16 ? coord.cachedOverlayIdx16.Size()
                                                                   : coord.cachedOverlayIdx32.Size());
                const Span<const render::Vertex2D> srcV = coord.overlayCaptureSink.Vertices();
                for (uint32_t k = 0u; k < seg.vertexCount; ++k) {
                    (void)coord.cachedOverlayVerts.TryPushBack(srcV[seg.firstVertex + k]);
                }
                if (is16) {
                    const Span<const uint16_t> srcI = coord.overlayCaptureSink.Indices16();
                    for (uint32_t k = 0u; k < seg.indexCount; ++k) {
                        (void)coord.cachedOverlayIdx16.TryPushBack(srcI[seg.firstIndex + k]);
                    }
                } else {
                    const Span<const uint32_t> srcI = coord.overlayCaptureSink.Indices32();
                    for (uint32_t k = 0u; k < seg.indexCount; ++k) {
                        (void)coord.cachedOverlayIdx32.TryPushBack(srcI[seg.firstIndex + k]);
                    }
                }
                render::geometry::GeometryCache2D::Entry ce{};
                ce.key = cacheKey;
                ce.targetLeaseToken = impl.activeWorldKey;
                ce.vertexCount = seg.vertexCount;
                ce.indexCount = seg.indexCount;
                ce.firstVertex = firstV;
                ce.firstIndex = firstI;
                ce.bounds = seg.bounds;
                if (coord.proceduralCache.Insert(ce).IsOk()) {
                    coord.cachedOverlayMeta[i].indexFormat = seg.indexFormat;
                    coord.cachedOverlayMeta[i].stats = sub.Value();
                    coord.cachedOverlayMeta[i].instanceGeneration = entry.instanceGeneration;
                    coord.cachedOverlayMeta[i].valid = true;
                }
            }
        }

        AccumulatePainterStats(outStats, sub.Value(), hasBounds);
    }
    return Result<void>::Success();
}

} // namespace

namespace internal {

Runtime2DAppImpl* LookupRuntimeImplByRenderer(const Renderer2D* key) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(key);
    return coord != nullptr ? coord->impl : nullptr;
}

} // namespace internal

// Claim physical capacity before creating a texture or submitting an initial clear.
// A released image may already have a cached backing. Move that ownership exactly
// once after evictions succeed. Never take a still-published or in-flight image.
Result<rhi::TextureHandle> Runtime2DAppImpl::ReserveInitialOffscreenBacking(
    rhi::IDevice& targetDevice, WorldKey world, targets::LogicalTargetHandle handle, uint64_t attempt) noexcept {
    if (!livePresentation.bundle) return MakeRuntimeError(ErrorCode::InvalidState, "presentation unavailable", 118u);
    auto& b = *livePresentation.bundle;
    const auto ready = CheckUnpublishedOffscreenTexture(b, targetDevice);
    if (!ready) return ready.GetError();
    auto* coord = FindCoordinatorByImpl(this);
    if (coord) PollOffscreenBackings(*coord, b, targetDevice);
    const auto begin = b.renderTexturePool.BeginCandidateWrite(world, handle, attempt, nullptr, &b.targetFences);
    if (begin.IsErr()) return begin.GetError();
    if (!coord) return rhi::TextureHandle{};

    const auto cancel = [&](Error error) noexcept -> Result<rhi::TextureHandle> {
        (void)b.renderTexturePool.PublishCandidate(world, handle, attempt, {}, false, &b.targetFences);
        return error;
    };
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    if (coord->failRebuildOrdinalForTest != UINT32_MAX) {
        uint32_t ordinal = 0u;
        for (size_t i = 0u; i < b.offscreenTargets.Size(); ++i) {
            const auto& rec = b.offscreenTargets[i];
            if (!rec.active || !rec.handle.IsValid()) continue;
            if (rec.handle.slot == handle.slot && coord->failRebuildOrdinalForTest == ordinal) {
                coord->failRebuildOrdinalForTest = UINT32_MAX;
                return cancel(MakeRuntimeError(ErrorCode::OutOfMemory, "injected offscreen target rebuild failure",
                                               handle.slot));
            }
            ++ordinal;
        }
    }
#endif
    const auto released = ReleaseEvictedBackings(*coord, b, targetDevice);
    if (!released) return cancel(released.GetError());
    for (auto& slot : coord->backings) {
        if (slot.allocation != begin.Value().physicalAllocId || !slot.texture.IsValid()) continue;
        const auto texture = slot.texture;
        renderer.InvalidateExternalTextureView(texture);
        // Initial clear takes ownership. On failure the RHI retires the image,
        // but another view may keep it alive after the pool returns its bytes.
        // Keep the reference until publication or confirmed reclamation.
        slot.transferred = true;
        return texture;
    }
    return rhi::TextureHandle{};
}

void Runtime2DAppImpl::CommitInitialOffscreenBacking(rhi::TextureHandle reused) noexcept {
    if (!reused.IsValid()) return;
    auto* coord = FindCoordinatorByImpl(this);
    if (!coord) return;
    for (auto& slot : coord->backings) {
        if (slot.transferred && slot.texture == reused) {
            slot = {};
            return;
        }
    }
}

Result<void> Runtime2DAppImpl::PrepareOffscreenRetirement() noexcept {
    auto* coord = FindCoordinatorByImpl(this);
    if (coord && coord->candidateCount) {
        return MakeRuntimeError(ErrorCode::InvalidState, "offscreen submission pending", 84u);
    }
    if (!device || device->IsLost()) return {};
    // Published textures and cached backings can each have an outstanding
    // writer or reader. Only drain the device if one of those uses is pending.
    const auto pending = [&](rhi::SubmissionToken token) noexcept {
        return token.IsValid() && token.epoch == device->GetEpoch() && !device->IsComplete(token);
    };
    const auto& targets = livePresentation.bundle->offscreenTargets;
    for (size_t i = 0u; i < targets.Size(); ++i) {
        if (targets[i].active && pending(targets[i].gpuLastUse)) return device->WaitIdle();
    }
    if (coord) {
        for (const auto& backing : coord->backings) {
            if (pending(backing.lastUse)) return device->WaitIdle();
        }
    }
    return {};
}

void Runtime2DAppImpl::RetireOffscreenWorldNoFail(WorldKey world) noexcept {
    auto& b = *livePresentation.bundle;
    const uint32_t epoch = b.renderTexturePool.CurrentDeviceEpoch();
    const auto retire = [&](rhi::TextureHandle texture, rhi::SubmissionToken token) noexcept {
        if (!texture.IsValid() || !device || device->IsLost()) return;
        if (token.IsValid() && token.epoch == device->GetEpoch()) {
            b.targetFences.MarkQueueCompleted(epoch, 0u, token.value);
        }
        renderer.InvalidateExternalTextureView(texture);
    };
    b.renderTexturePool.DestroyWorld(world);
    for (size_t i = 0u; i < b.offscreenTargets.Size(); ++i) {
        auto& rec = b.offscreenTargets[i];
        if (!rec.active) continue;
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        b.uiBridge.DestroyTarget(rec.handle.slot);
#endif
        retire(rec.gpuTexture, rec.gpuLastUse);
        if (rec.gpuTexture.IsValid() && device && !device->IsLost()) {
            (void)device->RetireOffscreenTexture(rec.gpuTexture);
        }
        rec = {};
    }
    if (auto* coord = FindCoordinatorByImpl(this)) {
        for (const auto& backing : coord->backings) retire(backing.texture, backing.lastUse);
        coord->RetireWorld();
    }
    b.renderTexturePool.PollCompletions(b.targetFences);
}

namespace {

// Validate both screen projections before changing any live surface. The
// runtime owns the primary viewport. Registration is an initialization step.
Result<void> PrepareRuntimeSurface(camera::ScreenAdapter& screen, camera::Camera2DSystem& cameras,
                                   const camera::SurfaceMetrics& metrics, camera::SafeAreaPolicy policy,
                                   camera::ScaleMode scaleMode, float maxDpr, bool initialize) noexcept {
    camera::ScreenAdapterConfig config{};
    config.designWidth = static_cast<float>(metrics.logicalWidth);
    config.designHeight = static_cast<float>(metrics.logicalHeight);
    config.scaleMode = scaleMode;
    config.safePolicy = policy;
    config.maxDpr = maxDpr > 0.0f ? maxDpr : 2.0f;
    config.renderScale = 1.0f;
    const camera::NormalizedViewport fullViewport{};
    Result<void> result = screen.CommitSurface(metrics, config, fullViewport);
    if (result.IsOk() && initialize && !cameras.HasViewport(kPrimaryViewportId)) {
        result = cameras.RegisterViewport(kPrimaryViewportId, config, fullViewport);
    }
    if (result.IsOk()) {
        result = cameras.CommitViewport(kPrimaryViewportId, metrics, config, fullViewport);
    }
    return result;
}

} // namespace

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
Result<void> Runtime2DAppImpl::ApplyUiViewport(const camera::ScreenAdapter& adapter) noexcept {
    const auto& metrics = adapter.CommittedMetrics();
    const auto& bounds = adapter.Layout().uiSafeLogicalRect;
    // Keep host pointer coordinates. Apply the safe origin exactly once, in
    // RmlUi's layout, and only admit whole pixels inside the safe rectangle.
    const double left = ceil(static_cast<double>(bounds.position.x));
    const double top = ceil(static_cast<double>(bounds.position.y));
    const double right = floor(static_cast<double>(bounds.End().x));
    const double bottom = floor(static_cast<double>(bounds.End().y));
    if (metrics.logicalWidth > INT32_MAX || metrics.logicalHeight > INT32_MAX ||
        !(left >= 0.0 && top >= 0.0 && left < right && top < bottom &&
          right <= metrics.logicalWidth && bottom <= metrics.logicalHeight)) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "surface has no valid UI viewport", 34u);
    }
    const ui::UiRectI rect{static_cast<int32_t>(left), static_cast<int32_t>(top),
                           static_cast<int32_t>(right - left), static_cast<int32_t>(bottom - top)};
    return uiSystem.SetContextViewport(uiCtx, static_cast<int32_t>(metrics.logicalWidth),
                                       static_cast<int32_t>(metrics.logicalHeight), metrics.rawDpr, rect);
}
#endif

Result<void> Runtime2DAppImpl::ConfigureScreenAdapter() noexcept {
    RegisterPresentationHost();
    if (OffscreenCoordinator* coord = EnsureCoordinatorRegistered(*this); coord != nullptr && renderer.IsInitialized()) {
        renderer.SetScreenCanvasId(kScreenCanvasId);
        renderer.SetRuntimeAppLifecycleHooks(coord, &OnCoordinatorDeviceRebound, &OnCoordinatorDeviceLost,
                                             &OnCoordinatorShutdown);
    }
    camera::SurfaceMetrics metrics{};
    metrics.logicalWidth = width;
    metrics.logicalHeight = height;
    metrics.rawDpr = dpr > 0.0f ? dpr : 1.0f;
    metrics.safeArea = safeAreaInsets;
    Result<void> result = PrepareRuntimeSurface(screenAdapter, camera, metrics, safeAreaPolicy, scaleMode, maxDpr, true);
    if (result.IsOk() && input.IsInitialized()) {
        result = input.SetSurface(screenAdapter);
    }
    return result;
}

void Runtime2DAppImpl::StageUpdate(float dt) noexcept {
    const FrameTimeView ft = kernel ? kernel->CurrentFrameTime()
                                    : FrameTimeView{fixedDt, dt, dt, 1.0f};
    const bool worldPaused = hostServices && hostServices->Paused();
    const bool hostBlocked = hostServices && hostServices->lifecycle.HostBlocked();
    // StepFixedTicks presents the exact committed tick. Only frames driven by
    // elapsed time interpolate between the two fixed simulation snapshots.
    const float clampedAlpha = presentingExplicitTick ? 1.0f : fminf(1.0f, fmaxf(0.0f, ft.interpolationAlpha));

    // K-D5: Advance live presentation clocks first so WorldClockController's 4-domain state
    // (manualPaused, hostBlocked, host-resume foreground baseline reset) and kernel's FrameTimeView
    // (timeScale, hitstopActive, fixed-step suppression) produce strictly separated domain deltas
    // shared across lastClockState, Camera2D, UI, Tween, Spine, VFX, and UiPresentationBridge.
    lastClockState.fixedDt = ft.fixedDt > 0.0 ? ft.fixedDt : fixedDt;
    lastClockState.visualDt = (worldPaused || hostBlocked || ft.hitstopActive || !(ft.visualDt > 0.0f)) ? 0.0f
                                                                                                         : ft.visualDt;
    lastClockState.uiUnscaledDt = (hostBlocked || !(ft.uiUnscaledDt > 0.0f)) ? 0.0f : ft.uiUnscaledDt;
    lastClockState.interpolationAlpha = clampedAlpha;

    if (livePresentation.bundle) {
        AdvanceLivePresentationFrame(ft, worldPaused, hostBlocked);
    }

    if (worldPaused && input.IsInitialized()) {
        (void)input.PumpOnly();
    }

    (void)camera.StepVisualFrame(kPrimaryViewportId, clampedAlpha, lastClockState.visualDt);

    if (uiRefreshPendingAfterCommit) {
        uiRefreshPendingAfterCommit = false;
        (void)RefreshLocalizedHudStrings();
    }

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (uiEnabled && uiSystem.IsInitialized()) {
        if (hostServices && hostServices->lifecycle.ManualPaused() && !hostBlocked) {
            DrainPausedHudActions();
        }
        // UI ticks strictly on reconciled uiUnscaledDt (flows during manual pause/hitstop, 0 during host block & host-resume baseline frame).
        if (uiWindowStack.IsInitialized()) {
            (void)uiWindowStack.Update(static_cast<double>(lastClockState.uiUnscaledDt));
        } else if (uiCtx.IsValid()) {
            (void)uiSystem.UpdateContext(uiCtx, static_cast<double>(lastClockState.uiUnscaledDt));
        }
    }
#endif
}

namespace {
// The timeline is per play. It is sampled once per presentation update, never
// per viewport. The candidate retains all unfinished and overdue segments.
[[nodiscard]] Result<void> CommitLiveVfxPath(LiveVfxSlot& slot, vfx::VfxAnchorPath& candidate,
                                              uint32_t steps) noexcept {
    const uint64_t consumed = steps * vfx::VfxAnchorPath::kStep;
    if (candidate.Pending() < consumed) {
        return MakeRuntimeError(ErrorCode::InvalidState, "VFX path too short");
    }
    if (steps) {
        const Vec2 committed = candidate.Sample(consumed);
        if (slot.gpu.Active()) {
            if (slot.gpuLocal) {
                slot.gpu.SetOrigin(committed);
            } else if (slot.gpuBirthRemaining) {
                // World particles stay where they were born. Only the emitter
                // anchor continues following the host for diagnostic queries.
                if (slot.gpuBirthRemaining <= consumed) {
                    slot.gpu.SetOrigin(candidate.Sample(slot.gpuBirthRemaining));
                    slot.gpuBirthRemaining = 0u;
                } else {
                    slot.gpuBirthRemaining -= consumed;
                }
            }
            slot.gpu.Advance(steps);
        } else {
            const auto advanced = slot.instance.AdvanceAlongPath(steps, candidate);
            if (!advanced) return advanced.GetError();
        }
        slot.sampledAnchor = committed;
        candidate.Consume(consumed);
    }
    return {};
}

// This transaction uses only time and endpoints committed on previous frames.
// A rejected sample cannot release an anchor, change its endpoint or accrue time.
void DrainAcceptedVfxBacklog(LivePresentationBundle& b, LiveVfxSlot& slot) noexcept {
    if (!slot.anchorPath || slot.anchorPath->Pending() != slot.clock.pending) return;
    const auto due = slot.clock.pending / vfx::VfxAnchorPath::kStep;
    const auto steps = due > slot.clock.kMaxStepsPerFrame ? slot.clock.kMaxStepsPerFrame
                                                         : static_cast<uint32_t>(due);
    if (steps == 0u) return;
    const auto advanced = CommitLiveVfxPath(slot, *slot.anchorPath, steps);
    if (!advanced) {
        b.lastVfxAdvanceError = advanced.Code();
        return;
    }
    slot.clock.pending = slot.anchorPath->Pending();
    b.acceptedVfxLocalSteps += steps;
    b.backlogOnlyVfxLocalSteps += steps;
}

[[nodiscard]] Result<void> AdvanceLiveVfxSlot(LivePresentationBundle& b, LiveVfxSlot& slot, uint32_t steps,
                                               uint64_t elapsedUnits, bool& inputFull) noexcept {
    inputFull = false;
    if (!slot.anchorPath) {
        if (steps == 0u) return {};
        if (!slot.gpu.Active()) return slot.instance.AdvanceSteps(steps, {});
        slot.gpu.Advance(steps);
        return {};
    }
    auto candidate = *slot.anchorPath;
    bool unbind = false;
    Vec2 endpoint = candidate.End();
    if (slot.anchorUuid.Valid()) {
        const auto sample = SampleLiveVfxAnchor(b, slot);
        if (sample) {
            endpoint = sample.Value();
        } else if (sample.Code() == ErrorCode::InvalidHandle || sample.Code() == ErrorCode::NotFound) {
            unbind = true;
        } else {
            return sample.GetError();
        }
    }
    if (candidate.Pending() != slot.clock.pending) {
        return MakeRuntimeError(ErrorCode::InvalidState, "VFX clock and anchor path differ");
    }
    const auto appended = candidate.Append(elapsedUnits, endpoint, steps * vfx::VfxAnchorPath::kStep);
    if (!appended) {
        inputFull = appended.Code() == ErrorCode::OutOfCapacity;
        return appended.GetError();
    }
    const auto advanced = CommitLiveVfxPath(slot, candidate, steps);
    if (!advanced) return advanced.GetError();
    if (unbind) slot.anchorUuid = {};
    *slot.anchorPath = candidate;
    return {};
}
} // namespace

void Runtime2DAppImpl::AdvanceLivePresentationFrame(const FrameTimeView& ft, bool worldPaused,
                                                    bool hostBlocked) noexcept {
    if (!livePresentation.bundle) {
        return;
    }
    auto& b = *livePresentation.bundle;
    const bool manualPaused = hostServices && hostServices->lifecycle.ManualPaused();
    b.clockController.SetManualPaused(manualPaused);
    b.clockController.SetHostBlocked(hostBlocked);

    const bool redrawOnly = (ft.visualDt <= 0.0f && ft.uiUnscaledDt <= 0.0f);
    if (redrawOnly) {
        (void)b.clockController.BeginRedrawOnly();
        ++b.redrawSkippedAdvances;
        lastClockState.visualDt = 0.0f;
        lastClockState.uiUnscaledDt = 0.0f;
        return;
    }

    // K-D5: Feed unscaled foreground frame delta to WorldClockController so P05 host-block/resume
    // baseline-reset rules execute in exact integer units, then reconcile separately with kernel
    // FrameTimeView::visualDt (which already incorporates timeScale, hitstopActive, and pause suppression).
    const double rawFrameDt = static_cast<double>(ft.uiUnscaledDt > 0.0f ? ft.uiUnscaledDt : ft.visualDt);
    (void)b.clockController.BeginRealtimeFrame(rawFrameDt);
    const nova::presentation::time::WorldTimeObservation obs =
        b.clockController.FinishFixedBatchAndEnterUpdate(true);

    const bool uiSuppressed = hostBlocked || (obs.uiUnscaledDeltaUnits <= 0);
    const double effectiveUiSec =
        uiSuppressed ? 0.0 : (ft.uiUnscaledDt > 0.0f ? static_cast<double>(ft.uiUnscaledDt) : 0.0);

    const bool visualSuppressed =
        worldPaused || hostBlocked || ft.hitstopActive || !(ft.visualDt > 0.0f) || (obs.visualDeltaUnits <= 0);
    const double effectiveVisualSec = visualSuppressed ? 0.0 : static_cast<double>(ft.visualDt);

    lastClockState.visualDt = static_cast<float>(effectiveVisualSec);
    lastClockState.uiUnscaledDt = static_cast<float>(effectiveUiSec);

    if (effectiveVisualSec > 0.0) {
        ++b.worldVisualAdvances;
    }
    if (effectiveUiSec > 0.0) {
        ++b.uiUnscaledAdvances;
    }

    tween::StepClock twClock{};
    twClock.sessionId = runtimeSessionId;
    twClock.worldKey = activeWorldKey != 0u ? activeWorldKey : 1u;
    twClock.updateSequence = obs.presentationUpdateSeq;
    twClock.worldPaused = visualSuppressed;
    twClock.uiPaused = uiSuppressed;
    twClock.isRedrawOnly = false;
    (void)tween::CheckedSecondsToNs(effectiveVisualSec, twClock.visualDtNs);
    (void)tween::CheckedSecondsToNs(effectiveUiSec, twClock.uiUnscaledDtNs);
    const tween::StepReport twRep = b.tweenEngine->Step(twClock, b.tweenPropertyBridge, nullptr);
    if (twRep.error.IsOk() && !twRep.skippedDuplicateSequence) {
        ++b.tweenStepsExecuted;
        b.RefreshBoundSprites();
    }

#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    if (b.spineActors && b.presentationScene && !hostBlocked) {
        const auto step = b.spineActors->Advance(*b.presentationScene, obs.presentationUpdateSeq,
                                                static_cast<float>(effectiveVisualSec));
        b.lastSpineAdvance = step.IsErr() ? step.GetError() : Error{};
    }
#endif
    // Local NEF1 time belongs to each play. Reuse the normalized domain deltas
    // above. Paused domains and redraws cannot consume even whole pending steps.
    if (!b.liveVfxSlots.IsEmpty()) {
        for (auto& slot : b.liveVfxSlots.AsSpan()) {
            if (!slot.active) continue;
            const auto dtNs = slot.worldScaled ? twClock.visualDtNs : twClock.uiUnscaledDtNs;
            if (dtNs <= 0) continue;
            uint32_t steps = 0;
            uint64_t nextPending = 0;
            if (!slot.clock.Plan(static_cast<uint64_t>(dtNs), steps, nextPending)) {
                ++b.rejectedVfxAdvances;
                b.lastVfxAdvanceError = ErrorCode::OutOfCapacity;
                if (slot.clock.stepHz != 0u) DrainAcceptedVfxBacklog(b, slot);
                continue;
            }
            bool inputFull = false;
            const auto advanced = AdvanceLiveVfxSlot(b, slot, steps, static_cast<uint64_t>(dtNs) * slot.clock.stepHz,
                                                     inputFull);
            if (!advanced) {
                ++b.rejectedVfxAdvances;
                b.lastVfxAdvanceError = advanced.Code();
                if (inputFull) DrainAcceptedVfxBacklog(b, slot);
                continue;
            }
            b.acceptedVfxLocalSteps += steps;
            slot.clock.pending = nextPending;
        }
        internal::ReclaimInactiveVfxSlots(b);
    }

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (effectiveUiSec > 0.0) {
        b.uiBridge.AdvanceClocks(effectiveUiSec, visualSuppressed);
    }
#endif
}

// Count and texture identity alone do not distinguish two logical steps of a moving effect.
static void HashLiveVfxView(HashBuilder& hash, const LivePresentationBundle& b) noexcept {
    for (const auto& slot : b.liveVfxSlots.AsSpan()) {
        if (!slot.active) continue;
        hash.U64(slot.worldKey);
        hash.U64(slot.instanceId);
        hash.U32(slot.playGeneration);
        hash.U64(slot.assetGuid);
        hash.U8(slot.gpu.Active() ? 1u : 0u);
        hash.U64(slot.gpu.Active() ? slot.gpu.CurrentStep() : slot.instance.CurrentStep());
        if (slot.gpu.Active()) hash.U64(slot.gpu.PreparedTexture().value);
    }
}

#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
#include "presentation/spine/runtime_spine_layers.inl"
#endif

static Result<void> ExtractLiveVfxView(Runtime2DAppImpl& app, render::Graphics2D& graphics,
                                       uint16_t viewportId, uint32_t targetGeneration) noexcept {
    auto& renderer = app.renderer;
    auto& b = *app.livePresentation.bundle;
    const bool primary = viewportId == kPrimaryViewportId;
    uint32_t totalQuads = 0u;
    uint64_t order = 50000u;
    vfx::VfxViewportClipRect clip{};
    clip.enabled = false;
    const uint64_t devGen = renderer.DeviceGeneration();
    for (size_t i = 0u; i < b.liveVfxSlots.Size(); ++i) {
        auto& slot = b.liveVfxSlots.Data()[i];
        if (!slot.active) continue;
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
        if (b.Inserted({}, slot.instanceId, slot.playGeneration)) continue;
#endif
        if (slot.worldKey != (app.activeWorldKey ? app.activeWorldKey : 1u)) {
            return MakeRuntimeError(ErrorCode::StaleLease, "VFX instance belongs to a different world");
        }
        if (slot.gpu.Active()) {
            if (app.deviceLost) return MakeRuntimeError(ErrorCode::DeviceLost, "GPU VFX view unavailable");
            const auto draw = primary
                ? slot.gpu.Draw(graphics, app.liveVfxBackend, order++)
                : slot.gpu.DrawPrepared(graphics, order++, renderer, slot.worldKey, slot.instanceId,
                                        slot.playGeneration);
            if (draw.IsErr()) return draw;
            if (primary) ++b.lastExtractedGpuImages;
            continue;
        }
        if (!slot.instance.IsInitialized() || slot.instance.WorldKey() != slot.worldKey ||
            slot.instance.InstanceId() != slot.instanceId || slot.instance.PlayGeneration() != slot.playGeneration) {
            return MakeRuntimeError(ErrorCode::StaleLease, "CPU VFX instance not ready for this view");
        }
        b.cpuVfxExtractScratch.Clear();
        Result<void> ex = slot.instance.ExtractReadOnly(viewportId, targetGeneration, devGen, clip, app.deviceLost,
                                                        b.cpuVfxExtractScratch);
        if (ex.IsErr()) {
            return ex;
        }
        const Span<const vfx::VfxQuadInstanceCpu> quads = b.cpuVfxExtractScratch.quads.AsSpan();
        for (const auto& view : b.cpuVfxExtractScratch.views.AsSpan()) {
            if (view.kind == vfx::VfxOutputViewKind::Empty) continue;
            if (view.kind == vfx::VfxOutputViewKind::CpuTrail) {
                auto draw = b.trailMesh.Draw(graphics, renderer, b.cpuVfxExtractScratch, view, order++);
                if (draw.IsErr()) return draw;
                if (primary) {
                    ++b.lastExtractedTrails;
                    app.lastVfxRenderStats.trailPointsTraversed += view.elementCount;
                }
                continue;
            }
            if (view.kind != vfx::VfxOutputViewKind::CpuQuad || view.firstElement > quads.Size() ||
                view.elementCount > quads.Size() - view.firstElement) {
                return MakeRuntimeError(ErrorCode::InvalidState, "invalid CPU particle view", view.key.outputRow);
            }
            for (size_t q = 0u; q < view.elementCount; ++q) {
                const vfx::VfxQuadInstanceCpu& qi = quads[view.firstElement + q];
                const Rect2 dstRect(Vec2(qi.worldPos.x - qi.size.x * 0.5f, qi.worldPos.y - qi.size.y * 0.5f),
                                    Vec2(qi.size.x, qi.size.y));
                render::DrawSubmitOptions opts{};
                opts.pipeline = renderer.QuadAlphaPipeline();
                opts.sampler = renderer.NearestSampler();
                opts.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
                opts.sortingLayer = 2;
                opts.zIndex = static_cast<int16_t>(qi.localOrder);
                opts.explicitStableOrder = order++;
                opts.entityStableId = slot.instanceId;
                Result<void> dr = graphics.DrawImage(renderer.ParticleTexture(),
                                                     Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)), dstRect,
                                                     qi.rotationRad, 0.35f, qi.straightRgba, opts);
                if (dr.IsErr()) {
                    return dr;
                }
                ++totalQuads;
            }
        }
    }
    if (primary) b.lastExtractedVfxQuads += totalQuads;
    return Result<void>::Success();
}

// Hash the actual unculled sprite payload once for all world cameras. Segment
// padding and inactive slot storage are deliberately excluded.
static uint64_t HashLiveSpritePlan(const ::nova::presentation::sprites::SpriteFramePlan& plan) noexcept {
    HashBuilder hash;
    hash.U64(plan.segments.Size());
    for (const auto& segment : plan.segments.AsSpan()) {
        hash.U64(segment.pipeline.value);
        hash.U64(segment.sampler.value);
        hash.U32(segment.materialBindingId);
        hash.U32(segment.groupId);
        hash.U8(segment.blendMode);
        hash.I32(segment.sortingLayer);
        hash.I32(segment.orderInLayer);
        hash.U64(segment.firstDrawSeq);
        hash.U8(static_cast<uint8_t>(segment.kind));
        hash.U8(static_cast<uint8_t>(segment.indexFormat));
        hash.U32(segment.firstElement);
        hash.U32(segment.elementCount);
        hash.U32(segment.firstVertex);
        hash.U32(segment.vertexCount);
        hash.U32(segment.textureSlotCount);
        for (uint32_t slot = 0; slot < segment.textureSlotCount; ++slot) {
            hash.U64(segment.textureSlots[slot].value);
        }
    }
    // Instance2D and Vertex2D are packed GPU layouts without padding.
    const auto stream = [&](const auto& data) {
        hash.U64(data.Size());
        if (!data.IsEmpty()) hash.U64(Hash64(data.Data(), data.Size() * sizeof(*data.Data())));
    };
    stream(plan.instances);
    stream(plan.meshVertices);
    stream(plan.meshIndices16);
    stream(plan.meshIndices32);
    return hash.Finish();
}

Result<void> Runtime2DAppImpl::ExtractLivePresentationWorld(const camera::Camera2DSnapshot& /*visualCamera*/) noexcept {
    if (!livePresentation.bundle) {
        return Result<void>::Success();
    }
    auto& b = *livePresentation.bundle;
    b.lastExtractedSpriteSegments = 0u;
    b.lastExtractedSpriteItems = 0u;
    b.lastExtractedVfxQuads = 0u;
    b.lastExtractedTrails = 0u;
    b.lastExtractedGpuImages = 0u;
    Span<const ::nova::presentation::sprites::SpriteDrawRequest> ordinary = b.activeSpriteDraws.AsSpan();

#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    b.lastSpineWorldDraws = 0u;
    b.spineWorldHash = 0u;
    if (b.spineActors && b.presentationScene) {
        if (!b.lastSpineAdvance.IsOk()) return b.lastSpineAdvance;
        b.PruneInsertions();
        b.ordinarySprites.Clear();
        if (!b.insertions.IsEmpty()) {
            // Borrow the ordinary prefix, including empty and unfiltered batches.
            // Only materialize a copy when a later draw crosses an inserted slot.
            size_t prefix = 0u;
            for (size_t i = 0u; i < ordinary.Size(); ++i) {
                if (b.Inserted(b.boundSpritePoses[i].target)) continue;
                if (i == prefix) {
                    ++prefix;
                    continue;
                }
                if (b.ordinarySprites.IsEmpty()) {
                    if (!b.ordinarySprites.Reserve(ordinary.Size() - 1u))
                        return MakeRuntimeError(ErrorCode::OutOfMemory, "cannot filter inserted sprites");
                    for (const auto& draw : ordinary.First(prefix)) {
                        if (!b.ordinarySprites.TryPushBack(draw))
                            return MakeRuntimeError(ErrorCode::OutOfMemory, "cannot stage ordinary sprite");
                    }
                }
                if (!b.ordinarySprites.TryPushBack(ordinary[i]))
                    return MakeRuntimeError(ErrorCode::OutOfMemory, "cannot stage ordinary sprite");
            }
            ordinary = b.ordinarySprites.IsEmpty() ? ordinary.First(prefix) : b.ordinarySprites.AsSpan();
        }
        b.spineActors->SetInterleave(this, &InsertAtSpineSlot);
        // Only the primary pass can dispatch. A hidden actor can still be mirrored by a UI slot.
        for (auto& fx : b.liveVfxSlots.AsSpan()) {
            if (!fx.active || !fx.gpu.Active() || !b.Inserted({}, fx.instanceId, fx.playGeneration)) continue;
            if (deviceLost) return MakeRuntimeError(ErrorCode::DeviceLost, "inserted GPU image unavailable");
            const auto ready = fx.gpu.PrepareImage(liveVfxBackend);
            if (!ready) return ready;
        }
        const auto priorTrailPoints = lastVfxRenderStats.trailPointsTraversed;
        const size_t beforeSpine = graphics.Items().Size();
        const auto drawn = b.spineActors->DrawWorld(*b.presentationScene, graphics,
            internal::MakeSpineDrawState(renderer), renderer.DeviceGeneration());
        if (drawn.IsErr()) {
            // DrawWorld rolls the graphics stream back to its entry watermark.
            // Do not report inserted items that never survived that rollback.
            b.lastExtractedVfxQuads = 0u;
            b.lastExtractedTrails = 0u;
            b.lastExtractedGpuImages = 0u;
            lastVfxRenderStats.trailPointsTraversed = priorTrailPoints;
            return drawn;
        }
        b.lastSpineWorldDraws = static_cast<uint32_t>(graphics.Items().Size() - beforeSpine);
        if (b.lastSpineWorldDraws) {
            HashBuilder hash;
            for (auto i = beforeSpine; i < graphics.Items().Size(); ++i) {
                const auto& item = graphics.Items()[i];
                const auto& mesh = graphics.MeshPayloads()[item.payloadIndex];
                hash.U32(item.groupOrder);
                hash.U32(item.partOrder);
                hash.U64(item.sourceTexture.value);
                hash.U64(item.batchKey.pipeline.value);
                hash.U64(item.batchKey.sampler.value);
                hash.U32(mesh.vertexCount);
                hash.U32(mesh.indexCount);
                hash.U64(Hash64(graphics.MeshVertices().Data() + mesh.firstVertex, mesh.vertexCount * sizeof(render::Vertex2D)));
                hash.U64(Hash64(graphics.MeshIndices16().Data() + mesh.firstIndex, mesh.indexCount * sizeof(uint16_t)));
            }
            b.spineWorldHash = hash.Finish();
        }
    }
#endif
    // 1. Extract P14 SpriteExtractor plan onto WorldCanvas when live sprite draws exist.
    if (!b.activeSpriteDraws.IsEmpty()) {
        nova::presentation::sprites::ViewportExtractionDesc vp{};
        vp.viewportId = kPrimaryViewportId;
        vp.targetId = 1u;
        vp.targetGeneration = 1u;
        vp.deviceEpoch = renderer.DeviceGeneration();
        vp.canvasId = kWorldCanvasId;
        vp.canvasOrder = render::kWorldCanvasDefaultOrder;
        vp.enableCulling = false;

        const nova::presentation::sprites::SpriteBatchSubmitResult exRes =
            b.spriteExtractionScratch.ExtractViewport(
                b.spriteCache, vp, {}, ordinary, {}, allocator, b.spritePlanScratch);
        if (!exRes.IsOk()) {
            return Result<void>::Failure(exRes.error);
        }
        b.lastExtractedSpriteSegments = b.spritePlanScratch.stats.segmentCount;
        b.lastExtractedSpriteItems = static_cast<uint32_t>(b.spritePlanScratch.orderedRecords.Size());
        if (!b.spritePlanScratch.segments.IsEmpty()) {
            Result<void> sub =
                nova::presentation::sprites::SpriteExtractor::SubmitPlanToGraphics2D(b.spritePlanScratch, graphics);
            if (sub.IsErr()) {
                return sub;
            }
        }
    }

    return ExtractLiveVfxView(*this, graphics, kPrimaryViewportId, 1u);
}

void Runtime2DAppImpl::RecordLivePresentationFrameTelemetry(uint64_t extractDurationNs) noexcept {
    if (!livePresentation.bundle || !livePresentation.bundle->qualityController.IsConfigured()) {
        return;
    }
    auto& b = *livePresentation.bundle;
    const uint64_t frameId = b.nextQualityFrameId++;
    const uint64_t devGen = b.qualityController.DeviceGeneration();
    const uint64_t polGen = b.qualityController.PolicyGeneration();

    const double cpuMs = static_cast<double>(extractDurationNs) / 1000000.0;
    nova::presentation::quality::WindowEvaluationResult settled{};
    bool didSettle = false;
    (void)b.qualityController.SubmitFrameCpu(devGen, polGen, frameId, nova::diag::MetricValue::Available(cpuMs),
                                             settled, didSettle);
    if (didSettle) {
        ++b.qualityEvaluatedWindows;
        if (!settled.valid && settled.invalidReason == nova::presentation::quality::WindowInvalidReason::GpuUnavailable) {
            ++b.qualityGpuUnavailableWindows;
        }
    }

    // Honestly report GPU timing unavailable on backends without GPU timestamp queries (never fake 0 ms!).
    didSettle = false;
    settled = nova::presentation::quality::WindowEvaluationResult{};
    (void)b.qualityController.CompleteFrameGpu(
        devGen, polGen, frameId, frameId,
        nova::diag::MetricValue::Unavailable(nova::diag::UnavailableReason::UnsupportedBackend), settled, didSettle);
    if (didSettle) {
        ++b.qualityEvaluatedWindows;
        if (!settled.valid && settled.invalidReason == nova::presentation::quality::WindowInvalidReason::GpuUnavailable) {
            ++b.qualityGpuUnavailableWindows;
        }
    }
}

void Runtime2DAppImpl::DiscardExtractedCandidateFrame() noexcept {
    if (OffscreenCoordinator* coord = FindCoordinatorByImpl(this); coord != nullptr && coord->candidateCount > 0u) {
        AbortBegunOffscreenPoolWrites(*coord, *this);
        RestoreCandidateUiTargets(*coord, *this);
        coord->candidateCount = 0u;
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (extractedUiPresentationPrepared && livePresentation.bundle) {
        livePresentation.bundle->uiBridge.DiscardPreparedFrame();
    }
    extractedUiPresentationPrepared = false;
    extractedUiNovaViewCallbacks = 0u;
    if (extractedUiFrameBegun && uiEnabled && uiSystem.IsInitialized()) {
        uiSystem.NotifyBatchSubmitted({}, true);
        ++totalUiBatchNotifications;
    }
    extractedUiFrameBegun = false;
#else
    extractedUiPresentationPrepared = false;
    extractedUiNovaViewCallbacks = 0u;
    extractedUiFrameBegun = false;
#endif
    extractedFrameReady = false;
    extractedTargetOverride = rhi::TextureViewHandle{};
}

Result<void> Runtime2DAppImpl::StageExtractImpl(rhi::TextureViewHandle targetOverride) noexcept {
    DiscardExtractedCandidateFrame();
    if (deviceLost || device == nullptr || device->IsLost() || renderer.IsDeviceLost()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost; call RebindDevice before extracting frame", 60u));
    }
    if (failNextExtractForTest) {
        failNextExtractForTest = false;
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InternalError, "injected StageExtract failure", 69u));
    }
    SceneWorld* sw = ActiveSceneWorld();
    if (!renderer.IsInitialized() || sw == nullptr) {
        return Result<void>::Success();
    }

    const uint64_t tExtractStartNs = SampleMonotonicNs();

    const camera::Camera2DSnapshot* visualCamera = camera.TryPeekPublishedSnapshot(kPrimaryViewportId);
    if (visualCamera == nullptr) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "missing visual camera for extraction", 62u));
    }
    Result<void> step = composer.BindCameraSnapshot(kWorldCanvasId, *visualCamera);
    if (step.IsErr()) {
        return step;
    }
    // The render pass covers the entire attachment, including any letterbox/safe area.
    // Use the logical host transform so the drawn position is inverse to ScreenToWorld.
    renderer.BindWorldProjection(kWorldCanvasId, composer.FindCanvas(kWorldCanvasId)->projectionToScreen);

    // 1. Visual-interpolated culling via merged ParallelForRange visibility pass.
    Result<uint64_t> visRes = ExecuteVisibilityPass(*sw, camera, camera::CameraSample::InterpolatedVisual, meta.simTick,
                                                    false, visualVisibility, visualVisibilityCount,
                                                    visualVisibilityHash, visualVisibilityStats);
    if (visRes.IsErr()) {
        return visRes.GetError();
    }
    renderer.ApplyJobVisibilityResults(
        Span<const ActorVisibilityResult>(visualVisibility.Data(), visualVisibilityCount), visualVisibilityHash);

    // 2. Begin read-only Graphics2D stream on WorldCanvas (NO hardcoded demo arena backdrop!).
    graphics.BeginFrame();
    renderer.ConfigureGraphics(graphics);
    step = composer.ActivateCanvas(graphics, kWorldCanvasId);
    if (step.IsErr()) {
        return step;
    }

    // 3. Emit all visible SceneWorld entities directly from SceneWorld (supports >= 512 entities,
    //    sub-frame interpolation, rotation, 5 blend modes, Linear/Nearest samplers, SDF rounded rects,
    //    and multi-texture project assets!).
    uint32_t extractedSprites = 0u;
    uint32_t entityOrd = 0u;

    const auto& pool = sw->Entities();
    const uint32_t cap = pool.Capacity();
    for (uint32_t slot = 0u; slot < cap && step.IsOk(); ++slot) {
        const EntityHandle h = pool.At(slot);
        if (!h.IsValid() || !pool.IsAlive(h)) {
            continue;
        }
        const uint32_t visIdx = entityOrd++;
        render::ExtractedSprite2D extractedSprite{};
        if (!render::SceneExtractor2D::ReadSprite(*sw, h, extractedSprite)) {
            continue;
        }
        if (visIdx < visualVisibilityCount && !visualVisibility.Data()[visIdx].visible) {
            continue;
        }
        const Sprite2DComponent* sp = extractedSprite.hasSprite ? &extractedSprite.sprite : nullptr;
        if (visIdx >= frozenVisibilityActors.Size()) {
            continue;
        }
        const VisibilityInput& visual = frozenVisibilityActors.Data()[visIdx];
        Vec2 drawPos{}, drawScale{};
        float drawRot = 0.0f;
        DecomposeTransform2D(visual.world, drawPos, drawRot, drawScale);
        const float drawW = visual.width * fabsf(drawScale.x);
        const float drawH = visual.height * fabsf(drawScale.y);
        const Rect2 dstRect(Vec2(drawPos.x - drawW * 0.5f, drawPos.y - drawH * 0.5f), Vec2(drawW, drawH));

        const SpriteBlendMode2D blend = sp != nullptr ? sp->blend : SpriteBlendMode2D::Alpha;
        const SpriteSamplerMode2D sampMode = sp != nullptr ? sp->sampler : SpriteSamplerMode2D::Nearest;
        const uint32_t colorRgba = sp != nullptr ? sp->colorRgba : 0xFFFFFFFFu;
        const float zDepth = sp != nullptr ? sp->zOrder : 0.0f;

        const uint32_t materialSlotId = sp != nullptr ? sp->materialSlotId : 0u;
        const Result<rhi::RenderPipelineHandle> resolvedPipeline =
            ResolveSpriteMaterialPipeline(this, renderer, blend, materialSlotId, false);
        if (resolvedPipeline.IsErr()) {
            return resolvedPipeline.GetError();
        }

        render::DrawSubmitOptions opts{};
        opts.pipeline = resolvedPipeline.Value();
        opts.sampler = sampMode == SpriteSamplerMode2D::Linear ? renderer.LinearSampler() : renderer.NearestSampler();
        opts.blendMode = ToRenderBlendMode(blend);
        opts.filterMode = sampMode == SpriteSamplerMode2D::Linear ? render::FilterMode2D::Linear
                                                                  : render::FilterMode2D::Nearest;
        opts.materialBindingId = materialSlotId;
        opts.sortingLayer = sp != nullptr ? sp->sortingLayer : 0;
        opts.zIndex = sp != nullptr ? sp->zIndex : static_cast<int16_t>(extractedSprite.kind);
        opts.explicitStableOrder = 100u + static_cast<uint64_t>(visIdx);
        opts.entityStableId = h.raw;
        opts.isOpaque = (blend == SpriteBlendMode2D::Opaque);

        if (sp != nullptr && sp->shape == SpriteShape2D::SdfRect) {
            step = graphics.DrawRoundedRect(dstRect, colorRgba, sp->cornerRadius, drawRot, zDepth, opts);
        } else {
            rhi::TextureHandle tex = renderer.SpriteAtlasTexture();
            if (sp != nullptr && sp->textureAssetId != 0u) {
                const rhi::TextureHandle projTex = ResolveSpriteTexture(sp->textureAssetId);
                if (!projTex.IsValid()) {
                    return Result<void>::Failure(
                        MakeRuntimeError(ErrorCode::NotFound, "project texture unavailable during extraction", visIdx));
                }
                tex = projTex;
            }
            const auto uv = ResolveSpriteUv(sp);
            if (uv.IsErr()) {
                return uv.GetError();
            }
            step = graphics.DrawImage(tex, uv.Value(), dstRect, drawRot, zDepth, colorRgba, opts);
        }
        if (step.IsOk()) {
            ++extractedSprites;
        }
    }
    if (step.IsErr()) {
        return step;
    }
    visibilityReadyForFrame = false;

    // 4. Extract VFX2D quads + trails onto WorldCanvas via VfxOutputResourceSet + viewport coarse culling.
    camera::CameraView2D vfxCamView{};
    bool hasVfxCamView = false;
    if (const camera::Camera2DSnapshot* camSnap = camera.TryPeekPublishedSnapshot(kPrimaryViewportId);
        camSnap != nullptr && camSnap->valid) {
        Result<camera::CameraView2D> cv =
            cameraViewCache.Resolve(camSnap->Token(), camera::CameraSample::InterpolatedVisual);
        if (cv.IsOk() && cv.Value().projection.valid) {
            vfxCamView = cv.Value();
            hasVfxCamView = true;
        }
    }

    VfxCanvasExtractionContext vfxCtx{};
    vfxCtx.graphics = &graphics;
    vfxCtx.composer = &composer;
    vfxCtx.worldCanvasId = kWorldCanvasId;
    vfxCtx.screenCanvasId = kScreenCanvasId;
    vfxCtx.fallbackTexture = renderer.ParticleTexture();
    vfxCtx.fallbackSampler = renderer.NearestSampler();
    vfxCtx.fallbackInstancedPipeline = renderer.QuadAlphaPipeline();
    vfxCtx.fallbackMeshPipeline = renderer.MeshAlphaPipeline();
    vfxCtx.fallbackInstancedPipelines[static_cast<size_t>(vfx::BlendMode::Alpha)] = renderer.QuadAlphaPipeline();
    vfxCtx.fallbackInstancedPipelines[static_cast<size_t>(vfx::BlendMode::Opaque)] = renderer.QuadOpaquePipeline();
    vfxCtx.fallbackInstancedPipelines[static_cast<size_t>(vfx::BlendMode::Additive)] = renderer.QuadAdditivePipeline();
    vfxCtx.fallbackInstancedPipelines[static_cast<size_t>(vfx::BlendMode::PremultipliedAlpha)] = renderer.QuadPremulPipeline();
    vfxCtx.fallbackInstancedPipelines[static_cast<size_t>(vfx::BlendMode::Multiply)] = renderer.QuadMultiplyPipeline();
    vfxCtx.fallbackMeshPipelines[static_cast<size_t>(vfx::BlendMode::Alpha)] = renderer.MeshAlphaPipeline();
    vfxCtx.fallbackMeshPipelines[static_cast<size_t>(vfx::BlendMode::Opaque)] = renderer.MeshOpaquePipeline();
    vfxCtx.fallbackMeshPipelines[static_cast<size_t>(vfx::BlendMode::Additive)] = renderer.MeshAdditivePipeline();
    vfxCtx.fallbackMeshPipelines[static_cast<size_t>(vfx::BlendMode::PremultipliedAlpha)] = renderer.MeshPremulPipeline();
    vfxCtx.fallbackMeshPipelines[static_cast<size_t>(vfx::BlendMode::Multiply)] = renderer.MeshMultiplyPipeline();
    vfxCtx.outputSet = &vfxOutputSet;
    vfxCtx.deviceLost = deviceLost || vfxOutputSet.IsDeviceLost();
    vfxCtx.enableViewportCulling = true;
    if (hasVfxCamView) {
        vfxCtx.worldCameraView = &vfxCamView;
    } else {
        vfxCtx.hasExplicitViewportRect = true;
        vfxCtx.explicitViewportRect =
            Rect2(Vec2(0.0f, 0.0f), Vec2(static_cast<float>(width), static_cast<float>(height)));
    }

    // A second camera reads the same simulation, including effects culled by
    // the primary camera. Keep its projection and output counters independent.
    const auto offscreenVfxBase = vfxCtx;
    HashBuilder worldVfxSignature;
    bool hasWorldVfx = false;
    if (vfxHandle.IsValid() && vfxSystem.IsAlive(vfxHandle)) {
        for (const auto& binding : vfxOutputSet.ActiveBindings()) {
            if (binding.config.canvasTarget != vfx::CanvasTarget::WorldCanvas) continue;
            const auto* particles = vfxSystem.TryGetParticleBuffer(vfxHandle, binding.emitterIndex);
            const auto* trail = vfxSystem.TryGetRibbonTrail(vfxHandle, binding.emitterIndex);
            if ((binding.config.type == vfx::OutputType::CanvasQuad && particles && particles->aliveCount > 0u) ||
                (binding.config.type == vfx::OutputType::CanvasTrail && trail && trail->points.Size() >= 2u)) {
                hasWorldVfx = true;
                worldVfxSignature.U32(binding.emitterIndex);
                worldVfxSignature.U32(binding.outputIndex);
                worldVfxSignature.U8(static_cast<uint8_t>(binding.config.type));
                worldVfxSignature.U64(binding.config.texture.value);
                worldVfxSignature.U64(binding.config.sampler.value);
                worldVfxSignature.U64(binding.config.pipeline.value);
                worldVfxSignature.U32(binding.config.materialBindingId);
            }
        }
    }

    const uint64_t worldVfxHash = worldVfxSignature.Finish();
    vfx::RenderExtractionContext rex{};
    rex.viewportId = kPrimaryViewportId;
    rex.worldKey = activeWorldKey != 0u ? activeWorldKey : 1u;
    rex.renderFrameIndex = meta.simTick;
    rex.userData = &vfxCtx;
    step = vfxSystem.Extract(rex);
    if (step.IsErr()) {
        return step;
    }

    lastVfxRenderStats.outputState = static_cast<VfxOutputState>(static_cast<uint8_t>(vfxOutputSet.State()));
    lastVfxRenderStats.activeDeviceGeneration = vfxOutputSet.ActiveDeviceGeneration();
    lastVfxRenderStats.isMultiEmitterEffect = hasLoadedVfxEffect && loadedVfxEffect.IsValid();
    lastVfxRenderStats.emitterCount =
        lastVfxRenderStats.isMultiEmitterEffect
            ? static_cast<uint32_t>(loadedVfxEffect.Compiled().Emitters().Size())
            : (vfxHandle.IsValid() ? 1u : 0u);
    lastVfxRenderStats.bindingCount = static_cast<uint32_t>(vfxOutputSet.ActiveBindings().Size());
    lastVfxRenderStats.outputsEvaluated = vfxCtx.outputsEvaluated;
    lastVfxRenderStats.outputsCulled = vfxCtx.outputsCulled;
    lastVfxRenderStats.outputsConservativeDrawn = vfxCtx.outputsConservativeDrawn;
    lastVfxRenderStats.outputsSkippedDeviceLost = vfxCtx.outputsSkippedDeviceLost;
    lastVfxRenderStats.particlesTraversed = vfxCtx.particlesTraversed;
    lastVfxRenderStats.trailPointsTraversed = vfxCtx.trailPointsTraversed;
    lastVfxRenderStats.totalUploadBytes = vfxCtx.TotalUploadBytes();
    lastVfxRenderStats.totalEstimatedCoveragePx2 = vfxCtx.TotalEstimatedCoveragePx2();

    // 4b. Extract P23 live presentation world items (SpriteExtractor + NEF1 VfxCpuEffectInstance) onto WorldCanvas.
    step = ExtractLivePresentationWorld(*visualCamera);
    if (step.IsErr()) {
        return step;
    }

    // 4b-ii. Wave 10: Emit world-space Painter2D procedural overlays (AoE telegraphs, Beziers, dashed paths, 9-slice)
    //        through the unified Graphics2D canvas pipeline with zero-step redraw invariance.
    if (OffscreenCoordinator* overlayCoord = FindCoordinatorByImpl(this); overlayCoord != nullptr) {
        if (overlayCoord->proceduralOverlayWorldKey != 0u && overlayCoord->proceduralOverlayWorldKey != activeWorldKey) {
            overlayCoord->ClearProceduralOverlays();
        }
        overlayCoord->lastWorldOverlayStats = {};
        overlayCoord->lastScreenOverlayStats = {};
        overlayCoord->lastCombinedOverlayStats = {};
        step = EmitProceduralOverlaysForCanvas(*overlayCoord, *this, graphics, false,
                                               overlayCoord->lastWorldOverlayStats);
        if (step.IsErr()) {
            DiscardExtractedCandidateFrame();
            return step;
        }
    }

    // 4c. TD-030: Extract per-target dynamic camera-driven offscreen render streams and stage candidate
    //     CameraInverseTokens BEFORE uiBridge.PrepareFrame / uiWindowStack.Render so <nova-view> hit snapshots
    //     stay synchronized with each target's dynamic camera (and roll back atomically on failure).
    if (livePresentation.bundle) {
        OffscreenCoordinator* coord = EnsureCoordinatorRegistered(*this);
        if (coord != nullptr && renderer.IsInitialized()) {
            renderer.SetScreenCanvasId(kScreenCanvasId);
            renderer.SetRuntimeAppLifecycleHooks(coord, &OnCoordinatorDeviceRebound, &OnCoordinatorDeviceLost,
                                                 &OnCoordinatorShutdown);
        }
        if (coord != nullptr) {
            auto& b = *livePresentation.bundle;
            coord->candidateCount = 0u;
            bool polledOffscreen = false;
            bool hashedLiveSprites = false;
            uint64_t liveSpriteHash = 0u;
            const uint64_t surfRev = screenAdapter.MetricsRevision() > 0u ? screenAdapter.MetricsRevision() : 1u;
            const uint32_t curDevGen = renderer.DeviceGeneration();

            for (size_t ti = 0u; ti < b.offscreenTargets.Size() && step.IsOk(); ++ti) {
                const auto& rec = b.offscreenTargets[ti];
                if (!rec.active || !rec.handle.IsValid() || !rec.gpuTexture.IsValid()) {
                    continue;
                }
                OffscreenTargetCameraState* camSt = FindCameraStateBySlot(*coord, rec.handle.slot);
                if (camSt == nullptr || !camSt->configured) {
                    continue;
                }

                // Compute per-target world hash (filtered by kindMask) so moving camera A or entities outside
                // target B's mask never triggers spurious renders on target B.
                // Target slots start at one. Keep the primary viewport (1) distinct
                // across sprite, effect and UI input projections.
                if (rec.handle.slot == 0u || rec.handle.slot >= UINT16_MAX) {
                    step = MakeRuntimeError(ErrorCode::OutOfCapacity, "invalid target viewport", rec.handle.slot);
                    break;
                }
                const auto targetViewportId = static_cast<uint16_t>(rec.handle.slot + 1u);
                rhi::Rect2D clampedVp{};
                bool emptyVp = false;
                ComputeClampedViewport(camSt->config, rec.width, rec.height, clampedVp, emptyVp);

                HashBuilder worldHb;
                worldHb.U32(camSt->config.kindMask);
                worldHb.U8(camSt->config.renderLivePresentation ? 1u : 0u);
                const auto& ep = sw->Entities();
                const uint32_t epCap = ep.Capacity();
                uint32_t entOrd = 0u;
                for (uint32_t slot = 0u; slot < epCap; ++slot) {
                    const EntityHandle h = ep.At(slot);
                    if (!h.IsValid() || !ep.IsAlive(h)) {
                        continue;
                    }
                    const uint32_t visIdx = entOrd++;
                    render::ExtractedSprite2D extractedSprite{};
                    if (!render::SceneExtractor2D::ReadSprite(*sw, h, extractedSprite)) {
                        continue;
                    }
                    if (camSt->config.kindMask != 0u) {
                        const uint32_t kindBit = 1u << ((extractedSprite.kind) & 31u);
                        if ((camSt->config.kindMask & kindBit) == 0u) {
                            continue;
                        }
                    }
                    const Sprite2DComponent* sp = extractedSprite.hasSprite ? &extractedSprite.sprite : nullptr;
                    if (visIdx >= frozenVisibilityActors.Size()) {
                        continue;
                    }
                    const VisibilityInput& vis = frozenVisibilityActors.Data()[visIdx];
                    worldHb.U64(h.raw);
                    worldHb.F32(vis.world.m00);
                    worldHb.F32(vis.world.m01);
                    worldHb.F32(vis.world.m02);
                    worldHb.F32(vis.world.m10);
                    worldHb.F32(vis.world.m11);
                    worldHb.F32(vis.world.m12);
                    worldHb.F32(vis.width);
                    worldHb.F32(vis.height);
                    worldHb.U32(sp != nullptr ? sp->colorRgba : 0xFFFFFFFFu);
                    worldHb.U64(sp != nullptr ? sp->textureAssetId : 0u);
                    worldHb.U32(extractedSprite.kind);
                    worldHb.U8(sp != nullptr ? 1u : 0u);
                    if (!emptyVp && (!sp || sp->shape != SpriteShape2D::SdfRect)) {
                        const auto texture = sp && sp->textureAssetId != 0u
                            ? ResolveSpriteTexture(sp->textureAssetId) : renderer.SpriteAtlasTexture();
                        worldHb.U64(texture.value);
                    }
                    if (sp != nullptr) {
                        worldHb.U32(sp->materialSlotId);
                        if (!emptyVp && sp->materialSlotId != 0u) {
                            const auto mapped = ResolveSpriteMaterialPipeline(
                                this, renderer, sp->blend, sp->materialSlotId, false);
                            worldHb.U64(mapped.IsOk() ? mapped.Value().value : 0u);
                        }
                        worldHb.U32(sp->atlasTileIndex);
                        worldHb.U8(sp->useExplicitUv ? 1u : 0u);
                        worldHb.F32(sp->u0);
                        worldHb.F32(sp->v0);
                        worldHb.F32(sp->u1);
                        worldHb.F32(sp->v1);
                        worldHb.F32(sp->cornerRadius);
                        worldHb.F32(sp->zOrder);
                        worldHb.I32(sp->sortingLayer);
                        worldHb.I32(sp->zIndex);
                        worldHb.U8(static_cast<uint8_t>(sp->shape));
                        worldHb.U8(static_cast<uint8_t>(sp->blend));
                        worldHb.U8(static_cast<uint8_t>(sp->sampler));
                    }
                }
                if (!emptyVp && camSt->config.renderLivePresentation) {
                    if (!b.activeSpriteDraws.IsEmpty() && !hashedLiveSprites) {
                        liveSpriteHash = HashLiveSpritePlan(b.spritePlanScratch);
                        hashedLiveSprites = true;
                    }
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
                    worldHb.U64(b.spineWorldHash);
#endif
                    worldHb.U64(liveSpriteHash);
                    HashLiveVfxView(worldHb, b);
                    worldHb.U64(rex.worldKey);
                    worldHb.U8(hasWorldVfx ? 1u : 0u);
                    if (hasWorldVfx) {
                        worldHb.U64(worldVfxHash);
                        worldHb.U64(meta.vfxStepCount);
                        worldHb.U64(vfxOutputSet.ActiveDeviceGeneration());
                        worldHb.U32(vfxHandle.generation);
                        worldHb.U8(vfxPositionOverrideActive ? 1u : 0u);
                        if (vfxPositionOverrideActive) {
                            worldHb.F32(vfxPositionOverride.x);
                            worldHb.F32(vfxPositionOverride.y);
                        }
                    }
                }
                const uint64_t curWorldHash = worldHb.Finish();

                const bool shouldRender = camSt->dirty || (camSt->renderedDeviceGeneration != curDevGen) ||
                                          (camSt->lastCommittedWorldHash != curWorldHash) ||
                                          (camSt->lastMetricsRevision != surfRev);
                if (!shouldRender) {
                    continue;
                }

                if (!camSt->candidateGraphics.IsInitialized()) {
                    step = camSt->candidateGraphics.Initialize(renderAllocator, 64u, 256u, 512u);
                    if (step.IsErr()) {
                        break;
                    }
                }

                camera::CameraView2D targetView{};
                Mat3 worldToTargetPx = Mat3::Identity();
                Transform2D targetPxToWorld = Transform2D::Identity();
                if (!emptyVp) {
                    const auto vp = BuildOffscreenCameraTransforms(camSt->config, clampedVp);
                    if (vp.IsErr()) {
                        step = Result<void>::Failure(vp.GetError());
                        break;
                    }
                    targetView.projection = vp.Value();
                    worldToTargetPx = targetView.projection.worldToScreen;
                    const auto& inv = vp.Value().screenToWorld.m;
                    targetPxToWorld = Transform2D(inv[0][0], inv[0][1], inv[0][2], inv[1][0], inv[1][1], inv[1][2]);
                }

                camSt->candidateGraphics.BeginFrame();
                renderer.ConfigureGraphics(camSt->candidateGraphics);
                camSt->candidateGraphics.SetActiveCanvas(kWorldCanvasId, render::kWorldCanvasDefaultOrder, 0u,
                                                          targetViewportId);
                uint32_t extractedDraws = 0u;
                HashBuilder sceneHb;
                // Reuse the camera-filtered draw inputs. Equal geometry and color can
                // still differ in order, UVs, material or live sprite content.
                sceneHb.U64(curWorldHash);
                sceneHb.U32(rec.handle.slot);
                sceneHb.U32(rec.width);
                sceneHb.U32(rec.height);
                sceneHb.U64(camSt->cameraGeneration);
                sceneHb.F32(camSt->config.position.x);
                sceneHb.F32(camSt->config.position.y);
                sceneHb.F32(camSt->config.zoom);
                sceneHb.F32(camSt->config.rotationRad);
                sceneHb.F32(camSt->config.clearColor.r);
                sceneHb.F32(camSt->config.clearColor.g);
                sceneHb.F32(camSt->config.clearColor.b);
                sceneHb.F32(camSt->config.clearColor.a);
                sceneHb.I32(clampedVp.x);
                sceneHb.I32(clampedVp.y);
                sceneHb.U32(clampedVp.width);
                sceneHb.U32(clampedVp.height);
                sceneHb.U8(emptyVp ? 1u : 0u);

                if (!emptyVp) {
                    step = camSt->candidateGraphics.PushClipRect(clampedVp);
                    uint32_t ord2 = 0u;
                    for (uint32_t slot = 0u; slot < epCap && step.IsOk(); ++slot) {
                        const EntityHandle h = ep.At(slot);
                        if (!h.IsValid() || !ep.IsAlive(h)) {
                            continue;
                        }
                        const uint32_t visIdx = ord2++;
                        render::ExtractedSprite2D extractedSprite{};
                        if (!render::SceneExtractor2D::ReadSprite(*sw, h, extractedSprite)) {
                            continue;
                        }
                        if (camSt->config.kindMask != 0u) {
                            const uint32_t kindBit = 1u << ((extractedSprite.kind) & 31u);
                            if ((camSt->config.kindMask & kindBit) == 0u) {
                                continue;
                            }
                        }
                        const Sprite2DComponent* sp = extractedSprite.hasSprite ? &extractedSprite.sprite : nullptr;
                        if (visIdx >= frozenVisibilityActors.Size()) {
                            continue;
                        }
                        const VisibilityInput& visual = frozenVisibilityActors.Data()[visIdx];
                        Vec2 drawPos{}, drawScale{};
                        float drawRot = 0.0f;
                        DecomposeTransform2D(visual.world, drawPos, drawRot, drawScale);
                        const float drawW = visual.width * fabsf(drawScale.x);
                        const float drawH = visual.height * fabsf(drawScale.y);
                        const Rect2 dstRect(Vec2(drawPos.x - drawW * 0.5f, drawPos.y - drawH * 0.5f),
                                            Vec2(drawW, drawH));

                        const SpriteBlendMode2D blend = sp != nullptr ? sp->blend : SpriteBlendMode2D::Alpha;
                        const SpriteSamplerMode2D sampMode =
                            sp != nullptr ? sp->sampler : SpriteSamplerMode2D::Nearest;
                        const uint32_t colorRgba = sp != nullptr ? sp->colorRgba : 0xFFFFFFFFu;
                        const float zDepth = sp != nullptr ? sp->zOrder : 0.0f;
                        const uint32_t materialSlotId = sp != nullptr ? sp->materialSlotId : 0u;
                        const Result<rhi::RenderPipelineHandle> resolvedPipe =
                            ResolveSpriteMaterialPipeline(this, renderer, blend, materialSlotId, false);
                        if (resolvedPipe.IsErr()) {
                            step = resolvedPipe.GetError();
                            break;
                        }

                        render::DrawSubmitOptions opts{};
                        opts.pipeline = resolvedPipe.Value();
                        opts.sampler = sampMode == SpriteSamplerMode2D::Linear ? renderer.LinearSampler()
                                                                               : renderer.NearestSampler();
                        opts.blendMode = ToRenderBlendMode(blend);
                        opts.filterMode = sampMode == SpriteSamplerMode2D::Linear ? render::FilterMode2D::Linear
                                                                                  : render::FilterMode2D::Nearest;
                        opts.materialBindingId = materialSlotId;
                        opts.sortingLayer = sp != nullptr ? sp->sortingLayer : 0;
                        opts.zIndex = sp != nullptr ? sp->zIndex : static_cast<int16_t>(extractedSprite.kind);
                        opts.explicitStableOrder = 100u + static_cast<uint64_t>(visIdx);
                        opts.entityStableId = h.raw;
                        opts.isOpaque = (blend == SpriteBlendMode2D::Opaque);

                        if (sp != nullptr && sp->shape == SpriteShape2D::SdfRect) {
                            step = camSt->candidateGraphics.DrawRoundedRect(dstRect, colorRgba, sp->cornerRadius,
                                                                            drawRot, zDepth, opts);
                        } else {
                            rhi::TextureHandle tex = renderer.SpriteAtlasTexture();
                            if (sp != nullptr && sp->textureAssetId != 0u) {
                                const rhi::TextureHandle projTex = ResolveSpriteTexture(sp->textureAssetId);
                                if (!projTex.IsValid()) {
                                    step = Result<void>::Failure(MakeRuntimeError(
                                        ErrorCode::NotFound, "project texture unavailable for offscreen target",
                                        rec.handle.slot));
                                    break;
                                }
                                tex = projTex;
                            }
                            const auto uv = ResolveSpriteUv(sp);
                            if (uv.IsErr()) {
                                step = Result<void>::Failure(uv.GetError());
                                break;
                            }
                            step = camSt->candidateGraphics.DrawImage(tex, uv.Value(), dstRect, drawRot, zDepth,
                                                                      colorRgba, opts);
                        }
                        if (step.IsOk()) {
                            ++extractedDraws;
                            const float tx = worldToTargetPx.m[0][0] * drawPos.x + worldToTargetPx.m[0][1] * drawPos.y +
                                             worldToTargetPx.m[0][2];
                            const float ty = worldToTargetPx.m[1][0] * drawPos.x + worldToTargetPx.m[1][1] * drawPos.y +
                                             worldToTargetPx.m[1][2];
                            sceneHb.U64(h.raw);
                            sceneHb.F32(tx);
                            sceneHb.F32(ty);
                            sceneHb.F32(drawW);
                            sceneHb.F32(drawH);
                            sceneHb.U32(colorRgba);
                        }
                    }

                    if (step.IsOk() && camSt->config.renderLivePresentation && hasWorldVfx) {
                        auto view = offscreenVfxBase;
                        view.graphics = &camSt->candidateGraphics;
                        view.composer = nullptr;
                        view.worldOutputsOnly = true;
                        view.worldCameraView = &targetView;
                        view.hasExplicitViewportRect = true;
                        view.explicitViewportRect = Rect2(
                            Vec2(static_cast<float>(clampedVp.x), static_cast<float>(clampedVp.y)),
                            Vec2(static_cast<float>(clampedVp.width), static_cast<float>(clampedVp.height)));
                        auto targetExtract = rex;
                        targetExtract.viewportId = targetViewportId;
                        targetExtract.userData = &view;
                        const auto start = camSt->candidateGraphics.Items().Size();
                        step = vfxSystem.Extract(targetExtract);
                        if (step.IsOk()) {
                            extractedDraws += static_cast<uint32_t>(camSt->candidateGraphics.Items().Size() - start);
                            sceneHb.U64(worldVfxHash);
                            sceneHb.U64(meta.vfxStepCount);
                            sceneHb.U64(vfxOutputSet.ActiveDeviceGeneration());
                            sceneHb.U32(view.quadInstancesSubmitted);
                            sceneHb.U32(view.trailVerticesSubmitted);
                        }
                    }

#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
                    if (step.IsOk() && camSt->config.renderLivePresentation && b.spineActors && b.presentationScene) {
                        const auto before = camSt->candidateGraphics.Items().Size();
                        step = b.spineActors->DrawWorld(*b.presentationScene, camSt->candidateGraphics,
                            internal::MakeSpineDrawState(renderer), rec.handle.generation, targetViewportId);
                        if (step) {
                            extractedDraws += static_cast<uint32_t>(camSt->candidateGraphics.Items().Size() - before);
                            sceneHb.U64(b.spineWorldHash);
                        }
                    }
#endif
                    if (step.IsOk() && camSt->config.renderLivePresentation && !b.activeSpriteDraws.IsEmpty()) {
                        nova::presentation::sprites::ViewportExtractionDesc vp{};
                        vp.viewportId = targetViewportId;
                        vp.targetId = rec.handle.slot;
                        vp.targetGeneration = rec.handle.generation;
                        vp.deviceEpoch = curDevGen;
                        vp.canvasId = kWorldCanvasId;
                        vp.canvasOrder = render::kWorldCanvasDefaultOrder;
                        vp.enableCulling = false;
                        // Both views use identical unculled world geometry, sort and budgets.
                        // SubmitPlanToGraphics2D reads the canvas and viewport from plan.viewport.
                        // Restore it before inspecting the result, also on a failed reservation.
                        if (!b.spritePlanScratch.segments.IsEmpty()) {
                            const auto savedViewport = b.spritePlanScratch.viewport;
                            b.spritePlanScratch.viewport = vp;
                            step = nova::presentation::sprites::SpriteExtractor::SubmitPlanToGraphics2D(
                                b.spritePlanScratch, camSt->candidateGraphics);
                            b.spritePlanScratch.viewport = savedViewport;
                            if (step.IsOk()) {
                                extractedDraws += b.spritePlanScratch.stats.segmentCount;
                                sceneHb.U32(b.spritePlanScratch.stats.segmentCount);
                            }
                        }
                    }
                    if (step.IsOk() && camSt->config.renderLivePresentation && !b.liveVfxSlots.IsEmpty()) {
                        const auto before = camSt->candidateGraphics.Items().Size();
                        step = ExtractLiveVfxView(*this, camSt->candidateGraphics,
                                                  targetViewportId, rec.handle.generation);
                        if (step.IsOk()) {
                            extractedDraws += static_cast<uint32_t>(camSt->candidateGraphics.Items().Size() - before);
                            HashLiveVfxView(sceneHb, b);
                        }
                    }
                    if (step.IsOk()) {
                        step = camSt->candidateGraphics.PopClipRect();
                    }
                }
                if (step.IsErr()) {
                    break;
                }

                OffscreenCandidateWork& cand = coord->candidates[coord->candidateCount++];
                cand = OffscreenCandidateWork{};
                cand.recordIndex = static_cast<uint32_t>(ti);
                cand.targetSlot = rec.handle.slot;
                cand.width = rec.width;
                cand.height = rec.height;
                cand.worldToTargetPixel = worldToTargetPx;
                cand.clampedViewport = clampedVp;
                cand.clearColor = camSt->config.clearColor;
                cand.emptyViewport = emptyVp;
                cand.cameraGeneration = camSt->cameraGeneration;
                cand.worldHash = curWorldHash;
                cand.extractedSceneHash = sceneHb.Finish();
                cand.metricsRevision = surfRev;
                cand.extractedDrawCount = extractedDraws;
                if (!polledOffscreen) {
                    PollOffscreenBackings(*coord, b, *device);
                    polledOffscreen = true;
                }
                step = ReserveOffscreenBacking(*coord, cand, activeWorldKey != 0u ? activeWorldKey : 1u, b, *device);
                if (step.IsErr()) {
                    camSt->status.lastError = step.GetError();
                    camSt->status.lastError.position = rec.handle.slot;
                    ++camSt->status.failureCount;
                    step = Result<void>::Failure(camSt->status.lastError);
                    break;
                }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
                cand.candidateCameraToken.viewportId = targetViewportId;
                cand.candidateCameraToken.metricsRevision = surfRev;
                cand.candidateCameraToken.cameraGeneration = camSt->cameraGeneration;
                cand.candidateCameraToken.presentationToken = 0u;
                cand.candidateCameraToken.targetPixelToWorld = targetPxToWorld;
                cand.candidateCameraToken.valid = !emptyVp;
                cand.candidateCameraToken.hasPixelViewport = true;
                cand.candidateCameraToken.pixelViewport = {
                    static_cast<float>(clampedVp.x), static_cast<float>(clampedVp.y),
                    static_cast<float>(clampedVp.x) + static_cast<float>(clampedVp.width),
                    static_cast<float>(clampedVp.y) + static_cast<float>(clampedVp.height)};
                if (const ui_presentation::RegisteredTargetDesc* prevDesc = b.uiBridge.FindTarget(rec.handle.slot);
                    prevDesc != nullptr) {
                    cand.hadPrevTargetState = true;
                    cand.prevContentVersion = prevDesc->ref.contentVersion;
                    cand.prevDeviceEpoch = prevDesc->ref.deviceEpoch;
                    cand.prevTexture = prevDesc->texture;
                    cand.prevHasCameraInverse = prevDesc->hasCameraInverse;
                    cand.prevCameraToken = prevDesc->cameraToken;
                }
                // Stage candidate CameraInverseToken so uiBridge.RenderSlotInPlace captures it into m_candidateHits.
                // DiscardExtractedCandidateFrame() restores prevCameraToken if any later stage fails!
                step = b.uiBridge.UpdateTargetContent(rec.handle.slot, cand.contentVersion, b.uiBridge.DeviceEpoch(),
                                                       cand.backing->texture, cand.candidateCameraToken.valid,
                                                       cand.candidateCameraToken);
#endif
            }
            if (step.IsErr()) {
                DiscardExtractedCandidateFrame();
                return step;
            }
        }
    }

    {
        // Preflight all dynamic targets before UI extraction can upload an atlas or generated
        // texture. The frozen data is independent of the main-frame batcher. No prefix is
        // submitted until both the logical graph and concrete device commands are validated.
        OffscreenCoordinator* coord = FindCoordinatorByImpl(this);
        const bool hasCandidates = coord != nullptr && coord->candidateCount > 0u;
        const uint64_t tOffscreenStartNs = SampleMonotonicNs();
        if (hasCandidates) {
            renderer.DiscardPreparedOffscreenTargets();
            if (!livePresentation.bundle) {
                DiscardExtractedCandidateFrame();
                return Result<void>::Failure(MakeRuntimeError(ErrorCode::StaleLease, "offscreen bundle expired", 70u));
            }
            auto& b = *livePresentation.bundle;
            if (!coord->offscreenBatcher.IsInitialized()) {
                Result<void> bInit = coord->offscreenBatcher.Initialize(renderAllocator, 256u, 512u, 1024u);
                if (bInit.IsErr()) {
                    DiscardExtractedCandidateFrame();
                    lastFrameResult.code = RuntimeFrameResultCode::Failed;
                    lastFrameResult.firstError = bInit.GetError();
                    return bInit;
                }
            }

            for (uint32_t ci = 0u; ci < coord->candidateCount; ++ci) {
                OffscreenCandidateWork& cand = coord->candidates[ci];
                OffscreenTargetCameraState* camSt = FindCameraStateBySlot(*coord, cand.targetSlot);
                if (cand.recordIndex >= b.offscreenTargets.Size() || !cand.poolWriteBegun || cand.backing == nullptr ||
                    !cand.backing->texture.IsValid() || camSt == nullptr) {
                    DiscardExtractedCandidateFrame();
                    return Result<void>::Failure(MakeRuntimeError(ErrorCode::StaleLease, "offscreen candidate expired",
                                                                  cand.targetSlot));
                }
                auto& rec = b.offscreenTargets[cand.recordIndex];
                Result<void> prepared = Result<void>::Success();
                if (!rec.active || !rec.handle.IsValid() || rec.handle.slot != cand.targetSlot ||
                    rec.gpuTexture == cand.backing->texture || camSt->cameraGeneration != cand.cameraGeneration) {
                    prepared = Result<void>::Failure(
                        MakeRuntimeError(ErrorCode::StaleLease, "offscreen camera or binding changed", cand.targetSlot));
                }
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
                if (prepared.IsOk() && camSt->failNextUploadForTest) {
                    camSt->failNextUploadForTest = false;
                    prepared = Result<void>::Failure(MakeRuntimeError(
                        ErrorCode::IOError, "injected offscreen target upload failure", rec.handle.slot));
                }
#endif
                if (prepared.IsOk()) {
                    prepared = renderer.PrepareOffscreenTarget(
                        cand.backing->texture, rec.width, rec.height, cand.worldToTargetPixel, cand.clampedViewport,
                        cand.clearColor, camSt->candidateGraphics, coord->offscreenBatcher, nullptr, cand.emptyViewport);
                }
                if (prepared.IsErr()) {
                    Error err = prepared.GetError();
                    err.position = cand.targetSlot;
                    camSt->status.targetSlot = cand.targetSlot;
                    camSt->status.lastError = err;
                    ++camSt->status.failureCount;
                    const uint64_t end = SampleMonotonicNs();
                    renderer.RecordOffscreenFrameStats(0u, 0u, 0u, end >= tOffscreenStartNs ? end - tOffscreenStartNs : 0u);
                    DiscardExtractedCandidateFrame();
                    lastFrameResult.code = RuntimeFrameResultCode::Failed;
                    lastFrameResult.firstError = err;
                    return Result<void>::Failure(err);
                }
            }
        }

        const uint64_t tPrepareEnd = SampleMonotonicNs();
        if (hasCandidates) {
            coord->prepareNs = tPrepareEnd >= tOffscreenStartNs ? tPrepareEnd - tOffscreenStartNs : 0u;
        }
    }

    // 5. Unified single-context UI submission into primary `graphics` on kScreenCanvasId.
    uint32_t extractedUiDraws = 0u;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    extractedUiFrameBegun = false;
    extractedUiPresentationPrepared = false;
    extractedUiNovaViewCallbacks = 0u;
    extractedUiLayout = {};
    extractedUiGraphicsCpuBefore = graphics.CpuCopyBytes();
    if (uiEnabled && uiSystem.IsInitialized() && uiWindowStack.IsInitialized() &&
        uiWindowStack.GetStackDepth() > 0u) {
        step = composer.ActivateCanvas(graphics, kScreenCanvasId);
        if (step.IsOk()) {
            graphics.SetDefaultPipelines(renderer.QuadPremulPipeline(), renderer.MeshPremulPipeline());
            graphics.SetDefaultSampler(renderer.NearestSampler());
            graphics.SetWhiteTexture(renderer.WhiteTexture());
            uiSystem.BeginFrame();
            extractedUiFrameBegun = true;
            const size_t itemsBeforeUi = graphics.Items().Size();

            // P20: If one or more <nova-view> presentation document tables are mounted, wrap RmlUi
            // render in ScopedRmlUiPresentationRenderFrame with all active window bindings so
            // <nova-view> elements emit inline Graphics2D draws. FinalizeAndPublishFrame is deferred
            // to StageRenderImpl after GPU submission succeeds (TD-030).
            if (livePresentation.bundle) {
                auto& b = *livePresentation.bundle;
                RefreshUiImages(b, uiWindowStack, renderer);
                FixedArray<ui_presentation::WindowDocumentBinding, ui_presentation::kMaxDocuments> bindings{};
                uint32_t bindingCount = 0u;
                for (size_t di = 0u; di < b.uiMountedDocActive.Size(); ++di) {
                    if (b.uiMountedDocActive[di] && bindingCount < bindings.Size()) {
                        auto& binding = bindings[bindingCount++];
                        binding.windowId = b.uiMountedDocWindowIds[di].View();
                        binding.identity = b.uiMountedDocs[di];
                    }
                }
                if (bindingCount > 0u) {
                    ui_presentation::ResetNovaViewRenderTrace();
                    const uint64_t surfRev =
                        screenAdapter.MetricsRevision() > 0u ? screenAdapter.MetricsRevision() : 1u;
                    Result<void> prepPres = b.uiBridge.PrepareFrame(surfRev);
                    if (prepPres.IsErr()) {
                        step = prepPres.GetError();
                    } else {
                        extractedUiPresentationPrepared = true;
                        ui_presentation::ScopedRmlUiPresentationRenderFrame scope(
                            &b.uiBridge,
                            Span<const ui_presentation::WindowDocumentBinding>(bindings.Data(), bindingCount),
                            &graphics, dpr > 0.0f ? dpr : 1.0f);
                        step = uiWindowStack.Render(&graphics);
                        // RmlUi invokes OnRender through a void callback. Check the bridge
                        // before flushing uploads or submitting any part of this frame.
                        const auto& error = b.uiBridge.FirstError();
                        if (error.latched && (step.IsOk() || detail::IsGlyphFencePending(step.GetError()))) {
                            step = MakeRuntimeError(error.code, "UI presentation slot rejected during extraction",
                                                    error.slotIndex);
                        }
                        extractedUiNovaViewCallbacks =
                            ui_presentation::GetLastNovaViewRenderTrace().onRenderCallbacks;
                    }
                } else {
                    step = uiWindowStack.Render(&graphics);
                }
            } else {
                step = uiWindowStack.Render(&graphics);
            }

            if (step.IsOk()) {
                const StringView top = uiWindowStack.GetTopWindowId();
                ui::UiWindowInfo info{};
                if (!top.IsEmpty() && uiWindowStack.GetWindowInfo(top, info).IsOk() && info.visible) {
                    extractedUiLayout.layoutRevision = uiSystem.GetContextStats(uiWindowStack.GetContext()).layoutVersion;
                    extractedUiLayout.documentVersion = info.documentVersion;
                }
                extractedUiDraws = static_cast<uint32_t>(graphics.Items().Size() - itemsBeforeUi);
                rhi::SubmissionToken uploadTok{};
                Result<uint32_t> flushed = uiSystem.FlushAtlasUploads(&uploadTok);
                if (flushed.IsErr()) {
                    step = flushed.GetError();
                }
            }
            renderer.ConfigureGraphics(graphics);
        }
    }
    extractedUiGraphicsCpuAfter = graphics.CpuCopyBytes();
#endif
    if (step.IsErr()) {
        DiscardExtractedCandidateFrame();
        return step;
    }

    // 5b. Wave 10: Emit screen-space Painter2D procedural overlays (HUD radial cooldowns, AA rounded rects, 9-slice)
    //     onto kScreenCanvasId through the unified Graphics2D pipeline.
    if (OffscreenCoordinator* overlayCoord = FindCoordinatorByImpl(this); overlayCoord != nullptr) {
        step = EmitProceduralOverlaysForCanvas(*overlayCoord, *this, graphics, true,
                                               overlayCoord->lastScreenOverlayStats);
        renderer.ConfigureGraphics(graphics);
        if (step.IsErr()) {
            DiscardExtractedCandidateFrame();
            return step;
        }
        bool hasCombinedBounds = false;
        overlayCoord->lastCombinedOverlayStats = {};
        AccumulatePainterStats(overlayCoord->lastCombinedOverlayStats, overlayCoord->lastWorldOverlayStats,
                               hasCombinedBounds);
        AccumulatePainterStats(overlayCoord->lastCombinedOverlayStats, overlayCoord->lastScreenOverlayStats,
                               hasCombinedBounds);
    }

    const uint64_t tExtractEndNs = SampleMonotonicNs();
    const AssetTextureStateInfo texState = renderer.AssetTextureState();

    ExtractedFrameSnapshotInfo info{};
    info.valid = true;
    info.extractSeq = ++nextExtractSeq;
    info.worldKey = activeWorldKey;
    info.simTick = meta.simTick;
    info.surfaceVersion = screenAdapter.MetricsRevision();
    info.viewportWidth = width;
    info.viewportHeight = height;
    info.safeAreaRect = screenAdapter.Layout().uiSafeLogicalRect;
    info.assetPublishedVersion = texState.publishedVersion;
    info.assetLeaseSequence = texState.leaseSequence;
    info.deviceGeneration = renderer.DeviceGeneration();
    info.extractedSpriteCount = extractedSprites;
    info.extractedUiDrawCount = extractedUiDraws;
    info.extractedVfxActive = vfxHandle.IsValid() && vfxSystem.IsAlive(vfxHandle);
    info.vfxOutputsEvaluated = vfxCtx.outputsEvaluated;
    info.vfxOutputsCulled = vfxCtx.outputsCulled;
    info.vfxOutputsConservativeDrawn = vfxCtx.outputsConservativeDrawn;
    info.vfxOutputsSkippedDeviceLost = vfxCtx.outputsSkippedDeviceLost;
    info.vfxParticlesTraversed = vfxCtx.particlesTraversed;
    info.vfxTrailPointsTraversed = vfxCtx.trailPointsTraversed;
    info.vfxUploadBytes = vfxCtx.TotalUploadBytes();
    info.vfxEstimatedCoveragePx2 = vfxCtx.TotalEstimatedCoveragePx2();
    info.fixedVisibility = fixedVisibilityStats;
    info.visualVisibility = visualVisibilityStats;
    info.stageCosts.extractDurationNs = tExtractEndNs >= tExtractStartNs ? (tExtractEndNs - tExtractStartNs) : 0u;
    info.stageCosts.timingAvailable = true;

    lastExtractedSnapshot = info;
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
    devExtractedHash = worldStateHash;
    devExtractedRaw = devCommittedRaw;
#endif
    lastRenderStageCostStats = info.stageCosts;
    RecordLivePresentationFrameTelemetry(info.stageCosts.extractDurationNs);
    extractedTargetOverride = targetOverride;
    extractedFrameReady = true;
    return Result<void>::Success();
}

Result<void> Runtime2DAppImpl::StageRenderImpl() noexcept {
    if (!extractedFrameReady) {
        lastFrameResult.code = RuntimeFrameResultCode::NoOutput;
        lastFrameResult.firstError = Error{};
        lastFrameResult.frameId = presentFrameId;
        lastFrameResult.sessionId = runtimeSessionId;
        lastFrameResult.worldKey = activeWorldKey;
        lastFrameResult.simTick = meta.simTick;
        lastFrameResult.surfaceVersion = screenAdapter.MetricsRevision();
        lastFrameResult.deviceGeneration = renderer.DeviceGeneration();
        lastFrameResult.directToDefaultFramebuffer = renderer.LastFrameUsedDirectTarget();
        return Result<void>::Success();
    }
    if (deviceLost || device == nullptr || device->IsLost() || renderer.IsDeviceLost()) {
        DiscardExtractedCandidateFrame();
        const Error err = MakeRuntimeError(ErrorCode::DeviceLost, "device lost; call RebindDevice before rendering", 60u);
        lastFrameResult.code = RuntimeFrameResultCode::Failed;
        lastFrameResult.firstError = err;
        return Result<void>::Failure(err);
    }
    if (!lastExtractedSnapshot.valid || lastExtractedSnapshot.worldKey != activeWorldKey ||
        lastExtractedSnapshot.deviceGeneration != renderer.DeviceGeneration() ||
        lastExtractedSnapshot.surfaceVersion != screenAdapter.MetricsRevision()) {
        DiscardExtractedCandidateFrame();
        const Error err = MakeRuntimeError(
            ErrorCode::StaleLease, "extracted render frame snapshot became stale before render", 70u);
        lastFrameResult.code = RuntimeFrameResultCode::Failed;
        lastFrameResult.firstError = err;
        return Result<void>::Failure(err);
    }

    // TD-020 Path B: Automatically drive modal backdrop blur active state from live UiWindowStack modal barrier.
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    const bool modalBarrierActive = uiEnabled && uiWindowStack.IsInitialized() && uiWindowStack.HasActiveModalBarrier();
    renderer.SetModalBackdropActive(modalBarrierActive);
#else
    renderer.SetModalBackdropActive(false);
#endif

    // Include the final UI draw stream in the logical graph before the device preflight.
    OffscreenCoordinator* coord = FindCoordinatorByImpl(this);
    const bool hasCandidates = coord != nullptr && coord->candidateCount > 0u;
    if (hasCandidates) {
        if (!livePresentation.bundle) {
            DiscardExtractedCandidateFrame();
            return MakeRuntimeError(ErrorCode::StaleLease, "offscreen bundle expired", 70u);
        }
        const auto plan = ValidateOffscreenGraph(*coord, activeWorldKey != 0u ? activeWorldKey : 1u,
                                                 *livePresentation.bundle, graphics, !extractedTargetOverride.IsValid());
        if (plan.IsErr()) {
            DiscardExtractedCandidateFrame();
            lastFrameResult.code = RuntimeFrameResultCode::Failed;
            lastFrameResult.firstError = plan.GetError();
            return plan.GetError();
        }
    }
    struct Prefix {
        OffscreenCoordinator* coord;
        uint32_t submitted = 0u;
        uint64_t elapsed = 0u;
    } prefix{coord};
    auto submitPrefix = +[](void* user) noexcept -> Result<void> {
        auto& pending = *static_cast<Prefix*>(user);
        auto& c = *pending.coord;
        const uint64_t start = c.impl->SampleMonotonicNs();
        Result<void> result = Result<void>::Success();
        for (uint32_t i = 0u; i < c.candidateCount; ++i) {
            auto& cand = c.candidates[i];
            const auto sub = c.impl->renderer.SubmitPreparedOffscreenTarget(cand.backing->texture);
            if (sub.IsErr()) {
                Error err = sub.GetError();
                err.position = cand.targetSlot;
                if (auto* cam = FindCameraStateBySlot(c, cand.targetSlot); cam != nullptr) {
                    cam->status.targetSlot = cand.targetSlot;
                    cam->status.lastError = err;
                    ++cam->status.failureCount;
                }
                result = Result<void>::Failure(err);
                break;
            }
            cand.submittedToken = sub.Value();
            cand.backing->lastUse = sub.Value();
            ++pending.submitted;
        }
        const uint64_t end = c.impl->SampleMonotonicNs();
        pending.elapsed = end >= start ? end - start : 0u;
        return result;
    };

    Result<void> step = renderer.RenderFrame(graphics, batcher, Renderer2D::kMainClearColor, &lastRenderStats,
                                             extractedTargetOverride, hasCandidates ? submitPrefix : nullptr, &prefix);
    const uint64_t prepareNs = hasCandidates ? coord->prepareNs : 0u;
    renderer.RecordOffscreenFrameStats(prefix.submitted, prefix.submitted, prefix.submitted, prepareNs + prefix.elapsed);
    if (hasCandidates && step.IsOk() && prefix.submitted != coord->candidateCount) {
        step = Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "missing offscreen graph prefix", 70u));
    }

    // On a partially accepted frame the latest reader may be a successful main segment. If
    // no main submission reached the queue, the candidate's own write remains the frontier.
    const rhi::SubmissionToken mainToken = renderer.LastSubmissionToken();
    if (mainToken.IsValid() && livePresentation.bundle) {
        auto& b = *livePresentation.bundle;
        const uint64_t worldKey = activeWorldKey != 0u ? activeWorldKey : 1u;
        const targets::SubmissionFenceToken readFence{b.renderTexturePool.CurrentDeviceEpoch(), 0u, mainToken.value};
        for (size_t i = 0u; i < b.offscreenTargets.Size(); ++i) {
            auto& rec = b.offscreenTargets[i];
            if (!rec.active || !rec.handle.IsValid()) {
                continue;
            }
            bool usesCandidate = false;
            if (hasCandidates) {
                for (uint32_t j = 0u; j < coord->candidateCount; ++j) {
                    auto& cand = coord->candidates[j];
                    if (cand.recordIndex == i && cand.submittedToken.IsValid()) {
                        cand.backing->lastUse = mainToken;
                        usesCandidate = true;
                        break;
                    }
                }
            }
            if (!usesCandidate && rec.gpuTexture.IsValid()) {
                rec.gpuLastUse = mainToken;
                const auto recorded = b.renderTexturePool.RecordPublishedUse(worldKey, rec.handle, readFence);
                if (recorded.IsErr() && step.IsOk()) {
                    step = recorded.GetError();
                }
            }
        }
    }
    const RenderGraphTelemetry tel = renderer.LastRenderGraphTelemetry();
    lastExtractedSnapshot.stageCosts.renderGraphCompileNs = tel.renderGraphCompileNs;
    lastExtractedSnapshot.stageCosts.encodeDurationNs = tel.encodeDurationNs;
    lastExtractedSnapshot.stageCosts.presentDurationNs = tel.presentDurationNs;
    lastRenderStageCostStats = lastExtractedSnapshot.stageCosts;

    if (step.IsOk() && hasCandidates) {
        step = PublishOffscreenCandidates(*coord, activeWorldKey != 0u ? activeWorldKey : 1u,
                                          *livePresentation.bundle);
    }
    if (step.IsOk()) {
        ++presentFrameId;
        submittedUiLayout = extractedUiLayout;
        lastFrameResult.code = RuntimeFrameResultCode::Presented;
        lastFrameResult.firstError = Error{};
        if (coord != nullptr && coord->candidateCount > 0u && livePresentation.bundle) {
            auto& b = *livePresentation.bundle;
            const uint32_t curDevGen = renderer.DeviceGeneration();
            for (uint32_t ci = 0u; ci < coord->candidateCount; ++ci) {
                OffscreenCandidateWork& cand = coord->candidates[ci];
                auto& rec = b.offscreenTargets[cand.recordIndex];
                OffscreenTargetCameraState* camSt = FindCameraStateBySlot(*coord, cand.targetSlot);
                const OffscreenBacking old{cand.previousAllocation, rec.gpuTexture, rec.gpuLastUse};
                rec.gpuTexture = cand.backing->texture;
                rec.gpuLastUse = cand.backing->lastUse;
                rec.contentVersion = cand.contentVersion;
                *cand.backing = old;
                cand.poolWriteBegun = false;
                if (camSt != nullptr) {
                    camSt->dirty = false;
                    camSt->renderedDeviceGeneration = curDevGen;
                    camSt->lastCommittedWorldHash = cand.worldHash;
                    camSt->lastMetricsRevision = cand.metricsRevision;
                    camSt->status.targetSlot = rec.handle.slot;
                    camSt->status.active = rec.active;
                    camSt->status.hasCamera = true;
                    camSt->status.width = rec.width;
                    camSt->status.height = rec.height;
                    camSt->status.contentVersion = rec.contentVersion;
                    camSt->status.cameraGeneration = cand.cameraGeneration;
                    camSt->status.extractedSceneHash = cand.extractedSceneHash;
                    camSt->status.extractedDrawCount = cand.extractedDrawCount;
                    ++camSt->status.renderCount;
                    camSt->status.clampedEmptyViewport = cand.emptyViewport;
                    camSt->status.lastSubmissionToken = cand.submittedToken;
                    camSt->status.lastError = Error{};
                }
            }
            coord->candidateCount = 0u;
        }
    } else if (detail::IsFrameSlotBackpressure(step.GetError())) {
        if (coord != nullptr && coord->candidateCount > 0u) {
            AbortBegunOffscreenPoolWrites(*coord, *this);
            RestoreCandidateUiTargets(*coord, *this);
            coord->candidateCount = 0u;
        }
        lastFrameResult.code = RuntimeFrameResultCode::FrameSlotBusy;
        lastFrameResult.firstError = step.GetError();
    } else {
        if (coord != nullptr && coord->candidateCount > 0u) {
            AbortBegunOffscreenPoolWrites(*coord, *this);
            RestoreCandidateUiTargets(*coord, *this);
            coord->candidateCount = 0u;
        }
        lastFrameResult.code = RuntimeFrameResultCode::Failed;
        lastFrameResult.firstError = step.GetError();
    }
    lastFrameResult.frameId = presentFrameId;
    lastFrameResult.sessionId = runtimeSessionId;
    lastFrameResult.worldKey = activeWorldKey;
    lastFrameResult.simTick = meta.simTick;
    lastFrameResult.surfaceVersion = screenAdapter.MetricsRevision();
    lastFrameResult.deviceGeneration = renderer.DeviceGeneration();
    lastFrameResult.directToDefaultFramebuffer = renderer.LastFrameUsedDirectTarget();

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (extractedUiFrameBegun && uiEnabled && uiSystem.IsInitialized()) {
        const Span<const render::DrawBatch2D> batches = batcher.Batches();
        const rhi::SubmissionToken lastSubmittedTok =
            tel.lastValidPrefixToken.IsValid() ? tel.lastValidPrefixToken : lastRenderStats.submissionToken;
        const uint32_t chunksSubmitted = tel.lastSucceededSegments;

        uint32_t uiChunksNotified = 0u;
        if (chunksSubmitted > 0u && lastSubmittedTok.IsValid()) {
            rhi::TextureHandle sampledTex[32]{};
            uint32_t sampledCount = 0u;
            bool frameHasUi = false;
            for (size_t bi = 0u; bi < batches.Size(); ++bi) {
                const render::DrawBatch2D& b = batches[bi];
                if (b.key.canvasId != kScreenCanvasId) {
                    continue;
                }
                frameHasUi = true;
                for (uint32_t s = 0u; s < b.textureSlotCount && s < render::kMaxTextureSlotsPerBatch; ++s) {
                    const rhi::TextureHandle tex = b.textureSlots[s];
                    if (!tex.IsValid()) {
                        continue;
                    }
                    bool dup = false;
                    for (uint32_t k = 0u; k < sampledCount; ++k) {
                        if (sampledTex[k] == tex) {
                            dup = true;
                            break;
                        }
                    }
                    if (!dup && sampledCount < 32u) {
                        sampledTex[sampledCount++] = tex;
                    }
                }
            }
            const bool isLastChunkOfOkFrame = step.IsOk();
            if (frameHasUi || isLastChunkOfOkFrame) {
                uiSystem.NotifyBatchSubmitted(lastSubmittedTok, isLastChunkOfOkFrame,
                                              Span<const rhi::TextureHandle>(sampledTex, sampledCount));
                ++totalUiBatchNotifications;
                uiChunksNotified = chunksSubmitted;
            }
            if (step.IsErr()) {
                uiSystem.NotifyBatchSubmitted({}, true);
                ++totalUiBatchNotifications;
            }
        } else if (step.IsOk() && lastSubmittedTok.IsValid()) {
            uiSystem.NotifyBatchSubmitted(lastSubmittedTok, true);
            ++totalUiBatchNotifications;
            uiChunksNotified = 1u;
        } else {
            uiSystem.NotifyBatchSubmitted({}, true);
            ++totalUiBatchNotifications;
        }

        const ui::UiRenderStats urs = uiSystem.GetRenderStats();
        lastUiRenderCostStats.uiScratchCopyBytes = 0u;
        lastUiRenderCostStats.uiScratchCopyDraws = 0u;
        lastUiRenderCostStats.graphics2DDirectCpuBytes =
            extractedUiGraphicsCpuAfter >= extractedUiGraphicsCpuBefore
                ? (extractedUiGraphicsCpuAfter - extractedUiGraphicsCpuBefore)
                : 0u;
        lastUiRenderCostStats.uiCpuTransformBytes = urs.cpuTransformBytes;
        lastUiRenderCostStats.uiTextureUploadBytes = urs.textureUploadBytes;
        lastUiRenderCostStats.uiGeometryUploadBytes = urs.geometryUploadBytes;
        lastUiRenderCostStats.uiGeometryCacheHits = urs.geometryCacheHits;
        lastUiRenderCostStats.uiGeometryRequests = urs.geometryRequests;
        lastUiRenderCostStats.uiBatchNotifications = totalUiBatchNotifications;
        lastUiRenderCostStats.uiPageSamples = urs.pageSamples;
        lastUiRenderCostStats.uiSubmittedChunksLastFrame = uiChunksNotified;
    }
    if (extractedUiPresentationPrepared && livePresentation.bundle) {
        if (step.IsOk()) {
            Result<uint64_t> pub = livePresentation.bundle->uiBridge.FinalizeAndPublishFrame(mainToken.value);
            PublishUiImages(*livePresentation.bundle, pub.IsOk());
            if (pub.IsErr()) {
                step = pub.GetError();
                lastFrameResult.code = RuntimeFrameResultCode::Failed;
                lastFrameResult.firstError = pub.GetError();
                lastFrameResult.firstErrorStage = static_cast<uint8_t>(Stage::Render);
            } else {
                livePresentation.bundle->uiNovaViewRenderCallbacks += extractedUiNovaViewCallbacks;
                livePresentation.bundle->uiSlotDrawsLastFrame =
                    static_cast<uint32_t>(livePresentation.bundle->uiBridge.LastFrameDraws().Size());
            }
        } else {
            livePresentation.bundle->uiBridge.DiscardPreparedFrame();
        }
    }
    extractedUiPresentationPrepared = false;
    extractedUiNovaViewCallbacks = 0u;
#else
    extractedUiPresentationPrepared = false;
    extractedUiNovaViewCallbacks = 0u;
#endif
    extractedUiFrameBegun = false;
    extractedFrameReady = false;
    extractedTargetOverride = rhi::TextureViewHandle{};
    // Both kernel-driven rendering and explicit redraws leave their borrows here.
    // The normal path performs no memory snapshots, allocations, or LRU scans.
    if (assetTrim.pendingBytes && domainsReady) {
        memSession.CopySnapshot(memSnapScratch);
        const uint64_t before = memSnapScratch.domains[domRender].activeBytes;
        const bool trustedBefore = memSnapScratch.DomainTrusted(domRender);
        if (renderer.TrimAssetCache(assetTrim)) {
            memSession.CopySnapshot(memSnapScratch);
            const uint64_t after = memSnapScratch.domains[domRender].activeBytes;
            assetTrim.renderMeasurementValid = trustedBefore && memSnapScratch.DomainTrusted(domRender) && before >= after;
            assetTrim.releasedRenderBytes = assetTrim.renderMeasurementValid ? before - after : 0u;
            const auto requested = assetTrim.requestedBytes;
            assetTrim.shortfallBytes = requested != UINT64_MAX && requested > assetTrim.releasedRenderBytes
                ? requested - assetTrim.releasedRenderBytes : 0u;
        }
    }
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
    // A submitted prefix or a failed UI publication cannot certify the extracted frame.
    if (step.IsOk() && lastFrameResult.code == RuntimeFrameResultCode::Presented) {
        devPresentedExtract = lastExtractedSnapshot.extractSeq;
    }
#endif
    if (pendingDeviceRecoveryGen != 0u && hostServices && step.IsOk() &&
        lastFrameResult.code == RuntimeFrameResultCode::Presented) {
        const auto recovery = hostServices->lifecycle.CompleteDeviceRecovery(pendingDeviceRecoveryGen, true);
        if (recovery.reasonChanged) {
            pendingDeviceRecoveryGen = 0u;
        }
    }
    return step;
}

Result<void> Runtime2DAppImpl::ExtractAndRender(rhi::TextureViewHandle targetOverride) noexcept {
    // Explicit redraws do not run the kernel entry that normally resets this report.
    lastFrameResult = RuntimeFrameResult{};
    lastFrameResult.frameId = presentFrameId;
    lastFrameResult.sessionId = runtimeSessionId;
    lastFrameResult.worldKey = activeWorldKey;
    lastFrameResult.simTick = meta.simTick;
    lastFrameResult.surfaceVersion = screenAdapter.MetricsRevision();
    lastFrameResult.deviceGeneration = renderer.DeviceGeneration();
    Result<void> step = StageExtractImpl(targetOverride);
    if (step.IsErr()) {
        lastFrameResult.code = detail::IsGlyphFencePending(step.GetError())
                                   ? RuntimeFrameResultCode::FrameSlotBusy : RuntimeFrameResultCode::Failed;
        lastFrameResult.firstError = step.GetError();
        lastFrameResult.firstErrorStage = static_cast<uint8_t>(Stage::Extract);
        return step;
    }
    const auto result = StageRenderImpl();
    if (result.IsErr()) {
        lastFrameResult.firstErrorStage = static_cast<uint8_t>(Stage::Render);
    }
    return result;
}

void Runtime2DAppImpl::StageExtract(float) noexcept {
    if (hasStepError) {
        return;
    }
    Result<void> r = StageExtractImpl(overrideColorView);
    if (r.IsErr()) {
        const Error error = r.GetError();
        if (!detail::IsGlyphFencePending(error)) {
            hasRenderError = true;
            lastStepError = error;
            CopyUtf8(lastFatalError, sizeof(lastFatalError), error.message);
            LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Extract"), StringView("rt.extract_error"),
                     StringView(lastFatalError), error.code);
        }
        if (kernel) {
            kernel->AbortFrame(error);
        }
    }
}

void Runtime2DAppImpl::StageRender(float) noexcept {
    if (hasStepError || hasRenderError || !extractedFrameReady) {
        DiscardExtractedCandidateFrame();
        return;
    }
    Result<void> r = StageRenderImpl();
    if (r.IsErr()) {
        const Error error = r.GetError();
        if (!detail::IsFrameSlotBackpressure(error)) {
            hasRenderError = true;
            lastStepError = error;
            CopyUtf8(lastFatalError, sizeof(lastFatalError), error.message);
            LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Render"), StringView("rt.render_error"),
                     StringView(lastFatalError), error.code);
        }
        if (kernel) {
            kernel->AbortFrame(error);
        }
    }
}

void Runtime2DAppImpl::StageLast(float) noexcept {}

void Runtime2DApp::SetOverrideColorView(rhi::TextureViewHandle view) noexcept {
    if (m_impl != nullptr) {
        m_impl->overrideColorView = view;
    }
}

Result<void> Runtime2DApp::RenderFrame(rhi::TextureViewHandle overrideColorView) noexcept {
    if (!CanDriveWorld()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 33u));
    }
    if (m_impl->livePresentation.bundle) {
        (void)m_impl->livePresentation.bundle->clockController.BeginRedrawOnly();
        ++m_impl->livePresentation.bundle->redrawSkippedAdvances;
    }
    const rhi::TextureViewHandle target =
        overrideColorView.IsValid() ? overrideColorView : m_impl->overrideColorView;
    const Result<void> result = m_impl->ExtractAndRender(target);
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    if (result.IsOk()) {
        PublishSubsystemTelemetry();
    }
#endif
    return result;
}

RuntimeFrameResultCode Runtime2DApp::RenderFrameWithResult(rhi::TextureViewHandle overrideColorView) noexcept {
    if (!CanDriveWorld()) {
        return RuntimeFrameResultCode::Failed;
    }
    const Result<void> result = RenderFrame(overrideColorView);
    if (result.IsErr()) {
        m_impl->lastFrameResult.code = detail::IsPresentationBackpressure(result.GetError())
                                           ? RuntimeFrameResultCode::FrameSlotBusy : RuntimeFrameResultCode::Failed;
        m_impl->lastFrameResult.firstError = result.GetError();
    }
    return m_impl->lastFrameResult.code;
}

RuntimeFrameResult Runtime2DApp::LastFrameResult() const noexcept {
    return m_impl != nullptr ? m_impl->lastFrameResult : RuntimeFrameResult{};
}

rhi::SubmissionToken Runtime2DApp::LastSubmissionToken() const noexcept {
    if (!IsInitialized() || IsDeviceLost() || m_impl->device == nullptr) {
        return {};
    }
    const auto& frame = m_impl->lastFrameResult;
    const auto token = m_impl->lastRenderStats.submissionToken;
    if (frame.code != RuntimeFrameResultCode::Presented || frame.surfaceVersion != SurfaceVersion() ||
        frame.sessionId != m_impl->runtimeSessionId || frame.worldKey != m_impl->activeWorldKey ||
        frame.frameId != m_impl->presentFrameId ||
        frame.deviceGeneration != m_impl->renderer.DeviceGeneration() || token.epoch != m_impl->device->GetEpoch()) {
        return {};
    }
    return token;
}

Runtime2DApp::SubmittedUiLayout Runtime2DApp::LastSubmittedUiLayout() const noexcept {
    return LastSubmissionToken().IsValid() ? m_impl->submittedUiLayout : SubmittedUiLayout{};
}

RuntimeClockState Runtime2DApp::CurrentClockState() const noexcept {
    return m_impl != nullptr ? m_impl->lastClockState : RuntimeClockState{};
}

float Runtime2DApp::InterpolationAlpha() const noexcept {
    return m_impl != nullptr ? m_impl->lastClockState.interpolationAlpha : 1.0f;
}

Result<void> Runtime2DApp::Resize(uint32_t width, uint32_t height, float dpr) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid Resize", 34u));
    }
    return UpdateSurface(width, height, dpr, m_impl->safeAreaInsets, m_impl->safeAreaPolicy, m_impl->scaleMode);
}

Result<void> Runtime2DApp::UpdateSurface(uint32_t width, uint32_t height, float dpr, camera::SafeAreaInsets safeArea,
                                         camera::SafeAreaPolicy policy, camera::ScaleMode scaleMode) noexcept {
    if (!IsInitialized() || width == 0u || height == 0u || !isfinite(dpr) || dpr <= 0.0f) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid UpdateSurface", 34u));
    }
    if (m_impl->stepActive || m_impl->stepCameraStepped || m_impl->updatingSurface || m_impl->mountingPackage ||
        (m_impl->input.IsInitialized() && m_impl->input.StepPhase() != input::StepPhase::Idle)) {
        return MakeRuntimeError(ErrorCode::InvalidState, "surface update requires a frame boundary", 34u);
    }

    // Borrow the fixed-step scratch storage only between steps. A complete
    // Camera2DSystem is too large for a local on the 64 KiB Web stack.
    struct SurfaceScope {
        explicit SurfaceScope(Runtime2DAppImpl& owner) noexcept : app(owner) { app.updatingSurface = true; }
        ~SurfaceScope() { app.updatingSurface = false; }
        Runtime2DAppImpl& app;
    } scope(*m_impl);
    camera::SurfaceMetrics metrics{};
    metrics.logicalWidth = width;
    metrics.logicalHeight = height;
    metrics.rawDpr = dpr;
    metrics.safeArea = safeArea;

    camera::ScreenAdapter candidate = m_impl->screenAdapter;
    m_impl->stepCameraBackup = m_impl->camera;
    Result<void> r = PrepareRuntimeSurface(candidate, m_impl->stepCameraBackup, metrics, policy, scaleMode,
                                           m_impl->maxDpr, false);
    if (r.IsErr()) {
        return r;
    }

    struct SurfaceCommit {
        Runtime2DAppImpl& app;
        const camera::ScreenAdapter& next;

        static Result<void> Finish(void* context) noexcept {
            auto& tx = *static_cast<SurfaceCommit*>(context);
            auto& app = tx.app;
            // Resolve already queued hits against the old RmlUi tree. A
            // pending input retry was rejected at the frame boundary above.
            Result<void> ready = app.input.IsInitialized() ? app.input.PumpOnly() : Result<void>::Success();
            if (ready.IsErr()) {
                return ready;
            }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
            if (app.uiEnabled) {
                ready = app.ApplyUiViewport(tx.next);
                if (ready.IsErr()) {
                    return ready;
                }
                ready = app.uiSystem.UpdateViewportLayout(app.uiCtx);
            }
#endif
            // Cancel the old captures only once layout has succeeded. A
            // rejection must not recreate the old render target.
            if (ready.IsOk() && app.input.IsInitialized()) {
                ready = app.input.SetSurface(tx.next);
            }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
            if (ready.IsErr() && app.uiEnabled) {
                Result<void> restore = app.ApplyUiViewport(app.screenAdapter);
                if (restore.IsOk()) {
                    restore = app.uiSystem.UpdateViewportLayout(app.uiCtx);
                }
                if (restore.IsErr()) {
                    app.EnterWorldQuarantine(ready.GetError(), restore.GetError());
                }
            }
#endif
            return ready;
        }
    } commit{*m_impl, candidate};

    const bool dimsChanged = width != m_impl->width || height != m_impl->height;
    r = dimsChanged ? m_impl->renderer.ResizeWithCommit(width, height, SurfaceCommit::Finish, &commit)
                    : SurfaceCommit::Finish(&commit);
    if (r.IsErr()) {
        return r;
    }
    m_impl->screenAdapter = candidate;
    m_impl->camera = m_impl->stepCameraBackup;
    m_impl->width = width;
    m_impl->height = height;
    m_impl->dpr = dpr;
    m_impl->safeAreaInsets = safeArea;
    m_impl->safeAreaPolicy = policy;
    m_impl->scaleMode = scaleMode;

    if (m_impl->hostServices) {
        (void)m_impl->hostServices->lifecycle.OnSurfaceChanged(nullptr);
    }
    m_impl->CancelHudPress();
    m_impl->primaryOrigins = {};
    if (m_impl->input.IsInitialized()) {
        (void)m_impl->input.CancelAllCaptures(false);
    }
    if (m_impl->loc) {
        m_impl->loc->NotifyLayoutRotation();
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiWindowStack.IsInitialized()) {
        m_impl->uiWindowStack.OnSurfaceChanged(m_impl->screenAdapter.MetricsRevision());
    }
#endif
    m_impl->visibilityReadyForFrame = false;
    return Result<void>::Success();
}

Result<void> Runtime2DApp::SetSafeAreaInsets(camera::SafeAreaInsets safeArea) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 34u));
    }
    return UpdateSurface(m_impl->width, m_impl->height, m_impl->dpr, safeArea, m_impl->safeAreaPolicy,
                         m_impl->scaleMode);
}

uint64_t Runtime2DApp::SurfaceVersion() const noexcept {
    return m_impl != nullptr ? m_impl->screenAdapter.MetricsRevision() : 0u;
}

camera::ScreenLayout Runtime2DApp::CurrentScreenLayout() const noexcept {
    return m_impl != nullptr ? m_impl->screenAdapter.Layout() : camera::ScreenLayout{};
}

Result<Vec2> Runtime2DApp::ScreenToWorld(Vec2 hostLogicalPos, camera::CameraSample sample) const noexcept {
    if (!IsInitialized()) {
        return Result<Vec2>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 34u));
    }
    Result<camera::SnapshotToken> tok = m_impl->camera.GetSnapshotToken(kPrimaryViewportId);
    if (tok.IsErr()) {
        return tok.GetError();
    }
    if (tok.Value().metricsRevision != SurfaceVersion()) {
        return MakeRuntimeError(ErrorCode::VersionMismatch, "camera and surface revisions differ", 34u);
    }
    return m_impl->camera.ScreenToWorld2D(tok.Value(), hostLogicalPos, sample);
}

Result<Vec2> Runtime2DApp::HostToUiDesign(Vec2 hostLogicalPos) const noexcept {
    if (!IsInitialized()) {
        return Result<Vec2>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 34u));
    }
    const camera::HostToDesignResult mapped = m_impl->screenAdapter.HostToDesign(hostLogicalPos);
    if (!mapped.IsInside()) {
        return Result<Vec2>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "host point outside viewport", 34u));
    }
    return Result<Vec2>::Success(mapped.designPos);
}

void Runtime2DApp::RequestReadback() noexcept {
    if (m_impl != nullptr) {
        m_impl->renderer.RequestReadback();
    }
}

Result<void> Runtime2DApp::ReadbackRGBA8(Span<uint8_t> outRgba) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 35u));
    }
    Result<void> r = m_impl->renderer.ReadbackRGBA8(outRgba);
    m_impl->lastRenderStats.waitIdleCalls = m_impl->renderer.WaitIdleCallCount();
    m_impl->lastRenderStats.readbackCount = m_impl->renderer.ReadbackCount();
    return r;
}

Result<bool> Runtime2DApp::ConsumePendingReadback(Span<uint8_t> outRgba) noexcept {
    if (!IsInitialized()) {
        return Result<bool>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 36u));
    }
    Result<bool> r = m_impl->renderer.ConsumePendingReadback(outRgba);
    m_impl->lastRenderStats.waitIdleCalls = m_impl->renderer.WaitIdleCallCount();
    m_impl->lastRenderStats.readbackCount = m_impl->renderer.ReadbackCount();
    return r;
}

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
void Runtime2DApp::SetRenderGraphFaultModeForTest(RenderGraphFaultMode mode) noexcept {
    if (IsInitialized()) {
        m_impl->renderer.SetRenderGraphFaultMode(mode);
    }
}

void Runtime2DApp::SetOffscreenPublishOrdinalFaultForTest(uint32_t ordinal) noexcept {
    if (auto* coord = FindCoordinatorByImpl(m_impl); coord != nullptr) {
        coord->failPublishOrdinalForTest = ordinal;
    }
}

void Runtime2DApp::SetExtractFaultForTest(bool failNextExtract) noexcept {
    if (m_impl != nullptr) {
        m_impl->failNextExtractForTest = failNextExtract;
    }
}

void Runtime2DApp::SetVfxRebuildFaultForTest(bool failNextRebuild) noexcept {
    if (m_impl != nullptr) {
        m_impl->failNextVfxRebuildForTest = failNextRebuild;
    }
}
#endif

// ---- TD-020 Path B / Path C & TD-030 Dynamic Offscreen RT Facades ---------

Result<void> SetRuntimeModalBackdropBlurEnabled(Runtime2DApp& app, bool enabled) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr || coord->impl == nullptr || !app.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 130u));
    }
    coord->impl->renderer.SetModalBackdropBlurEnabled(enabled);
    return Result<void>::Success();
}

bool IsRuntimeModalBackdropBlurEnabled(const Runtime2DApp& app) noexcept {
    const Renderer2D* r = app.Renderer();
    return r != nullptr && r->IsModalBackdropBlurEnabled();
}

void SetRuntimePassMergingEnabled(Runtime2DApp& app, bool enabled) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord != nullptr && coord->impl != nullptr) {
        coord->impl->renderer.SetPassMergingEnabled(enabled);
    }
}

Result<void> RequestRuntimeWorldCapture(Runtime2DApp& app) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr || coord->impl == nullptr || !app.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 131u));
    }
    coord->impl->renderer.RequestWorldCapture();
    return Result<void>::Success();
}

Result<void> RequestRuntimeFullFrameCapture(Runtime2DApp& app) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr || coord->impl == nullptr || !app.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 132u));
    }
    coord->impl->renderer.RequestFullFrameCapture();
    return Result<void>::Success();
}

bool HasRuntimeCapturedWorldFrame(const Runtime2DApp& app) noexcept {
    const Renderer2D* r = app.Renderer();
    return r != nullptr && r->HasCapturedWorldFrame();
}

bool HasRuntimeCapturedFullFrame(const Runtime2DApp& app) noexcept {
    const Renderer2D* r = app.Renderer();
    return r != nullptr && r->HasCapturedFullFrame();
}

Result<void> ReadbackRuntimeWorldCaptureRGBA8(Runtime2DApp& app, Span<uint8_t> outRgba) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr || coord->impl == nullptr || !app.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 133u));
    }
    return coord->impl->renderer.ReadbackWorldCaptureRGBA8(outRgba);
}

Result<void> ReadbackRuntimeFullFrameCaptureRGBA8(Runtime2DApp& app, Span<uint8_t> outRgba) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr || coord->impl == nullptr || !app.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 134u));
    }
    return coord->impl->renderer.ReadbackFullFrameCaptureRGBA8(outRgba);
}

FramePathTelemetry QueryRuntimeFramePathTelemetry(const Runtime2DApp& app) noexcept {
    const Renderer2D* r = app.Renderer();
    return r != nullptr ? r->LastFramePathTelemetry() : FramePathTelemetry{};
}

Result<void> SetRuntimeWorldYSortRange(Runtime2DApp& app, float minY, float maxY, bool invertY) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr || coord->impl == nullptr || !app.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 134u));
    }
    return coord->impl->renderer.SetWorldYSortRange(minY, maxY, invertY);
}

void ClearRuntimeWorldYSortRange(Runtime2DApp& app) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord != nullptr && coord->impl != nullptr) {
        coord->impl->renderer.ClearWorldYSortRange();
    }
}

bool IsRuntimeWorldYSortEnabled(const Runtime2DApp& app) noexcept {
    const Renderer2D* r = app.Renderer();
    return r != nullptr && r->IsWorldYSortEnabled();
}

render::BatchBreakStats QueryRuntimeLastBatchBreakStats(const Runtime2DApp& app) noexcept {
    const Renderer2D* r = app.Renderer();
    return r != nullptr ? r->QueryLastBatchBreakStats() : render::BatchBreakStats{};
}

Result<void> SetRuntimeOffscreenTargetCamera(Runtime2DApp& app, uint32_t targetSlot,
                                             const OffscreenCameraConfig& camera) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr || coord->impl == nullptr || !app.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 135u));
    }
    if (targetSlot == 0u || !isfinite(camera.position.x) || !isfinite(camera.position.y) || !isfinite(camera.zoom) ||
        camera.zoom <= 0.0f || !isfinite(camera.rotationRad)) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid offscreen target camera parameters", targetSlot));
    }
    Runtime2DAppImpl& impl = *coord->impl;
    if (!impl.livePresentation.bundle) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "presentation runtime uninitialized", targetSlot));
    }
    const auto& b = *impl.livePresentation.bundle;
    const int32_t recIdx = FindOffscreenRecordIndex(b, targetSlot);
    if (recIdx < 0) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::NotFound, "offscreen target slot not found", targetSlot));
    }
    const auto& rec = b.offscreenTargets[static_cast<size_t>(recIdx)];
    if (camera.hasViewportRect &&
        (!isfinite(camera.viewportRect.position.x) || !isfinite(camera.viewportRect.position.y) ||
         !isfinite(camera.viewportRect.size.x) || !isfinite(camera.viewportRect.size.y) ||
         !isfinite(camera.viewportRect.End().x) || !isfinite(camera.viewportRect.End().y))) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "non-finite offscreen viewport", targetSlot);
    }
    rhi::Rect2D viewport{};
    bool empty = false;
    ComputeClampedViewport(camera, rec.width, rec.height, viewport, empty);
    if (!empty) {
        const auto projection = BuildOffscreenCameraTransforms(camera, viewport);
        if (projection.IsErr()) {
            return projection.GetError();
        }
    }
    OffscreenTargetCameraState* camSt = FindOrCreateCameraState(*coord, targetSlot);
    if (camSt == nullptr) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::OutOfCapacity, "offscreen camera slot table full", targetSlot));
    }
    if (camSt->cameraGeneration == UINT64_MAX) {
        return MakeRuntimeError(ErrorCode::Overflow, "offscreen camera generation exhausted", targetSlot);
    }
    camSt->configured = true;
    camSt->targetSlot = targetSlot;
    camSt->config = camera;
    ++camSt->cameraGeneration;
    camSt->dirty = true;
    camSt->status.targetSlot = targetSlot;
    camSt->status.active = rec.active;
    camSt->status.hasCamera = true;
    camSt->status.width = rec.width;
    camSt->status.height = rec.height;
    return Result<void>::Success();
}

Result<void> ClearRuntimeOffscreenTargetCamera(Runtime2DApp& app, uint32_t targetSlot) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr || coord->impl == nullptr || !app.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 136u));
    }
    OffscreenTargetCameraState* camSt = FindCameraStateBySlot(*coord, targetSlot);
    if (camSt == nullptr || !camSt->configured) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::NotFound, "offscreen target camera not configured", targetSlot));
    }
    camSt->configured = false;
    camSt->dirty = false;
    camSt->status.hasCamera = false;
    return Result<void>::Success();
}

Result<void> ReadbackRuntimeOffscreenTargetRGBA8(Runtime2DApp& app, uint32_t targetSlot,
                                                 Span<uint8_t> outRgba) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr || coord->impl == nullptr || !app.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 137u));
    }
    Runtime2DAppImpl& impl = *coord->impl;
    if (!impl.livePresentation.bundle) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "presentation runtime uninitialized", targetSlot));
    }
    const auto& b = *impl.livePresentation.bundle;
    const int32_t recIdx = FindOffscreenRecordIndex(b, targetSlot);
    if (recIdx < 0) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::NotFound, "offscreen target slot not found", targetSlot));
    }
    const auto& rec = b.offscreenTargets[static_cast<size_t>(recIdx)];
    return impl.renderer.ReadbackTextureRGBA8(rec.gpuTexture, rec.width, rec.height, outRgba);
}

Result<OffscreenTargetRenderStatus> QueryRuntimeOffscreenTargetStatus(const Runtime2DApp& app,
                                                                      uint32_t targetSlot) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr || coord->impl == nullptr || !app.IsInitialized()) {
        return Result<OffscreenTargetRenderStatus>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 138u));
    }
    const Runtime2DAppImpl& impl = *coord->impl;
    if (!impl.livePresentation.bundle) {
        return Result<OffscreenTargetRenderStatus>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "presentation runtime uninitialized", targetSlot));
    }
    const auto& b = *impl.livePresentation.bundle;
    const int32_t recIdx = FindOffscreenRecordIndex(b, targetSlot);
    if (recIdx < 0) {
        return Result<OffscreenTargetRenderStatus>::Failure(
            MakeRuntimeError(ErrorCode::NotFound, "offscreen target slot not found", targetSlot));
    }
    const auto& rec = b.offscreenTargets[static_cast<size_t>(recIdx)];
    OffscreenTargetRenderStatus out{};
    if (const OffscreenTargetCameraState* camSt = FindCameraStateBySlot(*coord, targetSlot); camSt != nullptr) {
        out = camSt->status;
        out.hasCamera = camSt->configured;
    }
    out.targetSlot = rec.handle.slot;
    out.active = rec.active;
    out.width = rec.width;
    out.height = rec.height;
    out.contentVersion = rec.contentVersion;
    return Result<OffscreenTargetRenderStatus>::Success(out);
}

OffscreenRecoveryReport QueryRuntimeOffscreenRecoveryReport(const Runtime2DApp& app) noexcept {
    const OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    auto report = coord != nullptr ? coord->lastRecoveryReport : OffscreenRecoveryReport{};
    // A later UI or VFX rebind can still roll back the whole group after the
    // renderer has rebuilt every offscreen target. Only attached targets count.
    if (app.IsDeviceLost()) {
        report.allRecovered = false;
        report.recoveredTargetCount = 0u;
        if (report.firstError.IsOk()) {
            report.firstError = MakeRuntimeError(ErrorCode::DeviceLost, "offscreen targets detached", 0u);
        }
        if (coord != nullptr && coord->impl != nullptr && coord->impl->livePresentation.bundle) {
            const auto& targets = coord->impl->livePresentation.bundle->offscreenTargets;
            report.totalActiveTargets = 0u;
            for (size_t i = 0u; i < targets.Size(); ++i) {
                if (targets[i].active && targets[i].handle.IsValid()) {
                    ++report.totalActiveTargets;
                }
            }
        }
    }
    return report;
}

Result<OffscreenSlotHitInfo> HitTestRuntimeNovaViewLogical(const Runtime2DApp& app, Vec2 logicalPoint) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr || coord->impl == nullptr || !app.IsInitialized()) {
        return Result<OffscreenSlotHitInfo>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 139u));
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    const Runtime2DAppImpl& impl = *coord->impl;
    if (!impl.livePresentation.bundle) {
        return Result<OffscreenSlotHitInfo>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "presentation runtime uninitialized", 139u));
    }
    const auto& b = *impl.livePresentation.bundle;
    const uint64_t surfRev = impl.screenAdapter.MetricsRevision() > 0u ? impl.screenAdapter.MetricsRevision() : 1u;
    const float dpr = impl.dpr > 0.0f ? impl.dpr : 1.0f;
    const ui_presentation::SlotHitResult raw = b.uiBridge.HitTestLogical(logicalPoint, dpr, surfRev);
    OffscreenSlotHitInfo out{};
    out.hit = raw.hit;
    out.rejectReason = raw.rejectReason;
    out.documentSlot = raw.documentSlot;
    out.slotIndex = raw.slotIndex;
    out.presentationToken = raw.presentationToken;
    out.sourcePoint = raw.sourcePoint;
    out.uvPoint = raw.uvPoint;
    out.targetPixelPoint = raw.targetPixelPoint;
    out.worldPoint = raw.worldPoint;
    out.hasWorldPoint = raw.hasWorldPoint;
    if (raw.hit) {
        const Span<const ui_presentation::PublishedSlotHitRecord> recs = b.uiBridge.PublishedHitRecords();
        for (size_t i = 0u; i < recs.Size(); ++i) {
            if (recs[i].identity.documentSlot == raw.documentSlot && recs[i].slotIndex == raw.slotIndex) {
                out.targetSlot = recs[i].sampleTargetSlot;
                break;
            }
        }
    }
    return Result<OffscreenSlotHitInfo>::Success(out);
#else
    (void)logicalPoint;
    return Result<OffscreenSlotHitInfo>::Failure(
        MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time", 139u));
#endif
}

Result<OffscreenSlotHitInfo> ClickRuntimeNovaViewLogical(Runtime2DApp& app, Vec2 logicalPoint,
                                                         uint32_t pointerId) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr || coord->impl == nullptr || !app.IsInitialized()) {
        return Result<OffscreenSlotHitInfo>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 140u));
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    Runtime2DAppImpl& impl = *coord->impl;
    if (!impl.livePresentation.bundle) {
        return Result<OffscreenSlotHitInfo>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "presentation runtime uninitialized", 140u));
    }
    if (!app.IsFocused() || !app.CanAcceptUiInput() || app.IsDeviceLost()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "offscreen input suspended", 140u);
    }
    auto& b = *impl.livePresentation.bundle;
    const uint64_t surfRev = impl.screenAdapter.MetricsRevision() > 0u ? impl.screenAdapter.MetricsRevision() : 1u;
    const float dpr = impl.dpr > 0.0f ? impl.dpr : 1.0f;
    Result<ui_presentation::SlotHitResult> down = b.uiBridge.ProcessPointerDown(pointerId, logicalPoint, dpr, surfRev);
    if (down.IsErr()) {
        return down.GetError();
    }
    const ui_presentation::SlotHitResult raw = down.Value();
    if (raw.hit) {
        (void)b.uiBridge.ProcessPointerUp(pointerId, logicalPoint, dpr, surfRev);
    }
    OffscreenSlotHitInfo out{};
    out.hit = raw.hit;
    out.rejectReason = raw.rejectReason;
    out.documentSlot = raw.documentSlot;
    out.slotIndex = raw.slotIndex;
    out.presentationToken = raw.presentationToken;
    out.sourcePoint = raw.sourcePoint;
    out.uvPoint = raw.uvPoint;
    out.targetPixelPoint = raw.targetPixelPoint;
    out.worldPoint = raw.worldPoint;
    out.hasWorldPoint = raw.hasWorldPoint;
    if (raw.hit) {
        const Span<const ui_presentation::PublishedSlotHitRecord> recs = b.uiBridge.PublishedHitRecords();
        for (size_t i = 0u; i < recs.Size(); ++i) {
            if (recs[i].identity.documentSlot == raw.documentSlot && recs[i].slotIndex == raw.slotIndex) {
                out.targetSlot = recs[i].sampleTargetSlot;
                break;
            }
        }
    }
    return Result<OffscreenSlotHitInfo>::Success(out);
#else
    (void)logicalPoint;
    (void)pointerId;
    return Result<OffscreenSlotHitInfo>::Failure(
        MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time", 140u));
#endif
}

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
void SetRuntimeOffscreenUploadFaultForTest(Runtime2DApp& app, uint32_t targetSlot, bool failNextUpload) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr || targetSlot == 0u) {
        return;
    }
    if (OffscreenTargetCameraState* camSt = FindOrCreateCameraState(*coord, targetSlot); camSt != nullptr) {
        camSt->failNextUploadForTest = failNextUpload;
    }
}

void SetRuntimeOffscreenRebuildAllocFaultForTest(Runtime2DApp& app, uint32_t targetSlot,
                                                 bool failNextRebuild) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr || targetSlot == 0u) {
        return;
    }
    if (OffscreenTargetCameraState* camSt = FindOrCreateCameraState(*coord, targetSlot); camSt != nullptr) {
        camSt->failNextRebuildForTest = failNextRebuild;
    }
}

void SetRuntimeOffscreenRebuildOrdinalFaultForTest(Runtime2DApp& app, uint32_t activeTargetOrdinal,
                                                   bool failNextRebuild) noexcept {
    OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr) {
        return;
    }
    coord->failRebuildOrdinalForTest = failNextRebuild ? activeTargetOrdinal : UINT32_MAX;
}
#endif

// ---- Wave 10: Painter2D Procedural Game Shape & Overlay Facades -----------

void ClearRuntimeProceduralOverlays(Runtime2DApp& app) noexcept {
    if (OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer()); coord != nullptr) {
        coord->ClearProceduralOverlays();
    }
}

uint32_t RuntimeProceduralOverlayCount(const Runtime2DApp& app) noexcept {
    const OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr || coord->impl == nullptr || !app.IsInitialized()) {
        return 0u;
    }
    if (coord->proceduralOverlayWorldKey != 0u && coord->proceduralOverlayWorldKey != coord->impl->activeWorldKey) {
        return 0u;
    }
    return static_cast<uint32_t>(coord->proceduralOverlays.Size());
}

render::geometry::PainterStats QueryRuntimeProceduralOverlayStats(const Runtime2DApp& app) noexcept {
    const OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr || coord->impl == nullptr || !app.IsInitialized()) {
        return render::geometry::PainterStats{};
    }
    return coord->lastCombinedOverlayStats;
}

render::geometry::GeometryCacheStats QueryRuntimeProceduralOverlayCacheStats(const Runtime2DApp& app) noexcept {
    const OffscreenCoordinator* coord = FindCoordinatorByRenderer(app.Renderer());
    if (coord == nullptr || coord->impl == nullptr || !app.IsInitialized()) {
        return render::geometry::GeometryCacheStats{};
    }
    return coord->proceduralCache.Stats();
}

Result<void> EnqueueRuntimeRoundedRectAA(Runtime2DApp& app, bool screenSpace, Rect2 rect, float cornerRadius,
                                         uint32_t colorRgba, float fringeWidthPx, int16_t sortingLayer,
                                         int16_t zIndex) noexcept {
    ProceduralOverlayEntry entry{};
    entry.kind = ProceduralOverlayKind::RoundedRectAA;
    entry.screenSpace = screenSpace;
    entry.sortingLayer = sortingLayer;
    entry.zIndex = zIndex;
    entry.rect = rect;
    entry.cornerRadii = {cornerRadius, cornerRadius, cornerRadius, cornerRadius};
    entry.fringeWidthPx = fringeWidthPx;
    entry.fillStyle.colorRGBA = colorRgba;
    entry.fillStyle.aaMode = render::geometry::AAMode2D::Fringe1Px;
    return EnqueueValidatedProceduralOverlay(app, entry);
}

Result<void> EnqueueRuntimeStrokeRoundedRectAA(Runtime2DApp& app, bool screenSpace, Rect2 rect, float cornerRadius,
                                               float strokeWidth, uint32_t colorRgba, float fringeWidthPx,
                                               int16_t sortingLayer, int16_t zIndex) noexcept {
    ProceduralOverlayEntry entry{};
    entry.kind = ProceduralOverlayKind::StrokeRoundedRectAA;
    entry.screenSpace = screenSpace;
    entry.sortingLayer = sortingLayer;
    entry.zIndex = zIndex;
    entry.rect = rect;
    entry.cornerRadii = {cornerRadius, cornerRadius, cornerRadius, cornerRadius};
    entry.fringeWidthPx = fringeWidthPx;
    entry.strokeStyle.strip.widthStart = strokeWidth;
    entry.strokeStyle.strip.widthEnd = strokeWidth;
    entry.strokeStyle.strip.colorStartRGBA = colorRgba;
    entry.strokeStyle.strip.colorEndRGBA = colorRgba;
    entry.strokeStyle.aaMode = render::geometry::AAMode2D::Fringe1Px;
    return EnqueueValidatedProceduralOverlay(app, entry);
}

Result<void> EnqueueRuntimeAnnularSector(Runtime2DApp& app, bool screenSpace, Vec2 center, float innerRadius,
                                         float outerRadius, float startAngleRad, float sweepAngleRad,
                                         uint32_t colorRgba, uint32_t segmentCount, int16_t sortingLayer,
                                         int16_t zIndex) noexcept {
    ProceduralOverlayEntry entry{};
    entry.kind = ProceduralOverlayKind::AnnularSector;
    entry.screenSpace = screenSpace;
    entry.sortingLayer = sortingLayer;
    entry.zIndex = zIndex;
    entry.center = center;
    entry.innerRadius = innerRadius;
    entry.outerRadius = outerRadius;
    entry.startAngleRad = startAngleRad;
    entry.sweepOrProgress = sweepAngleRad;
    entry.segmentCount = segmentCount;
    entry.fillStyle.colorRGBA = colorRgba;
    return EnqueueValidatedProceduralOverlay(app, entry);
}

Result<void> EnqueueRuntimeRadialCooldown(Runtime2DApp& app, bool screenSpace, Vec2 center, float innerRadius,
                                          float outerRadius, float progress01, uint32_t colorRgba,
                                          float startAngleRad, bool clockwise, uint32_t segmentCount,
                                          int16_t sortingLayer, int16_t zIndex) noexcept {
    ProceduralOverlayEntry entry{};
    entry.kind = ProceduralOverlayKind::RadialCooldown;
    entry.screenSpace = screenSpace;
    entry.sortingLayer = sortingLayer;
    entry.zIndex = zIndex;
    entry.center = center;
    entry.innerRadius = innerRadius;
    entry.outerRadius = outerRadius;
    entry.startAngleRad = startAngleRad;
    entry.sweepOrProgress = progress01;
    entry.clockwise = clockwise;
    entry.segmentCount = segmentCount;
    entry.fillStyle.colorRGBA = colorRgba;
    return EnqueueValidatedProceduralOverlay(app, entry);
}

Result<void> EnqueueRuntimeCubicBezier(Runtime2DApp& app, bool screenSpace, Vec2 p0, Vec2 control1, Vec2 control2,
                                       Vec2 p1, float strokeWidth, uint32_t colorRgba, uint32_t fixedSegments,
                                       int16_t sortingLayer, int16_t zIndex) noexcept {
    if (!isfinite(strokeWidth) || strokeWidth <= 0.0f) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "cubic bezier overlay requires positive strokeWidth", 188u);
    }
    ProceduralOverlayEntry entry{};
    entry.kind = ProceduralOverlayKind::CubicBezier;
    entry.screenSpace = screenSpace;
    entry.sortingLayer = sortingLayer;
    entry.zIndex = zIndex;
    entry.p0 = p0;
    entry.c1 = control1;
    entry.c2 = control2;
    entry.p1 = p1;
    entry.segmentCount = fixedSegments;
    entry.strokeStyle.strip.widthStart = strokeWidth;
    entry.strokeStyle.strip.widthEnd = strokeWidth;
    entry.strokeStyle.strip.colorStartRGBA = colorRgba;
    entry.strokeStyle.strip.colorEndRGBA = colorRgba;
    return EnqueueValidatedProceduralOverlay(app, entry);
}

Result<void> EnqueueRuntimeDashedPolyline(Runtime2DApp& app, bool screenSpace, Span<const Vec2> points, bool closed,
                                          float dashLength, float gapLength, float phaseOffset, float strokeWidth,
                                          uint32_t colorRgba, int16_t sortingLayer, int16_t zIndex) noexcept {
    if (!isfinite(strokeWidth) || strokeWidth <= 0.0f) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "dashed polyline overlay requires positive strokeWidth",
                                188u);
    }
    if (points.Size() < 2u || points.Size() > kMaxDashedOverlayPoints) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "dashed polyline requires 2..64 points", 188u);
    }
    ProceduralOverlayEntry entry{};
    entry.kind = ProceduralOverlayKind::DashedPolyline;
    entry.screenSpace = screenSpace;
    entry.sortingLayer = sortingLayer;
    entry.zIndex = zIndex;
    entry.closed = closed;
    entry.pointCount = static_cast<uint32_t>(points.Size());
    for (size_t i = 0u; i < points.Size(); ++i) {
        entry.points[i] = points[i];
    }
    entry.dashPattern.lengths[0] = dashLength;
    entry.dashPattern.lengths[1] = gapLength;
    entry.dashPattern.count = 2u;
    entry.dashPattern.phaseOffset = phaseOffset;
    entry.strokeStyle.strip.widthStart = strokeWidth;
    entry.strokeStyle.strip.widthEnd = strokeWidth;
    entry.strokeStyle.strip.colorStartRGBA = colorRgba;
    entry.strokeStyle.strip.colorEndRGBA = colorRgba;
    return EnqueueValidatedProceduralOverlay(app, entry);
}

Result<void> EnqueueRuntimeNineSlice(Runtime2DApp& app, bool screenSpace, const render::geometry::NineSliceDesc& desc,
                                     uint64_t textureAssetId, bool linearSampler, int16_t sortingLayer,
                                     int16_t zIndex) noexcept {
    ProceduralOverlayEntry entry{};
    entry.kind = ProceduralOverlayKind::NineSlice;
    entry.screenSpace = screenSpace;
    entry.sortingLayer = sortingLayer;
    entry.zIndex = zIndex;
    entry.textureAssetId = textureAssetId;
    entry.linearSampler = linearSampler;
    entry.nineSlice = desc;
    return EnqueueValidatedProceduralOverlay(app, entry);
}

Result<render::geometry::PainterStats> SubmitPainter2DToGraphics2D(
    render::geometry::Painter2D& painter, render::Graphics2D& graphics, const render::geometry::GeometrySubmitMeta& meta,
    const render::DrawSubmitOptions& baseOptions, render::geometry::GeometryRejectInfo* outReject) noexcept {
    if (!graphics.IsInitialized()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Graphics2D not initialized", 189u);
    }
    render::geometry::Graphics2DGeometrySink sink(graphics, baseOptions);
    return painter.Submit(sink, meta, render::geometry::GeometryBatchLimits{}, outReject);
}

} // namespace nova::runtime2d
