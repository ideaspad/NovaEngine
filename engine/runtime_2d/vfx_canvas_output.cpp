#include "vfx_canvas_output.hpp"

#include <math.h>
#include <utility>

namespace nova::runtime2d {
namespace {

#if defined(__GNUC__) || defined(__clang__)
#define R2D_VFX_NOINLINE __attribute__((noinline))
#else
#define R2D_VFX_NOINLINE
#endif

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
[[nodiscard]] R2D_VFX_NOINLINE Error MakeVfxOutputErrorCode(ErrorCode code, uint32_t position = 0u) noexcept {
    return Error{code, StringView{}, StringView{}, position};
}
[[nodiscard]] inline Error MakeVfxOutputError(ErrorCode code, const char*, uint32_t position = 0u) noexcept {
    return MakeVfxOutputErrorCode(code, position);
}
#else
[[nodiscard]] R2D_VFX_NOINLINE Error MakeVfxOutputError(ErrorCode code, const char* message,
                                                        uint32_t position = 0u) noexcept {
    return Error{code, StringView("Runtime2D.VfxOutput"), StringView(message), position};
}
#endif

[[nodiscard]] bool IsFiniteF32(float v) noexcept { return isfinite(v) != 0; }

[[nodiscard]] float Clamp01F32(float v) noexcept {
    if (!(v > 0.0f)) {
        return 0.0f;
    }
    if (v > 1.0f) {
        return 1.0f;
    }
    return v;
}

[[nodiscard]] render::DrawGroupMode ResolveDrawGroupMode(const vfx::OutputConfig& cfg) noexcept {
    using Mode = render::DrawGroupMode;
    switch (vfx::CanvasDrawOrder(cfg)) {
        case vfx::DrawOrderMode::NormalPainterOrder: return Mode::NormalPainterOrder;
        case vfx::DrawOrderMode::TransparentDepthBackToFront: return Mode::TransparentDepthBackToFront;
        case vfx::DrawOrderMode::ExplicitDepthOpaqueFrontToBack: return Mode::ExplicitDepthOpaqueFrontToBack;
        case vfx::DrawOrderMode::LocalYSort: return Mode::LocalYSort;
        case vfx::DrawOrderMode::Auto: break;
    }
    return Mode::NormalPainterOrder;
}

[[nodiscard]] float ResolveDepth(float depth, render::DrawGroupMode mode) noexcept {
    if (mode == render::DrawGroupMode::TransparentDepthBackToFront ||
        mode == render::DrawGroupMode::ExplicitDepthOpaqueFrontToBack) {
        return depth < 0.0f ? 0.0f : (depth > 1.0f ? 1.0f : depth);
    }
    return depth;
}

[[nodiscard]] Result<void> ActivateTargetCanvas(VfxCanvasExtractionContext& domainCtx,
                                                vfx::CanvasTarget target) noexcept {
    if (domainCtx.composer == nullptr) {
        return Result<void>::Success();
    }
    const uint16_t canvasId =
        target == vfx::CanvasTarget::ScreenCanvas ? domainCtx.screenCanvasId : domainCtx.worldCanvasId;
    return domainCtx.composer->ActivateCanvas(*domainCtx.graphics, canvasId);
}

[[nodiscard]] Vec2 TransformLocal2D(Vec2 local, const vfx::EffectInstanceState& inst) noexcept {
    const float sx = local.x * inst.worldScale.x;
    const float sy = local.y * inst.worldScale.y;
    float s = 0.0f;
    float c = 1.0f;
    vfx::DeterministicSinCos(inst.worldRotation, s, c);
    return Vec2(inst.worldPosition.x + sx * c - sy * s, inst.worldPosition.y + sx * s + sy * c);
}

[[nodiscard]] Vec2 TransformLocalVector2D(Vec2 localVec, const vfx::EffectInstanceState& inst) noexcept {
    const float sx = localVec.x * inst.worldScale.x;
    const float sy = localVec.y * inst.worldScale.y;
    float s = 0.0f;
    float c = 1.0f;
    vfx::DeterministicSinCos(inst.worldRotation, s, c);
    return Vec2(sx * c - sy * s, sx * s + sy * c);
}

[[nodiscard]] bool ResolveEffectiveLocalSpace(bool authoredLocalSpace, const VfxRuntimeParamOverride* ov) noexcept {
    if (ov == nullptr || ov->simSpace == VfxSimSpaceOverride::Authored) {
        return authoredLocalSpace;
    }
    return ov->simSpace == VfxSimSpaceOverride::ForceLocal;
}

[[nodiscard]] const VfxRuntimeParamOverride* LookupRuntimeOverride(const VfxCanvasExtractionContext& domainCtx,
                                                                   const vfx::EffectInstanceState& inst) noexcept {
    if (domainCtx.runtimeOverrides == nullptr) {
        return nullptr;
    }
    const uint32_t playGen = inst.instanceHandle.generation;
    if (inst.instanceId == 0u || playGen == 0u) {
        return nullptr;
    }
    return domainCtx.runtimeOverrides->FindCommitted(inst.instanceId, playGen, inst.emitterIndex);
}

[[nodiscard]] Vec2 SafeNormal2D(Vec2 dir) noexcept {
    const float lenSq = dir.x * dir.x + dir.y * dir.y;
    if (lenSq <= 1e-8f) {
        return Vec2(0.0f, 1.0f);
    }
    const float invLen = 1.0f / sqrtf(lenSq);
    return Vec2(-dir.y * invLen, dir.x * invLen);
}

struct ResolvedOutputHandles {
    rhi::TextureHandle texture{};
    rhi::SamplerHandle sampler{};
    rhi::RenderPipelineHandle pipeline{};
};

[[nodiscard]] ResolvedOutputHandles ResolveLiveHandles(const VfxCanvasExtractionContext& domainCtx,
                                                       const vfx::EffectInstanceState& inst,
                                                       const vfx::OutputConfig& outCfg, uint32_t legacyOrdinal,
                                                       rhi::RenderPipelineHandle fallbackPipe) noexcept {
    const vfx::OutputConfig* liveCfg = &outCfg;
    rhi::TextureHandle fbTex = domainCtx.fallbackTexture;
    rhi::SamplerHandle fbSamp = domainCtx.fallbackSampler;
    rhi::RenderPipelineHandle fbPipe = fallbackPipe;

    if (domainCtx.outputSet != nullptr) {
        if (domainCtx.outputSet->FallbackTexture().IsValid()) {
            fbTex = domainCtx.outputSet->FallbackTexture();
        }
        if (domainCtx.outputSet->FallbackSampler().IsValid()) {
            fbSamp = domainCtx.outputSet->FallbackSampler();
        }
        const rhi::RenderPipelineHandle setPipe =
            outCfg.type == vfx::OutputType::CanvasTrail ? domainCtx.outputSet->FallbackMeshPipeline()
                                                        : domainCtx.outputSet->FallbackInstancedPipeline();
        if (setPipe.IsValid()) {
            fbPipe = setPipe;
        }
        if (const vfx::OutputConfig* bound = domainCtx.outputSet->FindBinding(
                inst.instanceHandle.generation, inst.emitterIndex, inst.outputIndex, outCfg.type)) {
            liveCfg = bound;
        } else if (setPipe.IsValid()) {
            // A committed rebuild owns the handles for this device. An unbound
            // child can inherit a CPU template containing old-device handles.
            liveCfg = nullptr;
        }
    } else if (domainCtx.outputOverrides != nullptr && domainCtx.outputOverrideCount > 0u) {
        for (uint32_t i = 0u; i < domainCtx.outputOverrideCount; ++i) {
            const VfxOutputBindingOverride& ov = domainCtx.outputOverrides[i];
            if (ov.instanceGeneration == inst.instanceHandle.generation && ov.emitterIndex == inst.emitterIndex &&
                ov.outputIndex == inst.outputIndex && ov.config.type == outCfg.type) {
                liveCfg = &ov.config;
                break;
            }
        }
    } else if (domainCtx.overrideOutputs != nullptr && legacyOrdinal < domainCtx.overrideOutputCount &&
               domainCtx.overrideOutputs[legacyOrdinal].type == outCfg.type) {
        liveCfg = &domainCtx.overrideOutputs[legacyOrdinal];
    }

    ResolvedOutputHandles handles{};
    handles.texture = liveCfg != nullptr && liveCfg->texture.IsValid() ? liveCfg->texture : fbTex;
    handles.sampler = liveCfg != nullptr && liveCfg->sampler.IsValid() ? liveCfg->sampler : fbSamp;
    handles.pipeline = liveCfg != nullptr && liveCfg->pipeline.IsValid() ? liveCfg->pipeline : fbPipe;
    if (vfx::IsValidBlendMode(outCfg.blendMode) &&
        (handles.pipeline == fbPipe || handles.pipeline == fallbackPipe)) {
        const auto& variants = outCfg.type == vfx::OutputType::CanvasTrail ? domainCtx.fallbackMeshPipelines
                                                                          : domainCtx.fallbackInstancedPipelines;
        if (variants[outCfg.blendMode].IsValid()) {
            handles.pipeline = variants[outCfg.blendMode];
        }
    }
    return handles;
}

struct ViewportProjectionInfo {
    bool hasKnownViewport = false;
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

[[nodiscard]] ViewportProjectionInfo EvaluateViewportCulling(VfxCanvasExtractionContext& domainCtx,
                                                             const vfx::EffectInstanceState& inst,
                                                             vfx::CanvasTarget target) noexcept {
    ViewportProjectionInfo info{};
    const uint16_t canvasId =
        target == vfx::CanvasTarget::ScreenCanvas ? domainCtx.screenCanvasId : domainCtx.worldCanvasId;
    const render::CanvasEntry2D* canvasEntry =
        domainCtx.composer != nullptr ? domainCtx.composer->FindCanvas(canvasId) : nullptr;
    const float effectiveDpr =
        (canvasEntry != nullptr && IsFiniteF32(canvasEntry->effectiveDpr) && canvasEntry->effectiveDpr > 0.0f)
            ? canvasEntry->effectiveDpr
            : 1.0f;

    if (target == vfx::CanvasTarget::WorldCanvas && domainCtx.worldCameraView != nullptr &&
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

    // 1. Determine base viewport rectangle in screen logical coordinates.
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
        info.hasKnownViewport = true;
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
        info.hasKnownViewport = true;
    } else if (target == vfx::CanvasTarget::WorldCanvas && domainCtx.worldCameraView != nullptr &&
               domainCtx.worldCameraView->projection.valid) {
        // World-space AABB culling via C11-01 CameraView2D when no canvas screenLogicalSize is bound.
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
        }
        // The camera bounds are world-space. A screen-space clip still has
        // to be tested against the projected emitter below.
        if (info.completelyCulled || !domainCtx.graphics->HasActiveClip()) {
            return info;
        }
    } else {
        // Viewport bounds unknown -> conservative draw (never drop potentially visible VFX).
        info.conservative = true;
        ++domainCtx.outputsConservativeDrawn;
        return info;
    }

    // 2. Intersect base viewport with active Graphics2D clip rectangle.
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
        const float cMaxX = static_cast<float>(static_cast<int64_t>(clip.rect.x) + clip.rect.width) * invDpr;
        const float cMaxY = static_cast<float>(static_cast<int64_t>(clip.rect.y) + clip.rect.height) * invDpr;
        if (!info.hasKnownViewport || cMinX > info.minX) info.minX = cMinX;
        if (!info.hasKnownViewport || cMinY > info.minY) info.minY = cMinY;
        if (!info.hasKnownViewport || cMaxX < info.maxX) info.maxX = cMaxX;
        if (!info.hasKnownViewport || cMaxY < info.maxY) info.maxY = cMaxY;
        if (info.minX >= info.maxX || info.minY >= info.maxY) {
            info.completelyCulled = true;
            ++domainCtx.outputsCulled;
            return info;
        }
    }

    // 3. Conservative draw when emitter bounds are missing or uncertain.
    if (!inst.worldBounds.hasGeometry || inst.worldBounds.conservative) {
        info.conservative = true;
        ++domainCtx.outputsConservativeDrawn;
        return info;
    }

    // 4. Transform emitter coarse bounds through Graphics2D transform + target canvas projection to screen space.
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

// ============================================================================
// Dynamic Runtime Parameter Overrides & Telemetry Helpers
// ============================================================================

bool VfxStretchedBillboardParams::IsValid() const noexcept {
    if (mode != VfxQuadAlignmentMode::Billboard && mode != VfxQuadAlignmentMode::VelocityStretched) {
        return false;
    }
    return IsFiniteF32(velocityStretchScale) && velocityStretchScale >= 0.0f && IsFiniteF32(lengthScale) &&
           lengthScale > 0.0f && IsFiniteF32(minStretchRatio) && minStretchRatio > 0.0f &&
           IsFiniteF32(maxStretchRatio) && maxStretchRatio >= minStretchRatio && maxStretchRatio <= 255.99f &&
           IsFiniteF32(minSpeedThreshold) && minSpeedThreshold >= 0.0f;
}

vfx::analytic::AnalyticStretchConfig VfxStretchedBillboardParams::ToAnalyticConfig(
    float referenceBaseLength) const noexcept {
    vfx::analytic::AnalyticStretchConfig cfg{};
    if (!IsEnabled()) {
        return cfg;
    }
    const float safeBase = (IsFiniteF32(referenceBaseLength) && referenceBaseLength > 0.0f) ? referenceBaseLength : 1.0f;
    cfg.enabled = true;
    cfg.lengthScale = lengthScale;
    cfg.velocityScale = velocityStretchScale / safeBase;
    cfg.maxStretch = maxStretchRatio;
    return cfg;
}

vfx::compute::ComputeStretchBillboardConfig VfxStretchedBillboardParams::ToComputeConfig(
    float referenceBaseLength) const noexcept {
    vfx::compute::ComputeStretchBillboardConfig cfg{};
    if (!IsEnabled()) {
        return cfg;
    }
    const float safeBase = (IsFiniteF32(referenceBaseLength) && referenceBaseLength > 0.0f) ? referenceBaseLength : 1.0f;
    cfg.enabled = true;
    cfg.lengthScale = lengthScale;
    cfg.speedScale = velocityStretchScale / safeBase;
    cfg.maxStretch = maxStretchRatio;
    return cfg;
}

bool VfxFlipbookParams::IsValid() const noexcept {
    if (cols == 0u || rows == 0u || cols > 255u || rows > 255u) {
        return false;
    }
    const uint32_t totalCells = static_cast<uint32_t>(cols) * static_cast<uint32_t>(rows);
    if (frameCount == 0u || static_cast<uint32_t>(frameCount) > totalCells) {
        return false;
    }
    if (startFrame > 255u || static_cast<uint32_t>(startFrame) >= totalCells) {
        return false;
    }
    if (!IsFiniteF32(fps) || fps < 0.0f || fps > 255.99f) {
        return false;
    }
    if (useFps && (!(fps > 0.0f) || vfx::analytic::EncodeAnalyticFixed8(fps) == 0u)) {
        return false;
    }
    return true;
}

vfx::analytic::AnalyticFlipbookConfig VfxFlipbookParams::ToAnalyticConfig() const noexcept {
    vfx::analytic::AnalyticFlipbookConfig cfg{};
    if (!IsValid()) {
        return cfg;
    }
    cfg.columns = cols;
    cfg.rows = rows;
    cfg.frameCount = frameCount;
    cfg.startFrame = startFrame;
    cfg.fps = useFps ? fps : 0.0f;
    cfg.loop = loop;
    cfg.randomStartFrame = randomStart;
    return cfg;
}

vfx::compute::ComputeFlipbookConfig VfxFlipbookParams::ToComputeConfig() const noexcept {
    vfx::compute::ComputeFlipbookConfig cfg{};
    if (!IsValid()) {
        return cfg;
    }
    cfg.cols = cols;
    cfg.rows = rows;
    cfg.frameCount = frameCount;
    cfg.startFrame = startFrame;
    cfg.fps = useFps ? fps : 0.0f;
    cfg.loop = loop;
    cfg.randomStartFrame = randomStart;
    return cfg;
}

VfxFlipbookEvalResult EvaluateVfxFlipbook(const VfxFlipbookParams& params, float ageSec, float normalizedAge,
                                          uint64_t instanceSeed, uint64_t emitterId, uint64_t birthSeq) noexcept {
    VfxFlipbookEvalResult out{};
    if (!params.IsValid() || (params.cols == 1u && params.rows == 1u)) {
        return out;
    }

    const uint32_t cols = params.cols;
    const uint32_t rows = params.rows;
    const uint32_t totalCells = cols * rows;
    const uint32_t effStart =
        static_cast<uint32_t>(params.startFrame) < totalCells ? static_cast<uint32_t>(params.startFrame)
                                                              : (totalCells - 1u);
    const uint32_t maxAvail = totalCells - effStart;
    uint32_t effFrames =
        (params.frameCount == 0u || static_cast<uint32_t>(params.frameCount) > maxAvail)
            ? maxAvail
            : static_cast<uint32_t>(params.frameCount);
    if (effFrames == 0u) {
        effFrames = 1u;
    }

    uint32_t rndOffset = 0u;
    if (params.randomStart) {
        const uint32_t h = vfx::VfxChannelRngWord(instanceSeed, emitterId, birthSeq,
                                                  vfx::analytic::kRngChannelFlipbookStart);
        rndOffset = h % effFrames;
    }

    uint32_t rawFrame = 0u;
    if (params.useFps && params.fps > 0.0f && IsFiniteF32(params.fps)) {
        const float safeAge = (IsFiniteF32(ageSec) && ageSec > 0.0f) ? ageSec : 0.0f;
        const float rawF = floorf(safeAge * params.fps);
        if (rawF > 0.0f) {
            if (rawF >= 4294967040.0f) {
                rawFrame = params.loop ? static_cast<uint32_t>(fmodf(rawF, static_cast<float>(effFrames)))
                                       : (effFrames - 1u);
            } else {
                rawFrame = static_cast<uint32_t>(rawF);
            }
        }
    } else {
        const float clampedU = Clamp01F32(normalizedAge);
        const uint32_t idx = static_cast<uint32_t>(floorf(clampedU * static_cast<float>(effFrames)));
        rawFrame = idx < effFrames ? idx : (effFrames - 1u);
    }

    const uint64_t combined = static_cast<uint64_t>(rndOffset) + static_cast<uint64_t>(rawFrame);
    const uint32_t localFrame =
        params.loop ? static_cast<uint32_t>(combined % static_cast<uint64_t>(effFrames))
                    : (combined < static_cast<uint64_t>(effFrames) ? static_cast<uint32_t>(combined)
                                                                   : (effFrames - 1u));
    const uint32_t cell = effStart + localFrame;
    const uint32_t col = cell % cols;
    const uint32_t row = cell / cols;

    const float invCols = 1.0f / static_cast<float>(cols);
    const float invRows = 1.0f / static_cast<float>(rows);

    out.active = true;
    out.frameIndex = localFrame;
    out.cellIndex = cell;
    out.col = col;
    out.row = row;
    out.uvMin = Vec2(Clamp01F32(static_cast<float>(col) * invCols), Clamp01F32(static_cast<float>(row) * invRows));
    out.uvMax =
        Vec2(Clamp01F32(static_cast<float>(col + 1u) * invCols), Clamp01F32(static_cast<float>(row + 1u) * invRows));
    return out;
}

Vec2 ApplyVfxFlipbookUv(const VfxFlipbookEvalResult& eval, Vec2 cornerUv) noexcept {
    if (!eval.active) {
        return cornerUv;
    }
    const float u = Clamp01F32(cornerUv.x);
    const float v = Clamp01F32(cornerUv.y);
    return Vec2(Clamp01F32(eval.uvMin.x + (eval.uvMax.x - eval.uvMin.x) * u),
                Clamp01F32(eval.uvMin.y + (eval.uvMax.y - eval.uvMin.y) * v));
}

bool VfxRuntimeParamOverride::IsValid() const noexcept {
    if (instanceId == 0u || playGeneration == 0u) {
        return false;
    }
    if (!IsFiniteF32(emissionRateScale) || emissionRateScale < 0.0f) {
        return false;
    }
    if (!IsFiniteF32(uniformScale) || uniformScale <= 0.0f) {
        return false;
    }
    if (simSpace != VfxSimSpaceOverride::Authored && simSpace != VfxSimSpaceOverride::ForceLocal &&
        simSpace != VfxSimSpaceOverride::ForceWorld) {
        return false;
    }
    return stretch.IsValid() && flipbook.IsValid();
}

uint32_t MultiplyVfxTintRGBA8(uint32_t colorRGBA, uint32_t tintRGBA) noexcept {
    if (tintRGBA == 0xFFFFFFFFu) {
        return colorRGBA;
    }
    uint32_t out = 0u;
    for (uint32_t shift = 0u; shift < 32u; shift += 8u) {
        const uint32_t c = (colorRGBA >> shift) & 255u;
        const uint32_t t = (tintRGBA >> shift) & 255u;
        out |= ((c * t + 127u) / 255u) << shift;
    }
    return out;
}

const char* VfxFallbackReasonName(VfxFallbackReason reason) noexcept {
    switch (reason) {
        case VfxFallbackReason::None: return "None";
        case VfxFallbackReason::AuthoredCpuOnly: return "AuthoredCpuOnly";
        case VfxFallbackReason::BackendUnbound: return "BackendUnbound";
        case VfxFallbackReason::ComputeDisabled: return "ComputeDisabled";
        case VfxFallbackReason::UnsupportedBackend: return "UnsupportedBackend";
        case VfxFallbackReason::MissingComputeFeature: return "MissingComputeFeature";
        case VfxFallbackReason::MissingStorageBuffer: return "MissingStorageBuffer";
        case VfxFallbackReason::MissingShaderVariant: return "MissingShaderVariant";
        case VfxFallbackReason::UnsupportedAssetShape: return "UnsupportedAssetShape";
        case VfxFallbackReason::AnalyticStatefulModule: return "AnalyticStatefulModule";
        case VfxFallbackReason::TextureExtentExceeded: return "TextureExtentExceeded";
        case VfxFallbackReason::DeviceLost: return "DeviceLost";
        case VfxFallbackReason::BudgetExceeded: return "BudgetExceeded";
    }
    return "Unknown";
}

Result<void> VfxRuntimeOverrideTable::Initialize(AllocatorContext allocator, size_t initialCapacity) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidArgument, "invalid override allocator", 90u));
    }
    m_allocator = allocator;
    m_committed = Array<VfxRuntimeParamOverride>(allocator);
    m_staged = Array<VfxRuntimeParamOverride>(allocator);
    if (initialCapacity > 0u && (!m_committed.Reserve(initialCapacity) || !m_staged.Reserve(initialCapacity))) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::OutOfMemory, "override table reserve failed", 91u));
    }
    m_commitRevision = 0u;
    m_initialized = true;
    return Result<void>::Success();
}

void VfxRuntimeOverrideTable::Reset() noexcept {
    m_committed.Reset();
    m_staged.Reset();
    m_commitRevision = 0u;
    m_initialized = false;
}

size_t VfxRuntimeOverrideTable::FindIndex(const Array<VfxRuntimeParamOverride>& table, uint64_t instanceId,
                                          uint32_t playGeneration, uint32_t emitterIndex) const noexcept {
    for (size_t i = 0u; i < table.Size(); ++i) {
        const VfxRuntimeParamOverride& e = table.Data()[i];
        if (e.instanceId == instanceId && e.playGeneration == playGeneration && e.emitterIndex == emitterIndex) {
            return i;
        }
    }
    return table.Size();
}

Result<void> VfxRuntimeOverrideTable::StageOverride(const VfxRuntimeParamOverride& overrideParams) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidState, "override table uninitialized", 92u));
    }
    if (!overrideParams.IsValid()) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidArgument, "invalid runtime VFX override", 93u));
    }
    const size_t idx = FindIndex(m_staged, overrideParams.instanceId, overrideParams.playGeneration,
                                 overrideParams.emitterIndex);
    if (idx < m_staged.Size()) {
        m_staged.Data()[idx] = overrideParams;
        return Result<void>::Success();
    }
    if (m_staged.Size() >= m_staged.Capacity()) {
        const size_t nextCap = m_staged.Capacity() == 0u ? 16u : m_staged.Capacity() * 2u;
        if (!m_staged.Reserve(nextCap)) {
            return Result<void>::Failure(MakeVfxOutputError(ErrorCode::OutOfMemory, "staged override growth failed", 94u));
        }
    }
    if (!m_staged.TryPushBack(overrideParams)) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::OutOfMemory, "staged override push failed", 94u));
    }
    return Result<void>::Success();
}

Result<void> VfxRuntimeOverrideTable::StageExplicitBurst(uint64_t instanceId, uint32_t playGeneration,
                                                         uint32_t emitterIndex, uint32_t burstCount) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidState, "override table uninitialized", 95u));
    }
    if (instanceId == 0u || playGeneration == 0u || burstCount == 0u) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidArgument, "invalid explicit burst request", 95u));
    }
    const size_t stagedIdx = FindIndex(m_staged, instanceId, playGeneration, emitterIndex);
    if (stagedIdx < m_staged.Size()) {
        VfxRuntimeParamOverride& existing = m_staged.Data()[stagedIdx];
        if (burstCount > UINT32_MAX - existing.pendingBurstCount) {
            return Result<void>::Failure(MakeVfxOutputError(ErrorCode::Overflow, "explicit burst count overflow", 95u));
        }
        existing.pendingBurstCount += burstCount;
        return Result<void>::Success();
    }
    VfxRuntimeParamOverride entry{};
    if (const VfxRuntimeParamOverride* committed = FindCommitted(instanceId, playGeneration, emitterIndex)) {
        entry = *committed;
        entry.emitterIndex = emitterIndex;
        if (burstCount > UINT32_MAX - entry.pendingBurstCount) {
            return Result<void>::Failure(MakeVfxOutputError(ErrorCode::Overflow, "explicit burst count overflow", 95u));
        }
        entry.pendingBurstCount += burstCount;
    } else {
        entry.instanceId = instanceId;
        entry.playGeneration = playGeneration;
        entry.emitterIndex = emitterIndex;
        entry.pendingBurstCount = burstCount;
    }
    return StageOverride(entry);
}

Result<void> VfxRuntimeOverrideTable::StageSimSpace(uint64_t instanceId, uint32_t playGeneration, uint32_t emitterIndex,
                                                    VfxSimSpaceOverride simSpace) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidState, "override table uninitialized", 96u));
    }
    VfxRuntimeParamOverride entry{};
    const size_t stagedIdx = FindIndex(m_staged, instanceId, playGeneration, emitterIndex);
    if (stagedIdx < m_staged.Size()) {
        entry = m_staged.Data()[stagedIdx];
    } else if (const VfxRuntimeParamOverride* committed = FindCommitted(instanceId, playGeneration, emitterIndex)) {
        entry = *committed;
        entry.emitterIndex = emitterIndex;
    } else {
        entry.instanceId = instanceId;
        entry.playGeneration = playGeneration;
        entry.emitterIndex = emitterIndex;
    }
    entry.simSpace = simSpace;
    return StageOverride(entry);
}

Result<void> VfxRuntimeOverrideTable::StageFlipbook(uint64_t instanceId, uint32_t playGeneration, uint32_t emitterIndex,
                                                    const VfxFlipbookParams& flipbook) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidState, "override table uninitialized", 96u));
    }
    if (!flipbook.IsValid()) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidArgument, "invalid flipbook params", 96u));
    }
    VfxRuntimeParamOverride entry{};
    const size_t stagedIdx = FindIndex(m_staged, instanceId, playGeneration, emitterIndex);
    if (stagedIdx < m_staged.Size()) {
        entry = m_staged.Data()[stagedIdx];
    } else if (const VfxRuntimeParamOverride* committed = FindCommitted(instanceId, playGeneration, emitterIndex)) {
        entry = *committed;
        entry.emitterIndex = emitterIndex;
    } else {
        entry.instanceId = instanceId;
        entry.playGeneration = playGeneration;
        entry.emitterIndex = emitterIndex;
    }
    entry.flipbook = flipbook;
    return StageOverride(entry);
}

Result<void> VfxRuntimeOverrideTable::StageStretch(uint64_t instanceId, uint32_t playGeneration, uint32_t emitterIndex,
                                                   const VfxStretchedBillboardParams& stretch) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidState, "override table uninitialized", 96u));
    }
    if (!stretch.IsValid()) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidArgument, "invalid stretch params", 96u));
    }
    VfxRuntimeParamOverride entry{};
    const size_t stagedIdx = FindIndex(m_staged, instanceId, playGeneration, emitterIndex);
    if (stagedIdx < m_staged.Size()) {
        entry = m_staged.Data()[stagedIdx];
    } else if (const VfxRuntimeParamOverride* committed = FindCommitted(instanceId, playGeneration, emitterIndex)) {
        entry = *committed;
        entry.emitterIndex = emitterIndex;
    } else {
        entry.instanceId = instanceId;
        entry.playGeneration = playGeneration;
        entry.emitterIndex = emitterIndex;
    }
    entry.stretch = stretch;
    return StageOverride(entry);
}

Result<uint32_t> VfxRuntimeOverrideTable::CommitStaged() noexcept {
    if (!m_initialized) {
        return Result<uint32_t>::Failure(MakeVfxOutputError(ErrorCode::InvalidState, "override table uninitialized", 97u));
    }
    if (m_staged.IsEmpty()) {
        return Result<uint32_t>::Success(0u);
    }
    // Preflight required committed capacity before mutating committed state so commit is all-or-nothing.
    size_t newEntries = 0u;
    for (size_t i = 0u; i < m_staged.Size(); ++i) {
        const VfxRuntimeParamOverride& s = m_staged.Data()[i];
        if (!s.IsValid()) {
            return Result<uint32_t>::Failure(
                MakeVfxOutputError(ErrorCode::InvalidArgument, "invalid staged override at commit", 97u));
        }
        if (FindIndex(m_committed, s.instanceId, s.playGeneration, s.emitterIndex) == m_committed.Size()) {
            ++newEntries;
        }
    }
    if (newEntries > SIZE_MAX - m_committed.Size()) {
        return Result<uint32_t>::Failure(MakeVfxOutputError(ErrorCode::OutOfCapacity, "override table overflow", 97u));
    }
    const size_t required = m_committed.Size() + newEntries;
    if (required > m_committed.Capacity() && !m_committed.Reserve(required)) {
        return Result<uint32_t>::Failure(MakeVfxOutputError(ErrorCode::OutOfMemory, "committed override reserve failed", 97u));
    }

    const uint32_t applied = static_cast<uint32_t>(m_staged.Size());
    for (size_t i = 0u; i < m_staged.Size(); ++i) {
        const VfxRuntimeParamOverride& s = m_staged.Data()[i];
        const size_t idx = FindIndex(m_committed, s.instanceId, s.playGeneration, s.emitterIndex);
        if (idx < m_committed.Size()) {
            m_committed.Data()[idx] = s;
        } else {
            (void)m_committed.TryPushBack(s);
        }
    }
    m_staged.Clear();
    ++m_commitRevision;
    return Result<uint32_t>::Success(applied);
}

void VfxRuntimeOverrideTable::RollbackStaged() noexcept { m_staged.Clear(); }

void VfxRuntimeOverrideTable::RemoveInstance(uint64_t instanceId, uint32_t playGeneration) noexcept {
    auto purge = [&](Array<VfxRuntimeParamOverride>& table) noexcept {
        size_t i = 0u;
        while (i < table.Size()) {
            const VfxRuntimeParamOverride& e = table.Data()[i];
            if (e.instanceId == instanceId && e.playGeneration == playGeneration) {
                table.Data()[i] = table.Data()[table.Size() - 1u];
                table.PopBack();
            } else {
                ++i;
            }
        }
    };
    purge(m_committed);
    purge(m_staged);
}

uint32_t VfxRuntimeOverrideTable::ConsumeExplicitBurst(uint64_t instanceId, uint32_t playGeneration,
                                                       uint32_t emitterIndex) noexcept {
    size_t idx = FindIndex(m_committed, instanceId, playGeneration, emitterIndex);
    if (idx == m_committed.Size() && emitterIndex != UINT32_MAX) {
        idx = FindIndex(m_committed, instanceId, playGeneration, UINT32_MAX);
    }
    if (idx == m_committed.Size()) {
        return 0u;
    }
    const uint32_t count = m_committed.Data()[idx].pendingBurstCount;
    m_committed.Data()[idx].pendingBurstCount = 0u;
    return count;
}

const VfxRuntimeParamOverride* VfxRuntimeOverrideTable::FindCommitted(uint64_t instanceId, uint32_t playGeneration,
                                                                      uint32_t emitterIndex) const noexcept {
    if (instanceId == 0u || playGeneration == 0u) {
        return nullptr;
    }
    const VfxRuntimeParamOverride* fallbackAll = nullptr;
    for (size_t i = 0u; i < m_committed.Size(); ++i) {
        const VfxRuntimeParamOverride& e = m_committed.Data()[i];
        if (e.instanceId != instanceId || e.playGeneration != playGeneration) {
            continue;
        }
        if (e.emitterIndex == emitterIndex) {
            return &e;
        }
        if (e.emitterIndex == UINT32_MAX) {
            fallbackAll = &e;
        }
    }
    return fallbackAll;
}

// ============================================================================
// VfxOutputResourceSet
// ============================================================================

Result<void> VfxOutputResourceSet::Initialize(AllocatorContext allocator, uint64_t initialDeviceGeneration) noexcept {
    if (!allocator.IsValid() || initialDeviceGeneration == 0u) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidArgument, "invalid allocator or generation", 1u));
    }
    m_allocator = allocator;
    m_activeBindings = Array<VfxOutputBindingOverride>(allocator);
    m_stagedBindings = Array<VfxOutputBindingOverride>(allocator);
    m_activeDeviceGeneration = initialDeviceGeneration;
    m_stagedDeviceGeneration = 0u;
    m_state = VfxDeviceOutputState::Ready;
    m_lastRebuildError = Error{};
    m_initialized = true;
    return Result<void>::Success();
}

void VfxOutputResourceSet::Reset() noexcept {
    m_activeBindings.Reset();
    m_stagedBindings.Reset();
    m_fallbackTexture = rhi::TextureHandle{};
    m_fallbackSampler = rhi::SamplerHandle{};
    m_fallbackInstancedPipeline = rhi::RenderPipelineHandle{};
    m_fallbackMeshPipeline = rhi::RenderPipelineHandle{};
    m_stagedFallbackTexture = rhi::TextureHandle{};
    m_stagedFallbackSampler = rhi::SamplerHandle{};
    m_stagedFallbackInstancedPipeline = rhi::RenderPipelineHandle{};
    m_stagedFallbackMeshPipeline = rhi::RenderPipelineHandle{};
    m_activeDeviceGeneration = 0u;
    m_stagedDeviceGeneration = 0u;
    m_state = VfxDeviceOutputState::Ready;
    m_lastRebuildError = Error{};
    m_initialized = false;
}

void VfxOutputResourceSet::MarkDeviceLost(vfx::VfxSystem* vfxSystem) noexcept {
    m_state = VfxDeviceOutputState::DeviceLost;
    m_stagedBindings.Clear();
    m_stagedDeviceGeneration = 0u;
    m_stagedFallbackTexture = rhi::TextureHandle{};
    m_stagedFallbackSampler = rhi::SamplerHandle{};
    m_stagedFallbackInstancedPipeline = rhi::RenderPipelineHandle{};
    m_stagedFallbackMeshPipeline = rhi::RenderPipelineHandle{};
    if (vfxSystem != nullptr) {
        vfxSystem->SetEmissionSuspended(true);
    }
}

Result<void> VfxOutputResourceSet::StageRebuild(uint64_t nextDeviceGeneration,
                                                const VfxOutputFallbackKeys& fallbackKeys,
                                                Span<const VfxOutputBindingSpec> specs,
                                                const VfxOutputDeviceResolver& resolver) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidState, "VfxOutputResourceSet uninitialized", 1u));
    }
    if (nextDeviceGeneration == 0u || nextDeviceGeneration <= m_activeDeviceGeneration) {
        m_lastRebuildError = MakeVfxOutputError(ErrorCode::InvalidArgument, "nextDeviceGeneration must increase", 2u);
        m_state = VfxDeviceOutputState::DeviceLost;
        return Result<void>::Failure(m_lastRebuildError);
    }
    if (resolver.resolveTexture == nullptr || resolver.resolveSampler == nullptr || resolver.resolvePipeline == nullptr) {
        m_lastRebuildError = MakeVfxOutputError(ErrorCode::InvalidArgument, "incomplete VfxOutputDeviceResolver", 3u);
        m_state = VfxDeviceOutputState::DeviceLost;
        return Result<void>::Failure(m_lastRebuildError);
    }

    auto failRebuild = [&](const Error& err) noexcept -> Result<void> {
        m_lastRebuildError = err;
        m_state = VfxDeviceOutputState::DeviceLost;
        m_stagedBindings.Clear();
        m_stagedDeviceGeneration = 0u;
        return Result<void>::Failure(err);
    };

    // 1. Resolve complete fallback handle set first.
    const Result<rhi::TextureHandle> fbTex =
        resolver.resolveTexture(resolver.userData, fallbackKeys.textureKey.View(), vfx::OutputType::CanvasQuad);
    if (fbTex.IsErr() || !fbTex.Value().IsValid()) {
        return failRebuild(fbTex.IsErr() ? fbTex.GetError()
                                         : MakeVfxOutputError(ErrorCode::InvalidHandle, "invalid fallback texture", 4u));
    }
    const Result<rhi::SamplerHandle> fbSamp =
        resolver.resolveSampler(resolver.userData, fallbackKeys.samplerKey.View(), vfx::OutputType::CanvasQuad);
    if (fbSamp.IsErr() || !fbSamp.Value().IsValid()) {
        return failRebuild(fbSamp.IsErr() ? fbSamp.GetError()
                                          : MakeVfxOutputError(ErrorCode::InvalidHandle, "invalid fallback sampler", 5u));
    }
    const Result<rhi::RenderPipelineHandle> fbInstPipe = resolver.resolvePipeline(
        resolver.userData, fallbackKeys.instancedPipelineKey.View(), vfx::OutputType::CanvasQuad);
    if (fbInstPipe.IsErr() || !fbInstPipe.Value().IsValid()) {
        return failRebuild(fbInstPipe.IsErr()
                               ? fbInstPipe.GetError()
                               : MakeVfxOutputError(ErrorCode::InvalidHandle, "invalid fallback instanced pipeline", 6u));
    }
    const Result<rhi::RenderPipelineHandle> fbMeshPipe = resolver.resolvePipeline(
        resolver.userData, fallbackKeys.meshPipelineKey.View(), vfx::OutputType::CanvasTrail);
    if (fbMeshPipe.IsErr() || !fbMeshPipe.Value().IsValid()) {
        return failRebuild(fbMeshPipe.IsErr()
                               ? fbMeshPipe.GetError()
                               : MakeVfxOutputError(ErrorCode::InvalidHandle, "invalid fallback mesh pipeline", 7u));
    }

    // 2. Build complete per-(instanceGeneration, emitterIndex, outputIndex) candidate table.
    Array<VfxOutputBindingOverride> candidate(m_allocator);
    if (!specs.IsEmpty() && !candidate.Reserve(specs.Size())) {
        return failRebuild(MakeVfxOutputError(ErrorCode::OutOfMemory, "failed to reserve staged VFX output bindings", 8u));
    }

    for (size_t i = 0u; i < specs.Size(); ++i) {
        const VfxOutputBindingSpec& sp = specs[i];
        if (sp.instanceGeneration == 0u) {
            return failRebuild(MakeVfxOutputError(ErrorCode::InvalidArgument, "binding spec missing instanceGeneration",
                                                  static_cast<uint32_t>(i)));
        }
        const Result<rhi::TextureHandle> tex =
            resolver.resolveTexture(resolver.userData, sp.resourceKeys.textureKey.View(), sp.baseConfig.type);
        if (tex.IsErr() || !tex.Value().IsValid()) {
            return failRebuild(tex.IsErr() ? tex.GetError()
                                           : MakeVfxOutputError(ErrorCode::InvalidHandle, "output texture rebuild failed",
                                                                static_cast<uint32_t>(i)));
        }
        const Result<rhi::SamplerHandle> samp =
            resolver.resolveSampler(resolver.userData, sp.resourceKeys.samplerKey.View(), sp.baseConfig.type);
        if (samp.IsErr() || !samp.Value().IsValid()) {
            return failRebuild(samp.IsErr() ? samp.GetError()
                                            : MakeVfxOutputError(ErrorCode::InvalidHandle, "output sampler rebuild failed",
                                                                 static_cast<uint32_t>(i)));
        }
        const Result<rhi::RenderPipelineHandle> pipe =
            resolver.resolvePipeline(resolver.userData, sp.resourceKeys.pipelineKey.View(), sp.baseConfig.type);
        if (pipe.IsErr() || !pipe.Value().IsValid()) {
            return failRebuild(pipe.IsErr()
                                   ? pipe.GetError()
                                   : MakeVfxOutputError(ErrorCode::InvalidHandle, "output pipeline rebuild failed",
                                                        static_cast<uint32_t>(i)));
        }

        VfxOutputBindingOverride entry{};
        entry.instanceGeneration = sp.instanceGeneration;
        entry.emitterIndex = sp.emitterIndex;
        entry.outputIndex = sp.outputIndex;
        entry.config = sp.baseConfig;
        entry.textureKey = sp.resourceKeys.textureKey;
        entry.config.texture = tex.Value();
        entry.config.sampler = samp.Value();
        entry.config.pipeline = pipe.Value();
        (void)candidate.TryPushBack(entry);
    }

    // 3. All handles verified valid: stage complete candidate (still DeviceLost until CommitRebuildAtFrameBoundary).
    m_stagedDeviceGeneration = nextDeviceGeneration;
    m_stagedFallbackTexture = fbTex.Value();
    m_stagedFallbackSampler = fbSamp.Value();
    m_stagedFallbackInstancedPipeline = fbInstPipe.Value();
    m_stagedFallbackMeshPipeline = fbMeshPipe.Value();
    m_stagedBindings = std::move(candidate);
    m_lastRebuildError = Error{};
    m_state = VfxDeviceOutputState::RebuildStaged;
    return Result<void>::Success();
}

Result<void> VfxOutputResourceSet::CommitRebuildAtFrameBoundary(vfx::VfxSystem* vfxSystem) noexcept {
    if (!m_initialized || m_state != VfxDeviceOutputState::RebuildStaged || m_stagedDeviceGeneration == 0u) {
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::InvalidState, "no staged VFX output rebuild ready to commit", 9u));
    }
    m_activeDeviceGeneration = m_stagedDeviceGeneration;
    m_fallbackTexture = m_stagedFallbackTexture;
    m_fallbackSampler = m_stagedFallbackSampler;
    m_fallbackInstancedPipeline = m_stagedFallbackInstancedPipeline;
    m_fallbackMeshPipeline = m_stagedFallbackMeshPipeline;
    m_activeBindings = std::move(m_stagedBindings);
    m_stagedDeviceGeneration = 0u;
    m_stagedFallbackTexture = rhi::TextureHandle{};
    m_stagedFallbackSampler = rhi::SamplerHandle{};
    m_stagedFallbackInstancedPipeline = rhi::RenderPipelineHandle{};
    m_stagedFallbackMeshPipeline = rhi::RenderPipelineHandle{};
    m_state = VfxDeviceOutputState::Ready;
    if (vfxSystem != nullptr) {
        vfxSystem->SetEmissionSuspended(false);
    }
    return Result<void>::Success();
}

void VfxOutputResourceSet::RebindTexture(StringView key, rhi::TextureHandle texture) noexcept {
    if (m_state != VfxDeviceOutputState::Ready || key.IsEmpty() || !texture.IsValid()) return;
    for (auto& entry : m_activeBindings.AsSpan()) {
        if (entry.textureKey.View() == key) entry.config.texture = texture;
    }
}

void VfxOutputResourceSet::ClearBindingsForGeneration(uint32_t instanceGeneration) noexcept {
    if (instanceGeneration == 0u) return;
    auto purge = [&](Array<VfxOutputBindingOverride>& list) noexcept {
        size_t i = 0u;
        while (i < list.Size()) {
            if (list.Data()[i].instanceGeneration == instanceGeneration) {
                list.Data()[i] = list.Data()[list.Size() - 1u];
                list.PopBack();
            } else {
                ++i;
            }
        }
    };
    purge(m_activeBindings);
    purge(m_stagedBindings);
}

void VfxOutputResourceSet::ResetForDeviceGeneration(uint64_t nextDeviceGeneration,
                                                    vfx::VfxSystem* vfxSystem) noexcept {
    m_activeBindings.Clear();
    m_stagedBindings.Clear();
    m_fallbackTexture = rhi::TextureHandle{};
    m_fallbackSampler = rhi::SamplerHandle{};
    m_fallbackInstancedPipeline = rhi::RenderPipelineHandle{};
    m_fallbackMeshPipeline = rhi::RenderPipelineHandle{};
    m_stagedFallbackTexture = rhi::TextureHandle{};
    m_stagedFallbackSampler = rhi::SamplerHandle{};
    m_stagedFallbackInstancedPipeline = rhi::RenderPipelineHandle{};
    m_stagedFallbackMeshPipeline = rhi::RenderPipelineHandle{};
    m_stagedDeviceGeneration = 0u;
    if (nextDeviceGeneration > m_activeDeviceGeneration) {
        m_activeDeviceGeneration = nextDeviceGeneration;
    }
    m_state = VfxDeviceOutputState::DeviceLost;
    m_lastRebuildError = Error{};
    if (vfxSystem != nullptr) {
        vfxSystem->SetEmissionSuspended(true);
    }
}

const vfx::OutputConfig* VfxOutputResourceSet::FindBinding(uint32_t instanceGeneration, uint32_t emitterIndex,
                                                           uint32_t outputIndex,
                                                           vfx::OutputType expectedType) const noexcept {
    if (instanceGeneration == 0u) {
        return nullptr;
    }
    for (size_t i = 0u; i < m_activeBindings.Size(); ++i) {
        const VfxOutputBindingOverride& ov = m_activeBindings.Data()[i];
        if (ov.instanceGeneration == instanceGeneration && ov.emitterIndex == emitterIndex &&
            ov.outputIndex == outputIndex && ov.config.type == expectedType) {
            return &ov.config;
        }
    }
    return nullptr;
}

// ============================================================================
// CanvasQuadOutput2D
// ============================================================================

Result<void> CanvasQuadOutput2D::Initialize(AllocatorContext allocator, size_t initialCapacity) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidArgument, "invalid allocator", 1u));
    }
    m_scratchInstances = Array<render::Instance2D>(allocator);
    if (initialCapacity > 0u && !m_scratchInstances.Reserve(initialCapacity)) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::OutOfMemory, "quad scratch reserve failed", 2u));
    }
    m_initialized = true;
    return Result<void>::Success();
}

Result<void> CanvasQuadOutput2D::SetFlipbookParams(const VfxFlipbookParams& params) noexcept {
    if (!params.IsValid()) {
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::InvalidArgument, "invalid CanvasQuadOutput2D flipbook params", 17u));
    }
    m_flipbook = params;
    return Result<void>::Success();
}

Result<void> CanvasQuadOutput2D::ExtractCPU(const vfx::ParticleBufferSoA& particles,
                                            const vfx::EffectInstanceState& inst,
                                            vfx::RenderExtractionContext& ctx) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidState, "CanvasQuadOutput2D uninitialized", 1u));
    }
    uint32_t outOrdinal = 0u;
    if (ctx.userData != nullptr) {
        auto& domainCtx = *static_cast<VfxCanvasExtractionContext*>(ctx.userData);
        outOrdinal = domainCtx.currentOutputIndex++;
        if (domainCtx.deviceLost || (domainCtx.outputSet != nullptr && domainCtx.outputSet->IsDeviceLost())) {
            ++domainCtx.outputsSkippedDeviceLost;
            return Result<void>::Failure(
                MakeVfxOutputError(ErrorCode::DeviceLost, "device lost: refusing stale VFX quad submission", 15u));
        }
    }
    if (particles.aliveCount == 0u || !particles.HasAttr(vfx::Attr_Position)) {
        return Result<void>::Success();
    }
    if (ctx.userData == nullptr || inst.outputConfig == nullptr) {
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::InvalidArgument, "missing VfxCanvasExtractionContext or OutputConfig", 2u));
    }

    auto& domainCtx = *static_cast<VfxCanvasExtractionContext*>(ctx.userData);
    if (domainCtx.graphics == nullptr) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidArgument, "null Graphics2D", 3u));
    }

    const vfx::OutputConfig& outCfg = *inst.outputConfig;
    if (domainCtx.worldOutputsOnly && outCfg.canvasTarget != vfx::CanvasTarget::WorldCanvas) {
        return Result<void>::Success();
    }
    if (!vfx::IsValidBlendMode(outCfg.blendMode)) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidArgument, "invalid quad blend mode", 16u));
    }
    const render::DrawGroupMode groupMode = ResolveDrawGroupMode(outCfg);
    ++domainCtx.outputsEvaluated;

    // Coarse viewport + effective clip culling (skips traversal/upload completely when off-screen).
    const ViewportProjectionInfo vpInfo = EvaluateViewportCulling(domainCtx, inst, outCfg.canvasTarget);
    if (vpInfo.completelyCulled) {
        return Result<void>::Success();
    }

    const ResolvedOutputHandles liveHandles =
        ResolveLiveHandles(domainCtx, inst, outCfg, outOrdinal, domainCtx.fallbackInstancedPipeline);
    const Result<void> act = ActivateTargetCanvas(domainCtx, outCfg.canvasTarget);
    if (act.IsErr()) {
        return act;
    }

    const size_t count = static_cast<size_t>(particles.aliveCount);
    m_scratchInstances.Clear();
    if (count > m_scratchInstances.Capacity() && !m_scratchInstances.Reserve(count)) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::OutOfMemory, "quad scratch growth failed", 4u));
    }

    const VfxRuntimeParamOverride* dynOv = LookupRuntimeOverride(domainCtx, inst);
    const bool effectiveLocalSpace = ResolveEffectiveLocalSpace(inst.localSpace, dynOv);
    const uint32_t tintRgba = dynOv != nullptr ? dynOv->tintColorRGBA : 0xFFFFFFFFu;
    const float uniformScale = dynOv != nullptr ? dynOv->uniformScale : 1.0f;
    const bool stretchEnabled =
        dynOv != nullptr && dynOv->stretch.mode == VfxQuadAlignmentMode::VelocityStretched &&
        particles.HasAttr(vfx::Attr_Velocity);

    const bool hasSize = particles.HasAttr(vfx::Attr_Size);
    const bool hasColor = particles.HasAttr(vfx::Attr_Color);
    const bool hasRot = particles.HasAttr(vfx::Attr_Rotation);
    const bool hasAge = particles.HasAttr(vfx::Attr_Age);
    const bool hasLifetime = particles.HasAttr(vfx::Attr_Lifetime);
    const VfxFlipbookParams* activeFlipbook = nullptr;
    if (dynOv != nullptr && dynOv->flipbook.IsActive()) {
        activeFlipbook = &dynOv->flipbook;
    } else if (m_flipbook.IsActive()) {
        activeFlipbook = &m_flipbook;
    }
    const bool hasSubUv =
        (activeFlipbook == nullptr) && particles.HasAttr(vfx::Attr_SubUV) && inst.subUvColumns > 0u && inst.subUvRows > 0u;
    const float invCols = hasSubUv ? (1.0f / static_cast<float>(inst.subUvColumns)) : 1.0f;
    const float invRows = hasSubUv ? (1.0f / static_cast<float>(inst.subUvRows)) : 1.0f;

    const vfx::Vec3* positions = particles.positions.Data();
    const vfx::Vec3* velocities = stretchEnabled ? particles.velocities.Data() : nullptr;
    const Vec2* sizes = hasSize ? particles.sizes.Data() : nullptr;
    const uint32_t* colors = hasColor ? particles.colorsRGBA.Data() : nullptr;
    const float* rotations = hasRot ? particles.rotations.Data() : nullptr;
    const float* ages = (activeFlipbook != nullptr && hasAge) ? particles.ages.Data() : nullptr;
    const float* lifetimes = (activeFlipbook != nullptr && hasLifetime) ? particles.lifetimes.Data() : nullptr;
    const uint16_t* frames = hasSubUv ? particles.subUvFrames.Data() : nullptr;
    const uint32_t packedFlags = render::PackInstanceFlags(0u, render::ShapeType2D::Sprite, outCfg.blendMode, 0u);
    const uint64_t flipbookSeed =
        domainCtx.flipbookInstanceSeed != 0u ? domainCtx.flipbookInstanceSeed : inst.instanceId;

    double batchCoveragePx2 = 0.0;
    const double areaScale =
        static_cast<double>(vpInfo.screenScaleX) * static_cast<double>(vpInfo.screenScaleY);
    uint32_t stretchedCount = 0u;
    uint32_t flipbookCount = 0u;

    for (size_t i = 0u; i < count; ++i) {
        render::Instance2D quad{};
        Vec2 pos2(positions[i].x, positions[i].y);
        if (effectiveLocalSpace) {
            pos2 = TransformLocal2D(Vec2(pos2.x * uniformScale, pos2.y * uniformScale), inst);
        }
        quad.x = pos2.x;
        quad.y = pos2.y;
        const Vec2 sz = hasSize ? sizes[i] : Vec2(1.0f, 1.0f);
        const float baseSx = (effectiveLocalSpace ? (sz.x * inst.worldScale.x) : sz.x) * uniformScale;
        const float baseSy = (effectiveLocalSpace ? (sz.y * inst.worldScale.y) : sz.y) * uniformScale;
        quad.sx = baseSx;
        quad.sy = baseSy;
        quad.rotation = (hasRot ? rotations[i] : 0.0f) + (effectiveLocalSpace ? inst.worldRotation : 0.0f);

        if (stretchEnabled && velocities != nullptr) {
            Vec2 vel2(velocities[i].x, velocities[i].y);
            if (effectiveLocalSpace) {
                vel2 = TransformLocalVector2D(vel2, inst);
            }
            const float speed = sqrtf(vel2.x * vel2.x + vel2.y * vel2.y);
            if (IsFiniteF32(speed) && speed > dynOv->stretch.minSpeedThreshold) {
                const float absBaseSx = fabsf(baseSx);
                const float minLen = absBaseSx * dynOv->stretch.minStretchRatio;
                const float maxLen = absBaseSx * dynOv->stretch.maxStretchRatio;
                float targetLen = absBaseSx * dynOv->stretch.lengthScale + speed * dynOv->stretch.velocityStretchScale;
                if (targetLen < minLen) targetLen = minLen;
                if (targetLen > maxLen) targetLen = maxLen;
                quad.sx = baseSx < 0.0f ? -targetLen : targetLen;
                quad.rotation = atan2f(vel2.y, vel2.x);
                ++stretchedCount;
            }
        }

        quad.zDepth = ResolveDepth(outCfg.zDepth + positions[i].z, groupMode);
        const uint32_t tintedColor = MultiplyVfxTintRGBA8(hasColor ? colors[i] : 0xFFFFFFFFu, tintRgba);
        quad.colorRGBA = vfx::EncodeColorForBlendMode(tintedColor, outCfg.blendMode);
        quad.packedFlags = packedFlags;
        if (activeFlipbook != nullptr) {
            const float ageSec = ages != nullptr ? ages[i] : 0.0f;
            const float lifeSec = lifetimes != nullptr ? lifetimes[i] : 0.0f;
            const float normAge = (IsFiniteF32(lifeSec) && lifeSec > 0.0f) ? Clamp01F32(ageSec / lifeSec) : 0.0f;
            const VfxFlipbookEvalResult fb = EvaluateVfxFlipbook(
                *activeFlipbook, ageSec, normAge, flipbookSeed, static_cast<uint64_t>(inst.emitterIndex),
                static_cast<uint64_t>(i));
            quad.u0 = fb.uvMin.x;
            quad.v0 = fb.uvMin.y;
            quad.u1 = fb.uvMax.x;
            quad.v1 = fb.uvMax.y;
            if (fb.active) {
                ++flipbookCount;
            }
        } else if (hasSubUv) {
            const uint32_t frame = static_cast<uint32_t>(frames[i]);
            const uint32_t col = frame % inst.subUvColumns;
            const uint32_t row = (frame / inst.subUvColumns) % inst.subUvRows;
            quad.u0 = Clamp01F32(static_cast<float>(col) * invCols);
            quad.v0 = Clamp01F32(static_cast<float>(row) * invRows);
            quad.u1 = Clamp01F32(static_cast<float>(col + 1u) * invCols);
            quad.v1 = Clamp01F32(static_cast<float>(row + 1u) * invRows);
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
    opts.pipeline = liveHandles.pipeline;
    opts.sampler = liveHandles.sampler;
    opts.materialBindingId = outCfg.materialBindingId;
    opts.blendMode = outCfg.blendMode;
    opts.sortingLayer = outCfg.sortingLayer;
    opts.zIndex = outCfg.zIndex;
    opts.groupOrder = outCfg.groupOrder;
    opts.groupMode = groupMode;
    opts.explicitStableOrder = inst.stableOrder;
    opts.entityStableId = inst.instanceId;
    opts.isOpaque = outCfg.isOpaque && vfx::IsOpaqueBlendMode(outCfg.blendMode);

    const Result<void> drawRes = domainCtx.graphics->DrawInstances(liveHandles.texture, m_scratchInstances.AsSpan(), opts);
    if (drawRes.IsErr()) {
        return drawRes;
    }
    ++domainCtx.quadBatchesSubmitted;
    domainCtx.quadInstancesSubmitted += static_cast<uint32_t>(count);
    domainCtx.stretchedQuadsSubmitted += stretchedCount;
    domainCtx.flipbookQuadsSubmitted += flipbookCount;
    domainCtx.quadUploadBytes += static_cast<uint64_t>(count) * static_cast<uint64_t>(sizeof(render::Instance2D));
    domainCtx.estimatedQuadCoveragePx2 += batchCoveragePx2;
    return Result<void>::Success();
}

Result<void> CanvasQuadOutput2D::RecordGPU(rhi::BufferHandle gpuParticleBuf, rhi::BufferHandle indirectArgsBuf,
                                           vfx::RenderContext&) noexcept {
    if (!gpuParticleBuf.IsValid() || !indirectArgsBuf.IsValid()) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidHandle, "invalid GPU particle buffers", 10u));
    }
    return Result<void>::Failure(
        MakeVfxOutputError(ErrorCode::UnsupportedPlatform, "GPU particle draw unavailable", 12u));
}

// ============================================================================
// CanvasTrailOutput2D
// ============================================================================

Result<void> CanvasTrailOutput2D::Initialize(AllocatorContext allocator, size_t initialPointCapacity) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidArgument, "invalid allocator", 20u));
    }
    m_scratchVertices = Array<render::Vertex2D>(allocator);
    m_scratchIndices = Array<uint16_t>(allocator);
    const size_t vertsCap = initialPointCapacity * 2u;
    const size_t idxCap = initialPointCapacity > 1u ? (initialPointCapacity - 1u) * 6u : 6u;
    if ((vertsCap > 0u && !m_scratchVertices.Reserve(vertsCap)) ||
        (idxCap > 0u && !m_scratchIndices.Reserve(idxCap))) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::OutOfMemory, "trail scratch reserve failed", 21u));
    }
    m_initialized = true;
    return Result<void>::Success();
}

Result<void> CanvasTrailOutput2D::ExtractCPU(const vfx::ParticleBufferSoA&, const vfx::EffectInstanceState& inst,
                                             vfx::RenderExtractionContext& ctx) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidState, "CanvasTrailOutput2D uninitialized", 22u));
    }
    uint32_t outOrdinal = 0u;
    if (ctx.userData != nullptr) {
        auto& domainCtx = *static_cast<VfxCanvasExtractionContext*>(ctx.userData);
        outOrdinal = domainCtx.currentOutputIndex++;
        if (domainCtx.deviceLost || (domainCtx.outputSet != nullptr && domainCtx.outputSet->IsDeviceLost())) {
            ++domainCtx.outputsSkippedDeviceLost;
            return Result<void>::Failure(
                MakeVfxOutputError(ErrorCode::DeviceLost, "device lost: refusing stale VFX trail submission", 26u));
        }
    }
    if (inst.ribbonTrail == nullptr || inst.ribbonTrail->points.Size() < 2u) {
        return Result<void>::Success();
    }
    if (ctx.userData == nullptr || inst.outputConfig == nullptr) {
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::InvalidArgument, "missing VfxCanvasExtractionContext or OutputConfig", 23u));
    }
    auto& domainCtx = *static_cast<VfxCanvasExtractionContext*>(ctx.userData);
    if (domainCtx.graphics == nullptr) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidArgument, "null Graphics2D", 24u));
    }

    const vfx::OutputConfig& outCfg = *inst.outputConfig;
    if (domainCtx.worldOutputsOnly && outCfg.canvasTarget != vfx::CanvasTarget::WorldCanvas) {
        return Result<void>::Success();
    }
    if (!vfx::IsValidBlendMode(outCfg.blendMode)) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidArgument, "invalid trail blend mode", 28u));
    }
    const render::DrawGroupMode groupMode = ResolveDrawGroupMode(outCfg);
    ++domainCtx.outputsEvaluated;

    // Coarse viewport + effective clip culling (partial visibility retains full cross-boundary segments).
    const ViewportProjectionInfo vpInfo = EvaluateViewportCulling(domainCtx, inst, outCfg.canvasTarget);
    if (vpInfo.completelyCulled) {
        return Result<void>::Success();
    }

    const ResolvedOutputHandles liveHandles =
        ResolveLiveHandles(domainCtx, inst, outCfg, outOrdinal, domainCtx.fallbackMeshPipeline);
    const Result<void> act = ActivateTargetCanvas(domainCtx, outCfg.canvasTarget);
    if (act.IsErr()) {
        return act;
    }

    const Span<const vfx::RibbonTrailPoint> pts = inst.ribbonTrail->points.AsSpan();
    const size_t ptCount = pts.Size();
    const size_t neededVerts = ptCount * 2u;
    const size_t neededIdx = (ptCount - 1u) * 6u;
    if (neededVerts > 65535u) {
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::OutOfCapacity, "ribbon vertex count exceeds uint16 index range", 27u));
    }

    m_scratchVertices.Clear();
    m_scratchIndices.Clear();
    if ((neededVerts > m_scratchVertices.Capacity() && !m_scratchVertices.Reserve(neededVerts)) ||
        (neededIdx > m_scratchIndices.Capacity() && !m_scratchIndices.Reserve(neededIdx))) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::OutOfMemory, "trail scratch growth failed", 25u));
    }

    const VfxRuntimeParamOverride* dynOv = LookupRuntimeOverride(domainCtx, inst);
    const bool effectiveLocalSpace = ResolveEffectiveLocalSpace(inst.localSpace, dynOv);
    const uint32_t tintRgba = dynOv != nullptr ? dynOv->tintColorRGBA : 0xFFFFFFFFu;
    const float uniformScale = dynOv != nullptr ? dynOv->uniformScale : 1.0f;

    const float denom = static_cast<float>(ptCount - 1u);
    const double areaScale =
        static_cast<double>(vpInfo.screenScaleX) * static_cast<double>(vpInfo.screenScaleY);
    double trailCoveragePx2 = 0.0;
    Vec2 prevWorld{};
    float prevWidth = 0.0f;

    for (size_t i = 0u; i < ptCount; ++i) {
        const vfx::RibbonTrailPoint& pt = pts[i];
        Vec2 cur(pt.position.x, pt.position.y);
        Vec2 pPrev = i > 0u ? Vec2(pts[i - 1u].position.x, pts[i - 1u].position.y) : cur;
        Vec2 pNext = (i + 1u) < ptCount ? Vec2(pts[i + 1u].position.x, pts[i + 1u].position.y) : cur;
        if (effectiveLocalSpace) {
            cur = TransformLocal2D(Vec2(cur.x * uniformScale, cur.y * uniformScale), inst);
            pPrev = TransformLocal2D(Vec2(pPrev.x * uniformScale, pPrev.y * uniformScale), inst);
            pNext = TransformLocal2D(Vec2(pNext.x * uniformScale, pNext.y * uniformScale), inst);
        }
        const float scaledWidth = pt.width * uniformScale;

        if (i > 0u) {
            const float dx = cur.x - prevWorld.x;
            const float dy = cur.y - prevWorld.y;
            const double segLen = sqrt(static_cast<double>(dx) * static_cast<double>(dx) +
                                       static_cast<double>(dy) * static_cast<double>(dy));
            const double avgW = 0.5 * (static_cast<double>(fabsf(prevWidth)) + static_cast<double>(fabsf(scaledWidth)));
            trailCoveragePx2 += segLen * avgW * areaScale;
        }
        prevWorld = cur;
        prevWidth = scaledWidth;

        Vec2 tangent(1.0f, 0.0f);
        if (i == 0u) {
            tangent = Vec2(pNext.x - cur.x, pNext.y - cur.y);
        } else if (i + 1u == ptCount) {
            tangent = Vec2(cur.x - pPrev.x, cur.y - pPrev.y);
        } else {
            tangent = Vec2(pNext.x - pPrev.x, pNext.y - pPrev.y);
        }
        const Vec2 n = SafeNormal2D(tangent);
        const float halfW = scaledWidth * 0.5f;
        const float u = static_cast<float>(i) / denom;
        const uint32_t tintedColor = MultiplyVfxTintRGBA8(pt.colorRGBA, tintRgba);

        render::Vertex2D v0{};
        v0.x = cur.x + n.x * halfW;
        v0.y = cur.y + n.y * halfW;
        v0.colorRGBA = vfx::EncodeColorForBlendMode(tintedColor, outCfg.blendMode);
        v0.u = u;
        v0.v = 0.0f;

        render::Vertex2D v1{};
        v1.x = cur.x - n.x * halfW;
        v1.y = cur.y - n.y * halfW;
        v1.colorRGBA = v0.colorRGBA;
        v1.u = u;
        v1.v = 1.0f;

        (void)m_scratchVertices.TryPushBack(v0);
        (void)m_scratchVertices.TryPushBack(v1);
    }
    domainCtx.trailPointsTraversed += static_cast<uint64_t>(ptCount);

    for (size_t i = 0u; i + 1u < ptCount; ++i) {
        const uint16_t base = static_cast<uint16_t>(i * 2u);
        (void)m_scratchIndices.TryPushBack(base);
        (void)m_scratchIndices.TryPushBack(static_cast<uint16_t>(base + 1u));
        (void)m_scratchIndices.TryPushBack(static_cast<uint16_t>(base + 2u));
        (void)m_scratchIndices.TryPushBack(static_cast<uint16_t>(base + 2u));
        (void)m_scratchIndices.TryPushBack(static_cast<uint16_t>(base + 1u));
        (void)m_scratchIndices.TryPushBack(static_cast<uint16_t>(base + 3u));
    }

    render::Mesh2DData mesh{};
    mesh.vertices = m_scratchVertices.AsSpan();
    mesh.indices16 = m_scratchIndices.AsSpan();
    mesh.indexFormat = rhi::IndexFormat::Uint16;
    mesh.texture = liveHandles.texture;
    mesh.sampler = liveHandles.sampler;
    mesh.pipeline = liveHandles.pipeline;
    mesh.materialBindingId = outCfg.materialBindingId;
    mesh.blendMode = outCfg.blendMode;
    mesh.zDepth = ResolveDepth(outCfg.zDepth, groupMode);
    mesh.isOpaque = outCfg.isOpaque && vfx::IsOpaqueBlendMode(outCfg.blendMode);

    const Result<void> drawRes = domainCtx.graphics->DrawMesh(
        mesh, outCfg.sortingLayer, outCfg.zIndex, outCfg.groupOrder, groupMode, inst.stableOrder, inst.instanceId);
    if (drawRes.IsErr()) {
        return drawRes;
    }
    ++domainCtx.trailMeshesSubmitted;
    domainCtx.trailVerticesSubmitted += static_cast<uint32_t>(m_scratchVertices.Size());
    domainCtx.trailIndicesSubmitted += static_cast<uint32_t>(m_scratchIndices.Size());
    domainCtx.trailVertexUploadBytes +=
        static_cast<uint64_t>(m_scratchVertices.Size()) * static_cast<uint64_t>(sizeof(render::Vertex2D));
    domainCtx.trailIndexUploadBytes +=
        static_cast<uint64_t>(m_scratchIndices.Size()) * static_cast<uint64_t>(sizeof(uint16_t));
    domainCtx.estimatedTrailCoveragePx2 += trailCoveragePx2;
    return Result<void>::Success();
}

Result<void> CanvasTrailOutput2D::RecordGPU(rhi::BufferHandle gpuParticleBuf, rhi::BufferHandle indirectArgsBuf,
                                            vfx::RenderContext&) noexcept {
    if (!gpuParticleBuf.IsValid() || !indirectArgsBuf.IsValid()) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidHandle, "invalid GPU trail buffers", 30u));
    }
    return Result<void>::Failure(
        MakeVfxOutputError(ErrorCode::UnsupportedPlatform, "GPU trail draw unavailable", 31u));
}

// ============================================================================
// CanvasAnalyticOutput2D (P17 Analytic GPU Particles)
// ============================================================================

Result<void> CanvasAnalyticOutput2D::Initialize(AllocatorContext allocator, size_t initialSegmentCapacity) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidArgument, "invalid allocator", 40u));
    }
    m_lastRecordedSegments = Array<VfxAnalyticSegmentRef>(allocator);
    if (initialSegmentCapacity > 0u && !m_lastRecordedSegments.Reserve(initialSegmentCapacity)) {
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::OutOfMemory, "analytic segment scratch reserve failed", 41u));
    }
    m_initialized = true;
    return Result<void>::Success();
}

Result<void> CanvasAnalyticOutput2D::RecordAnalytic(const VfxAnalyticCanvasSubmission& submission,
                                                    VfxCanvasExtractionContext& domainCtx,
                                                    rhi::CommandEncoder* encoder,
                                                    VfxAnalyticCanvasResult& outResult) noexcept {
    outResult = VfxAnalyticCanvasResult{};
    if (!m_initialized) {
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::InvalidState, "CanvasAnalyticOutput2D uninitialized", 42u));
    }
    m_lastRecordedSegments.Clear();

    // 1. Device-lost & device-generation gate (never submit stale-device birth pages).
    if (domainCtx.deviceLost || (domainCtx.outputSet != nullptr && domainCtx.outputSet->IsDeviceLost())) {
        ++domainCtx.outputsSkippedDeviceLost;
        outResult.routing.firstRejectReason = vfx::analytic::AnalyticRejectReason::DeviceLost;
        outResult.routing.errorCode = ErrorCode::DeviceLost;
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::DeviceLost, "device lost: refusing stale analytic VFX submission", 43u));
    }
    if (domainCtx.outputSet != nullptr && submission.birthPageDeviceGeneration != 0u &&
        submission.birthPageDeviceGeneration != domainCtx.outputSet->ActiveDeviceGeneration()) {
        ++domainCtx.outputsSkippedDeviceLost;
        outResult.routing.firstRejectReason = vfx::analytic::AnalyticRejectReason::DeviceLost;
        outResult.routing.errorCode = ErrorCode::DeviceLost;
        return Result<void>::Failure(MakeVfxOutputError(
            ErrorCode::DeviceLost, "stale birth page device generation: rebuild required", 44u));
    }

    // 2. Evaluate analytic capability, dual-stream layout, integer channels, and curve slot binding.
    vfx::analytic::AnalyticRouteRequest routeReq{};
    routeReq.requestedMode = submission.requestedMode;
    routeReq.hasEquivalentCpuPath = submission.hasEquivalentCpuPath;
    routeReq.requiresHistoryOrFeedback = submission.requiresHistoryOrFeedback;
    routeReq.requiresCurveTexture = submission.requiresCurveTexture;
    routeReq.hasValidCurveSlotBinding = submission.curveTexture.IsValid() && submission.curveSampler.IsValid();
    routeReq.requireRngSeqAttributes = submission.requireRngSeqAttributes;
    routeReq.curveTableWidth = submission.curveTableWidth;
    routeReq.curveTableHeight = submission.curveTableHeight;
    routeReq.requiredVsTextureUnits = submission.requiresCurveTexture ? 1u : 0u;
    routeReq.requiredFsTextureUnits = 1u;
    routeReq.maxLiveAgeSteps = submission.maxLiveAgeSteps;
    routeReq.vertexLayout = submission.vertexLayout;

    vfx::analytic::AnalyticDeviceCapabilities effectiveCaps = domainCtx.analyticCaps;
    effectiveCaps.deviceLost = domainCtx.deviceLost;
    const vfx::analytic::AnalyticRoutingResult routing =
        vfx::analytic::EvaluateAnalyticRouting(effectiveCaps, routeReq);
    outResult.routing = routing;

    if (!routing.ok) {
        domainCtx.lastAnalyticRejectReason = routing.firstRejectReason;
        if (submission.requestedMode == vfx::SimMode::ForceGpu) {
            ++domainCtx.analyticForceGpuRejectedCount;
        }
        return Result<void>::Failure(
            Error{routing.errorCode, StringView("Runtime2D.VfxAnalytic"), routing.reasonText, routing.detailLocation});
    }

    if (routing.resolvedPath == vfx::analytic::AnalyticResolvedPath::Cpu) {
        outResult.resolvedPath = VfxExecutionPath::Cpu;
        if (routing.firstRejectReason != vfx::analytic::AnalyticRejectReason::None) {
            domainCtx.lastAnalyticRejectReason = routing.firstRejectReason;
            ++domainCtx.analyticFallbackToCpuCount;
        }
        return Result<void>::Success();
    }

    outResult.resolvedPath = VfxExecutionPath::AnalyticGpu;
    ++domainCtx.analyticOutputsEvaluated;
    ++domainCtx.outputsEvaluated;

    // 3. Coarse viewport & clip culling (viewport-2 full-cull emits 0 draws and 0 extra upload).
    bool culled = false;
    if (domainCtx.graphics != nullptr) {
        vfx::EffectInstanceState tmpInst{};
        tmpInst.worldBounds = submission.worldBounds;
        const ViewportProjectionInfo vpInfo = EvaluateViewportCulling(domainCtx, tmpInst, submission.canvasTarget);
        culled = vpInfo.completelyCulled;
    } else if (domainCtx.enableViewportCulling && submission.worldBounds.hasGeometry &&
               !submission.worldBounds.conservative) {
        if (domainCtx.hasExplicitViewportRect) {
            const Rect2& r = domainCtx.explicitViewportRect;
            if (IsFiniteF32(r.position.x) && IsFiniteF32(r.position.y) && IsFiniteF32(r.size.x) &&
                IsFiniteF32(r.size.y) && r.size.x >= 0.0f && r.size.y >= 0.0f) {
                const float rMaxX = r.position.x + r.size.x;
                const float rMaxY = r.position.y + r.size.y;
                if (submission.worldBounds.maxPoint.x < r.position.x || submission.worldBounds.minPoint.x > rMaxX ||
                    submission.worldBounds.maxPoint.y < r.position.y || submission.worldBounds.minPoint.y > rMaxY) {
                    culled = true;
                    ++domainCtx.outputsCulled;
                }
            }
        } else if (submission.canvasTarget == vfx::CanvasTarget::WorldCanvas && domainCtx.worldCameraView != nullptr &&
                   domainCtx.worldCameraView->projection.valid) {
            const Rect2& wb = domainCtx.worldCameraView->worldBounds;
            if (IsFiniteF32(wb.position.x) && IsFiniteF32(wb.position.y) && IsFiniteF32(wb.size.x) &&
                IsFiniteF32(wb.size.y) && wb.size.x >= 0.0f && wb.size.y >= 0.0f) {
                const float wMaxX = wb.position.x + wb.size.x;
                const float wMaxY = wb.position.y + wb.size.y;
                if (submission.worldBounds.maxPoint.x < wb.position.x || submission.worldBounds.minPoint.x > wMaxX ||
                    submission.worldBounds.maxPoint.y < wb.position.y || submission.worldBounds.minPoint.y > wMaxY) {
                    culled = true;
                    ++domainCtx.outputsCulled;
                }
            }
        }
    }

    if (culled) {
        outResult.culled = true;
        ++domainCtx.analyticOutputsCulled;
        return Result<void>::Success();
    }

    // 4. Zero-instance skip before geometry/buffer recording.
    uint32_t nonEmptySegments = 0u;
    for (size_t i = 0u; i < submission.segments.Size(); ++i) {
        if (submission.segments[i].instanceCount > 0u) {
            ++nonEmptySegments;
        }
    }
    if (nonEmptySegments == 0u) {
        return Result<void>::Success();
    }

    // 5. Preflight geometry slice, pipeline handle, and overflow-safe birth-page ranges before any draw.
    if (!submission.pipeline.IsValid()) {
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::InvalidHandle, "invalid analytic render pipeline", 45u));
    }
    const vfx::analytic::AnalyticGeometrySlice& geom = submission.geometry;
    if (!geom.vertexBuffer.IsValid() || !geom.indexBuffer.IsValid() || geom.vertexCount == 0u ||
        geom.indexCount == 0u || geom.maxIndexValue >= geom.vertexCount) {
        domainCtx.lastAnalyticRejectReason = vfx::analytic::AnalyticRejectReason::InvalidGeometrySlice;
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::InvalidArgument, "invalid analytic geometry slice", 46u));
    }
    for (size_t i = 0u; i < submission.segments.Size(); ++i) {
        const VfxAnalyticSegmentRef& seg = submission.segments[i];
        if (seg.instanceCount == 0u) {
            continue;
        }
        if (!seg.birthBuffer.IsValid()) {
            return Result<void>::Failure(
                MakeVfxOutputError(ErrorCode::InvalidHandle, "invalid analytic birth page buffer", static_cast<uint32_t>(i)));
        }
        if (seg.byteOffset > submission.birthPageBufferByteSize ||
            static_cast<uint64_t>(seg.instanceCount) >
                (submission.birthPageBufferByteSize - seg.byteOffset) / vfx::analytic::kAnalyticBirthRecordBytes) {
            domainCtx.lastAnalyticRejectReason = vfx::analytic::AnalyticRejectReason::BufferRangeOutOfBounds;
            return Result<void>::Failure(MakeVfxOutputError(
                ErrorCode::InvalidArgument, "analytic birth segment exceeds buffer bounds", static_cast<uint32_t>(i)));
        }
    }

    if (nonEmptySegments > m_lastRecordedSegments.Capacity() && !m_lastRecordedSegments.Reserve(nonEmptySegments)) {
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::OutOfMemory, "analytic segment record reserve failed", 47u));
    }

    // 6. Optional RHI CommandEncoder recording (dual-stream slot 0 = 20B geom, slot 1 = 64B birth page).
    if (encoder != nullptr) {
        if (!encoder->InRenderPass()) {
            return Result<void>::Failure(
                MakeVfxOutputError(ErrorCode::InvalidState, "CanvasAnalyticOutput2D requires active render pass", 48u));
        }
        const Result<void> pipeRes = encoder->SetPipeline(submission.pipeline);
        if (pipeRes.IsErr()) {
            return pipeRes;
        }
        if (domainCtx.graphics != nullptr && domainCtx.graphics->HasActiveClip()) {
            const render::ClipState2D clip = domainCtx.graphics->CurrentClipState();
            const Result<void> scRes = encoder->SetScissor(clip.rect);
            if (scRes.IsErr()) {
                return scRes;
            }
        }
        for (uint32_t g = 0u; g < static_cast<uint32_t>(submission.bindGroups.Size()); ++g) {
            if (submission.bindGroups[g].IsValid()) {
                const Result<void> bgRes = encoder->SetBindGroup(g, submission.bindGroups[g]);
                if (bgRes.IsErr()) {
                    return bgRes;
                }
            }
        }
        const uint64_t geomVbBytes =
            static_cast<uint64_t>(geom.vertexCount) * vfx::analytic::kAnalyticGeometryVertexBytes;
        const Result<void> vb0Res = encoder->SetVertexBuffer(0u, geom.vertexBuffer, geom.vertexByteOffset, geomVbBytes);
        if (vb0Res.IsErr()) {
            return vb0Res;
        }
        const Result<void> ibRes = encoder->SetIndexBuffer(geom.indexBuffer, geom.indexFormat, geom.indexByteOffset);
        if (ibRes.IsErr()) {
            return ibRes;
        }

        for (size_t i = 0u; i < submission.segments.Size(); ++i) {
            const VfxAnalyticSegmentRef& seg = submission.segments[i];
            if (seg.instanceCount == 0u) {
                continue;
            }
            const uint64_t segBytes =
                static_cast<uint64_t>(seg.instanceCount) * vfx::analytic::kAnalyticBirthRecordBytes;
            const Result<void> vb1Res = encoder->SetVertexBuffer(1u, seg.birthBuffer, seg.byteOffset, segBytes);
            if (vb1Res.IsErr()) {
                return vb1Res;
            }
            const Result<void> drawRes = encoder->DrawIndexed(geom.indexCount, seg.instanceCount, 0u, 0, 0u);
            if (drawRes.IsErr()) {
                return drawRes;
            }
            (void)m_lastRecordedSegments.TryPushBack(seg);
            ++outResult.segmentsRecorded;
            outResult.instancesRecorded += seg.instanceCount;
        }
    } else {
        for (size_t i = 0u; i < submission.segments.Size(); ++i) {
            const VfxAnalyticSegmentRef& seg = submission.segments[i];
            if (seg.instanceCount == 0u) {
                continue;
            }
            (void)m_lastRecordedSegments.TryPushBack(seg);
            ++outResult.segmentsRecorded;
            outResult.instancesRecorded += seg.instanceCount;
        }
    }

    outResult.birthUploadBytes = submission.birthUploadBytes;
    outResult.compactUploadBytes = submission.compactUploadBytes;
    domainCtx.analyticDrawSegmentsSubmitted += outResult.segmentsRecorded;
    domainCtx.analyticInstancesSubmitted += outResult.instancesRecorded;
    domainCtx.analyticBirthUploadBytes += submission.birthUploadBytes;
    domainCtx.analyticCompactUploadBytes += submission.compactUploadBytes;
    if (submission.usedCompaction) {
        ++domainCtx.analyticCompactPagesUsed;
    }
    return Result<void>::Success();
}

// ============================================================================
// CanvasComputeOutput2D (P19 Stateful GPU Compute Particles)
// ============================================================================

namespace {

[[nodiscard]] bool ComputeBackendEligible(const vfx::compute::ComputeDeviceCapabilities& caps) noexcept {
    if (caps.profile == rhi::GraphicsProfile::WebWebGL2 || caps.profile == rhi::GraphicsProfile::AndroidGLES3) {
        return false;
    }
    return caps.backend == rhi::BackendType::D3D12 || caps.backend == rhi::BackendType::Metal ||
           caps.backend == rhi::BackendType::Vulkan || caps.backend == rhi::BackendType::WebGPU;
}

[[nodiscard]] bool ComputeCapabilitiesTampered(const vfx::compute::ComputeDeviceCapabilities& caps) noexcept {
    if (caps.backend != rhi::BackendType::Auto && caps.profile != rhi::GraphicsProfile::Invalid &&
        rhi::GraphicsBackend(caps.profile) != caps.backend) {
        return true;
    }
    const bool nonComputeBackend = !ComputeBackendEligible(caps);
    if (nonComputeBackend &&
        (rhi::HasFeature(caps.features, rhi::Feature::Compute) || caps.supportsDirectInstancedComputeDraw ||
         caps.supportsSingleDrawIndexedIndirect)) {
        return true;
    }
    if (caps.supportsSingleDrawIndexedIndirect &&
        (!caps.supportsDirectInstancedComputeDraw || !rhi::HasFeature(caps.features, rhi::Feature::Compute) ||
         !rhi::HasFeature(caps.features, rhi::Feature::StorageBuffer))) {
        return true;
    }
    if (caps.minStorageBufferOffsetAlignment != 0u &&
        (!vfx::compute::IsPowerOfTwoU32(caps.minStorageBufferOffsetAlignment) ||
         caps.minStorageBufferOffsetAlignment < 16u)) {
        return true;
    }
    return false;
}

[[nodiscard]] vfx::compute::ComputeExclusionReason CheckCanvasComputeCaps(
    const vfx::compute::ComputeDeviceCapabilities& caps, bool submissionHasComputeVariant) noexcept {
    using Reason = vfx::compute::ComputeExclusionReason;
    if (ComputeCapabilitiesTampered(caps)) {
        return Reason::TamperedCapability;
    }
    if (!ComputeBackendEligible(caps)) {
        return Reason::UnsupportedBackend;
    }
    if (!rhi::HasFeature(caps.features, rhi::Feature::Compute)) {
        return Reason::MissingComputeFeature;
    }
    if (!rhi::HasFeature(caps.features, rhi::Feature::StorageBuffer)) {
        return Reason::MissingStorageBufferFeature;
    }
    if (!caps.queueSupportsComputeAndGraphics) {
        return Reason::MissingComputeGraphicsQueue;
    }
    if (!caps.computeKernelVariantAvailable || !submissionHasComputeVariant) {
        return Reason::MissingKernelVariant;
    }
    if (!caps.pipelinesVerified) {
        return Reason::PipelinesNotVerified;
    }
    if (!caps.supportsDirectInstancedComputeDraw) {
        return Reason::DirectComputeDrawNotVerified;
    }
    if (!caps.supportsAsyncCompletionSummary) {
        return Reason::MissingAsyncCompletionSummary;
    }
    return Reason::None;
}

} // namespace

Result<void> CanvasComputeOutput2D::Initialize(AllocatorContext allocator, size_t initialCapacity) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeVfxOutputError(ErrorCode::InvalidArgument, "invalid allocator", 60u));
    }
    m_lastRecordedDirect = Array<vfx::compute::ComputeDirectDrawDescriptor>(allocator);
    m_lastRecordedIndirect = Array<vfx::compute::ComputeIndirectDrawDescriptor>(allocator);
    if (initialCapacity > 0u &&
        (!m_lastRecordedDirect.Reserve(initialCapacity) || !m_lastRecordedIndirect.Reserve(initialCapacity))) {
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::OutOfMemory, "compute canvas output reserve failed", 61u));
    }
    m_initialized = true;
    return Result<void>::Success();
}

Result<void> CanvasComputeOutput2D::RecordCompute(const VfxComputeCanvasSubmission& submission,
                                                  VfxCanvasExtractionContext& domainCtx, rhi::CommandEncoder* encoder,
                                                  VfxComputeCanvasResult& outResult) noexcept {
    outResult = VfxComputeCanvasResult{};
    if (!m_initialized) {
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::InvalidState, "CanvasComputeOutput2D uninitialized", 62u));
    }
    m_lastRecordedDirect.Clear();
    m_lastRecordedIndirect.Clear();

    // 1. Device-lost & device-generation gate.
    if (domainCtx.deviceLost || (domainCtx.outputSet != nullptr && domainCtx.outputSet->IsDeviceLost())) {
        ++domainCtx.outputsSkippedDeviceLost;
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::DeviceLost, "device lost: refusing stale compute VFX submission", 63u));
    }

    const vfx::compute::ComputeDeviceCapabilities& caps = domainCtx.computeCaps;
    outResult.appliedQualityTier = submission.qualityTier;
    if (ComputeCapabilitiesTampered(caps)) {
        outResult.exclusionReason = vfx::compute::ComputeExclusionReason::TamperedCapability;
        domainCtx.lastComputeExclusion = vfx::compute::ComputeExclusionReason::TamperedCapability;
        return Result<void>::Failure(MakeVfxOutputError(
            ErrorCode::InvalidArgument, "tampered or spoofed compute capabilities rejected", 64u));
    }
    if (submission.requestedMode == vfx::SimMode::CpuOnly) {
        outResult.resolvedPath = VfxExecutionPath::Cpu;
        outResult.drawMode = vfx::compute::ComputeDrawMode::None;
        outResult.vertexStageConsumedComputeOutput = false;
        return Result<void>::Success();
    }

    // 2. Capability, shader-variant, & ForceGpu gate (WebGL2/GLES3/missing variant/AsyncSummary rejected).
    const vfx::compute::ComputeExclusionReason excl = CheckCanvasComputeCaps(caps, submission.hasComputeShaderVariant);
    if (excl != vfx::compute::ComputeExclusionReason::None) {
        outResult.exclusionReason = excl;
        domainCtx.lastComputeExclusion = excl;
        if (submission.requestedMode == vfx::SimMode::ForceGpu || !submission.hasEquivalentCpuPath) {
            ++domainCtx.computeForceGpuRejectedCount;
            return Result<void>::Failure(MakeVfxOutputError(
                ErrorCode::UnsupportedPlatform,
                excl == vfx::compute::ComputeExclusionReason::MissingKernelVariant
                    ? "ForceGpu compute rejected: required compute shader variant missing"
                    : "ForceGpu compute rejected on unsupported backend/capability",
                64u));
        }
        outResult.resolvedPath = VfxExecutionPath::Cpu;
        outResult.drawMode = vfx::compute::ComputeDrawMode::None;
        outResult.vertexStageConsumedComputeOutput = false;
        ++domainCtx.computeFallbackToCpuCount;
        return Result<void>::Success();
    }

    // 3. Preflight Direct descriptor (deviceGeneration, layoutDigest, handles, alignment, bounds, VS barrier).
    const vfx::compute::ComputeDirectDrawDescriptor& direct = submission.directDraw;
    if (direct.key.deviceGeneration == 0u || direct.key.deviceGeneration != caps.deviceGeneration) {
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::VersionMismatch, "compute canvas draw deviceGeneration mismatch", 65u));
    }
    if (domainCtx.outputSet != nullptr && direct.key.deviceGeneration != domainCtx.outputSet->ActiveDeviceGeneration()) {
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::DeviceLost, "stale compute state page device generation", 66u));
    }
    if (submission.expectedLayoutDigest == 0u || direct.key.layoutDigest != submission.expectedLayoutDigest) {
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::IncompatibleContent, "compute state page layoutDigest mismatch", 67u));
    }
    if (!direct.statePageBuffer.IsValid() || !direct.visibleIndexBuffer.IsValid()) {
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::InvalidHandle, "invalid compute statePage or visibleIndex handle", 68u));
    }
    if (!direct.hasStateWriteToVsReadBarrier) {
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::InvalidState, "missing ComputeWrite -> VertexShaderRead barrier", 69u));
    }
    const uint64_t align = caps.minStorageBufferOffsetAlignment > 0u ? caps.minStorageBufferOffsetAlignment : 256u;
    if ((direct.statePageOffsetBytes % align) != 0u || (direct.visibleOffsetBytes % align) != 0u) {
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::InvalidAlignment, "compute storage offset violates alignment", 70u));
    }
    if (direct.statePageSizeBytes < vfx::compute::kStatePageHeaderBytes ||
        !vfx::compute::CheckByteRangeU64(direct.stateBufferTotalBytes, direct.statePageOffsetBytes,
                                         direct.statePageSizeBytes) ||
        direct.visibleSizeBytes == 0u ||
        !vfx::compute::CheckByteRangeU64(direct.visibleBufferTotalBytes, direct.visibleOffsetBytes,
                                         direct.visibleSizeBytes)) {
        return Result<void>::Failure(
            MakeVfxOutputError(ErrorCode::OutOfCapacity, "compute storage buffer range out of bounds", 71u));
    }
    if (direct.drawInstanceUpperBound == 0u || direct.drawInstanceUpperBound > caps.maxDrawInstances) {
        return Result<void>::Failure(MakeVfxOutputError(
            ErrorCode::OutOfCapacity, "compute direct draw instance upper bound invalid or exceeds limit", 71u));
    }

    const bool useIndirect = submission.preferIndirectDraw && caps.supportsSingleDrawIndexedIndirect &&
                             submission.indirectDraw.indirectArgsBuffer.IsValid();
    if (useIndirect) {
        const vfx::compute::ComputeIndirectDrawDescriptor& ind = submission.indirectDraw;
        if (!ind.hasComputeToIndirectBarrier) {
            return Result<void>::Failure(
                MakeVfxOutputError(ErrorCode::InvalidState, "missing ComputeWrite -> IndirectRead barrier", 72u));
        }
        if ((ind.indirectArgsOffsetBytes % 4u) != 0u ||
            ind.indirectArgsRangeBytes != sizeof(vfx::compute::DrawIndexedIndirectArgs) ||
            !vfx::compute::CheckByteRangeU64(ind.indirectBufferTotalBytes, ind.indirectArgsOffsetBytes,
                                             ind.indirectArgsRangeBytes)) {
            return Result<void>::Failure(
                MakeVfxOutputError(ErrorCode::OutOfCapacity, "invalid 20B compute indirect args range", 73u));
        }
        if (ind.args.vertexOffset != 0 || ind.args.firstInstance != 0u || ind.args.instanceCount > ind.visibleCapacity) {
            return Result<void>::Failure(
                MakeVfxOutputError(ErrorCode::InvalidArgument, "invalid single DrawIndexedIndirect args", 74u));
        }
    }

    // 4. Optional RHI CommandEncoder recording for Direct path (or pass/pipeline/binding validation for Indirect).
    // When an encoder is supplied, NEVER silently skip draw recording or accept missing compute-output bindings!
    if (encoder != nullptr) {
        if (!encoder->InRenderPass()) {
            return Result<void>::Failure(
                MakeVfxOutputError(ErrorCode::InvalidState, "CanvasComputeOutput2D requires active render pass", 75u));
        }
        if (!submission.pipeline.IsValid()) {
            return Result<void>::Failure(
                MakeVfxOutputError(ErrorCode::InvalidHandle, "invalid compute render pipeline", 76u));
        }
        if (!submission.quadVertexBuffer.IsValid() || !submission.quadIndexBuffer.IsValid()) {
            return Result<void>::Failure(MakeVfxOutputError(
                ErrorCode::InvalidHandle, "compute canvas draw requires valid quad vertex and index buffers", 76u));
        }
        uint32_t validBindGroups = 0u;
        for (uint32_t g = 0u; g < static_cast<uint32_t>(submission.bindGroups.Size()); ++g) {
            if (submission.bindGroups[g].IsValid()) {
                ++validBindGroups;
            }
        }
        if (submission.requireComputeOutputBinding && validBindGroups == 0u) {
            return Result<void>::Failure(MakeVfxOutputError(
                ErrorCode::InvalidHandle,
                "compute canvas draw requires bind group exposing compute-written state page to vertex stage", 76u));
        }
        const Result<void> pipeRes = encoder->SetPipeline(submission.pipeline);
        if (pipeRes.IsErr()) {
            return pipeRes;
        }
        for (uint32_t g = 0u; g < static_cast<uint32_t>(submission.bindGroups.Size()); ++g) {
            if (submission.bindGroups[g].IsValid()) {
                const Result<void> bgRes = encoder->SetBindGroup(g, submission.bindGroups[g]);
                if (bgRes.IsErr()) {
                    return bgRes;
                }
            }
        }
        const Result<void> vbRes = encoder->SetVertexBuffer(0u, submission.quadVertexBuffer, submission.quadVertexOffset,
                                                            submission.quadVertexBytes);
        if (vbRes.IsErr()) {
            return vbRes;
        }
        const Result<void> ibRes =
            encoder->SetIndexBuffer(submission.quadIndexBuffer, submission.quadIndexFormat, submission.quadIndexOffset);
        if (ibRes.IsErr()) {
            return ibRes;
        }
        if (!useIndirect) {
            const Result<void> drawRes =
                encoder->DrawIndexed(direct.indexCountPerInstance, direct.drawInstanceUpperBound, 0u, 0, 0u);
            if (drawRes.IsErr()) {
                return drawRes;
            }
        }
    }

    outResult.resolvedPath = VfxExecutionPath::ComputeGpu;
    outResult.recorded = true;
    outResult.vertexStageConsumedComputeOutput = true;
    ++domainCtx.computeOutputsEvaluated;
    ++domainCtx.outputsEvaluated;
    domainCtx.computeStateUploadBytes += submission.stateUploadBytes;

    if (useIndirect) {
        if (m_lastRecordedIndirect.Capacity() == 0u && !m_lastRecordedIndirect.Reserve(1u)) {
            return Result<void>::Failure(MakeVfxOutputError(ErrorCode::OutOfMemory, "indirect record reserve failed", 77u));
        }
        (void)m_lastRecordedIndirect.TryPushBack(submission.indirectDraw);
        outResult.drawMode = vfx::compute::ComputeDrawMode::SingleIndexedIndirect;
        outResult.instancesSubmitted = submission.indirectDraw.args.instanceCount;
        outResult.emptyInstanceVertexCost = 0u;
        ++domainCtx.computeIndirectDrawsSubmitted;
    } else {
        if (m_lastRecordedDirect.Capacity() == 0u && !m_lastRecordedDirect.Reserve(1u)) {
            return Result<void>::Failure(MakeVfxOutputError(ErrorCode::OutOfMemory, "direct record reserve failed", 78u));
        }
        (void)m_lastRecordedDirect.TryPushBack(direct);
        outResult.drawMode = vfx::compute::ComputeDrawMode::DirectInstanced;
        outResult.instancesSubmitted = direct.drawInstanceUpperBound;
        outResult.emptyInstanceVertexCost = direct.emptyInstanceVertexCost;
        ++domainCtx.computeDirectDrawsSubmitted;
        domainCtx.computeEmptyInstanceVertexCost += direct.emptyInstanceVertexCost;
    }
    if (submission.isTrailStrip) {
        ++domainCtx.computeTrailDrawsSubmitted;
    }
    return Result<void>::Success();
}

} // namespace nova::runtime2d
