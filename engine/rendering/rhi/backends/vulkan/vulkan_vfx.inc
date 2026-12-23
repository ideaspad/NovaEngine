// Vulkan 1.1 burst rendering on the game's graphics queue. Included by
// vulkan_device.cpp in nova::rhi. All resources belong to that single device.
namespace {
#include "vulkan_vfx_shaders.inc"

struct BurstConstants {
    float velocityX, velocityY, limit, angularVelocity;
    float sizeX, sizeY, age, side;
    u32 count;
};
static_assert(sizeof(BurstConstants) == 36 && offsetof(BurstConstants, count) == 32);
constexpr u32 kBurstCapacity = 4096;
constexpr u32 kTrailCapacity = 256;
constexpr VkDeviceSize kPageBytes = (1 + kTrailCapacity) * 16;
constexpr VkShaderStageFlags kVfxStages = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT;
struct HistoryConstants {
    float velocityX, velocityY, limit, side, width, spacing;
    u32 capacity, pointLife, first, life, hz, keepTail, target, reset, writePage;
};
static_assert(sizeof(HistoryConstants) == 60 && offsetof(HistoryConstants, capacity) == 24);

bool ValidBurst(const VulkanVfxDesc& d) {
    u64 end = static_cast<u64>(d.firstStep) + d.lifetimeSteps;
    if (d.historyCapacity) {
        if (d.historyCapacity < 2 || d.historyCapacity > kTrailCapacity || !d.historyLifetimeSteps ||
            d.historyLifetimeSteps > 4096 || !isfinite(d.historySpacing) || d.historySpacing <= 0 ||
            !isfinite(d.historyWidth) || d.historyWidth <= 0) return false;
        if (d.keepTail) end += d.historyLifetimeSteps - 1u;
    } else if (d.keepTail || d.historySpacing || d.historyWidth || d.historyLifetimeSteps) {
        return false;
    }
    if ((d.historyCapacity || d.firstStep) && (d.particleCount != 1 || end > 4096)) return false;
    return d.instanceId && d.playGeneration && d.particleCount && d.particleCount <= kBurstCapacity && d.stepHz &&
           d.lifetimeSteps && d.step < end && d.textureSide && d.textureSide <= 1024 &&
           isfinite(d.velocityX) && isfinite(d.velocityY) && isfinite(d.angularVelocity) &&
           isfinite(d.speedLimit) && d.speedLimit >= 0 && isfinite(d.sizeX) && d.sizeX > 0 &&
           isfinite(d.sizeY) && d.sizeY > 0;
}
bool SameBurst(const VulkanVfxDesc& a, const VulkanVfxDesc& b) {
    // Only absolute age may vary during one lease.
    return a.worldKey == b.worldKey && a.assetGuid == b.assetGuid && a.deviceGeneration == b.deviceGeneration &&
           a.particleCount == b.particleCount && a.lifetimeSteps == b.lifetimeSteps && a.stepHz == b.stepHz &&
           a.textureSide == b.textureSide && a.velocityX == b.velocityX && a.velocityY == b.velocityY &&
           a.sizeX == b.sizeX && a.sizeY == b.sizeY && a.angularVelocity == b.angularVelocity &&
           a.speedLimit == b.speedLimit && a.firstStep == b.firstStep &&
           a.historyCapacity == b.historyCapacity && a.historyLifetimeSteps == b.historyLifetimeSteps &&
           a.historySpacing == b.historySpacing && a.historyWidth == b.historyWidth && a.keepTail == b.keepTail;
}

VkResult BurstPipelines(VkDevice device, LiveVfxShared& vfx, bool history = false) {
    VkShaderModule modules[3]{};
    const u32* code[] = {history ? kHistoryComp : kBurstComp, history ? kHistoryVert : kBurstVert, kBurstFrag};
    const size_t bytes[] = {history ? sizeof(kHistoryComp) : sizeof(kBurstComp),
                            history ? sizeof(kHistoryVert) : sizeof(kBurstVert), sizeof(kBurstFrag)};
    auto& simulate = history ? vfx.historySimulate : vfx.simulate;
    auto& draw = history ? vfx.historyDraw : vfx.draw;
    constexpr VkShaderStageFlagBits flags[] = {
        VK_SHADER_STAGE_COMPUTE_BIT, VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT};
    VkPipelineShaderStageCreateInfo stages[3]{};
    VkResult status = VK_SUCCESS;
    for (u32 i = 0; i < 3; ++i) {
        auto shader = Info<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        shader.codeSize = bytes[i];
        shader.pCode = code[i];
        status = vkCreateShaderModule(device, &shader, nullptr, &modules[i]);
        if (status != VK_SUCCESS) {
            modules[i] = VK_NULL_HANDLE;
            break;
        }
        stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].stage = flags[i];
        stages[i].module = modules[i];
        stages[i].pName = "main";
    }
    if (status == VK_SUCCESS) {
        auto compute = Info<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
        compute.stage = stages[0];
        compute.layout = vfx.layout;
        status = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &compute, nullptr, &simulate);
    }
    if (status == VK_SUCCESS) {
        auto vi = Info<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
        auto ia = Info<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        auto vp = Info<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
        vp.viewportCount = vp.scissorCount = 1;
        auto raster = Info<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
        raster.lineWidth = 1.0f;
        auto ms = Info<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState color{};
        color.colorWriteMask = 0xf;
        auto blend = Info<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
        blend.attachmentCount = 1;
        blend.pAttachments = &color;
        const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        auto dyn = Info<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
        dyn.dynamicStateCount = 2;
        dyn.pDynamicStates = dynamic;
        auto graphics = Info<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
        graphics.stageCount = 2;
        graphics.pStages = stages + 1;
        graphics.pVertexInputState = &vi;
        graphics.pInputAssemblyState = &ia;
        graphics.pViewportState = &vp;
        graphics.pRasterizationState = &raster;
        graphics.pMultisampleState = &ms;
        graphics.pColorBlendState = &blend;
        graphics.pDynamicState = &dyn;
        graphics.layout = vfx.layout;
        graphics.renderPass = vfx.pass;
        status = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &graphics, nullptr, &draw);
    }
    for (auto module : modules) {
        vkDestroyShaderModule(device, module, nullptr);
    }
    return status;
}
} // namespace

void VulkanDevice::Impl::DropVfx() {
    vkDestroyPipeline(device, vfx.historyDraw, nullptr);
    vkDestroyPipeline(device, vfx.historySimulate, nullptr);
    vkDestroyPipeline(device, vfx.draw, nullptr);
    vkDestroyPipeline(device, vfx.simulate, nullptr);
    vkDestroyRenderPass(device, vfx.pass, nullptr);
    vkDestroyDescriptorPool(device, vfx.pool, nullptr);
    vkDestroyPipelineLayout(device, vfx.layout, nullptr);
    vkDestroyDescriptorSetLayout(device, vfx.binding, nullptr);
    if (vfx.transforms) {
        vmaDestroyBuffer(allocator, vfx.transforms, vfx.memory);
    }
    vfx = {};
}

Result<void> VulkanDevice::Impl::InitVfx() {
    if (vfx.draw) return Ok();
    const Feature features = owner.GetFeatures();
    if (!HasFeature(features, Feature::Compute) || !HasFeature(features, Feature::StorageBuffer)) {
        return Fail("selected graphics queue cannot run burst compute", ErrorCode::UnsupportedPlatform);
    }
    // Failure of a single-object Vulkan creation may leave its out parameter
    // undefined. Publish each handle only on success so cleanup can be retried.
    VkDescriptorSetLayoutBinding storage{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                         VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT, nullptr};
    auto binding = Info<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    binding.bindingCount = 1;
    binding.pBindings = &storage;
    VkDescriptorSetLayout bindingHandle{};
    auto r = Status(vkCreateDescriptorSetLayout(device, &binding, nullptr, &bindingHandle), "burst binding");
    if (!r) return r;
    vfx.binding = bindingHandle;
    const VkPushConstantRange push{kVfxStages, 0, sizeof(HistoryConstants)};
    auto layout = Info<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &vfx.binding;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &push;
    VkPipelineLayout layoutHandle{};
    r = Status(vkCreatePipelineLayout(device, &layout, nullptr, &layoutHandle), "burst pipeline layout");
    if (!r) return r;
    vfx.layout = layoutHandle;

    VkAttachmentDescription color{};
    color.format = VK_FORMAT_R8G8B8A8_UNORM;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = color.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    const VkAttachmentReference ref{0, color.initialLayout};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &ref;
    auto pass = Info<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
    pass.attachmentCount = pass.subpassCount = 1;
    pass.pAttachments = &color;
    pass.pSubpasses = &subpass;
    VkRenderPass passHandle{};
    r = Status(vkCreateRenderPass(device, &pass, nullptr, &passHandle), "burst pass");
    if (!r) return r;
    vfx.pass = passHandle;

    r = CreateVfxStorage(kBurstCapacity * 32u, vfx.transforms, vfx.memory, vfx.pool, vfx.set);
    if (!r) return r;
    return Status(BurstPipelines(device, vfx), "burst pipelines");
}

Result<void> VulkanDevice::Impl::PrepareHistory(LiveVfxTarget& target) {
    if (!vfx.historyDraw) {
        auto r = Status(BurstPipelines(device, vfx, true), "trail pipelines");
        if (!r) {
            vkDestroyPipeline(device, vfx.historyDraw, nullptr);
            vkDestroyPipeline(device, vfx.historySimulate, nullptr);
            vfx.historyDraw = vfx.historySimulate = VK_NULL_HANDLE;
            return r;
        }
    }
    return CreateVfxStorage(2 * kPageBytes, target.history, target.memory, target.pool, target.set);
}

Result<void> VulkanDevice::Impl::CreateVfxStorage(VkDeviceSize size, VkBuffer& destination, VmaAllocation& memory,
                                                  VkDescriptorPool& pool, VkDescriptorSet& set) {
    auto buffer = Info<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    buffer.size = size;
    buffer.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
#if defined(NOVA_LIVE_VFX_PROBE)
    buffer.usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
#endif
    VmaAllocationCreateInfo alloc{};
    alloc.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    VkBuffer transforms{};
    auto r = Status(vmaCreateBuffer(allocator, &buffer, &alloc, &transforms, &memory, nullptr), "burst storage");
    if (!r) return r;
    destination = transforms;
    const VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    auto poolInfo = Info<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    poolInfo.maxSets = poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    VkDescriptorPool poolHandle{};
    r = Status(vkCreateDescriptorPool(device, &poolInfo, nullptr, &poolHandle), "burst descriptor pool");
    if (!r) return r;
    pool = poolHandle;
    auto setInfo = Info<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    setInfo.descriptorPool = pool;
    setInfo.descriptorSetCount = 1;
    setInfo.pSetLayouts = &vfx.binding;
    r = Status(vkAllocateDescriptorSets(device, &setInfo, &set), "burst descriptor");
    if (!r) return r;
    const VkDescriptorBufferInfo bufferInfo{destination, 0, buffer.size};
    auto write = Info<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    write.dstSet = set;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.descriptorCount = 1;
    write.pBufferInfo = &bufferInfo;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    return Ok();
}

Object* VulkanDevice::Impl::FindVfx(u64 instance, u32 generation) {
    for (auto& o : objects) {
        if (o.burst && !o.burst->retiring && o.burst->desc.instanceId == instance &&
            o.burst->desc.playGeneration == generation) {
            return &o;
        }
    }
    return nullptr;
}

void VulkanDevice::Impl::ReapVfx() {
    if (!retryVfxRetire || owner.IsLost()) return;
    retryVfxRetire = false;
    for (auto& o : objects) {
        if (o.burst && o.burst->retiring && !o.burst->queued) {
            // DestroyTexture may immediately reclaim both the object and its
            // framebuffer. A live view or a full deferred queue is retryable.
            o.burst->queued = true;
            if (!owner.DestroyTexture(TextureHandle(o.raw))) {
                o.burst->queued = false;
                retryVfxRetire = true;
            }
        }
    }
}

void VulkanDevice::RetireLiveVfx(u64 instanceId, u32 playGeneration) noexcept {
    if (!m_impl) return;
    if (Object* o = m_impl->FindVfx(instanceId, playGeneration)) {
        o->burst->retiring = true;
        m_impl->retryVfxRetire = true;
        m_impl->ReapVfx();
    }
}

Result<void> VulkanDevice::PrepareLiveVfx(const VulkanVfxDesc& d) noexcept {
    auto r = EnsureOperational();
    if (!r) return r;
    if (!ValidBurst(d)) return Fail("invalid burst", ErrorCode::InvalidArgument);
    auto& p = *m_impl;
    p.ReapVfx();
    if (p.FindVfx(d.instanceId, d.playGeneration)) return Fail("duplicate burst", ErrorCode::DuplicateKey);
    r = p.InitVfx();
    if (!r) {
        p.DropVfx();
        return r;
    }
    TextureDesc desc{};
    desc.format = Format::RGBA8Unorm;
    desc.extent = {d.textureSide, d.textureSide, 1};
    desc.mipLevels = 1;
    desc.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled | TextureUsage::CopySrc;
    void* storage = m_allocator.AllocateRaw(sizeof(LiveVfxTarget), alignof(LiveVfxTarget));
    if (!storage) return Fail("burst lease", ErrorCode::OutOfMemory);
    const auto texture = CreateTexture(desc);
    if (!texture) {
        m_allocator.DeallocateRaw(storage, sizeof(LiveVfxTarget), alignof(LiveVfxTarget));
        return texture.GetError();
    }
    const auto handle = texture.Value();
    auto* o = p.Find(ResourceKind::Texture, handle.value);
    o->burst = new (storage) LiveVfxTarget{d};
    if (d.historyCapacity) {
        r = p.PrepareHistory(*o->burst);
        if (!r) {
            RetireLiveVfx(d.instanceId, d.playGeneration);
            return r;
        }
    }
    // Reserve tracking before any native submission so publish cannot fail.
    ErrorCode code{};
    auto* record = m_textures.Find(handle, code);
    if (!record || !record->writtenRegions.Reserve(1)) {
        RetireLiveVfx(d.instanceId, d.playGeneration);
        return Fail("burst texture tracking", ErrorCode::OutOfMemory);
    }
    auto view = Info<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    view.image = o->image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = VK_FORMAT_R8G8B8A8_UNORM;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView imageView{};
    r = p.Status(vkCreateImageView(p.device, &view, nullptr, &imageView), "burst target view");
    if (r) {
        o->view = imageView;
        auto fb = Info<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
        fb.renderPass = p.vfx.pass;
        fb.attachmentCount = fb.layers = 1;
        fb.pAttachments = &o->view;
        fb.width = fb.height = d.textureSide;
        VkFramebuffer target{};
        r = p.Status(vkCreateFramebuffer(p.device, &fb, nullptr, &target), "burst framebuffer");
        if (r) o->burst->framebuffer = target;
    }
    if (!r) RetireLiveVfx(d.instanceId, d.playGeneration);
    return r;
}

Result<TextureHandle> VulkanDevice::DispatchLiveVfx(const VulkanVfxDesc& d) noexcept {
    auto r = EnsureOperational();
    if (!r) return r.GetError();
    auto& p = *m_impl;
    auto* o = p.FindVfx(d.instanceId, d.playGeneration);
    if (!o || !ValidBurst(d) || !SameBurst(o->burst->desc, d) || m_lastSubmittedValue == UINT64_MAX) {
        return Fail<TextureHandle>("stale or invalid burst", ErrorCode::InvalidState);
    }
    const TextureHandle handle(o->raw);
    if (!GetTextureDesc(handle)) return Fail<TextureHandle>("retired burst", ErrorCode::InvalidHandle);
    VkCommandBuffer cmd{};
    r = p.Begin(cmd);
    if (!r) return r.GetError();
    r = p.Use(cmd, *o, kColor);
    if (!r) return r.GetError();

    const auto& shared = p.vfx;
    auto& lease = *o->burst;
    const bool history = d.historyCapacity != 0;
    const auto set = history ? lease.set : shared.set;
    const u32 reset = lease.lastStep == UINT32_MAX || d.step < lease.lastStep;
    const u32 candidate = lease.page ^ 1u;
    const float side = static_cast<float>(d.textureSide);
    // History lives with the lease. Stateless quads reuse device scratch.
    // Serialize the next write after both previous compute and vertex reads.
    auto sync = Info<VkBufferMemoryBarrier>(VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER);
    sync.srcQueueFamilyIndex = sync.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    sync.buffer = history ? lease.history : shared.transforms;
    sync.size = VK_WHOLE_SIZE;
    sync.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    sync.dstAccessMask = history ? sync.srcAccessMask : VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 1, &sync, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, history ? shared.historySimulate : shared.simulate);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, shared.layout, 0, 1, &set, 0, nullptr);
    if (history) {
        const HistoryConstants constants{d.velocityX, d.velocityY, d.speedLimit, side, d.historyWidth,
                                         d.historySpacing, d.historyCapacity, d.historyLifetimeSteps,
                                         d.firstStep, d.lifetimeSteps, d.stepHz, d.keepTail ? 1u : 0u,
                                         static_cast<u32>(d.step), reset, candidate};
        vkCmdPushConstants(cmd, shared.layout, kVfxStages, 0, sizeof(constants), &constants);
    } else {
        const bool alive = d.step >= d.firstStep;
        const float age = alive ? static_cast<float>(d.step - d.firstStep) / d.stepHz : 0.0f;
        const BurstConstants constants{d.velocityX, d.velocityY, d.speedLimit, d.angularVelocity,
                                       alive ? d.sizeX : 0.0f, alive ? d.sizeY : 0.0f, age, side, d.particleCount};
        vkCmdPushConstants(cmd, shared.layout, kVfxStages, 0, sizeof(constants), &constants);
    }
    vkCmdDispatch(cmd, (d.particleCount + 63) / 64, 1, 1);
    sync.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    sync.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                         0, 0, nullptr, 1, &sync, 0, nullptr);
    p.log.bufferBarriers += 2;

    const VkClearValue clear{};
    auto pass = Info<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
    pass.renderPass = shared.pass;
    pass.framebuffer = o->burst->framebuffer;
    pass.renderArea.extent = {d.textureSide, d.textureSide};
    pass.clearValueCount = 1;
    pass.pClearValues = &clear;
    vkCmdBeginRenderPass(cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, history ? shared.historyDraw : shared.draw);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shared.layout, 0, 1, &set, 0, nullptr);
    const VkViewport viewport{0, 0, side, side, 0, 1};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &pass.renderArea);
    vkCmdDraw(cmd, 4, history ? d.historyCapacity - 1 : d.particleCount, 0, 0);
    vkCmdEndRenderPass(cmd);
    o->nextValid = true;
    o->nextUploadedRows = d.textureSide;
    o->nextSampledUpload = false;
#if defined(NOVA_LIVE_VFX_PROBE)
    if (history && p.rejectHistory) {
        p.rejectHistory = false;
        return Fail<TextureHandle>("probe rejected recorded trail", ErrorCode::InvalidState);
    }
#endif
    r = p.Send(cmd, m_lastSubmittedValue + 1, false);
    if (!r) return r.GetError();
    if (history) {
        lease.page = candidate;
        lease.lastStep = static_cast<u32>(d.step);
    }
    m_lastSubmittedToken = {++m_lastSubmittedValue, m_epoch};
    ClearResourceContentsInvalidated(ResourceKind::Texture, handle.value);
    RecordCommittedTextureWrite(handle, 0, 0, TextureAspect::Color, {}, o->desc.extent);
    return handle;
}

#if defined(NOVA_LIVE_VFX_PROBE)
void VulkanDevice::RejectNextHistorySubmit() noexcept {
    m_impl->rejectHistory = true;
}

Result<void> VulkanDevice::ReadLiveVfxHistory(const VulkanVfxDesc& d, VulkanTrailPage& page) noexcept {
    static_assert(sizeof(page) == kPageBytes && offsetof(VulkanTrailPage, points) == 16);
    auto r = EnsureOperational();
    if (!r) return r;
    auto& p = *m_impl;
    auto* o = p.FindVfx(d.instanceId, d.playGeneration);
    if (!o || !SameBurst(o->burst->desc, d) || o->burst->lastStep == UINT32_MAX ||
        p.current.valid || m_lastSubmittedValue == UINT64_MAX) return Fail("unavailable history");
    const auto& lease = *o->burst;
    BufferDesc desc{};
    desc.size = kPageBytes;
    desc.usage = BufferUsage::MapRead | BufferUsage::CopyDst;
    desc.memory = MemoryType::GPUToCPU;
    auto buffer = CreateBuffer(desc);
    if (!buffer) return buffer.GetError();
    auto* dst = p.Find(ResourceKind::Buffer, buffer.Value().value);
    VkCommandBuffer cmd{};
    r = p.Begin(cmd);
    if (r) {
        auto sync = Info<VkBufferMemoryBarrier>(VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER);
        sync.srcQueueFamilyIndex = sync.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        sync.buffer = lease.history;
        sync.size = VK_WHOLE_SIZE;
        sync.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        sync.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 1, &sync, 0, nullptr);
        const VkBufferCopy copy{lease.page * kPageBytes, 0, kPageBytes};
        vkCmdCopyBuffer(cmd, lease.history, dst->buffer, 1, &copy);
        dst->next = kTransferWrite;
        r = p.Use(cmd, *dst, {PipelineStage::Host, AccessFlags::MemoryRead, ResourceLayout::General});
    }
    if (r) r = p.Send(cmd, m_lastSubmittedValue + 1, false);
    if (r) {
        m_lastSubmittedToken = {++m_lastSubmittedValue, m_epoch};
        r = p.Wait(m_lastSubmittedValue);
    }
    if (r) r = p.Status(vmaInvalidateAllocation(p.allocator, dst->allocation, 0, VK_WHOLE_SIZE), "invalidate history");
    if (r) {
        VmaAllocationInfo a{};
        vmaGetAllocationInfo(p.allocator, dst->allocation, &a);
        memcpy(&page, a.pMappedData, sizeof(page));
    }
    auto released = DestroyBuffer(buffer.Value());
    return r ? released : r;
}
#endif
