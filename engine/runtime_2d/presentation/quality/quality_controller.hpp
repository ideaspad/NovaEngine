#pragma once

#include <stddef.h>
#include <stdint.h>

#include "presentation_telemetry.hpp"
#include "quality_types.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"

namespace nova::presentation::quality {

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

enum class SwitchAction : uint8_t {
    Hold = 0,
    RequestDowngrade = 1,
    RequestUpgrade = 2,
    InvalidReset = 3,
};

enum class SwitchReason : uint8_t {
    None = 0,
    OverBudgetDowngrade = 1,
    UnderBudgetUpgrade = 2,
    ManualLock = 3,
    SafetyFloorClamped = 4,
    ReplayInjected = 5,
};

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
};

// Adaptive quality tier controller with exact 60-frame non-overlapping P95 windowing,
// async readback correlation, hysteresis, cooldown, and generation/pause isolation
// (docs/architecture/presentation/quality.md §3.1, PRESENTATION_ACCEPTANCE.md V12).
class QualityTierController {
public:
    static constexpr uint32_t kMaxWindowFrames = QualityPolicy::kMaxWindowFrames;
    static constexpr size_t kMaxInFlightWindows = 3u;

    QualityTierController() noexcept = default;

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
};

enum class ReplayComparisonStatus : uint8_t {
    Idle = 0,
    Comparable = 1,
    Incomparable = 2,
};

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
};

struct ReplayFrameDirective {
    bool hasSwitchDirective = false;
    QualityTier injectedTier = QualityTier::High;
    nova::diag::VfxExecPath expectedBackend = nova::diag::VfxExecPath::Cpu;
    uint64_t expectedPlanDigest = 0u;
    uint32_t recordIndex = 0u;
};

class PresentationQualityReplayDriver {
public:
    static constexpr size_t kMaxSwitchRecords = 128u;

    PresentationQualityReplayDriver() noexcept = default;

    void Reset() noexcept;
    [[nodiscard]] ErrorCode RecordSwitch(const QualitySwitchRecord& record) noexcept;
    [[nodiscard]] ErrorCode BeginReplay(Span<const QualitySwitchRecord> recordedTrace,
                                        uint32_t expectedPolicyVersion) noexcept;

    [[nodiscard]] bool IsReplaying() const noexcept { return m_replaying; }
    [[nodiscard]] bool IsLiveAdaptiveFeedbackEnabled() const noexcept { return !m_replaying; }

    // Queries whether the recorded trace has an accepted switch taking effect on frameId.
    [[nodiscard]] ReplayFrameDirective QueryReplayDirectiveForFrame(uint64_t frameId) const noexcept;

    // Verifies the device's actual execution against the injected directive.
    // If the device cannot run the recorded plan, marks Incomparable and latches firstDifference.
    [[nodiscard]] ErrorCode VerifyReplayFrameExecution(uint64_t frameId, bool deviceSupportsRecordedPlan,
                                                       QualityTier actualTier,
                                                       nova::diag::VfxExecPath actualBackend,
                                                       uint64_t actualPlanDigest) noexcept;

    [[nodiscard]] size_t RecordedCount() const noexcept { return m_recordedCount; }
    [[nodiscard]] uint64_t DroppedRecordCount() const noexcept { return m_droppedRecords; }
    [[nodiscard]] const QualitySwitchRecord* RecordedAt(size_t index) const noexcept {
        return index < m_recordedCount ? &m_recorded[index] : nullptr;
    }
    [[nodiscard]] ReplayComparisonStatus ComparisonStatus() const noexcept { return m_comparisonStatus; }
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

} // namespace nova::presentation::quality
