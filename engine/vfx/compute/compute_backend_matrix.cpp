#include "compute_backend_matrix.hpp"

#include "hash/hash.hpp"

namespace nova::vfx::compute {
namespace {

[[nodiscard]] Error MakeMatrixError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("VFX.Compute.BackendMatrix"), StringView(message), position};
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

[[nodiscard]] bool IsNonComputeBackendProfile(rhi::BackendType backend, rhi::GraphicsProfile profile) noexcept {
    if (profile == rhi::GraphicsProfile::WebWebGL2 || profile == rhi::GraphicsProfile::AndroidGLES3) {
        return true;
    }
    return backend == rhi::BackendType::WebGL2 || backend == rhi::BackendType::Null ||
           backend == rhi::BackendType::Auto;
}

[[nodiscard]] bool IsComputeParityTarget(ComputeBackendTarget target) noexcept {
    return target == ComputeBackendTarget::D3D12 || target == ComputeBackendTarget::VulkanClassic ||
           target == ComputeBackendTarget::VulkanEnhanced || target == ComputeBackendTarget::Metal;
}

} // namespace

const char* ComputeBackendTargetName(ComputeBackendTarget target) noexcept {
    switch (target) {
        case ComputeBackendTarget::D3D12: return "D3D12";
        case ComputeBackendTarget::VulkanClassic: return "VulkanClassic";
        case ComputeBackendTarget::VulkanEnhanced: return "VulkanEnhanced";
        case ComputeBackendTarget::Metal: return "Metal";
        case ComputeBackendTarget::WebGL2: return "WebGL2";
        case ComputeBackendTarget::Count: break;
    }
    return "Unknown";
}

ComputeDeviceCapabilities MakeReferenceBackendCapabilities(ComputeBackendTarget target,
                                                           uint64_t deviceGeneration) noexcept {
    ComputeDeviceCapabilities caps{};
    caps.deviceGeneration = deviceGeneration == 0u ? 1u : deviceGeneration;

    switch (target) {
        case ComputeBackendTarget::D3D12:
            caps.backend = rhi::BackendType::D3D12;
            caps.profile = rhi::GraphicsProfile::WindowsD3D12;
            caps.tier = rhi::DeviceTier::Tier2;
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
            break;

        case ComputeBackendTarget::VulkanClassic:
            // Android Vulkan 1.1 classic baseline: DirectInstanced Compute verified, SingleDrawIndexedIndirect OFF.
            // Even if MultiDrawIndirect were advertised elsewhere, single indirect is never inferred.
            caps.backend = rhi::BackendType::Vulkan;
            caps.profile = rhi::GraphicsProfile::AndroidVulkan;
            caps.tier = rhi::DeviceTier::Tier1;
            caps.features = rhi::Feature::Compute | rhi::Feature::StorageBuffer;
            caps.queueSupportsComputeAndGraphics = true;
            caps.maxWorkgroupSizeX = 256u;
            caps.maxWorkgroupSizeY = 256u;
            caps.maxWorkgroupSizeZ = 64u;
            caps.maxWorkgroupInvocations = 256u;
            caps.maxSharedMemoryBytes = 16384u;
            caps.maxDispatchGroupsX = 65535u;
            caps.maxComputeStorageBuffersWrite = 4u;
            caps.maxVertexStorageBuffersRead = 4u;
            caps.maxStorageBufferBindingSize = UINT64_C(64) * 1024u * 1024u;
            caps.minStorageBufferOffsetAlignment = 256u;
            caps.maxDrawInstances = 65536u;
            caps.supportsAnalyticGpu = true;
            caps.supportsDirectInstancedComputeDraw = true;
            caps.supportsSingleDrawIndexedIndirect = false;
            caps.supportsAsyncCompletionSummary = true;
            caps.pipelinesVerified = true;
            caps.recoveryHistorySupported = true;
            caps.computeKernelVariantAvailable = true;
            break;

        case ComputeBackendTarget::VulkanEnhanced:
            // Android/Desktop Vulkan enhanced profile: explicit SingleDrawIndexedIndirect verified.
            caps.backend = rhi::BackendType::Vulkan;
            caps.profile = rhi::GraphicsProfile::AndroidVulkan;
            caps.tier = rhi::DeviceTier::Tier2;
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
            break;

        case ComputeBackendTarget::Metal:
            caps.backend = rhi::BackendType::Metal;
            caps.profile = rhi::GraphicsProfile::IosMetal;
            caps.tier = rhi::DeviceTier::Tier2;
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
            break;

        case ComputeBackendTarget::WebGL2:
        case ComputeBackendTarget::Count:
        default:
            caps.backend = rhi::BackendType::WebGL2;
            caps.profile = rhi::GraphicsProfile::WebWebGL2;
            caps.tier = rhi::DeviceTier::Tier0;
            caps.features = rhi::Feature::None;
            caps.queueSupportsComputeAndGraphics = false;
            caps.maxWorkgroupSizeX = 0u;
            caps.maxWorkgroupSizeY = 0u;
            caps.maxWorkgroupSizeZ = 0u;
            caps.maxWorkgroupInvocations = 0u;
            caps.maxSharedMemoryBytes = 0u;
            caps.maxDispatchGroupsX = 0u;
            caps.maxComputeStorageBuffersWrite = 0u;
            caps.maxVertexStorageBuffersRead = 0u;
            caps.maxStorageBufferBindingSize = 0u;
            caps.minStorageBufferOffsetAlignment = 256u;
            caps.maxDrawInstances = 65536u;
            caps.supportsAnalyticGpu = true;
            caps.supportsDirectInstancedComputeDraw = false;
            caps.supportsSingleDrawIndexedIndirect = false;
            caps.supportsAsyncCompletionSummary = false;
            caps.pipelinesVerified = false;
            caps.recoveryHistorySupported = true;
            caps.computeKernelVariantAvailable = false;
            break;
    }
    return caps;
}

const ComputeBackendMatrixEntry* ComputeBackendParityMatrix::FindTarget(ComputeBackendTarget target) const noexcept {
    for (uint32_t i = 0u; i < entryCount && i < kMaxBackendMatrixEntries; ++i) {
        if (entries[i].target == target) {
            return &entries[i];
        }
    }
    return nullptr;
}

Result<ComputeBackendParityMatrix> EvaluateDefaultBackendParityMatrix(
    const ComputeGroupGraphResult& graph, SimMode requestedMode, ComputeRecoveryPolicy recoveryPolicy,
    const ComputeEffectBudgetLimits& budgetLimits, uint64_t deviceGeneration) noexcept {
    static constexpr ComputeBackendTarget kDefaultTargets[5] = {
        ComputeBackendTarget::D3D12,
        ComputeBackendTarget::VulkanClassic,
        ComputeBackendTarget::VulkanEnhanced,
        ComputeBackendTarget::Metal,
        ComputeBackendTarget::WebGL2,
    };
    FixedArray<ComputeDeviceCapabilities, 5> caps{};
    for (uint32_t i = 0u; i < 5u; ++i) {
        caps[i] = MakeReferenceBackendCapabilities(kDefaultTargets[i], deviceGeneration);
    }
    return EvaluateCustomBackendParityMatrix(
        graph, Span<const ComputeBackendTarget>(kDefaultTargets, 5u),
        Span<const ComputeDeviceCapabilities>(caps.Data(), 5u), requestedMode, recoveryPolicy, budgetLimits);
}

Result<ComputeBackendParityMatrix> EvaluateCustomBackendParityMatrix(
    const ComputeGroupGraphResult& graph, Span<const ComputeBackendTarget> targets,
    Span<const ComputeDeviceCapabilities> capsList, SimMode requestedMode, ComputeRecoveryPolicy recoveryPolicy,
    const ComputeEffectBudgetLimits& budgetLimits) noexcept {
    if (graph.groupCount == 0u || graph.groupCount > kMaxComputeDependencyGroups) {
        return Result<ComputeBackendParityMatrix>::Failure(
            MakeMatrixError(ErrorCode::InvalidArgument, "empty or invalid ComputeGroupGraphResult", 1u));
    }
    if (targets.IsEmpty() || targets.Size() != capsList.Size() || targets.Size() > kMaxBackendMatrixEntries) {
        return Result<ComputeBackendParityMatrix>::Failure(
            MakeMatrixError(ErrorCode::InvalidArgument, "backend target/capabilities spans invalid or mismatched", 2u));
    }

    ComputeBackendParityMatrix matrix{};
    matrix.requestedMode = requestedMode;
    matrix.recoveryPolicy = recoveryPolicy;
    matrix.groupCount = graph.groupCount;
    matrix.entryCount = static_cast<uint32_t>(targets.Size());

    bool computeParityOk = true;
    bool haveComputeBaseline = false;
    uint32_t computeBaselineIdx = 0u;

    bool vulkanClassicOk = true;
    bool webgl2ExcludedOk = true;
    bool forceGpuFailClosedOk = true;

    uint64_t digest = kFnvOffsetBasis64;
    MixU32(digest, 0x4D383143u); // Domain tag "C18M"
    MixU32(digest, static_cast<uint32_t>(requestedMode));
    MixU32(digest, static_cast<uint32_t>(recoveryPolicy));
    MixU32(digest, graph.groupCount);

    for (uint32_t i = 0u; i < matrix.entryCount; ++i) {
        ComputeBackendMatrixEntry entry{};
        entry.target = targets[i];
        entry.backend = capsList[i].backend;
        entry.profile = capsList[i].profile;
        entry.capabilitiesIntegrityValid = ValidateComputeCapabilitiesIntegrity(capsList[i]).IsOk();
        entry.schedule = EvaluateHybridExecutionSchedule(graph, capsList[i], requestedMode, recoveryPolicy, budgetLimits);

        const ComputeEffectPlanReport& report = entry.schedule.planReport;

        // Audit ForceGpu fail-closed invariant on every backend entry.
        if (requestedMode == SimMode::ForceGpu) {
            if (report.supported) {
                for (uint32_t g = 0u; g < graph.groupCount; ++g) {
                    const ComputeExecutionPath p = report.groupDecisions[g].selectedPath;
                    if (p != ComputeExecutionPath::AnalyticGpu && p != ComputeExecutionPath::ComputeGpu) {
                        forceGpuFailClosedOk = false;
                    }
                }
            } else {
                for (uint32_t g = 0u; g < graph.groupCount; ++g) {
                    if (report.groupDecisions[g].selectedPath != ComputeExecutionPath::None ||
                        report.groupDecisions[g].supported) {
                        forceGpuFailClosedOk = false;
                    }
                }
            }
        }

        // Audit non-compute backend (WebGL2 / AndroidGLES3 / Null) exclusion.
        if (entry.target == ComputeBackendTarget::WebGL2 || IsNonComputeBackendProfile(entry.backend, entry.profile)) {
            for (uint32_t g = 0u; g < graph.groupCount; ++g) {
                const ComputeGroupPlanDecision& dec = report.groupDecisions[g];
                if (dec.selectedPath == ComputeExecutionPath::ComputeGpu) {
                    webgl2ExcludedOk = false;
                }
                if (entry.capabilitiesIntegrityValid &&
                    dec.computeExclusion != ComputeExclusionReason::UnsupportedBackend) {
                    webgl2ExcludedOk = false;
                }
                if (!entry.capabilitiesIntegrityValid &&
                    dec.computeExclusion != ComputeExclusionReason::TamperedCapability) {
                    webgl2ExcludedOk = false;
                }
            }
        }

        // Audit VulkanClassic direct-only rule when SingleDrawIndexedIndirect is false.
        if (entry.target == ComputeBackendTarget::VulkanClassic && !capsList[i].supportsSingleDrawIndexedIndirect) {
            for (uint32_t g = 0u; g < graph.groupCount; ++g) {
                const ComputeGroupPlanDecision& dec = report.groupDecisions[g];
                if (dec.drawMode == ComputeDrawMode::SingleIndexedIndirect) {
                    vulkanClassicOk = false;
                }
                if (dec.selectedPath == ComputeExecutionPath::ComputeGpu &&
                    dec.indirectExclusion != ComputeExclusionReason::SingleIndirectNotSupported) {
                    vulkanClassicOk = false;
                }
            }
        }

        // Audit execution-path parity across compute-capable backends (D3D12, VulkanClassic, VulkanEnhanced, Metal).
        if (IsComputeParityTarget(entry.target)) {
            if (!haveComputeBaseline) {
                haveComputeBaseline = true;
                computeBaselineIdx = i;
            } else {
                const ComputeEffectPlanReport& baseRep = matrix.entries[computeBaselineIdx].schedule.planReport;
                if (baseRep.supported != report.supported) {
                    computeParityOk = false;
                } else {
                    for (uint32_t g = 0u; g < graph.groupCount; ++g) {
                        if (baseRep.groupDecisions[g].selectedPath != report.groupDecisions[g].selectedPath) {
                            computeParityOk = false;
                        }
                    }
                }
            }
        }

        MixU32(digest, static_cast<uint32_t>(entry.target));
        MixU32(digest, static_cast<uint32_t>(entry.backend));
        MixU32(digest, static_cast<uint32_t>(entry.profile));
        MixU32(digest, entry.capabilitiesIntegrityValid ? 1u : 0u);
        MixU64(digest, entry.schedule.scheduleDigest);

        matrix.entries[i] = entry;
    }

    matrix.computeBackendsPathParity = computeParityOk;
    matrix.vulkanClassicDirectOnlyVerified = vulkanClassicOk;
    matrix.webgl2ComputeExcludedVerified = webgl2ExcludedOk;
    matrix.forceGpuFailClosedVerified = forceGpuFailClosedOk;
    matrix.matrixDigest = digest == 0u ? 1u : digest;

    return Result<ComputeBackendParityMatrix>::Success(matrix);
}

Result<void> ValidateBackendParityMatrix(const ComputeBackendParityMatrix& matrix) noexcept {
    if (matrix.entryCount == 0u || matrix.entryCount > kMaxBackendMatrixEntries || matrix.groupCount == 0u ||
        matrix.groupCount > kMaxComputeDependencyGroups) {
        return Result<void>::Failure(
            MakeMatrixError(ErrorCode::InvalidArgument, "empty or invalid ComputeBackendParityMatrix", 10u));
    }
    if (!matrix.forceGpuFailClosedVerified) {
        return Result<void>::Failure(MakeMatrixError(
            ErrorCode::InvalidState, "ForceGpu fail-closed invariant violated (CPU fallback or partial publish)", 11u));
    }
    if (!matrix.webgl2ComputeExcludedVerified) {
        return Result<void>::Failure(MakeMatrixError(
            ErrorCode::InvalidState, "non-compute backend failed to strictly exclude ComputeGpu", 12u));
    }
    if (!matrix.vulkanClassicDirectOnlyVerified) {
        return Result<void>::Failure(MakeMatrixError(
            ErrorCode::InvalidState, "VulkanClassic selected SingleIndexedIndirect without explicit support", 13u));
    }
    if (!matrix.computeBackendsPathParity) {
        return Result<void>::Failure(MakeMatrixError(
            ErrorCode::IncompatibleContent, "compute-capable backends diverged in per-group execution path", 14u));
    }

    // Verify every rejected path on every group & every backend carries an explicit non-None exclusion reason.
    for (uint32_t i = 0u; i < matrix.entryCount; ++i) {
        const ComputeBackendMatrixEntry& entry = matrix.entries[i];
        const ComputeEffectPlanReport& report = entry.schedule.planReport;
        for (uint32_t g = 0u; g < matrix.groupCount; ++g) {
            const ComputeGroupPlanDecision& dec = report.groupDecisions[g];
            if (!report.supported && dec.selectedPath != ComputeExecutionPath::None) {
                return Result<void>::Failure(MakeMatrixError(
                    ErrorCode::InvalidState, "failed effect plan leaked non-None group selection", i));
            }
            if (matrix.requestedMode == SimMode::ForceGpu && dec.selectedPath == ComputeExecutionPath::Cpu) {
                return Result<void>::Failure(MakeMatrixError(
                    ErrorCode::InvalidState, "ForceGpu leaked Cpu fallback path", i));
            }
            if (dec.selectedPath == ComputeExecutionPath::Cpu &&
                dec.analyticExclusion == ComputeExclusionReason::None &&
                dec.computeExclusion == ComputeExclusionReason::None &&
                matrix.requestedMode != SimMode::CpuOnly) {
                return Result<void>::Failure(MakeMatrixError(
                    ErrorCode::InvalidState, "Cpu fallback lacks explicit GPU exclusion reason", i));
            }
            if (dec.selectedPath == ComputeExecutionPath::ComputeGpu &&
                dec.drawMode == ComputeDrawMode::DirectInstanced &&
                dec.indirectExclusion == ComputeExclusionReason::None) {
                return Result<void>::Failure(MakeMatrixError(
                    ErrorCode::InvalidState, "DirectInstanced ComputeGpu lacks explicit indirectExclusion reason", i));
            }
        }
    }

    return Result<void>::Success();
}

} // namespace nova::vfx::compute
