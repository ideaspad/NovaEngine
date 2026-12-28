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

// The same measured capabilities must survive all three selections. Only an
// explicit validation request may use modern rendering without present fences.
constexpr bool CheckMaintenanceFallback(const Startup& automatic) {
    if (!automatic.CanCreateDevice() || automatic.selected != 0u || automatic.candidatePath != ExecutionPath::Classic ||
        automatic.enabledVersion != kVersion11 || automatic.enhanced || automatic.CandidateUsesModernRendering() ||
        automatic.CandidateUsesPresentFences() || automatic.DeviceExtensionsToEnable() != Swapchain ||
        automatic.DeviceFeaturesToEnable() != (Device11 | Swapchain)) {
        return false;
    }
    const Adapter& input = automatic.adapters[0];
    if (input.supportedPath != ExecutionPath::Modern || input.candidatePath != ExecutionPath::Classic ||
        (input.restrictionReasons &
         (RestrictionMissingPresentMaintenanceDevice | RestrictionMissingPresentMaintenanceInstance)) == 0u) {
        return false;
    }
    constexpr PathRequest requests[] = {PathRequest::Auto, PathRequest::Modern};
    for (PathRequest request : requests) {
        auto state = Begin(automatic.loaderVersion, automatic.availableInstance | kValidation, true, request);
        state.adapterCount = 1;
        state.Record(input);
        const auto& rec = state.adapters[0];
        const bool experiment = request == PathRequest::Modern;
        const auto path = experiment ? ExecutionPath::Modern : ExecutionPath::Classic;
        if (!state.CanCreateDevice() || rec.supportedPath != ExecutionPath::Modern || rec.candidatePath != path ||
            state.candidatePath != path || state.enhanced || state.CandidateUsesModernRendering() != experiment ||
            state.CandidateUsesPresentFences() || state.enabledVersion != (experiment ? kVersion13 : kVersion11) ||
            state.DeviceExtensionsToEnable() != Swapchain ||
            state.DeviceFeaturesToEnable() != (experiment ? (Swapchain | kModernDevice) : (Swapchain | Device11)) ||
            state.restrictionReasons != input.restrictionReasons || rec.available != input.available ||
            rec.UnqueriedFeaturesMask() != input.UnqueriedFeaturesMask() ||
            rec.FailedQueryFeaturesMask() != input.FailedQueryFeaturesMask() ||
            rec.UnsupportedFeaturesMask() != input.UnsupportedFeaturesMask()) {
            return false;
        }
        state.MarkReady();
        if (state.finalPolicy != path || state.UsesModernRendering() != experiment || state.UsesPresentFences()) {
            return false;
        }
    }
    return true;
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
            // 2. With rendering features alone, Auto still requires Classic on all versions.
            {
                auto state = Begin(loader, kAllInstance);
                state.adapterCount = 1;
                state.Record(Candidate(driver, kModernOnlyDevice));
                const bool is13 = loader >= kVersion13 && driver >= kVersion13;
                const ExecutionPath supported = is13 ? ExecutionPath::Modern : ExecutionPath::Classic;
                if (!state.CanCreateDevice() || state.candidatePath != ExecutionPath::Classic || state.enhanced ||
                    state.CandidateUsesModernRendering() || state.CandidateUsesPresentFences() ||
                    state.enabledVersion != kVersion11 || state.adapters[0].supportedPath != supported ||
                    (is13 && !CheckMaintenanceFallback(state))) {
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

    // Removing any enhanced condition selects Classic in Auto. Only missing maintenance
    // leaves enough capability to request the Modern validation experiment.
    for (uint32_t bit = 1; bit <= Timeline; bit <<= 1) {
        if ((bit & (kEnhancedInstance | kEnhancedDevice)) == 0) {
            continue;
        }
        auto state = Begin(bit == Loader13 ? kVersion12 : kVersion13, kAllInstance & ~bit);
        state.adapterCount = 1;
        state.Record(Candidate(bit == Device13 ? kVersion12 : kVersion13, kAllDevice & ~bit));
        const bool presentMaintOnly = (bit & (kPresentMaintenanceInstance | kPresentMaintenanceDevice)) != 0u;
        const ExecutionPath supported = presentMaintOnly ? ExecutionPath::Modern : ExecutionPath::Classic;
        if (!state.CanCreateDevice() || state.enhanced || state.candidatePath != ExecutionPath::Classic ||
            state.enabledVersion != kVersion11 || state.adapters[0].supportedPath != supported ||
            state.adapters[0].MissingEnhanced() != (bit & kEnhancedDevice) ||
            state.adapters[0].MissingModern() != (bit & kModernDevice) ||
            state.adapters[0].MissingPresentMaintenance() != (bit & kPresentMaintenanceDevice)) {
            return false;
        }
        if (presentMaintOnly && !CheckMaintenanceFallback(state)) {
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
    //    Rendering features are supported. The unavailable extension prevents the fence query.
    {
        auto state = Begin(kVersion13, kAllInstance);
        state.adapterCount = 1;
        Adapter a = Candidate(kVersion13, kDevice);
        a.SetExtensionStates(QueryState::Supported, QueryState::Unsupported);
        a.SetRenderFeatureStates(QueryState::Supported, QueryState::Supported, QueryState::Supported);
        // presentFences intentionally skipped -> Unqueried
        state.Record(a);
        const Adapter& rec = state.adapters[0];
        if (!CheckMaintenanceFallback(state) || rec.presentFences != QueryState::Unqueried ||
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
    //    The instance remains 1.3 and rendering features are queried independently.
    {
        auto state = Begin(kVersion13, kInstance);
        state.adapterCount = 1;
        Adapter a = Candidate(kVersion13, kDevice);
        a.SetExtensionStates(QueryState::Supported, QueryState::Supported);
        a.SetRenderFeatureStates(QueryState::Supported, QueryState::Supported, QueryState::Supported);
        state.Record(a);
        const Adapter& rec = state.adapters[0];
        if (!CheckMaintenanceFallback(state) || state.instanceVersion != kVersion13 ||
            rec.presentFences != QueryState::Unqueried || (rec.UnsupportedFeaturesMask() & PresentFences) != 0u ||
            (state.restrictionReasons & RestrictionMissingPresentMaintenanceInstance) == 0u) {
            return false;
        }
    }

    // 4. Vulkan 1.3 adapter with VK_EXT_swapchain_maintenance1 but swapchainMaintenance1 == VK_FALSE:
    //    Explicitly unsupported fences differ from a skipped query.
    {
        auto state = Begin(kVersion13, kAllInstance);
        state.adapterCount = 1;
        Adapter a = Candidate(kVersion13, kDevice);
        a.SetExtensionStates(QueryState::Supported, QueryState::Supported);
        a.SetRenderFeatureStates(QueryState::Supported, QueryState::Supported, QueryState::Supported);
        a.SetPresentFenceState(QueryState::Unsupported);
        state.Record(a);
        const Adapter& rec = state.adapters[0];
        if (!CheckMaintenanceFallback(state) ||
            state.restrictionReasons != RestrictionMissingPresentMaintenanceDevice ||
            rec.presentFences != QueryState::Unsupported || (rec.UnsupportedFeaturesMask() & PresentFences) == 0u ||
            (rec.UnqueriedFeaturesMask() & PresentFences) != 0u) {
            return false;
        }

        // A failed fence query is neither unsupported nor unqueried. Do not lose the reason for fallback.
        auto failed = Begin(kVersion13, kAllInstance);
        failed.adapterCount = 1;
        a.SetPresentFenceState(QueryState::QueryFailed);
        failed.Record(a);
        const auto& failedAdapter = failed.adapters[0];
        if (!CheckMaintenanceFallback(failed) || failedAdapter.FailedQueryFeaturesMask() != PresentFences ||
            failedAdapter.UnsupportedFeaturesMask() != 0u || failedAdapter.UnqueriedFeaturesMask() != 0u ||
            failed.restrictionReasons != (RestrictionMissingPresentMaintenanceDevice | RestrictionAdapterQueryFailed |
                                          RestrictionFeatureQueryUnavailable)) {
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
    // Rank the execution candidates after the Auto choice. A later Modern-capable
    // device must not displace the first Classic candidate.
    {
        auto automatic = Begin(kVersion13, kAllInstance);
        auto experiment = Begin(kVersion13, kAllInstance, true, PathRequest::Modern);
        automatic.adapterCount = experiment.adapterCount = 3;
        constexpr uint32_t devices[] = {kAllDevice & ~Timeline, kAllDevice & ~PresentFences, kModernOnlyDevice};
        for (uint32_t available : devices) {
            automatic.Record(Candidate(kVersion13, available));
            experiment.Record(Candidate(kVersion13, available));
        }
        if (!automatic.CanCreateDevice() || automatic.enhanced || automatic.candidatePath != ExecutionPath::Classic ||
            automatic.selected != 0u || automatic.eligible != 3u ||
            automatic.restrictionReasons != RestrictionMissingModernRenderFeatures ||
            automatic.adapters[1].supportedPath != ExecutionPath::Modern ||
            automatic.adapters[1].candidatePath != ExecutionPath::Classic) {
            return false;
        }
        // An explicit Modern experiment skips the first adapter and takes the first compatible one.
        if (!experiment.CanCreateDevice() || experiment.enhanced || experiment.candidatePath != ExecutionPath::Modern ||
            experiment.selected != 1u || experiment.eligible != 2u || experiment.baseEligible != 3u) {
            return false;
        }
    }

    // The first complete Enhanced adapter wins, even after two Classic candidates.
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

    // A device with render features and another with present fences cannot form an Enhanced adapter.
    constexpr PathRequest requests[] = {PathRequest::Auto, PathRequest::Modern};
    for (PathRequest request : requests) {
        const bool experiment = request == PathRequest::Modern;
        auto state = Begin(kVersion13, kAllInstance, experiment, request);
        state.adapterCount = 2;
        state.Record(Candidate(kVersion13, kModernOnlyDevice));
        state.Record(Candidate(kVersion13, kDevice | Device13 | SwapchainMaintenance | PresentFences));
        if (!state.CanCreateDevice() || state.enhanced || state.selected != 0u ||
            state.adapters[0].supportedPath != ExecutionPath::Modern ||
            state.candidatePath != (experiment ? ExecutionPath::Modern : ExecutionPath::Classic) ||
            state.restrictionReasons != RestrictionMissingPresentMaintenanceDevice) {
            return false;
        }
    }
    return true;
}

constexpr bool CheckFailedStartAndRecovery(bool experiment) {
    // Gen 1: Dispatch fails first. Another error must not overwrite it or publish Ready.
    const auto expected = experiment ? ExecutionPath::Modern : ExecutionPath::Classic;
    Startup state{};
    state.requestedPath = experiment ? PathRequest::Modern : PathRequest::Auto;
    state.ResetForRebuild();
    if (state.deviceGeneration != 1u || state.hasFailure || state.finalPolicy != ExecutionPath::Unready) {
        return false;
    }
    state.loaderVersion = kVersion13;
    state.CheckInstance(kAllInstance, experiment);
    state.enabledInstanceExtensions = state.InstanceExtensionsToEnable();
    state.stage = Stage::Adapters;
    state.adapterCount = 1;
    state.Record(Candidate(kVersion13, kModernOnlyDevice));
    if (!state.CanCreateDevice() || state.candidatePath != expected || state.finalPolicy != ExecutionPath::Unready ||
        state.UsesModernRendering()) {
        return false;
    }
    state.stage = Stage::LogicalDevice;
    state.enabledDeviceFeatures = state.DeviceFeaturesToEnable();
    state.FailAt(Stage::Dispatch);
    state.FailAt(Stage::Allocator); // Must NOT overwrite firstFailedStage!
    state.MarkReady();              // Must NOT publish Ready after failure!
    if (!state.hasFailure || state.firstFailedStage != Stage::Dispatch || state.candidatePath != expected ||
        state.finalPolicy != ExecutionPath::Unready || state.UsesModernRendering() || state.UsesPresentFences()) {
        return false;
    }

    // Gen 2: Clear prior failure and stale adapter data. Keep the request across device recreation.
    state.ResetForRebuild();
    if (state.deviceGeneration != 2u || state.hasFailure || state.examined != 0u || state.eligible != 0u ||
        state.selected != UINT32_MAX || state.candidatePath != ExecutionPath::Unready ||
        state.finalPolicy != ExecutionPath::Unready || state.enabledInstanceExtensions != 0u ||
        state.enabledDeviceFeatures != 0u) {
        return false;
    }
    state.loaderVersion = kVersion13;
    state.CheckInstance(kInstance | (experiment ? kValidation : 0u), experiment);
    state.enabledInstanceExtensions = state.InstanceExtensionsToEnable();
    state.stage = Stage::Adapters;
    state.adapterCount = 1;
    state.Record(Candidate(kVersion13, kModernOnlyDevice));
    if (!state.CanCreateDevice() || state.candidatePath != expected ||
        state.adapters[0].supportedPath != ExecutionPath::Modern ||
        (state.restrictionReasons & RestrictionMissingPresentMaintenanceInstance) == 0u) {
        return false;
    }
    state.enabledDeviceFeatures = state.DeviceFeaturesToEnable();
    state.MarkReady();
    if (state.stage != Stage::Ready || state.hasFailure || state.finalPolicy != expected ||
        state.UsesModernRendering() != experiment || state.UsesPresentFences() ||
        state.enabledVersion != (experiment ? kVersion13 : kVersion11) ||
        state.enabledDeviceFeatures != (experiment ? (Swapchain | kModernDevice) : (Swapchain | Device11))) {
        return false;
    }

    // Gen 3: Return to Auto. A complete device now enables rendering and present fences.
    state.requestedPath = PathRequest::Auto;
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

constexpr bool CheckFailureReportingAndRebuildRecovery() {
    return CheckFailedStartAndRecovery(false) && CheckFailedStartAndRecovery(true);
}

constexpr bool CheckUnknownDuplicatesAndVersionUnderflow() {
    // 1. Version underflow (< Vulkan 1.0, 1.0.4095, 1.2.4095, zero, non-zero variant, invalid platformCap).
    static_assert(!IsValidApiVersion(0u));
    static_assert(!IsValidApiVersion(1u));
    static_assert(!IsValidApiVersion(kMinValidApiVersion - 1u));
    static_assert(IsValidApiVersion(kMinValidApiVersion));
    static_assert(!IsValidApiVersion(kVersion13 | (1u << 29)));
    static_assert(!IsValidApiVersion(UINT32_MAX));
    static_assert(!AtLeast(0u, 0u));
    static_assert(!AtLeast(kVersion11 - 1u, kVersion11));
    static_assert(!AtLeast(kVersion13 - 1u, kVersion13));
    static_assert(EffectiveApiVersion(0u) == 0u);
    static_assert(EffectiveApiVersion(kMinValidApiVersion - 1u) == 0u);
    static_assert(EffectiveApiVersion(kVersion13, kMinValidApiVersion - 1u) == 0u);
    static_assert(EffectiveApiVersion(kVersion13, UINT32_MAX) == 0u);

    {
        const Startup underflowLoader = Begin(kVersion11 - 1u, kAllInstance);
        if (!underflowLoader.hasFailure || underflowLoader.stage != Stage::Loader ||
            underflowLoader.instanceVersion != 0u || underflowLoader.CanCreateDevice()) {
            return false;
        }
        const Startup zeroLoader = Begin(0u, kAllInstance);
        if (!zeroLoader.hasFailure || zeroLoader.stage != Stage::Loader) {
            return false;
        }
        const Startup underflowCap = Begin(kVersion13, kAllInstance, false, PathRequest::Auto, 1u);
        if (!underflowCap.hasFailure || underflowCap.stage != Stage::Loader) {
            return false;
        }
        auto underflowDev = Begin(kVersion13, kAllInstance);
        underflowDev.adapterCount = 1;
        underflowDev.Record(Candidate(kVersion11 - 1u, kAllDevice));
        if (underflowDev.CanCreateDevice() || underflowDev.eligible != 0u ||
            (underflowDev.adapters[0].Missing() & Device11) == 0u) {
            return false;
        }
        auto below13Dev = Begin(kVersion13, kAllInstance);
        below13Dev.adapterCount = 1;
        below13Dev.Record(Candidate(kVersion13 - 1u, kAllDevice));
        if (!below13Dev.CanCreateDevice() || below13Dev.candidatePath != ExecutionPath::Classic ||
            below13Dev.enabledVersion != kVersion11) {
            return false;
        }
    }

    // 2. Unknown PathRequest fails closed even in validation mode.
    {
        const PathRequest bogus = static_cast<PathRequest>(99u);
        const Startup inst = Begin(kVersion13, kAllInstance, true, bogus);
        if (!inst.hasFailure || inst.stage != Stage::Validation || inst.instanceVersion != 0u ||
            (inst.restrictionReasons & RestrictionForcedPathUnsupported) == 0u || inst.CanCreateDevice()) {
            return false;
        }
        // Also verify Record() rejects an externally corrupted requestedPath.
        auto state = Begin(kVersion13, kAllInstance, true, PathRequest::Auto);
        state.requestedPath = bogus;
        state.adapterCount = 1;
        state.Record(Candidate(kVersion13, kAllDevice));
        if (state.CanCreateDevice() || state.eligible != 0u ||
            state.adapters[0].candidatePath != ExecutionPath::Unready ||
            (state.adapters[0].restrictionReasons & RestrictionForcedPathUnsupported) == 0u) {
            return false;
        }
    }

    // 3. Unknown or cross-scope Requirement bits fail closed on instance and device.
    {
        constexpr uint32_t kUnknownBit = 1u << 25;
        const Startup unknownInst = Begin(kVersion13, kAllInstance | kUnknownBit);
        if (!unknownInst.hasFailure || unknownInst.stage != Stage::Instance || unknownInst.instanceVersion != 0u) {
            return false;
        }
        const Startup deviceBitInInst = Begin(kVersion13, kAllInstance | Swapchain);
        if (!deviceBitInInst.hasFailure || deviceBitInInst.stage != Stage::Instance) {
            return false;
        }
        auto unknownDev = Begin(kVersion13, kAllInstance);
        unknownDev.adapterCount = 1;
        unknownDev.Record(Candidate(kVersion13, kAllDevice | kUnknownBit));
        if (unknownDev.CanCreateDevice() || unknownDev.eligible != 0u ||
            (unknownDev.adapters[0].restrictionReasons & RestrictionMissingBaseRequirements) == 0u) {
            return false;
        }
        auto instBitInDev = Begin(kVersion13, kAllInstance);
        instBitInDev.adapterCount = 1;
        instBitInDev.Record(Candidate(kVersion13, kAllDevice | Surface));
        if (instBitInDev.CanCreateDevice() || instBitInDev.eligible != 0u) {
            return false;
        }
    }

    // 4. Unknown QueryState fails closed (never promoted to Supported) + instance query failures.
    {
        const QueryState bogusQuery = static_cast<QueryState>(77u);
        auto state = Begin(kVersion13, kAllInstance);
        state.adapterCount = 1;
        Adapter a = Candidate(kVersion13, kAllDevice);
        a.dynamicRendering = bogusQuery;
        state.Record(a);
        if (!state.CanCreateDevice() || state.candidatePath != ExecutionPath::Classic ||
            state.adapters[0].dynamicRendering != QueryState::QueryFailed ||
            (state.adapters[0].restrictionReasons & RestrictionFeatureQueryUnavailable) == 0u) {
            return false;
        }

        auto badBase = Begin(kVersion13, kAllInstance);
        badBase.adapterCount = 1;
        Adapter b = Candidate(kVersion13, kAllDevice);
        b.queueQuery = bogusQuery;
        badBase.Record(b);
        if (badBase.CanCreateDevice() || badBase.eligible != 0u) {
            return false;
        }

        // SetExtensionStates sanitizes unknown state and preserves Unqueried pair.
        Adapter c = Candidate(kVersion13, kDevice);
        c.SetExtensionStates(QueryState::Unqueried, QueryState::Unqueried);
        if (c.deviceExtensionsQuery != QueryState::Unqueried || (c.available & Swapchain) != 0u) {
            return false;
        }
        c.SetExtensionStates(bogusQuery, QueryState::Supported);
        if (c.deviceExtensionsQuery != QueryState::QueryFailed || c.swapchainExt != QueryState::QueryFailed) {
            return false;
        }

        // Instance surface maintenance explicitly Unsupported overrides raw available bit.
        Startup s{};
        s.loaderVersion = kVersion13;
        s.surfaceMaintenanceExt = QueryState::Unsupported;
        s.CheckInstance(kAllInstance, false);
        if (s.hasFailure || s.HasPresentMaintenanceInstance() ||
            (s.availableInstance & SurfaceMaintenance) != 0u ||
            (s.restrictionReasons & RestrictionMissingPresentMaintenanceInstance) == 0u) {
            return false;
        }

        // Failed instance extension query fails closed.
        Startup failedExtQuery{};
        failedExtQuery.loaderVersion = kVersion13;
        failedExtQuery.instanceExtensionsQuery = QueryState::QueryFailed;
        failedExtQuery.CheckInstance(kAllInstance, false);
        if (!failedExtQuery.hasFailure || failedExtQuery.stage != Stage::Instance) {
            return false;
        }

        // Failed validation layer query fails closed in validation mode.
        Startup failedValQuery{};
        failedValQuery.loaderVersion = kVersion13;
        failedValQuery.validationLayerQuery = QueryState::QueryFailed;
        failedValQuery.CheckInstance(kAllInstance, true);
        if (!failedValQuery.hasFailure || failedValQuery.stage != Stage::Validation) {
            return false;
        }
    }

    // 5. Queue sentinel UINT32_MAX, generation wrap-around, and CheckInstance after failure without ResetForRebuild.
    {
        Adapter q = Candidate(kVersion11, kDevice & ~GraphicsPresent);
        q.ObserveQueue(UINT32_MAX, true, true);
        if (q.family != UINT32_MAX || (q.available & GraphicsPresent) != 0u) {
            return false;
        }
        q.ObserveQueue(4u, true, true);
        q.ObserveQueue(4u, true, true);
        q.ObserveQueue(5u, true, true);
        if (q.family != 4u || (q.available & GraphicsPresent) == 0u) {
            return false;
        }

        Startup wrap{};
        wrap.deviceGeneration = UINT32_MAX;
        wrap.ResetForRebuild();
        if (wrap.deviceGeneration != 1u) {
            return false;
        }

        Startup sticky = Begin(kVersion10, kAllInstance);
        sticky.loaderVersion = kVersion13;
        sticky.CheckInstance(kAllInstance, false); // Must stay failed until ResetForRebuild().
        if (!sticky.hasFailure || sticky.instanceVersion != 0u || sticky.firstFailedStage != Stage::Loader) {
            return false;
        }
    }

    // 6. Requirement list and extension name gates (unknown, duplicates, missing, null/empty).
    {
        constexpr uint32_t validReqs[] = {Surface, AndroidSurface, SurfaceCapabilities2};
        const ExtensionGateReport ok = ValidateRequirementList(validReqs, 3u, kKnownInstanceRequirements, kAllInstance);
        if (ok.status != ExtensionGateStatus::Ok || ok.acceptedMask != (Surface | AndroidSurface | SurfaceCapabilities2) ||
            ok.missingMask != 0u) {
            return false;
        }
        constexpr uint32_t dupReqs[] = {Surface, AndroidSurface, Surface};
        const ExtensionGateReport dup = ValidateRequirementList(dupReqs, 3u, kKnownInstanceRequirements, kAllInstance);
        if (dup.status != ExtensionGateStatus::DuplicateEntry || dup.offendingIndex != 2u) {
            return false;
        }
        constexpr uint32_t unknownReqs[] = {Surface, 1u << 26};
        const ExtensionGateReport unk =
            ValidateRequirementList(unknownReqs, 2u, kKnownInstanceRequirements, kAllInstance);
        if (unk.status != ExtensionGateStatus::UnknownEntry || unk.offendingIndex != 1u) {
            return false;
        }
        constexpr uint32_t multiBitReqs[] = {Surface | AndroidSurface};
        const ExtensionGateReport multi =
            ValidateRequirementList(multiBitReqs, 1u, kKnownInstanceRequirements, kAllInstance);
        if (multi.status != ExtensionGateStatus::UnknownEntry || multi.offendingIndex != 0u) {
            return false;
        }
        const ExtensionGateReport missing = ValidateRequirementList(validReqs, 3u, kKnownInstanceRequirements, kInstance);
        if (missing.status != ExtensionGateStatus::MissingRequired || missing.missingMask != SurfaceCapabilities2) {
            return false;
        }
        if (ValidateRequirementList(nullptr, 1u, kKnownInstanceRequirements, kAllInstance).status !=
            ExtensionGateStatus::InvalidList) {
            return false;
        }

        constexpr const char* validNames[] = {"VK_KHR_surface", "VK_KHR_android_surface", "VK_KHR_swapchain"};
        if (ValidateExtensionNames(validNames, 3u).status != ExtensionGateStatus::Ok) {
            return false;
        }
        constexpr const char* dupNames[] = {"VK_KHR_surface", "VK_KHR_swapchain", "VK_KHR_surface"};
        const ExtensionGateReport dupName = ValidateExtensionNames(dupNames, 3u);
        if (dupName.status != ExtensionGateStatus::DuplicateEntry || dupName.offendingIndex != 2u) {
            return false;
        }
        constexpr const char* emptyName[] = {"VK_KHR_surface", ""};
        const ExtensionGateReport emp = ValidateExtensionNames(emptyName, 2u);
        if (emp.status != ExtensionGateStatus::InvalidList || emp.offendingIndex != 1u) {
            return false;
        }
        if (ValidateExtensionNames(nullptr, 1u).status != ExtensionGateStatus::InvalidList) {
            return false;
        }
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
static_assert(CheckUnknownDuplicatesAndVersionUnderflow());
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
    run("unknown_duplicates_and_version_underflow", CheckUnknownDuplicatesAndVersionUnderflow());
    printf("NOVA_VULKAN_REQUIREMENTS_TESTS passed=%d failed=%d\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
