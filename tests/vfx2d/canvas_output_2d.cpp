#include "canvas_output_2d.hpp"

#include <math.h>

namespace nova::vfx::adapter2d {

namespace {

[[nodiscard]] Error MakeAdapterError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("VFX.CanvasOutput2D"), StringView(message), position};
}

[[nodiscard]] bool IsFiniteF32(float v) noexcept { return isfinite(v) != 0; }

[[nodiscard]] float ClampUnitDepth(float z) noexcept {
    if (!(z > 0.0f)) {
        return 0.0f;
    }
    if (z > 1.0f) {
        return 1.0f;
    }
    return z;
}

[[nodiscard]] render::DrawGroupMode ResolveDrawGroupMode(const OutputConfig& cfg) noexcept {
    switch (cfg.drawOrderMode) {
        case DrawOrderMode::NormalPainterOrder:
            return render::DrawGroupMode::NormalPainterOrder;
        case DrawOrderMode::TransparentDepthBackToFront:
            return render::DrawGroupMode::TransparentDepthBackToFront;
        case DrawOrderMode::ExplicitDepthOpaqueFrontToBack:
            return render::DrawGroupMode::ExplicitDepthOpaqueFrontToBack;
        case DrawOrderMode::LocalYSort:
            return render::DrawGroupMode::LocalYSort;
        case DrawOrderMode::Auto:
        default:
            return cfg.sortBackToFront ? render::DrawGroupMode::TransparentDepthBackToFront
                                       : render::DrawGroupMode::NormalPainterOrder;
    }
}

[[nodiscard]] rhi::RenderPipelineHandle ResolveFallbackInstancedPipeline(const Canvas2DExtractionContext& domainCtx,
                                                                         uint8_t blendMode) noexcept {
    if (IsValidBlendMode(blendMode) && domainCtx.fallbackInstancedPipelines[blendMode].IsValid()) {
        return domainCtx.fallbackInstancedPipelines[blendMode];
    }
    return domainCtx.fallbackInstancedPipeline;
}

[[nodiscard]] rhi::RenderPipelineHandle ResolveFallbackMeshPipeline(const Canvas2DExtractionContext& domainCtx,
                                                                    uint8_t blendMode) noexcept {
    if (IsValidBlendMode(blendMode) && domainCtx.fallbackMeshPipelines[blendMode].IsValid()) {
        return domainCtx.fallbackMeshPipelines[blendMode];
    }
    return domainCtx.fallbackMeshPipeline;
}

[[nodiscard]] Result<void> ActivateTargetCanvas(Canvas2DExtractionContext& domainCtx,
                                                CanvasTarget target) noexcept {
    if (domainCtx.composer == nullptr) {
        return Result<void>::Success();
    }
    const uint16_t canvasId =
        target == CanvasTarget::ScreenCanvas ? domainCtx.screenCanvasId : domainCtx.worldCanvasId;
    return domainCtx.composer->ActivateCanvas(*domainCtx.graphics, canvasId);
}

[[nodiscard]] Vec2 TransformLocal2D(Vec2 local, const EffectInstanceState& inst) noexcept {
    const float sx = local.x * inst.worldScale.x;
    const float sy = local.y * inst.worldScale.y;
    float s = 0.0f;
    float c = 1.0f;
    DeterministicSinCos(inst.worldRotation, s, c);
    return Vec2(inst.worldPosition.x + sx * c - sy * s, inst.worldPosition.y + sx * s + sy * c);
}

[[nodiscard]] const OutputConfig* ResolveLiveOutput(const Canvas2DExtractionContext& domainCtx,
                                                    const EffectInstanceState& inst,
                                                    const OutputConfig& outCfg) noexcept {
    if (domainCtx.outputOverrides != nullptr && domainCtx.outputOverrideCount > 0u) {
        for (uint32_t i = 0u; i < domainCtx.outputOverrideCount; ++i) {
            const OutputBindingOverride2D& ov = domainCtx.outputOverrides[i];
            if (ov.instanceGeneration == inst.instanceHandle.generation && ov.emitterIndex == inst.emitterIndex &&
                ov.outputIndex == inst.outputIndex && ov.config.type == outCfg.type) {
                return &ov.config;
            }
        }
    }
    return &outCfg;
}

struct ViewportProjectionInfo {
    bool conservative = false;
    bool completelyCulled = false;
    Mat3 canvasToScreen = Mat3::Identity();
    float screenScaleX = 1.0f;
    float screenScaleY = 1.0f;
    float minX = 0.0f;
    float minY = 0.0f;
    float maxX = 0.0f;
    float maxY = 0.0f;
};

void ComputeMatrixAxisScales(const Mat3& m, float& outScaleX, float& outScaleY) noexcept {
    const Vec2 o = m.ApplyPoint(Vec2(0.0f, 0.0f));
    const Vec2 ex = m.ApplyPoint(Vec2(1.0f, 0.0f)) - o;
    const Vec2 ey = m.ApplyPoint(Vec2(0.0f, 1.0f)) - o;
    const float sx = sqrtf(ex.x * ex.x + ex.y * ex.y);
    const float sy = sqrtf(ey.x * ey.x + ey.y * ey.y);
    outScaleX = (IsFiniteF32(sx) && sx > 0.0f) ? sx : 1.0f;
    outScaleY = (IsFiniteF32(sy) && sy > 0.0f) ? sy : 1.0f;
}

[[nodiscard]] ViewportProjectionInfo EvaluateViewportCulling(Canvas2DExtractionContext& domainCtx,
                                                             const EffectInstanceState& inst,
                                                             CanvasTarget target) noexcept {
    ViewportProjectionInfo info{};
    const uint16_t canvasId =
        target == CanvasTarget::ScreenCanvas ? domainCtx.screenCanvasId : domainCtx.worldCanvasId;
    const render::CanvasEntry2D* canvasEntry =
        domainCtx.composer != nullptr ? domainCtx.composer->FindCanvas(canvasId) : nullptr;
    const float effectiveDpr =
        (canvasEntry != nullptr && IsFiniteF32(canvasEntry->effectiveDpr) && canvasEntry->effectiveDpr > 0.0f)
            ? canvasEntry->effectiveDpr
            : 1.0f;

    if (target == CanvasTarget::WorldCanvas && domainCtx.worldCameraView != nullptr &&
        domainCtx.worldCameraView->projection.valid) {
        info.canvasToScreen = domainCtx.worldCameraView->projection.worldToScreen;
    } else if (canvasEntry != nullptr && canvasEntry->cameraBound) {
        info.canvasToScreen = canvasEntry->projectionToScreen;
    } else {
        info.canvasToScreen = Mat3::Identity();
    }
    ComputeMatrixAxisScales(info.canvasToScreen, info.screenScaleX, info.screenScaleY);

    if (!domainCtx.enableViewportCulling) {
        return info;
    }

    if (domainCtx.hasExplicitViewportRect) {
        const Rect2& r = domainCtx.explicitViewportRect;
        if (!IsFiniteF32(r.position.x) || !IsFiniteF32(r.position.y) || !IsFiniteF32(r.size.x) ||
            !IsFiniteF32(r.size.y) || r.size.x < 0.0f || r.size.y < 0.0f) {
            info.conservative = true;
            ++domainCtx.outputsConservativeDrawn;
            return info;
        }
        info.minX = r.position.x;
        info.minY = r.position.y;
        info.maxX = r.position.x + r.size.x;
        info.maxY = r.position.y + r.size.y;
    } else if (canvasEntry != nullptr && canvasEntry->cameraBound) {
        const Vec2 sz = canvasEntry->screenLogicalSize;
        if (!IsFiniteF32(sz.x) || !IsFiniteF32(sz.y) || sz.x < 0.0f || sz.y < 0.0f) {
            info.conservative = true;
            ++domainCtx.outputsConservativeDrawn;
            return info;
        }
        info.minX = 0.0f;
        info.minY = 0.0f;
        info.maxX = sz.x;
        info.maxY = sz.y;
    } else if (target == CanvasTarget::WorldCanvas && domainCtx.worldCameraView != nullptr &&
               domainCtx.worldCameraView->projection.valid) {
        const Rect2& wb = domainCtx.worldCameraView->worldBounds;
        if (!IsFiniteF32(wb.position.x) || !IsFiniteF32(wb.position.y) || !IsFiniteF32(wb.size.x) ||
            !IsFiniteF32(wb.size.y) || wb.size.x < 0.0f || wb.size.y < 0.0f || !inst.worldBounds.hasGeometry ||
            inst.worldBounds.conservative) {
            info.conservative = true;
            ++domainCtx.outputsConservativeDrawn;
            return info;
        }
        const Mat3& gfxXform = domainCtx.graphics->CurrentTransform();
        const Vec2 corners[4] = {
            gfxXform.ApplyPoint(Vec2(inst.worldBounds.minPoint.x, inst.worldBounds.minPoint.y)),
            gfxXform.ApplyPoint(Vec2(inst.worldBounds.maxPoint.x, inst.worldBounds.minPoint.y)),
            gfxXform.ApplyPoint(Vec2(inst.worldBounds.minPoint.x, inst.worldBounds.maxPoint.y)),
            gfxXform.ApplyPoint(Vec2(inst.worldBounds.maxPoint.x, inst.worldBounds.maxPoint.y)),
        };
        float bMinX = corners[0].x;
        float bMaxX = corners[0].x;
        float bMinY = corners[0].y;
        float bMaxY = corners[0].y;
        for (uint32_t i = 0u; i < 4u; ++i) {
            if (!IsFiniteF32(corners[i].x) || !IsFiniteF32(corners[i].y)) {
                info.conservative = true;
                ++domainCtx.outputsConservativeDrawn;
                return info;
            }
            if (corners[i].x < bMinX) bMinX = corners[i].x;
            if (corners[i].x > bMaxX) bMaxX = corners[i].x;
            if (corners[i].y < bMinY) bMinY = corners[i].y;
            if (corners[i].y > bMaxY) bMaxY = corners[i].y;
        }
        const float wMaxX = wb.position.x + wb.size.x;
        const float wMaxY = wb.position.y + wb.size.y;
        if (bMaxX < wb.position.x || bMinX > wMaxX || bMaxY < wb.position.y || bMinY > wMaxY) {
            info.completelyCulled = true;
            ++domainCtx.outputsCulled;
            return info;
        }
        // Also intersect against active Graphics2D clip rect (previously skipped on worldCameraView path!).
        if (domainCtx.graphics->HasActiveClip()) {
            const render::ClipState2D clip = domainCtx.graphics->CurrentClipState();
            if (clip.empty || clip.rect.width == 0u || clip.rect.height == 0u) {
                info.completelyCulled = true;
                ++domainCtx.outputsCulled;
                return info;
            }
            const float invDpr = domainCtx.clipRectInPhysicalPixels ? (1.0f / effectiveDpr) : 1.0f;
            const float cMinX = static_cast<float>(clip.rect.x) * invDpr;
            const float cMinY = static_cast<float>(clip.rect.y) * invDpr;
            const float cMaxX =
                static_cast<float>(static_cast<int64_t>(clip.rect.x) + static_cast<int64_t>(clip.rect.width)) * invDpr;
            const float cMaxY =
                static_cast<float>(static_cast<int64_t>(clip.rect.y) + static_cast<int64_t>(clip.rect.height)) * invDpr;
            float sMinX = 0.0f;
            float sMaxX = 0.0f;
            float sMinY = 0.0f;
            float sMaxY = 0.0f;
            for (uint32_t i = 0u; i < 4u; ++i) {
                const Vec2 sp = info.canvasToScreen.ApplyPoint(corners[i]);
                if (!IsFiniteF32(sp.x) || !IsFiniteF32(sp.y)) {
                    info.conservative = true;
                    ++domainCtx.outputsConservativeDrawn;
                    return info;
                }
                if (i == 0u) {
                    sMinX = sMaxX = sp.x;
                    sMinY = sMaxY = sp.y;
                } else {
                    if (sp.x < sMinX) sMinX = sp.x;
                    if (sp.x > sMaxX) sMaxX = sp.x;
                    if (sp.y < sMinY) sMinY = sp.y;
                    if (sp.y > sMaxY) sMaxY = sp.y;
                }
            }
            if (sMaxX < cMinX || sMinX > cMaxX || sMaxY < cMinY || sMinY > cMaxY) {
                info.completelyCulled = true;
                ++domainCtx.outputsCulled;
            }
        }
        return info;
    } else {
        info.conservative = true;
        ++domainCtx.outputsConservativeDrawn;
        return info;
    }

    if (domainCtx.graphics->HasActiveClip()) {
        const render::ClipState2D clip = domainCtx.graphics->CurrentClipState();
        if (clip.empty || clip.rect.width == 0u || clip.rect.height == 0u) {
            info.completelyCulled = true;
            ++domainCtx.outputsCulled;
            return info;
        }
        const float invDpr = domainCtx.clipRectInPhysicalPixels ? (1.0f / effectiveDpr) : 1.0f;
        const float cMinX = static_cast<float>(clip.rect.x) * invDpr;
        const float cMinY = static_cast<float>(clip.rect.y) * invDpr;
        const float cMaxX =
            static_cast<float>(static_cast<int64_t>(clip.rect.x) + static_cast<int64_t>(clip.rect.width)) * invDpr;
        const float cMaxY =
            static_cast<float>(static_cast<int64_t>(clip.rect.y) + static_cast<int64_t>(clip.rect.height)) * invDpr;
        if (cMinX > info.minX) info.minX = cMinX;
        if (cMinY > info.minY) info.minY = cMinY;
        if (cMaxX < info.maxX) info.maxX = cMaxX;
        if (cMaxY < info.maxY) info.maxY = cMaxY;
        if (info.minX >= info.maxX || info.minY >= info.maxY) {
            info.completelyCulled = true;
            ++domainCtx.outputsCulled;
            return info;
        }
    }

    if (!inst.worldBounds.hasGeometry || inst.worldBounds.conservative) {
        info.conservative = true;
        ++domainCtx.outputsConservativeDrawn;
        return info;
    }

    const Mat3& gfxXform = domainCtx.graphics->CurrentTransform();
    const Vec2 rawCorners[4] = {
        Vec2(inst.worldBounds.minPoint.x, inst.worldBounds.minPoint.y),
        Vec2(inst.worldBounds.maxPoint.x, inst.worldBounds.minPoint.y),
        Vec2(inst.worldBounds.minPoint.x, inst.worldBounds.maxPoint.y),
        Vec2(inst.worldBounds.maxPoint.x, inst.worldBounds.maxPoint.y),
    };
    float sMinX = 0.0f;
    float sMaxX = 0.0f;
    float sMinY = 0.0f;
    float sMaxY = 0.0f;
    for (uint32_t i = 0u; i < 4u; ++i) {
        const Vec2 p = info.canvasToScreen.ApplyPoint(gfxXform.ApplyPoint(rawCorners[i]));
        if (!IsFiniteF32(p.x) || !IsFiniteF32(p.y)) {
            info.conservative = true;
            ++domainCtx.outputsConservativeDrawn;
            return info;
        }
        if (i == 0u) {
            sMinX = sMaxX = p.x;
            sMinY = sMaxY = p.y;
        } else {
            if (p.x < sMinX) sMinX = p.x;
            if (p.x > sMaxX) sMaxX = p.x;
            if (p.y < sMinY) sMinY = p.y;
            if (p.y > sMaxY) sMaxY = p.y;
        }
    }

    if (sMaxX < info.minX || sMinX > info.maxX || sMaxY < info.minY || sMinY > info.maxY) {
        info.completelyCulled = true;
        ++domainCtx.outputsCulled;
    }
    return info;
}

} // namespace

Result<void> CanvasQuadOutput2D::Initialize(AllocatorContext allocator, size_t initialCapacity) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeAdapterError(ErrorCode::InvalidArgument, "invalid allocator", 1u));
    }
    m_scratchInstances = Array<render::Instance2D>(allocator);
    if (initialCapacity > 0u && !m_scratchInstances.Reserve(initialCapacity)) {
        return Result<void>::Failure(MakeAdapterError(ErrorCode::OutOfMemory, "quad scratch reserve failed", 2u));
    }
    m_initialized = true;
    return Result<void>::Success();
}

Result<void> CanvasQuadOutput2D::ExtractCPU(const ParticleBufferSoA& particles, const EffectInstanceState& inst,
                                            RenderExtractionContext& ctx) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeAdapterError(ErrorCode::InvalidState, "CanvasQuadOutput2D not initialized", 1u));
    }
    if (ctx.userData != nullptr) {
        Canvas2DExtractionContext& preCtx = *static_cast<Canvas2DExtractionContext*>(ctx.userData);
        if (preCtx.deviceLost) {
            ++preCtx.outputsSkippedDeviceLost;
            return Result<void>::Failure(MakeAdapterError(ErrorCode::DeviceLost, "device lost", 15u));
        }
    }
    if (particles.aliveCount == 0u || !particles.HasAttr(Attr_Position)) {
        return Result<void>::Success();
    }
    if (ctx.userData == nullptr || inst.outputConfig == nullptr) {
        return Result<void>::Failure(
            MakeAdapterError(ErrorCode::InvalidArgument, "missing Canvas2DExtractionContext or OutputConfig", 2u));
    }

    Canvas2DExtractionContext& domainCtx = *static_cast<Canvas2DExtractionContext*>(ctx.userData);
    if (domainCtx.graphics == nullptr) {
        return Result<void>::Failure(MakeAdapterError(ErrorCode::InvalidArgument, "null Graphics2D", 3u));
    }

    const OutputConfig& outCfg = *inst.outputConfig;
    const OutputConfig& liveCfg = *ResolveLiveOutput(domainCtx, inst, outCfg);
    if (!IsValidBlendMode(liveCfg.blendMode)) {
        return Result<void>::Failure(MakeAdapterError(ErrorCode::InvalidArgument, "invalid blendMode in OutputConfig", 7u));
    }
    ++domainCtx.outputsEvaluated;
    const ViewportProjectionInfo vpInfo = EvaluateViewportCulling(domainCtx, inst, liveCfg.canvasTarget);
    if (vpInfo.completelyCulled) {
        return Result<void>::Success();
    }

    const Result<void> act = ActivateTargetCanvas(domainCtx, liveCfg.canvasTarget);
    if (act.IsErr()) {
        return act;
    }

    const size_t count = static_cast<size_t>(particles.aliveCount);
    m_scratchInstances.Clear();
    if (count > m_scratchInstances.Capacity()) {
        if (!m_scratchInstances.Reserve(count)) {
            return Result<void>::Failure(
                MakeAdapterError(ErrorCode::OutOfMemory, "quad scratch growth failed", 4u));
        }
    }

    const bool hasSize = particles.HasAttr(Attr_Size);
    const bool hasColor = particles.HasAttr(Attr_Color);
    const bool hasRot = particles.HasAttr(Attr_Rotation);
    const bool hasSubUv = particles.HasAttr(Attr_SubUV) && inst.subUvColumns > 0u && inst.subUvRows > 0u;
    const float invCols = hasSubUv ? (1.0f / static_cast<float>(inst.subUvColumns)) : 1.0f;
    const float invRows = hasSubUv ? (1.0f / static_cast<float>(inst.subUvRows)) : 1.0f;

    const Vec3* positions = particles.positions.Data();
    const Vec2* sizes = hasSize ? particles.sizes.Data() : nullptr;
    const uint32_t* colors = hasColor ? particles.colorsRGBA.Data() : nullptr;
    const float* rotations = hasRot ? particles.rotations.Data() : nullptr;
    const uint16_t* frames = hasSubUv ? particles.subUvFrames.Data() : nullptr;
    const uint32_t packedFlags =
        render::PackInstanceFlags(0u, render::ShapeType2D::Sprite, liveCfg.blendMode, 0u);
    const render::DrawGroupMode groupMode = ResolveDrawGroupMode(liveCfg);
    const bool clampDepth = (groupMode == render::DrawGroupMode::TransparentDepthBackToFront ||
                             groupMode == render::DrawGroupMode::ExplicitDepthOpaqueFrontToBack);

    double batchCoveragePx2 = 0.0;
    const double areaScale =
        static_cast<double>(vpInfo.screenScaleX) * static_cast<double>(vpInfo.screenScaleY);

    for (size_t i = 0u; i < count; ++i) {
        render::Instance2D quad{};
        Vec2 pos2(positions[i].x, positions[i].y);
        if (inst.localSpace) {
            pos2 = TransformLocal2D(pos2, inst);
        }
        quad.x = pos2.x;
        quad.y = pos2.y;
        const Vec2 sz = hasSize ? sizes[i] : Vec2(1.0f, 1.0f);
        quad.sx = inst.localSpace ? (sz.x * inst.worldScale.x) : sz.x;
        quad.sy = inst.localSpace ? (sz.y * inst.worldScale.y) : sz.y;
        quad.rotation = (hasRot ? rotations[i] : 0.0f) + (inst.localSpace ? inst.worldRotation : 0.0f);
        const float rawZ = liveCfg.zDepth + positions[i].z;
        quad.zDepth = clampDepth ? ClampUnitDepth(rawZ) : rawZ;
        quad.colorRGBA = EncodeColorForBlendMode(hasColor ? colors[i] : 0xFFFFFFFFu, liveCfg.blendMode);
        quad.packedFlags = packedFlags;

        if (hasSubUv) {
            const uint32_t frame = static_cast<uint32_t>(frames[i]);
            const uint32_t col = frame % inst.subUvColumns;
            const uint32_t row = (frame / inst.subUvColumns) % inst.subUvRows;
            quad.u0 = static_cast<float>(col) * invCols;
            quad.v0 = static_cast<float>(row) * invRows;
            quad.u1 = static_cast<float>(col + 1u) * invCols;
            quad.v1 = static_cast<float>(row + 1u) * invRows;
        } else {
            quad.u0 = 0.0f;
            quad.v0 = 0.0f;
            quad.u1 = 1.0f;
            quad.v1 = 1.0f;
        }
        batchCoveragePx2 += static_cast<double>(fabsf(quad.sx)) * static_cast<double>(fabsf(quad.sy)) * areaScale;
        (void)m_scratchInstances.TryPushBack(quad);
    }
    domainCtx.particlesTraversed += static_cast<uint64_t>(count);

    render::DrawSubmitOptions opts{};
    opts.pipeline = liveCfg.pipeline.IsValid() ? liveCfg.pipeline
                                               : ResolveFallbackInstancedPipeline(domainCtx, liveCfg.blendMode);
    opts.sampler = liveCfg.sampler.IsValid() ? liveCfg.sampler : domainCtx.fallbackSampler;
    opts.materialBindingId = liveCfg.materialBindingId;
    opts.blendMode = liveCfg.blendMode;
    opts.sortingLayer = liveCfg.sortingLayer;
    opts.zIndex = liveCfg.zIndex;
    opts.groupOrder = liveCfg.groupOrder;
    opts.groupMode = groupMode;
    opts.explicitStableOrder = inst.stableOrder;
    opts.entityStableId = inst.instanceId;
    opts.isOpaque = liveCfg.isOpaque && IsOpaqueBlendMode(liveCfg.blendMode);

    const rhi::TextureHandle tex = liveCfg.texture.IsValid() ? liveCfg.texture : domainCtx.fallbackTexture;
    const Result<void> drawRes = domainCtx.graphics->DrawInstances(tex, m_scratchInstances.AsSpan(), opts);
    if (drawRes.IsErr()) {
        return drawRes;
    }

    ++domainCtx.quadBatchesSubmitted;
    domainCtx.quadInstancesSubmitted += static_cast<uint32_t>(count);
    domainCtx.quadUploadBytes += static_cast<uint64_t>(count) * static_cast<uint64_t>(sizeof(render::Instance2D));
    domainCtx.estimatedQuadCoveragePx2 += batchCoveragePx2;
    return Result<void>::Success();
}

Result<void> CanvasQuadOutput2D::RecordGPU(rhi::BufferHandle gpuParticleBuf, rhi::BufferHandle indirectArgsBuf,
                                           RenderContext&) noexcept {
    if (!gpuParticleBuf.IsValid() || !indirectArgsBuf.IsValid()) {
        return Result<void>::Failure(MakeAdapterError(ErrorCode::InvalidHandle, "invalid GPU particle buffers", 10u));
    }
    return Result<void>::Failure(
        MakeAdapterError(ErrorCode::UnsupportedPlatform, "GPU particle draw unavailable", 12u));
}

Result<void> CanvasTrailOutput2D::Initialize(AllocatorContext allocator, size_t initialPointCapacity) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeAdapterError(ErrorCode::InvalidArgument, "invalid allocator", 1u));
    }
    m_scratchVertices = Array<render::Vertex2D>(allocator);
    m_scratchIndices = Array<uint16_t>(allocator);
    if (initialPointCapacity >= 2u) {
        const size_t vertCap = initialPointCapacity * 2u;
        const size_t idxCap = (initialPointCapacity - 1u) * 6u;
        if (!m_scratchVertices.Reserve(vertCap) || !m_scratchIndices.Reserve(idxCap)) {
            return Result<void>::Failure(
                MakeAdapterError(ErrorCode::OutOfMemory, "trail scratch reserve failed", 2u));
        }
    }
    m_initialized = true;
    return Result<void>::Success();
}

Result<void> CanvasTrailOutput2D::ExtractCPU(const ParticleBufferSoA& particles, const EffectInstanceState& inst,
                                             RenderExtractionContext& ctx) noexcept {
    (void)particles;
    if (!m_initialized) {
        return Result<void>::Failure(
            MakeAdapterError(ErrorCode::InvalidState, "CanvasTrailOutput2D not initialized", 1u));
    }
    if (ctx.userData != nullptr) {
        Canvas2DExtractionContext& preCtx = *static_cast<Canvas2DExtractionContext*>(ctx.userData);
        if (preCtx.deviceLost) {
            ++preCtx.outputsSkippedDeviceLost;
            return Result<void>::Failure(MakeAdapterError(ErrorCode::DeviceLost, "device lost", 16u));
        }
    }
    if (inst.ribbonTrail == nullptr || inst.ribbonTrail->points.Size() < 2u) {
        return Result<void>::Success();
    }
    if (ctx.userData == nullptr || inst.outputConfig == nullptr) {
        return Result<void>::Failure(
            MakeAdapterError(ErrorCode::InvalidArgument, "missing Canvas2DExtractionContext or OutputConfig", 2u));
    }

    Canvas2DExtractionContext& domainCtx = *static_cast<Canvas2DExtractionContext*>(ctx.userData);
    if (domainCtx.graphics == nullptr) {
        return Result<void>::Failure(MakeAdapterError(ErrorCode::InvalidArgument, "null Graphics2D", 3u));
    }

    const OutputConfig& outCfg = *inst.outputConfig;
    const OutputConfig& liveCfg = *ResolveLiveOutput(domainCtx, inst, outCfg);
    if (!IsValidBlendMode(liveCfg.blendMode)) {
        return Result<void>::Failure(MakeAdapterError(ErrorCode::InvalidArgument, "invalid blendMode in OutputConfig", 8u));
    }
    ++domainCtx.outputsEvaluated;
    const ViewportProjectionInfo vpInfo = EvaluateViewportCulling(domainCtx, inst, liveCfg.canvasTarget);
    if (vpInfo.completelyCulled) {
        return Result<void>::Success();
    }

    const Result<void> act = ActivateTargetCanvas(domainCtx, liveCfg.canvasTarget);
    if (act.IsErr()) {
        return act;
    }

    const Span<const RibbonTrailPoint> pts = inst.ribbonTrail->points.AsSpan();
    const size_t n = pts.Size();
    const size_t vertCount = n * 2u;
    const size_t idxCount = (n - 1u) * 6u;
    if (vertCount > 65535u) {
        return Result<void>::Failure(
            MakeAdapterError(ErrorCode::OutOfCapacity, "ribbon vertex count exceeds uint16 index range", 4u));
    }

    m_scratchVertices.Clear();
    m_scratchIndices.Clear();
    if (vertCount > m_scratchVertices.Capacity() && !m_scratchVertices.Reserve(vertCount)) {
        return Result<void>::Failure(MakeAdapterError(ErrorCode::OutOfMemory, "trail vertex growth failed", 5u));
    }
    if (idxCount > m_scratchIndices.Capacity() && !m_scratchIndices.Reserve(idxCount)) {
        return Result<void>::Failure(MakeAdapterError(ErrorCode::OutOfMemory, "trail index growth failed", 6u));
    }

    const float invSegs = 1.0f / static_cast<float>(n - 1u);
    const double areaScale =
        static_cast<double>(vpInfo.screenScaleX) * static_cast<double>(vpInfo.screenScaleY);
    double trailCoveragePx2 = 0.0;
    Vec2 prevWorld{};
    float prevWidth = 0.0f;

    for (size_t i = 0u; i < n; ++i) {
        Vec2 pCurr(pts[i].position.x, pts[i].position.y);
        Vec2 pPrev = i > 0u ? Vec2(pts[i - 1u].position.x, pts[i - 1u].position.y) : pCurr;
        Vec2 pNext = (i + 1u) < n ? Vec2(pts[i + 1u].position.x, pts[i + 1u].position.y) : pCurr;
        if (inst.localSpace) {
            pCurr = TransformLocal2D(pCurr, inst);
            pPrev = TransformLocal2D(pPrev, inst);
            pNext = TransformLocal2D(pNext, inst);
        }

        if (i > 0u) {
            const float dx = pCurr.x - prevWorld.x;
            const float dy = pCurr.y - prevWorld.y;
            const double segLen = sqrt(static_cast<double>(dx) * static_cast<double>(dx) +
                                       static_cast<double>(dy) * static_cast<double>(dy));
            const double avgW = 0.5 * (static_cast<double>(fabsf(prevWidth)) + static_cast<double>(fabsf(pts[i].width)));
            trailCoveragePx2 += segLen * avgW * areaScale;
        }
        prevWorld = pCurr;
        prevWidth = pts[i].width;

        Vec2 tangent = pNext - pPrev;
        Vec2 dir(1.0f, 0.0f);
        (void)tangent.TryNormalize(dir);
        const Vec2 normal = dir.Perpendicular();
        const float halfW = pts[i].width * 0.5f;
        const float u = static_cast<float>(i) * invSegs;

        const uint32_t encodedColor = EncodeColorForBlendMode(pts[i].colorRGBA, liveCfg.blendMode);

        render::Vertex2D left{};
        left.x = pCurr.x + normal.x * halfW;
        left.y = pCurr.y + normal.y * halfW;
        left.colorRGBA = encodedColor;
        left.u = u;
        left.v = 0.0f;

        render::Vertex2D right{};
        right.x = pCurr.x - normal.x * halfW;
        right.y = pCurr.y - normal.y * halfW;
        right.colorRGBA = encodedColor;
        right.u = u;
        right.v = 1.0f;

        (void)m_scratchVertices.TryPushBack(left);
        (void)m_scratchVertices.TryPushBack(right);
    }
    domainCtx.trailPointsTraversed += static_cast<uint64_t>(n);

    for (size_t s = 0u; s + 1u < n; ++s) {
        const uint16_t v0 = static_cast<uint16_t>(s * 2u);
        const uint16_t v1 = static_cast<uint16_t>(s * 2u + 1u);
        const uint16_t v2 = static_cast<uint16_t>((s + 1u) * 2u);
        const uint16_t v3 = static_cast<uint16_t>((s + 1u) * 2u + 1u);
        (void)m_scratchIndices.TryPushBack(v0);
        (void)m_scratchIndices.TryPushBack(v1);
        (void)m_scratchIndices.TryPushBack(v2);
        (void)m_scratchIndices.TryPushBack(v2);
        (void)m_scratchIndices.TryPushBack(v1);
        (void)m_scratchIndices.TryPushBack(v3);
    }

    const render::DrawGroupMode groupMode = ResolveDrawGroupMode(liveCfg);
    const bool clampDepth = (groupMode == render::DrawGroupMode::TransparentDepthBackToFront ||
                             groupMode == render::DrawGroupMode::ExplicitDepthOpaqueFrontToBack);

    render::Mesh2DData mesh{};
    mesh.vertices = m_scratchVertices.AsSpan();
    mesh.indices16 = m_scratchIndices.AsSpan();
    mesh.indexFormat = rhi::IndexFormat::Uint16;
    mesh.vertexCount = static_cast<uint32_t>(vertCount);
    mesh.indexCount = static_cast<uint32_t>(idxCount);
    mesh.texture = liveCfg.texture.IsValid() ? liveCfg.texture : domainCtx.fallbackTexture;
    mesh.sampler = liveCfg.sampler.IsValid() ? liveCfg.sampler : domainCtx.fallbackSampler;
    mesh.pipeline =
        liveCfg.pipeline.IsValid() ? liveCfg.pipeline : ResolveFallbackMeshPipeline(domainCtx, liveCfg.blendMode);
    mesh.materialBindingId = liveCfg.materialBindingId;
    mesh.blendMode = liveCfg.blendMode;
    mesh.transform = Mat3::Identity();
    mesh.zDepth = clampDepth ? ClampUnitDepth(liveCfg.zDepth) : liveCfg.zDepth;
    mesh.isOpaque = liveCfg.isOpaque && IsOpaqueBlendMode(liveCfg.blendMode);

    const Result<void> drawRes = domainCtx.graphics->DrawMesh(mesh, liveCfg.sortingLayer, liveCfg.zIndex,
                                                              liveCfg.groupOrder, groupMode, inst.stableOrder,
                                                              inst.instanceId);
    if (drawRes.IsErr()) {
        return drawRes;
    }

    ++domainCtx.trailMeshesSubmitted;
    domainCtx.trailVerticesSubmitted += static_cast<uint32_t>(vertCount);
    domainCtx.trailIndicesSubmitted += static_cast<uint32_t>(idxCount);
    domainCtx.trailVertexUploadBytes +=
        static_cast<uint64_t>(vertCount) * static_cast<uint64_t>(sizeof(render::Vertex2D));
    domainCtx.trailIndexUploadBytes += static_cast<uint64_t>(idxCount) * static_cast<uint64_t>(sizeof(uint16_t));
    domainCtx.estimatedTrailCoveragePx2 += trailCoveragePx2;
    return Result<void>::Success();
}

Result<void> CanvasTrailOutput2D::RecordGPU(rhi::BufferHandle gpuParticleBuf, rhi::BufferHandle indirectArgsBuf,
                                            RenderContext&) noexcept {
    if (!gpuParticleBuf.IsValid() || !indirectArgsBuf.IsValid()) {
        return Result<void>::Failure(MakeAdapterError(ErrorCode::InvalidHandle, "invalid GPU ribbon buffers", 11u));
    }
    return Result<void>::Failure(
        MakeAdapterError(ErrorCode::UnsupportedPlatform, "GPU ribbon draw unavailable", 13u));
}

} // namespace nova::vfx::adapter2d
