// Vulkan 1.1 Compute Pipeline, Dispatch, Barrier, Readback & TD-021 Live Buffer Sync Engine.
// Included inside nova::rhi by vulkan_device.cpp. Zero STL (ADR-0012), Vulkan 1.0/1.1 core only.

namespace vulkan_compute {

constexpr u32 kMaxComputeBuffers = 32u;
constexpr u32 kMaxComputePipelines = 16u;
constexpr u32 kMaxComputeBindings = 16u;
constexpr u32 kMaxComputeFrames = 2u;

struct DeviceInfo {
    u32 apiVersion = 0;
    u32 driverVersion = 0;
    u32 vendorId = 0;
    u32 deviceId = 0;
    u32 computeQueueFamily = UINT32_MAX;
    u64 nonCoherentAtomSize = 1;
    u32 maxWorkGroupCountX = 0;
    u32 maxWorkGroupInvocations = 0;
    u32 maxSharedMemoryBytes = 0;
    u32 timestampValidBits = 0;
    float timestampPeriodNs = 0.0f;
    char deviceName[256]{};
};

struct BindingSpec {
    u32 binding = 0;
    u32 isUniform = 0; // 0 = storage buffer, 1 = uniform buffer
};

struct BufferBindArg {
    u32 binding = 0;
    u32 bufferId = 0; // 1-based
    u64 offset = 0;
    u64 size = 0; // 0 = whole remaining buffer
    u32 isWrite = 0;
    u32 isUniform = 0;
};

struct DispatchStep {
    u32 pipelineId = 0; // 1-based
    u32 groupCountX = 1;
    u32 groupCountY = 1;
    u32 groupCountZ = 1;
    u32 bindingCount = 0;
    const BufferBindArg* bindings = nullptr;
};

struct WriteSyncMetrics {
    u64 waitNs = 0;
    u64 requiredSubmit = 0;
    u32 didBlockingWait = 0;
    u32 polledCompleted = 0;
    u64 flushOffset = 0;
    u64 flushBytes = 0;
};

struct ComputeBuffer {
    bool used = false;
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    void* mapped = nullptr;
    u64 size = 0;
    u64 allocSize = 0;
    bool coherent = false;
    u64 overflowSubmit = 0;
    bool overflowWrite = false;
};

struct ComputePipeline {
    bool used = false;
    VkShaderModule shader{};
    VkDescriptorSetLayout setLayout{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
};

struct ComputeFrame {
    VkCommandBuffer cmd{};
    VkFence fence{};
    VkDescriptorSet sets[16]{};
    u32 setCount = 0;
    u64 submitted = 0;
    bool hasTimestamps = false;
};

struct Context {
    VkInstance instance{};
    VkPhysicalDevice gpu{};
    VkDevice device{};
    VkQueue queue{};
    VkCommandPool commandPool{};
    VkDescriptorPool descriptorPool{};
    VkQueryPool queryPool{};
    DeviceInfo info{};
    ComputeFrame frames[kMaxComputeFrames]{};
    u32 slot = 0;
    u64 lastSubmittedValue = 0;
    u64 completedValue = 0;
    u64 lastGpuDurationNs = 0;
    ComputeBuffer buffers[kMaxComputeBuffers]{};
    ComputePipeline pipelines[kMaxComputePipelines]{};
    BufferSyncTracker bufferSync{};
};

[[nodiscard]] u64 MonotonicNowNs() noexcept {
    struct timespec ts {};
#if defined(CLOCK_MONOTONIC)
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return static_cast<u64>(ts.tv_sec) * 1000000000ull + static_cast<u64>(ts.tv_nsec);
    }
#endif
    return 0u;
}

[[nodiscard]] u32 FindMemoryType(VkPhysicalDevice gpu, u32 typeBits, VkMemoryPropertyFlags required,
                                 VkMemoryPropertyFlags preferred, bool& outCoherent) noexcept {
    VkPhysicalDeviceMemoryProperties props{};
    vkGetPhysicalDeviceMemoryProperties(gpu, &props);
    u32 fallback = UINT32_MAX;
    bool fallbackCoherent = false;
    for (u32 i = 0; i < props.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) == 0u) {
            continue;
        }
        const VkMemoryPropertyFlags flags = props.memoryTypes[i].propertyFlags;
        if ((flags & required) != required) {
            continue;
        }
        const bool isCoherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0u;
        if ((flags & preferred) == preferred) {
            outCoherent = isCoherent;
            return i;
        }
        if (fallback == UINT32_MAX) {
            fallback = i;
            fallbackCoherent = isCoherent;
        }
    }
    outCoherent = fallbackCoherent;
    return fallback;
}

void PruneSync(Context& ctx) noexcept {
    ctx.bufferSync.Prune(ctx.completedValue);
    for (u32 i = 0; i < kMaxComputeBuffers; ++i) {
        if (ctx.buffers[i].used && ctx.buffers[i].overflowSubmit &&
            ctx.buffers[i].overflowSubmit <= ctx.completedValue) {
            ctx.buffers[i].overflowSubmit = 0;
            ctx.buffers[i].overflowWrite = false;
        }
    }
}

void ReleaseFrameDescriptors(Context& ctx, ComputeFrame& frame) noexcept {
    if (frame.setCount > 0u) {
        (void)vkFreeDescriptorSets(ctx.device, ctx.descriptorPool, frame.setCount, frame.sets);
        for (u32 i = 0; i < frame.setCount; ++i) {
            frame.sets[i] = VK_NULL_HANDLE;
        }
        frame.setCount = 0;
    }
}

void ReadFrameTimestamps(Context& ctx, ComputeFrame& frame, u32 frameIdx) noexcept {
    if (!ctx.queryPool || !frame.hasTimestamps || ctx.info.timestampValidBits == 0u) {
        return;
    }
    u64 samples[2]{};
    const VkResult qr = vkGetQueryPoolResults(ctx.device, ctx.queryPool, frameIdx * 2u, 2u, sizeof(samples), samples,
                                              sizeof(u64), VK_QUERY_RESULT_64_BIT);
    if (qr == VK_SUCCESS && samples[1] >= samples[0]) {
        const double delta = static_cast<double>(samples[1] - samples[0]) * static_cast<double>(ctx.info.timestampPeriodNs);
        ctx.lastGpuDurationNs = static_cast<u64>(delta);
    }
    frame.hasTimestamps = false;
}

void CompleteUpTo(Context& ctx, u64 value) noexcept {
    for (u32 i = 0; i < kMaxComputeFrames; ++i) {
        ComputeFrame& f = ctx.frames[i];
        if (f.submitted && f.submitted <= value) {
            ReadFrameTimestamps(ctx, f, i);
            ReleaseFrameDescriptors(ctx, f);
            f.submitted = 0;
        }
    }
    if (value > ctx.completedValue) {
        ctx.completedValue = value;
    }
    PruneSync(ctx);
}

void PollCompleted(Context& ctx) noexcept {
    u64 done = ctx.completedValue;
    for (u32 i = 0; i < kMaxComputeFrames; ++i) {
        const ComputeFrame& f = ctx.frames[i];
        if (f.submitted > done) {
            if (vkGetFenceStatus(ctx.device, f.fence) == VK_SUCCESS) {
                done = f.submitted;
            }
        }
    }
    if (done > ctx.completedValue) {
        CompleteUpTo(ctx, done);
    }
}

bool WaitValue(Context& ctx, u64 value) noexcept {
    if (value <= ctx.completedValue) {
        return true;
    }
    if (value > ctx.lastSubmittedValue) {
        return false;
    }
    VkFence fences[kMaxComputeFrames]{};
    u32 fenceCount = 0u;
    for (u32 i = 0; i < kMaxComputeFrames; ++i) {
        if (ctx.frames[i].submitted > ctx.completedValue && ctx.frames[i].submitted <= value) {
            fences[fenceCount++] = ctx.frames[i].fence;
        }
    }
    if (fenceCount == 0u) {
        return false;
    }
    const VkResult wr = vkWaitForFences(ctx.device, fenceCount, fences, VK_TRUE, kTimeout);
    if (wr != VK_SUCCESS) {
        return false;
    }
    CompleteUpTo(ctx, value);
    return true;
}

void DestroyContext(Context* ctx) noexcept {
    if (!ctx) {
        return;
    }
    if (ctx->device) {
        (void)vkDeviceWaitIdle(ctx->device);
        for (u32 i = 0; i < kMaxComputeFrames; ++i) {
            ReleaseFrameDescriptors(*ctx, ctx->frames[i]);
            if (ctx->frames[i].fence) {
                vkDestroyFence(ctx->device, ctx->frames[i].fence, nullptr);
            }
        }
        for (u32 i = 0; i < kMaxComputePipelines; ++i) {
            ComputePipeline& p = ctx->pipelines[i];
            if (!p.used) {
                continue;
            }
            if (p.pipeline) {
                vkDestroyPipeline(ctx->device, p.pipeline, nullptr);
            }
            if (p.layout) {
                vkDestroyPipelineLayout(ctx->device, p.layout, nullptr);
            }
            if (p.setLayout) {
                vkDestroyDescriptorSetLayout(ctx->device, p.setLayout, nullptr);
            }
            if (p.shader) {
                vkDestroyShaderModule(ctx->device, p.shader, nullptr);
            }
        }
        for (u32 i = 0; i < kMaxComputeBuffers; ++i) {
            ComputeBuffer& b = ctx->buffers[i];
            if (!b.used) {
                continue;
            }
            if (b.mapped && b.memory) {
                vkUnmapMemory(ctx->device, b.memory);
            }
            if (b.buffer) {
                vkDestroyBuffer(ctx->device, b.buffer, nullptr);
            }
            if (b.memory) {
                vkFreeMemory(ctx->device, b.memory, nullptr);
            }
        }
        if (ctx->queryPool) {
            vkDestroyQueryPool(ctx->device, ctx->queryPool, nullptr);
        }
        if (ctx->descriptorPool) {
            vkDestroyDescriptorPool(ctx->device, ctx->descriptorPool, nullptr);
        }
        if (ctx->commandPool) {
            vkDestroyCommandPool(ctx->device, ctx->commandPool, nullptr);
        }
        vkDestroyDevice(ctx->device, nullptr);
    }
    if (ctx->instance) {
        vkDestroyInstance(ctx->instance, nullptr);
    }
    ctx->~Context();
    free(ctx);
}

Context* CreateContext(DeviceInfo* outInfo) noexcept {
    void* mem = malloc(sizeof(Context));
    if (!mem) {
        return nullptr;
    }
    Context* ctx = new (mem) Context{};

    auto app = Info<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
    app.pApplicationName = "NovaVulkanCompute";
    app.apiVersion = VK_API_VERSION_1_1;
    auto ici = Info<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
    ici.pApplicationInfo = &app;
    if (vkCreateInstance(&ici, nullptr, &ctx->instance) != VK_SUCCESS) {
        DestroyContext(ctx);
        return nullptr;
    }

    u32 gpuCount = 0;
    if (vkEnumeratePhysicalDevices(ctx->instance, &gpuCount, nullptr) != VK_SUCCESS || gpuCount == 0u) {
        DestroyContext(ctx);
        return nullptr;
    }
    VkPhysicalDevice gpus[16]{};
    if (gpuCount > 16u) {
        gpuCount = 16u;
    }
    if (vkEnumeratePhysicalDevices(ctx->instance, &gpuCount, gpus) != VK_SUCCESS) {
        DestroyContext(ctx);
        return nullptr;
    }

    for (u32 i = 0; i < gpuCount; ++i) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(gpus[i], &props);
        if (props.apiVersion < VK_API_VERSION_1_1) {
            continue;
        }
        u32 qCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(gpus[i], &qCount, nullptr);
        VkQueueFamilyProperties qProps[16]{};
        if (qCount > 16u) {
            qCount = 16u;
        }
        vkGetPhysicalDeviceQueueFamilyProperties(gpus[i], &qCount, qProps);
        u32 chosenQ = UINT32_MAX;
        for (u32 q = 0; q < qCount; ++q) {
            if (qProps[q].queueCount > 0u && (qProps[q].queueFlags & VK_QUEUE_COMPUTE_BIT)) {
                chosenQ = q;
                if (qProps[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
                    break;
                }
            }
        }
        if (chosenQ != UINT32_MAX) {
            ctx->gpu = gpus[i];
            ctx->info.apiVersion = props.apiVersion;
            ctx->info.driverVersion = props.driverVersion;
            ctx->info.vendorId = props.vendorID;
            ctx->info.deviceId = props.deviceID;
            ctx->info.computeQueueFamily = chosenQ;
            ctx->info.nonCoherentAtomSize = props.limits.nonCoherentAtomSize > 0u ? props.limits.nonCoherentAtomSize : 1u;
            ctx->info.maxWorkGroupCountX = props.limits.maxComputeWorkGroupCount[0];
            ctx->info.maxWorkGroupInvocations = props.limits.maxComputeWorkGroupInvocations;
            ctx->info.maxSharedMemoryBytes = props.limits.maxComputeSharedMemorySize;
            ctx->info.timestampValidBits = qProps[chosenQ].timestampValidBits;
            ctx->info.timestampPeriodNs = props.limits.timestampPeriod;
            memcpy(ctx->info.deviceName, props.deviceName, sizeof(ctx->info.deviceName));
            ctx->info.deviceName[sizeof(ctx->info.deviceName) - 1u] = '\0';
            break;
        }
    }
    if (!ctx->gpu) {
        DestroyContext(ctx);
        return nullptr;
    }

    float priority = 1.0f;
    auto qci = Info<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
    qci.queueFamilyIndex = ctx->info.computeQueueFamily;
    qci.queueCount = 1u;
    qci.pQueuePriorities = &priority;

    auto dci = Info<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
    dci.queueCreateInfoCount = 1u;
    dci.pQueueCreateInfos = &qci;
    if (vkCreateDevice(ctx->gpu, &dci, nullptr, &ctx->device) != VK_SUCCESS) {
        DestroyContext(ctx);
        return nullptr;
    }
    vkGetDeviceQueue(ctx->device, ctx->info.computeQueueFamily, 0u, &ctx->queue);

    auto cpci = Info<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = ctx->info.computeQueueFamily;
    if (vkCreateCommandPool(ctx->device, &cpci, nullptr, &ctx->commandPool) != VK_SUCCESS) {
        DestroyContext(ctx);
        return nullptr;
    }

    VkDescriptorPoolSize poolSizes[2] = {
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 512u},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 128u},
    };
    auto dpci = Info<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    dpci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    dpci.maxSets = 64u;
    dpci.poolSizeCount = 2u;
    dpci.pPoolSizes = poolSizes;
    if (vkCreateDescriptorPool(ctx->device, &dpci, nullptr, &ctx->descriptorPool) != VK_SUCCESS) {
        DestroyContext(ctx);
        return nullptr;
    }

    if (ctx->info.timestampValidBits > 0u) {
        auto qpci = Info<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);
        qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qpci.queryCount = kMaxComputeFrames * 2u;
        (void)vkCreateQueryPool(ctx->device, &qpci, nullptr, &ctx->queryPool);
    }

    auto cbai = Info<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    cbai.commandPool = ctx->commandPool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1u;
    auto fci = Info<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    for (u32 i = 0; i < kMaxComputeFrames; ++i) {
        if (vkAllocateCommandBuffers(ctx->device, &cbai, &ctx->frames[i].cmd) != VK_SUCCESS ||
            vkCreateFence(ctx->device, &fci, nullptr, &ctx->frames[i].fence) != VK_SUCCESS) {
            DestroyContext(ctx);
            return nullptr;
        }
    }

    if (outInfo) {
        *outInfo = ctx->info;
    }
    return ctx;
}

u32 CreateBuffer(Context* ctx, u64 sizeBytes) noexcept {
    if (!ctx || sizeBytes == 0u) {
        return 0u;
    }
    u32 idx = kMaxComputeBuffers;
    for (u32 i = 0; i < kMaxComputeBuffers; ++i) {
        if (!ctx->buffers[i].used) {
            idx = i;
            break;
        }
    }
    if (idx >= kMaxComputeBuffers) {
        return 0u;
    }
    ComputeBuffer& b = ctx->buffers[idx];
    b = ComputeBuffer{};

    auto bci = Info<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    bci.size = sizeBytes;
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(ctx->device, &bci, nullptr, &b.buffer) != VK_SUCCESS) {
        return 0u;
    }
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(ctx->device, b.buffer, &req);
    const u32 memIdx = FindMemoryType(
        ctx->gpu, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, b.coherent);
    if (memIdx == UINT32_MAX) {
        vkDestroyBuffer(ctx->device, b.buffer, nullptr);
        b = ComputeBuffer{};
        return 0u;
    }
    auto mai = Info<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memIdx;
    if (vkAllocateMemory(ctx->device, &mai, nullptr, &b.memory) != VK_SUCCESS ||
        vkBindBufferMemory(ctx->device, b.buffer, b.memory, 0u) != VK_SUCCESS ||
        vkMapMemory(ctx->device, b.memory, 0u, VK_WHOLE_SIZE, 0u, &b.mapped) != VK_SUCCESS) {
        if (b.memory) {
            vkFreeMemory(ctx->device, b.memory, nullptr);
        }
        vkDestroyBuffer(ctx->device, b.buffer, nullptr);
        b = ComputeBuffer{};
        return 0u;
    }
    b.size = sizeBytes;
    b.allocSize = req.size;
    b.used = true;
    return idx + 1u;
}

void DestroyBuffer(Context* ctx, u32 bufferId) noexcept {
    if (!ctx || bufferId == 0u || bufferId > kMaxComputeBuffers) {
        return;
    }
    ComputeBuffer& b = ctx->buffers[bufferId - 1u];
    if (!b.used) {
        return;
    }
    ctx->bufferSync.ForgetBuffer(static_cast<u64>(bufferId));
    if (b.mapped && b.memory) {
        vkUnmapMemory(ctx->device, b.memory);
    }
    if (b.buffer) {
        vkDestroyBuffer(ctx->device, b.buffer, nullptr);
    }
    if (b.memory) {
        vkFreeMemory(ctx->device, b.memory, nullptr);
    }
    b = ComputeBuffer{};
}

bool WriteBuffer(Context* ctx, u32 bufferId, u64 offset, const void* data, u64 sizeBytes,
                 bool usePerResourceSync, WriteSyncMetrics* outMetrics) noexcept {
    if (outMetrics) {
        *outMetrics = WriteSyncMetrics{};
    }
    if (!ctx || bufferId == 0u || bufferId > kMaxComputeBuffers || (!data && sizeBytes > 0u)) {
        return false;
    }
    ComputeBuffer& b = ctx->buffers[bufferId - 1u];
    if (!b.used || offset > b.size || sizeBytes > b.size - offset) {
        return false;
    }
    if (sizeBytes == 0u) {
        return true;
    }
    const u64 atom = ctx->info.nonCoherentAtomSize > 0u ? ctx->info.nonCoherentAtomSize : 1u;
    const ByteRange flushRange = AlignRangeToAtom(offset, sizeBytes, b.allocSize, atom);

    u64 required = 0u;
    if (usePerResourceSync) {
        const BufferWriteSyncQuery sync = ctx->bufferSync.QueryWrite(
            static_cast<u64>(bufferId), offset, sizeBytes, b.allocSize, atom, b.overflowSubmit, b.overflowWrite,
            ctx->completedValue);
        required = sync.requiredSubmit;
    } else {
        required = ctx->lastSubmittedValue;
    }

    const u64 t0 = MonotonicNowNs();
    u32 didWait = 0u;
    u32 polledDone = 0u;
    if (required > ctx->completedValue) {
        if (usePerResourceSync) {
            PollCompleted(*ctx);
            if (required <= ctx->completedValue) {
                polledDone = 1u;
            }
        }
        if (required > ctx->completedValue) {
            didWait = 1u;
            if (!WaitValue(*ctx, required)) {
                return false;
            }
        }
    }
    const u64 t1 = MonotonicNowNs();

    memcpy(static_cast<u8*>(b.mapped) + offset, data, static_cast<size_t>(sizeBytes));
    auto range = Info<VkMappedMemoryRange>(VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE);
    range.memory = b.memory;
    range.offset = flushRange.start;
    range.size = (flushRange.end >= b.allocSize) ? VK_WHOLE_SIZE : (flushRange.end - flushRange.start);
    if (vkFlushMappedMemoryRanges(ctx->device, 1u, &range) != VK_SUCCESS) {
        return false;
    }
    if (outMetrics) {
        outMetrics->waitNs = t1 >= t0 ? (t1 - t0) : 0u;
        outMetrics->requiredSubmit = required;
        outMetrics->didBlockingWait = didWait;
        outMetrics->polledCompleted = polledDone;
        outMetrics->flushOffset = flushRange.start;
        outMetrics->flushBytes = flushRange.end - flushRange.start;
    }
    return true;
}

bool ReadBuffer(Context* ctx, u32 bufferId, u64 offset, void* outData, u64 sizeBytes) noexcept {
    if (!ctx || bufferId == 0u || bufferId > kMaxComputeBuffers || (!outData && sizeBytes > 0u)) {
        return false;
    }
    ComputeBuffer& b = ctx->buffers[bufferId - 1u];
    if (!b.used || offset > b.size || sizeBytes > b.size - offset) {
        return false;
    }
    if (sizeBytes == 0u) {
        return true;
    }
    const u64 atom = ctx->info.nonCoherentAtomSize > 0u ? ctx->info.nonCoherentAtomSize : 1u;
    const ByteRange invRange = AlignRangeToAtom(offset, sizeBytes, b.allocSize, atom);
    const BufferWriteSyncQuery sync = ctx->bufferSync.QueryWrite(
        static_cast<u64>(bufferId), offset, sizeBytes, b.allocSize, atom, b.overflowSubmit, b.overflowWrite,
        ctx->completedValue);
    if (sync.requiredSubmit > ctx->completedValue) {
        if (!WaitValue(*ctx, sync.requiredSubmit)) {
            return false;
        }
    }
    auto range = Info<VkMappedMemoryRange>(VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE);
    range.memory = b.memory;
    range.offset = invRange.start;
    range.size = (invRange.end >= b.allocSize) ? VK_WHOLE_SIZE : (invRange.end - invRange.start);
    if (vkInvalidateMappedMemoryRanges(ctx->device, 1u, &range) != VK_SUCCESS) {
        return false;
    }
    memcpy(outData, static_cast<const u8*>(b.mapped) + offset, static_cast<size_t>(sizeBytes));
    return true;
}

u32 CreatePipeline(Context* ctx, const u32* spirvWords, u32 wordCount, const char* entryPoint,
                   const BindingSpec* bindings, u32 bindingCount) noexcept {
    if (!ctx || !spirvWords || wordCount < 5u || !entryPoint || !entryPoint[0] ||
        bindingCount > kMaxComputeBindings || (bindingCount > 0u && !bindings)) {
        return 0u;
    }
    if (spirvWords[0] != 0x07230203u || !PortableSpirv(spirvWords[1])) {
        return 0u;
    }
    u32 idx = kMaxComputePipelines;
    for (u32 i = 0; i < kMaxComputePipelines; ++i) {
        if (!ctx->pipelines[i].used) {
            idx = i;
            break;
        }
    }
    if (idx >= kMaxComputePipelines) {
        return 0u;
    }
    ComputePipeline& p = ctx->pipelines[idx];
    p = ComputePipeline{};

    auto smci = Info<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    smci.codeSize = static_cast<size_t>(wordCount) * sizeof(u32);
    smci.pCode = spirvWords;
    if (vkCreateShaderModule(ctx->device, &smci, nullptr, &p.shader) != VK_SUCCESS) {
        return 0u;
    }

    VkDescriptorSetLayoutBinding vkBindings[kMaxComputeBindings]{};
    for (u32 i = 0; i < bindingCount; ++i) {
        vkBindings[i].binding = bindings[i].binding;
        vkBindings[i].descriptorType =
            bindings[i].isUniform ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        vkBindings[i].descriptorCount = 1u;
        vkBindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    auto dslci = Info<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    dslci.bindingCount = bindingCount;
    dslci.pBindings = bindingCount ? vkBindings : nullptr;
    if (vkCreateDescriptorSetLayout(ctx->device, &dslci, nullptr, &p.setLayout) != VK_SUCCESS) {
        vkDestroyShaderModule(ctx->device, p.shader, nullptr);
        p = ComputePipeline{};
        return 0u;
    }

    auto plci = Info<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    plci.setLayoutCount = 1u;
    plci.pSetLayouts = &p.setLayout;
    if (vkCreatePipelineLayout(ctx->device, &plci, nullptr, &p.layout) != VK_SUCCESS) {
        vkDestroyDescriptorSetLayout(ctx->device, p.setLayout, nullptr);
        vkDestroyShaderModule(ctx->device, p.shader, nullptr);
        p = ComputePipeline{};
        return 0u;
    }

    auto cpci = Info<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
    cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = p.shader;
    cpci.stage.pName = entryPoint;
    cpci.layout = p.layout;
    if (vkCreateComputePipelines(ctx->device, VK_NULL_HANDLE, 1u, &cpci, nullptr, &p.pipeline) != VK_SUCCESS) {
        vkDestroyPipelineLayout(ctx->device, p.layout, nullptr);
        vkDestroyDescriptorSetLayout(ctx->device, p.setLayout, nullptr);
        vkDestroyShaderModule(ctx->device, p.shader, nullptr);
        p = ComputePipeline{};
        return 0u;
    }
    p.used = true;
    return idx + 1u;
}

void DestroyPipeline(Context* ctx, u32 pipelineId) noexcept {
    if (!ctx || pipelineId == 0u || pipelineId > kMaxComputePipelines) {
        return;
    }
    ComputePipeline& p = ctx->pipelines[pipelineId - 1u];
    if (!p.used) {
        return;
    }
    if (p.pipeline) {
        vkDestroyPipeline(ctx->device, p.pipeline, nullptr);
    }
    if (p.layout) {
        vkDestroyPipelineLayout(ctx->device, p.layout, nullptr);
    }
    if (p.setLayout) {
        vkDestroyDescriptorSetLayout(ctx->device, p.setLayout, nullptr);
    }
    if (p.shader) {
        vkDestroyShaderModule(ctx->device, p.shader, nullptr);
    }
    p = ComputePipeline{};
}

u64 SubmitChain(Context* ctx, const DispatchStep* steps, u32 stepCount) noexcept {
    if (!ctx || !steps || stepCount == 0u || stepCount > 16u) {
        return 0u;
    }
    const u32 frameIdx = ctx->slot;
    ComputeFrame& frame = ctx->frames[frameIdx];
    if (frame.submitted > ctx->completedValue) {
        if (!WaitValue(*ctx, frame.submitted)) {
            return 0u;
        }
    }
    ReleaseFrameDescriptors(*ctx, frame);
    if (vkResetCommandBuffer(frame.cmd, 0u) != VK_SUCCESS ||
        vkResetFences(ctx->device, 1u, &frame.fence) != VK_SUCCESS) {
        return 0u;
    }

    auto cbi = Info<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(frame.cmd, &cbi) != VK_SUCCESS) {
        return 0u;
    }

    if (ctx->queryPool) {
        vkCmdResetQueryPool(frame.cmd, ctx->queryPool, frameIdx * 2u, 2u);
        vkCmdWriteTimestamp(frame.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, ctx->queryPool, frameIdx * 2u);
        frame.hasTimestamps = true;
    }

    // Host writes -> Compute shader visibility barrier.
    auto hostBarrier = Info<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
    hostBarrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
    hostBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_UNIFORM_READ_BIT;
    vkCmdPipelineBarrier(frame.cmd, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0u, 1u,
                         &hostBarrier, 0u, nullptr, 0u, nullptr);

    for (u32 s = 0; s < stepCount; ++s) {
        const DispatchStep& step = steps[s];
        if (step.pipelineId == 0u || step.pipelineId > kMaxComputePipelines ||
            !ctx->pipelines[step.pipelineId - 1u].used || step.bindingCount > kMaxComputeBindings) {
            return 0u;
        }
        const ComputePipeline& pipe = ctx->pipelines[step.pipelineId - 1u];
        auto dsai = Info<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        dsai.descriptorPool = ctx->descriptorPool;
        dsai.descriptorSetCount = 1u;
        dsai.pSetLayouts = &pipe.setLayout;
        VkDescriptorSet set{};
        if (vkAllocateDescriptorSets(ctx->device, &dsai, &set) != VK_SUCCESS) {
            return 0u;
        }
        frame.sets[frame.setCount++] = set;

        VkDescriptorBufferInfo bufInfos[kMaxComputeBindings]{};
        VkWriteDescriptorSet writes[kMaxComputeBindings]{};
        for (u32 b = 0; b < step.bindingCount; ++b) {
            const BufferBindArg& arg = step.bindings[b];
            if (arg.bufferId == 0u || arg.bufferId > kMaxComputeBuffers || !ctx->buffers[arg.bufferId - 1u].used) {
                return 0u;
            }
            const ComputeBuffer& cb = ctx->buffers[arg.bufferId - 1u];
            bufInfos[b].buffer = cb.buffer;
            bufInfos[b].offset = arg.offset;
            bufInfos[b].range = arg.size ? arg.size : VK_WHOLE_SIZE;

            writes[b] = Info<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
            writes[b].dstSet = set;
            writes[b].dstBinding = arg.binding;
            writes[b].descriptorCount = 1u;
            writes[b].descriptorType =
                arg.isUniform ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[b].pBufferInfo = &bufInfos[b];
        }
        if (step.bindingCount > 0u) {
            vkUpdateDescriptorSets(ctx->device, step.bindingCount, writes, 0u, nullptr);
        }

        vkCmdBindPipeline(frame.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe.pipeline);
        vkCmdBindDescriptorSets(frame.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe.layout, 0u, 1u, &set, 0u, nullptr);
        vkCmdDispatch(frame.cmd, step.groupCountX, step.groupCountY, step.groupCountZ);

        // Explicit storage buffer barrier: COMPUTE -> COMPUTE (between passes) or VERTEX/DRAW_INDIRECT/HOST (final).
        auto csBarrier = Info<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
        csBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        if (s + 1u < stepCount) {
            csBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            vkCmdPipelineBarrier(frame.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 0u, 1u, &csBarrier, 0u, nullptr, 0u, nullptr);
        } else {
            csBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT |
                                      VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                                      VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(
                frame.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                    VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                0u, 1u, &csBarrier, 0u, nullptr, 0u, nullptr);
        }
    }

    if (ctx->queryPool) {
        vkCmdWriteTimestamp(frame.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, ctx->queryPool, frameIdx * 2u + 1u);
    }

    if (vkEndCommandBuffer(frame.cmd) != VK_SUCCESS) {
        return 0u;
    }

    auto si = Info<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    si.commandBufferCount = 1u;
    si.pCommandBuffers = &frame.cmd;
    if (vkQueueSubmit(ctx->queue, 1u, &si, frame.fence) != VK_SUCCESS) {
        return 0u;
    }

    const u64 submitVal = ++ctx->lastSubmittedValue;
    frame.submitted = submitVal;
    ctx->slot = (ctx->slot + 1u) % kMaxComputeFrames;

    // Record exact per-buffer ranges in TD-021 BufferSyncTracker.
    for (u32 s = 0; s < stepCount; ++s) {
        const DispatchStep& step = steps[s];
        for (u32 b = 0; b < step.bindingCount; ++b) {
            const BufferBindArg& arg = step.bindings[b];
            ComputeBuffer& cb = ctx->buffers[arg.bufferId - 1u];
            ctx->bufferSync.RecordRange(static_cast<u64>(arg.bufferId), arg.offset, arg.size, submitVal,
                                        arg.isWrite != 0u, cb.overflowSubmit, cb.overflowWrite, ctx->completedValue);
        }
    }
    return submitVal;
}

} // namespace vulkan_compute

extern "C" {

void* nova_vk_compute_create(void* outDeviceInfo) noexcept {
    return vulkan_compute::CreateContext(static_cast<vulkan_compute::DeviceInfo*>(outDeviceInfo));
}

void nova_vk_compute_destroy(void* ctx) noexcept {
    vulkan_compute::DestroyContext(static_cast<vulkan_compute::Context*>(ctx));
}

uint32_t nova_vk_compute_create_buffer(void* ctx, uint64_t sizeBytes) noexcept {
    return vulkan_compute::CreateBuffer(static_cast<vulkan_compute::Context*>(ctx), sizeBytes);
}

void nova_vk_compute_destroy_buffer(void* ctx, uint32_t bufferId) noexcept {
    vulkan_compute::DestroyBuffer(static_cast<vulkan_compute::Context*>(ctx), bufferId);
}

int nova_vk_compute_write_buffer(void* ctx, uint32_t bufferId, uint64_t offset, const void* data, uint64_t sizeBytes,
                                 int usePerResourceSync, void* outMetrics) noexcept {
    return vulkan_compute::WriteBuffer(static_cast<vulkan_compute::Context*>(ctx), bufferId, offset, data, sizeBytes,
                                       usePerResourceSync != 0,
                                       static_cast<vulkan_compute::WriteSyncMetrics*>(outMetrics))
               ? 1
               : 0;
}

int nova_vk_compute_read_buffer(void* ctx, uint32_t bufferId, uint64_t offset, void* outData,
                                uint64_t sizeBytes) noexcept {
    return vulkan_compute::ReadBuffer(static_cast<vulkan_compute::Context*>(ctx), bufferId, offset, outData, sizeBytes)
               ? 1
               : 0;
}

uint32_t nova_vk_compute_create_pipeline(void* ctx, const uint32_t* spirvWords, uint32_t wordCount,
                                         const char* entryPoint, const void* bindings,
                                         uint32_t bindingCount) noexcept {
    return vulkan_compute::CreatePipeline(static_cast<vulkan_compute::Context*>(ctx), spirvWords, wordCount, entryPoint,
                                          static_cast<const vulkan_compute::BindingSpec*>(bindings), bindingCount);
}

void nova_vk_compute_destroy_pipeline(void* ctx, uint32_t pipelineId) noexcept {
    vulkan_compute::DestroyPipeline(static_cast<vulkan_compute::Context*>(ctx), pipelineId);
}

uint64_t nova_vk_compute_submit_chain(void* ctx, const void* steps, uint32_t stepCount) noexcept {
    return vulkan_compute::SubmitChain(static_cast<vulkan_compute::Context*>(ctx),
                                       static_cast<const vulkan_compute::DispatchStep*>(steps), stepCount);
}

int nova_vk_compute_wait(void* ctx, uint64_t submitValue) noexcept {
    auto* c = static_cast<vulkan_compute::Context*>(ctx);
    return (c && vulkan_compute::WaitValue(*c, submitValue)) ? 1 : 0;
}

int nova_vk_compute_wait_idle(void* ctx) noexcept {
    auto* c = static_cast<vulkan_compute::Context*>(ctx);
    return (c && vulkan_compute::WaitValue(*c, c->lastSubmittedValue)) ? 1 : 0;
}

uint64_t nova_vk_compute_last_gpu_ns(void* ctx) noexcept {
    auto* c = static_cast<vulkan_compute::Context*>(ctx);
    return c ? c->lastGpuDurationNs : 0u;
}

} // extern "C"
