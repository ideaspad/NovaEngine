#include <limits>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <type_traits>

#include "hash/hash.hpp"
#include "math/pcg32.hpp"
#include "presentation_telemetry.hpp"
#include "quality_controller.hpp"
#include "quality_quota.hpp"
#include "quality_types.hpp"

namespace {

using namespace nova;
using namespace nova::diag;
using namespace nova::presentation::quality;

// -----------------------------------------------------------------------------
// Compile-time ABI, Layout, Enum & Shipping Purity Invariants (ADR-0012)
// -----------------------------------------------------------------------------
static_assert(sizeof(QualityTier) == 1u && std::is_same_v<std::underlying_type_t<QualityTier>, uint8_t> &&
              static_cast<size_t>(QualityTier::Count) == 4u);
static_assert(sizeof(BudgetDimension) == 1u && std::is_same_v<std::underlying_type_t<BudgetDimension>, uint8_t> &&
              static_cast<size_t>(BudgetDimension::Count) == 7u);
static_assert(sizeof(QualityPolicyMode) == 1u && std::is_same_v<std::underlying_type_t<QualityPolicyMode>, uint8_t>);
static_assert(sizeof(TimingPolicyMode) == 1u && std::is_same_v<std::underlying_type_t<TimingPolicyMode>, uint8_t>);
static_assert(sizeof(PlanRejectBits) == 4u && std::is_same_v<std::underlying_type_t<PlanRejectBits>, uint32_t> &&
              kKnownPlanRejectBitsMask == 0xFFu);
static_assert(sizeof(WindowInvalidReason) == 1u &&
              std::is_same_v<std::underlying_type_t<WindowInvalidReason>, uint8_t>);
static_assert(sizeof(SwitchAction) == 1u && std::is_same_v<std::underlying_type_t<SwitchAction>, uint8_t>);
static_assert(sizeof(SwitchReason) == 1u && std::is_same_v<std::underlying_type_t<SwitchReason>, uint8_t>);
static_assert(sizeof(ReplayComparisonStatus) == 1u &&
              std::is_same_v<std::underlying_type_t<ReplayComparisonStatus>, uint8_t>);
static_assert(sizeof(TelemetryMode) == 1u && std::is_same_v<std::underlying_type_t<TelemetryMode>, uint8_t>);
static_assert(sizeof(PresentationBreakReason) == 1u &&
              std::is_same_v<std::underlying_type_t<PresentationBreakReason>, uint8_t>);
static_assert(sizeof(PresentationStageKind) == 1u &&
              std::is_same_v<std::underlying_type_t<PresentationStageKind>, uint8_t>);
static_assert(sizeof(VfxExecRequestMode) == 1u && std::is_same_v<std::underlying_type_t<VfxExecRequestMode>, uint8_t>);
static_assert(sizeof(VfxExecPath) == 1u && std::is_same_v<std::underlying_type_t<VfxExecPath>, uint8_t>);
static_assert(sizeof(VfxRejectReason) == 1u && std::is_same_v<std::underlying_type_t<VfxRejectReason>, uint8_t>);
static_assert(sizeof(GpuSampleStatus) == 1u && std::is_same_v<std::underlying_type_t<GpuSampleStatus>, uint8_t>);

static_assert(std::is_trivially_copyable_v<ResourceBudgetVector> && std::is_standard_layout_v<ResourceBudgetVector> &&
              sizeof(ResourceBudgetVector) == 56u);
static_assert(std::is_trivially_copyable_v<VfxTierScalingBase> && std::is_standard_layout_v<VfxTierScalingBase>);
static_assert(std::is_trivially_copyable_v<VfxTierOverrideSpec> && std::is_standard_layout_v<VfxTierOverrideSpec>);
static_assert(std::is_trivially_copyable_v<VfxScaledConfig> && std::is_standard_layout_v<VfxScaledConfig>);
static_assert(std::is_trivially_copyable_v<GroupAllocationOutcome> &&
              std::is_standard_layout_v<GroupAllocationOutcome>);
static_assert(std::is_trivially_copyable_v<QuotaAllocationResult> && std::is_standard_layout_v<QuotaAllocationResult>);
static_assert(std::is_trivially_copyable_v<WindowEvaluationResult> &&
              std::is_standard_layout_v<WindowEvaluationResult>);
static_assert(std::is_trivially_copyable_v<QualitySwitchRecord> && std::is_standard_layout_v<QualitySwitchRecord>);
static_assert(std::is_trivially_copyable_v<FirstReplayDifference> && std::is_standard_layout_v<FirstReplayDifference>);
static_assert(std::is_trivially_copyable_v<ReplayFrameDirective> && std::is_standard_layout_v<ReplayFrameDirective>);
static_assert(std::is_trivially_copyable_v<TargetOverdrawSummary> && std::is_standard_layout_v<TargetOverdrawSummary>);
static_assert(std::is_trivially_copyable_v<PresentationObservationCounters> &&
              std::is_standard_layout_v<PresentationObservationCounters>);
static_assert(std::is_trivially_copyable_v<FirstBreakRecord> && std::is_standard_layout_v<FirstBreakRecord>);
static_assert(std::is_trivially_copyable_v<PresentationStageTimings> &&
              std::is_standard_layout_v<PresentationStageTimings>);
static_assert(std::is_trivially_copyable_v<VfxGroupDiagnostics> && std::is_standard_layout_v<VfxGroupDiagnostics>);
static_assert(std::is_trivially_copyable_v<GpuTimingSubmission> && std::is_standard_layout_v<GpuTimingSubmission>);
static_assert(std::is_trivially_copyable_v<GpuTimingReadback> && std::is_standard_layout_v<GpuTimingReadback>);
static_assert(std::is_trivially_copyable_v<PresentationGpuSample> && std::is_standard_layout_v<PresentationGpuSample>);
static_assert(std::is_trivially_copyable_v<FrameGpuSummary> && std::is_standard_layout_v<FrameGpuSummary>);
static_assert(std::is_trivially_copyable_v<PresentationFrameTelemetry> &&
              std::is_standard_layout_v<PresentationFrameTelemetry>);

#if NOVA_DIAG_IS_SHIPPING
static_assert(!IsTelemetryModeAllowedInCurrentBuild(TelemetryMode::DevelopmentCorrectness));
static_assert(!IsTelemetryModeAllowedInCurrentBuild(TelemetryMode::DevelopmentCost));
static_assert(IsTelemetryModeAllowedInCurrentBuild(TelemetryMode::Shipping));
static_assert(EffectiveTelemetryMode(TelemetryMode::DevelopmentCorrectness) == TelemetryMode::Shipping);
static_assert(EffectiveTelemetryMode(TelemetryMode::DevelopmentCost) == TelemetryMode::Shipping);
static_assert(!CapabilitiesForTelemetryMode(TelemetryMode::DevelopmentCorrectness).allowFaultInjection);
static_assert(!CapabilitiesForTelemetryMode(TelemetryMode::DevelopmentCorrectness).allowTestReadback);
static_assert(!CapabilitiesForTelemetryMode(TelemetryMode::DevelopmentCorrectness).allowCapabilityMasking);
static_assert(!CapabilitiesForTelemetryMode(TelemetryMode::DevelopmentCorrectness).allowHeavyTrace);
static_assert(CapabilitiesForTelemetryMode(TelemetryMode::Shipping).allowLowCostCounters);
#endif

uint64_t g_checks = 0u;
uint64_t g_failures = 0u;

void Check(bool condition, const char* label) noexcept {
    if (g_checks < UINT64_MAX) {
        ++g_checks;
    }
    if (!condition) {
        if (g_failures < UINT64_MAX) {
            ++g_failures;
        }
        printf("FAIL: %s\n", label);
    }
}

bool ApproxEqual(double a, double b, double eps = 1e-6) noexcept {
    return fabs(a - b) <= eps;
}

QualityPolicy MakeDefaultAutoPolicy() noexcept {
    QualityPolicy policy{};
    policy.policyVersion = 1u;
    policy.contentDigest = UINT64_C(0x1122334455667788);
    policy.mode = QualityPolicyMode::AdaptiveAuto;
    policy.timingMode = TimingPolicyMode::CpuAndGpu;
    policy.userMaxTier = QualityTier::High;
    policy.userMinTier = QualityTier::Minimal;
    policy.lockedTier = QualityTier::High;
    policy.hasCostTarget = true;
    policy.cpuTargetMs = 4.0;
    policy.gpuTargetMs = 8.0;
    policy.downgradeRatioThreshold = 1.0;
    policy.upgradeRatioThreshold = 0.8;
    policy.windowFrameCount = 60u;
    policy.downgradeConsecutiveWindows = 2u;
    policy.upgradeConsecutiveWindows = 5u;
    policy.cooldownValidWindows = 2u;
    policy.maxAsyncWaitFrames = 4u;
    policy.globalHardCap = ResourceBudgetVector::Make(
            UINT64_C(16) * 1024u * 1024u, UINT64_C(32) * 1024u * 1024u, UINT64_C(4) * 1024u * 1024u, 65536u, 262144u,
            524288u, 16u);
    return policy;
}

DependencyGroupSpec MakeGroupSpec(uint64_t stableKey, uint32_t groupId, bool critical, uint8_t criticality,
                                  uint64_t highCpuBytes, uint64_t medCpuBytes, uint64_t lowCpuBytes,
                                  uint64_t minCpuBytes, uint64_t highGpuBytes = 1024u, uint64_t medGpuBytes = 512u,
                                  uint64_t lowGpuBytes = 256u, uint64_t minGpuBytes = 128u) noexcept {
    DependencyGroupSpec g{};
    g.stableKey = stableKey;
    g.dependencyGroupId = groupId;
    g.isCritical = critical;
    g.criticality = criticality;
    g.boundsKnown = true;
    g.maxViewportCoverage = 0.5f;

    const uint64_t cpuVals[4] = {highCpuBytes, medCpuBytes, lowCpuBytes, minCpuBytes};
    const uint64_t gpuVals[4] = {highGpuBytes, medGpuBytes, lowGpuBytes, minGpuBytes};
    for (uint32_t t = 0u; t < 4u; ++t) {
        GroupCandidatePlan& p = g.plans[t];
        p.tier = static_cast<QualityTier>(t);
        p.simBackend = VfxExecPath::Cpu;
        p.planDigest = Mix64(stableKey ^ (static_cast<uint64_t>(t + 1u) << 32u));
        p.available = true;
        p.hasRequiredVariants = true;
        p.isNoDrawPlan = false;
        p.exclusiveCost = ResourceBudgetVector::Make(cpuVals[t], gpuVals[t], 1024u, 128u, 512u, 768u, 1u);
    }
    return g;
}

// -----------------------------------------------------------------------------
// 1. VFX 4-Tier Scaling & Override Table (quality.md §1)
// -----------------------------------------------------------------------------
void TestVfxTierScalingAndOverrides() {
    const VfxTierScalingBase base{128u, 40.0f, 9u, true};

    const VfxScaledConfig hi = EvaluateVfxTierScaling(base, QualityTier::High);
    Check(hi.maxParticles == 128u && ApproxEqual(hi.spawnRatePerSec, 40.0) && hi.burstCount == 9u && hi.ribbonEnabled,
          "P22-T1 High tier scaling (128, 40/s, burst 9, ribbon on)");

    const VfxScaledConfig med = EvaluateVfxTierScaling(base, QualityTier::Medium);
    Check(med.maxParticles == 64u && ApproxEqual(med.spawnRatePerSec, 30.0) && med.burstCount == 6u &&
                  med.ribbonEnabled,
          "P22-T1 Medium tier scaling (64, 30/s, burst 6, ribbon on)");

    const VfxScaledConfig low = EvaluateVfxTierScaling(base, QualityTier::Low);
    Check(low.maxParticles == 32u && ApproxEqual(low.spawnRatePerSec, 20.0) && low.burstCount == 4u &&
                  !low.ribbonEnabled,
          "P22-T1 Low tier scaling (32, 20/s, burst 4, ribbon off)");

    const VfxScaledConfig minTier = EvaluateVfxTierScaling(base, QualityTier::Minimal);
    Check(minTier.maxParticles == 16u && ApproxEqual(minTier.spawnRatePerSec, 10.0) && minTier.burstCount == 2u &&
                  !minTier.ribbonEnabled,
          "P22-T1 Minimal tier scaling (16, 10/s, burst 2, ribbon off)");

    // Counterexample from quality.md §1: Low, override cap 80, load cap 48, rate 0, burst 0.1, keep ribbon.
    VfxTierOverrideSpec ov{};
    ov.configured = true;
    ov.explicitMaxParticles = 80u;
    ov.hasRateScale = true;
    ov.rateScale = 0.0f;
    ov.hasBurstScale = true;
    ov.burstScale = 0.1f;
    ov.hasRibbonOverride = true;
    ov.ribbonEnabled = true;

    const VfxScaledConfig counter = EvaluateVfxTierScaling(base, QualityTier::Low, ov, 48u);
    Check(counter.maxParticles == 48u, "P22-T1 counterexample cap clamped to load cap 48");
    Check(ApproxEqual(counter.spawnRatePerSec, 0.0), "P22-T1 counterexample spawnRate 0/s");
    Check(counter.burstCount == 1u && !counter.burstRemoved,
          "P22-T1 counterexample burst floor with min 1 when scale in (0,1)");
    Check(counter.ribbonEnabled, "P22-T1 counterexample keeps base-enabled ribbon");

    // Explicit allow-ribbon MUST NOT enable ribbon if base ribbon was disabled.
    const VfxTierScalingBase noRibbonBase{128u, 40.0f, 9u, false};
    const VfxScaledConfig noRibbonRes = EvaluateVfxTierScaling(noRibbonBase, QualityTier::Low, ov, 48u);
    Check(!noRibbonRes.ribbonEnabled, "P22-T1 explicit allow-ribbon never enables disabled base ribbon");

    // Burst scale 0 removes burst; >= 1 keeps original.
    VfxTierOverrideSpec zeroBurst{};
    zeroBurst.configured = true;
    zeroBurst.hasBurstScale = true;
    zeroBurst.burstScale = 0.0f;
    const VfxScaledConfig zbRes = EvaluateVfxTierScaling(base, QualityTier::High, zeroBurst);
    Check(zbRes.burstCount == 0u && zbRes.burstRemoved, "P22-T1 burst scale 0 removes burst");

    VfxTierOverrideSpec gtOneBurst{};
    gtOneBurst.configured = true;
    gtOneBurst.hasBurstScale = true;
    gtOneBurst.burstScale = 2.0f;
    const VfxScaledConfig gbRes = EvaluateVfxTierScaling(base, QualityTier::Low, gtOneBurst);
    Check(gbRes.burstCount == 9u && !gbRes.burstRemoved, "P22-T1 burst scale >= 1 keeps original burst count");
}

// -----------------------------------------------------------------------------
// 2. Capacity-Derived Cost Estimator (quality.md §2.3)
// -----------------------------------------------------------------------------
void TestCapacityCostEstimator() {
    const Result<uint64_t> highCols = EstimateCpuVfxColumnsBytes(64u, 128u);
    const Result<uint64_t> lowCols = EstimateCpuVfxColumnsBytes(64u, 32u);
    Check(highCols.IsOk() && highCols.Value() == 352u * 1024u, "P22-T2 64x128x44B == 352 KiB");
    Check(lowCols.IsOk() && lowCols.Value() == 88u * 1024u, "P22-T2 64x32x44B == 88 KiB");

    const Result<uint64_t> overlap = EstimateTierTransitionPeakBytes(highCols.Value(), lowCols.Value());
    Check(overlap.IsOk() && overlap.Value() == 440u * 1024u, "P22-T2 High+Low overlap peak == 440 KiB");

    const Result<uint64_t> inst1View = EstimateInstanceUploadBytes(8192u, 1u, false);
    const Result<uint64_t> inst2ViewShared = EstimateInstanceUploadBytes(8192u, 2u, true);
    const Result<uint64_t> inst2ViewIndep = EstimateInstanceUploadBytes(8192u, 2u, false);
    Check(inst1View.IsOk() && inst1View.Value() == 384u * 1024u, "P22-T2 8192x48B == 384 KiB single viewport");
    Check(inst2ViewShared.IsOk() && inst2ViewShared.Value() == 384u * 1024u,
          "P22-T2 shared physical range counted once across 2 viewports");
    Check(inst2ViewIndep.IsOk() && inst2ViewIndep.Value() == 768u * 1024u,
          "P22-T2 independent 2-viewport upload doubles to 768 KiB");

    const Result<uint64_t> rt512 = EstimateRenderTargetBytes(512u, 512u, 4u, 1u, 1u);
    Check(rt512.IsOk() && rt512.Value() == 1024u * 1024u, "P22-T2 512x512 RGBA8 == 1 MiB");

    const Result<uint64_t> analytic = EstimateAnalyticUploadBytes(128u, 256u, 64u);
    Check(analytic.IsOk() && analytic.Value() == 128u * 64u + 256u,
          "P22-T2 analytic birth+param upload formula distinct from CPU upload");

    const Result<uint64_t> overflow = EstimateCpuVfxColumnsBytes(UINT32_MAX, UINT32_MAX, UINT32_MAX);
    Check(overflow.IsErr() && overflow.Code() == ErrorCode::SizeOverflow,
          "P22-T2 arithmetic overflow returns SizeOverflow");
}

// -----------------------------------------------------------------------------
// 3. Policy Validation, Global Quota, Safety Floor, Shared Dedup & Overlap Peak
// -----------------------------------------------------------------------------
void TestQuotaAllocatorAndSafetyFloors() {
    QualityQuotaAllocator allocator;

    // 3a. Policy validation rejections: duplicate key, cycle, unbounded capacity, missing critical floor.
    {
        QualityPolicy policy = MakeDefaultAutoPolicy();
        PolicyValidationError err{};

        DependencyGroupSpec dupGroups[2] = {
                MakeGroupSpec(1001u, 10u, true, 100u, 1024u, 512u, 256u, 128u),
                MakeGroupSpec(1001u, 20u, false, 10u, 1024u, 512u, 256u, 128u),
        };
        Check(!ValidateQualityPolicy(policy, Span<const DependencyGroupSpec>(dupGroups, 2), err) &&
                      err.code == ErrorCode::DuplicateKey,
              "P22-T3 rejects duplicate stableKey");

        DependencyGroupSpec cycGroups[2] = {
                MakeGroupSpec(1001u, 10u, true, 100u, 1024u, 512u, 256u, 128u),
                MakeGroupSpec(1002u, 20u, false, 10u, 1024u, 512u, 256u, 128u),
        };
        cycGroups[0].parentGroupId = 20u;
        cycGroups[1].parentGroupId = 10u;
        Check(!ValidateQualityPolicy(policy, Span<const DependencyGroupSpec>(cycGroups, 2), err) &&
                      err.code == ErrorCode::CyclicDependency,
              "P22-T3 rejects dependency group cycle");

        DependencyGroupSpec unbounded[1] = {MakeGroupSpec(1001u, 10u, true, 100u, 1024u, 512u, 256u, 128u)};
        unbounded[0].plans[0].unboundedCapacity = true;
        Check(!ValidateQualityPolicy(policy, Span<const DependencyGroupSpec>(unbounded, 1), err) &&
                      err.code == ErrorCode::InvalidArgument,
              "P22-T3 rejects unbounded capacity");

        DependencyGroupSpec noFloor[1] = {MakeGroupSpec(1001u, 10u, true, 100u, 1024u, 512u, 256u, 128u)};
        for (size_t t = 0u; t < 4u; ++t) {
            noFloor[0].plans[t].hasRequiredVariants = false;
        }
        Check(!ValidateQualityPolicy(policy, Span<const DependencyGroupSpec>(noFloor, 1), err) &&
                      err.code == ErrorCode::MissingDependency && err.affectedStableKey == 1001u,
              "P22-T3 rejects critical group missing executable safety-floor variant");
    }

    // 3b. Exact budget match vs off-by-1 byte & NO cross-dimension CPU->GPU offsetting.
    {
        QualityPolicy policy = MakeDefaultAutoPolicy();
        DependencyGroupSpec g[1] = {MakeGroupSpec(2001u, 1u, true, 100u, 4096u, 2048u, 1024u, 512u, 8000u, 4000u,
                                                  2000u, 1000u)};
        policy.globalHardCap = ResourceBudgetVector::Make(512u, 1000u, 1024u, 128u, 512u, 768u, 1u);
        const QuotaAllocationResult exactOk =
                allocator.Allocate(policy, QualityTier::High, ResourceBudgetVector{},
                                   Span<const DependencyGroupSpec>(g, 1));
        Check(exactOk.status == ErrorCode::Ok && exactOk.outcomeCount == 1u &&
                      exactOk.outcomes[0].actualTier == QualityTier::Minimal && exactOk.outcomes[0].visible,
              "P22-T3 exact budget match succeeds at safety floor with critical visibility preserved");

        // Off-by-1 byte on GPU while CPU has 10 MiB headroom: MUST FAIL (never offset GPU with CPU!).
        policy.globalHardCap = ResourceBudgetVector::Make(10u * 1024u * 1024u, 999u, 1024u, 128u, 512u, 768u, 1u);
        const QuotaAllocationResult offByOne =
                allocator.Allocate(policy, QualityTier::High, ResourceBudgetVector{},
                                   Span<const DependencyGroupSpec>(g, 1));
        Check(offByOne.status == ErrorCode::QuotaExceeded &&
                      offByOne.firstExceededDimension == BudgetDimension::GpuTrackedBytes &&
                      offByOne.exceededRequired == 1000u && offByOne.exceededAvailable == 999u &&
                      offByOne.affectedStableKey == 2001u,
              "P22-T3 off-by-1 GPU byte rejected without CPU headroom offsetting");
    }

    // 3c. Shared physical resource double-reference deduplication by (physicalResourceId, generation).
    {
        QualityPolicy policy = MakeDefaultAutoPolicy();
        DependencyGroupSpec groups[2] = {
                MakeGroupSpec(3001u, 1u, true, 50u, 1000u, 1000u, 1000u, 1000u, 0u, 0u, 0u, 0u),
                MakeGroupSpec(3002u, 2u, true, 50u, 1000u, 1000u, 1000u, 1000u, 0u, 0u, 0u, 0u),
        };
        SharedResourceRef sharedTex{};
        sharedTex.physicalResourceId = 777u;
        sharedTex.generation = 1u;
        sharedTex.cost = ResourceBudgetVector::Make(0u, 5000u, 0u, 0u, 0u, 0u, 0u);
        for (size_t i = 0u; i < 2u; ++i) {
            for (size_t t = 0u; t < 4u; ++t) {
                groups[i].plans[t].sharedRefs[0] = sharedTex;
                groups[i].plans[t].sharedRefCount = 1u;
            }
        }
        // Budget allows 5000 GPU bytes (fits ONCE if deduplicated, fails if double-counted as 10000).
        policy.globalHardCap = ResourceBudgetVector::Make(4000u, 5000u, 4096u, 512u, 2048u, 2048u, 4u);
        const QuotaAllocationResult dedupOk =
                allocator.Allocate(policy, QualityTier::High, ResourceBudgetVector{},
                                   Span<const DependencyGroupSpec>(groups, 2));
        Check(dedupOk.status == ErrorCode::Ok && dedupOk.uniqueSharedResourceCount == 1u &&
                      dedupOk.committedUsage.Get(BudgetDimension::GpuTrackedBytes) == 5000u,
              "P22-T3 shared physical resource (id=777, gen=1) deduplicated across 2 groups");

        // Different generation (gen=2) MUST be counted separately -> 10000 > 5000 -> QuotaExceeded.
        for (size_t t = 0u; t < 4u; ++t) {
            groups[1].plans[t].sharedRefs[0].generation = 2u;
        }
        const QuotaAllocationResult diffGen =
                allocator.Allocate(policy, QualityTier::High, ResourceBudgetVector{},
                                   Span<const DependencyGroupSpec>(groups, 2));
        Check(diffGen.status == ErrorCode::QuotaExceeded &&
                      diffGen.firstExceededDimension == BudgetDimension::GpuTrackedBytes &&
                      diffGen.exceededRequired == 10000u,
              "P22-T3 distinct generation (id=777, gen=2) charged separately");
    }

    // 3d. Old-pool overlap deferral (quality.md §2.3: 352 KiB High + 88 KiB Low = 440 KiB > 400 KiB cap).
    {
        QualityPolicy policy = MakeDefaultAutoPolicy();
        policy.mode = QualityPolicyMode::LockedTier;
        policy.lockedTier = QualityTier::Low;
        policy.globalHardCap = ResourceBudgetVector::Make(400u * 1024u, 1024u * 1024u, 1024u * 1024u, 65536u, 65536u,
                                                          65536u, 4u);

        DependencyGroupSpec g[1] = {
                MakeGroupSpec(4001u, 1u, true, 100u, 352u * 1024u, 176u * 1024u, 88u * 1024u, 44u * 1024u)};
        g[0].hasActiveOldPool = true;
        g[0].currentActiveTier = QualityTier::High;
        g[0].oldPoolOverlapCost = ResourceBudgetVector::Make(352u * 1024u, 0u, 0u, 0u, 0u, 0u, 0u);

        const QuotaAllocationResult deferred =
                allocator.Allocate(policy, QualityTier::Low, ResourceBudgetVector{},
                                   Span<const DependencyGroupSpec>(g, 1));
        Check(deferred.status == ErrorCode::QuotaExceeded && deferred.transitionDeferredForOverlap &&
                      deferred.exceededRequired == 440u * 1024u && deferred.exceededAvailable == 400u * 1024u,
              "P22-T3 High->Low transition deferred when 352+88=440 KiB exceeds 400 KiB overlap cap");

        // Retry after old pool finishes draining and retires -> succeeds with 88 KiB!
        g[0].hasActiveOldPool = false;
        const QuotaAllocationResult retried =
                allocator.Allocate(policy, QualityTier::Low, ResourceBudgetVector{},
                                   Span<const DependencyGroupSpec>(g, 1));
        Check(retried.status == ErrorCode::Ok &&
                      retried.committedUsage.Get(BudgetDimension::CpuResidentBytes) == 88u * 1024u &&
                      retried.outcomes[0].actualTier == QualityTier::Low,
              "P22-T3 transition succeeds at 88 KiB after old pool retires");
    }

    // 3e. Critical safety floor preserved while droppable decorative group degrades/drops, plus unknown bounds=16.
    {
        Check(QuantizeCoverageBucket(0.0f, false) == 16u, "P22-T3 unknown bounds conservatively bucket 16");
        Check(QuantizeCoverageBucket(0.25f, true) == 4u, "P22-T3 known 0.25 coverage -> bucket 4");
        Check(QuantizeCoverageBucket(1.0f, true) == 16u, "P22-T3 full coverage -> bucket 16");

        QualityPolicy policy = MakeDefaultAutoPolicy();
        // Enough CPU for critical floor (512) + upgrade critical to High (2048), NOT enough for decorative (1024).
        policy.globalHardCap = ResourceBudgetVector::Make(2500u, 10000u, 10000u, 1024u, 4096u, 4096u, 8u);

        DependencyGroupSpec groups[2] = {
                MakeGroupSpec(5001u, 1u, false, 10u, 2000u, 1500u, 1200u, 1024u),
                MakeGroupSpec(5002u, 2u, true, 100u, 2048u, 1024u, 768u, 512u),
        };
        groups[0].allowDropToNoDraw = true;
        groups[0].boundsKnown = true;
        groups[0].maxViewportCoverage = 0.1f;

        const QuotaAllocationResult res = allocator.Allocate(policy, QualityTier::High, ResourceBudgetVector{},
                                                             Span<const DependencyGroupSpec>(groups, 2));
        Check(res.status == ErrorCode::Ok, "P22-T3 allocation succeeds preserving critical visibility");
        const GroupAllocationOutcome* crit = res.FindOutcomeByStableKey(5002u);
        const GroupAllocationOutcome* deco = res.FindOutcomeByStableKey(5001u);
        Check(crit != nullptr && crit->visible && crit->actualTier == QualityTier::High,
              "P22-T3 critical hit/UI group preserved and upgraded first");
        Check(deco != nullptr && deco->droppedToNoDraw && !deco->visible,
              "P22-T3 explicitly droppable decorative group dropped cleanly when budget exhausted");
    }

    // 3f. Cross-backend parent-child dependency group split forbidden.
    {
        QualityPolicy policy = MakeDefaultAutoPolicy();
        policy.allowGraphicsBackendChangeWithQuality = true;
        DependencyGroupSpec groups[2] = {
                MakeGroupSpec(6001u, 20u, true, 100u, 1024u, 512u, 256u, 128u),
                MakeGroupSpec(6002u, 30u, true, 90u, 1024u, 512u, 256u, 128u),
        };
        groups[1].parentGroupId = 20u;
        // Parent runs CPU at all tiers; child High tries ComputeDirect (forbidden split!), Medium is CPU (allowed).
        groups[1].plans[static_cast<size_t>(QualityTier::High)].simBackend = VfxExecPath::ComputeDirect;

        const QuotaAllocationResult res = allocator.Allocate(policy, QualityTier::High, ResourceBudgetVector{},
                                                             Span<const DependencyGroupSpec>(groups, 2));
        const GroupAllocationOutcome* child = res.FindOutcomeByStableKey(6002u);
        Check(res.status == ErrorCode::Ok && child != nullptr && child->actualTier == QualityTier::Medium &&
                      child->actualBackend == VfxExecPath::Cpu &&
                      (child->rejectReasonMask & static_cast<uint32_t>(PlanRejectBits::CrossBackendDependency)) != 0u,
              "P22-T3 parent-child dependency group refuses cross-backend split and records rejection");

        // Regression (#105): critical child B visited BEFORE non-critical parent A.
        // Subcase A: Parent A has High=ComputeDirect (Low=Cpu), Child B has Cpu only -> Parent MUST NOT split away!
        DependencyGroupSpec revNoMatch[2] = {
                MakeGroupSpec(6101u, 10u, false, 10u, 1024u, 512u, 256u, 128u),
                MakeGroupSpec(6102u, 20u, true, 100u, 1024u, 512u, 256u, 128u),
        };
        revNoMatch[1].parentGroupId = 10u;
        revNoMatch[0].plans[static_cast<size_t>(QualityTier::High)].simBackend = VfxExecPath::ComputeDirect;
        const QuotaAllocationResult resRevA = allocator.Allocate(policy, QualityTier::High, ResourceBudgetVector{},
                                                                 Span<const DependencyGroupSpec>(revNoMatch, 2));
        const GroupAllocationOutcome* parentA = resRevA.FindOutcomeByStableKey(6101u);
        const GroupAllocationOutcome* childA = resRevA.FindOutcomeByStableKey(6102u);
        Check(resRevA.status == ErrorCode::Ok && parentA != nullptr && childA != nullptr &&
                      parentA->actualBackend == childA->actualBackend && parentA->actualBackend == VfxExecPath::Cpu &&
                      (parentA->rejectReasonMask & static_cast<uint32_t>(PlanRejectBits::CrossBackendDependency)) != 0u,
              "P22-T3 child-before-parent blocks parent Compute upgrade when child is Cpu-only");

        // Subcase B: Both Parent A and critical Child B have High=ComputeDirect (cost 4096 each), Low=Cpu (256 each);
        // budget (5000 CPU) fits ONE at High but NOT both -> atomic chain rejection keeps BOTH on Cpu (zero split)!
        QualityPolicy tightChainPolicy = MakeDefaultAutoPolicy();
        tightChainPolicy.allowGraphicsBackendChangeWithQuality = true;
        tightChainPolicy.globalHardCap =
                ResourceBudgetVector::Make(5000u, 100000u, 100000u, 4096u, 16384u, 16384u, 8u);
        DependencyGroupSpec revTight[2] = {
                MakeGroupSpec(6201u, 10u, false, 10u, 4096u, 4096u, 256u, 256u),
                MakeGroupSpec(6202u, 20u, true, 100u, 4096u, 4096u, 256u, 256u),
        };
        revTight[1].parentGroupId = 10u;
        for (size_t i = 0u; i < 2u; ++i) {
            revTight[i].plans[static_cast<size_t>(QualityTier::High)].simBackend = VfxExecPath::ComputeDirect;
            revTight[i].plans[static_cast<size_t>(QualityTier::Medium)].simBackend = VfxExecPath::ComputeDirect;
        }
        const QuotaAllocationResult resRevB =
                allocator.Allocate(tightChainPolicy, QualityTier::High, ResourceBudgetVector{},
                                   Span<const DependencyGroupSpec>(revTight, 2));
        const GroupAllocationOutcome* parentB = resRevB.FindOutcomeByStableKey(6201u);
        const GroupAllocationOutcome* childB = resRevB.FindOutcomeByStableKey(6202u);
        Check(resRevB.status == ErrorCode::Ok && parentB != nullptr && childB != nullptr &&
                      parentB->actualBackend == VfxExecPath::Cpu && childB->actualBackend == VfxExecPath::Cpu &&
                      parentB->actualTier == QualityTier::Low && childB->actualTier == QualityTier::Low,
              "P22-T3 child-before-parent tight budget keeps whole chain on Cpu with zero split");

        // Subcase C: Same chain with ample budget -> whole parent-child chain upgrades atomically to High(ComputeDirect)!
        tightChainPolicy.globalHardCap =
                ResourceBudgetVector::Make(16384u, 100000u, 100000u, 4096u, 16384u, 16384u, 8u);
        const QuotaAllocationResult resRevC =
                allocator.Allocate(tightChainPolicy, QualityTier::High, ResourceBudgetVector{},
                                   Span<const DependencyGroupSpec>(revTight, 2));
        const GroupAllocationOutcome* parentC = resRevC.FindOutcomeByStableKey(6201u);
        const GroupAllocationOutcome* childC = resRevC.FindOutcomeByStableKey(6202u);
        Check(resRevC.status == ErrorCode::Ok && parentC != nullptr && childC != nullptr &&
                      parentC->actualBackend == VfxExecPath::ComputeDirect &&
                      childC->actualBackend == VfxExecPath::ComputeDirect && parentC->actualTier == QualityTier::High &&
                      childC->actualTier == QualityTier::High,
              "P22-T3 child-before-parent ample budget upgrades whole chain atomically to ComputeDirect");

        // Subcase D: LockedTier with mismatched parent/child backends rejected atomically with IncompatibleContent.
        QualityPolicy lockedSplit = MakeDefaultAutoPolicy();
        lockedSplit.mode = QualityPolicyMode::LockedTier;
        lockedSplit.lockedTier = QualityTier::High;
        const QuotaAllocationResult resSplitFloor =
                allocator.Allocate(lockedSplit, QualityTier::High, ResourceBudgetVector{},
                                   Span<const DependencyGroupSpec>(revNoMatch, 2));
        Check(resSplitFloor.status == ErrorCode::IncompatibleContent && resSplitFloor.affectedStableKey == 6102u,
              "P22-T3 LockedTier mismatched parent-child backends rejected atomically");
    }
}

// -----------------------------------------------------------------------------
// 4. V12 9-Window Hysteresis Sequence & Edge Cases (quality.md §3.1, V12)
// -----------------------------------------------------------------------------
void TestV12NineWindowHysteresisAndEdges() {
    QualityPolicy policy = MakeDefaultAutoPolicy();
    QualityTierController ctrl;
    Check(ctrl.Configure(policy, QualityTier::High, 1u, 1u) == ErrorCode::Ok, "P22-T4 configure adaptive controller");

    // V12 exact 9-window sequence: 1.1, 1.1, 0.7, 0.7, plus five 0.7 -> switch ONLY on windows 2 and 9!
    const double ratios[9] = {1.1, 1.1, 0.7, 0.7, 0.7, 0.7, 0.7, 0.7, 0.7};
    uint32_t switchWindows[9]{};
    uint32_t switchCount = 0u;

    for (uint32_t w = 0u; w < 9u; ++w) {
        const uint64_t settledFrame = static_cast<uint64_t>(w + 1u) * 60u;
        const WindowEvaluationResult eval =
                ctrl.EvaluateRatioWindow(ratios[w], true, WindowInvalidReason::None, settledFrame);
        if (eval.action == SwitchAction::RequestDowngrade || eval.action == SwitchAction::RequestUpgrade) {
            switchWindows[switchCount++] = w + 1u;
            Check(ctrl.ConfirmSwitchApplied(eval.earliestApplyFrameId, UINT64_C(0xABC0) + w) == ErrorCode::Ok,
                  "P22-T4 confirm tier switch");
        }
    }

    Check(switchCount == 2u, "P22-T4 V12 9-window sequence switches exactly twice");
    Check(switchWindows[0] == 2u && switchWindows[1] == 9u,
          "P22-T4 V12 9-window sequence switches ONLY on windows 2 & 9");
    Check(ctrl.CurrentTier() == QualityTier::High,
          "P22-T4 V12 ends back at High after downgrade(w2)->cooldown(w3,w4)->upgrade(w9)");
    Check(ctrl.CooldownRemaining() == 2u, "P22-T4 cooldown starts at 2 after window 9 upgrade");

    // Cooldown MUST NOT be consumed by invalid windows!
    const WindowEvaluationResult invDuringCd =
            ctrl.EvaluateRatioWindow(0.5, false, WindowInvalidReason::GpuUnavailable, 600u);
    Check(invDuringCd.action == SwitchAction::InvalidReset && ctrl.CooldownRemaining() == 2u,
          "P22-T4 invalid window does NOT consume cooldown");

    // Exact threshold equality: 1.0 and 0.8 BOTH hold and clear streaks!
    Check(ctrl.Configure(policy, QualityTier::Medium, 1u, 1u) == ErrorCode::Ok, "P22-T4 reconfigure Medium");
    (void)ctrl.EvaluateRatioWindow(1.1, true, WindowInvalidReason::None, 60u);
    Check(ctrl.HighStreak() == 1u, "P22-T4 highStreak=1 after 1.1");
    const WindowEvaluationResult eqOne = ctrl.EvaluateRatioWindow(1.0, true, WindowInvalidReason::None, 120u);
    Check(eqOne.action == SwitchAction::Hold && ctrl.HighStreak() == 0u && ctrl.LowStreak() == 0u,
          "P22-T4 exact ratio == 1.0 holds and clears streaks");

    (void)ctrl.EvaluateRatioWindow(0.7, true, WindowInvalidReason::None, 180u);
    Check(ctrl.LowStreak() == 1u, "P22-T4 lowStreak=1 after 0.7");
    const WindowEvaluationResult eqPointEight = ctrl.EvaluateRatioWindow(0.8, true, WindowInvalidReason::None, 240u);
    Check(eqPointEight.action == SwitchAction::Hold && ctrl.LowStreak() == 0u && ctrl.HighStreak() == 0u,
          "P22-T4 exact ratio == 0.8 holds and clears streaks");

    // Switch failure clears streaks, retains old tier, and does NOT start cooldown!
    (void)ctrl.EvaluateRatioWindow(1.2, true, WindowInvalidReason::None, 300u);
    const WindowEvaluationResult reqDown = ctrl.EvaluateRatioWindow(1.2, true, WindowInvalidReason::None, 360u);
    Check(reqDown.action == SwitchAction::RequestDowngrade && ctrl.HasPendingSwitch(),
          "P22-T4 pending downgrade requested");
    // While pending switch exists, new windows do NOT accumulate streaks or request another switch.
    const WindowEvaluationResult whilePending = ctrl.EvaluateRatioWindow(1.5, true, WindowInvalidReason::None, 420u);
    Check(whilePending.action == SwitchAction::Hold, "P22-T4 pending switch suppresses new switch requests");

    ctrl.ReportSwitchFailed(421u, ErrorCode::QuotaExceeded);
    Check(!ctrl.HasPendingSwitch() && ctrl.CurrentTier() == QualityTier::Medium && ctrl.HighStreak() == 0u &&
                  ctrl.CooldownRemaining() == 0u && ctrl.FailedSwitchCount() == 1u &&
                  ctrl.LastFailureCode() == ErrorCode::QuotaExceeded,
          "P22-T4 switch failure clears streaks, keeps old tier, and does NOT start cooldown");

    // Immediate re-evaluation after failure succeeds without waiting on cooldown.
    (void)ctrl.EvaluateRatioWindow(1.3, true, WindowInvalidReason::None, 480u);
    const WindowEvaluationResult retryReq = ctrl.EvaluateRatioWindow(1.3, true, WindowInvalidReason::None, 540u);
    Check(retryReq.action == SwitchAction::RequestDowngrade && retryReq.targetTier == QualityTier::Low,
          "P22-T4 re-evaluates immediately after failed switch");
    Check(ctrl.ConfirmSwitchApplied(541u, UINT64_C(0xDEAD)) == ErrorCode::Ok &&
                  ctrl.CurrentTier() == QualityTier::Low && ctrl.CooldownRemaining() == 2u,
          "P22-T4 retry succeeds and starts 2-window cooldown");

    // Upper/lower bounds: Minimal blocks downgrade, High blocks upgrade.
    Check(ctrl.Configure(policy, QualityTier::Minimal, 1u, 1u) == ErrorCode::Ok, "P22-T4 reconfigure Minimal");
    (void)ctrl.EvaluateRatioWindow(1.5, true, WindowInvalidReason::None, 60u);
    const WindowEvaluationResult atFloor = ctrl.EvaluateRatioWindow(1.5, true, WindowInvalidReason::None, 120u);
    Check(atFloor.action == SwitchAction::Hold && ctrl.CurrentTier() == QualityTier::Minimal,
          "P22-T4 lower bound Minimal blocks downgrade");

    Check(ctrl.Configure(policy, QualityTier::High, 1u, 1u) == ErrorCode::Ok, "P22-T4 reconfigure High");
    for (int i = 0; i < 6; ++i) {
        const WindowEvaluationResult atCeil =
                ctrl.EvaluateRatioWindow(0.5, true, WindowInvalidReason::None, static_cast<uint64_t>(i + 1) * 60u);
        Check(atCeil.action == SwitchAction::Hold && ctrl.CurrentTier() == QualityTier::High,
              "P22-T4 upper bound High blocks upgrade");
    }

    // RecordOnly (no cost target) and LockedTier never switch.
    QualityPolicy recOnly = MakeDefaultAutoPolicy();
    recOnly.hasCostTarget = false;
    recOnly.mode = QualityPolicyMode::RecordOnly;
    Check(ctrl.Configure(recOnly, QualityTier::High, 1u, 1u) == ErrorCode::Ok, "P22-T4 configure RecordOnly");
    (void)ctrl.EvaluateRatioWindow(2.0, true, WindowInvalidReason::None, 60u);
    const WindowEvaluationResult recRes = ctrl.EvaluateRatioWindow(2.0, true, WindowInvalidReason::None, 120u);
    Check(recRes.action == SwitchAction::Hold && ctrl.CurrentTier() == QualityTier::High,
          "P22-T4 RecordOnly without cost target never switches");
}

// -----------------------------------------------------------------------------
// 5. 60-Frame Async Windowing, Exact P95 (57th), Out-of-Order, Missing GPU, Timeout, Pause & Mixed Load
// -----------------------------------------------------------------------------
void TestSixtyFrameAsyncWindowingAndEdgeCases() {
    // Verify exact P95 = 57th item in ascending order (1-based 57th = sorted[56]).
    double unsorted60[60]{};
    for (uint32_t i = 0u; i < 60u; ++i) {
        unsorted60[i] = static_cast<double>(60u - i); // 60.0 down to 1.0
    }
    const double p95 = QualityTierController::ComputeExactP95Ms(unsorted60, 60u);
    Check(ApproxEqual(p95, 57.0), "P22-T5 exact P95 of 1..60 is 57th item (57.0)");

    // Async latency example from quality.md §3.1:
    // Window 1 (frames 1..60) settles at frame 63; Window 2 (frames 61..120) settles at frame 123;
    // earliest apply frame is 124; partial frames 121..123 discarded on switch!
    QualityPolicy policy = MakeDefaultAutoPolicy();
    policy.cpuTargetMs = 10.0;
    policy.gpuTargetMs = 10.0;
    policy.maxAsyncWaitFrames = 4u;

    QualityTierController ctrl;
    Check(ctrl.Configure(policy, QualityTier::High, 1u, 1u) == ErrorCode::Ok, "P22-T5 configure async controller");

    WindowEvaluationResult settled{};
    bool didSettle = false;

    // Submit frames 1..63 CPU; deliver GPU readbacks with 3-frame latency (and intentionally out-of-order pairs!).
    bool window1Settled = false;
    uint64_t window1SettledFrame = 0u;
    bool window2Settled = false;
    uint64_t window2SettledFrame = 0u;
    uint64_t window2EarliestApply = 0u;
    SwitchAction window2Action = SwitchAction::Hold;

    for (uint64_t f = 1u; f <= 123u; ++f) {
        // CPU 5ms (ratio 0.5), GPU 12ms (ratio 1.2 > 1.0 -> max ratio 1.2).
        Check(ctrl.SubmitFrameCpu(1u, 1u, f, MetricValue::Available(5.0), settled, didSettle) == ErrorCode::Ok,
              "P22-T5 SubmitFrameCpu succeeds");
        Check(!didSettle, "P22-T5 CPU alone does not settle CpuAndGpu window");

        // Deliver out-of-order GPU readbacks in delayed pairs so frame 60 arrives at frame 63, frame 120 at frame 123.
        if (f >= 5u && (f % 2u) == 1u) {
            // Deliver frame (f - 3) BEFORE (f - 4) to test out-of-order async completion!
            const uint64_t newerSub = f - 3u;
            const uint64_t olderSub = f - 4u;
            Check(ctrl.CompleteFrameGpu(1u, 1u, newerSub, f, MetricValue::Available(12.0), settled, didSettle) ==
                          ErrorCode::Ok,
                  "P22-T5 CompleteFrameGpu out-of-order newer succeeds");
            if (didSettle && settled.startFrameId == 1u) {
                window1Settled = true;
                window1SettledFrame = settled.settledAtFrameId;
            } else if (didSettle && settled.startFrameId == 61u) {
                window2Settled = true;
                window2SettledFrame = settled.settledAtFrameId;
                window2EarliestApply = settled.earliestApplyFrameId;
                window2Action = settled.action;
            }
            Check(ctrl.CompleteFrameGpu(1u, 1u, olderSub, f, MetricValue::Available(12.0), settled, didSettle) ==
                          ErrorCode::Ok,
                  "P22-T5 CompleteFrameGpu out-of-order older succeeds");
            if (didSettle && settled.startFrameId == 1u) {
                window1Settled = true;
                window1SettledFrame = settled.settledAtFrameId;
            } else if (didSettle && settled.startFrameId == 61u) {
                window2Settled = true;
                window2SettledFrame = settled.settledAtFrameId;
                window2EarliestApply = settled.earliestApplyFrameId;
                window2Action = settled.action;
            }
        }
    }

    Check(window1Settled && window1SettledFrame == 63u, "P22-T5 Window 1 settles at frame 63");
    Check(window2Settled && window2SettledFrame == 123u && window2EarliestApply == 124u &&
                  window2Action == SwitchAction::RequestDowngrade,
          "P22-T5 Window 2 settles at frame 123 and requests downgrade earliest at frame 124");
    Check(ctrl.ActiveInFlightWindowCount() == 1u, "P22-T5 partial Window 3 (frames 121..123) active before commit");

    // Commit switch at frame 124 with old instances draining -> partial Window 3 discarded!
    Check(ctrl.ConfirmSwitchApplied(124u, UINT64_C(0x5555), true) == ErrorCode::Ok,
          "P22-T5 confirm switch applied at frame 124");
    Check(ctrl.ActiveInFlightWindowCount() == 0u,
          "P22-T5 partial window spanning old/new policy discarded on switch");

    // Next 60 frames (124..183) while oldInstancesDraining==true -> marked mixedLoad == true!
    for (uint64_t f = 124u; f <= 183u; ++f) {
        Check(ctrl.SubmitFrameCpu(1u, 1u, f, MetricValue::Available(4.0), settled, didSettle) == ErrorCode::Ok,
              "P22-T5 submit post-switch frame CPU");
        Check(ctrl.CompleteFrameGpu(1u, 1u, f, f, MetricValue::Available(4.0), settled, didSettle) == ErrorCode::Ok,
              "P22-T5 complete post-switch frame GPU");
    }
    Check(didSettle && settled.valid && settled.mixedLoad && settled.inCooldown &&
                  ctrl.MixedLoadWindowsEvaluated() == 1u,
          "P22-T5 draining-old-instances window tagged mixedLoad and excluded from clean fixed-tier evidence");

    // Missing GPU timing (mid-window frame 30 AND delayed last-frame 60) MUST invalidate window and hold tier (NEVER fill 0!).
    Check(ctrl.Configure(policy, QualityTier::High, 2u, 1u) == ErrorCode::Ok, "P22-T5 reconfigure gen 2");
    bool missingMidSettled = false;
    WindowEvaluationResult missingMidEval{};
    for (uint64_t f = 1u; f <= 60u; ++f) {
        Check(ctrl.SubmitFrameCpu(2u, 1u, f, MetricValue::Available(5.0), settled, didSettle) == ErrorCode::Ok,
              "P22-T5 submit CPU for missing-GPU test");
        if (didSettle) {
            missingMidSettled = true;
            missingMidEval = settled;
        }
        const MetricValue gpuVal = (f == 30u) ? MetricValue::Unavailable(UnavailableReason::UnsupportedBackend)
                                              : MetricValue::Available(15.0);
        const ErrorCode gpuEc = ctrl.CompleteFrameGpu(2u, 1u, f, f, gpuVal, settled, didSettle);
        if (f < 60u) {
            Check(gpuEc == ErrorCode::Ok, "P22-T5 complete GPU frames 1..59 with Unavailable on frame 30");
        }
        if (didSettle) {
            missingMidSettled = true;
            missingMidEval = settled;
        }
    }
    Check(missingMidSettled && !missingMidEval.valid &&
                  missingMidEval.invalidReason == WindowInvalidReason::GpuUnavailable &&
                  !missingMidEval.effectiveRatio.IsAvailable() && ctrl.HighStreak() == 0u &&
                  ctrl.CurrentTier() == QualityTier::High,
          "P22-T5 missing mid-window GPU timing invalidates whole window and holds tier (never fills 0)");

    // Delayed Unavailable on frame 60 (returned at frame 62) invalidates window cleanly at frame 62.
    for (uint64_t f = 61u; f <= 120u; ++f) {
        Check(ctrl.SubmitFrameCpu(2u, 1u, f, MetricValue::Available(5.0), settled, didSettle) == ErrorCode::Ok,
              "P22-T5 submit CPU for delayed missing-GPU test");
        if (f < 120u) {
            Check(ctrl.CompleteFrameGpu(2u, 1u, f, f, MetricValue::Available(15.0), settled, didSettle) ==
                          ErrorCode::Ok,
                  "P22-T5 complete GPU frames 61..119");
        }
    }
    Check(ctrl.CompleteFrameGpu(2u, 1u, 120u, 122u, MetricValue::Unavailable(UnavailableReason::GpuDisjoint), settled,
                                didSettle) == ErrorCode::Ok,
          "P22-T5 complete delayed Unavailable(GpuDisjoint) on frame 120 at frame 122");
    Check(didSettle && !settled.valid && settled.invalidReason == WindowInvalidReason::GpuDisjoint &&
                  settled.settledAtFrameId == 122u && !settled.effectiveRatio.IsAvailable(),
          "P22-T5 delayed GpuDisjoint invalidates window at readback frame 122 (never fills 0)");

    // Missing frame gap (frame 1..10, skip 11, submit 12) invalidates partial window (never pads across gap!).
    Check(ctrl.Configure(policy, QualityTier::High, 2u, 1u) == ErrorCode::Ok, "P22-T5 reconfigure for gap test");
    for (uint64_t f = 1u; f <= 10u; ++f) {
        Check(ctrl.SubmitFrameCpu(2u, 1u, f, MetricValue::Available(12.0), settled, didSettle) == ErrorCode::Ok,
              "P22-T5 submit pre-gap frames");
    }
    Check(ctrl.SubmitFrameCpu(2u, 1u, 12u, MetricValue::Available(12.0), settled, didSettle) == ErrorCode::Ok,
          "P22-T5 submit frame 12 after missing frame 11");
    Check(didSettle && !settled.valid && settled.invalidReason == WindowInvalidReason::MissingFrame,
          "P22-T5 missing frame invalidates partial window without padding across gap");

    // Async query timeout (maxAsyncWaitFrames = 4: frames 1..60 closed, frame 65 arrives before frame 60 GPU).
    Check(ctrl.Configure(policy, QualityTier::High, 2u, 1u) == ErrorCode::Ok, "P22-T5 reconfigure for timeout test");
    for (uint64_t f = 1u; f <= 60u; ++f) {
        Check(ctrl.SubmitFrameCpu(2u, 1u, f, MetricValue::Available(12.0), settled, didSettle) == ErrorCode::Ok,
              "P22-T5 submit CPU 1..60");
        if (f < 60u) {
            Check(ctrl.CompleteFrameGpu(2u, 1u, f, f, MetricValue::Available(12.0), settled, didSettle) ==
                          ErrorCode::Ok,
                  "P22-T5 complete GPU 1..59");
        }
    }
    Check(ctrl.SubmitFrameCpu(2u, 1u, 65u, MetricValue::Available(5.0), settled, didSettle) == ErrorCode::Ok,
          "P22-T5 submit frame 65 triggers timeout on window 1..60");
    Check(didSettle && !settled.valid && settled.invalidReason == WindowInvalidReason::AsyncQueryTimeout,
          "P22-T5 async wait expiry invalidates whole window as AsyncQueryTimeout");

    // Pause / focus lost & device generation swap reset partial windows and reject stale generations.
    ctrl.OnFocusLostOrPaused();
    Check(ctrl.ActiveInFlightWindowCount() == 0u && ctrl.HighStreak() == 0u && ctrl.LowStreak() == 0u,
          "P22-T5 OnFocusLostOrPaused resets partial windows and streaks");
    ctrl.OnDeviceGenerationChanged(3u);
    Check(ctrl.SubmitFrameCpu(2u, 1u, 70u, MetricValue::Available(5.0), settled, didSettle) == ErrorCode::StaleLease,
          "P22-T5 stale deviceGeneration CPU submission rejected with StaleLease");
    Check(ctrl.CompleteFrameGpu(2u, 1u, 70u, 70u, MetricValue::Available(5.0), settled, didSettle) ==
                  ErrorCode::StaleLease,
          "P22-T5 stale deviceGeneration GPU readback rejected with StaleLease");

    // Explicitly registered CPU-only timing policy operates on CPU P95 while reporting gpuP95Ms Unavailable.
    QualityPolicy cpuOnlyPolicy = MakeDefaultAutoPolicy();
    cpuOnlyPolicy.timingMode = TimingPolicyMode::CpuOnly;
    cpuOnlyPolicy.cpuTargetMs = 5.0;
    Check(ctrl.Configure(cpuOnlyPolicy, QualityTier::High, 1u, 1u) == ErrorCode::Ok,
          "P22-T5 configure explicit CpuOnly policy");
    for (uint64_t f = 1u; f <= 60u; ++f) {
        Check(ctrl.SubmitFrameCpu(1u, 1u, f, MetricValue::Available(6.0), settled, didSettle) == ErrorCode::Ok,
              "P22-T5 submit CpuOnly frame");
    }
    Check(didSettle && settled.valid && !settled.gpuP95Ms.IsAvailable() &&
                  ApproxEqual(settled.effectiveRatio.value, 1.2) && ctrl.HighStreak() == 1u,
          "P22-T5 explicit CpuOnly policy evaluates CPU ratio while keeping GPU metric Unavailable");
}

// -----------------------------------------------------------------------------
// 6. Overdraw Area Estimator & Exp C (quality.md §3.2, §4.1; VFX_ACCEPTANCE §4)
// -----------------------------------------------------------------------------
void TestOverdrawAreaEstimator() {
    OverdrawAreaEstimator est;
    Check(est.RegisterTarget(1u, 1024u, 1024u) == ErrorCode::Ok, "P22-T6 register 1024x1024 main target");
    Check(est.RegisterTarget(2u, 512u, 512u) == ErrorCode::Ok, "P22-T6 register 512x512 preview target");
    Check(est.RegisterTarget(3u, 0u, 512u) == ErrorCode::InvalidArgument, "P22-T6 zero target dimension rejected");

    // Exp C: 8192 quads of 8x8 inside 1024x1024 -> 0.5x; 16x16 -> 2.0x; 32x32 -> 8.0x.
    est.BeginFrame();
    for (uint32_t i = 0u; i < 8192u; ++i) {
        Check(est.AccumulateQuad(1u, Rect2(Vec2(10.0f, 10.0f), Vec2(8.0f, 8.0f))) == ErrorCode::Ok,
              "P22-T6 accumulate 8x8 quad");
    }
    const TargetOverdrawSummary* s8 = est.FindTarget(1u);
    Check(s8 != nullptr && s8->OverdrawRatio().IsAvailable() && ApproxEqual(s8->OverdrawRatio().value, 0.5),
          "P22-T6 8192 x 8x8 on 1024x1024 == 0.5x overdraw");

    est.BeginFrame();
    for (uint32_t i = 0u; i < 8192u; ++i) {
        (void)est.AccumulateQuad(1u, Rect2(Vec2(10.0f, 10.0f), Vec2(16.0f, 16.0f)));
    }
    const TargetOverdrawSummary* s16 = est.FindTarget(1u);
    Check(s16 != nullptr && ApproxEqual(s16->OverdrawRatio().value, 2.0),
          "P22-T6 8192 x 16x16 on 1024x1024 == 2.0x overdraw");

    est.BeginFrame();
    for (uint32_t i = 0u; i < 8192u; ++i) {
        (void)est.AccumulateQuad(1u, Rect2(Vec2(10.0f, 10.0f), Vec2(32.0f, 32.0f)));
    }
    const TargetOverdrawSummary* s32 = est.FindTarget(1u);
    Check(s32 != nullptr && ApproxEqual(s32->OverdrawRatio().value, 8.0),
          "P22-T6 8192 x 32x32 on 1024x1024 == 8.0x overdraw");

    // Clipping, culling, unestimable quads, and separate preview target accounting.
    est.BeginFrame();
    // Quad [-50, -50, 100x100] clipped to [0, 0, 50x50] -> area 2500 on 512x512 preview.
    Check(est.AccumulateQuad(2u, Rect2(Vec2(-50.0f, -50.0f), Vec2(100.0f, 100.0f))) == ErrorCode::Ok,
          "P22-T6 partially clipped quad succeeds");
    // Completely off-target quad -> culled (0 area).
    Check(est.AccumulateQuad(2u, Rect2(Vec2(600.0f, 600.0f), Vec2(50.0f, 50.0f))) == ErrorCode::Ok,
          "P22-T6 off-target quad culled");
    // Non-finite quad -> InvalidArgument + increments unestimableCount.
    Check(est.AccumulateQuad(2u, Rect2(Vec2(NAN, 0.0f), Vec2(10.0f, 10.0f))) == ErrorCode::InvalidArgument,
          "P22-T6 NaN quad rejected and counted as unestimable");
    est.RecordUnestimable(2u);

    const TargetOverdrawSummary* prev = est.FindTarget(2u);
    Check(prev != nullptr && ApproxEqual(prev->clippedAreaPx, 2500.0) && prev->quadCount == 1u &&
                  prev->culledQuadCount == 1u && prev->unestimableCount == 2u && est.TotalUnestimableCount() == 2u,
          "P22-T6 clipped area, culling, and unestimable count exact on separate preview target");

    TargetOverdrawSummary inactive{};
    Check(!inactive.OverdrawRatio().IsAvailable(), "P22-T6 inactive/missing target ratio is Unavailable not 0");
}

// -----------------------------------------------------------------------------
// 7. Batch-Break Histogram, First-Break Preservation & Stage Timings
// -----------------------------------------------------------------------------
void TestBatchBreakTracker() {
    PresentationBatchBreakTracker tracker;
    tracker.SetDrawCounts(5u, 4u);
    tracker.SetGeometryTotals(100u, 400u, 600u, 4800u, 4800u);

    tracker.RecordBatchBreak(0u, 0u, PresentationBreakReason::FirstBatch, 0u);
    tracker.RecordBatchBreak(1u, 20u, PresentationBreakReason::Texture,
                             PresentationBreakBit(PresentationBreakReason::Texture));
    tracker.RecordBatchBreak(2u, 45u, PresentationBreakReason::Mask,
                             PresentationBreakBit(PresentationBreakReason::Mask) |
                                     PresentationBreakBit(PresentationBreakReason::Clip));
    tracker.RecordBatchBreak(3u, 70u, PresentationBreakReason::Texture,
                             PresentationBreakBit(PresentationBreakReason::Texture));
    tracker.RecordBatchBreak(4u, 90u, PresentationBreakReason::IndexCapacity,
                             PresentationBreakBit(PresentationBreakReason::IndexCapacity));

    Check(tracker.PlannedDrawCalls() == 5u && tracker.RhiSubmittedDrawCalls() == 4u,
          "P22-T7 distinguishes planned draws vs RHI submitted draws");
    Check(tracker.FirstBatchCount() == 1u && tracker.TotalBreaksExcludingFirst() == 4u,
          "P22-T7 separates FirstBatch from actual batch breaks");
    Check(tracker.BreakCount(PresentationBreakReason::Texture) == 2u &&
                  tracker.BreakCount(PresentationBreakReason::Mask) == 1u &&
                  tracker.BreakCount(PresentationBreakReason::IndexCapacity) == 1u,
          "P22-T7 batch-break histogram counts exact");

    Check(tracker.FirstNonTrivialBreak().hasBreak &&
                  tracker.FirstNonTrivialBreak().primaryReason == PresentationBreakReason::Texture &&
                  tracker.FirstNonTrivialBreak().sortedItemIndex == 20u,
          "P22-T7 preserves first non-trivial break in draw order");
    Check(tracker.FirstBreakForReason(PresentationBreakReason::Mask).sortedItemIndex == 45u &&
                  tracker.FirstBreakForReason(PresentationBreakReason::Texture).sortedItemIndex == 20u,
          "P22-T7 preserves per-reason first occurrence in draw order");

    // Unsampled timings MUST remain Unavailable (never 0).
    Check(!tracker.Timings().extractMs.IsAvailable() && !tracker.Timings().gpuMs.IsAvailable() &&
                  !tracker.Timings().presentIntervalMs.IsAvailable(),
          "P22-T7 missing stage timers report Unavailable not 0");

    tracker.SetStageTiming(PresentationStageKind::Extract, MetricValue::Available(0.45));
    tracker.SetStageTiming(PresentationStageKind::Gpu, MetricValue::Available(-1.0)); // Invalid -> Unavailable!
    tracker.MarkStageUnavailable(PresentationStageKind::PresentInterval, UnavailableReason::UnsupportedBackend);
    Check(tracker.Timings().extractMs.IsAvailable() && ApproxEqual(tracker.Timings().extractMs.value, 0.45),
          "P22-T7 valid stage timing stored as Available");
    Check(!tracker.Timings().gpuMs.IsAvailable(), "P22-T7 negative GPU timing sanitized to Unavailable");
    Check(!tracker.Timings().presentIntervalMs.IsAvailable() &&
                  tracker.Timings().presentIntervalMs.reason == UnavailableReason::UnsupportedBackend,
          "P22-T7 missing present timestamp marked Unavailable(UnsupportedBackend)");
}

// -----------------------------------------------------------------------------
// 8. Requested vs Actual VFX Path & Rejection Counters
// -----------------------------------------------------------------------------
void TestVfxPathAndRejectionCounters() {
    VfxPathTracker vfx;

    // Group 10: Auto -> VertexAnalytic succeeded.
    VfxGroupDiagnostics g10{};
    g10.dependencyGroupId = 10u;
    g10.requestedMode = VfxExecRequestMode::Auto;
    g10.requestedPath = VfxExecPath::VertexAnalytic;
    g10.actualPath = VfxExecPath::VertexAnalytic;
    g10.birthUploadBytes = 64u;
    g10.paramUploadBytes = 128u;
    g10.visibleParticles = 16u;
    Check(vfx.RecordGroup(g10) == ErrorCode::Ok, "P22-T8 record group 10 VertexAnalytic");

    // Group 20+30: Auto requested ComputeDirect -> rejected MissingComputeSupport -> fell back to Cpu.
    VfxGroupDiagnostics g2030{};
    g2030.dependencyGroupId = 20u;
    g2030.requestedMode = VfxExecRequestMode::Auto;
    g2030.requestedPath = VfxExecPath::ComputeDirect;
    g2030.actualPath = VfxExecPath::Cpu;
    g2030.primaryRejectReason = VfxRejectReason::MissingComputeSupport;
    g2030.rejectReasonMask = VfxRejectBit(VfxRejectReason::MissingComputeSupport) |
                             VfxRejectBit(VfxRejectReason::MissingEventQueue);
    g2030.fallbackApplied = true;
    g2030.slotsScanned = 128u;
    g2030.spawnDropped = 1u;
    Check(vfx.RecordGroup(g2030) == ErrorCode::Ok, "P22-T8 record group 20+30 fallback to CPU");

    // Group 40: ForceGpu rejected completely (ForceGpuUnsatisfied).
    VfxGroupDiagnostics g40{};
    g40.dependencyGroupId = 40u;
    g40.requestedMode = VfxExecRequestMode::ForceGpu;
    g40.requestedPath = VfxExecPath::ComputeDirect;
    g40.actualPath = VfxExecPath::None;
    g40.primaryRejectReason = VfxRejectReason::ForceGpuUnsatisfied;
    g40.candidateRejected = true;
    Check(vfx.RecordGroup(g40) == ErrorCode::Ok, "P22-T8 record group 40 ForceGpu rejection");

    Check(vfx.RequestedGpuGroupCount() == 3u, "P22-T8 requested GPU group count == 3");
    Check(vfx.ActualGpuGroupCount() == 1u && vfx.ActualCpuGroupCount() == 1u && vfx.FallbackGroupCount() == 1u,
          "P22-T8 actual GPU=1, actual CPU=1, fallback=1");
    Check(!vfx.AreAllActiveGroupsOnGpu(),
          "P22-T8 analytic group 10 MUST NOT falsely mark whole effect as GPU when group 20+30 ran on CPU");
    Check(vfx.RejectionCount(VfxRejectReason::MissingComputeSupport) == 1u &&
                  vfx.RejectionCount(VfxRejectReason::MissingEventQueue) == 1u &&
                  vfx.RejectionCount(VfxRejectReason::ForceGpuUnsatisfied) == 1u &&
                  vfx.TotalRejectedCandidates() == 2u,
          "P22-T8 rejection histogram counts every reject reason accurately");

    // Compute direct draw empty-instance accounting.
    vfx.Reset();
    VfxGroupDiagnostics gCompute{};
    gCompute.dependencyGroupId = 100u;
    gCompute.requestedMode = VfxExecRequestMode::ForceGpu;
    gCompute.requestedPath = VfxExecPath::ComputeDirect;
    gCompute.actualPath = VfxExecPath::ComputeDirect;
    gCompute.residentStateBytes = 65536u;
    gCompute.visibleParticles = 256u;
    gCompute.directDrawCapacity = 1024u;
    Check(vfx.RecordGroup(gCompute) == ErrorCode::Ok, "P22-T8 record active ComputeDirect group");
    Check(vfx.AreAllActiveGroupsOnGpu() && vfx.TotalEmptyDrawInstances() == 768u &&
                  vfx.TotalResidentStateBytes() == 65536u,
          "P22-T8 computes emptyDrawInstances = 1024 - 256 = 768 and reports all-GPU truthfully");
}

// -----------------------------------------------------------------------------
// 9. Generation-Guarded GPU Timer, 64/64 Bounds, Missing Timing & Multi-Queue Non-Summation
// -----------------------------------------------------------------------------
void TestGenerationGuardedGpuTimer() {
    static GenerationGuardedGpuTimer timer;
    timer.Reset(1u);

    // 9a. Valid wrap-safe 32-bit readback, missing support, disjoint, deviceLost.
    Check(timer.SubmitQuery(GpuTimingSubmission{1u, 10u, 1u, 0u, "MainPass"}) == ErrorCode::Ok,
          "P22-T9 submit query 1");
    Check(timer.SubmitQuery(GpuTimingSubmission{1u, 11u, 2u, 0u, "NoSupportPass"}) == ErrorCode::Ok,
          "P22-T9 submit query 2");
    Check(timer.SubmitQuery(GpuTimingSubmission{1u, 12u, 3u, 0u, "DisjointPass"}) == ErrorCode::Ok,
          "P22-T9 submit query 3");
    Check(timer.SubmitQuery(GpuTimingSubmission{1u, 13u, 4u, 0u, "TimeoutPass"}) == ErrorCode::Ok,
          "P22-T9 submit query 4");

    PresentationGpuSample s{};
    // Wrap-safe: (0x100 - 0xFFFFFF00) & 0xFFFFFFFF = 512 ticks * 10000 ns = 5.12 ms.
    Check(timer.CompleteReadback(
                  GpuTimingReadback{1u, 1u, 12u, 0xFFFFFF00u, 0x00000100u, 10000.0, 0xFFFFFFFFu, true, false, false},
                  s) == ErrorCode::Ok,
          "P22-T9 wrap-safe readback completes");
    Check(s.durationMs.IsAvailable() && ApproxEqual(s.durationMs.value, 5.12, 1e-3) && s.readbackLatencyFrames == 2u,
          "P22-T9 wrap-safe GPU duration == 5.12ms");

    Check(timer.CompleteReadback(GpuTimingReadback{1u, 2u, 13u, 0u, 0u, 1000.0, UINT64_MAX, false, false, false}, s) ==
                  ErrorCode::Ok,
          "P22-T9 unsupported readback completes");
    Check(!s.durationMs.IsAvailable() && s.durationMs.reason == UnavailableReason::UnsupportedBackend &&
                  s.status == GpuSampleStatus::UnsupportedBackend,
          "P22-T9 missing GPU timestamp support marks Unavailable (NEVER 0)");

    Check(timer.CompleteReadback(GpuTimingReadback{1u, 3u, 14u, 100u, 500u, 1000.0, UINT64_MAX, true, true, false},
                                 s) == ErrorCode::Ok,
          "P22-T9 disjoint readback completes");
    Check(!s.durationMs.IsAvailable() && s.durationMs.reason == UnavailableReason::GpuDisjoint &&
                  s.status == GpuSampleStatus::GpuDisjoint,
          "P22-T9 disjoint GPU clock marks Unavailable (NEVER 0)");

    // Timeout expiry for query 4 (submitted frame 13, current frame 18, maxWait 4 -> expired!).
    Check(timer.ExpireTimedOut(18u, 4u) == 1u && timer.TimeoutCount() == 1u && timer.PendingCount() == 0u,
          "P22-T9 timed-out GPU query drained as Timeout/Unavailable");

    // 9b. Device generation change drains pending as DeviceLost & rejects stale readback into new gen.
    Check(timer.SubmitQuery(GpuTimingSubmission{1u, 20u, 10u, 0u, "OldGenPass"}) == ErrorCode::Ok,
          "P22-T9 submit gen-1 query before device lost");
    timer.OnDeviceGenerationChanged(2u, 21u);
    Check(timer.PendingCount() == 0u && timer.DeviceLostCount() == 1u && timer.CurrentDeviceGeneration() == 2u,
          "P22-T9 OnDeviceGenerationChanged drains old pending queries as DeviceLost");

    const size_t completedBeforeStale = timer.CompletedSamples().TotalPushed();
    Check(timer.CompleteReadback(GpuTimingReadback{1u, 10u, 22u, 0u, 5000u, 1000.0, UINT64_MAX, true, false, false},
                                 s) == ErrorCode::StaleLease,
          "P22-T9 stale deviceGeneration readback rejected with StaleLease");
    Check(timer.CompletedSamples().TotalPushed() == completedBeforeStale && timer.StaleGenerationCount() == 1u,
          "P22-T9 stale generation readback NEVER written into new generation samples");

    // 9c. Multi-queue overlapping intervals MUST NOT be summed as GPU frame time!
    Check(timer.SubmitQuery(GpuTimingSubmission{2u, 30u, 20u, 0u, "GfxQueue"}) == ErrorCode::Ok,
          "P22-T9 submit queue 0");
    Check(timer.SubmitQuery(GpuTimingSubmission{2u, 30u, 21u, 1u, "ComputeQueue"}) == ErrorCode::Ok,
          "P22-T9 submit queue 1");
    Check(timer.CompleteReadback(GpuTimingReadback{2u, 20u, 32u, 0u, 3000u, 1000.0, UINT64_MAX, true, false, false},
                                 s) == ErrorCode::Ok,
          "P22-T9 complete queue 0 (3ms)");
    Check(timer.CompleteReadback(GpuTimingReadback{2u, 21u, 32u, 0u, 4000u, 1000.0, UINT64_MAX, true, false, false},
                                 s) == ErrorCode::Ok,
          "P22-T9 complete queue 1 (4ms)");
    const FrameGpuSummary multiQ = timer.QueryFrameSummary(30u);
    Check(multiQ.activeQueueCount == 2u && multiQ.overlappingMultiQueue &&
                  multiQ.perQueueDurationMs[0].IsAvailable() && ApproxEqual(multiQ.perQueueDurationMs[0].value, 3.0) &&
                  multiQ.perQueueDurationMs[1].IsAvailable() && ApproxEqual(multiQ.perQueueDurationMs[1].value, 4.0) &&
                  !multiQ.aggregateDurationMs.IsAvailable(),
          "P22-T9 multi-queue overlapping intervals kept separate and NEVER summed into aggregate GPU frame time");

    // 9d. 64 pending query capacity & 64 completed sample ring overwrite accounting.
    timer.Reset(1u);
    for (uint32_t q = 1u; q <= GenerationGuardedGpuTimer::kMaxPendingQueries; ++q) {
        Check(timer.SubmitQuery(GpuTimingSubmission{1u, q, q, 0u, "CapPass"}) == ErrorCode::Ok,
              "P22-T9 accepts up to 64 pending queries");
    }
    Check(timer.SubmitQuery(GpuTimingSubmission{1u, 65u, 65u, 0u, "OverflowPass"}) == ErrorCode::OutOfCapacity &&
                  timer.DroppedQueueFullCount() == 1u,
          "P22-T9 rejects 65th pending query with OutOfCapacity and counts queue-full drop");
    for (uint32_t q = 1u; q <= GenerationGuardedGpuTimer::kMaxPendingQueries; ++q) {
        Check(timer.CompleteReadback(GpuTimingReadback{1u, q, q + 1u, 0u, 1000u, 1000.0, UINT64_MAX, true, false,
                                                       false},
                                     s) == ErrorCode::Ok,
              "P22-T9 drain pending query");
    }
    for (uint32_t q = 101u; q <= 103u; ++q) {
        Check(timer.SubmitQuery(GpuTimingSubmission{1u, q, q, 0u, "WrapPass"}) == ErrorCode::Ok,
              "P22-T9 submit post-drain query");
        Check(timer.CompleteReadback(GpuTimingReadback{1u, q, q + 1u, 0u, 1000u, 1000.0, UINT64_MAX, true, false,
                                                       false},
                                     s) == ErrorCode::Ok,
              "P22-T9 complete post-drain query");
    }
    Check(timer.CompletedSamples().Size() == GenerationGuardedGpuTimer::kMaxCompletedSamples &&
                  timer.CompletedOverwriteCount() == 3u,
          "P22-T9 64-item completed ring tracks exact overwrite count (3)");
}

// -----------------------------------------------------------------------------
// 10. Bounded Replay Telemetry (3 Modes), Replay Driver & Identical Headless Logic Fingerprint
// -----------------------------------------------------------------------------
uint64_t RunDeterministicGameplaySim(QualityTier presentationTier, TelemetryMode mode, bool observationEnabled,
                                     bool& outCriticalAlwaysVisible, uint64_t& outQuotaDigest) noexcept {
    // Authoritative headless gameplay logic: seeded PCG32 + 120 fixed steps (independent of presentation tier & telemetry).
    Pcg32 rng(UINT64_C(424242), UINT64_C(1));
    uint64_t logicHash = kFnvOffsetBasis64;
    int64_t playerHp = 1000;
    int64_t bossHp = 5000;

    QualityQuotaAllocator quotaAlloc;
    QualityPolicy policy = MakeDefaultAutoPolicy();
    policy.mode = QualityPolicyMode::LockedTier;
    policy.lockedTier = presentationTier;

    DependencyGroupSpec groups[2] = {
            MakeGroupSpec(9001u, 1u, true, 100u, 4096u, 2048u, 1024u, 512u),
            MakeGroupSpec(9002u, 2u, false, 10u, 4096u, 2048u, 1024u, 512u),
    };
    const QuotaAllocationResult allocRes = quotaAlloc.Allocate(policy, presentationTier, ResourceBudgetVector{},
                                                               Span<const DependencyGroupSpec>(groups, 2));
    outQuotaDigest = allocRes.combinedPlanDigest;
    const GroupAllocationOutcome* crit = allocRes.FindOutcomeByStableKey(9001u);
    outCriticalAlwaysVisible = (allocRes.status == ErrorCode::Ok && crit != nullptr && crit->visible);

    static PresentationTelemetryRecorder recorder;
    recorder.Reset();
    (void)recorder.SetMode(mode);
    recorder.SetObservationEnabled(observationEnabled);

    for (uint32_t step = 0u; step < 120u; ++step) {
        const uint32_t roll = rng.NextU32() % 100u;
        const int64_t dmg = static_cast<int64_t>(10u + (roll % 25u));
        bossHp -= dmg;
        if ((step % 10u) == 0u) {
            playerHp -= static_cast<int64_t>(roll % 7u);
        }
        logicHash ^= static_cast<uint64_t>(bossHp);
        logicHash *= kFnvPrime64;
        logicHash ^= static_cast<uint64_t>(playerHp);
        logicHash *= kFnvPrime64;

        PresentationFrameTelemetry frame{};
        frame.snapshotDigest = logicHash;
        frame.runId = 1u;
        frame.worldGeneration = 1u;
        frame.deviceGeneration = 1u;
        frame.submissionFrameId = step + 1u;
        frame.inputSeq = step + 1u;
        frame.simStepBegin = step;
        frame.simStepEnd = step + 1u;
        frame.policyVersion = 1u;
        frame.requestedTier = static_cast<uint8_t>(presentationTier);
        frame.actualTier = static_cast<uint8_t>(presentationTier);
        frame.simBackend = VfxExecPath::Cpu;
        frame.cpuPrepareMs = MetricValue::Available(1.5);
        frame.gpuExecuteMs = MetricValue::Unavailable(UnavailableReason::UnsupportedBackend);
        frame.readbackStallMs = MetricValue::Available(0.8);
        (void)recorder.RecordFrame(frame);
    }

    return logicHash;
}

void TestTelemetryModesReplayAndHeadlessFingerprint() {
    // 10a. Mode separation across DevelopmentCorrectness / DevelopmentCost / Shipping.
    static PresentationTelemetryRecorder rec(TelemetryMode::DevelopmentCorrectness, RingOverflowPolicy::DropNewest);

#if NOVA_DIAG_IS_SHIPPING
    Check(rec.Mode() == TelemetryMode::Shipping, "P22-T10 Shipping build forces TelemetryMode::Shipping");
    Check(!rec.CanInjectFaults() && !rec.CanCaptureTestReadback() && !rec.CanMaskCapabilities() &&
                  !rec.CanEmitHeavyTrace(),
          "P22-T10 Shipping build compiles out fault injection, test readback, masking, and heavy trace");
    Check(rec.SetMode(TelemetryMode::DevelopmentCorrectness) == ErrorCode::UnsupportedPlatform &&
                  rec.RejectedModeViolations() == 1u,
          "P22-T10 Shipping build rejects switching to DevelopmentCorrectness");
#else
    Check(rec.Mode() == TelemetryMode::DevelopmentCorrectness && rec.CanInjectFaults() &&
                  rec.CanCaptureTestReadback() && rec.CanMaskCapabilities() && rec.CanEmitHeavyTrace(),
          "P22-T10 DevelopmentCorrectness enables capture, test readback, fault injection, and masking");

    PresentationFrameTelemetry sample{};
    sample.submissionFrameId = 1u;
    sample.cpuPrepareMs = MetricValue::Available(2.0);
    sample.gpuExecuteMs = MetricValue::Unavailable(UnavailableReason::UnsupportedBackend);
    sample.readbackStallMs = MetricValue::Available(1.25);
    Check(rec.RecordFrame(sample) == ErrorCode::Ok, "P22-T10 record DevelopmentCorrectness frame");
    const PresentationFrameTelemetry* f0 = rec.PeekFrame(0u);
    Check(f0 != nullptr && f0->readbackStallMs.IsAvailable() && ApproxEqual(f0->readbackStallMs.value, 1.25) &&
                  !f0->gpuExecuteMs.IsAvailable(),
          "P22-T10 DevelopmentCorrectness retains readbackStallMs separately and keeps missing GPU Unavailable");

    Check(rec.SetMode(TelemetryMode::DevelopmentCost) == ErrorCode::Ok, "P22-T10 switch to DevelopmentCost");
    Check(!rec.CanInjectFaults() && !rec.CanCaptureTestReadback() && !rec.CanMaskCapabilities() &&
                  rec.Capabilities().allowBoundedCostSampling,
          "P22-T10 DevelopmentCost disables fault injection/readback/masking while keeping bounded sampling");
    sample.submissionFrameId = 2u;
    Check(rec.RecordFrame(sample) == ErrorCode::Ok, "P22-T10 record DevelopmentCost frame");
    const PresentationFrameTelemetry* f1 = rec.PeekFrame(1u);
    Check(f1 != nullptr && !f1->readbackStallMs.IsAvailable(),
          "P22-T10 DevelopmentCost strips test readbackStallMs to Unavailable");

    Check(rec.SetMode(TelemetryMode::Shipping) == ErrorCode::Ok, "P22-T10 switch to Shipping mode");
    Check(!rec.CanInjectFaults() && !rec.CanCaptureTestReadback() && !rec.CanEmitHeavyTrace() &&
                  rec.Capabilities().allowLowCostCounters,
          "P22-T10 Shipping mode strips heavy trace/readback/fault injection and keeps low-cost counters");
#endif

    // Bounded 128-frame ring overflow check.
    rec.Reset();
    rec.SetOverflowPolicy(RingOverflowPolicy::DropNewest);
    PresentationFrameTelemetry fill{};
    fill.cpuPrepareMs = MetricValue::Available(1.0);
    for (uint32_t i = 0u; i < PresentationTelemetryRecorder::kFrameRingCapacity + 5u; ++i) {
        fill.submissionFrameId = i + 1u;
        const ErrorCode ec = rec.RecordFrame(fill);
        if (i < PresentationTelemetryRecorder::kFrameRingCapacity) {
            Check(ec == ErrorCode::Ok, "P22-T10 bounded telemetry ring accepts within capacity");
        } else {
            Check(ec == ErrorCode::OutOfCapacity, "P22-T10 bounded telemetry ring drops newest past 128");
        }
    }
    Check(rec.RecordedCount() == PresentationTelemetryRecorder::kFrameRingCapacity && rec.DroppedCount() == 5u,
          "P22-T10 bounded telemetry ring reports exact drop count (5)");

    // 10b. Presentation Replay Driver: deterministic injection & Incomparable first-diff detection.
    static PresentationQualityReplayDriver replay;
    replay.Reset();
    QualitySwitchRecord sw1{};
    sw1.windowIndex = 2u;
    sw1.settledAtFrameId = 123u;
    sw1.effectiveFrameId = 124u;
    sw1.policyVersion = 1u;
    sw1.planDigest = UINT64_C(0xCAFE0001);
    sw1.fromTier = QualityTier::High;
    sw1.requestedTier = QualityTier::Medium;
    sw1.actualTier = QualityTier::Medium;
    sw1.simBackend = VfxExecPath::VertexAnalytic;
    sw1.reason = SwitchReason::OverBudgetDowngrade;
    sw1.accepted = true;
    sw1.status = ErrorCode::Ok;
    Check(replay.RecordSwitch(sw1) == ErrorCode::Ok, "P22-T10 record switch #1");

    QualitySwitchRecord sw2 = sw1;
    sw2.windowIndex = 9u;
    sw2.settledAtFrameId = 543u;
    sw2.effectiveFrameId = 544u;
    sw2.planDigest = UINT64_C(0xCAFE0002);
    sw2.fromTier = QualityTier::Medium;
    sw2.requestedTier = QualityTier::High;
    sw2.actualTier = QualityTier::High;
    sw2.reason = SwitchReason::UnderBudgetUpgrade;
    Check(replay.RecordSwitch(sw2) == ErrorCode::Ok, "P22-T10 record switch #2");

    const QualitySwitchRecord trace[2] = {sw1, sw2};
    Check(replay.BeginReplay(Span<const QualitySwitchRecord>(trace, 2), 99u) == ErrorCode::VersionMismatch,
          "P22-T10 replay rejects mismatched policyVersion");
    Check(replay.BeginReplay(Span<const QualitySwitchRecord>(trace, 2), 1u) == ErrorCode::Ok,
          "P22-T10 BeginReplay succeeds for matching policyVersion");
    Check(replay.IsReplaying() && !replay.IsLiveAdaptiveFeedbackEnabled(),
          "P22-T10 replay disables live adaptive feedback");

    const ReplayFrameDirective d124 = replay.QueryReplayDirectiveForFrame(124u);
    Check(d124.hasSwitchDirective && d124.injectedTier == QualityTier::Medium &&
                  d124.expectedPlanDigest == UINT64_C(0xCAFE0001),
          "P22-T10 replay injects recorded switch on exact frame 124");
    Check(replay.VerifyReplayFrameExecution(124u, true, QualityTier::Medium, VfxExecPath::VertexAnalytic,
                                            UINT64_C(0xCAFE0001)) == ErrorCode::Ok &&
                  replay.ComparisonStatus() == ReplayComparisonStatus::Comparable,
          "P22-T10 matching replay frame stays Comparable");

    // Device cannot execute recorded plan at frame 544 -> Incomparable + exact firstDifference!
    Check(replay.VerifyReplayFrameExecution(544u, false, QualityTier::Low, VfxExecPath::Cpu, UINT64_C(0xBEEF)) ==
                  ErrorCode::UnsupportedPlatform,
          "P22-T10 unsupported replay plan returns UnsupportedPlatform");
    Check(replay.ComparisonStatus() == ReplayComparisonStatus::Incomparable &&
                  replay.FirstDifference().hasDifference && replay.FirstDifference().frameId == 544u &&
                  replay.FirstDifference().expectedTier == QualityTier::High &&
                  replay.FirstDifference().actualTier == QualityTier::Low &&
                  replay.FirstDifference().expectedBackend == VfxExecPath::VertexAnalytic &&
                  replay.FirstDifference().actualBackend == VfxExecPath::Cpu,
          "P22-T10 replay marks Incomparable and latches exact firstDifference");

    // 10c. Identical headless logic fingerprint across High/Medium/Low/Minimal and across telemetry modes (on & off)!
    bool critVis[4]{};
    uint64_t quotaDigests[4]{};
    uint64_t fp[4]{};
    for (uint32_t t = 0u; t < 4u; ++t) {
        fp[t] = RunDeterministicGameplaySim(static_cast<QualityTier>(t), TelemetryMode::DevelopmentCost, true,
                                            critVis[t], quotaDigests[t]);
        Check(critVis[t], "P22-T10 critical visibility preserved across all 4 tiers");
    }
    Check(fp[0] == fp[1] && fp[1] == fp[2] && fp[2] == fp[3],
          "P22-T10 headless logic fingerprint IDENTICAL across High/Medium/Low/Minimal");

    bool critOff = false;
    uint64_t quotaDigestOff = 0u;
    const uint64_t fpOff =
            RunDeterministicGameplaySim(QualityTier::High, TelemetryMode::DevelopmentCost, false, critOff, quotaDigestOff);
    bool critShip = false;
    uint64_t quotaDigestShip = 0u;
    const uint64_t fpShip =
            RunDeterministicGameplaySim(QualityTier::High, TelemetryMode::Shipping, true, critShip, quotaDigestShip);
    Check(fpOff == fp[0] && fpShip == fp[0] && quotaDigestOff == quotaDigests[0] && quotaDigestShip == quotaDigests[0],
          "P22-T10 disabling observation or switching to Shipping does NOT alter gameplay fingerprint or fixed-tier plan");
}

// -----------------------------------------------------------------------------
// 11. Hardened Boundary, Negative, Overflow & Shipping-Purity Checks
// -----------------------------------------------------------------------------
void TestHardenedBoundaryNegativeAndShippingPurity() {
    const double kNaN = std::numeric_limits<double>::quiet_NaN();
    const double kInf = std::numeric_limits<double>::infinity();
    const float kFNaN = std::numeric_limits<float>::quiet_NaN();
    const float kFInf = std::numeric_limits<float>::infinity();

    // 11a. VFX tier scaling negative / NaN / Inf / zero-cap / out-of-range enum clamping.
    {
        const VfxTierScalingBase zeroBase{0u, -5.0f, 0u, true};
        const VfxScaledConfig zRes = EvaluateVfxTierScaling(zeroBase, QualityTier::Count);
        Check(zRes.maxParticles == 1u && ApproxEqual(zRes.spawnRatePerSec, 0.0) && zRes.burstCount == 0u &&
                  zRes.burstRemoved && !zRes.ribbonEnabled,
              "P22-T11 zero/negative base & out-of-range tier clamp safely to Minimal");

        VfxTierOverrideSpec badOv{};
        badOv.configured = true;
        badOv.hasRateScale = true;
        badOv.rateScale = kFNaN;
        badOv.hasBurstScale = true;
        badOv.burstScale = -2.0f;
        const VfxScaledConfig badOvRes = EvaluateVfxTierScaling(VfxTierScalingBase{64u, 20.0f, 8u, true},
                                                                QualityTier::High, badOv, 0u);
        Check(ApproxEqual(badOvRes.spawnRatePerSec, 0.0) && badOvRes.burstCount == 0u && badOvRes.burstRemoved,
              "P22-T11 NaN rateScale and negative burstScale sanitize to 0");

        VfxTierOverrideSpec hugeOv{};
        hugeOv.configured = true;
        hugeOv.hasRateScale = true;
        hugeOv.rateScale = std::numeric_limits<float>::max();
        const VfxScaledConfig hugeRes =
            EvaluateVfxTierScaling(VfxTierScalingBase{64u, std::numeric_limits<float>::max(), 4u, true},
                                   QualityTier::High, hugeOv, 0u);
        Check(isfinite(hugeRes.spawnRatePerSec) && hugeRes.spawnRatePerSec == std::numeric_limits<float>::max(),
              "P22-T11 overflow rate clamps to finite float max");
    }

    // 11b. Capacity estimator overflow & zero-viewport boundary checks.
    {
        Check(EstimateTierTransitionPeakBytes(UINT64_MAX, 1u).Code() == ErrorCode::SizeOverflow,
              "P22-T11 EstimateTierTransitionPeakBytes detects uint64 overflow");
        const Result<uint64_t> zeroVp = EstimateInstanceUploadBytes(1024u, 0u, false);
        Check(zeroVp.IsOk() && zeroVp.Value() == 0u, "P22-T11 zero viewport upload == 0");
        Check(EstimateInstanceUploadBytes(UINT32_MAX, UINT32_MAX, false, UINT32_MAX).Code() == ErrorCode::SizeOverflow,
              "P22-T11 EstimateInstanceUploadBytes multi-view overflow returns SizeOverflow");
        Check(EstimateRenderTargetBytes(UINT32_MAX, UINT32_MAX, 4u, 1u, 1u).Code() == ErrorCode::SizeOverflow,
              "P22-T11 EstimateRenderTargetBytes overflow returns SizeOverflow");
    }

    // 11c. QuantizeCoverageBucket NaN/Inf/out-of-range bounds.
    {
        Check(QuantizeCoverageBucket(kFNaN, true) == 16u, "P22-T11 NaN coverage conservatively maps to bucket 16");
        Check(QuantizeCoverageBucket(kFInf, true) == 16u, "P22-T11 +Inf coverage conservatively maps to bucket 16");
        Check(QuantizeCoverageBucket(-kFInf, true) == 16u, "P22-T11 -Inf coverage conservatively maps to bucket 16");
        Check(QuantizeCoverageBucket(-0.5f, true) == 0u, "P22-T11 negative coverage clamps to bucket 0");
        Check(QuantizeCoverageBucket(0.0f, true) == 0u, "P22-T11 zero coverage maps to bucket 0");
        Check(QuantizeCoverageBucket(2.5f, true) == 16u, "P22-T11 >1 coverage clamps to bucket 16");
    }

    // 11d. QuotaAllocator capacity/policy/in-flight negative bounds.
    {
        QualityQuotaAllocator allocator;
        QualityPolicy policy = MakeDefaultAutoPolicy();
        PolicyValidationError valErr{};

        QualityPolicy badVer = policy;
        badVer.policyVersion = 0u;
        Check(!ValidateQualityPolicy(badVer, Span<const DependencyGroupSpec>{}, valErr),
              "P22-T11 policyVersion==0 rejected");

        QualityPolicy badTierOrder = policy;
        badTierOrder.userMaxTier = QualityTier::Low;
        badTierOrder.userMinTier = QualityTier::High;
        Check(!ValidateQualityPolicy(badTierOrder, Span<const DependencyGroupSpec>{}, valErr),
              "P22-T11 inverted userMaxTier/userMinTier rejected");

        QualityPolicy badThresh = policy;
        badThresh.upgradeRatioThreshold = 1.0;
        badThresh.downgradeRatioThreshold = 1.0;
        Check(!ValidateQualityPolicy(badThresh, Span<const DependencyGroupSpec>{}, valErr),
              "P22-T11 upgradeRatioThreshold >= downgradeRatioThreshold rejected");

        QualityPolicy badWindow = policy;
        badWindow.windowFrameCount = QualityPolicy::kMaxWindowFrames + 1u;
        Check(!ValidateQualityPolicy(badWindow, Span<const DependencyGroupSpec>{}, valErr),
              "P22-T11 windowFrameCount > 60 rejected");

        DependencyGroupSpec selfParent[1] = {MakeGroupSpec(7001u, 10u, true, 100u, 1024u, 512u, 256u, 128u)};
        selfParent[0].parentGroupId = 10u;
        Check(!ValidateQualityPolicy(policy, Span<const DependencyGroupSpec>(selfParent, 1u), valErr),
              "P22-T11 self-parent dependency group rejected");

        static DependencyGroupSpec tooManyGroups[QualityQuotaAllocator::kMaxGroups + 1u]{};
        for (size_t i = 0u; i < QualityQuotaAllocator::kMaxGroups + 1u; ++i) {
            tooManyGroups[i] =
                MakeGroupSpec(8000u + static_cast<uint64_t>(i), static_cast<uint32_t>(i + 1u), false, 1u, 64u, 64u, 64u,
                              64u);
        }
        const QuotaAllocationResult capRes = allocator.Allocate(
            policy, QualityTier::High, ResourceBudgetVector{},
            Span<const DependencyGroupSpec>(tooManyGroups, QualityQuotaAllocator::kMaxGroups + 1u));
        Check(capRes.status == ErrorCode::OutOfCapacity, "P22-T11 65 groups exceeds kMaxGroups with OutOfCapacity");

        DependencyGroupSpec oneGroup[1] = {MakeGroupSpec(7002u, 1u, true, 100u, 512u, 512u, 512u, 512u)};
        policy.globalHardCap = ResourceBudgetVector::Make(2048u, 2048u, 2048u, 512u, 2048u, 2048u, 4u);
        const ResourceBudgetVector hugeInFlight = ResourceBudgetVector::Make(3000u, 0u, 0u, 0u, 0u, 0u, 0u);
        const QuotaAllocationResult inflightFail = allocator.Allocate(
            policy, QualityTier::High, hugeInFlight, Span<const DependencyGroupSpec>(oneGroup, 1u));
        Check(inflightFail.status == ErrorCode::QuotaExceeded &&
                  inflightFail.firstExceededDimension == BudgetDimension::CpuResidentBytes,
              "P22-T11 in-flight cost exceeding globalHardCap fails immediately with QuotaExceeded");
    }

    // 11e. QualityTierController unconfigured, non-finite ratio, policy-generation stale, and P95 null guards.
    {
        QualityTierController uncfg;
        WindowEvaluationResult dummy{};
        bool didSettle = false;
        Check(!uncfg.IsConfigured(), "P22-T11 default QualityTierController is unconfigured");
        Check(uncfg.SubmitFrameCpu(1u, 1u, 1u, MetricValue::Available(1.0), dummy, didSettle) != ErrorCode::Ok,
              "P22-T11 unconfigured SubmitFrameCpu fails closed");
        Check(uncfg.CompleteFrameGpu(1u, 1u, 1u, 1u, MetricValue::Available(1.0), dummy, didSettle) != ErrorCode::Ok,
              "P22-T11 unconfigured CompleteFrameGpu fails closed");
        Check(uncfg.ConfirmSwitchApplied(1u, 1u) != ErrorCode::Ok,
              "P22-T11 ConfirmSwitchApplied without pending switch fails closed");
        Check(ApproxEqual(QualityTierController::ComputeExactP95Ms(nullptr, 0u), 0.0),
              "P22-T11 ComputeExactP95Ms(nullptr, 0) safe without dereference");

        QualityPolicy policy = MakeDefaultAutoPolicy();
        Check(uncfg.Configure(policy, QualityTier::High, 1u, 1u) == ErrorCode::Ok, "P22-T11 configure controller");
        const WindowEvaluationResult nanEval = uncfg.EvaluateRatioWindow(kNaN, true, WindowInvalidReason::None, 60u);
        Check(!nanEval.valid && nanEval.invalidReason == WindowInvalidReason::NonFiniteRatio &&
                  nanEval.action == SwitchAction::InvalidReset,
              "P22-T11 NaN ratio treated as NonFiniteRatio InvalidReset");
        const WindowEvaluationResult infEval = uncfg.EvaluateRatioWindow(kInf, true, WindowInvalidReason::None, 120u);
        Check(!infEval.valid && infEval.invalidReason == WindowInvalidReason::NonFiniteRatio,
              "P22-T11 +Inf ratio treated as NonFiniteRatio");
        const WindowEvaluationResult negEval = uncfg.EvaluateRatioWindow(-0.5, true, WindowInvalidReason::None, 180u);
        Check(!negEval.valid && negEval.invalidReason == WindowInvalidReason::NonFiniteRatio,
              "P22-T11 negative ratio treated as invalid");

        uncfg.OnPolicyGenerationChanged(2u);
        Check(uncfg.SubmitFrameCpu(1u, 1u, 181u, MetricValue::Available(1.0), dummy, didSettle) ==
                  ErrorCode::StaleLease,
              "P22-T11 stale policyGeneration rejected with StaleLease");
    }

    // 11f. ReplayDriver capacity overflow (129th record) & out-of-bounds access.
    {
        static PresentationQualityReplayDriver drv;
        drv.Reset();
        QualitySwitchRecord rec{};
        rec.policyVersion = 1u;
        rec.accepted = true;
        rec.status = ErrorCode::Ok;
        for (size_t i = 0u; i < PresentationQualityReplayDriver::kMaxSwitchRecords; ++i) {
            rec.effectiveFrameId = static_cast<uint64_t>(i + 1u);
            Check(drv.RecordSwitch(rec) == ErrorCode::Ok, "P22-T11 ReplayDriver accepts within 128 capacity");
        }
        rec.effectiveFrameId = 999u;
        Check(drv.RecordSwitch(rec) == ErrorCode::OutOfCapacity && drv.DroppedRecordCount() == 1u &&
                  drv.RemainingRecordCapacity() == 0u && drv.RecordedAt(999u) == nullptr,
              "P22-T11 ReplayDriver rejects 129th record with OutOfCapacity and bounds-checks RecordedAt");
    }

    // 11g. OverdrawAreaEstimator, VfxPathTracker, GpuTimer & TelemetryRecorder boundary/negative checks.
    {
        OverdrawAreaEstimator est;
        for (uint32_t id = 1u; id <= static_cast<uint32_t>(OverdrawAreaEstimator::kMaxTrackedTargets); ++id) {
            Check(est.RegisterTarget(id, 64u, 64u) == ErrorCode::Ok, "P22-T11 register target within capacity 8");
        }
        Check(est.RegisterTarget(99u, 64u, 64u) == ErrorCode::OutOfCapacity,
              "P22-T11 9th overdraw target rejected with OutOfCapacity");
        Check(est.AccumulateQuad(99u, Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, 10.0f))) != ErrorCode::Ok,
              "P22-T11 unknown targetId AccumulateQuad rejected");
        Check(est.AccumulateQuad(1u, Rect2(Vec2(0.0f, 0.0f), Vec2(-4.0f, 10.0f))) == ErrorCode::InvalidArgument,
              "P22-T11 negative-width quad rejected");

        VfxPathTracker vfx;
        for (uint32_t g = 1u; g <= static_cast<uint32_t>(VfxPathTracker::kMaxGroups); ++g) {
            VfxGroupDiagnostics d{};
            d.dependencyGroupId = g;
            d.actualPath = VfxExecPath::Cpu;
            d.visibleParticles = 20u;
            d.directDrawCapacity = 10u; // smaller than visibleParticles -> must not underflow emptyDrawInstances
            Check(vfx.RecordGroup(d) == ErrorCode::Ok, "P22-T11 VfxPathTracker accepts within 64 capacity");
        }
        VfxGroupDiagnostics extra{};
        extra.dependencyGroupId = 999u;
        Check(vfx.RecordGroup(extra) == ErrorCode::OutOfCapacity && vfx.TotalEmptyDrawInstances() == 0u &&
                  vfx.GroupAt(999u) == nullptr && vfx.FindGroup(999u) == nullptr,
              "P22-T11 VfxPathTracker rejects 65th group and avoids emptyDrawInstances underflow");

        static GenerationGuardedGpuTimer timer;
        timer.Reset(1u);
        Check(timer.SubmitQuery(GpuTimingSubmission{1u, 1u, 1u, GenerationGuardedGpuTimer::kMaxQueues, "BadQ"}) ==
                  ErrorCode::InvalidArgument,
              "P22-T11 GPU timer rejects queueIndex >= kMaxQueues");
        Check(timer.SubmitQuery(GpuTimingSubmission{1u, 1u, 7u, 0u, "BadPeriod"}) == ErrorCode::Ok,
              "P22-T11 submit query for invalid period test");
        PresentationGpuSample badPeriodSample{};
        Check(timer.CompleteReadback(
                  GpuTimingReadback{1u, 7u, 2u, 10u, 20u, 0.0, UINT64_MAX, true, false, false}, badPeriodSample) ==
                  ErrorCode::Ok,
              "P22-T11 invalid period readback completes cleanly");
        Check(!badPeriodSample.durationMs.IsAvailable() && badPeriodSample.status == GpuSampleStatus::InvalidPeriod,
              "P22-T11 zero timestampPeriodNs marks Unavailable(InvalidPeriod) never 0");

        static PresentationTelemetryRecorder rec(TelemetryMode::Shipping, RingOverflowPolicy::OverwriteOldest);
        rec.Reset();
#if NOVA_DIAG_IS_SHIPPING
        Check(rec.SetMode(TelemetryMode::DevelopmentCost) == ErrorCode::UnsupportedPlatform &&
                  rec.RejectedModeViolations() == 1u,
              "P22-T11 Shipping build also rejects switching to DevelopmentCost");
#endif
        rec.SetObservationEnabled(false);
        PresentationFrameTelemetry sup{};
        sup.submissionFrameId = 1u;
        Check(rec.RecordFrame(sup) == ErrorCode::Ok && rec.RecordedCount() == 0u &&
                  rec.SuppressedByObservationOffCount() == 1u,
              "P22-T11 disabled observation suppresses frame recording cleanly");
        rec.SetObservationEnabled(true);
        for (uint32_t i = 0u; i < PresentationTelemetryRecorder::kFrameRingCapacity + 4u; ++i) {
            sup.submissionFrameId = i + 1u;
            Check(rec.RecordFrame(sup) == ErrorCode::Ok, "P22-T11 OverwriteOldest always returns Ok");
        }
        Check(rec.RecordedCount() == PresentationTelemetryRecorder::kFrameRingCapacity && rec.OverwrittenCount() == 4u,
              "P22-T11 OverwriteOldest tracks exact overwrite count (4)");
    }
}

} // namespace

int main() {
    printf("=== NovaEngine P22 Quality Tiers, Hysteresis & Telemetry Tests (profile=%s) ===\n",
           BuildProfileName(CurrentBuildProfile()));

    TestVfxTierScalingAndOverrides();
    TestCapacityCostEstimator();
    TestQuotaAllocatorAndSafetyFloors();
    TestV12NineWindowHysteresisAndEdges();
    TestSixtyFrameAsyncWindowingAndEdgeCases();
    TestOverdrawAreaEstimator();
    TestBatchBreakTracker();
    TestVfxPathAndRejectionCounters();
    TestGenerationGuardedGpuTimer();
    TestTelemetryModesReplayAndHeadlessFingerprint();
    TestHardenedBoundaryNegativeAndShippingPurity();

    printf("P22 Summary: %llu/%llu checks passed, %llu failures (profile=%s)\n",
           static_cast<unsigned long long>(g_checks - g_failures), static_cast<unsigned long long>(g_checks),
           static_cast<unsigned long long>(g_failures), BuildProfileName(CurrentBuildProfile()));
    return (g_failures == 0u) ? 0 : 1;
}
