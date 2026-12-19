#include "compute_plan.hpp"

#include "compute_state_layout.hpp"

namespace nova::vfx::compute {
namespace {

[[nodiscard]] Error MakePlanError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("VFX.Compute.Plan"), StringView(message), position};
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
    if (emitters.IsEmpty() || emitters.Size() > kMaxComputeEmittersPerEffect) {
        return Result<ComputeGroupGraphResult>::Failure(
            MakePlanError(ErrorCode::InvalidArgument, "emitter count must be 1..kMaxEmittersPerEffect", 1u));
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

    // Resolve parent indices and detect self-reference, unknown parent, cycles, and depth > kMaxCascadeDepth.
    FixedArray<int32_t, kMaxComputeEmittersPerEffect> parentIdx{};
    FixedArray<uint8_t, kMaxComputeEmittersPerEffect> depth{};
    FixedArray<uint32_t, kMaxComputeEmittersPerEffect> ufParent{};
    for (uint32_t i = 0u; i < n; ++i) {
        parentIdx[i] = -1;
        depth[i] = 0u;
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
        UnionNodes(ufParent, i, static_cast<uint32_t>(found));
    }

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
        if (steps > kMaxCascadeDepth) {
            return Result<ComputeGroupGraphResult>::Failure(
                MakePlanError(ErrorCode::QuotaExceeded, "sub-emitter cascade depth exceeds kMaxCascadeDepth (2)", i));
        }
        depth[i] = static_cast<uint8_t>(steps);
    }

    // Collect distinct Union-Find components and assign stable groupIds ordered by minimum emitterId.
    FixedArray<uint32_t, kMaxComputeEmittersPerEffect> rootToGroup{};
    for (uint32_t i = 0u; i < n; ++i) {
        rootToGroup[i] = UINT32_MAX;
    }

    ComputeGroupGraphResult result{};
    for (uint32_t i = 0u; i < n; ++i) {
        const uint32_t root = FindRoot(ufParent, i);
        uint32_t gid = rootToGroup[root];
        if (gid == UINT32_MAX) {
            gid = result.groupCount++;
            rootToGroup[root] = gid;
            ComputeDependencyGroup& grp = result.groups[gid];
            grp.groupId = gid;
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

        if (depth[i] > grp.maxCascadeDepth) {
            grp.maxCascadeDepth = depth[i];
        }
        if (parentIdx[i] >= 0) {
            grp.hasCascadeDependency = true;
            grp.requiresStatefulHistory = true;
            grp.analyticEligible = false;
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
    }

    // If a group has > 1 member, it has per-particle cross-emitter dependency -> never analytic.
    for (uint32_t g = 0u; g < result.groupCount; ++g) {
        ComputeDependencyGroup& grp = result.groups[g];
        if (grp.memberCount > 1u) {
            grp.hasCascadeDependency = true;
            grp.requiresStatefulHistory = true;
            grp.analyticEligible = false;
        }
    }

    return Result<ComputeGroupGraphResult>::Success(result);
}

ComputeEffectPlanReport EvaluateComputeEffectPlan(const ComputeGroupGraphResult& graph,
                                                  const ComputeDeviceCapabilities& caps, SimMode requestedMode,
                                                  ComputeRecoveryPolicy recoveryPolicy) noexcept {
    ComputeEffectPlanReport report{};
    report.requestedMode = requestedMode;
    report.recoveryPolicy = recoveryPolicy;
    report.deviceGeneration = caps.deviceGeneration;
    if (graph.groupCount == 0u || graph.groupCount > kMaxComputeDependencyGroups) {
        report.supported = false;
        report.diagnostic = CapabilityDiagnosticCode::InvalidConfig;
        report.reason = StringView("empty or invalid ComputeGroupGraphResult");
        return report;
    }
    if (ValidateComputeCapabilitiesIntegrity(caps).IsErr()) {
        report.supported = false;
        report.diagnostic = CapabilityDiagnosticCode::InvalidConfig;
        report.reason = StringView("InvalidConfig: tampered or contradictory ComputeDeviceCapabilities rejected");
        return report;
    }
    report.groupCount = graph.groupCount;

    bool allSupported = true;
    bool anyCpuFallback = false;

    for (uint32_t g = 0u; g < graph.groupCount; ++g) {
        const ComputeDependencyGroup& grp = graph.groups[g];
        ComputeGroupPlanDecision dec{};
        dec.groupId = grp.groupId;

        const bool analyticOk = grp.analyticEligible && !grp.requiresStatefulHistory && caps.supportsAnalyticGpu;
        if (!grp.analyticEligible || grp.requiresStatefulHistory) {
            dec.analyticExclusion = ComputeExclusionReason::RequiresStatefulHistory;
        } else if (!caps.supportsAnalyticGpu) {
            dec.analyticExclusion = ComputeExclusionReason::UnsupportedBackend;
        }

        const ComputeExclusionReason computeExcl =
            CheckComputeEligibility(grp, caps, recoveryPolicy, report.missingFeatures);
        dec.computeExclusion = computeExcl;
        const bool computeOk = (computeExcl == ComputeExclusionReason::None);

        if (computeOk) {
            if (!caps.supportsSingleDrawIndexedIndirect) {
                dec.indirectExclusion = ComputeExclusionReason::SingleIndirectNotSupported;
            }
        } else {
            dec.indirectExclusion = computeExcl;
        }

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
                } else if (computeOk) {
                    dec.selectedPath = ComputeExecutionPath::ComputeGpu;
                    dec.drawMode = caps.supportsSingleDrawIndexedIndirect ? ComputeDrawMode::SingleIndexedIndirect
                                                                          : ComputeDrawMode::DirectInstanced;
                    dec.supported = true;
                } else if (cpuOk) {
                    dec.selectedPath = ComputeExecutionPath::Cpu;
                    dec.drawMode = ComputeDrawMode::None;
                    dec.supported = true;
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
                } else if (computeOk) {
                    dec.selectedPath = ComputeExecutionPath::ComputeGpu;
                    dec.drawMode = caps.supportsSingleDrawIndexedIndirect ? ComputeDrawMode::SingleIndexedIndirect
                                                                          : ComputeDrawMode::DirectInstanced;
                    dec.supported = true;
                } else {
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
        // Atomic whole-effect rejection: clear all group selections so no partial publish can occur.
        for (uint32_t g = 0u; g < graph.groupCount; ++g) {
            report.groupDecisions[g].selectedPath = ComputeExecutionPath::None;
            report.groupDecisions[g].drawMode = ComputeDrawMode::None;
            report.groupDecisions[g].supported = false;
        }
        report.supported = false;
        report.diagnostic = CapabilityDiagnosticCode::UnsupportedCapability;
        report.reason = requestedMode == SimMode::ForceGpu
                            ? StringView("UnsupportedCapability: ForceGpu rejected; required group lacks GPU Compute")
                            : StringView("UnsupportedCapability: no equivalent execution path available for group");
        return report;
    }

    report.supported = true;
    if (requestedMode == SimMode::Auto && anyCpuFallback) {
        report.diagnostic = CapabilityDiagnosticCode::FallbackToCpu;
        report.reason = StringView("Auto plan resolved with CPU fallback for non-GPU group");
    } else {
        report.diagnostic = CapabilityDiagnosticCode::Ok;
        report.reason = StringView("All dependency groups resolved cleanly");
    }
    return report;
}

Result<ComputeEffectPlanReport> SelectComputeEffectPlan(const ComputeGroupGraphResult& graph,
                                                        const ComputeDeviceCapabilities& caps, SimMode requestedMode,
                                                        ComputeRecoveryPolicy recoveryPolicy) noexcept {
    if (graph.groupCount == 0u || graph.groupCount > kMaxComputeDependencyGroups) {
        return Result<ComputeEffectPlanReport>::Failure(
            MakePlanError(ErrorCode::InvalidArgument, "empty or invalid ComputeGroupGraphResult", 1u));
    }
    const Result<void> capCheck = ValidateComputeCapabilitiesIntegrity(caps);
    if (capCheck.IsErr()) {
        return Result<ComputeEffectPlanReport>::Failure(capCheck.GetError());
    }
    const ComputeEffectPlanReport report = EvaluateComputeEffectPlan(graph, caps, requestedMode, recoveryPolicy);
    if (!report.supported) {
        return Result<ComputeEffectPlanReport>::Failure(
            MakePlanError(ErrorCode::UnsupportedPlatform,
                          requestedMode == SimMode::ForceGpu
                              ? "ForceGpu rejected: unsupported backend or missing Compute capability"
                              : "no equivalent execution path available",
                          2u));
    }
    return Result<ComputeEffectPlanReport>::Success(report);
}

} // namespace nova::vfx::compute
