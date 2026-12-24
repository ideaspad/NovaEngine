#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "memory/allocator.hpp"
#include "vfx_compute.hpp"

namespace {

using namespace nova;
using namespace nova::vfx;
using namespace nova::vfx::compute;

static_assert(sizeof(ComputeSimUniformsGpu) == 128u, "ComputeSimUniformsGpu must be 128 B");
static_assert(sizeof(ComputeDrawUniformsGpu) == 96u, "ComputeDrawUniformsGpu must be 96 B");

int gFailures = 0;
int gChecks = 0;

void CheckImpl(bool cond, const char* expr, int line) noexcept {
    ++gChecks;
    if (!cond) {
        printf("[FAIL] line %d: %s\n", line, expr);
        ++gFailures;
    }
}

#define CHECK(expr) CheckImpl((expr), #expr, __LINE__)

[[nodiscard]] bool NearF32(float a, float b, float eps = 1e-4f) noexcept {
    return fabsf(a - b) <= eps;
}

[[nodiscard]] ComputeDeviceCapabilities MakeCapableComputeDevice(uint64_t deviceGen = 1u) noexcept {
    ComputeDeviceCapabilities caps{};
    caps.backend = rhi::BackendType::D3D12;
    caps.profile = rhi::GraphicsProfile::WindowsD3D12;
    caps.tier = rhi::DeviceTier::Tier2;
    caps.deviceGeneration = deviceGen;
    caps.features = rhi::Feature::Compute | rhi::Feature::StorageBuffer;
    caps.queueSupportsComputeAndGraphics = true;
    caps.maxWorkgroupSizeX = 256u;
    caps.maxWorkgroupSizeY = 256u;
    caps.maxWorkgroupSizeZ = 64u;
    caps.maxWorkgroupInvocations = 256u;
    caps.maxSharedMemoryBytes = 16384u;
    caps.maxDispatchGroupsX = 65535u;
    caps.maxComputeStorageBuffersWrite = 8u;
    caps.maxVertexStorageBuffersRead = 8u;
    caps.maxStorageBufferBindingSize = UINT64_C(64) * 1024u * 1024u;
    caps.minStorageBufferOffsetAlignment = 256u;
    caps.maxDrawInstances = 65536u;
    caps.supportsAnalyticGpu = true;
    caps.supportsDirectInstancedComputeDraw = true;
    caps.supportsSingleDrawIndexedIndirect = true;
    caps.supportsAsyncCompletionSummary = true;
    caps.pipelinesVerified = true;
    caps.recoveryHistorySupported = true;
    caps.computeKernelVariantAvailable = true;
    return caps;
}

// ============================================================================
// Suite 1: 128B SimUniforms / 96B DrawUniforms Identity Defaults & P19/P24 Parity
// ============================================================================
void TestIdentityDefaultsAndBackwardCompatibility(AllocatorContext alloc) noexcept {
    FixedArray<ComputeEmitterRuntimeDesc, 4> emitters{};
    FillCanonicalFourNodeEffectDescs(emitters);

    ComputeEffectRuntimeDesc desc{};
    desc.assetGuid = UINT64_C(0xAB00000000000001);
    desc.worldKey = 101u;
    desc.instanceId = 202u;
    desc.playGeneration = 1u;
    desc.seed = 424242u;
    desc.stepHz = 120u;
    desc.emitters = Span<const ComputeEmitterRuntimeDesc>(emitters.Data(), 4u);

    ComputeParticleRuntime rt;
    CHECK(rt.Initialize(alloc, desc, MakeCapableComputeDevice()).IsOk());
    CHECK(!rt.HasStagedInstanceConfig());
    CHECK(rt.InstanceConfigRevision() == 0u);
    CHECK(rt.CommittedDynamicOverrides().IsDefault());
    CHECK(!rt.CommittedStretchBillboard().enabled);
    CHECK(rt.CommittedFlipbook().cols == 1u && rt.CommittedFlipbook().rows == 1u);

    // Verify per-group and per-emitter snapshots exist immediately on Initialize with identity defaults.
    CHECK(rt.EmitterUniformSnapshots().Size() == 4u);
    CHECK(rt.GroupUniformSnapshots().Size() == 3u); // {10}, {20, 30}, {40}

    for (uint32_t g = 0u; g < 3u; ++g) {
        const ComputeGroupUniformSnapshot* gSnap = rt.TryGetGroupUniformSnapshot(g);
        CHECK(gSnap != nullptr);
        if (gSnap == nullptr) {
            continue;
        }
        CHECK(gSnap->groupId == g);
        CHECK(gSnap->configRevision == 0u);
        CHECK(gSnap->substepIndex == 0u);
        for (uint32_t m = 0u; m < gSnap->memberCount; ++m) {
            const ComputeSimUniformsGpu& su = gSnap->simUniforms[m];
            const ComputeDrawUniformsGpu& du = gSnap->drawUniforms[m];
            CHECK(su.tintColorRGBA == 0xFFFFFFFFu);
            CHECK(NearF32(su.uniformScale, 1.0f));
            CHECK(NearF32(su.emissionRateScale, 1.0f));
            CHECK(NearF32(su.localSpaceOriginX, 0.0f) && NearF32(su.localSpaceOriginY, 0.0f));
            CHECK((su.simSpaceFlags & (ComputeSimSpace_Local | ComputeSimFlag_TintOverride |
                                       ComputeSimFlag_UniformScaleOverride |
                                       ComputeSimFlag_EmissionRateScaleOverride)) == 0u);

            CHECK(du.drawFeatureFlags == ComputeDrawFeature_None);
            CHECK(du.tintColorRGBA == 0xFFFFFFFFu);
            CHECK(NearF32(du.uniformScale, 1.0f));
            CHECK(NearF32(du.emissionRateScale, 1.0f));
            CHECK(du.simSpaceFlags == ComputeSimSpace_World);
            CHECK(NearF32(du.stretchLengthScale, 1.0f));
            CHECK(NearF32(du.stretchSpeedScale, 0.0f));
            CHECK(NearF32(du.stretchMaxStretch, 0.0f));
            CHECK(du.flipbookColsRows == 0x00010001u);
            CHECK(du.flipbookFramesStart == 1u);
            CHECK(NearF32(du.flipbookFps, 0.0f));
            CHECK(du.emitterId == gSnap->emitterIds[m]);
        }
    }

    // Step 0 + advance 2 steps and extract viewport with default (unconfigured) overrides -> 100% P19 parity.
    CHECK(rt.InitializeStepZero(Vec2(10.0f, 20.0f)).IsOk());
    CHECK(rt.AdvanceSubsteps(2u, Span<const ComputeAnchorSample>{}).IsOk());

    ComputeViewportRequest req{};
    req.viewportId = 1u;
    req.viewport.enabled = true;
    req.viewport.minX = -256.0f;
    req.viewport.minY = -256.0f;
    req.viewport.maxX = 256.0f;
    req.viewport.maxY = 256.0f;

    ComputeViewportOutput vpOut;
    CHECK(vpOut.Initialize(alloc).IsOk());
    CHECK(rt.ExtractForViewport(req, vpOut).IsOk());
    CHECK(vpOut.emitterDraws.Size() == 4u);
    for (size_t i = 0u; i < vpOut.emitterDraws.Size(); ++i) {
        const ComputeDrawUniformsGpu& du = vpOut.emitterDraws[i].drawUniforms;
        const ComputeSimUniformsGpu& su = vpOut.emitterDraws[i].simUniforms;
        CHECK(du.drawFeatureFlags == ComputeDrawFeature_None);
        CHECK(NearF32(du.viewportOriginX, -256.0f) && NearF32(du.viewportOriginY, -256.0f));
        CHECK(NearF32(du.viewportSizeX, 512.0f) && NearF32(du.viewportSizeY, 512.0f));
        CHECK(du.useVisibleIndices == 1u);
        CHECK(du.substepLow == 2u);
        CHECK(su.substepLow == 2u);
        CHECK(su.playGeneration == 1u);
    }

    // Smoke (20) spawned at step 2 (t = 0.0125s = 1.5 steps -> fires in step 2).
    const StatePageBuffer* smokePage = rt.TryGetCommittedPage(20u);
    CHECK(smokePage != nullptr && smokePage->ReadHeader().aliveCount == 1u);
}

// ============================================================================
// Suite 2: Dynamic Tint / Scale / Rate / SimSpace Overrides + Staging / Rollback / Zero-Step
// ============================================================================
void TestDynamicOverridesTransactionalRollbackAndZeroStep(AllocatorContext alloc) noexcept {
    FixedArray<ComputeEmitterRuntimeDesc, 1> emitters{};
    emitters[0u].emitterId = 10u;
    emitters[0u].maxParticles = 64u;
    emitters[0u].localSpace = false;
    emitters[0u].spawnRate = 64.0f; // Exact 1 particle per step at 64 Hz when emissionRateScale == 1.0
    emitters[0u].lifetimeSeconds = 1.0f;
    emitters[0u].initialPositionOffset = Vec2(5.0f, -3.0f);
    emitters[0u].initialVelocity = Vec2(10.0f, 0.0f);
    emitters[0u].initialSize = Vec2(8.0f, 4.0f);

    ComputeEffectRuntimeDesc desc{};
    desc.assetGuid = 500u;
    desc.worldKey = 1u;
    desc.instanceId = 2u;
    desc.playGeneration = 7u;
    desc.seed = UINT64_C(0x1122334455667788);
    desc.stepHz = 64u;
    desc.emitters = Span<const ComputeEmitterRuntimeDesc>(emitters.Data(), 1u);

    ComputeParticleRuntime rt;
    CHECK(rt.Initialize(alloc, desc, MakeCapableComputeDevice()).IsOk());
    CHECK(rt.InitializeStepZero(Vec2(100.0f, 50.0f)).IsOk());

    // 2a. Invalid dynamic overrides fail cleanly without mutating staged or committed state.
    const float nanVal = nanf("");
    {
        ComputeDynamicOverrides bad{};
        bad.uniformScale = 0.0f;
        CHECK(rt.SetInstanceDynamicOverrides(bad).Code() == ErrorCode::InvalidArgument);
        bad.uniformScale = -2.0f;
        CHECK(rt.SetInstanceDynamicOverrides(bad).Code() == ErrorCode::InvalidArgument);
        bad.uniformScale = nanVal;
        CHECK(rt.SetInstanceDynamicOverrides(bad).Code() == ErrorCode::InvalidArgument);

        bad = ComputeDynamicOverrides{};
        bad.emissionRateScale = -0.25f;
        CHECK(rt.SetInstanceDynamicOverrides(bad).Code() == ErrorCode::InvalidArgument);
        bad.emissionRateScale = nanVal;
        CHECK(rt.SetInstanceDynamicOverrides(bad).Code() == ErrorCode::InvalidArgument);

        bad = ComputeDynamicOverrides{};
        bad.simSpaceFlags = 0x8000u;
        CHECK(rt.SetInstanceDynamicOverrides(bad).Code() == ErrorCode::InvalidArgument);

        bad = ComputeDynamicOverrides{};
        bad.localSpaceOrigin = Vec2(nanVal, 0.0f);
        CHECK(rt.SetInstanceDynamicOverrides(bad).Code() == ErrorCode::InvalidArgument);
    }
    CHECK(!rt.HasStagedInstanceConfig());
    CHECK(rt.InstanceConfigRevision() == 0u);

    // 2b. Stage dynamic overrides -> verify invisible before commit & across zero-step -> rollback restores clean state.
    ComputeDynamicOverrides ov{};
    ov.tintColorRGBA = 0x804020FFu;
    ov.uniformScale = 2.5f;
    ov.emissionRateScale = 2.0f;
    ov.simSpaceFlags = ComputeSimSpace_Local;
    ov.localSpaceOrigin = Vec2(12.5f, -7.5f);

    const uint64_t digestBeforeStage = rt.ComputeCommittedStateDigest();
    CHECK(rt.SetInstanceDynamicOverrides(ov).IsOk());
    CHECK(rt.HasStagedInstanceConfig());
    CHECK(rt.InstanceConfigRevision() == 0u);
    CHECK(rt.CommittedDynamicOverrides().IsDefault());

    const ComputeEmitterUniformSnapshot* snapPreCommit = rt.TryGetEmitterUniformSnapshot(10u);
    CHECK(snapPreCommit != nullptr);
    if (snapPreCommit != nullptr) {
        CHECK(snapPreCommit->simUniforms.tintColorRGBA == 0xFFFFFFFFu);
        CHECK(NearF32(snapPreCommit->simUniforms.uniformScale, 1.0f));
        CHECK(snapPreCommit->drawUniforms.drawFeatureFlags == ComputeDrawFeature_None);
    }

    // Zero-step advance MUST preserve zero-step invariance: neither simulation nor committed config mutates!
    const Result<ComputeRoundResult> zeroRes = rt.AdvanceSubsteps(0u, Span<const ComputeAnchorSample>{});
    CHECK(zeroRes.IsOk() && zeroRes.Value().substepsExecuted == 0u);
    CHECK(rt.HasStagedInstanceConfig());
    CHECK(rt.InstanceConfigRevision() == 0u);
    CHECK(rt.CommittedDynamicOverrides().IsDefault());
    CHECK(rt.ComputeCommittedStateDigest() == digestBeforeStage);

    // Explicit rollback discards staged overrides without mutating committed state.
    rt.RollbackInstanceConfig();
    CHECK(!rt.HasStagedInstanceConfig());
    CHECK(rt.InstanceConfigRevision() == 0u);
    CHECK(rt.StagedInstanceConfig().dynamicOverrides.IsDefault());
    CHECK(rt.CommittedDynamicOverrides().IsDefault());

    // 2c. Pre-submit failure rollback: stage overrides, inject failBeforeSubmit -> committed state & config untouched!
    CHECK(rt.SetInstanceDynamicOverrides(ov).IsOk());
    ComputeRoundFaultInjection failPre{};
    failPre.failBeforeSubmit = true;
    const ComputeAnchorSample anc1{1u, Vec2(200.0f, 80.0f)};
    CHECK(rt.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc1, 1u), failPre).IsErr());
    CHECK(rt.CommittedStep() == 0u);
    CHECK(rt.HasStagedInstanceConfig()); // Still staged so caller can retry or rollback
    CHECK(rt.InstanceConfigRevision() == 0u);
    CHECK(rt.CommittedDynamicOverrides().IsDefault());
    CHECK(rt.ComputeCommittedStateDigest() == digestBeforeStage);
    CHECK(rt.TryGetCommittedPage(10u)->ReadHeader().aliveCount == 0u);

    // 2d. Explicit CommitInstanceConfig updates packed 128B/96B snapshots immediately without advancing simulation.
    CHECK(rt.CommitInstanceConfig().IsOk());
    CHECK(!rt.HasStagedInstanceConfig());
    CHECK(rt.InstanceConfigRevision() == 1u);
    CHECK(rt.CommittedStep() == 0u);
    CHECK(rt.ComputeCommittedStateDigest() == digestBeforeStage);

    // Idempotent second CommitInstanceConfig does not bump revision.
    CHECK(rt.CommitInstanceConfig().IsOk());
    CHECK(rt.InstanceConfigRevision() == 1u);

    const ComputeGroupUniformSnapshot* g0 = rt.TryGetGroupUniformSnapshot(0u);
    CHECK(g0 != nullptr && g0->memberCount == 1u && g0->configRevision == 1u);
    if (g0 != nullptr) {
        const ComputeSimUniformsGpu& su = g0->simUniforms[0u];
        const ComputeDrawUniformsGpu& du = g0->drawUniforms[0u];
        CHECK(su.tintColorRGBA == 0x804020FFu);
        CHECK(NearF32(su.uniformScale, 2.5f));
        CHECK(NearF32(su.emissionRateScale, 2.0f));
        CHECK((su.simSpaceFlags & ComputeSimSpace_Local) != 0u);
        CHECK((su.simSpaceFlags & ComputeSimFlag_TintOverride) != 0u);
        CHECK((su.simSpaceFlags & ComputeSimFlag_UniformScaleOverride) != 0u);
        CHECK((su.simSpaceFlags & ComputeSimFlag_EmissionRateScaleOverride) != 0u);
        CHECK(NearF32(su.localSpaceOriginX, 12.5f) && NearF32(su.localSpaceOriginY, -7.5f));

        CHECK(du.tintColorRGBA == 0x804020FFu);
        CHECK(NearF32(du.uniformScale, 2.5f));
        CHECK(NearF32(du.emissionRateScale, 2.0f));
        CHECK((du.drawFeatureFlags & ComputeDrawFeature_TintOverride) != 0u);
        CHECK((du.drawFeatureFlags & ComputeDrawFeature_UniformScale) != 0u);
        CHECK((du.drawFeatureFlags & ComputeDrawFeature_LocalSpace) != 0u);
        CHECK(NearF32(du.localSpaceOriginX, 12.5f) && NearF32(du.localSpaceOriginY, -7.5f));
        CHECK(du.instanceSeedLow == 0x55667788u && du.instanceSeedHigh == 0x11223344u);
    }

    // 2e. Step 1 with emissionRateScale = 2.0f and LocalSpace -> 2 particles spawned at local offset (5, -3)!
    CHECK(rt.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc1, 1u)).IsOk());
    const StatePageBuffer* page1 = rt.TryGetCommittedPage(10u);
    CHECK(page1 != nullptr && page1->ReadHeader().aliveCount == 2u);
    if (page1 != nullptr && page1->ReadHeader().aliveCount == 2u) {
        // LocalSpace override keeps particle positions in local coordinates (initialPositionOffset), NOT anchor (200, 80).
        const ComputeParticleRecord p0 = page1->ReadParticle(0u);
        CHECK(NearF32(p0.position.x, 5.0f) && NearF32(p0.position.y, -3.0f));
    }

    // Viewport extraction uses localSpaceOrigin (12.5, -7.5) + local pos (5, -3) = (17.5, -10.5).
    ComputeViewportRequest vpReq{};
    vpReq.viewportId = 3u;
    vpReq.viewport.enabled = true;
    vpReq.viewport.minX = 0.0f;
    vpReq.viewport.minY = -32.0f;
    vpReq.viewport.maxX = 64.0f;
    vpReq.viewport.maxY = 32.0f;

    ComputeGroupUniformSnapshot vpGroupSnap{};
    CHECK(rt.PackGroupDrawUniformsForViewport(0u, vpReq, vpGroupSnap).IsOk());
    CHECK(vpGroupSnap.memberCount == 1u);
    CHECK(NearF32(vpGroupSnap.drawUniforms[0u].viewportOriginX, 0.0f));
    CHECK(NearF32(vpGroupSnap.drawUniforms[0u].viewportSizeX, 64.0f));
    CHECK(vpGroupSnap.drawUniforms[0u].tintColorRGBA == 0x804020FFu);

    ComputeViewportOutput vpOut;
    CHECK(vpOut.Initialize(alloc).IsOk());
    CHECK(rt.ExtractForViewport(vpReq, vpOut).IsOk());
    CHECK(vpOut.emitterDraws.Size() == 1u && vpOut.emitterDraws[0u].visibleList.visibleCount == 2u);

    // 2f. Stage emissionRateScale = 0.0f and commit atomically via AdvanceSubsteps(2) -> zero new spawns!
    ComputeDynamicOverrides zeroRateOv = ov;
    zeroRateOv.emissionRateScale = 0.0f;
    CHECK(rt.SetInstanceDynamicOverrides(zeroRateOv).IsOk());
    CHECK(rt.HasStagedInstanceConfig());
    CHECK(rt.AdvanceSubsteps(2u, Span<const ComputeAnchorSample>{}).IsOk());
    CHECK(!rt.HasStagedInstanceConfig());
    CHECK(rt.InstanceConfigRevision() == 2u);
    CHECK(rt.TryGetCommittedPage(10u)->ReadHeader().aliveCount == 2u); // No new particles added over 2 steps!

    // 2g. DeviceLost rejects staging, committing, and viewport uniform packing cleanly.
    rt.MarkDeviceLost();
    CHECK(rt.SetInstanceDynamicOverrides(ov).Code() == ErrorCode::DeviceLost);
    CHECK(rt.CommitInstanceConfig().Code() == ErrorCode::DeviceLost);
    CHECK(rt.PackGroupDrawUniformsForViewport(0u, vpReq, vpGroupSnap).Code() == ErrorCode::DeviceLost);
}

// ============================================================================
// Suite 3: Stretch-Billboard & Flipbook Atlas Validation, Edge Clamping & 96B DrawUniforms
// ============================================================================
void TestStretchAndFlipbookValidationAndPacking(AllocatorContext alloc) noexcept {
    FixedArray<ComputeEmitterRuntimeDesc, 1> emitters{};
    emitters[0u].emitterId = 55u;
    emitters[0u].maxParticles = 16u;
    emitters[0u].burstCount = 1u;
    emitters[0u].bursts[0u] = ComputeBurstSpec{0.0f, 2u, 1u, 0.0f};
    emitters[0u].lifetimeSeconds = 1.0f;
    emitters[0u].initialVelocity = Vec2(30.0f, 40.0f);
    emitters[0u].initialSize = Vec2(4.0f, 2.0f);

    ComputeEffectRuntimeDesc desc{};
    desc.assetGuid = 600u;
    desc.worldKey = 3u;
    desc.instanceId = 4u;
    desc.playGeneration = 1u;
    desc.seed = 99u;
    desc.stepHz = 60u;
    desc.emitters = Span<const ComputeEmitterRuntimeDesc>(emitters.Data(), 1u);

    ComputeParticleRuntime rt;
    CHECK(rt.Initialize(alloc, desc, MakeCapableComputeDevice()).IsOk());

    // 3a. Invalid stretch & flipbook rejections leave runtime state clean.
    const float nanVal = nanf("");
    {
        ComputeStretchBillboardConfig badSt{};
        badSt.enabled = true;
        badSt.lengthScale = -0.1f;
        CHECK(rt.SetInstanceStretchBillboard(badSt).Code() == ErrorCode::InvalidArgument);
        badSt = ComputeStretchBillboardConfig{true, 1.0f, -1.0f, 0.0f};
        CHECK(rt.SetInstanceStretchBillboard(badSt).Code() == ErrorCode::InvalidArgument);
        badSt = ComputeStretchBillboardConfig{true, 1.0f, 0.0f, nanVal};
        CHECK(rt.SetInstanceStretchBillboard(badSt).Code() == ErrorCode::InvalidArgument);

        ComputeFlipbookConfig badFb{};
        badFb.cols = 0u;
        CHECK(rt.SetInstanceFlipbook(badFb).Code() == ErrorCode::InvalidArgument);
        badFb = ComputeFlipbookConfig{2u, 2u, 0u, 0u, 0.0f, true, false};
        CHECK(rt.SetInstanceFlipbook(badFb).Code() == ErrorCode::InvalidArgument);
        badFb = ComputeFlipbookConfig{2u, 2u, 5u, 0u, 0.0f, true, false};
        CHECK(rt.SetInstanceFlipbook(badFb).Code() == ErrorCode::InvalidArgument);
        badFb = ComputeFlipbookConfig{2u, 2u, 4u, 4u, 0.0f, true, false};
        CHECK(rt.SetInstanceFlipbook(badFb).Code() == ErrorCode::InvalidArgument);
        badFb = ComputeFlipbookConfig{2u, 2u, 4u, 0u, -5.0f, true, false};
        CHECK(rt.SetInstanceFlipbook(badFb).Code() == ErrorCode::InvalidArgument);
        badFb = ComputeFlipbookConfig{2u, 2u, 4u, 0u, nanVal, true, false};
        CHECK(rt.SetInstanceFlipbook(badFb).Code() == ErrorCode::InvalidArgument);
    }
    CHECK(!rt.HasStagedInstanceConfig());

    // 3b. Stage both stretch & flipbook, rollback -> unchanged; stage & commit -> packed 96B DrawUniforms match.
    ComputeStretchBillboardConfig stretch{};
    stretch.enabled = true;
    stretch.lengthScale = 1.5f;
    stretch.speedScale = 0.1f;
    stretch.maxStretch = 4.0f;

    ComputeFlipbookConfig fb{};
    fb.cols = 4u;
    fb.rows = 2u;
    fb.frameCount = 6u;
    fb.startFrame = 1u;
    fb.fps = 12.0f;
    fb.loop = false;
    fb.randomStartFrame = true;

    CHECK(rt.SetInstanceStretchBillboard(stretch).IsOk());
    CHECK(rt.SetInstanceFlipbook(fb).IsOk());
    CHECK(rt.HasStagedInstanceConfig());
    rt.RollbackInstanceConfig();
    CHECK(!rt.HasStagedInstanceConfig());
    CHECK(rt.TryGetEmitterUniformSnapshot(55u)->drawUniforms.drawFeatureFlags == ComputeDrawFeature_None);

    CHECK(rt.SetInstanceStretchBillboard(stretch).IsOk());
    CHECK(rt.SetInstanceFlipbook(fb).IsOk());
    CHECK(rt.CommitInstanceConfig().IsOk());
    CHECK(rt.InstanceConfigRevision() == 1u);

    const ComputeEmitterUniformSnapshot* snap = rt.TryGetEmitterUniformSnapshot(55u);
    CHECK(snap != nullptr);
    if (snap != nullptr) {
        const ComputeDrawUniformsGpu& du = snap->drawUniforms;
        CHECK((du.drawFeatureFlags & ComputeDrawFeature_VelocityStretch) != 0u);
        CHECK((du.drawFeatureFlags & ComputeDrawFeature_Flipbook) != 0u);
        CHECK((du.drawFeatureFlags & ComputeDrawFeature_FlipbookLoop) == 0u);
        CHECK((du.drawFeatureFlags & ComputeDrawFeature_FlipbookUseFps) != 0u);
        CHECK((du.drawFeatureFlags & ComputeDrawFeature_FlipbookRandomStart) != 0u);
        CHECK(NearF32(du.stretchLengthScale, 1.5f));
        CHECK(NearF32(du.stretchSpeedScale, 0.1f));
        CHECK(NearF32(du.stretchMaxStretch, 4.0f));
        CHECK(NearF32(du.flipbookFps, 12.0f));
        CHECK((du.flipbookColsRows & 0xFFFFu) == 4u && ((du.flipbookColsRows >> 16u) & 0xFFFFu) == 2u);
        CHECK((du.flipbookFramesStart & 0xFFFFu) == 6u && ((du.flipbookFramesStart >> 16u) & 0xFFFFu) == 1u);
    }

    // 3c. Verify edge clamping math against committed configs (stretch cap, zero-speed fallback, flipbook clamp & UV).
    const ComputeStretchEvalResult clampedStretch = EvaluateComputeStretchBillboard(
        Vec2(4.0f, 2.0f), Vec2(30.0f, 40.0f), 0.5f, 2.0f, rt.CommittedStretchBillboard());
    CHECK(clampedStretch.velocityAligned);
    CHECK(NearF32(clampedStretch.stretchFactor, 4.0f)); // 1.5 + 50*0.1 = 6.5 -> clamped to 4.0
    CHECK(NearF32(clampedStretch.effectiveSize.x, 32.0f) && NearF32(clampedStretch.effectiveSize.y, 4.0f));

    const ComputeStretchEvalResult zeroVelStretch = EvaluateComputeStretchBillboard(
        Vec2(4.0f, 2.0f), Vec2(1e-8f, 0.0f), 1.0f, 1.0f, rt.CommittedStretchBillboard());
    CHECK(!zeroVelStretch.velocityAligned);
    CHECK(isfinite(zeroVelStretch.axisCos) != 0 && isfinite(zeroVelStretch.axisSin) != 0);
    CHECK(NearF32(zeroVelStretch.axisCos, cosf(1.0f)) && NearF32(zeroVelStretch.axisSin, sinf(1.0f)));

    // Non-loop flipbook clamps to last frame (localFrame=5, cell=6, col=2, row=1) even at huge age.
    const ComputeFlipbookEvalResult fbClamped =
        EvaluateComputeFlipbook(rt.CommittedFlipbook(), 100.0f, 2.5f, 99u, 55u, 0u);
    CHECK(fbClamped.active && fbClamped.frameIndex == 5u && fbClamped.cellIndex == 6u);
    CHECK(fbClamped.col == 2u && fbClamped.row == 1u);
    const Vec2 uvLo = ApplyComputeFlipbookUv(fbClamped, Vec2(-2.0f, -2.0f));
    const Vec2 uvHi = ApplyComputeFlipbookUv(fbClamped, Vec2(5.0f, 5.0f));
    CHECK(NearF32(uvLo.x, 0.50f) && NearF32(uvLo.y, 0.5f));
    CHECK(NearF32(uvHi.x, 0.75f) && NearF32(uvHi.y, 1.0f));

    // 3d. Reset stretch & flipbook back to defaults -> feature flags clear cleanly on commit.
    CHECK(rt.SetInstanceStretchBillboard(ComputeStretchBillboardConfig{}).IsOk());
    CHECK(rt.SetInstanceFlipbook(ComputeFlipbookConfig{}).IsOk());
    CHECK(rt.CommitInstanceConfig().IsOk());
    CHECK(rt.InstanceConfigRevision() == 2u);
    CHECK(rt.TryGetEmitterUniformSnapshot(55u)->drawUniforms.drawFeatureFlags == ComputeDrawFeature_None);
}

// ============================================================================
// Suite 4: 2-Level Death-Cascade Dispatch Planning & Fan-Out Clamping in ComputeParticleRuntime
// ============================================================================
void TestTwoLevelCascadeDispatchBoundsInRuntime(AllocatorContext alloc) noexcept {
    // 3-emitter 2-level cascade chain (100 -> 200 -> 300) at 64 Hz (exact IEEE-754 dt = 1/64 = 0.015625s):
    //   Root 100 (depth 0): bursts 10 at t=0.0s and 5 at t=0.0625s (step 4), lifetime 0.0625s (4 steps).
    //     -> First 10 expire at step 4 (requesting 10*4 = 40 children into 200).
    //     -> Second 5 expire at step 8 (requesting 5*4 = 20 children into 200).
    //   Child 200 (depth 1, parent 100): deathSpawnCount=4, maxParticles=32, lifetime 0.0625s (4 steps).
    //     -> Children spawned at step 4 expire at step 8 (SAME step as root's second burst!).
    //   Grandchild 300 (depth 2, parent 200): deathSpawnCount=5, maxParticles=64, lifetime 0.0625s.
    FixedArray<ComputeEmitterRuntimeDesc, 3> emitters{};
    {
        ComputeEmitterRuntimeDesc r{};
        r.emitterId = 100u;
        r.maxParticles = 32u;
        r.burstCount = 2u;
        r.bursts[0u] = ComputeBurstSpec{0.0f, 10u, 1u, 0.0f};
        r.bursts[1u] = ComputeBurstSpec{0.0625f, 5u, 1u, 0.0f};
        r.lifetimeSeconds = 0.0625f;
        r.initialVelocity = Vec2(10.0f, 0.0f);
        emitters[0u] = r;

        ComputeEmitterRuntimeDesc c1{};
        c1.emitterId = 200u;
        c1.maxParticles = 32u;
        c1.deathParentEmitterId = 100u;
        c1.deathSpawnCount = 4u;
        c1.deathInheritVelocity = 0.5f;
        c1.lifetimeSeconds = 0.0625f;
        c1.initialVelocity = Vec2(0.0f, 4.0f);
        emitters[1u] = c1;

        ComputeEmitterRuntimeDesc c2{};
        c2.emitterId = 300u;
        c2.maxParticles = 64u;
        c2.deathParentEmitterId = 200u;
        c2.deathSpawnCount = 5u;
        c2.deathInheritVelocity = 1.0f;
        c2.lifetimeSeconds = 0.0625f;
        c2.initialVelocity = Vec2(1.0f, 1.0f);
        emitters[2u] = c2;
    }

    ComputeEffectRuntimeDesc desc{};
    desc.assetGuid = 700u;
    desc.worldKey = 5u;
    desc.instanceId = 6u;
    desc.playGeneration = 1u;
    desc.seed = 777u;
    desc.stepHz = 64u;
    desc.emitters = Span<const ComputeEmitterRuntimeDesc>(emitters.Data(), 3u);

    ComputeParticleRuntime rt;
    CHECK(rt.Initialize(alloc, desc, MakeCapableComputeDevice()).IsOk());

    // 4a. Validate cascade dispatch limit error rejections.
    {
        ComputeCascadeDispatchLimits bad{};
        bad.maxDepth = 0u;
        CHECK(rt.SetCascadeDispatchLimits(bad).Code() == ErrorCode::QuotaExceeded);
        bad.maxDepth = 3u;
        CHECK(rt.SetCascadeDispatchLimits(bad).Code() == ErrorCode::QuotaExceeded);
        bad = ComputeCascadeDispatchLimits{};
        bad.maxQueueEventsPerLevel = 0u;
        CHECK(rt.SetCascadeDispatchLimits(bad).Code() == ErrorCode::InvalidArgument);
        bad.maxQueueEventsPerLevel = 65u;
        CHECK(rt.SetCascadeDispatchLimits(bad).Code() == ErrorCode::InvalidArgument);
        bad = ComputeCascadeDispatchLimits{};
        bad.workgroupSizeX = 48u;
        CHECK(rt.SetCascadeDispatchLimits(bad).Code() == ErrorCode::InvalidArgument);
    }

    // 4b. Configure tight fan-out budget: maxFanOutPerLevel = 15, maxTotalFanOutPerStep = 18.
    ComputeCascadeDispatchLimits tightLimits{};
    tightLimits.maxDepth = 2u;
    tightLimits.maxQueueEventsPerLevel = 64u;
    tightLimits.maxFanOutPerLevel = 15u;
    tightLimits.maxTotalFanOutPerStep = 18u;
    tightLimits.workgroupSizeX = 64u;
    CHECK(rt.SetCascadeDispatchLimits(tightLimits).IsOk());

    CHECK(rt.InitializeStepZero().IsOk());
    CHECK(rt.TryGetCommittedPage(100u)->ReadHeader().aliveCount == 10u);

    // Step to substep 4: 10 root particles die -> 10 * 4 = 40 children requested, clamped to maxFanOutPerLevel = 15!
    CHECK(rt.AdvanceSubsteps(4u, Span<const ComputeAnchorSample>{}).IsOk());
    CHECK(rt.LastRoundCascadeSubstep() == 4u);

    const ComputeCascadeDispatchPlan& plan4 = rt.LastRoundCascadeDispatchPlan();
    CHECK(plan4.levelCount == 1u);
    CHECK(plan4.anyLevelClamped);
    CHECK(plan4.levels[0u].cascadeDepth == 1u);
    CHECK(plan4.levels[0u].parentEmitterId == 100u && plan4.levels[0u].childEmitterId == 200u);
    CHECK(plan4.levels[0u].boundedDeathEventCount == 10u);
    CHECK(plan4.levels[0u].rawRequestedChildren == 40u);
    CHECK(plan4.levels[0u].fanOutClampedChildren == 15u);
    CHECK(plan4.levels[0u].acceptedChildren == 15u);
    CHECK(plan4.levels[0u].droppedFanOutChildren == 25u);
    CHECK(plan4.levels[0u].dispatchGroupsX == 1u);

    // Actual child StatePageBuffer MUST match clamped count (15) with zero overflow!
    CHECK(rt.TryGetCommittedPage(100u)->ReadHeader().aliveCount == 5u); // Second burst spawned at step 4
    CHECK(rt.TryGetCommittedPage(200u)->ReadHeader().aliveCount == 15u);
    CHECK(rt.TryGetCommittedPage(300u)->ReadHeader().aliveCount == 0u);

    // Verify packed 128B SimUniforms for emitter 200 carries exact level-1 cascade dispatch params.
    const ComputeEmitterUniformSnapshot* snap200Step4 = rt.TryGetEmitterUniformSnapshot(200u);
    CHECK(snap200Step4 != nullptr && snap200Step4->hasCascadeLevelParams);
    if (snap200Step4 != nullptr) {
        const ComputeSimUniformsGpu& su = snap200Step4->simUniforms;
        CHECK((su.simSpaceFlags & ComputeSimFlag_CascadeEnabled) != 0u);
        CHECK(su.cascadeDepth == 1u && su.cascadeMaxDepth == 2u);
        CHECK(su.cascadeSpawnCount == 4u && su.cascadeMaxFanOut == 15u);
        CHECK(su.cascadeChildEmitterId == 200u && su.spawnRequestCount == 10u);
        CHECK(NearF32(su.cascadeInheritVel, 0.5f));
    }

    // Verify CascadeEmit dispatch record uses BuildCascadeLevelDispatchRecord bounds.
    bool sawCascadeDispatch200 = false;
    const Span<const ComputeDispatchRecord> disp4 = rt.LastRoundDispatches();
    for (size_t i = 0u; i < disp4.Size(); ++i) {
        if (disp4[i].passKind == ComputeKernelPassKind::CascadeEmit && disp4[i].emitterId == 200u) {
            sawCascadeDispatch200 = true;
            CHECK(disp4[i].dispatchGroupsX == 1u);
            CHECK(disp4[i].activeItems == 15u);
            CHECK(disp4[i].substepIndex == 4u);
        }
    }
    CHECK(sawCascadeDispatch200);

    // 4c. Step to substep 8: BOTH Level-1 (5 root deaths -> 20 req) AND Level-2 (15 child deaths -> 75 req)
    //     fire on the SAME substep, sharing maxTotalFanOutPerStep = 18!
    //     Level 1 gets cap 15 -> 15 accepted, 5 fan-out dropped.
    //     Level 2 gets remaining cap (18 - 15) = 3 -> 3 accepted, 72 fan-out dropped!
    CHECK(rt.AdvanceSubsteps(4u, Span<const ComputeAnchorSample>{}).IsOk());
    CHECK(rt.LastRoundCascadeSubstep() == 8u);

    const ComputeCascadeDispatchPlan& plan8 = rt.LastRoundCascadeDispatchPlan();
    CHECK(plan8.levelCount == 2u);
    CHECK(plan8.anyLevelClamped);
    CHECK(plan8.totalAcceptedChildren == 18u);
    CHECK(plan8.totalDroppedFanOutChildren == 77u);
    CHECK(plan8.totalDroppedPoolFullChildren == 0u);
    CHECK(plan8.totalDispatchGroups == 2u);

    CHECK(plan8.levels[0u].cascadeDepth == 1u && plan8.levels[0u].childEmitterId == 200u);
    CHECK(plan8.levels[0u].effectiveFanOutCap == 15u && plan8.levels[0u].acceptedChildren == 15u);
    CHECK(plan8.levels[0u].droppedFanOutChildren == 5u);

    CHECK(plan8.levels[1u].cascadeDepth == 2u && plan8.levels[1u].childEmitterId == 300u);
    CHECK(plan8.levels[1u].effectiveFanOutCap == 3u && plan8.levels[1u].acceptedChildren == 3u);
    CHECK(plan8.levels[1u].droppedFanOutChildren == 72u);

    CHECK(rt.TryGetCommittedPage(100u)->ReadHeader().aliveCount == 0u);
    CHECK(rt.TryGetCommittedPage(200u)->ReadHeader().aliveCount == 15u);
    CHECK(rt.TryGetCommittedPage(300u)->ReadHeader().aliveCount == 3u);

    // Verify Level-2 packed 128B SimUniforms carries shared-budget effectiveFanOutCap = 3!
    const ComputeEmitterUniformSnapshot* snap300Step8 = rt.TryGetEmitterUniformSnapshot(300u);
    CHECK(snap300Step8 != nullptr && snap300Step8->hasCascadeLevelParams);
    if (snap300Step8 != nullptr) {
        const ComputeSimUniformsGpu& su = snap300Step8->simUniforms;
        CHECK((su.simSpaceFlags & ComputeSimFlag_CascadeEnabled) != 0u);
        CHECK(su.cascadeDepth == 2u && su.cascadeMaxDepth == 2u);
        CHECK(su.cascadeSpawnCount == 5u && su.cascadeMaxFanOut == 3u);
        CHECK(su.cascadeChildEmitterId == 300u && su.spawnRequestCount == 15u);
        CHECK(NearF32(su.cascadeInheritVel, 1.0f));
    }

    // 4d. Pool-capacity clamping: small child buffer (maxParticles = 4) never overflows even with huge fan-out limit.
    {
        FixedArray<ComputeEmitterRuntimeDesc, 2> smallEmitters{};
        smallEmitters[0u].emitterId = 1u;
        smallEmitters[0u].maxParticles = 8u;
        smallEmitters[0u].burstCount = 1u;
        smallEmitters[0u].bursts[0u] = ComputeBurstSpec{0.0f, 6u, 1u, 0.0f};
        smallEmitters[0u].lifetimeSeconds = 0.03125f; // Exact 2 steps @ 64 Hz

        smallEmitters[1u].emitterId = 2u;
        smallEmitters[1u].maxParticles = 4u; // Tight buffer capacity!
        smallEmitters[1u].deathParentEmitterId = 1u;
        smallEmitters[1u].deathSpawnCount = 3u; // 6 * 3 = 18 requested -> cap 4 -> 4 accepted, 14 pool-dropped!
        smallEmitters[1u].lifetimeSeconds = 0.125f;

        ComputeEffectRuntimeDesc sDesc = desc;
        sDesc.assetGuid = 701u;
        sDesc.emitters = Span<const ComputeEmitterRuntimeDesc>(smallEmitters.Data(), 2u);

        ComputeParticleRuntime rtPool;
        CHECK(rtPool.Initialize(alloc, sDesc, MakeCapableComputeDevice()).IsOk());
        CHECK(rtPool.InitializeStepZero().IsOk());
        CHECK(rtPool.AdvanceSubsteps(2u, Span<const ComputeAnchorSample>{}).IsOk());

        const ComputeCascadeDispatchPlan& pPool = rtPool.LastRoundCascadeDispatchPlan();
        CHECK(pPool.levelCount == 1u && pPool.anyLevelClamped);
        CHECK(pPool.levels[0u].rawRequestedChildren == 18u);
        CHECK(pPool.levels[0u].acceptedChildren == 4u);
        CHECK(pPool.levels[0u].droppedPoolFullChildren == 14u);
        CHECK(rtPool.TryGetCommittedPage(2u)->ReadHeader().aliveCount == 4u);
    }
}

} // namespace

int main() {
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();

    {
        TestIdentityDefaultsAndBackwardCompatibility(alloc);
        TestDynamicOverridesTransactionalRollbackAndZeroStep(alloc);
        TestStretchAndFlipbookValidationAndPacking(alloc);
        TestTwoLevelCascadeDispatchBoundsInRuntime(alloc);
    }
    CHECK(heap.ActiveBytes() == 0u);

    if (gFailures != 0) {
        printf("VFX COMPUTE OVERRIDES TESTS FAILED: %d failure(s) out of %d checks\n", gFailures, gChecks);
        return 1;
    }
    printf("VFX COMPUTE OVERRIDES TESTS PASSED (4/4 suites, %d checks, 0 failures, 0 leaks)\n", gChecks);
    return 0;
}
