#pragma once

#include <foundation.hpp>

namespace nova::pal {

static constexpr uint32_t kMaxGamepadSlots = 4u;
static constexpr uint32_t kMaxHapticsDurationMs = 5000u;

// Independent host lifecycle mute reasons that immediately mute and cancel active rumble
// so hardware motors are never left spinning across focus loss, pause, occlusion, or background.
enum class HapticsMuteReason : uint32_t {
    None = 0u,
    FocusLost = 1u << 0u,
    Paused = 1u << 1u,
    Occluded = 1u << 2u,
    Background = 1u << 3u,
};

struct HapticsMotorState {
    float lowFreqMotor = 0.0f;
    float highFreqMotor = 0.0f;

    [[nodiscard]] constexpr bool IsActive() const noexcept {
        return lowFreqMotor > 0.0f || highFreqMotor > 0.0f;
    }

    [[nodiscard]] constexpr bool operator==(const HapticsMotorState&) const noexcept = default;
};

struct GamepadSlotState {
    uint32_t slotIndex = 0u;
    bool connected = false;
    bool hapticsSupported = false;
    uint64_t deviceGeneration = 0u;
    uint64_t hostDeviceId = 0u;
    HapticsMotorState activeMotors{};
    double remainingMs = 0.0;
    uint32_t activeDurationMs = 0u;
    uint64_t pulseSequence = 0u;

    [[nodiscard]] constexpr bool IsRumbleActive() const noexcept {
        return connected && remainingMs > 0.0 && activeMotors.IsActive();
    }

    [[nodiscard]] constexpr double RemainingSeconds() const noexcept {
        return remainingMs * 0.001;
    }
};

// Bounded rumble pulse request.
// NaN, +/-Inf, and negative motor values fail closed with ErrorCode::InvalidArgument.
// Finite motors > 1.0f clamp to 1.0f; durationMs > kMaxHapticsDurationMs (5000) clamps to 5000.
// When expectedGeneration is nonzero it must match the connected slot's deviceGeneration.
struct HapticsPulseRequest {
    uint32_t slotIndex = 0u;
    float lowFreqMotor = 0.0f;
    float highFreqMotor = 0.0f;
    uint32_t durationMs = 0u;
    uint64_t expectedGeneration = 0u;
};

// Optional platform hardware driver sink (non-owning borrowed pointer).
struct IHapticsSink {
    virtual ~IHapticsSink() = default;
    virtual void ApplyMotorState(uint32_t slotIndex, uint64_t deviceGeneration, HapticsMotorState motors) = 0;
};

struct HapticsMetrics {
    uint64_t connectTransitions = 0u;
    uint64_t disconnectTransitions = 0u;
    uint64_t pulsesAccepted = 0u;
    uint64_t pulsesClamped = 0u;
    uint64_t pulsesExpired = 0u;
    uint64_t pulsesCanceledExplicit = 0u;
    uint64_t pulsesCanceledByMute = 0u;
    uint64_t pulsesCanceledByDisconnect = 0u;
    uint64_t pulsesRejectedInvalid = 0u;
    uint64_t pulsesRejectedDisconnected = 0u;
    uint64_t pulsesRejectedStaleGeneration = 0u;
    uint64_t pulsesRejectedUnsupported = 0u;
    uint64_t pulsesRejectedMuted = 0u;
    uint64_t muteTransitions = 0u;
    uint64_t unmuteTransitions = 0u;
    uint64_t sinkWrites = 0u;
    uint64_t sinkZeroWrites = 0u;
};

// Owner-thread zero-allocation gamepad lifecycle and bounded haptics controller.
// Automatically mutes and cancels active rumble on FocusLost, Paused, Occluded, Background,
// or gamepad disconnect, and advances active pulses deterministically on unscaled dt.
class PalHapticsController {
public:
    explicit PalHapticsController(IHapticsSink* sink = nullptr) noexcept;

    void SetSink(IHapticsSink* sink) noexcept {
        m_sink = sink;
    }

    [[nodiscard]] Result<uint64_t> ConnectGamepad(uint32_t slotIndex, uint64_t hostDeviceId = 0u,
                                                  bool hapticsSupported = true) noexcept;
    [[nodiscard]] Result<uint64_t> DisconnectGamepad(uint32_t slotIndex) noexcept;

    [[nodiscard]] Result<void> RequestPulse(const HapticsPulseRequest& request) noexcept;
    [[nodiscard]] Result<void> CancelSlot(uint32_t slotIndex) noexcept;
    void CancelAll() noexcept;

    [[nodiscard]] Result<void> SetMuteReason(HapticsMuteReason reason, bool active) noexcept;
    void OnFocusLost(bool lost) noexcept;
    void OnPaused(bool paused) noexcept;
    void OnOccluded(bool occluded) noexcept;
    void OnBackground(bool background) noexcept;
    void SyncSuspendState(bool focusLost, bool paused, bool occluded, bool background) noexcept;

    [[nodiscard]] Result<void> Tick(double unscaledDtSeconds) noexcept;

    [[nodiscard]] bool IsMuted() const noexcept {
        return m_muteReasons != 0u;
    }
    [[nodiscard]] bool HasMuteReason(HapticsMuteReason reason) const noexcept {
        const uint32_t bits = static_cast<uint32_t>(reason);
        return bits != 0u && (m_muteReasons & bits) == bits;
    }
    [[nodiscard]] uint32_t ActiveMuteReasons() const noexcept {
        return m_muteReasons;
    }
    [[nodiscard]] uint32_t ConnectedCount() const noexcept;
    [[nodiscard]] uint32_t ActiveRumbleCount() const noexcept;
    [[nodiscard]] const GamepadSlotState* Slot(uint32_t slotIndex) const noexcept;
    [[nodiscard]] HapticsMotorState CurrentMotors(uint32_t slotIndex) const noexcept;
    [[nodiscard]] const HapticsMetrics& Metrics() const noexcept {
        return m_metrics;
    }

private:
    void EmitSink(uint32_t slotIndex, uint64_t deviceGeneration, HapticsMotorState motors) noexcept;
    void CancelSlotInternal(GamepadSlotState& slot, uint64_t* cancelCounter) noexcept;
    void MuteAllActiveSlots() noexcept;

    IHapticsSink* m_sink = nullptr;
    uint32_t m_muteReasons = 0u;
    FixedArray<GamepadSlotState, kMaxGamepadSlots> m_slots{};
    HapticsMetrics m_metrics{};
};

} // namespace nova::pal
