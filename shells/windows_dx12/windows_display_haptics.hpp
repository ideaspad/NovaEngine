#pragma once

// Wave 12 Windows DX12 host bridge for Wave 11 PAL DisplayMetricsTransaction (DPI/Safe-Area)
// and PalHapticsController (bounded rumble + automatic mute on focus-lost, inactive,
// minimized/occluded, gamepad disconnect, and shutdown).
//
// Strictly zero-STL (ADR-0012) and zero-allocation on the hot path.

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "display_metrics.hpp"
#include "haptics.hpp"
#include "sequence/error.hpp"

namespace nova::windows {

struct WindowsColdStartState;

static constexpr uint32_t kWin32DefaultDpi = 96u;
static constexpr uint16_t kWin32ActivateInactive = 0u;    // WA_INACTIVE
static constexpr uint16_t kWin32ActivateActive = 1u;      // WA_ACTIVE
static constexpr uint16_t kWin32ActivateClickActive = 2u; // WA_CLICKACTIVE
static constexpr uint32_t kWin32SizeRestored = 0u;        // SIZE_RESTORED
static constexpr uint32_t kWin32SizeMinimized = 1u;       // SIZE_MINIMIZED
static constexpr uint32_t kWin32SizeMaximized = 2u;       // SIZE_MAXIMIZED
static constexpr uint32_t kWin32ErrorSuccess = 0u;
static constexpr uint32_t kWin32ErrorDeviceNotConnected = 1167u;

// ABI-compatible mirror of Win32 XINPUT_VIBRATION without leaking <windows.h> or <xinput.h>.
struct Win32XInputVibration {
    uint16_t leftMotorSpeed = 0u;
    uint16_t rightMotorSpeed = 0u;

    [[nodiscard]] constexpr bool operator==(const Win32XInputVibration&) const noexcept = default;
};

using Win32XInputSetStateFn = uint32_t(__stdcall*)(uint32_t userIndex, Win32XInputVibration* vibration);

// Converts normalized motor intensity [0.0f, 1.0f] into XInput [0, 65535].
// Non-finite or non-positive inputs safely clamp to 0; values >= 1.0f clamp to 65535.
[[nodiscard]] inline uint16_t ConvertMotorIntensityToXInputWord(float value) noexcept {
    if (!isfinite(value) || value <= 0.0f) {
        return 0u;
    }
    if (value >= 1.0f) {
        return 65535u;
    }
    const double scaled = static_cast<double>(value) * 65535.0;
    const double rounded = floor(scaled + 0.5);
    if (rounded <= 0.0) {
        return 0u;
    }
    if (rounded >= 65535.0) {
        return 65535u;
    }
    return static_cast<uint16_t>(rounded);
}

// XInput-safe, mockable IHapticsSink implementation.
// Dynamically resolves XInputSetState (xinput1_4.dll -> xinput1_3.dll -> xinput9_1_0.dll)
// so the Windows DX12 shell requires no static xinput.lib import and degrades gracefully
// on headless/controller-free systems. Tests can inject a mock Win32XInputSetStateFn.
class Win32XInputHapticsSink final : public pal::IHapticsSink {
public:
    Win32XInputHapticsSink() noexcept = default;
    ~Win32XInputHapticsSink() override { Shutdown(); }

    Win32XInputHapticsSink(const Win32XInputHapticsSink&) = delete;
    Win32XInputHapticsSink& operator=(const Win32XInputHapticsSink&) = delete;

    // Dynamically loads XInput when no custom callback is installed. Returns true if a backend is active.
    bool Initialize() noexcept;

    // Installs a caller-provided callback (for deterministic unit tests without OS XInput DLLs).
    void SetBackendForTest(Win32XInputSetStateFn fn) noexcept;

    // Zeroes any active motors on the backend and unloads any dynamically loaded XInput module.
    void Shutdown() noexcept;

    void ApplyMotorState(uint32_t slotIndex, uint64_t deviceGeneration, pal::HapticsMotorState motors) override;

    [[nodiscard]] bool IsAvailable() const noexcept { return m_setState != nullptr; }
    [[nodiscard]] bool OwnsLoadedLibrary() const noexcept { return m_module != nullptr; }
    [[nodiscard]] uint64_t ApplyCount() const noexcept { return m_applyCount; }
    [[nodiscard]] uint64_t ZeroWriteCount() const noexcept { return m_zeroWriteCount; }
    [[nodiscard]] uint64_t DisconnectErrorCount() const noexcept { return m_disconnectErrorCount; }
    [[nodiscard]] Win32XInputVibration LastAppliedVibration(uint32_t slotIndex) const noexcept {
        return slotIndex < pal::kMaxGamepadSlots ? m_lastApplied[slotIndex] : Win32XInputVibration{};
    }
    [[nodiscard]] uint64_t LastAppliedGeneration(uint32_t slotIndex) const noexcept {
        return slotIndex < pal::kMaxGamepadSlots ? m_lastGeneration[slotIndex] : 0u;
    }
    [[nodiscard]] uint32_t LastError(uint32_t slotIndex) const noexcept {
        return slotIndex < pal::kMaxGamepadSlots ? m_lastError[slotIndex] : kWin32ErrorSuccess;
    }
    [[nodiscard]] bool ConsumeSlotDisconnectedSignal(uint32_t slotIndex) noexcept {
        if (slotIndex >= pal::kMaxGamepadSlots) {
            return false;
        }
        const bool flagged = m_slotDisconnected[slotIndex];
        m_slotDisconnected[slotIndex] = false;
        return flagged;
    }

private:
    void* m_module = nullptr;
    Win32XInputSetStateFn m_setState = nullptr;
    FixedArray<Win32XInputVibration, pal::kMaxGamepadSlots> m_lastApplied{};
    FixedArray<uint64_t, pal::kMaxGamepadSlots> m_lastGeneration{};
    FixedArray<uint32_t, pal::kMaxGamepadSlots> m_lastError{};
    FixedArray<bool, pal::kMaxGamepadSlots> m_slotDisconnected{};
    uint64_t m_applyCount = 0u;
    uint64_t m_zeroWriteCount = 0u;
    uint64_t m_disconnectErrorCount = 0u;
};

struct WindowsDisplayHapticsDiagnostics {
    float dpiScale = 1.0f;
    uint64_t metricsGeneration = 0u;
    uint32_t logicalWidth = 0u;
    uint32_t logicalHeight = 0u;
    uint32_t physicalWidth = 0u;
    uint32_t physicalHeight = 0u;
    pal::DisplaySafeAreaInsets safeArea{};
    bool hapticsMuted = false;
    uint32_t hapticsMuteReasons = 0u;
    uint32_t connectedGamepads = 0u;
    uint32_t activeRumbles = 0u;
    uint64_t pulsesAccepted = 0u;
    uint64_t pulsesClamped = 0u;
    uint64_t pulsesCanceledByMute = 0u;
    uint64_t pulsesCanceledByDisconnect = 0u;
    bool shutDown = false;
};

// Converts Win32 physical client dimensions + positive finite dpiScale + logical safe-area insets
// into a validated PAL DisplayMetricsSnapshot candidate (fail-closed on invalid/overflow inputs).
[[nodiscard]] inline Result<pal::DisplayMetricsSnapshot> BuildWin32DisplayMetricsSnapshot(
    uint32_t physicalWidth, uint32_t physicalHeight, float dpiScale,
    const pal::DisplaySafeAreaInsets& safeArea = {}, uint32_t displayId = 0u,
    pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown) noexcept {
    if (physicalWidth == 0u || physicalHeight == 0u) {
        return Error{ErrorCode::InvalidArgument, "Win32.DisplayMetrics",
                     "Win32 physical client dimensions must be positive"};
    }
    if (!isfinite(dpiScale) || dpiScale <= 0.0f) {
        return Error{ErrorCode::InvalidArgument, "Win32.DisplayMetrics",
                     "Win32 DPI scale must be finite and positive"};
    }

    const double logicalWDouble = floor(static_cast<double>(physicalWidth) / static_cast<double>(dpiScale) + 0.5);
    const double logicalHDouble = floor(static_cast<double>(physicalHeight) / static_cast<double>(dpiScale) + 0.5);
    if (!isfinite(logicalWDouble) || !isfinite(logicalHDouble) ||
        logicalWDouble > static_cast<double>(UINT32_MAX) || logicalHDouble > static_cast<double>(UINT32_MAX)) {
        return Error{ErrorCode::Overflow, "Win32.DisplayMetrics",
                     "Win32 derived logical viewport dimensions overflow"};
    }

    pal::DisplayMetricsSnapshot candidate{};
    candidate.logicalWidth = logicalWDouble < 1.0 ? 1u : static_cast<uint32_t>(logicalWDouble);
    candidate.logicalHeight = logicalHDouble < 1.0 ? 1u : static_cast<uint32_t>(logicalHDouble);
    candidate.physicalWidth = physicalWidth;
    candidate.physicalHeight = physicalHeight;
    candidate.dpiScale = dpiScale;
    candidate.safeArea = safeArea;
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

// Host-side owner-thread coordinator bridging Win32 window/DPI/lifecycle events to Wave 11 PAL
// DisplayMetricsTransaction and PalHapticsController.
class WindowsDisplayHapticsBridge {
public:
    explicit WindowsDisplayHapticsBridge(pal::IHapticsSink* sink = nullptr) noexcept : m_haptics(sink) {}

    void SetHapticsSink(pal::IHapticsSink* sink) noexcept { m_haptics.SetSink(sink); }

    // --- DisplayMetricsTransaction bridge ---

    [[nodiscard]] Result<uint64_t> StageDisplayMetrics(const pal::DisplayMetricsSnapshot& candidate) noexcept {
        return m_displayTx.StageDisplayMetrics(candidate);
    }

    [[nodiscard]] Result<uint64_t> StageWin32Metrics(
        uint32_t physicalWidth, uint32_t physicalHeight, float dpiScale,
        const pal::DisplaySafeAreaInsets& safeArea = {}, uint32_t displayId = 0u,
        pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown) noexcept {
        const Result<pal::DisplayMetricsSnapshot> built =
            BuildWin32DisplayMetricsSnapshot(physicalWidth, physicalHeight, dpiScale, safeArea, displayId, orientation);
        if (!built) {
            return built.GetError();
        }
        return m_displayTx.StageDisplayMetrics(built.Value());
    }

    // Bridges Win32 WM_DPICHANGED / GetDpiForWindow integer DPI values (96 = 1.0x) into DisplayMetricsTransaction.
    [[nodiscard]] Result<uint64_t> StageWin32DpiMetrics(
        uint32_t physicalWidth, uint32_t physicalHeight, uint32_t dpiX, uint32_t dpiY,
        const pal::DisplaySafeAreaInsets& safeArea = {}, uint32_t displayId = 0u,
        pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown) noexcept {
        if (dpiX == 0u || dpiY == 0u) {
            return Error{ErrorCode::InvalidArgument, "Win32.DisplayMetrics",
                         "Win32 DPI must be positive"};
        }
        const float dpiScale = static_cast<float>(dpiX) / static_cast<float>(kWin32DefaultDpi);
        return StageWin32Metrics(physicalWidth, physicalHeight, dpiScale, safeArea, displayId, orientation);
    }

    // Stages an update that changes only the logical safe-area insets against the active committed viewport.
    [[nodiscard]] Result<uint64_t> StageSafeAreaUpdate(const pal::DisplaySafeAreaInsets& safeArea) noexcept {
        if (!m_displayTx.HasCommittedDisplayMetrics()) {
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics",
                         "cannot stage safe-area update before initial display metrics commit"};
        }
        pal::DisplayMetricsSnapshot next = m_displayTx.CommittedDisplayMetrics();
        next.safeArea = safeArea;
        next.metricsGeneration = 0u;
        return m_displayTx.StageDisplayMetrics(next);
    }

    [[nodiscard]] Result<pal::DisplayMetricsSnapshot> CommitDisplayMetrics() noexcept {
        return m_displayTx.CommitDisplayMetrics();
    }

    bool RollbackDisplayMetrics() noexcept { return m_displayTx.RollbackDisplayMetrics(); }

    // Atomic stage -> applyFn(pending) -> commit (or automatic rollback on apply failure).
    // Ensures display metrics commit atomically with monotonic metricsGeneration before input/camera queries.
    template <class ApplyFn>
    [[nodiscard]] Result<pal::DisplayMetricsSnapshot> ApplyAndCommitDisplayMetrics(
        const pal::DisplayMetricsSnapshot& candidate, ApplyFn&& applyFn) noexcept {
        const Result<uint64_t> staged = m_displayTx.StageDisplayMetrics(candidate);
        if (!staged) {
            return staged.GetError();
        }
        const pal::DisplayMetricsSnapshot* pending = m_displayTx.PendingDisplayMetrics();
        if (pending == nullptr) {
            (void)m_displayTx.RollbackDisplayMetrics();
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics",
                         "missing pending display metrics after stage"};
        }
        const Result<void> applied = applyFn(*pending);
        if (!applied) {
            (void)m_displayTx.RollbackDisplayMetrics();
            return applied.GetError();
        }
        return m_displayTx.CommitDisplayMetrics();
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
    [[nodiscard]] float ActiveDpiScale() const noexcept {
        return m_displayTx.HasCommittedDisplayMetrics() ? m_displayTx.CommittedDisplayMetrics().dpiScale : 1.0f;
    }
    [[nodiscard]] pal::DisplaySafeAreaInsets ActiveSafeArea() const noexcept {
        return m_displayTx.HasCommittedDisplayMetrics() ? m_displayTx.CommittedDisplayMetrics().safeArea
                                                        : pal::DisplaySafeAreaInsets{};
    }
    [[nodiscard]] const pal::DisplayMetricsTransactionStats& DisplayStats() const noexcept {
        return m_displayTx.Stats();
    }

    // --- PalHapticsController & Win32 auto-mute lifecycle bridge ---

    [[nodiscard]] Result<uint64_t> ConnectGamepad(uint32_t slotIndex, uint64_t hostDeviceId = 0u,
                                                  bool hapticsSupported = true) noexcept {
        if (m_shutDown) {
            return Error{ErrorCode::InvalidState, "Win32.Haptics", "haptics bridge is shut down"};
        }
        return m_haptics.ConnectGamepad(slotIndex, hostDeviceId, hapticsSupported);
    }

    [[nodiscard]] Result<uint64_t> DisconnectGamepad(uint32_t slotIndex) noexcept {
        return m_haptics.DisconnectGamepad(slotIndex);
    }

    [[nodiscard]] Result<void> RequestPulse(const pal::HapticsPulseRequest& request) noexcept {
        return m_haptics.RequestPulse(request);
    }

    [[nodiscard]] Result<void> CancelSlot(uint32_t slotIndex) noexcept { return m_haptics.CancelSlot(slotIndex); }
    void CancelAllHaptics() noexcept { m_haptics.CancelAll(); }

    [[nodiscard]] Result<void> TickHaptics(double unscaledDtSeconds) noexcept {
        return m_haptics.Tick(unscaledDtSeconds);
    }

    // Reconciles hardware disconnect notifications reported by Win32XInputHapticsSink.
    void ReconcileSinkDisconnects(Win32XInputHapticsSink& sink) noexcept {
        for (uint32_t slot = 0u; slot < pal::kMaxGamepadSlots; ++slot) {
            if (sink.ConsumeSlotDisconnectedSignal(slot)) {
                (void)m_haptics.DisconnectGamepad(slot);
            }
        }
    }

    // WM_KILLFOCUS / WM_SETFOCUS bridge.
    void OnFocusLost(bool lost) noexcept {
        if (m_shutDown) {
            return;
        }
        m_focusLost = lost;
        SyncHapticsMuteState();
    }

    // WM_ACTIVATE bridge: LOWORD(wParam) == WA_INACTIVE mutes via Background; HIWORD(wParam) != 0 mutes via Occluded.
    void OnWin32Activate(uint16_t activeState, bool minimized) noexcept {
        if (m_shutDown) {
            return;
        }
        m_inactive = (activeState == kWin32ActivateInactive);
        if (minimized) {
            m_minimized = true;
        } else if (!m_inactive) {
            m_minimized = false;
        }
        SyncHapticsMuteState();
    }

    // WM_SIZE bridge: SIZE_MINIMIZED or zero client extent immediately mutes haptics via Occluded.
    void OnWin32Size(uint32_t sizeType, uint32_t clientWidth, uint32_t clientHeight) noexcept {
        if (m_shutDown) {
            return;
        }
        m_minimized = (sizeType == kWin32SizeMinimized) || clientWidth == 0u || clientHeight == 0u;
        SyncHapticsMuteState();
    }

    // Host hidden / minimized / occluded state bridge.
    void OnOccluded(bool occluded) noexcept {
        if (m_shutDown) {
            return;
        }
        m_occluded = occluded;
        if (!occluded) {
            m_minimized = false;
        }
        SyncHapticsMuteState();
    }

    // Manual pause bridge.
    void OnPaused(bool paused) noexcept {
        if (m_shutDown) {
            return;
        }
        m_paused = paused;
        SyncHapticsMuteState();
    }

    // Full host lifecycle sync (e.g. cold start after ShowWindow).
    void SyncLifecycle(bool focused, bool hiddenOrOccluded, bool paused, bool inactive) noexcept {
        if (m_shutDown) {
            return;
        }
        m_focusLost = !focused;
        m_occluded = hiddenOrOccluded;
        m_minimized = hiddenOrOccluded;
        m_paused = paused;
        m_inactive = inactive;
        SyncHapticsMuteState();
    }

    // Idempotent shutdown: immediately mutes haptics, cancels all active rumble with zero-motor writes,
    // disconnects all slots, and keeps haptics muted against any late requests.
    void Shutdown() noexcept {
        m_shutDown = true;
        m_focusLost = true;
        m_occluded = true;
        m_inactive = true;
        m_haptics.SyncSuspendState(true, m_paused, true, true);
        m_haptics.CancelAll();
        for (uint32_t slot = 0u; slot < pal::kMaxGamepadSlots; ++slot) {
            (void)m_haptics.DisconnectGamepad(slot);
        }
    }

    [[nodiscard]] bool IsShutDown() const noexcept { return m_shutDown; }
    [[nodiscard]] bool IsHapticsMuted() const noexcept { return m_haptics.IsMuted(); }
    [[nodiscard]] uint32_t ActiveHapticsMuteReasons() const noexcept { return m_haptics.ActiveMuteReasons(); }
    [[nodiscard]] bool HasHapticsMuteReason(pal::HapticsMuteReason reason) const noexcept {
        return m_haptics.HasMuteReason(reason);
    }
    [[nodiscard]] const pal::PalHapticsController& Haptics() const noexcept { return m_haptics; }
    [[nodiscard]] const pal::DisplayMetricsTransaction& DisplayTransaction() const noexcept { return m_displayTx; }

    [[nodiscard]] WindowsDisplayHapticsDiagnostics SnapshotDiagnostics() const noexcept {
        WindowsDisplayHapticsDiagnostics diag{};
        if (m_displayTx.HasCommittedDisplayMetrics()) {
            const pal::DisplayMetricsSnapshot& c = m_displayTx.CommittedDisplayMetrics();
            diag.dpiScale = c.dpiScale;
            diag.metricsGeneration = c.metricsGeneration;
            diag.logicalWidth = c.logicalWidth;
            diag.logicalHeight = c.logicalHeight;
            diag.physicalWidth = c.physicalWidth;
            diag.physicalHeight = c.physicalHeight;
            diag.safeArea = c.safeArea;
        } else {
            diag.dpiScale = 1.0f;
            diag.metricsGeneration = m_displayTx.MetricsGeneration();
        }
        diag.hapticsMuted = m_haptics.IsMuted();
        diag.hapticsMuteReasons = m_haptics.ActiveMuteReasons();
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
        const bool occluded = m_occluded || m_minimized;
        const bool background = m_inactive || m_shutDown;
        m_haptics.SyncSuspendState(m_focusLost, m_paused, occluded, background);
    }

    pal::DisplayMetricsTransaction m_displayTx{};
    pal::PalHapticsController m_haptics{};
    bool m_focusLost = false;
    bool m_paused = false;
    bool m_occluded = false;
    bool m_minimized = false;
    bool m_inactive = false;
    bool m_shutDown = false;
};

// Synchronizes active DPI scale, display metrics generation, safe-area insets, and haptics mute/pulse
// telemetry into WindowsColdStartState without coupling this header to Runtime2D headers.
template <class ColdStartStateT>
inline void RecordWindowsDisplayHapticsDiagnostics(ColdStartStateT& outState,
                                                   const WindowsDisplayHapticsBridge& bridge) noexcept {
    const WindowsDisplayHapticsDiagnostics diag = bridge.SnapshotDiagnostics();
    outState.dpiScale = diag.dpiScale;
    outState.displayMetricsGeneration = diag.metricsGeneration;
    outState.displayLogicalWidth = diag.logicalWidth;
    outState.displayLogicalHeight = diag.logicalHeight;
    outState.displayPhysicalWidth = diag.physicalWidth;
    outState.displayPhysicalHeight = diag.physicalHeight;
    outState.safeAreaTop = diag.safeArea.top;
    outState.safeAreaBottom = diag.safeArea.bottom;
    outState.safeAreaLeft = diag.safeArea.left;
    outState.safeAreaRight = diag.safeArea.right;
    outState.hapticsMuted = diag.hapticsMuted;
    outState.hapticsMuteReasons = diag.hapticsMuteReasons;
    outState.hapticsConnectedGamepads = diag.connectedGamepads;
    outState.hapticsActiveRumbles = diag.activeRumbles;
    outState.hapticsPulsesAccepted = diag.pulsesAccepted;
    outState.hapticsPulsesClamped = diag.pulsesClamped;
    outState.hapticsPulsesCanceledByMute = diag.pulsesCanceledByMute;
    outState.hapticsPulsesCanceledByDisconnect = diag.pulsesCanceledByDisconnect;
}

// Formats compact zero-STL startup/runtime diagnostic line for display metrics & haptics.
[[nodiscard]] inline size_t FormatDisplayHapticsDiagnostics(char* outBuf, size_t outCap,
                                                            const WindowsDisplayHapticsDiagnostics& diag) noexcept {
    if (outBuf == nullptr || outCap == 0u) {
        return 0u;
    }
    const int n = snprintf(
        outBuf, outCap,
        "dpiScale=%.3f metricsGen=%llu logical=%ux%u physical=%ux%u hapticsMuted=%d muteMask=0x%x "
        "gamepads=%u activeRumbles=%u pulses=%llu clamped=%llu muteCancels=%llu disconnectCancels=%llu",
        static_cast<double>(diag.dpiScale),
        static_cast<unsigned long long>(diag.metricsGeneration),
        static_cast<unsigned>(diag.logicalWidth),
        static_cast<unsigned>(diag.logicalHeight),
        static_cast<unsigned>(diag.physicalWidth),
        static_cast<unsigned>(diag.physicalHeight),
        diag.hapticsMuted ? 1 : 0,
        static_cast<unsigned>(diag.hapticsMuteReasons),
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

} // namespace nova::windows
