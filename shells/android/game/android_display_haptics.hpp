#pragma once

// Wave 13 Android host bridge for Wave 11 PAL DisplayMetricsTransaction
// (density/DPI scale, display cutout / gesture navigation safe-area insets,
// orientation & foldable resize commit/rollback) and PalHapticsController
// (Android VibratorManager / InputDevice dual-motor rumble contract with
// mandatory auto-mute on OnPause, OnWindowFocusLost, OnStop,
// OnControllerDisconnected, and Shutdown).
//
// Strictly zero-STL (ADR-0012), zero-allocation on the hot path, and
// Windows/Linux/macOS host-portable without leaking <jni.h> or NDK headers.

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#include "display_metrics.hpp"
#include "haptics.hpp"
#include "sequence/error.hpp"

namespace nova::android_game {

static constexpr uint32_t kAndroidDefaultDpi = 160u;
static constexpr uint8_t kAndroidMaxVibratorAmplitude = 255u;
static constexpr int32_t kAndroidStatusOk = 0;
static constexpr int32_t kAndroidStatusDeviceDisconnected = -19; // -ENODEV
static constexpr int32_t kAndroidStatusUnsupported = -95;        // -EOPNOTSUPP

// Raw safe-area inset edges in physical display pixels (+Y down), matching
// Android DisplayCutout.getSafeInset*() and WindowInsets gesture/system bars.
struct AndroidSafeAreaInsetsPx {
    float top = 0.0f;
    float bottom = 0.0f;
    float left = 0.0f;
    float right = 0.0f;

    [[nodiscard]] constexpr bool operator==(const AndroidSafeAreaInsetsPx&) const noexcept = default;
};

// Android viewport + density + cutout/gesture safe-area + orientation/foldable descriptor.
struct AndroidDisplayConfig {
    uint32_t physicalWidth = 0u;
    uint32_t physicalHeight = 0u;
    float density = 1.0f;
    AndroidSafeAreaInsetsPx displayCutoutPx{};
    AndroidSafeAreaInsetsPx gestureNavInsetsPx{};
    pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown;
    uint32_t displayId = 0u;
    bool folded = false;
};

// Dual-motor vibration command matching Android VibratorManager / InputDevice
// VibrationEffect amplitude range [0, 255] (0 on both motors cancels active rumble).
struct AndroidVibratorCommand {
    uint8_t lowFreqAmplitude = 0u;
    uint8_t highFreqAmplitude = 0u;
    bool cancel = true;

    [[nodiscard]] constexpr bool operator==(const AndroidVibratorCommand&) const noexcept = default;
};

// Mockable platform dispatch callback for Android VibratorManager / InputDevice vibrators.
// Returns kAndroidStatusOk (0) on success, kAndroidStatusDeviceDisconnected (-19) if the
// controller disconnected during dispatch, or another negative status on failure.
using AndroidVibratorDispatchFn = int32_t (*)(void* userContext, uint32_t slotIndex,
                                              uint64_t deviceGeneration,
                                              const AndroidVibratorCommand* command) noexcept;

// Converts normalized motor intensity [0.0f, 1.0f] into Android VibrationEffect amplitude [0, 255].
// Non-finite or non-positive inputs safely clamp to 0; values >= 1.0f clamp to 255.
[[nodiscard]] inline uint8_t ConvertMotorIntensityToAndroidAmplitude(float value) noexcept {
    if (!isfinite(value) || value <= 0.0f) {
        return 0u;
    }
    if (value >= 1.0f) {
        return kAndroidMaxVibratorAmplitude;
    }
    const double scaled = static_cast<double>(value) * static_cast<double>(kAndroidMaxVibratorAmplitude);
    const double rounded = floor(scaled + 0.5);
    if (rounded <= 0.0) {
        return 0u;
    }
    if (rounded >= static_cast<double>(kAndroidMaxVibratorAmplitude)) {
        return kAndroidMaxVibratorAmplitude;
    }
    return static_cast<uint8_t>(rounded);
}

// Combines physical DisplayCutout and gesture navigation / system bar insets (px)
// into validated logical dp safe-area insets (max per edge, divided by density).
// Fails closed with ErrorCode::InvalidArgument on any NaN, +/-Inf, negative edge,
// or non-finite/non-positive density.
[[nodiscard]] Result<pal::DisplaySafeAreaInsets> CombineAndroidSafeAreaPxToLogical(
    const AndroidSafeAreaInsetsPx& displayCutoutPx,
    const AndroidSafeAreaInsetsPx& gestureNavInsetsPx,
    float density) noexcept;

// Converts Android physical viewport dimensions + finite positive density + logical safe-area
// insets into a validated PAL DisplayMetricsSnapshot candidate (fail-closed on invalid/overflow).
[[nodiscard]] Result<pal::DisplayMetricsSnapshot> BuildAndroidDisplayMetricsSnapshot(
    uint32_t physicalWidth, uint32_t physicalHeight, float density,
    const pal::DisplaySafeAreaInsets& logicalSafeArea = {}, uint32_t displayId = 0u,
    pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown) noexcept;

// Converts AndroidDisplayConfig (physical dimensions, density, cutout px, gesture nav px,
// orientation, displayId) into a validated PAL DisplayMetricsSnapshot candidate.
[[nodiscard]] Result<pal::DisplayMetricsSnapshot> BuildAndroidDisplayMetricsFromConfig(
    const AndroidDisplayConfig& config) noexcept;

// Mockable Android VibratorManager / InputDevice dual-motor IHapticsSink implementation.
// Tracks per-slot last applied amplitude command, zero/cancel writes, and disconnect errors
// without static JNI/NDK coupling so host contract tests execute natively on Windows/Linux/macOS.
class AndroidVibratorHapticsSink final : public pal::IHapticsSink {
public:
    AndroidVibratorHapticsSink() noexcept = default;
    ~AndroidVibratorHapticsSink() override { Shutdown(); }

    AndroidVibratorHapticsSink(const AndroidVibratorHapticsSink&) = delete;
    AndroidVibratorHapticsSink& operator=(const AndroidVibratorHapticsSink&) = delete;

    void SetBackend(AndroidVibratorDispatchFn fn, void* userContext = nullptr) noexcept;
    void SetBackendForTest(AndroidVibratorDispatchFn fn, void* userContext = nullptr) noexcept {
        SetBackend(fn, userContext);
    }

    // Cancels/zeroes any active motor state on all slots and detaches the backend callback.
    void Shutdown() noexcept;

    void ApplyMotorState(uint32_t slotIndex, uint64_t deviceGeneration, pal::HapticsMotorState motors) override;

    [[nodiscard]] bool IsAvailable() const noexcept { return m_dispatch != nullptr; }
    [[nodiscard]] uint64_t ApplyCount() const noexcept { return m_applyCount; }
    [[nodiscard]] uint64_t ZeroWriteCount() const noexcept { return m_zeroWriteCount; }
    [[nodiscard]] uint64_t DisconnectErrorCount() const noexcept { return m_disconnectErrorCount; }
    [[nodiscard]] AndroidVibratorCommand LastAppliedCommand(uint32_t slotIndex) const noexcept {
        return slotIndex < pal::kMaxGamepadSlots ? m_lastApplied[slotIndex] : AndroidVibratorCommand{};
    }
    [[nodiscard]] uint64_t LastAppliedGeneration(uint32_t slotIndex) const noexcept {
        return slotIndex < pal::kMaxGamepadSlots ? m_lastGeneration[slotIndex] : 0u;
    }
    [[nodiscard]] int32_t LastStatus(uint32_t slotIndex) const noexcept {
        return slotIndex < pal::kMaxGamepadSlots ? m_lastStatus[slotIndex] : kAndroidStatusOk;
    }
    [[nodiscard]] bool ConsumeSlotDisconnectedSignal(uint32_t slotIndex) noexcept;

private:
    AndroidVibratorDispatchFn m_dispatch = nullptr;
    void* m_userContext = nullptr;
    FixedArray<AndroidVibratorCommand, pal::kMaxGamepadSlots> m_lastApplied{};
    FixedArray<uint64_t, pal::kMaxGamepadSlots> m_lastGeneration{};
    FixedArray<int32_t, pal::kMaxGamepadSlots> m_lastStatus{};
    FixedArray<bool, pal::kMaxGamepadSlots> m_slotDisconnected{};
    uint64_t m_applyCount = 0u;
    uint64_t m_zeroWriteCount = 0u;
    uint64_t m_disconnectErrorCount = 0u;
};

struct AndroidDisplayHapticsDiagnostics {
    float density = 1.0f;
    uint64_t metricsGeneration = 0u;
    uint32_t logicalWidth = 0u;
    uint32_t logicalHeight = 0u;
    uint32_t physicalWidth = 0u;
    uint32_t physicalHeight = 0u;
    pal::DisplaySafeAreaInsets safeArea{};
    pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown;
    bool folded = false;
    bool hapticsMuted = false;
    uint32_t hapticsMuteReasons = 0u;
    uint32_t connectedControllers = 0u;
    uint32_t activeRumbles = 0u;
    uint64_t pulsesAccepted = 0u;
    uint64_t pulsesClamped = 0u;
    uint64_t pulsesCanceledByMute = 0u;
    uint64_t pulsesCanceledByDisconnect = 0u;
    bool shutDown = false;
};

// Owner-thread coordinator bridging Android Activity lifecycle, display density/cutout/
// foldable resize transactions, and VibratorManager/InputDevice dual-motor haptics to
// Wave 11 PAL DisplayMetricsTransaction and PalHapticsController.
class AndroidDisplayHapticsBridge {
public:
    explicit AndroidDisplayHapticsBridge(pal::IHapticsSink* sink = nullptr) noexcept : m_haptics(sink) {}

    void SetHapticsSink(pal::IHapticsSink* sink) noexcept { m_haptics.SetSink(sink); }

    // --- DisplayMetricsTransaction bridge ---

    [[nodiscard]] Result<uint64_t> StageDisplayMetrics(const pal::DisplayMetricsSnapshot& candidate) noexcept;

    [[nodiscard]] Result<uint64_t> StageAndroidMetrics(
        uint32_t physicalWidth, uint32_t physicalHeight, float density,
        const pal::DisplaySafeAreaInsets& logicalSafeArea = {}, uint32_t displayId = 0u,
        pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown) noexcept;

    // Bridges Android integer densityDpi (160 = mdpi / 1.0x) into DisplayMetricsTransaction.
    [[nodiscard]] Result<uint64_t> StageAndroidDpiMetrics(
        uint32_t physicalWidth, uint32_t physicalHeight, uint32_t densityDpi,
        const pal::DisplaySafeAreaInsets& logicalSafeArea = {}, uint32_t displayId = 0u,
        pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown) noexcept;

    // Bridges raw physical DisplayCutout + gesture navigation px insets into DisplayMetricsTransaction.
    [[nodiscard]] Result<uint64_t> StageAndroidPhysicalInsets(
        uint32_t physicalWidth, uint32_t physicalHeight, float density,
        const AndroidSafeAreaInsetsPx& displayCutoutPx,
        const AndroidSafeAreaInsetsPx& gestureNavInsetsPx = {}, uint32_t displayId = 0u,
        pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown,
        bool folded = false) noexcept;

    [[nodiscard]] Result<uint64_t> StageAndroidDisplayConfig(const AndroidDisplayConfig& config) noexcept;

    // Stages an update changing only logical safe-area insets against the committed viewport.
    [[nodiscard]] Result<uint64_t> StageSafeAreaUpdate(const pal::DisplaySafeAreaInsets& logicalSafeArea) noexcept;

    [[nodiscard]] Result<pal::DisplayMetricsSnapshot> CommitDisplayMetrics() noexcept;
    bool RollbackDisplayMetrics() noexcept;

    // Atomic stage -> applyFn(pending) -> commit (or automatic rollback on apply failure).
    template <class ApplyFn>
    [[nodiscard]] Result<pal::DisplayMetricsSnapshot> ApplyAndCommitDisplayMetrics(
        const pal::DisplayMetricsSnapshot& candidate, ApplyFn&& applyFn) noexcept {
        const Result<uint64_t> staged = StageDisplayMetrics(candidate);
        if (!staged) {
            return staged.GetError();
        }
        const pal::DisplayMetricsSnapshot* pending = m_displayTx.PendingDisplayMetrics();
        if (pending == nullptr) {
            (void)RollbackDisplayMetrics();
            return Error{ErrorCode::InvalidState, "Android.DisplayMetrics",
                         "missing pending display metrics after stage"};
        }
        const Result<void> applied = applyFn(*pending);
        if (!applied) {
            (void)RollbackDisplayMetrics();
            return applied.GetError();
        }
        return CommitDisplayMetrics();
    }

    [[nodiscard]] bool HasStagedDisplayMetrics() const noexcept { return m_displayTx.HasStagedDisplayMetrics(); }
    [[nodiscard]] size_t StagedDisplayMetricsCount() const noexcept { return m_displayTx.StagedCount(); }
    [[nodiscard]] const pal::DisplayMetricsSnapshot* PendingDisplayMetrics() const noexcept {
        return m_displayTx.PendingDisplayMetrics();
    }
    [[nodiscard]] bool HasCommittedDisplayMetrics() const noexcept { return m_displayTx.HasCommittedDisplayMetrics(); }
    [[nodiscard]] const pal::DisplayMetricsSnapshot& CommittedDisplayMetrics() const noexcept {
        return m_displayTx.CommittedDisplayMetrics();
    }
    [[nodiscard]] uint64_t MetricsGeneration() const noexcept { return m_displayTx.MetricsGeneration(); }
    [[nodiscard]] float ActiveDensity() const noexcept {
        return m_displayTx.HasCommittedDisplayMetrics() ? m_displayTx.CommittedDisplayMetrics().dpiScale : 1.0f;
    }
    [[nodiscard]] float ActiveDpiScale() const noexcept { return ActiveDensity(); }
    [[nodiscard]] pal::DisplaySafeAreaInsets ActiveSafeArea() const noexcept {
        return m_displayTx.HasCommittedDisplayMetrics() ? m_displayTx.CommittedDisplayMetrics().safeArea
                                                        : pal::DisplaySafeAreaInsets{};
    }
    [[nodiscard]] pal::DisplayOrientation ActiveOrientation() const noexcept {
        return m_displayTx.HasCommittedDisplayMetrics() ? m_displayTx.CommittedDisplayMetrics().orientation
                                                        : pal::DisplayOrientation::Unknown;
    }
    [[nodiscard]] bool IsFolded() const noexcept { return m_committedFolded; }
    [[nodiscard]] const pal::DisplayMetricsTransactionStats& DisplayStats() const noexcept {
        return m_displayTx.Stats();
    }

    // --- PalHapticsController & Android auto-mute lifecycle bridge ---

    [[nodiscard]] Result<uint64_t> ConnectController(uint32_t slotIndex, uint64_t androidDeviceId = 0u,
                                                     bool hapticsSupported = true) noexcept;
    [[nodiscard]] Result<uint64_t> ConnectGamepad(uint32_t slotIndex, uint64_t androidDeviceId = 0u,
                                                  bool hapticsSupported = true) noexcept {
        return ConnectController(slotIndex, androidDeviceId, hapticsSupported);
    }

    [[nodiscard]] Result<uint64_t> OnControllerDisconnected(uint32_t slotIndex) noexcept;
    [[nodiscard]] Result<uint64_t> DisconnectGamepad(uint32_t slotIndex) noexcept {
        return OnControllerDisconnected(slotIndex);
    }

    [[nodiscard]] Result<void> RequestPulse(const pal::HapticsPulseRequest& request) noexcept;
    [[nodiscard]] Result<void> CancelSlot(uint32_t slotIndex) noexcept;
    void CancelAllHaptics() noexcept;
    [[nodiscard]] Result<void> TickHaptics(double unscaledDtSeconds) noexcept;

    // Reconciles InputDevice / VibratorManager disconnect signals reported by AndroidVibratorHapticsSink.
    void ReconcileSinkDisconnects(AndroidVibratorHapticsSink& sink) noexcept;

    // Mandatory Android Activity / Window auto-mute lifecycle hooks.
    void OnPause(bool paused = true) noexcept;
    void OnResume() noexcept { OnPause(false); }
    void OnWindowFocusLost(bool lost = true) noexcept;
    void OnWindowFocusGained() noexcept { OnWindowFocusLost(false); }
    void OnStop(bool stopped = true) noexcept;
    void OnStart() noexcept { OnStop(false); }
    void OnSurfaceDestroyed() noexcept;
    void OnSurfaceAttached() noexcept;

    // Atomic lifecycle synchronization avoiding transient unmute windows.
    void SyncAndroidLifecycle(bool paused, bool focused, bool stopped, bool surfaceLost) noexcept;

    // Idempotent shutdown: immediately mutes haptics, cancels all active rumble with zero/cancel
    // sink writes, disconnects all controller slots, and stays fail-closed against late callbacks.
    void Shutdown() noexcept;

    [[nodiscard]] bool IsShutDown() const noexcept { return m_shutDown; }
    [[nodiscard]] bool IsHapticsMuted() const noexcept { return m_haptics.IsMuted(); }
    [[nodiscard]] uint32_t ActiveHapticsMuteReasons() const noexcept { return m_haptics.ActiveMuteReasons(); }
    [[nodiscard]] bool HasHapticsMuteReason(pal::HapticsMuteReason reason) const noexcept {
        return m_haptics.HasMuteReason(reason);
    }
    [[nodiscard]] const pal::PalHapticsController& Haptics() const noexcept { return m_haptics; }
    [[nodiscard]] const pal::DisplayMetricsTransaction& DisplayTransaction() const noexcept { return m_displayTx; }

    [[nodiscard]] AndroidDisplayHapticsDiagnostics SnapshotDiagnostics() const noexcept;

private:
    void SyncHapticsMuteState() noexcept;

    pal::DisplayMetricsTransaction m_displayTx{};
    pal::PalHapticsController m_haptics{};
    bool m_committedFolded = false;
    bool m_pendingFolded = false;
    bool m_hasPendingFolded = false;
    bool m_focusLost = false;
    bool m_paused = false;
    bool m_surfaceLost = false;
    bool m_stopped = false;
    bool m_shutDown = false;
};

// Formats compact zero-STL startup/runtime diagnostic line for Android display metrics & haptics.
[[nodiscard]] size_t FormatAndroidDisplayHapticsDiagnostics(
    char* outBuf, size_t outCap, const AndroidDisplayHapticsDiagnostics& diag) noexcept;

} // namespace nova::android_game
