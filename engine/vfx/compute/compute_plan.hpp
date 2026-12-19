#pragma once

#include <stddef.h>
#include <stdint.h>

#include "device/rhi_types.hpp"
#include "emitter.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

namespace nova::vfx::compute {

inline constexpr uint32_t kMaxComputeEmittersPerEffect = kMaxEmittersPerEffect;
inline constexpr uint32_t kMaxComputeDependencyGroups = kMaxEmittersPerEffect;
inline constexpr uint32_t kMaxComputeCascadeEdges = kMaxEmittersPerEffect * 2u;

enum class ComputeExecutionPath : uint8_t {
    None = 0u,
    AnalyticGpu = 1u,
    ComputeGpu = 2u,
    Cpu = 3u,
};

enum class ComputeDrawMode : uint8_t {
    None = 0u,
    DirectInstanced = 1u,
    SingleIndexedIndirect = 2u,
};

enum class ComputeRecoveryPolicy : uint8_t {
    RestartableDecorative = 0u,
    Continuous = 1u,
};

enum class ComputeExclusionReason : uint8_t {
    None = 0u,
    UnsupportedBackend = 1u,
    MissingComputeFeature = 2u,
    MissingStorageBufferFeature = 3u,
    MissingComputeGraphicsQueue = 4u,
    WorkgroupLimitExceeded = 5u,
    StorageBindingLimitExceeded = 6u,
    StorageBufferRangeExceeded = 7u,
    InvalidOffsetAlignment = 8u,
    InstanceLimitExceeded = 9u,
    PipelinesNotVerified = 10u,
    DirectComputeDrawNotVerified = 11u,
    MissingAsyncCompletionSummary = 12u,
    MissingRecoveryHistory = 13u,
    RequiresStatefulHistory = 14u,
    MissingCpuEquivalent = 15u,
    MissingKernelVariant = 16u,
    SingleIndirectNotSupported = 17u,
    TamperedCapability = 18u,
};

[[nodiscard]] const char* ComputeExclusionReasonName(ComputeExclusionReason reason) noexcept;

// Explicit capability record per (target, backend, deviceGeneration) (particle-compute.md §1).
// Single DrawIndexedIndirect is probed explicitly and NEVER inferred from MultiDrawIndirect/IndirectDrawCount.
struct ComputeDeviceCapabilities {
    rhi::BackendType backend = rhi::BackendType::Null;
    rhi::GraphicsProfile profile = rhi::GraphicsProfile::Invalid;
    rhi::DeviceTier tier = rhi::DeviceTier::Tier0;
    uint64_t deviceGeneration = 1u;

    rhi::Feature features = rhi::Feature::None;
    bool queueSupportsComputeAndGraphics = false;

    uint32_t maxWorkgroupSizeX = 0u;
    uint32_t maxWorkgroupSizeY = 0u;
    uint32_t maxWorkgroupSizeZ = 0u;
    uint32_t maxWorkgroupInvocations = 0u;
    uint32_t maxSharedMemoryBytes = 0u;
    uint32_t maxDispatchGroupsX = 0u;

    uint32_t maxComputeStorageBuffersWrite = 0u;
    uint32_t maxVertexStorageBuffersRead = 0u;
    uint64_t maxStorageBufferBindingSize = 0u;
    uint32_t minStorageBufferOffsetAlignment = 256u;
    uint32_t maxDrawInstances = 0u;

    bool supportsAnalyticGpu = false;
    bool supportsDirectInstancedComputeDraw = false;
    bool supportsSingleDrawIndexedIndirect = false;
    bool supportsAsyncCompletionSummary = false;
    bool pipelinesVerified = false;
    bool recoveryHistorySupported = false;
    bool computeKernelVariantAvailable = true;
};

// Validates that ComputeDeviceCapabilities has no spoofed/contradictory backend/profile/feature flags.
[[nodiscard]] Result<void> ValidateComputeCapabilitiesIntegrity(const ComputeDeviceCapabilities& caps) noexcept;

// Describes one emitter node participating in dependency-group locking and path routing.
struct ComputeEmitterPlanInput {
    uint32_t emitterId = 0u;
    uint32_t maxParticles = 1u;
    uint32_t columnFlags = 0u;
    uint32_t workgroupSize = 64u;
    uint32_t requiredSharedMemoryBytes = 256u;
    uint32_t requiredComputeWriteBindings = 4u;
    uint32_t requiredVertexReadBindings = 2u;

    // Optional parent death-cascade dependency (0 = root emitter).
    uint32_t deathParentEmitterId = 0u;

    // Semantic capability requirements (vfx.md §2).
    bool analyticEligible = false;
    bool requiresStatefulHistory = false; // speedLimit, state noise, dynamic force, cascade, trail
    bool hasTrailHistory = false;
    bool cpuEquivalentAvailable = true;
};

// One locked dependency group (e.g. {10}, {20, 30}, {40} for the 4-node effect).
// All members in a group MUST execute on the exact same backend (never GPU parent -> CPU child).
struct ComputeDependencyGroup {
    uint32_t groupId = 0u;
    uint32_t memberCount = 0u;
    FixedArray<uint32_t, kMaxComputeEmittersPerEffect> memberIndices{};
    FixedArray<uint32_t, kMaxComputeEmittersPerEffect> memberEmitterIds{};
    uint8_t maxCascadeDepth = 0u;

    bool analyticEligible = false;
    bool requiresStatefulHistory = false;
    bool hasCascadeDependency = false;
    bool hasTrailHistory = false;
    bool cpuEquivalentAvailable = true;

    uint32_t maxParticlesInGroup = 0u;
    uint32_t totalParticlesInGroup = 0u;
    uint32_t requiredWorkgroupSize = 64u;
    uint32_t requiredSharedMemoryBytes = 0u;
    uint32_t requiredComputeWriteBindings = 0u;
    uint32_t requiredVertexReadBindings = 0u;
    uint64_t estimatedStateBytes = 0u;
};

struct ComputeGroupGraphResult {
    uint32_t groupCount = 0u;
    FixedArray<ComputeDependencyGroup, kMaxComputeDependencyGroups> groups{};
    FixedArray<uint32_t, kMaxComputeEmittersPerEffect> emitterToGroup{};
};

struct ComputeGroupPlanDecision {
    uint32_t groupId = 0u;
    ComputeExecutionPath selectedPath = ComputeExecutionPath::None;
    ComputeDrawMode drawMode = ComputeDrawMode::None;
    ComputeExclusionReason analyticExclusion = ComputeExclusionReason::None;
    ComputeExclusionReason computeExclusion = ComputeExclusionReason::None;
    ComputeExclusionReason indirectExclusion = ComputeExclusionReason::None;
    ComputeExclusionReason cpuExclusion = ComputeExclusionReason::None;
    bool supported = false;
};

struct ComputeEffectPlanReport {
    bool supported = false;
    SimMode requestedMode = SimMode::Auto;
    ComputeRecoveryPolicy recoveryPolicy = ComputeRecoveryPolicy::Continuous;
    CapabilityDiagnosticCode diagnostic = CapabilityDiagnosticCode::Ok;
    rhi::Feature missingFeatures = rhi::Feature::None;
    uint64_t deviceGeneration = 0u;
    uint32_t groupCount = 0u;
    FixedArray<ComputeGroupPlanDecision, kMaxComputeDependencyGroups> groupDecisions{};
    StringView reason{};
};

// Validates the emitter dependency graph (unique non-zero IDs, valid parent references,
// no self-loops/cycles, cascade depth <= kMaxCascadeDepth) and locks dependent emitters
// into canonical Union-Find groups sorted by lowest emitterId.
[[nodiscard]] Result<ComputeGroupGraphResult> BuildComputeDependencyGroups(
    Span<const ComputeEmitterPlanInput> emitters) noexcept;

// Evaluates path routing and always returns the full diagnostic report (including per-group exclusion reasons).
[[nodiscard]] ComputeEffectPlanReport EvaluateComputeEffectPlan(
    const ComputeGroupGraphResult& graph, const ComputeDeviceCapabilities& caps, SimMode requestedMode,
    ComputeRecoveryPolicy recoveryPolicy = ComputeRecoveryPolicy::Continuous) noexcept;

// Evaluates path routing for every dependency group as an atomic whole.
// - Auto: AnalyticGpu (if eligible) -> ComputeGpu (if verified) -> Cpu (if equivalent).
// - CpuOnly: Cpu only.
// - ForceGpu: every required group MUST resolve to AnalyticGpu or ComputeGpu;
//   if any group fails, rejects the ENTIRE effect with ErrorCode::UnsupportedPlatform
//   and CapabilityDiagnosticCode::UnsupportedCapability (zero partial publish).
[[nodiscard]] Result<ComputeEffectPlanReport> SelectComputeEffectPlan(
    const ComputeGroupGraphResult& graph, const ComputeDeviceCapabilities& caps, SimMode requestedMode,
    ComputeRecoveryPolicy recoveryPolicy = ComputeRecoveryPolicy::Continuous) noexcept;

} // namespace nova::vfx::compute
