#pragma once

#include <stdint.h>

namespace nova::rhi::vulkan {

// Bits are scoped to a single instance or a single adapter. Never combine
// features or queue capabilities reported by different physical devices.
enum Requirement : uint32_t {
    Loader13 = 1u << 0,
    Surface = 1u << 1,
    AndroidSurface = 1u << 2,
    SurfaceCapabilities2 = 1u << 3,
    SurfaceMaintenance = 1u << 4,
    DebugUtils = 1u << 5,
    ValidationLayer = 1u << 6,
    SyncValidation = 1u << 7,
    Device13 = 1u << 8,
    Swapchain = 1u << 9,
    SwapchainMaintenance = 1u << 10,
    PresentFences = 1u << 11,
    DynamicRendering = 1u << 12,
    Synchronization2 = 1u << 13,
    Timeline = 1u << 14,
    GraphicsPresent = 1u << 15,
    Depth32 = 1u << 16,
    Loader11 = 1u << 17,
    Device11 = 1u << 18,
    SurfaceColor = 1u << 19,
    Rgba8 = 1u << 20,
    R8 = 1u << 21,
};

// Keep the admission policy testable on hosts without Android or Vulkan headers.
constexpr uint32_t kVersion11 = 0x00401000u;
constexpr uint32_t kVersion13 = 0x00403000u;
constexpr uint32_t kInstance = Loader11 | Surface | AndroidSurface;
constexpr uint32_t kEnhancedInstance = Loader13 | SurfaceCapabilities2 | SurfaceMaintenance;
constexpr uint32_t kValidation = ValidationLayer | DebugUtils | SyncValidation;
constexpr uint32_t kDevice = Device11 | Swapchain | GraphicsPresent | Depth32 | SurfaceColor | Rgba8 | R8;
constexpr uint32_t kEnhancedDevice = Device13 | SwapchainMaintenance | PresentFences | DynamicRendering |
                                     Synchronization2 | Timeline;

constexpr bool AtLeast(uint32_t version, uint32_t minimum) noexcept {
    // Android uses Vulkan variant zero. A different variant is not a newer Vulkan version.
    return (version >> 29) == 0 && version >= minimum;
}

constexpr uint32_t MissingInstance(uint32_t available, bool validate) noexcept {
    return (kInstance | (validate ? kValidation : 0u)) & ~available;
}

struct Adapter {
    uint32_t apiVersion = 0;
    uint32_t driverVersion = 0;
    uint32_t vendorId = 0;
    uint32_t deviceId = 0;
    uint32_t available = 0;
    uint32_t family = UINT32_MAX;
    bool supportsDepth24Stencil8 = false;

    constexpr void ObserveQueue(uint32_t index, bool graphics, bool present) noexcept {
        if (family == UINT32_MAX && graphics && present) {
            family = index;
            available |= GraphicsPresent;
        }
    }
    [[nodiscard]] constexpr uint32_t Missing() const noexcept { return kDevice & ~available; }
    [[nodiscard]] constexpr uint32_t MissingEnhanced() const noexcept { return kEnhancedDevice & ~available; }
};

enum class Stage : uint8_t { Loader, Instance, Validation, Surface, Adapters, LogicalDevice, Dispatch, Allocator, Ready };

struct Startup {
    static constexpr uint32_t kMaxAdapters = 16;
    Stage stage = Stage::Loader;
    uint32_t loaderVersion = 0;
    uint32_t instanceVersion = 0;
    uint32_t enabledVersion = 0;
    uint32_t availableInstance = 0;
    uint32_t missingInstance = 0;
    uint32_t adapterCount = 0;
    uint32_t examined = 0;
    uint32_t eligible = 0;
    uint32_t selected = UINT32_MAX;
    bool enhanced = false;
    Adapter adapters[kMaxAdapters]{};

    constexpr void CheckInstance(uint32_t available, bool validate) noexcept {
        availableInstance = available & ~(Loader11 | Loader13);
        if (AtLeast(loaderVersion, kVersion11)) {
            availableInstance |= Loader11;
        }
        if (AtLeast(loaderVersion, kVersion13)) {
            availableInstance |= Loader13;
        }
        missingInstance = MissingInstance(availableInstance, validate);
        instanceVersion = 0;
        if (missingInstance & Loader11) {
            stage = Stage::Loader;
        } else if (missingInstance & kInstance) {
            stage = Stage::Instance;
        } else if (missingInstance & kValidation) {
            stage = Stage::Validation;
        } else {
            stage = Stage::Instance;
            instanceVersion = (availableInstance & kEnhancedInstance) == kEnhancedInstance ? kVersion13 : kVersion11;
        }
    }

    constexpr void Record(Adapter adapter) noexcept {
        if (stage != Stage::Adapters || !instanceVersion || missingInstance || examined >= kMaxAdapters) {
            return;
        }
        if (adapter.family == UINT32_MAX) {
            adapter.available &= ~GraphicsPresent;
        }
        adapter.available &= ~(Device11 | Device13);
        if (AtLeast(adapter.apiVersion, kVersion11)) {
            adapter.available |= Device11;
        }
        if (AtLeast(adapter.apiVersion, kVersion13)) {
            adapter.available |= Device13;
        }
        if (adapter.Missing() == 0) {
            const bool complete = instanceVersion == kVersion13 && adapter.MissingEnhanced() == 0;
            // Keep enumeration order within a tier. A later complete device
            // supersedes a basic one, without borrowing features across adapters.
            if (eligible == 0 || (complete && !enhanced)) {
                selected = examined;
                enhanced = complete;
                enabledVersion = complete ? kVersion13 : kVersion11;
            }
            ++eligible;
        }
        adapters[examined++] = adapter;
    }

    [[nodiscard]] constexpr bool CanCreateDevice() const noexcept {
        return stage == Stage::Adapters && instanceVersion && !missingInstance && examined == adapterCount &&
               selected < examined;
    }
};

} // namespace nova::rhi::vulkan
