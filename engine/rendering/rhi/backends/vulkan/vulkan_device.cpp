#include "vulkan_device.hpp"

#include "resources/format.hpp"
#include "sync/barrier_compiler.hpp"

#if defined(__ANDROID__)
#define VK_USE_PLATFORM_ANDROID_KHR 1
#include <android/native_window.h>
#endif
#include <stdio.h>
#include <vk_mem_alloc.h>
#include <vulkan/vulkan.h>
#if defined(__ANDROID__)
#include <vulkan/vulkan_android.h>
#endif

namespace nova::rhi {
namespace {
constexpr u64 kTimeout = 5000000000ull;
constexpr u32 kFrames = 2;
constexpr u32 kImages = 8;
constexpr u32 kBindings = kDefaultMaxBindingsPerBindGroup;

template <class T> T Info(VkStructureType type) {
    T result{};
    result.sType = type;
    return result;
}
template <class T = void> Result<T> Fail(const char* msg, ErrorCode code = ErrorCode::InvalidState, u32 index = 0) {
    return Result<T>::Failure({code, StringView("RHI.Vulkan"), StringView(msg), index});
}
Result<void> Ok() {
    return Result<void>::Success();
}
VKAPI_ATTR VkBool32 VKAPI_CALL Debug(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                                     const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
    auto& log = *static_cast<VulkanDiagnostics*>(user);
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        ++log.errors;
    } else {
        ++log.warnings;
    }
    const char* id = data->pMessageIdName ? data->pMessageIdName : "";
    if (!strcmp(id, "SYNC-HAZARD-WRITE-AFTER-WRITE")) {
        ++log.hazards;
    }
    fprintf(stderr, "%s %s\n", id, data->pMessage);
    return VK_FALSE;
}
template <class T> T Proc(VkInstance instance, const char* name) {
    PFN_vkVoidFunction p = vkGetInstanceProcAddr(instance, name);
    T result{};
    static_assert(sizeof(result) == sizeof(p));
    memcpy(&result, &p, sizeof(p));
    return result;
}
bool Supports(const VkExtensionProperties* properties, u32 count, const char* name) {
    for (u32 i = 0; i < count; ++i) {
        if (!strcmp(properties[i].extensionName, name)) {
            return true;
        }
    }
    return false;
}
VkFormat Native(Format format) {
    constexpr VkFormat formats[] = {VK_FORMAT_UNDEFINED,
                                    VK_FORMAT_R8_UNORM,
                                    VK_FORMAT_R8G8_UNORM,
                                    VK_FORMAT_R8G8B8A8_UNORM,
                                    VK_FORMAT_R8G8B8A8_SRGB,
                                    VK_FORMAT_B8G8R8A8_UNORM,
                                    VK_FORMAT_B8G8R8A8_SRGB,
                                    VK_FORMAT_R16_SFLOAT,
                                    VK_FORMAT_R16G16_SFLOAT,
                                    VK_FORMAT_R16G16B16A16_SFLOAT,
                                    VK_FORMAT_R32_SFLOAT,
                                    VK_FORMAT_R32_UINT,
                                    VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                                    VK_FORMAT_B10G11R11_UFLOAT_PACK32,
                                    VK_FORMAT_D16_UNORM,
                                    VK_FORMAT_D24_UNORM_S8_UINT,
                                    VK_FORMAT_D32_SFLOAT};
    return u32(format) < sizeof(formats) / sizeof(*formats) ? formats[u32(format)] : VK_FORMAT_UNDEFINED;
}
struct Frame {
    VkSemaphore acquired{};
    VkCommandBuffer cmd{};
    u64 submitted = 0;
};
struct Chain {
    VkSwapchainKHR handle{};
    VkImage images[kImages]{};
    VkSemaphore ready[kImages]{};
    VkFence presented[kImages]{};
    bool pending[kImages]{};
    bool retired = false;
    u32 count = 0;
    u32 importing = 0;
    VkExtent2D extent{};
    Format format{};
};
struct Object {
    ResourceKind kind{};
    u64 raw = 0;
    VmaAllocation allocation{};
    VkBuffer buffer{};
    VkImage image{};
    VkImageView view{};
    VkShaderModule shader{};
    VkSampler sampler{};
    VkDescriptorSetLayout layout{};
    VkDescriptorSet set{};
    VkPipelineLayout pipelineLayout{};
    VkPipeline pipeline{};
    PipelineKey128 key{};
    VkFormat colors[4]{};
    VkFormat depth{};
    u32 count = 0;
    Object* texture = nullptr;
    NormalizedTextureDesc desc{};
    bool external = false;
    bool valid = false;
    bool nextValid = false;
    u32 uploadedRows = 0;
    u32 nextUploadedRows = 0;
    ResourceState state{};
    ResourceState next{};
    char entry[128]{};
};
VkImageAspectFlags Aspect(Format f) {
    if (IsStencilFormat(f)) {
        return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    return IsDepthFormat(f) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
}
} // namespace

struct VulkanDevice::Impl {
    VulkanDevice& owner;
    VulkanDiagnostics& log;
    ISurface& surface;
    VkInstance instance{};
    VkDebugUtilsMessengerEXT debug{};
    VkSurfaceKHR nativeSurface{};
    VkPhysicalDevice gpu{};
    VkDevice device{};
    VkQueue queue{};
    u32 family = UINT32_MAX;
    VmaAllocator allocator{};
    VkDescriptorPool pool{};
    u32 capacity = 0;
    u32 sets = 0;
    VkCommandPool commandPool{};
    VkSemaphore timeline{};
    Frame frames[kFrames]{};
    u32 slot = 0;
    Chain chain{};
    Chain* importing = nullptr;
    SwapchainHandle swapchain{};
    SwapchainImage current{};
    u64 presentValue = 0;
    bool paused = false;
    bool releasingChain = false;
    bool vsync = true;
    bool failAcquire = false;
    bool obsolete = false;
    bool surfaceLost = false;
    bool failAllocation = false;
    bool omitDependency = false;
    Object objects[512]{};

    Result<void> Status(VkResult value, const char* msg) {
        if (value == VK_SUCCESS) {
            return Ok();
        }
        if (value == VK_ERROR_DEVICE_LOST) {
            owner.MarkDeviceLost(ErrorCode::DeviceLost);
        }
        if (value == VK_ERROR_SURFACE_LOST_KHR) {
            surfaceLost = true;
        }
        if (value == VK_ERROR_OUT_OF_DATE_KHR) {
            obsolete = true;
        }
        ErrorCode code = ErrorCode::InternalError;
        if (value == VK_ERROR_DEVICE_LOST) {
            code = ErrorCode::DeviceLost;
        }
        if (value == VK_ERROR_SURFACE_LOST_KHR) {
            code = ErrorCode::SurfaceLost;
        }
        if (value == VK_ERROR_OUT_OF_DATE_KHR || value == VK_TIMEOUT) {
            code = ErrorCode::InvalidState;
        }
        if (value == VK_ERROR_OUT_OF_DEVICE_MEMORY || value == VK_ERROR_OUT_OF_HOST_MEMORY) {
            code = ErrorCode::OutOfMemory;
        }
        if (value == VK_ERROR_OUT_OF_POOL_MEMORY || value == VK_ERROR_FRAGMENTED_POOL) {
            code = ErrorCode::OutOfCapacity;
        }
        return Fail(msg, code, static_cast<u32>(value));
    }
    Object* Find(ResourceKind kind, u64 raw) {
        if (raw) {
            for (auto& o : objects) {
                if (o.raw == raw && o.kind == kind) {
                    return &o;
                }
            }
        }
        return nullptr;
    }
    void Stats() {
        VmaTotalStatistics stats{};
        vmaCalculateStatistics(allocator, &stats);
        log.allocations = stats.total.statistics.allocationCount;
        log.memoryBlocks = stats.total.statistics.blockCount;
    }
    void Release(Object& o) {
        if (o.pipeline) {
            bool shared = false;
            for (auto& other : objects) {
                if (&other != &o && other.pipeline == o.pipeline) {
                    shared = true;
                }
            }
            if (!shared) {
                vkDestroyPipeline(device, o.pipeline, nullptr);
            }
        }
        if (o.set) {
            vkFreeDescriptorSets(device, pool, 1, &o.set);
            --sets;
        }
        if (o.pipelineLayout) {
            vkDestroyPipelineLayout(device, o.pipelineLayout, nullptr);
        }
        if (o.layout) {
            vkDestroyDescriptorSetLayout(device, o.layout, nullptr);
        }
        if (o.shader) {
            vkDestroyShaderModule(device, o.shader, nullptr);
        }
        if (o.sampler) {
            vkDestroySampler(device, o.sampler, nullptr);
        }
        if (o.view) {
            vkDestroyImageView(device, o.view, nullptr);
        }
        if (o.buffer) {
            vmaDestroyBuffer(allocator, o.buffer, o.allocation);
        }
        if (o.image && !o.external) {
            vmaDestroyImage(allocator, o.image, o.allocation);
        }
        if (o.allocation) {
            Stats();
        }
        o = Object{};
    }
    void Drop(Chain& c) {
        for (u32 i = 0; i < kImages; ++i) {
            vkDestroyFence(device, c.presented[i], nullptr);
            vkDestroySemaphore(device, c.ready[i], nullptr);
        }
        vkDestroySwapchainKHR(device, c.handle, nullptr);
        c = Chain{};
    }
    Result<void> WaitPresents() {
        for (u32 i = 0; i < chain.count; ++i) {
            if (chain.pending[i]) {
                auto r = Status(vkWaitForFences(device, 1, &chain.presented[i], VK_TRUE, kTimeout), "present fence");
                if (r.IsErr()) {
                    return r;
                }
                r = Status(vkResetFences(device, 1, &chain.presented[i]), "reset completed present fence");
                if (r.IsErr()) {
                    return r;
                }
                chain.pending[i] = false;
            }
        }
        return Ok();
    }
    Result<void> Wait(u64 value) {
        if (owner.IsLost()) {
            return Fail("device lost", ErrorCode::DeviceLost);
        }
        if (value <= owner.m_completedValue) {
            return Ok();
        }
        if (value > owner.m_lastSubmittedValue) {
            return Fail("unsubmitted timeline value");
        }
        auto wait = Info<VkSemaphoreWaitInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO);
        wait.semaphoreCount = 1;
        wait.pSemaphores = &timeline;
        wait.pValues = &value;
        ++log.timelineWaits;
        auto r = Status(vkWaitSemaphores(device, &wait, kTimeout), "timeline wait");
        if (r.IsOk()) {
            owner.SetCompletedSubmissionValue(value);
        }
        return r;
    }
    Result<void> Init(void* window, bool validation);
    Result<void> MakeChain(Chain& c, Format format, u32 desired, Extent2D size, bool vsync);
    Result<void> BuildPipeline(Object& o, const RenderPipelineDesc& desc, const RenderPipelineInfo& pipeline);
    Result<void> Barrier2(VkCommandBuffer cmd, const Barrier& barrier);
    Result<void> Use(VkCommandBuffer cmd, Object& o, ResourceState next);
    Result<void> Record(VkCommandBuffer cmd, const CommandBuffer& commands);
    Result<void> EncodePass(VkCommandBuffer cmd, const CommandBeginRenderPassPayload& pass, CommandStreamReader reader);
    Result<void> Begin(VkCommandBuffer& cmd);
    Result<void> Send(VkCommandBuffer cmd, u64 value, bool present);
};

VulkanDevice::VulkanDevice(AllocatorContext a) noexcept : DeviceBase(a, {BackendType::Vulkan, DeviceTier::Tier0}, {}) {
    m_frontEndReady = m_initialized;
    m_initialized = false;
}
VulkanDevice::~VulkanDevice() {
    if (!m_impl) {
        return;
    }
    Impl& p = *m_impl;
    if (p.device) {
        if (!IsLost()) {
            (void)p.WaitPresents();
            (void)vkDeviceWaitIdle(p.device);
        }
        EnqueueAllDeferredForTeardown();
        vkDestroyCommandPool(p.device, p.commandPool, nullptr);
        for (u32 kind = u32(ResourceKind::RenderPipeline) + 1; kind > 0; --kind) {
            for (auto& o : p.objects) {
                if (o.raw && u32(o.kind) == kind - 1) {
                    p.Release(o);
                }
            }
        }
        p.Drop(p.chain);
        for (auto& frame : p.frames) {
            vkDestroySemaphore(p.device, frame.acquired, nullptr);
        }
        vkDestroySemaphore(p.device, p.timeline, nullptr);
        vkDestroyDescriptorPool(p.device, p.pool, nullptr);
        if (p.allocator) {
            p.Stats();
            vmaDestroyAllocator(p.allocator);
        }
        vkDestroyDevice(p.device, nullptr);
    }
    if (p.instance) {
        vkDestroySurfaceKHR(p.instance, p.nativeSurface, nullptr);
        if (p.debug) {
            Proc<PFN_vkDestroyDebugUtilsMessengerEXT>(p.instance, "vkDestroyDebugUtilsMessengerEXT")(p.instance,
                                                                                                     p.debug, nullptr);
        }
        vkDestroyInstance(p.instance, nullptr);
    }
    p.~Impl();
    m_allocator.DeallocateRaw(m_impl, sizeof(Impl), alignof(Impl));
}

Result<void> VulkanDevice::Open(void* window, ISurface& surface, VulkanDiagnostics& diagnostics, bool validation,
                                u32 capacity) {
    if (m_impl || !window || !capacity || capacity > 1024 || !m_frontEndReady) {
        return Fail("invalid Vulkan startup");
    }
    void* storage = m_allocator.AllocateRaw(sizeof(Impl), alignof(Impl));
    if (!storage) {
        return Fail("backend state", ErrorCode::OutOfMemory);
    }
    m_impl = new (storage) Impl{*this, diagnostics, surface};
    m_impl->capacity = capacity;
    auto result = m_impl->Init(window, validation);
    m_initialized = result.IsOk();
    return result;
}

Result<void> VulkanDevice::Impl::Init(void* window, bool validation) {
#if !defined(__ANDROID__)
    (void)window;
    (void)validation;
    return Fail("Vulkan surface requires Android ANativeWindow (ADR-0021)", ErrorCode::UnsupportedPlatform);
#else
    const char* layer = "VK_LAYER_KHRONOS_validation";
    const char* extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME,
                                VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME,
                                VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME, VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
    VkExtensionProperties props[512]{};
    u32 n = 512;
    if (vkEnumerateInstanceExtensionProperties(nullptr, &n, props) != VK_SUCCESS) {
        return Fail("instance extension list");
    }
    for (u32 i = 0; i < (validation ? 5u : 4u); ++i) {
        if (!Supports(props, n, extensions[i])) {
            return Fail(extensions[i], ErrorCode::UnsupportedPlatform);
        }
    }
    if (validation) {
        VkLayerProperties layers[128]{};
        n = 128;
        if (vkEnumerateInstanceLayerProperties(&n, layers) != VK_SUCCESS) {
            return Fail("instance layer list");
        }
        bool found = false;
        for (u32 i = 0; i < n; ++i) {
            if (!strcmp(layers[i].layerName, layer)) {
                found = true;
            }
        }
        if (!found) {
            return Fail(layer, ErrorCode::MissingDependency);
        }
    }
    auto app = Info<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
    app.apiVersion = VK_API_VERSION_1_3;
    app.pApplicationName = "NovaEngine";
    auto debugInfo = Info<VkDebugUtilsMessengerCreateInfoEXT>(VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT);
    debugInfo.messageSeverity =
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    debugInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                            VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                            VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    debugInfo.pfnUserCallback = Debug;
    debugInfo.pUserData = &log;
    auto checks = Info<VkValidationFeaturesEXT>(VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT);
    VkValidationFeatureEnableEXT sync = VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
    checks.enabledValidationFeatureCount = 1;
    checks.pEnabledValidationFeatures = &sync;
    checks.pNext = &debugInfo;
    auto ci = Info<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
    ci.pApplicationInfo = &app;
    ci.enabledExtensionCount = validation ? 5 : 4;
    ci.ppEnabledExtensionNames = extensions;
    if (validation) {
        ci.enabledLayerCount = 1;
        ci.ppEnabledLayerNames = &layer;
        ci.pNext = &checks;
    }
    auto r = Status(vkCreateInstance(&ci, nullptr, &instance), "create instance");
    if (r.IsErr()) {
        return r;
    }
    if (validation) {
        auto create = Proc<PFN_vkCreateDebugUtilsMessengerEXT>(instance, "vkCreateDebugUtilsMessengerEXT");
        if (!create || create(instance, &debugInfo, nullptr, &debug) != VK_SUCCESS) {
            return Fail("debug messenger");
        }
    }
    auto ai = Info<VkAndroidSurfaceCreateInfoKHR>(VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR);
    ai.window = static_cast<ANativeWindow*>(window);
    r = Status(vkCreateAndroidSurfaceKHR(instance, &ai, nullptr, &nativeSurface), "Android surface");
    if (r.IsErr()) {
        return r;
    }
    VkPhysicalDevice devices[16]{};
    u32 count = 16;
    if (vkEnumeratePhysicalDevices(instance, &count, devices) != VK_SUCCESS) {
        return Fail("physical devices");
    }
    const char* required[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME};
    auto maintenance = Info<VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT);
    auto f13 = Info<VkPhysicalDeviceVulkan13Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
    auto f12 = Info<VkPhysicalDeviceVulkan12Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    f13.pNext = &f12;
    f12.pNext = &maintenance;
    for (u32 i = 0; i < count && !gpu; ++i) {
        VkPhysicalDeviceProperties info{};
        vkGetPhysicalDeviceProperties(devices[i], &info);
        n = 512;
        if (info.apiVersion < VK_API_VERSION_1_3 ||
            vkEnumerateDeviceExtensionProperties(devices[i], nullptr, &n, props) != VK_SUCCESS ||
            !Supports(props, n, required[0]) || !Supports(props, n, required[1])) {
            continue;
        }
        auto features = Info<VkPhysicalDeviceFeatures2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
        features.pNext = &f13;
        vkGetPhysicalDeviceFeatures2(devices[i], &features);
        if (!f13.dynamicRendering || !f13.synchronization2 || !f12.timelineSemaphore ||
            !maintenance.swapchainMaintenance1) {
            continue;
        }
        VkFormatProperties depth{};
        vkGetPhysicalDeviceFormatProperties(devices[i], VK_FORMAT_D32_SFLOAT, &depth);
        if (!(depth.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
            continue;
        }
        VkQueueFamilyProperties families[32]{};
        n = 32;
        vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &n, families);
        for (u32 j = 0; j < n; ++j) {
            VkBool32 canPresent = VK_FALSE;
            if (vkGetPhysicalDeviceSurfaceSupportKHR(devices[i], j, nativeSurface, &canPresent) != VK_SUCCESS) {
                continue;
            }
            if (!canPresent) {
                ++log.rejectedFamilies;
                continue;
            }
            if (!gpu && (families[j].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                gpu = devices[i];
                family = j;
                log.atom = info.limits.nonCoherentAtomSize;
                memcpy(log.adapter, info.deviceName, sizeof(log.adapter));
                printf("VK-01 %s driver=%u graphics+present=%u dynamicRendering=1 synchronization2=1 "
                       "timelineSemaphore=1 validation=%d\n",
                       log.adapter, info.driverVersion, family, validation);
            }
        }
    }
    if (!gpu) {
        return Fail("no Vulkan 1.3 graphics+present family with present fences", ErrorCode::UnsupportedPlatform);
    }
    f12 = Info<VkPhysicalDeviceVulkan12Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    f13 = Info<VkPhysicalDeviceVulkan13Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
    f13.dynamicRendering = f13.synchronization2 = f12.timelineSemaphore = VK_TRUE;
    f13.pNext = &f12;
    f12.pNext = &maintenance;
    float priority = 1;
    auto qc = Info<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
    qc.queueFamilyIndex = family;
    qc.queueCount = 1;
    qc.pQueuePriorities = &priority;
    auto dc = Info<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
    dc.pNext = &f13;
    dc.pQueueCreateInfos = &qc;
    dc.queueCreateInfoCount = 1;
    dc.enabledExtensionCount = 2;
    dc.ppEnabledExtensionNames = required;
    r = Status(vkCreateDevice(gpu, &dc, nullptr, &device), "create logical device");
    if (r.IsErr()) {
        return r;
    }
    vkGetDeviceQueue(device, family, 0, &queue);
    VmaAllocatorCreateInfo ac{};
    ac.instance = instance;
    ac.device = device;
    ac.physicalDevice = gpu;
    ac.vulkanApiVersion = VK_API_VERSION_1_3;
    r = Status(vmaCreateAllocator(&ac, &allocator), "VMA allocator");
    if (r.IsErr()) {
        return r;
    }
    auto cp = Info<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    cp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cp.queueFamilyIndex = family;
    r = Status(vkCreateCommandPool(device, &cp, nullptr, &commandPool), "command pool");
    if (r.IsErr()) {
        return r;
    }
    auto ca = Info<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    ca.commandPool = commandPool;
    ca.commandBufferCount = 1;
    ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    auto sem = Info<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
    for (auto& frame : frames) {
        r = Status(vkAllocateCommandBuffers(device, &ca, &frame.cmd), "frame command buffer");
        if (r.IsErr()) {
            return r;
        }
        r = Status(vkCreateSemaphore(device, &sem, nullptr, &frame.acquired), "acquire semaphore");
        if (r.IsErr()) {
            return r;
        }
    }
    auto type = Info<VkSemaphoreTypeCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO);
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    sem.pNext = &type;
    r = Status(vkCreateSemaphore(device, &sem, nullptr, &timeline), "timeline");
    if (r.IsErr()) {
        return r;
    }
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, capacity * kBindings},
                                    {VK_DESCRIPTOR_TYPE_SAMPLER, capacity * kBindings},
                                    {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, capacity * kBindings}};
    auto dp = Info<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    dp.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    dp.maxSets = capacity;
    dp.poolSizeCount = 3;
    dp.pPoolSizes = sizes;
    return Status(vkCreateDescriptorPool(device, &dp, nullptr, &pool), "descriptor pool");
#endif
}

// DeviceBase owns generation validation. Native objects retain the full old
// handle until the deferred callback, even after a slot has been reused.
template <class H, class Build> Result<H> VulkanDevice::Materialize(ResourceKind kind, Result<H> result, Build build) {
    if (result.IsErr()) {
        return result;
    }
    const u64 raw = result.Value().value;
    if (m_impl->Find(kind, raw)) {
        return result;
    }
    for (auto& o : m_impl->objects) {
        if (!o.raw) {
            o.kind = kind;
            o.raw = raw;
            auto created = build(o);
            if (created.IsOk()) {
                return result;
            }
            m_impl->Release(o);
            (void)DestroyResource(kind, raw);
            return Result<H>::Failure(created.GetError());
        }
    }
    (void)DestroyResource(kind, raw);
    return Fail<H>("native object capacity", ErrorCode::OutOfCapacity);
}
void VulkanDevice::OnBackendDestroy(ResourceKind kind, u64 raw, u64) noexcept {
    if (Object* o = m_impl->Find(kind, raw)) {
        m_impl->Release(*o);
    }
}
void VulkanDevice::FailNextAllocation() noexcept {
    m_impl->failAllocation = true;
}
void VulkanDevice::OmitNextTransferDependency() noexcept {
    m_impl->omitDependency = true;
}
void VulkanDevice::FailNextAcquire() noexcept {
    m_impl->failAcquire = true;
}
void VulkanDevice::SimulateDeviceLost() noexcept {
    (void)m_impl->Status(VK_ERROR_DEVICE_LOST, "simulated device loss");
}
void VulkanDevice::OnDeviceLostMarked(ErrorCode) noexcept {
    // DeviceBase metadata queries check initialization, not loss. Retire their
    // tables too. Native ownership is independent and survives until teardown.
    m_epoch = 0;
    m_swapchains = {};
    m_pipelines = {};
    m_pipelineLayouts = {};
    m_bindGroups = {};
    m_bindGroupLayouts = {};
    m_shaders = {};
    m_samplers = {};
    m_textureViews = {};
    m_textures = {};
    m_buffers = {};
    m_fences = {};
}
Result<void> VulkanDevice::DestroyTextureView(TextureViewHandle view) {
    if (m_impl && !m_impl->releasingChain && !m_impl->importing) {
        Object* o = m_impl->Find(ResourceKind::TextureView, view.value);
        if (o && o->texture->external) {
            return Fail("swapchain owns this view");
        }
    }
    return DeviceBase::DestroyTextureView(view);
}

Result<BufferHandle> VulkanDevice::CreateBuffer(const BufferDesc& d) {
    return Materialize(ResourceKind::Buffer, DeviceBase::CreateBuffer(d), [this](Object& o) {
        Impl& p = *m_impl;
        auto desc = GetBufferDesc(BufferHandle(o.raw)).Value();
        auto ci = Info<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        ci.size = desc.size;
        if (HasUsage(desc.usage, BufferUsage::Vertex)) {
            ci.usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        }
        if (HasUsage(desc.usage, BufferUsage::Index)) {
            ci.usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        }
        if (HasUsage(desc.usage, BufferUsage::Uniform)) {
            ci.usage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        }
        if (HasUsage(desc.usage, BufferUsage::CopySrc) || HasUsage(desc.usage, BufferUsage::MapWrite)) {
            ci.usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        }
        if (HasUsage(desc.usage, BufferUsage::CopyDst) || HasUsage(desc.usage, BufferUsage::MapRead)) {
            ci.usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        }
        if (!ci.usage) {
            return Fail("unsupported buffer usage", ErrorCode::UnsupportedPlatform);
        }
        VmaAllocationCreateInfo a{};
        a.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
        a.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        if (desc.memory != MemoryType::GPUOnly || HasUsage(desc.usage, BufferUsage::CopyDst) ||
            HasUsage(desc.usage, BufferUsage::MapWrite)) {
            a.requiredFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
            a.flags |= VMA_ALLOCATION_CREATE_MAPPED_BIT |
                       (desc.memory == MemoryType::GPUToCPU ? VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT
                                                            : VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT);
            a.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
        }
        auto r = p.Status(vmaCreateBuffer(p.allocator, &ci, &a, &o.buffer, &o.allocation, nullptr), "VMA buffer");
        if (r.IsOk()) {
            p.Stats();
        }
        return r;
    });
}
Result<TextureHandle> VulkanDevice::CreateTexture(const TextureDesc& d) {
    return Materialize(ResourceKind::Texture, DeviceBase::CreateTexture(d), [this](Object& o) {
        Impl& p = *m_impl;
        o.desc = GetTextureDesc(TextureHandle(o.raw)).Value();
        const auto& t = o.desc;
        if (p.importing) {
            if (p.importing->importing >= p.importing->count) {
                return Fail("invalid image count");
            }
            o.image = p.importing->images[p.importing->importing++];
            o.external = true;
            return Ok();
        }
        if (t.dimension != TextureDimension::Dim2D || t.mipLevels != 1 || t.arrayLayers != 1 || t.sampleCount != 1 ||
            !Native(t.format) || HasUsage(t.usage, TextureUsage::Present)) {
            return Fail("requires 2D single subresource", ErrorCode::UnsupportedPlatform);
        }
        auto ci = Info<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = Native(t.format);
        ci.extent = {t.extent.width, t.extent.height, 1};
        ci.mipLevels = ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        if (HasUsage(t.usage, TextureUsage::Sampled)) {
            ci.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
        }
        if (HasUsage(t.usage, TextureUsage::ColorAttachment)) {
            ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        }
        if (HasUsage(t.usage, TextureUsage::DepthStencilAttachment)) {
            ci.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        }
        if (HasUsage(t.usage, TextureUsage::CopySrc)) {
            ci.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        }
        if (HasUsage(t.usage, TextureUsage::CopyDst)) {
            ci.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        }
        VkImageFormatProperties limits{};
        if (!ci.usage || vkGetPhysicalDeviceImageFormatProperties(p.gpu, ci.format, ci.imageType, ci.tiling, ci.usage,
                                                                  0, &limits) != VK_SUCCESS) {
            return Fail("image format/usage", ErrorCode::UnsupportedPlatform);
        }
        VmaAllocationCreateInfo a{};
        a.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
        a.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        auto r = p.Status(vmaCreateImage(p.allocator, &ci, &a, &o.image, &o.allocation, nullptr), "VMA image");
        if (r.IsErr()) {
            return r;
        }
        p.Stats();
        if (p.failAllocation) {
            p.failAllocation = false;
            return Fail("injected failure after image allocation", ErrorCode::OutOfMemory);
        }
        return Ok();
    });
}
Result<TextureViewHandle> VulkanDevice::CreateTextureView(TextureHandle t, const TextureViewDesc& d) {
    if (m_impl && !m_impl->importing) {
        Object* texture = m_impl->Find(ResourceKind::Texture, t.value);
        if (texture && texture->external) {
            return Fail<TextureViewHandle>("use the acquired view");
        }
    }
    return Materialize(ResourceKind::TextureView, DeviceBase::CreateTextureView(t, d), [this, t](Object& o) {
        Impl& p = *m_impl;
        o.texture = p.Find(ResourceKind::Texture, t.value);
        const auto& desc = o.texture->desc;
        auto ci = Info<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        ci.image = o.texture->image;
        ci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ci.format = Native(desc.format);
        ci.subresourceRange = {Aspect(desc.format), 0, 1, 0, 1};
        if (!HasUsage(desc.usage, TextureUsage::Sampled) && !HasUsage(desc.usage, TextureUsage::ColorAttachment) &&
            !HasUsage(desc.usage, TextureUsage::DepthStencilAttachment)) {
            return Fail("transfer-only view");
        }
        return p.Status(vkCreateImageView(p.device, &ci, nullptr, &o.view), "image view");
    });
}
Result<void> VulkanDevice::WriteBuffer(BufferHandle buffer, u64 offset, Span<const u8> bytes) {
    auto r = EnsureOperational();
    if (r.IsErr()) {
        return r;
    }
    auto desc = GetBufferDesc(buffer);
    if (desc.IsErr()) {
        return Result<void>::Failure(desc.GetError());
    }
    auto d = desc.Value();
    if (offset > d.size || bytes.Size() > d.size - offset || (!bytes.Data() && bytes.Size()) ||
        (!HasUsage(d.usage, BufferUsage::CopyDst) && !HasUsage(d.usage, BufferUsage::MapWrite))) {
        return Fail("upload range or usage", ErrorCode::InvalidArgument);
    }
    if (!bytes.Size()) {
        return Ok();
    }
    Impl& p = *m_impl;
    r = p.Wait(m_lastSubmittedValue);
    if (r.IsErr()) {
        return r;
    }
    Object* o = p.Find(ResourceKind::Buffer, buffer.value);
    VmaAllocationInfo a{};
    vmaGetAllocationInfo(p.allocator, o->allocation, &a);
    if (!a.pMappedData) {
        return Fail("not host visible");
    }
    memcpy(static_cast<u8*>(a.pMappedData) + offset, bytes.Data(), bytes.Size());
    VkMemoryPropertyFlags flags{};
    vmaGetAllocationMemoryProperties(p.allocator, o->allocation, &flags);
    p.log.coherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    // Dedicated, persistently mapped allocation. The last atom may end at
    // allocationSize. Exercise the same path on coherent-only adapters.
    const u64 atom = p.log.atom;
    const u64 end = (offset + bytes.Size() + atom - 1) & ~(atom - 1);
    auto range = Info<VkMappedMemoryRange>(VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE);
    range.memory = a.deviceMemory;
    range.offset = offset & ~(atom - 1);
    range.size = (end > a.size ? a.size : end) - range.offset;
    p.log.flushOffset = range.offset;
    p.log.flushBytes = range.size;
    r = p.Status(vkFlushMappedMemoryRanges(p.device, 1, &range), "flush mapped range");
    if (r.IsOk()) {
        o->state = {PipelineStage::Host, AccessFlags::MemoryWrite, ResourceLayout::General};
    }
    return r;
}

Result<SamplerHandle> VulkanDevice::CreateSampler(const SamplerDesc& d) {
    return Materialize(ResourceKind::Sampler, DeviceBase::CreateSampler(d), [this, &d](Object& o) {
        if (d.maxAnisotropy > 1) {
            return Fail("anisotropy", ErrorCode::UnsupportedPlatform);
        }
        constexpr VkSamplerAddressMode modes[] = {VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT,
                                                  VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT};
        auto ci = Info<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
        ci.magFilter = VkFilter(d.magFilter);
        ci.minFilter = VkFilter(d.minFilter);
        ci.mipmapMode = VkSamplerMipmapMode(d.mipmapFilter);
        ci.addressModeU = modes[u32(d.addressU)];
        ci.addressModeV = modes[u32(d.addressV)];
        ci.addressModeW = modes[u32(d.addressW)];
        ci.mipLodBias = d.mipLodBias;
        ci.compareEnable = d.compareEnabled;
        ci.compareOp = VkCompareOp(d.compare);
        return m_impl->Status(vkCreateSampler(m_impl->device, &ci, nullptr, &o.sampler), "sampler");
    });
}
Result<ShaderModuleHandle> VulkanDevice::CreateShaderModule(const ShaderModuleDesc& d) {
    if (d.source.Size() < 20 || d.source.Size() % 4 || uintptr_t(d.source.Data()) % 4 ||
        memcmp(d.source.Data(), "\x03\x02\x23\x07", 4) || d.entryPoint.Size() >= 128) {
        return Fail<ShaderModuleHandle>("aligned SPIR-V and short entry required", ErrorCode::InvalidArgument);
    }
    return Materialize(ResourceKind::ShaderModule, DeviceBase::CreateShaderModule(d), [this, &d](Object& o) {
        memcpy(o.entry, d.entryPoint.Data(), d.entryPoint.Size());
        auto ci = Info<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        ci.codeSize = d.source.Size();
        ci.pCode = reinterpret_cast<const u32*>(d.source.Data());
        return m_impl->Status(vkCreateShaderModule(m_impl->device, &ci, nullptr, &o.shader), "shader");
    });
}
Result<BindGroupLayoutHandle> VulkanDevice::CreateBindGroupLayout(const BindGroupLayoutDesc& d) {
    return Materialize(ResourceKind::BindGroupLayout, DeviceBase::CreateBindGroupLayout(d), [this, &d](Object& o) {
        VkDescriptorSetLayoutBinding bindings[kBindings]{};
        auto ci = Info<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        ci.pBindings = bindings;
        for (size_t i = 0; i < d.entries.Size(); ++i) {
            const auto& e = d.entries[i];
            if (i >= kBindings || e.count != 1) {
                return Fail("descriptor arrays unsupported", ErrorCode::UnsupportedPlatform);
            }
            auto& b = bindings[ci.bindingCount++];
            b.binding = e.binding;
            b.descriptorCount = 1;
            if (e.type == BindingType::SampledTexture) {
                b.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            } else if (e.type == BindingType::Sampler) {
                b.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
            } else if (e.type == BindingType::UniformBuffer) {
                b.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            } else {
                return Fail("Tier 0 binding type", ErrorCode::UnsupportedPlatform);
            }
            if (HasStage(e.visibility, ShaderStage::Vertex)) {
                b.stageFlags |= VK_SHADER_STAGE_VERTEX_BIT;
            }
            if (HasStage(e.visibility, ShaderStage::Fragment)) {
                b.stageFlags |= VK_SHADER_STAGE_FRAGMENT_BIT;
            }
            if (!b.stageFlags) {
                return Fail("unsupported stage");
            }
        }
        return m_impl->Status(vkCreateDescriptorSetLayout(m_impl->device, &ci, nullptr, &o.layout),
                              "descriptor set layout");
    });
}
Result<BindGroupHandle> VulkanDevice::CreateBindGroup(const BindGroupDesc& d) {
    return Materialize(ResourceKind::BindGroup, DeviceBase::CreateBindGroup(d), [this, &d](Object& o) {
        Impl& p = *m_impl;
        if (p.sets >= p.capacity) {
            return Fail("descriptor pool exhausted", ErrorCode::OutOfCapacity);
        }
        auto ai = Info<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        ai.descriptorPool = p.pool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &p.Find(ResourceKind::BindGroupLayout, d.layout.value)->layout;
        auto r = p.Status(vkAllocateDescriptorSets(p.device, &ai, &o.set), "allocate descriptor set");
        if (r.IsErr()) {
            return r;
        }
        ++p.sets;
        auto entries = GetBindGroupEntries(BindGroupHandle(o.raw)).Value();
        for (size_t i = 0; i < entries->Size(); ++i) {
            const auto& e = entries->Data()[i];
            const auto& res = e.resource;
            auto w = Info<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
            w.dstSet = o.set;
            w.dstBinding = e.binding;
            w.descriptorCount = 1;
            VkDescriptorImageInfo image{};
            VkDescriptorBufferInfo buffer{};
            if (res.kind == BindGroupResource::Kind::Buffer) {
                buffer = {p.Find(ResourceKind::Buffer, res.handle)->buffer, res.offset, res.size};
                w.pBufferInfo = &buffer;
                w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            } else {
                w.pImageInfo = &image;
                if (res.kind == BindGroupResource::Kind::Sampler) {
                    image.sampler = p.Find(ResourceKind::Sampler, res.handle)->sampler;
                    w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
                } else {
                    auto view = p.Find(ResourceKind::TextureView, res.handle);
                    if (view->texture->external) {
                        return Fail("swapchain sampling not enabled");
                    }
                    image.imageView = view->view;
                    image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                    w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                }
            }
            vkUpdateDescriptorSets(p.device, 1, &w, 0, nullptr);
        }
        return Ok();
    });
}
Result<PipelineLayoutHandle> VulkanDevice::CreatePipelineLayout(const PipelineLayoutDesc& d) {
    return Materialize(ResourceKind::PipelineLayout, DeviceBase::CreatePipelineLayout(d), [this, &d](Object& o) {
        VkDescriptorSetLayout layouts[kDefaultMaxBindGroups]{};
        auto ci = Info<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
        ci.pSetLayouts = layouts;
        for (size_t i = 0; i < d.layouts.Size(); ++i) {
            layouts[ci.setLayoutCount++] = m_impl->Find(ResourceKind::BindGroupLayout, d.layouts[i].value)->layout;
        }
        return m_impl->Status(vkCreatePipelineLayout(m_impl->device, &ci, nullptr, &o.pipelineLayout),
                              "pipeline layout");
    });
}

Result<RenderPipelineHandle> VulkanDevice::CreateRenderPipeline(const RenderPipelineDesc& d) {
    return Materialize(ResourceKind::RenderPipeline, DeviceBase::CreateRenderPipeline(d), [this, &d](Object& o) {
        return m_impl->BuildPipeline(o, d, *GetRenderPipelineInfo(RenderPipelineHandle(o.raw)).Value());
    });
}
Result<void> VulkanDevice::Impl::BuildPipeline(Object& o, const RenderPipelineDesc& d, const RenderPipelineInfo& info) {
    if (d.sampleCount != 1 || d.depthStencil.stencilEnabled || d.colorTargets.Size() > 4) {
        return Fail("unsupported raster state", ErrorCode::UnsupportedPlatform);
    }
    o.key = info.key;
    o.count = info.colorTargetCount;
    o.depth = Native(info.depthFormat);
    for (u32 i = 0; i < o.count; ++i) {
        o.colors[i] = Native(d.colorTargets[i].format);
        if (!o.colors[i]) {
            return Fail("unsupported color format");
        }
    }
    for (const auto& other : objects) {
        if (&other != &o && other.kind == ResourceKind::RenderPipeline && other.raw != 0 && other.pipeline &&
            other.key == o.key && other.depth == o.depth && other.count == o.count &&
            !memcmp(o.colors, other.colors, sizeof(o.colors))) {
            const auto otherInfo = owner.GetRenderPipelineInfo(RenderPipelineHandle(other.raw));
            if (otherInfo.IsOk() && otherInfo.Value()->layout == d.layout &&
                otherInfo.Value()->vertexShader == d.vertexShader &&
                otherInfo.Value()->fragmentShader == d.fragmentShader) {
                o.pipeline = other.pipeline;
                return Ok();
            }
        }
    }
    auto rendering = Info<VkPipelineRenderingCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);
    rendering.colorAttachmentCount = o.count;
    rendering.pColorAttachmentFormats = o.colors;
    rendering.depthAttachmentFormat = o.depth;
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (u32 i = 0; i < 2; ++i) {
        auto* shader = Find(ResourceKind::ShaderModule, i ? d.fragmentShader.value : d.vertexShader.value);
        stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].module = shader->shader;
        stages[i].pName = shader->entry;
        stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
    }
    VkVertexInputBindingDescription buffers[kDefaultMaxVertexBuffers]{};
    VkVertexInputAttributeDescription attributes[kDefaultMaxVertexAttributes]{};
    constexpr VkFormat vertexTypes[] = {
        VK_FORMAT_R32_SFLOAT,    VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT,  VK_FORMAT_R32G32B32A32_SFLOAT,
        VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R16G16_UINT,   VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R32_UINT};
    auto vi = Info<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    vi.pVertexBindingDescriptions = buffers;
    vi.pVertexAttributeDescriptions = attributes;
    for (size_t i = 0; i < info.vertexBuffers.Size(); ++i) {
        auto& b = info.vertexBuffers.Data()[i];
        if (b.stride > 2048) {
            return Fail("vertex stride");
        }
        buffers[vi.vertexBindingDescriptionCount++] = {
            b.slot, u32(b.stride), b.perInstance ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX};
    }
    for (size_t i = 0; i < info.vertexAttributes.Size(); ++i) {
        auto& a = info.vertexAttributes.Data()[i];
        if (a.offset > 2047) {
            return Fail("vertex offset");
        }
        attributes[vi.vertexAttributeDescriptionCount++] = {a.location, a.bufferSlot, vertexTypes[u32(a.format)],
                                                            u32(a.offset)};
    }
    constexpr VkPrimitiveTopology topology[] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                                                VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                                                VK_PRIMITIVE_TOPOLOGY_POINT_LIST};
    auto ia = Info<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    ia.topology = topology[u32(d.primitive.topology)];
    auto vp = Info<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    vp.viewportCount = vp.scissorCount = 1;
    auto rs = Info<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    rs.lineWidth = 1;
    rs.cullMode = VkCullModeFlags(d.primitive.cullMode);
    rs.frontFace = VkFrontFace(d.primitive.frontFace);
    auto ms = Info<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    auto ds = Info<VkPipelineDepthStencilStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
    ds.depthTestEnable = o.depth != VK_FORMAT_UNDEFINED;
    ds.depthWriteEnable = d.depthStencil.depthWriteEnabled;
    ds.depthCompareOp = VkCompareOp(d.depthStencil.depthCompare);
    constexpr VkBlendFactor factors[] = {VK_BLEND_FACTOR_ZERO,      VK_BLEND_FACTOR_ONE,
                                         VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
                                         VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                         VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
                                         VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA};
    VkPipelineColorBlendAttachmentState targets[4]{};
    for (u32 i = 0; i < o.count; ++i) {
        auto& b = d.colorTargets[i].blend;
        targets[i] = {b.enabled,
                      factors[u32(b.color.srcFactor)],
                      factors[u32(b.color.dstFactor)],
                      VkBlendOp(b.color.operation),
                      factors[u32(b.alpha.srcFactor)],
                      factors[u32(b.alpha.dstFactor)],
                      VkBlendOp(b.alpha.operation),
                      d.colorTargets[i].writeMask};
        if (i && memcmp(&targets[0], &targets[i], sizeof(targets[0]))) {
            return Fail("independent blend not enabled", ErrorCode::UnsupportedPlatform);
        }
    }
    auto cb = Info<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    cb.attachmentCount = o.count;
    cb.pAttachments = targets;
    VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    auto dy = Info<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dynamic;
    auto ci = Info<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    ci.pNext = &rendering;
    ci.stageCount = 2;
    ci.pStages = stages;
    ci.pVertexInputState = &vi;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp;
    ci.pRasterizationState = &rs;
    ci.pMultisampleState = &ms;
    ci.pDepthStencilState = &ds;
    ci.pColorBlendState = &cb;
    ci.pDynamicState = &dy;
    ci.layout = Find(ResourceKind::PipelineLayout, d.layout.value)->pipelineLayout;
    auto r = Status(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &ci, nullptr, &o.pipeline),
                    "dynamic rendering pipeline");
    if (r.IsOk()) {
        ++log.pipelines;
    }
    return r;
}

Result<void> VulkanDevice::Impl::MakeChain(Chain& c, Format format, u32 desired, Extent2D size, bool vsync) {
    if (surfaceLost || surface.State() == SurfaceState::Lost) {
        return Fail("lost surface", ErrorCode::SurfaceLost);
    }
    VkSurfaceCapabilitiesKHR caps{};
    auto r = Status(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, nativeSurface, &caps), "surface capabilities");
    if (r.IsErr()) {
        return r;
    }
    VkSurfaceFormatKHR formats[128]{};
    VkPresentModeKHR modes[64]{};
    u32 nf = 128;
    u32 nm = 64;
    r = Status(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, nativeSurface, &nf, formats), "surface formats");
    if (r.IsErr()) {
        return r;
    }
    r = Status(vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, nativeSurface, &nm, modes), "present modes");
    if (r.IsErr()) {
        return r;
    }
    auto ci = Info<VkSwapchainCreateInfoKHR>(VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);
    for (u32 i = 0; i < nf; ++i) {
        if (formats[i].format == Native(format) && formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            ci.imageFormat = formats[i].format;
            ci.imageColorSpace = formats[i].colorSpace;
        }
    }
    if (!ci.imageFormat || !(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
        return Fail("surface format", ErrorCode::UnsupportedPlatform);
    }
    ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    if (!vsync) {
        for (u32 i = 0; i < nm; ++i) {
            if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) {
                ci.presentMode = modes[i];
            }
        }
    }
    c.extent = caps.currentExtent.width == UINT32_MAX ? VkExtent2D{size.width, size.height} : caps.currentExtent;
    if (!size.width || !size.height || c.extent.width != size.width || c.extent.height != size.height ||
        size.width < caps.minImageExtent.width || size.height < caps.minImageExtent.height ||
        size.width > caps.maxImageExtent.width || size.height > caps.maxImageExtent.height) {
        return Fail("surface extent changed");
    }
    ci.surface = nativeSurface;
    ci.minImageCount = desired < caps.minImageCount ? caps.minImageCount : desired;
    if (caps.maxImageCount && ci.minImageCount > caps.maxImageCount) {
        ci.minImageCount = caps.maxImageCount;
    }
    ci.imageExtent = c.extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.preTransform = caps.currentTransform;
    ci.clipped = VK_TRUE;
    ci.compositeAlpha =
        VkCompositeAlphaFlagBitsKHR(caps.supportedCompositeAlpha & (~caps.supportedCompositeAlpha + 1u));
    // A replacement attempt retires oldSwapchain even when creation fails.
    // A retry must not supply that retired handle a second time.
    ci.oldSwapchain = chain.retired ? VK_NULL_HANDLE : chain.handle;
    chain.retired = chain.handle != VK_NULL_HANDLE;
    if (chain.handle) {
        obsolete = true;
    }
    r = Status(vkCreateSwapchainKHR(device, &ci, nullptr, &c.handle), "swapchain");
    if (r.IsErr()) {
        return r;
    }
    c.format = format;
    c.count = kImages;
    r = Status(vkGetSwapchainImagesKHR(device, c.handle, &c.count, c.images), "swapchain images");
    if (r.IsErr()) {
        return r;
    }
    auto sem = Info<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
    auto fence = Info<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    for (u32 i = 0; i < c.count; ++i) {
        r = Status(vkCreateSemaphore(device, &sem, nullptr, &c.ready[i]), "present wait semaphore");
        if (r.IsErr()) {
            return r;
        }
        r = Status(vkCreateFence(device, &fence, nullptr, &c.presented[i]), "present fence");
        if (r.IsErr()) {
            return r;
        }
    }
    printf("VK-02 formats=%u modes=%u rejected=%u VK-03 %ux%u images=%u format=%u\n", nf, nm, log.rejectedFamilies,
           size.width, size.height, c.count, u32(ci.imageFormat));
    return Ok();
}
Result<SwapchainHandle> VulkanDevice::CreateSwapchain(const SwapchainDesc& d) {
    auto r = EnsureOperational();
    if (r.IsErr()) {
        return Result<SwapchainHandle>::Failure(r.GetError());
    }
    Impl& p = *m_impl;
    if (d.surface != &p.surface || p.swapchain || !d.imageCount || d.imageCount > kImages ||
        p.surface.State() != SurfaceState::Active) {
        return Fail<SwapchainHandle>("invalid surface or chain");
    }
    Chain c{};
    auto size = d.width && d.height ? Extent2D{d.width, d.height} : p.surface.Extent();
    r = p.Wait(m_lastSubmittedValue);
    if (r.IsErr()) {
        return Result<SwapchainHandle>::Failure(r.GetError());
    }
    r = p.MakeChain(c, d.format, d.imageCount, size, d.vsync);
    if (r.IsErr()) {
        p.Drop(c);
        return Result<SwapchainHandle>::Failure(r.GetError());
    }
    SwapchainDesc actual = d;
    actual.imageCount = c.count;
    p.importing = &c;
    auto result = DeviceBase::CreateSwapchain(actual);
    p.importing = nullptr;
    if (result.IsErr()) {
        p.Drop(c);
        return result;
    }
    p.chain = c;
    p.vsync = d.vsync;
    p.swapchain = result.Value();
    p.obsolete = p.paused = false;
    p.log.imageCount = c.count;
    p.log.views = c.importing;
    return result;
}
Result<void> VulkanDevice::DestroySwapchain(SwapchainHandle h) {
    auto r = WaitIdle();
    if (r.IsErr()) {
        return r;
    }
    m_impl->releasingChain = true;
    r = DeviceBase::DestroySwapchain(h);
    m_impl->releasingChain = false;
    if (r.IsOk()) {
        m_impl->Drop(m_impl->chain);
        m_impl->swapchain = {};
    }
    return r;
}
Result<void> VulkanDevice::ReconfigureSwapchain(SwapchainHandle h, u32 width, u32 height) {
    auto r = EnsureOperational();
    if (r.IsErr()) {
        return r;
    }
    Impl& p = *m_impl;
    ErrorCode code{};
    auto* s = m_swapchains.Find(h, code);
    if (!s) {
        return Fail("stale swapchain", code);
    }
    if (s->acquired) {
        return Fail("present image before resize");
    }
    if (!width || !height) {
        p.paused = true;
        return Ok();
    }
    r = WaitIdle();
    if (r.IsErr()) {
        return r;
    }
    Chain next{};
    r = p.MakeChain(next, s->format, p.chain.count, {width, height}, p.vsync);
    if (r.IsErr()) {
        p.Drop(next);
        return r;
    }
    Array<TextureHandle> textures;
    Array<TextureViewHandle> views;
    p.importing = &next;
    r = CreateSwapchainImages({width, height}, s->format, next.count, textures, views);
    p.importing = nullptr;
    if (r.IsErr()) {
        p.Drop(next);
        return r;
    }
    for (size_t i = 0; i < s->views.Size(); ++i) {
        (void)DeviceBase::DestroyTextureView(s->views.Data()[i]);
    }
    for (size_t i = 0; i < s->textures.Size(); ++i) {
        (void)DestroyTexture(s->textures.Data()[i]);
    }
    s->textures = std::move(textures);
    s->views = std::move(views);
    s->extent = {width, height};
    s->nextImage = 0;
    p.Drop(p.chain);
    p.chain = next;
    p.obsolete = p.paused = false;
    p.log.imageCount = next.count;
    p.log.views = u32(s->views.Size());
    return Ok();
}
Result<SwapchainImage> VulkanDevice::AcquireNextImage(SwapchainHandle h) {
    auto r = EnsureOperational();
    if (r.IsErr()) {
        return Result<SwapchainImage>::Failure(r.GetError());
    }
    Impl& p = *m_impl;
    ErrorCode code{};
    auto* s = m_swapchains.Find(h, code);
    if (!s) {
        return Fail<SwapchainImage>("stale swapchain", code);
    }
    if (p.surfaceLost || p.surface.State() == SurfaceState::Lost) {
        return Fail<SwapchainImage>("surface lost", ErrorCode::SurfaceLost);
    }
    auto size = p.surface.Extent();
    if (p.paused || p.obsolete || s->acquired || p.surface.State() != SurfaceState::Active ||
        size.width != s->extent.width || size.height != s->extent.height) {
        return Fail<SwapchainImage>("acquire paused or obsolete");
    }
    Frame& f = p.frames[p.slot];
    r = p.Wait(f.submitted);
    if (r.IsErr()) {
        return Result<SwapchainImage>::Failure(r.GetError());
    }
    u32 i = 0;
    VkResult acquired = p.failAcquire
                            ? VK_ERROR_OUT_OF_DATE_KHR
                            : vkAcquireNextImageKHR(p.device, p.chain.handle, kTimeout, f.acquired, VK_NULL_HANDLE, &i);
    p.failAcquire = false;
    if (acquired == VK_SUBOPTIMAL_KHR) {
        p.obsolete = true;
    }
    if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR) {
        return Result<SwapchainImage>::Failure(p.Status(acquired, "acquire").GetError());
    }
    if (p.chain.pending[i]) {
        r = p.Status(vkWaitForFences(p.device, 1, &p.chain.presented[i], VK_TRUE, kTimeout), "previous present");
        if (r.IsOk()) {
            r = p.Status(vkResetFences(p.device, 1, &p.chain.presented[i]), "reset present fence");
        }
        if (r.IsErr()) {
            p.obsolete = true;
            return Result<SwapchainImage>::Failure(r.GetError());
        }
        p.chain.pending[i] = false;
    }
    s->acquired = true;
    s->acquiredIndex = i;
    p.current = {s->textures.Data()[i], s->views.Data()[i], i, m_epoch, true};
    return Result<SwapchainImage>::Success(p.current);
}
Result<void> VulkanDevice::Present(SwapchainHandle h, const SwapchainImage& image, SubmissionToken token) {
    if (IsLost()) {
        return Fail("device lost", ErrorCode::DeviceLost);
    }
    if (!m_impl || !m_impl->presentValue || m_impl->presentValue != token.value) {
        return Fail("present needs current submit");
    }
    auto r = DeviceBase::Present(h, image, token);
    if (r.IsErr()) {
        return r;
    }
    Impl& p = *m_impl;
    u32 i = image.imageIndex;
    auto fence = Info<VkSwapchainPresentFenceInfoEXT>(VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT);
    fence.swapchainCount = 1;
    fence.pFences = &p.chain.presented[i];
    auto pi = Info<VkPresentInfoKHR>(VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
    pi.pNext = &fence;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &p.chain.ready[i];
    pi.swapchainCount = 1;
    pi.pSwapchains = &p.chain.handle;
    pi.pImageIndices = &i;
    VkResult result = vkQueuePresentKHR(p.queue, &pi);
    p.current = {};
    p.presentValue = 0;
    if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) {
        p.chain.pending[i] = true;
        ++p.log.presents;
        if (result == VK_SUBOPTIMAL_KHR) {
            p.obsolete = true;
        }
        return Ok();
    }
    p.obsolete = true;
    return p.Status(result, "present");
}

namespace {
VkPipelineStageFlags2 Stages(PipelineStage s) {
    if (s == PipelineStage::AllCommands) {
        return VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    }
    constexpr VkPipelineStageFlags2 map[] = {VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
                                             VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT,
                                             VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
                                             VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                             VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                             VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                                                 VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                             VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                                             VK_PIPELINE_STAGE_2_HOST_BIT};
    VkPipelineStageFlags2 flags = 0;
    for (u32 i = 0; i < 9; ++i) {
        if (u64(s) & (1ull << i)) {
            flags |= map[i];
        }
    }
    return flags;
}
VkAccessFlags2 Access(AccessFlags a) {
    constexpr VkAccessFlags2 map[] = {VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT,
                                      VK_ACCESS_2_INDEX_READ_BIT,
                                      VK_ACCESS_2_UNIFORM_READ_BIT,
                                      VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                                      VK_ACCESS_2_SHADER_STORAGE_READ_BIT,
                                      VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                                      VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT,
                                      VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                                      VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
                                      VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                                      VK_ACCESS_2_TRANSFER_READ_BIT,
                                      VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                      VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT,
                                      VK_ACCESS_2_MEMORY_READ_BIT,
                                      VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkAccessFlags2 flags = 0;
    for (u32 i = 0; i < 15; ++i) {
        if (u64(a) & (1ull << i)) {
            flags |= map[i];
        }
    }
    return flags;
}
VkImageLayout Layout(ResourceLayout l) {
    constexpr VkImageLayout map[] = {VK_IMAGE_LAYOUT_UNDEFINED,
                                     VK_IMAGE_LAYOUT_GENERAL,
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                     VK_IMAGE_LAYOUT_PRESENT_SRC_KHR};
    return map[u32(l)];
}
constexpr ResourceState kTransferWrite{PipelineStage::Transfer, AccessFlags::TransferWrite, ResourceLayout::CopyDst};
constexpr ResourceState kTransferRead{PipelineStage::Transfer, AccessFlags::TransferRead, ResourceLayout::CopySrc};
constexpr ResourceState kSample{PipelineStage::VertexShader | PipelineStage::FragmentShader,
                                AccessFlags::SampledTextureRead, ResourceLayout::ShaderReadOnly};
constexpr ResourceState kColor{PipelineStage::ColorAttachmentOutput,
                               AccessFlags::ColorAttachmentRead | AccessFlags::ColorAttachmentWrite,
                               ResourceLayout::ColorAttachment};
constexpr ResourceState kDepth{PipelineStage::DepthStencilAttachment,
                               AccessFlags::DepthStencilRead | AccessFlags::DepthStencilWrite,
                               ResourceLayout::DepthStencilAttachment};
} // namespace
Result<void> VulkanDevice::Impl::Barrier2(VkCommandBuffer cmd, const Barrier& b) {
    Object* o = Find(b.kind, b.handle);
    if (!o || u32(b.newLayout) > u32(ResourceLayout::Present)) {
        return Fail("invalid barrier resource");
    }
    auto dep = Info<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    auto image = Info<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
    auto buffer = Info<VkBufferMemoryBarrier2>(VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2);
    image.srcStageMask = buffer.srcStageMask = Stages(b.srcStageMask);
    image.dstStageMask = buffer.dstStageMask = Stages(b.dstStageMask);
    image.srcAccessMask = buffer.srcAccessMask = Access(b.srcAccessMask);
    image.dstAccessMask = buffer.dstAccessMask = Access(b.dstAccessMask);
    image.srcQueueFamilyIndex = image.dstQueueFamilyIndex = buffer.srcQueueFamilyIndex = buffer.dstQueueFamilyIndex =
        VK_QUEUE_FAMILY_IGNORED;
    if (o->image) {
        if (b.oldLayout != o->next.layout || b.newLayout == ResourceLayout::Undefined || b.baseMipLevel ||
            b.baseArrayLayer || b.mipLevelCount != 1 || b.layerCount != 1 ||
            (o->external && current.texture.value != o->raw) ||
            (!o->external && b.newLayout == ResourceLayout::Present)) {
            return Fail("invalid image transition");
        }
        image.image = o->image;
        image.subresourceRange = {Aspect(o->desc.format), 0, 1, 0, 1};
        image.oldLayout = Layout(b.oldLayout);
        image.newLayout = Layout(b.newLayout);
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &image;
        ++log.imageBarriers;
    } else {
        auto size = owner.GetBufferDesc(BufferHandle(o->raw)).Value().size;
        if (b.bufferOffset >= size || b.bufferSize > size - b.bufferOffset) {
            return Fail("buffer barrier bounds");
        }
        buffer.buffer = o->buffer;
        buffer.offset = b.bufferOffset;
        buffer.size = b.bufferSize ? b.bufferSize : VK_WHOLE_SIZE;
        dep.bufferMemoryBarrierCount = 1;
        dep.pBufferMemoryBarriers = &buffer;
        ++log.bufferBarriers;
    }
    vkCmdPipelineBarrier2(cmd, &dep);
    o->next = {b.dstStageMask, b.dstAccessMask, b.newLayout};
    return Ok();
}
Result<void> VulkanDevice::Impl::Use(VkCommandBuffer cmd, Object& o, ResourceState next) {
    if (omitDependency && o.buffer && o.next.access == AccessFlags::TransferWrite &&
        next.access == AccessFlags::TransferWrite) {
        omitDependency = false;
        return Ok();
    }
    Barrier b{};
    b.kind = o.kind;
    b.handle = o.raw;
    b.srcStageMask = o.next.stages;
    b.srcAccessMask = o.next.access;
    b.oldLayout = o.next.layout;
    b.dstStageMask = next.stages;
    b.dstAccessMask = next.access;
    b.newLayout = next.layout;
    return Barrier2(cmd, b);
}

// Pre-scan sampled views and vertex/index inputs. All transitions must be
// outside dynamic rendering, including bindings first encountered mid-pass.
Result<void> VulkanDevice::Impl::EncodePass(VkCommandBuffer cmd, const CommandBeginRenderPassPayload& pass,
                                            CommandStreamReader reader) {
    auto rendering = Info<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
    VkRenderingAttachmentInfo targets[5]{};
    Object* attachments[5]{};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = pass.colorCount;
    rendering.pColorAttachments = targets;
    if (pass.hasDepth) {
        rendering.pDepthAttachment = targets + pass.colorCount;
    }
    const u32 count = pass.colorCount + pass.hasDepth;
    if (!count || pass.colorCount > 4 || pass.hasDepth > 1) {
        return Fail("invalid attachment count");
    }
    for (u32 i = 0; i < count; ++i) {
        bool depth = i == pass.colorCount;
        const auto& d = pass.depthAttachment;
        const auto& c = pass.colorAttachments[depth ? 0 : i];
        auto* view = Find(ResourceKind::TextureView, depth ? d.view.value : c.view.value);
        if (!view || (!depth && c.resolveTarget) || (depth && d.depthReadOnly)) {
            return Fail("unsupported attachment");
        }
        Object& t = *view->texture;
        for (u32 j = 0; j < i; ++j) {
            if (attachments[j] == &t) {
                return Fail("aliased attachment");
            }
        }
        attachments[i] = &t;
        if (t.external && current.texture.value != t.raw) {
            return Fail("unacquired swapchain image");
        }
        if (IsDepthFormat(t.desc.format) != depth) {
            return Fail("attachment format");
        }
        auto& a = targets[i];
        a.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        a.imageView = view->view;
        a.imageLayout = Layout(depth ? kDepth.layout : kColor.layout);
        a.loadOp = VkAttachmentLoadOp(depth ? d.depthLoadOp : c.loadOp);
        a.storeOp = VkAttachmentStoreOp(depth ? d.depthStoreOp : c.storeOp);
        if (a.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD && !t.nextValid) {
            return Fail("load before initialization");
        }
        if (depth) {
            a.clearValue.depthStencil = {d.depthClearValue, d.stencilClearValue};
        } else {
            a.clearValue.color = {{c.clearValue.r, c.clearValue.g, c.clearValue.b, c.clearValue.a}};
        }
        rendering.renderArea.extent = {t.desc.extent.width, t.desc.extent.height};
        auto r = Use(cmd, t, depth ? kDepth : kColor);
        if (r.IsErr()) {
            return r;
        }
        t.nextValid = a.storeOp == VK_ATTACHMENT_STORE_OP_STORE && a.loadOp != VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        t.nextUploadedRows = t.nextValid ? t.desc.extent.height : 0;
    }
    CommandRecordView record{};
    while (reader.Next(record) && record.op != CommandOp::EndRenderPass) {
        if (record.op == CommandOp::SetBindGroup) {
            const auto* bind = record.TryAs<CommandSetBindGroupPayload>();
            if (!bind || bind->dynamicOffsetCount) {
                return Fail("dynamic offsets unsupported", ErrorCode::UnsupportedPlatform, reader.Index());
            }
            auto list = owner.GetBindGroupEntries(bind->bindGroup);
            if (list.IsErr()) {
                return Result<void>::Failure(list.GetError());
            }
            for (size_t i = 0; i < list.Value()->Size(); ++i) {
                const auto& res = list.Value()->Data()[i].resource;
                if (res.kind == BindGroupResource::Kind::Sampler) {
                    continue;
                }
                if (res.kind == BindGroupResource::Kind::TextureView) {
                    auto* viewObj = Find(ResourceKind::TextureView, res.handle);
                    if (!viewObj || !viewObj->texture) {
                        return Fail("stale texture view", ErrorCode::InvalidHandle, reader.Index());
                    }
                    auto* t = viewObj->texture;
                    for (u32 j = 0; j < count; ++j) {
                        if (t == attachments[j]) {
                            return Fail("attachment feedback", ErrorCode::InvalidState, reader.Index());
                        }
                    }
                    if (!t->nextValid) {
                        return Fail("uninitialized sample", ErrorCode::InvalidState, reader.Index());
                    }
                    auto r = Use(cmd, *t, kSample);
                    if (r.IsErr()) {
                        return r;
                    }
                } else {
                    auto* bufObj = Find(ResourceKind::Buffer, res.handle);
                    if (!bufObj) {
                        return Fail("stale uniform buffer", ErrorCode::InvalidHandle, reader.Index());
                    }
                    auto r = Use(cmd, *bufObj, {kSample.stages, AccessFlags::UniformRead, ResourceLayout::General});
                    if (r.IsErr()) {
                        return r;
                    }
                }
            }
        } else if (record.op == CommandOp::SetVertexBuffer || record.op == CommandOp::SetIndexBuffer) {
            bool vertex = record.op == CommandOp::SetVertexBuffer;
            auto handle = vertex ? record.TryAs<CommandSetVertexBufferPayload>()->buffer
                                 : record.TryAs<CommandSetIndexBufferPayload>()->buffer;
            auto* bufObj = Find(ResourceKind::Buffer, handle.value);
            if (!bufObj) {
                return Fail("stale vertex or index buffer", ErrorCode::InvalidHandle, reader.Index());
            }
            auto r = Use(cmd, *bufObj,
                         {PipelineStage::VertexInput, AccessFlags::IndexBufferRead | AccessFlags::VertexBufferRead,
                          ResourceLayout::General});
            if (r.IsErr()) {
                return r;
            }
        }
    }
    vkCmdBeginRendering(cmd, &rendering);
    float height = float(rendering.renderArea.extent.height);
    VkViewport vp{0, height, float(rendering.renderArea.extent.width), -height, 0, 1};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &rendering.renderArea);
    return Ok();
}
Result<void> VulkanDevice::Impl::Record(VkCommandBuffer cmd, const CommandBuffer& commands) {
    // The RHI carries a separate, unpositioned compiled barrier list. Treat
    // explicit entries as a preamble, then derive per-use transitions.
    for (size_t i = 0; i < commands.Barriers().Size(); ++i) {
        auto r = Barrier2(cmd, commands.Barriers()[i]);
        if (r.IsErr()) {
            return r;
        }
    }
    auto reader = commands.Reader();
    CommandRecordView rec{};
    VkPipelineLayout layout{};
    bool inPass = false;
    while (reader.Next(rec)) {
        const u32 index = reader.Index();
        auto bad = [index]() { return Fail("invalid command state", ErrorCode::InvalidState, index); };
        if (!inPass && rec.op != CommandOp::BeginRenderPass && rec.op != CommandOp::CopyBufferToTexture &&
            rec.op != CommandOp::CopyBufferToBuffer) {
            return bad();
        }
        switch (rec.op) {
            case CommandOp::BeginRenderPass: {
                auto* a = rec.TryAs<CommandBeginRenderPassPayload>();
                if (!a || inPass) {
                    return bad();
                }
                auto r = EncodePass(cmd, *a, reader);
                if (r.IsErr()) {
                    auto error = r.GetError();
                    if (!error.position) {
                        error.position = index;
                    }
                    return Result<void>::Failure(error);
                }
                inPass = true;
                layout = VK_NULL_HANDLE;
                break;
            }
            case CommandOp::EndRenderPass:
                vkCmdEndRendering(cmd);
                inPass = false;
                break;
            case CommandOp::SetPipeline: {
                auto h = rec.TryAs<CommandSetPipelinePayload>()->pipeline;
                auto* pipeline = Find(ResourceKind::RenderPipeline, h.value);
                auto info = owner.GetRenderPipelineInfo(h);
                if (!pipeline || info.IsErr()) {
                    return bad();
                }
                layout = Find(ResourceKind::PipelineLayout, info.Value()->layout.value)->pipelineLayout;
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->pipeline);
                break;
            }
            case CommandOp::SetBindGroup: {
                auto& b = *rec.TryAs<CommandSetBindGroupPayload>();
                if (!layout) {
                    return bad();
                }
                auto* group = Find(ResourceKind::BindGroup, b.bindGroup.value);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, b.group, 1, &group->set, 0,
                                        nullptr);
                break;
            }
            case CommandOp::SetVertexBuffer: {
                auto& v = *rec.TryAs<CommandSetVertexBufferPayload>();
                vkCmdBindVertexBuffers(cmd, v.slot, 1, &Find(ResourceKind::Buffer, v.buffer.value)->buffer, &v.offset);
                break;
            }
            case CommandOp::SetIndexBuffer: {
                auto& v = *rec.TryAs<CommandSetIndexBufferPayload>();
                vkCmdBindIndexBuffer(cmd, Find(ResourceKind::Buffer, v.buffer.value)->buffer, v.offset,
                                     v.format == IndexFormat::Uint16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
                break;
            }
            case CommandOp::SetViewport: {
                auto& v = rec.TryAs<CommandSetViewportPayload>()->viewport;
                VkViewport vp{v.x, v.y + v.height, v.width, -v.height, v.minDepth, v.maxDepth};
                vkCmdSetViewport(cmd, 0, 1, &vp);
                break;
            }
            case CommandOp::SetScissor: {
                auto& s = rec.TryAs<CommandSetScissorPayload>()->scissor;
                VkRect2D rect{{s.x, s.y}, {s.width, s.height}};
                vkCmdSetScissor(cmd, 0, 1, &rect);
                break;
            }
            case CommandOp::Draw: {
                if (!layout) {
                    return bad();
                }
                auto& d = *rec.TryAs<CommandDrawPayload>();
                vkCmdDraw(cmd, d.vertexCount, d.instanceCount, d.firstVertex, d.firstInstance);
                break;
            }
            case CommandOp::DrawIndexed: {
                if (!layout) {
                    return bad();
                }
                auto& d = *rec.TryAs<CommandDrawIndexedPayload>();
                vkCmdDrawIndexed(cmd, d.indexCount, d.instanceCount, d.firstIndex, d.baseVertex, d.firstInstance);
                break;
            }
            case CommandOp::CopyBufferToBuffer: {
                auto& c = *rec.TryAs<CommandCopyBufferToBufferPayload>();
                auto* src = Find(ResourceKind::Buffer, c.source.value);
                auto* dst = Find(ResourceKind::Buffer, c.destination.value);
                if (inPass || src == dst) {
                    return bad();
                }
                auto r = Use(cmd, *src, kTransferRead);
                if (r.IsErr()) {
                    return r;
                }
                r = Use(cmd, *dst, kTransferWrite);
                if (r.IsErr()) {
                    return r;
                }
                VkBufferCopy copy{c.sourceOffset, c.destinationOffset, c.size};
                vkCmdCopyBuffer(cmd, src->buffer, dst->buffer, 1, &copy);
                break;
            }
            case CommandOp::CopyBufferToTexture: {
                auto& c = *rec.TryAs<CommandCopyBufferToTexturePayload>();
                auto* src = Find(ResourceKind::Buffer, c.buffer.value);
                auto* dst = Find(ResourceKind::Texture, c.texture.value);
                u32 bytes = GetFormatInfo(dst->desc.format).bytesPerBlock;
                if (inPass || dst->external || IsDepthFormat(dst->desc.format) || !bytes || c.bytesPerRow % bytes ||
                    c.bufferOffset % bytes) {
                    return bad();
                }
                auto r = Use(cmd, *src, kTransferRead);
                if (r.IsErr()) {
                    return r;
                }
                r = Use(cmd, *dst, kTransferWrite);
                if (r.IsErr()) {
                    return r;
                }
                VkBufferImageCopy copy{};
                copy.bufferOffset = c.bufferOffset;
                copy.bufferRowLength = c.bytesPerRow / bytes;
                copy.bufferImageHeight = c.rowsPerImage;
                copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, c.mipLevel, c.arrayLayer, 1};
                copy.imageOffset = {i32(c.origin.x), i32(c.origin.y), i32(c.origin.z)};
                copy.imageExtent = {c.extent.width, c.extent.height, c.extent.depth};
                vkCmdCopyBufferToImage(cmd, src->buffer, dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
                if (!dst->nextValid && c.origin.x == 0 && c.origin.z == 0 && c.extent.width == dst->desc.extent.width &&
                    c.extent.depth == dst->desc.extent.depth && c.origin.y <= dst->nextUploadedRows) {
                    const u32 coveredEnd = c.origin.y + c.extent.height;
                    if (coveredEnd > dst->nextUploadedRows) {
                        dst->nextUploadedRows = coveredEnd;
                    }
                    if (dst->nextUploadedRows >= dst->desc.extent.height) {
                        dst->nextValid = true;
                    }
                }
                break;
            }
            default:
                return bad();
        }
    }
    if (inPass || reader.Index() != commands.CommandCount()) {
        return Fail("unclosed or truncated stream", ErrorCode::InvalidState, reader.Index() + 1);
    }
    if (current.valid) {
        return Use(cmd, *Find(ResourceKind::Texture, current.texture.value),
                   {PipelineStage::None, AccessFlags::None, ResourceLayout::Present});
    }
    return Ok();
}

Result<void> VulkanDevice::Impl::Begin(VkCommandBuffer& cmd) {
    Frame& frame = frames[slot];
    auto r = Wait(frame.submitted);
    if (r.IsErr()) {
        return r;
    }
    cmd = frame.cmd;
    r = Status(vkResetCommandBuffer(cmd, 0), "reset command buffer");
    if (r.IsErr()) {
        return r;
    }
    for (auto& o : objects) {
        if (o.raw) {
            o.next = o.state;
            o.nextValid = o.valid;
            o.nextUploadedRows = o.uploadedRows;
        }
    }
    auto begin = Info<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    return Status(vkBeginCommandBuffer(cmd, &begin), "begin commands");
}
Result<void> VulkanDevice::Impl::Send(VkCommandBuffer cmd, u64 value, bool present) {
    auto r = Status(vkEndCommandBuffer(cmd), "end commands");
    if (r.IsErr()) {
        return r;
    }
    auto submit = Info<VkSubmitInfo2>(VK_STRUCTURE_TYPE_SUBMIT_INFO_2);
    auto command = Info<VkCommandBufferSubmitInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO);
    command.commandBuffer = cmd;
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos = &command;
    auto wait = Info<VkSemaphoreSubmitInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
    wait.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSemaphoreSubmitInfo signals[] = {wait, wait};
    signals[0].semaphore = timeline;
    signals[0].value = value;
    if (present) {
        wait.semaphore = frames[slot].acquired;
        submit.waitSemaphoreInfoCount = 1;
        submit.pWaitSemaphoreInfos = &wait;
        signals[1].semaphore = chain.ready[current.imageIndex];
    }
    submit.signalSemaphoreInfoCount = present ? 2 : 1;
    submit.pSignalSemaphoreInfos = signals;
    r = Status(vkQueueSubmit2(queue, 1, &submit, VK_NULL_HANDLE), "queue submit");
    if (r.IsErr()) {
        return r;
    }
    if (present) {
        presentValue = value;
    }
    frames[slot].submitted = value;
    slot = (slot + 1) % kFrames;
    for (auto& o : objects) {
        if (o.raw) {
            o.state = o.next;
            o.valid = o.nextValid;
            o.uploadedRows = o.nextUploadedRows;
        }
    }
    return Ok();
}
Result<SubmissionToken> VulkanDevice::Submit(const CommandBuffer& commands) {
    if (m_impl && m_impl->presentValue) {
        return Fail<SubmissionToken>("present previous frame");
    }
    // Validate the entire stream, transitive dependencies and token capacity
    // before touching any VkCommandBuffer; publish only after vkQueueSubmit2.
    SubmissionToken candidate{};
    const Result<void> prepared = PrepareSubmission(commands, candidate);
    if (prepared.IsErr()) {
        return Result<SubmissionToken>::Failure(prepared.GetError());
    }
    auto& p = *m_impl;
    VkCommandBuffer cmd{};
    auto r = p.Begin(cmd);
    const bool negative = p.omitDependency;
    if (r.IsOk()) {
        r = p.Record(cmd, commands);
    }
    if (negative) {
        return Fail<SubmissionToken>("negative recording discarded");
    }
    if (r.IsOk()) {
        r = p.Send(cmd, candidate.value, p.current.valid);
    }
    if (r.IsErr()) {
        return Result<SubmissionToken>::Failure(r.GetError());
    }
    return Result<SubmissionToken>::Success(PublishSubmission(commands, candidate));
}
void VulkanDevice::Poll() noexcept {
    if (!m_initialized || IsLost()) {
        return;
    }
    u64 value = 0;
    if (m_impl->Status(vkGetSemaphoreCounterValue(m_impl->device, m_impl->timeline, &value), "poll timeline").IsOk()) {
        SetCompletedSubmissionValue(value);
        CollectGarbage();
    }
}
Result<void> VulkanDevice::WaitIdle() {
    auto r = EnsureOperational();
    if (r.IsErr()) {
        return r;
    }
    r = m_impl->Wait(m_lastSubmittedValue);
    if (r.IsErr()) {
        return r;
    }
    r = m_impl->WaitPresents();
    if (r.IsOk()) {
        CollectGarbage();
    }
    return r;
}
Result<void> VulkanDevice::Readback(TextureHandle source, Span<u8> bytes) {
    auto r = EnsureOperational();
    if (r.IsErr()) {
        return r;
    }
    Impl& p = *m_impl;
    auto* src = p.Find(ResourceKind::Texture, source.value);
    if (!src || GetTextureDesc(source).IsErr() || !src->valid || src->desc.format != Format::RGBA8Unorm ||
        !HasUsage(src->desc.usage, TextureUsage::CopySrc) || p.current.valid || !bytes.Data() ||
        m_lastSubmittedValue == UINT64_MAX) {
        return Fail("invalid readback source");
    }
    auto extent = src->desc.extent;
    u64 size = u64(extent.width) * extent.height * 4;
    if (bytes.Size() != size) {
        return Fail("invalid readback size");
    }
    BufferDesc d{};
    d.size = size;
    d.usage = BufferUsage::MapRead | BufferUsage::CopyDst;
    d.memory = MemoryType::GPUToCPU;
    auto buffer = CreateBuffer(d);
    if (buffer.IsErr()) {
        return Result<void>::Failure(buffer.GetError());
    }
    auto* dst = p.Find(ResourceKind::Buffer, buffer.Value().value);
    VkCommandBuffer cmd{};
    r = p.Begin(cmd);
    if (r.IsOk()) {
        r = p.Use(cmd, *src, kTransferRead);
    }
    if (r.IsOk()) {
        VkBufferImageCopy copy{};
        copy.imageExtent = {extent.width, extent.height, 1};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        vkCmdCopyImageToBuffer(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst->buffer, 1, &copy);
        dst->next = kTransferWrite;
        r = p.Use(cmd, *dst, {PipelineStage::Host, AccessFlags::MemoryRead, ResourceLayout::General});
    }
    if (r.IsOk()) {
        r = p.Send(cmd, m_lastSubmittedValue + 1, false);
    }
    if (r.IsOk()) {
        m_lastSubmittedToken = {++m_lastSubmittedValue, m_epoch};
        r = p.Wait(m_lastSubmittedValue);
    }
    if (r.IsOk()) {
        r = p.Status(vmaInvalidateAllocation(p.allocator, dst->allocation, 0, VK_WHOLE_SIZE), "invalidate readback");
    }
    if (r.IsOk()) {
        VmaAllocationInfo a{};
        vmaGetAllocationInfo(p.allocator, dst->allocation, &a);
        memcpy(bytes.Data(), a.pMappedData, size);
    }
    auto released = DestroyBuffer(buffer.Value());
    return r.IsErr() ? r : released;
}
} // namespace nova::rhi
