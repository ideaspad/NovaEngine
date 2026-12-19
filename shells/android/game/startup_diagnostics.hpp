#pragma once

#include <stddef.h>
#include <stdint.h>

#if defined(NOVA_ANDROID_VULKAN) || defined(NOVA_STARTUP_DIAGNOSTICS_WITH_VULKAN_REQUIREMENTS)
#include "vulkan_requirements.hpp"
#endif

namespace nova::android_game {

// RFC-0017 §3 raw capability state. Unqueried is never collapsed into Unsupported.
enum class FeatureSupport : uint8_t {
    Unqueried = 0,
    Supported = 1,
    Unsupported = 2,
    QueryFailed = 3,
};

enum class StartupBackend : uint8_t {
    GLES3 = 0,
    Vulkan = 1,
};

enum class StartupPolicy : uint8_t {
    Unready = 0,
    GLES3 = 1,
    Classic = 2,
    Modern = 3,
    Enhanced = 4,
};

enum class StartupFailureStage : uint8_t {
    None = 0,
    Window = 1,
    Profile = 2,
    Loader = 3,
    Instance = 4,
    Validation = 5,
    Surface = 6,
    Adapters = 7,
    LogicalDevice = 8,
    Dispatch = 9,
    Allocator = 10,
    Gles3Device = 11,
    Swapchain = 12,
};

enum class StartupOutcome : uint8_t {
    Ready = 0,
    RetrySurface = 1,
    Failed = 2,
};

enum StartupRestrictionBits : uint32_t {
    kRestrictNone = 0u,
    kRestrictInvalidWindow = 1u << 0,
    kRestrictInvalidExtent = 1u << 1,
    kRestrictProfileMismatch = 1u << 2,
    kRestrictLoaderBelow11 = 1u << 3,
    kRestrictLoaderBelow13 = 1u << 4,
    kRestrictMissingInstanceExt = 1u << 5,
    kRestrictMissingValidation = 1u << 6,
    kRestrictMissingSurfaceCaps2 = 1u << 7,
    kRestrictMissingSurfaceMaint1 = 1u << 8,
    kRestrictNoEligibleAdapter = 1u << 9,
    kRestrictDeviceBelow13 = 1u << 10,
    kRestrictMissingSwapchainMaint1 = 1u << 11,
    kRestrictMissingPresentFences = 1u << 12,
    kRestrictMissingDynamicRendering = 1u << 13,
    kRestrictMissingSync2 = 1u << 14,
    kRestrictMissingTimeline = 1u << 15,
    kRestrictDriverRestriction = 1u << 16,
    kRestrictGles3Unavailable = 1u << 17,
    kRestrictSwapchainUnavailable = 1u << 18,
};

struct VulkanRawSupport {
    FeatureSupport loader11 = FeatureSupport::Unqueried;
    FeatureSupport loader13 = FeatureSupport::Unqueried;
    FeatureSupport surface = FeatureSupport::Unqueried;
    FeatureSupport androidSurface = FeatureSupport::Unqueried;
    FeatureSupport surfaceCaps2 = FeatureSupport::Unqueried;
    FeatureSupport surfaceMaint1 = FeatureSupport::Unqueried;
    FeatureSupport device11 = FeatureSupport::Unqueried;
    FeatureSupport device13 = FeatureSupport::Unqueried;
    FeatureSupport swapchain = FeatureSupport::Unqueried;
    FeatureSupport swapchainMaint1 = FeatureSupport::Unqueried;
    FeatureSupport dynamicRendering = FeatureSupport::Unqueried;
    FeatureSupport sync2 = FeatureSupport::Unqueried;
    FeatureSupport timeline = FeatureSupport::Unqueried;
    FeatureSupport presentFences = FeatureSupport::Unqueried;
    FeatureSupport graphicsPresent = FeatureSupport::Unqueried;
    FeatureSupport surfaceColor = FeatureSupport::Unqueried;
    FeatureSupport formats = FeatureSupport::Unqueried;
};

struct Gles3RawSupport {
    FeatureSupport window = FeatureSupport::Unqueried;
    FeatureSupport egl = FeatureSupport::Unqueried;
    FeatureSupport gles3 = FeatureSupport::Unqueried;
    FeatureSupport swapchain = FeatureSupport::Unqueried;
};

struct VulkanStartupInput {
    uint64_t runId = 0;
    uint32_t deviceGeneration = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    bool windowValid = false;
    bool profileMismatch = false;
    bool deviceCreated = false;
    bool swapchainCreated = false;
    StartupOutcome outcome = StartupOutcome::Failed;

    uint8_t stage = 0;
    uint32_t loaderVersion = 0;
    uint32_t instanceVersion = 0;
    uint32_t enabledVersion = 0;
    uint32_t availableInstance = 0;
    uint32_t missingInstance = 0;
    uint32_t adapterCount = 0;
    uint32_t examined = 0;
    uint32_t selected = UINT32_MAX;
    bool enhanced = false;
    bool hasAdapter = false;
    uint32_t adapterApiVersion = 0;
    uint32_t adapterAvailable = 0;
    uint32_t extraRestrictions = kRestrictNone;
};

struct Gles3StartupInput {
    uint64_t runId = 0;
    uint32_t deviceGeneration = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    bool windowValid = false;
    bool profileMismatch = false;
    bool deviceCreated = false;
    bool swapchainCreated = false;
    StartupOutcome outcome = StartupOutcome::Failed;
    uint32_t extraRestrictions = kRestrictNone;
};

struct StartupDiagnosticRecord {
    uint64_t runId = 0;
    uint32_t deviceGeneration = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    StartupBackend backend = StartupBackend::GLES3;
    VulkanRawSupport vulkanRaw{};
    Gles3RawSupport gles3Raw{};
    StartupPolicy candidate = StartupPolicy::Unready;
    uint32_t restrictions = kRestrictNone;
    StartupPolicy enabledPolicy = StartupPolicy::Unready;
    bool swapchainEnabled = false;
    StartupPolicy finalPolicy = StartupPolicy::Unready;
    StartupFailureStage firstFailedStage = StartupFailureStage::None;
    StartupOutcome outcome = StartupOutcome::Failed;
};

[[nodiscard]] char FeatureSupportChar(FeatureSupport state) noexcept;
[[nodiscard]] const char* StartupBackendName(StartupBackend backend) noexcept;
[[nodiscard]] const char* StartupCandidateName(StartupPolicy policy) noexcept;
[[nodiscard]] const char* StartupFinalPolicyName(StartupPolicy policy) noexcept;
[[nodiscard]] const char* StartupEnabledSetName(StartupBackend backend, StartupPolicy enabledPolicy,
                                                bool swapchainEnabled) noexcept;
[[nodiscard]] const char* StartupFailureStageName(StartupFailureStage stage) noexcept;
[[nodiscard]] const char* StartupOutcomeName(StartupOutcome outcome) noexcept;

[[nodiscard]] StartupDiagnosticRecord BuildVulkanStartupRecord(const VulkanStartupInput& input) noexcept;
[[nodiscard]] StartupDiagnosticRecord BuildGles3StartupRecord(const Gles3StartupInput& input) noexcept;

// Writes a single-line structured log (RFC-0017 §3) into out[0..capacity-1], always null-terminating
// when capacity > 0. Returns the full length required (excluding null terminator), like snprintf.
[[nodiscard]] size_t FormatStartupDiagnosticLine(const StartupDiagnosticRecord& record, char* out,
                                                 size_t capacity) noexcept;

#if defined(NOVA_ANDROID_VULKAN) || defined(NOVA_STARTUP_DIAGNOSTICS_WITH_VULKAN_REQUIREMENTS)
[[nodiscard]] inline VulkanStartupInput MakeVulkanStartupInput(
    uint64_t runId, uint32_t deviceGeneration, uint32_t width, uint32_t height, bool windowValid,
    bool profileMismatch, bool deviceCreated, bool swapchainCreated, StartupOutcome outcome,
    const rhi::vulkan::Startup& startup, uint32_t extraRestrictions = kRestrictNone) noexcept {
    VulkanStartupInput in{};
    in.runId = runId;
    in.deviceGeneration = deviceGeneration;
    in.width = width;
    in.height = height;
    in.windowValid = windowValid;
    in.profileMismatch = profileMismatch;
    in.deviceCreated = deviceCreated;
    in.swapchainCreated = swapchainCreated;
    in.outcome = outcome;
    in.stage = static_cast<uint8_t>(startup.stage);
    in.loaderVersion = startup.loaderVersion;
    in.instanceVersion = startup.instanceVersion;
    in.enabledVersion = startup.enabledVersion;
    in.availableInstance = startup.availableInstance;
    in.missingInstance = startup.missingInstance;
    in.adapterCount = startup.adapterCount;
    in.examined = startup.examined;
    in.selected = startup.selected;
    in.enhanced = startup.enhanced;
    in.extraRestrictions = extraRestrictions;
    const uint32_t idx = (startup.selected < startup.examined && startup.selected < rhi::vulkan::Startup::kMaxAdapters)
                             ? startup.selected
                             : (startup.examined > 0 ? 0u : UINT32_MAX);
    if (idx < startup.examined && idx < rhi::vulkan::Startup::kMaxAdapters) {
        in.hasAdapter = true;
        in.adapterApiVersion = startup.adapters[idx].apiVersion;
        in.adapterAvailable = startup.adapters[idx].available;
    }
    return in;
}
#endif

} // namespace nova::android_game
