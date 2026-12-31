// Strictly zero-STL C++20 contract tests for the Android GLES3 and Vulkan
// rendering backends (engine/rendering/library/src/gles3.cpp and
// engine/rendering/library/src/vulkan.cpp).
//
// Build modes driven by tests/library/platform/android/run_backend_contracts.py:
//   1. Standalone (default): pure compile-time + runtime checks for GLES3/Vulkan
//      capability admission, version bounds, and rollback/isolation invariants.
//   2. Vulkan requirements (-DNOVA_BACKEND_CONTRACT_VULKAN_REQ=1): directly
//      exercises engine/rendering/rhi/backends/vulkan/vulkan_requirements.hpp
//      for Vulkan 1.0 rejection, missing extensions, 1.1 Classic vs 1.3 Modern
//      vs 1.3 Enhanced negotiation, and cross-adapter isolation.
//   3. GLES3 live harness (-DNOVA_BACKEND_CONTRACT_GLES3=1): links directly
//      against engine/rendering/library/src/gles3.cpp (with zero Vulkan headers
//      or symbols) verifying ResizeTarget() rollback consistency on
//      ReconfigureSwapchain failure, GLES2/capability rejection, zero silent
//      fallback, and leak-free CloseBackend().
//   4. Vulkan live harness (-DNOVA_BACKEND_CONTRACT_VULKAN=1): links directly
//      against engine/rendering/library/src/vulkan.cpp (with zero GLES3 headers
//      or symbols) verifying OpenBackend() swapchain-before-"ready":true
//      invariant, explicit capability rejection, zero silent fallback,
//      ResizeTarget() fail-closed semantics, and leak-free CloseBackend().
//   5. Vulkan validation harness (-DNOVA_GRAPHICS_TESTS=1): same adapter,
//      Auto versus explicit Modern on hardware lacking present fences.

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(NOVA_BACKEND_CONTRACT_VULKAN_REQ) || defined(NOVA_BACKEND_CONTRACT_VULKAN)
#include "vulkan_requirements.hpp"
#endif

#if defined(NOVA_BACKEND_CONTRACT_GLES3) || defined(NOVA_BACKEND_CONTRACT_VULKAN)
#include "backend_contract_stubs.hpp"
#include "graphics_internal.hpp"
#include <android/native_window.h>
#endif

namespace nova::backend_contracts {
namespace {

// Pure compile-time constants mirrored from ADR-0028 / RFC-0017 / GLES 3.0.6.
constexpr uint32_t kVkApi10 = 0x00400000u;
constexpr uint32_t kVkApi11 = 0x00401000u;
constexpr uint32_t kVkApi12 = 0x00402000u;
constexpr uint32_t kVkApi13 = 0x00403000u;
constexpr uint32_t kVkApiVariant1 = 0x20401000u;

constexpr uint32_t kGles2Major = 2u;
constexpr uint32_t kGles3Major = 3u;

[[nodiscard]] constexpr bool IsValidVulkanBaseline(uint32_t apiVersion) noexcept {
    const uint32_t variant = apiVersion >> 29;
    return variant == 0u && apiVersion >= kVkApi11;
}

[[nodiscard]] constexpr bool IsValidGlesBaseline(uint32_t major, uint32_t minor) noexcept {
    return major > kGles3Major || (major == kGles3Major && minor >= 0u);
}

static_assert(!IsValidVulkanBaseline(0u));
static_assert(!IsValidVulkanBaseline(kVkApi10));
static_assert(!IsValidVulkanBaseline(kVkApiVariant1));
static_assert(IsValidVulkanBaseline(kVkApi11));
static_assert(IsValidVulkanBaseline(kVkApi12));
static_assert(IsValidVulkanBaseline(kVkApi13));
static_assert(!IsValidGlesBaseline(kGles2Major, 0u));
static_assert(!IsValidGlesBaseline(1u, 1u));
static_assert(IsValidGlesBaseline(kGles3Major, 0u));
static_assert(IsValidGlesBaseline(kGles3Major, 2u));

struct TestContext {
    uint32_t assertions = 0;
    uint32_t failures = 0;
};

TestContext g_ctx{};

void Check(bool condition, const char* expr, int line) noexcept {
    ++g_ctx.assertions;
    if (!condition) {
        ++g_ctx.failures;
        fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
    }
}

#define NOVA_CHECK(expr) Check(static_cast<bool>(expr), #expr, __LINE__)

void RunPureSuite() noexcept {
    NOVA_CHECK(!IsValidVulkanBaseline(0u));
    NOVA_CHECK(!IsValidVulkanBaseline(kVkApi10));
    NOVA_CHECK(!IsValidVulkanBaseline(kVkApiVariant1));
    NOVA_CHECK(IsValidVulkanBaseline(kVkApi11));
    NOVA_CHECK(IsValidVulkanBaseline(kVkApi13));
    NOVA_CHECK(!IsValidGlesBaseline(kGles2Major, 0u));
    NOVA_CHECK(IsValidGlesBaseline(kGles3Major, 0u));
    NOVA_CHECK(IsValidGlesBaseline(kGles3Major, 2u));
}

#if defined(NOVA_BACKEND_CONTRACT_VULKAN_REQ) || defined(NOVA_BACKEND_CONTRACT_VULKAN)

nova::rhi::vulkan::Adapter MakeAdapter(uint32_t apiVersion, uint32_t available, uint32_t vendor = 0x5143u,
                                       uint32_t device = 0x0650u) noexcept {
    nova::rhi::vulkan::Adapter a{};
    a.apiVersion = apiVersion;
    a.vendorId = vendor;
    a.deviceId = device;
    a.driverVersion = 0x01020304u;
    a.family = 0u;
    a.available = available;
    return a;
}

void RunVulkanRequirementsSuite() noexcept {
    namespace vk = nova::rhi::vulkan;

    // 1. Reject Vulkan 1.0 loader explicitly at Stage::Loader (no silent GLES3 fallback).
    {
        vk::Startup s{};
        s.loaderVersion = vk::kMinValidApiVersion; // 1.0.0
        s.CheckInstance(vk::kInstance, false);
        NOVA_CHECK(s.hasFailure);
        NOVA_CHECK(s.stage == vk::Stage::Loader);
        NOVA_CHECK((s.missingInstance & vk::Loader11) != 0u);
        NOVA_CHECK(s.instanceVersion == 0u);
        NOVA_CHECK(!s.CanCreateDevice());
        NOVA_CHECK(strcmp(vk::PathName(s.finalPolicy), "unready") == 0);
    }

    // 2. Reject non-zero Vulkan API variant (e.g. Vulkan SC variant 1).
    {
        vk::Startup s{};
        s.loaderVersion = kVkApiVariant1;
        s.CheckInstance(vk::kInstance, false);
        NOVA_CHECK(s.hasFailure);
        NOVA_CHECK(s.stage == vk::Stage::Loader);
        NOVA_CHECK(!s.CanCreateDevice());
    }

    // 3. Reject missing required instance extensions (VK_KHR_surface / VK_KHR_android_surface).
    {
        vk::Startup s{};
        s.loaderVersion = vk::kVersion11;
        s.CheckInstance(vk::Surface, false); // missing AndroidSurface
        NOVA_CHECK(s.hasFailure);
        NOVA_CHECK(s.stage == vk::Stage::Instance);
        NOVA_CHECK((s.missingInstance & vk::AndroidSurface) != 0u);
        NOVA_CHECK(!s.CanCreateDevice());
    }

    // 4. Reject Vulkan 1.1 adapter missing required device capabilities (Swapchain, Depth32, Rgba8, etc.).
    {
        const uint32_t kRequiredDeviceBits[] = {
            vk::Swapchain, vk::GraphicsPresent, vk::Depth32, vk::SurfaceColor, vk::Rgba8, vk::R8,
        };
        for (uint32_t missingBit : kRequiredDeviceBits) {
            vk::Startup s{};
            s.loaderVersion = vk::kVersion11;
            s.CheckInstance(vk::kInstance, false);
            NOVA_CHECK(!s.hasFailure);
            s.stage = vk::Stage::Adapters;
            s.adapterCount = 1u;
            s.Record(MakeAdapter(vk::kVersion11, vk::kDevice & ~missingBit));
            NOVA_CHECK(s.eligible == 0u);
            NOVA_CHECK(!s.CanCreateDevice());
        }
    }

    // 5. Reject Vulkan 1.0 adapter even when Vulkan 1.3 loader is present.
    {
        vk::Startup s{};
        s.loaderVersion = vk::kVersion13;
        s.CheckInstance(vk::kInstance | vk::kEnhancedInstance, false);
        NOVA_CHECK(!s.hasFailure);
        s.stage = vk::Stage::Adapters;
        s.adapterCount = 1u;
        s.Record(MakeAdapter(kVkApi10, vk::kDevice));
        NOVA_CHECK(s.eligible == 0u);
        NOVA_CHECK(!s.CanCreateDevice());
    }

    // 6. Negotiate Vulkan 1.1 Classic baseline cleanly.
    {
        vk::Startup s{};
        s.loaderVersion = vk::kVersion11;
        s.CheckInstance(vk::kInstance, false);
        NOVA_CHECK(!s.hasFailure);
        NOVA_CHECK(s.instanceVersion == vk::kVersion11);
        s.stage = vk::Stage::Adapters;
        s.adapterCount = 1u;
        s.Record(MakeAdapter(vk::kVersion11, vk::kDevice));
        NOVA_CHECK(s.CanCreateDevice());
        NOVA_CHECK(s.candidatePath == vk::ExecutionPath::Classic);
        NOVA_CHECK(s.enabledVersion == vk::kVersion11);
        NOVA_CHECK(!s.enhanced);
        NOVA_CHECK(strcmp(vk::PathName(s.candidatePath), "classic") == 0);
    }

    // 7. Keep Modern available only to an explicit validation request.
    {
        vk::Startup s{};
        s.loaderVersion = vk::kVersion13;
        s.CheckInstance(vk::kInstance | vk::kModernInstance | vk::kValidation, true, vk::PathRequest::Modern);
        NOVA_CHECK(s.validationMode && s.requestedPath == vk::PathRequest::Modern);
        NOVA_CHECK(!s.hasFailure);
        NOVA_CHECK(s.instanceVersion == vk::kVersion13);
        s.stage = vk::Stage::Adapters;
        s.adapterCount = 1u;
        s.Record(MakeAdapter(vk::kVersion13, vk::kDevice | vk::kModernDevice));
        NOVA_CHECK(s.CanCreateDevice());
        NOVA_CHECK(s.candidatePath == vk::ExecutionPath::Modern);
        NOVA_CHECK(s.enabledVersion == vk::kVersion13);
        NOVA_CHECK(!s.enhanced);
        NOVA_CHECK(strcmp(vk::PathName(s.candidatePath), "modern") == 0);
        s.MarkReady();
        NOVA_CHECK(s.finalPolicy == vk::ExecutionPath::Modern && s.UsesModernRendering() && !s.UsesPresentFences());
    }

    // 8. Negotiate Vulkan 1.3 Enhanced when both instance and device present maintenance exist.
    {
        vk::Startup s{};
        s.loaderVersion = vk::kVersion13;
        s.CheckInstance(vk::kInstance | vk::kEnhancedInstance, false);
        NOVA_CHECK(!s.hasFailure);
        s.stage = vk::Stage::Adapters;
        s.adapterCount = 1u;
        s.Record(MakeAdapter(vk::kVersion13, vk::kDevice | vk::kEnhancedDevice));
        NOVA_CHECK(s.CanCreateDevice());
        NOVA_CHECK(s.candidatePath == vk::ExecutionPath::Enhanced);
        NOVA_CHECK(s.enabledVersion == vk::kVersion13);
        NOVA_CHECK(s.enhanced);
        NOVA_CHECK(strcmp(vk::PathName(s.candidatePath), "enhanced") == 0);
    }

    // 9. Cross-adapter isolation: never borrow modern/enhanced features from an ineligible adapter.
    {
        vk::Startup s{};
        s.loaderVersion = vk::kVersion13;
        s.CheckInstance(vk::kInstance | vk::kEnhancedInstance, false);
        s.stage = vk::Stage::Adapters;
        s.adapterCount = 2u;
        // Adapter 0: eligible Vulkan 1.1 Classic.
        s.Record(MakeAdapter(vk::kVersion11, vk::kDevice, 0x13b5u, 0x9090u));
        // Adapter 1: Vulkan 1.3 enhanced features, but missing Swapchain -> ineligible!
        s.Record(MakeAdapter(vk::kVersion13, (vk::kDevice | vk::kEnhancedDevice) & ~vk::Swapchain, 0x5143u, 0x0740u));
        NOVA_CHECK(s.CanCreateDevice());
        NOVA_CHECK(s.selected == 0u);
        NOVA_CHECK(s.candidatePath == vk::ExecutionPath::Classic);
        NOVA_CHECK(s.enabledVersion == vk::kVersion11);
    }

    // 10. Production forbids forced execution paths.
    {
        vk::Startup s{};
        s.loaderVersion = vk::kVersion13;
        s.CheckInstance(vk::kInstance | vk::kEnhancedInstance, false, vk::PathRequest::Classic);
        NOVA_CHECK(s.hasFailure);
        NOVA_CHECK(s.stage == vk::Stage::Validation);
        NOVA_CHECK((s.restrictionReasons & vk::RestrictionForcedPathRejectedRelease) != 0u);
    }

    // 11. Auto always follows ADR-0028, including when validation is enabled.
    // The supported tier remains available for a separate explicit request.
    for (uint32_t i = 0; i != 2; ++i) {
        vk::Startup s{};
        s.loaderVersion = vk::kVersion13;
        s.CheckInstance(vk::kInstance | vk::kEnhancedInstance | (i ? vk::kValidation : 0u), i != 0);
        NOVA_CHECK(!s.hasFailure && s.requestedPath == vk::PathRequest::Auto);
        s.stage = vk::Stage::Adapters;
        s.adapterCount = 1;
        auto adapter = MakeAdapter(vk::kVersion13, vk::kDevice | vk::kModernDevice | vk::SwapchainMaintenance);
        adapter.SetPresentFenceState(vk::QueryState::Unsupported);
        s.Record(adapter);
        NOVA_CHECK(s.CanCreateDevice());
        NOVA_CHECK(s.adapters[0].supportedPath == vk::ExecutionPath::Modern);
        NOVA_CHECK(s.candidatePath == vk::ExecutionPath::Classic && !s.enhanced);
        NOVA_CHECK(s.enabledVersion == vk::kVersion11 && s.DeviceExtensionsToEnable() == vk::Swapchain);
        NOVA_CHECK(s.DeviceFeaturesToEnable() == (vk::Device11 | vk::Swapchain));
        NOVA_CHECK(s.restrictionReasons == vk::RestrictionMissingPresentMaintenanceDevice);
        s.MarkReady();
        NOVA_CHECK(s.finalPolicy == vk::ExecutionPath::Classic);
        NOVA_CHECK(!s.UsesModernRendering() && !s.UsesPresentFences());
    }

    // 12. An incomplete 1.3 candidate ties a 1.2 baseline under Auto. A full
    // enhanced candidate still outranks both without borrowing their bits.
    {
        vk::Startup s{};
        s.loaderVersion = vk::kVersion13;
        s.CheckInstance(vk::kInstance | vk::kEnhancedInstance, false);
        s.stage = vk::Stage::Adapters;
        s.adapterCount = 3;
        s.Record(MakeAdapter(vk::kVersion12, vk::kDevice));
        s.Record(MakeAdapter(vk::kVersion13, vk::kDevice | vk::kModernDevice));
        NOVA_CHECK(s.selected == 0u && s.candidatePath == vk::ExecutionPath::Classic);
        NOVA_CHECK(s.enabledVersion == vk::kVersion11);
        s.Record(MakeAdapter(vk::kVersion13, vk::kDevice | vk::kEnhancedDevice));
        NOVA_CHECK(s.CanCreateDevice() && s.selected == 2u);
        NOVA_CHECK(s.candidatePath == vk::ExecutionPath::Enhanced && s.enabledVersion == vk::kVersion13);
        NOVA_CHECK(s.DeviceExtensionsToEnable() == (vk::Swapchain | vk::SwapchainMaintenance));
    }

    // 13. An explicit request needs both validation and the rendering feature set.
    {
        vk::Startup s{};
        s.loaderVersion = vk::kVersion13;
        s.CheckInstance(vk::kInstance | vk::kEnhancedInstance | vk::kValidation, true, vk::PathRequest::Modern);
        s.stage = vk::Stage::Adapters;
        s.adapterCount = 1;
        s.Record(MakeAdapter(vk::kVersion13, (vk::kDevice | vk::kEnhancedDevice) & ~vk::Timeline));
        NOVA_CHECK(!s.CanCreateDevice() && s.candidatePath == vk::ExecutionPath::Unready);
        NOVA_CHECK((s.restrictionReasons & vk::RestrictionForcedPathUnsupported) != 0u);
        NOVA_CHECK((s.restrictionReasons & vk::RestrictionMissingModernRenderFeatures) != 0u);
    }
}

#endif // NOVA_BACKEND_CONTRACT_VULKAN_REQ || NOVA_BACKEND_CONTRACT_VULKAN

#if defined(NOVA_BACKEND_CONTRACT_GLES3)

void RunGles3BackendSuite() noexcept {
    using namespace nova::graphics;
    using namespace nova::graphics::detail;
    namespace stubs = nova::backend_stubs;

    ANativeWindow win1{1080, 2400};
    ANativeWindow win2{720, 1280};
    const nova::AllocatorContext alloc = stubs::TestAllocator();
    const nova::AllocatorContext invalidAlloc{};

    // 1. OpenBackend parameter & guard checks.
    {
        stubs::Reset();
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, "#canvas", 1080, 2400, 1, 1}) == nova::Status::Unsupported);
        NOVA_CHECK(b.host == nullptr && b.gpu == nullptr && !b.chain);
        NOVA_CHECK(OpenBackend(b, alloc, {nullptr, nullptr, 1080, 2400, 1, 1}) == nova::Status::Invalid);
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 0, 2400, 1, 1}) == nova::Status::Invalid);
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 0, 1, 1}) == nova::Status::Invalid);
        NOVA_CHECK(OpenBackend(b, invalidAlloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Invalid);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 2. Explicit GLES2 / capability rejection: fails with Status::Unsupported, zero silent fallback, zero leaks.
    {
        stubs::Reset();
        stubs::SetGlesCreateError(nova::ErrorCode::UnsupportedPlatform);
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Unsupported);
        NOVA_CHECK(b.host == nullptr && b.gpu == nullptr && !b.chain);
        NOVA_CHECK(stubs::GlesCreateSwapchainCalls() == 0u);
        NOVA_CHECK(stubs::GlesContextLogCount() == 0u && stubs::GlesContextLog()[0] == 0);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 3. Swapchain creation failure during OpenBackend cleans up host & device with zero leaks.
    {
        stubs::Reset();
        stubs::SetGlesCreateSwapchainError(nova::ErrorCode::OutOfMemory);
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Capacity);
        NOVA_CHECK(b.host == nullptr && b.gpu == nullptr && !b.chain);
        NOVA_CHECK(stubs::GlesContextLogCount() == 0u && stubs::GlesContextLog()[0] == 0);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 4. Happy open + Conflict on double open + normal ResizeTarget + Acquire/ReadPixels/Present + Close.
    {
        stubs::Reset();
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Ok);
        NOVA_CHECK(b.host != nullptr && b.gpu != nullptr && static_cast<bool>(b.chain));
        NOVA_CHECK(b.pollShutdown != nullptr);
        NOVA_CHECK(b.adapterVendor == 0u && b.adapterDevice == 0u);
        // The renderer includes a quote, a backslash and a two-byte UTF-8 character.
        const char* context =
            "NOVA_GLES3 {\"backend\":\"gles3\",\"targetGeneration\":1,\"width\":1080,\"height\":2400,"
            "\"realEgl\":true,\"pbuffer\":false,\"vendorHex\":\"54657374\","
            "\"rendererHex\":\"475055225cc3a9\",\"versionHex\":\"4f70656e474c20455320332e32\"}";
        NOVA_CHECK(stubs::GlesContextLogCount() == 1u && strcmp(stubs::GlesContextLog(), context) == 0);
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Conflict);

        // Normal resize 1080x2400 -> 2400x1080.
        NOVA_CHECK(ResizeTarget(b, {&win1, nullptr, 2400, 1080, 1, 2}) == nova::Status::Ok);
        NOVA_CHECK(stubs::GlesCurrentSurfaceWidth() == 2400u);
        NOVA_CHECK(stubs::GlesCurrentSurfaceHeight() == 1080u);
        NOVA_CHECK(stubs::GlesSurfaceExtentWidth() == 2400u);
        NOVA_CHECK(stubs::GlesResumeCalls() == 0u && stubs::GlesSurfaceLog()[0] == 0);
        NOVA_CHECK(stubs::GlesContextLogCount() == 1u);
        NOVA_CHECK(stubs::GlesSurfaceExtentHeight() == 1080u);

        // Reject mismatched window or zero dimensions on ResizeTarget.
        NOVA_CHECK(ResizeTarget(b, {&win2, nullptr, 720, 1280, 1, 3}) == nova::Status::Unavailable);
        NOVA_CHECK(ResizeTarget(b, {&win1, nullptr, 0, 1080, 1, 3}) == nova::Status::Unavailable);

        // Acquire + reject resize while image held + Present.
        nova::rhi::SwapchainImage img{};
        NOVA_CHECK(AcquireTarget(b, img) == nova::Status::Ok);
        NOVA_CHECK(img.valid);
        NOVA_CHECK(ResizeTarget(b, {&win1, nullptr, 800, 600, 1, 4}) == nova::Status::Unavailable);
        NOVA_CHECK(PresentTarget(b, img, {1u, img.epoch}) == nova::Status::Ok);
        NOVA_CHECK(b.pollShutdown(b));

        CloseBackend(b);
        NOVA_CHECK(b.host == nullptr && b.gpu == nullptr && !b.chain);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // Replay the two rotation geometries with the previous EGL buffer still live.
    for (uint32_t i = 0; i < 2; ++i) {
        stubs::Reset();
        Backend b{};
        const uint32_t oldHeight = i ? 2162u : 2460u;
        const uint32_t newHeight = i ? 782u : 1080u;
        ANativeWindow window{1080, static_cast<int32_t>(oldHeight)};
        NOVA_CHECK(OpenBackend(b, alloc, {&window, nullptr, 1080, oldHeight, 1, 1}) == nova::Status::Ok);
        auto* const gpu = b.gpu;
        const auto chain = b.chain;
        window = {2360, static_cast<int32_t>(newHeight)};
        stubs::SetGlesReportedExtent(1080, oldHeight, 1);
        NOVA_CHECK(ResizeTarget(b, {&window, nullptr, 2360, newHeight, 1, 2}) == nova::Status::Ok);
        NOVA_CHECK(b.gpu == gpu && b.chain == chain);
        NOVA_CHECK(stubs::GlesResumeCalls() == 1u && stubs::GlesResumeWindow() == &window);
        NOVA_CHECK(stubs::GlesReconfigureCalls() == 1u && stubs::GlesCreateSwapchainCalls() == 1u);
        NOVA_CHECK(stubs::GlesCurrentSurfaceWidth() == 2360u && stubs::GlesCurrentSurfaceHeight() == newHeight);
        NOVA_CHECK(stubs::GlesSurfaceExtentWidth() == 2360u && stubs::GlesSurfaceExtentHeight() == newHeight);
        const char* expected =
            i ? "NOVA_GLES_SURFACE requested=2360x782 live=1080x2162 chain=1080x2162 rebound=2360x782 status=0"
              : "NOVA_GLES_SURFACE requested=2360x1080 live=1080x2460 chain=1080x2460 rebound=2360x1080 status=0";
        NOVA_CHECK(strcmp(stubs::GlesSurfaceLog(), expected) == 0);
        nova::rhi::SwapchainImage image{};
        NOVA_CHECK(AcquireTarget(b, image) == nova::Status::Ok);
        NOVA_CHECK(PresentTarget(b, image, {1u, image.epoch}) == nova::Status::Ok);
        NOVA_CHECK(!ConfirmLost(b));
        CloseBackend(b);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // No rebind until the last GPU submission retires. A second mismatch
    // stays pending, without publishing a new chain or acquiring either size.
    {
        stubs::Reset();
        Backend b{};
        const Surface next{&win1, nullptr, 2400, 1080, 1, 2};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Ok);
        nova::rhi::SwapchainImage image{};
        NOVA_CHECK(AcquireTarget(b, image) == nova::Status::Ok);
        NOVA_CHECK(PresentTarget(b, image, {1u, image.epoch}) == nova::Status::Ok);
        stubs::SetGlesBusy(true);
        stubs::SetGlesReportedExtent(1080, 2400, 3);
        NOVA_CHECK(ResizeTarget(b, next) == nova::Status::Pending);
        NOVA_CHECK(stubs::GlesResumeCalls() == 0u && stubs::GlesReconfigureCalls() == 0u);
        NOVA_CHECK(AcquireTarget(b, image) == nova::Status::Unavailable);
        stubs::SetGlesBusy(false);
        NOVA_CHECK(ResizeTarget(b, next) == nova::Status::Pending);
        NOVA_CHECK(stubs::GlesResumeCalls() == 1u && stubs::GlesReconfigureCalls() == 0u);
        NOVA_CHECK(stubs::GlesSurfaceExtentWidth() == 0u && stubs::GlesSurfaceExtentHeight() == 0u);
        NOVA_CHECK(strstr(stubs::GlesSurfaceLog(), "chain=1080x2400 rebound=1080x2400 status=1") != nullptr);
        NOVA_CHECK(AcquireTarget(b, image) == nova::Status::Unavailable);
        NOVA_CHECK(PresentTarget(b, image, {2u, image.epoch}) == nova::Status::Stale);
        NOVA_CHECK(ResizeTarget(b, next) == nova::Status::Ok);
        NOVA_CHECK(stubs::GlesResumeCalls() == 1u && stubs::GlesReconfigureCalls() == 1u);
        NOVA_CHECK(AcquireTarget(b, image) == nova::Status::Ok);
        NOVA_CHECK(PresentTarget(b, image, {2u, image.epoch}) == nova::Status::Ok);
        NOVA_CHECK(!ConfirmLost(b));
        CloseBackend(b);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // Rebinding can detach the old surface before a failure. Never reuse
    // that binding, or mistake a surface error for confirmed context loss.
    for (uint32_t i = 0; i < 2; ++i) {
        stubs::Reset();
        Backend b{};
        const Surface next{&win1, nullptr, 2400, 1080, 1, 2};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Ok);
        stubs::SetGlesReportedExtent(1080, 2400, 1);
        stubs::SetGlesResumeError(i ? nova::ErrorCode::DeviceLost : nova::ErrorCode::InternalError);
        NOVA_CHECK(ResizeTarget(b, next) == (i ? nova::Status::Unavailable : nova::Status::Failed));
        NOVA_CHECK(ConfirmLost(b) == (i != 0u));
        NOVA_CHECK(strstr(stubs::GlesSurfaceLog(), "rebound=0x0") != nullptr);
        NOVA_CHECK(ResizeTarget(b, next) == nova::Status::Unavailable);
        NOVA_CHECK(stubs::GlesResizeSurfaceCalls() == 1u && stubs::GlesReconfigureCalls() == 0u);
        NOVA_CHECK(stubs::GlesSurfaceExtentWidth() == 0u && stubs::GlesSurfaceExtentHeight() == 0u);
        nova::rhi::SwapchainImage image{};
        NOVA_CHECK(AcquireTarget(b, image) == nova::Status::Unavailable);
        CloseBackend(b);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // A different native window goes through a fresh backend. Failed or
    // stale initial bindings never escape OpenBackend, and retry is safe.
    {
        stubs::Reset();
        Backend b{};
        const Surface replacement{&win2, nullptr, 720, 1280, 1, 2};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Ok);
        NOVA_CHECK(ResizeTarget(b, replacement) == nova::Status::Unavailable);
        NOVA_CHECK(stubs::GlesResumeCalls() == 0u);
        CloseBackend(b);
        stubs::SetGlesReportedExtent(720, 2400, 1);
        stubs::SetGlesResumeError(nova::ErrorCode::InternalError);
        NOVA_CHECK(OpenBackend(b, alloc, replacement) == nova::Status::Failed);
        NOVA_CHECK(b.host == nullptr && b.gpu == nullptr && !b.chain && stubs::LiveAllocations() == 0u);
        stubs::SetGlesReportedExtent(720, 2400, 2);
        NOVA_CHECK(OpenBackend(b, alloc, replacement) == nova::Status::Pending);
        NOVA_CHECK(b.host == nullptr && b.gpu == nullptr && !b.chain && stubs::LiveAllocations() == 0u);
        NOVA_CHECK(stubs::GlesCreateSwapchainCalls() == 1u);
        stubs::SetGlesReportedExtent(1080, 1280, 1);
        NOVA_CHECK(OpenBackend(b, alloc, replacement) == nova::Status::Ok);
        NOVA_CHECK(stubs::GlesCreateSwapchainCalls() == 2u);
        NOVA_CHECK(stubs::GlesResumeCalls() == 3u && stubs::GlesResumeWindow() == &win2);
        NOVA_CHECK(stubs::GlesSurfaceExtentWidth() == 720u && stubs::GlesSurfaceExtentHeight() == 1280u);
        NOVA_CHECK(strstr(stubs::GlesSurfaceLog(), "chain=0x0 rebound=720x1280 status=0") != nullptr);
        nova::rhi::SwapchainImage image{};
        NOVA_CHECK(AcquireTarget(b, image) == nova::Status::Ok);
        NOVA_CHECK(PresentTarget(b, image, {1u, image.epoch}) == nova::Status::Ok);
        CloseBackend(b);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // A pending mismatch must not erase the chain size needed on rollback.
    {
        stubs::Reset();
        Backend b{};
        const Surface next{&win1, nullptr, 2400, 1080, 1, 2};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Ok);
        stubs::SetGlesReportedExtent(1080, 2400, 2);
        NOVA_CHECK(ResizeTarget(b, next) == nova::Status::Pending);
        stubs::SetGlesReconfigureError(nova::ErrorCode::OutOfMemory);
        NOVA_CHECK(ResizeTarget(b, next) == nova::Status::Capacity);
        NOVA_CHECK(stubs::GlesSurfaceExtentWidth() == 1080u && stubs::GlesSurfaceExtentHeight() == 2400u);
        nova::rhi::SwapchainImage image{};
        NOVA_CHECK(AcquireTarget(b, image) == nova::Status::Ok);
        NOVA_CHECK(PresentTarget(b, image, {1u, image.epoch}) == nova::Status::Ok);
        CloseBackend(b);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 5. ResizeTarget rollback consistency (Case A): ReconfigureSwapchain fails, rollback ResizeSurface
    //    succeeds and matches old extent -> host->extent & surface restored to 1080x2400, AcquireTarget succeeds!
    {
        stubs::Reset();
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Ok);

        stubs::SetGlesReconfigureError(nova::ErrorCode::OutOfMemory);
        stubs::SetGlesRollbackBehavior(stubs::GlesRollbackMode::RestoreOk);

        NOVA_CHECK(ResizeTarget(b, {&win1, nullptr, 2400, 1080, 1, 2}) == nova::Status::Capacity);
        // ResizeSurface called twice: forward (2400x1080) then rollback (1080x2400).
        NOVA_CHECK(stubs::GlesResizeSurfaceCalls() == 2u);
        NOVA_CHECK(stubs::GlesCurrentSurfaceWidth() == 1080u);
        NOVA_CHECK(stubs::GlesCurrentSurfaceHeight() == 2400u);
        NOVA_CHECK(stubs::GlesSurfaceExtentWidth() == 1080u);
        NOVA_CHECK(stubs::GlesSurfaceExtentHeight() == 2400u);
        NOVA_CHECK(!ConfirmLost(b));

        // Because EGL surface and host->extent were faithfully restored to match the old swapchain,
        // AcquireTarget remains usable!
        nova::rhi::SwapchainImage img{};
        NOVA_CHECK(AcquireTarget(b, img) == nova::Status::Ok);
        NOVA_CHECK(PresentTarget(b, img, {1u, img.epoch}) == nova::Status::Ok);

        CloseBackend(b);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 6. ResizeTarget rollback consistency (Case B): ReconfigureSwapchain fails AND rollback
    //    ResizeSurface FAILS -> fail-closed! host->extent & surface zeroed to {0,0}, AcquireTarget Unavailable.
    {
        stubs::Reset();
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Ok);

        stubs::SetGlesReconfigureError(nova::ErrorCode::InternalError);
        stubs::SetGlesRollbackBehavior(stubs::GlesRollbackMode::RestoreError);

        NOVA_CHECK(ResizeTarget(b, {&win1, nullptr, 2400, 1080, 1, 2}) == nova::Status::Failed);
        NOVA_CHECK(stubs::GlesResizeSurfaceCalls() == 2u);
        NOVA_CHECK(stubs::GlesSurfaceExtentWidth() == 0u);
        NOVA_CHECK(stubs::GlesSurfaceExtentHeight() == 0u);

        nova::rhi::SwapchainImage img{};
        NOVA_CHECK(AcquireTarget(b, img) == nova::Status::Unavailable);

        CloseBackend(b);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 7. ResizeTarget rollback consistency (Case C): ReconfigureSwapchain fails, rollback ResizeSurface
    //    returns Ok BUT GetContextInfo() reports mismatched surfaceWidth/surfaceHeight -> fail-closed {0,0}!
    {
        stubs::Reset();
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Ok);

        stubs::SetGlesReconfigureError(nova::ErrorCode::InternalError);
        stubs::SetGlesRollbackBehavior(stubs::GlesRollbackMode::RestoreMismatchedExtent);

        NOVA_CHECK(ResizeTarget(b, {&win1, nullptr, 2400, 1080, 1, 2}) == nova::Status::Failed);
        NOVA_CHECK(stubs::GlesResizeSurfaceCalls() == 2u);
        NOVA_CHECK(stubs::GlesSurfaceExtentWidth() == 0u);
        NOVA_CHECK(stubs::GlesSurfaceExtentHeight() == 0u);

        nova::rhi::SwapchainImage img{};
        NOVA_CHECK(AcquireTarget(b, img) == nova::Status::Unavailable);

        CloseBackend(b);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 8. ResizeTarget rollback consistency (Case D): ReconfigureSwapchain fails with EGL_CONTEXT_LOST ->
    //    must NOT attempt rollback ResizeSurface, must zero extent, ConfirmLost == true, Acquire Unavailable.
    {
        stubs::Reset();
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Ok);

        stubs::SetGlesReconfigureError(nova::ErrorCode::DeviceLost);
        stubs::SetGlesRollbackBehavior(stubs::GlesRollbackMode::ContextLostOnReconfigure);

        NOVA_CHECK(ResizeTarget(b, {&win1, nullptr, 2400, 1080, 1, 2}) == nova::Status::Unavailable);
        // Only the forward ResizeSurface ran; rollback was skipped because contextLost is true.
        NOVA_CHECK(stubs::GlesResizeSurfaceCalls() == 1u);
        NOVA_CHECK(stubs::GlesSurfaceExtentWidth() == 0u);
        NOVA_CHECK(stubs::GlesSurfaceExtentHeight() == 0u);
        NOVA_CHECK(ConfirmLost(b));

        nova::rhi::SwapchainImage img{};
        NOVA_CHECK(AcquireTarget(b, img) == nova::Status::Unavailable);

        CloseBackend(b);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 9. Forward ResizeSurface failure leaves extent intact without calling ReconfigureSwapchain.
    {
        stubs::Reset();
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Ok);

        stubs::SetGlesResizeSurfaceError(nova::ErrorCode::SurfaceLost);
        NOVA_CHECK(ResizeTarget(b, {&win1, nullptr, 2400, 1080, 1, 2}) == nova::Status::Unavailable);
        NOVA_CHECK(stubs::GlesReconfigureCalls() == 0u);
        NOVA_CHECK(stubs::GlesSurfaceExtentWidth() == 1080u);
        NOVA_CHECK(stubs::GlesSurfaceExtentHeight() == 2400u);

        CloseBackend(b);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }
}

#endif // NOVA_BACKEND_CONTRACT_GLES3

#if defined(NOVA_BACKEND_CONTRACT_VULKAN)

bool LogContains(uint32_t idx, const char* needle) noexcept {
    const char* line = nova::backend_stubs::LogLine(idx);
    return line != nullptr && strstr(line, needle) != nullptr;
}

nova::rhi::vulkan::Adapter ProbeAdapter(uint32_t api, uint32_t family, bool maintenance) noexcept {
    namespace vk = nova::rhi::vulkan;
    using State = vk::QueryState;
    auto adapter = MakeAdapter(api, vk::Depth32 | vk::SurfaceColor | vk::Rgba8 | vk::R8);
    adapter.family = UINT32_MAX;
    adapter.ObserveQueue(0, true, false);
    adapter.ObserveQueue(family, true, true);
    adapter.queueQuery = State::Supported;
    adapter.surfaceQuery = State::Supported;
    adapter.SetExtensionStates(State::Supported, maintenance ? State::Supported : State::Unsupported);
    if (vk::AtLeast(api, vk::kVersion13)) {
        adapter.SetRenderFeatureStates(State::Supported, State::Supported, State::Supported);
    }
    return adapter;
}

struct ExpectedCaps {
    const char* policy;
    uint32_t instanceAvailable;
    uint32_t deviceAvailable;
    uint32_t instanceExtensions;
    uint32_t deviceExtensions;
    uint32_t enabledFeatures;
    uint32_t unqueriedFeatures;
    uint32_t failedFeatures;
    uint32_t restrictions;
};

// Compare the complete record to reject missing, duplicated or reordered keys,
// including accidental mixing of advertised and actually enabled features.
void CheckCaps(const nova::rhi::vulkan::Adapter& gpu, const nova::graphics::Surface& surface, uint32_t images,
               uint32_t transform, const ExpectedCaps& expected) noexcept {
    namespace stubs = nova::backend_stubs;
    NOVA_CHECK(stubs::LogCountAtSwapchainCreate() == 0u);
    NOVA_CHECK(stubs::LogCount() == 2u);
    NOVA_CHECK(stubs::VulkanLogChannel(0u, true) && stubs::VulkanLogChannel(1u, true));
    NOVA_CHECK(LogContains(0u, "NOVA_VULKAN {\"ready\":true,\"stage\":8,"));
    NOVA_CHECK(!LogContains(0u, "NOVA_VK_CAPS") && !LogContains(1u, "NOVA_VULKAN"));
    char record[1024]{};
    const int length = snprintf(
        record, sizeof(record),
        "NOVA_VK_CAPS {\"schema\":1,\"policy\":\"%s\",\"vendor\":\"0x%x\",\"device\":\"0x%x\",\"driver\":\"0x%x\","
        "\"queueFamily\":%u,\"queueQuery\":1,\"surfaceQuery\":1,\"width\":%u,\"height\":%u,"
        "\"imageCount\":%u,\"surfaceTransform\":%u,\"format\":\"RGBA8Unorm\",\"colorSpace\":\"SRGB_NONLINEAR\","
        "\"presentMode\":\"FIFO\",\"instanceAvailable\":\"0x%x\",\"deviceAvailable\":\"0x%x\","
        "\"instanceExtensions\":\"0x%x\",\"deviceExtensions\":\"0x%x\",\"enabledFeatures\":\"0x%x\","
        "\"unqueriedFeatures\":\"0x%x\",\"failedFeatures\":\"0x%x\",\"restrictions\":\"0x%x\"}",
        expected.policy, gpu.vendorId, gpu.deviceId, gpu.driverVersion, gpu.family, surface.width, surface.height,
        images, transform, expected.instanceAvailable, expected.deviceAvailable, expected.instanceExtensions,
        expected.deviceExtensions, expected.enabledFeatures, expected.unqueriedFeatures, expected.failedFeatures,
        expected.restrictions);
    NOVA_CHECK(length > 0 && static_cast<size_t>(length) < sizeof(record));
    const char* line = stubs::LogLine(1u);
    NOVA_CHECK(line && strcmp(line, record) == 0);
}

// Replay the original 1.3 probe in production and a separate validation build.
// Eligibility for Modern must not implicitly change either build's Auto policy.
void CheckPartialMaintenance(bool validation, nova::rhi::vulkan::PathRequest request) noexcept {
    using namespace nova::graphics;
    using namespace nova::graphics::detail;
    namespace stubs = nova::backend_stubs;
    namespace vk = nova::rhi::vulkan;
    stubs::Reset();
    const auto gpu = ProbeAdapter(vk::kVersion13, 2u, true);
    const uint32_t available =
        vk::kInstance | vk::kModernInstance | vk::SurfaceCapabilities2 | (validation ? vk::kValidation : 0u);
    stubs::SetVulkanProbe(vk::kVersion13, available, gpu, 4u, 8u, request);
    Backend b{};
    ANativeWindow window{720, 1280};
    const Surface surface{&window, nullptr, 720, 1280, 1, 1};
    if (!validation && request == vk::PathRequest::Modern) {
        NOVA_CHECK(OpenBackend(b, stubs::TestAllocator(), surface) == nova::Status::Unsupported);
        NOVA_CHECK(!b.host && !b.gpu && !b.chain);
        NOVA_CHECK(stubs::VulkanCreateSwapchainCalls() == 0u);
        NOVA_CHECK(stubs::LogCount() == 1u && stubs::VulkanLogChannel(0u, false));
        NOVA_CHECK(LogContains(0u, "NOVA_VULKAN {\"ready\":false,\"stage\":2,"));
        NOVA_CHECK(!LogContains(0u, "NOVA_VK_CAPS") && !stubs::LogLine(1u));
    } else {
        NOVA_CHECK(OpenBackend(b, stubs::TestAllocator(), surface) == nova::Status::Ok);
        const uint32_t instanceExtensions =
            vk::Surface | vk::AndroidSurface | (validation ? vk::DebugUtils | vk::SyncValidation : 0u);
        constexpr auto restrictions =
            vk::RestrictionMissingPresentMaintenanceInstance | vk::RestrictionMissingPresentMaintenanceDevice;
        constexpr auto exposed = vk::kDevice | vk::kModernDevice | vk::SwapchainMaintenance;
        if (request == vk::PathRequest::Modern) {
            NOVA_CHECK(LogContains(0u, "\"policy\":\"modern\""));
            NOVA_CHECK(LogContains(0u, "\"enabledApi\":\"0x403000\""));
            CheckCaps(gpu, surface, 4u, 8u,
                      {"modern", available, exposed, instanceExtensions, vk::Swapchain,
                       vk::Swapchain | vk::kModernDevice, vk::PresentFences, 0u, restrictions});
        } else {
            NOVA_CHECK(LogContains(0u, "\"enabledApi\":\"0x401000\",\"policy\":\"classic\""));
            CheckCaps(gpu, surface, 4u, 8u,
                      {"classic", available, exposed, instanceExtensions, vk::Swapchain, vk::Device11 | vk::Swapchain,
                       vk::PresentFences, 0u, restrictions});
        }
    }
    CloseBackend(b);
    NOVA_CHECK(stubs::LiveAllocations() == 0u);
}

#if defined(NOVA_GRAPHICS_TESTS)
void RunVulkanValidationSuite() noexcept {
    namespace vk = nova::rhi::vulkan;
    CheckPartialMaintenance(true, vk::PathRequest::Auto);
    CheckPartialMaintenance(true, vk::PathRequest::Modern);
}
#else
void RunVulkanBackendSuite() noexcept {
    using namespace nova::graphics;
    using namespace nova::graphics::detail;
    namespace stubs = nova::backend_stubs;
    namespace vk = nova::rhi::vulkan;
    using State = vk::QueryState;
    constexpr auto kFullInstance = vk::kInstance | vk::kEnhancedInstance;
    constexpr auto kAllInstanceExtensions = vk::Surface | vk::AndroidSurface | vk::kPresentMaintenanceInstance;
    constexpr auto kRenderQueries = vk::DynamicRendering | vk::Synchronization2 | vk::Timeline;

    ANativeWindow win1{1080, 2400};
    ANativeWindow win2{720, 1280};
    const nova::AllocatorContext alloc = stubs::TestAllocator();
    const nova::AllocatorContext invalidAlloc{};

    // 1. OpenBackend parameter & guard checks.
    {
        stubs::Reset();
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, "#canvas", 1080, 2400, 1, 1}) == nova::Status::Unsupported);
        NOVA_CHECK(OpenBackend(b, alloc, {nullptr, nullptr, 1080, 2400, 1, 1}) == nova::Status::Invalid);
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 0, 2400, 1, 1}) == nova::Status::Invalid);
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 0, 1, 1}) == nova::Status::Invalid);
        NOVA_CHECK(OpenBackend(b, invalidAlloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Invalid);
        NOVA_CHECK(stubs::LogCount() == 0u);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 2. Explicit capability rejection (Vulkan 1.0 / missing baseline extensions):
    //    Open() fails -> logs NOVA_VULKAN "ready":false,"policy":"none", never calls CreateSwapchain,
    //    never emits "ready":true, leaves backend empty (zero silent fallback to GLES3), zero leaks.
    {
        stubs::Reset();
        stubs::SetVulkanProbe(vk::kMinValidApiVersion, vk::kInstance, {}, 0u, 0u);
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Unsupported);
        NOVA_CHECK(b.host == nullptr && b.gpu == nullptr && !b.chain);
        NOVA_CHECK(stubs::VulkanCreateSwapchainCalls() == 0u);
        NOVA_CHECK(stubs::LogCount() == 1u);
        NOVA_CHECK(LogContains(0u, "NOVA_VULKAN "));
        NOVA_CHECK(LogContains(0u, "\"ready\":false"));
        NOVA_CHECK(LogContains(0u, "\"policy\":\"none\""));
        NOVA_CHECK(!LogContains(0u, "\"ready\":true"));
        NOVA_CHECK(stubs::VulkanLogChannel(0u, false) && LogContains(0u, "\"stage\":0,"));
        NOVA_CHECK(!LogContains(0u, "NOVA_VK_CAPS") && !stubs::LogLine(1u));
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 3. Swapchain-before-"ready":true invariant (FAILURE case):
    //    VulkanDevice::Open() succeeds (Vulkan 1.3 Enhanced), THEN CreateSwapchain() FAILS ->
    //    MUST NOT emit "ready":true before CreateSwapchain! Must emit ONLY "ready":false,"policy":"none"
    //    with stage == Allocator, leave backend empty, and release all memory!
    {
        stubs::Reset();
        auto gpu = ProbeAdapter(vk::kVersion13, 3u, true);
        gpu.deviceId = 0x0740u;
        gpu.SetPresentFenceState(State::Supported);
        stubs::SetVulkanProbe(vk::kVersion13, kFullInstance, gpu, 5u, 4u);
        stubs::SetVulkanCreateSwapchainError(nova::ErrorCode::SurfaceLost);
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Unavailable);
        NOVA_CHECK(b.host == nullptr && b.gpu == nullptr && !b.chain);
        NOVA_CHECK(stubs::VulkanCreateSwapchainCalls() == 1u);
        // Zero logs must have been emitted before CreateSwapchain ran!
        NOVA_CHECK(stubs::LogCountAtSwapchainCreate() == 0u);
        NOVA_CHECK(stubs::LogCount() == 1u);
        NOVA_CHECK(LogContains(0u, "NOVA_VULKAN "));
        NOVA_CHECK(LogContains(0u, "\"ready\":false"));
        NOVA_CHECK(LogContains(0u, "\"policy\":\"none\""));
        NOVA_CHECK(!LogContains(0u, "\"ready\":true"));
        NOVA_CHECK(stubs::VulkanLogChannel(0u, false) && LogContains(0u, "\"stage\":7,"));
        NOVA_CHECK(!LogContains(0u, "NOVA_VK_CAPS") && !stubs::LogLine(1u));
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 4. Swapchain-before-"ready":true invariant (SUCCESS case — Vulkan 1.1 Classic):
    //    Verify LogCountAtSwapchainCreate == 0 (log emitted strictly AFTER CreateSwapchain succeeds),
    //    and log contains "ready":true, "enabledApi":"0x401000", "policy":"classic", exact vendor/device.
    {
        stubs::Reset();
        auto gpu = ProbeAdapter(vk::kVersion11, 7u, false);
        gpu.vendorId = 0x13b5u;
        gpu.deviceId = 0x9090u;
        stubs::SetVulkanProbe(vk::kVersion11, vk::kInstance, gpu, 4u, 2u);
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Ok);
        NOVA_CHECK(b.host != nullptr && b.gpu != nullptr && static_cast<bool>(b.chain));
        NOVA_CHECK(b.adapterVendor == 0x13b5u && b.adapterDevice == 0x9090u);
        NOVA_CHECK(stubs::VulkanCreateSwapchainCalls() == 1u);
        NOVA_CHECK(stubs::LogCountAtSwapchainCreate() == 0u);
        NOVA_CHECK(stubs::LogCount() == 2u);
        NOVA_CHECK(LogContains(0u, "NOVA_VULKAN "));
        NOVA_CHECK(LogContains(0u, "\"ready\":true"));
        NOVA_CHECK(LogContains(0u, "\"enabledApi\":\"0x401000\""));
        NOVA_CHECK(LogContains(0u, "\"policy\":\"classic\""));
        NOVA_CHECK(LogContains(0u, "\"vendor\":\"0x13b5\""));
        NOVA_CHECK(LogContains(0u, "\"device\":\"0x9090\""));
        CheckCaps(gpu, {&win1, nullptr, 1080, 2400, 1, 1}, 4u, 2u,
                  {"classic", vk::kInstance, vk::kDevice, vk::Surface | vk::AndroidSurface, vk::Swapchain,
                   vk::Device11 | vk::Swapchain, kRenderQueries | vk::PresentFences, 0u, vk::RestrictionBelowVulkan13});
        // Double open rejected.
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Conflict);
        NOVA_CHECK(stubs::LogCount() == 2u);

        CloseBackend(b);
        NOVA_CHECK(b.host == nullptr && b.gpu == nullptr && !b.chain);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 5. Swapchain-before-"ready":true invariant (SUCCESS case — Vulkan 1.3 Enhanced) +
    //    ResizeTarget success & fail-closed behavior + Acquire/Present + CloseBackend.
    {
        stubs::Reset();
        auto gpu = ProbeAdapter(vk::kVersion13, 3u, true);
        gpu.deviceId = 0x0740u;
        gpu.SetPresentFenceState(State::Supported);
        stubs::SetVulkanProbe(vk::kVersion13, kFullInstance, gpu, 5u, 4u);
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Ok);
        NOVA_CHECK(stubs::LogCountAtSwapchainCreate() == 0u);
        NOVA_CHECK(stubs::LogCount() == 2u);
        NOVA_CHECK(LogContains(0u, "\"ready\":true"));
        NOVA_CHECK(LogContains(0u, "\"enabledApi\":\"0x403000\""));
        NOVA_CHECK(LogContains(0u, "\"policy\":\"enhanced\""));

        CheckCaps(gpu, {&win1, nullptr, 1080, 2400, 1, 1}, 5u, 4u,
                  {"enhanced", kFullInstance, vk::kDevice | vk::kEnhancedDevice, kAllInstanceExtensions,
                   vk::Swapchain | vk::SwapchainMaintenance, vk::Swapchain | vk::kEnhancedDevice, 0u, 0u, 0u});

        // Resize success updates extent.
        NOVA_CHECK(ResizeTarget(b, {&win1, nullptr, 2400, 1080, 1, 2}) == nova::Status::Ok);
        NOVA_CHECK(stubs::VulkanSurfaceExtentWidth() == 2400u);
        NOVA_CHECK(stubs::VulkanSurfaceExtentHeight() == 1080u);
        // Reject mismatched window.
        NOVA_CHECK(ResizeTarget(b, {&win2, nullptr, 720, 1280, 1, 3}) == nova::Status::Unavailable);

        // Acquire + Present work.
        nova::rhi::SwapchainImage img{};
        NOVA_CHECK(AcquireTarget(b, img) == nova::Status::Ok);
        NOVA_CHECK(PresentTarget(b, img, {1u, img.epoch}) == nova::Status::Ok);

        // Failed ReconfigureSwapchain leaves extent at {0,0} -> AcquireTarget fails closed with Unavailable!
        stubs::SetVulkanReconfigureError(nova::ErrorCode::SurfaceLost);
        NOVA_CHECK(ResizeTarget(b, {&win1, nullptr, 1080, 2400, 1, 4}) == nova::Status::Unavailable);
        NOVA_CHECK(AcquireTarget(b, img) == nova::Status::Unavailable);
        NOVA_CHECK(stubs::LogCount() == 2u);

        CloseBackend(b);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // A pending acquire can own a real WSI image before it is safe to draw.
    // An aborted frame must not strand that image while the host is suspended.
    {
        stubs::Reset();
        auto gpu = ProbeAdapter(vk::kVersion13, 3u, true);
        gpu.SetPresentFenceState(State::Supported);
        stubs::SetVulkanProbe(vk::kVersion13, kFullInstance, gpu, 3u, 1u);
        Backend b{};
        const Surface next{&win1, nullptr, 2400, 1080, 1, 2};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Ok);
        nova::rhi::SwapchainImage img{};
        stubs::SetVulkanBusy(true, false);
        NOVA_CHECK(AcquireTarget(b, img) == nova::Status::Pending && !img.valid);
        NOVA_CHECK(stubs::VulkanAcquireCalls() == 0u);
        stubs::SetVulkanBusy(false, true);
        NOVA_CHECK(AcquireTarget(b, img) == nova::Status::Pending && !img.valid);
        NOVA_CHECK(AcquireTarget(b, img) == nova::Status::Pending && !img.valid);
        NOVA_CHECK(stubs::VulkanAcquireCalls() == 1u);
        stubs::SetVulkanBusy(false, false);
        NOVA_CHECK(AcquireTarget(b, img) == nova::Status::Ok && img.valid);
        const auto held = img;
        // A preflighted image survives uploads between BeginFrame and Draw.
        // A second queue probe here would fail after game code already ran.
        stubs::SetVulkanBusy(true, false);
        nova::rhi::SwapchainImage drawable{};
        NOVA_CHECK(AcquireTarget(b, drawable) == nova::Status::Ok && drawable.texture == held.texture);
        NOVA_CHECK(stubs::VulkanAcquireCalls() == 1u);
        stubs::SetVulkanBusy(false, false);
        NOVA_CHECK(ResizeTarget(b, {&win2, nullptr, 720, 1280, 1, 2}) == nova::Status::Unavailable);
        NOVA_CHECK(AcquireTarget(b, img) == nova::Status::Ok && img.texture == held.texture);
        NOVA_CHECK(stubs::VulkanAcquireCalls() == 1u);
        NOVA_CHECK(ResizeTarget(b, next) == nova::Status::Pending);
        stubs::SetVulkanBusy(true, false);
        drawable = {};
        NOVA_CHECK(AcquireTarget(b, drawable) == nova::Status::Pending && !drawable.valid);
        NOVA_CHECK(ResizeTarget(b, next) == nova::Status::Pending);
        NOVA_CHECK(stubs::VulkanSurfaceExtentWidth() == 1080u && stubs::VulkanSurfaceExtentHeight() == 2400u);
        stubs::SetVulkanBusy(false, false);
        stubs::SetVulkanReconfigureError(nova::ErrorCode::OutOfMemory);
        NOVA_CHECK(ResizeTarget(b, next) == nova::Status::Capacity);
        NOVA_CHECK(AcquireTarget(b, img) == nova::Status::Unavailable);
        NOVA_CHECK(PresentTarget(b, held, {1u, held.epoch}) == nova::Status::Unavailable);
        NOVA_CHECK(ReadPixels(b, held, {nullptr, 1}) == nova::Status::Unavailable);
        NOVA_CHECK(stubs::VulkanSurfaceExtentWidth() == 1080u && stubs::VulkanSurfaceExtentHeight() == 2400u);
        NOVA_CHECK(ResizeTarget(b, next) == nova::Status::Ok);
        NOVA_CHECK(stubs::VulkanSurfaceExtentWidth() == 2400u && stubs::VulkanSurfaceExtentHeight() == 1080u);
        NOVA_CHECK(AcquireTarget(b, img) == nova::Status::Ok && img.texture != held.texture);
        NOVA_CHECK(PresentTarget(b, held, {2u, held.epoch}) == nova::Status::Stale);
        NOVA_CHECK(PresentTarget(b, img, {2u, img.epoch}) == nova::Status::Ok);
        NOVA_CHECK(stubs::VulkanAcquireCalls() == 2u);
        // Presentation consumes the reservation even if the following frame
        // cannot yet obtain a new image.
        stubs::SetVulkanBusy(true, false);
        drawable = {};
        NOVA_CHECK(AcquireTarget(b, drawable) == nova::Status::Pending && !drawable.valid);
        NOVA_CHECK(stubs::VulkanAcquireCalls() == 2u);
        CloseBackend(b);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 6. Auto falls back to Classic. Production rejects a forced Modern request.
    CheckPartialMaintenance(false, vk::PathRequest::Auto);
    CheckPartialMaintenance(false, vk::PathRequest::Modern);

    // 7. A 1.3 loader can drive a 1.1 device. Available instance extensions
    // and unqueried adapter features must retain separate masks.
    {
        stubs::Reset();
        const auto gpu = ProbeAdapter(0x4010b1u, 0u, true);
        constexpr auto available = vk::kInstance | vk::kEnhancedInstance | vk::DebugUtils;
        stubs::SetVulkanProbe(vk::kVersion13, available, gpu, 3u, 1u);
        Backend b{};
        const Surface surface{&win1, nullptr, 1080, 2400, 1, 1};
        NOVA_CHECK(OpenBackend(b, alloc, surface) == nova::Status::Ok);
        NOVA_CHECK(LogContains(0u, "\"deviceApi\":\"0x4010b1\",\"enabledApi\":\"0x401000\""));
        CheckCaps(gpu, surface, 3u, 1u,
                  {"classic", available, vk::kDevice | vk::SwapchainMaintenance, kAllInstanceExtensions, vk::Swapchain,
                   vk::Device11 | vk::Swapchain, kRenderQueries | vk::PresentFences, 0u, vk::RestrictionBelowVulkan13});
        CloseBackend(b);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 8. Query failures for optional 1.3 features are distinct from both
    // unsupported features and features that were never queried.
    {
        stubs::Reset();
        auto gpu = ProbeAdapter(vk::kVersion13, 6u, true);
        gpu.SetRenderFeatureStates(State::QueryFailed, State::QueryFailed, State::QueryFailed);
        gpu.SetPresentFenceState(State::QueryFailed);
        stubs::SetVulkanProbe(vk::kVersion13, kFullInstance, gpu, 4u, 2u);
        Backend b{};
        const Surface surface{&win2, nullptr, 720, 1280, 1, 1};
        NOVA_CHECK(OpenBackend(b, alloc, surface) == nova::Status::Ok);
        NOVA_CHECK(LogContains(0u, "\"policy\":\"classic\""));
        CheckCaps(gpu, surface, 4u, 2u,
                  {"classic", kFullInstance, vk::kDevice | vk::Device13 | vk::SwapchainMaintenance,
                   kAllInstanceExtensions, vk::Swapchain, vk::Device11 | vk::Swapchain, 0u,
                   kRenderQueries | vk::PresentFences,
                   vk::RestrictionAdapterQueryFailed | vk::RestrictionFeatureQueryUnavailable |
                       vk::RestrictionMissingModernRenderFeatures});
        CloseBackend(b);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 9. Neither a failed queue/surface query nor a missing common queue
    // can produce a capabilities record or a successful negotiation.
    for (uint32_t i = 0; i != 3u; ++i) {
        stubs::Reset();
        auto gpu = ProbeAdapter(vk::kVersion13, i == 2u ? UINT32_MAX : 2u, true);
        gpu.SetPresentFenceState(State::Supported);
        if (i == 0u) {
            gpu.queueQuery = State::QueryFailed;
        } else if (i == 1u) {
            gpu.surfaceQuery = State::QueryFailed;
        }
        stubs::SetVulkanProbe(vk::kVersion13, kFullInstance, gpu, 4u, 2u);
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Unsupported);
        NOVA_CHECK(!b.host && !b.gpu && !b.chain);
        NOVA_CHECK(stubs::VulkanCreateSwapchainCalls() == 0u);
        NOVA_CHECK(stubs::LogCount() == 1u && stubs::VulkanLogChannel(0u, false));
        NOVA_CHECK(LogContains(0u, "NOVA_VULKAN {\"ready\":false,\"stage\":4,"));
        NOVA_CHECK(!LogContains(0u, "NOVA_VK_CAPS") && !stubs::LogLine(1u));
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 10. Distinguish a missing maintenance extension (fences unqueried)
    // from a missing fence feature and a failed fence query.
    for (uint32_t i = 0; i != 3u; ++i) {
        stubs::Reset();
        auto gpu = ProbeAdapter(vk::kVersion13, 4u, i != 0u);
        if (i != 0u) {
            gpu.SetPresentFenceState(i == 1u ? State::Unsupported : State::QueryFailed);
        }
        stubs::SetVulkanProbe(vk::kVersion13, kFullInstance, gpu, 4u, 2u);
        Backend b{};
        const Surface surface{&win2, nullptr, 720, 1280, 1, 1};
        NOVA_CHECK(OpenBackend(b, alloc, surface) == nova::Status::Ok);
        NOVA_CHECK(LogContains(0u, "\"enabledApi\":\"0x401000\",\"policy\":\"classic\""));
        const uint32_t exposed = vk::kDevice | vk::kModernDevice | (i == 0u ? 0u : vk::SwapchainMaintenance);
        const uint32_t restrictions =
            vk::RestrictionMissingPresentMaintenanceDevice |
            (i == 2u ? vk::RestrictionAdapterQueryFailed | vk::RestrictionFeatureQueryUnavailable : 0u);
        CheckCaps(gpu, surface, 4u, 2u,
                  {"classic", kFullInstance, exposed, kAllInstanceExtensions, vk::Swapchain,
                   vk::Device11 | vk::Swapchain, i == 0u ? vk::PresentFences : 0u, i == 2u ? vk::PresentFences : 0u,
                   restrictions});
        CloseBackend(b);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }
}
#endif // NOVA_GRAPHICS_TESTS

#endif // NOVA_BACKEND_CONTRACT_VULKAN

} // namespace
} // namespace nova::backend_contracts

int main(int argc, char** argv) {
    using namespace nova::backend_contracts;

    const char* selected = (argc >= 2) ? argv[1] : "pure";
    if (strcmp(selected, "pure") == 0) {
        RunPureSuite();
    }
#if defined(NOVA_BACKEND_CONTRACT_VULKAN_REQ) || defined(NOVA_BACKEND_CONTRACT_VULKAN)
    else if (strcmp(selected, "vulkan_requirements") == 0) {
        RunVulkanRequirementsSuite();
    }
#endif
#if defined(NOVA_BACKEND_CONTRACT_GLES3)
    else if (strcmp(selected, "gles3_backend") == 0) {
        RunGles3BackendSuite();
    }
#endif
#if defined(NOVA_BACKEND_CONTRACT_VULKAN) && defined(NOVA_GRAPHICS_TESTS)
    else if (strcmp(selected, "vulkan_validation") == 0) {
        RunVulkanValidationSuite();
    }
#elif defined(NOVA_BACKEND_CONTRACT_VULKAN)
    else if (strcmp(selected, "vulkan_backend") == 0) {
        RunVulkanBackendSuite();
    }
#endif
    else {
        fprintf(stderr, "Unknown test suite: %s\n", selected);
        return 2;
    }

    printf("SUITE %s: assertions=%u failures=%u\n", selected, g_ctx.assertions, g_ctx.failures);
    return g_ctx.failures == 0 ? 0 : 1;
}
