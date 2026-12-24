#include "compute_runtime.hpp"

#include <math.h>

#include "hash/hash.hpp"

namespace nova::vfx::compute {
namespace {

[[nodiscard]] Error MakeRuntimeError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("VFX.Compute.Runtime"), StringView(message), position};
}

void MixU64(uint64_t& hash, uint64_t value) noexcept {
    for (uint32_t shift = 0u; shift < 64u; shift += 8u) {
        hash ^= static_cast<uint64_t>((value >> shift) & 0xFFu);
        hash *= kFnvPrime64;
    }
}

[[nodiscard]] uint32_t DeviceEpochFromGeneration(uint64_t deviceGeneration) noexcept {
    const uint64_t clamped = deviceGeneration == 0u ? 1u : (deviceGeneration & rhi::kHandleEpochMask);
    return clamped == 0u ? 1u : static_cast<uint32_t>(clamped);
}

template <typename T>
[[nodiscard]] bool PushBackGrowing(Array<T>& arr, const T& value) noexcept {
    if (arr.Size() >= arr.Capacity()) {
        const size_t nextCap = arr.Capacity() == 0u ? 16u : arr.Capacity() * 2u;
        if (!arr.Reserve(nextCap)) {
            return false;
        }
    }
    return arr.TryPushBack(value);
}

[[nodiscard]] float EvalRuntimeAlpha0(const AlphaOverLifeConfig& curve) noexcept {
    if (curve.keyCount == 0u) {
        return 1.0f;
    }
    return curve.keys[0u].alpha;
}

[[nodiscard]] ComputeViewportRect2D ResolveViewportForUniforms(const ComputeViewportRect2D& viewport) noexcept {
    if (!viewport.enabled && (!(viewport.maxX > viewport.minX) || !(viewport.maxY > viewport.minY))) {
        return ComputeViewportRect2D{};
    }
    return viewport;
}

[[nodiscard]] bool DeathEventOrderLess(const ComputeDeathEvent& a, const ComputeDeathEvent& b) noexcept {
    if (a.instanceOrder != b.instanceOrder) {
        return a.instanceOrder < b.instanceOrder;
    }
    if (a.parentEmitterId != b.parentEmitterId) {
        return a.parentEmitterId < b.parentEmitterId;
    }
    if (a.parentBirthSeq != b.parentBirthSeq) {
        return a.parentBirthSeq < b.parentBirthSeq;
    }
    return a.triggerOrder < b.triggerOrder;
}

[[nodiscard]] ComputeCascadeDispatchLimits MakeDefaultCascadeDispatchLimits(
    const ComputeCascadeLimits& limits) noexcept {
    ComputeCascadeDispatchLimits dl{};
    dl.maxDepth = limits.maxDepth == 0u
                      ? 1u
                      : (limits.maxDepth > kComputeMaxCascadeLevels ? kComputeMaxCascadeLevels : limits.maxDepth);
    dl.maxQueueEventsPerLevel =
        limits.maxQueueEvents == 0u
            ? 1u
            : (limits.maxQueueEvents > kMaxPendingDeathEvents ? kMaxPendingDeathEvents : limits.maxQueueEvents);
    dl.maxFanOutPerLevel = kComputeDefaultMaxCascadeFanOutPerStep;
    dl.maxTotalFanOutPerStep = kComputeDefaultMaxCascadeFanOutPerStep;
    dl.workgroupSizeX = kDefaultWorkgroupSize;
    return dl;
}

[[nodiscard]] bool IsRateScaleOverrideActive(const ComputeDynamicOverrides& overrides) noexcept {
    return (overrides.simSpaceFlags & ComputeSimFlag_EmissionRateScaleOverride) != 0u ||
           overrides.emissionRateScale != 1.0f;
}

} // namespace

// ============================================================================
// ComputeViewportOutput
// ============================================================================

Result<void> ComputeViewportOutput::Initialize(AllocatorContext allocator) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid allocator for viewport output", 1u));
    }
    emitterDraws = Array<ComputeEmitterViewportDraw>(allocator);
    Clear();
    return Result<void>::Success();
}

void ComputeViewportOutput::Clear() noexcept {
    emitterDraws.Clear();
    committedStep = 0u;
    submitId = 0u;
    deviceGeneration = 0u;
}

// ============================================================================
// ComputeParticleRuntime
// ============================================================================

Result<void> ComputeParticleRuntime::Initialize(AllocatorContext allocator, const ComputeEffectRuntimeDesc& desc,
                                                const ComputeDeviceCapabilities& caps) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid allocator", 1u));
    }
    if (desc.assetGuid == 0u || desc.worldKey == 0u || desc.instanceId == 0u || desc.playGeneration == 0u ||
        desc.stepHz == 0u || desc.emitters.IsEmpty() || desc.emitters.Size() > kMaxComputeEmittersPerEffect) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid ComputeEffectRuntimeDesc identity or emitters", 2u));
    }

    const float stepDt = 1.0f / static_cast<float>(desc.stepHz);

    // 1. Build and validate dependency groups (e.g. locking 20+30 together; rejecting parent 99 / cycles / depth > 2).
    FixedArray<ComputeEmitterPlanInput, kMaxComputeEmittersPerEffect> planInputs{};
    const uint32_t n = static_cast<uint32_t>(desc.emitters.Size());
    for (uint32_t i = 0u; i < n; ++i) {
        const ComputeEmitterRuntimeDesc& ed = desc.emitters[i];
        ComputeEmitterPlanInput pi{};
        pi.emitterId = ed.emitterId;
        pi.maxParticles = ed.maxParticles;
        pi.columnFlags = ed.columnFlags;
        pi.workgroupSize = ed.workgroupSize;
        pi.deathParentEmitterId = ed.deathParentEmitterId;
        pi.analyticEligible = ed.analyticEligible;
        pi.requiresStatefulHistory = ed.requiresStatefulHistory || ed.hasTrail || (ed.deathParentEmitterId != 0u);
        pi.hasTrailHistory = ed.hasTrail;
        pi.cpuEquivalentAvailable = ed.cpuEquivalentAvailable;
        pi.deathSpawnCount = ed.deathSpawnCount;
        pi.trailCapacity = ed.hasTrail ? ed.trailConfig.capacity : 0u;
        planInputs[i] = pi;
    }

    const Result<ComputeGroupGraphResult> graphRes =
        BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(planInputs.Data(), n));
    if (graphRes.IsErr()) {
        return Result<void>::Failure(graphRes.GetError());
    }

    // 2. Evaluate hybrid execution schedule & ForceGpu capability/budget gate atomically BEFORE allocating state.
    const Result<ComputeHybridExecutionSchedule> schedRes = BuildHybridExecutionSchedule(
        graphRes.Value(), caps, desc.requestedMode, desc.recoveryPolicy, desc.budgetLimits);
    if (schedRes.IsErr()) {
        return Result<void>::Failure(schedRes.GetError());
    }

    // 3. Build complete candidate emitter array before swapping into *this (zero partial publish on failure).
    Array<EmitterState> candidateEmitters(allocator);
    if (!candidateEmitters.Reserve(n)) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "failed to reserve emitter states", 3u));
    }

    const uint32_t pageAlign =
        IsPowerOfTwoU32(caps.minStorageBufferOffsetAlignment) && caps.minStorageBufferOffsetAlignment >= 16u
            ? caps.minStorageBufferOffsetAlignment
            : kDefaultPageAlignmentBytes;

    for (uint32_t i = 0u; i < n; ++i) {
        const ComputeEmitterRuntimeDesc& ed = desc.emitters[i];
        const Result<uint32_t> expireDeltaRes = QuantizeExpireStepDelta(ed.lifetimeSeconds, stepDt);
        if (expireDeltaRes.IsErr()) {
            return Result<void>::Failure(expireDeltaRes.GetError());
        }
        const Result<StatePageLayout> layoutRes =
            ComputeStatePageLayout(ed.maxParticles, ed.columnFlags, pageAlign, 1u);
        if (layoutRes.IsErr()) {
            return Result<void>::Failure(layoutRes.GetError());
        }

        EmitterState st{};
        st.desc = ed;
        for (uint32_t b = 0u; b < ed.burstCount && b < kMaxComputeBurstsPerEmitter; ++b) {
            st.baseBurstCounts[b] = ed.bursts[b].count;
        }
        st.groupId = graphRes.Value().emitterToGroup[i];
        st.expireStepDelta = expireDeltaRes.Value();
        st.layout = layoutRes.Value();

        const Result<void> allocC = st.committedPage.Allocate(allocator, st.layout);
        const Result<void> allocA = st.candidatePageA.Allocate(allocator, st.layout);
        const Result<void> allocB = st.candidatePageB.Allocate(allocator, st.layout);
        if (allocC.IsErr() || allocA.IsErr() || allocB.IsErr()) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "state page allocation failed", 4u));
        }

        if (ed.hasTrail) {
            const Result<void> tC = st.committedTrail.Initialize(allocator, ed.trailConfig, stepDt);
            const Result<void> tCand = st.candidateTrail.Initialize(allocator, ed.trailConfig, stepDt);
            if (tC.IsErr() || tCand.IsErr()) {
                return Result<void>::Failure(tC.IsErr() ? tC.GetError() : tCand.GetError());
            }
        }

        (void)candidateEmitters.TryPushBack(std::move(st));
    }

    // Wire parent -> child death cascade fan-out metadata in deterministic child emitterId order.
    for (uint32_t i = 0u; i < n; ++i) {
        const uint32_t parentId = candidateEmitters[i].desc.deathParentEmitterId;
        if (parentId == 0u) {
            continue;
        }
        for (uint32_t j = 0u; j < n; ++j) {
            if (candidateEmitters[j].desc.emitterId == parentId) {
                EmitterState& parentEm = candidateEmitters[j];
                if (parentEm.deathChildCount < kMaxComputeEmittersPerEffect) {
                    const uint32_t slot = parentEm.deathChildCount++;
                    parentEm.deathChildEmitterIds[slot] = candidateEmitters[i].desc.emitterId;
                    parentEm.deathChildSpawnCounts[slot] = candidateEmitters[i].desc.deathSpawnCount;
                    parentEm.deathChildInheritVelocities[slot] = candidateEmitters[i].desc.deathInheritVelocity;
                }
                break;
            }
        }
    }
    for (uint32_t j = 0u; j < n; ++j) {
        EmitterState& parentEm = candidateEmitters[j];
        for (uint32_t a = 1u; a < parentEm.deathChildCount; ++a) {
            const uint32_t idKey = parentEm.deathChildEmitterIds[a];
            const uint32_t cntKey = parentEm.deathChildSpawnCounts[a];
            const float inhKey = parentEm.deathChildInheritVelocities[a];
            uint32_t b = a;
            while (b > 0u && idKey < parentEm.deathChildEmitterIds[b - 1u]) {
                parentEm.deathChildEmitterIds[b] = parentEm.deathChildEmitterIds[b - 1u];
                parentEm.deathChildSpawnCounts[b] = parentEm.deathChildSpawnCounts[b - 1u];
                parentEm.deathChildInheritVelocities[b] = parentEm.deathChildInheritVelocities[b - 1u];
                --b;
            }
            parentEm.deathChildEmitterIds[b] = idKey;
            parentEm.deathChildSpawnCounts[b] = cntKey;
            parentEm.deathChildInheritVelocities[b] = inhKey;
        }
        candidateEmitters[j].cascadeDepth = graphRes.Value().emitterCascadeDepth[j];
    }

    DrainCompletionCoordinator candidateDrain{};
    const Result<void> drainRes = candidateDrain.Initialize(
        desc.worldKey, desc.instanceId, desc.playGeneration, caps.deviceGeneration, graphRes.Value().groupCount,
        desc.asyncSummaryRingCapacity);
    if (drainRes.IsErr()) {
        return drainRes;
    }

    Array<ComputeAnchorSample> anchorHist(allocator);
    if (!anchorHist.Reserve(kMaxAnchorHistorySamples)) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "anchor history reserve failed", 5u));
    }
    Array<ComputeDispatchRecord> dispLog(allocator);
    Array<ComputeBarrierRecord> barLog(allocator);
    (void)dispLog.Reserve(64u);
    (void)barLog.Reserve(64u);

    // Commit complete initialized runtime atomically.
    m_allocator = allocator;
    m_caps = caps;
    m_groupGraph = graphRes.Value();
    m_executionSchedule = schedRes.Value();
    m_planReport = m_executionSchedule.planReport;
    m_budgetLimits = desc.budgetLimits;
    m_assetGuid = desc.assetGuid;
    m_worldKey = desc.worldKey;
    m_instanceId = desc.instanceId;
    m_playGeneration = desc.playGeneration;
    m_qualityTier = 3u;
    m_seed = desc.seed;
    m_stepHz = desc.stepHz;
    m_stepDt = stepDt;
    m_requestedMode = desc.requestedMode;
    m_recoveryPolicy = desc.recoveryPolicy;
    m_cascadeLimits = desc.cascadeLimits;

    m_emitters = std::move(candidateEmitters);
    m_anchorHistory = std::move(anchorHist);
    m_lastRoundDispatches = std::move(dispLog);
    m_lastRoundBarriers = std::move(barLog);
    m_drainCoordinator = std::move(candidateDrain);
    m_cascadeStats = ComputeCascadeStats{};
    m_cascadeDispatchLimits = MakeDefaultCascadeDispatchLimits(desc.cascadeLimits);
    m_lastRoundCascadePlan = ComputeCascadeDispatchPlan{};
    m_lastRoundCascadeSubstep = 0u;

    m_committedConfig = ComputeInstanceConfigSnapshot{};
    m_stagedConfig = ComputeInstanceConfigSnapshot{};
    m_hasStagedConfig = false;

    m_committedStep = 0u;
    m_advanceSeq = 0u;
    m_submitId = 0u;
    m_contentVersion = 1u;
    m_lastCommittedAnchor = Vec2(0.0f, 0.0f);
    m_stepZeroExecuted = false;
    m_deviceState = ComputeRuntimeDeviceState::Ready;
    m_initialized = true;

    AssignDeviceHandles(DeviceEpochFromGeneration(caps.deviceGeneration));

    Array<ComputeEmitterUniformSnapshot> initEmitterSnaps(allocator);
    Array<ComputeGroupUniformSnapshot> initGroupSnaps(allocator);
    const Result<void> snapRes =
        BuildUniformSnapshots(m_committedConfig, 0u, false, false, initEmitterSnaps, initGroupSnaps);
    if (snapRes.IsErr()) {
        Reset();
        return snapRes;
    }
    m_emitterUniformSnapshots = std::move(initEmitterSnaps);
    m_groupUniformSnapshots = std::move(initGroupSnaps);
    return Result<void>::Success();
}

void ComputeParticleRuntime::Reset() noexcept {
    m_emitters.Reset();
    m_anchorHistory.Reset();
    m_emitterUniformSnapshots.Reset();
    m_groupUniformSnapshots.Reset();
    m_lastRoundDispatches.Reset();
    m_lastRoundBarriers.Reset();
    m_committedConfig = ComputeInstanceConfigSnapshot{};
    m_stagedConfig = ComputeInstanceConfigSnapshot{};
    m_hasStagedConfig = false;
    m_lastRoundCascadePlan = ComputeCascadeDispatchPlan{};
    m_lastRoundCascadeSubstep = 0u;
    m_initialized = false;
    m_stepZeroExecuted = false;
    m_deviceState = ComputeRuntimeDeviceState::Uninitialized;
}

void ComputeParticleRuntime::AssignDeviceHandles(uint32_t deviceEpoch) noexcept {
    for (size_t i = 0u; i < m_emitters.Size(); ++i) {
        const uint32_t baseSlot = static_cast<uint32_t>(i) * 4u + 1u;
        m_emitters[i].stateBufferHandle = rhi::MakeHandle<rhi::BufferTag>(deviceEpoch, baseSlot + 0u, 1u);
        m_emitters[i].visibleBufferHandle = rhi::MakeHandle<rhi::BufferTag>(deviceEpoch, baseSlot + 1u, 1u);
        m_emitters[i].indirectBufferHandle = rhi::MakeHandle<rhi::BufferTag>(deviceEpoch, baseSlot + 2u, 1u);
    }
}

int32_t ComputeParticleRuntime::FindEmitterIndexById(uint32_t emitterId) const noexcept {
    for (size_t i = 0u; i < m_emitters.Size(); ++i) {
        if (m_emitters[i].desc.emitterId == emitterId) {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

ComputeEmitterSimParams ComputeParticleRuntime::BuildEmitterSimParams(uint32_t emitterIndex) const noexcept {
    const EmitterState& em = m_emitters[emitterIndex];
    ComputeEmitterSimParams simParams{};
    simParams.emitterId = em.desc.emitterId;
    simParams.instanceOrder = emitterIndex;
    simParams.instanceGeneration = 1u;
    simParams.playGeneration = m_playGeneration;
    simParams.cascadeDepth = em.cascadeDepth;
    simParams.stepDt = m_stepDt;
    simParams.gravity = em.desc.gravity;
    simParams.drag = em.desc.drag;
    simParams.speedLimit = em.desc.speedLimit;
    simParams.baseSize = em.desc.initialSize;
    simParams.baseColorRGBA = em.desc.initialColorRGBA;
    simParams.sizeOverLife = em.desc.sizeOverLife;
    simParams.colorOverLife = em.desc.colorOverLife;
    simParams.alphaOverLife = em.desc.alphaOverLife;
    simParams.emitDeathEvents = (em.deathChildCount > 0u && em.deathChildSpawnCounts[0u] > 0u);
    simParams.deathChildEmitterId = em.deathChildCount > 0u ? em.deathChildEmitterIds[0u] : 0u;
    simParams.deathSpawnCount = em.deathChildCount > 0u ? em.deathChildSpawnCounts[0u] : 0u;
    simParams.deathInheritVelocity = em.deathChildCount > 0u ? em.deathChildInheritVelocities[0u] : 0.0f;
    return simParams;
}

Result<void> ComputeParticleRuntime::BuildUniformSnapshots(
    const ComputeInstanceConfigSnapshot& config, uint64_t substepIndex, bool useCandidateState,
    bool finalCandidateInA, Array<ComputeEmitterUniformSnapshot>& outEmitterSnapshots,
    Array<ComputeGroupUniformSnapshot>& outGroupSnapshots) const noexcept {
    outEmitterSnapshots = Array<ComputeEmitterUniformSnapshot>(m_allocator);
    outGroupSnapshots = Array<ComputeGroupUniformSnapshot>(m_allocator);
    if (!outEmitterSnapshots.Reserve(m_emitters.Size()) || !outGroupSnapshots.Reserve(m_groupGraph.groupCount)) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "uniform snapshot array reserve failed", 80u));
    }

    const ComputeViewportRect2D defaultViewport{};
    for (size_t i = 0u; i < m_emitters.Size(); ++i) {
        const EmitterState& em = m_emitters[i];
        const StatePageBuffer& page =
            useCandidateState ? (finalCandidateInA ? em.candidatePageA : em.candidatePageB) : em.committedPage;
        const uint32_t aliveCount = page.ReadHeader().aliveCount;
        const uint32_t wg = IsPowerOfTwoU32(em.desc.workgroupSize) ? em.desc.workgroupSize : kDefaultWorkgroupSize;
        const uint32_t cap = em.desc.maxParticles > 0u ? em.desc.maxParticles : 1u;
        const uint32_t blockCount = ComputeWorkgroupCount(cap, wg) > 0u ? ComputeWorkgroupCount(cap, wg) : 1u;
        const uint32_t spawnCount = useCandidateState ? em.candidateLastSpawnCount : em.committedLastSpawnCount;
        const bool hasCascade = useCandidateState ? em.candidateHasCascadeLevel : em.committedHasCascadeLevel;
        const ComputeCascadeLevelDispatchParams& cascadeParams =
            useCandidateState ? em.candidateCascadeLevelParams : em.committedCascadeLevelParams;
        const uint32_t trailPts =
            em.desc.hasTrail ? (useCandidateState ? em.candidateTrail.LivePointCount() : em.committedTrail.LivePointCount())
                             : 0u;
        uint32_t simPassFlags = blockCount > 1u ? 8u : 0u;
        if (EmitterHasFutureEmission(em, substepIndex)) {
            simPassFlags |= 1u;
        }
        if (trailPts > 0u) {
            simPassFlags |= 2u;
        }

        ComputeEmitterUniformSnapshot snap{};
        snap.emitterId = em.desc.emitterId;
        snap.groupId = em.groupId;
        snap.substepIndex = substepIndex;
        snap.configRevision = config.configRevision;
        snap.hasCascadeLevelParams = hasCascade;
        if (hasCascade) {
            snap.cascadeLevelParams = cascadeParams;
        }

        const ComputeEmitterSimParams simParams = BuildEmitterSimParams(static_cast<uint32_t>(i));
        const Result<void> simRes = PackComputeSimUniforms(
            simParams, config.dynamicOverrides, cap, substepIndex, wg, simPassFlags, spawnCount, blockCount,
            defaultViewport, snap.simUniforms, hasCascade ? &cascadeParams : nullptr);
        if (simRes.IsErr()) {
            return simRes;
        }

        const Result<void> drawRes = PackComputeDrawUniforms(
            defaultViewport, false, aliveCount, substepIndex, m_stepDt, em.desc.emitterId, m_seed,
            config.dynamicOverrides, config.stretchBillboard, config.flipbook, snap.drawUniforms);
        if (drawRes.IsErr()) {
            return drawRes;
        }

        (void)outEmitterSnapshots.TryPushBack(snap);
    }

    for (uint32_t g = 0u; g < m_groupGraph.groupCount; ++g) {
        const ComputeDependencyGroup& grp = m_groupGraph.groups[g];
        ComputeGroupUniformSnapshot gSnap{};
        gSnap.groupId = g;
        gSnap.memberCount = grp.memberCount;
        gSnap.substepIndex = substepIndex;
        gSnap.configRevision = config.configRevision;
        for (uint32_t m = 0u; m < grp.memberCount && m < kMaxComputeEmittersPerEffect; ++m) {
            const uint32_t emIdx = grp.memberIndices[m];
            gSnap.emitterIds[m] = outEmitterSnapshots[emIdx].emitterId;
            gSnap.simUniforms[m] = outEmitterSnapshots[emIdx].simUniforms;
            gSnap.drawUniforms[m] = outEmitterSnapshots[emIdx].drawUniforms;
        }
        (void)outGroupSnapshots.TryPushBack(gSnap);
    }

    return Result<void>::Success();
}

bool ComputeParticleRuntime::EmitterHasFutureEmission(const EmitterState& em, uint64_t currentStep) const noexcept {
    if (em.desc.looping) {
        return true;
    }
    if (em.desc.spawnRate > 0.0f) {
        const double curT = static_cast<double>(currentStep) * static_cast<double>(m_stepDt);
        if (em.desc.durationSeconds <= 0.0f || curT + 1e-9 < static_cast<double>(em.desc.durationSeconds)) {
            return true;
        }
    }
    for (uint32_t b = 0u; b < em.desc.burstCount; ++b) {
        if (em.candidateBurstCyclesFired[b] < em.desc.bursts[b].cycles) {
            return true;
        }
    }
    return false;
}

Vec2 ComputeParticleRuntime::LookupAnchorForStep(uint64_t stepIndex) const noexcept {
    for (size_t i = m_anchorHistory.Size(); i > 0u; --i) {
        if (m_anchorHistory[i - 1u].substepIndex == stepIndex) {
            return m_anchorHistory[i - 1u].position;
        }
    }
    return m_lastCommittedAnchor;
}

Result<ComputeRoundResult> ComputeParticleRuntime::InitializeStepZero(Vec2 initialAnchor) noexcept {
    if (!m_initialized || m_deviceState != ComputeRuntimeDeviceState::Ready) {
        return Result<ComputeRoundResult>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "ComputeParticleRuntime not Ready for step 0", 10u));
    }
    if (m_stepZeroExecuted) {
        ComputeRoundResult noop{};
        noop.startStep = 0u;
        noop.endStep = 0u;
        noop.submitId = m_submitId;
        noop.advanceSeq = m_advanceSeq;
        noop.substepsExecuted = 0u;
        noop.simulationCommitted = true;
        return Result<ComputeRoundResult>::Success(noop);
    }

    m_lastRoundDispatches.Clear();
    m_lastRoundBarriers.Clear();

    // Prepare candidates from committed (empty at step 0).
    for (size_t i = 0u; i < m_emitters.Size(); ++i) {
        EmitterState& em = m_emitters[i];
        em.candidatePageA.ClearContents();
        em.candidatePageB.ClearContents();
        em.candidateTotalDropped = 0u;
        em.candidateRateResidual = 0.0;
        em.candidateLastSpawnCount = 0u;
        em.candidateHasCascadeLevel = false;
        em.candidateCascadeLevelParams = ComputeCascadeLevelDispatchParams{};
        for (uint32_t b = 0u; b < kMaxComputeBurstsPerEmitter; ++b) {
            em.candidateBurstCyclesFired[b] = 0u;
        }
        if (em.desc.hasTrail) {
            em.candidateTrail.ClearHistory();
        }
    }

    const ComputeDynamicOverrides& step0Ov = m_committedConfig.dynamicOverrides;
    const bool step0RateScaleActive = IsRateScaleOverrideActive(step0Ov);

    // Fire exact t == 0.0 bursts on step 0 (effect-asset.md §4: step 0 creates halo and trail source).
    for (size_t i = 0u; i < m_emitters.Size(); ++i) {
        EmitterState& em = m_emitters[i];
        const bool effectiveLocalSpace =
            em.desc.localSpace || ((step0Ov.simSpaceFlags & ComputeSimSpace_Local) != 0u);
        Array<ComputeSpawnRequest> spawns(m_allocator);
        for (uint32_t b = 0u; b < em.desc.burstCount; ++b) {
            const ComputeBurstSpec& bs = em.desc.bursts[b];
            if (bs.timeSeconds <= 0.0f && bs.cycles > 0u) {
                em.candidateBurstCyclesFired[b] = 1u;
                const uint32_t spawnCount =
                    ScaleComputeSpawnCount(bs.count, step0Ov.emissionRateScale, step0RateScaleActive);
                for (uint32_t k = 0u; k < spawnCount; ++k) {
                    ComputeSpawnRequest req{};
                    req.position = effectiveLocalSpace
                                       ? em.desc.initialPositionOffset
                                       : Vec2(initialAnchor.x + em.desc.initialPositionOffset.x,
                                              initialAnchor.y + em.desc.initialPositionOffset.y);
                    req.velocity = em.desc.initialVelocity;
                    req.lifetime = em.desc.lifetimeSeconds;
                    req.expireStepDelta = em.expireStepDelta;
                    req.rotation = em.desc.initialRotation;
                    req.angularVelocity = em.desc.angularVelocity;
                    req.size = em.desc.initialSize;
                    uint32_t c = em.desc.initialColorRGBA;
                    if (em.desc.alphaOverLife.keyCount > 0u) {
                        c = ScaleAlphaRGBA8(c, EvalRuntimeAlpha0(em.desc.alphaOverLife));
                    }
                    req.colorRGBA = c;
                    if (!PushBackGrowing(spawns, req)) {
                        return Result<ComputeRoundResult>::Failure(
                            MakeRuntimeError(ErrorCode::OutOfMemory, "step 0 spawn request push failed", 11u));
                    }
                }
            }
        }

        em.candidateLastSpawnCount = static_cast<uint32_t>(spawns.Size());
        if (!spawns.IsEmpty()) {
            uint64_t dropped = 0u;
            const Result<uint32_t> emitRes = KernelNormalEmit(em.candidatePageA, spawns.AsSpan(), 0u, dropped);
            if (emitRes.IsErr()) {
                return Result<ComputeRoundResult>::Failure(emitRes.GetError());
            }
            em.candidateTotalDropped += dropped;

            // Step 0 initial trail sample for live source particles.
            if (em.desc.hasTrail) {
                const StatePageHeader hdr = em.candidatePageA.ReadHeader();
                for (uint32_t p = 0u; p < hdr.aliveCount; ++p) {
                    const ComputeParticleRecord rec = em.candidatePageA.ReadParticle(p);
                    const Result<bool> tr = em.candidateTrail.AppendTrailSample(
                        1u, m_playGeneration, em.desc.emitterId, rec.birthSeq, 0u, rec.position,
                        em.desc.trailConfig.defaultWidth, rec.colorRGBA);
                    if (tr.IsErr()) {
                        return Result<ComputeRoundResult>::Failure(tr.GetError());
                    }
                }
            }
        }
    }

    Array<ComputeEmitterUniformSnapshot> step0EmitterSnaps(m_allocator);
    Array<ComputeGroupUniformSnapshot> step0GroupSnaps(m_allocator);
    const Result<void> snapRes =
        BuildUniformSnapshots(m_committedConfig, 0u, true, true, step0EmitterSnaps, step0GroupSnaps);
    if (snapRes.IsErr()) {
        return Result<ComputeRoundResult>::Failure(snapRes.GetError());
    }

    // Commit step 0 candidate pages atomically.
    for (size_t i = 0u; i < m_emitters.Size(); ++i) {
        EmitterState& em = m_emitters[i];
        const Result<void> cp = em.committedPage.CopyFrom(em.candidatePageA);
        if (cp.IsErr()) {
            return Result<ComputeRoundResult>::Failure(cp.GetError());
        }
        if (em.desc.hasTrail) {
            const Result<void> ct = em.committedTrail.CopyFrom(em.candidateTrail);
            if (ct.IsErr()) {
                return Result<ComputeRoundResult>::Failure(ct.GetError());
            }
        }
        em.committedTotalDropped = em.candidateTotalDropped;
        em.committedRateResidual = em.candidateRateResidual;
        em.committedLastSpawnCount = em.candidateLastSpawnCount;
        em.committedHasCascadeLevel = false;
        em.committedCascadeLevelParams = ComputeCascadeLevelDispatchParams{};
        em.committedBurstCyclesFired = em.candidateBurstCyclesFired;
    }

    m_emitterUniformSnapshots = std::move(step0EmitterSnaps);
    m_groupUniformSnapshots = std::move(step0GroupSnaps);
    m_lastRoundCascadePlan = ComputeCascadeDispatchPlan{};
    m_lastRoundCascadeSubstep = 0u;

    m_anchorHistory.Clear();
    (void)m_anchorHistory.TryPushBack(ComputeAnchorSample{0u, initialAnchor});
    m_lastCommittedAnchor = initialAnchor;
    m_committedStep = 0u;
    ++m_advanceSeq;
    ++m_submitId;
    m_stepZeroExecuted = true;

    ComputeRoundResult res{};
    res.startStep = 0u;
    res.endStep = 0u;
    res.submitId = m_submitId;
    res.advanceSeq = m_advanceSeq;
    res.submissionToken = rhi::SubmissionToken{m_submitId, DeviceEpochFromGeneration(m_caps.deviceGeneration)};
    res.substepsExecuted = 0u;
    res.simulationCommitted = true;
    res.presentationSucceeded = true;
    return Result<ComputeRoundResult>::Success(res);
}

Result<void> ComputeParticleRuntime::ExecuteSingleSubstepOnCandidates(
    uint64_t targetStep, Vec2 prevAnchor, Vec2 curAnchor, bool useCandidateAAsRead, bool recordDiagnostics,
    const ComputeDynamicOverrides& activeOverrides, Array<ComputeDispatchRecord>& dispatches,
    Array<ComputeBarrierRecord>& barriers, ComputeCascadeStats& cascadeStats,
    ComputeCascadeDispatchPlan& roundCascadePlan, uint64_t& roundCascadeSubstep,
    DrainCompletionCoordinator& drainCoord) noexcept {
    const double tPrev = static_cast<double>(targetStep - 1u) * static_cast<double>(m_stepDt);
    const double tCur = static_cast<double>(targetStep) * static_cast<double>(m_stepDt);
    const bool rateScaleActive = IsRateScaleOverrideActive(activeOverrides);

    Array<ComputeDeathEvent> stepDeathEvents(m_allocator);
    (void)stepDeathEvents.Reserve(kMaxPendingDeathEvents);

    // Phase A: For every emitter: Upload -> Age & Mark -> Prefix Scan -> Stable Compact -> Normal Emit.
    for (size_t i = 0u; i < m_emitters.Size(); ++i) {
        EmitterState& em = m_emitters[i];
        StatePageBuffer& readPage = useCandidateAAsRead ? em.candidatePageA : em.candidatePageB;
        StatePageBuffer& writePage = useCandidateAAsRead ? em.candidatePageB : em.candidatePageA;
        const uint32_t wg = em.desc.workgroupSize > 0u ? em.desc.workgroupSize : kDefaultWorkgroupSize;
        const uint32_t prevAlive = readPage.ReadHeader().aliveCount;
        const bool effectiveLocalSpace =
            em.desc.localSpace || ((activeOverrides.simSpaceFlags & ComputeSimSpace_Local) != 0u);

        if (recordDiagnostics) {
            // Barrier 1: Upload params/curves -> Compute read.
            ComputeBarrierRecord upBar{};
            upBar.buffer = em.stateBufferHandle;
            upBar.offsetBytes = 0u;
            upBar.sizeBytes = em.layout.alignedPageStrideBytes;
            upBar.srcContentVersion = m_contentVersion;
            upBar.dstContentVersion = m_contentVersion + 1u;
            upBar.srcStage = ComputeStageMask::Transfer;
            upBar.dstStage = ComputeStageMask::ComputeShader;
            upBar.srcAccess = ComputeAccessMask::TransferWrite;
            upBar.dstAccess = ComputeAccessMask::StorageRead | ComputeAccessMask::UniformRead;
            upBar.externalRetain = true;
            (void)PushBackGrowing(barriers, upBar);
            ++m_contentVersion;
        }

        // Pass 1: Aging & Alive Marking.
        const ComputeEmitterSimParams simParams = BuildEmitterSimParams(static_cast<uint32_t>(i));

        const size_t deathEventsBefore = stepDeathEvents.Size();
        Array<uint32_t> aliveBits(m_allocator);
        Array<ComputeParticleRecord> staging(m_allocator);
        const Result<uint32_t> ageRes =
            KernelAgeAndMark(readPage, simParams, targetStep, aliveBits, staging, stepDeathEvents);
        if (ageRes.IsErr()) {
            return Result<void>::Failure(ageRes.GetError());
        }

        // Multi-child fan-out: emit deterministic death events for additional children (triggerOrder = 1..deathChildCount-1).
        if (em.deathChildCount > 1u && stepDeathEvents.Size() > deathEventsBefore) {
            const size_t baseNewCount = stepDeathEvents.Size() - deathEventsBefore;
            for (uint32_t c = 1u; c < em.deathChildCount; ++c) {
                if (em.deathChildSpawnCounts[c] == 0u) {
                    continue;
                }
                for (size_t eIdx = 0u; eIdx < baseNewCount; ++eIdx) {
                    ComputeDeathEvent fanEv = stepDeathEvents[deathEventsBefore + eIdx];
                    fanEv.childEmitterId = em.deathChildEmitterIds[c];
                    fanEv.spawnCount = em.deathChildSpawnCounts[c];
                    fanEv.inheritVelocity = em.deathChildInheritVelocities[c];
                    fanEv.triggerOrder = c;
                    if (!PushBackGrowing(stepDeathEvents, fanEv)) {
                        return Result<void>::Failure(
                            MakeRuntimeError(ErrorCode::OutOfMemory, "fan-out death event push failed", 19u));
                    }
                }
            }
        }

        if (recordDiagnostics) {
            (void)PushBackGrowing(dispatches, ComputeDispatchRecord{
                ComputeKernelPassKind::AgeAndMark, em.groupId, em.desc.emitterId, wg,
                ComputeWorkgroupCount(em.desc.maxParticles, wg), prevAlive, true, targetStep});

            // Barrier 2: AgeAndMark write -> PrefixScan read.
            ComputeBarrierRecord scanBar{};
            scanBar.buffer = em.stateBufferHandle;
            scanBar.offsetBytes = 0u;
            scanBar.sizeBytes = em.layout.alignedPageStrideBytes;
            scanBar.srcContentVersion = m_contentVersion;
            scanBar.dstContentVersion = m_contentVersion + 1u;
            scanBar.srcStage = ComputeStageMask::ComputeShader;
            scanBar.dstStage = ComputeStageMask::ComputeShader;
            scanBar.srcAccess = ComputeAccessMask::StorageWrite;
            scanBar.dstAccess = ComputeAccessMask::StorageRead;
            scanBar.externalRetain = true;
            (void)PushBackGrowing(barriers, scanBar);
            ++m_contentVersion;
        }

        // Pass 2: Hierarchical Workgroup Exclusive Prefix Scan.
        Array<uint32_t> prefix(m_allocator);
        uint32_t scanPasses = 0u;
        const Result<uint32_t> scanRes =
            KernelExclusivePrefixScan(aliveBits.AsSpan(), wg, m_allocator, prefix, &scanPasses);
        if (scanRes.IsErr()) {
            return Result<void>::Failure(scanRes.GetError());
        }

        if (recordDiagnostics) {
            (void)PushBackGrowing(dispatches, ComputeDispatchRecord{
                ComputeKernelPassKind::PrefixScanLocal, em.groupId, em.desc.emitterId, wg,
                ComputeWorkgroupCount(em.desc.maxParticles, wg), prevAlive, true, targetStep});
            if (scanPasses > 1u) {
                (void)PushBackGrowing(dispatches, ComputeDispatchRecord{
                    ComputeKernelPassKind::PrefixScanBlocks, em.groupId, em.desc.emitterId, wg, 1u,
                    ComputeWorkgroupCount(em.desc.maxParticles, wg), true, targetStep});
                (void)PushBackGrowing(dispatches, ComputeDispatchRecord{
                    ComputeKernelPassKind::PrefixAddBack, em.groupId, em.desc.emitterId, wg,
                    ComputeWorkgroupCount(em.desc.maxParticles, wg), prevAlive, true, targetStep});
            }
        }

        // Pass 3: Stable Compaction into writePage.
        const Result<uint32_t> compRes =
            KernelStableCompact(readPage, aliveBits.AsSpan(), prefix.AsSpan(), staging.AsSpan(), targetStep, writePage);
        if (compRes.IsErr()) {
            return Result<void>::Failure(compRes.GetError());
        }

        if (recordDiagnostics) {
            (void)PushBackGrowing(dispatches, ComputeDispatchRecord{
                ComputeKernelPassKind::StableCompact, em.groupId, em.desc.emitterId, wg,
                ComputeWorkgroupCount(em.desc.maxParticles, wg), prevAlive, true, targetStep});
        }

        // Pass 4: Ordered Normal Emission for (tPrev, tCur].
        Array<ComputeSpawnRequest> normalSpawns(m_allocator);

        // 4a. Time-rate emission.
        if (em.desc.spawnRate > 0.0f) {
            const double effectiveRate =
                rateScaleActive ? (static_cast<double>(em.desc.spawnRate) *
                                   static_cast<double>(activeOverrides.emissionRateScale))
                                : static_cast<double>(em.desc.spawnRate);
            if (effectiveRate > 0.0) {
                const double integral = effectiveRate * static_cast<double>(m_stepDt);
                const double accum = em.candidateRateResidual + integral;
                const uint32_t rateCount = static_cast<uint32_t>(floor(accum));
                em.candidateRateResidual = accum - static_cast<double>(rateCount);
                for (uint32_t k = 1u; k <= rateCount; ++k) {
                    const double frac =
                        integral > 1e-12 ? ((static_cast<double>(k) - (accum - integral)) / integral) : 1.0;
                    const float f = static_cast<float>(frac < 0.0 ? 0.0 : (frac > 1.0 ? 1.0 : frac));
                    const Vec2 interpAnchor(prevAnchor.x + (curAnchor.x - prevAnchor.x) * f,
                                            prevAnchor.y + (curAnchor.y - prevAnchor.y) * f);
                    ComputeSpawnRequest req{};
                    req.position = effectiveLocalSpace
                                       ? em.desc.initialPositionOffset
                                       : Vec2(interpAnchor.x + em.desc.initialPositionOffset.x,
                                              interpAnchor.y + em.desc.initialPositionOffset.y);
                    req.velocity = em.desc.initialVelocity;
                    req.lifetime = em.desc.lifetimeSeconds;
                    req.expireStepDelta = em.expireStepDelta;
                    req.rotation = em.desc.initialRotation;
                    req.angularVelocity = em.desc.angularVelocity;
                    req.size = em.desc.initialSize;
                    req.colorRGBA = em.desc.initialColorRGBA;
                    (void)PushBackGrowing(normalSpawns, req);
                }
            }
        }

        // 4b. Scheduled Bursts firing in (tPrev, tCur].
        for (uint32_t b = 0u; b < em.desc.burstCount; ++b) {
            const ComputeBurstSpec& bs = em.desc.bursts[b];
            while (em.candidateBurstCyclesFired[b] < bs.cycles) {
                const uint32_t cyc = em.candidateBurstCyclesFired[b];
                const double burstT =
                    static_cast<double>(bs.timeSeconds) + static_cast<double>(cyc) * static_cast<double>(bs.intervalSeconds);
                if (burstT <= tPrev + 1e-9) {
                    // Already before this interval (e.g. t == 0 handled in step 0).
                    ++em.candidateBurstCyclesFired[b];
                    continue;
                }
                if (burstT > tCur + 1e-9) {
                    break;
                }
                ++em.candidateBurstCyclesFired[b];
                const double frac = (burstT - tPrev) / static_cast<double>(m_stepDt);
                const float f = static_cast<float>(frac < 0.0 ? 0.0 : (frac > 1.0 ? 1.0 : frac));
                const Vec2 interpAnchor(prevAnchor.x + (curAnchor.x - prevAnchor.x) * f,
                                        prevAnchor.y + (curAnchor.y - prevAnchor.y) * f);
                const uint32_t burstCount =
                    ScaleComputeSpawnCount(bs.count, activeOverrides.emissionRateScale, rateScaleActive);
                for (uint32_t k = 0u; k < burstCount; ++k) {
                    ComputeSpawnRequest req{};
                    req.position = effectiveLocalSpace
                                       ? em.desc.initialPositionOffset
                                       : Vec2(interpAnchor.x + em.desc.initialPositionOffset.x,
                                              interpAnchor.y + em.desc.initialPositionOffset.y);
                    req.velocity = em.desc.initialVelocity;
                    req.lifetime = em.desc.lifetimeSeconds;
                    req.expireStepDelta = em.expireStepDelta;
                    req.rotation = em.desc.initialRotation;
                    req.angularVelocity = em.desc.angularVelocity;
                    req.size = em.desc.initialSize;
                    uint32_t c = em.desc.initialColorRGBA;
                    if (em.desc.alphaOverLife.keyCount > 0u) {
                        c = ScaleAlphaRGBA8(c, EvalRuntimeAlpha0(em.desc.alphaOverLife));
                    }
                    req.colorRGBA = c;
                    if (!PushBackGrowing(normalSpawns, req)) {
                        return Result<void>::Failure(
                            MakeRuntimeError(ErrorCode::OutOfMemory, "burst spawn request push failed", 20u));
                    }
                }
            }
        }

        em.candidateLastSpawnCount = static_cast<uint32_t>(normalSpawns.Size());
        if (!normalSpawns.IsEmpty()) {
            uint64_t dropped = 0u;
            const Result<uint32_t> emitRes = KernelNormalEmit(writePage, normalSpawns.AsSpan(), targetStep, dropped);
            if (emitRes.IsErr()) {
                return Result<void>::Failure(emitRes.GetError());
            }
            em.candidateTotalDropped += dropped;

            if (recordDiagnostics) {
                (void)PushBackGrowing(dispatches, ComputeDispatchRecord{
                    ComputeKernelPassKind::NormalEmit, em.groupId, em.desc.emitterId, wg, 1u,
                    static_cast<uint32_t>(normalSpawns.Size()), true, targetStep});
            }
        }
    }

    // Phase B: Sub-Emitter Cascade (after ALL emitters have compacted & accepted normal emissions).
    // Plans 2-level death-cascade dispatches via BuildTwoLevelCascadeDispatchPlan in deterministic
    // topological order (depth 1 before depth 2), safely clamping fan-out without overflowing buffers.
    if (!stepDeathEvents.IsEmpty()) {
        struct PendingCascadeTarget {
            uint32_t emitterIdx = 0u;
            ComputeCascadeLevelInput input{};
        };
        FixedArray<PendingCascadeTarget, kMaxComputeEmittersPerEffect> targets{};
        uint32_t targetCount = 0u;

        for (uint32_t ord = 0u; ord < m_groupGraph.emitterCount; ++ord) {
            const uint32_t i = m_groupGraph.topologicalOrder[ord];
            const EmitterState& child = m_emitters[i];
            if (child.desc.deathParentEmitterId == 0u || child.cascadeDepth == 0u ||
                child.cascadeDepth > m_cascadeDispatchLimits.maxDepth) {
                continue;
            }
            uint32_t incomingEvents = 0u;
            for (size_t e = 0u; e < stepDeathEvents.Size(); ++e) {
                if (stepDeathEvents[e].childEmitterId == child.desc.emitterId) {
                    ++incomingEvents;
                }
            }
            if (incomingEvents == 0u) {
                continue;
            }
            const StatePageBuffer& childWritePage = useCandidateAAsRead ? child.candidatePageB : child.candidatePageA;
            const uint32_t childAlive = childWritePage.ReadHeader().aliveCount;
            const uint32_t childRem =
                child.desc.maxParticles > childAlive ? (child.desc.maxParticles - childAlive) : 0u;

            PendingCascadeTarget t{};
            t.emitterIdx = i;
            t.input.cascadeDepth = child.cascadeDepth;
            t.input.parentEmitterId = child.desc.deathParentEmitterId;
            t.input.childEmitterId = child.desc.emitterId;
            t.input.incomingDeathEventCount = incomingEvents;
            t.input.spawnCountPerDeath = child.desc.deathSpawnCount;
            t.input.childRemainingCapacity = childRem;
            t.input.inheritVelocity = child.desc.deathInheritVelocity;
            targets[targetCount++] = t;
        }

        if (targetCount > 0u) {
            FixedArray<bool, kMaxComputeEmittersPerEffect> consumed{};
            for (uint32_t c = 0u; c < kMaxComputeEmittersPerEffect; ++c) {
                consumed[c] = false;
            }

            uint32_t remainingStepFanOut = m_cascadeDispatchLimits.maxTotalFanOutPerStep;
            ComputeCascadeDispatchPlan stepAggregatePlan{};
            bool hasStepPlan = false;

            for (uint32_t a = 0u; a < targetCount; ++a) {
                if (consumed[a]) {
                    continue;
                }
                consumed[a] = true;

                ComputeCascadeLevelInput batchInputs[kComputeMaxCascadeLevels]{};
                uint32_t batchTargets[kComputeMaxCascadeLevels]{};
                uint32_t batchCount = 0u;
                batchInputs[batchCount] = targets[a].input;
                batchTargets[batchCount] = a;
                ++batchCount;

                // Pair depth-1 with a depth-2 descendant (or next depth-2 level) in the same 2-level plan.
                if (targets[a].input.cascadeDepth == 1u) {
                    int32_t pairedIdx = -1;
                    for (uint32_t b = a + 1u; b < targetCount; ++b) {
                        if (!consumed[b] && targets[b].input.cascadeDepth == 2u &&
                            targets[b].input.parentEmitterId == targets[a].input.childEmitterId) {
                            pairedIdx = static_cast<int32_t>(b);
                            break;
                        }
                    }
                    if (pairedIdx < 0) {
                        for (uint32_t b = a + 1u; b < targetCount; ++b) {
                            if (!consumed[b] && targets[b].input.cascadeDepth == 2u) {
                                pairedIdx = static_cast<int32_t>(b);
                                break;
                            }
                        }
                    }
                    if (pairedIdx >= 0) {
                        const uint32_t ub = static_cast<uint32_t>(pairedIdx);
                        consumed[ub] = true;
                        batchInputs[batchCount] = targets[ub].input;
                        batchTargets[batchCount] = ub;
                        ++batchCount;
                    }
                }

                ComputeCascadeDispatchLimits batchLimits = m_cascadeDispatchLimits;
                batchLimits.maxTotalFanOutPerStep = remainingStepFanOut;

                ComputeCascadeDispatchPlan batchPlan{};
                const Result<void> planRes = BuildTwoLevelCascadeDispatchPlan(
                    Span<const ComputeCascadeLevelInput>(batchInputs, batchCount), batchLimits, batchPlan);
                if (planRes.IsErr()) {
                    return planRes;
                }

                uint32_t batchFanOutUsed = 0u;
                for (uint32_t l = 0u; l < batchPlan.levelCount; ++l) {
                    batchFanOutUsed += batchPlan.levels[l].fanOutClampedChildren;
                }
                remainingStepFanOut =
                    batchFanOutUsed <= remainingStepFanOut ? (remainingStepFanOut - batchFanOutUsed) : 0u;

                if (!hasStepPlan) {
                    stepAggregatePlan = batchPlan;
                    hasStepPlan = true;
                } else {
                    stepAggregatePlan.totalAcceptedChildren += batchPlan.totalAcceptedChildren;
                    stepAggregatePlan.totalDroppedFanOutChildren += batchPlan.totalDroppedFanOutChildren;
                    stepAggregatePlan.totalDroppedPoolFullChildren += batchPlan.totalDroppedPoolFullChildren;
                    stepAggregatePlan.totalDispatchGroups += batchPlan.totalDispatchGroups;
                    stepAggregatePlan.anyLevelClamped =
                        stepAggregatePlan.anyLevelClamped || batchPlan.anyLevelClamped;
                }

                for (uint32_t l = 0u; l < batchPlan.levelCount; ++l) {
                    const ComputeCascadeLevelDispatchParams& lvl = batchPlan.levels[l];
                    EmitterState& child = m_emitters[targets[batchTargets[l]].emitterIdx];
                    child.candidateHasCascadeLevel = true;
                    child.candidateCascadeLevelParams = lvl;

                    StatePageBuffer& childWritePage =
                        useCandidateAAsRead ? child.candidatePageB : child.candidatePageA;
                    ComputeChildSpawnTemplate tmpl{};
                    tmpl.lifetime = child.desc.lifetimeSeconds;
                    tmpl.expireStepDelta = child.expireStepDelta;
                    tmpl.baseVelocity = child.desc.initialVelocity;
                    tmpl.baseSize = child.desc.initialSize;
                    tmpl.baseColorRGBA = child.desc.initialColorRGBA;
                    tmpl.rotation = child.desc.initialRotation;
                    tmpl.angularVelocity = child.desc.angularVelocity;

                    ComputeCascadeLimits effLimits = m_cascadeLimits;
                    if (m_cascadeDispatchLimits.maxDepth < effLimits.maxDepth) {
                        effLimits.maxDepth = m_cascadeDispatchLimits.maxDepth;
                    }
                    if (m_cascadeDispatchLimits.maxQueueEventsPerLevel < effLimits.maxQueueEvents) {
                        effLimits.maxQueueEvents = m_cascadeDispatchLimits.maxQueueEventsPerLevel;
                    }

                    const uint64_t prevPoolDrop = cascadeStats.droppedPoolFull;
                    Result<uint32_t> casRes = Result<uint32_t>::Success(0u);
                    if (lvl.droppedFanOutChildren == 0u) {
                        casRes = KernelCascadeCollectAndEmit(stepDeathEvents.AsSpan(), child.desc.emitterId, tmpl,
                                                             effLimits, targetStep, m_allocator, childWritePage,
                                                             cascadeStats);
                    } else {
                        // Clamp death event fan-out in canonical order to match lvl.fanOutClampedChildren exactly.
                        Array<ComputeDeathEvent> boundedEvents(m_allocator);
                        if (!boundedEvents.Reserve(lvl.boundedDeathEventCount)) {
                            return Result<void>::Failure(MakeRuntimeError(
                                ErrorCode::OutOfMemory, "cascade bounded event buffer reserve failed", 21u));
                        }
                        for (size_t e = 0u; e < stepDeathEvents.Size(); ++e) {
                            if (stepDeathEvents[e].childEmitterId == child.desc.emitterId) {
                                if (!PushBackGrowing(boundedEvents, stepDeathEvents[e])) {
                                    return Result<void>::Failure(MakeRuntimeError(
                                        ErrorCode::OutOfMemory, "cascade bounded event push failed", 22u));
                                }
                            }
                        }
                        for (size_t sIdx = 1u; sIdx < boundedEvents.Size(); ++sIdx) {
                            const ComputeDeathEvent key = boundedEvents[sIdx];
                            size_t j = sIdx;
                            while (j > 0u && DeathEventOrderLess(key, boundedEvents[j - 1u])) {
                                boundedEvents[j] = boundedEvents[j - 1u];
                                --j;
                            }
                            boundedEvents[j] = key;
                        }
                        Array<ComputeDeathEvent> clampedEvents(m_allocator);
                        if (!clampedEvents.Reserve(lvl.boundedDeathEventCount)) {
                            return Result<void>::Failure(MakeRuntimeError(
                                ErrorCode::OutOfMemory, "cascade clamped event reserve failed", 23u));
                        }
                        uint32_t fanBudget = lvl.fanOutClampedChildren;
                        const size_t maxEv = boundedEvents.Size() <= lvl.boundedDeathEventCount
                                                 ? boundedEvents.Size()
                                                 : static_cast<size_t>(lvl.boundedDeathEventCount);
                        for (size_t e = 0u; e < maxEv; ++e) {
                            ComputeDeathEvent ev = boundedEvents[e];
                            if (fanBudget == 0u) {
                                ++cascadeStats.droppedStepQuota;
                                continue;
                            }
                            if (ev.spawnCount > fanBudget) {
                                ev.spawnCount = fanBudget;
                                fanBudget = 0u;
                            } else {
                                fanBudget -= ev.spawnCount;
                            }
                            if (ev.spawnCount > 0u) {
                                (void)clampedEvents.TryPushBack(ev);
                            }
                        }
                        if (boundedEvents.Size() > maxEv) {
                            cascadeStats.droppedQueueCap += static_cast<uint64_t>(boundedEvents.Size() - maxEv);
                        }
                        if (!clampedEvents.IsEmpty()) {
                            casRes = KernelCascadeCollectAndEmit(clampedEvents.AsSpan(), child.desc.emitterId, tmpl,
                                                                 effLimits, targetStep, m_allocator, childWritePage,
                                                                 cascadeStats);
                        }
                    }
                    if (casRes.IsErr()) {
                        return Result<void>::Failure(casRes.GetError());
                    }
                    child.candidateTotalDropped += (cascadeStats.droppedPoolFull - prevPoolDrop);

                    if (recordDiagnostics && lvl.dispatchGroupsX > 0u && casRes.Value() > 0u) {
                        (void)PushBackGrowing(dispatches,
                                              BuildCascadeLevelDispatchRecord(lvl, child.groupId, targetStep));
                    }
                }
            }

            if (hasStepPlan) {
                roundCascadePlan = stepAggregatePlan;
                roundCascadeSubstep = targetStep;
            }
        }
    }

    // Phase C: Trail / Ribbon history expiration & sampling (runs even after source dies so tail ages cleanly!).
    for (size_t i = 0u; i < m_emitters.Size(); ++i) {
        EmitterState& em = m_emitters[i];
        if (!em.desc.hasTrail) {
            continue;
        }
        StatePageBuffer& writePage = useCandidateAAsRead ? em.candidatePageB : em.candidatePageA;
        em.candidateTrail.ExpireAtStep(targetStep);

        const StatePageHeader hdr = writePage.ReadHeader();
        for (uint32_t p = 0u; p < hdr.aliveCount; ++p) {
            const ComputeParticleRecord rec = writePage.ReadParticle(p);
            const Result<bool> tr = em.candidateTrail.AppendTrailSample(
                1u, m_playGeneration, em.desc.emitterId, rec.birthSeq, targetStep, rec.position,
                em.desc.trailConfig.defaultWidth, rec.colorRGBA);
            if (tr.IsErr()) {
                return Result<void>::Failure(tr.GetError());
            }
        }
        if (recordDiagnostics) {
            const uint32_t wg = em.desc.workgroupSize > 0u ? em.desc.workgroupSize : kDefaultWorkgroupSize;
            (void)PushBackGrowing(dispatches, ComputeDispatchRecord{
                ComputeKernelPassKind::TrailUpdate, em.groupId, em.desc.emitterId, wg, 1u,
                em.candidateTrail.LivePointCount(), true, targetStep});
        }
    }

    // Phase D: Per-group drain latch evaluation at the end of EVERY substep (particle-runtime.md §4).
    for (uint32_t g = 0u; g < m_groupGraph.groupCount; ++g) {
        const ComputeDependencyGroup& grp = m_groupGraph.groups[g];
        DrainCheckInputs dci{};
        dci.substepIndex = targetStep;
        for (uint32_t m = 0u; m < grp.memberCount; ++m) {
            const EmitterState& em = m_emitters[grp.memberIndices[m]];
            const StatePageBuffer& writePage = useCandidateAAsRead ? em.candidatePageB : em.candidatePageA;
            dci.aliveParticles += writePage.ReadHeader().aliveCount;
            if (em.desc.hasTrail) {
                dci.liveTrailPoints += em.candidateTrail.LivePointCount();
            }
            if (EmitterHasFutureEmission(em, targetStep)) {
                dci.hasFutureScheduledEmission = true;
            }
            if (em.desc.looping) {
                dci.loopingActive = true;
            }
        }
        // Pending cascade events were consumed in Phase B above; none remain pending for this substep.
        dci.pendingCascadeEvents = 0u;
        drainCoord.RecordGroupSubstep(g, dci);
    }

    return Result<void>::Success();
}

Result<ComputeRoundResult> ComputeParticleRuntime::AdvanceSubsteps(
    uint32_t substepCount, Span<const ComputeAnchorSample> stepBoundaryAnchors,
    const ComputeRoundFaultInjection& fault) noexcept {
    if (!m_initialized) {
        return Result<ComputeRoundResult>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "ComputeParticleRuntime uninitialized", 30u));
    }
    if (m_deviceState == ComputeRuntimeDeviceState::DeviceLost) {
        return Result<ComputeRoundResult>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost: refusing compute simulation advance", 31u));
    }
    if (m_deviceState == ComputeRuntimeDeviceState::PresentPending) {
        return Result<ComputeRoundResult>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "presentation pending: call RetryPresentationOnly instead of re-simulating", 32u));
    }

    // Zero-step advance: strict no-op for simulation (no emission, no RNG/cursor advance),
    // but allows redraw & pending summary retry (particle-compute.md §4, particle-runtime.md §4.2).
    if (substepCount == 0u) {
        if (m_drainCoordinator.HasPendingSummaryRetry()) {
            const rhi::SubmissionToken tok{m_submitId > 0u ? m_submitId : 1u,
                                           DeviceEpochFromGeneration(m_caps.deviceGeneration)};
            m_drainCoordinator.TrySubmitSummaries(m_advanceSeq, m_submitId, tok);
        }
        ComputeRoundResult noop{};
        noop.startStep = m_committedStep;
        noop.endStep = m_committedStep;
        noop.submitId = m_submitId;
        noop.advanceSeq = m_advanceSeq;
        noop.submissionToken = rhi::SubmissionToken{m_submitId, DeviceEpochFromGeneration(m_caps.deviceGeneration)};
        noop.substepsExecuted = 0u;
        noop.simulationCommitted = true;
        noop.presentationSucceeded = true;
        return Result<ComputeRoundResult>::Success(noop);
    }

    if (!m_stepZeroExecuted) {
        const Vec2 initPos = !stepBoundaryAnchors.IsEmpty() ? stepBoundaryAnchors[0u].position : Vec2(0.0f, 0.0f);
        const Result<ComputeRoundResult> zRes = InitializeStepZero(initPos);
        if (zRes.IsErr()) {
            return zRes;
        }
    }

    // Preflight anchor history capacity for continuous recovery before touching any candidate state.
    if (m_recoveryPolicy == ComputeRecoveryPolicy::Continuous &&
        (m_anchorHistory.Size() + static_cast<size_t>(substepCount)) > kMaxAnchorHistorySamples) {
        return Result<ComputeRoundResult>::Failure(
            MakeRuntimeError(ErrorCode::OutOfCapacity, "bounded recovery anchor history capacity exceeded", 33u));
    }

    // Clone committed pages & cursors into candidateA (leaving committedPage untouched on any failure!).
    for (size_t i = 0u; i < m_emitters.Size(); ++i) {
        EmitterState& em = m_emitters[i];
        const Result<void> cp = em.candidatePageA.CopyFrom(em.committedPage);
        if (cp.IsErr()) {
            return Result<ComputeRoundResult>::Failure(cp.GetError());
        }
        if (em.desc.hasTrail) {
            const Result<void> ct = em.candidateTrail.CopyFrom(em.committedTrail);
            if (ct.IsErr()) {
                return Result<ComputeRoundResult>::Failure(ct.GetError());
            }
        }
        em.candidateTotalDropped = em.committedTotalDropped;
        em.candidateRateResidual = em.committedRateResidual;
        em.candidateLastSpawnCount = 0u;
        em.candidateHasCascadeLevel = false;
        em.candidateCascadeLevelParams = ComputeCascadeLevelDispatchParams{};
        em.candidateBurstCyclesFired = em.committedBurstCyclesFired;
    }

    Array<ComputeDispatchRecord> candDispatches(m_allocator);
    Array<ComputeBarrierRecord> candBarriers(m_allocator);
    ComputeCascadeStats candCascade = m_cascadeStats;
    ComputeCascadeDispatchPlan candCascadePlan{};
    uint64_t candCascadeSubstep = 0u;
    DrainCompletionCoordinator candDrain = m_drainCoordinator;
    ComputeInstanceConfigSnapshot candConfig = m_hasStagedConfig ? m_stagedConfig : m_committedConfig;

    bool readFromA = true;
    Vec2 prevAnchor = m_lastCommittedAnchor;
    const uint64_t startStep = m_committedStep;

    for (uint32_t s = 0u; s < substepCount; ++s) {
        const uint64_t targetStep = startStep + static_cast<uint64_t>(s) + 1u;
        Vec2 curAnchor = prevAnchor;
        if (s < stepBoundaryAnchors.Size()) {
            curAnchor = stepBoundaryAnchors[s].position;
        } else if (!stepBoundaryAnchors.IsEmpty()) {
            curAnchor = stepBoundaryAnchors[stepBoundaryAnchors.Size() - 1u].position;
        }

        const Result<void> stepRes = ExecuteSingleSubstepOnCandidates(
            targetStep, prevAnchor, curAnchor, readFromA, true, candConfig.dynamicOverrides, candDispatches,
            candBarriers, candCascade, candCascadePlan, candCascadeSubstep, candDrain);
        if (stepRes.IsErr()) {
            // Failure before submit: committed pages, config & cursor remain completely intact!
            return Result<ComputeRoundResult>::Failure(stepRes.GetError());
        }
        readFromA = !readFromA;
        prevAnchor = curAnchor;
    }

    // Finalize preflight barrier checks (ComputeWrite -> VertexShaderRead, IndirectRead, TransferRead for summary).
    for (size_t i = 0u; i < m_emitters.Size(); ++i) {
        const EmitterState& em = m_emitters[i];
        if (!fault.omitVsReadBarrier) {
            ComputeBarrierRecord vsBar{};
            vsBar.buffer = em.stateBufferHandle;
            vsBar.offsetBytes = 0u;
            vsBar.sizeBytes = em.layout.alignedPageStrideBytes;
            vsBar.srcContentVersion = m_contentVersion;
            vsBar.dstContentVersion = m_contentVersion;
            vsBar.srcStage = ComputeStageMask::ComputeShader;
            vsBar.dstStage = ComputeStageMask::VertexShader;
            vsBar.srcAccess = ComputeAccessMask::StorageWrite;
            vsBar.dstAccess = ComputeAccessMask::StorageRead;
            vsBar.externalRetain = true;
            (void)PushBackGrowing(candBarriers, vsBar);
        }
        if (m_caps.supportsSingleDrawIndexedIndirect && !fault.omitIndirectBarrier) {
            ComputeBarrierRecord indBar{};
            indBar.buffer = em.indirectBufferHandle;
            indBar.offsetBytes = 0u;
            indBar.sizeBytes = sizeof(DrawIndexedIndirectArgs);
            indBar.srcContentVersion = m_contentVersion;
            indBar.dstContentVersion = m_contentVersion;
            indBar.srcStage = ComputeStageMask::ComputeShader;
            indBar.dstStage = ComputeStageMask::DrawIndirect;
            indBar.srcAccess = ComputeAccessMask::StorageWrite;
            indBar.dstAccess = ComputeAccessMask::IndirectRead;
            indBar.externalRetain = false;
            (void)PushBackGrowing(candBarriers, indBar);
        }
    }

    // Drain summary write -> TransferRead -> HostRead barrier.
    if (!m_emitters.IsEmpty()) {
        ComputeBarrierRecord sumBar{};
        sumBar.buffer = m_emitters[0u].stateBufferHandle;
        sumBar.offsetBytes = 0u;
        sumBar.sizeBytes = sizeof(ComputeCompletionSummary);
        sumBar.srcStage = ComputeStageMask::ComputeShader;
        sumBar.dstStage = ComputeStageMask::Transfer;
        sumBar.srcAccess = ComputeAccessMask::StorageWrite;
        sumBar.dstAccess = ComputeAccessMask::TransferRead;
        (void)PushBackGrowing(candBarriers, sumBar);

        ComputeBarrierRecord hostBar{};
        hostBar.buffer = m_emitters[0u].stateBufferHandle;
        hostBar.offsetBytes = 0u;
        hostBar.sizeBytes = sizeof(ComputeCompletionSummary);
        hostBar.srcStage = ComputeStageMask::Transfer;
        hostBar.dstStage = ComputeStageMask::Host;
        hostBar.srcAccess = ComputeAccessMask::TransferWrite;
        hostBar.dstAccess = ComputeAccessMask::HostRead;
        (void)PushBackGrowing(candBarriers, hostBar);

        (void)PushBackGrowing(candDispatches, ComputeDispatchRecord{
            ComputeKernelPassKind::WriteDrainSummary, 0u, 0u, 1u, 1u, m_groupGraph.groupCount, true,
            startStep + substepCount});
    }

    // Fault injection: Fail BEFORE submit -> preserve old committed pages, config, and cursor!
    if (fault.failBeforeSubmit) {
        return Result<ComputeRoundResult>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "injected pre-submit failure (committed state preserved)", 34u));
    }

    // All preflight checks passed: prepare candidate uniform snapshots before mutating committed state!
    const bool finalIsInA = readFromA; // readFromA flipped after each substep, so final written page is in A iff readFromA is true
    ComputeInstanceConfigSnapshot nextConfig = candConfig;
    if (m_hasStagedConfig) {
        nextConfig.configRevision = m_committedConfig.configRevision + 1u;
    }
    Array<ComputeEmitterUniformSnapshot> candEmitterSnaps(m_allocator);
    Array<ComputeGroupUniformSnapshot> candGroupSnaps(m_allocator);
    const Result<void> snapRes = BuildUniformSnapshots(nextConfig, startStep + static_cast<uint64_t>(substepCount),
                                                       true, finalIsInA, candEmitterSnaps, candGroupSnaps);
    if (snapRes.IsErr()) {
        return Result<ComputeRoundResult>::Failure(snapRes.GetError());
    }

    // Atomically publish the final candidate page, config, cascade plan & packed uniform snapshots.
    for (size_t i = 0u; i < m_emitters.Size(); ++i) {
        EmitterState& em = m_emitters[i];
        const StatePageBuffer& finalCand = finalIsInA ? em.candidatePageA : em.candidatePageB;
        const Result<void> cp = em.committedPage.CopyFrom(finalCand);
        if (cp.IsErr()) {
            return Result<ComputeRoundResult>::Failure(cp.GetError());
        }
        if (em.desc.hasTrail) {
            const Result<void> ct = em.committedTrail.CopyFrom(em.candidateTrail);
            if (ct.IsErr()) {
                return Result<ComputeRoundResult>::Failure(ct.GetError());
            }
        }
        em.committedTotalDropped = em.candidateTotalDropped;
        em.committedRateResidual = em.candidateRateResidual;
        em.committedLastSpawnCount = em.candidateLastSpawnCount;
        em.committedHasCascadeLevel = em.candidateHasCascadeLevel;
        em.committedCascadeLevelParams = em.candidateCascadeLevelParams;
        em.committedBurstCyclesFired = em.candidateBurstCyclesFired;
    }

    // Record anchor history samples for continuous device-lost recovery.
    for (uint32_t s = 0u; s < substepCount; ++s) {
        const uint64_t targetStep = startStep + static_cast<uint64_t>(s) + 1u;
        Vec2 anc = m_lastCommittedAnchor;
        if (s < stepBoundaryAnchors.Size()) {
            anc = stepBoundaryAnchors[s].position;
        } else if (!stepBoundaryAnchors.IsEmpty()) {
            anc = stepBoundaryAnchors[stepBoundaryAnchors.Size() - 1u].position;
        }
        (void)m_anchorHistory.TryPushBack(ComputeAnchorSample{targetStep, anc});
    }

    m_lastCommittedAnchor = prevAnchor;
    m_committedStep = startStep + static_cast<uint64_t>(substepCount);
    ++m_advanceSeq;
    ++m_submitId;
    m_cascadeStats = candCascade;
    m_lastRoundCascadePlan = candCascadePlan;
    m_lastRoundCascadeSubstep = candCascadeSubstep;
    if (m_hasStagedConfig) {
        m_committedConfig = nextConfig;
        m_stagedConfig = nextConfig;
        m_hasStagedConfig = false;
    }
    m_emitterUniformSnapshots = std::move(candEmitterSnaps);
    m_groupUniformSnapshots = std::move(candGroupSnaps);
    m_drainCoordinator = std::move(candDrain);
    m_lastRoundDispatches = std::move(candDispatches);
    m_lastRoundBarriers = std::move(candBarriers);

    const rhi::SubmissionToken tok{m_submitId, DeviceEpochFromGeneration(m_caps.deviceGeneration)};
    m_drainCoordinator.TrySubmitSummaries(m_advanceSeq, m_submitId, tok);

    ComputeRoundResult round{};
    round.startStep = startStep;
    round.endStep = m_committedStep;
    round.submitId = m_submitId;
    round.advanceSeq = m_advanceSeq;
    round.submissionToken = tok;
    round.substepsExecuted = substepCount;
    round.simulationCommitted = true;

    if (fault.failPresentAfterSubmit) {
        // Simulation was accepted by the device; ONLY presentation failed -> prohibit re-simulating
        // and block stale slot reuse until presentation is retried and resolved!
        m_deviceState = ComputeRuntimeDeviceState::PresentPending;
        m_drainCoordinator.MarkPostDispatchDrawFailed(m_submitId);
        round.presentationSucceeded = false;
        return Result<ComputeRoundResult>::Success(round);
    }

    round.presentationSucceeded = true;
    return Result<ComputeRoundResult>::Success(round);
}

Result<void> ComputeParticleRuntime::RetryPresentationOnly() noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "runtime uninitialized", 40u));
    }
    if (m_deviceState == ComputeRuntimeDeviceState::DeviceLost) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::DeviceLost, "device lost during present retry", 41u));
    }
    if (m_deviceState == ComputeRuntimeDeviceState::PresentPending) {
        m_deviceState = ComputeRuntimeDeviceState::Ready;
        m_drainCoordinator.ResolvePostDispatchDrawFailure(m_submitId);
    }
    return Result<void>::Success();
}

Result<void> ComputeParticleRuntime::ExtractForViewport(const ComputeViewportRequest& request,
                                                        ComputeViewportOutput& outOutput,
                                                        const ComputeRoundFaultInjection& fault) const noexcept {
    outOutput.Clear();
    if (!m_initialized) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "runtime uninitialized", 50u));
    }
    if (m_deviceState == ComputeRuntimeDeviceState::DeviceLost) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost: refusing stale compute viewport extraction", 51u));
    }

    outOutput.viewportId = request.viewportId;
    outOutput.committedStep = m_committedStep;
    outOutput.submitId = m_submitId;
    outOutput.deviceGeneration = m_caps.deviceGeneration;
    outOutput.isMirrorUi = request.isMirrorUi;

    if (!outOutput.emitterDraws.Reserve(m_emitters.Size())) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "viewport emitterDraws reserve failed", 52u));
    }

    const ComputeDynamicOverrides& drawOv = m_committedConfig.dynamicOverrides;
    const ComputeViewportRect2D uniformViewport = ResolveViewportForUniforms(request.viewport);

    for (size_t i = 0u; i < m_emitters.Size(); ++i) {
        const EmitterState& em = m_emitters[i];
        const ComputeGroupPlanDecision& dec = m_planReport.groupDecisions[em.groupId];

        ComputeEmitterViewportDraw draw{};
        draw.emitterId = em.desc.emitterId;
        draw.groupId = em.groupId;
        draw.executionPath = dec.selectedPath;
        draw.drawMode = dec.drawMode;

        const Result<void> visInit = draw.visibleList.Initialize(m_allocator, em.desc.maxParticles);
        if (visInit.IsErr()) {
            outOutput.Clear();
            return visInit;
        }
        const bool effectiveLocalSpace =
            em.desc.localSpace || ((drawOv.simSpaceFlags & ComputeSimSpace_Local) != 0u);
        const Vec2 effectiveLocalOrigin =
            ((drawOv.simSpaceFlags & ComputeSimSpace_Local) != 0u) ? drawOv.localSpaceOrigin : m_lastCommittedAnchor;
        const Result<void> visRes = KernelBuildVisibleList(
            em.committedPage, request.viewport, effectiveLocalOrigin, effectiveLocalSpace, m_committedStep, m_stepDt,
            request.sortMode, em.desc.workgroupSize, m_allocator, draw.visibleList);
        if (visRes.IsErr()) {
            outOutput.Clear();
            return visRes;
        }

        if (i < m_emitterUniformSnapshots.Size()) {
            draw.simUniforms = m_emitterUniformSnapshots[i].simUniforms;
        }
        const Result<void> packDrawRes = PackComputeDrawUniforms(
            uniformViewport, true, draw.visibleList.visibleCount, m_committedStep, m_stepDt, em.desc.emitterId, m_seed,
            m_committedConfig.dynamicOverrides, m_committedConfig.stretchBillboard, m_committedConfig.flipbook,
            draw.drawUniforms);
        if (packDrawRes.IsErr()) {
            outOutput.Clear();
            return packDrawRes;
        }

        ComputeOutputCommonKey key{};
        key.worldKey = m_worldKey;
        key.instanceId = m_instanceId;
        key.playGeneration = m_playGeneration;
        key.groupId = em.groupId;
        key.nodeId = em.desc.emitterId;
        key.outputIndex = 0u;
        key.viewportId = request.viewportId;
        key.targetVersion = request.targetVersion;
        key.sortSegment = em.desc.outputOrder;
        key.clipRect = request.viewport;
        key.deviceGeneration = m_caps.deviceGeneration;
        key.layoutDigest = em.layout.layoutDigest;
        key.leaseId = m_submitId + 1u;

        const uint64_t visBytes = static_cast<uint64_t>(em.desc.maxParticles) * sizeof(uint32_t);
        const bool hasVsBar = !fault.omitVsReadBarrier;
        draw.directDraw = BuildComputeDirectDrawDescriptor(
            key, em.stateBufferHandle, 0u, em.layout.alignedPageStrideBytes, em.layout.alignedPageStrideBytes,
            em.visibleBufferHandle, 0u, visBytes > 0u ? visBytes : 4u, visBytes > 0u ? visBytes : 4u,
            em.desc.maxParticles, draw.visibleList.visibleCount, hasVsBar);

        if (dec.selectedPath == ComputeExecutionPath::ComputeGpu) {
            const Result<void> pfDirect = PreflightComputeDirectDraw(draw.directDraw, m_caps, em.layout.layoutDigest);
            if (pfDirect.IsErr()) {
                outOutput.Clear();
                return pfDirect;
            }
        }

        const bool useIndirect =
            request.preferIndirectDraw && dec.drawMode == ComputeDrawMode::SingleIndexedIndirect &&
            m_caps.supportsSingleDrawIndexedIndirect;
        if (useIndirect) {
            draw.indirectDraw = BuildComputeIndirectDrawDescriptor(
                draw.directDraw, em.indirectBufferHandle, 0u, sizeof(DrawIndexedIndirectArgs), em.desc.maxParticles,
                draw.visibleList.visibleCount, !fault.omitIndirectBarrier);
            const Result<void> pfInd = PreflightComputeIndirectDraw(draw.indirectDraw, m_caps, em.layout.layoutDigest);
            if (pfInd.IsErr()) {
                outOutput.Clear();
                return pfInd;
            }
        } else {
            draw.drawMode = dec.selectedPath == ComputeExecutionPath::ComputeGpu ? ComputeDrawMode::DirectInstanced
                                                                                 : ComputeDrawMode::None;
        }

        if (em.desc.hasTrail) {
            draw.hasTrailStrip = true;
            const Result<void> stInit = draw.trailStrip.Initialize(m_allocator);
            if (stInit.IsErr()) {
                outOutput.Clear();
                return stInit;
            }
            const Result<void> stripRes =
                em.committedTrail.BuildStripForViewport(request.viewport, request.trailTriangleBudget, draw.trailStrip);
            if (stripRes.IsErr()) {
                outOutput.Clear();
                return stripRes;
            }
        }

        (void)outOutput.emitterDraws.TryPushBack(std::move(draw));
    }

    return Result<void>::Success();
}

bool ComputeParticleRuntime::PollDrainCompletion(uint64_t completedFenceValue, uint64_t& outCompletedStep,
                                                 bool retryPendingSummarySubmit) noexcept {
    outCompletedStep = 0u;
    if (!m_initialized) {
        return false;
    }
    const uint32_t epoch = DeviceEpochFromGeneration(m_caps.deviceGeneration);
    const bool dispatched = m_drainCoordinator.PollAndConsume(epoch, completedFenceValue, outCompletedStep);

    // If previous rounds were delayed by a full summary ring and space opened up, enqueue now without blocking.
    if (retryPendingSummarySubmit && m_drainCoordinator.HasPendingSummaryRetry() &&
        m_deviceState != ComputeRuntimeDeviceState::DeviceLost) {
        const rhi::SubmissionToken tok{m_submitId > 0u ? m_submitId : 1u, epoch};
        m_drainCoordinator.TrySubmitSummaries(m_advanceSeq, m_submitId, tok);
    }
    return dispatched;
}

void ComputeParticleRuntime::Cancel() noexcept {
    if (m_initialized) {
        m_drainCoordinator.Cancel();
    }
}

Result<void> ComputeParticleRuntime::ReplayWithNewPlayGeneration(uint32_t newPlayGeneration,
                                                                 uint32_t qualityTier) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "runtime uninitialized", 55u));
    }
    if (m_deviceState == ComputeRuntimeDeviceState::DeviceLost) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::DeviceLost, "cannot replay while device lost", 56u));
    }
    if (m_deviceState == ComputeRuntimeDeviceState::PresentPending || m_drainCoordinator.HasUnresolvedDrawFailure()) {
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::InvalidState, "cannot reuse slot while post-dispatch presentation is pending", 59u));
    }
    if (newPlayGeneration == 0u || newPlayGeneration <= m_playGeneration) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "newPlayGeneration must strictly increase", 57u));
    }
    if (qualityTier > 3u) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "qualityTier must be in 0..3", 58u));
    }

    static constexpr uint32_t kTierScalePct[4] = {25u, 50u, 75u, 100u};
    const uint32_t scalePct = kTierScalePct[qualityTier];

    const Result<void> drainReset = m_drainCoordinator.ResetForNewPlayGeneration(
        m_worldKey, m_instanceId, newPlayGeneration, m_caps.deviceGeneration, m_groupGraph.groupCount);
    if (drainReset.IsErr()) {
        return drainReset;
    }

    for (size_t i = 0u; i < m_emitters.Size(); ++i) {
        EmitterState& em = m_emitters[i];
        em.committedPage.ClearContents();
        em.candidatePageA.ClearContents();
        em.candidatePageB.ClearContents();
        if (em.desc.hasTrail) {
            em.committedTrail.ClearHistory();
            em.candidateTrail.ClearHistory();
        }
        em.committedTotalDropped = 0u;
        em.candidateTotalDropped = 0u;
        em.committedRateResidual = 0.0;
        em.candidateRateResidual = 0.0;
        em.committedLastSpawnCount = 0u;
        em.candidateLastSpawnCount = 0u;
        em.committedHasCascadeLevel = false;
        em.candidateHasCascadeLevel = false;
        em.committedCascadeLevelParams = ComputeCascadeLevelDispatchParams{};
        em.candidateCascadeLevelParams = ComputeCascadeLevelDispatchParams{};
        for (uint32_t b = 0u; b < kMaxComputeBurstsPerEmitter; ++b) {
            em.committedBurstCyclesFired[b] = 0u;
            em.candidateBurstCyclesFired[b] = 0u;
            if (b < em.desc.burstCount) {
                const uint32_t baseCount = em.baseBurstCounts[b];
                if (baseCount > 0u) {
                    uint32_t scaled = static_cast<uint32_t>((static_cast<uint64_t>(baseCount) * scalePct + 50u) / 100u);
                    if (scaled == 0u) {
                        scaled = 1u;
                    }
                    em.desc.bursts[b].count = scaled > baseCount ? baseCount : scaled;
                }
            }
        }
    }

    m_playGeneration = newPlayGeneration;
    m_qualityTier = qualityTier;
    m_committedStep = 0u;
    m_stepZeroExecuted = false;
    m_lastCommittedAnchor = Vec2(0.0f, 0.0f);
    m_anchorHistory.Clear();
    m_cascadeStats = ComputeCascadeStats{};
    m_lastRoundCascadePlan = ComputeCascadeDispatchPlan{};
    m_lastRoundCascadeSubstep = 0u;
    m_stagedConfig = m_committedConfig;
    m_hasStagedConfig = false;
    m_lastRoundDispatches.Clear();
    m_lastRoundBarriers.Clear();
    m_deviceState = ComputeRuntimeDeviceState::Ready;
    Array<ComputeEmitterUniformSnapshot> replayEmitterSnaps(m_allocator);
    Array<ComputeGroupUniformSnapshot> replayGroupSnaps(m_allocator);
    const Result<void> replaySnapRes =
        BuildUniformSnapshots(m_committedConfig, 0u, false, false, replayEmitterSnaps, replayGroupSnaps);
    if (replaySnapRes.IsOk()) {
        m_emitterUniformSnapshots = std::move(replayEmitterSnaps);
        m_groupUniformSnapshots = std::move(replayGroupSnaps);
    }
    return Result<void>::Success();
}

SlotReuseSafetyReport ComputeParticleRuntime::CheckSlotReuseSafety(uint64_t completedFenceValue) const noexcept {
    if (!m_initialized) {
        return SlotReuseSafetyReport{};
    }
    if (m_deviceState == ComputeRuntimeDeviceState::DeviceLost) {
        SlotReuseSafetyReport rep =
            m_drainCoordinator.CheckSlotReuseSafety(DeviceEpochFromGeneration(m_caps.deviceGeneration), completedFenceValue);
        rep.safeToReuse = false;
        rep.blockReason = SlotReuseBlockReason::DeviceLostPendingRebuild;
        return rep;
    }
    if (m_deviceState == ComputeRuntimeDeviceState::PresentPending) {
        SlotReuseSafetyReport rep =
            m_drainCoordinator.CheckSlotReuseSafety(DeviceEpochFromGeneration(m_caps.deviceGeneration), completedFenceValue);
        rep.safeToReuse = false;
        rep.blockReason = SlotReuseBlockReason::PostDispatchDrawFailed;
        return rep;
    }
    return m_drainCoordinator.CheckSlotReuseSafety(DeviceEpochFromGeneration(m_caps.deviceGeneration), completedFenceValue);
}

Result<void> ComputeParticleRuntime::TryReuseSlotWithFenceCheck(uint32_t newPlayGeneration,
                                                                uint64_t completedFenceValue,
                                                                uint32_t qualityTier) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "runtime uninitialized", 70u));
    }
    if (m_deviceState == ComputeRuntimeDeviceState::DeviceLost) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "cannot reuse slot while device lost", 71u));
    }
    if (m_deviceState == ComputeRuntimeDeviceState::PresentPending || m_drainCoordinator.HasUnresolvedDrawFailure()) {
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::InvalidState, "cannot reuse slot while post-dispatch presentation is pending", 72u));
    }
    if (newPlayGeneration == 0u || newPlayGeneration <= m_playGeneration) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "newPlayGeneration must strictly increase", 73u));
    }
    if (qualityTier > 3u) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "qualityTier must be in 0..3", 74u));
    }

    const uint32_t epoch = DeviceEpochFromGeneration(m_caps.deviceGeneration);
    const Result<void> guardedReset = m_drainCoordinator.TryReuseSlotForNewPlayGeneration(
        m_worldKey, m_instanceId, newPlayGeneration, m_caps.deviceGeneration, m_groupGraph.groupCount, epoch,
        completedFenceValue);
    if (guardedReset.IsErr()) {
        return guardedReset;
    }

    static constexpr uint32_t kTierScalePct[4] = {25u, 50u, 75u, 100u};
    const uint32_t scalePct = kTierScalePct[qualityTier];

    for (size_t i = 0u; i < m_emitters.Size(); ++i) {
        EmitterState& em = m_emitters[i];
        em.committedPage.ClearContents();
        em.candidatePageA.ClearContents();
        em.candidatePageB.ClearContents();
        if (em.desc.hasTrail) {
            (void)em.committedTrail.PurgeStalePlayGenerations(newPlayGeneration);
            (void)em.candidateTrail.PurgeStalePlayGenerations(newPlayGeneration);
            em.committedTrail.ClearHistory();
            em.candidateTrail.ClearHistory();
        }
        em.committedTotalDropped = 0u;
        em.candidateTotalDropped = 0u;
        em.committedRateResidual = 0.0;
        em.candidateRateResidual = 0.0;
        em.committedLastSpawnCount = 0u;
        em.candidateLastSpawnCount = 0u;
        em.committedHasCascadeLevel = false;
        em.candidateHasCascadeLevel = false;
        em.committedCascadeLevelParams = ComputeCascadeLevelDispatchParams{};
        em.candidateCascadeLevelParams = ComputeCascadeLevelDispatchParams{};
        for (uint32_t b = 0u; b < kMaxComputeBurstsPerEmitter; ++b) {
            em.committedBurstCyclesFired[b] = 0u;
            em.candidateBurstCyclesFired[b] = 0u;
            if (b < em.desc.burstCount) {
                const uint32_t baseCount = em.baseBurstCounts[b];
                if (baseCount > 0u) {
                    uint32_t scaled =
                        static_cast<uint32_t>((static_cast<uint64_t>(baseCount) * scalePct + 50u) / 100u);
                    if (scaled == 0u) {
                        scaled = 1u;
                    }
                    em.desc.bursts[b].count = scaled > baseCount ? baseCount : scaled;
                }
            }
        }
    }

    m_playGeneration = newPlayGeneration;
    m_qualityTier = qualityTier;
    m_committedStep = 0u;
    m_stepZeroExecuted = false;
    m_lastCommittedAnchor = Vec2(0.0f, 0.0f);
    m_anchorHistory.Clear();
    m_cascadeStats = ComputeCascadeStats{};
    m_lastRoundCascadePlan = ComputeCascadeDispatchPlan{};
    m_lastRoundCascadeSubstep = 0u;
    m_stagedConfig = m_committedConfig;
    m_hasStagedConfig = false;
    m_lastRoundDispatches.Clear();
    m_lastRoundBarriers.Clear();
    m_deviceState = ComputeRuntimeDeviceState::Ready;
    Array<ComputeEmitterUniformSnapshot> replayEmitterSnaps(m_allocator);
    Array<ComputeGroupUniformSnapshot> replayGroupSnaps(m_allocator);
    const Result<void> replaySnapRes =
        BuildUniformSnapshots(m_committedConfig, 0u, false, false, replayEmitterSnaps, replayGroupSnaps);
    if (replaySnapRes.IsOk()) {
        m_emitterUniformSnapshots = std::move(replayEmitterSnaps);
        m_groupUniformSnapshots = std::move(replayGroupSnaps);
    }
    return Result<void>::Success();
}

void ComputeParticleRuntime::MarkDeviceLost() noexcept {
    if (!m_initialized) {
        return;
    }
    m_deviceState = ComputeRuntimeDeviceState::DeviceLost;
    m_drainCoordinator.OnDeviceLost();
}

Result<void> ComputeParticleRuntime::RebuildAndRecover(const ComputeDeviceCapabilities& newCaps,
                                                       bool failLastPipelineRebuild) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "runtime uninitialized", 60u));
    }
    if (newCaps.deviceGeneration <= m_caps.deviceGeneration) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "new deviceGeneration must strictly increase", 61u));
    }

    // Re-validate hybrid schedule against rebuilt device capabilities (never reuse old pipelines!).
    const Result<ComputeHybridExecutionSchedule> newSchedRes = BuildHybridExecutionSchedule(
        m_groupGraph, newCaps, m_requestedMode, m_recoveryPolicy, m_budgetLimits);
    if (newSchedRes.IsErr()) {
        m_deviceState = ComputeRuntimeDeviceState::DeviceLost;
        return Result<void>::Failure(newSchedRes.GetError());
    }

    if (failLastPipelineRebuild) {
        // Stay unavailable & retryable without publishing partial state or emitting notifications.
        m_deviceState = ComputeRuntimeDeviceState::DeviceLost;
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::CompileFailed, "injected last-pipeline rebuild failure (stays DeviceLost)", 62u));
    }

    const uint64_t targetStep = m_committedStep;
    const uint64_t preLossDigest = ComputeCommittedStateDigest();

    // Rebind new device epoch/capabilities and replay bounded input history from step 0 -> targetStep
    // with historical external notifications suppressed!
    m_caps = newCaps;
    m_executionSchedule = newSchedRes.Value();
    m_planReport = m_executionSchedule.planReport;
    AssignDeviceHandles(DeviceEpochFromGeneration(newCaps.deviceGeneration));
    m_drainCoordinator.OnDeviceRebuilt(newCaps.deviceGeneration);

    if (m_recoveryPolicy == ComputeRecoveryPolicy::RestartableDecorative) {
        for (size_t i = 0u; i < m_emitters.Size(); ++i) {
            m_emitters[i].committedPage.ClearContents();
            if (m_emitters[i].desc.hasTrail) {
                m_emitters[i].committedTrail.ClearHistory();
            }
        }
        m_deviceState = ComputeRuntimeDeviceState::Ready;
        return Result<void>::Success();
    }

    // Continuous recovery replay on candidate buffers, suppressing history notifications.
    for (size_t i = 0u; i < m_emitters.Size(); ++i) {
        EmitterState& em = m_emitters[i];
        em.candidatePageA.ClearContents();
        em.candidatePageB.ClearContents();
        em.candidateTotalDropped = 0u;
        em.candidateRateResidual = 0.0;
        for (uint32_t b = 0u; b < kMaxComputeBurstsPerEmitter; ++b) {
            em.candidateBurstCyclesFired[b] = 0u;
        }
        if (em.desc.hasTrail) {
            em.candidateTrail.ClearHistory();
        }
    }

    const Vec2 step0Anchor = LookupAnchorForStep(0u);
    if (m_stepZeroExecuted) {
        for (size_t i = 0u; i < m_emitters.Size(); ++i) {
            EmitterState& em = m_emitters[i];
            Array<ComputeSpawnRequest> spawns(m_allocator);
            for (uint32_t b = 0u; b < em.desc.burstCount; ++b) {
                const ComputeBurstSpec& bs = em.desc.bursts[b];
                if (bs.timeSeconds <= 0.0f && bs.cycles > 0u) {
                    em.candidateBurstCyclesFired[b] = 1u;
                    for (uint32_t k = 0u; k < bs.count; ++k) {
                        ComputeSpawnRequest req{};
                        req.position = em.desc.localSpace
                                           ? em.desc.initialPositionOffset
                                           : Vec2(step0Anchor.x + em.desc.initialPositionOffset.x,
                                                  step0Anchor.y + em.desc.initialPositionOffset.y);
                        req.velocity = em.desc.initialVelocity;
                        req.lifetime = em.desc.lifetimeSeconds;
                        req.expireStepDelta = em.expireStepDelta;
                        req.rotation = em.desc.initialRotation;
                        req.angularVelocity = em.desc.angularVelocity;
                        req.size = em.desc.initialSize;
                        uint32_t c = em.desc.initialColorRGBA;
                        if (em.desc.alphaOverLife.keyCount > 0u) {
                            c = ScaleAlphaRGBA8(c, EvalRuntimeAlpha0(em.desc.alphaOverLife));
                        }
                        req.colorRGBA = c;
                        (void)PushBackGrowing(spawns, req);
                    }
                }
            }
            if (!spawns.IsEmpty()) {
                uint64_t dropped = 0u;
                const Result<uint32_t> emitRes = KernelNormalEmit(em.candidatePageA, spawns.AsSpan(), 0u, dropped);
                if (emitRes.IsErr()) {
                    return Result<void>::Failure(emitRes.GetError());
                }
                em.candidateTotalDropped += dropped;
                if (em.desc.hasTrail) {
                    const StatePageHeader hdr = em.candidatePageA.ReadHeader();
                    for (uint32_t p = 0u; p < hdr.aliveCount; ++p) {
                        const ComputeParticleRecord rec = em.candidatePageA.ReadParticle(p);
                        (void)em.candidateTrail.AppendTrailSample(1u, m_playGeneration, em.desc.emitterId, rec.birthSeq,
                                                                  0u, rec.position, em.desc.trailConfig.defaultWidth,
                                                                  rec.colorRGBA);
                    }
                }
            }
        }
    }

    Array<ComputeDispatchRecord> replayDispatches(m_allocator);
    Array<ComputeBarrierRecord> replayBarriers(m_allocator);
    ComputeCascadeStats replayCascade{};
    ComputeCascadeDispatchPlan replayCascadePlan{};
    uint64_t replayCascadeSubstep = 0u;
    DrainCompletionCoordinator replayDrain = m_drainCoordinator;
    replayDrain.SetSuppressHistoryNotifications(true);

    bool readFromA = true;
    Vec2 prevAnchor = step0Anchor;
    for (uint64_t s = 1u; s <= targetStep; ++s) {
        const Vec2 curAnchor = LookupAnchorForStep(s);
        const Result<void> sr = ExecuteSingleSubstepOnCandidates(
            s, prevAnchor, curAnchor, readFromA, false, m_committedConfig.dynamicOverrides, replayDispatches,
            replayBarriers, replayCascade, replayCascadePlan, replayCascadeSubstep, replayDrain);
        if (sr.IsErr()) {
            m_deviceState = ComputeRuntimeDeviceState::DeviceLost;
            return sr;
        }
        readFromA = !readFromA;
        prevAnchor = curAnchor;
    }

    // Publish replayed pages into new device's committed pages and verify bit-exact digest parity!
    const bool finalIsInA = readFromA;
    for (size_t i = 0u; i < m_emitters.Size(); ++i) {
        EmitterState& em = m_emitters[i];
        const StatePageBuffer& finalCand = finalIsInA ? em.candidatePageA : em.candidatePageB;
        const Result<void> cp = em.committedPage.CopyFrom(finalCand);
        if (cp.IsErr()) {
            return cp;
        }
        if (em.desc.hasTrail) {
            const Result<void> ct = em.committedTrail.CopyFrom(em.candidateTrail);
            if (ct.IsErr()) {
                return ct;
            }
        }
        em.committedTotalDropped = em.candidateTotalDropped;
        em.committedRateResidual = em.candidateRateResidual;
        em.committedLastSpawnCount = em.candidateLastSpawnCount;
        em.committedHasCascadeLevel = em.candidateHasCascadeLevel;
        em.committedCascadeLevelParams = em.candidateCascadeLevelParams;
        em.committedBurstCyclesFired = em.candidateBurstCyclesFired;
    }

    const uint64_t recoveredDigest = ComputeCommittedStateDigest();
    if (recoveredDigest != preLossDigest) {
        m_deviceState = ComputeRuntimeDeviceState::DeviceLost;
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::IncompatibleContent, "continuous recovery replay digest mismatch", 63u));
    }

    // Keep history notification suppression active only during historical replay; resume normal notification mode
    // while preserving already-dispatched state in m_drainCoordinator.
    m_cascadeStats = replayCascade;
    m_lastRoundCascadePlan = replayCascadePlan;
    m_lastRoundCascadeSubstep = replayCascadeSubstep;
    Array<ComputeEmitterUniformSnapshot> recEmitterSnaps(m_allocator);
    Array<ComputeGroupUniformSnapshot> recGroupSnaps(m_allocator);
    const Result<void> recSnapRes =
        BuildUniformSnapshots(m_committedConfig, targetStep, false, false, recEmitterSnaps, recGroupSnaps);
    if (recSnapRes.IsOk()) {
        m_emitterUniformSnapshots = std::move(recEmitterSnaps);
        m_groupUniformSnapshots = std::move(recGroupSnaps);
    }
    m_deviceState = ComputeRuntimeDeviceState::Ready;
    return Result<void>::Success();
}

// ============================================================================
// Wave 4 Transactional Instance Config, Packed Uniforms & Cascade Bounds APIs
// ============================================================================

Result<void> ComputeParticleRuntime::SetInstanceDynamicOverrides(const ComputeDynamicOverrides& overrides) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "runtime uninitialized", 81u));
    }
    if (m_deviceState == ComputeRuntimeDeviceState::DeviceLost) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "cannot stage dynamic overrides while device lost", 82u));
    }
    const Result<void> valid = ValidateComputeDynamicOverrides(overrides);
    if (valid.IsErr()) {
        return valid;
    }
    if (!m_hasStagedConfig) {
        m_stagedConfig = m_committedConfig;
    }
    m_stagedConfig.dynamicOverrides = overrides;
    m_hasStagedConfig = true;
    return Result<void>::Success();
}

Result<void> ComputeParticleRuntime::SetInstanceStretchBillboard(
    const ComputeStretchBillboardConfig& config) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "runtime uninitialized", 83u));
    }
    if (m_deviceState == ComputeRuntimeDeviceState::DeviceLost) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "cannot stage stretch billboard while device lost", 84u));
    }
    const Result<void> valid = ValidateComputeStretchBillboard(config);
    if (valid.IsErr()) {
        return valid;
    }
    if (!m_hasStagedConfig) {
        m_stagedConfig = m_committedConfig;
    }
    m_stagedConfig.stretchBillboard = config;
    m_hasStagedConfig = true;
    return Result<void>::Success();
}

Result<void> ComputeParticleRuntime::SetInstanceFlipbook(const ComputeFlipbookConfig& config) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "runtime uninitialized", 85u));
    }
    if (m_deviceState == ComputeRuntimeDeviceState::DeviceLost) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "cannot stage flipbook config while device lost", 86u));
    }
    const Result<void> valid = ValidateComputeFlipbook(config);
    if (valid.IsErr()) {
        return valid;
    }
    if (!m_hasStagedConfig) {
        m_stagedConfig = m_committedConfig;
    }
    m_stagedConfig.flipbook = config;
    m_hasStagedConfig = true;
    return Result<void>::Success();
}

Result<void> ComputeParticleRuntime::CommitInstanceConfig() noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "runtime uninitialized", 87u));
    }
    if (m_deviceState == ComputeRuntimeDeviceState::DeviceLost) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "cannot commit instance config while device lost", 88u));
    }
    if (!m_hasStagedConfig) {
        return Result<void>::Success();
    }

    const Result<void> ovRes = ValidateComputeDynamicOverrides(m_stagedConfig.dynamicOverrides);
    if (ovRes.IsErr()) {
        return ovRes;
    }
    const Result<void> stRes = ValidateComputeStretchBillboard(m_stagedConfig.stretchBillboard);
    if (stRes.IsErr()) {
        return stRes;
    }
    const Result<void> fbRes = ValidateComputeFlipbook(m_stagedConfig.flipbook);
    if (fbRes.IsErr()) {
        return fbRes;
    }

    ComputeInstanceConfigSnapshot nextConfig = m_stagedConfig;
    nextConfig.configRevision = m_committedConfig.configRevision + 1u;

    Array<ComputeEmitterUniformSnapshot> candEmitterSnaps(m_allocator);
    Array<ComputeGroupUniformSnapshot> candGroupSnaps(m_allocator);
    const Result<void> snapRes =
        BuildUniformSnapshots(nextConfig, m_committedStep, false, false, candEmitterSnaps, candGroupSnaps);
    if (snapRes.IsErr()) {
        return snapRes;
    }

    m_committedConfig = nextConfig;
    m_stagedConfig = nextConfig;
    m_hasStagedConfig = false;
    m_emitterUniformSnapshots = std::move(candEmitterSnaps);
    m_groupUniformSnapshots = std::move(candGroupSnaps);
    return Result<void>::Success();
}

void ComputeParticleRuntime::RollbackInstanceConfig() noexcept {
    m_stagedConfig = m_committedConfig;
    m_hasStagedConfig = false;
}

Result<void> ComputeParticleRuntime::SetCascadeDispatchLimits(const ComputeCascadeDispatchLimits& limits) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "runtime uninitialized", 89u));
    }
    if (limits.maxDepth == 0u || limits.maxDepth > kComputeMaxCascadeLevels) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::QuotaExceeded, "cascade maxDepth must be in [1, 2]", 90u));
    }
    if (limits.maxQueueEventsPerLevel == 0u || limits.maxQueueEventsPerLevel > kMaxPendingDeathEvents) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "cascade maxQueueEventsPerLevel must be in [1, 64]", 91u));
    }
    if (!IsPowerOfTwoU32(limits.workgroupSizeX)) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "cascade workgroupSizeX must be power of two", 92u));
    }
    m_cascadeDispatchLimits = limits;
    return Result<void>::Success();
}

const ComputeEmitterUniformSnapshot* ComputeParticleRuntime::TryGetEmitterUniformSnapshot(
    uint32_t emitterId) const noexcept {
    const int32_t idx = FindEmitterIndexById(emitterId);
    if (idx < 0 || static_cast<size_t>(idx) >= m_emitterUniformSnapshots.Size()) {
        return nullptr;
    }
    return &m_emitterUniformSnapshots[static_cast<size_t>(idx)];
}

const ComputeGroupUniformSnapshot* ComputeParticleRuntime::TryGetGroupUniformSnapshot(
    uint32_t groupId) const noexcept {
    if (groupId >= m_groupUniformSnapshots.Size()) {
        return nullptr;
    }
    return &m_groupUniformSnapshots[groupId];
}

Result<void> ComputeParticleRuntime::PackGroupDrawUniformsForViewport(
    uint32_t groupId, const ComputeViewportRequest& request,
    ComputeGroupUniformSnapshot& outSnapshot) const noexcept {
    outSnapshot = ComputeGroupUniformSnapshot{};
    if (!m_initialized) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "runtime uninitialized", 93u));
    }
    if (m_deviceState == ComputeRuntimeDeviceState::DeviceLost) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost: refusing viewport uniform packing", 94u));
    }
    if (groupId >= m_groupGraph.groupCount) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid emitter groupId", 95u));
    }

    const ComputeDependencyGroup& grp = m_groupGraph.groups[groupId];
    const ComputeViewportRect2D uniformViewport = ResolveViewportForUniforms(request.viewport);
    ComputeGroupUniformSnapshot snap{};
    snap.groupId = groupId;
    snap.memberCount = grp.memberCount;
    snap.substepIndex = m_committedStep;
    snap.configRevision = m_committedConfig.configRevision;

    for (uint32_t m = 0u; m < grp.memberCount && m < kMaxComputeEmittersPerEffect; ++m) {
        const uint32_t emIdx = grp.memberIndices[m];
        const EmitterState& em = m_emitters[emIdx];
        snap.emitterIds[m] = em.desc.emitterId;
        if (emIdx < m_emitterUniformSnapshots.Size()) {
            snap.simUniforms[m] = m_emitterUniformSnapshots[emIdx].simUniforms;
        }
        const uint32_t aliveCount = em.committedPage.ReadHeader().aliveCount;
        const Result<void> drawRes = PackComputeDrawUniforms(
            uniformViewport, false, aliveCount, m_committedStep, m_stepDt, em.desc.emitterId, m_seed,
            m_committedConfig.dynamicOverrides, m_committedConfig.stretchBillboard, m_committedConfig.flipbook,
            snap.drawUniforms[m]);
        if (drawRes.IsErr()) {
            return drawRes;
        }
    }

    outSnapshot = snap;
    return Result<void>::Success();
}

const StatePageBuffer* ComputeParticleRuntime::TryGetCommittedPage(uint32_t emitterId) const noexcept {
    const int32_t idx = FindEmitterIndexById(emitterId);
    if (idx < 0) {
        return nullptr;
    }
    return &m_emitters[static_cast<size_t>(idx)].committedPage;
}

const ComputeTrailHistoryPage* ComputeParticleRuntime::TryGetCommittedTrail(uint32_t emitterId) const noexcept {
    const int32_t idx = FindEmitterIndexById(emitterId);
    if (idx < 0 || !m_emitters[static_cast<size_t>(idx)].desc.hasTrail) {
        return nullptr;
    }
    return &m_emitters[static_cast<size_t>(idx)].committedTrail;
}

uint64_t ComputeParticleRuntime::TotalDroppedForEmitter(uint32_t emitterId) const noexcept {
    const int32_t idx = FindEmitterIndexById(emitterId);
    if (idx < 0) {
        return 0u;
    }
    return m_emitters[static_cast<size_t>(idx)].committedTotalDropped;
}

uint64_t ComputeParticleRuntime::TotalAcceptedForEmitter(uint32_t emitterId) const noexcept {
    const int32_t idx = FindEmitterIndexById(emitterId);
    if (idx < 0) {
        return 0u;
    }
    return m_emitters[static_cast<size_t>(idx)].committedPage.ReadHeader().NextBirthSeq();
}

uint64_t ComputeParticleRuntime::ComputeCommittedStateDigest(uint64_t seed) const noexcept {
    uint64_t h = seed == 0u ? kFnvOffsetBasis64 : seed;
    MixU64(h, m_committedStep);
    for (size_t i = 0u; i < m_emitters.Size(); ++i) {
        const EmitterState& em = m_emitters[i];
        MixU64(h, em.desc.emitterId);
        MixU64(h, em.committedPage.ComputeContentDigest(h));
        MixU64(h, em.committedTotalDropped);
        if (em.desc.hasTrail) {
            MixU64(h, em.committedTrail.ComputeDigest(h));
        }
    }
    return h;
}

ComputeCanvasBridgeDescriptor ComputeParticleRuntime::BuildCanvasBridgeDescriptor() const noexcept {
    ComputeCanvasBridgeDescriptor bridge{};
    bridge.worldKey = m_worldKey;
    bridge.instanceId = m_instanceId;
    bridge.playGeneration = m_playGeneration;
    bridge.deviceGeneration = m_caps.deviceGeneration;
    bridge.committedStep = m_committedStep;
    bridge.submitId = m_submitId;
    bridge.deviceState = m_deviceState;
    bridge.planReport = &m_planReport;
    return bridge;
}

// ============================================================================
// Canonical 4-Node Effect Fixture Builder (effect-asset.md §2)
// ============================================================================

void FillCanonicalFourNodeEffectDescs(FixedArray<ComputeEmitterRuntimeDesc, 4>& outEmitters) noexcept {
    // Node 10: Halo (local space, maxParticles=1, burst {0,1}, lifetime=0.75s, size=[48,48], angVel=2, alpha [[0,0],[0.5,1],[1,0]])
    {
        ComputeEmitterRuntimeDesc e{};
        e.emitterId = 10u;
        e.maxParticles = 1u;
        e.localSpace = true;
        e.analyticEligible = true;
        e.requiresStatefulHistory = false;
        e.burstCount = 1u;
        e.bursts[0u] = ComputeBurstSpec{0.0f, 1u, 1u, 0.0f};
        e.lifetimeSeconds = 0.75f;
        e.initialSize = Vec2(48.0f, 48.0f);
        e.angularVelocity = 2.0f;
        e.alphaOverLife.keyCount = 3u;
        e.alphaOverLife.interpMode = CurveInterpMode::Linear;
        e.alphaOverLife.keys[0u] = AlphaKey{0.0f, 0.0f};
        e.alphaOverLife.keys[1u] = AlphaKey{0.5f, 1.0f};
        e.alphaOverLife.keys[2u] = AlphaKey{1.0f, 0.0f};
        e.outputOrder = -2;
        outEmitters[0u] = e;
    }
    // Node 20: Smoke (world space, maxParticles=1, bursts {0.0125,1} & {0.2625,2}, lifetime=0.25s, size=[16,16], vel=[0,-12], speedLimit=12)
    {
        ComputeEmitterRuntimeDesc e{};
        e.emitterId = 20u;
        e.maxParticles = 1u;
        e.localSpace = false;
        e.analyticEligible = false;
        e.requiresStatefulHistory = true;
        e.burstCount = 2u;
        e.bursts[0u] = ComputeBurstSpec{0.0125f, 1u, 1u, 0.0f};
        e.bursts[1u] = ComputeBurstSpec{0.2625f, 2u, 1u, 0.0f};
        e.lifetimeSeconds = 0.25f;
        e.initialSize = Vec2(16.0f, 16.0f);
        e.initialVelocity = Vec2(0.0f, -12.0f);
        e.speedLimit = 12.0f;
        e.outputOrder = -1;
        outEmitters[1u] = e;
    }
    // Node 30: Death Sparks (world space, maxParticles=2, onDeath source=20 count=2 inheritVel=0.5, lifetime=0.25s, size=[3,3], vel=[6,0])
    {
        ComputeEmitterRuntimeDesc e{};
        e.emitterId = 30u;
        e.maxParticles = 2u;
        e.localSpace = false;
        e.analyticEligible = false;
        e.requiresStatefulHistory = true;
        e.deathParentEmitterId = 20u;
        e.deathSpawnCount = 2u;
        e.deathInheritVelocity = 0.5f;
        e.lifetimeSeconds = 0.25f;
        e.initialSize = Vec2(3.0f, 3.0f);
        e.initialVelocity = Vec2(6.0f, 0.0f);
        e.outputOrder = 2;
        outEmitters[2u] = e;
    }
    // Node 40: Trail (world space, maxParticles=1, burst {0,1}, lifetime=0.5s, vel=[120,0], trail cap=32 spacing=1 life=0.125s width=2 keepTail=true)
    {
        ComputeEmitterRuntimeDesc e{};
        e.emitterId = 40u;
        e.maxParticles = 1u;
        e.localSpace = false;
        e.analyticEligible = false;
        e.requiresStatefulHistory = true;
        e.burstCount = 1u;
        e.bursts[0u] = ComputeBurstSpec{0.0f, 1u, 1u, 0.0f};
        e.lifetimeSeconds = 0.5f;
        e.initialVelocity = Vec2(120.0f, 0.0f);
        e.hasTrail = true;
        e.trailConfig.mode = ComputeTrailMode::TrailPerParticle;
        e.trailConfig.uvMode = ComputeTrailUvMode::TileArcLength;
        e.trailConfig.capacity = 32u;
        e.trailConfig.minSpacing = 1.0f;
        e.trailConfig.pointLifetimeSeconds = 0.125f;
        e.trailConfig.defaultWidth = 2.0f;
        e.trailConfig.uvTilePeriod = 1.0f;
        e.trailConfig.keepTailOnDeath = true;
        e.trailConfig.allowRollingEviction = true;
        e.outputOrder = 1;
        outEmitters[3u] = e;
    }
}

} // namespace nova::vfx::compute
