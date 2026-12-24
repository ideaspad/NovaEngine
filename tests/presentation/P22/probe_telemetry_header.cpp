#include "presentation_telemetry.hpp"

#include <type_traits>

namespace {

using namespace nova::diag;

static_assert(sizeof(TelemetryMode) == 1u);
static_assert(sizeof(PresentationBreakReason) == 1u);
static_assert(sizeof(PresentationStageKind) == 1u);
static_assert(sizeof(VfxExecRequestMode) == 1u && sizeof(VfxExecPath) == 1u && sizeof(VfxRejectReason) == 1u);
static_assert(sizeof(GpuSampleStatus) == 1u);

static_assert(IsValidTelemetryMode(TelemetryMode::DevelopmentCorrectness));
static_assert(IsValidTelemetryMode(TelemetryMode::DevelopmentCost));
static_assert(IsValidTelemetryMode(TelemetryMode::Shipping));
static_assert(!IsValidTelemetryMode(static_cast<TelemetryMode>(3u)));
static_assert(TelemetryModeName(TelemetryMode::Shipping)[0] == 'S');
static_assert(PresentationBreakReasonName(PresentationBreakReason::Material)[0] == 'M');
static_assert(VfxExecPathName(VfxExecPath::ComputeIndirect)[0] == 'C');

static_assert(!IsGpuVfxExecPath(VfxExecPath::None) && !IsGpuVfxExecPath(VfxExecPath::Cpu));
static_assert(IsGpuVfxExecPath(VfxExecPath::VertexAnalytic) && IsGpuVfxExecPath(VfxExecPath::ComputeDirect) &&
              IsGpuVfxExecPath(VfxExecPath::ComputeIndirect));
static_assert(PresentationBreakBit(PresentationBreakReason::Material) ==
              (1u << static_cast<uint32_t>(PresentationBreakReason::Material)));
static_assert(PresentationBreakBit(static_cast<PresentationBreakReason>(32u)) == 0u);
static_assert(VfxRejectBit(VfxRejectReason::DeviceLost) == (1u << static_cast<uint32_t>(VfxRejectReason::DeviceLost)));
static_assert(VfxRejectBit(static_cast<VfxRejectReason>(32u)) == 0u);

static_assert(OverdrawAreaEstimator::kMaxTrackedTargets == 8u);
static_assert(PresentationBatchBreakTracker::kReasonCount == static_cast<size_t>(PresentationBreakReason::Count));
static_assert(VfxPathTracker::kMaxGroups == 64u);
static_assert(FrameGpuSummary::kMaxQueues == 4u);
static_assert(GenerationGuardedGpuTimer::kMaxPendingQueries == 64u &&
              GenerationGuardedGpuTimer::kMaxCompletedSamples == 64u &&
              GenerationGuardedGpuTimer::kMaxQueues == 4u);
static_assert(PresentationTelemetryRecorder::kFrameRingCapacity == 128u);

static_assert(std::is_trivially_copyable_v<TelemetryModeCapabilities> &&
              std::is_standard_layout_v<TelemetryModeCapabilities>);
static_assert(std::is_trivially_copyable_v<TargetOverdrawSummary> &&
              std::is_standard_layout_v<TargetOverdrawSummary>);
static_assert(std::is_trivially_copyable_v<PresentationObservationCounters> &&
              std::is_standard_layout_v<PresentationObservationCounters>);
static_assert(std::is_trivially_copyable_v<FirstBreakRecord> && std::is_standard_layout_v<FirstBreakRecord>);
static_assert(std::is_trivially_copyable_v<PresentationStageTimings> &&
              std::is_standard_layout_v<PresentationStageTimings>);
static_assert(std::is_trivially_copyable_v<VfxGroupDiagnostics> && std::is_standard_layout_v<VfxGroupDiagnostics>);
static_assert(std::is_trivially_copyable_v<GpuTimingSubmission> && std::is_standard_layout_v<GpuTimingSubmission>);
static_assert(std::is_trivially_copyable_v<GpuTimingReadback> && std::is_standard_layout_v<GpuTimingReadback>);
static_assert(std::is_trivially_copyable_v<PresentationGpuSample> &&
              std::is_standard_layout_v<PresentationGpuSample>);
static_assert(std::is_trivially_copyable_v<FrameGpuSummary> && std::is_standard_layout_v<FrameGpuSummary>);
static_assert(std::is_trivially_copyable_v<PresentationFrameTelemetry> &&
              std::is_standard_layout_v<PresentationFrameTelemetry>);
static_assert(std::is_trivially_destructible_v<OverdrawAreaEstimator> &&
              std::is_trivially_destructible_v<PresentationBatchBreakTracker> &&
              std::is_trivially_destructible_v<VfxPathTracker> &&
              std::is_trivially_destructible_v<GenerationGuardedGpuTimer> &&
              std::is_trivially_destructible_v<PresentationTelemetryRecorder>);

// Profile-specific Shipping purity compile-time checks (verified in both DEVELOPMENT and SHIPPING builds).
#if NOVA_DIAG_IS_SHIPPING
static_assert(IsTelemetryModeAllowedInCurrentBuild(TelemetryMode::Shipping));
static_assert(!IsTelemetryModeAllowedInCurrentBuild(TelemetryMode::DevelopmentCost));
static_assert(!IsTelemetryModeAllowedInCurrentBuild(TelemetryMode::DevelopmentCorrectness));
static_assert(EffectiveTelemetryMode(TelemetryMode::DevelopmentCorrectness) == TelemetryMode::Shipping);
static_assert(EffectiveTelemetryMode(TelemetryMode::DevelopmentCost) == TelemetryMode::Shipping);
static_assert(EffectiveTelemetryMode(TelemetryMode::Shipping) == TelemetryMode::Shipping);
static_assert(!CapabilitiesForTelemetryMode(TelemetryMode::DevelopmentCorrectness).allowCommandCapture);
static_assert(!CapabilitiesForTelemetryMode(TelemetryMode::DevelopmentCorrectness).allowTestReadback);
static_assert(!CapabilitiesForTelemetryMode(TelemetryMode::DevelopmentCorrectness).allowFaultInjection);
static_assert(!CapabilitiesForTelemetryMode(TelemetryMode::DevelopmentCorrectness).allowCapabilityMasking);
static_assert(!CapabilitiesForTelemetryMode(TelemetryMode::DevelopmentCorrectness).allowPerParticleTrace);
static_assert(!CapabilitiesForTelemetryMode(TelemetryMode::DevelopmentCorrectness).allowBoundedCostSampling);
static_assert(!CapabilitiesForTelemetryMode(TelemetryMode::DevelopmentCorrectness).allowHeavyTrace);
static_assert(CapabilitiesForTelemetryMode(TelemetryMode::DevelopmentCorrectness).allowLowCostCounters);
#else
static_assert(IsTelemetryModeAllowedInCurrentBuild(TelemetryMode::DevelopmentCorrectness));
static_assert(IsTelemetryModeAllowedInCurrentBuild(TelemetryMode::DevelopmentCost));
static_assert(IsTelemetryModeAllowedInCurrentBuild(TelemetryMode::Shipping));
static_assert(!IsTelemetryModeAllowedInCurrentBuild(static_cast<TelemetryMode>(99u)));
static_assert(EffectiveTelemetryMode(TelemetryMode::DevelopmentCorrectness) == TelemetryMode::DevelopmentCorrectness);
static_assert(EffectiveTelemetryMode(static_cast<TelemetryMode>(99u)) == TelemetryMode::DevelopmentCost);
static_assert(CapabilitiesForTelemetryMode(TelemetryMode::DevelopmentCorrectness).allowFaultInjection);
static_assert(CapabilitiesForTelemetryMode(TelemetryMode::DevelopmentCorrectness).allowTestReadback);
static_assert(!CapabilitiesForTelemetryMode(TelemetryMode::DevelopmentCost).allowFaultInjection);
static_assert(!CapabilitiesForTelemetryMode(TelemetryMode::DevelopmentCost).allowTestReadback);
static_assert(CapabilitiesForTelemetryMode(TelemetryMode::DevelopmentCost).allowBoundedCostSampling);
static_assert(!CapabilitiesForTelemetryMode(TelemetryMode::Shipping).allowBoundedCostSampling);
static_assert(CapabilitiesForTelemetryMode(TelemetryMode::Shipping).allowLowCostCounters);
#endif

} // namespace

int NovaP22ProbeTelemetryHeader() noexcept {
    return static_cast<int>(nova::diag::TelemetryMode::Shipping);
}
