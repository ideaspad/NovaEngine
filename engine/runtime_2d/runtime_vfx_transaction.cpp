#include "runtime_app_internal.hpp"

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
            return spawned.GetError();
        }
        outGeneration = spawned.Value();
        return Result<void>::Success();
    }
    if (hasLoadedVfxEffect && loadedVfxEffect.IsValid()) {
        Result<uint32_t> spawned =
            vfxSystem.PrepareSpawnEffect(loadedVfxEffect.Compiled(), worldKey, vfx::Vec3(px, py, 0.0f));
        if (spawned.IsErr()) {
            return spawned.GetError();
        }
        outGeneration = spawned.Value();
        return Result<void>::Success();
    }
    if (hasLoadedVfxEmitter && loadedVfxEmitter.IsValid()) {
        Result<uint32_t> spawned =
            vfxSystem.PrepareSpawnEmitter(loadedVfxEmitter.compiled, worldKey, vfx::Vec3(px, py, 0.0f));
        if (spawned.IsErr()) {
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
    const auto nextHandle = pendingGeneration ? vfxSystem.CommitPreparedSpawn() : vfx::EffectInstanceHandle{};
    const uint64_t worldKey = committedWorldKey != 0u ? committedWorldKey : 1u;
    if (worldKey != vfxSystem.ActiveWorldKey()) {
        vfxSystem.SetActiveWorld(worldKey, true);
    } else if (vfxHandle != nextHandle && vfxSystem.IsAlive(vfxHandle)) {
        // Same-world reloads keep unrelated effects, but retire the previous active instance.
        (void)vfxSystem.DestroyEffect(vfxHandle);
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
    lastVfxRenderStats.isMultiEmitterEffect = hasLoadedVfxEffect && loadedVfxEffect.IsValid();
    lastVfxRenderStats.emitterCount = lastVfxRenderStats.isMultiEmitterEffect
        ? static_cast<uint32_t>(loadedVfxEffect.Compiled().Emitters().Size())
        : (vfxHandle.IsValid() && vfxSystem.IsAlive(vfxHandle) ? 1u : 0u);
}

} // namespace nova::runtime2d
