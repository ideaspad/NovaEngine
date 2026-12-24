#pragma once

// Strictly zero-STL (ADR-0012) public iOS/Metal host entrypoint and lifecycle/display/haptics hooks.

#include <stdint.h>

namespace nova::ios_host {

struct IosDisplayHapticsDiagnostics;

enum class Lifecycle : uint32_t {
    Boot = 0u,
    Background = 1u,
    Foreground = 2u,
    Terminate = 3u,
    LowMemory = 4u,
    Orientation = 5u,
    WillResignActive = 6u,
    DidBecomeActive = 7u,
    AudioSessionInterrupted = 8u,
    AudioSessionResumed = 9u,
    ControllerConnected = 10u,
    ControllerDisconnected = 11u,
};
using LifecycleHook = void (*)(uint32_t);

int Run(int argc, char** argv, LifecycleHook hook);

// Main-thread Wave 13 DisplayMetricsTransaction & auto-mute haptics queries/controls.
[[nodiscard]] bool RequestHapticsPulse(uint32_t slotIndex, float lowFreqMotor, float highFreqMotor,
                                       uint32_t durationMs, uint64_t expectedGeneration = 0u) noexcept;
void CancelAllHaptics() noexcept;
[[nodiscard]] bool IsHapticsMuted() noexcept;
[[nodiscard]] uint64_t DisplayMetricsGeneration() noexcept;
[[nodiscard]] uint32_t ActiveRefreshRateHz() noexcept;
[[nodiscard]] bool QueryDisplayHapticsDiagnostics(IosDisplayHapticsDiagnostics& outDiag) noexcept;

} // namespace nova::ios_host
