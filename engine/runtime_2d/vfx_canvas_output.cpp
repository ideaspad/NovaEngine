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

[[nodiscard]] render::DrawGroupMode ResolveDrawGroupMode(const vfx::OutputConfig& cfg) noexcept {
    using Mode = render::DrawGroupMode;
    switch (cfg.drawOrderMode) {
        case vfx::DrawOrderMode::NormalPainterOrder: return Mode::NormalPainterOrder;
        case vfx::DrawOrderMode::TransparentDepthBackToFront: return Mode::TransparentDepthBackToFront;
        case vfx::DrawOrderMode::ExplicitDepthOpaqueFrontToBack: return Mode::ExplicitDepthOpaqueFrontToBack;
        case vfx::DrawOrderMode::LocalYSort: return Mode::LocalYSort;
        case vfx::DrawOrderMode::Auto:
            return cfg.sortBackToFront ? Mode::TransparentDepthBackToFront : Mode::NormalPainterOrder;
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

    const bool hasSize = particles.HasAttr(vfx::Attr_Size);
    const bool hasColor = particles.HasAttr(vfx::Attr_Color);
    const bool hasRot = particles.HasAttr(vfx::Attr_Rotation);
    const bool hasSubUv = particles.HasAttr(vfx::Attr_SubUV) && inst.subUvColumns > 0u && inst.subUvRows > 0u;
    const float invCols = hasSubUv ? (1.0f / static_cast<float>(inst.subUvColumns)) : 1.0f;
    const float invRows = hasSubUv ? (1.0f / static_cast<float>(inst.subUvRows)) : 1.0f;

    const vfx::Vec3* positions = particles.positions.Data();
    const Vec2* sizes = hasSize ? particles.sizes.Data() : nullptr;
    const uint32_t* colors = hasColor ? particles.colorsRGBA.Data() : nullptr;
    const float* rotations = hasRot ? particles.rotations.Data() : nullptr;
    const uint16_t* frames = hasSubUv ? particles.subUvFrames.Data() : nullptr;
    const uint32_t packedFlags = render::PackInstanceFlags(0u, render::ShapeType2D::Sprite, outCfg.blendMode, 0u);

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
        quad.zDepth = ResolveDepth(outCfg.zDepth + positions[i].z, groupMode);
        quad.colorRGBA = vfx::EncodeColorForBlendMode(hasColor ? colors[i] : 0xFFFFFFFFu, outCfg.blendMode);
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
        if (inst.localSpace) {
            cur = TransformLocal2D(cur, inst);
            pPrev = TransformLocal2D(pPrev, inst);
            pNext = TransformLocal2D(pNext, inst);
        }

        if (i > 0u) {
            const float dx = cur.x - prevWorld.x;
            const float dy = cur.y - prevWorld.y;
            const double segLen = sqrt(static_cast<double>(dx) * static_cast<double>(dx) +
                                       static_cast<double>(dy) * static_cast<double>(dy));
            const double avgW = 0.5 * (static_cast<double>(fabsf(prevWidth)) + static_cast<double>(fabsf(pt.width)));
            trailCoveragePx2 += segLen * avgW * areaScale;
        }
        prevWorld = cur;
        prevWidth = pt.width;

        Vec2 tangent(1.0f, 0.0f);
        if (i == 0u) {
            tangent = Vec2(pNext.x - cur.x, pNext.y - cur.y);
        } else if (i + 1u == ptCount) {
            tangent = Vec2(cur.x - pPrev.x, cur.y - pPrev.y);
        } else {
            tangent = Vec2(pNext.x - pPrev.x, pNext.y - pPrev.y);
        }
        const Vec2 n = SafeNormal2D(tangent);
        const float halfW = pt.width * 0.5f;
        const float u = static_cast<float>(i) / denom;

        render::Vertex2D v0{};
        v0.x = cur.x + n.x * halfW;
        v0.y = cur.y + n.y * halfW;
        v0.colorRGBA = vfx::EncodeColorForBlendMode(pt.colorRGBA, outCfg.blendMode);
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

} // namespace nova::runtime2d
