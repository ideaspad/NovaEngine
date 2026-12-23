#pragma once

#include <stddef.h>
#include <stdint.h>

#include "compute_plan.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"

namespace nova::vfx::compute {

inline constexpr uint32_t kMaxBackendMatrixEntries = 8u;

enum class ComputeBackendTarget : uint8_t {
    D3D12 = 0u,
    VulkanClassic = 1u,
    VulkanEnhanced = 2u,
    Metal = 3u,
    WebGL2 = 4u,
    Count = 5u,
};

[[nodiscard]] const char* ComputeBackendTargetName(ComputeBackendTarget target) noexcept;

// Reference baseline capability presets for cross-backend planning parity tests.
// Does NOT claim hardware execution; captures documented per-backend capability boundaries
// (D3D12, Android Vulkan 1.1 Classic vs Enhanced, Metal, and WebGL2).
[[nodiscard]] ComputeDeviceCapabilities MakeReferenceBackendCapabilities(
    ComputeBackendTarget target, uint64_t deviceGeneration = 1u) noexcept;

struct ComputeBackendMatrixEntry {
    ComputeBackendTarget target = ComputeBackendTarget::WebGL2;
    rhi::BackendType backend = rhi::BackendType::Null;
    rhi::GraphicsProfile profile = rhi::GraphicsProfile::Invalid;
    bool capabilitiesIntegrityValid = false;
    ComputeHybridExecutionSchedule schedule{};
};

struct ComputeBackendParityMatrix {
    SimMode requestedMode = SimMode::Auto;
    ComputeRecoveryPolicy recoveryPolicy = ComputeRecoveryPolicy::Continuous;
    uint32_t groupCount = 0u;
    uint32_t entryCount = 0u;
    FixedArray<ComputeBackendMatrixEntry, kMaxBackendMatrixEntries> entries{};

    bool computeBackendsPathParity = false;
    bool vulkanClassicDirectOnlyVerified = false;
    bool webgl2ComputeExcludedVerified = false;
    bool forceGpuFailClosedVerified = false;
    uint64_t matrixDigest = 0u;

    [[nodiscard]] const ComputeBackendMatrixEntry* FindTarget(ComputeBackendTarget target) const noexcept;
};

// Evaluates the canonical 5-target parity matrix (D3D12, VulkanClassic, VulkanEnhanced, Metal, WebGL2).
[[nodiscard]] Result<ComputeBackendParityMatrix> EvaluateDefaultBackendParityMatrix(
    const ComputeGroupGraphResult& graph, SimMode requestedMode,
    ComputeRecoveryPolicy recoveryPolicy = ComputeRecoveryPolicy::Continuous,
    const ComputeEffectBudgetLimits& budgetLimits = ComputeEffectBudgetLimits{},
    uint64_t deviceGeneration = 1u) noexcept;

// Evaluates a custom list of (target, capabilities) entries for parity & exclusion auditing.
[[nodiscard]] Result<ComputeBackendParityMatrix> EvaluateCustomBackendParityMatrix(
    const ComputeGroupGraphResult& graph, Span<const ComputeBackendTarget> targets,
    Span<const ComputeDeviceCapabilities> capsList, SimMode requestedMode,
    ComputeRecoveryPolicy recoveryPolicy = ComputeRecoveryPolicy::Continuous,
    const ComputeEffectBudgetLimits& budgetLimits = ComputeEffectBudgetLimits{}) noexcept;

// Validates cross-backend parity invariants:
// - Zero Cpu fallback or partial publish under ForceGpu on any backend
// - Strict exclusion of ComputeGpu on WebGL2 / AndroidGLES3 / Null with exact ComputeExclusionReason
// - Deterministic execution-path parity across compute-capable backends (D3D12, Vulkan Classic/Enhanced, Metal)
// - Every rejected path per group and per backend carries an explicit non-None ComputeExclusionReason
[[nodiscard]] Result<void> ValidateBackendParityMatrix(const ComputeBackendParityMatrix& matrix) noexcept;

} // namespace nova::vfx::compute
