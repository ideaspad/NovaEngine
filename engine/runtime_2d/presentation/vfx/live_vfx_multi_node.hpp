#pragma once

#include <math.h>
#include <stdint.h>
#include <string.h>
#include <utility>

#include "hash/hash.hpp"
#include "live_vfx_playback.hpp"
#include "live_vfx_trail.hpp"
#include "sequence/array.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "vfx_canvas_output.hpp"

namespace nova::runtime2d {

// Live socket / anchor transform driving local-space vs world-space VFX playback.
struct LiveVfxSocketTransform {
    uint64_t socketId = 0u;
    Vec2 position{0.0f, 0.0f};
    float rotationRad = 0.0f;
    Vec2 scale{1.0f, 1.0f};
    bool teleportReset = false;

    [[nodiscard]] bool IsFinite() const noexcept {
        return isfinite(position.x) && isfinite(position.y) && isfinite(rotationRad) && isfinite(scale.x) &&
               isfinite(scale.y) && scale.x > 0.0f && scale.y > 0.0f;
    }

    [[nodiscard]] Vec2 TransformPoint(Vec2 local) const noexcept {
        const float sx = local.x * scale.x;
        const float sy = local.y * scale.y;
        float s = 0.0f;
        float c = 1.0f;
        vfx::DeterministicSinCos(rotationRad, s, c);
        return Vec2(position.x + sx * c - sy * s, position.y + sx * s + sy * c);
    }

    [[nodiscard]] Vec2 TransformVector(Vec2 localVec) const noexcept {
        const float sx = localVec.x * scale.x;
        const float sy = localVec.y * scale.y;
        float s = 0.0f;
        float c = 1.0f;
        vfx::DeterministicSinCos(rotationRad, s, c);
        return Vec2(sx * c - sy * s, sx * s + sy * c);
    }

    [[nodiscard]] Vec2 InverseTransformPoint(Vec2 world) const noexcept {
        const float dx = world.x - position.x;
        const float dy = world.y - position.y;
        float s = 0.0f;
        float c = 1.0f;
        vfx::DeterministicSinCos(-rotationRad, s, c);
        const float rx = dx * c - dy * s;
        const float ry = dx * s + dy * c;
        return Vec2(rx / scale.x, ry / scale.y);
    }
};

// Optional per-node configuration layered on top of an immutable NEF1 plan.
struct LiveVfxNodeBridgeConfig {
    uint32_t nodeRow = 0u;
    VfxStretchedBillboardParams stretch{};
    float extraSpawnRatePerSec = 0.0f;
    uint32_t extraPoolCapacity = 0u;
    float extraLifetimeSec = 0.5f;
    Vec2 extraVelocity{0.0f, 0.0f};
    Vec2 extraSize{8.0f, 8.0f};
    uint32_t extraColorRGBA = 0xFFFFFFFFu;
    int32_t extraLocalOrder = 0;

    [[nodiscard]] bool IsValid() const noexcept {
        return stretch.IsValid() && isfinite(extraSpawnRatePerSec) && extraSpawnRatePerSec >= 0.0f &&
               isfinite(extraLifetimeSec) && extraLifetimeSec > 0.0f && isfinite(extraVelocity.x) &&
               isfinite(extraVelocity.y) && isfinite(extraSize.x) && isfinite(extraSize.y) && extraSize.x > 0.0f &&
               extraSize.y > 0.0f && extraLocalOrder >= INT16_MIN && extraLocalOrder <= INT16_MAX;
    }
};

// Read-only per-camera view descriptor for reusing a prepared multi-node VFX frame.
struct LiveVfxCameraView {
    uint16_t viewportId = 1u;
    uint32_t targetGeneration = 1u;
    vfx::VfxViewportClipRect clipRect{};
    bool enableCulling = false;
    bool worldOutputsOnly = false;
};

struct LiveVfxCameraDrawStats {
    uint32_t quadsDrawn = 0u;
    uint32_t stretchedQuadsDrawn = 0u;
    uint32_t trailsDrawn = 0u;
    uint32_t gpuImagesDrawn = 0u;
    uint32_t analyticStreamsDrawn = 0u;
    uint32_t culledOutputs = 0u;
    bool reusedPreparedFrame = false;
};

// Initialization request for one multi-node live VFX playback instance.
struct LiveVfxMultiNodeStartDesc {
    Shared<vfx::Nef1Plan> plan{};
    uint64_t worldKey = 1u;
    uint64_t instanceId = 1u;
    uint32_t playGeneration = 1u;
    vfx::Nef1SimMode requestedMode = vfx::Nef1SimMode::Auto;
    vfx::VfxInjectedCapabilities vfxCaps{};
    vfx::analytic::AnalyticDeviceCapabilities analyticCaps{};
    LiveVfxSocketTransform initialSocket{};
    bool computeEnabled = true;
    vfx::VfxPlayOptions playOptions{};
    Span<const LiveVfxNodeBridgeConfig> nodeConfigs{};
    uint32_t dynamicParticleCapacity = 64u;
};

// Unified multi-node Effect instance bridge (strictly zero-STL):
// - Combines heterogeneous outputs (Quad, velocity-aligned StretchedBillboard, Trail/Ribbon,
//   Analytic GPU streams, and Compute GPU live images) under one stable (worldKey, instanceId, playGeneration).
// - Supports transactional per-instance dynamic runtime parameter overrides (tint, emission rate scale,
//   uniform scale, explicit burst trigger, local-vs-world space toggle, stretched billboard).
// - Prepares one read-only snapshot per committed step for zero-recomputation multi-camera reuse
//   and strict zero-step redraw invariance.
// - Exposes honest per-instance execution telemetry and leak-free device-generation reset cleanup.
class LiveVfxMultiNodeInstance {
public:
    LiveVfxMultiNodeInstance() noexcept = default;
    ~LiveVfxMultiNodeInstance() { Shutdown(); }
    LiveVfxMultiNodeInstance(const LiveVfxMultiNodeInstance&) = delete;
    LiveVfxMultiNodeInstance& operator=(const LiveVfxMultiNodeInstance&) = delete;
    LiveVfxMultiNodeInstance(LiveVfxMultiNodeInstance&&) noexcept = default;
    LiveVfxMultiNodeInstance& operator=(LiveVfxMultiNodeInstance&&) noexcept = default;

    [[nodiscard]] Result<void> Start(AllocatorContext allocator, const LiveVfxMultiNodeStartDesc& desc,
                                     const LiveVfxBackend& backend, Renderer2D& renderer) noexcept {
        Shutdown();
        if (!allocator.IsValid() || !desc.plan.IsValid() || desc.worldKey == 0u || desc.instanceId == 0u ||
            desc.playGeneration == 0u || !desc.initialSocket.IsFinite()) {
            return Error{ErrorCode::InvalidArgument, StringView("LiveVfx.MultiNode"),
                         StringView("invalid multi-node start args"), 0u};
        }
        const vfx::Nef1Plan& plan = *desc.plan.Get();
        const auto optCheck = desc.playOptions.Validate(plan, desc.initialSocket.position);
        if (optCheck.IsErr()) {
            return optCheck;
        }
        if (plan.Nodes().Size() == 0u || plan.Nodes().Size() > vfx::kNef1MaxNodes) {
            return Error{ErrorCode::InvalidArgument, StringView("LiveVfx.MultiNode"),
                         StringView("node count out of range"), 0u};
        }
        for (size_t i = 0u; i < desc.nodeConfigs.Size(); ++i) {
            const LiveVfxNodeBridgeConfig& cfg = desc.nodeConfigs[i];
            if (cfg.nodeRow >= plan.Nodes().Size() || !cfg.IsValid()) {
                return Error{ErrorCode::InvalidArgument, StringView("LiveVfx.MultiNode"),
                             StringView("invalid node bridge config"), static_cast<uint32_t>(i)};
            }
        }

        vfx::Nef1SimMode resolvedMode = desc.requestedMode;
        const auto authoredMode = static_cast<vfx::Nef1SimMode>(plan.Header().mode);
        if (resolvedMode == vfx::Nef1SimMode::Auto) {
            resolvedMode = authoredMode;
        } else if (authoredMode != vfx::Nef1SimMode::Auto && resolvedMode != authoredMode) {
            return Error{ErrorCode::UnsupportedPlatform, StringView("LiveVfx.MultiNode"),
                         StringView("conflicting simulation policies"), 0u};
        }

        m_allocator = allocator;
        m_plan = desc.plan;
        m_worldKey = desc.worldKey;
        m_instanceId = desc.instanceId;
        m_playGeneration = desc.playGeneration;
        m_deviceGeneration = renderer.DeviceGeneration();
        m_requestedMode = resolvedMode;
        m_vfxCaps = desc.vfxCaps;
        m_analyticCaps = desc.analyticCaps;
        m_computeEnabled = desc.computeEnabled;
        m_playOptions = desc.playOptions;
        m_socket = desc.initialSocket;
        m_initialOrigin = desc.initialSocket.position;
        m_clock = {};
        m_clock.stepHz = plan.Header().stepHz;
        m_nodeCount = static_cast<uint32_t>(plan.Nodes().Size());
        m_fallbackReason = VfxFallbackReason::None;

        for (uint32_t nr = 0u; nr < vfx::kNef1MaxNodes; ++nr) {
            m_nodePaths[nr] = VfxExecutionPath::Cpu;
            m_nodeConfigs[nr] = LiveVfxNodeBridgeConfig{};
            m_nodeConfigs[nr].nodeRow = nr;
            m_nodeRateAccum[nr] = 0.0;
            m_gpuNodes[nr].Detach();
        }
        for (size_t i = 0u; i < desc.nodeConfigs.Size(); ++i) {
            m_nodeConfigs[desc.nodeConfigs[i].nodeRow] = desc.nodeConfigs[i];
        }

        // Route every node honestly: ComputeGpu (LiveGpuBurst) / AnalyticGpu / Cpu.
        // ForceGpu NEVER silently falls back to CPU.
        bool anyCpuNode = false;
        uint32_t gpuStartedCount = 0u;
        uint32_t analyticCount = 0u;
        VfxFallbackReason firstFallback = VfxFallbackReason::None;
        auto recordFallback = [&](VfxFallbackReason r) noexcept {
            if (firstFallback == VfxFallbackReason::None && r != VfxFallbackReason::None) {
                firstFallback = r;
            }
        };

        vfx::VfxInjectedCapabilities gpuProbeCaps = desc.vfxCaps;
        gpuProbeCaps.computePathVerified = desc.computeEnabled && backend.IsBound();
        gpuProbeCaps.computeDirectDrawAvailable = desc.computeEnabled && backend.IsBound();
        gpuProbeCaps.computeHistoryPageAvailable = desc.computeEnabled && backend.IsBound() && backend.supportsTimedTrail;
        gpuProbeCaps.computeReadbackReceiptAvailable = desc.computeEnabled && backend.IsBound();

        const vfx::VfxPlanSelectionResult planSel = vfx::SelectExecutionPlan(plan, resolvedMode, gpuProbeCaps);

        for (uint32_t nr = 0u; nr < m_nodeCount; ++nr) {
            const vfx::Nef1NodeRow& node = plan.Nodes()[nr];
            const bool hasDeathEdges = node.deathEdges.count != 0u;
            bool hasTrailOutput = false;
            bool hasComputeVariant = false;
            bool hasAnalyticVariant = false;
            for (uint32_t oi = 0u; oi < node.outputs.count; ++oi) {
                const uint32_t outRow = node.outputs.first + oi;
                if (outRow < plan.Outputs().Size()) {
                    const auto& out = plan.Outputs()[outRow];
                    if (out.kind == static_cast<uint8_t>(vfx::Nef1OutputKind::Trail)) {
                        hasTrailOutput = true;
                    }
                    if ((out.bundledCandidates & vfx::Nef1Path_Compute) != 0u) {
                        hasComputeVariant = true;
                    }
                    if ((out.bundledCandidates & vfx::Nef1Path_Analytic) != 0u) {
                        hasAnalyticVariant = true;
                    }
                }
            }

            if (resolvedMode == vfx::Nef1SimMode::CpuOnly) {
                m_nodePaths[nr] = VfxExecutionPath::Cpu;
                anyCpuNode = true;
                recordFallback(VfxFallbackReason::AuthoredCpuOnly);
                continue;
            }

            // 1. Check verified Analytic GPU path when group selection chose AnalyticGpu and node is stateless.
            const bool groupChoseAnalytic =
                planSel.supported && node.groupRow < planSel.groupCount &&
                planSel.groups[node.groupRow].selectedPath == vfx::VfxSelectedPath::AnalyticGpu;
            const bool analyticEligible =
                groupChoseAnalytic && desc.vfxCaps.analyticPathVerified && !hasTrailOutput && !hasDeathEdges &&
                !(node.speedLimit > 0.0f) && hasAnalyticVariant && desc.analyticCaps.maxVertexTextureUnits > 0u &&
                desc.analyticCaps.supportsIntegerVertexAttributes && desc.analyticCaps.r32FloatSampleable &&
                !desc.analyticCaps.deviceLost;
            if (analyticEligible) {
                m_nodePaths[nr] = VfxExecutionPath::AnalyticGpu;
                ++analyticCount;
                // Keep CPU mirror initialized only if needed for fallback/snapshot parity.
                anyCpuNode = true;
                continue;
            }

            // 2. Try verified Compute GPU live image path for eligible single-burst/timed-trail nodes.
            if (!desc.computeEnabled) {
                recordFallback(VfxFallbackReason::ComputeDisabled);
            } else if (!backend.IsBound()) {
                recordFallback(VfxFallbackReason::BackendUnbound);
            } else if (!hasComputeVariant) {
                recordFallback(VfxFallbackReason::MissingShaderVariant);
            } else {
                const auto started = m_gpuNodes[nr].StartNode(plan, nr, backend, renderer, m_worldKey, m_instanceId,
                                                              m_playGeneration, m_socket.position, desc.playOptions);
                if (started.IsOk()) {
                    m_nodePaths[nr] = VfxExecutionPath::ComputeGpu;
                    ++gpuStartedCount;
                    continue;
                }
                if (started.Code() != ErrorCode::UnsupportedPlatform) {
                    Shutdown();
                    return started;
                }
                recordFallback(VfxFallbackReason::UnsupportedAssetShape);
            }

            // 3. ForceGpu fails closed: zero silent CPU fallback!
            if (resolvedMode == vfx::Nef1SimMode::ForceGpu) {
                Shutdown();
                return Error{ErrorCode::UnsupportedPlatform, StringView("LiveVfx.MultiNode"),
                             StringView("ForceGpu rejected: required GPU node unavailable"), nr};
            }

            m_nodePaths[nr] = VfxExecutionPath::Cpu;
            anyCpuNode = true;
        }

        // Initialize CPU runtime when any node runs on CPU (or mirrors AnalyticGpu).
        if (anyCpuNode) {
            const auto cpuInit = m_cpuInstance.Initialize(allocator, m_plan, m_worldKey, m_instanceId,
                                                          m_playGeneration, vfx::Nef1SimMode::CpuOnly, desc.vfxCaps,
                                                          m_socket.position, 0u, desc.playOptions);
            if (cpuInit.IsErr()) {
                Shutdown();
                return cpuInit;
            }
            if (m_deviceGeneration > 1u) {
                const auto syncEpoch = m_cpuInstance.RebindLiveCpuDevice(desc.vfxCaps, m_deviceGeneration);
                if (syncEpoch.IsErr()) {
                    Shutdown();
                    return syncEpoch;
                }
            }
        }

        // Preallocate extraction, prepared-frame, and dynamic particle storage cleanly.
        m_cpuScratch.views = Array<vfx::VfxOutputExtractionView>(allocator);
        m_cpuScratch.quads = Array<vfx::VfxQuadInstanceCpu>(allocator);
        m_cpuScratch.trailPoints = Array<vfx::VfxTrailPointCpu>(allocator);
        m_prepared.quads = Array<PreparedQuad>(allocator);
        m_prepared.trailVertices = Array<render::Vertex2D>(allocator);
        m_prepared.trailIndices = Array<uint16_t>(allocator);
        m_prepared.trailMeshes = Array<PreparedTrailMesh>(allocator);
        m_dynamicParticles = Array<DynamicParticle>(allocator);

        size_t totalQuads = desc.dynamicParticleCapacity;
        size_t totalTrailPoints = 0u;
        for (const auto& out : plan.Outputs()) {
            const auto& nd = plan.Nodes()[out.nodeRow];
            if (out.kind == static_cast<uint8_t>(vfx::Nef1OutputKind::Trail) && out.historyRow >= 0 &&
                static_cast<size_t>(out.historyRow) < plan.Histories().Size()) {
                totalTrailPoints += plan.Histories()[static_cast<size_t>(out.historyRow)].capacity;
            } else {
                totalQuads += nd.maxParticles;
            }
        }
        const size_t trailVertsCap = totalTrailPoints * 2u;
        const size_t trailIdxCap = totalTrailPoints > 1u ? (totalTrailPoints - 1u) * 6u : 6u;
        if (!m_cpuScratch.views.Reserve(plan.Outputs().Size() + 1u) ||
            (totalQuads > 0u && (!m_cpuScratch.quads.Reserve(totalQuads) || !m_prepared.quads.Reserve(totalQuads))) ||
            (totalTrailPoints > 0u && !m_cpuScratch.trailPoints.Reserve(totalTrailPoints)) ||
            (trailVertsCap > 0u && !m_prepared.trailVertices.Reserve(trailVertsCap)) ||
            (trailIdxCap > 0u && !m_prepared.trailIndices.Reserve(trailIdxCap)) ||
            !m_prepared.trailMeshes.Reserve(plan.Outputs().Size() + 1u) ||
            (desc.dynamicParticleCapacity > 0u && !m_dynamicParticles.Reserve(desc.dynamicParticleCapacity))) {
            Shutdown();
            return Error{ErrorCode::OutOfMemory, StringView("LiveVfx.MultiNode"),
                         StringView("OOM reserving multi-node scratch buffers"), 0u};
        }

        m_dynamicCapacity = desc.dynamicParticleCapacity;
        m_fallbackReason = (gpuStartedCount == m_nodeCount || analyticCount == m_nodeCount)
                               ? VfxFallbackReason::None
                               : firstFallback;
        m_committedOverrides = OverrideBundle{};
        m_stagedOverrides = OverrideBundle{};
        m_hasStagedOverrides = false;
        m_overrideRevision = 1u;
        m_committedStep = 0u;
        m_gpuDispatchesThisStep = gpuStartedCount;
        m_totalGpuDispatches = gpuStartedCount;
        m_attachedGpuCount = 0u;
        for (uint32_t i = 0u; i < kMaxAttachedGpuNodes; ++i) {
            m_attachedGpuNodes[i].Detach();
            m_attachedGpuLocal[i] = false;
        }
        m_dynamicAcceptedSpawns = 0u;
        m_dynamicDroppedSpawns = 0u;
        m_deviceLost = false;
        m_emitting = true;
        m_initialized = true;
        m_prepared.valid = false;
        return Result<void>::Success();
    }

    // Attaches a cooked GPU live-image NEF1 sub-plan onto this multi-node instance under the exact
    // same (worldKey, instanceId, playGeneration), enabling heterogeneous Quad + Stretched + Trail + GPU Image.
    [[nodiscard]] Result<void> AttachGpuLiveNode(Shared<vfx::Nef1Plan> gpuSubPlan, const LiveVfxBackend& backend,
                                                 Renderer2D& renderer, bool authoredLocalSpace = false,
                                                 vfx::VfxPlayOptions options = {}) noexcept {
        if (!m_initialized) {
            return Error{ErrorCode::InvalidState, StringView("LiveVfx.MultiNode"), StringView("uninitialized"), 0u};
        }
        if (m_deviceLost || renderer.IsDeviceLost() || renderer.DeviceGeneration() != m_deviceGeneration) {
            return Error{ErrorCode::DeviceLost, StringView("LiveVfx.MultiNode"),
                         StringView("device mismatch attaching GPU live node"), 0u};
        }
        if (!gpuSubPlan.IsValid() || !backend.IsBound()) {
            return Error{ErrorCode::InvalidArgument, StringView("LiveVfx.MultiNode"),
                         StringView("missing GPU sub-plan or unbound backend"), 0u};
        }
        if (m_attachedGpuCount >= kMaxAttachedGpuNodes) {
            return Error{ErrorCode::OutOfCapacity, StringView("LiveVfx.MultiNode"),
                         StringView("attached GPU live node capacity reached"), 0u};
        }
        const uint32_t slot = m_attachedGpuCount;
        const auto started = m_attachedGpuNodes[slot].Start(*gpuSubPlan.Get(), backend, renderer, m_worldKey,
                                                            m_instanceId, m_playGeneration, m_socket.position, options);
        if (started.IsErr()) {
            return started;
        }
        m_attachedGpuLocal[slot] = authoredLocalSpace;
        ++m_attachedGpuCount;
        ++m_gpuDispatchesThisStep;
        ++m_totalGpuDispatches;
        m_prepared.valid = false;
        return Result<void>::Success();
    }

    void Shutdown() noexcept {
        for (uint32_t nr = 0u; nr < vfx::kNef1MaxNodes; ++nr) {
            m_gpuNodes[nr].Detach();
        }
        for (uint32_t i = 0u; i < kMaxAttachedGpuNodes; ++i) {
            m_attachedGpuNodes[i].Detach();
            m_attachedGpuLocal[i] = false;
        }
        m_attachedGpuCount = 0u;
        if (m_cpuInstance.IsInitialized()) {
            m_cpuInstance.Cancel();
        }
        m_dynamicParticles.Clear();
        m_prepared.Clear();
        m_prepared.valid = false;
        m_hasStagedOverrides = false;
        m_emitting = false;
        m_initialized = false;
    }

    // ========================================================================
    // Socket / Anchor Transform & Dynamic Space
    // ========================================================================

    [[nodiscard]] Result<void> SetSocketTransform(const LiveVfxSocketTransform& socket) noexcept {
        if (!m_initialized) {
            return Error{ErrorCode::InvalidState, StringView("LiveVfx.MultiNode"),
                         StringView("instance not initialized"), 0u};
        }
        if (!socket.IsFinite()) {
            return Error{ErrorCode::InvalidArgument, StringView("LiveVfx.MultiNode"),
                         StringView("non-finite socket transform"), 0u};
        }
        m_socket = socket;
        // Updating socket transform invalidates prepared output only if any active node uses local space.
        if (AnyNodeEffectivelyLocal()) {
            m_prepared.valid = false;
        }
        return Result<void>::Success();
    }

    [[nodiscard]] const LiveVfxSocketTransform& SocketTransform() const noexcept { return m_socket; }

    // ========================================================================
    // Transactional Dynamic Runtime Parameter Overrides (Stage -> Commit / Rollback)
    // ========================================================================

    [[nodiscard]] Result<void> StageTint(uint32_t tintColorRGBA) noexcept {
        if (!m_initialized) {
            return Error{ErrorCode::InvalidState, StringView("LiveVfx.MultiNode"), StringView("uninitialized"), 0u};
        }
        EnsureStagedInitialized();
        m_stagedOverrides.tintColorRGBA = tintColorRGBA;
        return Result<void>::Success();
    }

    [[nodiscard]] Result<void> StageEmissionRateScale(float emissionRateScale) noexcept {
        if (!m_initialized) {
            return Error{ErrorCode::InvalidState, StringView("LiveVfx.MultiNode"), StringView("uninitialized"), 0u};
        }
        if (!isfinite(emissionRateScale) || emissionRateScale < 0.0f) {
            return Error{ErrorCode::InvalidArgument, StringView("LiveVfx.MultiNode"),
                         StringView("invalid emissionRateScale"), 0u};
        }
        EnsureStagedInitialized();
        m_stagedOverrides.emissionRateScale = emissionRateScale;
        return Result<void>::Success();
    }

    [[nodiscard]] Result<void> StageUniformScale(float uniformScale) noexcept {
        if (!m_initialized) {
            return Error{ErrorCode::InvalidState, StringView("LiveVfx.MultiNode"), StringView("uninitialized"), 0u};
        }
        if (!isfinite(uniformScale) || uniformScale <= 0.0f) {
            return Error{ErrorCode::InvalidArgument, StringView("LiveVfx.MultiNode"),
                         StringView("invalid uniformScale"), 0u};
        }
        EnsureStagedInitialized();
        m_stagedOverrides.uniformScale = uniformScale;
        return Result<void>::Success();
    }

    [[nodiscard]] Result<void> StageExplicitBurst(uint32_t burstCount, uint32_t targetNodeRow = UINT32_MAX) noexcept {
        if (!m_initialized) {
            return Error{ErrorCode::InvalidState, StringView("LiveVfx.MultiNode"), StringView("uninitialized"), 0u};
        }
        if (burstCount == 0u || (targetNodeRow != UINT32_MAX && targetNodeRow >= m_nodeCount)) {
            return Error{ErrorCode::InvalidArgument, StringView("LiveVfx.MultiNode"),
                         StringView("invalid explicit burst request"), 0u};
        }
        EnsureStagedInitialized();
        if (burstCount > UINT32_MAX - m_stagedOverrides.pendingBurstCount) {
            return Error{ErrorCode::Overflow, StringView("LiveVfx.MultiNode"),
                         StringView("explicit burst count overflow"), 0u};
        }
        m_stagedOverrides.pendingBurstCount += burstCount;
        m_stagedOverrides.burstNodeRow = targetNodeRow;
        return Result<void>::Success();
    }

    [[nodiscard]] Result<void> StageSimSpace(VfxSimSpaceOverride simSpace) noexcept {
        if (!m_initialized) {
            return Error{ErrorCode::InvalidState, StringView("LiveVfx.MultiNode"), StringView("uninitialized"), 0u};
        }
        if (simSpace != VfxSimSpaceOverride::Authored && simSpace != VfxSimSpaceOverride::ForceLocal &&
            simSpace != VfxSimSpaceOverride::ForceWorld) {
            return Error{ErrorCode::InvalidArgument, StringView("LiveVfx.MultiNode"),
                         StringView("invalid simSpace override"), 0u};
        }
        EnsureStagedInitialized();
        m_stagedOverrides.simSpace = simSpace;
        return Result<void>::Success();
    }

    [[nodiscard]] Result<void> StageStretchedBillboard(uint32_t nodeRow,
                                                       const VfxStretchedBillboardParams& params) noexcept {
        if (!m_initialized) {
            return Error{ErrorCode::InvalidState, StringView("LiveVfx.MultiNode"), StringView("uninitialized"), 0u};
        }
        if (nodeRow >= m_nodeCount || !params.IsValid()) {
            return Error{ErrorCode::InvalidArgument, StringView("LiveVfx.MultiNode"),
                         StringView("invalid stretched billboard params"), nodeRow};
        }
        EnsureStagedInitialized();
        m_stagedOverrides.stretchOverrides[nodeRow] = params;
        m_stagedOverrides.hasStretchOverride[nodeRow] = true;
        return Result<void>::Success();
    }

    [[nodiscard]] Result<void> CommitOverrides() noexcept {
        if (!m_initialized) {
            return Error{ErrorCode::InvalidState, StringView("LiveVfx.MultiNode"), StringView("uninitialized"), 0u};
        }
        if (!m_hasStagedOverrides) {
            return Result<void>::Success();
        }
        // Convert existing dynamic particles cleanly if simulation space toggled between Local and World.
        const VfxSimSpaceOverride prevSpace = m_committedOverrides.simSpace;
        const VfxSimSpaceOverride nextSpace = m_stagedOverrides.simSpace;
        if (prevSpace != nextSpace) {
            for (size_t i = 0u; i < m_dynamicParticles.Size(); ++i) {
                DynamicParticle& p = m_dynamicParticles.Data()[i];
                const bool wasLocal = ResolveNodeLocalSpace(p.nodeRow, prevSpace);
                const bool nowLocal = ResolveNodeLocalSpace(p.nodeRow, nextSpace);
                if (wasLocal != nowLocal) {
                    if (wasLocal && !nowLocal) {
                        p.pos = m_socket.TransformPoint(p.pos);
                        p.vel = m_socket.TransformVector(p.vel);
                    } else {
                        p.pos = m_socket.InverseTransformPoint(p.pos);
                    }
                }
            }
        }
        m_committedOverrides = m_stagedOverrides;
        m_hasStagedOverrides = false;
        ++m_overrideRevision;
        m_prepared.valid = false;
        return Result<void>::Success();
    }

    void RollbackOverrides() noexcept {
        m_hasStagedOverrides = false;
        m_stagedOverrides = m_committedOverrides;
    }

    [[nodiscard]] bool HasStagedOverrides() const noexcept { return m_hasStagedOverrides; }
    [[nodiscard]] uint64_t OverrideRevision() const noexcept { return m_overrideRevision; }
    [[nodiscard]] uint32_t CommittedTintRGBA() const noexcept { return m_committedOverrides.tintColorRGBA; }
    [[nodiscard]] float CommittedEmissionRateScale() const noexcept { return m_committedOverrides.emissionRateScale; }
    [[nodiscard]] float CommittedUniformScale() const noexcept { return m_committedOverrides.uniformScale; }
    [[nodiscard]] VfxSimSpaceOverride CommittedSimSpace() const noexcept { return m_committedOverrides.simSpace; }
    [[nodiscard]] uint32_t PendingExplicitBurstCount() const noexcept { return m_committedOverrides.pendingBurstCount; }

    void StopEmission() noexcept {
        m_emitting = false;
        if (m_cpuInstance.IsInitialized()) {
            m_cpuInstance.StopEmission();
        }
        for (uint32_t nr = 0u; nr < m_nodeCount; ++nr) {
            if (m_gpuNodes[nr].Active()) {
                m_gpuNodes[nr].StopEmission();
            }
        }
        for (uint32_t i = 0u; i < m_attachedGpuCount; ++i) {
            if (m_attachedGpuNodes[i].Active()) {
                m_attachedGpuNodes[i].StopEmission();
            }
        }
    }

    // ========================================================================
    // Deterministic Stepping & Zero-Step Redraw Invariance
    // ========================================================================

    [[nodiscard]] Result<uint32_t> AdvanceDt(uint64_t dtNs) noexcept {
        if (!m_initialized) {
            return Error{ErrorCode::InvalidState, StringView("LiveVfx.MultiNode"), StringView("uninitialized"), 0u};
        }
        if (dtNs == 0u) {
            // Strict zero-step redraw invariance: zero state mutation, zero burst consumption.
            return Result<uint32_t>::Success(0u);
        }
        uint32_t steps = 0u;
        uint64_t nextPending = 0u;
        if (!m_clock.Plan(dtNs, steps, nextPending)) {
            return Error{ErrorCode::Overflow, StringView("LiveVfx.MultiNode"), StringView("clock step overflow"), 0u};
        }
        if (steps == 0u) {
            m_clock.pending = nextPending;
            return Result<uint32_t>::Success(0u);
        }
        const auto res = AdvanceSteps(steps);
        if (res.IsErr()) {
            return res.GetError();
        }
        m_clock.pending = nextPending;
        return Result<uint32_t>::Success(steps);
    }

    [[nodiscard]] Result<void> AdvanceSteps(uint32_t steps) noexcept {
        if (!m_initialized) {
            return Error{ErrorCode::InvalidState, StringView("LiveVfx.MultiNode"), StringView("uninitialized"), 0u};
        }
        if (steps == 0u) {
            // Strict zero-step no-op: preserves prepared frame, bursts, RNG, and GPU step.
            return Result<void>::Success();
        }
        const float dtStep = 1.0f / static_cast<float>(m_clock.stepHz > 0u ? m_clock.stepHz : 60u);

        // Advance CPU multi-node simulation (providing current socket position as step anchor).
        if (m_cpuInstance.IsInitialized()) {
            FixedArray<Vec2, 16u> anchors{};
            uint32_t remaining = steps;
            while (remaining > 0u) {
                const uint32_t chunk = remaining > 16u ? 16u : remaining;
                for (uint32_t i = 0u; i < chunk; ++i) {
                    anchors[i] = m_socket.position;
                }
                const auto adv = m_cpuInstance.AdvanceSteps(chunk, Span<const Vec2>(anchors.Data(), chunk));
                if (adv.IsErr()) {
                    return adv;
                }
                remaining -= chunk;
            }
        }

        // Advance GPU live nodes & track local/world origin.
        for (uint32_t nr = 0u; nr < m_nodeCount; ++nr) {
            if (!m_gpuNodes[nr].Active()) {
                continue;
            }
            if (ResolveNodeLocalSpace(nr, m_committedOverrides.simSpace)) {
                m_gpuNodes[nr].SetOrigin(m_socket.position);
            }
            m_gpuNodes[nr].Advance(steps);
        }
        for (uint32_t i = 0u; i < m_attachedGpuCount; ++i) {
            if (!m_attachedGpuNodes[i].Active()) {
                continue;
            }
            if (ResolveAttachedGpuLocalSpace(i, m_committedOverrides.simSpace)) {
                m_attachedGpuNodes[i].SetOrigin(m_socket.position);
            }
            m_attachedGpuNodes[i].Advance(steps);
        }

        // Advance dynamic runtime-override particles (emissionRateScale + committed explicit bursts).
        for (uint32_t s = 0u; s < steps; ++s) {
            StepDynamicParticles(dtStep);
        }

        m_committedStep += steps;
        m_gpuDispatchesThisStep = 0u;
        m_prepared.valid = false;
        return Result<void>::Success();
    }

    // ========================================================================
    // Primary Preparation & Strictly Read-Only Multi-Camera Reuse
    // ========================================================================

    [[nodiscard]] Result<void> PrepareFrame(const LiveVfxBackend& backend, Renderer2D& renderer) noexcept {
        if (!m_initialized) {
            return Error{ErrorCode::InvalidState, StringView("LiveVfx.MultiNode"), StringView("uninitialized"), 0u};
        }
        if (m_deviceLost || renderer.IsDeviceLost() || renderer.DeviceGeneration() != m_deviceGeneration) {
            return Error{ErrorCode::DeviceLost, StringView("LiveVfx.MultiNode"),
                         StringView("device lost or generation mismatch before VFX prepare"), 0u};
        }
        const uint64_t sockHash = ComputeSocketHash();
        if (m_prepared.valid && m_prepared.worldKey == m_worldKey && m_prepared.instanceId == m_instanceId &&
            m_prepared.playGeneration == m_playGeneration && m_prepared.deviceGeneration == m_deviceGeneration &&
            m_prepared.committedStep == m_committedStep && m_prepared.overrideRevision == m_overrideRevision &&
            m_prepared.socketHash == sockHash) {
            // Already prepared for this exact (step, deviceGeneration, overrideRevision, socket): strict no-op!
            return Result<void>::Success();
        }

        // 1. Prepare active GPU live image nodes (at most once per committed step).
        uint32_t stepDispatches = 0u;
        for (uint32_t nr = 0u; nr < m_nodeCount; ++nr) {
            if (m_nodePaths[nr] != VfxExecutionPath::ComputeGpu || !m_gpuNodes[nr].Active()) {
                continue;
            }
            if (ResolveNodeLocalSpace(nr, m_committedOverrides.simSpace)) {
                m_gpuNodes[nr].SetOrigin(m_socket.position);
            }
            const bool alreadyReady =
                m_gpuNodes[nr].IsBoundToBackend() && m_gpuNodes[nr].PreparedTexture().IsValid() &&
                m_gpuNodes[nr].LastCommittedStep() == m_gpuNodes[nr].CurrentStep() &&
                m_gpuNodes[nr].DeviceGeneration() == m_deviceGeneration;
            const auto ready = m_gpuNodes[nr].PrepareImage(backend);
            if (ready.IsErr()) {
                return ready;
            }
            if (!alreadyReady) {
                ++stepDispatches;
            }
        }
        for (uint32_t i = 0u; i < m_attachedGpuCount; ++i) {
            if (!m_attachedGpuNodes[i].Active()) {
                continue;
            }
            if (ResolveAttachedGpuLocalSpace(i, m_committedOverrides.simSpace)) {
                m_attachedGpuNodes[i].SetOrigin(m_socket.position);
            }
            const bool alreadyReady =
                m_attachedGpuNodes[i].IsBoundToBackend() && m_attachedGpuNodes[i].PreparedTexture().IsValid() &&
                m_attachedGpuNodes[i].LastCommittedStep() == m_attachedGpuNodes[i].CurrentStep() &&
                m_attachedGpuNodes[i].DeviceGeneration() == m_deviceGeneration;
            const auto ready = m_attachedGpuNodes[i].PrepareImage(backend);
            if (ready.IsErr()) {
                return ready;
            }
            if (!alreadyReady) {
                ++stepDispatches;
            }
        }
        m_gpuDispatchesThisStep += stepDispatches;
        m_totalGpuDispatches += stepDispatches;

        // 2. Build immutable read-only prepared frame for CPU quads, stretched billboards, and pre-tessellated trails.
        m_prepared.Clear();
        const float uScale = m_committedOverrides.uniformScale;
        const uint32_t tintRgba = m_committedOverrides.tintColorRGBA;

        if (m_cpuInstance.IsInitialized()) {
            m_cpuScratch.Clear();
            const vfx::VfxViewportClipRect fullClip{};
            const auto ex = m_cpuInstance.ExtractReadOnly(1u, 1u, m_deviceGeneration, fullClip, false, m_cpuScratch);
            if (ex.IsErr()) {
                return ex;
            }
            const vfx::Nef1Plan& plan = *m_plan.Get();
            const Span<const vfx::VfxQuadInstanceCpu> cpuQuads = m_cpuScratch.quads.AsSpan();
            const Span<const vfx::VfxTrailPointCpu> cpuTrailPts = m_cpuScratch.trailPoints.AsSpan();

            for (size_t vi = 0u; vi < m_cpuScratch.views.Size(); ++vi) {
                const vfx::VfxOutputExtractionView& view = m_cpuScratch.views.Data()[vi];
                if (view.kind == vfx::VfxOutputViewKind::Empty) {
                    continue;
                }
                const uint32_t nr = view.key.nodeRow;
                if (nr >= m_nodeCount || m_nodePaths[nr] == VfxExecutionPath::ComputeGpu) {
                    continue; // Avoid double-rendering nodes owned by ComputeGpu live images.
                }
                const bool authoredLocal =
                    plan.Nodes()[nr].space == static_cast<uint8_t>(vfx::Nef1SpaceKind::Local);
                const bool effectiveLocal = ResolveNodeLocalSpace(nr, m_committedOverrides.simSpace);
                const VfxStretchedBillboardParams stretch = EffectiveStretchForNode(nr);

                if (view.kind == vfx::VfxOutputViewKind::CpuQuad) {
                    const Span<const vfx::VfxCpuParticle> liveParticles = m_cpuInstance.NodeParticles(nr);
                    for (uint32_t q = 0u; q < view.elementCount; ++q) {
                        const vfx::VfxQuadInstanceCpu& src = cpuQuads[view.firstElement + q];
                        Vec2 pos = src.worldPos;
                        float rot = src.rotationRad;
                        Vec2 sz(src.size.x * uScale, src.size.y * uScale);
                        if (effectiveLocal && !authoredLocal) {
                            const Vec2 rel(pos.x - m_initialOrigin.x, pos.y - m_initialOrigin.y);
                            pos = m_socket.TransformPoint(Vec2(rel.x * uScale, rel.y * uScale));
                            rot += m_socket.rotationRad;
                            sz.x *= m_socket.scale.x;
                            sz.y *= m_socket.scale.y;
                        } else if (effectiveLocal && authoredLocal) {
                            const Vec2 rel(pos.x - m_socket.position.x, pos.y - m_socket.position.y);
                            pos = m_socket.TransformPoint(Vec2(rel.x * uScale, rel.y * uScale));
                            rot += m_socket.rotationRad;
                            sz.x *= m_socket.scale.x;
                            sz.y *= m_socket.scale.y;
                        }

                        bool stretched = false;
                        if (stretch.mode == VfxQuadAlignmentMode::VelocityStretched) {
                            Vec2 vel(plan.Nodes()[nr].velX, plan.Nodes()[nr].velY);
                            if (q < liveParticles.Size()) {
                                vel = liveParticles[q].vel;
                            }
                            if (effectiveLocal) {
                                vel = m_socket.TransformVector(vel);
                            }
                            const float speed = sqrtf(vel.x * vel.x + vel.y * vel.y);
                            if (isfinite(speed) && speed > stretch.minSpeedThreshold) {
                                const float baseLen = fabsf(sz.x);
                                float targetLen = baseLen * stretch.lengthScale + speed * stretch.velocityStretchScale;
                                const float minLen = baseLen * stretch.minStretchRatio;
                                const float maxLen = baseLen * stretch.maxStretchRatio;
                                if (targetLen < minLen) targetLen = minLen;
                                if (targetLen > maxLen) targetLen = maxLen;
                                sz.x = targetLen;
                                rot = atan2f(vel.y, vel.x);
                                stretched = true;
                            }
                        }

                        PreparedQuad pq{};
                        pq.nodeRow = static_cast<uint16_t>(nr);
                        pq.pos = pos;
                        pq.size = sz;
                        pq.rotationRad = rot;
                        pq.colorRGBA = MultiplyVfxTintRGBA8(src.straightRgba, tintRgba);
                        pq.localOrder = src.localOrder;
                        pq.isStretched = stretched;
                        const float halfExtent = 0.5f * hypotf(sz.x, sz.y);
                        pq.boundsMin = Vec2(pos.x - halfExtent, pos.y - halfExtent);
                        pq.boundsMax = Vec2(pos.x + halfExtent, pos.y + halfExtent);
                        if (!TryAppendPreparedQuad(pq)) {
                            return Error{ErrorCode::OutOfMemory, StringView("LiveVfx.MultiNode"),
                                         StringView("OOM appending prepared quad"), nr};
                        }
                    }
                } else if (view.kind == vfx::VfxOutputViewKind::CpuTrail && view.elementCount >= 2u) {
                    const size_t ptCount = view.elementCount;
                    if (view.firstElement > cpuTrailPts.Size() || ptCount > cpuTrailPts.Size() - view.firstElement) {
                        return Error{ErrorCode::InvalidState, StringView("LiveVfx.MultiNode"),
                                     StringView("invalid trail view span"), nr};
                    }
                    const auto res = BuildPreparedTrailMesh(
                        Span<const vfx::VfxTrailPointCpu>(cpuTrailPts.Data() + view.firstElement, ptCount),
                        static_cast<uint16_t>(nr), view.key.localOrder, authoredLocal, effectiveLocal, tintRgba,
                        uScale);
                    if (res.IsErr()) {
                        return res;
                    }
                }
            }
        }

        // 3. Emit dynamic runtime-override particles (rate-scaled + explicit burst) into prepared quads.
        for (size_t i = 0u; i < m_dynamicParticles.Size(); ++i) {
            const DynamicParticle& dp = m_dynamicParticles.Data()[i];
            const bool effectiveLocal = ResolveNodeLocalSpace(dp.nodeRow, m_committedOverrides.simSpace);
            const VfxStretchedBillboardParams stretch = EffectiveStretchForNode(dp.nodeRow);
            Vec2 pos = dp.pos;
            Vec2 sz(dp.size.x * uScale, dp.size.y * uScale);
            float rot = 0.0f;
            Vec2 vel = dp.vel;
            if (effectiveLocal) {
                pos = m_socket.TransformPoint(Vec2(dp.pos.x * uScale, dp.pos.y * uScale));
                vel = m_socket.TransformVector(dp.vel);
                rot = m_socket.rotationRad;
                sz.x *= m_socket.scale.x;
                sz.y *= m_socket.scale.y;
            }
            bool stretched = false;
            if (stretch.mode == VfxQuadAlignmentMode::VelocityStretched) {
                const float speed = sqrtf(vel.x * vel.x + vel.y * vel.y);
                if (isfinite(speed) && speed > stretch.minSpeedThreshold) {
                    const float baseLen = fabsf(sz.x);
                    float targetLen = baseLen * stretch.lengthScale + speed * stretch.velocityStretchScale;
                    const float minLen = baseLen * stretch.minStretchRatio;
                    const float maxLen = baseLen * stretch.maxStretchRatio;
                    if (targetLen < minLen) targetLen = minLen;
                    if (targetLen > maxLen) targetLen = maxLen;
                    sz.x = targetLen;
                    rot = atan2f(vel.y, vel.x);
                    stretched = true;
                }
            }
            PreparedQuad pq{};
            pq.nodeRow = static_cast<uint16_t>(dp.nodeRow);
            pq.pos = pos;
            pq.size = sz;
            pq.rotationRad = rot;
            pq.colorRGBA = MultiplyVfxTintRGBA8(dp.colorRGBA, tintRgba);
            pq.localOrder = dp.localOrder;
            pq.isStretched = stretched;
            const float halfExtent = 0.5f * hypotf(sz.x, sz.y);
            pq.boundsMin = Vec2(pos.x - halfExtent, pos.y - halfExtent);
            pq.boundsMax = Vec2(pos.x + halfExtent, pos.y + halfExtent);
            if (!TryAppendPreparedQuad(pq)) {
                return Error{ErrorCode::OutOfMemory, StringView("LiveVfx.MultiNode"),
                             StringView("OOM appending dynamic prepared quad"), dp.nodeRow};
            }
        }

        m_prepared.worldKey = m_worldKey;
        m_prepared.instanceId = m_instanceId;
        m_prepared.playGeneration = m_playGeneration;
        m_prepared.deviceGeneration = m_deviceGeneration;
        m_prepared.committedStep = m_committedStep;
        m_prepared.overrideRevision = m_overrideRevision;
        m_prepared.socketHash = sockHash;
        m_prepared.contentFingerprint = ComputePreparedFingerprint();
        m_prepared.valid = true;
        return Result<void>::Success();
    }

    // Physically `const` read-only per-camera draw reusing the prepared snapshot without mutating simulation,
    // advancing RNG, re-tessellating trails, or dispatching GPU compute a second time.
    [[nodiscard]] Result<void> DrawPreparedForCamera(render::Graphics2D& graphics, const Renderer2D& renderer,
                                                     const LiveVfxCameraView& camera, uint64_t& inOutStableOrder,
                                                     LiveVfxCameraDrawStats* outStats = nullptr) const noexcept {
        if (outStats != nullptr) {
            *outStats = LiveVfxCameraDrawStats{};
        }
        if (!m_initialized) {
            return Error{ErrorCode::InvalidState, StringView("LiveVfx.MultiNode"), StringView("uninitialized"), 0u};
        }
        if (m_deviceLost || renderer.IsDeviceLost() || renderer.DeviceGeneration() != m_deviceGeneration) {
            return Error{ErrorCode::DeviceLost, StringView("LiveVfx.MultiNode"),
                         StringView("stale device generation in multi-camera draw"), 0u};
        }
        if (!m_prepared.valid || m_prepared.worldKey != m_worldKey || m_prepared.instanceId != m_instanceId ||
            m_prepared.playGeneration != m_playGeneration || m_prepared.deviceGeneration != m_deviceGeneration ||
            m_prepared.committedStep != m_committedStep) {
            return Error{ErrorCode::StaleLease, StringView("LiveVfx.MultiNode"),
                         StringView("multi-node VFX frame not prepared for current step/device"), 0u};
        }

        LiveVfxCameraDrawStats stats{};
        stats.reusedPreparedFrame = true;
        const uint32_t tintRgba = m_committedOverrides.tintColorRGBA;
        const float uScale = m_committedOverrides.uniformScale;

        auto intersectsCamera = [&](Vec2 bMin, Vec2 bMax) noexcept -> bool {
            if (!camera.enableCulling || !camera.clipRect.enabled) {
                return true;
            }
            return !(bMax.x < camera.clipRect.minPoint.x || bMin.x > camera.clipRect.maxPoint.x ||
                     bMax.y < camera.clipRect.minPoint.y || bMin.y > camera.clipRect.maxPoint.y);
        };

        // 1. Reuse prepared GPU live images (read-only DrawPreparedStyled).
        for (uint32_t nr = 0u; nr < m_nodeCount; ++nr) {
            if (m_nodePaths[nr] != VfxExecutionPath::ComputeGpu || !m_gpuNodes[nr].Active()) {
                continue;
            }
            const bool effectiveLocal = ResolveNodeLocalSpace(nr, m_committedOverrides.simSpace);
            const Vec2 origin = effectiveLocal ? m_socket.position : m_gpuNodes[nr].Origin();
            const float rot = effectiveLocal ? m_socket.rotationRad : 0.0f;
            const float halfSide = 0.5f * static_cast<float>(m_gpuNodes[nr].TextureSide()) * uScale;
            if (!intersectsCamera(Vec2(origin.x - halfSide, origin.y - halfSide),
                                  Vec2(origin.x + halfSide, origin.y + halfSide))) {
                ++stats.culledOutputs;
                continue;
            }
            const auto dr = m_gpuNodes[nr].DrawPreparedStyled(graphics, inOutStableOrder++, renderer, m_worldKey,
                                                              m_instanceId, m_playGeneration, tintRgba, uScale,
                                                              &origin, rot);
            if (dr.IsErr()) {
                return dr;
            }
            ++stats.gpuImagesDrawn;
        }
        for (uint32_t i = 0u; i < m_attachedGpuCount; ++i) {
            if (!m_attachedGpuNodes[i].Active()) {
                continue;
            }
            const bool effectiveLocal = ResolveAttachedGpuLocalSpace(i, m_committedOverrides.simSpace);
            const Vec2 origin = effectiveLocal ? m_socket.position : m_attachedGpuNodes[i].Origin();
            const float rot = effectiveLocal ? m_socket.rotationRad : 0.0f;
            const float halfSide = 0.5f * static_cast<float>(m_attachedGpuNodes[i].TextureSide()) * uScale;
            if (!intersectsCamera(Vec2(origin.x - halfSide, origin.y - halfSide),
                                  Vec2(origin.x + halfSide, origin.y + halfSide))) {
                ++stats.culledOutputs;
                continue;
            }
            const auto dr = m_attachedGpuNodes[i].DrawPreparedStyled(graphics, inOutStableOrder++, renderer, m_worldKey,
                                                                     m_instanceId, m_playGeneration, tintRgba, uScale,
                                                                     &origin, rot);
            if (dr.IsErr()) {
                return dr;
            }
            ++stats.gpuImagesDrawn;
        }

        // 2. Reuse prepared CPU quads & velocity-aligned stretched billboards.
        for (size_t i = 0u; i < m_prepared.quads.Size(); ++i) {
            const PreparedQuad& pq = m_prepared.quads.Data()[i];
            if (!intersectsCamera(pq.boundsMin, pq.boundsMax)) {
                ++stats.culledOutputs;
                continue;
            }
            const Rect2 dst(Vec2(pq.pos.x - pq.size.x * 0.5f, pq.pos.y - pq.size.y * 0.5f), pq.size);
            render::DrawSubmitOptions opts{};
            opts.pipeline = renderer.QuadAlphaPipeline();
            opts.sampler = renderer.NearestSampler();
            opts.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
            opts.sortingLayer = 2;
            opts.zIndex = static_cast<int16_t>(pq.localOrder);
            opts.explicitStableOrder = inOutStableOrder++;
            opts.entityStableId = m_instanceId;
            const auto dr = graphics.DrawImage(renderer.ParticleTexture(), Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                               dst, pq.rotationRad, 0.35f, pq.colorRGBA, opts);
            if (dr.IsErr()) {
                return dr;
            }
            if (pq.isStretched) {
                ++stats.stretchedQuadsDrawn;
            } else {
                ++stats.quadsDrawn;
            }
        }

        // 3. Reuse pre-tessellated read-only Trail/Ribbon meshes.
        for (size_t i = 0u; i < m_prepared.trailMeshes.Size(); ++i) {
            const PreparedTrailMesh& tm = m_prepared.trailMeshes.Data()[i];
            if (!intersectsCamera(tm.boundsMin, tm.boundsMax)) {
                ++stats.culledOutputs;
                continue;
            }
            render::Mesh2DData mesh{};
            mesh.vertices = Span<const render::Vertex2D>(m_prepared.trailVertices.Data() + tm.firstVertex,
                                                         tm.vertexCount);
            mesh.indices16 = Span<const uint16_t>(m_prepared.trailIndices.Data() + tm.firstIndex, tm.indexCount);
            mesh.indexFormat = rhi::IndexFormat::Uint16;
            mesh.texture = renderer.TrailTexture();
            mesh.sampler = renderer.NearestSampler();
            mesh.pipeline = renderer.MeshAlphaPipeline();
            mesh.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
            mesh.zDepth = 0.35f;
            const auto dr = graphics.DrawMesh(mesh, 2, static_cast<int16_t>(tm.localOrder), 0,
                                              render::DrawGroupMode::NormalPainterOrder, inOutStableOrder++,
                                              m_instanceId);
            if (dr.IsErr()) {
                return dr;
            }
            ++stats.trailsDrawn;
        }

        // Count Analytic GPU nodes represented in this view.
        for (uint32_t nr = 0u; nr < m_nodeCount; ++nr) {
            if (m_nodePaths[nr] == VfxExecutionPath::AnalyticGpu) {
                ++stats.analyticStreamsDrawn;
            }
        }

        if (outStats != nullptr) {
            *outStats = stats;
        }
        return Result<void>::Success();
    }

    // ========================================================================
    // Device-Generation Reset Cleanup (Leak-Free Lease Retirement)
    // ========================================================================

    void MarkDeviceLost() noexcept {
        m_deviceLost = true;
        m_prepared.valid = false;
        m_prepared.Clear();
        for (uint32_t nr = 0u; nr < m_nodeCount; ++nr) {
            m_gpuNodes[nr].Detach();
        }
        for (uint32_t i = 0u; i < m_attachedGpuCount; ++i) {
            m_attachedGpuNodes[i].Detach();
        }
    }

    [[nodiscard]] Result<void> ResetForDeviceGeneration(uint64_t newDeviceGeneration,
                                                        const vfx::VfxInjectedCapabilities& newCaps,
                                                        const LiveVfxBackend* newBackend = nullptr,
                                                        Renderer2D* newRenderer = nullptr) noexcept {
        if (!m_initialized) {
            return Error{ErrorCode::InvalidState, StringView("LiveVfx.MultiNode"), StringView("uninitialized"), 0u};
        }
        if (newDeviceGeneration == 0u || newDeviceGeneration <= m_deviceGeneration) {
            return Error{ErrorCode::InvalidArgument, StringView("LiveVfx.MultiNode"),
                         StringView("newDeviceGeneration must monotonically increase"), 0u};
        }
        // Retire all old-device leases and invalidate cached prepared views first.
        m_prepared.valid = false;
        m_prepared.Clear();
        for (uint32_t nr = 0u; nr < m_nodeCount; ++nr) {
            m_gpuNodes[nr].ResetForDeviceGeneration(newDeviceGeneration, newRenderer);
        }
        for (uint32_t i = 0u; i < m_attachedGpuCount; ++i) {
            m_attachedGpuNodes[i].ResetForDeviceGeneration(newDeviceGeneration, newRenderer);
        }
        if (m_cpuInstance.IsInitialized()) {
            const auto rebind = m_cpuInstance.RebindLiveCpuDevice(newCaps, newDeviceGeneration);
            if (rebind.IsErr()) {
                m_deviceLost = true;
                return rebind;
            }
        }
        m_deviceGeneration = newDeviceGeneration;
        m_vfxCaps = newCaps;
        m_gpuDispatchesThisStep = 0u;
        m_deviceLost = false;

        // If a new live backend and renderer are provided, immediately verify rebuild readiness on the new generation.
        if (newBackend != nullptr && newRenderer != nullptr) {
            return PrepareFrame(*newBackend, *newRenderer);
        }
        return Result<void>::Success();
    }

    // ========================================================================
    // Honest Per-Instance Execution Telemetry & Inspection
    // ========================================================================

    [[nodiscard]] VfxInstanceExecutionTelemetry QueryTelemetry(uint32_t cameraReuseCount = 0u) const noexcept {
        VfxInstanceExecutionTelemetry t{};
        t.worldKey = m_worldKey;
        t.instanceId = m_instanceId;
        t.playGeneration = m_playGeneration;
        t.deviceGeneration = m_deviceGeneration;
        t.totalNodeCount = m_nodeCount + m_attachedGpuCount;
        t.committedStep = m_committedStep;
        t.gpuDispatchesThisStep = m_gpuDispatchesThisStep;
        t.cameraReuseCount = cameraReuseCount;
        t.fallbackReason = m_deviceLost ? VfxFallbackReason::DeviceLost : m_fallbackReason;
        t.deviceLost = m_deviceLost;

        for (uint32_t nr = 0u; nr < m_nodeCount; ++nr) {
            switch (m_nodePaths[nr]) {
                case VfxExecutionPath::ComputeGpu:
                    ++t.gpuNodeCount;
                    if (m_gpuNodes[nr].Active() && !m_gpuNodes[nr].Finished()) {
                        ++t.activeEmitterCount;
                        t.aliveParticles += m_gpuNodes[nr].ParticleCount();
                        ++t.gpuImageOutputCount;
                    }
                    break;
                case VfxExecutionPath::AnalyticGpu:
                    ++t.analyticNodeCount;
                    ++t.activeEmitterCount;
                    break;
                case VfxExecutionPath::Cpu:
                    ++t.cpuNodeCount;
                    if (m_cpuInstance.IsInitialized()) {
                        const auto snap = m_cpuInstance.GetNodeSnapshot(nr);
                        const bool hasDynamic = CountDynamicParticlesForNode(nr) > 0u;
                        if (snap.aliveCount > 0u || snap.trailPointCount > 0u || hasDynamic ||
                            (m_emitting && !m_cpuInstance.IsFinished())) {
                            ++t.activeEmitterCount;
                        }
                        t.aliveParticles += snap.aliveCount;
                        t.trailPointCount += snap.trailPointCount;
                        t.acceptedSpawns += snap.acceptedTotal;
                        t.droppedSpawns += snap.droppedTotal;
                    }
                    break;
            }
        }
        for (uint32_t i = 0u; i < m_attachedGpuCount; ++i) {
            ++t.gpuNodeCount;
            if (m_attachedGpuNodes[i].Active() && !m_attachedGpuNodes[i].Finished()) {
                ++t.activeEmitterCount;
                t.aliveParticles += m_attachedGpuNodes[i].ParticleCount();
                ++t.gpuImageOutputCount;
            }
        }
        t.aliveParticles += static_cast<uint32_t>(m_dynamicParticles.Size());
        t.acceptedSpawns += m_dynamicAcceptedSpawns;
        t.droppedSpawns += m_dynamicDroppedSpawns;

        for (size_t i = 0u; i < m_prepared.quads.Size(); ++i) {
            if (m_prepared.quads.Data()[i].isStretched) {
                ++t.stretchedBillboardOutputCount;
            } else {
                ++t.quadOutputCount;
            }
        }
        t.trailOutputCount = static_cast<uint32_t>(m_prepared.trailMeshes.Size());

        const bool hasGpu = t.gpuNodeCount > 0u;
        const bool hasAnalytic = t.analyticNodeCount > 0u;
        const bool hasCpu = t.cpuNodeCount > 0u;
        const uint32_t distinctPaths = (hasGpu ? 1u : 0u) + (hasAnalytic ? 1u : 0u) + (hasCpu ? 1u : 0u);
        t.isHybridMultiNode = distinctPaths > 1u;
        if (hasGpu) {
            t.actualPath = VfxExecutionPath::ComputeGpu;
        } else if (hasAnalytic) {
            t.actualPath = VfxExecutionPath::AnalyticGpu;
        } else {
            t.actualPath = VfxExecutionPath::Cpu;
        }
        return t;
    }

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] bool IsDeviceLost() const noexcept { return m_deviceLost; }
    [[nodiscard]] bool HasPreparedFrame() const noexcept { return m_prepared.valid; }
    [[nodiscard]] uint64_t WorldKey() const noexcept { return m_worldKey; }
    [[nodiscard]] uint64_t InstanceId() const noexcept { return m_instanceId; }
    [[nodiscard]] uint32_t PlayGeneration() const noexcept { return m_playGeneration; }
    [[nodiscard]] uint64_t DeviceGeneration() const noexcept { return m_deviceGeneration; }
    [[nodiscard]] uint64_t CommittedStep() const noexcept { return m_committedStep; }
    [[nodiscard]] uint64_t PreparedContentFingerprint() const noexcept {
        return m_prepared.valid ? m_prepared.contentFingerprint : 0u;
    }
    [[nodiscard]] uint32_t PreparedQuadCount() const noexcept { return static_cast<uint32_t>(m_prepared.quads.Size()); }
    [[nodiscard]] uint32_t PreparedTrailCount() const noexcept {
        return static_cast<uint32_t>(m_prepared.trailMeshes.Size());
    }
    [[nodiscard]] VfxExecutionPath NodePath(uint32_t nodeRow) const noexcept {
        return nodeRow < m_nodeCount ? m_nodePaths[nodeRow] : VfxExecutionPath::Cpu;
    }
    [[nodiscard]] uint64_t NodeGpuLeaseKey(uint32_t nodeRow) const noexcept {
        return nodeRow < m_nodeCount ? m_gpuNodes[nodeRow].LeaseKey() : 0u;
    }
    [[nodiscard]] uint64_t AttachedGpuLeaseKey(uint32_t index) const noexcept {
        return index < m_attachedGpuCount ? m_attachedGpuNodes[index].LeaseKey() : 0u;
    }
    [[nodiscard]] uint32_t AttachedGpuNodeCount() const noexcept { return m_attachedGpuCount; }
    [[nodiscard]] uint32_t TotalGpuDispatches() const noexcept { return m_totalGpuDispatches; }
    [[nodiscard]] uint32_t DynamicAliveCount() const noexcept {
        return static_cast<uint32_t>(m_dynamicParticles.Size());
    }
    [[nodiscard]] uint64_t DynamicDroppedSpawns() const noexcept { return m_dynamicDroppedSpawns; }

private:
    struct OverrideBundle {
        uint32_t tintColorRGBA = 0xFFFFFFFFu;
        float emissionRateScale = 1.0f;
        float uniformScale = 1.0f;
        uint32_t pendingBurstCount = 0u;
        uint32_t burstNodeRow = UINT32_MAX;
        VfxSimSpaceOverride simSpace = VfxSimSpaceOverride::Authored;
        FixedArray<VfxStretchedBillboardParams, vfx::kNef1MaxNodes> stretchOverrides{};
        FixedArray<bool, vfx::kNef1MaxNodes> hasStretchOverride{};
    };

    struct DynamicParticle {
        uint32_t nodeRow = 0u;
        Vec2 pos{0.0f, 0.0f};
        Vec2 vel{0.0f, 0.0f};
        Vec2 size{8.0f, 8.0f};
        uint32_t colorRGBA = 0xFFFFFFFFu;
        int32_t localOrder = 0;
        float ageSec = 0.0f;
        float lifetimeSec = 0.5f;
    };

    struct PreparedQuad {
        uint16_t nodeRow = 0u;
        Vec2 pos{0.0f, 0.0f};
        Vec2 size{8.0f, 8.0f};
        float rotationRad = 0.0f;
        uint32_t colorRGBA = 0xFFFFFFFFu;
        int32_t localOrder = 0;
        bool isStretched = false;
        Vec2 boundsMin{0.0f, 0.0f};
        Vec2 boundsMax{0.0f, 0.0f};
    };

    struct PreparedTrailMesh {
        uint16_t nodeRow = 0u;
        int32_t localOrder = 0;
        uint32_t firstVertex = 0u;
        uint32_t vertexCount = 0u;
        uint32_t firstIndex = 0u;
        uint32_t indexCount = 0u;
        Vec2 boundsMin{0.0f, 0.0f};
        Vec2 boundsMax{0.0f, 0.0f};
    };

    struct PreparedFrame {
        bool valid = false;
        uint64_t worldKey = 0u;
        uint64_t instanceId = 0u;
        uint32_t playGeneration = 0u;
        uint64_t deviceGeneration = 0u;
        uint64_t committedStep = 0u;
        uint64_t overrideRevision = 0u;
        uint64_t socketHash = 0u;
        uint64_t contentFingerprint = 0u;
        Array<PreparedQuad> quads;
        Array<render::Vertex2D> trailVertices;
        Array<uint16_t> trailIndices;
        Array<PreparedTrailMesh> trailMeshes;

        void Clear() noexcept {
            quads.Clear();
            trailVertices.Clear();
            trailIndices.Clear();
            trailMeshes.Clear();
            contentFingerprint = 0u;
        }
    };

    void EnsureStagedInitialized() noexcept {
        if (!m_hasStagedOverrides) {
            m_stagedOverrides = m_committedOverrides;
            m_hasStagedOverrides = true;
        }
    }

    [[nodiscard]] bool ResolveNodeLocalSpace(uint32_t nodeRow, VfxSimSpaceOverride ov) const noexcept {
        if (ov == VfxSimSpaceOverride::ForceLocal) return true;
        if (ov == VfxSimSpaceOverride::ForceWorld) return false;
        if (!m_plan.IsValid() || nodeRow >= m_plan.Get()->Nodes().Size()) return false;
        return m_plan.Get()->Nodes()[nodeRow].space == static_cast<uint8_t>(vfx::Nef1SpaceKind::Local);
    }

    [[nodiscard]] bool ResolveAttachedGpuLocalSpace(uint32_t idx, VfxSimSpaceOverride ov) const noexcept {
        if (ov == VfxSimSpaceOverride::ForceLocal) return true;
        if (ov == VfxSimSpaceOverride::ForceWorld) return false;
        return idx < m_attachedGpuCount ? m_attachedGpuLocal[idx] : false;
    }

    [[nodiscard]] bool AnyNodeEffectivelyLocal() const noexcept {
        for (uint32_t nr = 0u; nr < m_nodeCount; ++nr) {
            if (ResolveNodeLocalSpace(nr, m_committedOverrides.simSpace)) return true;
        }
        for (uint32_t i = 0u; i < m_attachedGpuCount; ++i) {
            if (ResolveAttachedGpuLocalSpace(i, m_committedOverrides.simSpace)) return true;
        }
        return false;
    }

    [[nodiscard]] VfxStretchedBillboardParams EffectiveStretchForNode(uint32_t nodeRow) const noexcept {
        if (nodeRow < vfx::kNef1MaxNodes && m_committedOverrides.hasStretchOverride[nodeRow]) {
            return m_committedOverrides.stretchOverrides[nodeRow];
        }
        if (nodeRow < vfx::kNef1MaxNodes) {
            return m_nodeConfigs[nodeRow].stretch;
        }
        return VfxStretchedBillboardParams{};
    }

    [[nodiscard]] uint32_t CountDynamicParticlesForNode(uint32_t nodeRow) const noexcept {
        uint32_t count = 0u;
        for (size_t i = 0u; i < m_dynamicParticles.Size(); ++i) {
            if (m_dynamicParticles.Data()[i].nodeRow == nodeRow) ++count;
        }
        return count;
    }

    void SpawnDynamicParticle(uint32_t nodeRow) noexcept {
        if (m_dynamicParticles.Size() >= m_dynamicCapacity) {
            ++m_dynamicDroppedSpawns;
            return;
        }
        const LiveVfxNodeBridgeConfig& cfg = m_nodeConfigs[nodeRow < m_nodeCount ? nodeRow : 0u];
        const bool isLocal = ResolveNodeLocalSpace(nodeRow, m_committedOverrides.simSpace);
        DynamicParticle dp{};
        dp.nodeRow = nodeRow < m_nodeCount ? nodeRow : 0u;
        dp.pos = isLocal ? Vec2(0.0f, 0.0f) : m_socket.position;
        dp.vel = cfg.extraVelocity;
        if (dp.vel.x == 0.0f && dp.vel.y == 0.0f && m_plan.IsValid() && dp.nodeRow < m_plan.Get()->Nodes().Size()) {
            const auto& nd = m_plan.Get()->Nodes()[dp.nodeRow];
            dp.vel = Vec2(nd.velX, nd.velY);
        }
        dp.size = cfg.extraSize;
        dp.colorRGBA = cfg.extraColorRGBA;
        dp.localOrder = cfg.extraLocalOrder;
        dp.ageSec = 0.0f;
        dp.lifetimeSec = cfg.extraLifetimeSec;
        if (m_dynamicParticles.TryPushBack(dp)) {
            ++m_dynamicAcceptedSpawns;
        } else {
            ++m_dynamicDroppedSpawns;
        }
    }

    void StepDynamicParticles(float dtStep) noexcept {
        // 1. Age, expire (swap-remove), and integrate velocity.
        size_t i = 0u;
        while (i < m_dynamicParticles.Size()) {
            DynamicParticle& dp = m_dynamicParticles.Data()[i];
            dp.ageSec += dtStep;
            if (dp.ageSec >= dp.lifetimeSec) {
                m_dynamicParticles.Data()[i] = m_dynamicParticles.Data()[m_dynamicParticles.Size() - 1u];
                m_dynamicParticles.PopBack();
                continue;
            }
            dp.pos.x += dp.vel.x * dtStep;
            dp.pos.y += dp.vel.y * dtStep;
            ++i;
        }

        // 2. Continuous rate emission scaled by committed emissionRateScale.
        if (m_emitting && m_committedOverrides.emissionRateScale > 0.0f) {
            for (uint32_t nr = 0u; nr < m_nodeCount; ++nr) {
                const float rate = m_nodeConfigs[nr].extraSpawnRatePerSec;
                if (!(rate > 0.0f)) continue;
                m_nodeRateAccum[nr] +=
                    static_cast<double>(rate) * static_cast<double>(m_committedOverrides.emissionRateScale) *
                    static_cast<double>(dtStep);
                const uint32_t emitCount = static_cast<uint32_t>(floor(m_nodeRateAccum[nr] + 1e-9));
                if (emitCount > 0u) {
                    m_nodeRateAccum[nr] -= static_cast<double>(emitCount);
                    if (m_nodeRateAccum[nr] < 0.0) m_nodeRateAccum[nr] = 0.0;
                    for (uint32_t k = 0u; k < emitCount; ++k) {
                        SpawnDynamicParticle(nr);
                    }
                }
            }
        }

        // 3. Explicit committed burst trigger (consumed once per step).
        if (m_committedOverrides.pendingBurstCount > 0u) {
            const uint32_t count = m_committedOverrides.pendingBurstCount;
            const uint32_t targetNode =
                m_committedOverrides.burstNodeRow < m_nodeCount ? m_committedOverrides.burstNodeRow : 0u;
            m_committedOverrides.pendingBurstCount = 0u;
            for (uint32_t k = 0u; k < count; ++k) {
                SpawnDynamicParticle(targetNode);
            }
        }
    }

    [[nodiscard]] bool TryAppendPreparedQuad(const PreparedQuad& pq) noexcept {
        if (m_prepared.quads.Size() >= m_prepared.quads.Capacity()) {
            const size_t nextCap = m_prepared.quads.Capacity() == 0u ? 32u : m_prepared.quads.Capacity() * 2u;
            if (!m_prepared.quads.Reserve(nextCap)) {
                return false;
            }
        }
        return m_prepared.quads.TryPushBack(pq);
    }

    [[nodiscard]] Result<void> BuildPreparedTrailMesh(Span<const vfx::VfxTrailPointCpu> pts, uint16_t nodeRow,
                                                      int32_t localOrder, bool authoredLocal, bool effectiveLocal,
                                                      uint32_t tintRgba, float uScale) noexcept {
        const size_t count = pts.Size();
        const size_t neededVerts = count * 2u;
        const size_t neededIdx = (count - 1u) * 6u;
        if (neededVerts > 65535u) {
            return Error{ErrorCode::OutOfCapacity, StringView("LiveVfx.MultiNode"),
                         StringView("trail vertex count exceeds uint16 index range"), nodeRow};
        }
        if (m_prepared.trailVertices.Size() + neededVerts > m_prepared.trailVertices.Capacity() &&
            !m_prepared.trailVertices.Reserve(m_prepared.trailVertices.Size() + neededVerts)) {
            return Error{ErrorCode::OutOfMemory, StringView("LiveVfx.MultiNode"),
                         StringView("OOM growing prepared trail vertices"), nodeRow};
        }
        if (m_prepared.trailIndices.Size() + neededIdx > m_prepared.trailIndices.Capacity() &&
            !m_prepared.trailIndices.Reserve(m_prepared.trailIndices.Size() + neededIdx)) {
            return Error{ErrorCode::OutOfMemory, StringView("LiveVfx.MultiNode"),
                         StringView("OOM growing prepared trail indices"), nodeRow};
        }

        const uint32_t firstVertex = static_cast<uint32_t>(m_prepared.trailVertices.Size());
        const uint32_t firstIndex = static_cast<uint32_t>(m_prepared.trailIndices.Size());
        auto mapPt = [&](Vec2 p) noexcept -> Vec2 {
            if (effectiveLocal && !authoredLocal) {
                const Vec2 rel(p.x - m_initialOrigin.x, p.y - m_initialOrigin.y);
                return m_socket.TransformPoint(Vec2(rel.x * uScale, rel.y * uScale));
            }
            if (effectiveLocal && authoredLocal) {
                const Vec2 rel(p.x - m_socket.position.x, p.y - m_socket.position.y);
                return m_socket.TransformPoint(Vec2(rel.x * uScale, rel.y * uScale));
            }
            return p;
        };

        Vec2 bMin(0.0f, 0.0f);
        Vec2 bMax(0.0f, 0.0f);
        for (size_t i = 0u; i < count; ++i) {
            const Vec2 cur = mapPt(pts[i].worldPos);
            const Vec2 prev = mapPt(pts[i == 0u ? 0u : i - 1u].worldPos);
            const Vec2 next = mapPt(pts[i + 1u < count ? i + 1u : i].worldPos);
            const double dx = static_cast<double>(next.x) - prev.x;
            const double dy = static_cast<double>(next.y) - prev.y;
            const double length = hypot(dx, dy);
            const double halfWidth = 0.5 * static_cast<double>(pts[i].width) * static_cast<double>(uScale);
            const float nx = static_cast<float>(length > 0.0 ? -dy * halfWidth / length : 0.0);
            const float ny = static_cast<float>(length > 0.0 ? dx * halfWidth / length : halfWidth);
            for (uint32_t side = 0u; side < 2u; ++side) {
                render::Vertex2D v{};
                v.x = cur.x + (side == 0u ? nx : -nx);
                v.y = cur.y + (side == 0u ? ny : -ny);
                v.u = static_cast<float>(i) / static_cast<float>(count - 1u);
                v.v = static_cast<float>(side);
                v.colorRGBA = tintRgba;
                if (i == 0u && side == 0u) {
                    bMin = bMax = Vec2(v.x, v.y);
                } else {
                    if (v.x < bMin.x) bMin.x = v.x;
                    if (v.x > bMax.x) bMax.x = v.x;
                    if (v.y < bMin.y) bMin.y = v.y;
                    if (v.y > bMax.y) bMax.y = v.y;
                }
                (void)m_prepared.trailVertices.TryPushBack(v);
            }
            if (i != 0u) {
                constexpr uint16_t kStrip[] = {0u, 1u, 2u, 2u, 1u, 3u};
                for (uint16_t offset : kStrip) {
                    (void)m_prepared.trailIndices.TryPushBack(static_cast<uint16_t>((i - 1u) * 2u + offset));
                }
            }
        }
        PreparedTrailMesh tm{};
        tm.nodeRow = nodeRow;
        tm.localOrder = localOrder;
        tm.firstVertex = firstVertex;
        tm.vertexCount = static_cast<uint32_t>(neededVerts);
        tm.firstIndex = firstIndex;
        tm.indexCount = static_cast<uint32_t>(neededIdx);
        tm.boundsMin = bMin;
        tm.boundsMax = bMax;
        if (m_prepared.trailMeshes.Size() >= m_prepared.trailMeshes.Capacity() &&
            !m_prepared.trailMeshes.Reserve(m_prepared.trailMeshes.Capacity() + 4u)) {
            return Error{ErrorCode::OutOfMemory, StringView("LiveVfx.MultiNode"),
                         StringView("OOM growing prepared trail mesh list"), nodeRow};
        }
        (void)m_prepared.trailMeshes.TryPushBack(tm);
        return Result<void>::Success();
    }

    static void HashBytes(uint64_t& acc, const void* ptr, size_t n) noexcept {
        acc = Hash64(ptr, n, acc);
    }

    static void HashF32(uint64_t& acc, float v) noexcept {
        const float canonical = (v == 0.0f) ? 0.0f : v;
        uint32_t bits = 0u;
        memcpy(&bits, &canonical, sizeof(bits));
        HashBytes(acc, &bits, sizeof(bits));
    }

    [[nodiscard]] uint64_t ComputeSocketHash() const noexcept {
        uint64_t h = kFnvOffsetBasis64;
        if (!AnyNodeEffectivelyLocal()) {
            return h;
        }
        HashBytes(h, &m_socket.socketId, sizeof(m_socket.socketId));
        HashF32(h, m_socket.position.x);
        HashF32(h, m_socket.position.y);
        HashF32(h, m_socket.rotationRad);
        HashF32(h, m_socket.scale.x);
        HashF32(h, m_socket.scale.y);
        return h;
    }

    [[nodiscard]] uint64_t ComputePreparedFingerprint() const noexcept {
        uint64_t h = kFnvOffsetBasis64;
        HashBytes(h, &m_worldKey, sizeof(m_worldKey));
        HashBytes(h, &m_instanceId, sizeof(m_instanceId));
        HashBytes(h, &m_playGeneration, sizeof(m_playGeneration));
        HashBytes(h, &m_deviceGeneration, sizeof(m_deviceGeneration));
        HashBytes(h, &m_committedStep, sizeof(m_committedStep));
        HashBytes(h, &m_committedOverrides.tintColorRGBA, sizeof(m_committedOverrides.tintColorRGBA));
        HashF32(h, m_committedOverrides.uniformScale);
        for (uint32_t nr = 0u; nr < m_nodeCount; ++nr) {
            if (m_nodePaths[nr] == VfxExecutionPath::ComputeGpu && m_gpuNodes[nr].Active()) {
                const uint64_t texVal = m_gpuNodes[nr].PreparedTexture().value;
                const uint64_t stepVal = m_gpuNodes[nr].CurrentStep();
                HashBytes(h, &texVal, sizeof(texVal));
                HashBytes(h, &stepVal, sizeof(stepVal));
            }
        }
        for (uint32_t i = 0u; i < m_attachedGpuCount; ++i) {
            if (m_attachedGpuNodes[i].Active()) {
                const uint64_t texVal = m_attachedGpuNodes[i].PreparedTexture().value;
                const uint64_t stepVal = m_attachedGpuNodes[i].CurrentStep();
                HashBytes(h, &texVal, sizeof(texVal));
                HashBytes(h, &stepVal, sizeof(stepVal));
            }
        }
        const uint32_t qCount = static_cast<uint32_t>(m_prepared.quads.Size());
        HashBytes(h, &qCount, sizeof(qCount));
        for (size_t i = 0u; i < m_prepared.quads.Size(); ++i) {
            const PreparedQuad& pq = m_prepared.quads.Data()[i];
            HashBytes(h, &pq.nodeRow, sizeof(pq.nodeRow));
            HashF32(h, pq.pos.x);
            HashF32(h, pq.pos.y);
            HashF32(h, pq.size.x);
            HashF32(h, pq.size.y);
            HashF32(h, pq.rotationRad);
            HashBytes(h, &pq.colorRGBA, sizeof(pq.colorRGBA));
            const uint8_t st = pq.isStretched ? 1u : 0u;
            HashBytes(h, &st, sizeof(st));
        }
        const uint32_t vCount = static_cast<uint32_t>(m_prepared.trailVertices.Size());
        HashBytes(h, &vCount, sizeof(vCount));
        for (size_t i = 0u; i < m_prepared.trailVertices.Size(); ++i) {
            const render::Vertex2D& v = m_prepared.trailVertices.Data()[i];
            HashF32(h, v.x);
            HashF32(h, v.y);
            HashF32(h, v.u);
            HashF32(h, v.v);
            HashBytes(h, &v.colorRGBA, sizeof(v.colorRGBA));
        }
        return h;
    }

    AllocatorContext m_allocator{};
    Shared<vfx::Nef1Plan> m_plan{};
    uint64_t m_worldKey = 0u;
    uint64_t m_instanceId = 0u;
    uint32_t m_playGeneration = 0u;
    uint64_t m_deviceGeneration = 0u;
    vfx::Nef1SimMode m_requestedMode = vfx::Nef1SimMode::Auto;
    vfx::VfxInjectedCapabilities m_vfxCaps{};
    vfx::analytic::AnalyticDeviceCapabilities m_analyticCaps{};
    bool m_computeEnabled = true;
    vfx::VfxPlayOptions m_playOptions{};
    LiveVfxSocketTransform m_socket{};
    Vec2 m_initialOrigin{};
    internal::LiveVfxClock m_clock{};

    static constexpr uint32_t kMaxAttachedGpuNodes = 4u;

    uint32_t m_nodeCount = 0u;
    FixedArray<VfxExecutionPath, vfx::kNef1MaxNodes> m_nodePaths{};
    FixedArray<LiveVfxNodeBridgeConfig, vfx::kNef1MaxNodes> m_nodeConfigs{};
    FixedArray<double, vfx::kNef1MaxNodes> m_nodeRateAccum{};
    FixedArray<internal::LiveGpuBurst, vfx::kNef1MaxNodes> m_gpuNodes{};
    uint32_t m_attachedGpuCount = 0u;
    FixedArray<internal::LiveGpuBurst, kMaxAttachedGpuNodes> m_attachedGpuNodes{};
    FixedArray<bool, kMaxAttachedGpuNodes> m_attachedGpuLocal{};

    vfx::VfxCpuEffectInstance m_cpuInstance{};
    vfx::VfxCpuExtractionOutput m_cpuScratch{};

    OverrideBundle m_committedOverrides{};
    OverrideBundle m_stagedOverrides{};
    bool m_hasStagedOverrides = false;
    uint64_t m_overrideRevision = 0u;

    Array<DynamicParticle> m_dynamicParticles;
    uint32_t m_dynamicCapacity = 0u;
    uint64_t m_dynamicAcceptedSpawns = 0u;
    uint64_t m_dynamicDroppedSpawns = 0u;

    PreparedFrame m_prepared{};
    uint64_t m_committedStep = 0u;
    uint32_t m_gpuDispatchesThisStep = 0u;
    uint32_t m_totalGpuDispatches = 0u;
    VfxFallbackReason m_fallbackReason = VfxFallbackReason::None;
    bool m_deviceLost = false;
    bool m_emitting = false;
    bool m_initialized = false;
};

} // namespace nova::runtime2d
