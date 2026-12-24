#pragma once

// Wave 12+ Windows DX12 host bridge for PAL DisplayMetricsTransaction (DPI/Safe-Area),
// PalHapticsController (bounded rumble + automatic mute on focus-lost, inactive,
// minimized/occluded, gamepad disconnect, and shutdown), and ready-to-wire Runtime2DApp
// adapter hooks (BindRuntime2DApp / SyncCommittedDisplayMetricsToSurface).
//
// Strictly zero-STL (ADR-0012), zero <windows.h>/<xinput.h> leakage, zero Runtime2D header
// coupling, and zero heap allocation on the hot path.

#include <math.h>
#include <new>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "display_metrics.hpp"
#include "haptics.hpp"
#include "sequence/error.hpp"

namespace nova::windows {

struct WindowsColdStartState;

static constexpr uint32_t kWin32DefaultDpi = 96u;
static constexpr uint32_t kWin32MinDpi = 24u;     // 0.25x scale floor
static constexpr uint32_t kWin32MaxDpi = 1536u;   // 16.0x scale ceiling
static constexpr float kWin32MinDpiScale = 0.25f;
static constexpr float kWin32MaxDpiScale = 16.0f;
static constexpr uint16_t kWin32ActivateInactive = 0u;    // WA_INACTIVE
static constexpr uint16_t kWin32ActivateActive = 1u;      // WA_ACTIVE
static constexpr uint16_t kWin32ActivateClickActive = 2u; // WA_CLICKACTIVE
static constexpr uint32_t kWin32SizeRestored = 0u;        // SIZE_RESTORED
static constexpr uint32_t kWin32SizeMinimized = 1u;       // SIZE_MINIMIZED
static constexpr uint32_t kWin32SizeMaximized = 2u;       // SIZE_MAXIMIZED
static constexpr uint32_t kWin32ErrorSuccess = 0u;
static constexpr uint32_t kWin32ErrorDeviceNotConnected = 1167u;

struct Win32Extent2D {
    uint32_t width = 0u;
    uint32_t height = 0u;

    [[nodiscard]] constexpr bool operator==(const Win32Extent2D&) const noexcept = default;
};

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

// Validates finite, strictly positive, in-range Win32 DPI scale [0.25x, 16.0x].
[[nodiscard]] inline Result<float> ValidateWin32DpiScale(float dpiScale) noexcept {
    if (!isfinite(dpiScale) || dpiScale <= 0.0f) {
        return Error{ErrorCode::InvalidArgument, "Win32.DisplayMetrics",
                     "Win32 DPI scale must be finite and positive"};
    }
    if (dpiScale < kWin32MinDpiScale || dpiScale > kWin32MaxDpiScale) {
        return Error{ErrorCode::InvalidArgument, "Win32.DisplayMetrics",
                     "Win32 DPI scale is outside supported bounds"};
    }
    return dpiScale;
}

// Validates integer Win32 DPI pair (96 = 1.0x), rejecting zero, anisotropic, or out-of-range DPI.
[[nodiscard]] inline Result<float> ConvertWin32DpiToScale(uint32_t dpiX, uint32_t dpiY) noexcept {
    if (dpiX == 0u || dpiY == 0u) {
        return Error{ErrorCode::InvalidArgument, "Win32.DisplayMetrics", "Win32 DPI must be positive"};
    }
    if (dpiX != dpiY) {
        return Error{ErrorCode::InvalidArgument, "Win32.DisplayMetrics", "Win32 DPI X/Y mismatch"};
    }
    if (dpiX < kWin32MinDpi || dpiX > kWin32MaxDpi) {
        return Error{ErrorCode::InvalidArgument, "Win32.DisplayMetrics",
                     "Win32 DPI is outside supported bounds"};
    }
    return static_cast<float>(dpiX) / static_cast<float>(kWin32DefaultDpi);
}

// Converts positive Win32 physical client dimensions to rounded logical dimensions (fail-closed on
// invalid scale, sub-1px collapse, or uint32 overflow).
[[nodiscard]] inline Result<Win32Extent2D> ConvertWin32PhysicalToLogicalExtent(
    uint32_t physicalWidth, uint32_t physicalHeight, float dpiScale) noexcept {
    if (physicalWidth == 0u || physicalHeight == 0u) {
        return Error{ErrorCode::InvalidArgument, "Win32.DisplayMetrics",
                     "Win32 physical client dimensions must be positive"};
    }
    const Result<float> validScale = ValidateWin32DpiScale(dpiScale);
    if (!validScale) {
        return validScale.GetError();
    }
    const double logicalWDouble = floor(static_cast<double>(physicalWidth) / static_cast<double>(dpiScale) + 0.5);
    const double logicalHDouble = floor(static_cast<double>(physicalHeight) / static_cast<double>(dpiScale) + 0.5);
    if (!isfinite(logicalWDouble) || !isfinite(logicalHDouble) ||
        logicalWDouble > static_cast<double>(UINT32_MAX) || logicalHDouble > static_cast<double>(UINT32_MAX)) {
        return Error{ErrorCode::Overflow, "Win32.DisplayMetrics",
                     "Win32 derived logical viewport dimensions overflow"};
    }
    if (logicalWDouble < 1.0 || logicalHDouble < 1.0) {
        return Error{ErrorCode::InvalidArgument, "Win32.DisplayMetrics",
                     "Win32 physical dimensions collapse below 1 logical pixel"};
    }
    return Win32Extent2D{static_cast<uint32_t>(logicalWDouble), static_cast<uint32_t>(logicalHDouble)};
}

// Converts positive logical viewport dimensions to rounded Win32 physical pixel dimensions.
[[nodiscard]] inline Result<Win32Extent2D> ConvertWin32LogicalToPhysicalExtent(
    uint32_t logicalWidth, uint32_t logicalHeight, float dpiScale) noexcept {
    if (logicalWidth == 0u || logicalHeight == 0u) {
        return Error{ErrorCode::InvalidArgument, "Win32.DisplayMetrics",
                     "Win32 logical viewport dimensions must be positive"};
    }
    const Result<float> validScale = ValidateWin32DpiScale(dpiScale);
    if (!validScale) {
        return validScale.GetError();
    }
    const double physWDouble = floor(static_cast<double>(logicalWidth) * static_cast<double>(dpiScale) + 0.5);
    const double physHDouble = floor(static_cast<double>(logicalHeight) * static_cast<double>(dpiScale) + 0.5);
    if (!isfinite(physWDouble) || !isfinite(physHDouble) ||
        physWDouble > static_cast<double>(UINT32_MAX) || physHDouble > static_cast<double>(UINT32_MAX)) {
        return Error{ErrorCode::Overflow, "Win32.DisplayMetrics",
                     "Win32 derived physical viewport dimensions overflow"};
    }
    if (physWDouble < 1.0 || physHDouble < 1.0) {
        return Error{ErrorCode::InvalidArgument, "Win32.DisplayMetrics",
                     "Win32 logical dimensions collapse below 1 physical pixel"};
    }
    return Win32Extent2D{static_cast<uint32_t>(physWDouble), static_cast<uint32_t>(physHDouble)};
}

// Converts physical-pixel safe-area insets into logical-pixel safe-area insets (fail-closed on
// invalid scale or non-finite/negative insets).
[[nodiscard]] inline Result<pal::DisplaySafeAreaInsets> ConvertWin32PhysicalSafeAreaToLogical(
    const pal::DisplaySafeAreaInsets& physicalSafeArea, float dpiScale) noexcept {
    const Result<float> validScale = ValidateWin32DpiScale(dpiScale);
    if (!validScale) {
        return validScale.GetError();
    }
    const float raw[4] = {
        physicalSafeArea.top, physicalSafeArea.bottom, physicalSafeArea.left, physicalSafeArea.right};
    float converted[4]{};
    const double invScale = 1.0 / static_cast<double>(dpiScale);
    for (size_t i = 0u; i < 4u; ++i) {
        if (!isfinite(raw[i]) || raw[i] < 0.0f) {
            return Error{ErrorCode::InvalidArgument, "Win32.DisplayMetrics",
                         "Win32 safe-area insets must be finite and non-negative"};
        }
        const double scaled = static_cast<double>(raw[i]) * invScale;
        const float value = static_cast<float>(scaled);
        if (!isfinite(value) || value < 0.0f) {
            return Error{ErrorCode::InvalidArgument, "Win32.DisplayMetrics",
                         "Win32 converted logical safe-area inset overflowed"};
        }
        converted[i] = value == 0.0f ? 0.0f : value;
    }
    return pal::DisplaySafeAreaInsets{converted[0], converted[1], converted[2], converted[3]};
}

[[nodiscard]] constexpr bool IsValidWin32DisplayOrientation(pal::DisplayOrientation orientation) noexcept {
    return orientation == pal::DisplayOrientation::Unknown ||
           orientation == pal::DisplayOrientation::Portrait ||
           orientation == pal::DisplayOrientation::PortraitUpsideDown ||
           orientation == pal::DisplayOrientation::LandscapeLeft ||
           orientation == pal::DisplayOrientation::LandscapeRight;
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

    // Immediately writes {0, 0} to all active slots (or all slots when forceAllSlots == true) without
    // unloading the XInput backend.
    void MuteAllSlotsNow(bool forceAllSlots = false) noexcept;

    // Zeroes any active motors on the backend and unloads any dynamically loaded XInput module.
    void Shutdown() noexcept;

    void ApplyMotorState(uint32_t slotIndex, uint64_t deviceGeneration, pal::HapticsMotorState motors) override;

    [[nodiscard]] bool IsAvailable() const noexcept { return m_setState != nullptr; }
    [[nodiscard]] bool OwnsLoadedLibrary() const noexcept { return m_module != nullptr; }
    [[nodiscard]] bool IsTestBackend() const noexcept { return m_isTestBackend; }
    [[nodiscard]] const char* BackendKind() const noexcept {
        if (m_setState == nullptr) {
            return "unavailable";
        }
        return m_isTestBackend ? "software_test_backend" : "xinput_dll";
    }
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
        uint64_t ignoredGeneration = 0u;
        return ConsumeSlotDisconnectedGeneration(slotIndex, ignoredGeneration);
    }
    [[nodiscard]] bool ConsumeSlotDisconnectedGeneration(uint32_t slotIndex,
                                                         uint64_t& outDeviceGeneration) noexcept {
        if (slotIndex >= pal::kMaxGamepadSlots || !m_slotDisconnected[slotIndex]) {
            outDeviceGeneration = 0u;
            return false;
        }
        outDeviceGeneration = m_disconnectedGeneration[slotIndex];
        m_slotDisconnected[slotIndex] = false;
        m_disconnectedGeneration[slotIndex] = 0u;
        return true;
    }
    void ClearSlotDisconnectedSignalIfGeneration(uint32_t slotIndex, uint64_t deviceGeneration) noexcept {
        if (slotIndex >= pal::kMaxGamepadSlots || !m_slotDisconnected[slotIndex]) {
            return;
        }
        if (deviceGeneration == 0u || m_disconnectedGeneration[slotIndex] == deviceGeneration) {
            m_slotDisconnected[slotIndex] = false;
            m_disconnectedGeneration[slotIndex] = 0u;
        }
    }

private:
    void* m_module = nullptr;
    Win32XInputSetStateFn m_setState = nullptr;
    bool m_isTestBackend = false;
    FixedArray<Win32XInputVibration, pal::kMaxGamepadSlots> m_lastApplied{};
    FixedArray<uint64_t, pal::kMaxGamepadSlots> m_lastGeneration{};
    FixedArray<uint32_t, pal::kMaxGamepadSlots> m_lastError{};
    FixedArray<bool, pal::kMaxGamepadSlots> m_slotDisconnected{};
    FixedArray<uint64_t, pal::kMaxGamepadSlots> m_disconnectedGeneration{};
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
    bool runtimeAppBound = false;
    uint64_t syncedRuntimeMetricsGeneration = 0u;
};

// Converts Win32 physical client dimensions + positive finite dpiScale + logical safe-area insets
// into a validated PAL DisplayMetricsSnapshot candidate (fail-closed on invalid/overflow/extreme-inset inputs).
[[nodiscard]] inline Result<pal::DisplayMetricsSnapshot> BuildWin32DisplayMetricsSnapshot(
    uint32_t physicalWidth, uint32_t physicalHeight, float dpiScale,
    const pal::DisplaySafeAreaInsets& safeArea = {}, uint32_t displayId = 0u,
    pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown) noexcept {
    if (!IsValidWin32DisplayOrientation(orientation)) {
        return Error{ErrorCode::InvalidArgument, "Win32.DisplayMetrics", "invalid Win32 display orientation"};
    }
    const Result<Win32Extent2D> logical =
        ConvertWin32PhysicalToLogicalExtent(physicalWidth, physicalHeight, dpiScale);
    if (!logical) {
        return logical.GetError();
    }

    pal::DisplayMetricsSnapshot candidate{};
    candidate.logicalWidth = logical.Value().width;
    candidate.logicalHeight = logical.Value().height;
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

// Converts logical viewport dimensions + positive finite dpiScale + logical safe-area insets
// into a validated PAL DisplayMetricsSnapshot candidate with matching rounded physical dimensions.
[[nodiscard]] inline Result<pal::DisplayMetricsSnapshot> BuildWin32DisplayMetricsFromLogical(
    uint32_t logicalWidth, uint32_t logicalHeight, float dpiScale,
    const pal::DisplaySafeAreaInsets& safeArea = {}, uint32_t displayId = 0u,
    pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown) noexcept {
    if (!IsValidWin32DisplayOrientation(orientation)) {
        return Error{ErrorCode::InvalidArgument, "Win32.DisplayMetrics", "invalid Win32 display orientation"};
    }
    const Result<Win32Extent2D> physical =
        ConvertWin32LogicalToPhysicalExtent(logicalWidth, logicalHeight, dpiScale);
    if (!physical) {
        return physical.GetError();
    }

    pal::DisplayMetricsSnapshot candidate{};
    candidate.logicalWidth = logicalWidth;
    candidate.logicalHeight = logicalHeight;
    candidate.physicalWidth = physical.Value().width;
    candidate.physicalHeight = physical.Value().height;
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

namespace detail {

template <class Fn>
struct Win32UnaryMemberArg;
template <class C, class R, class Arg>
struct Win32UnaryMemberArg<R (C::*)(Arg) noexcept> {
    using Type = Arg;
};
template <class C, class R, class Arg>
struct Win32UnaryMemberArg<R (C::*)(Arg)> {
    using Type = Arg;
};

template <class Fn>
struct Win32MotorApplyArg;
template <class C, class R, class A0, class A1, class A2>
struct Win32MotorApplyArg<R (C::*)(A0, A1, A2) noexcept> {
    using Type = A2;
};
template <class C, class R, class A0, class A1, class A2>
struct Win32MotorApplyArg<R (C::*)(A0, A1, A2)> {
    using Type = A2;
};

template <class T>
struct Win32RemovePointer {
    using Type = T;
};
template <class T>
struct Win32RemovePointer<T*> {
    using Type = T;
};

template <class RuntimeAppT>
[[nodiscard]] inline Result<uint64_t> SyncSnapshotToRuntimeApp(
    RuntimeAppT& app, const pal::DisplayMetricsSnapshot& snapshot, bool applyToSurface) noexcept {
    if (!app.IsInitialized()) {
        return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics",
                     "Runtime2DApp is not initialized for display metrics sync"};
    }
    using RuntimeSnapshotT = decltype(app.QueryDisplayMetrics());
    using RuntimeOrientationT = decltype(RuntimeSnapshotT{}.orientation);

    RuntimeSnapshotT candidate{};
    candidate.logicalWidth = snapshot.logicalWidth;
    candidate.logicalHeight = snapshot.logicalHeight;
    candidate.physicalWidth = snapshot.physicalWidth;
    candidate.physicalHeight = snapshot.physicalHeight;
    candidate.dpiScale = snapshot.dpiScale;
    candidate.safeArea.top = snapshot.safeArea.top;
    candidate.safeArea.bottom = snapshot.safeArea.bottom;
    candidate.safeArea.left = snapshot.safeArea.left;
    candidate.safeArea.right = snapshot.safeArea.right;
    candidate.orientation = static_cast<RuntimeOrientationT>(static_cast<uint8_t>(snapshot.orientation));
    candidate.displayId = snapshot.displayId;
    candidate.metricsGeneration = 0u;

    const Result<uint64_t> staged = app.StageDisplayMetrics(candidate);
    if (!staged) {
        return staged.GetError();
    }
    const auto committed = app.CommitDisplayMetrics(applyToSurface);
    if (!committed) {
        (void)app.RollbackDisplayMetrics();
        return committed.GetError();
    }
    return committed.Value().metricsGeneration;
}

template <class SinkBaseT, class MotorStateT, class OwnerT>
class Win32RuntimeHapticsSinkAdapter final : public SinkBaseT {
public:
    explicit Win32RuntimeHapticsSinkAdapter(OwnerT* owner) noexcept : m_owner(owner) {}

    void ApplyMotorState(uint32_t slotIndex, uint64_t deviceGeneration, MotorStateT motors) noexcept override {
        if (m_owner != nullptr) {
            m_owner->HandleBoundRuntimeMotorState(slotIndex, deviceGeneration, motors.lowFreqMotor,
                                                  motors.highFreqMotor);
        }
    }

private:
    OwnerT* m_owner = nullptr;
};

struct BoundRuntimeAppVTable {
    bool (*isInitialized)(const void* app) noexcept = nullptr;
    void (*detachSink)(void* app) noexcept = nullptr;
    void (*destroySink)(void* storage) noexcept = nullptr;
    Result<uint64_t> (*syncGamepadConnection)(void* app, uint32_t slotIndex, bool connected,
                                              uint64_t hostDeviceId, bool hapticsSupported) noexcept = nullptr;
    Result<void> (*triggerHaptics)(void* app, uint32_t slotIndex, float lowFreqMotor, float highFreqMotor,
                                   uint32_t durationMs, uint64_t expectedGeneration) noexcept = nullptr;
    Result<void> (*cancelSlotHaptics)(void* app, uint32_t slotIndex) noexcept = nullptr;
    void (*cancelAllHaptics)(void* app) noexcept = nullptr;
    Result<uint64_t> (*syncDisplayMetrics)(void* app, const pal::DisplayMetricsSnapshot& snapshot,
                                           bool applyToSurface) noexcept = nullptr;
};

} // namespace detail

// Host-side owner-thread coordinator bridging Win32 window/DPI/lifecycle events to Wave 11 PAL
// DisplayMetricsTransaction, PalHapticsController, and an optionally bound Runtime2DApp.
class WindowsDisplayHapticsBridge {
public:
    explicit WindowsDisplayHapticsBridge(pal::IHapticsSink* sink = nullptr) noexcept
        : m_sink(sink), m_haptics(sink) {}

    ~WindowsDisplayHapticsBridge() { Shutdown(); }

    WindowsDisplayHapticsBridge(const WindowsDisplayHapticsBridge&) = delete;
    WindowsDisplayHapticsBridge& operator=(const WindowsDisplayHapticsBridge&) = delete;
    WindowsDisplayHapticsBridge(WindowsDisplayHapticsBridge&&) = delete;
    WindowsDisplayHapticsBridge& operator=(WindowsDisplayHapticsBridge&&) = delete;

    void SetHapticsSink(pal::IHapticsSink* sink) noexcept {
        if (m_sink != nullptr && m_sink != sink) {
            FlushActiveRuntimeSlotsToZero();
        }
        m_sink = sink;
        m_haptics.SetSink(sink);
    }

    // --- Ready-to-wire Runtime2DApp adapter hooks (zero STL, zero heap allocation) ---

    // Binds an initialized Runtime2DApp (borrowing a non-owning reference until UnbindRuntime2DApp /
    // Shutdown). Attaches an inline IRuntimeHapticsSink adapter forwarding runtime haptics to m_sink
    // with fail-closed mute enforcement, and optionally syncs already-connected gamepads and committed
    // display metrics into the runtime surface.
    template <class RuntimeAppT>
    [[nodiscard]] Result<void> BindRuntime2DApp(RuntimeAppT& app, bool syncExistingState = true) noexcept {
        if (m_shutDown) {
            return Error{ErrorCode::InvalidState, "Win32.Bridge", "cannot bind Runtime2DApp after shutdown"};
        }
        if (!app.IsInitialized()) {
            return Error{ErrorCode::InvalidState, "Win32.Bridge",
                         "Runtime2DApp must be initialized before binding"};
        }

        using SinkPtrT = typename detail::Win32UnaryMemberArg<decltype(&RuntimeAppT::AttachHapticsSink)>::Type;
        using SinkBaseT = typename detail::Win32RemovePointer<SinkPtrT>::Type;
        using MotorStateT = typename detail::Win32MotorApplyArg<decltype(&SinkBaseT::ApplyMotorState)>::Type;
        using AdapterT = detail::Win32RuntimeHapticsSinkAdapter<SinkBaseT, MotorStateT, WindowsDisplayHapticsBridge>;

        static_assert(sizeof(AdapterT) <= sizeof(m_runtimeSinkStorage),
                      "inline runtime haptics sink adapter storage too small");
        static_assert(alignof(AdapterT) <= alignof(void*),
                      "inline runtime haptics sink adapter alignment exceeds storage");

        static constexpr detail::BoundRuntimeAppVTable kVTable{
            [](const void* rawApp) noexcept -> bool {
                return static_cast<const RuntimeAppT*>(rawApp)->IsInitialized();
            },
            [](void* rawApp) noexcept -> void {
                static_cast<RuntimeAppT*>(rawApp)->AttachHapticsSink(nullptr);
            },
            [](void* storage) noexcept -> void {
                static_cast<AdapterT*>(storage)->~AdapterT();
            },
            [](void* rawApp, uint32_t slotIndex, bool connected, uint64_t hostDeviceId,
               bool hapticsSupported) noexcept -> Result<uint64_t> {
                return static_cast<RuntimeAppT*>(rawApp)->SyncGamepadConnection(
                    slotIndex, connected, hostDeviceId, hapticsSupported);
            },
            [](void* rawApp, uint32_t slotIndex, float lowFreqMotor, float highFreqMotor, uint32_t durationMs,
               uint64_t expectedGeneration) noexcept -> Result<void> {
                return static_cast<RuntimeAppT*>(rawApp)->TriggerGamepadHaptics(
                    slotIndex, lowFreqMotor, highFreqMotor, durationMs, expectedGeneration);
            },
            [](void* rawApp, uint32_t slotIndex) noexcept -> Result<void> {
                return static_cast<RuntimeAppT*>(rawApp)->CancelGamepadHaptics(slotIndex);
            },
            [](void* rawApp) noexcept -> void {
                static_cast<RuntimeAppT*>(rawApp)->CancelAllGamepadHaptics();
            },
            [](void* rawApp, const pal::DisplayMetricsSnapshot& snapshot,
               bool applyToSurface) noexcept -> Result<uint64_t> {
                return detail::SyncSnapshotToRuntimeApp(*static_cast<RuntimeAppT*>(rawApp), snapshot,
                                                        applyToSurface);
            },
        };

        UnbindRuntime2DApp();

        AdapterT* adapter = ::new (static_cast<void*>(m_runtimeSinkStorage)) AdapterT(this);
        m_boundApp = &app;
        m_boundVTable = &kVTable;
        m_hasRuntimeSink = true;
        app.AttachHapticsSink(adapter);

        if (syncExistingState) {
            for (uint32_t slot = 0u; slot < pal::kMaxGamepadSlots; ++slot) {
                const pal::GamepadSlotState* state = m_haptics.Slot(slot);
                if (state != nullptr && state->connected) {
                    const Result<uint64_t> syncedSlot =
                        app.SyncGamepadConnection(slot, true, state->hostDeviceId, state->hapticsSupported);
                    if (syncedSlot) {
                        m_runtimeSlotGeneration[slot] = syncedSlot.Value();
                    }
                }
            }
            if (m_displayTx.HasCommittedDisplayMetrics()) {
                const Result<uint64_t> synced = SyncCommittedDisplayMetricsToSurface(true);
                if (!synced) {
                    UnbindRuntime2DApp();
                    return synced.GetError();
                }
            }
        }
        return {};
    }

    // Detaches the bound Runtime2DApp, cancelling any active runtime rumbles and guaranteeing
    // zero-motor writes before releasing the inline adapter.
    void UnbindRuntime2DApp() noexcept {
        if (m_boundApp != nullptr && m_boundVTable != nullptr) {
            if (m_boundVTable->isInitialized(m_boundApp)) {
                m_boundVTable->cancelAllHaptics(m_boundApp);
                m_boundVTable->detachSink(m_boundApp);
            }
            if (m_hasRuntimeSink && m_boundVTable->destroySink != nullptr) {
                m_boundVTable->destroySink(m_runtimeSinkStorage);
            }
        }
        m_boundApp = nullptr;
        m_boundVTable = nullptr;
        m_hasRuntimeSink = false;
        m_lastSyncedRuntimeMetricsGeneration = 0u;
        FlushActiveRuntimeSlotsToZero();
        for (uint32_t slot = 0u; slot < pal::kMaxGamepadSlots; ++slot) {
            m_runtimeSlotGeneration[slot] = 0u;
        }
    }

    [[nodiscard]] bool HasBoundRuntime2DApp() const noexcept {
        return m_boundApp != nullptr && m_boundVTable != nullptr && m_boundVTable->isInitialized(m_boundApp);
    }
    [[nodiscard]] uint64_t LastSyncedRuntimeMetricsGeneration() const noexcept {
        return m_lastSyncedRuntimeMetricsGeneration;
    }

    // Pushes the bridge's currently committed PAL DisplayMetricsSnapshot into the bound Runtime2DApp
    // through StageDisplayMetrics + CommitDisplayMetrics(applyToSurface), keeping QueryDisplayMetrics(),
    // SurfaceVersion(), and CurrentScreenLayout() atomically in sync (resolves CORE-09 B5 split-brain).
    [[nodiscard]] Result<uint64_t> SyncCommittedDisplayMetricsToSurface(bool applyToSurface = true) noexcept {
        if (m_shutDown) {
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics", "bridge is shut down"};
        }
        if (!HasBoundRuntime2DApp()) {
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics", "no initialized Runtime2DApp bound"};
        }
        if (!m_displayTx.HasCommittedDisplayMetrics()) {
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics",
                         "no committed display metrics to sync to Runtime2DApp"};
        }
        const Result<uint64_t> syncedGen = m_boundVTable->syncDisplayMetrics(
            m_boundApp, m_displayTx.CommittedDisplayMetrics(), applyToSurface);
        if (!syncedGen) {
            return syncedGen.GetError();
        }
        m_lastSyncedRuntimeMetricsGeneration = syncedGen.Value();
        return syncedGen;
    }

    // Stateless overload syncing the bridge's committed DisplayMetricsSnapshot to an explicit Runtime2DApp.
    template <class RuntimeAppT>
    [[nodiscard]] Result<uint64_t> SyncCommittedDisplayMetricsToSurface(
        RuntimeAppT& app, bool applyToSurface = true) noexcept {
        if (m_shutDown) {
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics", "bridge is shut down"};
        }
        if (!m_displayTx.HasCommittedDisplayMetrics()) {
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics",
                         "no committed display metrics to sync to Runtime2DApp"};
        }
        const Result<uint64_t> syncedGen =
            detail::SyncSnapshotToRuntimeApp(app, m_displayTx.CommittedDisplayMetrics(), applyToSurface);
        if (!syncedGen) {
            return syncedGen.GetError();
        }
        m_lastSyncedRuntimeMetricsGeneration = syncedGen.Value();
        return syncedGen;
    }

    // Atomically applies a staged display metrics transaction to an optional host resize hook (e.g.
    // D3D12 swapchain resize) AND the bound Runtime2DApp before committing the bridge transaction.
    // Any failure rolls back the staged transaction with zero committed state mutation.
    template <class ResizeFn>
    [[nodiscard]] Result<pal::DisplayMetricsSnapshot> CommitDisplayMetricsToBoundRuntime(
        ResizeFn&& resizeFn, bool applyToSurface = true) noexcept {
        if (m_shutDown) {
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics", "bridge is shut down"};
        }
        if (!HasBoundRuntime2DApp()) {
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics", "no initialized Runtime2DApp bound"};
        }
        const pal::DisplayMetricsSnapshot* pending = m_displayTx.PendingDisplayMetrics();
        if (pending == nullptr) {
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics",
                         "no staged display metrics to commit"};
        }
        const Result<void> resized = resizeFn(*pending);
        if (!resized) {
            (void)RollbackDisplayMetrics();
            return resized.GetError();
        }
        const Result<uint64_t> syncedGen =
            m_boundVTable->syncDisplayMetrics(m_boundApp, *pending, applyToSurface);
        if (!syncedGen) {
            (void)RollbackDisplayMetrics();
            return syncedGen.GetError();
        }
        const Result<pal::DisplayMetricsSnapshot> committed = CommitDisplayMetrics();
        if (!committed) {
            return committed.GetError();
        }
        m_lastSyncedRuntimeMetricsGeneration = syncedGen.Value();
        return committed;
    }

    [[nodiscard]] Result<pal::DisplayMetricsSnapshot> CommitDisplayMetricsToBoundRuntime(
        bool applyToSurface = true) noexcept {
        return CommitDisplayMetricsToBoundRuntime(
            [](const pal::DisplayMetricsSnapshot&) noexcept -> Result<void> { return {}; }, applyToSurface);
    }

    // Routes a bounded rumble request through the bound Runtime2DApp (enforcing bridge mute/shutdown
    // invariants and Runtime2DApp's stale-generation rejection).
    [[nodiscard]] Result<void> TriggerBoundRuntimeHaptics(const pal::HapticsPulseRequest& request) noexcept {
        if (m_shutDown) {
            return Error{ErrorCode::InvalidState, "Win32.Haptics", "haptics bridge is shut down"};
        }
        if (!HasBoundRuntime2DApp()) {
            return Error{ErrorCode::InvalidState, "Win32.Haptics", "no initialized Runtime2DApp bound"};
        }
        if (IsHapticsMuted()) {
            return Error{ErrorCode::InvalidState, "Win32.Haptics", "haptics bridge is muted"};
        }
        return m_boundVTable->triggerHaptics(m_boundApp, request.slotIndex, request.lowFreqMotor,
                                             request.highFreqMotor, request.durationMs,
                                             request.expectedGeneration);
    }

    // Internal callback invoked by Win32RuntimeHapticsSinkAdapter whenever the bound Runtime2DApp
    // writes motor state. Fail-closed: never emits non-zero motors while muted or shut down, and
    // avoids spurious writes when already muted and inactive.
    void HandleBoundRuntimeMotorState(uint32_t slotIndex, uint64_t deviceGeneration, float lowFreqMotor,
                                      float highFreqMotor) noexcept {
        if (slotIndex >= pal::kMaxGamepadSlots) {
            return;
        }
        const bool wasActive = m_runtimeSlotActive[slotIndex];
        pal::HapticsMotorState effective{lowFreqMotor, highFreqMotor};
        if (m_shutDown || IsHapticsMuted()) {
            effective = {};
            if (!wasActive) {
                m_runtimeSlotGeneration[slotIndex] = deviceGeneration;
                return;
            }
        }
        m_runtimeSlotActive[slotIndex] = effective.IsActive();
        m_runtimeSlotGeneration[slotIndex] = deviceGeneration;
        if (m_sink != nullptr) {
            m_sink->ApplyMotorState(slotIndex, deviceGeneration, effective);
        }
    }

    // --- DisplayMetricsTransaction bridge ---

    [[nodiscard]] Result<uint64_t> StageDisplayMetrics(const pal::DisplayMetricsSnapshot& candidate) noexcept {
        if (m_shutDown) {
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics", "bridge is shut down"};
        }
        return m_displayTx.StageDisplayMetrics(candidate);
    }

    [[nodiscard]] Result<uint64_t> StageWin32Metrics(
        uint32_t physicalWidth, uint32_t physicalHeight, float dpiScale,
        const pal::DisplaySafeAreaInsets& safeArea = {}, uint32_t displayId = 0u,
        pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown) noexcept {
        if (m_shutDown) {
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics", "bridge is shut down"};
        }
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
        if (m_shutDown) {
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics", "bridge is shut down"};
        }
        const Result<float> dpiScale = ConvertWin32DpiToScale(dpiX, dpiY);
        if (!dpiScale) {
            return dpiScale.GetError();
        }
        return StageWin32Metrics(physicalWidth, physicalHeight, dpiScale.Value(), safeArea, displayId, orientation);
    }

    // Deterministic WM_DPICHANGED transaction handler: validates DPI + suggested physical client rect
    // and stages atomically without mutating committed geometry.
    [[nodiscard]] Result<uint64_t> OnWin32DpiChanged(
        uint32_t dpiX, uint32_t dpiY, uint32_t suggestedPhysicalWidth, uint32_t suggestedPhysicalHeight,
        const pal::DisplaySafeAreaInsets& safeArea, uint32_t displayId = 0u,
        pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown) noexcept {
        const Result<uint64_t> staged = StageWin32DpiMetrics(
            suggestedPhysicalWidth, suggestedPhysicalHeight, dpiX, dpiY, safeArea, displayId, orientation);
        if (staged) {
            m_pendingDpiX = dpiX;
            m_pendingDpiY = dpiY;
        }
        return staged;
    }

    [[nodiscard]] Result<uint64_t> OnWin32DpiChanged(
        uint32_t dpiX, uint32_t dpiY, uint32_t suggestedPhysicalWidth, uint32_t suggestedPhysicalHeight,
        uint32_t displayId = 0u, pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown) noexcept {
        return OnWin32DpiChanged(dpiX, dpiY, suggestedPhysicalWidth, suggestedPhysicalHeight, ActiveSafeArea(),
                                 displayId, orientation);
    }

    // Deterministic WM_DISPLAYCHANGE transaction handler: validates monitor/resolution change and
    // stages atomically without mutating committed geometry.
    [[nodiscard]] Result<uint64_t> OnWin32DisplayChange(
        uint32_t clientPhysicalWidth, uint32_t clientPhysicalHeight, uint32_t effectiveDpiX,
        uint32_t effectiveDpiY, const pal::DisplaySafeAreaInsets& safeArea, uint32_t displayId = 0u,
        pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown) noexcept {
        return StageWin32DpiMetrics(clientPhysicalWidth, clientPhysicalHeight, effectiveDpiX, effectiveDpiY,
                                    safeArea, displayId, orientation);
    }

    [[nodiscard]] Result<uint64_t> OnWin32DisplayChange(
        uint32_t clientPhysicalWidth, uint32_t clientPhysicalHeight, uint32_t effectiveDpiX,
        uint32_t effectiveDpiY, uint32_t displayId = 0u,
        pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown) noexcept {
        return OnWin32DisplayChange(clientPhysicalWidth, clientPhysicalHeight, effectiveDpiX, effectiveDpiY,
                                    ActiveSafeArea(), displayId, orientation);
    }

    // Deterministic WM_SIZE transaction handler combining immediate minimize/zero-extent haptics mute
    // with fail-closed DisplayMetricsTransaction staging for restored/maximized client extents.
    [[nodiscard]] Result<uint64_t> OnWin32SizeTransaction(
        uint32_t sizeType, uint32_t clientPhysicalWidth, uint32_t clientPhysicalHeight,
        uint32_t effectiveDpiX, uint32_t effectiveDpiY, const pal::DisplaySafeAreaInsets& safeArea,
        uint32_t displayId = 0u, pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown) noexcept {
        OnWin32Size(sizeType, clientPhysicalWidth, clientPhysicalHeight);
        if (m_shutDown) {
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics", "bridge is shut down"};
        }
        if (sizeType == kWin32SizeMinimized) {
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics",
                         "window minimized; display metrics stage skipped"};
        }
        if (clientPhysicalWidth == 0u || clientPhysicalHeight == 0u) {
            return Error{ErrorCode::InvalidArgument, "Win32.DisplayMetrics",
                         "WM_SIZE client dimensions must be positive"};
        }
        return StageWin32DpiMetrics(clientPhysicalWidth, clientPhysicalHeight, effectiveDpiX, effectiveDpiY,
                                    safeArea, displayId, orientation);
    }

    [[nodiscard]] Result<uint64_t> OnWin32SizeTransaction(
        uint32_t sizeType, uint32_t clientPhysicalWidth, uint32_t clientPhysicalHeight,
        uint32_t effectiveDpiX, uint32_t effectiveDpiY, uint32_t displayId = 0u,
        pal::DisplayOrientation orientation = pal::DisplayOrientation::Unknown) noexcept {
        return OnWin32SizeTransaction(sizeType, clientPhysicalWidth, clientPhysicalHeight, effectiveDpiX,
                                      effectiveDpiY, ActiveSafeArea(), displayId, orientation);
    }

    [[nodiscard]] uint32_t PendingDpiX() const noexcept { return m_pendingDpiX; }
    [[nodiscard]] uint32_t PendingDpiY() const noexcept { return m_pendingDpiY; }

    // Stages an update that changes only the logical safe-area insets against the active committed viewport.
    [[nodiscard]] Result<uint64_t> StageSafeAreaUpdate(const pal::DisplaySafeAreaInsets& safeArea) noexcept {
        if (m_shutDown) {
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics", "bridge is shut down"};
        }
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
        if (m_shutDown) {
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics", "bridge is shut down"};
        }
        const Result<pal::DisplayMetricsSnapshot> committed = m_displayTx.CommitDisplayMetrics();
        if (committed) {
            m_pendingDpiX = 0u;
            m_pendingDpiY = 0u;
        }
        return committed;
    }

    bool RollbackDisplayMetrics() noexcept {
        m_pendingDpiX = 0u;
        m_pendingDpiY = 0u;
        return m_displayTx.RollbackDisplayMetrics();
    }

    // Atomic stage -> applyFn(pending) -> commit (or automatic rollback on apply failure).
    // Ensures display metrics commit atomically with monotonic metricsGeneration before input/camera queries.
    template <class ApplyFn>
    [[nodiscard]] Result<pal::DisplayMetricsSnapshot> ApplyAndCommitDisplayMetrics(
        const pal::DisplayMetricsSnapshot& candidate, ApplyFn&& applyFn) noexcept {
        if (m_shutDown) {
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics", "bridge is shut down"};
        }
        const Result<uint64_t> staged = m_displayTx.StageDisplayMetrics(candidate);
        if (!staged) {
            return staged.GetError();
        }
        const pal::DisplayMetricsSnapshot* pending = m_displayTx.PendingDisplayMetrics();
        if (pending == nullptr) {
            (void)RollbackDisplayMetrics();
            return Error{ErrorCode::InvalidState, "Win32.DisplayMetrics",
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
        const Result<uint64_t> gen = m_haptics.ConnectGamepad(slotIndex, hostDeviceId, hapticsSupported);
        if (!gen) {
            return gen;
        }
        if (HasBoundRuntime2DApp()) {
            const Result<uint64_t> runtimeGen =
                m_boundVTable->syncGamepadConnection(m_boundApp, slotIndex, true, hostDeviceId, hapticsSupported);
            if (runtimeGen) {
                m_runtimeSlotGeneration[slotIndex] = runtimeGen.Value();
            }
        }
        return gen;
    }

    [[nodiscard]] Result<uint64_t> DisconnectGamepad(uint32_t slotIndex) noexcept {
        const Result<uint64_t> gen = m_haptics.DisconnectGamepad(slotIndex);
        if (slotIndex < pal::kMaxGamepadSlots) {
            if (HasBoundRuntime2DApp()) {
                const Result<uint64_t> runtimeGen =
                    m_boundVTable->syncGamepadConnection(m_boundApp, slotIndex, false, 0u, false);
                if (runtimeGen) {
                    m_runtimeSlotGeneration[slotIndex] = runtimeGen.Value();
                }
            }
            if (m_runtimeSlotActive[slotIndex]) {
                if (m_sink != nullptr) {
                    m_sink->ApplyMotorState(slotIndex, m_runtimeSlotGeneration[slotIndex],
                                            pal::HapticsMotorState{});
                }
                m_runtimeSlotActive[slotIndex] = false;
            }
        }
        return gen;
    }

    // Explicitly cycles disconnect -> connect on a gamepad slot so deviceGeneration strictly advances
    // even when reconnecting the same hostDeviceId, guaranteeing stale-generation pulses fail with StaleLease.
    [[nodiscard]] Result<uint64_t> ReconnectGamepad(uint32_t slotIndex, uint64_t hostDeviceId = 0u,
                                                    bool hapticsSupported = true) noexcept {
        if (m_shutDown) {
            return Error{ErrorCode::InvalidState, "Win32.Haptics", "haptics bridge is shut down"};
        }
        const Result<uint64_t> disconnected = DisconnectGamepad(slotIndex);
        if (!disconnected) {
            return disconnected;
        }
        return ConnectGamepad(slotIndex, hostDeviceId, hapticsSupported);
    }

    [[nodiscard]] Result<void> RequestPulse(const pal::HapticsPulseRequest& request) noexcept {
        if (m_shutDown) {
            return Error{ErrorCode::InvalidState, "Win32.Haptics", "haptics bridge is shut down"};
        }
        return m_haptics.RequestPulse(request);
    }

    [[nodiscard]] Result<void> CancelSlot(uint32_t slotIndex) noexcept {
        const Result<void> res = m_haptics.CancelSlot(slotIndex);
        if (slotIndex < pal::kMaxGamepadSlots) {
            if (HasBoundRuntime2DApp()) {
                (void)m_boundVTable->cancelSlotHaptics(m_boundApp, slotIndex);
            }
            if (m_runtimeSlotActive[slotIndex]) {
                if (m_sink != nullptr) {
                    m_sink->ApplyMotorState(slotIndex, m_runtimeSlotGeneration[slotIndex],
                                            pal::HapticsMotorState{});
                }
                m_runtimeSlotActive[slotIndex] = false;
            }
        }
        return res;
    }

    void CancelAllHaptics() noexcept {
        m_haptics.CancelAll();
        if (HasBoundRuntime2DApp()) {
            m_boundVTable->cancelAllHaptics(m_boundApp);
        }
        FlushActiveRuntimeSlotsToZero();
    }

    [[nodiscard]] Result<void> TickHaptics(double unscaledDtSeconds) noexcept {
        return m_haptics.Tick(unscaledDtSeconds);
    }

    // Reconciles hardware disconnect notifications reported by Win32XInputHapticsSink.
    // Generation-checked so a stale disconnect error from an old device cannot spuriously drop a newer
    // reconnected controller on the same slot.
    void ReconcileSinkDisconnects(Win32XInputHapticsSink& sink) noexcept {
        for (uint32_t slot = 0u; slot < pal::kMaxGamepadSlots; ++slot) {
            uint64_t discGen = 0u;
            if (!sink.ConsumeSlotDisconnectedGeneration(slot, discGen)) {
                continue;
            }
            const pal::GamepadSlotState* state = m_haptics.Slot(slot);
            const bool bridgeMatches =
                state != nullptr && state->connected && (discGen == 0u || state->deviceGeneration == discGen);
            const bool runtimeMatches =
                HasBoundRuntime2DApp() &&
                (discGen == 0u || m_runtimeSlotGeneration[slot] == 0u || m_runtimeSlotGeneration[slot] == discGen);
            if (bridgeMatches || runtimeMatches) {
                (void)DisconnectGamepad(slot);
                sink.ClearSlotDisconnectedSignalIfGeneration(slot, discGen);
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
    void OnWin32KillFocus() noexcept { OnFocusLost(true); }
    void OnWin32SetFocus() noexcept { OnFocusLost(false); }

    // WM_ACTIVATEAPP bridge: wParam == FALSE immediately mutes via Background; wParam == TRUE clears
    // app-deactivation mute while preserving any other active mute reasons.
    void OnWin32ActivateApp(bool activated) noexcept {
        if (m_shutDown) {
            return;
        }
        m_appInactive = !activated;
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

    // WM_DESTROY / WM_CLOSE explicit bridge.
    void OnWin32Destroy() noexcept { Shutdown(); }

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
        m_appInactive = inactive;
        SyncHapticsMuteState();
    }

    // Idempotent shutdown: immediately mutes haptics, cancels all active rumble with zero-motor writes
    // (on both bridge and bound Runtime2DApp), disconnects all slots, detaches any bound Runtime2DApp,
    // and keeps haptics muted against any late requests.
    void Shutdown() noexcept {
        if (m_shutDown) {
            return;
        }
        m_shutDown = true;
        m_focusLost = true;
        m_occluded = true;
        m_minimized = true;
        m_inactive = true;
        m_appInactive = true;
        m_haptics.SyncSuspendState(true, m_paused, true, true);
        m_haptics.CancelAll();
        if (HasBoundRuntime2DApp()) {
            m_boundVTable->cancelAllHaptics(m_boundApp);
            for (uint32_t slot = 0u; slot < pal::kMaxGamepadSlots; ++slot) {
                (void)m_boundVTable->syncGamepadConnection(m_boundApp, slot, false, 0u, false);
            }
        }
        for (uint32_t slot = 0u; slot < pal::kMaxGamepadSlots; ++slot) {
            (void)m_haptics.DisconnectGamepad(slot);
        }
        UnbindRuntime2DApp();
        (void)RollbackDisplayMetrics();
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
        diag.runtimeAppBound = HasBoundRuntime2DApp();
        diag.syncedRuntimeMetricsGeneration = m_lastSyncedRuntimeMetricsGeneration;
        return diag;
    }

private:
    void FlushActiveRuntimeSlotsToZero() noexcept {
        for (uint32_t slot = 0u; slot < pal::kMaxGamepadSlots; ++slot) {
            if (m_runtimeSlotActive[slot]) {
                if (m_sink != nullptr) {
                    m_sink->ApplyMotorState(slot, m_runtimeSlotGeneration[slot], pal::HapticsMotorState{});
                }
                m_runtimeSlotActive[slot] = false;
            }
        }
    }

    void SyncHapticsMuteState() noexcept {
        const bool occluded = m_occluded || m_minimized;
        const bool background = m_inactive || m_appInactive || m_shutDown;
        m_haptics.SyncSuspendState(m_focusLost, m_paused, occluded, background);
        if (m_haptics.IsMuted()) {
            if (HasBoundRuntime2DApp()) {
                m_boundVTable->cancelAllHaptics(m_boundApp);
            }
            FlushActiveRuntimeSlotsToZero();
        }
    }

    pal::IHapticsSink* m_sink = nullptr;
    pal::DisplayMetricsTransaction m_displayTx{};
    pal::PalHapticsController m_haptics{};
    void* m_boundApp = nullptr;
    const detail::BoundRuntimeAppVTable* m_boundVTable = nullptr;
    alignas(void*) uint8_t m_runtimeSinkStorage[sizeof(void*) * 4u]{};
    bool m_hasRuntimeSink = false;
    uint64_t m_lastSyncedRuntimeMetricsGeneration = 0u;
    FixedArray<bool, pal::kMaxGamepadSlots> m_runtimeSlotActive{};
    FixedArray<uint64_t, pal::kMaxGamepadSlots> m_runtimeSlotGeneration{};
    uint32_t m_pendingDpiX = 0u;
    uint32_t m_pendingDpiY = 0u;
    bool m_focusLost = false;
    bool m_paused = false;
    bool m_occluded = false;
    bool m_minimized = false;
    bool m_inactive = false;
    bool m_appInactive = false;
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
