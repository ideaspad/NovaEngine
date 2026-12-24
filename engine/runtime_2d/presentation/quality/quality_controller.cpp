#include "quality_controller.hpp"

#include <limits>
#include <math.h>

namespace nova::presentation::quality {
namespace {

[[nodiscard]] WindowInvalidReason UnavailableReasonToWindowInvalid(nova::diag::UnavailableReason reason) noexcept {
    switch (reason) {
        case nova::diag::UnavailableReason::GpuDisjoint:
            return WindowInvalidReason::GpuDisjoint;
        case nova::diag::UnavailableReason::DeviceLost:
            return WindowInvalidReason::DeviceLost;
        case nova::diag::UnavailableReason::Dropped:
            return WindowInvalidReason::AsyncQueryTimeout;
        case nova::diag::UnavailableReason::None:
        case nova::diag::UnavailableReason::MissingMetric:
        case nova::diag::UnavailableReason::UnsupportedBackend:
        case nova::diag::UnavailableReason::NoSamples:
            return WindowInvalidReason::GpuUnavailable;
    }
    return WindowInvalidReason::GpuUnavailable;
}

} // namespace

// -----------------------------------------------------------------------------
// QualityTierController
// -----------------------------------------------------------------------------

ErrorCode QualityTierController::Configure(const QualityPolicy& policy, QualityTier initialTier,
                                           uint64_t deviceGeneration, uint64_t policyGeneration) noexcept {
    PolicyValidationError valErr{};
    if (!ValidateQualityPolicy(policy, Span<const DependencyGroupSpec>(), valErr)) {
        return valErr.code;
    }
    if (!IsValidQualityTier(initialTier)) {
        return ErrorCode::InvalidArgument;
    }

    m_policy = policy;
    m_configured = true;

    QualityTier effectiveInitial = initialTier;
    if (policy.mode == QualityPolicyMode::LockedTier) {
        effectiveInitial = policy.lockedTier;
    } else {
        if (IsHigherQuality(effectiveInitial, policy.userMaxTier)) {
            effectiveInitial = policy.userMaxTier;
        }
        if (IsHigherQuality(policy.userMinTier, effectiveInitial)) {
            effectiveInitial = policy.userMinTier;
        }
    }

    ResetState(effectiveInitial, deviceGeneration, policyGeneration);
    return ErrorCode::Ok;
}

void QualityTierController::ResetState(QualityTier tier, uint64_t deviceGeneration,
                                       uint64_t policyGeneration) noexcept {
    QualityTier effectiveTier = IsValidQualityTier(tier) ? tier : QualityTier::High;
    if (m_configured) {
        if (m_policy.mode == QualityPolicyMode::LockedTier) {
            effectiveTier = m_policy.lockedTier;
        } else {
            if (IsHigherQuality(effectiveTier, m_policy.userMaxTier)) {
                effectiveTier = m_policy.userMaxTier;
            }
            if (IsHigherQuality(m_policy.userMinTier, effectiveTier)) {
                effectiveTier = m_policy.userMinTier;
            }
        }
    }
    m_currentTier = effectiveTier;
    m_deviceGeneration = (deviceGeneration == 0u) ? 1u : deviceGeneration;
    m_policyGeneration = (policyGeneration == 0u) ? 1u : policyGeneration;
    m_currentPlanDigest = 0u;
    m_highStreak = 0u;
    m_lowStreak = 0u;
    m_cooldownRemaining = 0u;
    m_hasPendingSwitch = false;
    m_pendingTargetTier = m_currentTier;
    m_oldInstancesDraining = false;
    m_totalWindowsEvaluated = 0u;
    m_validWindowsEvaluated = 0u;
    m_invalidWindowsEvaluated = 0u;
    m_mixedLoadWindowsEvaluated = 0u;
    m_successfulSwitchCount = 0u;
    m_failedSwitchCount = 0u;
    m_lastFailureCode = ErrorCode::Ok;
    ClearAllWindows();
}

void QualityTierController::ClearAllWindows() noexcept {
    for (size_t i = 0u; i < kMaxInFlightWindows; ++i) {
        m_windows[i] = FrameWindowSlot{};
    }
}

uint32_t QualityTierController::ActiveInFlightWindowCount() const noexcept {
    uint32_t count = 0u;
    for (size_t i = 0u; i < kMaxInFlightWindows; ++i) {
        if (m_windows[i].active) {
            ++count;
        }
    }
    return count;
}

double QualityTierController::ComputeExactP95Ms(const double* samples, uint32_t count) noexcept {
    if (samples == nullptr || count == 0u || count > kMaxWindowFrames) {
        return 0.0;
    }
    double sorted[kMaxWindowFrames]{};
    for (uint32_t i = 0u; i < count; ++i) {
        if (!isfinite(samples[i]) || samples[i] < 0.0) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        sorted[i] = samples[i];
    }
    // Insertion sort ascending (zero STL, deterministic).
    for (uint32_t i = 1u; i < count; ++i) {
        const double key = sorted[i];
        uint32_t j = i;
        while (j > 0u && sorted[j - 1u] > key) {
            sorted[j] = sorted[j - 1u];
            --j;
        }
        sorted[j] = key;
    }
    // For N=60, ceil(0.95 * 60) = 57 -> 1-based 57th item = sorted[56] (quality.md §3.1).
    const double rankFloat = ceil(0.95 * static_cast<double>(count));
    uint32_t idx = (rankFloat >= 1.0) ? static_cast<uint32_t>(rankFloat) - 1u : 0u;
    if (idx >= count) {
        idx = count - 1u;
    }
    return (sorted[idx] == 0.0) ? 0.0 : sorted[idx];
}

QualityTierController::FrameWindowSlot* QualityTierController::FindOpenSubmissionWindow() noexcept {
    for (size_t i = 0u; i < kMaxInFlightWindows; ++i) {
        if (m_windows[i].active && !m_windows[i].closedForSubmission) {
            return &m_windows[i];
        }
    }
    return nullptr;
}

QualityTierController::FrameWindowSlot* QualityTierController::AllocateWindowSlot(uint64_t startFrameId) noexcept {
    if (m_policy.windowFrameCount == 0u ||
        startFrameId > UINT64_MAX - static_cast<uint64_t>(m_policy.windowFrameCount)) {
        return nullptr;
    }
    for (size_t i = 0u; i < kMaxInFlightWindows; ++i) {
        if (!m_windows[i].active) {
            FrameWindowSlot& slot = m_windows[i];
            slot = FrameWindowSlot{};
            slot.active = true;
            slot.startFrameId = startFrameId;
            slot.endFrameId = startFrameId + static_cast<uint64_t>(m_policy.windowFrameCount) - 1u;
            slot.nextExpectedFrameId = startFrameId;
            slot.maxReadbackFrameId = startFrameId;
            return &slot;
        }
    }
    return nullptr;
}

WindowEvaluationResult QualityTierController::ApplyHysteresisDecision(WindowEvaluationResult eval) noexcept {
    ++m_totalWindowsEvaluated;
    eval.windowIndex = m_totalWindowsEvaluated;
    eval.currentTier = m_currentTier;
    eval.targetTier = m_currentTier;

    if (eval.mixedLoad) {
        ++m_mixedLoadWindowsEvaluated;
    }

    // When a cost target is active, a valid window must carry a finite non-negative effective ratio.
    if (eval.valid && m_policy.hasCostTarget &&
        (!eval.effectiveRatio.IsAvailable() || !isfinite(eval.effectiveRatio.value) ||
         eval.effectiveRatio.value < 0.0)) {
        eval.valid = false;
        eval.effectiveRatio = nova::diag::MetricValue::Unavailable(nova::diag::UnavailableReason::MissingMetric, 0u);
        if (eval.invalidReason == WindowInvalidReason::None) {
            eval.invalidReason = WindowInvalidReason::NonFiniteRatio;
        }
    }

    if (eval.valid) {
        ++m_validWindowsEvaluated;
    } else {
        ++m_invalidWindowsEvaluated;
    }

    // Record-only mode or missing cost target: record only, never trigger adaptive switch.
    if (!m_policy.hasCostTarget || m_policy.mode == QualityPolicyMode::RecordOnly) {
        eval.action = eval.valid ? SwitchAction::Hold : SwitchAction::InvalidReset;
        eval.highStreak = m_highStreak;
        eval.lowStreak = m_lowStreak;
        eval.cooldownRemaining = m_cooldownRemaining;
        return eval;
    }

    // Locked tier or pending uncommitted switch: do not accumulate streaks or request new switches.
    if (m_policy.mode == QualityPolicyMode::LockedTier || m_hasPendingSwitch) {
        eval.action = eval.valid ? SwitchAction::Hold : SwitchAction::InvalidReset;
        eval.highStreak = m_highStreak;
        eval.lowStreak = m_lowStreak;
        eval.cooldownRemaining = m_cooldownRemaining;
        return eval;
    }

    // Invalid window resets consecutive streaks and does NOT consume cooldown (quality.md §3.1).
    if (!eval.valid || !eval.effectiveRatio.IsAvailable() || !isfinite(eval.effectiveRatio.value) ||
        eval.effectiveRatio.value < 0.0) {
        m_highStreak = 0u;
        m_lowStreak = 0u;
        eval.valid = false;
        if (eval.invalidReason == WindowInvalidReason::None) {
            eval.invalidReason = WindowInvalidReason::NonFiniteRatio;
        }
        eval.action = SwitchAction::InvalidReset;
        eval.highStreak = 0u;
        eval.lowStreak = 0u;
        eval.cooldownRemaining = m_cooldownRemaining;
        return eval;
    }

    // Cooldown consumes ONLY complete valid windows.
    if (m_cooldownRemaining > 0u) {
        --m_cooldownRemaining;
        m_highStreak = 0u;
        m_lowStreak = 0u;
        eval.inCooldown = true;
        eval.action = SwitchAction::Hold;
        eval.highStreak = 0u;
        eval.lowStreak = 0u;
        eval.cooldownRemaining = m_cooldownRemaining;
        return eval;
    }

    const double ratio = eval.effectiveRatio.value;
    // Strict inequalities: exact 1.0 and exact 0.8 BOTH hold and clear streaks!
    if (ratio > m_policy.downgradeRatioThreshold) {
        if (m_highStreak < UINT32_MAX) {
            ++m_highStreak;
        }
        m_lowStreak = 0u;
        if (m_highStreak >= m_policy.downgradeConsecutiveWindows) {
            if (!IsValidQualityTier(m_currentTier) || !IsHigherQuality(m_currentTier, m_policy.userMinTier)) {
                // Already at or below lower bound: prevent downgrade.
                eval.action = SwitchAction::Hold;
                eval.targetTier = m_currentTier;
            } else {
                const QualityTier nextTier = StepTierDown(m_currentTier);
                m_hasPendingSwitch = true;
                m_pendingTargetTier = nextTier;
                eval.action = SwitchAction::RequestDowngrade;
                eval.targetTier = nextTier;
            }
        } else {
            eval.action = SwitchAction::Hold;
        }
    } else if (ratio < m_policy.upgradeRatioThreshold) {
        if (m_lowStreak < UINT32_MAX) {
            ++m_lowStreak;
        }
        m_highStreak = 0u;
        if (m_lowStreak >= m_policy.upgradeConsecutiveWindows) {
            if (!IsValidQualityTier(m_currentTier) || !IsHigherQuality(m_policy.userMaxTier, m_currentTier)) {
                // Already at or above upper bound: prevent upgrade.
                eval.action = SwitchAction::Hold;
                eval.targetTier = m_currentTier;
            } else {
                const QualityTier nextTier = StepTierUp(m_currentTier);
                m_hasPendingSwitch = true;
                m_pendingTargetTier = nextTier;
                eval.action = SwitchAction::RequestUpgrade;
                eval.targetTier = nextTier;
            }
        } else {
            eval.action = SwitchAction::Hold;
        }
    } else {
        // Middle value [upgradeThreshold, downgradeThreshold] clears both consecutive counters.
        m_highStreak = 0u;
        m_lowStreak = 0u;
        eval.action = SwitchAction::Hold;
    }

    eval.highStreak = m_highStreak;
    eval.lowStreak = m_lowStreak;
    eval.cooldownRemaining = m_cooldownRemaining;
    return eval;
}

WindowEvaluationResult QualityTierController::SettleWindowSlot(FrameWindowSlot& slot,
                                                               uint64_t settledAtFrameId) noexcept {
    WindowEvaluationResult eval{};
    eval.startFrameId = slot.startFrameId;
    eval.endFrameId = slot.endFrameId;
    eval.settledAtFrameId = settledAtFrameId;
    eval.earliestApplyFrameId = (settledAtFrameId < UINT64_MAX) ? (settledAtFrameId + 1u) : UINT64_MAX;
    eval.mixedLoad = slot.mixedLoad;

    const uint32_t expected = m_policy.windowFrameCount;
    if (slot.invalid) {
        eval.valid = false;
        eval.invalidReason = slot.invalidReason;
    } else if (slot.cpuReceivedCount < expected) {
        eval.valid = false;
        eval.invalidReason = WindowInvalidReason::MissingCpuSample;
    } else if (m_policy.timingMode == TimingPolicyMode::CpuAndGpu && slot.gpuReceivedCount < expected) {
        eval.valid = false;
        eval.invalidReason = WindowInvalidReason::GpuUnavailable;
    } else {
        const double cpuP95 = ComputeExactP95Ms(slot.cpuMs.Data(), expected);
        if (!isfinite(cpuP95) || cpuP95 < 0.0) {
            eval.valid = false;
            eval.invalidReason = WindowInvalidReason::NonFiniteRatio;
        } else {
            eval.cpuP95Ms = nova::diag::MetricValue::Available(cpuP95, expected);

            if (m_policy.timingMode == TimingPolicyMode::CpuOnly) {
                eval.gpuP95Ms =
                        nova::diag::MetricValue::Unavailable(nova::diag::UnavailableReason::UnsupportedBackend, 0u);
                if (m_policy.hasCostTarget && m_policy.cpuTargetMs > 0.0) {
                    const double ratio = cpuP95 / m_policy.cpuTargetMs;
                    if (isfinite(ratio) && ratio >= 0.0) {
                        eval.effectiveRatio = nova::diag::MetricValue::Available(ratio, expected);
                        eval.valid = true;
                    } else {
                        eval.effectiveRatio =
                                nova::diag::MetricValue::Unavailable(nova::diag::UnavailableReason::MissingMetric, 0u);
                        eval.valid = false;
                        eval.invalidReason = WindowInvalidReason::NonFiniteRatio;
                    }
                } else {
                    eval.valid = true;
                }
            } else {
                const double gpuP95 = ComputeExactP95Ms(slot.gpuMs.Data(), expected);
                if (!isfinite(gpuP95) || gpuP95 < 0.0) {
                    eval.valid = false;
                    eval.invalidReason = WindowInvalidReason::NonFiniteRatio;
                } else {
                    eval.gpuP95Ms = nova::diag::MetricValue::Available(gpuP95, expected);
                    if (m_policy.hasCostTarget && m_policy.cpuTargetMs > 0.0 && m_policy.gpuTargetMs > 0.0) {
                        const double cpuRatio = cpuP95 / m_policy.cpuTargetMs;
                        const double gpuRatio = gpuP95 / m_policy.gpuTargetMs;
                        if (isfinite(cpuRatio) && isfinite(gpuRatio) && cpuRatio >= 0.0 && gpuRatio >= 0.0) {
                            const double maxRatio = (cpuRatio > gpuRatio) ? cpuRatio : gpuRatio;
                            eval.effectiveRatio = nova::diag::MetricValue::Available(maxRatio, expected);
                            eval.valid = true;
                        } else {
                            eval.effectiveRatio = nova::diag::MetricValue::Unavailable(
                                    nova::diag::UnavailableReason::MissingMetric, 0u);
                            eval.valid = false;
                            eval.invalidReason = WindowInvalidReason::NonFiniteRatio;
                        }
                    } else {
                        eval.valid = true;
                    }
                }
            }
        }
    }

    slot = FrameWindowSlot{};
    return ApplyHysteresisDecision(eval);
}

ErrorCode QualityTierController::SubmitFrameCpu(uint64_t deviceGeneration, uint64_t policyGeneration,
                                                uint64_t submissionFrameId,
                                                const nova::diag::MetricValue& cpuPrepareMs,
                                                WindowEvaluationResult& outSettled, bool& outDidSettle) noexcept {
    outSettled = WindowEvaluationResult{};
    outDidSettle = false;
    if (!m_configured) {
        return ErrorCode::InvalidState;
    }
    if (deviceGeneration != m_deviceGeneration || policyGeneration != m_policyGeneration) {
        return ErrorCode::StaleLease;
    }

    // Expire any older closed windows waiting on async GPU readbacks past maxAsyncWaitFrames.
    WindowEvaluationResult timedOut{};
    while (CheckAsyncTimeout(submissionFrameId, timedOut)) {
        if (!outDidSettle) {
            outSettled = timedOut;
            outDidSettle = true;
        }
    }

    FrameWindowSlot* open = FindOpenSubmissionWindow();
    if (open != nullptr && submissionFrameId != open->nextExpectedFrameId) {
        // Non-contiguous frame submission (missing/skipped frame): invalidate partial window, NEVER pad across gap.
        if (!open->invalid) {
            open->invalid = true;
            open->invalidReason = WindowInvalidReason::MissingFrame;
        }
        const WindowEvaluationResult gapInvalid = SettleWindowSlot(*open, submissionFrameId);
        if (!outDidSettle) {
            outSettled = gapInvalid;
            outDidSettle = true;
        }
        open = nullptr;
    }

    if (open == nullptr) {
        if (submissionFrameId > UINT64_MAX - static_cast<uint64_t>(m_policy.windowFrameCount)) {
            return ErrorCode::Overflow;
        }
        open = AllocateWindowSlot(submissionFrameId);
        if (open == nullptr) {
            return ErrorCode::OutOfCapacity;
        }
    }

    const uint64_t offset64 = submissionFrameId - open->startFrameId;
    if (offset64 >= m_policy.windowFrameCount) {
        return ErrorCode::InvalidState;
    }
    const uint32_t idx = static_cast<uint32_t>(offset64);
    open->nextExpectedFrameId = submissionFrameId + 1u;
    if (m_oldInstancesDraining) {
        open->mixedLoad = true;
    }

    if (!cpuPrepareMs.IsAvailable() || !isfinite(cpuPrepareMs.value) || cpuPrepareMs.value < 0.0) {
        if (!open->invalid) {
            open->invalid = true;
            open->invalidReason = WindowInvalidReason::MissingCpuSample;
        }
    } else if (!open->hasCpu[idx]) {
        open->hasCpu[idx] = true;
        open->cpuMs[idx] = cpuPrepareMs.value;
        ++open->cpuReceivedCount;
    }

    if (submissionFrameId == open->endFrameId) {
        open->closedForSubmission = true;
        const bool gpuReady = (m_policy.timingMode == TimingPolicyMode::CpuOnly) ||
                              (open->gpuReceivedCount == m_policy.windowFrameCount);
        if (open->invalid || gpuReady) {
            const uint64_t settledFrame =
                    (open->maxReadbackFrameId > submissionFrameId) ? open->maxReadbackFrameId : submissionFrameId;
            outSettled = SettleWindowSlot(*open, settledFrame);
            outDidSettle = true;
        }
    }
    return ErrorCode::Ok;
}

ErrorCode QualityTierController::CompleteFrameGpu(uint64_t deviceGeneration, uint64_t policyGeneration,
                                                  uint64_t submissionFrameId, uint64_t readbackFrameId,
                                                  const nova::diag::MetricValue& gpuExecuteMs,
                                                  WindowEvaluationResult& outSettled, bool& outDidSettle) noexcept {
    outSettled = WindowEvaluationResult{};
    outDidSettle = false;
    if (!m_configured) {
        return ErrorCode::InvalidState;
    }
    if (deviceGeneration != m_deviceGeneration || policyGeneration != m_policyGeneration) {
        return ErrorCode::StaleLease;
    }
    if (m_policy.timingMode == TimingPolicyMode::CpuOnly) {
        return ErrorCode::Ok;
    }
    if (readbackFrameId < submissionFrameId) {
        return ErrorCode::InvalidArgument;
    }

    FrameWindowSlot* target = nullptr;
    for (size_t i = 0u; i < kMaxInFlightWindows; ++i) {
        if (m_windows[i].active && submissionFrameId >= m_windows[i].startFrameId &&
            submissionFrameId <= m_windows[i].endFrameId) {
            target = &m_windows[i];
            break;
        }
    }
    if (target == nullptr) {
        return ErrorCode::StaleLease;
    }
    if (submissionFrameId >= target->nextExpectedFrameId) {
        return ErrorCode::InvalidArgument;
    }

    if (readbackFrameId > target->maxReadbackFrameId) {
        target->maxReadbackFrameId = readbackFrameId;
    }

    // Check async query wait bound measured in subsequent submitted frames.
    if (readbackFrameId > target->endFrameId &&
        (readbackFrameId - target->endFrameId) > static_cast<uint64_t>(m_policy.maxAsyncWaitFrames)) {
        if (!target->invalid) {
            target->invalid = true;
            target->invalidReason = WindowInvalidReason::AsyncQueryTimeout;
        }
        outSettled = SettleWindowSlot(*target, target->maxReadbackFrameId);
        outDidSettle = true;
        return ErrorCode::Ok;
    }

    const uint32_t idx = static_cast<uint32_t>(submissionFrameId - target->startFrameId);
    if (!gpuExecuteMs.IsAvailable() || !isfinite(gpuExecuteMs.value) || gpuExecuteMs.value < 0.0) {
        // Missing or non-finite/negative GPU timing MUST invalidate the window (NEVER fill 0!).
        if (!target->invalid) {
            target->invalid = true;
            target->invalidReason = gpuExecuteMs.IsAvailable()
                                            ? WindowInvalidReason::NonFiniteRatio
                                            : UnavailableReasonToWindowInvalid(gpuExecuteMs.reason);
        }
        if (target->closedForSubmission) {
            const uint64_t settledFrame =
                    (target->maxReadbackFrameId > target->endFrameId) ? target->maxReadbackFrameId : target->endFrameId;
            outSettled = SettleWindowSlot(*target, settledFrame);
            outDidSettle = true;
        }
        return ErrorCode::Ok;
    }

    if (!target->hasGpu[idx]) {
        target->hasGpu[idx] = true;
        target->gpuMs[idx] = gpuExecuteMs.value;
        ++target->gpuReceivedCount;
    }

    if (target->closedForSubmission && (target->invalid || target->gpuReceivedCount == m_policy.windowFrameCount)) {
        const uint64_t settledFrame =
                (target->maxReadbackFrameId > target->endFrameId) ? target->maxReadbackFrameId : target->endFrameId;
        outSettled = SettleWindowSlot(*target, settledFrame);
        outDidSettle = true;
    }
    return ErrorCode::Ok;
}

bool QualityTierController::CheckAsyncTimeout(uint64_t currentSubmissionFrameId,
                                              WindowEvaluationResult& outTimedOut) noexcept {
    outTimedOut = WindowEvaluationResult{};
    if (!m_configured || m_policy.timingMode == TimingPolicyMode::CpuOnly) {
        return false;
    }
    // Find earliest closed window exceeding maxAsyncWaitFrames.
    size_t oldestIdx = kMaxInFlightWindows;
    for (size_t i = 0u; i < kMaxInFlightWindows; ++i) {
        if (!m_windows[i].active || !m_windows[i].closedForSubmission) {
            continue;
        }
        if (currentSubmissionFrameId > m_windows[i].endFrameId &&
            (currentSubmissionFrameId - m_windows[i].endFrameId) >
                    static_cast<uint64_t>(m_policy.maxAsyncWaitFrames)) {
            if (oldestIdx == kMaxInFlightWindows || m_windows[i].startFrameId < m_windows[oldestIdx].startFrameId) {
                oldestIdx = i;
            }
        }
    }
    if (oldestIdx == kMaxInFlightWindows) {
        return false;
    }
    m_windows[oldestIdx].invalid = true;
    m_windows[oldestIdx].invalidReason = WindowInvalidReason::AsyncQueryTimeout;
    outTimedOut = SettleWindowSlot(m_windows[oldestIdx], currentSubmissionFrameId);
    return true;
}

WindowEvaluationResult QualityTierController::EvaluateRatioWindow(double ratio, bool valid,
                                                                  WindowInvalidReason invalidReason,
                                                                  uint64_t settledAtFrameId,
                                                                  bool mixedLoad) noexcept {
    WindowEvaluationResult eval{};
    eval.settledAtFrameId = settledAtFrameId;
    eval.earliestApplyFrameId = (settledAtFrameId < UINT64_MAX) ? (settledAtFrameId + 1u) : UINT64_MAX;
    eval.mixedLoad = mixedLoad || m_oldInstancesDraining;
    if (!m_configured) {
        eval.valid = false;
        eval.invalidReason = (invalidReason != WindowInvalidReason::None) ? invalidReason
                                                                          : WindowInvalidReason::PolicyChanged;
        eval.action = SwitchAction::InvalidReset;
        eval.currentTier = m_currentTier;
        eval.targetTier = m_currentTier;
        return eval;
    }
    eval.valid = valid && (isfinite(ratio) != 0) && (ratio >= 0.0);
    eval.invalidReason = eval.valid ? WindowInvalidReason::None
                                    : (invalidReason != WindowInvalidReason::None ? invalidReason
                                                                                  : WindowInvalidReason::NonFiniteRatio);
    if (eval.valid) {
        eval.effectiveRatio = nova::diag::MetricValue::Available(ratio, m_policy.windowFrameCount);
    } else {
        eval.effectiveRatio = nova::diag::MetricValue::Unavailable(nova::diag::UnavailableReason::MissingMetric, 0u);
    }
    return ApplyHysteresisDecision(eval);
}

ErrorCode QualityTierController::ConfirmSwitchApplied(uint64_t effectiveFrameId, uint64_t newPlanDigest,
                                                      bool oldInstancesStillDraining) noexcept {
    (void)effectiveFrameId;
    if (!m_configured || !m_hasPendingSwitch) {
        return ErrorCode::InvalidState;
    }
    m_currentTier = m_pendingTargetTier;
    m_currentPlanDigest = newPlanDigest;
    m_hasPendingSwitch = false;
    m_highStreak = 0u;
    m_lowStreak = 0u;
    m_cooldownRemaining = m_policy.cooldownValidWindows;
    m_oldInstancesDraining = oldInstancesStillDraining;
    ++m_successfulSwitchCount;

    // Discard partial windows spanning old and new policy/tier (quality.md §3.1).
    ClearAllWindows();
    return ErrorCode::Ok;
}

void QualityTierController::ReportSwitchFailed(uint64_t atFrameId, ErrorCode reason) noexcept {
    (void)atFrameId;
    // Failure clears consecutive counts, retains old plan, records failure, and does NOT start cooldown.
    m_hasPendingSwitch = false;
    m_pendingTargetTier = m_currentTier;
    m_highStreak = 0u;
    m_lowStreak = 0u;
    m_lastFailureCode = (reason == ErrorCode::Ok) ? ErrorCode::InternalError : reason;
    ++m_failedSwitchCount;
}

void QualityTierController::OnFocusLostOrPaused() noexcept {
    ClearAllWindows();
    m_highStreak = 0u;
    m_lowStreak = 0u;
}

void QualityTierController::OnDeviceGenerationChanged(uint64_t newDeviceGeneration) noexcept {
    m_deviceGeneration = (newDeviceGeneration == 0u) ? (m_deviceGeneration + 1u) : newDeviceGeneration;
    ClearAllWindows();
    m_highStreak = 0u;
    m_lowStreak = 0u;
    m_hasPendingSwitch = false;
    m_pendingTargetTier = m_currentTier;
}

void QualityTierController::OnPolicyGenerationChanged(uint64_t newPolicyGeneration) noexcept {
    m_policyGeneration = (newPolicyGeneration == 0u) ? (m_policyGeneration + 1u) : newPolicyGeneration;
    ClearAllWindows();
    m_highStreak = 0u;
    m_lowStreak = 0u;
    m_hasPendingSwitch = false;
    m_pendingTargetTier = m_currentTier;
}

// -----------------------------------------------------------------------------
// PresentationQualityReplayDriver
// -----------------------------------------------------------------------------

void PresentationQualityReplayDriver::Reset() noexcept {
    for (size_t i = 0u; i < kMaxSwitchRecords; ++i) {
        m_recorded[i] = QualitySwitchRecord{};
        m_replayTrace[i] = QualitySwitchRecord{};
    }
    m_recordedCount = 0u;
    m_droppedRecords = 0u;
    m_replaying = false;
    m_expectedPolicyVersion = 0u;
    m_replayTraceCount = 0u;
    m_comparisonStatus = ReplayComparisonStatus::Idle;
    m_firstDiff = FirstReplayDifference{};
    m_replayMatchedCount = 0u;
}

ErrorCode PresentationQualityReplayDriver::RecordSwitch(const QualitySwitchRecord& record) noexcept {
    if (!IsValidQualityTier(record.fromTier) || !IsValidQualityTier(record.requestedTier) ||
        !IsValidQualityTier(record.actualTier)) {
        return ErrorCode::InvalidArgument;
    }
    if (m_recordedCount >= kMaxSwitchRecords) {
        ++m_droppedRecords;
        return ErrorCode::OutOfCapacity;
    }
    m_recorded[m_recordedCount++] = record;
    return ErrorCode::Ok;
}

ErrorCode PresentationQualityReplayDriver::BeginReplay(Span<const QualitySwitchRecord> recordedTrace,
                                                       uint32_t expectedPolicyVersion) noexcept {
    if (expectedPolicyVersion == 0u || recordedTrace.Size() > kMaxSwitchRecords ||
        (!recordedTrace.IsEmpty() && recordedTrace.Data() == nullptr)) {
        return ErrorCode::InvalidArgument;
    }
    for (size_t i = 0u; i < recordedTrace.Size(); ++i) {
        if (!IsValidQualityTier(recordedTrace[i].fromTier) || !IsValidQualityTier(recordedTrace[i].requestedTier) ||
            !IsValidQualityTier(recordedTrace[i].actualTier)) {
            return ErrorCode::InvalidArgument;
        }
        if (recordedTrace[i].policyVersion != expectedPolicyVersion) {
            return ErrorCode::VersionMismatch;
        }
    }
    m_replayTraceCount = recordedTrace.Size();
    for (size_t i = 0u; i < m_replayTraceCount; ++i) {
        m_replayTrace[i] = recordedTrace[i];
    }
    m_expectedPolicyVersion = expectedPolicyVersion;
    m_replaying = true;
    m_comparisonStatus = ReplayComparisonStatus::Comparable;
    m_firstDiff = FirstReplayDifference{};
    m_replayMatchedCount = 0u;
    return ErrorCode::Ok;
}

ReplayFrameDirective PresentationQualityReplayDriver::QueryReplayDirectiveForFrame(uint64_t frameId) const noexcept {
    ReplayFrameDirective dir{};
    if (!m_replaying) {
        return dir;
    }
    for (size_t i = 0u; i < m_replayTraceCount; ++i) {
        if (m_replayTrace[i].accepted && m_replayTrace[i].effectiveFrameId == frameId) {
            dir.hasSwitchDirective = true;
            dir.injectedTier = m_replayTrace[i].actualTier;
            dir.expectedBackend = m_replayTrace[i].simBackend;
            dir.expectedPlanDigest = m_replayTrace[i].planDigest;
            dir.recordIndex = static_cast<uint32_t>(i);
            return dir;
        }
    }
    return dir;
}

ErrorCode PresentationQualityReplayDriver::VerifyReplayFrameExecution(uint64_t frameId,
                                                                      bool deviceSupportsRecordedPlan,
                                                                      QualityTier actualTier,
                                                                      nova::diag::VfxExecPath actualBackend,
                                                                      uint64_t actualPlanDigest) noexcept {
    if (!m_replaying) {
        return ErrorCode::InvalidState;
    }
    if (!IsValidQualityTier(actualTier)) {
        return ErrorCode::InvalidArgument;
    }
    const ReplayFrameDirective dir = QueryReplayDirectiveForFrame(frameId);
    if (!dir.hasSwitchDirective) {
        return ErrorCode::Ok;
    }

    const bool matches = deviceSupportsRecordedPlan && (actualTier == dir.injectedTier) &&
                         (actualBackend == dir.expectedBackend) && (actualPlanDigest == dir.expectedPlanDigest);
    if (matches) {
        ++m_replayMatchedCount;
        return ErrorCode::Ok;
    }

    m_comparisonStatus = ReplayComparisonStatus::Incomparable;
    if (!m_firstDiff.hasDifference) {
        m_firstDiff.hasDifference = true;
        m_firstDiff.frameId = frameId;
        m_firstDiff.recordIndex = dir.recordIndex;
        m_firstDiff.expectedTier = dir.injectedTier;
        m_firstDiff.actualTier = actualTier;
        m_firstDiff.expectedBackend = dir.expectedBackend;
        m_firstDiff.actualBackend = actualBackend;
        m_firstDiff.expectedPlanDigest = dir.expectedPlanDigest;
        m_firstDiff.actualPlanDigest = actualPlanDigest;
        m_firstDiff.reason = deviceSupportsRecordedPlan ? ErrorCode::IncompatibleContent : ErrorCode::UnsupportedPlatform;
    }
    return m_firstDiff.reason;
}

} // namespace nova::presentation::quality
