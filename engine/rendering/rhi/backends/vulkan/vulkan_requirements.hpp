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
constexpr uint32_t kVersion12 = 0x00402000u;
constexpr uint32_t kVersion13 = 0x00403000u;
constexpr uint32_t kMaxVerifiedVersion = kVersion13;

constexpr uint32_t kInstance = Loader11 | Surface | AndroidSurface;
constexpr uint32_t kModernInstance = Loader13;
constexpr uint32_t kPresentMaintenanceInstance = SurfaceCapabilities2 | SurfaceMaintenance;
constexpr uint32_t kEnhancedInstance = kModernInstance | kPresentMaintenanceInstance;
constexpr uint32_t kValidation = ValidationLayer | DebugUtils | SyncValidation;
constexpr uint32_t kDevice = Device11 | Swapchain | GraphicsPresent | Depth32 | SurfaceColor | Rgba8 | R8;
constexpr uint32_t kModernDevice = Device13 | DynamicRendering | Synchronization2 | Timeline;
constexpr uint32_t kPresentMaintenanceDevice = SwapchainMaintenance | PresentFences;
constexpr uint32_t kEnhancedDevice = kModernDevice | kPresentMaintenanceDevice;

// RFC-0017 3-tier execution paths plus explicit Unready state before Stage::Ready.
enum class ExecutionPath : uint8_t {
    Unready = 0,
    Classic = 1,
    Modern = 2,
    Enhanced = 3,
};

// Validation-mode path override. Release mode permits Auto only.
enum class PathRequest : uint8_t {
    Auto = 0,
    Classic = 1,
    Modern = 2,
    Enhanced = 3,
};

// Explicit capability query status. Unqueried must never be reported as Unsupported.
enum class QueryState : uint8_t {
    Unqueried = 0,
    Supported = 1,
    Unsupported = 2,
    QueryFailed = 3,
};

enum RestrictionReason : uint32_t {
    RestrictionNone = 0u,
    RestrictionBelowVulkan13 = 1u << 0,
    RestrictionAboveVulkan13Clamped = 1u << 1,
    RestrictionMissingPresentMaintenanceInstance = 1u << 2,
    RestrictionMissingPresentMaintenanceDevice = 1u << 3,
    RestrictionMissingModernRenderFeatures = 1u << 4,
    RestrictionFeatureQueryUnavailable = 1u << 5,
    RestrictionForcedPathRequested = 1u << 6,
    RestrictionForcedPathRejectedRelease = 1u << 7,
    RestrictionForcedPathUnsupported = 1u << 8,
    RestrictionMissingBaseRequirements = 1u << 9,
    RestrictionAdapterQueryFailed = 1u << 10,
};

constexpr bool IsVariantZero(uint32_t version) noexcept {
    // Android uses Vulkan variant zero. A different variant is not a newer Vulkan version.
    return (version >> 29) == 0;
}

constexpr bool AtLeast(uint32_t version, uint32_t minimum) noexcept {
    return IsVariantZero(version) && version >= minimum;
}

constexpr uint32_t EffectiveApiVersion(uint32_t reported, uint32_t platformCap = 0u) noexcept {
    if (!IsVariantZero(reported)) {
        return 0u;
    }
    if (platformCap == 0u) {
        return reported;
    }
    if (!IsVariantZero(platformCap)) {
        return 0u;
    }
    return reported < platformCap ? reported : platformCap;
}

constexpr uint8_t PathRank(ExecutionPath path) noexcept {
    return static_cast<uint8_t>(path);
}

constexpr ExecutionPath RequestedExecutionPath(PathRequest request) noexcept {
    switch (request) {
        case PathRequest::Classic: return ExecutionPath::Classic;
        case PathRequest::Modern: return ExecutionPath::Modern;
        case PathRequest::Enhanced: return ExecutionPath::Enhanced;
        case PathRequest::Auto:
        default: return ExecutionPath::Unready;
    }
}

constexpr bool UsesModernRendering(ExecutionPath path) noexcept {
    return path == ExecutionPath::Modern || path == ExecutionPath::Enhanced;
}

constexpr bool UsesPresentFences(ExecutionPath path) noexcept {
    return path == ExecutionPath::Enhanced;
}

constexpr const char* PathName(ExecutionPath path) noexcept {
    switch (path) {
        case ExecutionPath::Classic: return "classic";
        case ExecutionPath::Modern: return "modern";
        case ExecutionPath::Enhanced: return "enhanced";
        case ExecutionPath::Unready:
        default: return "unready";
    }
}

constexpr const char* PathRequestName(PathRequest request) noexcept {
    switch (request) {
        case PathRequest::Classic: return "classic";
        case PathRequest::Modern: return "modern";
        case PathRequest::Enhanced: return "enhanced";
        case PathRequest::Auto:
        default: return "auto";
    }
}

constexpr const char* QueryStateName(QueryState state) noexcept {
    switch (state) {
        case QueryState::Supported: return "supported";
        case QueryState::Unsupported: return "unsupported";
        case QueryState::QueryFailed: return "query_failed";
        case QueryState::Unqueried:
        default: return "unqueried";
    }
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

    // Explicit query states keep Unqueried and QueryFailed distinct from Unsupported.
    QueryState deviceExtensionsQuery = QueryState::Unqueried;
    QueryState swapchainExt = QueryState::Unqueried;
    QueryState swapchainMaintenanceExt = QueryState::Unqueried;
    QueryState dynamicRendering = QueryState::Unqueried;
    QueryState synchronization2 = QueryState::Unqueried;
    QueryState timelineSemaphore = QueryState::Unqueried;
    QueryState presentFences = QueryState::Unqueried;
    QueryState queueQuery = QueryState::Unqueried;
    QueryState surfaceQuery = QueryState::Unqueried;

    // Independent per-adapter resolution results.
    ExecutionPath supportedPath = ExecutionPath::Unready;
    ExecutionPath candidatePath = ExecutionPath::Unready;
    uint32_t restrictionReasons = RestrictionNone;

    constexpr void ObserveQueue(uint32_t index, bool graphics, bool present) noexcept {
        if (family == UINT32_MAX && graphics && present) {
            family = index;
            available |= GraphicsPresent;
        }
    }

    constexpr void SetExtensionStates(QueryState swapchain, QueryState swapchainMaintenance) noexcept {
        deviceExtensionsQuery =
            (swapchain == QueryState::QueryFailed || swapchainMaintenance == QueryState::QueryFailed)
                ? QueryState::QueryFailed
                : QueryState::Supported;
        swapchainExt = swapchain;
        swapchainMaintenanceExt = swapchainMaintenance;
        if (swapchain == QueryState::Supported) {
            available |= Swapchain;
        } else {
            available &= ~Swapchain;
        }
        if (swapchainMaintenance == QueryState::Supported) {
            available |= SwapchainMaintenance;
        } else {
            available &= ~SwapchainMaintenance;
        }
    }

    constexpr void SetRenderFeatureStates(QueryState dr, QueryState sync2, QueryState tl) noexcept {
        dynamicRendering = dr;
        synchronization2 = sync2;
        timelineSemaphore = tl;
        if (dr == QueryState::Supported) {
            available |= DynamicRendering;
        } else {
            available &= ~DynamicRendering;
        }
        if (sync2 == QueryState::Supported) {
            available |= Synchronization2;
        } else {
            available &= ~Synchronization2;
        }
        if (tl == QueryState::Supported) {
            available |= Timeline;
        } else {
            available &= ~Timeline;
        }
    }

    constexpr void SetPresentFenceState(QueryState fence) noexcept {
        presentFences = fence;
        if (fence == QueryState::Supported) {
            available |= PresentFences;
        } else {
            available &= ~PresentFences;
        }
    }

    [[nodiscard]] constexpr uint32_t Missing() const noexcept { return kDevice & ~available; }
    [[nodiscard]] constexpr uint32_t MissingModern() const noexcept { return kModernDevice & ~available; }
    [[nodiscard]] constexpr uint32_t MissingPresentMaintenance() const noexcept {
        return kPresentMaintenanceDevice & ~available;
    }
    [[nodiscard]] constexpr uint32_t MissingEnhanced() const noexcept { return kEnhancedDevice & ~available; }

    [[nodiscard]] constexpr uint32_t FeatureStatesMask(QueryState state) const noexcept {
        uint32_t mask = 0u;
        if (swapchainExt == state) {
            mask |= Swapchain;
        }
        if (swapchainMaintenanceExt == state) {
            mask |= SwapchainMaintenance;
        }
        if (dynamicRendering == state) {
            mask |= DynamicRendering;
        }
        if (synchronization2 == state) {
            mask |= Synchronization2;
        }
        if (timelineSemaphore == state) {
            mask |= Timeline;
        }
        if (presentFences == state) {
            mask |= PresentFences;
        }
        return mask;
    }

    [[nodiscard]] constexpr uint32_t SupportedFeaturesMask() const noexcept {
        return FeatureStatesMask(QueryState::Supported);
    }
    [[nodiscard]] constexpr uint32_t UnsupportedFeaturesMask() const noexcept {
        return FeatureStatesMask(QueryState::Unsupported);
    }
    [[nodiscard]] constexpr uint32_t UnqueriedFeaturesMask() const noexcept {
        return FeatureStatesMask(QueryState::Unqueried);
    }
    [[nodiscard]] constexpr uint32_t FailedQueryFeaturesMask() const noexcept {
        return FeatureStatesMask(QueryState::QueryFailed);
    }
    [[nodiscard]] constexpr bool HasFailedFeatureQuery() const noexcept {
        return dynamicRendering == QueryState::QueryFailed || synchronization2 == QueryState::QueryFailed ||
               timelineSemaphore == QueryState::QueryFailed || presentFences == QueryState::QueryFailed;
    }
    [[nodiscard]] constexpr bool HasFailedBaseQuery() const noexcept {
        return deviceExtensionsQuery == QueryState::QueryFailed || queueQuery == QueryState::QueryFailed ||
               surfaceQuery == QueryState::QueryFailed;
    }
    [[nodiscard]] constexpr bool HasFailedQuery() const noexcept {
        return HasFailedBaseQuery() || HasFailedFeatureQuery();
    }
};

enum class Stage : uint8_t { Loader, Instance, Validation, Surface, Adapters, LogicalDevice, Dispatch, Allocator, Ready };

struct Startup {
    static constexpr uint32_t kMaxAdapters = 16;
    Stage stage = Stage::Loader;
    Stage firstFailedStage = Stage::Loader;
    bool hasFailure = false;
    uint32_t deviceGeneration = 0;
    uint32_t loaderVersion = 0;
    uint32_t platformApiVersion = 0;
    uint32_t instanceVersion = 0;
    uint32_t enabledVersion = 0;
    uint32_t availableInstance = 0;
    uint32_t missingInstance = 0;
    uint32_t enabledInstanceExtensions = 0;
    uint32_t enabledDeviceFeatures = 0;
    uint32_t restrictionReasons = RestrictionNone;
    uint32_t adapterCount = 0;
    uint32_t examined = 0;
    uint32_t eligible = 0;
    uint32_t baseEligible = 0;
    uint32_t selected = UINT32_MAX;
    bool validationMode = false;
    bool enhanced = false;
    PathRequest requestedPath = PathRequest::Auto;
    ExecutionPath candidatePath = ExecutionPath::Unready;
    ExecutionPath finalPolicy = ExecutionPath::Unready;
    QueryState instanceExtensionsQuery = QueryState::Unqueried;
    QueryState validationLayerQuery = QueryState::Unqueried;
    QueryState surfaceCapabilities2Ext = QueryState::Unqueried;
    QueryState surfaceMaintenanceExt = QueryState::Unqueried;
    Adapter adapters[kMaxAdapters]{};

    constexpr void ResetForRebuild() noexcept {
        const PathRequest req = requestedPath;
        const uint32_t cap = platformApiVersion;
        const uint32_t nextGen = deviceGeneration + 1u;
        *this = Startup{};
        requestedPath = req;
        platformApiVersion = cap;
        deviceGeneration = nextGen;
    }

    constexpr void FailAt(Stage failedStage) noexcept {
        if (!hasFailure) {
            firstFailedStage = failedStage;
            hasFailure = true;
        }
        stage = failedStage;
        finalPolicy = ExecutionPath::Unready;
    }

    constexpr void MarkReady() noexcept {
        if (!hasFailure && candidatePath != ExecutionPath::Unready) {
            stage = Stage::Ready;
            finalPolicy = candidatePath;
        }
    }

    [[nodiscard]] constexpr bool HasPresentMaintenanceInstance() const noexcept {
        return instanceVersion == kVersion13 &&
               (availableInstance & kPresentMaintenanceInstance) == kPresentMaintenanceInstance;
    }

    [[nodiscard]] constexpr bool CandidateUsesModernRendering() const noexcept {
        return nova::rhi::vulkan::UsesModernRendering(candidatePath);
    }

    [[nodiscard]] constexpr bool CandidateUsesPresentFences() const noexcept {
        return nova::rhi::vulkan::UsesPresentFences(candidatePath);
    }

    [[nodiscard]] constexpr bool UsesModernRendering() const noexcept {
        return nova::rhi::vulkan::UsesModernRendering(finalPolicy);
    }

    [[nodiscard]] constexpr bool UsesPresentFences() const noexcept {
        return nova::rhi::vulkan::UsesPresentFences(finalPolicy);
    }

    [[nodiscard]] constexpr uint32_t InstanceExtensionsToEnable() const noexcept {
        if (!instanceVersion || missingInstance || hasFailure) {
            return 0u;
        }
        uint32_t mask = Surface | AndroidSurface;
        if (validationMode) {
            mask |= DebugUtils | SyncValidation;
        }
        if (HasPresentMaintenanceInstance()) {
            mask |= kPresentMaintenanceInstance;
        }
        return mask;
    }

    [[nodiscard]] constexpr uint32_t DeviceExtensionsToEnable() const noexcept {
        switch (candidatePath) {
            case ExecutionPath::Enhanced: return Swapchain | SwapchainMaintenance;
            case ExecutionPath::Modern:
            case ExecutionPath::Classic: return Swapchain;
            case ExecutionPath::Unready:
            default: return 0u;
        }
    }

    [[nodiscard]] constexpr uint32_t DeviceFeaturesToEnable() const noexcept {
        switch (candidatePath) {
            case ExecutionPath::Enhanced: return Swapchain | kEnhancedDevice;
            case ExecutionPath::Modern: return Swapchain | kModernDevice;
            case ExecutionPath::Classic: return Device11 | Swapchain;
            case ExecutionPath::Unready:
            default: return 0u;
        }
    }

    constexpr void CheckInstance(uint32_t available, bool validate) noexcept {
        CheckInstance(available, validate, requestedPath);
    }

    constexpr void CheckInstance(uint32_t available, bool validate, PathRequest request) noexcept {
        validationMode = validate;
        requestedPath = request;
        restrictionReasons = RestrictionNone;
        availableInstance = available & ~(Loader11 | Loader13);
        const uint32_t effectiveLoader = EffectiveApiVersion(loaderVersion, platformApiVersion);
        if (AtLeast(effectiveLoader, kVersion11)) {
            availableInstance |= Loader11;
        }
        if (AtLeast(effectiveLoader, kVersion13)) {
            availableInstance |= Loader13;
        }
        if (surfaceCapabilities2Ext == QueryState::Unqueried && (availableInstance & SurfaceCapabilities2)) {
            surfaceCapabilities2Ext = QueryState::Supported;
        }
        if (surfaceMaintenanceExt == QueryState::Unqueried && (availableInstance & SurfaceMaintenance)) {
            surfaceMaintenanceExt = QueryState::Supported;
        }
        missingInstance = MissingInstance(availableInstance, validate);
        instanceVersion = 0;
        enabledVersion = 0;
        enhanced = false;
        candidatePath = ExecutionPath::Unready;
        finalPolicy = ExecutionPath::Unready;
        if (missingInstance & Loader11) {
            FailAt(Stage::Loader);
        } else if (missingInstance & kInstance) {
            FailAt(Stage::Instance);
        } else if (missingInstance & kValidation) {
            FailAt(Stage::Validation);
        } else if (!validate && request != PathRequest::Auto) {
            // Release mode is auto-only per RFC-0017 §3.
            restrictionReasons |= RestrictionForcedPathRejectedRelease;
            FailAt(Stage::Validation);
        } else {
            stage = Stage::Instance;
            if (AtLeast(effectiveLoader, kVersion13)) {
                // Decouple instance API version from optional surface maintenance extensions.
                instanceVersion = kVersion13;
                if (effectiveLoader > kMaxVerifiedVersion) {
                    restrictionReasons |= RestrictionAboveVulkan13Clamped;
                }
                if ((availableInstance & kPresentMaintenanceInstance) != kPresentMaintenanceInstance) {
                    restrictionReasons |= RestrictionMissingPresentMaintenanceInstance;
                }
            } else {
                instanceVersion = kVersion11;
                restrictionReasons |= RestrictionBelowVulkan13;
            }
        }
    }

    constexpr void Record(Adapter adapter) noexcept {
        if (stage != Stage::Adapters || !instanceVersion || missingInstance || hasFailure || examined >= kMaxAdapters) {
            return;
        }
        if (adapter.family == UINT32_MAX) {
            adapter.available &= ~GraphicsPresent;
        }
        adapter.available &= ~(Device11 | Device13);
        const uint32_t effectiveDevice = EffectiveApiVersion(adapter.apiVersion, platformApiVersion);
        if (AtLeast(effectiveDevice, kVersion11)) {
            adapter.available |= Device11;
        }
        if (AtLeast(effectiveDevice, kVersion13)) {
            adapter.available |= Device13;
        }

        // Reconcile explicit QueryState fields with available bits while keeping Unqueried distinct from Unsupported.
        auto reconcile = [&](QueryState& state, uint32_t bit) {
            if (state == QueryState::Supported) {
                adapter.available |= bit;
            } else if (state == QueryState::Unsupported || state == QueryState::QueryFailed) {
                adapter.available &= ~bit;
            } else if (adapter.available & bit) {
                state = QueryState::Supported;
            }
        };
        reconcile(adapter.swapchainExt, Swapchain);
        reconcile(adapter.swapchainMaintenanceExt, SwapchainMaintenance);
        reconcile(adapter.dynamicRendering, DynamicRendering);
        reconcile(adapter.synchronization2, Synchronization2);
        reconcile(adapter.timelineSemaphore, Timeline);
        reconcile(adapter.presentFences, PresentFences);

        adapter.supportedPath = ExecutionPath::Unready;
        adapter.candidatePath = ExecutionPath::Unready;
        adapter.restrictionReasons = RestrictionNone;

        if (adapter.HasFailedQuery()) {
            adapter.restrictionReasons |= RestrictionAdapterQueryFailed;
        }
        if (adapter.HasFailedFeatureQuery()) {
            adapter.restrictionReasons |= RestrictionFeatureQueryUnavailable;
        }
        const uint32_t effectiveLoader = EffectiveApiVersion(loaderVersion, platformApiVersion);
        if (effectiveDevice > kMaxVerifiedVersion || effectiveLoader > kMaxVerifiedVersion) {
            adapter.restrictionReasons |= RestrictionAboveVulkan13Clamped;
        }
        if (!AtLeast(effectiveDevice, kVersion13) || instanceVersion < kVersion13) {
            adapter.restrictionReasons |= RestrictionBelowVulkan13;
        }
        if (instanceVersion == kVersion13 && !HasPresentMaintenanceInstance()) {
            adapter.restrictionReasons |= RestrictionMissingPresentMaintenanceInstance;
        }

        if (adapter.Missing() != 0 || adapter.HasFailedBaseQuery()) {
            adapter.restrictionReasons |= RestrictionMissingBaseRequirements;
            if (eligible == 0) {
                restrictionReasons |= adapter.restrictionReasons;
            }
        } else {
            ++baseEligible;
            const bool modernRender = instanceVersion == kVersion13 && adapter.MissingModern() == 0;
            const bool enhancedComplete =
                modernRender && HasPresentMaintenanceInstance() && adapter.MissingPresentMaintenance() == 0;
            if (enhancedComplete) {
                adapter.supportedPath = ExecutionPath::Enhanced;
            } else if (modernRender) {
                adapter.supportedPath = ExecutionPath::Modern;
                if (adapter.MissingPresentMaintenance() != 0) {
                    adapter.restrictionReasons |= RestrictionMissingPresentMaintenanceDevice;
                }
            } else {
                adapter.supportedPath = ExecutionPath::Classic;
                if (instanceVersion == kVersion13 && AtLeast(effectiveDevice, kVersion13) &&
                    adapter.MissingModern() != 0) {
                    adapter.restrictionReasons |= RestrictionMissingModernRenderFeatures;
                }
            }

            if (requestedPath == PathRequest::Auto) {
                adapter.candidatePath = adapter.supportedPath;
            } else {
                const ExecutionPath forced = RequestedExecutionPath(requestedPath);
                if (PathRank(adapter.supportedPath) >= PathRank(forced)) {
                    adapter.candidatePath = forced;
                    if (PathRank(forced) < PathRank(adapter.supportedPath)) {
                        adapter.restrictionReasons |= RestrictionForcedPathRequested;
                    }
                } else {
                    adapter.candidatePath = ExecutionPath::Unready;
                    adapter.restrictionReasons |= RestrictionForcedPathUnsupported;
                }
            }

            if (adapter.candidatePath != ExecutionPath::Unready) {
                // Candidate priority: enhanced > modern > classic.
                // Keep enumeration order within a tier without borrowing features across adapters.
                if (eligible == 0 || PathRank(adapter.candidatePath) > PathRank(candidatePath)) {
                    selected = examined;
                    candidatePath = adapter.candidatePath;
                    enhanced = (candidatePath == ExecutionPath::Enhanced);
                    enabledVersion = nova::rhi::vulkan::UsesModernRendering(candidatePath) ? kVersion13 : kVersion11;
                    restrictionReasons = adapter.restrictionReasons;
                }
                ++eligible;
            } else if (eligible == 0) {
                restrictionReasons |= adapter.restrictionReasons;
            }
        }
        adapters[examined++] = adapter;
    }

    [[nodiscard]] constexpr bool CanCreateDevice() const noexcept {
        return stage == Stage::Adapters && !hasFailure && instanceVersion && !missingInstance &&
               examined == adapterCount && selected < examined && candidatePath != ExecutionPath::Unready;
    }
};

} // namespace nova::rhi::vulkan
