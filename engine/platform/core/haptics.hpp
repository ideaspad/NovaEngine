#pragma once

#include <float.h>
#include <stddef.h>

#include <foundation.hpp>

namespace nova::pal {

inline constexpr uint32_t kHapticsHeaderAbiVersion = 1u;
static constexpr uint32_t kMaxGamepadSlots = 4u;
static constexpr uint32_t kMaxHapticsDurationMs = 5000u;
inline constexpr float kMinHapticsMotorIntensity = 0.0f;
inline constexpr float kMaxHapticsMotorIntensity = 1.0f;

// Independent host lifecycle mute reasons that immediately mute and cancel active rumble
// so hardware motors are never left spinning across focus loss, pause, occlusion, or background.
enum class HapticsMuteReason : uint32_t {
    None = 0u,
    FocusLost = 1u << 0u,
    Paused = 1u << 1u,
    Occluded = 1u << 2u,
    Background = 1u << 3u,
};

inline constexpr uint32_t kHapticsMuteReasonAllBits =
    static_cast<uint32_t>(HapticsMuteReason::FocusLost) | static_cast<uint32_t>(HapticsMuteReason::Paused) |
    static_cast<uint32_t>(HapticsMuteReason::Occluded) | static_cast<uint32_t>(HapticsMuteReason::Background);

[[nodiscard]] constexpr bool IsValidHapticsSlotIndex(uint32_t slotIndex) noexcept {
    return slotIndex < kMaxGamepadSlots;
}

[[nodiscard]] constexpr bool IsValidHapticsMuteReasonMask(uint32_t mask) noexcept {
    return mask != 0u && (mask & kHapticsMuteReasonAllBits) == mask;
}

[[nodiscard]] constexpr bool IsValidHapticsMuteReason(HapticsMuteReason reason) noexcept {
    return IsValidHapticsMuteReasonMask(static_cast<uint32_t>(reason));
}

[[nodiscard]] constexpr bool IsValidHapticsMotorValue(float intensity) noexcept {
    return intensity >= kMinHapticsMotorIntensity && intensity <= FLT_MAX;
}

[[nodiscard]] constexpr bool IsNormalizedHapticsMotorValue(float intensity) noexcept {
    return intensity >= kMinHapticsMotorIntensity && intensity <= kMaxHapticsMotorIntensity;
}

[[nodiscard]] constexpr float ClampHapticsMotorIntensity(float intensity) noexcept {
    if (!(intensity > kMinHapticsMotorIntensity && intensity <= FLT_MAX)) {
        return kMinHapticsMotorIntensity;
    }
    return intensity > kMaxHapticsMotorIntensity ? kMaxHapticsMotorIntensity : intensity;
}

[[nodiscard]] constexpr uint32_t ClampHapticsDurationMs(uint32_t durationMs) noexcept {
    return durationMs > kMaxHapticsDurationMs ? kMaxHapticsDurationMs : durationMs;
}

[[nodiscard]] constexpr bool IsValidHapticsTickDt(double unscaledDtSeconds) noexcept {
    return unscaledDtSeconds >= 0.0 && unscaledDtSeconds <= DBL_MAX;
}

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

[[nodiscard]] constexpr bool IsValidHapticsPulseRequest(const HapticsPulseRequest& request) noexcept {
    return IsValidHapticsSlotIndex(request.slotIndex) && IsValidHapticsMotorValue(request.lowFreqMotor) &&
           IsValidHapticsMotorValue(request.highFreqMotor);
}

[[nodiscard]] constexpr bool IsHapticsPulseStopRequest(const HapticsPulseRequest& request) noexcept {
    return IsValidHapticsPulseRequest(request) &&
           (request.durationMs == 0u || (request.lowFreqMotor == 0.0f && request.highFreqMotor == 0.0f));
}

// ABI-preserving enum, layout, and range invariants.
static_assert(kHapticsHeaderAbiVersion == 1u && kMaxGamepadSlots == 4u && kMaxHapticsDurationMs == 5000u,
              "Haptics header ABI constants must remain stable");
static_assert(sizeof(HapticsMuteReason) == 4u && static_cast<uint32_t>(HapticsMuteReason::None) == 0u &&
                  static_cast<uint32_t>(HapticsMuteReason::FocusLost) == 1u &&
                  static_cast<uint32_t>(HapticsMuteReason::Paused) == 2u &&
                  static_cast<uint32_t>(HapticsMuteReason::Occluded) == 4u &&
                  static_cast<uint32_t>(HapticsMuteReason::Background) == 8u && kHapticsMuteReasonAllBits == 0x0Fu,
              "HapticsMuteReason bitmask values must remain stable");
static_assert(IsValidHapticsMuteReason(HapticsMuteReason::FocusLost) &&
                  IsValidHapticsMuteReason(HapticsMuteReason::Background) &&
                  !IsValidHapticsMuteReason(HapticsMuteReason::None) &&
                  !IsValidHapticsMuteReason(static_cast<HapticsMuteReason>(1u << 4u)) &&
                  IsValidHapticsMuteReasonMask(kHapticsMuteReasonAllBits) && !IsValidHapticsMuteReasonMask(0u) &&
                  !IsValidHapticsMuteReasonMask(0x10u),
              "HapticsMuteReason validation must reject None and unknown high bits");
static_assert(__is_standard_layout(HapticsMotorState) && __is_trivially_copyable(HapticsMotorState) &&
                  sizeof(HapticsMotorState) == 8u && alignof(HapticsMotorState) == 4u &&
                  offsetof(HapticsMotorState, lowFreqMotor) == 0u &&
                  offsetof(HapticsMotorState, highFreqMotor) == 4u,
              "HapticsMotorState ABI layout must remain stable");
static_assert(__is_standard_layout(GamepadSlotState) && __is_trivially_copyable(GamepadSlotState) &&
                  sizeof(GamepadSlotState) == 56u && alignof(GamepadSlotState) == 8u &&
                  offsetof(GamepadSlotState, slotIndex) == 0u &&
                  offsetof(GamepadSlotState, deviceGeneration) == 8u &&
                  offsetof(GamepadSlotState, activeMotors) == 24u &&
                  offsetof(GamepadSlotState, remainingMs) == 32u &&
                  offsetof(GamepadSlotState, pulseSequence) == 48u,
              "GamepadSlotState ABI layout must remain stable");
static_assert(__is_standard_layout(HapticsPulseRequest) && __is_trivially_copyable(HapticsPulseRequest) &&
                  sizeof(HapticsPulseRequest) == 24u && alignof(HapticsPulseRequest) == 8u &&
                  offsetof(HapticsPulseRequest, slotIndex) == 0u &&
                  offsetof(HapticsPulseRequest, lowFreqMotor) == 4u &&
                  offsetof(HapticsPulseRequest, highFreqMotor) == 8u &&
                  offsetof(HapticsPulseRequest, durationMs) == 12u &&
                  offsetof(HapticsPulseRequest, expectedGeneration) == 16u,
              "HapticsPulseRequest ABI layout must remain stable");
static_assert(__is_standard_layout(HapticsMetrics) && __is_trivially_copyable(HapticsMetrics) &&
                  sizeof(HapticsMetrics) == 136u && alignof(HapticsMetrics) == 8u,
              "HapticsMetrics ABI layout must remain stable");
static_assert(IsValidHapticsSlotIndex(0u) && IsValidHapticsSlotIndex(kMaxGamepadSlots - 1u) &&
                  !IsValidHapticsSlotIndex(kMaxGamepadSlots),
              "Gamepad slot range must be [0, kMaxGamepadSlots)");
static_assert(IsValidHapticsMotorValue(0.0f) && IsValidHapticsMotorValue(1.0f) && IsValidHapticsMotorValue(2.5f) &&
                  !IsValidHapticsMotorValue(-0.01f),
              "IsValidHapticsMotorValue must reject negative intensities");
static_assert(IsNormalizedHapticsMotorValue(0.0f) && IsNormalizedHapticsMotorValue(1.0f) &&
                  !IsNormalizedHapticsMotorValue(-0.1f) && !IsNormalizedHapticsMotorValue(1.1f),
              "IsNormalizedHapticsMotorValue must enforce [0, 1]");
static_assert(ClampHapticsMotorIntensity(-0.5f) == 0.0f && ClampHapticsMotorIntensity(0.5f) == 0.5f &&
                  ClampHapticsMotorIntensity(2.0f) == 1.0f,
              "ClampHapticsMotorIntensity must bound to [0, 1]");
static_assert(ClampHapticsDurationMs(0u) == 0u && ClampHapticsDurationMs(5000u) == 5000u &&
                  ClampHapticsDurationMs(99999u) == kMaxHapticsDurationMs,
              "ClampHapticsDurationMs must bound to kMaxHapticsDurationMs");
static_assert(IsValidHapticsPulseRequest(HapticsPulseRequest{0u, 0.5f, 0.25f, 250u, 0u}) &&
                  !IsValidHapticsPulseRequest(HapticsPulseRequest{kMaxGamepadSlots, 0.5f, 0.25f, 250u, 0u}) &&
                  !IsValidHapticsPulseRequest(HapticsPulseRequest{0u, -0.1f, 0.0f, 250u, 0u}),
              "IsValidHapticsPulseRequest must validate slot and non-negative motor intensities");
static_assert(IsHapticsPulseStopRequest(HapticsPulseRequest{0u, 0.5f, 0.5f, 0u, 0u}) &&
                  IsHapticsPulseStopRequest(HapticsPulseRequest{0u, 0.0f, 0.0f, 100u, 0u}) &&
                  !IsHapticsPulseStopRequest(HapticsPulseRequest{0u, 0.5f, 0.0f, 100u, 0u}),
              "IsHapticsPulseStopRequest must identify zero-duration or zero-motor pulses");
static_assert(IsValidHapticsTickDt(0.0) && IsValidHapticsTickDt(0.016) && !IsValidHapticsTickDt(-0.001),
              "IsValidHapticsTickDt must reject negative dt");
static_assert(!HapticsMotorState{0.0f, 0.0f}.IsActive() && HapticsMotorState{0.1f, 0.0f}.IsActive() &&
                  GamepadSlotState{0u, true, true, 1u, 1u, {0.5f, 0.0f}, 100.0, 100u, 1u}.IsRumbleActive() &&
                  !GamepadSlotState{0u, false, true, 1u, 1u, {0.5f, 0.0f}, 100.0, 100u, 1u}.IsRumbleActive() &&
                  GamepadSlotState{0u, true, true, 1u, 1u, {0.5f, 0.0f}, 500.0, 500u, 1u}.RemainingSeconds() == 0.5,
              "HapticsMotorState and GamepadSlotState constexpr helpers must remain accurate");

} // namespace nova::pal
