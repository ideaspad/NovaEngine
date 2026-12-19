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

struct OffscreenCoordinator {
    bool active = false;
    const Renderer2D* rendererKey = nullptr;
    Runtime2DAppImpl* impl = nullptr;
    OffscreenTargetCameraState cameras[kMaxOffscreenCameraSlots]{};
    OffscreenCandidateWork candidates[kMaxOffscreenCameraSlots]{};
    uint32_t candidateCount = 0u;
    render::Batcher2D offscreenBatcher{};
    OffscreenRecoveryReport lastRecoveryReport{};
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    uint32_t failRebuildOrdinalForTest = UINT32_MAX;
#endif

    void ResetAll() noexcept {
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
#endif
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

void BuildOffscreenCameraTransforms(const OffscreenCameraConfig& cam, rhi::Rect2D clampedVp, uint32_t targetW,
                                    uint32_t targetH, Mat3& outWorldToTargetPixel,
                                    Transform2D& outTargetPixelToWorld) noexcept {
    const float z = (isfinite(cam.zoom) && cam.zoom > 1e-4f) ? cam.zoom : 1.0f;
    const float invZ = 1.0f / z;
    const float rot = isfinite(cam.rotationRad) ? cam.rotationRad : 0.0f;
    const float cx = isfinite(cam.position.x) ? cam.position.x : 0.0f;
    const float cy = isfinite(cam.position.y) ? cam.position.y : 0.0f;

    const float centerX = (clampedVp.width > 0u)
                              ? (static_cast<float>(clampedVp.x) + static_cast<float>(clampedVp.width) * 0.5f)
                              : (static_cast<float>(targetW) * 0.5f);
    const float centerY = (clampedVp.height > 0u)
                              ? (static_cast<float>(clampedVp.y) + static_cast<float>(clampedVp.height) * 0.5f)
                              : (static_cast<float>(targetH) * 0.5f);

    const float cNeg = cosf(-rot);
    const float sNeg = sinf(-rot);
    outWorldToTargetPixel = Mat3::Identity();
    outWorldToTargetPixel.m[0][0] = z * cNeg;
    outWorldToTargetPixel.m[0][1] = -z * sNeg;
    outWorldToTargetPixel.m[0][2] = centerX - (outWorldToTargetPixel.m[0][0] * cx + outWorldToTargetPixel.m[0][1] * cy);
    outWorldToTargetPixel.m[1][0] = z * sNeg;
    outWorldToTargetPixel.m[1][1] = z * cNeg;
    outWorldToTargetPixel.m[1][2] = centerY - (outWorldToTargetPixel.m[1][0] * cx + outWorldToTargetPixel.m[1][1] * cy);

    const float cPos = cosf(rot);
    const float sPos = sinf(rot);
    outTargetPixelToWorld = Transform2D::Identity();
    outTargetPixelToWorld.m00 = invZ * cPos;
    outTargetPixelToWorld.m01 = -invZ * sPos;
    outTargetPixelToWorld.m02 = cx - (outTargetPixelToWorld.m00 * centerX + outTargetPixelToWorld.m01 * centerY);
    outTargetPixelToWorld.m10 = invZ * sPos;
    outTargetPixelToWorld.m11 = invZ * cPos;
    outTargetPixelToWorld.m12 = cy - (outTargetPixelToWorld.m10 * centerX + outTargetPixelToWorld.m11 * centerY);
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

void AbortBegunOffscreenPoolWrites(OffscreenCoordinator& coord, Runtime2DAppImpl& impl) noexcept {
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
                (void)b.renderTexturePool.PublishCandidate(worldKey, rec.handle, c.attempt, {}, false, &b.targetFences);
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
        if (!targetFailed && coord->failRebuildOrdinalForTest == ord) {
            coord->failRebuildOrdinalForTest = UINT32_MAX;
            targetFailed = true;
            targetErr = MakeRuntimeError(ErrorCode::OutOfMemory,
                                         "injected offscreen target ordinal rebuild allocation failure", rec.handle.slot);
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
                    (void)activeDevice->DestroyTexture(rec.gpuTexture);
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
                break;
            }
        }
    }
    return coord;
}

} // namespace

Result<void> Runtime2DAppImpl::ConfigureScreenAdapter() noexcept {
    RegisterPresentationHost();
    if (OffscreenCoordinator* coord = EnsureCoordinatorRegistered(*this); coord != nullptr && renderer.IsInitialized()) {
        renderer.SetScreenCanvasId(kScreenCanvasId);
        renderer.SetRuntimeAppLifecycleHooks(coord, &OnCoordinatorDeviceRebound, &OnCoordinatorDeviceLost,
                                             &OnCoordinatorShutdown);
    }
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
                    const MetaComponent* mc = sw->GetMeta(h);
                    if (mc != nullptr && !mc->active) {
                        continue;
                    }
                    if (camSt->config.kindMask != 0u) {
                        const uint32_t kindBit = 1u << ((mc != nullptr ? mc->kind : 0u) & 31u);
                        if ((camSt->config.kindMask & kindBit) == 0u) {
                            continue;
                        }
                    }
                    const Sprite2DComponent* sp = sw->GetSprite2D(h);
                    if (sp != nullptr && !sp->visible) {
                        continue;
                    }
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
                }
                if (camSt->config.renderLivePresentation) {
                    worldHb.U32(static_cast<uint32_t>(b.activeSpriteDraws.Size()));
                    worldHb.U32(b.lastExtractedVfxQuads);
                    worldHb.U64(b.tweenStepsExecuted);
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

                rhi::Rect2D clampedVp{};
                bool emptyVp = false;
                ComputeClampedViewport(camSt->config, rec.width, rec.height, clampedVp, emptyVp);

                Mat3 worldToTargetPx = Mat3::Identity();
                Transform2D targetPxToWorld = Transform2D::Identity();
                BuildOffscreenCameraTransforms(camSt->config, clampedVp, rec.width, rec.height, worldToTargetPx,
                                               targetPxToWorld);

                camSt->candidateGraphics.BeginFrame();
                renderer.ConfigureGraphics(camSt->candidateGraphics);
                uint32_t extractedDraws = 0u;
                HashBuilder sceneHb;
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
                        const MetaComponent* mc = sw->GetMeta(h);
                        if (mc != nullptr && !mc->active) {
                            continue;
                        }
                        if (camSt->config.kindMask != 0u) {
                            const uint32_t kindBit = 1u << ((mc != nullptr ? mc->kind : 0u) & 31u);
                            if ((camSt->config.kindMask & kindBit) == 0u) {
                                continue;
                            }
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
                        opts.zIndex = sp != nullptr ? sp->zIndex : static_cast<int16_t>(mc != nullptr ? mc->kind : 0u);
                        opts.explicitStableOrder = 100u + static_cast<uint64_t>(visIdx);
                        opts.entityStableId = h.raw;
                        opts.isOpaque = (blend == SpriteBlendMode2D::Opaque);

                        if (sp != nullptr && sp->shape == SpriteShape2D::SdfRect) {
                            step = camSt->candidateGraphics.DrawRoundedRect(dstRect, colorRgba, sp->cornerRadius,
                                                                            drawRot, zDepth, opts);
                        } else {
                            rhi::TextureHandle tex = renderer.SpriteAtlasTexture();
                            if (sp != nullptr && sp->textureAssetId != 0u) {
                                const rhi::TextureHandle projTex = renderer.ResolveProjectTexture(sp->textureAssetId);
                                if (!projTex.IsValid()) {
                                    step = Result<void>::Failure(MakeRuntimeError(
                                        ErrorCode::NotFound, "project texture unavailable for offscreen target",
                                        rec.handle.slot));
                                    break;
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
                            step = camSt->candidateGraphics.DrawImage(tex, uvRect, dstRect, drawRot, zDepth, colorRgba,
                                                                      opts);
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

                    if (step.IsOk() && camSt->config.renderLivePresentation && !b.activeSpriteDraws.IsEmpty()) {
                        nova::presentation::sprites::ViewportExtractionDesc vp{};
                        vp.viewportId = static_cast<uint16_t>(rec.handle.slot);
                        vp.targetId = rec.handle.slot;
                        vp.targetGeneration = rec.handle.generation;
                        vp.deviceEpoch = curDevGen;
                        vp.canvasId = 0u;
                        vp.canvasOrder = render::kWorldCanvasDefaultOrder;
                        vp.enableCulling = false;
                        const nova::presentation::sprites::SpriteBatchSubmitResult exRes =
                            nova::presentation::sprites::SpriteExtractor::ExtractViewport(
                                b.spriteCache, vp, {}, b.activeSpriteDraws.AsSpan(), {}, allocator,
                                b.spritePlanScratch);
                        if (exRes.error.IsOk() && !b.spritePlanScratch.segments.IsEmpty()) {
                            step = nova::presentation::sprites::SpriteExtractor::SubmitPlanToGraphics2D(
                                b.spritePlanScratch, camSt->candidateGraphics);
                            if (step.IsOk()) {
                                extractedDraws += b.spritePlanScratch.stats.segmentCount;
                                sceneHb.U32(b.spritePlanScratch.stats.segmentCount);
                            }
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
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
                cand.candidateCameraToken.viewportId = rec.handle.slot;
                cand.candidateCameraToken.metricsRevision = surfRev;
                cand.candidateCameraToken.cameraGeneration = camSt->cameraGeneration;
                cand.candidateCameraToken.presentationToken = 0u;
                cand.candidateCameraToken.targetPixelToWorld = targetPxToWorld;
                cand.candidateCameraToken.valid = !emptyVp;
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
                (void)b.uiBridge.UpdateTargetContent(rec.handle.slot, rec.contentVersion, b.uiBridge.DeviceEpoch(),
                                                     rec.gpuTexture, cand.candidateCameraToken.valid,
                                                     cand.candidateCameraToken);
#endif
            }
            if (step.IsErr()) {
                DiscardExtractedCandidateFrame();
                return step;
            }
        }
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

    // TD-020 Path B: Automatically drive modal backdrop blur active state from live UiWindowStack modal barrier.
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    const bool modalBarrierActive = uiEnabled && uiWindowStack.IsInitialized() && uiWindowStack.HasActiveModalBarrier();
    renderer.SetModalBackdropActive(modalBarrierActive);
#else
    renderer.SetModalBackdropActive(false);
#endif

    // TD-030: Execute pending dynamic camera-driven offscreen target render passes BEFORE main RenderFrame
    // so <nova-view> quads sample fresh camera-driven GPU textures with ZERO WaitIdle().
    OffscreenCoordinator* coord = FindCoordinatorByImpl(this);
    uint32_t offscreenTargetsRendered = 0u;
    uint32_t offscreenPassCount = 0u;
    uint32_t offscreenSubmitCount = 0u;
    const uint64_t tOffscreenStartNs = SampleMonotonicNs();
    if (coord != nullptr && coord->candidateCount > 0u && livePresentation.bundle) {
        auto& b = *livePresentation.bundle;
        const uint64_t worldKey = activeWorldKey != 0u ? activeWorldKey : 1u;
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
            if (cand.recordIndex >= b.offscreenTargets.Size()) {
                continue;
            }
            auto& rec = b.offscreenTargets[cand.recordIndex];
            OffscreenTargetCameraState* camSt = FindCameraStateBySlot(*coord, cand.targetSlot);
            if (!rec.active || !rec.handle.IsValid() || !rec.gpuTexture.IsValid() || camSt == nullptr) {
                continue;
            }

            const uint64_t attempt = b.nextPresentationFrameId++;
            Result<nova::presentation::targets::TargetCommandReceipt> beg =
                b.renderTexturePool.BeginCandidateWrite(worldKey, rec.handle, attempt, nullptr, &b.targetFences);
            if (beg.IsErr()) {
                Error err = beg.GetError();
                err.position = rec.handle.slot;
                camSt->status.targetSlot = rec.handle.slot;
                camSt->status.lastError = err;
                ++camSt->status.failureCount;
                const uint64_t tFailEndNs = SampleMonotonicNs();
                renderer.RecordOffscreenFrameStats(offscreenTargetsRendered, offscreenPassCount, offscreenSubmitCount,
                                                   tFailEndNs >= tOffscreenStartNs ? (tFailEndNs - tOffscreenStartNs)
                                                                                   : 0u);
                DiscardExtractedCandidateFrame();
                lastFrameResult.code = RuntimeFrameResultCode::Failed;
                lastFrameResult.firstError = err;
                return Result<void>::Failure(err);
            }
            cand.attempt = attempt;
            cand.poolWriteBegun = true;

            Result<rhi::SubmissionToken> sub = Result<rhi::SubmissionToken>::Success(rhi::SubmissionToken{});
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
            if (camSt->failNextUploadForTest) {
                camSt->failNextUploadForTest = false;
                sub = Result<rhi::SubmissionToken>::Failure(MakeRuntimeError(
                    ErrorCode::IOError, "injected offscreen target upload failure", rec.handle.slot));
            } else
#endif
            {
                uint32_t targetDraws = 0u;
                sub = renderer.RenderOffscreenTarget(rec.gpuTexture, rec.width, rec.height, cand.worldToTargetPixel,
                                                     cand.clampedViewport, cand.clearColor, camSt->candidateGraphics,
                                                     coord->offscreenBatcher, &targetDraws, cand.emptyViewport);
            }

            if (sub.IsErr()) {
                Error err = sub.GetError();
                err.position = rec.handle.slot;
                camSt->status.targetSlot = rec.handle.slot;
                camSt->status.lastError = err;
                ++camSt->status.failureCount;
                const uint64_t tFailEndNs = SampleMonotonicNs();
                renderer.RecordOffscreenFrameStats(offscreenTargetsRendered, offscreenPassCount, offscreenSubmitCount,
                                                   tFailEndNs >= tOffscreenStartNs ? (tFailEndNs - tOffscreenStartNs)
                                                                                   : 0u);
                DiscardExtractedCandidateFrame();
                lastFrameResult.code = RuntimeFrameResultCode::Failed;
                lastFrameResult.firstError = err;
                return Result<void>::Failure(err);
            }
            cand.submittedToken = sub.Value();
            ++offscreenTargetsRendered;
            ++offscreenPassCount;
            ++offscreenSubmitCount;
        }
    }
    const uint64_t tOffscreenEndNs = SampleMonotonicNs();
    renderer.RecordOffscreenFrameStats(offscreenTargetsRendered, offscreenPassCount, offscreenSubmitCount,
                                       tOffscreenEndNs >= tOffscreenStartNs ? (tOffscreenEndNs - tOffscreenStartNs)
                                                                            : 0u);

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
        if (coord != nullptr && coord->candidateCount > 0u && livePresentation.bundle) {
            auto& b = *livePresentation.bundle;
            const uint64_t worldKey = activeWorldKey != 0u ? activeWorldKey : 1u;
            const uint32_t poolEpoch = b.renderTexturePool.CurrentDeviceEpoch();
            const uint32_t curDevGen = renderer.DeviceGeneration();
            for (uint32_t ci = 0u; ci < coord->candidateCount; ++ci) {
                OffscreenCandidateWork& cand = coord->candidates[ci];
                if (cand.recordIndex >= b.offscreenTargets.Size()) {
                    continue;
                }
                auto& rec = b.offscreenTargets[cand.recordIndex];
                OffscreenTargetCameraState* camSt = FindCameraStateBySlot(*coord, cand.targetSlot);
                if (cand.poolWriteBegun && rec.active && rec.handle.IsValid()) {
                    nova::presentation::targets::SubmissionFenceToken poolTok{};
                    poolTok.deviceEpoch = poolEpoch;
                    poolTok.queueId = 0u;
                    poolTok.value = cand.attempt;
                    Result<nova::presentation::targets::TargetCommandReceipt> pub =
                        b.renderTexturePool.PublishCandidate(worldKey, rec.handle, cand.attempt, poolTok, true,
                                                             &b.targetFences);
                    if (pub.IsOk()) {
                        rec.contentVersion = pub.Value().contentVersion;
                    }
                    b.targetFences.MarkQueueCompleted(poolEpoch, 0u, cand.attempt);
                    cand.poolWriteBegun = false;
                }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
                if (rec.active && rec.handle.IsValid()) {
                    (void)b.uiBridge.UpdateTargetContent(rec.handle.slot, rec.contentVersion, b.uiBridge.DeviceEpoch(),
                                                         rec.gpuTexture, cand.candidateCameraToken.valid,
                                                         cand.candidateCameraToken);
                }
#endif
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
    OffscreenTargetCameraState* camSt = FindOrCreateCameraState(*coord, targetSlot);
    if (camSt == nullptr) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::OutOfCapacity, "offscreen camera slot table full", targetSlot));
    }
    const auto& rec = b.offscreenTargets[static_cast<size_t>(recIdx)];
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
    return coord != nullptr ? coord->lastRecoveryReport : OffscreenRecoveryReport{};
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

} // namespace nova::runtime2d
