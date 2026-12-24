#include "haptics.hpp"
#include <math.h>

namespace nova::pal {
namespace {

constexpr uint32_t kAllHapticsMuteReasonsMask =
    static_cast<uint32_t>(HapticsMuteReason::FocusLost) | static_cast<uint32_t>(HapticsMuteReason::Paused) |
    static_cast<uint32_t>(HapticsMuteReason::Occluded) | static_cast<uint32_t>(HapticsMuteReason::Background);

constexpr bool IsValidMuteMask(HapticsMuteReason reason) noexcept {
    const uint32_t bits = static_cast<uint32_t>(reason);
    return bits != 0u && (bits & kAllHapticsMuteReasonsMask) == bits;
}

Error FailHaptics(ErrorCode code, StringView message) noexcept {
    return {code, "PAL.Haptics", message};
}

} // namespace

PalHapticsController::PalHapticsController(IHapticsSink* sink) noexcept : m_sink(sink) {
    for (uint32_t i = 0u; i < kMaxGamepadSlots; ++i) {
        m_slots[i].slotIndex = i;
    }
}

void PalHapticsController::EmitSink(uint32_t slotIndex, uint64_t deviceGeneration, HapticsMotorState motors) noexcept {
    if (m_sink == nullptr) {
        return;
    }
    ++m_metrics.sinkWrites;
    if (!motors.IsActive()) {
        ++m_metrics.sinkZeroWrites;
    }
    m_sink->ApplyMotorState(slotIndex, deviceGeneration, motors);
}

void PalHapticsController::CancelSlotInternal(GamepadSlotState& slot, uint64_t* cancelCounter) noexcept {
    const bool hadActive = slot.remainingMs > 0.0 || slot.activeMotors.IsActive();
    if (!hadActive) {
        slot.activeMotors = {};
        slot.remainingMs = 0.0;
        slot.activeDurationMs = 0u;
        return;
    }
    slot.activeMotors = {};
    slot.remainingMs = 0.0;
    slot.activeDurationMs = 0u;
    if (cancelCounter != nullptr) {
        ++(*cancelCounter);
    }
    EmitSink(slot.slotIndex, slot.deviceGeneration, HapticsMotorState{});
}

void PalHapticsController::MuteAllActiveSlots() noexcept {
    for (uint32_t i = 0u; i < kMaxGamepadSlots; ++i) {
        CancelSlotInternal(m_slots[i], &m_metrics.pulsesCanceledByMute);
    }
}

Result<uint64_t> PalHapticsController::ConnectGamepad(uint32_t slotIndex, uint64_t hostDeviceId,
                                                      bool hapticsSupported) noexcept {
    if (slotIndex >= kMaxGamepadSlots) {
        return FailHaptics(ErrorCode::InvalidArgument, "gamepad slot out of range");
    }
    GamepadSlotState& slot = m_slots[slotIndex];
    if (slot.connected) {
        if (slot.hostDeviceId == hostDeviceId) {
            const uint64_t currentGeneration = slot.deviceGeneration;
            slot.hapticsSupported = hapticsSupported;
            if (!hapticsSupported) {
                CancelSlotInternal(slot, &m_metrics.pulsesCanceledExplicit);
            }
            return currentGeneration;
        }
        // Hot-swap on an occupied slot: transition state before notifying sink so re-entrant
        // callbacks cannot observe a half-disconnected slot, double-disconnect, or pulse the old device.
        if (slot.deviceGeneration >= UINT64_MAX - 1u) {
            return FailHaptics(ErrorCode::Overflow, "gamepad generation exhausted");
        }
        const uint64_t oldGeneration = slot.deviceGeneration;
        const bool hadActive = slot.remainingMs > 0.0 || slot.activeMotors.IsActive();
        slot.activeMotors = {};
        slot.remainingMs = 0.0;
        slot.activeDurationMs = 0u;
        slot.connected = true;
        slot.hapticsSupported = hapticsSupported;
        slot.hostDeviceId = hostDeviceId;
        slot.deviceGeneration += 2u;
        const uint64_t newGeneration = slot.deviceGeneration;
        ++m_metrics.disconnectTransitions;
        ++m_metrics.connectTransitions;
        if (hadActive) {
            ++m_metrics.pulsesCanceledByDisconnect;
            EmitSink(slot.slotIndex, oldGeneration, HapticsMotorState{});
        }
        return newGeneration;
    }
    if (slot.deviceGeneration == UINT64_MAX) {
        return FailHaptics(ErrorCode::Overflow, "gamepad generation exhausted");
    }
    slot.connected = true;
    slot.hapticsSupported = hapticsSupported;
    slot.hostDeviceId = hostDeviceId;
    slot.activeMotors = {};
    slot.remainingMs = 0.0;
    slot.activeDurationMs = 0u;
    ++slot.deviceGeneration;
    ++m_metrics.connectTransitions;
    return slot.deviceGeneration;
}

Result<uint64_t> PalHapticsController::DisconnectGamepad(uint32_t slotIndex) noexcept {
    if (slotIndex >= kMaxGamepadSlots) {
        return FailHaptics(ErrorCode::InvalidArgument, "gamepad slot out of range");
    }
    GamepadSlotState& slot = m_slots[slotIndex];
    if (!slot.connected) {
        return slot.deviceGeneration;
    }
    if (slot.deviceGeneration == UINT64_MAX) {
        return FailHaptics(ErrorCode::Overflow, "gamepad generation exhausted");
    }
    const uint64_t oldGeneration = slot.deviceGeneration;
    const bool hadActive = slot.remainingMs > 0.0 || slot.activeMotors.IsActive();
    slot.activeMotors = {};
    slot.remainingMs = 0.0;
    slot.activeDurationMs = 0u;
    slot.connected = false;
    slot.hapticsSupported = false;
    slot.hostDeviceId = 0u;
    ++slot.deviceGeneration;
    const uint64_t nextGeneration = slot.deviceGeneration;
    ++m_metrics.disconnectTransitions;
    if (hadActive) {
        ++m_metrics.pulsesCanceledByDisconnect;
        EmitSink(slot.slotIndex, oldGeneration, HapticsMotorState{});
    }
    return nextGeneration;
}

Result<void> PalHapticsController::RequestPulse(const HapticsPulseRequest& request) noexcept {
    if (request.slotIndex >= kMaxGamepadSlots) {
        ++m_metrics.pulsesRejectedInvalid;
        return FailHaptics(ErrorCode::InvalidArgument, "gamepad slot out of range");
    }
    if (!isfinite(request.lowFreqMotor) || !isfinite(request.highFreqMotor)) {
        ++m_metrics.pulsesRejectedInvalid;
        return FailHaptics(ErrorCode::InvalidArgument, "non-finite haptics motor intensity");
    }
    if (request.lowFreqMotor < 0.0f || request.highFreqMotor < 0.0f) {
        ++m_metrics.pulsesRejectedInvalid;
        return FailHaptics(ErrorCode::InvalidArgument, "negative haptics motor intensity");
    }

    GamepadSlotState& slot = m_slots[request.slotIndex];
    if (!slot.connected) {
        ++m_metrics.pulsesRejectedDisconnected;
        return FailHaptics(ErrorCode::InvalidState, "gamepad slot disconnected");
    }
    if (request.expectedGeneration != 0u && request.expectedGeneration != slot.deviceGeneration) {
        ++m_metrics.pulsesRejectedStaleGeneration;
        return FailHaptics(ErrorCode::StaleLease, "stale gamepad device generation");
    }
    if (!slot.hapticsSupported) {
        ++m_metrics.pulsesRejectedUnsupported;
        return FailHaptics(ErrorCode::UnsupportedPlatform, "gamepad haptics unsupported");
    }
    if (IsMuted()) {
        ++m_metrics.pulsesRejectedMuted;
        return FailHaptics(ErrorCode::InvalidState, "haptics muted");
    }

    float low = request.lowFreqMotor == 0.0f ? 0.0f : request.lowFreqMotor;
    float high = request.highFreqMotor == 0.0f ? 0.0f : request.highFreqMotor;
    uint32_t durationMs = request.durationMs;

    if (durationMs == 0u || (low == 0.0f && high == 0.0f)) {
        CancelSlotInternal(slot, &m_metrics.pulsesCanceledExplicit);
        return {};
    }

    bool clamped = false;
    if (low > 1.0f) {
        low = 1.0f;
        clamped = true;
    }
    if (high > 1.0f) {
        high = 1.0f;
        clamped = true;
    }
    if (durationMs > kMaxHapticsDurationMs) {
        durationMs = kMaxHapticsDurationMs;
        clamped = true;
    }
    if (clamped) {
        ++m_metrics.pulsesClamped;
    }

    slot.activeMotors = {low, high};
    slot.activeDurationMs = durationMs;
    slot.remainingMs = static_cast<double>(durationMs);
    ++slot.pulseSequence;
    ++m_metrics.pulsesAccepted;
    EmitSink(slot.slotIndex, slot.deviceGeneration, slot.activeMotors);
    return {};
}

Result<void> PalHapticsController::CancelSlot(uint32_t slotIndex) noexcept {
    if (slotIndex >= kMaxGamepadSlots) {
        return FailHaptics(ErrorCode::InvalidArgument, "gamepad slot out of range");
    }
    CancelSlotInternal(m_slots[slotIndex], &m_metrics.pulsesCanceledExplicit);
    return {};
}

void PalHapticsController::CancelAll() noexcept {
    for (uint32_t i = 0u; i < kMaxGamepadSlots; ++i) {
        CancelSlotInternal(m_slots[i], &m_metrics.pulsesCanceledExplicit);
    }
}

Result<void> PalHapticsController::SetMuteReason(HapticsMuteReason reason, bool active) noexcept {
    if (!IsValidMuteMask(reason)) {
        return FailHaptics(ErrorCode::InvalidArgument, "invalid haptics mute reason");
    }
    const uint32_t bits = static_cast<uint32_t>(reason);
    const bool wasMuted = IsMuted();
    if (active) {
        m_muteReasons |= bits;
    } else {
        m_muteReasons &= ~bits;
    }
    const bool isMuted = IsMuted();
    if (!wasMuted && isMuted) {
        ++m_metrics.muteTransitions;
        MuteAllActiveSlots();
    } else if (isMuted) {
        // Defensive guarantee: no active rumble can survive while any mute bit is set.
        MuteAllActiveSlots();
    } else if (wasMuted && !isMuted) {
        ++m_metrics.unmuteTransitions;
    }
    return {};
}

void PalHapticsController::OnFocusLost(bool lost) noexcept {
    (void)SetMuteReason(HapticsMuteReason::FocusLost, lost);
}

void PalHapticsController::OnPaused(bool paused) noexcept {
    (void)SetMuteReason(HapticsMuteReason::Paused, paused);
}

void PalHapticsController::OnOccluded(bool occluded) noexcept {
    (void)SetMuteReason(HapticsMuteReason::Occluded, occluded);
}

void PalHapticsController::OnBackground(bool background) noexcept {
    (void)SetMuteReason(HapticsMuteReason::Background, background);
}

void PalHapticsController::SyncSuspendState(bool focusLost, bool paused, bool occluded, bool background) noexcept {
    const uint32_t nextMask = (focusLost ? static_cast<uint32_t>(HapticsMuteReason::FocusLost) : 0u) |
                              (paused ? static_cast<uint32_t>(HapticsMuteReason::Paused) : 0u) |
                              (occluded ? static_cast<uint32_t>(HapticsMuteReason::Occluded) : 0u) |
                              (background ? static_cast<uint32_t>(HapticsMuteReason::Background) : 0u);
    const bool wasMuted = IsMuted();
    m_muteReasons = nextMask;
    const bool isMuted = IsMuted();
    if (!wasMuted && isMuted) {
        ++m_metrics.muteTransitions;
        MuteAllActiveSlots();
    } else if (isMuted) {
        MuteAllActiveSlots();
    } else if (wasMuted && !isMuted) {
        ++m_metrics.unmuteTransitions;
    }
}

Result<void> PalHapticsController::Tick(double unscaledDtSeconds) noexcept {
    if (!isfinite(unscaledDtSeconds) || unscaledDtSeconds < 0.0) {
        return FailHaptics(ErrorCode::InvalidArgument, "invalid unscaled dt");
    }
    if (IsMuted()) {
        MuteAllActiveSlots();
        return {};
    }
    if (unscaledDtSeconds == 0.0) {
        return {};
    }

    constexpr double kMaxDurationSeconds = static_cast<double>(kMaxHapticsDurationMs) * 0.001;
    const bool expiresAll = (unscaledDtSeconds >= kMaxDurationSeconds);
    const double dtMs = expiresAll ? static_cast<double>(kMaxHapticsDurationMs) : (unscaledDtSeconds * 1000.0);

    for (uint32_t i = 0u; i < kMaxGamepadSlots; ++i) {
        GamepadSlotState& slot = m_slots[i];
        if (!slot.connected || slot.remainingMs <= 0.0) {
            continue;
        }
        if (expiresAll || dtMs >= slot.remainingMs) {
            slot.remainingMs = 0.0;
            slot.activeDurationMs = 0u;
            slot.activeMotors = {};
            ++m_metrics.pulsesExpired;
            EmitSink(slot.slotIndex, slot.deviceGeneration, HapticsMotorState{});
        } else {
            slot.remainingMs -= dtMs;
        }
    }
    return {};
}

uint32_t PalHapticsController::ConnectedCount() const noexcept {
    uint32_t count = 0u;
    for (uint32_t i = 0u; i < kMaxGamepadSlots; ++i) {
        if (m_slots[i].connected) {
            ++count;
        }
    }
    return count;
}

uint32_t PalHapticsController::ActiveRumbleCount() const noexcept {
    uint32_t count = 0u;
    for (uint32_t i = 0u; i < kMaxGamepadSlots; ++i) {
        if (m_slots[i].IsRumbleActive()) {
            ++count;
        }
    }
    return count;
}

const GamepadSlotState* PalHapticsController::Slot(uint32_t slotIndex) const noexcept {
    if (slotIndex >= kMaxGamepadSlots) {
        return nullptr;
    }
    return &m_slots[slotIndex];
}

HapticsMotorState PalHapticsController::CurrentMotors(uint32_t slotIndex) const noexcept {
    if (slotIndex >= kMaxGamepadSlots || IsMuted()) {
        return {};
    }
    const GamepadSlotState& slot = m_slots[slotIndex];
    if (!slot.IsRumbleActive()) {
        return {};
    }
    return slot.activeMotors;
}

} // namespace nova::pal
