// Isolated Vulkan 1.3 test executable. No public ABI. All handles are owned by Run.
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

namespace {
constexpr uint32_t kWidth = 65;
constexpr uint32_t kHeight = 43;
constexpr uint32_t kVertexBytes = 16384;
constexpr uint32_t kReadBytes = kWidth * kHeight * 4;
constexpr VkFormat kColor = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkFormat kDepth = VK_FORMAT_D32_SFLOAT;
struct Vertex {
    float position[4];
    float uvMode[3];
    float color[4];
};
static_assert(sizeof(Vertex) == 44 && offsetof(Vertex, uvMode) == 16 && offsetof(Vertex, color) == 28);
struct Block {
    float matrix[16];
    float tint[2][4];
};
static_assert(sizeof(Block) == 96 && offsetof(Block, tint) == 64);

#if defined(NOVA_SHADER_RTX3060_TI)
constexpr const char* kDeviceRequirement = "discrete RTX 3060 Ti 10de:24c9 with Vulkan 1.3";
#else
constexpr const char* kDeviceRequirement = "RTX 2070 with Vulkan 1.3";
#endif

bool MatchesDevice(const VkPhysicalDeviceProperties& props, uint32_t requiredVersion) {
    if (props.apiVersion < requiredVersion) {
        return false;
    }
#if defined(NOVA_SHADER_RTX3060_TI)
    return VK_API_VERSION_VARIANT(props.apiVersion) == 0u && props.vendorID == 0x10deu && props.deviceID == 0x24c9u &&
           props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU &&
           strcmp(props.deviceName, "NVIDIA GeForce RTX 3060 Ti") == 0;
#else
    return strstr(props.deviceName, "RTX 2070") != nullptr;
#endif
}

void Require(bool valid, const char* message) {
    if (!valid) {
        fprintf(stderr, "FAIL %s\n", message);
        exit(1);
    }
}
void Check(VkResult result, int line = __builtin_LINE()) {
    if (result != VK_SUCCESS) {
        fprintf(stderr, "VkResult %d at line %d\n", result, line);
        exit(1);
    }
}

size_t Load(const char* path, void* dst, size_t capacity) {
    FILE* file = fopen(path, "rb");
    Require(file != nullptr, path);
    const size_t bytes = fread(dst, 1, capacity, file);
    Require(bytes && fgetc(file) == EOF && !ferror(file), path);
    fclose(file);
    return bytes;
}

struct Diagnostics {
    bool injecting = false;
    unsigned unexpected = 0;
    unsigned caught = 0;
};

VKAPI_ATTR VkBool32 VKAPI_CALL OnMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                         VkDebugUtilsMessageTypeFlagsEXT,
                                         const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
    Diagnostics& log = *static_cast<Diagnostics*>(user);
    fprintf(stderr, "%s %s\n", log.injecting ? "injection" : "unexpected", data->pMessage);
    if (log.injecting && severity == VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT &&
        strstr(data->pMessage, "VUID-VkBufferCreateInfo-size-00912")) {
        ++log.caught;
        return VK_TRUE; // Abort the invalid call before dispatch to the driver.
    }
    ++log.unexpected;
    return VK_FALSE;
}

struct Image {
    VkImage handle{};
    VkDeviceMemory memory{};
    VkImageView view{};
    VkImageSubresourceRange range{};
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
};

struct Run {
    Diagnostics log{};
    VkInstance instance{};
    VkDebugUtilsMessengerEXT messenger{};
    VkDevice device{};
    VkPhysicalDevice gpu{};
    VkQueue queue{};
    VkCommandPool pool{};
    VkCommandBuffer cmd{};
    VkDescriptorSetLayout setLayout{};
    VkDescriptorPool descriptors{};
    VkDescriptorSet set{};
    VkPipelineLayout layout{};
    VkSampler samplers[2]{};
    VkPipeline pipelines[3]{};
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    uint8_t* bytes = nullptr;
    uint32_t stride = 0;
    size_t vertexBytes = 0;
    Image textures[5]{};
    Image colors[2]{};
    Image depth{};
    Run() = default;
    Run(const Run&) = delete;
    Run& operator=(const Run&) = delete;

    void Start() {
        VkApplicationInfo app{};
        app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app.apiVersion = VK_API_VERSION_1_3;
        const char* layer = "VK_LAYER_KHRONOS_validation";
        const char* extension = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
        VkDebugUtilsMessengerCreateInfoEXT info{};
        info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        info.messageSeverity =
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        info.pfnUserCallback = OnMessage;
        info.pUserData = &log;
        VkInstanceCreateInfo create{};
        create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        create.pApplicationInfo = &app;
        create.enabledLayerCount = 1;
        create.ppEnabledLayerNames = &layer;
        create.enabledExtensionCount = 1;
        create.ppEnabledExtensionNames = &extension;
        create.pNext = &info;
        Check(vkCreateInstance(&create, nullptr, &instance));
        const PFN_vkCreateDebugUtilsMessengerEXT attach = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
        Require(attach != nullptr, "debug messenger");
        Check(attach(instance, &info, nullptr, &messenger));
        uint32_t count = 8;
        VkPhysicalDevice devices[8]{};
        Check(vkEnumeratePhysicalDevices(instance, &count, devices));
        for (uint32_t i = 0; i < count; ++i) {
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(devices[i], &props);
            if (MatchesDevice(props, app.apiVersion)) {
                gpu = devices[i];
                const VkDeviceSize align = props.limits.minUniformBufferOffsetAlignment;
                Require(align > 0 && align <= 4096, "ubo alignment");
                stride = static_cast<uint32_t>((sizeof(Block) + align - 1) / align * align);
                printf("Vulkan 1.3 %s driver=%u alignment=%llu stride=%u\n", props.deviceName, props.driverVersion,
                       static_cast<unsigned long long>(align), stride);
                break;
            }
        }
        Require(gpu != nullptr, kDeviceRequirement);
        VkQueueFamilyProperties families[32]{};
        count = 32;
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families);
        uint32_t family = 0;
        while (family < count && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
            ++family;
        }
        Require(family < count, "graphics queue");
        const float priority = 1;
        VkDeviceQueueCreateInfo q{};
        q.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        q.queueFamilyIndex = family;
        q.queueCount = 1;
        q.pQueuePriorities = &priority;
        VkPhysicalDeviceVulkan13Features features{};
        features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        features.dynamicRendering = VK_TRUE;
        VkDeviceCreateInfo d{};
        d.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        d.queueCreateInfoCount = 1;
        d.pQueueCreateInfos = &q;
        d.pNext = &features;
        Check(vkCreateDevice(gpu, &d, nullptr, &device));
        vkGetDeviceQueue(device, family, 0, &queue);
        VkCommandPoolCreateInfo p{};
        p.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        p.queueFamilyIndex = family;
        p.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        Check(vkCreateCommandPool(device, &p, nullptr, &pool));
        VkCommandBufferAllocateInfo a{};
        a.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        a.commandPool = pool;
        a.commandBufferCount = 1;
        Check(vkAllocateCommandBuffers(device, &a, &cmd));
    }

    VkDeviceMemory Allocate(VkMemoryRequirements req, VkMemoryPropertyFlags flags) const {
        VkPhysicalDeviceMemoryProperties props{};
        vkGetPhysicalDeviceMemoryProperties(gpu, &props);
        VkMemoryAllocateInfo a{};
        a.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        a.allocationSize = req.size;
        for (uint32_t i = 0; i < props.memoryTypeCount; ++i) {
            if ((req.memoryTypeBits & (1u << i)) && (props.memoryTypes[i].propertyFlags & flags) == flags) {
                a.memoryTypeIndex = i;
                VkDeviceMemory result{};
                Check(vkAllocateMemory(device, &a, nullptr, &result));
                return result;
            }
        }
        Require(false, "memory type");
        return VK_NULL_HANDLE;
    }

    void Begin() const {
        VkCommandBufferBeginInfo info{};
        info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        Check(vkBeginCommandBuffer(cmd, &info));
    }
    void Submit() const {
        Check(vkEndCommandBuffer(cmd));
        VkSubmitInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        info.commandBufferCount = 1;
        info.pCommandBuffers = &cmd;
        Check(vkQueueSubmit(queue, 1, &info, VK_NULL_HANDLE));
        Check(vkQueueWaitIdle(queue)); // Serial fixture. Only now reuse descriptor, upload and readback memory.
        Check(vkResetCommandBuffer(cmd, 0));
    }

    void Transition(Image& image, VkImageLayout next) const {
        VkImageMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.srcAccessMask = image.layout == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_MEMORY_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        b.oldLayout = image.layout;
        b.newLayout = next;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image.handle;
        b.subresourceRange = image.range;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &b);
        image.layout = next;
    }

    void CreateImage(Image& image, VkFormat format, uint32_t w, uint32_t h, VkImageUsageFlags usage) const {
        VkImageCreateInfo c{};
        c.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        c.imageType = VK_IMAGE_TYPE_2D;
        c.format = format;
        c.extent = {w, h, 1};
        c.mipLevels = 1;
        c.arrayLayers = 1;
        c.samples = VK_SAMPLE_COUNT_1_BIT;
        c.usage = usage;
        Check(vkCreateImage(device, &c, nullptr, &image.handle));
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(device, image.handle, &req);
        image.memory = Allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        Check(vkBindImageMemory(device, image.handle, image.memory, 0));
        image.range = {format == kDepth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageViewCreateInfo v{};
        v.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        v.image = image.handle;
        v.viewType = VK_IMAGE_VIEW_TYPE_2D;
        v.format = format;
        v.subresourceRange = image.range;
        Check(vkCreateImageView(device, &v, nullptr, &image.view));
    }

    void Prepare() {
        VkBufferCreateInfo b{};
        b.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        b.size = kVertexBytes + 3 * stride + kReadBytes;
        b.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                  VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        Check(vkCreateBuffer(device, &b, nullptr, &buffer));
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, buffer, &req);
        memory = Allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        Check(vkBindBufferMemory(device, buffer, memory, 0));
        void* mapped = nullptr;
        Check(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped));
        bytes = static_cast<uint8_t*>(mapped);
        vertexBytes = Load("vertices.bin", bytes, kVertexBytes);
        Block blocks[3]{};
        Require(Load("ubo.bin", blocks, sizeof(blocks)) == sizeof(blocks), "ubo input");
        for (unsigned i = 0; i < 3; ++i) {
            memcpy(bytes + kVertexBytes + i * stride, &blocks[i], sizeof(Block));
        }
        const uint32_t w[] = {1, 2, 65, 1, 2};
        const uint32_t h[] = {1, 1, 37, 1, 1};
        for (unsigned i = 0; i < 5; ++i) {
            Image& image = textures[i];
            CreateImage(image, i == 3 ? VK_FORMAT_R8_UNORM : kColor, w[i], h[i],
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
            char path[32]{};
            snprintf(path, sizeof(path), "texture%u.bin", i);
            VkBufferImageCopy region{};
            region.bufferOffset = kVertexBytes + 3 * stride;
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {w[i], h[i], 1};
            Require(Load(path, bytes + region.bufferOffset, kReadBytes) == w[i] * h[i] * (i == 3 ? 1 : 4), path);
            Begin();
            Transition(image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            vkCmdCopyBufferToImage(cmd, buffer, image.handle, image.layout, 1, &region);
            Transition(image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            Submit();
        }
        for (unsigned i = 0; i < 2; ++i) {
            VkSamplerCreateInfo s{};
            s.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
            s.magFilter = s.minFilter = i ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
            s.addressModeU = s.addressModeV = s.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            Check(vkCreateSampler(device, &s, nullptr, &samplers[i]));
        }
    }

    void Bindings() {
        const VkDescriptorSetLayoutBinding bindings[] = {
            {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {2, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {3, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
        VkDescriptorSetLayoutCreateInfo s{};
        s.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        s.bindingCount = 4;
        s.pBindings = bindings;
        Check(vkCreateDescriptorSetLayout(device, &s, nullptr, &setLayout));
        VkPipelineLayoutCreateInfo l{};
        l.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        l.setLayoutCount = 1;
        l.pSetLayouts = &setLayout;
        Check(vkCreatePipelineLayout(device, &l, nullptr, &layout));
        const VkDescriptorPoolSize sizes[] = {
            {bindings[0].descriptorType, 1}, {bindings[1].descriptorType, 1}, {bindings[2].descriptorType, 2}};
        VkDescriptorPoolCreateInfo p{};
        p.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        p.maxSets = 1;
        p.poolSizeCount = 3;
        p.pPoolSizes = sizes;
        Check(vkCreateDescriptorPool(device, &p, nullptr, &descriptors));
        VkDescriptorSetAllocateInfo a{};
        a.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        a.descriptorPool = descriptors;
        a.descriptorSetCount = 1;
        a.pSetLayouts = &setLayout;
        Check(vkAllocateDescriptorSets(device, &a, &set));
    }

    void Bind(const Image& image, uint32_t swap, uint32_t offset) const {
        const VkDescriptorBufferInfo uniform = {buffer, kVertexBytes, sizeof(Block)};
        VkDescriptorImageInfo images[4]{};
        images[1].imageView = image.view;
        images[1].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        images[2].sampler = samplers[swap];
        images[3].sampler = samplers[1 - swap];
        VkWriteDescriptorSet writes[4]{};
        for (unsigned i = 0; i < 4; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = set;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = i == 0
                                           ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC
                                           : (i == 1 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLER);
            writes[i].pBufferInfo = &uniform;
            writes[i].pImageInfo = &images[i];
        }
        vkUpdateDescriptorSets(device, 4, writes, 0, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 1, &offset);
    }

    void Pipeline(unsigned index, const char* name) {
        VkPipelineShaderStageCreateInfo stages[2]{};
        for (unsigned i = 0; i < 2; ++i) {
            char file[64]{};
            snprintf(file, sizeof(file), "%s.%s.spv", name, i ? "frag" : "vert");
            uint32_t words[16384]{};
            VkShaderModuleCreateInfo m{};
            m.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            m.codeSize = Load(file, words, sizeof(words));
            m.pCode = words;
            stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
            stages[i].pName = "main";
            Check(vkCreateShaderModule(device, &m, nullptr, &stages[i].module));
        }
        const VkVertexInputBindingDescription binding = {0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
        const VkVertexInputAttributeDescription attrs[] = {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
                                                           {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 16},
                                                           {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 28}};
        VkPipelineVertexInputStateCreateInfo v{};
        v.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        v.vertexBindingDescriptionCount = 1;
        v.pVertexBindingDescriptions = &binding;
        v.vertexAttributeDescriptionCount = 3;
        v.pVertexAttributeDescriptions = attrs;
        VkPipelineInputAssemblyStateCreateInfo a{};
        a.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        a.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo view{};
        view.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        view.viewportCount = view.scissorCount = 1;
        const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dy{};
        dy.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dy.dynamicStateCount = 2;
        dy.pDynamicStates = states;
        VkPipelineRasterizationStateCreateInfo r{};
        r.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        r.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        r.cullMode = VK_CULL_MODE_BACK_BIT;
        r.lineWidth = 1;
        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo z{};
        z.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        z.depthTestEnable = z.depthWriteEnable = index == 0;
        z.depthCompareOp = VK_COMPARE_OP_LESS;
        VkPipelineColorBlendAttachmentState blend{};
        blend.colorWriteMask = 15;
        blend.blendEnable = index == 0 || index == 2;
        blend.srcColorBlendFactor = blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstColorBlendFactor = blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        VkPipelineColorBlendStateCreateInfo b{};
        b.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        b.attachmentCount = 1;
        b.pAttachments = &blend;
        VkPipelineRenderingCreateInfo formats{};
        formats.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
        formats.colorAttachmentCount = 1;
        formats.pColorAttachmentFormats = &kColor;
        formats.depthAttachmentFormat = kDepth;
        VkGraphicsPipelineCreateInfo g{};
        g.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        g.pNext = &formats;
        g.stageCount = 2;
        g.pStages = stages;
        g.pVertexInputState = &v;
        g.pInputAssemblyState = &a;
        g.pViewportState = &view;
        g.pRasterizationState = &r;
        g.pMultisampleState = &ms;
        g.pDepthStencilState = &z;
        g.pColorBlendState = &b;
        g.pDynamicState = &dy;
        g.layout = layout;
        Check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &g, nullptr, &pipelines[index]));
        for (const VkPipelineShaderStageCreateInfo& stage : stages) {
            vkDestroyShaderModule(device, stage.module, nullptr);
        }
    }

    void Release(Image& image) const {
        vkDestroyImageView(device, image.view, nullptr);
        vkDestroyImage(device, image.handle, nullptr);
        vkFreeMemory(device, image.memory, nullptr);
        image = {};
    }

    void Draw() {
        FILE* f = fopen("cases.txt", "r");
        Require(f != nullptr, "cases.txt");
        unsigned currentHeight = 0;
        unsigned id = 0;
        for (;;) {
            unsigned domain = 0;
            unsigned start = 0;
            unsigned count = 0;
            unsigned texture = 0;
            unsigned block = 0;
            unsigned swap = 0;
            float limit = 0;
            unsigned clip = 0;
            unsigned h = 0;
            unsigned clear[4]{};
            const int fields = fscanf(f, "%u%u%u%u%u%u%f%u%u%u%u%u%u", &domain, &start, &count, &texture, &block, &swap,
                                      &limit, &clip, &h, &clear[0], &clear[1], &clear[2], &clear[3]);
            if (fields == EOF) {
                break;
            }
            Require(fields == 13 && domain < 3 && texture <= 5 && block < 3 && swap <= 1 && (h == 37 || h == 43) &&
                        (count == 3 || count == 6) && (size_t(start) + count) * sizeof(Vertex) <= vertexBytes,
                    "case");
            if (currentHeight != h) {
                for (Image& color : colors) {
                    Release(color);
                    CreateImage(color, kColor, kWidth, h,
                                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                    VK_IMAGE_USAGE_SAMPLED_BIT);
                }
                Release(depth);
                CreateImage(depth, kDepth, kWidth, h, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
                currentHeight = h;
            }
            Image& target = colors[id % 2];
            const Image& source = texture == 5 ? colors[1 - id % 2] : textures[texture];
            Require(source.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, "previous pass");
            Begin();
            Transition(target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            Transition(depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
            VkRenderingAttachmentInfo c{};
            c.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            c.imageView = target.view;
            c.imageLayout = target.layout;
            c.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            c.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            for (unsigned i = 0; i < 4; ++i) {
                c.clearValue.color.float32[i] = static_cast<float>(clear[i]) / 255;
            }
            VkRenderingAttachmentInfo d = c;
            d.imageView = depth.view;
            d.imageLayout = depth.layout;
            d.clearValue.depthStencil = {limit, 0};
            VkRenderingInfo rendering{};
            rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
            rendering.renderArea.extent = {kWidth, h};
            rendering.layerCount = 1;
            rendering.colorAttachmentCount = 1;
            rendering.pColorAttachments = &c;
            rendering.pDepthAttachment = &d;
            vkCmdBeginRendering(cmd, &rendering);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines[domain]);
            const float height = static_cast<float>(h);
            VkViewport viewport =
                h == 43 ? VkViewport{2, 40, 60, -39, 0, 1} : VkViewport{0, height, kWidth, -height, 0, 1};
            if (clip == 2) {
                viewport.x = 32;
                viewport.width = 1;
            }
            const VkRect2D scissor = clip == 1 ? VkRect2D{{7, 3}, {11, 5}} : rendering.renderArea;
            vkCmdSetViewport(cmd, 0, 1, &viewport);
            vkCmdSetScissor(cmd, 0, 1, &scissor);
            Bind(source, swap, block * stride);
            const VkDeviceSize zero = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &buffer, &zero);
            for (unsigned i = 0; i < count; i += 3) {
                vkCmdDraw(cmd, 3, 1, start + i, 0);
            }
            vkCmdEndRendering(cmd);
            Transition(target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy region{};
            region.bufferOffset = kVertexBytes + 3 * stride;
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {kWidth, h, 1};
            vkCmdCopyImageToBuffer(cmd, target.handle, target.layout, buffer, 1, &region);
            VkMemoryBarrier host{};
            host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0,
                                 nullptr, 0, nullptr);
            Transition(target, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            Submit();
            char path[64]{};
            snprintf(path, sizeof(path), "%u.vk.rgba", id);
            FILE* raw = fopen(path, "wb");
            Require(raw && fwrite(bytes + region.bufferOffset, 4, kWidth * h, raw) == kWidth * h && fclose(raw) == 0,
                    path);
            ++id;
        }
        fclose(f);
        printf("frames=%u\n", id);
    }

    void Inject() {
        VkBufferCreateInfo bad{};
        bad.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bad.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VkBuffer invalid{};
        log.injecting = true;
        const VkResult result = vkCreateBuffer(device, &bad, nullptr, &invalid);
        log.injecting = false;
        if (result == VK_SUCCESS) {
            vkDestroyBuffer(device, invalid, nullptr);
        }
        Require(result != VK_SUCCESS && log.caught == 1, "validation missed size=0");
    }

    ~Run() {
        vkDestroyCommandPool(device, pool, nullptr);
        vkDestroyDescriptorPool(device, descriptors, nullptr);
        for (VkPipeline p : pipelines) {
            vkDestroyPipeline(device, p, nullptr);
        }
        vkDestroyPipelineLayout(device, layout, nullptr);
        vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
        for (VkSampler s : samplers) {
            vkDestroySampler(device, s, nullptr);
        }
        for (Image& i : textures) {
            Release(i);
        }
        for (Image& i : colors) {
            Release(i);
        }
        Release(depth);
        if (bytes) {
            vkUnmapMemory(device, memory);
        }
        vkDestroyBuffer(device, buffer, nullptr);
        vkFreeMemory(device, memory, nullptr);
        vkDestroyDevice(device, nullptr);
        const PFN_vkDestroyDebugUtilsMessengerEXT detach = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
        detach(instance, messenger, nullptr);
        vkDestroyInstance(instance, nullptr);
        printf("unexpected=%u injected=%u\n", log.unexpected, log.caught);
        Require(log.unexpected == 0, "validation errors or warnings");
    }
};
} // namespace

int main(int argc, char** argv) {
    Run run;
    run.Start();
    if (argc == 2 && strcmp(argv[1], "--inject") == 0) {
        run.Inject();
        return 0;
    }
    run.Prepare();
    run.Bindings();
    const char* names[] = {"sprite", "sdf", "rmlui"};
    for (unsigned i = 0; i < 3; ++i) {
        run.Pipeline(i, names[i]);
    }
    run.Draw();
    return 0;
}
