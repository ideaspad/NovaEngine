#include "quality_types.hpp"

#include <type_traits>

namespace {

using namespace nova::presentation::quality;

static_assert(sizeof(QualityTier) == 1u && static_cast<size_t>(QualityTier::Count) == 4u);
static_assert(sizeof(BudgetDimension) == 1u && static_cast<size_t>(BudgetDimension::Count) == 7u);
static_assert(sizeof(QualityPolicyMode) == 1u && sizeof(TimingPolicyMode) == 1u);
static_assert(kDefaultCpuParticleColumnBytesPerSlot == 44u);
static_assert(kInstance2DBytes == 48u && kAnalyticBirthRecordBytes == 64u && kRgba8BytesPerPixel == 4u);
static_assert(QualityTierName(QualityTier::High)[0] == 'H');
static_assert(BudgetDimensionName(BudgetDimension::GpuTrackedBytes)[0] == 'G');

static_assert(std::is_trivially_copyable_v<ResourceBudgetVector> && std::is_standard_layout_v<ResourceBudgetVector>);
static_assert(std::is_trivially_copyable_v<VfxTierScalingBase> && std::is_standard_layout_v<VfxTierScalingBase>);
static_assert(std::is_trivially_copyable_v<VfxTierOverrideSpec> && std::is_standard_layout_v<VfxTierOverrideSpec>);
static_assert(std::is_trivially_copyable_v<VfxScaledConfig> && std::is_standard_layout_v<VfxScaledConfig>);
static_assert(std::is_trivially_copyable_v<SharedResourceRef> && std::is_standard_layout_v<SharedResourceRef>);
static_assert(std::is_trivially_copyable_v<GroupCandidatePlan> && std::is_standard_layout_v<GroupCandidatePlan>);
static_assert(std::is_trivially_copyable_v<DependencyGroupSpec> && std::is_standard_layout_v<DependencyGroupSpec>);
static_assert(std::is_trivially_copyable_v<QualityPolicy> && std::is_standard_layout_v<QualityPolicy>);
static_assert(std::is_trivially_copyable_v<PolicyValidationError> && std::is_standard_layout_v<PolicyValidationError>);

[[nodiscard]] constexpr bool VerifyTypesProbeConstexpr() noexcept {
    // Budget vector overflow, exact fit, and non-offsetting single-dimension rejection.
    constexpr ResourceBudgetVector a = ResourceBudgetVector::Make(100u, 200u, 300u, 4u, 5u, 6u, 1u);
    constexpr ResourceBudgetVector b = ResourceBudgetVector::Make(UINT64_MAX - 50u, 0u, 0u, 0u, 0u, 0u, 0u);
    ResourceBudgetVector sum{};
    if (a.TryAdd(b, sum)) {
        return false;
    }
    if (!a.TryAdd(ResourceBudgetVector::Make(50u, 50u, 50u, 1u, 1u, 1u, 1u), sum) ||
        sum.Get(BudgetDimension::CpuResidentBytes) != 150u || sum.Get(BudgetDimension::TargetAttachments) != 2u) {
        return false;
    }

    BudgetDimension dim = BudgetDimension::CpuResidentBytes;
    uint64_t req = 0u;
    uint64_t avail = 0u;
    constexpr ResourceBudgetVector hugeCpuTinyAttach = ResourceBudgetVector::Make(UINT64_MAX, 1000u, 1000u, 100u, 100u, 100u, 0u);
    if (a.FitsWithin(hugeCpuTinyAttach, dim, req, avail) || dim != BudgetDimension::TargetAttachments || req != 1u ||
        avail != 0u) {
        return false;
    }

    // Header validation guards for GroupCandidatePlan, DependencyGroupSpec, QualityPolicy.
    GroupCandidatePlan plan{};
    if (!IsValidGroupCandidatePlan(plan)) {
        return false;
    }
    plan.unboundedCapacity = true;
    if (IsValidGroupCandidatePlan(plan)) {
        return false;
    }
    plan.unboundedCapacity = false;
    plan.sharedRefCount = static_cast<uint32_t>(GroupCandidatePlan::kMaxSharedRefs) + 1u;
    if (IsValidGroupCandidatePlan(plan)) {
        return false;
    }

    DependencyGroupSpec grp{};
    grp.stableKey = 10u;
    grp.dependencyGroupId = 2u;
    if (!IsValidDependencyGroupHeader(grp)) {
        return false;
    }
    grp.parentGroupId = 2u; // Self-parenting must fail.
    if (IsValidDependencyGroupHeader(grp)) {
        return false;
    }

    QualityPolicy p{};
    p.policyVersion = 0u;
    if (IsValidQualityPolicyHeader(p)) {
        return false;
    }
    p = QualityPolicy{};
    p.windowFrameCount = QualityPolicy::kMaxWindowFrames + 1u;
    if (IsValidQualityPolicyHeader(p)) {
        return false;
    }
    p = QualityPolicy{};
    p.upgradeRatioThreshold = 1.0;
    p.downgradeRatioThreshold = 1.0;
    if (IsValidQualityPolicyHeader(p)) {
        return false;
    }
    p = QualityPolicy{};
    p.hasCostTarget = true;
    p.cpuTargetMs = 16.0;
    p.gpuTargetMs = 0.0; // CpuAndGpu requires positive gpuTargetMs.
    if (IsValidQualityPolicyHeader(p)) {
        return false;
    }
    p.timingMode = TimingPolicyMode::CpuOnly;
    if (!IsValidQualityPolicyHeader(p)) {
        return false;
    }
    return true;
}

static_assert(VerifyTypesProbeConstexpr());

} // namespace

int NovaP22ProbeTypesHeader() noexcept {
    return static_cast<int>(nova::presentation::quality::QualityTier::High);
}
