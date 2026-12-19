#include "vulkan_requirements.hpp"

#include <stdio.h>

namespace {
using namespace nova::rhi::vulkan;

constexpr uint32_t kVersion10 = 0x00400000u;
constexpr uint32_t kVersion14 = 0x00404000u;
constexpr uint32_t kAllInstance = kInstance | kEnhancedInstance | kValidation;
constexpr uint32_t kAllDevice = kDevice | kEnhancedDevice;
constexpr uint32_t kModernOnlyDevice = kDevice | kModernDevice;

constexpr Startup Begin(uint32_t loader, uint32_t available, bool validate = false,
                        PathRequest request = PathRequest::Auto, uint32_t platformCap = 0u) {
    Startup state{};
    state.deviceGeneration = 1u;
    state.loaderVersion = loader;
    state.platformApiVersion = platformCap;
    state.CheckInstance(available, validate, request);
    if (state.instanceVersion && !state.hasFailure) {
        state.stage = Stage::Adapters;
    }
    return state;
}

constexpr Adapter Candidate(uint32_t apiVersion, uint32_t available) {
    Adapter adapter{};
    adapter.apiVersion = apiVersion;
    adapter.available = available;
    adapter.ObserveQueue(3, true, (available & GraphicsPresent) != 0);
    return adapter;
}

constexpr bool CheckInstanceGates() {
    static_assert(MissingInstance(kInstance, false) == 0);
    static_assert(MissingInstance(kAllInstance, true) == 0);
    static_assert(MissingInstance(kInstance, true) == kValidation);
    static_assert(Begin(kVersion10, kAllInstance).stage == Stage::Loader);
    static_assert(Begin(kVersion10, kAllInstance).firstFailedStage == Stage::Loader);
    static_assert(Begin(kVersion10, kAllInstance).hasFailure);
    static_assert(Begin(kVersion10, kAllInstance).missingInstance == Loader11);
    static_assert(Begin(kVersion13 | (1u << 29), kAllInstance).stage == Stage::Loader);

    for (uint32_t bit = 1; bit <= Loader11; bit <<= 1) {
        if ((bit & (kInstance | kValidation)) == 0) {
            continue;
        }
        const uint32_t loader = bit == Loader11 ? kVersion10 : kVersion13;
        Startup state = Begin(loader, kAllInstance & ~bit, true);
        const auto expected = bit == Loader11 ? Stage::Loader
                                              : ((bit & kInstance) ? Stage::Instance : Stage::Validation);
        state.adapterCount = 1;
        state.Record(Candidate(kVersion13, kAllDevice));
        if (state.stage != expected || !state.hasFailure || state.firstFailedStage != expected ||
            state.missingInstance != bit || state.CanCreateDevice() ||
            MissingInstance(kAllInstance & ~bit, false) != (bit & kInstance)) {
            return false;
        }
        state.stage = Stage::Adapters;
        if (state.CanCreateDevice()) {
            return false;
        }
    }

    // Decouple instance API version from optional surface maintenance extensions:
    // Loader 1.3 without SurfaceCapabilities2 or SurfaceMaintenance still requests 1.3.
    const Startup noSurfaceMaint = Begin(kVersion13, kInstance);
    if (noSurfaceMaint.instanceVersion != kVersion13 || noSurfaceMaint.hasFailure ||
        noSurfaceMaint.HasPresentMaintenanceInstance() ||
        (noSurfaceMaint.restrictionReasons & RestrictionMissingPresentMaintenanceInstance) == 0u ||
        (noSurfaceMaint.InstanceExtensionsToEnable() & kPresentMaintenanceInstance) != 0u ||
        (noSurfaceMaint.InstanceExtensionsToEnable() & (Surface | AndroidSurface)) != (Surface | AndroidSurface)) {
        return false;
    }

    // Loader 1.2 stays at baseline 1.1; Loader 1.4 clamps to verified 1.3.
    const Startup loader12 = Begin(kVersion12, kAllInstance);
    if (loader12.instanceVersion != kVersion11 || (loader12.restrictionReasons & RestrictionBelowVulkan13) == 0u) {
        return false;
    }
    const Startup loader14 = Begin(kVersion14, kAllInstance);
    if (loader14.instanceVersion != kVersion13 || loader14.loaderVersion != kVersion14 ||
        (loader14.restrictionReasons & RestrictionAboveVulkan13Clamped) == 0u) {
        return false;
    }

    // Android platform API cap narrows instance version without mutating reported loaderVersion.
    const Startup capped11 = Begin(kVersion13, kAllInstance, false, PathRequest::Auto, kVersion11);
    if (capped11.instanceVersion != kVersion11 || capped11.loaderVersion != kVersion13 ||
        (capped11.restrictionReasons & RestrictionBelowVulkan13) == 0u) {
        return false;
    }
    const Startup badCapVariant = Begin(kVersion13, kAllInstance, false, PathRequest::Auto, kVersion13 | (1u << 29));
    if (badCapVariant.stage != Stage::Loader || !badCapVariant.hasFailure) {
        return false;
    }

    // Release mode rejects all non-Auto forced path requests.
    constexpr PathRequest forcedRequests[] = {PathRequest::Classic, PathRequest::Modern, PathRequest::Enhanced};
    for (PathRequest req : forcedRequests) {
        const Startup rejected = Begin(kVersion13, kAllInstance, false, req);
        if (rejected.instanceVersion != 0u || !rejected.hasFailure || rejected.stage != Stage::Validation ||
            rejected.firstFailedStage != Stage::Validation ||
            (rejected.restrictionReasons & RestrictionForcedPathRejectedRelease) == 0u ||
            rejected.InstanceExtensionsToEnable() != 0u || rejected.CanCreateDevice()) {
            return false;
        }
    }

    return Begin(kVersion11, kInstance).instanceVersion == kVersion11 &&
           Begin(kVersion11, kInstance | kValidation, true).instanceVersion == kVersion11;
}

constexpr bool CheckDeviceGates() {
    Adapter split = Candidate(kVersion11, kDevice & ~GraphicsPresent);
    split.ObserveQueue(0, true, false);
    split.ObserveQueue(1, false, true);
    if (split.Missing() != GraphicsPresent) {
        return false;
    }
    split.ObserveQueue(2, true, true);
    split.ObserveQueue(3, true, true);
    if (split.Missing() || split.family != 2) {
        return false;
    }
    for (uint32_t bit = 1; bit <= R8; bit <<= 1) {
        if ((bit & kDevice) == 0) {
            continue;
        }
        auto state = Begin(kVersion13, kAllInstance);
        state.adapterCount = 2;
        state.Record(Candidate(bit == Device11 ? kVersion10 : kVersion13, kAllDevice & ~bit));
        state.Record(Candidate(kVersion11, bit));
        if (state.CanCreateDevice() || state.eligible || state.adapters[0].Missing() != bit ||
            state.adapters[0].supportedPath != ExecutionPath::Unready ||
            (state.adapters[0].restrictionReasons & RestrictionMissingBaseRequirements) == 0u) {
            return false;
        }
        state.adapterCount = 4;
        state.Record(split);
        if (state.CanCreateDevice()) {
            return false;
        }
        state.Record(split);
        if (!state.CanCreateDevice() || state.selected != 2 || state.eligible != 2 || state.examined != 4 ||
            state.candidatePath != ExecutionPath::Classic) {
            return false;
        }
    }

    // Exact kMaxAdapters succeeds; kMaxAdapters + 1 is rejected.
    auto exactCap = Begin(kVersion11, kInstance);
    exactCap.adapterCount = Startup::kMaxAdapters;
    for (uint32_t i = 0; i < Startup::kMaxAdapters; ++i) {
        exactCap.Record(split);
    }
    if (!exactCap.CanCreateDevice() || exactCap.selected != 0 || exactCap.examined != Startup::kMaxAdapters) {
        return false;
    }
    auto overflow = Begin(kVersion11, kInstance);
    overflow.adapterCount = Startup::kMaxAdapters + 1;
    for (uint32_t i = 0; i < overflow.adapterCount; ++i) {
        overflow.Record(split);
    }
    return !overflow.CanCreateDevice();
}

constexpr bool CheckThreeTierSelection() {
    constexpr uint32_t versions[] = {kVersion11, kVersion12, kVersion13, kVersion13 + 260u, kVersion14};
    for (uint32_t loader : versions) {
        for (uint32_t driver : versions) {
            // 1. Full capabilities: Enhanced when both >= 1.3, else Classic.
            {
                auto state = Begin(loader, kAllInstance);
                state.adapterCount = 1;
                state.Record(Candidate(driver, kAllDevice));
                const bool is13 = loader >= kVersion13 && driver >= kVersion13;
                const ExecutionPath expectedPath = is13 ? ExecutionPath::Enhanced : ExecutionPath::Classic;
                const bool clamped = loader > kVersion13 || driver > kVersion13;
                if (!state.CanCreateDevice() || state.candidatePath != expectedPath || state.enhanced != is13 ||
                    state.enabledVersion != (is13 ? kVersion13 : kVersion11) || state.loaderVersion != loader ||
                    state.adapters[0].apiVersion != driver ||
                    ((state.restrictionReasons & RestrictionAboveVulkan13Clamped) != 0u) != clamped) {
                    return false;
                }
            }
            // 2. Modern capabilities (DR + Sync2 + Timeline, no present fence): Modern when both >= 1.3, else Classic.
            {
                auto state = Begin(loader, kAllInstance);
                state.adapterCount = 1;
                state.Record(Candidate(driver, kModernOnlyDevice));
                const bool is13 = loader >= kVersion13 && driver >= kVersion13;
                const ExecutionPath expectedPath = is13 ? ExecutionPath::Modern : ExecutionPath::Classic;
                if (!state.CanCreateDevice() || state.candidatePath != expectedPath || state.enhanced ||
                    state.CandidateUsesModernRendering() != is13 || state.CandidateUsesPresentFences() ||
                    state.enabledVersion != (is13 ? kVersion13 : kVersion11)) {
                    return false;
                }
            }
            // 3. Base-only capabilities: Classic always.
            {
                auto state = Begin(loader, kAllInstance);
                state.adapterCount = 1;
                state.Record(Candidate(driver, kDevice));
                if (!state.CanCreateDevice() || state.candidatePath != ExecutionPath::Classic || state.enhanced ||
                    state.enabledVersion != kVersion11) {
                    return false;
                }
            }
        }
    }

    // Removing each single optional/enhanced bit selects Modern (if present-maintenance bit) or Classic (if 1.3/render bit).
    for (uint32_t bit = 1; bit <= Timeline; bit <<= 1) {
        if ((bit & (kEnhancedInstance | kEnhancedDevice)) == 0) {
            continue;
        }
        auto state = Begin(bit == Loader13 ? kVersion12 : kVersion13, kAllInstance & ~bit);
        state.adapterCount = 1;
        state.Record(Candidate(bit == Device13 ? kVersion12 : kVersion13, kAllDevice & ~bit));
        const bool presentMaintOnly = (bit & (kPresentMaintenanceInstance | kPresentMaintenanceDevice)) != 0u;
        const ExecutionPath expectedPath = presentMaintOnly ? ExecutionPath::Modern : ExecutionPath::Classic;
        const uint32_t expectedVersion = presentMaintOnly ? kVersion13 : kVersion11;
        if (!state.CanCreateDevice() || state.enhanced || state.candidatePath != expectedPath ||
            state.enabledVersion != expectedVersion ||
            state.adapters[0].MissingEnhanced() != (bit & kEnhancedDevice) ||
            state.adapters[0].MissingModern() != (bit & kModernDevice) ||
            state.adapters[0].MissingPresentMaintenance() != (bit & kPresentMaintenanceDevice)) {
            return false;
        }
        if (presentMaintOnly && (state.DeviceExtensionsToEnable() != Swapchain ||
                                 state.DeviceFeaturesToEnable() != (Swapchain | kModernDevice))) {
            return false;
        }
    }
    return true;
}

constexpr bool CheckQueryStatesAndIsolation() {
    // 1. Vulkan 1.1 adapter: 1.3 rendering & present-fence features stay Unqueried (never reported as Unsupported!).
    {
        auto state = Begin(kVersion11, kInstance);
        state.adapterCount = 1;
        Adapter a = Candidate(kVersion11, kDevice);
        a.SetExtensionStates(QueryState::Supported, QueryState::Unsupported);
        state.Record(a);
        const Adapter& rec = state.adapters[0];
        if (!state.CanCreateDevice() || state.candidatePath != ExecutionPath::Classic ||
            rec.dynamicRendering != QueryState::Unqueried || rec.synchronization2 != QueryState::Unqueried ||
            rec.timelineSemaphore != QueryState::Unqueried || rec.presentFences != QueryState::Unqueried ||
            (rec.UnsupportedFeaturesMask() & (DynamicRendering | Synchronization2 | Timeline | PresentFences)) != 0u ||
            (rec.UnqueriedFeaturesMask() & (DynamicRendering | Synchronization2 | Timeline | PresentFences)) !=
                (DynamicRendering | Synchronization2 | Timeline | PresentFences) ||
            rec.FailedQueryFeaturesMask() != 0u) {
            return false;
        }
    }

    // 2. Vulkan 1.3 adapter missing VK_EXT_swapchain_maintenance1:
    //    Rendering features ARE queried and Supported; presentFences is Unqueried (NOT hardware defect!); selects Modern.
    {
        auto state = Begin(kVersion13, kAllInstance);
        state.adapterCount = 1;
        Adapter a = Candidate(kVersion13, kDevice);
        a.SetExtensionStates(QueryState::Supported, QueryState::Unsupported);
        a.SetRenderFeatureStates(QueryState::Supported, QueryState::Supported, QueryState::Supported);
        // presentFences intentionally skipped -> Unqueried
        state.Record(a);
        const Adapter& rec = state.adapters[0];
        if (!state.CanCreateDevice() || state.candidatePath != ExecutionPath::Modern ||
            state.enabledVersion != kVersion13 || rec.presentFences != QueryState::Unqueried ||
            (rec.UnsupportedFeaturesMask() & PresentFences) != 0u ||
            (rec.UnsupportedFeaturesMask() & SwapchainMaintenance) == 0u ||
            (rec.UnqueriedFeaturesMask() & PresentFences) == 0u ||
            (rec.SupportedFeaturesMask() & (DynamicRendering | Synchronization2 | Timeline)) !=
                (DynamicRendering | Synchronization2 | Timeline) ||
            state.DeviceExtensionsToEnable() != Swapchain ||
            (state.DeviceFeaturesToEnable() & (SwapchainMaintenance | PresentFences)) != 0u) {
            return false;
        }
    }

    // 3. Vulkan 1.3 adapter missing instance VK_EXT_surface_maintenance1:
    //    Instance is still 1.3, rendering features queried & Supported, presentFences Unqueried -> Modern!
    {
        auto state = Begin(kVersion13, kInstance);
        state.adapterCount = 1;
        Adapter a = Candidate(kVersion13, kDevice);
        a.SetExtensionStates(QueryState::Supported, QueryState::Supported);
        a.SetRenderFeatureStates(QueryState::Supported, QueryState::Supported, QueryState::Supported);
        state.Record(a);
        const Adapter& rec = state.adapters[0];
        if (!state.CanCreateDevice() || state.instanceVersion != kVersion13 ||
            state.candidatePath != ExecutionPath::Modern || rec.presentFences != QueryState::Unqueried ||
            (rec.UnsupportedFeaturesMask() & PresentFences) != 0u ||
            (state.restrictionReasons & RestrictionMissingPresentMaintenanceInstance) == 0u) {
            return false;
        }
    }

    // 4. Vulkan 1.3 adapter with VK_EXT_swapchain_maintenance1 but swapchainMaintenance1 == VK_FALSE:
    //    presentFences is explicitly Unsupported (not Unqueried!) -> Modern.
    {
        auto state = Begin(kVersion13, kAllInstance);
        state.adapterCount = 1;
        Adapter a = Candidate(kVersion13, kDevice);
        a.SetExtensionStates(QueryState::Supported, QueryState::Supported);
        a.SetRenderFeatureStates(QueryState::Supported, QueryState::Supported, QueryState::Supported);
        a.SetPresentFenceState(QueryState::Unsupported);
        state.Record(a);
        const Adapter& rec = state.adapters[0];
        if (!state.CanCreateDevice() || state.candidatePath != ExecutionPath::Modern ||
            rec.presentFences != QueryState::Unsupported || (rec.UnsupportedFeaturesMask() & PresentFences) == 0u ||
            (rec.UnqueriedFeaturesMask() & PresentFences) != 0u) {
            return false;
        }
    }

    // 5. Query failure on vkGetPhysicalDeviceFeatures2:
    //    Recorded cleanly as QueryFailed (never Unsupported!), Auto falls back to Classic.
    {
        auto state = Begin(kVersion13, kAllInstance);
        state.adapterCount = 1;
        Adapter a = Candidate(kVersion13, kAllDevice);
        a.SetExtensionStates(QueryState::Supported, QueryState::Supported);
        a.SetRenderFeatureStates(QueryState::QueryFailed, QueryState::QueryFailed, QueryState::QueryFailed);
        a.SetPresentFenceState(QueryState::QueryFailed);
        state.Record(a);
        const Adapter& rec = state.adapters[0];
        if (!state.CanCreateDevice() || state.candidatePath != ExecutionPath::Classic ||
            state.enabledVersion != kVersion11 ||
            rec.FailedQueryFeaturesMask() != (DynamicRendering | Synchronization2 | Timeline | PresentFences) ||
            rec.UnsupportedFeaturesMask() != 0u ||
            (rec.restrictionReasons & RestrictionFeatureQueryUnavailable) == 0u) {
            return false;
        }
    }

    // 6. Base query failure (extensions/queues/surface) rejects adapter cleanly.
    {
        auto state = Begin(kVersion13, kAllInstance);
        state.adapterCount = 1;
        Adapter a = Candidate(kVersion13, kAllDevice);
        a.surfaceQuery = QueryState::QueryFailed;
        state.Record(a);
        if (state.CanCreateDevice() || state.eligible != 0u ||
            (state.adapters[0].restrictionReasons & RestrictionAdapterQueryFailed) == 0u) {
            return false;
        }
    }
    return true;
}

constexpr bool CheckForcedValidationPath() {
    // 1. Complete Enhanced-capable 1.3 device forced to Modern in validation mode:
    //    Preserves raw supportedPath == Enhanced & presentFences == Supported, excludes SwapchainMaintenance on device.
    {
        auto state = Begin(kVersion13, kAllInstance, true, PathRequest::Modern);
        state.adapterCount = 1;
        Adapter a = Candidate(kVersion13, kDevice);
        a.SetExtensionStates(QueryState::Supported, QueryState::Supported);
        a.SetRenderFeatureStates(QueryState::Supported, QueryState::Supported, QueryState::Supported);
        a.SetPresentFenceState(QueryState::Supported);
        state.Record(a);
        if (!state.CanCreateDevice() || state.candidatePath != ExecutionPath::Modern || state.enhanced ||
            state.enabledVersion != kVersion13 || state.adapters[0].supportedPath != ExecutionPath::Enhanced ||
            state.adapters[0].presentFences != QueryState::Supported ||
            state.DeviceExtensionsToEnable() != Swapchain ||
            state.DeviceFeaturesToEnable() != (Swapchain | kModernDevice) ||
            (state.restrictionReasons & RestrictionForcedPathRequested) == 0u) {
            return false;
        }
    }

    // 2. Complete Enhanced-capable 1.3 device forced to Classic in validation mode.
    {
        auto state = Begin(kVersion13, kAllInstance, true, PathRequest::Classic);
        state.adapterCount = 1;
        state.Record(Candidate(kVersion13, kAllDevice));
        if (!state.CanCreateDevice() || state.candidatePath != ExecutionPath::Classic || state.enhanced ||
            state.enabledVersion != kVersion11 || state.adapters[0].supportedPath != ExecutionPath::Enhanced ||
            state.DeviceFeaturesToEnable() != (Device11 | Swapchain) ||
            (state.restrictionReasons & RestrictionForcedPathRequested) == 0u) {
            return false;
        }
    }

    // 3. Complete Enhanced-capable 1.3 device forced to Enhanced in validation mode.
    {
        auto state = Begin(kVersion13, kAllInstance, true, PathRequest::Enhanced);
        state.adapterCount = 1;
        state.Record(Candidate(kVersion13, kAllDevice));
        if (!state.CanCreateDevice() || state.candidatePath != ExecutionPath::Enhanced || !state.enhanced ||
            state.enabledVersion != kVersion13 ||
            state.DeviceExtensionsToEnable() != (Swapchain | SwapchainMaintenance) ||
            (state.restrictionReasons & RestrictionForcedPathRequested) != 0u) {
            return false;
        }
    }

    // 4. Forced Modern on Vulkan 1.1 or 1.2 is rejected cleanly.
    constexpr uint32_t legacyVersions[] = {kVersion11, kVersion12};
    for (uint32_t ver : legacyVersions) {
        auto state = Begin(ver, kAllInstance, true, PathRequest::Modern);
        state.adapterCount = 1;
        state.Record(Candidate(ver, kDevice));
        if (state.CanCreateDevice() || state.eligible != 0u || state.baseEligible != 1u ||
            state.candidatePath != ExecutionPath::Unready || state.finalPolicy != ExecutionPath::Unready ||
            (state.restrictionReasons & RestrictionForcedPathUnsupported) == 0u) {
            return false;
        }
    }

    // 5. Forced Enhanced on Modern-only 1.3 device is rejected cleanly.
    {
        auto state = Begin(kVersion13, kAllInstance, true, PathRequest::Enhanced);
        state.adapterCount = 1;
        state.Record(Candidate(kVersion13, kModernOnlyDevice));
        if (state.CanCreateDevice() || state.eligible != 0u || state.baseEligible != 1u ||
            (state.restrictionReasons & RestrictionForcedPathUnsupported) == 0u) {
            return false;
        }
    }

    // 6. Forced Modern when render feature query failed is rejected cleanly.
    {
        auto state = Begin(kVersion13, kAllInstance, true, PathRequest::Modern);
        state.adapterCount = 1;
        Adapter a = Candidate(kVersion13, kDevice);
        a.SetRenderFeatureStates(QueryState::QueryFailed, QueryState::QueryFailed, QueryState::QueryFailed);
        state.Record(a);
        if (state.CanCreateDevice() ||
            (state.restrictionReasons & (RestrictionForcedPathUnsupported | RestrictionFeatureQueryUnavailable)) !=
                (RestrictionForcedPathUnsupported | RestrictionFeatureQueryUnavailable)) {
            return false;
        }
    }

    // 7. Multi-GPU with forced Modern skips Classic adapter 0 and keeps Modern adapter 1 over Enhanced adapter 2.
    {
        auto state = Begin(kVersion13, kAllInstance, true, PathRequest::Modern);
        state.adapterCount = 3;
        state.Record(Candidate(kVersion11, kDevice));
        state.Record(Candidate(kVersion13, kModernOnlyDevice));
        state.Record(Candidate(kVersion13, kAllDevice));
        if (!state.CanCreateDevice() || state.selected != 1u || state.eligible != 2u ||
            state.candidatePath != ExecutionPath::Modern) {
            return false;
        }
    }
    return true;
}

constexpr bool CheckMultiGpuTieBreak() {
    // 1. Classic then Modern -> Modern wins; subsequent Modern preserves earlier Modern.
    {
        auto state = Begin(kVersion13, kAllInstance);
        state.adapterCount = 3;
        state.Record(Candidate(kVersion13, kAllDevice & ~Timeline));
        state.Record(Candidate(kVersion13, kAllDevice & ~PresentFences));
        state.Record(Candidate(kVersion13, kModernOnlyDevice));
        if (!state.CanCreateDevice() || state.enhanced || state.candidatePath != ExecutionPath::Modern ||
            state.selected != 1u || state.eligible != 3u) {
            return false;
        }
    }

    // 2. Classic, Modern, Enhanced, Classic, Enhanced -> first Enhanced (index 2) wins.
    {
        auto state = Begin(kVersion13, kAllInstance);
        state.adapterCount = 5;
        state.Record(Candidate(kVersion11, kDevice));
        state.Record(Candidate(kVersion13, kModernOnlyDevice));
        state.Record(Candidate(kVersion13, kAllDevice));
        state.Record(Candidate(kVersion12, kDevice));
        state.Record(Candidate(kVersion13, kAllDevice));
        if (!state.CanCreateDevice() || !state.enhanced || state.candidatePath != ExecutionPath::Enhanced ||
            state.selected != 2u || state.eligible != 5u) {
            return false;
        }
    }

    // 3. Never combine features across physical devices:
    //    Adapter 0 lacks Timeline; Adapter 1 lacks DR/Sync2 -> both Classic, enum order picks 0.
    {
        auto state = Begin(kVersion13, kAllInstance);
        state.adapterCount = 2;
        state.Record(Candidate(kVersion13, kDevice | Device13 | DynamicRendering | Synchronization2));
        state.Record(Candidate(kVersion13, kDevice | Device13 | Timeline | SwapchainMaintenance | PresentFences));
        if (!state.CanCreateDevice() || state.candidatePath != ExecutionPath::Classic || state.selected != 0u) {
            return false;
        }
    }

    // 4. Adapter 0 is Modern (no present fence), Adapter 1 has present fence only -> picks 0 (Modern), never Enhanced.
    {
        auto state = Begin(kVersion13, kAllInstance);
        state.adapterCount = 2;
        state.Record(Candidate(kVersion13, kModernOnlyDevice));
        state.Record(Candidate(kVersion13, kDevice | Device13 | SwapchainMaintenance | PresentFences));
        if (!state.CanCreateDevice() || state.candidatePath != ExecutionPath::Modern || state.enhanced ||
            state.selected != 0u) {
            return false;
        }
    }
    return true;
}

constexpr bool CheckFailureReportingAndRebuildRecovery() {
    // Gen 1: Candidate Modern reaches LogicalDevice, fails at Dispatch, then secondary failure at Allocator.
    // Must preserve firstFailedStage == Dispatch, keep candidatePath == Modern, keep finalPolicy == Unready,
    // and reject MarkReady().
    Startup state{};
    state.requestedPath = PathRequest::Auto;
    state.ResetForRebuild();
    if (state.deviceGeneration != 1u || state.hasFailure || state.finalPolicy != ExecutionPath::Unready) {
        return false;
    }
    state.loaderVersion = kVersion13;
    state.CheckInstance(kAllInstance, false);
    state.enabledInstanceExtensions = state.InstanceExtensionsToEnable();
    state.stage = Stage::Adapters;
    state.adapterCount = 1;
    state.Record(Candidate(kVersion13, kModernOnlyDevice));
    if (!state.CanCreateDevice() || state.candidatePath != ExecutionPath::Modern ||
        state.finalPolicy != ExecutionPath::Unready || state.UsesModernRendering()) {
        return false;
    }
    state.stage = Stage::LogicalDevice;
    state.enabledDeviceFeatures = state.DeviceFeaturesToEnable();
    state.FailAt(Stage::Dispatch);
    state.FailAt(Stage::Allocator); // Must NOT overwrite firstFailedStage!
    state.MarkReady();              // Must NOT publish Ready after failure!
    if (!state.hasFailure || state.firstFailedStage != Stage::Dispatch || state.candidatePath != ExecutionPath::Modern ||
        state.finalPolicy != ExecutionPath::Unready || state.UsesModernRendering() || state.UsesPresentFences()) {
        return false;
    }

    // Gen 2: Rebuild clears all failure/stale adapter state, increments generation, and succeeds on Modern.
    state.ResetForRebuild();
    if (state.deviceGeneration != 2u || state.hasFailure || state.examined != 0u || state.eligible != 0u ||
        state.selected != UINT32_MAX || state.candidatePath != ExecutionPath::Unready ||
        state.finalPolicy != ExecutionPath::Unready || state.enabledInstanceExtensions != 0u ||
        state.enabledDeviceFeatures != 0u) {
        return false;
    }
    state.loaderVersion = kVersion13;
    state.CheckInstance(kInstance, false); // No surface maintenance on instance -> still 1.3 Modern!
    state.enabledInstanceExtensions = state.InstanceExtensionsToEnable();
    state.stage = Stage::Adapters;
    state.adapterCount = 1;
    state.Record(Candidate(kVersion13, kModernOnlyDevice));
    if (!state.CanCreateDevice() || state.candidatePath != ExecutionPath::Modern) {
        return false;
    }
    state.enabledDeviceFeatures = state.DeviceFeaturesToEnable();
    state.MarkReady();
    if (state.stage != Stage::Ready || state.hasFailure || state.finalPolicy != ExecutionPath::Modern ||
        !state.UsesModernRendering() || state.UsesPresentFences()) {
        return false;
    }

    // Gen 3: Rebuild to Enhanced publishes both modern rendering and present fences.
    state.ResetForRebuild();
    state.loaderVersion = kVersion13;
    state.CheckInstance(kAllInstance, false);
    state.stage = Stage::Adapters;
    state.adapterCount = 1;
    state.Record(Candidate(kVersion13, kAllDevice));
    state.MarkReady();
    if (state.deviceGeneration != 3u || state.stage != Stage::Ready || state.finalPolicy != ExecutionPath::Enhanced ||
        !state.UsesModernRendering() || !state.UsesPresentFences() || !state.enhanced) {
        return false;
    }

    // Gen 4: Rebuild back to Classic leaves zero stale Enhanced/Modern state.
    state.ResetForRebuild();
    state.loaderVersion = kVersion11;
    state.CheckInstance(kInstance, false);
    state.stage = Stage::Adapters;
    state.adapterCount = 1;
    state.Record(Candidate(kVersion11, kDevice));
    state.MarkReady();
    if (state.deviceGeneration != 4u || state.stage != Stage::Ready || state.finalPolicy != ExecutionPath::Classic ||
        state.UsesModernRendering() || state.UsesPresentFences() || state.enhanced ||
        state.enabledVersion != kVersion11) {
        return false;
    }
    return true;
}

static_assert(CheckInstanceGates());
static_assert(CheckDeviceGates());
static_assert(CheckThreeTierSelection());
static_assert(CheckQueryStatesAndIsolation());
static_assert(CheckForcedValidationPath());
static_assert(CheckMultiGpuTieBreak());
static_assert(CheckFailureReportingAndRebuildRecovery());
} // namespace

int main() {
    int passed = 0;
    int failed = 0;
    auto run = [&](const char* name, bool ok) {
        if (ok) {
            ++passed;
        } else {
            ++failed;
            fprintf(stderr, "FAIL: %s\n", name);
        }
    };
    run("instance_gates", CheckInstanceGates());
    run("device_gates", CheckDeviceGates());
    run("three_tier_selection", CheckThreeTierSelection());
    run("query_states_and_isolation", CheckQueryStatesAndIsolation());
    run("forced_validation_path", CheckForcedValidationPath());
    run("multi_gpu_tie_break", CheckMultiGpuTieBreak());
    run("failure_reporting_and_rebuild_recovery", CheckFailureReportingAndRebuildRecovery());
    printf("NOVA_VULKAN_REQUIREMENTS_TESTS passed=%d failed=%d\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
