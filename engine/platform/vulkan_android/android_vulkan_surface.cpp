#include "android_vulkan_surface.hpp"

#include <new>
#include <stdint.h>
#include <string.h>
#include <utility>

#if defined(__ANDROID__)
#define VK_USE_PLATFORM_ANDROID_KHR 1
#include <android/native_window.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>
#endif

namespace nova::platform::vulkan_android {

namespace {

using rhi::Extent2D;
using rhi::Format;
using rhi::SurfaceState;
using rhi::u32;

[[nodiscard]] Error MakeVkAndroidError(ErrorCode code, const char* msg) noexcept {
    return Error{code, StringView("Platform.VulkanAndroid"), StringView(msg), 0};
}

void CopyName(char* dst, size_t cap, const char* src) noexcept {
    if (dst == nullptr || cap == 0) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1u;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

#if defined(__ANDROID__)
[[nodiscard]] PreTransform FromVkTransform(VkSurfaceTransformFlagBitsKHR bit) noexcept {
    switch (bit) {
        case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR: return PreTransform::Rotate90;
        case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR: return PreTransform::Rotate180;
        case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR: return PreTransform::Rotate270;
        default: return PreTransform::Identity;
    }
}
#endif

} // namespace

namespace detail {

struct Impl {
    AllocatorContext allocator{};
    bool mockMode = false;
    bool preferSrgb = true;
    bool mailboxPresent = false;
    u32 requestedMinImages = 3;
    SurfaceState state = SurfaceState::Active;
    u32 nextMockImage = 0;
    bool acquired = false;
    u32 acquiredIndex = 0;
    AndroidVulkanStats stats{};
    String lastDiagnostic;

#if defined(__ANDROID__)
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue graphicsQueue = VK_NULL_HANDLE;
    u32 graphicsQueueFamily = 0;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkSemaphore imageAvailable = VK_NULL_HANDLE;
    VkFormat vkFormat = VK_FORMAT_R8G8B8A8_UNORM;
    VkColorSpaceKHR vkColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkSurfaceTransformFlagBitsKHR currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
#endif

    explicit Impl(AllocatorContext alloc) noexcept : allocator(alloc), lastDiagnostic(alloc) {}

    void SetDiag(const char* msg) noexcept {
        (void)lastDiagnostic.TryAssign(StringView(msg != nullptr ? msg : ""));
    }

#if defined(__ANDROID__)
    void DestroySwapchainAndSurface() noexcept {
        if (device != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(device);
            if (swapchain != VK_NULL_HANDLE) {
                vkDestroySwapchainKHR(device, swapchain, nullptr);
                swapchain = VK_NULL_HANDLE;
            }
        }
        if (surface != VK_NULL_HANDLE && instance != VK_NULL_HANDLE) {
            vkDestroySurfaceKHR(instance, surface, nullptr);
            surface = VK_NULL_HANDLE;
        }
    }

    Result<void> BuildRealSwapchain(u32 reqW, u32 reqH, AndroidVulkanInfo& info) noexcept {
        if (device == VK_NULL_HANDLE || surface == VK_NULL_HANDLE) {
            return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "Vulkan device/surface unavailable"));
        }
        VkSurfaceCapabilitiesKHR caps{};
        if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice, surface, &caps) != VK_SUCCESS) {
            return Result<void>::Failure(MakeVkAndroidError(ErrorCode::SurfaceLost, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR failed"));
        }
        u32 width = caps.currentExtent.width != 0xFFFFFFFFu ? caps.currentExtent.width : reqW;
        u32 height = caps.currentExtent.height != 0xFFFFFFFFu ? caps.currentExtent.height : reqH;
        if (width == 0 || height == 0) {
            state = SurfaceState::Minimized;
            info.swapchainActive = false;
            info.extent = {0, 0};
            return Result<void>::Success();
        }
        if (width < caps.minImageExtent.width) width = caps.minImageExtent.width;
        if (width > caps.maxImageExtent.width) width = caps.maxImageExtent.width;
        if (height < caps.minImageExtent.height) height = caps.minImageExtent.height;
        if (height > caps.maxImageExtent.height) height = caps.maxImageExtent.height;

        u32 imgCount = requestedMinImages > caps.minImageCount ? requestedMinImages : caps.minImageCount;
        if (caps.maxImageCount > 0 && imgCount > caps.maxImageCount) {
            imgCount = caps.maxImageCount;
        }

        u32 fmtCount = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, surface, &fmtCount, nullptr);
        if (fmtCount > 0) {
            VkSurfaceFormatKHR fmts[16]{};
            u32 toQuery = fmtCount > 16u ? 16u : fmtCount;
            vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, surface, &toQuery, fmts);
            vkFormat = fmts[0].format;
            vkColorSpace = fmts[0].colorSpace;
            const VkFormat desired = preferSrgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
            for (u32 i = 0; i < toQuery; ++i) {
                if (fmts[i].format == desired) {
                    vkFormat = fmts[i].format;
                    vkColorSpace = fmts[i].colorSpace;
                    break;
                }
            }
        }

        VkCompositeAlphaFlagBitsKHR composite = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        if ((caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) != 0) {
            composite = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
        }
        currentTransform = caps.currentTransform;

        VkSwapchainKHR oldSwap = swapchain;
        VkSwapchainCreateInfoKHR sci{};
        sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        sci.surface = surface;
        sci.minImageCount = imgCount;
        sci.imageFormat = vkFormat;
        sci.imageColorSpace = vkColorSpace;
        sci.imageExtent = {width, height};
        sci.imageArrayLayers = 1;
        sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        sci.preTransform = currentTransform;
        sci.compositeAlpha = composite;
        sci.presentMode = mailboxPresent ? VK_PRESENT_MODE_MAILBOX_KHR : VK_PRESENT_MODE_FIFO_KHR;
        sci.clipped = VK_TRUE;
        sci.oldSwapchain = oldSwap;

        VkSwapchainKHR nextSwap = VK_NULL_HANDLE;
        if (vkCreateSwapchainKHR(device, &sci, nullptr, &nextSwap) != VK_SUCCESS) {
            return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InternalError, "vkCreateSwapchainKHR failed"));
        }
        if (oldSwap != VK_NULL_HANDLE) {
            vkDestroySwapchainKHR(device, oldSwap, nullptr);
        }
        swapchain = nextSwap;

        u32 actualCount = 0;
        vkGetSwapchainImagesKHR(device, swapchain, &actualCount, nullptr);
        info.imageCount = actualCount > 0 ? actualCount : imgCount;
        info.extent = {width, height};
        info.format = (vkFormat == VK_FORMAT_R8G8B8A8_SRGB) ? Format::RGBA8Srgb : Format::RGBA8Unorm;
        info.preTransform = FromVkTransform(currentTransform);
        info.swapchainActive = true;
        info.swapchainGeneration += 1u;
        stats.swapchainRebuilds += 1u;
        state = SurfaceState::Active;
        return Result<void>::Success();
    }
#endif

    void DestroyAll() noexcept {
#if defined(__ANDROID__)
        DestroySwapchainAndSurface();
        if (device != VK_NULL_HANDLE) {
            if (imageAvailable != VK_NULL_HANDLE) {
                vkDestroySemaphore(device, imageAvailable, nullptr);
                imageAvailable = VK_NULL_HANDLE;
            }
            vkDestroyDevice(device, nullptr);
            device = VK_NULL_HANDLE;
        }
        if (instance != VK_NULL_HANDLE) {
            vkDestroyInstance(instance, nullptr);
            instance = VK_NULL_HANDLE;
        }
#endif
    }
};

} // namespace detail

bool AndroidVulkanSurface::IsAndroidVulkanAvailable() noexcept {
#if defined(__ANDROID__)
    return true;
#else
    return false;
#endif
}

AndroidVulkanSurface::AndroidVulkanSurface(detail::Impl* impl, const AndroidVulkanInfo& info) noexcept
    : m_impl(impl), m_info(info) {}

AndroidVulkanSurface::~AndroidVulkanSurface() {
    if (m_impl != nullptr) {
        AllocatorContext alloc = m_impl->allocator;
        m_impl->DestroyAll();
        m_impl->~Impl();
        (void)alloc.DeallocateRaw(m_impl, sizeof(detail::Impl), alignof(detail::Impl));
        m_impl = nullptr;
    }
}

Result<Unique<AndroidVulkanSurface>> AndroidVulkanSurface::Create(
        AllocatorContext allocator, const AndroidVulkanConfig& config, String* outDiagnostic) noexcept {
    if (!allocator.IsValid()) {
        return Result<Unique<AndroidVulkanSurface>>::Failure(
                MakeVkAndroidError(ErrorCode::InvalidArgument, "allocator context is invalid"));
    }

#if !defined(__ANDROID__)
    if (!config.enableMockDriverForTests) {
        if (outDiagnostic != nullptr) {
            (void)outDiagnostic->TryAssign(StringView("Android Vulkan surface requires __ANDROID__ runtime"));
        }
        return Result<Unique<AndroidVulkanSurface>>::Failure(
                MakeVkAndroidError(ErrorCode::UnsupportedPlatform, "Android Vulkan requires Android platform"));
    }
#endif

    void* raw = allocator.AllocateRaw(sizeof(detail::Impl), alignof(detail::Impl));
    if (raw == nullptr) {
        return Result<Unique<AndroidVulkanSurface>>::Failure(
                MakeVkAndroidError(ErrorCode::OutOfMemory, "failed to allocate AndroidVulkanSurface impl"));
    }
    detail::Impl* impl = new (raw) detail::Impl(allocator);
    impl->preferSrgb = config.preferSrgb;
    impl->mailboxPresent = config.mailboxPresent;
    impl->requestedMinImages = config.minImageCount > 0 ? config.minImageCount : 3u;

    auto cleanup = [&]() {
        impl->DestroyAll();
        impl->~Impl();
        (void)allocator.DeallocateRaw(impl, sizeof(detail::Impl), alignof(detail::Impl));
    };

    AndroidVulkanInfo info{};

#if defined(__ANDROID__)
    if (!config.enableMockDriverForTests) {
        if (config.nativeWindow == nullptr) {
            cleanup();
            return Result<Unique<AndroidVulkanSurface>>::Failure(
                    MakeVkAndroidError(ErrorCode::InvalidArgument, "ANativeWindow* is required for Android Vulkan surface"));
        }
        impl->mockMode = false;
        info.isRealAndroidVulkan = true;

        VkApplicationInfo appInfo{};
        appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        appInfo.pApplicationName = "NovaEngine";
        appInfo.apiVersion = VK_API_VERSION_1_1;

        const char* exts[2] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
        VkInstanceCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        ici.pApplicationInfo = &appInfo;
        ici.enabledExtensionCount = 2;
        ici.ppEnabledExtensionNames = exts;
        if (vkCreateInstance(&ici, nullptr, &impl->instance) != VK_SUCCESS) {
            cleanup();
            return Result<Unique<AndroidVulkanSurface>>::Failure(
                    MakeVkAndroidError(ErrorCode::UnsupportedPlatform, "vkCreateInstance failed"));
        }

        VkAndroidSurfaceCreateInfoKHR asci{};
        asci.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
        asci.window = static_cast<ANativeWindow*>(config.nativeWindow);
        if (vkCreateAndroidSurfaceKHR(impl->instance, &asci, nullptr, &impl->surface) != VK_SUCCESS) {
            cleanup();
            return Result<Unique<AndroidVulkanSurface>>::Failure(
                    MakeVkAndroidError(ErrorCode::InternalError, "vkCreateAndroidSurfaceKHR failed"));
        }
        info.surfaceCreated = true;

        u32 devCount = 0;
        vkEnumeratePhysicalDevices(impl->instance, &devCount, nullptr);
        if (devCount == 0) {
            cleanup();
            return Result<Unique<AndroidVulkanSurface>>::Failure(
                    MakeVkAndroidError(ErrorCode::UnsupportedPlatform, "no Vulkan physical devices"));
        }
        VkPhysicalDevice devs[8]{};
        u32 qCount = devCount > 8u ? 8u : devCount;
        vkEnumeratePhysicalDevices(impl->instance, &qCount, devs);
        bool found = false;
        for (u32 d = 0; d < qCount && !found; ++d) {
            u32 famCount = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(devs[d], &famCount, nullptr);
            VkQueueFamilyProperties fams[16]{};
            u32 fq = famCount > 16u ? 16u : famCount;
            vkGetPhysicalDeviceQueueFamilyProperties(devs[d], &fq, fams);
            for (u32 f = 0; f < fq; ++f) {
                VkBool32 present = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(devs[d], f, impl->surface, &present);
                if ((fams[f].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0 && present == VK_TRUE) {
                    impl->physicalDevice = devs[d];
                    impl->graphicsQueueFamily = f;
                    found = true;
                    break;
                }
            }
        }
        if (!found) {
            cleanup();
            return Result<Unique<AndroidVulkanSurface>>::Failure(
                    MakeVkAndroidError(ErrorCode::UnsupportedPlatform, "no graphics+present Vulkan queue"));
        }

        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(impl->physicalDevice, &props);
        info.apiVersion = props.apiVersion;
        CopyName(info.deviceName, sizeof(info.deviceName), props.deviceName);

        const float prio = 1.0f;
        VkDeviceQueueCreateInfo qci{};
        qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueFamilyIndex = impl->graphicsQueueFamily;
        qci.queueCount = 1;
        qci.pQueuePriorities = &prio;

        const char* devExts[1] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = 1;
        dci.ppEnabledExtensionNames = devExts;
        if (vkCreateDevice(impl->physicalDevice, &dci, nullptr, &impl->device) != VK_SUCCESS) {
            cleanup();
            return Result<Unique<AndroidVulkanSurface>>::Failure(
                    MakeVkAndroidError(ErrorCode::InternalError, "vkCreateDevice failed"));
        }
        vkGetDeviceQueue(impl->device, impl->graphicsQueueFamily, 0, &impl->graphicsQueue);

        VkSemaphoreCreateInfo semInfo{};
        semInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        if (vkCreateSemaphore(impl->device, &semInfo, nullptr, &impl->imageAvailable) != VK_SUCCESS) {
            cleanup();
            return Result<Unique<AndroidVulkanSurface>>::Failure(
                    MakeVkAndroidError(ErrorCode::InternalError, "vkCreateSemaphore failed"));
        }

        auto swRes = impl->BuildRealSwapchain(config.width, config.height, info);
        if (!swRes) {
            cleanup();
            return Result<Unique<AndroidVulkanSurface>>::Failure(swRes.GetError());
        }
    } else
#endif
    {
        impl->mockMode = true;
        info.isRealAndroidVulkan = false;
        info.surfaceCreated = true;
        info.apiVersion = (1u << 22) | (3u << 12);
        info.imageCount = impl->requestedMinImages;
        info.format = config.preferSrgb ? Format::RGBA8Srgb : Format::RGBA8Unorm;
        info.preTransform = PreTransform::Identity;
        CopyName(info.deviceName, sizeof(info.deviceName), "AndroidVulkanContractMockGPU");
        if (config.width == 0 || config.height == 0) {
            info.extent = {0, 0};
            info.swapchainActive = false;
            impl->state = SurfaceState::Minimized;
        } else {
            info.extent = {config.width, config.height};
            info.swapchainActive = true;
            info.swapchainGeneration = 1;
            impl->stats.swapchainRebuilds = 1;
            impl->state = SurfaceState::Active;
        }
    }

    Unique<AndroidVulkanSurface> surf = MakeUnique<AndroidVulkanSurface>(allocator, impl, info);
    if (!surf) {
        cleanup();
        return Result<Unique<AndroidVulkanSurface>>::Failure(
                MakeVkAndroidError(ErrorCode::OutOfMemory, "failed to allocate AndroidVulkanSurface"));
    }
    if (outDiagnostic != nullptr) {
        (void)outDiagnostic->TryAssign(StringView("Android Vulkan surface created"));
    }
    return Result<Unique<AndroidVulkanSurface>>::Success(std::move(surf));
}

Extent2D AndroidVulkanSurface::Extent() const noexcept { return m_info.extent; }
SurfaceState AndroidVulkanSurface::State() const noexcept {
    return m_impl != nullptr ? m_impl->state : SurfaceState::Lost;
}
Format AndroidVulkanSurface::PreferredFormat() const noexcept { return m_info.format; }

void AndroidVulkanSurface::Recover() noexcept {
    if (m_impl == nullptr || m_impl->state == SurfaceState::Lost) {
        return;
    }
    if (m_info.extent.width > 0 && m_info.extent.height > 0) {
        if (Resize(m_info.extent.width, m_info.extent.height, m_info.preTransform).IsOk()) {
            m_impl->stats.outOfDateRecoveries += 1u;
        }
    }
}

AndroidVulkanStats AndroidVulkanSurface::Stats() const noexcept {
    return m_impl != nullptr ? m_impl->stats : AndroidVulkanStats{};
}

StringView AndroidVulkanSurface::LastDiagnostic() const noexcept {
    return m_impl != nullptr ? m_impl->lastDiagnostic.View() : StringView();
}

Result<void> AndroidVulkanSurface::Resize(u32 width, u32 height, PreTransform transform) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "not initialized"));
    }
    if (m_impl->state == SurfaceState::Lost) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::DeviceLost, "Vulkan device lost"));
    }
    if (width == 0 || height == 0) {
        m_info.extent = {0, 0};
        m_info.swapchainActive = false;
        m_impl->state = SurfaceState::Minimized;
        m_impl->acquired = false;
        return Result<void>::Success();
    }
#if defined(__ANDROID__)
    if (!m_impl->mockMode) {
        return m_impl->BuildRealSwapchain(width, height, m_info);
    }
#endif
    m_info.extent = {width, height};
    m_info.preTransform = transform;
    m_info.swapchainActive = true;
    m_info.swapchainGeneration += 1u;
    m_impl->stats.swapchainRebuilds += 1u;
    m_impl->state = SurfaceState::Active;
    m_impl->acquired = false;
    return Result<void>::Success();
}

Result<void> AndroidVulkanSurface::SuspendSurface() noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "not initialized"));
    }
    if (m_impl->state == SurfaceState::Lost) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::DeviceLost, "Vulkan device lost"));
    }
#if defined(__ANDROID__)
    if (!m_impl->mockMode) {
        m_impl->DestroySwapchainAndSurface();
    }
#endif
    m_info.surfaceCreated = false;
    m_info.swapchainActive = false;
    m_info.extent = {0, 0};
    m_impl->state = SurfaceState::Minimized;
    m_impl->acquired = false;
    m_impl->stats.suspendCount += 1u;
    return Result<void>::Success();
}

Result<void> AndroidVulkanSurface::ResumeSurface(void* nativeWindow, u32 width, u32 height) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "not initialized"));
    }
    if (m_impl->state == SurfaceState::Lost) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::DeviceLost, "Vulkan device lost"));
    }
#if defined(__ANDROID__)
    if (!m_impl->mockMode) {
        if (nativeWindow == nullptr) {
            return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidArgument, "ANativeWindow* null on resume"));
        }
        m_impl->DestroySwapchainAndSurface();
        VkAndroidSurfaceCreateInfoKHR asci{};
        asci.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
        asci.window = static_cast<ANativeWindow*>(nativeWindow);
        if (vkCreateAndroidSurfaceKHR(m_impl->instance, &asci, nullptr, &m_impl->surface) != VK_SUCCESS) {
            return Result<void>::Failure(MakeVkAndroidError(ErrorCode::SurfaceLost, "vkCreateAndroidSurfaceKHR resume failed"));
        }
        m_info.surfaceCreated = true;
        auto swRes = m_impl->BuildRealSwapchain(width, height, m_info);
        if (!swRes) {
            return swRes;
        }
        m_impl->stats.resumeCount += 1u;
        return Result<void>::Success();
    }
#else
    (void)nativeWindow;
#endif
    m_info.surfaceCreated = true;
    m_impl->stats.resumeCount += 1u;
    return Resize(width, height, m_info.preTransform);
}

Result<u32> AndroidVulkanSurface::AcquireNextSwapchainImage() noexcept {
    if (m_impl == nullptr) {
        return Result<u32>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "not initialized"));
    }
    if (m_impl->state == SurfaceState::Lost) {
        return Result<u32>::Failure(MakeVkAndroidError(ErrorCode::DeviceLost, "Vulkan device lost"));
    }
    if (m_impl->state == SurfaceState::Minimized || !m_info.swapchainActive) {
        m_impl->stats.zeroAreaSkips += 1u;
        return Result<u32>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "surface minimized or suspended"));
    }
    if (m_impl->state == SurfaceState::OutOfDate) {
        return Result<u32>::Failure(MakeVkAndroidError(ErrorCode::SurfaceLost, "swapchain out of date"));
    }
    u32 idx = 0;
#if defined(__ANDROID__)
    if (!m_impl->mockMode) {
        const VkResult r = vkAcquireNextImageKHR(
                m_impl->device, m_impl->swapchain, UINT64_MAX, m_impl->imageAvailable, VK_NULL_HANDLE, &idx);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) {
            m_impl->state = SurfaceState::OutOfDate;
            return Result<u32>::Failure(MakeVkAndroidError(ErrorCode::SurfaceLost, "VK_ERROR_OUT_OF_DATE_KHR"));
        }
        if (r == VK_ERROR_DEVICE_LOST) {
            NotifyDeviceLost();
            return Result<u32>::Failure(MakeVkAndroidError(ErrorCode::DeviceLost, "VK_ERROR_DEVICE_LOST"));
        }
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
            return Result<u32>::Failure(MakeVkAndroidError(ErrorCode::InternalError, "vkAcquireNextImageKHR failed"));
        }
    } else
#endif
    {
        idx = m_impl->nextMockImage % (m_info.imageCount > 0 ? m_info.imageCount : 3u);
        m_impl->nextMockImage += 1u;
    }
    m_impl->acquired = true;
    m_impl->acquiredIndex = idx;
    m_impl->stats.framesAcquired += 1u;
    return Result<u32>::Success(idx);
}

Result<void> AndroidVulkanSurface::PresentSwapchainImage(u32 imageIndex) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "not initialized"));
    }
    if (m_impl->state == SurfaceState::Lost) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::DeviceLost, "Vulkan device lost"));
    }
    if (!m_impl->acquired || imageIndex != m_impl->acquiredIndex) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidArgument, "image not acquired"));
    }
    m_impl->acquired = false;
#if defined(__ANDROID__)
    if (!m_impl->mockMode) {
        VkPresentInfoKHR pi{};
        pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &m_impl->imageAvailable;
        pi.swapchainCount = 1;
        pi.pSwapchains = &m_impl->swapchain;
        pi.pImageIndices = &imageIndex;
        const VkResult r = vkQueuePresentKHR(m_impl->graphicsQueue, &pi);
        if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) {
            m_impl->state = SurfaceState::OutOfDate;
            return Result<void>::Failure(MakeVkAndroidError(ErrorCode::SurfaceLost, "swapchain out of date on present"));
        }
        if (r == VK_ERROR_DEVICE_LOST) {
            NotifyDeviceLost();
            return Result<void>::Failure(MakeVkAndroidError(ErrorCode::DeviceLost, "VK_ERROR_DEVICE_LOST on present"));
        }
        if (r != VK_SUCCESS) {
            return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InternalError, "vkQueuePresentKHR failed"));
        }
    }
#endif
    m_impl->stats.framesPresented += 1u;
    return Result<void>::Success();
}

void AndroidVulkanSurface::NotifyOutOfDate() noexcept {
    if (m_impl != nullptr && m_impl->state != SurfaceState::Lost) {
        m_impl->state = SurfaceState::OutOfDate;
        m_impl->SetDiag("VK_ERROR_OUT_OF_DATE_KHR signaled");
    }
}

void AndroidVulkanSurface::NotifyDeviceLost() noexcept {
    if (m_impl != nullptr) {
        m_impl->state = SurfaceState::Lost;
        m_info.swapchainActive = false;
        m_impl->SetDiag("VK_ERROR_DEVICE_LOST signaled");
    }
}

} // namespace nova::platform::vulkan_android
