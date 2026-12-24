#include "android_display_haptics.hpp"

#include <stdio.h>

namespace nova::android_game {
namespace {

constexpr float NormalizeZero(float value) noexcept {
    return value == 0.0f ? 0.0f : value;
}

[[nodiscard]] bool ValidateRawInsetEdge(float edge) noexcept {
    return isfinite(edge) && edge >= 0.0f;
}

[[nodiscard]] float CombineEdgePxToLogical(float aPx, float bPx, float density) noexcept {
    const float maxPx = aPx >= bPx ? aPx : bPx;
    return NormalizeZero(static_cast<float>(static_cast<double>(maxPx) / static_cast<double>(density)));
}

[[nodiscard]] Result<pal::DisplayMetricsSnapshot> PrepareAndroidDisplayMetricsCandidate(
    uint32_t physicalWidth, uint32_t physicalHeight, float density,
    const pal::DisplaySafeAreaInsets& logicalSafeArea, uint32_t displayId,
    pal::DisplayOrientation orientation) noexcept {
    if (physicalWidth == 0u || physicalHeight == 0u) {
        return Error{ErrorCode::InvalidArgument, "Android.DisplayMetrics",
                     "Android physical surface dimensions must be positive"};
    }
    if (!isfinite(density) || density <= 0.0f) {
        return Error{ErrorCode::InvalidArgument, "Android.DisplayMetrics",
                     "Android display density must be finite and positive"};
    }

    const double logicalWDouble = floor(static_cast<double>(physicalWidth) / static_cast<double>(density) + 0.5);
    const double logicalHDouble = floor(static_cast<double>(physicalHeight) / static_cast<double>(density) + 0.5);
    if (!isfinite(logicalWDouble) || !isfinite(logicalHDouble) ||
        logicalWDouble > static_cast<double>(UINT32_MAX) || logicalHDouble > static_cast<double>(UINT32_MAX)) {
        return Error{ErrorCode::Overflow, "Android.DisplayMetrics",
                     "Android derived logical viewport dimensions overflow"};
    }

    pal::DisplayMetricsSnapshot candidate{};
    candidate.logicalWidth = logicalWDouble < 1.0 ? 1u : static_cast<uint32_t>(logicalWDouble);
    candidate.logicalHeight = logicalHDouble < 1.0 ? 1u : static_cast<uint32_t>(logicalHDouble);
    candidate.physicalWidth = physicalWidth;
    candidate.physicalHeight = physicalHeight;
    candidate.dpiScale = density;
    candidate.safeArea = logicalSafeArea;
    candidate.displayId = displayId;
    if (orientation == pal::DisplayOrientation::Unknown) {
        candidate.orientation = candidate.logicalWidth >= candidate.logicalHeight
                                    ? pal::DisplayOrientation::LandscapeLeft
                                    : pal::DisplayOrientation::Portrait;
    } else {
        candidate.orientation = orientation;
    }
    return candidate;
}

} // namespace

Result<pal::DisplaySafeAreaInsets> CombineAndroidSafeAreaPxToLogical(
    const AndroidSafeAreaInsetsPx& displayCutoutPx,
    const AndroidSafeAreaInsetsPx& gestureNavInsetsPx,
    float density) noexcept {
    if (!isfinite(density) || density <= 0.0f) {
        return Error{ErrorCode::InvalidArgument, "Android.DisplayMetrics",
                     "Android display density must be finite and positive"};
    }
    if (!ValidateRawInsetEdge(displayCutoutPx.top) || !ValidateRawInsetEdge(displayCutoutPx.bottom) ||
        !ValidateRawInsetEdge(displayCutoutPx.left) || !ValidateRawInsetEdge(displayCutoutPx.right) ||
        !ValidateRawInsetEdge(gestureNavInsetsPx.top) || !ValidateRawInsetEdge(gestureNavInsetsPx.bottom) ||
        !ValidateRawInsetEdge(gestureNavInsetsPx.left) || !ValidateRawInsetEdge(gestureNavInsetsPx.right)) {
        return Error{ErrorCode::InvalidArgument, "Android.DisplayMetrics",
                     "Android cutout and gesture navigation insets must be finite and non-negative"};
    }

    pal::DisplaySafeAreaInsets logical{};
    logical.top = CombineEdgePxToLogical(displayCutoutPx.top, gestureNavInsetsPx.top, density);
    logical.bottom = CombineEdgePxToLogical(displayCutoutPx.bottom, gestureNavInsetsPx.bottom, density);
    logical.left = CombineEdgePxToLogical(displayCutoutPx.left, gestureNavInsetsPx.left, density);
    logical.right = CombineEdgePxToLogical(displayCutoutPx.right, gestureNavInsetsPx.right, density);
    if (!isfinite(logical.top) || !isfinite(logical.bottom) ||
        !isfinite(logical.left) || !isfinite(logical.right)) {
        return Error{ErrorCode::Overflow, "Android.DisplayMetrics",
                     "Android logical safe-area inset conversion overflow"};
    }
    return logical;
}

Result<pal::DisplayMetricsSnapshot> BuildAndroidDisplayMetricsSnapshot(
    uint32_t physicalWidth, uint32_t physicalHeight, float density,
    const pal::DisplaySafeAreaInsets& logicalSafeArea, uint32_t displayId,
    pal::DisplayOrientation orientation) noexcept {
    const Result<pal::DisplayMetricsSnapshot> candidate = PrepareAndroidDisplayMetricsCandidate(
        physicalWidth, physicalHeight, density, logicalSafeArea, displayId, orientation);
    if (!candidate) {
        return candidate.GetError();
    }
    return pal::ValidateDisplayMetrics(candidate.Value());
}

Result<pal::DisplayMetricsSnapshot> BuildAndroidDisplayMetricsFromConfig(
    const AndroidDisplayConfig& config) noexcept {
    const Result<pal::DisplaySafeAreaInsets> safeArea = CombineAndroidSafeAreaPxToLogical(
        config.displayCutoutPx, config.gestureNavInsetsPx, config.density);
    if (!safeArea) {
        return safeArea.GetError();
    }
    return BuildAndroidDisplayMetricsSnapshot(
        config.physicalWidth, config.physicalHeight, config.density,
        safeArea.Value(), config.displayId, config.orientation);
}

void AndroidVibratorHapticsSink::SetBackend(AndroidVibratorDispatchFn fn, void* userContext) noexcept {
    Shutdown();
    m_dispatch = fn;
    m_userContext = userContext;
}

void AndroidVibratorHapticsSink::Shutdown() noexcept {
    if (m_dispatch != nullptr) {
        for (uint32_t slot = 0u; slot < pal::kMaxGamepadSlots; ++slot) {
            if (!m_lastApplied[slot].cancel ||
                m_lastApplied[slot].lowFreqAmplitude != 0u ||
                m_lastApplied[slot].highFreqAmplitude != 0u) {
                const AndroidVibratorCommand zero{};
                (void)m_dispatch(m_userContext, slot, m_lastGeneration[slot], &zero);
                m_lastApplied[slot] = zero;
                ++m_applyCount;
                ++m_zeroWriteCount;
            }
        }
    }
    m_dispatch = nullptr;
    m_userContext = nullptr;
}

void AndroidVibratorHapticsSink::ApplyMotorState(uint32_t slotIndex, uint64_t deviceGeneration,
                                                 pal::HapticsMotorState motors) {
    if (slotIndex >= pal::kMaxGamepadSlots) {
        return;
    }
    AndroidVibratorCommand cmd{};
    cmd.lowFreqAmplitude = ConvertMotorIntensityToAndroidAmplitude(motors.lowFreqMotor);
    cmd.highFreqAmplitude = ConvertMotorIntensityToAndroidAmplitude(motors.highFreqMotor);
    cmd.cancel = (cmd.lowFreqAmplitude == 0u && cmd.highFreqAmplitude == 0u);

    m_lastApplied[slotIndex] = cmd;
    m_lastGeneration[slotIndex] = deviceGeneration;
    ++m_applyCount;
    if (cmd.cancel) {
        ++m_zeroWriteCount;
    }
    if (m_dispatch == nullptr) {
        m_lastStatus[slotIndex] = kAndroidStatusOk;
        return;
    }
    const int32_t status = m_dispatch(m_userContext, slotIndex, deviceGeneration, &cmd);
    m_lastStatus[slotIndex] = status;
    if (status == kAndroidStatusDeviceDisconnected) {
        m_slotDisconnected[slotIndex] = true;
        ++m_disconnectErrorCount;
    }
}

bool AndroidVibratorHapticsSink::ConsumeSlotDisconnectedSignal(uint32_t slotIndex) noexcept {
    if (slotIndex >= pal::kMaxGamepadSlots) {
        return false;
    }
    const bool flagged = m_slotDisconnected[slotIndex];
    m_slotDisconnected[slotIndex] = false;
    return flagged;
}

Result<uint64_t> AndroidDisplayHapticsBridge::StageDisplayMetrics(
    const pal::DisplayMetricsSnapshot& candidate) noexcept {
    const Result<uint64_t> token = m_displayTx.StageDisplayMetrics(candidate);
    if (token && !m_hasPendingFolded) {
        m_pendingFolded = m_committedFolded;
        m_hasPendingFolded = true;
    }
    return token;
}

Result<uint64_t> AndroidDisplayHapticsBridge::StageAndroidMetrics(
    uint32_t physicalWidth, uint32_t physicalHeight, float density,
    const pal::DisplaySafeAreaInsets& logicalSafeArea, uint32_t displayId,
    pal::DisplayOrientation orientation) noexcept {
    const Result<pal::DisplayMetricsSnapshot> candidate = PrepareAndroidDisplayMetricsCandidate(
        physicalWidth, physicalHeight, density, logicalSafeArea, displayId, orientation);
    if (!candidate) {
        // Record rejection in PAL transaction stats without ever mutating staged or committed entries.
        pal::DisplayMetricsSnapshot invalid{};
        invalid.logicalWidth = 0u;
        invalid.logicalHeight = 0u;
        invalid.dpiScale = 0.0f;
        (void)m_displayTx.StageDisplayMetrics(invalid);
        return candidate.GetError();
    }
    return StageDisplayMetrics(candidate.Value());
}

Result<uint64_t> AndroidDisplayHapticsBridge::StageAndroidDpiMetrics(
    uint32_t physicalWidth, uint32_t physicalHeight, uint32_t densityDpi,
    const pal::DisplaySafeAreaInsets& logicalSafeArea, uint32_t displayId,
    pal::DisplayOrientation orientation) noexcept {
    if (densityDpi == 0u) {
        return StageAndroidMetrics(physicalWidth, physicalHeight, 0.0f, logicalSafeArea, displayId, orientation);
    }
    const float density = static_cast<float>(densityDpi) / static_cast<float>(kAndroidDefaultDpi);
    return StageAndroidMetrics(physicalWidth, physicalHeight, density, logicalSafeArea, displayId, orientation);
}

Result<uint64_t> AndroidDisplayHapticsBridge::StageAndroidPhysicalInsets(
    uint32_t physicalWidth, uint32_t physicalHeight, float density,
    const AndroidSafeAreaInsetsPx& displayCutoutPx,
    const AndroidSafeAreaInsetsPx& gestureNavInsetsPx, uint32_t displayId,
    pal::DisplayOrientation orientation, bool folded) noexcept {
    AndroidDisplayConfig cfg{};
    cfg.physicalWidth = physicalWidth;
    cfg.physicalHeight = physicalHeight;
    cfg.density = density;
    cfg.displayCutoutPx = displayCutoutPx;
    cfg.gestureNavInsetsPx = gestureNavInsetsPx;
    cfg.orientation = orientation;
    cfg.displayId = displayId;
    cfg.folded = folded;
    return StageAndroidDisplayConfig(cfg);
}

Result<uint64_t> AndroidDisplayHapticsBridge::StageAndroidDisplayConfig(
    const AndroidDisplayConfig& config) noexcept {
    const Result<pal::DisplaySafeAreaInsets> safeArea = CombineAndroidSafeAreaPxToLogical(
        config.displayCutoutPx, config.gestureNavInsetsPx, config.density);
    if (!safeArea) {
        // Record rejection in DisplayMetricsTransaction without mutating committed or staged entries.
        pal::DisplayMetricsSnapshot invalid{};
        invalid.logicalWidth = 0u;
        invalid.logicalHeight = 0u;
        invalid.dpiScale = 0.0f;
        (void)m_displayTx.StageDisplayMetrics(invalid);
        return safeArea.GetError();
    }
    const Result<uint64_t> token = StageAndroidMetrics(
        config.physicalWidth, config.physicalHeight, config.density,
        safeArea.Value(), config.displayId, config.orientation);
    if (token) {
        m_pendingFolded = config.folded;
        m_hasPendingFolded = true;
    }
    return token;
}

Result<uint64_t> AndroidDisplayHapticsBridge::StageSafeAreaUpdate(
    const pal::DisplaySafeAreaInsets& logicalSafeArea) noexcept {
    if (!m_displayTx.HasCommittedDisplayMetrics()) {
        return Error{ErrorCode::InvalidState, "Android.DisplayMetrics",
                     "cannot stage safe-area update before initial display metrics commit"};
    }
    pal::DisplayMetricsSnapshot next = m_displayTx.CommittedDisplayMetrics();
    next.safeArea = logicalSafeArea;
    next.metricsGeneration = 0u;
    return StageDisplayMetrics(next);
}

Result<pal::DisplayMetricsSnapshot> AndroidDisplayHapticsBridge::CommitDisplayMetrics() noexcept {
    const Result<pal::DisplayMetricsSnapshot> committed = m_displayTx.CommitDisplayMetrics();
    if (committed) {
        if (m_hasPendingFolded) {
            m_committedFolded = m_pendingFolded;
            m_hasPendingFolded = false;
        }
    }
    return committed;
}

bool AndroidDisplayHapticsBridge::RollbackDisplayMetrics() noexcept {
    const bool rolledBack = m_displayTx.RollbackDisplayMetrics();
    m_pendingFolded = m_committedFolded;
    m_hasPendingFolded = false;
    return rolledBack;
}

Result<uint64_t> AndroidDisplayHapticsBridge::ConnectController(uint32_t slotIndex, uint64_t androidDeviceId,
                                                                bool hapticsSupported) noexcept {
    if (m_shutDown) {
        return Error{ErrorCode::InvalidState, "Android.Haptics", "haptics bridge is shut down"};
    }
    return m_haptics.ConnectGamepad(slotIndex, androidDeviceId, hapticsSupported);
}

Result<uint64_t> AndroidDisplayHapticsBridge::OnControllerDisconnected(uint32_t slotIndex) noexcept {
    return m_haptics.DisconnectGamepad(slotIndex);
}

Result<void> AndroidDisplayHapticsBridge::RequestPulse(const pal::HapticsPulseRequest& request) noexcept {
    return m_haptics.RequestPulse(request);
}

Result<void> AndroidDisplayHapticsBridge::CancelSlot(uint32_t slotIndex) noexcept {
    return m_haptics.CancelSlot(slotIndex);
}

void AndroidDisplayHapticsBridge::CancelAllHaptics() noexcept {
    m_haptics.CancelAll();
}

Result<void> AndroidDisplayHapticsBridge::TickHaptics(double unscaledDtSeconds) noexcept {
    return m_haptics.Tick(unscaledDtSeconds);
}

void AndroidDisplayHapticsBridge::ReconcileSinkDisconnects(AndroidVibratorHapticsSink& sink) noexcept {
    for (uint32_t slot = 0u; slot < pal::kMaxGamepadSlots; ++slot) {
        if (sink.ConsumeSlotDisconnectedSignal(slot)) {
            (void)OnControllerDisconnected(slot);
        }
    }
}

void AndroidDisplayHapticsBridge::OnPause(bool paused) noexcept {
    if (m_shutDown) {
        return;
    }
    m_paused = paused;
    SyncHapticsMuteState();
}

void AndroidDisplayHapticsBridge::OnWindowFocusLost(bool lost) noexcept {
    if (m_shutDown) {
        return;
    }
    m_focusLost = lost;
    SyncHapticsMuteState();
}

void AndroidDisplayHapticsBridge::OnStop(bool stopped) noexcept {
    if (m_shutDown) {
        return;
    }
    m_stopped = stopped;
    SyncHapticsMuteState();
}

void AndroidDisplayHapticsBridge::OnSurfaceDestroyed() noexcept {
    if (m_shutDown) {
        return;
    }
    m_surfaceLost = true;
    SyncHapticsMuteState();
}

void AndroidDisplayHapticsBridge::OnSurfaceAttached() noexcept {
    if (m_shutDown) {
        return;
    }
    m_surfaceLost = false;
    SyncHapticsMuteState();
}

void AndroidDisplayHapticsBridge::SyncAndroidLifecycle(bool paused, bool focused,
                                                       bool stopped, bool surfaceLost) noexcept {
    if (m_shutDown) {
        return;
    }
    m_paused = paused;
    m_focusLost = !focused;
    m_stopped = stopped;
    m_surfaceLost = surfaceLost;
    SyncHapticsMuteState();
}

void AndroidDisplayHapticsBridge::Shutdown() noexcept {
    m_shutDown = true;
    m_focusLost = true;
    m_paused = true;
    m_surfaceLost = true;
    m_stopped = true;
    m_haptics.SyncSuspendState(true, true, true, true);
    m_haptics.CancelAll();
    for (uint32_t slot = 0u; slot < pal::kMaxGamepadSlots; ++slot) {
        (void)m_haptics.DisconnectGamepad(slot);
    }
}

AndroidDisplayHapticsDiagnostics AndroidDisplayHapticsBridge::SnapshotDiagnostics() const noexcept {
    AndroidDisplayHapticsDiagnostics diag{};
    if (m_displayTx.HasCommittedDisplayMetrics()) {
        const pal::DisplayMetricsSnapshot& c = m_displayTx.CommittedDisplayMetrics();
        diag.density = c.dpiScale;
        diag.metricsGeneration = c.metricsGeneration;
        diag.logicalWidth = c.logicalWidth;
        diag.logicalHeight = c.logicalHeight;
        diag.physicalWidth = c.physicalWidth;
        diag.physicalHeight = c.physicalHeight;
        diag.safeArea = c.safeArea;
        diag.orientation = c.orientation;
    } else {
        diag.density = 1.0f;
        diag.metricsGeneration = m_displayTx.MetricsGeneration();
    }
    diag.folded = m_committedFolded;
    diag.hapticsMuted = m_haptics.IsMuted();
    diag.hapticsMuteReasons = m_haptics.ActiveMuteReasons();
    diag.connectedControllers = m_haptics.ConnectedCount();
    diag.activeRumbles = m_haptics.ActiveRumbleCount();
    const pal::HapticsMetrics& hm = m_haptics.Metrics();
    diag.pulsesAccepted = hm.pulsesAccepted;
    diag.pulsesClamped = hm.pulsesClamped;
    diag.pulsesCanceledByMute = hm.pulsesCanceledByMute;
    diag.pulsesCanceledByDisconnect = hm.pulsesCanceledByDisconnect;
    diag.shutDown = m_shutDown;
    return diag;
}

void AndroidDisplayHapticsBridge::SyncHapticsMuteState() noexcept {
    const bool background = m_stopped || m_shutDown;
    m_haptics.SyncSuspendState(m_focusLost, m_paused, m_surfaceLost, background);
}

size_t FormatAndroidDisplayHapticsDiagnostics(char* outBuf, size_t outCap,
                                              const AndroidDisplayHapticsDiagnostics& diag) noexcept {
    if (outBuf == nullptr || outCap == 0u) {
        return 0u;
    }
    const int n = snprintf(
        outBuf, outCap,
        "density=%.3f metricsGen=%llu logical=%ux%u physical=%ux%u orient=%u folded=%d "
        "hapticsMuted=%d muteMask=0x%x controllers=%u activeRumbles=%u pulses=%llu clamped=%llu "
        "muteCancels=%llu disconnectCancels=%llu",
        static_cast<double>(diag.density),
        static_cast<unsigned long long>(diag.metricsGeneration),
        static_cast<unsigned>(diag.logicalWidth),
        static_cast<unsigned>(diag.logicalHeight),
        static_cast<unsigned>(diag.physicalWidth),
        static_cast<unsigned>(diag.physicalHeight),
        static_cast<unsigned>(diag.orientation),
        diag.folded ? 1 : 0,
        diag.hapticsMuted ? 1 : 0,
        static_cast<unsigned>(diag.hapticsMuteReasons),
        static_cast<unsigned>(diag.connectedControllers),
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

} // namespace nova::android_game
