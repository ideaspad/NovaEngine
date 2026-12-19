#include "startup_diagnostics.hpp"

#include <stdio.h>
#include <string.h>

namespace nova::android_game {
namespace {

// Bit values mirror nova::rhi::vulkan::Requirement so GLES3 builds stay isolated from Vulkan headers.
constexpr uint32_t kReqSurface = 1u << 1;
constexpr uint32_t kReqAndroidSurface = 1u << 2;
constexpr uint32_t kReqSurfaceCapabilities2 = 1u << 3;
constexpr uint32_t kReqSurfaceMaintenance = 1u << 4;
constexpr uint32_t kReqDebugUtils = 1u << 5;
constexpr uint32_t kReqValidationLayer = 1u << 6;
constexpr uint32_t kReqSyncValidation = 1u << 7;
constexpr uint32_t kReqSwapchain = 1u << 9;
constexpr uint32_t kReqSwapchainMaintenance = 1u << 10;
constexpr uint32_t kReqPresentFences = 1u << 11;
constexpr uint32_t kReqDynamicRendering = 1u << 12;
constexpr uint32_t kReqSynchronization2 = 1u << 13;
constexpr uint32_t kReqTimeline = 1u << 14;
constexpr uint32_t kReqGraphicsPresent = 1u << 15;
constexpr uint32_t kReqDepth32 = 1u << 16;
constexpr uint32_t kReqLoader11 = 1u << 17;
constexpr uint32_t kReqSurfaceColor = 1u << 19;
constexpr uint32_t kReqRgba8 = 1u << 20;
constexpr uint32_t kReqR8 = 1u << 21;

constexpr uint32_t kReqInstanceCore = kReqLoader11 | kReqSurface | kReqAndroidSurface;
constexpr uint32_t kReqValidationMask = kReqValidationLayer | kReqDebugUtils | kReqSyncValidation;
constexpr uint32_t kReqModernFeatures = kReqDynamicRendering | kReqSynchronization2 | kReqTimeline;
constexpr uint32_t kReqBaseFormats = kReqDepth32 | kReqRgba8 | kReqR8;

constexpr uint32_t kVkVersion11 = 0x00401000u;
constexpr uint32_t kVkVersion13 = 0x00403000u;

// Stage numeric indices mirror nova::rhi::vulkan::Stage.
constexpr uint8_t kStageLoader = 0;
constexpr uint8_t kStageInstance = 1;
constexpr uint8_t kStageValidation = 2;
constexpr uint8_t kStageSurface = 3;
constexpr uint8_t kStageAdapters = 4;
constexpr uint8_t kStageLogicalDevice = 5;
constexpr uint8_t kStageDispatch = 6;
constexpr uint8_t kStageAllocator = 7;

#if defined(NOVA_ANDROID_VULKAN) || defined(NOVA_STARTUP_DIAGNOSTICS_WITH_VULKAN_REQUIREMENTS)
static_assert(kReqSurface == rhi::vulkan::Surface);
static_assert(kReqAndroidSurface == rhi::vulkan::AndroidSurface);
static_assert(kReqSurfaceCapabilities2 == rhi::vulkan::SurfaceCapabilities2);
static_assert(kReqSurfaceMaintenance == rhi::vulkan::SurfaceMaintenance);
static_assert(kReqDebugUtils == rhi::vulkan::DebugUtils);
static_assert(kReqValidationLayer == rhi::vulkan::ValidationLayer);
static_assert(kReqSyncValidation == rhi::vulkan::SyncValidation);
static_assert(kReqSwapchain == rhi::vulkan::Swapchain);
static_assert(kReqSwapchainMaintenance == rhi::vulkan::SwapchainMaintenance);
static_assert(kReqPresentFences == rhi::vulkan::PresentFences);
static_assert(kReqDynamicRendering == rhi::vulkan::DynamicRendering);
static_assert(kReqSynchronization2 == rhi::vulkan::Synchronization2);
static_assert(kReqTimeline == rhi::vulkan::Timeline);
static_assert(kReqGraphicsPresent == rhi::vulkan::GraphicsPresent);
static_assert(kReqDepth32 == rhi::vulkan::Depth32);
static_assert(kReqLoader11 == rhi::vulkan::Loader11);
static_assert(kReqSurfaceColor == rhi::vulkan::SurfaceColor);
static_assert(kReqRgba8 == rhi::vulkan::Rgba8);
static_assert(kReqR8 == rhi::vulkan::R8);
static_assert(kVkVersion11 == rhi::vulkan::kVersion11);
static_assert(kVkVersion13 == rhi::vulkan::kVersion13);
static_assert(static_cast<uint8_t>(rhi::vulkan::Stage::Allocator) == kStageAllocator);
#endif

constexpr bool VersionAtLeast(uint32_t version, uint32_t minimum) noexcept {
    return (version >> 29) == 0u && version >= minimum;
}

constexpr FeatureSupport FromBit(uint32_t bits, uint32_t mask) noexcept {
    return (bits & mask) == mask ? FeatureSupport::Supported : FeatureSupport::Unsupported;
}

StartupFailureStage MapVulkanStage(uint8_t stage) noexcept {
    switch (stage) {
        case kStageLoader: return StartupFailureStage::Loader;
        case kStageInstance: return StartupFailureStage::Instance;
        case kStageValidation: return StartupFailureStage::Validation;
        case kStageSurface: return StartupFailureStage::Surface;
        case kStageAdapters: return StartupFailureStage::Adapters;
        case kStageLogicalDevice: return StartupFailureStage::LogicalDevice;
        case kStageDispatch: return StartupFailureStage::Dispatch;
        case kStageAllocator: return StartupFailureStage::Allocator;
        default: return StartupFailureStage::None;
    }
}

struct LineBuilder {
    char* out = nullptr;
    size_t capacity = 0;
    size_t total = 0;

    void Append(const char* text) noexcept {
        if (!text) return;
        const size_t len = strlen(text);
        if (out && capacity > 0 && total < capacity - 1u) {
            const size_t avail = (capacity - 1u) - total;
            const size_t copy = len < avail ? len : avail;
            memcpy(out + total, text, copy);
        }
        total += len;
    }

    void AppendChar(char c) noexcept {
        if (out && capacity > 0 && total < capacity - 1u) {
            out[total] = c;
        }
        ++total;
    }

    void AppendU64(uint64_t value) noexcept {
        char buf[32]{};
        snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(value));
        Append(buf);
    }

    void AppendU32(uint32_t value) noexcept {
        char buf[16]{};
        snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(value));
        Append(buf);
    }

    void AppendFeature(const char* key, FeatureSupport state, bool comma) noexcept {
        if (comma) AppendChar(',');
        Append(key);
        AppendChar(':');
        AppendChar(FeatureSupportChar(state));
    }

    void Finish() noexcept {
        if (out && capacity > 0) {
            const size_t end = total < capacity - 1u ? total : capacity - 1u;
            out[end] = '\0';
        }
    }
};

struct RestrictionEntry {
    uint32_t bit;
    const char* name;
};

constexpr RestrictionEntry kRestrictionTable[] = {
    {kRestrictInvalidWindow, "invalid_window"},
    {kRestrictInvalidExtent, "invalid_extent"},
    {kRestrictProfileMismatch, "profile_mismatch"},
    {kRestrictLoaderBelow11, "loader_below_1_1"},
    {kRestrictLoaderBelow13, "loader_below_1_3"},
    {kRestrictMissingInstanceExt, "missing_instance_ext"},
    {kRestrictMissingValidation, "missing_validation"},
    {kRestrictMissingSurfaceCaps2, "missing_surface_caps2"},
    {kRestrictMissingSurfaceMaint1, "missing_surface_maint1"},
    {kRestrictNoEligibleAdapter, "no_eligible_adapter"},
    {kRestrictDeviceBelow13, "device_below_1_3"},
    {kRestrictMissingSwapchainMaint1, "missing_swapchain_maint1"},
    {kRestrictMissingPresentFences, "missing_present_fences"},
    {kRestrictMissingDynamicRendering, "missing_dynamic_rendering"},
    {kRestrictMissingSync2, "missing_sync2"},
    {kRestrictMissingTimeline, "missing_timeline"},
    {kRestrictDriverRestriction, "driver_restriction"},
    {kRestrictGles3Unavailable, "gles3_unavailable"},
    {kRestrictSwapchainUnavailable, "swapchain_unavailable"},
};

} // namespace

char FeatureSupportChar(FeatureSupport state) noexcept {
    switch (state) {
        case FeatureSupport::Supported: return 'S';
        case FeatureSupport::Unsupported: return 'U';
        case FeatureSupport::QueryFailed: return 'F';
        case FeatureSupport::Unqueried:
        default: return 'Q';
    }
}

const char* StartupBackendName(StartupBackend backend) noexcept {
    return backend == StartupBackend::Vulkan ? "Vulkan" : "GLES3";
}

const char* StartupCandidateName(StartupPolicy policy) noexcept {
    switch (policy) {
        case StartupPolicy::GLES3: return "gles3";
        case StartupPolicy::Classic: return "classic";
        case StartupPolicy::Modern: return "modern";
        case StartupPolicy::Enhanced: return "enhanced";
        case StartupPolicy::Unready:
        default: return "none";
    }
}

const char* StartupFinalPolicyName(StartupPolicy policy) noexcept {
    switch (policy) {
        case StartupPolicy::GLES3: return "gles3";
        case StartupPolicy::Classic: return "classic";
        case StartupPolicy::Modern: return "modern";
        case StartupPolicy::Enhanced: return "enhanced";
        case StartupPolicy::Unready:
        default: return "unready";
    }
}

const char* StartupEnabledSetName(StartupBackend backend, StartupPolicy enabledPolicy,
                                  bool swapchainEnabled) noexcept {
    if (enabledPolicy == StartupPolicy::Unready) {
        return "none";
    }
    if (backend == StartupBackend::GLES3) {
        return swapchainEnabled ? "egl+gles3+rgba8_swapchain" : "egl+gles3";
    }
    switch (enabledPolicy) {
        case StartupPolicy::Enhanced:
            return "vk13+swapchain+swapchain_maint1+dynamic_rendering+sync2+timeline+present_fences";
        case StartupPolicy::Modern:
            return "vk13+swapchain+dynamic_rendering+sync2+timeline";
        case StartupPolicy::Classic:
            return "vk11+swapchain";
        default:
            return "none";
    }
}

const char* StartupFailureStageName(StartupFailureStage stage) noexcept {
    switch (stage) {
        case StartupFailureStage::Window: return "window";
        case StartupFailureStage::Profile: return "profile";
        case StartupFailureStage::Loader: return "loader";
        case StartupFailureStage::Instance: return "instance";
        case StartupFailureStage::Validation: return "validation";
        case StartupFailureStage::Surface: return "surface";
        case StartupFailureStage::Adapters: return "adapters";
        case StartupFailureStage::LogicalDevice: return "logical_device";
        case StartupFailureStage::Dispatch: return "dispatch";
        case StartupFailureStage::Allocator: return "allocator";
        case StartupFailureStage::Gles3Device: return "gles3_device";
        case StartupFailureStage::Swapchain: return "swapchain";
        case StartupFailureStage::None:
        default: return "none";
    }
}

const char* StartupOutcomeName(StartupOutcome outcome) noexcept {
    switch (outcome) {
        case StartupOutcome::Ready: return "ready";
        case StartupOutcome::RetrySurface: return "retry_surface";
        case StartupOutcome::Failed:
        default: return "failed";
    }
}

StartupDiagnosticRecord BuildVulkanStartupRecord(const VulkanStartupInput& input) noexcept {
    StartupDiagnosticRecord rec{};
    rec.runId = input.runId;
    rec.deviceGeneration = input.deviceGeneration;
    rec.width = input.width;
    rec.height = input.height;
    rec.backend = StartupBackend::Vulkan;
    rec.restrictions = input.extraRestrictions;
    rec.outcome = input.outcome;

    if (!input.windowValid || input.width == 0u || input.height == 0u) {
        if (!input.windowValid) rec.restrictions |= kRestrictInvalidWindow;
        if (input.width == 0u || input.height == 0u) rec.restrictions |= kRestrictInvalidExtent;
        rec.firstFailedStage = StartupFailureStage::Window;
        return rec;
    }
    if (input.profileMismatch) {
        rec.restrictions |= kRestrictProfileMismatch;
        rec.firstFailedStage = StartupFailureStage::Profile;
        return rec;
    }

    auto& raw = rec.vulkanRaw;
    if (input.loaderVersion == 0u) {
        raw.loader11 = FeatureSupport::QueryFailed;
        raw.loader13 = FeatureSupport::QueryFailed;
    } else {
        raw.loader11 = VersionAtLeast(input.loaderVersion, kVkVersion11) ? FeatureSupport::Supported
                                                                         : FeatureSupport::Unsupported;
        raw.loader13 = VersionAtLeast(input.loaderVersion, kVkVersion13) ? FeatureSupport::Supported
                                                                         : FeatureSupport::Unsupported;
    }

    if (input.stage == kStageLoader) {
        if (raw.loader11 != FeatureSupport::Supported) {
            rec.restrictions |= kRestrictLoaderBelow11;
        }
        rec.firstFailedStage = StartupFailureStage::Loader;
        return rec;
    }

    const bool instanceQueried = input.instanceVersion != 0u || input.availableInstance != 0u ||
                                 input.missingInstance != 0u || input.stage > kStageInstance;
    if (instanceQueried) {
        raw.surface = FromBit(input.availableInstance, kReqSurface);
        raw.androidSurface = FromBit(input.availableInstance, kReqAndroidSurface);
        raw.surfaceCaps2 = FromBit(input.availableInstance, kReqSurfaceCapabilities2);
        raw.surfaceMaint1 = FromBit(input.availableInstance, kReqSurfaceMaintenance);
    } else {
        raw.surface = FeatureSupport::QueryFailed;
        raw.androidSurface = FeatureSupport::QueryFailed;
        raw.surfaceCaps2 = FeatureSupport::QueryFailed;
        raw.surfaceMaint1 = FeatureSupport::QueryFailed;
    }

    if (input.missingInstance & kReqInstanceCore) {
        rec.restrictions |= kRestrictMissingInstanceExt;
    }
    if (input.missingInstance & kReqValidationMask) {
        rec.restrictions |= kRestrictMissingValidation;
    }

    if (input.stage >= kStageAdapters && input.hasAdapter) {
        raw.device11 = VersionAtLeast(input.adapterApiVersion, kVkVersion11) ? FeatureSupport::Supported
                                                                             : FeatureSupport::Unsupported;
        raw.device13 = VersionAtLeast(input.adapterApiVersion, kVkVersion13) ? FeatureSupport::Supported
                                                                             : FeatureSupport::Unsupported;
        if (raw.device11 == FeatureSupport::Supported) {
            raw.swapchain = FromBit(input.adapterAvailable, kReqSwapchain);
            raw.swapchainMaint1 = FromBit(input.adapterAvailable, kReqSwapchainMaintenance);
            raw.graphicsPresent = FromBit(input.adapterAvailable, kReqGraphicsPresent);
            raw.formats = FromBit(input.adapterAvailable, kReqBaseFormats);
            if ((input.adapterAvailable & kReqGraphicsPresent) && (input.adapterAvailable & kReqSwapchain)) {
                raw.surfaceColor = FromBit(input.adapterAvailable, kReqSurfaceColor);
            }
            const bool enhancedChainQueried = VersionAtLeast(input.instanceVersion, kVkVersion13) &&
                                              raw.device13 == FeatureSupport::Supported &&
                                              (input.adapterAvailable & kReqSwapchain) != 0u &&
                                              (input.adapterAvailable & kReqSwapchainMaintenance) != 0u;
            const bool renderFeaturesQueried = enhancedChainQueried ||
                                               ((input.adapterAvailable & kReqModernFeatures) != 0u);
            if (renderFeaturesQueried) {
                raw.dynamicRendering = FromBit(input.adapterAvailable, kReqDynamicRendering);
                raw.sync2 = FromBit(input.adapterAvailable, kReqSynchronization2);
                raw.timeline = FromBit(input.adapterAvailable, kReqTimeline);
            }
            if (enhancedChainQueried) {
                raw.presentFences = FromBit(input.adapterAvailable, kReqPresentFences);
            }
        }
    }

    const bool hasSelected = input.selected < input.examined && input.hasAdapter && input.enabledVersion != 0u;
    if (hasSelected) {
        if (input.enhanced) {
            rec.candidate = StartupPolicy::Enhanced;
        } else if (VersionAtLeast(input.enabledVersion, kVkVersion13) &&
                   (input.adapterAvailable & kReqModernFeatures) == kReqModernFeatures) {
            rec.candidate = StartupPolicy::Modern;
        } else {
            rec.candidate = StartupPolicy::Classic;
        }
    } else if (input.stage >= kStageAdapters && !input.deviceCreated) {
        rec.restrictions |= kRestrictNoEligibleAdapter;
    }

    // Record restriction reasons only for capabilities observed as unsupported (never unqueried).
    if (rec.candidate != StartupPolicy::Enhanced) {
        if (raw.loader11 == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictLoaderBelow11;
        } else if (raw.loader13 == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictLoaderBelow13;
        }
        if (raw.surfaceCaps2 == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictMissingSurfaceCaps2;
        }
        if (raw.surfaceMaint1 == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictMissingSurfaceMaint1;
        }
        if (raw.device13 == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictDeviceBelow13;
        }
        if (raw.swapchainMaint1 == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictMissingSwapchainMaint1;
        }
        if (raw.dynamicRendering == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictMissingDynamicRendering;
        }
        if (raw.sync2 == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictMissingSync2;
        }
        if (raw.timeline == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictMissingTimeline;
        }
        if (raw.presentFences == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictMissingPresentFences;
        }
    }

    if (input.deviceCreated) {
        rec.enabledPolicy = rec.candidate;
        rec.swapchainEnabled = input.swapchainCreated;
    }
    if (input.deviceCreated && input.swapchainCreated && input.outcome == StartupOutcome::Ready) {
        rec.finalPolicy = rec.candidate;
        rec.firstFailedStage = StartupFailureStage::None;
    } else {
        rec.finalPolicy = StartupPolicy::Unready;
        if (input.deviceCreated && !input.swapchainCreated) {
            rec.restrictions |= kRestrictSwapchainUnavailable;
            rec.firstFailedStage = StartupFailureStage::Swapchain;
        } else {
            rec.firstFailedStage = MapVulkanStage(input.stage);
        }
    }
    return rec;
}

StartupDiagnosticRecord BuildGles3StartupRecord(const Gles3StartupInput& input) noexcept {
    StartupDiagnosticRecord rec{};
    rec.runId = input.runId;
    rec.deviceGeneration = input.deviceGeneration;
    rec.width = input.width;
    rec.height = input.height;
    rec.backend = StartupBackend::GLES3;
    rec.restrictions = input.extraRestrictions;
    rec.outcome = input.outcome;

    auto& raw = rec.gles3Raw;
    if (!input.windowValid || input.width == 0u || input.height == 0u) {
        raw.window = FeatureSupport::Unsupported;
        if (!input.windowValid) rec.restrictions |= kRestrictInvalidWindow;
        if (input.width == 0u || input.height == 0u) rec.restrictions |= kRestrictInvalidExtent;
        rec.firstFailedStage = StartupFailureStage::Window;
        return rec;
    }
    raw.window = FeatureSupport::Supported;

    if (input.profileMismatch) {
        rec.restrictions |= kRestrictProfileMismatch;
        rec.firstFailedStage = StartupFailureStage::Profile;
        return rec;
    }

    rec.candidate = StartupPolicy::GLES3;
    if (!input.deviceCreated) {
        raw.egl = FeatureSupport::QueryFailed;
        raw.gles3 = FeatureSupport::QueryFailed;
        rec.restrictions |= kRestrictGles3Unavailable;
        rec.firstFailedStage = StartupFailureStage::Gles3Device;
        return rec;
    }

    raw.egl = FeatureSupport::Supported;
    raw.gles3 = FeatureSupport::Supported;
    rec.enabledPolicy = StartupPolicy::GLES3;
    rec.swapchainEnabled = input.swapchainCreated;
    if (!input.swapchainCreated || input.outcome != StartupOutcome::Ready) {
        raw.swapchain = FeatureSupport::QueryFailed;
        rec.restrictions |= kRestrictSwapchainUnavailable;
        rec.finalPolicy = StartupPolicy::Unready;
        rec.firstFailedStage = StartupFailureStage::Swapchain;
        return rec;
    }

    raw.swapchain = FeatureSupport::Supported;
    rec.finalPolicy = StartupPolicy::GLES3;
    rec.firstFailedStage = StartupFailureStage::None;
    return rec;
}

size_t FormatStartupDiagnosticLine(const StartupDiagnosticRecord& record, char* out, size_t capacity) noexcept {
    LineBuilder b{out, capacity, 0};
    b.Append("Startup run=");
    b.AppendU64(record.runId);
    b.Append(" gen=");
    b.AppendU32(record.deviceGeneration);
    b.Append(" backend=");
    b.Append(StartupBackendName(record.backend));
    b.Append(" size=");
    b.AppendU32(record.width);
    b.AppendChar('x');
    b.AppendU32(record.height);
    b.Append(" raw=");
    if (record.backend == StartupBackend::Vulkan) {
        const auto& r = record.vulkanRaw;
        b.AppendFeature("l11", r.loader11, false);
        b.AppendFeature("l13", r.loader13, true);
        b.AppendFeature("surf", r.surface, true);
        b.AppendFeature("asurf", r.androidSurface, true);
        b.AppendFeature("sc2", r.surfaceCaps2, true);
        b.AppendFeature("sm1", r.surfaceMaint1, true);
        b.AppendFeature("d11", r.device11, true);
        b.AppendFeature("d13", r.device13, true);
        b.AppendFeature("swp", r.swapchain, true);
        b.AppendFeature("swm1", r.swapchainMaint1, true);
        b.AppendFeature("dr", r.dynamicRendering, true);
        b.AppendFeature("s2", r.sync2, true);
        b.AppendFeature("tl", r.timeline, true);
        b.AppendFeature("pf", r.presentFences, true);
        b.AppendFeature("gp", r.graphicsPresent, true);
        b.AppendFeature("sc", r.surfaceColor, true);
        b.AppendFeature("fmt", r.formats, true);
    } else {
        const auto& r = record.gles3Raw;
        b.AppendFeature("win", r.window, false);
        b.AppendFeature("egl", r.egl, true);
        b.AppendFeature("gles3", r.gles3, true);
        b.AppendFeature("swp", r.swapchain, true);
    }
    b.Append(" candidate=");
    b.Append(StartupCandidateName(record.candidate));
    b.Append(" restrictions=");
    if (record.restrictions == kRestrictNone) {
        b.Append("none");
    } else {
        bool any = false;
        for (const auto& entry : kRestrictionTable) {
            if (record.restrictions & entry.bit) {
                if (any) b.AppendChar(',');
                b.Append(entry.name);
                any = true;
            }
        }
        if (!any) {
            b.Append("none");
        }
    }
    b.Append(" enabled=");
    b.Append(StartupEnabledSetName(record.backend, record.enabledPolicy, record.swapchainEnabled));
    b.Append(" policy=");
    b.Append(StartupFinalPolicyName(record.finalPolicy));
    b.Append(" firstFailedStage=");
    b.Append(StartupFailureStageName(record.firstFailedStage));
    b.Append(" outcome=");
    b.Append(StartupOutcomeName(record.outcome));
    b.Finish();
    return b.total;
}

} // namespace nova::android_game
