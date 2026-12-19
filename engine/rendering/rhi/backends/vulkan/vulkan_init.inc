// Included in nova::rhi after VulkanDevice::Impl. Android admission follows ADR-0028.
Result<void> VulkanDevice::Impl::Init(void* window, bool validation) {
#if !defined(__ANDROID__)
    (void)window;
    (void)validation;
    return Fail("Vulkan surface requires Android ANativeWindow (ADR-0028)", ErrorCode::UnsupportedPlatform);
#else
    using namespace vulkan;
    static_assert(kVersion11 == VK_API_VERSION_1_1 && kVersion13 == VK_API_VERSION_1_3);
    Startup& startup = log.startup;
    startup = {};
    auto getVersion = Proc<PFN_vkEnumerateInstanceVersion>(VK_NULL_HANDLE, "vkEnumerateInstanceVersion");
    startup.loaderVersion = VK_API_VERSION_1_0;
    if (!getVersion || getVersion(&startup.loaderVersion) != VK_SUCCESS ||
        !AtLeast(startup.loaderVersion, kVersion11)) {
        startup.missingInstance = Loader11;
        return Fail("Android requires Vulkan loader 1.1 or newer", ErrorCode::UnsupportedPlatform);
    }
    startup.stage = Stage::Instance;
    const char* layer = "VK_LAYER_KHRONOS_validation";
    const char* extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME,
                                VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME,
                                VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME, VK_EXT_DEBUG_UTILS_EXTENSION_NAME,
                                VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME};
    constexpr u32 bits[] = {Surface, AndroidSurface, SurfaceCapabilities2, SurfaceMaintenance, DebugUtils, SyncValidation};
    const u32 extensionCount = validation ? 6u : 4u;
    Array<VkExtensionProperties> props(owner.m_allocator);
    u32 n = 0;
    if (vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr) != VK_SUCCESS) {
        return Fail("instance extension count");
    }
    if (!PrepareList(props, n)) {
        return Fail("instance extension storage", ErrorCode::OutOfMemory);
    }
    if (vkEnumerateInstanceExtensionProperties(nullptr, &n, props.Data()) != VK_SUCCESS) {
        return Fail("instance extension list");
    }
    u32 available = 0;
    for (u32 i = 0; i < extensionCount; ++i) {
        if (Supports(props.Data(), n, extensions[i])) {
            available |= bits[i];
        }
    }
    if (validation) {
        startup.stage = Stage::Validation;
        Array<VkLayerProperties> layers(owner.m_allocator);
        if (vkEnumerateInstanceLayerProperties(&n, nullptr) != VK_SUCCESS) {
            return Fail("instance layer count");
        }
        if (!PrepareList(layers, n)) {
            return Fail("validation layer storage", ErrorCode::OutOfMemory);
        }
        if (vkEnumerateInstanceLayerProperties(&n, layers.Data()) != VK_SUCCESS) {
            return Fail("instance layer list");
        }
        for (u32 i = 0; i < n; ++i) {
            if (!strcmp(layers.Data()[i].layerName, layer)) {
                available |= ValidationLayer;
                break;
            }
        }
        if (available & ValidationLayer) {
            if (vkEnumerateInstanceExtensionProperties(layer, &n, nullptr) != VK_SUCCESS) {
                return Fail("validation extension count");
            }
            if (!PrepareList(props, n)) {
                return Fail("validation extension storage", ErrorCode::OutOfMemory);
            }
            if (vkEnumerateInstanceExtensionProperties(layer, &n, props.Data()) != VK_SUCCESS) {
                return Fail("validation extension list");
            }
            for (u32 i = 4; i < extensionCount; ++i) {
                if (Supports(props.Data(), n, extensions[i])) {
                    available |= bits[i];
                }
            }
        }
    }
    startup.CheckInstance(available, validation);
    if (startup.stage == Stage::Validation && (startup.missingInstance & ValidationLayer)) {
        return Fail(layer, ErrorCode::MissingDependency);
    }
    for (u32 i = 0; i < extensionCount; ++i) {
        if (startup.missingInstance & bits[i]) {
            return Fail(extensions[i], ErrorCode::UnsupportedPlatform);
        }
    }
    startup.stage = Stage::Instance;
    auto app = Info<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
    app.apiVersion = startup.instanceVersion;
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
    const char* enabledExtensions[6]{};
    const u32 instanceMask = kInstance | (validation ? kValidation : 0u) |
                             (startup.instanceVersion == kVersion13 ? kEnhancedInstance : 0u);
    for (u32 i = 0; i < extensionCount; ++i) {
        if (instanceMask & bits[i]) {
            enabledExtensions[ci.enabledExtensionCount++] = extensions[i];
        }
    }
    ci.ppEnabledExtensionNames = enabledExtensions;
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
        startup.stage = Stage::Validation;
        auto create = Proc<PFN_vkCreateDebugUtilsMessengerEXT>(instance, "vkCreateDebugUtilsMessengerEXT");
        if (!create || !Proc<PFN_vkDestroyDebugUtilsMessengerEXT>(instance, "vkDestroyDebugUtilsMessengerEXT") ||
            create(instance, &debugInfo, nullptr, &debug) != VK_SUCCESS) {
            return Fail("debug messenger");
        }
    }
    startup.stage = Stage::Surface;
    auto ai = Info<VkAndroidSurfaceCreateInfoKHR>(VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR);
    ai.window = static_cast<ANativeWindow*>(window);
    r = Status(vkCreateAndroidSurfaceKHR(instance, &ai, nullptr, &nativeSurface), "Android surface");
    if (r.IsErr()) {
        return r;
    }
    startup.stage = Stage::Adapters;
    PFN_vkGetPhysicalDeviceFeatures2 getFeatures = nullptr;
    if (startup.instanceVersion == kVersion13) {
        getFeatures = Proc<PFN_vkGetPhysicalDeviceFeatures2>(instance, "vkGetPhysicalDeviceFeatures2");
    }
    VkPhysicalDevice devices[Startup::kMaxAdapters]{};
    r = Status(vkEnumeratePhysicalDevices(instance, &startup.adapterCount, nullptr), "physical device count");
    if (r.IsErr()) {
        return r;
    }
    if (startup.adapterCount > Startup::kMaxAdapters) {
        return Fail("Vulkan adapter diagnostics capacity", ErrorCode::OutOfCapacity);
    }
    if (startup.adapterCount) {
        r = Status(vkEnumeratePhysicalDevices(instance, &startup.adapterCount, devices), "physical devices");
        if (r.IsErr()) {
            return r;
        }
    }
    const char* required[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME};
    Array<VkQueueFamilyProperties> families(owner.m_allocator);
    Array<VkSurfaceFormatKHR> formats(owner.m_allocator);
    for (u32 i = 0; i < startup.adapterCount; ++i) {
        const VkPhysicalDevice candidate = devices[i];
        VkPhysicalDeviceProperties info{};
        vkGetPhysicalDeviceProperties(candidate, &info);
        Adapter adapter{};
        adapter.apiVersion = info.apiVersion;
        adapter.vendorId = info.vendorID;
        adapter.deviceId = info.deviceID;
        adapter.driverVersion = info.driverVersion;
        if (!AtLeast(info.apiVersion, kVersion11)) {
            startup.Record(adapter);
            continue;
        }
        r = Status(vkEnumerateDeviceExtensionProperties(candidate, nullptr, &n, nullptr), "device extension count");
        if (r.IsErr()) {
            return r;
        }
        if (!PrepareList(props, n)) {
            return Fail("device extension storage", ErrorCode::OutOfMemory);
        }
        r = Status(vkEnumerateDeviceExtensionProperties(candidate, nullptr, &n, props.Data()), "device extensions");
        if (r.IsErr()) {
            return r;
        }
        if (Supports(props.Data(), n, required[0])) {
            adapter.available |= vulkan::Swapchain;
        }
        if (Supports(props.Data(), n, required[1])) {
            adapter.available |= SwapchainMaintenance;
        }
        // Query the feature chain only when both API versions and its
        // extension dependencies permit the complete enhanced path.
        if (getFeatures && AtLeast(info.apiVersion, kVersion13) &&
            (adapter.available & vulkan::Swapchain) && (adapter.available & SwapchainMaintenance)) {
            auto features = Info<VkPhysicalDeviceFeatures2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
            auto f13 = Info<VkPhysicalDeviceVulkan13Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
            auto f12 = Info<VkPhysicalDeviceVulkan12Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
            auto maintenance = Info<VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT>(
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT);
            features.pNext = &f13;
            f13.pNext = &f12;
            f12.pNext = &maintenance;
            getFeatures(candidate, &features);
            if (f13.dynamicRendering) {
                adapter.available |= DynamicRendering;
            }
            if (f13.synchronization2) {
                adapter.available |= Synchronization2;
            }
            if (f12.timelineSemaphore) {
                adapter.available |= Timeline;
            }
            if (maintenance.swapchainMaintenance1) {
                adapter.available |= PresentFences;
            }
        }
        auto hasFormat = [candidate](VkFormat format, VkFormatFeatureFlags requiredFlags) {
            VkFormatProperties properties{};
            vkGetPhysicalDeviceFormatProperties(candidate, format, &properties);
            return (properties.optimalTilingFeatures & requiredFlags) == requiredFlags;
        };
        if (hasFormat(VK_FORMAT_D32_SFLOAT, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
            adapter.available |= Depth32;
        }
        adapter.supportsDepth24Stencil8 = hasFormat(
            VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
        constexpr VkFormatFeatureFlags sampledUpload =
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        if (hasFormat(VK_FORMAT_R8_UNORM, sampledUpload)) {
            adapter.available |= R8;
        }
        if (hasFormat(VK_FORMAT_R8G8B8A8_UNORM, sampledUpload | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
                      VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT)) {
            adapter.available |= Rgba8;
        }
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &n, nullptr);
        if (!PrepareList(families, n)) {
            return Fail("queue family storage", ErrorCode::OutOfMemory);
        }
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &n, families.Data());
        for (u32 j = 0; j < n; ++j) {
            VkBool32 canPresent = VK_FALSE;
            r = Status(vkGetPhysicalDeviceSurfaceSupportKHR(candidate, j, nativeSurface, &canPresent), "queue present");
            if (r.IsErr()) {
                return r;
            }
            const auto& q = families.Data()[j];
            bool graphics = q.queueCount && (q.queueFlags & VK_QUEUE_GRAPHICS_BIT);
            adapter.ObserveQueue(j, graphics, canPresent == VK_TRUE);
            if (!graphics || !canPresent) {
                ++log.rejectedFamilies;
            }
        }
        if ((adapter.available & GraphicsPresent) && (adapter.available & vulkan::Swapchain)) {
            VkSurfaceCapabilitiesKHR caps{};
            r = Status(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(candidate, nativeSurface, &caps),
                       "startup surface capabilities");
            if (r.IsErr()) {
                return r;
            }
            r = Status(vkGetPhysicalDeviceSurfaceFormatsKHR(candidate, nativeSurface, &n, nullptr),
                       "startup surface format count");
            if (r.IsErr()) {
                return r;
            }
            if (!PrepareList(formats, n)) {
                return Fail("startup surface format storage", ErrorCode::OutOfMemory);
            }
            r = Status(vkGetPhysicalDeviceSurfaceFormatsKHR(candidate, nativeSurface, &n, formats.Data()),
                       "startup surface formats");
            if (r.IsErr()) {
                return r;
            }
            // The Android game requests RGBA8Unorm. Presentation does not
            // depend on swapchain transfer support or optional mailbox mode.
            for (u32 j = 0; j < n; ++j) {
                const auto& format = formats.Data()[j];
                if ((caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) &&
                    format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR &&
                    format.format == VK_FORMAT_R8G8B8A8_UNORM) {
                    adapter.available |= SurfaceColor;
                    break;
                }
            }
        }
        startup.Record(adapter);
        if (startup.selected == i) {
            gpu = candidate;
            family = adapter.family;
            log.atom = info.limits.nonCoherentAtomSize;
            memcpy(log.adapter, info.deviceName, sizeof(log.adapter));
            owner.m_caps.limits.maxTextureDimension2D = info.limits.maxImageDimension2D;
            owner.m_caps.limits.maxVertexBuffers = info.limits.maxVertexInputBindings > 8u ? 8u : info.limits.maxVertexInputBindings;
            owner.m_caps.limits.maxVertexAttributes = info.limits.maxVertexInputAttributes;
            owner.m_caps.limits.maxVertexBufferStride = info.limits.maxVertexInputBindingStride;
            owner.m_caps.limits.maxVertexBufferOffset = 0xFFFFFFFFull;
            owner.m_caps.limits.maxVertexTextureImageUnits = info.limits.maxPerStageDescriptorSampledImages;
            owner.m_caps.limits.maxFragmentTextureImageUnits = info.limits.maxPerStageDescriptorSampledImages;
            owner.m_caps.limits.maxCombinedTextureImageUnits = info.limits.maxDescriptorSetSampledImages;
            owner.m_caps.limits.hasPerStageTextureUnitLimits = true;
            owner.m_caps.limits.maxSampledTexturesPerShaderStage = info.limits.maxPerStageDescriptorSampledImages;
            owner.m_caps.limits.readbackRowAlignment =
                    info.limits.optimalBufferCopyRowPitchAlignment > 0u
                            ? static_cast<u32>(info.limits.optimalBufferCopyRowPitchAlignment)
                            : 1u;
            owner.m_caps.limits.readbackOffsetAlignment =
                    info.limits.optimalBufferCopyOffsetAlignment > 0u
                            ? static_cast<u32>(info.limits.optimalBufferCopyOffsetAlignment)
                            : 1u;
            owner.m_caps.limits.supportsIntegerVertexAttributes = true;
            owner.m_caps.limits.supportsInstancedStepRate = true;
            owner.m_caps.limits.supportsVertexBufferOffset = true;
            owner.m_caps.limits.supportsAsyncReadback = true;
            owner.m_caps.limits.supportsDrawIndexedIndirect = false;
            owner.m_caps.limits.isLiveHardwareReport = true;
        }
    }
    if (!startup.CanCreateDevice()) {
        return Fail("no eligible Android Vulkan 1.1+ device; inspect startup.adapters", ErrorCode::UnsupportedPlatform);
    }
    enhanced = startup.enhanced;
    startup.stage = Stage::LogicalDevice;
    auto maintenance = Info<VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT);
    maintenance.swapchainMaintenance1 = VK_TRUE;
    auto f12 = Info<VkPhysicalDeviceVulkan12Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    auto f13 = Info<VkPhysicalDeviceVulkan13Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
    f13.dynamicRendering = f13.synchronization2 = f12.timelineSemaphore = VK_TRUE;
    f13.pNext = &f12;
    f12.pNext = &maintenance;
    float priority = 1;
    auto qc = Info<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
    qc.queueFamilyIndex = family;
    qc.queueCount = 1;
    qc.pQueuePriorities = &priority;
    auto dc = Info<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
    dc.pNext = enhanced ? &f13 : nullptr;
    dc.pQueueCreateInfos = &qc;
    dc.queueCreateInfoCount = 1;
    dc.enabledExtensionCount = enhanced ? 2u : 1u;
    dc.ppEnabledExtensionNames = required;
    r = Status(vkCreateDevice(gpu, &dc, nullptr, &device), "create logical device");
    if (r.IsErr()) {
        return r;
    }
    vkGetDeviceQueue(device, family, 0, &queue);
    startup.stage = Stage::Dispatch;
    if (enhanced) {
        beginRendering = ConvertProc<PFN_vkCmdBeginRendering>(vkGetDeviceProcAddr(device, "vkCmdBeginRendering"));
        endRendering = ConvertProc<PFN_vkCmdEndRendering>(vkGetDeviceProcAddr(device, "vkCmdEndRendering"));
        pipelineBarrier2 = ConvertProc<PFN_vkCmdPipelineBarrier2>(vkGetDeviceProcAddr(device, "vkCmdPipelineBarrier2"));
        queueSubmit2 = ConvertProc<PFN_vkQueueSubmit2>(vkGetDeviceProcAddr(device, "vkQueueSubmit2"));
        waitSemaphores = ConvertProc<PFN_vkWaitSemaphores>(vkGetDeviceProcAddr(device, "vkWaitSemaphores"));
        semaphoreValue = ConvertProc<PFN_vkGetSemaphoreCounterValue>(vkGetDeviceProcAddr(device, "vkGetSemaphoreCounterValue"));
        if (!beginRendering || !endRendering || !pipelineBarrier2 || !queueSubmit2 || !waitSemaphores || !semaphoreValue) {
            return Fail("incomplete Vulkan 1.3 device dispatch", ErrorCode::MissingDependency);
        }
    }
    startup.stage = Stage::Allocator;
    VmaVulkanFunctions funcs{};
    funcs.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    funcs.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
    VmaAllocatorCreateInfo ac{};
    ac.pVulkanFunctions = &funcs;
    ac.instance = instance;
    ac.device = device;
    ac.physicalDevice = gpu;
    ac.vulkanApiVersion = startup.enabledVersion;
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
        if (!enhanced) {
            // submitted == 0 means unused. Only successful submissions may be waited on.
            auto fenceInfo = Info<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
            r = Status(vkCreateFence(device, &fenceInfo, nullptr, &frame.fence), "frame submission fence");
            if (r.IsErr()) {
                return r;
            }
        }
        r = Status(vkCreateSemaphore(device, &sem, nullptr, &frame.acquired), "acquire semaphore");
        if (r.IsErr()) {
            return r;
        }
    }
    if (enhanced) {
        auto type = Info<VkSemaphoreTypeCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO);
        type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        sem.pNext = &type;
        r = Status(vkCreateSemaphore(device, &sem, nullptr, &timeline), "timeline");
        if (r.IsErr()) {
            return r;
        }
    }
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, capacity * kBindings},
                                    {VK_DESCRIPTOR_TYPE_SAMPLER, capacity * kBindings},
                                    {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, capacity * kBindings}};
    auto dp = Info<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    dp.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    dp.maxSets = capacity;
    dp.poolSizeCount = 3;
    dp.pPoolSizes = sizes;
    r = Status(vkCreateDescriptorPool(device, &dp, nullptr, &pool), "descriptor pool");
    if (r.IsOk()) {
        startup.stage = Stage::Ready;
    }
    return r;
#endif
}
