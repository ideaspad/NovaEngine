#include "runtime_app_internal.hpp"
#include "presentation/assembly/material_pipeline_registry.hpp"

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

} // namespace

Result<void> Runtime2DAppImpl::ConfigureScreenAdapter() noexcept {
    RegisterPresentationHost();
    camera::ScreenAdapterConfig scfg{};
    scfg.designWidth = static_cast<float>(width);
    scfg.designHeight = static_cast<float>(height);
    scfg.scaleMode = scaleMode;
    scfg.safePolicy = safeAreaPolicy;
    scfg.maxDpr = maxDpr > 0.0f ? maxDpr : 2.0f;
    scfg.renderScale = 1.0f;

    camera::SurfaceMetrics metrics{};
    metrics.logicalWidth = width;
    metrics.logicalHeight = height;
    metrics.rawDpr = dpr > 0.0f ? dpr : 1.0f;
    metrics.safeArea = safeAreaInsets;

    const camera::NormalizedViewport fullViewport{};
    Result<void> r = screenAdapter.CommitSurface(metrics, scfg, fullViewport);
    if (r.IsOk()) {
        if (!camera.HasViewport(kPrimaryViewportId)) {
            r = camera.RegisterViewport(kPrimaryViewportId, scfg, fullViewport);
        }
        if (r.IsOk()) {
            r = camera.CommitViewport(kPrimaryViewportId, metrics, scfg, fullViewport);
        }
    }
    if (r.IsOk() && input.IsInitialized()) {
        r = input.SetSurface(screenAdapter);
    }
    return r;
}

void Runtime2DAppImpl::StageUpdate(float dt) noexcept {
    const FrameTimeView ft = kernel ? kernel->CurrentFrameTime()
                                    : FrameTimeView{fixedDt, dt, dt, 1.0f};
    const bool worldPaused = hostServices && hostServices->Paused();
    [[maybe_unused]] const bool hostBlocked = hostServices && hostServices->lifecycle.HostBlocked();
    // StepFixedTicks presents the exact committed tick. Only frames driven by
    // elapsed time interpolate between the two fixed simulation snapshots.
    const float clampedAlpha = presentingExplicitTick ? 1.0f : fminf(1.0f, fmaxf(0.0f, ft.interpolationAlpha));

    lastClockState.fixedDt = ft.fixedDt > 0.0 ? ft.fixedDt : fixedDt;
    lastClockState.visualDt = ft.visualDt;
    lastClockState.uiUnscaledDt = ft.uiUnscaledDt;
    lastClockState.interpolationAlpha = clampedAlpha;

    if (worldPaused && input.IsInitialized()) {
        (void)input.PumpOnly();
    }

    (void)camera.StepVisualFrame(kPrimaryViewportId, clampedAlpha, ft.visualDt);

    if (uiRefreshPendingAfterCommit) {
        uiRefreshPendingAfterCommit = false;
        (void)RefreshLocalizedHudStrings();
    }

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (uiEnabled && uiSystem.IsInitialized()) {
        if (hostServices && hostServices->lifecycle.ManualPaused() && !hostBlocked) {
            DrainPausedHudActions();
        }
        // UI ticks strictly on uiUnscaledDt (4th clock domain) so menus/animations stay alive while paused!
        if (uiWindowStack.IsInitialized()) {
            (void)uiWindowStack.Update(static_cast<double>(ft.uiUnscaledDt));
        } else if (uiCtx.IsValid()) {
            (void)uiSystem.UpdateContext(uiCtx, static_cast<double>(ft.uiUnscaledDt));
        }
    }
#endif

    AdvanceLivePresentationFrame(ft, worldPaused, hostBlocked);
}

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
        return;
    }

    const double rawFrameDt = static_cast<double>(ft.uiUnscaledDt > 0.0f ? ft.uiUnscaledDt : ft.visualDt);
    (void)b.clockController.BeginRealtimeFrame(rawFrameDt);
    const nova::presentation::time::WorldTimeObservation obs =
        b.clockController.FinishFixedBatchAndEnterUpdate(true);

    if (ft.visualDt > 0.0f && !worldPaused) {
        ++b.worldVisualAdvances;
    }
    if (ft.uiUnscaledDt > 0.0f && !hostBlocked) {
        ++b.uiUnscaledAdvances;
    }

    tween::StepClock twClock{};
    twClock.sessionId = runtimeSessionId;
    twClock.worldKey = activeWorldKey != 0u ? activeWorldKey : 1u;
    twClock.updateSequence = obs.presentationUpdateSeq;
    twClock.worldPaused = worldPaused;
    twClock.uiPaused = hostBlocked;
    twClock.isRedrawOnly = false;
    (void)tween::CheckedSecondsToNs(worldPaused ? 0.0 : static_cast<double>(ft.visualDt), twClock.visualDtNs);
    (void)tween::CheckedSecondsToNs(hostBlocked ? 0.0 : static_cast<double>(ft.uiUnscaledDt), twClock.uiUnscaledDtNs);
    const tween::StepReport twRep = b.tweenEngine.Step(twClock, b.tweenPropertyBridge, nullptr);
    if (twRep.error.IsOk() && !twRep.skippedDuplicateSequence) {
        ++b.tweenStepsExecuted;
    }

    // Advance live NEF1 CPU VFX instances in their respective clock domain (60Hz discrete substeps).
    if (!b.activeCpuVfx.IsEmpty()) {
        constexpr double kCpuVfxFixedStepSec = 1.0 / 60.0;
        constexpr uint32_t kMaxCpuVfxSubstepsPerFrame = 4u;
        constexpr double kMaxCpuVfxRemainderSec =
            kCpuVfxFixedStepSec * static_cast<double>(kMaxCpuVfxSubstepsPerFrame);

        uint32_t worldSubsteps = 0u;
        if (!worldPaused && ft.visualDt > 0.0f) {
            b.vfxStepRemainderSec += static_cast<double>(ft.visualDt);
            if (b.vfxStepRemainderSec > kMaxCpuVfxRemainderSec) {
                b.vfxStepRemainderSec = kMaxCpuVfxRemainderSec;
            }
            while (b.vfxStepRemainderSec >= kCpuVfxFixedStepSec && worldSubsteps < kMaxCpuVfxSubstepsPerFrame) {
                b.vfxStepRemainderSec -= kCpuVfxFixedStepSec;
                ++worldSubsteps;
            }
        }
        uint32_t uiSubsteps = 0u;
        if (!hostBlocked && ft.uiUnscaledDt > 0.0f) {
            b.uiVfxStepRemainderSec += static_cast<double>(ft.uiUnscaledDt);
            if (b.uiVfxStepRemainderSec > kMaxCpuVfxRemainderSec) {
                b.uiVfxStepRemainderSec = kMaxCpuVfxRemainderSec;
            }
            while (b.uiVfxStepRemainderSec >= kCpuVfxFixedStepSec && uiSubsteps < kMaxCpuVfxSubstepsPerFrame) {
                b.uiVfxStepRemainderSec -= kCpuVfxFixedStepSec;
                ++uiSubsteps;
            }
        }
        for (size_t i = 0u; i < b.activeCpuVfx.Size(); ++i) {
            auto& slot = b.activeCpuVfx.Data()[i];
            if (!slot.active || !slot.instance.IsInitialized()) {
                continue;
            }
            const uint32_t steps = slot.worldScaled ? worldSubsteps : uiSubsteps;
            if (steps > 0u) {
                (void)slot.instance.AdvanceSteps(steps, {});
            }
        }
        internal::ReclaimInactiveCpuVfxSlots(b);
    }

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (!hostBlocked && ft.uiUnscaledDt > 0.0f) {
        b.uiBridge.AdvanceClocks(static_cast<double>(ft.uiUnscaledDt), worldPaused);
    }
#endif
}

Result<void> Runtime2DAppImpl::ExtractLivePresentationWorld(const camera::Camera2DSnapshot& /*visualCamera*/) noexcept {
    if (!livePresentation.bundle) {
        return Result<void>::Success();
    }
    auto& b = *livePresentation.bundle;
    b.lastExtractedSpriteSegments = 0u;
    b.lastExtractedVfxQuads = 0u;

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
            nova::presentation::sprites::SpriteExtractor::ExtractViewport(
                b.spriteCache, vp, {}, b.activeSpriteDraws.AsSpan(), {}, allocator, b.spritePlanScratch);
        if (exRes.error.IsOk()) {
            b.lastExtractedSpriteSegments = b.spritePlanScratch.stats.segmentCount;
            if (!b.spritePlanScratch.segments.IsEmpty()) {
                Result<void> sub =
                    nova::presentation::sprites::SpriteExtractor::SubmitPlanToGraphics2D(b.spritePlanScratch, graphics);
                if (sub.IsErr()) {
                    return sub;
                }
            }
        }
    }

    // 2. Read-only extraction of active P12 NEF1 VfxCpuEffectInstance quads onto WorldCanvas.
    if (!b.activeCpuVfx.IsEmpty()) {
        uint32_t totalQuads = 0u;
        vfx::VfxViewportClipRect clip{};
        clip.enabled = false;
        const uint64_t devGen = renderer.DeviceGeneration();
        for (size_t i = 0u; i < b.activeCpuVfx.Size(); ++i) {
            const auto& slot = b.activeCpuVfx.Data()[i];
            if (!slot.active || !slot.instance.IsInitialized()) {
                continue;
            }
            b.cpuVfxExtractScratch.Clear();
            Result<void> ex = slot.instance.ExtractReadOnly(kPrimaryViewportId, 1u, devGen, clip, deviceLost,
                                                            b.cpuVfxExtractScratch);
            if (ex.IsErr()) {
                return ex;
            }
            const Span<const vfx::VfxQuadInstanceCpu> quads = b.cpuVfxExtractScratch.quads.AsSpan();
            for (size_t q = 0u; q < quads.Size(); ++q) {
                const vfx::VfxQuadInstanceCpu& qi = quads[q];
                const Rect2 dstRect(Vec2(qi.worldPos.x - qi.size.x * 0.5f, qi.worldPos.y - qi.size.y * 0.5f),
                                    Vec2(qi.size.x, qi.size.y));
                render::DrawSubmitOptions opts{};
                opts.pipeline = renderer.QuadAlphaPipeline();
                opts.sampler = renderer.NearestSampler();
                opts.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
                opts.sortingLayer = 2;
                opts.zIndex = static_cast<int16_t>(qi.localOrder);
                opts.explicitStableOrder = UINT64_C(50000) + static_cast<uint64_t>(totalQuads);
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
        b.lastExtractedVfxQuads = totalQuads;
    }

    return Result<void>::Success();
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
        const MetaComponent* mc = sw->GetMeta(h);
        if (mc != nullptr && !mc->active) {
            continue;
        }
        if (visIdx < visualVisibilityCount && !visualVisibility.Data()[visIdx].visible) {
            continue;
        }
        const Sprite2DComponent* sp = sw->GetSprite2D(h);
        if (sp != nullptr && !sp->visible) {
            continue;
        }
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
        opts.zIndex = sp != nullptr ? sp->zIndex : static_cast<int16_t>(mc != nullptr ? mc->kind : 0u);
        opts.explicitStableOrder = 100u + static_cast<uint64_t>(visIdx);
        opts.entityStableId = h.raw;
        opts.isOpaque = (blend == SpriteBlendMode2D::Opaque);

        if (sp != nullptr && sp->shape == SpriteShape2D::SdfRect) {
            step = graphics.DrawRoundedRect(dstRect, colorRgba, sp->cornerRadius, drawRot, zDepth, opts);
        } else {
            rhi::TextureHandle tex = renderer.SpriteAtlasTexture();
            if (sp != nullptr && sp->textureAssetId != 0u) {
                const rhi::TextureHandle projTex = renderer.ResolveProjectTexture(sp->textureAssetId);
                if (!projTex.IsValid()) {
                    return Result<void>::Failure(
                        MakeRuntimeError(ErrorCode::NotFound, "project texture unavailable during extraction", visIdx));
                }
                tex = projTex;
            }
            Rect2 uvRect(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f));
            if (sp != nullptr) {
                if (sp->useExplicitUv) {
                    uvRect = Rect2(Vec2(sp->u0, sp->v0), Vec2(sp->u1 - sp->u0, sp->v1 - sp->v0));
                } else if (sp->textureAssetId == 0u) {
                    const uint32_t tile = sp->atlasTileIndex & 3u;
                    const float u0 = (tile & 1u) ? 0.5f : 0.0f;
                    const float v0 = (tile & 2u) ? 0.5f : 0.0f;
                    uvRect = Rect2(Vec2(u0, v0), Vec2(0.5f, 0.5f));
                }
            }
            step = graphics.DrawImage(tex, uvRect, dstRect, drawRot, zDepth, colorRgba, opts);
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
            : 1u;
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

    // 5. Unified single-context UI submission into primary `graphics` on kScreenCanvasId.
    uint32_t extractedUiDraws = 0u;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    extractedUiFrameBegun = false;
    extractedUiPresentationPrepared = false;
    extractedUiNovaViewCallbacks = 0u;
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

    const rhi::ColorF clearColor{0.05f, 0.08f, 0.14f, 1.0f};
    Result<void> step = renderer.RenderFrame(graphics, batcher, clearColor, &lastRenderStats, extractedTargetOverride);
    const RenderGraphTelemetry tel = renderer.LastRenderGraphTelemetry();
    lastExtractedSnapshot.stageCosts.renderGraphCompileNs = tel.renderGraphCompileNs;
    lastExtractedSnapshot.stageCosts.encodeDurationNs = tel.encodeDurationNs;
    lastExtractedSnapshot.stageCosts.presentDurationNs = tel.presentDurationNs;
    lastRenderStageCostStats = lastExtractedSnapshot.stageCosts;

    if (step.IsOk()) {
        ++presentFrameId;
        lastFrameResult.code = RuntimeFrameResultCode::Presented;
        lastFrameResult.firstError = Error{};
    } else if (detail::IsFrameSlotBackpressure(step.GetError())) {
        lastFrameResult.code = RuntimeFrameResultCode::FrameSlotBusy;
        lastFrameResult.firstError = step.GetError();
    } else {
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
            Result<uint64_t> pub = livePresentation.bundle->uiBridge.FinalizeAndPublishFrame(presentFrameId);
            livePresentation.bundle->uiNovaViewRenderCallbacks += extractedUiNovaViewCallbacks;
            livePresentation.bundle->uiSlotDrawsLastFrame =
                pub.IsOk() ? static_cast<uint32_t>(livePresentation.bundle->uiBridge.LastFrameDraws().Size()) : 0u;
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
    return step;
}

Result<void> Runtime2DAppImpl::ExtractAndRender(rhi::TextureViewHandle targetOverride) noexcept {
    Result<void> step = StageExtractImpl(targetOverride);
    if (step.IsErr()) {
        lastFrameResult.code = RuntimeFrameResultCode::Failed;
        lastFrameResult.firstError = step.GetError();
        return step;
    }
    return StageRenderImpl();
}

void Runtime2DAppImpl::StageExtract(float) noexcept {
    if (hasStepError) {
        return;
    }
    Result<void> r = StageExtractImpl(overrideColorView);
    if (r.IsErr()) {
        hasRenderError = true;
        lastStepError = r.GetError();
        CopyUtf8(lastFatalError, sizeof(lastFatalError), lastStepError.message);
        LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Extract"), StringView("rt.extract_error"),
                 StringView(lastFatalError), lastStepError.code);
        if (kernel) {
            kernel->AbortFrame(lastStepError);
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
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 33u));
    }
    if (m_impl->livePresentation.bundle) {
        (void)m_impl->livePresentation.bundle->clockController.BeginRedrawOnly();
        ++m_impl->livePresentation.bundle->redrawSkippedAdvances;
    }
    const rhi::TextureViewHandle target =
        overrideColorView.IsValid() ? overrideColorView : m_impl->overrideColorView;
    return m_impl->ExtractAndRender(target);
}

RuntimeFrameResultCode Runtime2DApp::RenderFrameWithResult(rhi::TextureViewHandle overrideColorView) noexcept {
    if (!IsInitialized()) {
        return RuntimeFrameResultCode::Failed;
    }
    const Result<void> result = RenderFrame(overrideColorView);
    if (result.IsErr()) {
        m_impl->lastFrameResult.code = detail::IsFrameSlotBackpressure(result.GetError())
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
        frame.deviceGeneration != m_impl->renderer.DeviceGeneration() || token.epoch != m_impl->device->GetEpoch()) {
        return {};
    }
    return token;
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
    const uint32_t prevWidth = m_impl->width;
    const uint32_t prevHeight = m_impl->height;
    const float prevDpr = m_impl->dpr;
    const camera::SafeAreaInsets prevSafeArea = m_impl->safeAreaInsets;
    const camera::SafeAreaPolicy prevPolicy = m_impl->safeAreaPolicy;
    const camera::ScaleMode prevScaleMode = m_impl->scaleMode;
    const bool dimsChanged = (width != prevWidth || height != prevHeight);

    Result<void> r = Result<void>::Success();
    if (dimsChanged) {
        r = m_impl->renderer.Resize(width, height);
        if (r.IsErr()) {
            return r;
        }
    }

    m_impl->width = width;
    m_impl->height = height;
    m_impl->dpr = dpr;
    m_impl->safeAreaInsets = safeArea;
    m_impl->safeAreaPolicy = policy;
    m_impl->scaleMode = scaleMode;
    r = m_impl->ConfigureScreenAdapter();
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (r.IsOk() && m_impl->uiEnabled && m_impl->uiSystem.IsInitialized() && m_impl->uiCtx.IsValid()) {
        r = m_impl->uiSystem.ResizeContext(m_impl->uiCtx, static_cast<int32_t>(width), static_cast<int32_t>(height),
                                           m_impl->dpr);
        if (r.IsOk()) {
            r = m_impl->uiSystem.UpdateContext(m_impl->uiCtx, 0.0);
        }
    }
#endif
    if (r.IsErr()) {
        m_impl->width = prevWidth;
        m_impl->height = prevHeight;
        m_impl->dpr = prevDpr;
        m_impl->safeAreaInsets = prevSafeArea;
        m_impl->safeAreaPolicy = prevPolicy;
        m_impl->scaleMode = prevScaleMode;
        if (dimsChanged) {
            (void)m_impl->renderer.Resize(prevWidth, prevHeight);
        }
        (void)m_impl->ConfigureScreenAdapter();
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (m_impl->uiEnabled && m_impl->uiSystem.IsInitialized() && m_impl->uiCtx.IsValid()) {
            (void)m_impl->uiSystem.ResizeContext(m_impl->uiCtx, static_cast<int32_t>(prevWidth),
                                                 static_cast<int32_t>(prevHeight), prevDpr);
            (void)m_impl->uiSystem.UpdateContext(m_impl->uiCtx, 0.0);
        }
#endif
        return r;
    }

    if (m_impl->hostServices) {
        (void)m_impl->hostServices->lifecycle.OnSurfaceChanged(nullptr);
    }
    m_impl->CancelHudPress();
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

} // namespace nova::runtime2d
