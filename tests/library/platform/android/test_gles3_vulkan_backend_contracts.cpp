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

    // 7. Negotiate Vulkan 1.3 Modern when core 1.3 render features exist without present maintenance.
    {
        vk::Startup s{};
        s.loaderVersion = vk::kVersion13;
        s.CheckInstance(vk::kInstance | vk::kModernInstance, false);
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

    // 10. Release mode forbids forced execution path override (Auto only per RFC-0017).
    {
        vk::Startup s{};
        s.loaderVersion = vk::kVersion13;
        s.CheckInstance(vk::kInstance | vk::kEnhancedInstance, false, vk::PathRequest::Classic);
        NOVA_CHECK(s.hasFailure);
        NOVA_CHECK(s.stage == vk::Stage::Validation);
        NOVA_CHECK((s.restrictionReasons & vk::RestrictionForcedPathRejectedRelease) != 0u);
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
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 3. Swapchain creation failure during OpenBackend cleans up host & device with zero leaks.
    {
        stubs::Reset();
        stubs::SetGlesCreateSwapchainError(nova::ErrorCode::OutOfMemory);
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Capacity);
        NOVA_CHECK(b.host == nullptr && b.gpu == nullptr && !b.chain);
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
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Conflict);

        // Normal resize 1080x2400 -> 2400x1080.
        NOVA_CHECK(ResizeTarget(b, {&win1, nullptr, 2400, 1080, 1, 2}) == nova::Status::Ok);
        NOVA_CHECK(stubs::GlesCurrentSurfaceWidth() == 2400u);
        NOVA_CHECK(stubs::GlesCurrentSurfaceHeight() == 1080u);
        NOVA_CHECK(stubs::GlesSurfaceExtentWidth() == 2400u);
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

void RunVulkanBackendSuite() noexcept {
    using namespace nova::graphics;
    using namespace nova::graphics::detail;
    namespace stubs = nova::backend_stubs;
    namespace vk = nova::rhi::vulkan;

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
        stubs::SetVulkanOpenResult(nova::ErrorCode::UnsupportedPlatform, vk::kMinValidApiVersion, 0u,
                                   vk::ExecutionPath::Unready, vk::Stage::Loader, 0u, 0u);
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Unsupported);
        NOVA_CHECK(b.host == nullptr && b.gpu == nullptr && !b.chain);
        NOVA_CHECK(stubs::VulkanCreateSwapchainCalls() == 0u);
        NOVA_CHECK(stubs::LogCount() == 1u);
        NOVA_CHECK(LogContains(0u, "NOVA_VULKAN "));
        NOVA_CHECK(LogContains(0u, "\"ready\":false"));
        NOVA_CHECK(LogContains(0u, "\"policy\":\"none\""));
        NOVA_CHECK(!LogContains(0u, "\"ready\":true"));
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 3. Swapchain-before-"ready":true invariant (FAILURE case):
    //    VulkanDevice::Open() succeeds (Vulkan 1.3 Enhanced), THEN CreateSwapchain() FAILS ->
    //    MUST NOT emit "ready":true before CreateSwapchain! Must emit ONLY "ready":false,"policy":"none"
    //    with stage == Allocator, leave backend empty, and release all memory!
    {
        stubs::Reset();
        stubs::SetVulkanOpenResult(nova::ErrorCode::None, vk::kVersion13, vk::kVersion13, vk::ExecutionPath::Enhanced,
                                   vk::Stage::Ready, 0x5143u, 0x0740u);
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
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 4. Swapchain-before-"ready":true invariant (SUCCESS case — Vulkan 1.1 Classic):
    //    Verify LogCountAtSwapchainCreate == 0 (log emitted strictly AFTER CreateSwapchain succeeds),
    //    and log contains "ready":true, "enabledApi":"0x401000", "policy":"classic", exact vendor/device.
    {
        stubs::Reset();
        stubs::SetVulkanOpenResult(nova::ErrorCode::None, vk::kVersion11, vk::kVersion11, vk::ExecutionPath::Classic,
                                   vk::Stage::Ready, 0x13b5u, 0x9090u);
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Ok);
        NOVA_CHECK(b.host != nullptr && b.gpu != nullptr && static_cast<bool>(b.chain));
        NOVA_CHECK(b.adapterVendor == 0x13b5u && b.adapterDevice == 0x9090u);
        NOVA_CHECK(stubs::VulkanCreateSwapchainCalls() == 1u);
        NOVA_CHECK(stubs::LogCountAtSwapchainCreate() == 0u);
        NOVA_CHECK(stubs::LogCount() == 1u);
        NOVA_CHECK(LogContains(0u, "NOVA_VULKAN "));
        NOVA_CHECK(LogContains(0u, "\"ready\":true"));
        NOVA_CHECK(LogContains(0u, "\"enabledApi\":\"0x401000\""));
        NOVA_CHECK(LogContains(0u, "\"policy\":\"classic\""));
        NOVA_CHECK(LogContains(0u, "\"vendor\":\"0x13b5\""));
        NOVA_CHECK(LogContains(0u, "\"device\":\"0x9090\""));
        // Double open rejected.
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Conflict);

        CloseBackend(b);
        NOVA_CHECK(b.host == nullptr && b.gpu == nullptr && !b.chain);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }

    // 5. Swapchain-before-"ready":true invariant (SUCCESS case — Vulkan 1.3 Enhanced) +
    //    ResizeTarget success & fail-closed behavior + Acquire/Present + CloseBackend.
    {
        stubs::Reset();
        stubs::SetVulkanOpenResult(nova::ErrorCode::None, vk::kVersion13, vk::kVersion13, vk::ExecutionPath::Enhanced,
                                   vk::Stage::Ready, 0x5143u, 0x0740u);
        Backend b{};
        NOVA_CHECK(OpenBackend(b, alloc, {&win1, nullptr, 1080, 2400, 1, 1}) == nova::Status::Ok);
        NOVA_CHECK(stubs::LogCountAtSwapchainCreate() == 0u);
        NOVA_CHECK(stubs::LogCount() == 1u);
        NOVA_CHECK(LogContains(0u, "\"ready\":true"));
        NOVA_CHECK(LogContains(0u, "\"enabledApi\":\"0x403000\""));
        NOVA_CHECK(LogContains(0u, "\"policy\":\"enhanced\""));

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

        CloseBackend(b);
        NOVA_CHECK(stubs::LiveAllocations() == 0u);
    }
}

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
#if defined(NOVA_BACKEND_CONTRACT_VULKAN)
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
