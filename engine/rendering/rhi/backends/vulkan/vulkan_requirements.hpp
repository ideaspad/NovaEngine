#pragma once

#include <stddef.h>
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
constexpr uint32_t kMinValidApiVersion = 0x00400000u; // Vulkan 1.0.0 (variant 0)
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
constexpr uint32_t kKnownInstanceRequirements = kInstance | kEnhancedInstance | kValidation;
constexpr uint32_t kKnownDeviceRequirements = kDevice | kEnhancedDevice;
constexpr uint32_t kKnownRequirements = kKnownInstanceRequirements | kKnownDeviceRequirements;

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
    return (version >> 29) == 0u;
}

constexpr uint32_t ApiVariant(uint32_t version) noexcept { return version >> 29; }
constexpr uint32_t ApiMajor(uint32_t version) noexcept { return (version >> 22) & 0x7Fu; }
constexpr uint32_t ApiMinor(uint32_t version) noexcept { return (version >> 12) & 0x3FFu; }
constexpr uint32_t ApiPatch(uint32_t version) noexcept { return version & 0xFFFu; }

constexpr bool IsValidApiVersion(uint32_t version) noexcept {
    return IsVariantZero(version) && version >= kMinValidApiVersion;
}

constexpr bool IsKnownPathRequest(PathRequest request) noexcept {
    return static_cast<uint8_t>(request) <= static_cast<uint8_t>(PathRequest::Enhanced);
}

constexpr bool IsKnownQueryState(QueryState state) noexcept {
    return static_cast<uint8_t>(state) <= static_cast<uint8_t>(QueryState::QueryFailed);
}

constexpr bool AtLeast(uint32_t version, uint32_t minimum) noexcept {
    return IsValidApiVersion(version) && IsValidApiVersion(minimum) && version >= minimum;
}

constexpr uint32_t EffectiveApiVersion(uint32_t reported, uint32_t platformCap = 0u) noexcept {
    if (!IsValidApiVersion(reported)) {
        return 0u;
    }
    if (platformCap == 0u) {
        return reported;
    }
    if (!IsValidApiVersion(platformCap)) {
        return 0u;
    }
    return reported < platformCap ? reported : platformCap;
}

enum class ExtensionGateStatus : uint8_t {
    Ok = 0,
    InvalidList,
    UnknownEntry,
    DuplicateEntry,
    MissingRequired,
};

struct ExtensionGateReport {
    ExtensionGateStatus status = ExtensionGateStatus::Ok;
    uint32_t offendingIndex = UINT32_MAX;
    uint32_t acceptedMask = 0u;
    uint32_t missingMask = 0u;
};

constexpr ExtensionGateReport ValidateRequirementList(const uint32_t* requested, uint32_t count,
                                                      uint32_t knownMask, uint32_t availableMask) noexcept {
    ExtensionGateReport report{};
    if (count > 0u && requested == nullptr) {
        report.status = ExtensionGateStatus::InvalidList;
        return report;
    }
    uint32_t seen = 0u;
    for (uint32_t i = 0u; i < count; ++i) {
        const uint32_t bit = requested[i];
        const bool isSingleBit = bit != 0u && (bit & (bit - 1u)) == 0u;
        if (!isSingleBit || (bit & ~knownMask) != 0u) {
            report.status = ExtensionGateStatus::UnknownEntry;
            report.offendingIndex = i;
            return report;
        }
        if ((seen & bit) != 0u) {
            report.status = ExtensionGateStatus::DuplicateEntry;
            report.offendingIndex = i;
            return report;
        }
        seen |= bit;
    }
    report.acceptedMask = seen & availableMask;
    report.missingMask = seen & ~availableMask;
    if (report.missingMask != 0u) {
        report.status = ExtensionGateStatus::MissingRequired;
    }
    return report;
}

constexpr bool CStringsEqual(const char* a, const char* b) noexcept {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    size_t i = 0u;
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) {
            return false;
        }
        ++i;
    }
    return a[i] == b[i];
}

constexpr ExtensionGateReport ValidateExtensionNames(const char* const* names, uint32_t count) noexcept {
    ExtensionGateReport report{};
    if (count > 0u && names == nullptr) {
        report.status = ExtensionGateStatus::InvalidList;
        return report;
    }
    for (uint32_t i = 0u; i < count; ++i) {
        if (names[i] == nullptr || names[i][0] == '\0') {
            report.status = ExtensionGateStatus::InvalidList;
            report.offendingIndex = i;
            return report;
        }
        for (uint32_t j = 0u; j < i; ++j) {
            if (CStringsEqual(names[j], names[i])) {
                report.status = ExtensionGateStatus::DuplicateEntry;
                report.offendingIndex = i;
                return report;
            }
        }
    }
    return report;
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
        if (index != UINT32_MAX && family == UINT32_MAX && graphics && present) {
            family = index;
            available |= GraphicsPresent;
        }
    }

    constexpr void SetExtensionStates(QueryState swapchain, QueryState swapchainMaintenance) noexcept {
        const QueryState cleanSwapchain = IsKnownQueryState(swapchain) ? swapchain : QueryState::QueryFailed;
        const QueryState cleanMaint =
            IsKnownQueryState(swapchainMaintenance) ? swapchainMaintenance : QueryState::QueryFailed;
        if (cleanSwapchain == QueryState::QueryFailed || cleanMaint == QueryState::QueryFailed) {
            deviceExtensionsQuery = QueryState::QueryFailed;
        } else if (cleanSwapchain == QueryState::Unqueried && cleanMaint == QueryState::Unqueried) {
            deviceExtensionsQuery = QueryState::Unqueried;
        } else {
            deviceExtensionsQuery = QueryState::Supported;
        }
        swapchainExt = cleanSwapchain;
        swapchainMaintenanceExt = cleanMaint;
        if (cleanSwapchain == QueryState::Supported) {
            available |= Swapchain;
        } else {
            available &= ~Swapchain;
        }
        if (cleanMaint == QueryState::Supported) {
            available |= SwapchainMaintenance;
        } else {
            available &= ~SwapchainMaintenance;
        }
    }

    constexpr void SetRenderFeatureStates(QueryState dr, QueryState sync2, QueryState tl) noexcept {
        dynamicRendering = IsKnownQueryState(dr) ? dr : QueryState::QueryFailed;
        synchronization2 = IsKnownQueryState(sync2) ? sync2 : QueryState::QueryFailed;
        timelineSemaphore = IsKnownQueryState(tl) ? tl : QueryState::QueryFailed;
        if (dynamicRendering == QueryState::Supported) {
            available |= DynamicRendering;
        } else {
            available &= ~DynamicRendering;
        }
        if (synchronization2 == QueryState::Supported) {
            available |= Synchronization2;
        } else {
            available &= ~Synchronization2;
        }
        if (timelineSemaphore == QueryState::Supported) {
            available |= Timeline;
        } else {
            available &= ~Timeline;
        }
    }

    constexpr void SetPresentFenceState(QueryState fence) noexcept {
        presentFences = IsKnownQueryState(fence) ? fence : QueryState::QueryFailed;
        if (presentFences == QueryState::Supported) {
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
        return !IsKnownQueryState(dynamicRendering) || !IsKnownQueryState(synchronization2) ||
               !IsKnownQueryState(timelineSemaphore) || !IsKnownQueryState(presentFences) ||
               dynamicRendering == QueryState::QueryFailed || synchronization2 == QueryState::QueryFailed ||
               timelineSemaphore == QueryState::QueryFailed || presentFences == QueryState::QueryFailed;
    }
    [[nodiscard]] constexpr bool HasFailedBaseQuery() const noexcept {
        return !IsKnownQueryState(deviceExtensionsQuery) || !IsKnownQueryState(queueQuery) ||
               !IsKnownQueryState(surfaceQuery) || !IsKnownQueryState(swapchainExt) ||
               !IsKnownQueryState(swapchainMaintenanceExt) || deviceExtensionsQuery == QueryState::QueryFailed ||
               queueQuery == QueryState::QueryFailed || surfaceQuery == QueryState::QueryFailed ||
               swapchainExt == QueryState::QueryFailed || swapchainMaintenanceExt == QueryState::QueryFailed;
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
        const uint32_t nextGen = (deviceGeneration == UINT32_MAX) ? 1u : (deviceGeneration + 1u);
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
        if (!hasFailure && instanceVersion != 0u && missingInstance == 0u && selected < examined &&
            examined == adapterCount && candidatePath != ExecutionPath::Unready) {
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
        if (hasFailure) {
            return;
        }
        validationMode = validate;
        requestedPath = request;
        restrictionReasons = RestrictionNone;
        const bool hasUnknownInstanceBits = (available & ~kKnownInstanceRequirements) != 0u;
        availableInstance = available & kKnownInstanceRequirements & ~(Loader11 | Loader13);
        const uint32_t effectiveLoader = EffectiveApiVersion(loaderVersion, platformApiVersion);
        if (AtLeast(effectiveLoader, kVersion11)) {
            availableInstance |= Loader11;
        }
        if (AtLeast(effectiveLoader, kVersion13)) {
            availableInstance |= Loader13;
        }
        auto reconcileInstanceExt = [&](QueryState& state, uint32_t bit) {
            if (!IsKnownQueryState(state)) {
                state = QueryState::QueryFailed;
                availableInstance &= ~bit;
            } else if (state == QueryState::Supported) {
                availableInstance |= bit;
            } else if (state == QueryState::Unsupported || state == QueryState::QueryFailed) {
                availableInstance &= ~bit;
            } else if ((availableInstance & bit) != 0u) {
                state = QueryState::Supported;
            }
        };
        reconcileInstanceExt(surfaceCapabilities2Ext, SurfaceCapabilities2);
        reconcileInstanceExt(surfaceMaintenanceExt, SurfaceMaintenance);
        const bool badInstanceExtQuery =
            !IsKnownQueryState(instanceExtensionsQuery) || instanceExtensionsQuery == QueryState::QueryFailed;
        const bool badValidationQuery =
            validate && (!IsKnownQueryState(validationLayerQuery) || validationLayerQuery == QueryState::QueryFailed);
        missingInstance = MissingInstance(availableInstance, validate);
        instanceVersion = 0;
        enabledVersion = 0;
        enhanced = false;
        candidatePath = ExecutionPath::Unready;
        finalPolicy = ExecutionPath::Unready;
        if (missingInstance & Loader11) {
            FailAt(Stage::Loader);
        } else if (hasUnknownInstanceBits || badInstanceExtQuery || (missingInstance & kInstance)) {
            if (hasUnknownInstanceBits || badInstanceExtQuery) {
                restrictionReasons |= RestrictionMissingBaseRequirements;
            }
            FailAt(Stage::Instance);
        } else if (badValidationQuery || (missingInstance & kValidation)) {
            if (badValidationQuery) {
                restrictionReasons |= RestrictionMissingBaseRequirements;
            }
            FailAt(Stage::Validation);
        } else if (!IsKnownPathRequest(request)) {
            restrictionReasons |= RestrictionForcedPathUnsupported;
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
        const bool hasUnknownDeviceBits = (adapter.available & ~kKnownDeviceRequirements) != 0u;
        adapter.available &= kKnownDeviceRequirements;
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
            if (!IsKnownQueryState(state)) {
                state = QueryState::QueryFailed;
                adapter.available &= ~bit;
            } else if (state == QueryState::Supported) {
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

        if (hasUnknownDeviceBits || adapter.Missing() != 0 || adapter.HasFailedBaseQuery()) {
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
                // ADR-0028 / RFC-0015: auto selects the same two paths in production and validation.
                // Keep Modern as a capability, available only to an explicit validation request.
                adapter.candidatePath = enhancedComplete ? ExecutionPath::Enhanced : ExecutionPath::Classic;
            } else if (!IsKnownPathRequest(requestedPath)) {
                adapter.candidatePath = ExecutionPath::Unready;
                adapter.restrictionReasons |= RestrictionForcedPathUnsupported;
            } else {
                const ExecutionPath forced = RequestedExecutionPath(requestedPath);
                if (forced != ExecutionPath::Unready && PathRank(adapter.supportedPath) >= PathRank(forced)) {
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
                // Rank the chosen path, not raw capability. Keep enumeration order within a tier.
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
