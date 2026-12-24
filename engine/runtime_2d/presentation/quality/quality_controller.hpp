#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "presentation_telemetry.hpp"
#include "quality_types.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"

namespace nova::presentation::quality {

#if NOVA_DIAG_IS_SHIPPING
static_assert(nova::diag::EffectiveTelemetryMode(nova::diag::TelemetryMode::DevelopmentCorrectness) ==
                  nova::diag::TelemetryMode::Shipping,
              "Shipping builds must strip dev telemetry modes from quality_controller.hpp");
#endif

enum class WindowInvalidReason : uint8_t {
    None = 0,
    MissingFrame = 1,
    MissingCpuSample = 2,
    GpuUnavailable = 3,
    GpuDisjoint = 4,
    DeviceLost = 5,
    AsyncQueryTimeout = 6,
    FocusLostOrPaused = 7,
    DeviceGenerationChanged = 8,
    PolicyChanged = 9,
    NonFiniteRatio = 10,
};
static_assert(sizeof(WindowInvalidReason) == 1u &&
              std::is_same_v<std::underlying_type_t<WindowInvalidReason>, uint8_t>);

[[nodiscard]] constexpr bool IsValidWindowInvalidReason(WindowInvalidReason reason) noexcept {
    return static_cast<uint8_t>(reason) <= static_cast<uint8_t>(WindowInvalidReason::NonFiniteRatio);
}

[[nodiscard]] constexpr const char* WindowInvalidReasonName(WindowInvalidReason reason) noexcept {
    switch (reason) {
        case WindowInvalidReason::None:
            return "None";
        case WindowInvalidReason::MissingFrame:
            return "MissingFrame";
        case WindowInvalidReason::MissingCpuSample:
            return "MissingCpuSample";
        case WindowInvalidReason::GpuUnavailable:
            return "GpuUnavailable";
        case WindowInvalidReason::GpuDisjoint:
            return "GpuDisjoint";
        case WindowInvalidReason::DeviceLost:
            return "DeviceLost";
        case WindowInvalidReason::AsyncQueryTimeout:
            return "AsyncQueryTimeout";
        case WindowInvalidReason::FocusLostOrPaused:
            return "FocusLostOrPaused";
        case WindowInvalidReason::DeviceGenerationChanged:
            return "DeviceGenerationChanged";
        case WindowInvalidReason::PolicyChanged:
            return "PolicyChanged";
        case WindowInvalidReason::NonFiniteRatio:
            return "NonFiniteRatio";
    }
    return "Unknown";
}

enum class SwitchAction : uint8_t {
    Hold = 0,
    RequestDowngrade = 1,
    RequestUpgrade = 2,
    InvalidReset = 3,
};
static_assert(sizeof(SwitchAction) == 1u && std::is_same_v<std::underlying_type_t<SwitchAction>, uint8_t>);

[[nodiscard]] constexpr bool IsValidSwitchAction(SwitchAction action) noexcept {
    return static_cast<uint8_t>(action) <= static_cast<uint8_t>(SwitchAction::InvalidReset);
}

[[nodiscard]] constexpr const char* SwitchActionName(SwitchAction action) noexcept {
    switch (action) {
        case SwitchAction::Hold:
            return "Hold";
        case SwitchAction::RequestDowngrade:
            return "RequestDowngrade";
        case SwitchAction::RequestUpgrade:
            return "RequestUpgrade";
        case SwitchAction::InvalidReset:
            return "InvalidReset";
    }
    return "Unknown";
}

enum class SwitchReason : uint8_t {
    None = 0,
    OverBudgetDowngrade = 1,
    UnderBudgetUpgrade = 2,
    ManualLock = 3,
    SafetyFloorClamped = 4,
    ReplayInjected = 5,
};
static_assert(sizeof(SwitchReason) == 1u && std::is_same_v<std::underlying_type_t<SwitchReason>, uint8_t>);

[[nodiscard]] constexpr bool IsValidSwitchReason(SwitchReason reason) noexcept {
    return static_cast<uint8_t>(reason) <= static_cast<uint8_t>(SwitchReason::ReplayInjected);
}

[[nodiscard]] constexpr const char* SwitchReasonName(SwitchReason reason) noexcept {
    switch (reason) {
        case SwitchReason::None:
            return "None";
        case SwitchReason::OverBudgetDowngrade:
            return "OverBudgetDowngrade";
        case SwitchReason::UnderBudgetUpgrade:
            return "UnderBudgetUpgrade";
        case SwitchReason::ManualLock:
            return "ManualLock";
        case SwitchReason::SafetyFloorClamped:
            return "SafetyFloorClamped";
        case SwitchReason::ReplayInjected:
            return "ReplayInjected";
    }
    return "Unknown";
}

struct WindowEvaluationResult {
    uint64_t windowIndex = 0u;
    uint64_t startFrameId = 0u;
    uint64_t endFrameId = 0u;
    uint64_t settledAtFrameId = 0u;
    uint64_t earliestApplyFrameId = 0u;
    bool valid = false;
    bool mixedLoad = false;
    bool inCooldown = false;
    WindowInvalidReason invalidReason = WindowInvalidReason::None;
    nova::diag::MetricValue cpuP95Ms = nova::diag::MetricValue::Unavailable(nova::diag::UnavailableReason::NoSamples);
    nova::diag::MetricValue gpuP95Ms = nova::diag::MetricValue::Unavailable(nova::diag::UnavailableReason::NoSamples);
    nova::diag::MetricValue effectiveRatio =
            nova::diag::MetricValue::Unavailable(nova::diag::UnavailableReason::NoSamples);
    SwitchAction action = SwitchAction::Hold;
    QualityTier currentTier = QualityTier::High;
    QualityTier targetTier = QualityTier::High;
    uint32_t highStreak = 0u;
    uint32_t lowStreak = 0u;
    uint32_t cooldownRemaining = 0u;

    [[nodiscard]] constexpr bool RequestsTierChange() const noexcept {
        return action == SwitchAction::RequestDowngrade || action == SwitchAction::RequestUpgrade;
    }

    [[nodiscard]] constexpr bool HasConsistentState() const noexcept {
        if (!IsValidWindowInvalidReason(invalidReason) || !IsValidSwitchAction(action) ||
            !IsValidQualityTier(currentTier) || !IsValidQualityTier(targetTier)) {
            return false;
        }
        if (endFrameId < startFrameId) {
            return false;
        }
        if (earliestApplyFrameId != 0u && earliestApplyFrameId < settledAtFrameId) {
            return false;
        }
        if (valid) {
            return invalidReason == WindowInvalidReason::None && action != SwitchAction::InvalidReset;
        }
        return !RequestsTierChange();
    }
};
static_assert(std::is_trivially_copyable_v<WindowEvaluationResult> &&
              std::is_standard_layout_v<WindowEvaluationResult> &&
              std::is_trivially_destructible_v<WindowEvaluationResult>);

// Adaptive quality tier controller with exact 60-frame non-overlapping P95 windowing,
// async readback correlation, hysteresis, cooldown, and generation/pause isolation
// (docs/architecture/presentation/quality.md §3.1, PRESENTATION_ACCEPTANCE.md V12).
class QualityTierController {
public:
    static constexpr uint32_t kMaxWindowFrames = QualityPolicy::kMaxWindowFrames;
    static constexpr size_t kMaxInFlightWindows = 3u;

    QualityTierController() noexcept = default;
    QualityTierController(const QualityTierController&) = delete;
    QualityTierController& operator=(const QualityTierController&) = delete;
    QualityTierController(QualityTierController&&) = delete;
    QualityTierController& operator=(QualityTierController&&) = delete;

    [[nodiscard]] static constexpr bool IsValidSampleCount(uint32_t count) noexcept {
        return count > 0u && count <= kMaxWindowFrames;
    }

    [[nodiscard]] ErrorCode Configure(const QualityPolicy& policy, QualityTier initialTier,
                                      uint64_t deviceGeneration = 1u, uint64_t policyGeneration = 1u) noexcept;
    void ResetState(QualityTier tier, uint64_t deviceGeneration = 1u, uint64_t policyGeneration = 1u) noexcept;

    // Exact ascending P95 for N samples (for N=60, 1-based 57th item = sorted[56]).
    [[nodiscard]] static double ComputeExactP95Ms(const double* samples, uint32_t count) noexcept;

    // Frame-level submission & async GPU readback correlation API.
    // Both CPU and GPU samples must match the exact same contiguous 60-frame window.
    [[nodiscard]] ErrorCode SubmitFrameCpu(uint64_t deviceGeneration, uint64_t policyGeneration,
                                           uint64_t submissionFrameId, const nova::diag::MetricValue& cpuPrepareMs,
                                           WindowEvaluationResult& outSettled, bool& outDidSettle) noexcept;

    [[nodiscard]] ErrorCode CompleteFrameGpu(uint64_t deviceGeneration, uint64_t policyGeneration,
                                             uint64_t submissionFrameId, uint64_t readbackFrameId,
                                             const nova::diag::MetricValue& gpuExecuteMs,
                                             WindowEvaluationResult& outSettled, bool& outDidSettle) noexcept;

    // Checks pending windows against policy.maxAsyncWaitFrames; settles timed-out windows as invalid without padding.
    [[nodiscard]] bool CheckAsyncTimeout(uint64_t currentSubmissionFrameId,
                                         WindowEvaluationResult& outTimedOut) noexcept;

    // Direct settled-window evaluation (used internally and by V12 9-window sequence verification).
    [[nodiscard]] WindowEvaluationResult EvaluateRatioWindow(double ratio, bool valid,
                                                             WindowInvalidReason invalidReason,
                                                             uint64_t settledAtFrameId,
                                                             bool mixedLoad = false) noexcept;

    // Commit / failure feedback from runtime tier transition:
    // - ConfirmSwitchApplied starts cooldown (2 valid windows) and discards partial windows spanning old/new policy.
    // - ReportSwitchFailed clears streaks, retains old tier, and does NOT start cooldown.
    [[nodiscard]] ErrorCode ConfirmSwitchApplied(uint64_t effectiveFrameId, uint64_t newPlanDigest,
                                                 bool oldInstancesStillDraining = false) noexcept;
    void ReportSwitchFailed(uint64_t atFrameId, ErrorCode reason) noexcept;

    // External lifecycle events that reset partial windows and consecutive counters.
    void OnFocusLostOrPaused() noexcept;
    void OnDeviceGenerationChanged(uint64_t newDeviceGeneration) noexcept;
    void OnPolicyGenerationChanged(uint64_t newPolicyGeneration) noexcept;
    void SetOldInstancesDraining(bool draining) noexcept { m_oldInstancesDraining = draining; }

    [[nodiscard]] bool IsConfigured() const noexcept { return m_configured; }
    [[nodiscard]] bool MatchesGenerations(uint64_t deviceGeneration, uint64_t policyGeneration) const noexcept {
        return m_configured && deviceGeneration == m_deviceGeneration && policyGeneration == m_policyGeneration;
    }
    [[nodiscard]] const QualityPolicy& Policy() const noexcept { return m_policy; }
    [[nodiscard]] QualityTier CurrentTier() const noexcept { return m_currentTier; }
    [[nodiscard]] bool HasPendingSwitch() const noexcept { return m_hasPendingSwitch; }
    [[nodiscard]] QualityTier PendingTargetTier() const noexcept { return m_pendingTargetTier; }
    [[nodiscard]] uint32_t HighStreak() const noexcept { return m_highStreak; }
    [[nodiscard]] uint32_t LowStreak() const noexcept { return m_lowStreak; }
    [[nodiscard]] uint32_t CooldownRemaining() const noexcept { return m_cooldownRemaining; }
    [[nodiscard]] uint64_t DeviceGeneration() const noexcept { return m_deviceGeneration; }
    [[nodiscard]] uint64_t PolicyGeneration() const noexcept { return m_policyGeneration; }
    [[nodiscard]] bool IsOldInstancesDraining() const noexcept { return m_oldInstancesDraining; }
    [[nodiscard]] uint64_t CurrentPlanDigest() const noexcept { return m_currentPlanDigest; }
    [[nodiscard]] uint64_t TotalWindowsEvaluated() const noexcept { return m_totalWindowsEvaluated; }
    [[nodiscard]] uint64_t ValidWindowsEvaluated() const noexcept { return m_validWindowsEvaluated; }
    [[nodiscard]] uint64_t InvalidWindowsEvaluated() const noexcept { return m_invalidWindowsEvaluated; }
    [[nodiscard]] uint64_t MixedLoadWindowsEvaluated() const noexcept { return m_mixedLoadWindowsEvaluated; }
    [[nodiscard]] uint64_t SuccessfulSwitchCount() const noexcept { return m_successfulSwitchCount; }
    [[nodiscard]] uint64_t FailedSwitchCount() const noexcept { return m_failedSwitchCount; }
    [[nodiscard]] ErrorCode LastFailureCode() const noexcept { return m_lastFailureCode; }
    [[nodiscard]] uint32_t ActiveInFlightWindowCount() const noexcept;
    [[nodiscard]] bool HasInFlightWindowCapacity() const noexcept {
        return ActiveInFlightWindowCount() < static_cast<uint32_t>(kMaxInFlightWindows);
    }

private:
    struct FrameWindowSlot {
        bool active = false;
        bool closedForSubmission = false;
        bool invalid = false;
        bool mixedLoad = false;
        WindowInvalidReason invalidReason = WindowInvalidReason::None;
        uint64_t startFrameId = 0u;
        uint64_t endFrameId = 0u;
        uint64_t nextExpectedFrameId = 0u;
        uint64_t maxReadbackFrameId = 0u;
        uint32_t cpuReceivedCount = 0u;
        uint32_t gpuReceivedCount = 0u;
        FixedArray<bool, kMaxWindowFrames> hasCpu{};
        FixedArray<double, kMaxWindowFrames> cpuMs{};
        FixedArray<bool, kMaxWindowFrames> hasGpu{};
        FixedArray<double, kMaxWindowFrames> gpuMs{};
    };

    void ClearAllWindows() noexcept;
    FrameWindowSlot* FindOpenSubmissionWindow() noexcept;
    FrameWindowSlot* AllocateWindowSlot(uint64_t startFrameId) noexcept;
    [[nodiscard]] WindowEvaluationResult SettleWindowSlot(FrameWindowSlot& slot, uint64_t settledAtFrameId) noexcept;
    [[nodiscard]] WindowEvaluationResult ApplyHysteresisDecision(WindowEvaluationResult eval) noexcept;

    bool m_configured = false;
    QualityPolicy m_policy{};
    QualityTier m_currentTier = QualityTier::High;
    uint64_t m_deviceGeneration = 1u;
    uint64_t m_policyGeneration = 1u;
    uint64_t m_currentPlanDigest = 0u;

    uint32_t m_highStreak = 0u;
    uint32_t m_lowStreak = 0u;
    uint32_t m_cooldownRemaining = 0u;
    bool m_hasPendingSwitch = false;
    QualityTier m_pendingTargetTier = QualityTier::High;
    bool m_oldInstancesDraining = false;

    uint64_t m_totalWindowsEvaluated = 0u;
    uint64_t m_validWindowsEvaluated = 0u;
    uint64_t m_invalidWindowsEvaluated = 0u;
    uint64_t m_mixedLoadWindowsEvaluated = 0u;
    uint64_t m_successfulSwitchCount = 0u;
    uint64_t m_failedSwitchCount = 0u;
    ErrorCode m_lastFailureCode = ErrorCode::Ok;

    FixedArray<FrameWindowSlot, kMaxInFlightWindows> m_windows{};
};

// Bounded presentation tier-switch replay recorder & deterministic injector
// (docs/architecture/presentation/quality.md §3.2).
// - Recording mode logs every switch acceptance/rejection, reason, effective frame, and plan digest.
// - Replay mode disables live adaptive feedback, injects recorded decisions at exact frames,
//   and reports Incomparable + exact firstDifference when the replay device cannot execute the recorded plan.
struct QualitySwitchRecord {
    uint64_t windowIndex = 0u;
    uint64_t settledAtFrameId = 0u;
    uint64_t effectiveFrameId = 0u;
    uint32_t policyVersion = 1u;
    uint64_t planDigest = 0u;
    QualityTier fromTier = QualityTier::High;
    QualityTier requestedTier = QualityTier::High;
    QualityTier actualTier = QualityTier::High;
    nova::diag::VfxExecPath simBackend = nova::diag::VfxExecPath::Cpu;
    SwitchReason reason = SwitchReason::None;
    bool accepted = false;
    ErrorCode status = ErrorCode::Ok;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return policyVersion != 0u && IsValidQualityTier(fromTier) && IsValidQualityTier(requestedTier) &&
               IsValidQualityTier(actualTier) && IsValidSwitchReason(reason) &&
               static_cast<uint8_t>(simBackend) <= static_cast<uint8_t>(nova::diag::VfxExecPath::ComputeIndirect) &&
               (!accepted || status == ErrorCode::Ok);
    }
};
static_assert(std::is_trivially_copyable_v<QualitySwitchRecord> &&
              std::is_standard_layout_v<QualitySwitchRecord> &&
              std::is_trivially_destructible_v<QualitySwitchRecord>);

enum class ReplayComparisonStatus : uint8_t {
    Idle = 0,
    Comparable = 1,
    Incomparable = 2,
};
static_assert(sizeof(ReplayComparisonStatus) == 1u &&
              std::is_same_v<std::underlying_type_t<ReplayComparisonStatus>, uint8_t>);

[[nodiscard]] constexpr bool IsValidReplayComparisonStatus(ReplayComparisonStatus status) noexcept {
    return static_cast<uint8_t>(status) <= static_cast<uint8_t>(ReplayComparisonStatus::Incomparable);
}

[[nodiscard]] constexpr const char* ReplayComparisonStatusName(ReplayComparisonStatus status) noexcept {
    switch (status) {
        case ReplayComparisonStatus::Idle:
            return "Idle";
        case ReplayComparisonStatus::Comparable:
            return "Comparable";
        case ReplayComparisonStatus::Incomparable:
            return "Incomparable";
    }
    return "Unknown";
}

struct FirstReplayDifference {
    bool hasDifference = false;
    uint64_t frameId = 0u;
    uint32_t recordIndex = 0u;
    QualityTier expectedTier = QualityTier::High;
    QualityTier actualTier = QualityTier::High;
    nova::diag::VfxExecPath expectedBackend = nova::diag::VfxExecPath::Cpu;
    nova::diag::VfxExecPath actualBackend = nova::diag::VfxExecPath::Cpu;
    uint64_t expectedPlanDigest = 0u;
    uint64_t actualPlanDigest = 0u;
    ErrorCode reason = ErrorCode::Ok;

    [[nodiscard]] constexpr bool IsConsistent() const noexcept {
        if (!hasDifference) {
            return reason == ErrorCode::Ok;
        }
        return IsValidQualityTier(expectedTier) && IsValidQualityTier(actualTier) && reason != ErrorCode::Ok;
    }
};
static_assert(std::is_trivially_copyable_v<FirstReplayDifference> &&
              std::is_standard_layout_v<FirstReplayDifference> &&
              std::is_trivially_destructible_v<FirstReplayDifference>);

struct ReplayFrameDirective {
    bool hasSwitchDirective = false;
    QualityTier injectedTier = QualityTier::High;
    nova::diag::VfxExecPath expectedBackend = nova::diag::VfxExecPath::Cpu;
    uint64_t expectedPlanDigest = 0u;
    uint32_t recordIndex = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return !hasSwitchDirective || IsValidQualityTier(injectedTier);
    }
};
static_assert(std::is_trivially_copyable_v<ReplayFrameDirective> &&
              std::is_standard_layout_v<ReplayFrameDirective> &&
              std::is_trivially_destructible_v<ReplayFrameDirective>);

class PresentationQualityReplayDriver {
public:
    static constexpr size_t kMaxSwitchRecords = 128u;

    PresentationQualityReplayDriver() noexcept = default;
    PresentationQualityReplayDriver(const PresentationQualityReplayDriver&) = delete;
    PresentationQualityReplayDriver& operator=(const PresentationQualityReplayDriver&) = delete;
    PresentationQualityReplayDriver(PresentationQualityReplayDriver&&) = delete;
    PresentationQualityReplayDriver& operator=(PresentationQualityReplayDriver&&) = delete;

    void Reset() noexcept;
    [[nodiscard]] ErrorCode RecordSwitch(const QualitySwitchRecord& record) noexcept;
    [[nodiscard]] ErrorCode BeginReplay(Span<const QualitySwitchRecord> recordedTrace,
                                        uint32_t expectedPolicyVersion) noexcept;

    [[nodiscard]] bool IsReplaying() const noexcept { return m_replaying; }
    [[nodiscard]] bool IsLiveAdaptiveFeedbackEnabled() const noexcept { return !m_replaying; }
    [[nodiscard]] uint32_t ExpectedPolicyVersion() const noexcept { return m_expectedPolicyVersion; }

    // Queries whether the recorded trace has an accepted switch taking effect on frameId.
    [[nodiscard]] ReplayFrameDirective QueryReplayDirectiveForFrame(uint64_t frameId) const noexcept;

    // Verifies the device's actual execution against the injected directive.
    // If the device cannot run the recorded plan, marks Incomparable and latches firstDifference.
    [[nodiscard]] ErrorCode VerifyReplayFrameExecution(uint64_t frameId, bool deviceSupportsRecordedPlan,
                                                       QualityTier actualTier,
                                                       nova::diag::VfxExecPath actualBackend,
                                                       uint64_t actualPlanDigest) noexcept;

    [[nodiscard]] size_t RecordedCount() const noexcept { return m_recordedCount; }
    [[nodiscard]] size_t RemainingRecordCapacity() const noexcept {
        return m_recordedCount <= kMaxSwitchRecords ? (kMaxSwitchRecords - m_recordedCount) : 0u;
    }
    [[nodiscard]] Span<const QualitySwitchRecord> RecordedSpan() const noexcept {
        const size_t n = m_recordedCount <= kMaxSwitchRecords ? m_recordedCount : kMaxSwitchRecords;
        return Span<const QualitySwitchRecord>(m_recorded.Data(), n);
    }
    [[nodiscard]] size_t ReplayTraceCount() const noexcept {
        return m_replayTraceCount <= kMaxSwitchRecords ? m_replayTraceCount : kMaxSwitchRecords;
    }
    [[nodiscard]] uint64_t DroppedRecordCount() const noexcept { return m_droppedRecords; }
    [[nodiscard]] const QualitySwitchRecord* RecordedAt(size_t index) const noexcept {
        const size_t safeCount = m_recordedCount <= kMaxSwitchRecords ? m_recordedCount : kMaxSwitchRecords;
        return index < safeCount ? &m_recorded[index] : nullptr;
    }
    [[nodiscard]] ReplayComparisonStatus ComparisonStatus() const noexcept { return m_comparisonStatus; }
    [[nodiscard]] bool HasReplayDifference() const noexcept { return m_firstDiff.hasDifference; }
    [[nodiscard]] const FirstReplayDifference& FirstDifference() const noexcept { return m_firstDiff; }
    [[nodiscard]] uint32_t ReplayMatchedCount() const noexcept { return m_replayMatchedCount; }

private:
    FixedArray<QualitySwitchRecord, kMaxSwitchRecords> m_recorded{};
    size_t m_recordedCount = 0u;
    uint64_t m_droppedRecords = 0u;

    bool m_replaying = false;
    uint32_t m_expectedPolicyVersion = 0u;
    FixedArray<QualitySwitchRecord, kMaxSwitchRecords> m_replayTrace{};
    size_t m_replayTraceCount = 0u;
    ReplayComparisonStatus m_comparisonStatus = ReplayComparisonStatus::Idle;
    FirstReplayDifference m_firstDiff{};
    uint32_t m_replayMatchedCount = 0u;
};

static_assert(QualityTierController::kMaxWindowFrames == 60u &&
              QualityTierController::kMaxWindowFrames == QualityPolicy::kMaxWindowFrames);
static_assert(QualityTierController::kMaxInFlightWindows == 3u);
static_assert(PresentationQualityReplayDriver::kMaxSwitchRecords == 128u);
static_assert(std::is_default_constructible_v<QualityTierController> &&
              std::is_trivially_destructible_v<QualityTierController> &&
              !std::is_copy_constructible_v<QualityTierController> &&
              !std::is_copy_assignable_v<QualityTierController> &&
              !std::is_move_constructible_v<QualityTierController> &&
              !std::is_move_assignable_v<QualityTierController>);
static_assert(std::is_default_constructible_v<PresentationQualityReplayDriver> &&
              std::is_trivially_destructible_v<PresentationQualityReplayDriver> &&
              !std::is_copy_constructible_v<PresentationQualityReplayDriver> &&
              !std::is_copy_assignable_v<PresentationQualityReplayDriver> &&
              !std::is_move_constructible_v<PresentationQualityReplayDriver> &&
              !std::is_move_assignable_v<PresentationQualityReplayDriver>);

namespace quality_controller_invariants {

[[nodiscard]] constexpr bool VerifyQualityControllerInvariants() noexcept {
    if (!IsValidWindowInvalidReason(WindowInvalidReason::None) ||
        !IsValidWindowInvalidReason(WindowInvalidReason::NonFiniteRatio) ||
        IsValidWindowInvalidReason(static_cast<WindowInvalidReason>(11u))) {
        return false;
    }
    if (!IsValidSwitchAction(SwitchAction::Hold) || !IsValidSwitchAction(SwitchAction::InvalidReset) ||
        IsValidSwitchAction(static_cast<SwitchAction>(4u))) {
        return false;
    }
    if (!IsValidSwitchReason(SwitchReason::None) || !IsValidSwitchReason(SwitchReason::ReplayInjected) ||
        IsValidSwitchReason(static_cast<SwitchReason>(6u))) {
        return false;
    }
    if (!IsValidReplayComparisonStatus(ReplayComparisonStatus::Idle) ||
        !IsValidReplayComparisonStatus(ReplayComparisonStatus::Incomparable) ||
        IsValidReplayComparisonStatus(static_cast<ReplayComparisonStatus>(3u))) {
        return false;
    }
    if (QualityTierController::IsValidSampleCount(0u) ||
        !QualityTierController::IsValidSampleCount(QualityTierController::kMaxWindowFrames) ||
        QualityTierController::IsValidSampleCount(QualityTierController::kMaxWindowFrames + 1u)) {
        return false;
    }
    WindowEvaluationResult eval{};
    if (!eval.HasConsistentState() || eval.RequestsTierChange()) {
        return false;
    }
    eval.valid = false;
    eval.action = SwitchAction::RequestDowngrade;
    if (eval.HasConsistentState()) {
        return false;
    }
    QualitySwitchRecord rec{};
    if (!rec.IsValid()) {
        return false;
    }
    rec.accepted = true;
    rec.status = ErrorCode::QuotaExceeded;
    if (rec.IsValid()) {
        return false;
    }
    FirstReplayDifference diff{};
    if (!diff.IsConsistent()) {
        return false;
    }
    diff.hasDifference = true;
    diff.reason = ErrorCode::Ok;
    if (diff.IsConsistent()) {
        return false;
    }
    ReplayFrameDirective dir{};
    if (!dir.IsValid()) {
        return false;
    }
    dir.hasSwitchDirective = true;
    dir.injectedTier = QualityTier::Count;
    if (dir.IsValid()) {
        return false;
    }
    return true;
}

static_assert(VerifyQualityControllerInvariants());

} // namespace quality_controller_invariants

} // namespace nova::presentation::quality
