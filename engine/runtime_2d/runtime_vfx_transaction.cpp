#include "runtime_app_internal.hpp"
#include "presentation/vfx/live_vfx_multi_node.hpp"

namespace nova::runtime2d {

using namespace internal;

// Spawn identities and output bindings are prepared together. Only publication can retire a live effect.
namespace internal {

vfx::EmitterDesc MakeDefaultTrailEmitter(rhi::TextureHandle trailTex, rhi::TextureHandle particleTex) noexcept {
    vfx::EmitterDesc d{};
    d.emitterId = 901u;
    d.simulation.maxParticles = 32u;
    d.simulation.localSpace = false;
    d.simulation.simMode = vfx::SimMode::CpuOnly;
    d.simulation.dimensionMode = 2u;
    d.simulation.seed = UINT64_C(0x55AA2468ACE01357);
    d.simulation.streamId = 17u;
    d.attributeMask = vfx::Attr_Position | vfx::Attr_Velocity | vfx::Attr_Color | vfx::Attr_Age | vfx::Attr_Lifetime |
                      vfx::Attr_Size | vfx::Attr_Rotation | vfx::Attr_SubUV;
    d.spawnRate = 96.0f;
    d.bursts[0] = vfx::BurstEntry{0.0f, 4u, 1u, 0.1f};
    d.burstCount = 1u;
    d.lifetimeMin = 0.25f;
    d.lifetimeMax = 0.45f;
    d.initShape.kind = vfx::InitShapeKind::Circle;
    d.initShape.radius = 6.0f;
    d.velocityMin = vfx::Vec3(-24.0f, -24.0f, 0.0f);
    d.velocityMax = vfx::Vec3(24.0f, 24.0f, 0.0f);
    d.radialSpeedMin = 4.0f;
    d.radialSpeedMax = 16.0f;
    d.initialSizeMin = Vec2(8.0f, 8.0f);
    d.initialSizeMax = Vec2(14.0f, 14.0f);
    d.initialColorRGBA = render::PackRGBA8(255u, 212u, 72u, 255u);
    d.defaultZDepth = 0.35f;
    d.gravity = vfx::Vec3(0.0f, 12.0f, 0.0f);
    d.drag = 0.12f;
    d.sizeOverLife.keys[0] = vfx::SizeKey{0.0f, Vec2(10.0f, 10.0f)};
    d.sizeOverLife.keys[1] = vfx::SizeKey{1.0f, Vec2(6.0f, 6.0f)};
    d.sizeOverLife.keyCount = 2u;
    d.colorOverLife.keys[0] = vfx::ColorKey{0.0f, render::PackRGBA8(255u, 236u, 96u, 255u)};
    d.colorOverLife.keys[1] = vfx::ColorKey{1.0f, render::PackRGBA8(64u, 180u, 255u, 200u)};
    d.colorOverLife.keyCount = 2u;
    d.subUv.columns = 2u;
    d.subUv.rows = 2u;
    d.subUv.frameCount = 4u;
    d.subUv.loop = true;

    d.ribbon.enabled = true;
    d.ribbon.maxPoints = 16u;
    d.ribbon.pointLifetime = 0.50f;
    d.ribbon.minVertexDistance = 2.0f;
    d.ribbon.widthStart = 14.0f;
    d.ribbon.widthEnd = 5.0f;
    d.ribbon.colorStartRGBA = render::PackRGBA8(72u, 228u, 255u, 255u);
    d.ribbon.colorEndRGBA = render::PackRGBA8(40u, 112u, 255u, 200u);
    d.ribbon.zDepth = 0.42f;

    d.outputs[0] = vfx::OutputConfig{};
    d.outputs[0].type = vfx::OutputType::CanvasTrail;
    d.outputs[0].canvasTarget = vfx::CanvasTarget::WorldCanvas;
    d.outputs[0].texture = trailTex;
    d.outputs[0].sortingLayer = 1;
    d.outputs[0].zIndex = 0;
    d.outputs[0].zDepth = 0.42f;

    d.outputs[1] = vfx::OutputConfig{};
    d.outputs[1].type = vfx::OutputType::CanvasQuad;
    d.outputs[1].canvasTarget = vfx::CanvasTarget::WorldCanvas;
    d.outputs[1].texture = particleTex;
    d.outputs[1].sortingLayer = 1;
    d.outputs[1].zIndex = 1;
    d.outputs[1].zDepth = 0.35f;

    d.outputCount = 2u;
    return d;
}

} // namespace internal

Vec2 Runtime2DAppImpl::ResolveVfxAnchorForMeta(const WorldMetaState& m) const noexcept {
    if (vfxPositionOverrideActive) {
        return vfxPositionOverride;
    }
    return Vec2(m.cameraX, m.cameraY);
}

Result<void> Runtime2DAppImpl::SpawnCandidateVfx(uint64_t targetWorldKey, float px, float py,
                                                 uint32_t& outGeneration,
                                                 const vfx::CompiledEmitter* overrideEmitter) noexcept {
    outGeneration = 0u;
    const uint64_t worldKey = targetWorldKey != 0u ? targetWorldKey : 1u;
    if (overrideEmitter != nullptr) {
        Result<uint32_t> spawned =
            vfxSystem.PrepareSpawnEmitter(*overrideEmitter, worldKey, vfx::Vec3(px, py, 0.0f));
        if (spawned.IsErr()) {
            LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Vfx"), StringView("rt.vfx_spawn_rejected"),
                     spawned.GetError().message, spawned.Code());
            return spawned.GetError();
        }
        outGeneration = spawned.Value();
        return Result<void>::Success();
    }
    if (hasLoadedVfxEffect && loadedVfxEffect.IsValid()) {
        Result<uint32_t> spawned =
            vfxSystem.PrepareSpawnEffect(loadedVfxEffect.Compiled(), worldKey, vfx::Vec3(px, py, 0.0f));
        if (spawned.IsErr()) {
            LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Vfx"), StringView("rt.vfx_spawn_rejected"),
                     spawned.GetError().message, spawned.Code());
            return spawned.GetError();
        }
        outGeneration = spawned.Value();
        return Result<void>::Success();
    }
    if (hasLoadedVfxEmitter && loadedVfxEmitter.IsValid()) {
        Result<uint32_t> spawned =
            vfxSystem.PrepareSpawnEmitter(loadedVfxEmitter.compiled, worldKey, vfx::Vec3(px, py, 0.0f));
        if (spawned.IsErr()) {
            LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Vfx"), StringView("rt.vfx_spawn_rejected"),
                     spawned.GetError().message, spawned.Code());
            return spawned.GetError();
        }
        outGeneration = spawned.Value();
        return Result<void>::Success();
    }
    if (!enableCompatibilityEmitter) return {};
    const vfx::EmitterDesc em = MakeDefaultTrailEmitter(renderer.TrailTexture(), renderer.ParticleTexture());
    const vfx::EffectAssetDesc assetDesc{UINT64_C(0x5202), Span<const vfx::EmitterDesc>(&em, 1u)};
    Result<vfx::CompiledEffectAsset> compiled = vfx::CompileEffectAsset(assetDesc, allocator);
    if (compiled.IsErr()) {
        return compiled.GetError();
    }
    Result<uint32_t> spawned =
        vfxSystem.PrepareSpawnEffect(compiled.Value(), worldKey, vfx::Vec3(px, py, 0.0f));
    if (spawned.IsErr()) {
        return spawned.GetError();
    }
    outGeneration = spawned.Value();
    return Result<void>::Success();
}

void Runtime2DAppImpl::CommitCandidateVfx(uint64_t committedWorldKey, uint32_t pendingGeneration,
                                          uint64_t restoredSteps, VfxOutputResourceSet&& prepared) noexcept {
    // All bindings and any world replacement have succeeded. Publication now cannot fail.
    const vfx::EffectInstanceHandle prevHandle = vfxHandle;
    const auto nextHandle = pendingGeneration ? vfxSystem.CommitPreparedSpawn() : vfx::EffectInstanceHandle{};
    const uint64_t worldKey = committedWorldKey != 0u ? committedWorldKey : 1u;
    if (prevHandle.IsValid() && prevHandle != nextHandle) {
        vfxOutputSet.ClearBindingsForGeneration(prevHandle.generation);
    }
    if (worldKey != vfxSystem.ActiveWorldKey()) {
        vfxSystem.SetActiveWorld(worldKey, true);
    } else if (prevHandle != nextHandle && vfxSystem.IsAlive(prevHandle)) {
        // Same-world reloads keep unrelated effects, but retire the previous active instance.
        (void)vfxSystem.DestroyEffect(prevHandle);
    }
    vfxQuadOut.Reset();
    vfxTrailOut.Reset();
    vfxHandle = nextHandle;
    meta.vfxStepCount = restoredSteps;
    CommitVfxOutputSet(std::move(prepared));
}

void Runtime2DAppImpl::CancelCandidateVfx(uint32_t& pendingGeneration) noexcept {
    if (pendingGeneration) vfxSystem.DiscardPreparedSpawn();
    pendingGeneration = 0u;
}

rhi::TextureHandle Runtime2DAppImpl::ResolveVfxTexture(StringView key) const noexcept {
    if (key == StringView("particle") || key == StringView("tex/particle")) return renderer.ParticleTexture();
    if (key == StringView("trail") || key == StringView("tex/trail")) return renderer.TrailTexture();
    if (key == StringView("white") || key == StringView("tex/white")) return renderer.WhiteTexture();
    if (key == StringView("sprite") || key == StringView("tex/sprite")) return renderer.SpriteAtlasTexture();

    uint64_t id = 0u;
    for (const auto& alias : vfxProjectTextures.AsSpan()) {
        if (alias.key.View() != key) continue;
        // More than one project texture can originate from the same PNG. An
        // unqualified path cannot choose between their independent lifetimes.
        if (id != 0u) return {};
        id = alias.assetId;
    }
    return id ? ResolveSpriteTexture(id) : rhi::TextureHandle{};
}

bool Runtime2DAppImpl::VfxUsesProjectTexture(uint64_t id) const noexcept {
    for (const auto& alias : vfxProjectTextures.AsSpan()) {
        if (alias.assetId != id) continue;
        for (const auto& binding : vfxOutputSet.ActiveBindings()) {
            if (binding.textureKey == alias.key) return true;
        }
    }
    return false;
}

void Runtime2DAppImpl::ForgetVfxProjectTexture(uint64_t id) noexcept {
    for (size_t i = 0u; i < vfxProjectTextures.Size(); ++i) {
        if (vfxProjectTextures[i].assetId != id) continue;
        vfxProjectTextures[i] = vfxProjectTextures[vfxProjectTextures.Size() - 1u];
        vfxProjectTextures.PopBack();
        return;
    }
}

void Runtime2DAppImpl::RefreshVfxProjectTexture(uint64_t id) noexcept {
    for (const auto& alias : vfxProjectTextures.AsSpan()) {
        if (alias.assetId == id) {
            vfxOutputSet.RebindTexture(alias.key.View(), ResolveSpriteTexture(id));
            return;
        }
    }
}

void Runtime2DAppImpl::RefreshVfxSpriteAtlas() noexcept {
    const auto current = renderer.SpriteAtlasTexture();
    vfxOutputSet.RebindTexture(StringView("sprite"), current);
    vfxOutputSet.RebindTexture(StringView("tex/sprite"), current);
}

Result<void> Runtime2DAppImpl::PrepareVfxOutputSet(VfxOutputResourceSet& candidate,
                                                     uint32_t instGen,
                                                     const vfx::LoadedEffectAsset* effect,
                                                     const vfx::LoadedEmitterAsset* emitter) noexcept {
    // Keep every fallible step off the live set. A failed last binding must not hide
    // a previously published effect or advance the active device generation.
    if (vfxOutputGeneration == UINT64_MAX) {
        return MakeRuntimeError(ErrorCode::OutOfCapacity, "VFX output generation exhausted", 64u);
    }
    if (!renderer.IsInitialized() || renderer.IsDeviceLost()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::DeviceLost, "renderer unavailable for VFX rebuild", 64u));
    }
    VfxOutputFallbackKeys fb{};
    (void)fb.textureKey.TrySet(StringView("particle"));
    (void)fb.samplerKey.TrySet(StringView("nearest"));
    (void)fb.instancedPipelineKey.TrySet(StringView("quad"));
    (void)fb.meshPipelineKey.TrySet(StringView("mesh"));

    Array<VfxOutputBindingSpec> specs(allocator);
    if (instGen != 0u) {
        size_t reserveCount = 4u;
        if (effect && effect->IsValid()) {
            reserveCount = effect->Compiled().Emitters().Size() * vfx::kMaxOutputsPerEmitter;
        } else if (emitter && emitter->IsValid()) {
            reserveCount = emitter->compiled.desc.outputCount;
        }
        if (reserveCount < 4u) {
            reserveCount = 4u;
        }
        if (!specs.Reserve(reserveCount)) {
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "VFX output spec reserve failed", 65u));
        }
        if (effect && effect->IsValid()) {
            const Span<const vfx::CompiledEmitter> emitters = effect->Compiled().Emitters();
            const Span<const vfx::LoadedEmitterOutputKeys> keyTable = effect->EmitterOutputKeys();
            for (uint32_t e = 0u; e < static_cast<uint32_t>(emitters.Size()); ++e) {
                const vfx::EmitterDesc& ed = emitters[e].desc;
                for (uint32_t o = 0u; o < ed.outputCount && o < vfx::kMaxOutputsPerEmitter; ++o) {
                    VfxOutputBindingSpec sp{};
                    sp.instanceGeneration = instGen;
                    sp.emitterIndex = e;
                    sp.outputIndex = o;
                    sp.baseConfig = ed.outputs[o];
                    if (e < static_cast<uint32_t>(keyTable.Size()) && o < keyTable[e].outputCount) {
                        sp.resourceKeys = keyTable[e].outputs[o];
                    } else {
                        (void)sp.resourceKeys.textureKey.TrySet(
                            ed.outputs[o].type == vfx::OutputType::CanvasTrail ? StringView("trail")
                                                                               : StringView("particle"));
                        (void)sp.resourceKeys.pipelineKey.TrySet(
                            ed.outputs[o].type == vfx::OutputType::CanvasTrail ? StringView("mesh")
                                                                               : StringView("quad"));
                    }
                    if (!specs.TryPushBack(sp)) {
                        return Result<void>::Failure(
                            MakeRuntimeError(ErrorCode::OutOfMemory, "VFX output spec push failed", 65u));
                    }
                }
            }
        } else if (emitter && emitter->IsValid()) {
            const vfx::EmitterDesc& ed = emitter->compiled.desc;
            for (uint32_t o = 0u; o < ed.outputCount && o < vfx::kMaxOutputsPerEmitter; ++o) {
                VfxOutputBindingSpec sp{};
                sp.instanceGeneration = instGen;
                sp.emitterIndex = 0u;
                sp.outputIndex = o;
                sp.baseConfig = ed.outputs[o];
                if (o < emitter->outputKeyCount) {
                    sp.resourceKeys = emitter->outputKeys[o];
                } else {
                    (void)sp.resourceKeys.textureKey.TrySet(
                        ed.outputs[o].type == vfx::OutputType::CanvasTrail ? StringView("trail")
                                                                           : StringView("particle"));
                    (void)sp.resourceKeys.pipelineKey.TrySet(
                        ed.outputs[o].type == vfx::OutputType::CanvasTrail ? StringView("mesh")
                                                                           : StringView("quad"));
                }
                if (!specs.TryPushBack(sp)) {
                    return Result<void>::Failure(
                        MakeRuntimeError(ErrorCode::OutOfMemory, "VFX output spec push failed", 65u));
                }
            }
        } else {
            // Default built-in 2-output trail + quad emitter.
            for (uint32_t o = 0u; o < 2u; ++o) {
                VfxOutputBindingSpec sp{};
                sp.instanceGeneration = instGen;
                sp.emitterIndex = 0u;
                sp.outputIndex = o;
                sp.baseConfig.type = (o == 0u) ? vfx::OutputType::CanvasTrail : vfx::OutputType::CanvasQuad;
                (void)sp.resourceKeys.textureKey.TrySet(o == 0u ? StringView("trail") : StringView("particle"));
                (void)sp.resourceKeys.pipelineKey.TrySet(o == 0u ? StringView("mesh") : StringView("quad"));
                if (!specs.TryPushBack(sp)) {
                    return Result<void>::Failure(
                        MakeRuntimeError(ErrorCode::OutOfMemory, "VFX default spec push failed", 65u));
                }
            }
        }
    }

    struct ResolverCtx {
        const Runtime2DAppImpl* app = nullptr;
        Renderer2D* renderer = nullptr;
        bool failOnPipeline = false;
        uint32_t pipelineCalls = 0u;
        uint32_t totalExpectedPipelines = 0u;
    } rctx{this, &renderer, failNextVfxRebuildForTest, 0u,
           2u + static_cast<uint32_t>(specs.Size())};

    VfxOutputDeviceResolver resolver{};
    resolver.userData = &rctx;
    resolver.resolveTexture = [](void* ud, StringView key, vfx::OutputType type) noexcept -> Result<rhi::TextureHandle> {
        const auto* rc = static_cast<const ResolverCtx*>(ud);
        rhi::TextureHandle h =
            !key.IsEmpty() ? rc->app->ResolveVfxTexture(key)
                           : (type == vfx::OutputType::CanvasTrail ? rc->renderer->TrailTexture()
                                                                   : rc->renderer->ParticleTexture());
        if (!h.IsValid()) {
            return Result<rhi::TextureHandle>::Failure(
                MakeRuntimeError(ErrorCode::InvalidHandle, "VFX texture resolve failed", 66u));
        }
        return Result<rhi::TextureHandle>::Success(h);
    };
    resolver.resolveSampler = [](void* ud, StringView key, vfx::OutputType) noexcept -> Result<rhi::SamplerHandle> {
        const auto* rc = static_cast<const ResolverCtx*>(ud);
        const rhi::SamplerHandle h = ResolveRuntimeVfxSampler(*rc->renderer, key);
        if (!h.IsValid()) {
            return Result<rhi::SamplerHandle>::Failure(
                MakeRuntimeError(ErrorCode::InvalidHandle, "VFX sampler resolve failed", 67u));
        }
        return Result<rhi::SamplerHandle>::Success(h);
    };
    resolver.resolvePipeline = [](void* ud, StringView key,
                                  vfx::OutputType type) noexcept -> Result<rhi::RenderPipelineHandle> {
        auto* rc = static_cast<ResolverCtx*>(ud);
        ++rc->pipelineCalls;
        if (rc->failOnPipeline && rc->pipelineCalls >= rc->totalExpectedPipelines) {
            return Result<rhi::RenderPipelineHandle>::Failure(
                MakeRuntimeError(ErrorCode::InternalError, "injected VFX final pipeline rebuild failure", 68u));
        }
        const auto h = ResolveRuntimeVfxPipeline(*rc->renderer, key, type);
        if (!h.IsValid()) {
            return Result<rhi::RenderPipelineHandle>::Failure(
                MakeRuntimeError(ErrorCode::InvalidHandle, "VFX pipeline resolve failed", 68u));
        }
        return Result<rhi::RenderPipelineHandle>::Success(h);
    };

    auto staged = candidate.Initialize(allocator, vfxOutputGeneration);
    if (staged.IsErr()) {
        candidate.Reset();
        return staged;
    }
    failNextVfxRebuildForTest = false;
    staged = candidate.StageRebuild(vfxOutputGeneration + 1u, fb, specs.AsSpan(), resolver);
    if (staged.IsErr()) {
        candidate.Reset();
        return staged;
    }
    staged = candidate.CommitRebuildAtFrameBoundary(nullptr);
    if (staged.IsErr()) {
        candidate.Reset();
    }
    return staged;
}

void Runtime2DAppImpl::CommitVfxOutputSet(VfxOutputResourceSet&& prepared) noexcept {
    vfxOutputSet = std::move(prepared);
    vfxOutputGeneration = vfxOutputSet.ActiveDeviceGeneration();
    vfxSystem.SetEmissionSuspended(vfxOutputSet.IsDeviceLost());
    lastVfxRenderStats = {};
    lastVfxRenderStats.outputState = static_cast<VfxOutputState>(static_cast<uint8_t>(vfxOutputSet.State()));
    lastVfxRenderStats.activeDeviceGeneration = vfxOutputGeneration;
    lastVfxRenderStats.bindingCount = static_cast<uint32_t>(vfxOutputSet.ActiveBindings().Size());
    if (vfxHandle.IsValid() && vfxSystem.IsAlive(vfxHandle)) {
        const auto tel = vfxSystem.QueryInstanceTelemetry(vfxHandle);
        if (tel.IsOk()) {
            lastVfxRenderStats.emitterCount = tel.Value().totalEmitterCount;
            lastVfxRenderStats.isMultiEmitterEffect =
                (tel.Value().totalEmitterCount > 1u) || (hasLoadedVfxEffect && loadedVfxEffect.IsValid());
            return;
        }
    }
    lastVfxRenderStats.isMultiEmitterEffect = hasLoadedVfxEffect && loadedVfxEffect.IsValid();
    lastVfxRenderStats.emitterCount = lastVfxRenderStats.isMultiEmitterEffect
        ? static_cast<uint32_t>(loadedVfxEffect.Compiled().Emitters().Size())
        : 0u;
}

// ============================================================================
// Wave 2 Runtime2D VFX Transaction & NEF1 Plan Preflight Wiring
// ============================================================================

Result<void> EvaluateRuntimeNef1PlanTransaction(const vfx::Nef1Plan& plan, vfx::Nef1SimMode requestedMode,
                                                const vfx::VfxInjectedCapabilities& caps,
                                                vfx::VfxPlanTransactionReport& outReport) noexcept {
    outReport = vfx::VfxPlanTransactionReport{};
    if (!plan.IsValid()) {
        outReport.supported = false;
        outReport.errorCode = ErrorCode::InvalidArgument;
        outReport.diagnostic = vfx::CapabilityDiagnosticCode::InvalidConfig;
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid NEF1 plan", 70u));
    }

    const vfx::Nef1Header& hdr = plan.Header();
    const auto authoredMode = static_cast<vfx::Nef1SimMode>(hdr.mode);
    vfx::Nef1SimMode resolvedMode = requestedMode;
    if (resolvedMode == vfx::Nef1SimMode::Auto) {
        resolvedMode = authoredMode;
    } else if (authoredMode != vfx::Nef1SimMode::Auto && resolvedMode != authoredMode) {
        outReport.supported = false;
        outReport.errorCode = ErrorCode::UnsupportedPlatform;
        outReport.diagnostic = vfx::CapabilityDiagnosticCode::UnsupportedCapability;
        outReport.requestedMode = resolvedMode;
        outReport.forceGpuRejected =
            (resolvedMode == vfx::Nef1SimMode::ForceGpu || authoredMode == vfx::Nef1SimMode::ForceGpu);
        outReport.emitterCount = static_cast<uint32_t>(plan.Nodes().Size());
        outReport.groupCount = static_cast<uint32_t>(plan.Groups().Size());
        outReport.firstFailedGroupRow = 0u;
        outReport.firstFailureReason = vfx::VfxExclusionReason::ModeDisallowed;
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::UnsupportedPlatform, "conflicting NEF1 authored and requested simulation modes",
                             71u));
    }

    const vfx::Nef1BudgetReport budget = vfx::EstimateNef1PlanBudget(plan);
    const vfx::VfxPlanSelectionResult sel = vfx::SelectExecutionPlan(plan, resolvedMode, caps);
    const vfx::VfxPlanBudgetSummary summary = vfx::EstimateSelectedPlanBudget(plan, sel);

    outReport.supported = sel.supported;
    outReport.errorCode = sel.errorCode;
    outReport.diagnostic = sel.diagnostic;
    outReport.requestedMode = resolvedMode;
    outReport.emitterCount = budget.emitterCount;
    outReport.groupCount = sel.groupCount;
    outReport.totalMaxLiveSlots = budget.totalMaxLiveSlots;
    outReport.totalMaxHistoryPoints = budget.totalMaxHistoryPoints;
    outReport.budgetSummary = summary;
    outReport.selection = sel;
    outReport.firstFailedGroupRow = sel.firstFailedGroupRow;

    const uint32_t distinctPaths =
        (summary.cpuGroupCount > 0u ? 1u : 0u) + (summary.analyticGroupCount > 0u ? 1u : 0u) +
        (summary.computeGroupCount > 0u ? 1u : 0u);
    outReport.isHybridMultiGroup = distinctPaths > 1u;
    outReport.forceGpuRejected = (resolvedMode == vfx::Nef1SimMode::ForceGpu && !sel.supported);

    if (!sel.supported && sel.firstFailedGroupRow < sel.groupCount) {
        const vfx::VfxGroupPlanDecision& failed = sel.groups[sel.firstFailedGroupRow];
        for (uint32_t i = 0u; i < failed.exclusionCount; ++i) {
            if (failed.exclusions[i].reason != vfx::VfxExclusionReason::ModeDisallowed) {
                outReport.firstFailureReason = failed.exclusions[i].reason;
                break;
            }
        }
        if (outReport.firstFailureReason == vfx::VfxExclusionReason::None && failed.exclusionCount > 0u) {
            outReport.firstFailureReason = failed.exclusions[0u].reason;
        }
    }

    if (!sel.supported) {
        const char* msg = outReport.forceGpuRejected
                              ? "ForceGpu rejected: required GPU execution path or budget unavailable"
                              : (sel.errorCode == ErrorCode::OutOfCapacity
                                     ? "NEF1 plan rejected: live slot, history, or memory budget exceeded"
                                     : "NEF1 plan rejected: no eligible execution path for dependency group");
        return Result<void>::Failure(MakeRuntimeError(sel.errorCode, msg, 72u));
    }
    return Result<void>::Success();
}

Result<void> StageRuntimeVfxOverrideTransaction(VfxRuntimeOverrideTable& table, vfx::VfxSystem& system,
                                                vfx::EffectInstanceHandle handle,
                                                const VfxRuntimeParamOverride& overrideParams) noexcept {
    if (!table.IsInitialized() || !system.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "VFX override transaction uninitialized",
                                                      73u));
    }
    if (!overrideParams.IsValid()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid runtime VFX override params",
                                                      74u));
    }
    const auto telRes = system.QueryInstanceTelemetry(handle);
    if (telRes.IsErr()) {
        return Result<void>::Failure(telRes.GetError());
    }
    if (overrideParams.instanceId != telRes.Value().instanceId ||
        overrideParams.playGeneration != handle.generation) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidHandle, "override identity does not match live VFX handle", 75u));
    }

    vfx::VfxInstanceOverrides sysOv{};
    sysOv.tintColorRGBA = overrideParams.tintColorRGBA;
    sysOv.emissionRateScale = overrideParams.emissionRateScale;
    sysOv.uniformScale = overrideParams.uniformScale;
    sysOv.pendingBurstCount = overrideParams.pendingBurstCount;
    sysOv.burstEmitterIndex = overrideParams.emitterIndex;

    const Result<void> stagedSys = system.StageEffectOverrides(handle, sysOv);
    if (stagedSys.IsErr()) {
        return stagedSys;
    }
    const Result<void> stagedTable = table.StageOverride(overrideParams);
    if (stagedTable.IsErr()) {
        system.DiscardPreparedStep();
        return stagedTable;
    }
    return Result<void>::Success();
}

Result<uint32_t> CommitRuntimeVfxOverrideStepTransaction(VfxRuntimeOverrideTable& table, vfx::VfxSystem& system,
                                                         vfx::EffectInstanceHandle handle, uint64_t targetTick,
                                                         uint32_t simSteps, float fixedDt,
                                                         Span<const vfx::FixedStepBurst> bursts) noexcept {
    if (!table.IsInitialized() || !system.IsInitialized()) {
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "VFX override step transaction uninitialized", 76u));
    }
    // Strict zero-step redraw invariance: zero steps MUST NOT consume bursts or mutate simulation/table state.
    if (simSteps == 0u) {
        return Result<uint32_t>::Success(0u);
    }
    const auto telRes = system.QueryInstanceTelemetry(handle);
    if (telRes.IsErr()) {
        table.RollbackStaged();
        system.DiscardPreparedStep();
        return Result<uint32_t>::Failure(telRes.GetError());
    }

    const Result<void> prepared = system.PrepareFixedStepWithBursts(targetTick, fixedDt, bursts);
    if (prepared.IsErr()) {
        table.RollbackStaged();
        system.DiscardPreparedStep();
        return Result<uint32_t>::Failure(prepared.GetError());
    }

    const Result<uint32_t> committedTable = table.CommitStaged();
    if (committedTable.IsErr()) {
        table.RollbackStaged();
        system.DiscardPreparedStep();
        return Result<uint32_t>::Failure(committedTable.GetError());
    }

    // Consume explicit burst counters on the override table matching the single prepared fixed step.
    const uint64_t instId = telRes.Value().instanceId;
    (void)table.ConsumeExplicitBurst(instId, handle.generation, UINT32_MAX);
    for (uint32_t e = 0u; e < telRes.Value().totalEmitterCount; ++e) {
        (void)table.ConsumeExplicitBurst(instId, handle.generation, e);
    }

    if (!system.CommitPreparedStep()) {
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "failed to publish prepared VFX step", 77u));
    }

    if (simSteps > 1u) {
        const Result<void> extra = system.StepFixed(simSteps - 1u, fixedDt);
        if (extra.IsErr()) {
            return Result<uint32_t>::Failure(extra.GetError());
        }
    }
    return Result<uint32_t>::Success(committedTable.Value());
}

void RollbackRuntimeVfxOverrideTransaction(VfxRuntimeOverrideTable& table, vfx::VfxSystem& system) noexcept {
    table.RollbackStaged();
    system.DiscardPreparedStep();
}

Result<void> RetireRuntimeVfxInstanceTransaction(VfxRuntimeOverrideTable& table, VfxOutputResourceSet& outputSet,
                                                 vfx::VfxSystem& system, vfx::EffectInstanceHandle handle) noexcept {
    if (!system.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "VfxSystem uninitialized", 78u));
    }
    const auto telRes = system.QueryInstanceTelemetry(handle);
    if (telRes.IsErr()) {
        return Result<void>::Failure(telRes.GetError());
    }
    const uint64_t instId = telRes.Value().instanceId;
    const uint32_t gen = handle.generation;
    const Result<void> destroyed = system.DestroyEffect(handle);
    if (destroyed.IsErr()) {
        return destroyed;
    }
    if (table.IsInitialized()) {
        table.RemoveInstance(instId, gen);
    }
    outputSet.ClearBindingsForGeneration(gen);
    return Result<void>::Success();
}

Result<void> StageRuntimeVfxCpuOverrideTransaction(VfxRuntimeOverrideTable& table,
                                                   vfx::VfxCpuEffectInstance& cpuInstance,
                                                   const VfxRuntimeParamOverride& overrideParams) noexcept {
    if (!table.IsInitialized() || !cpuInstance.IsInitialized()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "VFX CPU override transaction uninitialized", 79u));
    }
    if (!overrideParams.IsValid()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid CPU runtime VFX override params", 80u));
    }
    if (overrideParams.instanceId != cpuInstance.InstanceId() ||
        overrideParams.playGeneration != cpuInstance.PlayGeneration()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidHandle, "override identity does not match live CPU VFX instance", 81u));
    }

    vfx::VfxCpuRuntimeOverrides cpuOv{};
    cpuOv.tintColorRGBA = overrideParams.tintColorRGBA;
    cpuOv.emissionRateScale = overrideParams.emissionRateScale;
    cpuOv.uniformScale = overrideParams.uniformScale;
    cpuOv.pendingBurstCount = overrideParams.pendingBurstCount;
    cpuOv.burstNodeRow = overrideParams.emitterIndex;

    const Result<void> stagedCpu = cpuInstance.StageOverrides(cpuOv);
    if (stagedCpu.IsErr()) {
        return stagedCpu;
    }
    const Result<void> stagedTable = table.StageOverride(overrideParams);
    if (stagedTable.IsErr()) {
        cpuInstance.RollbackOverrides();
        return stagedTable;
    }
    return Result<void>::Success();
}

Result<uint32_t> CommitRuntimeVfxCpuOverrideTransaction(VfxRuntimeOverrideTable& table,
                                                        vfx::VfxCpuEffectInstance& cpuInstance) noexcept {
    if (!table.IsInitialized() || !cpuInstance.IsInitialized()) {
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "VFX CPU override commit uninitialized", 82u));
    }
    const Result<uint32_t> committedTable = table.CommitStaged();
    if (committedTable.IsErr()) {
        table.RollbackStaged();
        cpuInstance.RollbackOverrides();
        return committedTable;
    }
    const Result<void> committedCpu = cpuInstance.CommitOverrides();
    if (committedCpu.IsErr()) {
        cpuInstance.RollbackOverrides();
        return Result<uint32_t>::Failure(committedCpu.GetError());
    }
    const uint64_t instId = cpuInstance.InstanceId();
    const uint32_t playGen = cpuInstance.PlayGeneration();
    const uint32_t targetNode = cpuInstance.CommittedOverrides().burstNodeRow;
    (void)table.ConsumeExplicitBurst(instId, playGen, targetNode);
    return Result<uint32_t>::Success(committedTable.Value());
}

void RollbackRuntimeVfxCpuOverrideTransaction(VfxRuntimeOverrideTable& table,
                                              vfx::VfxCpuEffectInstance& cpuInstance) noexcept {
    table.RollbackStaged();
    cpuInstance.RollbackOverrides();
}

// ============================================================================
// Wave 12 Spine Bone-Socket -> Multi-Node VFX Attachment & Event Burst Routing
// ============================================================================

Result<SpineVfxSocketSyncResult> SyncSpineVfxSocketTransform(
    SpineVfxSocketAttachment& attachment, bool boneActive, float worldX, float worldY, float rotationRad, float scaleX,
    float scaleY, LiveVfxMultiNodeInstance& vfx) noexcept {
    if (!attachment.IsValid()) {
        return Result<SpineVfxSocketSyncResult>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid SpineVfxSocketAttachment", 90u));
    }
    if (!vfx.IsInitialized()) {
        return Result<SpineVfxSocketSyncResult>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "target LiveVfxMultiNodeInstance is uninitialized", 91u));
    }
    if (vfx.InstanceId() != attachment.vfxInstanceId ||
        (attachment.expectedPlayGeneration != 0u && vfx.PlayGeneration() != attachment.expectedPlayGeneration)) {
        return Result<SpineVfxSocketSyncResult>::Failure(
            MakeRuntimeError(ErrorCode::InvalidHandle, "VFX instance or playGeneration does not match attachment",
                             92u));
    }

    SpineVfxSocketSyncResult result{};
    result.preservedPlayGeneration = vfx.PlayGeneration();

    if (!attachment.attached) {
        result.status = SpineVfxSocketSyncStatus::SkippedUnattached;
        result.resolvedSocket = vfx.SocketTransform();
        return Result<SpineVfxSocketSyncResult>::Success(result);
    }

    auto handleInactive = [&]() noexcept -> Result<SpineVfxSocketSyncResult> {
        result.resolvedSocket = vfx.SocketTransform();
        if (attachment.detachOnInactive) {
            attachment.attached = false;
            vfx.StopEmission();
            result.status = SpineVfxSocketSyncStatus::DetachedInactive;
            result.emissionStopped = true;
        } else {
            result.status = SpineVfxSocketSyncStatus::HeldInactive;
            result.emissionStopped = false;
        }
        result.preservedPlayGeneration = vfx.PlayGeneration();
        return Result<SpineVfxSocketSyncResult>::Success(result);
    };

    if (!boneActive) {
        return handleInactive();
    }

    if (!isfinite(worldX) || !isfinite(worldY) || !isfinite(rotationRad) || !isfinite(scaleX) || !isfinite(scaleY)) {
        return Result<SpineVfxSocketSyncResult>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "non-finite Spine bone socket transform", 93u));
    }

    const float absScaleX = fabsf(scaleX);
    const float absScaleY = fabsf(scaleY);
    if (attachment.followScale && (absScaleX <= 1e-6f || absScaleY <= 1e-6f)) {
        // Degenerate zero-scale bone cannot drive a positive-scale VFX socket: treat fail-safely as inactive.
        return handleInactive();
    }

    const float effRot = attachment.followRotation ? rotationRad : 0.0f;
    const float signedOffsetScaleX = attachment.followScale ? scaleX : 1.0f;
    const float signedOffsetScaleY = attachment.followScale ? scaleY : 1.0f;

    float sinRot = 0.0f;
    float cosRot = 1.0f;
    vfx::DeterministicSinCos(effRot, sinRot, cosRot);
    const float scaledOx = attachment.offsetX * signedOffsetScaleX;
    const float scaledOy = attachment.offsetY * signedOffsetScaleY;
    const float finalX = worldX + scaledOx * cosRot - scaledOy * sinRot;
    const float finalY = worldY + scaledOx * sinRot + scaledOy * cosRot;

    LiveVfxSocketTransform nextSocket{};
    nextSocket.socketId = attachment.ComputeSocketId();
    nextSocket.position = Vec2(finalX == 0.0f ? 0.0f : finalX, finalY == 0.0f ? 0.0f : finalY);
    nextSocket.rotationRad = (effRot == 0.0f) ? 0.0f : effRot;
    nextSocket.scale = Vec2(attachment.followScale ? absScaleX : 1.0f, attachment.followScale ? absScaleY : 1.0f);
    nextSocket.teleportReset = !attachment.hasAppliedSocket;

    if (!nextSocket.IsFinite()) {
        return Result<SpineVfxSocketSyncResult>::Failure(
            MakeRuntimeError(ErrorCode::Overflow, "resolved Spine-to-VFX socket transform overflowed", 94u));
    }

    const Result<void> applied = vfx.SetSocketTransform(nextSocket);
    if (applied.IsErr()) {
        return Result<SpineVfxSocketSyncResult>::Failure(applied.GetError());
    }

    attachment.lastAppliedSocket = nextSocket;
    attachment.hasAppliedSocket = true;
    result.status = SpineVfxSocketSyncStatus::Updated;
    result.resolvedSocket = nextSocket;
    result.preservedPlayGeneration = vfx.PlayGeneration();
    result.emissionStopped = false;
    return Result<SpineVfxSocketSyncResult>::Success(result);
}

Result<SpineEventVfxDispatchSummary> DispatchSpineEventSamplesToVfx(
    SpineEventVfxTriggerTable& table, Span<const SpineEventVfxSample> events, uint32_t simSteps,
    Span<LiveVfxMultiNodeInstance*> vfxTargets) noexcept {
    SpineEventVfxDispatchSummary summary{};
    // Strict zero-step redraw invariance: zero simulation steps MUST NOT trigger bursts or mutate VFX state.
    if (simSteps == 0u) {
        summary.skippedZeroStepRedraw = true;
        return Result<SpineEventVfxDispatchSummary>::Success(summary);
    }
    if (events.IsEmpty()) {
        return Result<SpineEventVfxDispatchSummary>::Success(summary);
    }

    static constexpr uint32_t kMaxTrackedBatchTargets = 64u;
    FixedArray<LiveVfxMultiNodeInstance*, kMaxTrackedBatchTargets> stagedTargets{};
    uint32_t stagedTargetCount = 0u;

    auto recordStagedTarget = [&](LiveVfxMultiNodeInstance* ptr) noexcept -> bool {
        for (uint32_t i = 0u; i < stagedTargetCount; ++i) {
            if (stagedTargets[i] == ptr) {
                return true;
            }
        }
        if (stagedTargetCount >= kMaxTrackedBatchTargets) {
            return false;
        }
        stagedTargets[stagedTargetCount++] = ptr;
        return true;
    };

    auto rollbackAllStaged = [&]() noexcept {
        for (uint32_t i = 0u; i < stagedTargetCount; ++i) {
            if (stagedTargets[i] != nullptr) {
                stagedTargets[i]->RollbackOverrides();
            }
        }
        stagedTargetCount = 0u;
    };

    auto findTarget = [&](uint64_t vfxInstanceId, uint32_t expectedPlayGeneration,
                          bool& outStaleGeneration) noexcept -> LiveVfxMultiNodeInstance* {
        outStaleGeneration = false;
        for (size_t i = 0u; i < vfxTargets.Size(); ++i) {
            LiveVfxMultiNodeInstance* cand = vfxTargets[i];
            if (cand == nullptr || !cand->IsInitialized() || cand->InstanceId() != vfxInstanceId) {
                continue;
            }
            if (expectedPlayGeneration != 0u && cand->PlayGeneration() != expectedPlayGeneration) {
                outStaleGeneration = true;
                continue;
            }
            outStaleGeneration = false;
            return cand;
        }
        return nullptr;
    };

    const Span<const SpineEventVfxTriggerRule> rules = table.Rules();

    // Phase 1: Validate & stage all burst + tint overrides transactionally (all-or-nothing).
    for (size_t ei = 0u; ei < events.Size(); ++ei) {
        const SpineEventVfxSample& ev = events[ei];
        if (ev.eventName.IsEmpty()) {
            continue;
        }
        if (ev.advanceSeq != 0u) {
            bool isDuplicate =
                table.WasEventDispatched(ev.spineInstanceId, ev.advanceSeq, ev.playbackId, ev.trackIndex, ev.loopIndex,
                                         ev.sourceOrder);
            if (!isDuplicate) {
                for (size_t prev = 0u; prev < ei; ++prev) {
                    const SpineEventVfxSample& pev = events[prev];
                    if (pev.eventName.IsEmpty()) {
                        continue;
                    }
                    if (pev.spineInstanceId == ev.spineInstanceId && pev.advanceSeq == ev.advanceSeq &&
                        pev.playbackId == ev.playbackId && pev.trackIndex == ev.trackIndex &&
                        pev.loopIndex == ev.loopIndex && pev.sourceOrder == ev.sourceOrder) {
                        isDuplicate = true;
                        break;
                    }
                }
            }
            if (isDuplicate) {
                ++summary.duplicateEventsSkipped;
                continue;
            }
        }

        uint32_t matchedForEvent = 0u;
        for (size_t ri = 0u; ri < rules.Size(); ++ri) {
            const SpineEventVfxTriggerRule& rule = rules[ri];
            if (!rule.eventName.Equals(ev.eventName)) {
                continue;
            }
            ++matchedForEvent;
            ++summary.matchedRules;

            bool staleGeneration = false;
            LiveVfxMultiNodeInstance* target =
                findTarget(rule.vfxInstanceId, rule.expectedPlayGeneration, staleGeneration);
            if (target == nullptr) {
                if (staleGeneration) {
                    ++summary.staleGenerationSkipped;
                } else {
                    ++summary.inactiveTargetsSkipped;
                }
                continue;
            }
            if (rule.emitterIndex != UINT32_MAX && rule.emitterIndex >= target->NodeCount()) {
                rollbackAllStaged();
                return Result<SpineEventVfxDispatchSummary>::Failure(
                    MakeRuntimeError(ErrorCode::InvalidArgument,
                                     "SpineEventVfxTriggerRule emitterIndex exceeds target VFX node count",
                                     rule.emitterIndex));
            }
            if (!recordStagedTarget(target)) {
                rollbackAllStaged();
                return Result<SpineEventVfxDispatchSummary>::Failure(
                    MakeRuntimeError(ErrorCode::OutOfCapacity, "Spine event batch exceeded target VFX staging limit",
                                     stagedTargetCount));
            }
            const Result<void> stagedBurst = target->StageExplicitBurst(rule.burstCount, rule.emitterIndex);
            if (stagedBurst.IsErr()) {
                rollbackAllStaged();
                return Result<SpineEventVfxDispatchSummary>::Failure(stagedBurst.GetError());
            }
            if (rule.tintOverride != 0u) {
                const Result<void> stagedTint = target->StageTint(rule.tintOverride);
                if (stagedTint.IsErr()) {
                    rollbackAllStaged();
                    return Result<SpineEventVfxDispatchSummary>::Failure(stagedTint.GetError());
                }
            }
            ++summary.burstsTriggered;
            if (rule.burstCount <= UINT32_MAX - summary.totalParticlesRequested) {
                summary.totalParticlesRequested += rule.burstCount;
            } else {
                summary.totalParticlesRequested = UINT32_MAX;
            }
        }

        if (matchedForEvent == 0u) {
            ++summary.unmatchedEvents;
        }
    }

    // Phase 2: Commit staged overrides on all touched VFX targets.
    for (uint32_t i = 0u; i < stagedTargetCount; ++i) {
        const Result<void> committed = stagedTargets[i]->CommitOverrides();
        if (committed.IsErr()) {
            for (uint32_t j = i + 1u; j < stagedTargetCount; ++j) {
                stagedTargets[j]->RollbackOverrides();
            }
            return Result<SpineEventVfxDispatchSummary>::Failure(committed.GetError());
        }
    }

    // Phase 3: Record dispatched event keys so redraw/replay of identical step events emits 0 duplicate bursts.
    for (size_t ei = 0u; ei < events.Size(); ++ei) {
        const SpineEventVfxSample& ev = events[ei];
        if (ev.eventName.IsEmpty() || ev.advanceSeq == 0u) {
            continue;
        }
        table.RecordEventDispatched(ev.spineInstanceId, ev.advanceSeq, ev.playbackId, ev.trackIndex, ev.loopIndex,
                                    ev.sourceOrder);
    }

    return Result<SpineEventVfxDispatchSummary>::Success(summary);
}

#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE

Result<SpineVfxSocketSyncResult> SyncSpineVfxSocketAttachment(
    SpineVfxSocketAttachment& attachment, const spine_2d::SpineBoneSocketTransform* boneSocket,
    LiveVfxMultiNodeInstance& vfx) noexcept {
    if (boneSocket == nullptr) {
        return SyncSpineVfxSocketTransform(attachment, false, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, vfx);
    }
    return SyncSpineVfxSocketTransform(attachment, boneSocket->active, boneSocket->x, boneSocket->y,
                                       boneSocket->rotationRad, boneSocket->scaleX, boneSocket->scaleY, vfx);
}

Result<SpineVfxSocketSyncResult> SyncRuntimeSpineVfxSocketAttachment(
    SpineVfxSocketAttachment& attachment, const internal::RuntimeSpine& spine, const scene::PresentationScene& scene,
    const EntityRef& entity, LiveVfxMultiNodeInstance& vfx) noexcept {
    if (!attachment.IsValid()) {
        return Result<SpineVfxSocketSyncResult>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid SpineVfxSocketAttachment", 90u));
    }
    spine_2d::SpineBoneSocketTransform boneSocket{};
    const Result<void> queried = spine.QueryBoneSocketTransform(scene, entity, attachment.boneName.View(), boneSocket);
    if (queried.IsErr()) {
        if (queried.Code() == ErrorCode::StaleLease || queried.Code() == ErrorCode::NotFound ||
            queried.Code() == ErrorCode::InvalidHandle || queried.Code() == ErrorCode::InvalidState) {
            return SyncSpineVfxSocketAttachment(attachment, nullptr, vfx);
        }
        return Result<SpineVfxSocketSyncResult>::Failure(queried.GetError());
    }
    return SyncSpineVfxSocketAttachment(attachment, &boneSocket, vfx);
}

Result<SpineEventVfxDispatchSummary> DispatchSpineAnimationEventsToVfx(
    SpineEventVfxTriggerTable& table, uint64_t spineInstanceId, Span<const spine_2d::SpineAnimationEvent> events,
    uint32_t simSteps, Span<LiveVfxMultiNodeInstance*> vfxTargets) noexcept {
    if (simSteps == 0u) {
        SpineEventVfxDispatchSummary summary{};
        summary.skippedZeroStepRedraw = true;
        return Result<SpineEventVfxDispatchSummary>::Success(summary);
    }
    if (events.IsEmpty()) {
        return Result<SpineEventVfxDispatchSummary>::Success(SpineEventVfxDispatchSummary{});
    }
    FixedArray<SpineEventVfxSample, spine_2d::kMaxAnimationEventsPerStep> samples{};
    const uint32_t count =
        events.Size() < spine_2d::kMaxAnimationEventsPerStep
            ? static_cast<uint32_t>(events.Size())
            : spine_2d::kMaxAnimationEventsPerStep;
    for (uint32_t i = 0u; i < count; ++i) {
        const spine_2d::SpineAnimationEvent& ev = events[i];
        samples[i] = SpineEventVfxSample{ev.name.View(), spineInstanceId, ev.advanceSeq, ev.playbackId,
                                         ev.trackIndex,  ev.loopIndex,    ev.sourceOrder};
    }
    return DispatchSpineEventSamplesToVfx(table, Span<const SpineEventVfxSample>(samples.Data(), count), simSteps,
                                          vfxTargets);
}

Result<SpineEventVfxDispatchSummary> DrainAndDispatchSpineEventsToVfx(
    SpineEventVfxTriggerTable& table, uint64_t spineInstanceId, spine_2d::SpineAnimationEventQueue& eventQueue,
    uint32_t simSteps, Span<LiveVfxMultiNodeInstance*> vfxTargets) noexcept {
    if (simSteps == 0u) {
        SpineEventVfxDispatchSummary summary{};
        summary.skippedZeroStepRedraw = true;
        return Result<SpineEventVfxDispatchSummary>::Success(summary);
    }
    const Span<const spine_2d::SpineAnimationEvent> pending = eventQueue.Events();
    if (pending.IsEmpty()) {
        return Result<SpineEventVfxDispatchSummary>::Success(SpineEventVfxDispatchSummary{});
    }
    auto dispatched = DispatchSpineAnimationEventsToVfx(table, spineInstanceId, pending, simSteps, vfxTargets);
    if (dispatched.IsErr()) {
        return dispatched;
    }
    FixedArray<spine_2d::SpineAnimationEvent, spine_2d::kMaxAnimationEventsPerStep> drained{};
    dispatched.Value().eventsDrained = eventQueue.Drain(drained.AsSpan());
    return dispatched;
}

Result<SpineEventVfxDispatchSummary> DrainRuntimeSpineEventsToVfx(
    SpineEventVfxTriggerTable& table, uint64_t spineInstanceId, internal::RuntimeSpine& spine,
    const scene::PresentationScene& scene, const EntityRef& entity, uint32_t simSteps,
    Span<LiveVfxMultiNodeInstance*> vfxTargets) noexcept {
    if (simSteps == 0u) {
        SpineEventVfxDispatchSummary summary{};
        summary.skippedZeroStepRedraw = true;
        return Result<SpineEventVfxDispatchSummary>::Success(summary);
    }
    const spine_2d::SpineAnimationEventQueue* queue = spine.AnimationEvents(scene, entity);
    if (queue == nullptr || queue->IsEmpty()) {
        return Result<SpineEventVfxDispatchSummary>::Success(SpineEventVfxDispatchSummary{});
    }
    auto dispatched =
        DispatchSpineAnimationEventsToVfx(table, spineInstanceId, queue->Events(), simSteps, vfxTargets);
    if (dispatched.IsErr()) {
        return dispatched;
    }
    FixedArray<spine_2d::SpineAnimationEvent, spine_2d::kMaxAnimationEventsPerStep> drained{};
    dispatched.Value().eventsDrained = spine.DrainAnimationEvents(scene, entity, drained.AsSpan());
    return dispatched;
}

#endif

} // namespace nova::runtime2d
