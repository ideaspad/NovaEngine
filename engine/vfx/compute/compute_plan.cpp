#include "compute_plan.hpp"

#include "compute_state_layout.hpp"
#include "compute_trail.hpp"
#include "hash/hash.hpp"

namespace nova::vfx::compute {
namespace {

[[nodiscard]] Error MakePlanError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("VFX.Compute.Plan"), StringView(message), position};
}

void MixU32(uint64_t& hash, uint32_t value) noexcept {
    for (uint32_t shift = 0u; shift < 32u; shift += 8u) {
        hash ^= static_cast<uint64_t>((value >> shift) & 0xFFu);
        hash *= kFnvPrime64;
    }
}

void MixU64(uint64_t& hash, uint64_t value) noexcept {
    MixU32(hash, static_cast<uint32_t>(value & 0xFFFFFFFFu));
    MixU32(hash, static_cast<uint32_t>((value >> 32u) & 0xFFFFFFFFu));
}

[[nodiscard]] bool BackendSupportsCompute(const ComputeDeviceCapabilities& caps) noexcept {
    if (caps.profile == rhi::GraphicsProfile::WebWebGL2 || caps.profile == rhi::GraphicsProfile::AndroidGLES3) {
        return false;
    }
    switch (caps.backend) {
        case rhi::BackendType::D3D12:
        case rhi::BackendType::Metal:
        case rhi::BackendType::Vulkan:
        case rhi::BackendType::WebGPU:
            return true;
        case rhi::BackendType::WebGL2:
        case rhi::BackendType::Null:
        case rhi::BackendType::Auto:
        default:
            return false;
    }
}

[[nodiscard]] ComputeExclusionReason CheckComputeEligibility(const ComputeDependencyGroup& group,
                                                             const ComputeDeviceCapabilities& caps,
                                                             ComputeRecoveryPolicy recoveryPolicy,
                                                             rhi::Feature& outMissingFeatures) noexcept {
    if (ValidateComputeCapabilitiesIntegrity(caps).IsErr()) {
        return ComputeExclusionReason::TamperedCapability;
    }
    if (!BackendSupportsCompute(caps)) {
        if (!rhi::HasFeature(caps.features, rhi::Feature::Compute)) {
            outMissingFeatures = outMissingFeatures | rhi::Feature::Compute;
        }
        if (!rhi::HasFeature(caps.features, rhi::Feature::StorageBuffer)) {
            outMissingFeatures = outMissingFeatures | rhi::Feature::StorageBuffer;
        }
        return ComputeExclusionReason::UnsupportedBackend;
    }
    if (!rhi::HasFeature(caps.features, rhi::Feature::Compute)) {
        outMissingFeatures = outMissingFeatures | rhi::Feature::Compute;
        return ComputeExclusionReason::MissingComputeFeature;
    }
    if (!rhi::HasFeature(caps.features, rhi::Feature::StorageBuffer)) {
        outMissingFeatures = outMissingFeatures | rhi::Feature::StorageBuffer;
        return ComputeExclusionReason::MissingStorageBufferFeature;
    }
    if (!caps.queueSupportsComputeAndGraphics) {
        return ComputeExclusionReason::MissingComputeGraphicsQueue;
    }
    if (!caps.computeKernelVariantAvailable) {
        return ComputeExclusionReason::MissingKernelVariant;
    }
    if (!caps.pipelinesVerified) {
        return ComputeExclusionReason::PipelinesNotVerified;
    }
    if (!caps.supportsDirectInstancedComputeDraw) {
        return ComputeExclusionReason::DirectComputeDrawNotVerified;
    }
    if (!caps.supportsAsyncCompletionSummary) {
        return ComputeExclusionReason::MissingAsyncCompletionSummary;
    }
    if (recoveryPolicy == ComputeRecoveryPolicy::Continuous && !caps.recoveryHistorySupported) {
        return ComputeExclusionReason::MissingRecoveryHistory;
    }
    const uint32_t wg = group.requiredWorkgroupSize > 0u ? group.requiredWorkgroupSize : kDefaultWorkgroupSize;
    if (caps.maxWorkgroupSizeX < wg || caps.maxWorkgroupInvocations < wg ||
        caps.maxSharedMemoryBytes < group.requiredSharedMemoryBytes) {
        return ComputeExclusionReason::WorkgroupLimitExceeded;
    }
    const uint32_t dispatchGroups = (group.maxParticlesInGroup + wg - 1u) / wg;
    if (dispatchGroups > 0u && caps.maxDispatchGroupsX < dispatchGroups) {
        return ComputeExclusionReason::WorkgroupLimitExceeded;
    }
    if (caps.maxComputeStorageBuffersWrite < group.requiredComputeWriteBindings ||
        caps.maxVertexStorageBuffersRead < group.requiredVertexReadBindings) {
        return ComputeExclusionReason::StorageBindingLimitExceeded;
    }
    if (!IsPowerOfTwoU32(caps.minStorageBufferOffsetAlignment) || caps.minStorageBufferOffsetAlignment < 16u) {
        return ComputeExclusionReason::InvalidOffsetAlignment;
    }
    if (caps.maxStorageBufferBindingSize < group.estimatedStateBytes) {
        return ComputeExclusionReason::StorageBufferRangeExceeded;
    }
    if (caps.maxDrawInstances < group.maxParticlesInGroup) {
        return ComputeExclusionReason::InstanceLimitExceeded;
    }
    return ComputeExclusionReason::None;
}

uint32_t FindRoot(FixedArray<uint32_t, kMaxComputeEmittersPerEffect>& parent, uint32_t x) noexcept {
    while (parent[x] != x) {
        parent[x] = parent[parent[x]];
        x = parent[x];
    }
    return x;
}

void UnionNodes(FixedArray<uint32_t, kMaxComputeEmittersPerEffect>& parent, uint32_t a, uint32_t b) noexcept {
    const uint32_t ra = FindRoot(parent, a);
    const uint32_t rb = FindRoot(parent, b);
    if (ra != rb) {
        if (ra < rb) {
            parent[rb] = ra;
        } else {
            parent[ra] = rb;
        }
    }
}

[[nodiscard]] bool EstimateEmitterScratchAndTrailBytes(const ComputeEmitterPlanInput& e, uint64_t& outTrailBytes,
                                                       uint64_t& outScratchBytes) noexcept {
    outTrailBytes = 0u;
    outScratchBytes = 0u;

    if (e.hasTrailHistory) {
        const uint32_t cap = e.trailCapacity > 0u ? e.trailCapacity : 32u;
        uint64_t oneTrailBytes = 0u;
        uint64_t doubleTrailBytes = 0u;
        if (!CheckMulU64(static_cast<uint64_t>(cap), static_cast<uint64_t>(sizeof(ComputeTrailPointRecord)),
                         oneTrailBytes) ||
            !CheckMulU64(oneTrailBytes, 2u, doubleTrailBytes) ||
            !AlignUpU64(doubleTrailBytes, kDefaultPageAlignmentBytes, outTrailBytes)) {
            return false;
        }
    }

    // Scratch per emitter: aliveBits(4B) + exclusivePrefix(4B) + visibleIndices(4B) = 12B/particle,
    // plus aligned 256B indirect args & 256B summary slot.
    uint64_t perParticleScratch = 0u;
    uint64_t withMeta = 0u;
    if (!CheckMulU64(static_cast<uint64_t>(e.maxParticles), 12u, perParticleScratch) ||
        !CheckAddU64(perParticleScratch, 512u, withMeta) ||
        !AlignUpU64(withMeta, kDefaultPageAlignmentBytes, outScratchBytes)) {
        return false;
    }
    return true;
}

[[nodiscard]] uint32_t EstimateEmitterDispatchesPerSubstep(const ComputeEmitterPlanInput& e) noexcept {
    const uint32_t wg = e.workgroupSize > 0u ? e.workgroupSize : kDefaultWorkgroupSize;
    // AgeAndMark(1) + PrefixScan(1 or 3 if >1 workgroup) + StableCompact(1) + NormalEmit(1) + VisibleList(1).
    uint32_t count = 4u;
    count += (e.maxParticles > wg) ? 3u : 1u;
    if (e.deathParentEmitterId != 0u) {
        count += 1u; // CascadeEmit
    }
    if (e.hasTrailHistory) {
        count += 1u; // TrailUpdate
    }
    return count;
}

[[nodiscard]] uint64_t EstimateAnalyticBirthPageBytes(const ComputeDependencyGroup& grp) noexcept {
    // Analytic birth record ~ 64 bytes/particle aligned to 256B.
    uint64_t raw = 0u;
    uint64_t aligned = 0u;
    if (!CheckMulU64(static_cast<uint64_t>(grp.totalParticlesInGroup), 64u, raw) ||
        !AlignUpU64(raw, kDefaultPageAlignmentBytes, aligned)) {
        return UINT64_MAX;
    }
    return aligned;
}

void AppendScheduleStep(ComputeHybridExecutionSchedule& sched, uint32_t groupId, ComputeSchedulePhase phase,
                        ComputeExecutionPath path, ComputeDrawMode drawMode, uint8_t cascadeDepthLevel,
                        uint32_t dispatchCount, uint32_t barrierPhaseCount, uint32_t indirectDrawCount,
                        uint64_t storageBytes) noexcept {
    if (sched.stepCount >= kMaxScheduleStepsPerEffect) {
        return;
    }
    ComputeScheduleStep step{};
    step.stepOrder = sched.stepCount;
    step.groupId = groupId;
    step.phase = phase;
    step.executionPath = path;
    step.drawMode = drawMode;
    step.cascadeDepthLevel = cascadeDepthLevel;
    step.dispatchCount = dispatchCount;
    step.barrierPhaseCount = barrierPhaseCount;
    step.indirectDrawCount = indirectDrawCount;
    step.storageBytes = storageBytes;
    sched.steps[sched.stepCount++] = step;
}

[[nodiscard]] uint64_t ComputeScheduleDigest(const ComputeHybridExecutionSchedule& sched) noexcept {
    uint64_t h = kFnvOffsetBasis64;
    MixU32(h, 0x53383143u); // Domain tag "C18S"
    MixU32(h, sched.valid ? 1u : 0u);
    MixU32(h, sched.isHybrid ? 1u : 0u);
    MixU32(h, sched.planReport.supported ? 1u : 0u);
    MixU32(h, static_cast<uint32_t>(sched.planReport.requestedMode));
    MixU32(h, static_cast<uint32_t>(sched.planReport.diagnostic));
    MixU32(h, sched.planReport.groupCount);
    for (uint32_t g = 0u; g < sched.planReport.groupCount && g < kMaxComputeDependencyGroups; ++g) {
        const ComputeGroupPlanDecision& d = sched.planReport.groupDecisions[g];
        MixU32(h, d.groupId);
        MixU32(h, static_cast<uint32_t>(d.selectedPath));
        MixU32(h, static_cast<uint32_t>(d.drawMode));
        MixU32(h, static_cast<uint32_t>(d.analyticExclusion));
        MixU32(h, static_cast<uint32_t>(d.computeExclusion));
        MixU32(h, static_cast<uint32_t>(d.indirectExclusion));
        MixU32(h, static_cast<uint32_t>(d.cpuExclusion));
    }
    MixU64(h, sched.budget.totalGpuStorageBytes);
    MixU64(h, sched.budget.totalAnalyticBirthPageBytes);
    MixU32(h, sched.budget.totalComputeDispatches);
    MixU32(h, sched.budget.totalDirectDrawCalls);
    MixU32(h, sched.budget.totalIndirectDrawCalls);
    MixU32(h, sched.budget.totalBarrierPhases);
    MixU32(h, sched.stepCount);
    for (uint32_t s = 0u; s < sched.stepCount && s < kMaxScheduleStepsPerEffect; ++s) {
        const ComputeScheduleStep& st = sched.steps[s];
        MixU32(h, st.stepOrder);
        MixU32(h, st.groupId);
        MixU32(h, static_cast<uint32_t>(st.phase));
        MixU32(h, static_cast<uint32_t>(st.executionPath));
        MixU32(h, static_cast<uint32_t>(st.drawMode));
        MixU32(h, st.cascadeDepthLevel);
        MixU32(h, st.dispatchCount);
        MixU32(h, st.barrierPhaseCount);
        MixU32(h, st.indirectDrawCount);
        MixU64(h, st.storageBytes);
    }
    return h == 0u ? 1u : h;
}

} // namespace

const char* ComputeExclusionReasonName(ComputeExclusionReason reason) noexcept {
    switch (reason) {
        case ComputeExclusionReason::None: return "None";
        case ComputeExclusionReason::UnsupportedBackend: return "UnsupportedBackend";
        case ComputeExclusionReason::MissingComputeFeature: return "MissingComputeFeature";
        case ComputeExclusionReason::MissingStorageBufferFeature: return "MissingStorageBufferFeature";
        case ComputeExclusionReason::MissingComputeGraphicsQueue: return "MissingComputeGraphicsQueue";
        case ComputeExclusionReason::WorkgroupLimitExceeded: return "WorkgroupLimitExceeded";
        case ComputeExclusionReason::StorageBindingLimitExceeded: return "StorageBindingLimitExceeded";
        case ComputeExclusionReason::StorageBufferRangeExceeded: return "StorageBufferRangeExceeded";
        case ComputeExclusionReason::InvalidOffsetAlignment: return "InvalidOffsetAlignment";
        case ComputeExclusionReason::InstanceLimitExceeded: return "InstanceLimitExceeded";
        case ComputeExclusionReason::PipelinesNotVerified: return "PipelinesNotVerified";
        case ComputeExclusionReason::DirectComputeDrawNotVerified: return "DirectComputeDrawNotVerified";
        case ComputeExclusionReason::MissingAsyncCompletionSummary: return "MissingAsyncCompletionSummary";
        case ComputeExclusionReason::MissingRecoveryHistory: return "MissingRecoveryHistory";
        case ComputeExclusionReason::RequiresStatefulHistory: return "RequiresStatefulHistory";
        case ComputeExclusionReason::MissingCpuEquivalent: return "MissingCpuEquivalent";
        case ComputeExclusionReason::MissingKernelVariant: return "MissingKernelVariant";
        case ComputeExclusionReason::SingleIndirectNotSupported: return "SingleIndirectNotSupported";
        case ComputeExclusionReason::TamperedCapability: return "TamperedCapability";
        case ComputeExclusionReason::EffectStorageBudgetExceeded: return "EffectStorageBudgetExceeded";
        case ComputeExclusionReason::DispatchBudgetExceeded: return "DispatchBudgetExceeded";
        case ComputeExclusionReason::IndirectDrawBudgetExceeded: return "IndirectDrawBudgetExceeded";
        case ComputeExclusionReason::BarrierPhaseBudgetExceeded: return "BarrierPhaseBudgetExceeded";
        case ComputeExclusionReason::CascadeFanOutBudgetExceeded: return "CascadeFanOutBudgetExceeded";
        case ComputeExclusionReason::GpuParticleBudgetExceeded: return "GpuParticleBudgetExceeded";
    }
    return "Unknown";
}

const char* ComputeSchedulePhaseName(ComputeSchedulePhase phase) noexcept {
    switch (phase) {
        case ComputeSchedulePhase::UploadParams: return "UploadParams";
        case ComputeSchedulePhase::ComputeSimulate: return "ComputeSimulate";
        case ComputeSchedulePhase::ComputeCascadeSync: return "ComputeCascadeSync";
        case ComputeSchedulePhase::ComputeTrailUpdate: return "ComputeTrailUpdate";
        case ComputeSchedulePhase::CpuSimulate: return "CpuSimulate";
        case ComputeSchedulePhase::AnalyticVertexEval: return "AnalyticVertexEval";
        case ComputeSchedulePhase::ComputeVisibilityAndIndirect: return "ComputeVisibilityAndIndirect";
        case ComputeSchedulePhase::BarrierSyncForDraw: return "BarrierSyncForDraw";
        case ComputeSchedulePhase::DrawSubmit: return "DrawSubmit";
        case ComputeSchedulePhase::DrainSummaryReadback: return "DrainSummaryReadback";
    }
    return "Unknown";
}

Result<void> ValidateComputeCapabilitiesIntegrity(const ComputeDeviceCapabilities& caps) noexcept {
    if (caps.backend != rhi::BackendType::Auto && caps.profile != rhi::GraphicsProfile::Invalid &&
        rhi::GraphicsBackend(caps.profile) != caps.backend) {
        return Result<void>::Failure(
            MakePlanError(ErrorCode::InvalidArgument, "tampered capabilities: backend disagrees with profile", 30u));
    }
    const bool nonCompute = !BackendSupportsCompute(caps);
    if (nonCompute &&
        (rhi::HasFeature(caps.features, rhi::Feature::Compute) || caps.supportsDirectInstancedComputeDraw ||
         caps.supportsSingleDrawIndexedIndirect)) {
        return Result<void>::Failure(MakePlanError(
            ErrorCode::InvalidArgument, "tampered capabilities: non-compute backend claims Compute support", 31u));
    }
    if (caps.supportsSingleDrawIndexedIndirect &&
        (!caps.supportsDirectInstancedComputeDraw || !rhi::HasFeature(caps.features, rhi::Feature::Compute) ||
         !rhi::HasFeature(caps.features, rhi::Feature::StorageBuffer))) {
        return Result<void>::Failure(MakePlanError(
            ErrorCode::InvalidArgument,
            "tampered capabilities: SingleDrawIndexedIndirect claimed without DirectInstanced/Compute/StorageBuffer",
            32u));
    }
    return Result<void>::Success();
}

Result<ComputeGroupGraphResult> BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput> emitters) noexcept {
    return BuildComputeDependencyGroups(emitters, ComputeGraphBuildOptions{});
}

Result<ComputeGroupGraphResult> BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput> emitters,
                                                             const ComputeGraphBuildOptions& options) noexcept {
    if (emitters.IsEmpty() || emitters.Size() > kMaxComputeEmittersPerEffect) {
        return Result<ComputeGroupGraphResult>::Failure(
            MakePlanError(ErrorCode::InvalidArgument, "emitter count must be 1..kMaxEmittersPerEffect", 1u));
    }
    if (options.maxCascadeDepth >= kMaxComputeEmittersPerEffect || options.maxFanOutChildrenPerParent == 0u) {
        return Result<ComputeGroupGraphResult>::Failure(
            MakePlanError(ErrorCode::InvalidArgument, "invalid ComputeGraphBuildOptions", 2u));
    }

    const uint32_t n = static_cast<uint32_t>(emitters.Size());
    for (uint32_t i = 0u; i < n; ++i) {
        if (emitters[i].emitterId == 0u || emitters[i].maxParticles == 0u) {
            return Result<ComputeGroupGraphResult>::Failure(
                MakePlanError(ErrorCode::InvalidArgument, "emitterId and maxParticles must be non-zero", i));
        }
        for (uint32_t j = 0u; j < i; ++j) {
            if (emitters[j].emitterId == emitters[i].emitterId) {
                return Result<ComputeGroupGraphResult>::Failure(
                    MakePlanError(ErrorCode::DuplicateKey, "duplicate emitterId in effect", i));
            }
        }
    }

    // Resolve parent indices and detect self-reference, unknown parent, cycles, fan-out limits, and depth caps.
    FixedArray<int32_t, kMaxComputeEmittersPerEffect> parentIdx{};
    FixedArray<uint8_t, kMaxComputeEmittersPerEffect> depth{};
    FixedArray<uint32_t, kMaxComputeEmittersPerEffect> fanOutCount{};
    FixedArray<uint32_t, kMaxComputeEmittersPerEffect> ufParent{};
    for (uint32_t i = 0u; i < n; ++i) {
        parentIdx[i] = -1;
        depth[i] = 0u;
        fanOutCount[i] = 0u;
        ufParent[i] = i;
    }

    for (uint32_t i = 0u; i < n; ++i) {
        const uint32_t pid = emitters[i].deathParentEmitterId;
        if (pid == 0u) {
            continue;
        }
        if (pid == emitters[i].emitterId) {
            return Result<ComputeGroupGraphResult>::Failure(
                MakePlanError(ErrorCode::CyclicDependency, "self-referential death sub-emitter edge", i));
        }
        int32_t found = -1;
        for (uint32_t j = 0u; j < n; ++j) {
            if (emitters[j].emitterId == pid) {
                found = static_cast<int32_t>(j);
                break;
            }
        }
        if (found < 0) {
            return Result<ComputeGroupGraphResult>::Failure(
                MakePlanError(ErrorCode::MissingDependency, "death sub-emitter references unknown parent emitterId", i));
        }
        parentIdx[i] = found;
        ++fanOutCount[static_cast<uint32_t>(found)];
        if (fanOutCount[static_cast<uint32_t>(found)] > options.maxFanOutChildrenPerParent) {
            return Result<ComputeGroupGraphResult>::Failure(
                MakePlanError(ErrorCode::QuotaExceeded, "parent emitter exceeds maxFanOutChildrenPerParent", i));
        }
        UnionNodes(ufParent, i, static_cast<uint32_t>(found));
    }

    uint8_t maxEffectDepth = 0u;
    for (uint32_t i = 0u; i < n; ++i) {
        uint32_t steps = 0u;
        int32_t cur = parentIdx[i];
        while (cur >= 0) {
            ++steps;
            if (steps > n) {
                return Result<ComputeGroupGraphResult>::Failure(
                    MakePlanError(ErrorCode::CyclicDependency, "cycle detected in sub-emitter dependency graph", i));
            }
            cur = parentIdx[static_cast<uint32_t>(cur)];
        }
        if (steps > options.maxCascadeDepth) {
            return Result<ComputeGroupGraphResult>::Failure(
                MakePlanError(ErrorCode::QuotaExceeded, "sub-emitter cascade depth exceeds maxCascadeDepth", i));
        }
        depth[i] = static_cast<uint8_t>(steps);
        if (depth[i] > maxEffectDepth) {
            maxEffectDepth = depth[i];
        }
    }

    // Collect distinct Union-Find components.
    FixedArray<uint32_t, kMaxComputeEmittersPerEffect> rootToGroup{};
    for (uint32_t i = 0u; i < n; ++i) {
        rootToGroup[i] = UINT32_MAX;
    }

    ComputeGroupGraphResult result{};
    result.emitterCount = n;
    result.maxEffectCascadeDepth = maxEffectDepth;

    for (uint32_t i = 0u; i < n; ++i) {
        result.emitterCascadeDepth[i] = depth[i];
        result.emitterFanOutCount[i] = fanOutCount[i];
        const uint32_t root = FindRoot(ufParent, i);
        uint32_t gid = rootToGroup[root];
        if (gid == UINT32_MAX) {
            gid = result.groupCount++;
            rootToGroup[root] = gid;
            ComputeDependencyGroup& grp = result.groups[gid];
            grp.groupId = gid;
            grp.minEmitterId = emitters[i].emitterId;
            grp.analyticEligible = true;
            grp.cpuEquivalentAvailable = true;
            grp.requiredWorkgroupSize = kDefaultWorkgroupSize;
        }
        ComputeDependencyGroup& grp = result.groups[gid];
        const ComputeEmitterPlanInput& e = emitters[i];
        const uint32_t m = grp.memberCount++;
        grp.memberIndices[m] = i;
        grp.memberEmitterIds[m] = e.emitterId;
        result.emitterToGroup[i] = gid;

        if (e.emitterId < grp.minEmitterId) {
            grp.minEmitterId = e.emitterId;
        }
        if (depth[i] > grp.maxCascadeDepth) {
            grp.maxCascadeDepth = depth[i];
        }
        if (parentIdx[i] >= 0) {
            grp.hasCascadeDependency = true;
            grp.requiresStatefulHistory = true;
            grp.analyticEligible = false;
            ++grp.totalFanOutChildren;

            const ComputeEmitterPlanInput& parentEm = emitters[static_cast<uint32_t>(parentIdx[i])];
            const uint32_t perDeath = e.deathSpawnCount > 0u ? e.deathSpawnCount : 1u;
            uint64_t edgeFanOut = 0u;
            uint64_t groupFanOut = 0u;
            if (!CheckMulU64(static_cast<uint64_t>(parentEm.maxParticles), static_cast<uint64_t>(perDeath), edgeFanOut) ||
                !CheckAddU64(grp.maxCascadeFanOutPerStep, edgeFanOut, groupFanOut) ||
                groupFanOut > static_cast<uint64_t>(UINT32_MAX)) {
                return Result<ComputeGroupGraphResult>::Failure(
                    MakePlanError(ErrorCode::SizeOverflow, "group cascade fan-out estimate overflow", i));
            }
            grp.maxCascadeFanOutPerStep = static_cast<uint32_t>(groupFanOut);
        }
        if (e.requiresStatefulHistory || e.hasTrailHistory) {
            grp.requiresStatefulHistory = true;
            grp.analyticEligible = false;
        }
        if (e.hasTrailHistory) {
            grp.hasTrailHistory = true;
        }
        if (!e.analyticEligible) {
            grp.analyticEligible = false;
        }
        if (!e.cpuEquivalentAvailable) {
            grp.cpuEquivalentAvailable = false;
        }
        if (e.maxParticles > grp.maxParticlesInGroup) {
            grp.maxParticlesInGroup = e.maxParticles;
        }
        uint64_t totalCheck = 0u;
        if (!CheckAddU64(grp.totalParticlesInGroup, e.maxParticles, totalCheck) || totalCheck > UINT32_MAX) {
            return Result<ComputeGroupGraphResult>::Failure(
                MakePlanError(ErrorCode::SizeOverflow, "group particle capacity sum overflow", i));
        }
        grp.totalParticlesInGroup = static_cast<uint32_t>(totalCheck);

        const uint32_t wg = e.workgroupSize > 0u ? e.workgroupSize : kDefaultWorkgroupSize;
        if (wg > grp.requiredWorkgroupSize) {
            grp.requiredWorkgroupSize = wg;
        }
        if (e.requiredSharedMemoryBytes > grp.requiredSharedMemoryBytes) {
            grp.requiredSharedMemoryBytes = e.requiredSharedMemoryBytes;
        }
        if (e.requiredComputeWriteBindings > grp.requiredComputeWriteBindings) {
            grp.requiredComputeWriteBindings = e.requiredComputeWriteBindings;
        }
        if (e.requiredVertexReadBindings > grp.requiredVertexReadBindings) {
            grp.requiredVertexReadBindings = e.requiredVertexReadBindings;
        }

        const Result<StatePageLayout> layout = ComputeStatePageLayout(e.maxParticles, e.columnFlags);
        if (layout.IsErr()) {
            return Result<ComputeGroupGraphResult>::Failure(layout.GetError());
        }
        uint64_t nextBytes = 0u;
        if (!CheckAddU64(grp.estimatedStateBytes, layout.Value().alignedPageStrideBytes, nextBytes)) {
            return Result<ComputeGroupGraphResult>::Failure(
                MakePlanError(ErrorCode::SizeOverflow, "group estimated state bytes overflow", i));
        }
        grp.estimatedStateBytes = nextBytes;

        uint64_t emTrailBytes = 0u;
        uint64_t emScratchBytes = 0u;
        if (!EstimateEmitterScratchAndTrailBytes(e, emTrailBytes, emScratchBytes) ||
            !CheckAddU64(grp.estimatedTrailBytes, emTrailBytes, grp.estimatedTrailBytes) ||
            !CheckAddU64(grp.estimatedScratchBytes, emScratchBytes, grp.estimatedScratchBytes)) {
            return Result<ComputeGroupGraphResult>::Failure(
                MakePlanError(ErrorCode::SizeOverflow, "group trail/scratch bytes overflow", i));
        }

        const uint32_t emDispatches = EstimateEmitterDispatchesPerSubstep(e);
        uint64_t nextDispatches = 0u;
        if (!CheckAddU64(grp.estimatedDispatchesPerSubstep, emDispatches, nextDispatches) ||
            nextDispatches > UINT32_MAX) {
            return Result<ComputeGroupGraphResult>::Failure(
                MakePlanError(ErrorCode::SizeOverflow, "group dispatch count overflow", i));
        }
        grp.estimatedDispatchesPerSubstep = static_cast<uint32_t>(nextDispatches);
    }

    // Finalize group aggregates, sort members deterministically by (cascadeDepth, emitterId),
    // and compute double-buffered total GPU storage + barrier phases.
    uint64_t totalEffectFanOut = 0u;
    for (uint32_t g = 0u; g < result.groupCount; ++g) {
        ComputeDependencyGroup& grp = result.groups[g];
        if (grp.memberCount > 1u) {
            grp.hasCascadeDependency = true;
            grp.requiresStatefulHistory = true;
            grp.analyticEligible = false;
        }

        // Insertion-sort group members by (cascadeDepth, emitterId) for deterministic execution order.
        for (uint32_t i = 1u; i < grp.memberCount; ++i) {
            const uint32_t idxKey = grp.memberIndices[i];
            const uint32_t idKey = grp.memberEmitterIds[i];
            const uint8_t dKey = depth[idxKey];
            uint32_t j = i;
            while (j > 0u) {
                const uint32_t prevIdx = grp.memberIndices[j - 1u];
                const uint8_t prevD = depth[prevIdx];
                const uint32_t prevId = grp.memberEmitterIds[j - 1u];
                const bool comesBefore = (dKey < prevD) || (dKey == prevD && idKey < prevId);
                if (!comesBefore) {
                    break;
                }
                grp.memberIndices[j] = grp.memberIndices[j - 1u];
                grp.memberEmitterIds[j] = grp.memberEmitterIds[j - 1u];
                --j;
            }
            grp.memberIndices[j] = idxKey;
            grp.memberEmitterIds[j] = idKey;
        }

        // Add 1 WriteDrainSummary dispatch per group.
        grp.estimatedDispatchesPerSubstep += 1u;

        // Barrier phases per ComputeGpu group:
        // Transfer->Compute(1) + Compute->Compute scan/compact(1) + Cascade level sync(maxCascadeDepth)
        // + Compute->VS(1) + Compute->Transfer->Host drain summary(2). (Indirect adds +1 when active.)
        grp.estimatedBarrierPhases = 5u + static_cast<uint32_t>(grp.maxCascadeDepth);

        // Double-buffered resident state pages + trail + scratch.
        uint64_t doubleState = 0u;
        uint64_t withTrail = 0u;
        if (!CheckMulU64(grp.estimatedStateBytes, 2u, doubleState) ||
            !CheckAddU64(doubleState, grp.estimatedTrailBytes, withTrail) ||
            !CheckAddU64(withTrail, grp.estimatedScratchBytes, grp.estimatedTotalGpuBytes)) {
            return Result<ComputeGroupGraphResult>::Failure(
                MakePlanError(ErrorCode::SizeOverflow, "group total GPU storage bytes overflow", g));
        }

        if (!CheckAddU64(totalEffectFanOut, grp.maxCascadeFanOutPerStep, totalEffectFanOut) ||
            totalEffectFanOut > UINT32_MAX) {
            return Result<ComputeGroupGraphResult>::Failure(
                MakePlanError(ErrorCode::SizeOverflow, "effect cascade fan-out total overflow", g));
        }
    }
    result.totalEstimatedCascadeFanOut = static_cast<uint32_t>(totalEffectFanOut);

    if (options.maxCascadeFanOutBudgetPerStep > 0u &&
        result.totalEstimatedCascadeFanOut > options.maxCascadeFanOutBudgetPerStep) {
        return Result<ComputeGroupGraphResult>::Failure(MakePlanError(
            ErrorCode::QuotaExceeded, "estimated cascade fan-out exceeds maxCascadeFanOutBudgetPerStep", 3u));
    }

    // Canonically sort dependency groups by minEmitterId ascending and remap groupId & emitterToGroup.
    for (uint32_t i = 1u; i < result.groupCount; ++i) {
        const ComputeDependencyGroup key = result.groups[i];
        uint32_t j = i;
        while (j > 0u && key.minEmitterId < result.groups[j - 1u].minEmitterId) {
            result.groups[j] = result.groups[j - 1u];
            --j;
        }
        result.groups[j] = key;
    }
    for (uint32_t g = 0u; g < result.groupCount; ++g) {
        ComputeDependencyGroup& grp = result.groups[g];
        grp.groupId = g;
        for (uint32_t m = 0u; m < grp.memberCount; ++m) {
            result.emitterToGroup[grp.memberIndices[m]] = g;
        }
    }

    // Build global deterministic topological order across all emitters sorted by (cascadeDepth, emitterId).
    for (uint32_t i = 0u; i < n; ++i) {
        result.topologicalOrder[i] = i;
    }
    for (uint32_t i = 1u; i < n; ++i) {
        const uint32_t idxKey = result.topologicalOrder[i];
        const uint8_t dKey = depth[idxKey];
        const uint32_t idKey = emitters[idxKey].emitterId;
        uint32_t j = i;
        while (j > 0u) {
            const uint32_t prevIdx = result.topologicalOrder[j - 1u];
            const uint8_t prevD = depth[prevIdx];
            const uint32_t prevId = emitters[prevIdx].emitterId;
            const bool comesBefore = (dKey < prevD) || (dKey == prevD && idKey < prevId);
            if (!comesBefore) {
                break;
            }
            result.topologicalOrder[j] = result.topologicalOrder[j - 1u];
            --j;
        }
        result.topologicalOrder[j] = idxKey;
    }

    return Result<ComputeGroupGraphResult>::Success(result);
}

ComputeHybridExecutionSchedule EvaluateHybridExecutionSchedule(
    const ComputeGroupGraphResult& graph, const ComputeDeviceCapabilities& caps, SimMode requestedMode,
    ComputeRecoveryPolicy recoveryPolicy, const ComputeEffectBudgetLimits& budgetLimits) noexcept {
    ComputeHybridExecutionSchedule sched{};
    ComputeEffectPlanReport& report = sched.planReport;
    report.requestedMode = requestedMode;
    report.recoveryPolicy = recoveryPolicy;
    report.deviceGeneration = caps.deviceGeneration;

    if (graph.groupCount == 0u || graph.groupCount > kMaxComputeDependencyGroups) {
        report.supported = false;
        report.diagnostic = CapabilityDiagnosticCode::InvalidConfig;
        report.reason = StringView("empty or invalid ComputeGroupGraphResult");
        sched.valid = false;
        sched.scheduleDigest = ComputeScheduleDigest(sched);
        return sched;
    }

    report.groupCount = graph.groupCount;

    if (ValidateComputeCapabilitiesIntegrity(caps).IsErr()) {
        for (uint32_t g = 0u; g < graph.groupCount; ++g) {
            ComputeGroupPlanDecision dec{};
            dec.groupId = graph.groups[g].groupId;
            dec.analyticExclusion = ComputeExclusionReason::TamperedCapability;
            dec.computeExclusion = ComputeExclusionReason::TamperedCapability;
            dec.indirectExclusion = ComputeExclusionReason::TamperedCapability;
            dec.supported = false;
            report.groupDecisions[g] = dec;
        }
        report.supported = false;
        report.diagnostic = CapabilityDiagnosticCode::InvalidConfig;
        report.reason = StringView("InvalidConfig: tampered or contradictory ComputeDeviceCapabilities rejected");
        sched.valid = false;
        sched.scheduleDigest = ComputeScheduleDigest(sched);
        return sched;
    }

    bool allSupported = true;
    bool anyCpuFallback = false;
    bool anyBudgetSaturation = false;

    ComputeAggregatedResourceBudget budget{};

    for (uint32_t g = 0u; g < graph.groupCount; ++g) {
        const ComputeDependencyGroup& grp = graph.groups[g];
        ComputeGroupPlanDecision dec{};
        dec.groupId = grp.groupId;

        bool analyticOk = grp.analyticEligible && !grp.requiresStatefulHistory && caps.supportsAnalyticGpu;
        if (!grp.analyticEligible || grp.requiresStatefulHistory) {
            dec.analyticExclusion = ComputeExclusionReason::RequiresStatefulHistory;
        } else if (!caps.supportsAnalyticGpu) {
            dec.analyticExclusion = ComputeExclusionReason::UnsupportedBackend;
        }

        const uint64_t analyticBytes = EstimateAnalyticBirthPageBytes(grp);
        if (analyticOk) {
            if (budgetLimits.maxTotalGpuParticles > 0u &&
                (budget.totalGpuParticles + grp.totalParticlesInGroup) > budgetLimits.maxTotalGpuParticles) {
                analyticOk = false;
                dec.analyticExclusion = ComputeExclusionReason::GpuParticleBudgetExceeded;
                anyBudgetSaturation = true;
            } else if (budgetLimits.maxTotalStorageBytes > 0u &&
                       (analyticBytes > budgetLimits.maxTotalStorageBytes ||
                        (budget.totalGpuStorageBytes + budget.totalAnalyticBirthPageBytes) >
                            (budgetLimits.maxTotalStorageBytes - analyticBytes))) {
                analyticOk = false;
                dec.analyticExclusion = ComputeExclusionReason::EffectStorageBudgetExceeded;
                anyBudgetSaturation = true;
            }
        }

        ComputeExclusionReason computeExcl =
            CheckComputeEligibility(grp, caps, recoveryPolicy, report.missingFeatures);
        bool computeOk = (computeExcl == ComputeExclusionReason::None);
        bool indirectOk = computeOk && caps.supportsSingleDrawIndexedIndirect;
        ComputeExclusionReason indirectExcl =
            computeOk ? (indirectOk ? ComputeExclusionReason::None : ComputeExclusionReason::SingleIndirectNotSupported)
                      : computeExcl;

        // Check cross-group resource budget limits if this group would run on ComputeGpu.
        if (computeOk && !analyticOk && requestedMode != SimMode::CpuOnly) {
            const uint32_t groupIndirectDraws = grp.memberCount;
            const uint32_t barrierWithIndirect = grp.estimatedBarrierPhases + (indirectOk ? 1u : 0u);
            const uint32_t barrierDirectOnly = grp.estimatedBarrierPhases;

            if (budgetLimits.maxCascadeFanOutPerStep > 0u &&
                (budget.totalCascadeFanOut + grp.maxCascadeFanOutPerStep) > budgetLimits.maxCascadeFanOutPerStep) {
                computeOk = false;
                computeExcl = ComputeExclusionReason::CascadeFanOutBudgetExceeded;
                indirectOk = false;
                indirectExcl = computeExcl;
                anyBudgetSaturation = true;
            } else if (budgetLimits.maxTotalGpuParticles > 0u &&
                       (budget.totalGpuParticles + grp.totalParticlesInGroup) > budgetLimits.maxTotalGpuParticles) {
                computeOk = false;
                computeExcl = ComputeExclusionReason::GpuParticleBudgetExceeded;
                indirectOk = false;
                indirectExcl = computeExcl;
                anyBudgetSaturation = true;
            } else if (budgetLimits.maxTotalStorageBytes > 0u &&
                       (grp.estimatedTotalGpuBytes > budgetLimits.maxTotalStorageBytes ||
                        (budget.totalGpuStorageBytes + budget.totalAnalyticBirthPageBytes) >
                            (budgetLimits.maxTotalStorageBytes - grp.estimatedTotalGpuBytes))) {
                computeOk = false;
                computeExcl = ComputeExclusionReason::EffectStorageBudgetExceeded;
                indirectOk = false;
                indirectExcl = computeExcl;
                anyBudgetSaturation = true;
            } else if (budgetLimits.maxTotalDispatchesPerSubstep > 0u &&
                       (budget.totalComputeDispatches + grp.estimatedDispatchesPerSubstep) >
                           budgetLimits.maxTotalDispatchesPerSubstep) {
                computeOk = false;
                computeExcl = ComputeExclusionReason::DispatchBudgetExceeded;
                indirectOk = false;
                indirectExcl = computeExcl;
                anyBudgetSaturation = true;
            } else if (budgetLimits.maxTotalBarrierPhases > 0u &&
                       (budget.totalBarrierPhases + barrierDirectOnly) > budgetLimits.maxTotalBarrierPhases) {
                computeOk = false;
                computeExcl = ComputeExclusionReason::BarrierPhaseBudgetExceeded;
                indirectOk = false;
                indirectExcl = computeExcl;
                anyBudgetSaturation = true;
            } else if (indirectOk) {
                // If only indirect draw count or the extra indirect barrier exceeds budget,
                // cleanly downgrade drawMode to DirectInstanced with an explicit indirectExclusion reason.
                if (budgetLimits.maxTotalIndirectDraws > 0u &&
                    (budget.totalIndirectDrawCalls + groupIndirectDraws) > budgetLimits.maxTotalIndirectDraws) {
                    indirectOk = false;
                    indirectExcl = ComputeExclusionReason::IndirectDrawBudgetExceeded;
                } else if (budgetLimits.maxTotalBarrierPhases > 0u &&
                           (budget.totalBarrierPhases + barrierWithIndirect) > budgetLimits.maxTotalBarrierPhases) {
                    indirectOk = false;
                    indirectExcl = ComputeExclusionReason::BarrierPhaseBudgetExceeded;
                }
            }
        }

        dec.computeExclusion = computeExcl;
        dec.indirectExclusion = indirectExcl;

        const bool cpuOk = grp.cpuEquivalentAvailable;
        if (!cpuOk) {
            dec.cpuExclusion = ComputeExclusionReason::MissingCpuEquivalent;
        }

        switch (requestedMode) {
            case SimMode::CpuOnly:
                if (cpuOk) {
                    dec.selectedPath = ComputeExecutionPath::Cpu;
                    dec.drawMode = ComputeDrawMode::None;
                    dec.supported = true;
                    ++budget.totalCpuFallbackGroups;
                } else {
                    dec.supported = false;
                    allSupported = false;
                }
                break;

            case SimMode::Auto:
                if (analyticOk) {
                    dec.selectedPath = ComputeExecutionPath::AnalyticGpu;
                    dec.drawMode = ComputeDrawMode::None;
                    dec.supported = true;
                    ++budget.totalAnalyticGpuGroups;
                    budget.totalAnalyticBirthPageBytes += analyticBytes;
                    budget.totalAnalyticDrawCalls += grp.memberCount;
                    budget.totalGpuParticles += grp.totalParticlesInGroup;
                    budget.totalBarrierPhases += 1u; // Upload -> VertexShader read
                } else if (computeOk) {
                    dec.selectedPath = ComputeExecutionPath::ComputeGpu;
                    dec.drawMode =
                        indirectOk ? ComputeDrawMode::SingleIndexedIndirect : ComputeDrawMode::DirectInstanced;
                    dec.supported = true;
                    ++budget.totalComputeGpuGroups;
                    budget.totalStateStorageBytes += grp.estimatedStateBytes * 2u;
                    budget.totalTrailStorageBytes += grp.estimatedTrailBytes;
                    budget.totalScratchStorageBytes += grp.estimatedScratchBytes;
                    budget.totalGpuStorageBytes += grp.estimatedTotalGpuBytes;
                    budget.totalComputeDispatches += grp.estimatedDispatchesPerSubstep;
                    budget.totalGpuParticles += grp.totalParticlesInGroup;
                    budget.totalCascadeFanOut += grp.maxCascadeFanOutPerStep;
                    if (indirectOk) {
                        budget.totalIndirectDrawCalls += grp.memberCount;
                        budget.totalBarrierPhases += grp.estimatedBarrierPhases + 1u;
                    } else {
                        budget.totalDirectDrawCalls += grp.memberCount;
                        budget.totalBarrierPhases += grp.estimatedBarrierPhases;
                    }
                } else if (cpuOk) {
                    dec.selectedPath = ComputeExecutionPath::Cpu;
                    dec.drawMode = ComputeDrawMode::None;
                    dec.supported = true;
                    ++budget.totalCpuFallbackGroups;
                    anyCpuFallback = true;
                } else {
                    dec.supported = false;
                    allSupported = false;
                }
                break;

            case SimMode::ForceGpu:
                if (analyticOk) {
                    dec.selectedPath = ComputeExecutionPath::AnalyticGpu;
                    dec.drawMode = ComputeDrawMode::None;
                    dec.supported = true;
                    ++budget.totalAnalyticGpuGroups;
                    budget.totalAnalyticBirthPageBytes += analyticBytes;
                    budget.totalAnalyticDrawCalls += grp.memberCount;
                    budget.totalGpuParticles += grp.totalParticlesInGroup;
                    budget.totalBarrierPhases += 1u;
                } else if (computeOk) {
                    dec.selectedPath = ComputeExecutionPath::ComputeGpu;
                    dec.drawMode =
                        indirectOk ? ComputeDrawMode::SingleIndexedIndirect : ComputeDrawMode::DirectInstanced;
                    dec.supported = true;
                    ++budget.totalComputeGpuGroups;
                    budget.totalStateStorageBytes += grp.estimatedStateBytes * 2u;
                    budget.totalTrailStorageBytes += grp.estimatedTrailBytes;
                    budget.totalScratchStorageBytes += grp.estimatedScratchBytes;
                    budget.totalGpuStorageBytes += grp.estimatedTotalGpuBytes;
                    budget.totalComputeDispatches += grp.estimatedDispatchesPerSubstep;
                    budget.totalGpuParticles += grp.totalParticlesInGroup;
                    budget.totalCascadeFanOut += grp.maxCascadeFanOutPerStep;
                    if (indirectOk) {
                        budget.totalIndirectDrawCalls += grp.memberCount;
                        budget.totalBarrierPhases += grp.estimatedBarrierPhases + 1u;
                    } else {
                        budget.totalDirectDrawCalls += grp.memberCount;
                        budget.totalBarrierPhases += grp.estimatedBarrierPhases;
                    }
                } else {
                    // ForceGpu MUST NEVER fall back to CPU!
                    dec.selectedPath = ComputeExecutionPath::None;
                    dec.drawMode = ComputeDrawMode::None;
                    dec.supported = false;
                    allSupported = false;
                }
                break;
        }

        report.groupDecisions[g] = dec;
    }

    if (!allSupported) {
        // Atomic whole-effect rejection: clear all group selections so zero partial publish can occur,
        // while preserving exact exclusion reasons on every group for diagnostics.
        for (uint32_t g = 0u; g < graph.groupCount; ++g) {
            report.groupDecisions[g].selectedPath = ComputeExecutionPath::None;
            report.groupDecisions[g].drawMode = ComputeDrawMode::None;
            report.groupDecisions[g].supported = false;
        }
        report.supported = false;
        report.diagnostic = CapabilityDiagnosticCode::UnsupportedCapability;
        if (requestedMode == SimMode::ForceGpu) {
            report.reason =
                anyBudgetSaturation
                    ? StringView("UnsupportedCapability: ForceGpu rejected; effect GPU budget saturated")
                    : StringView("UnsupportedCapability: ForceGpu rejected; required group lacks GPU Compute");
        } else {
            report.reason = StringView("UnsupportedCapability: no equivalent execution path available for group");
        }
        sched.valid = false;
        sched.isHybrid = false;
        sched.budget = ComputeAggregatedResourceBudget{};
        sched.stepCount = 0u;
        sched.scheduleDigest = ComputeScheduleDigest(sched);
        return sched;
    }

    // Build unified deterministic phase-ordered hybrid execution schedule across all groups.
    // Phase 0: UploadParams (all GPU groups: AnalyticGpu & ComputeGpu).
    for (uint32_t g = 0u; g < graph.groupCount; ++g) {
        const ComputeDependencyGroup& grp = graph.groups[g];
        const ComputeGroupPlanDecision& dec = report.groupDecisions[g];
        if (dec.selectedPath == ComputeExecutionPath::AnalyticGpu) {
            AppendScheduleStep(sched, g, ComputeSchedulePhase::UploadParams, dec.selectedPath, dec.drawMode, 0u, 0u,
                               1u, 0u, EstimateAnalyticBirthPageBytes(grp));
        } else if (dec.selectedPath == ComputeExecutionPath::ComputeGpu) {
            AppendScheduleStep(sched, g, ComputeSchedulePhase::UploadParams, dec.selectedPath, dec.drawMode, 0u, 0u,
                               1u, 0u, grp.estimatedTotalGpuBytes);
        }
    }

    // Phase 1a: ComputeSimulate (base aging, prefix scan, compact, normal emit) across ComputeGpu groups.
    uint8_t maxScheduledCascadeDepth = 0u;
    for (uint32_t g = 0u; g < graph.groupCount; ++g) {
        const ComputeDependencyGroup& grp = graph.groups[g];
        const ComputeGroupPlanDecision& dec = report.groupDecisions[g];
        if (dec.selectedPath != ComputeExecutionPath::ComputeGpu) {
            continue;
        }
        if (grp.maxCascadeDepth > maxScheduledCascadeDepth) {
            maxScheduledCascadeDepth = grp.maxCascadeDepth;
        }
        const uint32_t trailDispatches = grp.hasTrailHistory ? 1u : 0u;
        const uint32_t cascadeDispatches = grp.totalFanOutChildren;
        const uint32_t summaryAndVisDispatches = grp.memberCount + 1u;
        const uint32_t simDispatches = grp.estimatedDispatchesPerSubstep >
                                               (trailDispatches + cascadeDispatches + summaryAndVisDispatches)
                                           ? (grp.estimatedDispatchesPerSubstep - trailDispatches - cascadeDispatches -
                                              summaryAndVisDispatches)
                                           : 1u;

        AppendScheduleStep(sched, g, ComputeSchedulePhase::ComputeSimulate, dec.selectedPath, dec.drawMode, 0u,
                           simDispatches, 1u, 0u, grp.estimatedStateBytes * 2u);
    }

    // Phase 1b: ComputeCascadeSync ordered globally by cascade depth level (1..maxScheduledCascadeDepth).
    for (uint8_t level = 1u; level <= maxScheduledCascadeDepth; ++level) {
        for (uint32_t g = 0u; g < graph.groupCount; ++g) {
            const ComputeDependencyGroup& grp = graph.groups[g];
            const ComputeGroupPlanDecision& dec = report.groupDecisions[g];
            if (dec.selectedPath != ComputeExecutionPath::ComputeGpu || grp.maxCascadeDepth < level) {
                continue;
            }
            uint32_t levelChildren = 0u;
            for (uint32_t m = 0u; m < grp.memberCount; ++m) {
                if (graph.emitterCascadeDepth[grp.memberIndices[m]] == level) {
                    ++levelChildren;
                }
            }
            AppendScheduleStep(sched, g, ComputeSchedulePhase::ComputeCascadeSync, dec.selectedPath, dec.drawMode,
                               level, levelChildren, 1u, 0u, 0u);
        }
    }

    // Phase 1c: ComputeTrailUpdate for trail-bearing ComputeGpu groups.
    for (uint32_t g = 0u; g < graph.groupCount; ++g) {
        const ComputeDependencyGroup& grp = graph.groups[g];
        const ComputeGroupPlanDecision& dec = report.groupDecisions[g];
        if (dec.selectedPath != ComputeExecutionPath::ComputeGpu || !grp.hasTrailHistory) {
            continue;
        }
        AppendScheduleStep(sched, g, ComputeSchedulePhase::ComputeTrailUpdate, dec.selectedPath, dec.drawMode, 0u, 1u,
                           0u, 0u, grp.estimatedTrailBytes);
    }

    // Phase 2: CpuSimulate (only for groups assigned Cpu; strictly absent under ForceGpu).
    for (uint32_t g = 0u; g < graph.groupCount; ++g) {
        const ComputeGroupPlanDecision& dec = report.groupDecisions[g];
        if (dec.selectedPath == ComputeExecutionPath::Cpu) {
            AppendScheduleStep(sched, g, ComputeSchedulePhase::CpuSimulate, dec.selectedPath, dec.drawMode, 0u, 0u, 0u,
                               0u, 0u);
        }
    }

    // Phase 3: AnalyticVertexEval (AnalyticGpu groups evaluate directly in vertex stage).
    for (uint32_t g = 0u; g < graph.groupCount; ++g) {
        const ComputeDependencyGroup& grp = graph.groups[g];
        const ComputeGroupPlanDecision& dec = report.groupDecisions[g];
        if (dec.selectedPath == ComputeExecutionPath::AnalyticGpu) {
            AppendScheduleStep(sched, g, ComputeSchedulePhase::AnalyticVertexEval, dec.selectedPath, dec.drawMode, 0u,
                               0u, 0u, 0u, EstimateAnalyticBirthPageBytes(grp));
        }
    }

    // Phase 4a: ComputeVisibilityAndIndirect across all ComputeGpu groups (batched before draw barriers).
    for (uint32_t g = 0u; g < graph.groupCount; ++g) {
        const ComputeDependencyGroup& grp = graph.groups[g];
        const ComputeGroupPlanDecision& dec = report.groupDecisions[g];
        if (dec.selectedPath != ComputeExecutionPath::ComputeGpu) {
            continue;
        }
        const bool isInd = dec.drawMode == ComputeDrawMode::SingleIndexedIndirect;
        AppendScheduleStep(sched, g, ComputeSchedulePhase::ComputeVisibilityAndIndirect, dec.selectedPath, dec.drawMode,
                           0u, grp.memberCount, 0u, isInd ? grp.memberCount : 0u, grp.estimatedScratchBytes);
    }

    // Phase 4b: BarrierSyncForDraw across all ComputeGpu groups (ComputeWrite -> VertexShaderRead & IndirectRead).
    for (uint32_t g = 0u; g < graph.groupCount; ++g) {
        const ComputeGroupPlanDecision& dec = report.groupDecisions[g];
        if (dec.selectedPath != ComputeExecutionPath::ComputeGpu) {
            continue;
        }
        const bool isInd = dec.drawMode == ComputeDrawMode::SingleIndexedIndirect;
        AppendScheduleStep(sched, g, ComputeSchedulePhase::BarrierSyncForDraw, dec.selectedPath, dec.drawMode, 0u, 0u,
                           isInd ? 2u : 1u, 0u, 0u);
    }

    // Phase 5: DrawSubmit (canonical group order across all active groups).
    for (uint32_t g = 0u; g < graph.groupCount; ++g) {
        const ComputeDependencyGroup& grp = graph.groups[g];
        const ComputeGroupPlanDecision& dec = report.groupDecisions[g];
        const uint32_t indDraws =
            (dec.selectedPath == ComputeExecutionPath::ComputeGpu &&
             dec.drawMode == ComputeDrawMode::SingleIndexedIndirect)
                ? grp.memberCount
                : 0u;
        AppendScheduleStep(sched, g, ComputeSchedulePhase::DrawSubmit, dec.selectedPath, dec.drawMode, 0u, 0u, 0u,
                           indDraws, 0u);
    }

    // Phase 6: DrainSummaryReadback (ComputeGpu writes async summary with 2 barrier phases: Compute->Transfer->Host).
    for (uint32_t g = 0u; g < graph.groupCount; ++g) {
        const ComputeGroupPlanDecision& dec = report.groupDecisions[g];
        const bool isCompute = dec.selectedPath == ComputeExecutionPath::ComputeGpu;
        AppendScheduleStep(sched, g, ComputeSchedulePhase::DrainSummaryReadback, dec.selectedPath, dec.drawMode, 0u,
                           isCompute ? 1u : 0u, isCompute ? 2u : 0u, 0u, 0u);
    }

    uint32_t distinctPaths = 0u;
    if (budget.totalAnalyticGpuGroups > 0u) {
        ++distinctPaths;
    }
    if (budget.totalComputeGpuGroups > 0u) {
        ++distinctPaths;
    }
    if (budget.totalCpuFallbackGroups > 0u) {
        ++distinctPaths;
    }

    report.supported = true;
    if (requestedMode == SimMode::Auto && anyCpuFallback) {
        report.diagnostic = CapabilityDiagnosticCode::FallbackToCpu;
        report.reason = anyBudgetSaturation
                            ? StringView("Auto hybrid plan resolved with budget-saturated CPU fallback group")
                            : StringView("Auto plan resolved with CPU fallback for non-GPU group");
    } else {
        report.diagnostic = CapabilityDiagnosticCode::Ok;
        report.reason = distinctPaths >= 2u ? StringView("Hybrid multi-group execution schedule resolved cleanly")
                                            : StringView("All dependency groups resolved cleanly");
    }

    sched.valid = true;
    sched.isHybrid = (distinctPaths >= 2u);
    sched.budget = budget;
    sched.scheduleDigest = ComputeScheduleDigest(sched);
    return sched;
}

Result<ComputeHybridExecutionSchedule> BuildHybridExecutionSchedule(
    const ComputeGroupGraphResult& graph, const ComputeDeviceCapabilities& caps, SimMode requestedMode,
    ComputeRecoveryPolicy recoveryPolicy, const ComputeEffectBudgetLimits& budgetLimits) noexcept {
    if (graph.groupCount == 0u || graph.groupCount > kMaxComputeDependencyGroups) {
        return Result<ComputeHybridExecutionSchedule>::Failure(
            MakePlanError(ErrorCode::InvalidArgument, "empty or invalid ComputeGroupGraphResult", 1u));
    }
    const Result<void> capCheck = ValidateComputeCapabilitiesIntegrity(caps);
    if (capCheck.IsErr()) {
        return Result<ComputeHybridExecutionSchedule>::Failure(capCheck.GetError());
    }
    const ComputeHybridExecutionSchedule sched =
        EvaluateHybridExecutionSchedule(graph, caps, requestedMode, recoveryPolicy, budgetLimits);
    if (!sched.valid || !sched.planReport.supported) {
        return Result<ComputeHybridExecutionSchedule>::Failure(MakePlanError(
            ErrorCode::UnsupportedPlatform,
            requestedMode == SimMode::ForceGpu
                ? "ForceGpu rejected: unsupported backend, missing Compute capability, or budget exceeded"
                : "no equivalent execution path available",
            2u));
    }
    return Result<ComputeHybridExecutionSchedule>::Success(sched);
}

ComputeEffectPlanReport EvaluateComputeEffectPlan(const ComputeGroupGraphResult& graph,
                                                  const ComputeDeviceCapabilities& caps, SimMode requestedMode,
                                                  ComputeRecoveryPolicy recoveryPolicy) noexcept {
    return EvaluateHybridExecutionSchedule(graph, caps, requestedMode, recoveryPolicy, ComputeEffectBudgetLimits{})
        .planReport;
}

Result<ComputeEffectPlanReport> SelectComputeEffectPlan(const ComputeGroupGraphResult& graph,
                                                        const ComputeDeviceCapabilities& caps, SimMode requestedMode,
                                                        ComputeRecoveryPolicy recoveryPolicy) noexcept {
    const Result<ComputeHybridExecutionSchedule> sched =
        BuildHybridExecutionSchedule(graph, caps, requestedMode, recoveryPolicy, ComputeEffectBudgetLimits{});
    if (sched.IsErr()) {
        return Result<ComputeEffectPlanReport>::Failure(sched.GetError());
    }
    return Result<ComputeEffectPlanReport>::Success(sched.Value().planReport);
}

} // namespace nova::vfx::compute
