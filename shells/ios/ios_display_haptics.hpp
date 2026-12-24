#pragma once

// Wave 13 iOS / Metal host bridge for Wave 11 PAL DisplayMetricsTransaction
// (UIScreen.nativeScale DPI, Dynamic Island / Home Indicator UIWindow.safeAreaInsets,
// ProMotion refresh rate, portrait/landscape transactional commit/rollback) and
// PalHapticsController (CHHapticEngine / GCController.haptics dual-motor rumble sink
// contract with mandatory auto-mute on WillResignActive, DidEnterBackground,
// AudioSessionInterrupted, ControllerDisconnected, and Shutdown).
//
// Strictly zero-STL (ADR-0012), zero-ObjC++, and zero-allocation on the hot path.
// Portable across Windows/Linux/macOS host contract verification and iOS/iPadOS 15.0+
// (Xcode 27 / Apple Clang Objective-C++20).

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <type_traits>

#include "display_metrics.hpp"
#include "haptics.hpp"
#include "sequence/error.hpp"

namespace nova::ios_host {

inline constexpr float kIosDefaultNativeScale = 1.0f;
inline constexpr uint32_t kIosMinRefreshRateHz = 10u;
inline constexpr uint32_t kIosStandardRefreshRateHz = 60u;
inline constexpr uint32_t kIosProMotionMaxRefreshRateHz = 120u;
inline constexpr uint32_t kIosMaxSupportedRefreshRateHz = 240u;
inline constexpr uint32_t kIosLowPowerCapRefreshRateHz = 60u;

inline constexpr uint32_t kIosMaxGamepadSlots = pal::kMaxGamepadSlots;
inline constexpr uint32_t kIosMaxHapticsDurationMs = pal::kMaxHapticsDurationMs;

// Matches UIKit UIInterfaceOrientation raw values without importing <UIKit/UIKit.h>.
inline constexpr uint32_t kUiKitOrientationUnknown = 0u;
inline constexpr uint32_t kUiKitOrientationPortrait = 1u;
inline constexpr uint32_t kUiKitOrientationPortraitUpsideDown = 2u;
inline constexpr uint32_t kUiKitOrientationLandscapeRight = 3u;
inline constexpr uint32_t kUiKitOrientationLandscapeLeft = 4u;

[[nodiscard]] constexpr pal::DisplayOrientation MapUiKitInterfaceOrientation(
    uint32_t uiKitOrientation) noexcept {
    switch (uiKitOrientation) {
        case kUiKitOrientationPortrait:
            return pal::DisplayOrientation::Portrait;
        case kUiKitOrientationPortraitUpsideDown:
            return pal::DisplayOrientation::PortraitUpsideDown;
        case kUiKitOrientationLandscapeRight:
            return pal::DisplayOrientation::LandscapeRight;
        case kUiKitOrientationLandscapeLeft:
            return pal::DisplayOrientation::LandscapeLeft;
        default:
            return pal::DisplayOrientation::Unknown;
    }
}

// Atomic iOS ProMotion / CADisplayLink frame-rate descriptor paired with DisplayMetricsSnapshot.
struct IosProMotionMetrics {
    uint32_t maximumFramesPerSecond = kIosStandardRefreshRateHz;
    uint32_t preferredMinHz = 30u;
    uint32_t preferredMaxHz = kIosStandardRefreshRateHz;
    uint32_t preferredHz = kIosStandardRefreshRateHz;
    bool isProMotion = false;
    bool lowPowerMode = false;

    [[nodiscard]] constexpr uint32_t EffectivePreferredMaxHz() const noexcept {
        uint32_t cap = preferredMaxHz <= maximumFramesPerSecond ? preferredMaxHz : maximumFramesPerSecond;
        if (lowPowerMode && cap > kIosLowPowerCapRefreshRateHz) {
            cap = kIosLowPowerCapRefreshRateHz;
        }
        return cap;
    }

    [[nodiscard]] constexpr uint32_t EffectivePreferredMinHz() const noexcept {
        const uint32_t maxHz = EffectivePreferredMaxHz();
        return preferredMinHz <= maxHz ? preferredMinHz : maxHz;
    }

    [[nodiscard]] constexpr uint32_t EffectivePreferredHz() const noexcept {
        const uint32_t minHz = EffectivePreferredMinHz();
        const uint32_t maxHz = EffectivePreferredMaxHz();
        if (preferredHz < minHz) {
            return minHz;
        }
        if (preferredHz > maxHz) {
            return maxHz;
        }
        return preferredHz;
    }

    [[nodiscard]] constexpr bool operator==(const IosProMotionMetrics&) const noexcept = default;
};

// Validates ProMotion / screen refresh-rate metrics fail-closed.
[[nodiscard]] inline Result<IosProMotionMetrics> ValidateIosProMotionMetrics(
    const IosProMotionMetrics& candidate) noexcept {
    if (candidate.maximumFramesPerSecond == 0u ||
        candidate.maximumFramesPerSecond > kIosMaxSupportedRefreshRateHz) {
        return Error{ErrorCode::InvalidArgument, "iOS.DisplayMetrics",
                     "iOS maximumFramesPerSecond must be in [1, 240]"};
    }
    if (candidate.preferredMinHz == 0u || candidate.preferredMaxHz == 0u || candidate.preferredHz == 0u) {
        return Error{ErrorCode::InvalidArgument, "iOS.DisplayMetrics",
                     "iOS preferred refresh rate bounds must be positive"};
    }
    if (candidate.preferredMinHz > candidate.preferredMaxHz) {
        return Error{ErrorCode::InvalidArgument, "iOS.DisplayMetrics",
                     "iOS preferredMinHz exceeds preferredMaxHz"};
    }
    if (candidate.preferredMaxHz > candidate.maximumFramesPerSecond) {
        return Error{ErrorCode::InvalidArgument, "iOS.DisplayMetrics",
                     "iOS preferredMaxHz exceeds UIScreen.maximumFramesPerSecond"};
    }
    if (candidate.preferredHz < candidate.preferredMinHz ||
        candidate.preferredHz > candidate.preferredMaxHz) {
        return Error{ErrorCode::InvalidArgument, "iOS.DisplayMetrics",
                     "iOS preferredHz outside [preferredMinHz, preferredMaxHz]"};
    }
    IosProMotionMetrics sanitized = candidate;
    sanitized.isProMotion = (candidate.maximumFramesPerSecond > kIosStandardRefreshRateHz);
    return sanitized;
}

// Builds validated iOS ProMotion metrics from UIScreen.maximumFramesPerSecond and Low Power Mode.
// When preferred*Hz arguments are 0, selects sensible ProMotion / 60Hz defaults.
[[nodiscard]] inline Result<IosProMotionMetrics> BuildIosProMotionMetrics(
    uint32_t maximumFramesPerSecond, bool lowPowerMode = false, uint32_t preferredMinHz = 0u,
    uint32_t preferredMaxHz = 0u, uint32_t preferredHz = 0u) noexcept {
    if (maximumFramesPerSecond == 0u || maximumFramesPerSecond > kIosMaxSupportedRefreshRateHz) {
        return Error{ErrorCode::InvalidArgument, "iOS.DisplayMetrics",
                     "iOS maximumFramesPerSecond must be in [1, 240]"};
    }
    IosProMotionMetrics metrics{};
    metrics.maximumFramesPerSecond = maximumFramesPerSecond;
    metrics.isProMotion = (maximumFramesPerSecond > kIosStandardRefreshRateHz);
    metrics.lowPowerMode = lowPowerMode;
    metrics.preferredMaxHz = (preferredMaxHz == 0u) ? maximumFramesPerSecond : preferredMaxHz;
    metrics.preferredMinHz =
        (preferredMinHz == 0u)
            ? (metrics.preferredMaxHz >= 30u ? 30u : metrics.preferredMaxHz)
            : preferredMinHz;
    metrics.preferredHz = (preferredHz == 0u) ? metrics.preferredMaxHz : preferredHz;
    return ValidateIosProMotionMetrics(metrics);
}

// Converts UIKit logical bounds (points), UIScreen.nativeScale, and UIWindow/UIView safeAreaInsets
// (points) into a validated PAL DisplayMetricsSnapshot candidate (fail-closed on NaN/Inf/negative/
// zero/overflow/out-of-bounds insets).
[[nodiscard]] inline Result<pal::DisplayMetricsSnapshot> BuildIosDisplayMetricsSnapshot(
    double pointsWidth, double pointsHeight, float nativeScale,
    const pal::DisplaySafeAreaInsets& safeAreaPoints = {}, uint32_t displayId = 0u,
    pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown,
    uint32_t explicitPhysicalWidth = 0u, uint32_t explicitPhysicalHeight = 0u) noexcept {
    if (!isfinite(pointsWidth) || !isfinite(pointsHeight) || pointsWidth <= 0.0 || pointsHeight <= 0.0) {
        return Error{ErrorCode::InvalidArgument, "iOS.DisplayMetrics",
                     "UIKit view bounds in points must be finite and positive"};
    }
    if (!isfinite(nativeScale) || nativeScale <= 0.0f) {
        return Error{ErrorCode::InvalidArgument, "iOS.DisplayMetrics",
                     "UIScreen.nativeScale must be finite and positive"};
    }
    const bool hasExplicitPhysW = explicitPhysicalWidth > 0u;
    const bool hasExplicitPhysH = explicitPhysicalHeight > 0u;
    if (hasExplicitPhysW != hasExplicitPhysH) {
        return Error{ErrorCode::InvalidArgument, "iOS.DisplayMetrics",
                     "partial explicit physical drawable dimensions"};
    }

    const double logicalWDouble = floor(pointsWidth + 0.5);
    const double logicalHDouble = floor(pointsHeight + 0.5);
    if (!isfinite(logicalWDouble) || !isfinite(logicalHDouble) ||
        logicalWDouble > static_cast<double>(UINT32_MAX) ||
        logicalHDouble > static_cast<double>(UINT32_MAX)) {
        return Error{ErrorCode::Overflow, "iOS.DisplayMetrics",
                     "UIKit logical bounds overflow uint32"};
    }

    uint32_t physW = explicitPhysicalWidth;
    uint32_t physH = explicitPhysicalHeight;
    if (!hasExplicitPhysW) {
        const double physWDouble = floor(pointsWidth * static_cast<double>(nativeScale) + 0.5);
        const double physHDouble = floor(pointsHeight * static_cast<double>(nativeScale) + 0.5);
        if (!isfinite(physWDouble) || !isfinite(physHDouble) ||
            physWDouble > static_cast<double>(UINT32_MAX) ||
            physHDouble > static_cast<double>(UINT32_MAX)) {
            return Error{ErrorCode::Overflow, "iOS.DisplayMetrics",
                         "CAMetalLayer drawable dimensions overflow uint32"};
        }
        physW = physWDouble < 1.0 ? 1u : static_cast<uint32_t>(physWDouble);
        physH = physHDouble < 1.0 ? 1u : static_cast<uint32_t>(physHDouble);
    }

    pal::DisplayMetricsSnapshot candidate{};
    candidate.logicalWidth = logicalWDouble < 1.0 ? 1u : static_cast<uint32_t>(logicalWDouble);
    candidate.logicalHeight = logicalHDouble < 1.0 ? 1u : static_cast<uint32_t>(logicalHDouble);
    candidate.physicalWidth = physW;
    candidate.physicalHeight = physH;
    candidate.dpiScale = nativeScale;
    candidate.safeArea = safeAreaPoints;
    candidate.displayId = displayId;
    if (orientation == pal::DisplayOrientation::Unknown) {
        candidate.orientation = candidate.logicalWidth >= candidate.logicalHeight
                                    ? pal::DisplayOrientation::LandscapeLeft
                                    : pal::DisplayOrientation::Portrait;
    } else {
        candidate.orientation = orientation;
    }
    return pal::ValidateDisplayMetrics(candidate);
}

// Converts drawable pixel dimensions + UIScreen.nativeScale + logical safe-area insets (points)
// into a validated PAL DisplayMetricsSnapshot candidate.
[[nodiscard]] inline Result<pal::DisplayMetricsSnapshot> BuildIosDisplayMetricsFromPixels(
    uint32_t physicalWidth, uint32_t physicalHeight, float nativeScale,
    const pal::DisplaySafeAreaInsets& safeAreaPoints = {}, uint32_t displayId = 0u,
    pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown) noexcept {
    if (physicalWidth == 0u || physicalHeight == 0u) {
        return Error{ErrorCode::InvalidArgument, "iOS.DisplayMetrics",
                     "iOS drawable pixel dimensions must be positive"};
    }
    if (!isfinite(nativeScale) || nativeScale <= 0.0f) {
        return Error{ErrorCode::InvalidArgument, "iOS.DisplayMetrics",
                     "UIScreen.nativeScale must be finite and positive"};
    }
    const double pointsW = static_cast<double>(physicalWidth) / static_cast<double>(nativeScale);
    const double pointsH = static_cast<double>(physicalHeight) / static_cast<double>(nativeScale);
    return BuildIosDisplayMetricsSnapshot(pointsW, pointsH, nativeScale, safeAreaPoints, displayId,
                                          orientation, physicalWidth, physicalHeight);
}

// Scales logical UIKit safe-area insets (points) into CAMetalLayer drawable pixels.
[[nodiscard]] inline pal::DisplaySafeAreaInsets ScaleSafeAreaToDrawablePixels(
    const pal::DisplayMetricsSnapshot& snapshot) noexcept {
    const float scale = (isfinite(snapshot.dpiScale) && snapshot.dpiScale > 0.0f) ? snapshot.dpiScale : 1.0f;
    return {
        snapshot.safeArea.top * scale,
        snapshot.safeArea.bottom * scale,
        snapshot.safeArea.left * scale,
        snapshot.safeArea.right * scale,
    };
}

// ---------------------------------------------------------------------------
// CHHapticEngine / GCController.haptics dual-motor rumble sink contract
// ---------------------------------------------------------------------------

enum class IosHapticsBackendKind : uint8_t {
    None = 0u,
    CoreHapticsDevice = 1u,
    GameControllerDualMotor = 2u,
};

enum class IosHapticsSinkStatus : uint32_t {
    Ok = 0u,
    EngineNotRunning = 1u,
    ControllerDisconnected = 2u,
    AudioSessionInterrupted = 3u,
    HardwareError = 4u,
};

// Clamps normalized CHHapticEngine / GCController.haptics motor intensity to [0.0f, 1.0f].
// Non-finite or non-positive inputs safely clamp to 0.0f.
[[nodiscard]] inline float ClampIosHapticsIntensity(float value) noexcept {
    if (!isfinite(value) || value <= 0.0f) {
        return 0.0f;
    }
    if (value >= 1.0f) {
        return 1.0f;
    }
    return value;
}

// Clamps rumble duration to [0, pal::kMaxHapticsDurationMs] (5000 ms).
[[nodiscard]] constexpr uint32_t ClampIosHapticsDurationMs(uint32_t durationMs) noexcept {
    return durationMs > pal::kMaxHapticsDurationMs ? pal::kMaxHapticsDurationMs : durationMs;
}

// Portable dual-motor dispatch command consumed by CHHapticEngine / GCController.haptics.
// lowFreqIntensity -> GCHapticsLocalityLeftHandle (continuous intensity)
// highFreqIntensity / highFreqSharpness -> GCHapticsLocalityRightHandle (intensity + sharpness)
struct IosDualMotorCommand {
    uint32_t slotIndex = 0u;
    uint64_t deviceGeneration = 0u;
    float lowFreqIntensity = 0.0f;
    float highFreqIntensity = 0.0f;
    float highFreqSharpness = 0.0f;
    uint32_t durationMs = 0u;
    bool stopMotors = true;

    [[nodiscard]] constexpr bool IsActive() const noexcept {
        return !stopMotors && (lowFreqIntensity > 0.0f || highFreqIntensity > 0.0f);
    }

    [[nodiscard]] constexpr bool operator==(const IosDualMotorCommand&) const noexcept = default;
};

using IosHapticsDispatchFn = IosHapticsSinkStatus (*)(void* userContext,
                                                      const IosDualMotorCommand& command) noexcept;
using IosHapticsStopAllFn = void (*)(void* userContext) noexcept;

// Portable, zero-STL, zero-ObjC++ IHapticsSink bridging PAL motor updates into iOS
// CHHapticEngine / GCController.haptics (or deterministic test callbacks on Windows).
class IosCoreHapticsSink final : public pal::IHapticsSink {
public:
    IosCoreHapticsSink() noexcept = default;
    ~IosCoreHapticsSink() override { Shutdown(); }

    IosCoreHapticsSink(const IosCoreHapticsSink&) = delete;
    IosCoreHapticsSink& operator=(const IosCoreHapticsSink&) = delete;

    void SetBackend(IosHapticsDispatchFn dispatchFn, IosHapticsStopAllFn stopAllFn = nullptr,
                    void* userContext = nullptr,
                    IosHapticsBackendKind kind = IosHapticsBackendKind::GameControllerDualMotor) noexcept {
        Shutdown();
        m_dispatchFn = dispatchFn;
        m_stopAllFn = stopAllFn;
        m_userContext = userContext;
        m_backendKind = (dispatchFn != nullptr) ? kind : IosHapticsBackendKind::None;
    }

    // Stores clamped pulse duration (ms <= 5000) for the next active ApplyMotorState call on slotIndex.
    void SetPendingDurationMs(uint32_t slotIndex, uint32_t durationMs) noexcept {
        if (slotIndex >= pal::kMaxGamepadSlots) {
            return;
        }
        m_pendingDurationMs[slotIndex] = ClampIosHapticsDurationMs(durationMs);
    }

    void ApplyMotorState(uint32_t slotIndex, uint64_t deviceGeneration,
                         pal::HapticsMotorState motors) override {
        if (slotIndex >= pal::kMaxGamepadSlots) {
            ++m_rejectedSlotCount;
            return;
        }
        const float low = ClampIosHapticsIntensity(motors.lowFreqMotor);
        const float high = ClampIosHapticsIntensity(motors.highFreqMotor);
        const bool active = (low > 0.0f || high > 0.0f);

        IosDualMotorCommand cmd{};
        cmd.slotIndex = slotIndex;
        cmd.deviceGeneration = deviceGeneration;
        cmd.lowFreqIntensity = low;
        cmd.highFreqIntensity = high;
        // High-frequency motor maps sharpness cleanly to [0.5, 1.0] when active for tactile crisping.
        cmd.highFreqSharpness = high > 0.0f ? ClampIosHapticsIntensity(0.5f + 0.5f * high) : 0.0f;
        cmd.durationMs = active ? ClampIosHapticsDurationMs(m_pendingDurationMs[slotIndex]) : 0u;
        cmd.stopMotors = !active;
        if (!active) {
            m_pendingDurationMs[slotIndex] = 0u;
        }

        m_lastCommand[slotIndex] = cmd;
        m_lastGeneration[slotIndex] = deviceGeneration;
        ++m_applyCount;
        if (cmd.stopMotors) {
            ++m_zeroWriteCount;
        }

        if (m_dispatchFn == nullptr) {
            m_lastStatus[slotIndex] = IosHapticsSinkStatus::Ok;
            return;
        }

        const IosHapticsSinkStatus status = m_dispatchFn(m_userContext, cmd);
        m_lastStatus[slotIndex] = status;
        if (status == IosHapticsSinkStatus::ControllerDisconnected) {
            m_slotDisconnected[slotIndex] = true;
            ++m_disconnectErrorCount;
        } else if (status == IosHapticsSinkStatus::AudioSessionInterrupted ||
                   status == IosHapticsSinkStatus::EngineNotRunning) {
            m_engineResetRequired = true;
            ++m_interruptionErrorCount;
        }
    }

    // Zeroes any active motors, invokes optional stop-all hook, and detaches backend cleanly.
    void Shutdown() noexcept {
        if (m_dispatchFn != nullptr) {
            for (uint32_t slot = 0u; slot < pal::kMaxGamepadSlots; ++slot) {
                if (m_lastCommand[slot].IsActive()) {
                    IosDualMotorCommand zero{};
                    zero.slotIndex = slot;
                    zero.deviceGeneration = m_lastGeneration[slot];
                    zero.stopMotors = true;
                    (void)m_dispatchFn(m_userContext, zero);
                    m_lastCommand[slot] = zero;
                    ++m_applyCount;
                    ++m_zeroWriteCount;
                }
                m_pendingDurationMs[slot] = 0u;
            }
        } else {
            for (uint32_t slot = 0u; slot < pal::kMaxGamepadSlots; ++slot) {
                m_pendingDurationMs[slot] = 0u;
            }
        }
        if (m_stopAllFn != nullptr) {
            m_stopAllFn(m_userContext);
            ++m_stopAllCount;
        }
        m_dispatchFn = nullptr;
        m_stopAllFn = nullptr;
        m_userContext = nullptr;
        m_backendKind = IosHapticsBackendKind::None;
    }

    [[nodiscard]] bool IsAvailable() const noexcept { return m_dispatchFn != nullptr; }
    [[nodiscard]] IosHapticsBackendKind BackendKind() const noexcept { return m_backendKind; }
    [[nodiscard]] uint64_t ApplyCount() const noexcept { return m_applyCount; }
    [[nodiscard]] uint64_t ZeroWriteCount() const noexcept { return m_zeroWriteCount; }
    [[nodiscard]] uint64_t StopAllCount() const noexcept { return m_stopAllCount; }
    [[nodiscard]] uint64_t DisconnectErrorCount() const noexcept { return m_disconnectErrorCount; }
    [[nodiscard]] uint64_t InterruptionErrorCount() const noexcept { return m_interruptionErrorCount; }
    [[nodiscard]] uint64_t RejectedSlotCount() const noexcept { return m_rejectedSlotCount; }

    [[nodiscard]] IosDualMotorCommand LastCommand(uint32_t slotIndex) const noexcept {
        return slotIndex < pal::kMaxGamepadSlots ? m_lastCommand[slotIndex] : IosDualMotorCommand{};
    }
    [[nodiscard]] uint64_t LastGeneration(uint32_t slotIndex) const noexcept {
        return slotIndex < pal::kMaxGamepadSlots ? m_lastGeneration[slotIndex] : 0u;
    }
    [[nodiscard]] IosHapticsSinkStatus LastStatus(uint32_t slotIndex) const noexcept {
        return slotIndex < pal::kMaxGamepadSlots ? m_lastStatus[slotIndex] : IosHapticsSinkStatus::Ok;
    }
    [[nodiscard]] bool ConsumeSlotDisconnectedSignal(uint32_t slotIndex) noexcept {
        if (slotIndex >= pal::kMaxGamepadSlots) {
            return false;
        }
        const bool flagged = m_slotDisconnected[slotIndex];
        m_slotDisconnected[slotIndex] = false;
        return flagged;
    }
    [[nodiscard]] bool ConsumeEngineResetSignal() noexcept {
        const bool flagged = m_engineResetRequired;
        m_engineResetRequired = false;
        return flagged;
    }

private:
    IosHapticsDispatchFn m_dispatchFn = nullptr;
    IosHapticsStopAllFn m_stopAllFn = nullptr;
    void* m_userContext = nullptr;
    IosHapticsBackendKind m_backendKind = IosHapticsBackendKind::None;
    FixedArray<IosDualMotorCommand, pal::kMaxGamepadSlots> m_lastCommand{};
    FixedArray<uint64_t, pal::kMaxGamepadSlots> m_lastGeneration{};
    FixedArray<IosHapticsSinkStatus, pal::kMaxGamepadSlots> m_lastStatus{};
    FixedArray<uint32_t, pal::kMaxGamepadSlots> m_pendingDurationMs{};
    FixedArray<bool, pal::kMaxGamepadSlots> m_slotDisconnected{};
    bool m_engineResetRequired = false;
    uint64_t m_applyCount = 0u;
    uint64_t m_zeroWriteCount = 0u;
    uint64_t m_stopAllCount = 0u;
    uint64_t m_disconnectErrorCount = 0u;
    uint64_t m_interruptionErrorCount = 0u;
    uint64_t m_rejectedSlotCount = 0u;
};

struct IosDisplayHapticsDiagnostics {
    float dpiScale = 1.0f;
    uint64_t metricsGeneration = 0u;
    uint32_t logicalWidth = 0u;
    uint32_t logicalHeight = 0u;
    uint32_t physicalWidth = 0u;
    uint32_t physicalHeight = 0u;
    pal::DisplaySafeAreaInsets safeArea{};
    pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown;
    IosProMotionMetrics proMotion{};
    bool hapticsMuted = false;
    uint32_t hapticsMuteReasons = 0u;
    bool resignedActive = false;
    bool inBackground = false;
    bool audioSessionInterrupted = false;
    uint32_t connectedGamepads = 0u;
    uint32_t activeRumbles = 0u;
    uint64_t pulsesAccepted = 0u;
    uint64_t pulsesClamped = 0u;
    uint64_t pulsesCanceledByMute = 0u;
    uint64_t pulsesCanceledByDisconnect = 0u;
    bool shutDown = false;
};

static_assert(std::is_trivially_destructible_v<IosProMotionMetrics>,
              "IosProMotionMetrics must hold zero heap allocations");
static_assert(std::is_trivially_destructible_v<IosDualMotorCommand>,
              "IosDualMotorCommand must hold zero heap allocations");
static_assert(std::is_trivially_destructible_v<IosDisplayHapticsDiagnostics>,
              "IosDisplayHapticsDiagnostics must hold zero heap allocations");

// Main-thread iOS/Metal host coordinator bridging UIKit/Metal display transitions (nativeScale,
// safeAreaInsets, ProMotion, orientation) and iOS lifecycle / CoreHaptics / GCController events
// into Wave 11 PAL DisplayMetricsTransaction and PalHapticsController.
class IosDisplayHapticsBridge {
public:
    explicit IosDisplayHapticsBridge(pal::IHapticsSink* sink = nullptr) noexcept : m_haptics(sink) {}
    explicit IosDisplayHapticsBridge(IosCoreHapticsSink* sink) noexcept
        : m_haptics(sink), m_iosSink(sink) {}

    void SetHapticsSink(pal::IHapticsSink* sink) noexcept {
        m_iosSink = nullptr;
        m_haptics.SetSink(sink);
    }

    void SetIosHapticsSink(IosCoreHapticsSink* sink) noexcept {
        m_iosSink = sink;
        m_haptics.SetSink(sink);
    }

    // --- DisplayMetricsTransaction + ProMotion bridge ---

    [[nodiscard]] Result<uint64_t> StageDisplayMetrics(
        const pal::DisplayMetricsSnapshot& candidate) noexcept {
        return StageDisplayMetrics(candidate, m_committedProMotion);
    }

    [[nodiscard]] Result<uint64_t> StageDisplayMetrics(
        const pal::DisplayMetricsSnapshot& candidate, const IosProMotionMetrics& proMotion) noexcept {
        const Result<IosProMotionMetrics> validPro = ValidateIosProMotionMetrics(proMotion);
        if (!validPro) {
            return validPro.GetError();
        }
        const size_t idx = m_displayTx.StagedCount();
        const Result<uint64_t> staged = m_displayTx.StageDisplayMetrics(candidate);
        if (!staged) {
            return staged.GetError();
        }
        if (idx < pal::kMaxStagedDisplayMetrics) {
            m_stagedProMotion[idx] = validPro.Value();
        }
        return staged;
    }

    [[nodiscard]] Result<uint64_t> StageIosDisplayMetrics(
        double pointsWidth, double pointsHeight, float nativeScale,
        const pal::DisplaySafeAreaInsets& safeAreaPoints = {},
        const IosProMotionMetrics& proMotion = {}, uint32_t displayId = 0u,
        pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown,
        uint32_t explicitPhysicalWidth = 0u, uint32_t explicitPhysicalHeight = 0u) noexcept {
        const Result<IosProMotionMetrics> validPro = ValidateIosProMotionMetrics(proMotion);
        if (!validPro) {
            return validPro.GetError();
        }
        const Result<pal::DisplayMetricsSnapshot> built = BuildIosDisplayMetricsSnapshot(
            pointsWidth, pointsHeight, nativeScale, safeAreaPoints, displayId, orientation,
            explicitPhysicalWidth, explicitPhysicalHeight);
        if (!built) {
            return built.GetError();
        }
        return StageDisplayMetrics(built.Value(), validPro.Value());
    }

    // Stages an update changing only logical safe-area insets (Dynamic Island / Home Indicator)
    // against the active committed viewport.
    [[nodiscard]] Result<uint64_t> StageSafeAreaUpdate(
        const pal::DisplaySafeAreaInsets& safeAreaPoints) noexcept {
        if (!m_displayTx.HasCommittedDisplayMetrics()) {
            return Error{ErrorCode::InvalidState, "iOS.DisplayMetrics",
                         "cannot stage safe-area update before initial display metrics commit"};
        }
        pal::DisplayMetricsSnapshot next = m_displayTx.CommittedDisplayMetrics();
        next.safeArea = safeAreaPoints;
        next.metricsGeneration = 0u;
        return StageDisplayMetrics(next, m_committedProMotion);
    }

    // Stages an update changing only ProMotion refresh-rate metrics against the committed viewport.
    [[nodiscard]] Result<uint64_t> StageProMotionUpdate(const IosProMotionMetrics& proMotion) noexcept {
        if (!m_displayTx.HasCommittedDisplayMetrics()) {
            return Error{ErrorCode::InvalidState, "iOS.DisplayMetrics",
                         "cannot stage ProMotion update before initial display metrics commit"};
        }
        pal::DisplayMetricsSnapshot next = m_displayTx.CommittedDisplayMetrics();
        next.metricsGeneration = 0u;
        return StageDisplayMetrics(next, proMotion);
    }

    [[nodiscard]] Result<pal::DisplayMetricsSnapshot> CommitDisplayMetrics() noexcept {
        const size_t count = m_displayTx.StagedCount();
        if (count == 0u) {
            return m_displayTx.CommitDisplayMetrics();
        }
        const IosProMotionMetrics latestPro = m_stagedProMotion[count - 1u];
        const Result<pal::DisplayMetricsSnapshot> committed = m_displayTx.CommitDisplayMetrics();
        if (!committed) {
            return committed.GetError();
        }
        for (size_t i = 0u; i < count && i < pal::kMaxStagedDisplayMetrics; ++i) {
            m_stagedProMotion[i] = {};
        }
        m_committedProMotion = latestPro;
        return committed;
    }

    [[nodiscard]] Result<pal::DisplayMetricsSnapshot> CommitNextDisplayMetrics() noexcept {
        const size_t count = m_displayTx.StagedCount();
        if (count == 0u) {
            return m_displayTx.CommitNextDisplayMetrics();
        }
        const IosProMotionMetrics headPro = m_stagedProMotion[0u];
        const Result<pal::DisplayMetricsSnapshot> committed = m_displayTx.CommitNextDisplayMetrics();
        if (!committed) {
            return committed.GetError();
        }
        for (size_t i = 1u; i < count && i < pal::kMaxStagedDisplayMetrics; ++i) {
            m_stagedProMotion[i - 1u] = m_stagedProMotion[i];
        }
        if (count <= pal::kMaxStagedDisplayMetrics) {
            m_stagedProMotion[count - 1u] = {};
        }
        m_committedProMotion = headPro;
        return committed;
    }

    bool RollbackDisplayMetrics() noexcept {
        const size_t count = m_displayTx.StagedCount();
        const bool rolledBack = m_displayTx.RollbackDisplayMetrics();
        for (size_t i = 0u; i < count && i < pal::kMaxStagedDisplayMetrics; ++i) {
            m_stagedProMotion[i] = {};
        }
        return rolledBack;
    }

    // Atomic stage -> applyFn(pending) -> commit (or automatic rollback on apply failure).
    template <class ApplyFn>
    [[nodiscard]] Result<pal::DisplayMetricsSnapshot> ApplyAndCommitDisplayMetrics(
        const pal::DisplayMetricsSnapshot& candidate, const IosProMotionMetrics& proMotion,
        ApplyFn&& applyFn) noexcept {
        const Result<uint64_t> staged = StageDisplayMetrics(candidate, proMotion);
        if (!staged) {
            return staged.GetError();
        }
        const pal::DisplayMetricsSnapshot* pending = m_displayTx.PendingDisplayMetrics();
        if (pending == nullptr) {
            (void)RollbackDisplayMetrics();
            return Error{ErrorCode::InvalidState, "iOS.DisplayMetrics",
                         "missing pending display metrics after stage"};
        }
        const Result<void> applied = applyFn(*pending);
        if (!applied) {
            (void)RollbackDisplayMetrics();
            return applied.GetError();
        }
        return CommitDisplayMetrics();
    }

    template <class ApplyFn>
    [[nodiscard]] Result<pal::DisplayMetricsSnapshot> ApplyAndCommitDisplayMetrics(
        const pal::DisplayMetricsSnapshot& candidate, ApplyFn&& applyFn) noexcept {
        return ApplyAndCommitDisplayMetrics(candidate, m_committedProMotion,
                                            static_cast<ApplyFn&&>(applyFn));
    }

    [[nodiscard]] bool HasStagedDisplayMetrics() const noexcept {
        return m_displayTx.HasStagedDisplayMetrics();
    }
    [[nodiscard]] size_t StagedDisplayMetricsCount() const noexcept { return m_displayTx.StagedCount(); }
    [[nodiscard]] const pal::DisplayMetricsSnapshot* PendingDisplayMetrics() const noexcept {
        return m_displayTx.PendingDisplayMetrics();
    }
    [[nodiscard]] const IosProMotionMetrics* PendingProMotion() const noexcept {
        const size_t count = m_displayTx.StagedCount();
        return count > 0u ? &m_stagedProMotion[count - 1u] : nullptr;
    }
    [[nodiscard]] bool HasCommittedDisplayMetrics() const noexcept {
        return m_displayTx.HasCommittedDisplayMetrics();
    }
    [[nodiscard]] const pal::DisplayMetricsSnapshot& CommittedDisplayMetrics() const noexcept {
        return m_displayTx.CommittedDisplayMetrics();
    }
    [[nodiscard]] uint64_t MetricsGeneration() const noexcept { return m_displayTx.MetricsGeneration(); }
    [[nodiscard]] float ActiveDpiScale() const noexcept {
        return m_displayTx.HasCommittedDisplayMetrics() ? m_displayTx.CommittedDisplayMetrics().dpiScale
                                                        : kIosDefaultNativeScale;
    }
    [[nodiscard]] pal::DisplaySafeAreaInsets ActiveSafeArea() const noexcept {
        return m_displayTx.HasCommittedDisplayMetrics() ? m_displayTx.CommittedDisplayMetrics().safeArea
                                                        : pal::DisplaySafeAreaInsets{};
    }
    [[nodiscard]] const IosProMotionMetrics& ActiveProMotion() const noexcept {
        return m_committedProMotion;
    }
    [[nodiscard]] uint32_t ActiveRefreshRateHz() const noexcept {
        return m_committedProMotion.EffectivePreferredHz();
    }
    [[nodiscard]] const pal::DisplayMetricsTransactionStats& DisplayStats() const noexcept {
        return m_displayTx.Stats();
    }
    [[nodiscard]] const pal::DisplayMetricsTransaction& DisplayTransaction() const noexcept {
        return m_displayTx;
    }

    // --- PalHapticsController & mandatory iOS auto-mute lifecycle bridge ---

    [[nodiscard]] Result<uint64_t> ConnectGamepad(uint32_t slotIndex, uint64_t hostDeviceId = 0u,
                                                  bool hapticsSupported = true) noexcept {
        if (m_shutDown) {
            return Error{ErrorCode::InvalidState, "iOS.Haptics", "iOS haptics bridge is shut down"};
        }
        return m_haptics.ConnectGamepad(slotIndex, hostDeviceId, hapticsSupported);
    }

    [[nodiscard]] Result<uint64_t> OnControllerConnected(uint32_t slotIndex, uint64_t hostDeviceId = 0u,
                                                         bool hapticsSupported = true) noexcept {
        return ConnectGamepad(slotIndex, hostDeviceId, hapticsSupported);
    }

    [[nodiscard]] Result<uint64_t> DisconnectGamepad(uint32_t slotIndex) noexcept {
        return m_haptics.DisconnectGamepad(slotIndex);
    }

    // Mandatory auto-mute hook for GCControllerDidDisconnectNotification (cancels slot rumble & bumps gen).
    [[nodiscard]] Result<uint64_t> OnControllerDisconnected(uint32_t slotIndex) noexcept {
        return m_haptics.DisconnectGamepad(slotIndex);
    }

    [[nodiscard]] Result<void> RequestPulse(const pal::HapticsPulseRequest& request) noexcept {
        if (m_shutDown) {
            return Error{ErrorCode::InvalidState, "iOS.Haptics", "iOS haptics bridge is shut down"};
        }
        if (m_iosSink != nullptr && request.slotIndex < pal::kMaxGamepadSlots) {
            m_iosSink->SetPendingDurationMs(request.slotIndex, request.durationMs);
        }
        const Result<void> result = m_haptics.RequestPulse(request);
        if (!result && m_iosSink != nullptr && request.slotIndex < pal::kMaxGamepadSlots) {
            const pal::GamepadSlotState* slot = m_haptics.Slot(request.slotIndex);
            if (slot == nullptr || !slot->IsRumbleActive()) {
                m_iosSink->SetPendingDurationMs(request.slotIndex, 0u);
            }
        }
        return result;
    }

    [[nodiscard]] Result<void> CancelSlot(uint32_t slotIndex) noexcept {
        return m_haptics.CancelSlot(slotIndex);
    }

    void CancelAllHaptics() noexcept { m_haptics.CancelAll(); }

    [[nodiscard]] Result<void> TickHaptics(double unscaledDtSeconds) noexcept {
        return m_haptics.Tick(unscaledDtSeconds);
    }

    // Reconciles hardware disconnect / audio-interruption signals reported by IosCoreHapticsSink.
    void ReconcileSinkSignals(IosCoreHapticsSink& sink) noexcept {
        for (uint32_t slot = 0u; slot < pal::kMaxGamepadSlots; ++slot) {
            if (sink.ConsumeSlotDisconnectedSignal(slot)) {
                (void)OnControllerDisconnected(slot);
            }
        }
        if (sink.ConsumeEngineResetSignal()) {
            m_haptics.CancelAll();
        }
    }

    // Mandatory auto-mute hook for sceneWillResignActive / UIApplicationWillResignActiveNotification.
    void OnWillResignActive() noexcept {
        if (m_shutDown) {
            return;
        }
        m_resignedActive = true;
        SyncHapticsMuteState();
    }

    // sceneDidBecomeActive / UIApplicationDidBecomeActiveNotification.
    void OnDidBecomeActive() noexcept {
        if (m_shutDown) {
            return;
        }
        m_resignedActive = false;
        SyncHapticsMuteState();
    }

    // Mandatory auto-mute hook for sceneDidEnterBackground / UIApplicationDidEnterBackgroundNotification.
    void OnDidEnterBackground() noexcept {
        if (m_shutDown) {
            return;
        }
        m_inBackground = true;
        SyncHapticsMuteState();
    }

    // sceneWillEnterForeground / UIApplicationWillEnterForegroundNotification.
    void OnWillEnterForeground() noexcept {
        if (m_shutDown) {
            return;
        }
        m_inBackground = false;
        SyncHapticsMuteState();
    }

    // Mandatory auto-mute hook for AVAudioSessionInterruptionNotification (Began -> true, Ended -> false).
    void OnAudioSessionInterrupted(bool interrupted = true) noexcept {
        if (m_shutDown) {
            return;
        }
        m_audioSessionInterrupted = interrupted;
        SyncHapticsMuteState();
    }

    void OnAudioSessionInterruptionEnded() noexcept { OnAudioSessionInterrupted(false); }

    void OnPaused(bool paused) noexcept {
        if (m_shutDown) {
            return;
        }
        m_paused = paused;
        SyncHapticsMuteState();
    }

    void OnOccluded(bool occluded) noexcept {
        if (m_shutDown) {
            return;
        }
        m_occluded = occluded;
        SyncHapticsMuteState();
    }

    void SyncLifecycle(bool active, bool inBackground, bool audioInterrupted, bool paused,
                       bool occluded) noexcept {
        if (m_shutDown) {
            return;
        }
        m_resignedActive = !active;
        m_inBackground = inBackground;
        m_audioSessionInterrupted = audioInterrupted;
        m_paused = paused;
        m_occluded = occluded;
        SyncHapticsMuteState();
    }

    // Mandatory idempotent shutdown: immediately mutes haptics across all reasons, zeroes active
    // motors, disconnects all gamepad slots, and latches fail-closed against late requests.
    void Shutdown() noexcept {
        m_shutDown = true;
        m_resignedActive = true;
        m_inBackground = true;
        m_audioSessionInterrupted = true;
        m_paused = true;
        m_occluded = true;
        m_haptics.SyncSuspendState(true, true, true, true);
        m_haptics.CancelAll();
        for (uint32_t slot = 0u; slot < pal::kMaxGamepadSlots; ++slot) {
            (void)m_haptics.DisconnectGamepad(slot);
        }
    }

    [[nodiscard]] bool IsShutDown() const noexcept { return m_shutDown; }
    [[nodiscard]] bool IsHapticsMuted() const noexcept { return m_haptics.IsMuted(); }
    [[nodiscard]] uint32_t ActiveHapticsMuteReasons() const noexcept {
        return m_haptics.ActiveMuteReasons();
    }
    [[nodiscard]] bool HasHapticsMuteReason(pal::HapticsMuteReason reason) const noexcept {
        return m_haptics.HasMuteReason(reason);
    }
    [[nodiscard]] bool IsResignedActive() const noexcept { return m_resignedActive; }
    [[nodiscard]] bool IsInBackground() const noexcept { return m_inBackground; }
    [[nodiscard]] bool IsAudioSessionInterrupted() const noexcept { return m_audioSessionInterrupted; }
    [[nodiscard]] const pal::PalHapticsController& Haptics() const noexcept { return m_haptics; }

    [[nodiscard]] IosDisplayHapticsDiagnostics SnapshotDiagnostics() const noexcept {
        IosDisplayHapticsDiagnostics diag{};
        if (m_displayTx.HasCommittedDisplayMetrics()) {
            const pal::DisplayMetricsSnapshot& c = m_displayTx.CommittedDisplayMetrics();
            diag.dpiScale = c.dpiScale;
            diag.metricsGeneration = c.metricsGeneration;
            diag.logicalWidth = c.logicalWidth;
            diag.logicalHeight = c.logicalHeight;
            diag.physicalWidth = c.physicalWidth;
            diag.physicalHeight = c.physicalHeight;
            diag.safeArea = c.safeArea;
            diag.orientation = c.orientation;
        } else {
            diag.dpiScale = kIosDefaultNativeScale;
            diag.metricsGeneration = m_displayTx.MetricsGeneration();
        }
        diag.proMotion = m_committedProMotion;
        diag.hapticsMuted = m_haptics.IsMuted();
        diag.hapticsMuteReasons = m_haptics.ActiveMuteReasons();
        diag.resignedActive = m_resignedActive;
        diag.inBackground = m_inBackground;
        diag.audioSessionInterrupted = m_audioSessionInterrupted;
        diag.connectedGamepads = m_haptics.ConnectedCount();
        diag.activeRumbles = m_haptics.ActiveRumbleCount();
        const pal::HapticsMetrics& hm = m_haptics.Metrics();
        diag.pulsesAccepted = hm.pulsesAccepted;
        diag.pulsesClamped = hm.pulsesClamped;
        diag.pulsesCanceledByMute = hm.pulsesCanceledByMute;
        diag.pulsesCanceledByDisconnect = hm.pulsesCanceledByDisconnect;
        diag.shutDown = m_shutDown;
        return diag;
    }

private:
    void SyncHapticsMuteState() noexcept {
        const bool focusLost = m_resignedActive || m_shutDown;
        const bool paused = m_paused || m_audioSessionInterrupted || m_shutDown;
        const bool occluded = m_occluded || m_shutDown;
        const bool background = m_inBackground || m_shutDown;
        m_haptics.SyncSuspendState(focusLost, paused, occluded, background);
    }

    pal::DisplayMetricsTransaction m_displayTx{};
    FixedArray<IosProMotionMetrics, pal::kMaxStagedDisplayMetrics> m_stagedProMotion{};
    IosProMotionMetrics m_committedProMotion{};
    pal::PalHapticsController m_haptics{};
    IosCoreHapticsSink* m_iosSink = nullptr;
    bool m_resignedActive = false;
    bool m_inBackground = false;
    bool m_audioSessionInterrupted = false;
    bool m_paused = false;
    bool m_occluded = false;
    bool m_shutDown = false;
};

// Formats compact zero-STL startup/runtime diagnostic line for iOS display metrics & haptics.
[[nodiscard]] inline size_t FormatIosDisplayHapticsDiagnostics(
    char* outBuf, size_t outCap, const IosDisplayHapticsDiagnostics& diag) noexcept {
    if (outBuf == nullptr || outCap == 0u) {
        return 0u;
    }
    const int n = snprintf(
        outBuf, outCap,
        "dpiScale=%.3f metricsGen=%llu logical=%ux%u physical=%ux%u refreshHz=%u/%u proMotion=%d "
        "hapticsMuted=%d muteMask=0x%x audioInt=%d gamepads=%u activeRumbles=%u pulses=%llu "
        "clamped=%llu muteCancels=%llu disconnectCancels=%llu",
        static_cast<double>(diag.dpiScale),
        static_cast<unsigned long long>(diag.metricsGeneration),
        static_cast<unsigned>(diag.logicalWidth),
        static_cast<unsigned>(diag.logicalHeight),
        static_cast<unsigned>(diag.physicalWidth),
        static_cast<unsigned>(diag.physicalHeight),
        static_cast<unsigned>(diag.proMotion.EffectivePreferredHz()),
        static_cast<unsigned>(diag.proMotion.maximumFramesPerSecond),
        diag.proMotion.isProMotion ? 1 : 0,
        diag.hapticsMuted ? 1 : 0,
        static_cast<unsigned>(diag.hapticsMuteReasons),
        diag.audioSessionInterrupted ? 1 : 0,
        static_cast<unsigned>(diag.connectedGamepads),
        static_cast<unsigned>(diag.activeRumbles),
        static_cast<unsigned long long>(diag.pulsesAccepted),
        static_cast<unsigned long long>(diag.pulsesClamped),
        static_cast<unsigned long long>(diag.pulsesCanceledByMute),
        static_cast<unsigned long long>(diag.pulsesCanceledByDisconnect));
    if (n <= 0) {
        outBuf[0] = '\0';
        return 0u;
    }
    return static_cast<size_t>(n) < outCap ? static_cast<size_t>(n) : (outCap - 1u);
}

} // namespace nova::ios_host
