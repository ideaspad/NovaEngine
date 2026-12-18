// Included in nova::rhi after the resource state and barrier helpers.
namespace {
struct LegacyPass {
    VkRenderPass pass{};
    VkFramebuffer framebuffer{};
    LegacyPass* next = nullptr;
};

// Only called after completion or abandonment of the recording. The views
// belong to the normal RHI retirement queue, never to the framebuffer.
void ReleaseLegacyPasses(VkDevice device, AllocatorContext allocator, Frame& frame) {
    while (frame.passes) {
        LegacyPass* node = frame.passes;
        frame.passes = node->next;
        vkDestroyFramebuffer(device, node->framebuffer, nullptr);
        vkDestroyRenderPass(device, node->pass, nullptr);
        node->~LegacyPass();
        (void)allocator.DeallocateRaw(node, sizeof(LegacyPass), alignof(LegacyPass));
    }
}

// One subpass, color slots first and a single optional depth/stencil slot.
// Pipeline creation uses the same format/sample signature as recording.
// The attachment actions do not participate in render pass compatibility.
struct LegacyPassDesc {
    VkAttachmentDescription attachments[kMaxRenderPassColorAttachments + 1]{};
    VkAttachmentReference refs[kMaxRenderPassColorAttachments + 1]{};
    u32 colors = 0;
    bool depth = false;

    void Set(u32 index, VkFormat format, const VkRenderingAttachmentInfo* target = nullptr,
             const VkRenderingAttachmentInfo* stencil = nullptr) {
        auto& a = attachments[index];
        a.format = format;
        a.samples = VK_SAMPLE_COUNT_1_BIT;
        a.loadOp = target ? target->loadOp : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        a.storeOp = target ? target->storeOp : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a.stencilLoadOp = stencil ? stencil->loadOp : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        a.stencilStoreOp = stencil ? stencil->storeOp : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        // Use() emits both the transition and the dependency outside the pass.
        a.initialLayout = a.finalLayout = Layout(index == colors ? kDepth.layout : kColor.layout);
        refs[index] = {index, a.initialLayout};
    }

    VkResult Create(VkDevice device, VkRenderPass& result) const {
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = colors;
        subpass.pColorAttachments = colors ? refs : nullptr;
        subpass.pDepthStencilAttachment = depth ? refs + colors : nullptr;
        auto ci = Info<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
        ci.attachmentCount = colors + u32(depth);
        ci.pAttachments = attachments;
        ci.subpassCount = 1;
        ci.pSubpasses = &subpass;
        return vkCreateRenderPass(device, &ci, nullptr, &result);
    }
};
} // namespace

Result<void> VulkanDevice::Impl::BuildPipeline(Object& o, const RenderPipelineDesc& d, const RenderPipelineInfo& info) {
    if (d.sampleCount != 1 || d.depthStencil.stencilEnabled || d.colorTargets.Size() > 4) {
        return Fail("unsupported raster state", ErrorCode::UnsupportedPlatform);
    }
    o.key = info.key;
    o.count = info.colorTargetCount;
    o.depth = Native(info.depthFormat);
    if (o.count != d.colorTargets.Size() || (info.depthFormat != Format::Undefined && !o.depth) ||
        (!o.count && !o.depth)) {
        return Fail("invalid attachment signature", ErrorCode::UnsupportedPlatform);
    }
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
    if (IsStencilFormat(info.depthFormat)) {
        rendering.stencilAttachmentFormat = o.depth;
    }
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (u32 i = 0; i < 2; ++i) {
        auto* shader = Find(ResourceKind::ShaderModule, i ? d.fragmentShader.value : d.vertexShader.value);
        if (!shader || !shader->shader) {
            return Fail("stale shader module", ErrorCode::InvalidHandle);
        }
        stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].module = shader->shader;
        stages[i].pName = shader->entry;
        stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
    }
    VkVertexInputBindingDescription buffers[kDefaultMaxVertexBuffers]{};
    VkVertexInputAttributeDescription attributes[kDefaultMaxVertexAttributes]{};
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
        const VkFormat vkFormat = NativeVertexFormat(a.format);
        if (vkFormat == VK_FORMAT_UNDEFINED) {
            return Fail("unsupported vertex format", ErrorCode::UnsupportedPlatform);
        }
        attributes[vi.vertexAttributeDescriptionCount++] = {a.location, a.bufferSlot, vkFormat, u32(a.offset)};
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
    ci.pNext = enhanced ? &rendering : nullptr;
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
    auto* layout = Find(ResourceKind::PipelineLayout, d.layout.value);
    if (!layout || !layout->pipelineLayout) {
        return Fail("stale pipeline layout", ErrorCode::InvalidHandle);
    }
    ci.layout = layout->pipelineLayout;
    if (!enhanced) {
        LegacyPassDesc signature{};
        signature.colors = o.count;
        signature.depth = o.depth != VK_FORMAT_UNDEFINED;
        for (u32 i = 0; i < o.count; ++i) {
            signature.Set(i, o.colors[i]);
        }
        if (signature.depth) {
            signature.Set(o.count, o.depth);
        }
        auto passResult = Status(signature.Create(device, ci.renderPass), "pipeline render pass");
        if (passResult.IsErr()) {
            return passResult;
        }
    }
    VkPipeline pipeline{};
    const VkResult created = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &ci, nullptr, &pipeline);
    // Only a compatible pass is needed at draw time. This temporary handle
    // has never been recorded in a command buffer.
    if (ci.renderPass) {
        vkDestroyRenderPass(device, ci.renderPass, nullptr);
    }
    auto r = Status(created, "graphics pipeline");
    if (r.IsOk()) {
        o.pipeline = pipeline;
        ++log.pipelines;
    } else if (pipeline) {
        vkDestroyPipeline(device, pipeline, nullptr);
    }
    return r;
}

// Pre-scan sampled views and vertex/index inputs. All transitions must be
// outside the render pass, including bindings first encountered mid-pass.
Result<void> VulkanDevice::Impl::EncodePass(VkCommandBuffer cmd, const CommandBeginRenderPassPayload& pass,
                                            CommandStreamReader reader) {
    const u32 count = pass.colorCount + pass.hasDepth;
    if (!count || pass.colorCount > kMaxRenderPassColorAttachments || pass.hasDepth > 1) {
        return Fail("invalid attachment count");
    }
    auto rendering = Info<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
    VkRenderingAttachmentInfo stencil{};
    VkRenderingAttachmentInfo targets[5]{};
    Object* attachments[5]{};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = pass.colorCount;
    rendering.pColorAttachments = targets;
    if (pass.hasDepth) {
        rendering.pDepthAttachment = targets + pass.colorCount;
    }
    for (u32 i = 0; i < count; ++i) {
        bool depth = i == pass.colorCount;
        const auto& d = pass.depthAttachment;
        const auto& c = pass.colorAttachments[depth ? 0 : i];
        auto* view = Find(ResourceKind::TextureView, depth ? d.view.value : c.view.value);
        if (!view || !view->texture || !view->view || (!depth && c.resolveTarget) || (depth && d.depthReadOnly)) {
            return Fail("unsupported attachment");
        }
        Object& t = *view->texture;
        if (t.desc.sampleCount != 1) {
            return Fail("multisample attachment unsupported", ErrorCode::UnsupportedPlatform);
        }
        const auto& extent = t.desc.extent;
        if (!extent.width || !extent.height ||
            (i && (extent.width != rendering.renderArea.extent.width ||
                   extent.height != rendering.renderArea.extent.height))) {
            return Fail("incompatible attachment extent");
        }
        for (u32 j = 0; j < i; ++j) {
            if (attachments[j] == &t) {
                return Fail("aliased attachment");
            }
        }
        attachments[i] = &t;
        if (t.external && current.texture.value != t.raw) {
            return Fail("unacquired swapchain image");
        }
        if (!Native(t.desc.format) || IsDepthFormat(t.desc.format) != depth ||
            !HasUsage(t.desc.usage, depth ? TextureUsage::DepthStencilAttachment : TextureUsage::ColorAttachment)) {
            return Fail("attachment format");
        }
        auto& a = targets[i];
        a.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        a.imageView = view->view;
        a.imageLayout = Layout(depth ? kDepth.layout : kColor.layout);
        const LoadOp load = depth ? d.depthLoadOp : c.loadOp;
        const StoreOp store = depth ? d.depthStoreOp : c.storeOp;
        if (load > LoadOp::Discard || store > StoreOp::Discard) {
            return Fail("invalid attachment action");
        }
        a.loadOp = VkAttachmentLoadOp(load);
        a.storeOp = VkAttachmentStoreOp(store);
        if (a.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD && !t.nextValid) {
            return Fail("load before initialization");
        }
        if (depth) {
            a.clearValue.depthStencil = {d.depthClearValue, d.stencilClearValue};
            if (IsStencilFormat(t.desc.format)) {
                if (d.stencilLoadOp > LoadOp::Discard || d.stencilStoreOp > StoreOp::Discard ||
                    (d.stencilLoadOp == LoadOp::Load && !t.nextStencilValid)) {
                    return Fail("invalid stencil load/store or uninitialized stencil");
                }
                stencil = a;
                stencil.loadOp = VkAttachmentLoadOp(d.stencilLoadOp);
                stencil.storeOp = VkAttachmentStoreOp(d.stencilStoreOp);
                rendering.pStencilAttachment = &stencil;
                t.nextStencilValid = d.stencilStoreOp == StoreOp::Store && d.stencilLoadOp != LoadOp::Discard;
            }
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
        if (record.op == CommandOp::SetPipeline) {
            CommandSetPipelinePayload binding{};
            if (!record.ReadPayload(binding)) {
                return Fail("invalid pipeline binding", ErrorCode::InvalidArgument, reader.Index());
            }
            auto* pipeline = Find(ResourceKind::RenderPipeline, binding.pipeline.value);
            const VkFormat depth = pass.hasDepth ? Native(attachments[pass.colorCount]->desc.format)
                                                  : VK_FORMAT_UNDEFINED;
            if (!pipeline || !pipeline->pipeline || pipeline->count != pass.colorCount || pipeline->depth != depth) {
                return Fail("pipeline and render pass incompatible", ErrorCode::InvalidState, reader.Index());
            }
            for (u32 i = 0; i < pass.colorCount; ++i) {
                if (pipeline->colors[i] != Native(attachments[i]->desc.format)) {
                    return Fail("pipeline color format mismatch", ErrorCode::InvalidState, reader.Index());
                }
            }
        } else if (record.op == CommandOp::SetBindGroup) {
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
            const bool vertex = record.op == CommandOp::SetVertexBuffer;
            CommandSetVertexBufferPayload vb{};
            CommandSetIndexBufferPayload ib{};
            if (!(vertex ? record.ReadPayload(vb) : record.ReadPayload(ib))) {
                return Fail("invalid vertex or index binding", ErrorCode::InvalidArgument, reader.Index());
            }
            const auto handle = vertex ? vb.buffer : ib.buffer;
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
    if (record.op != CommandOp::EndRenderPass) {
        return Fail("unclosed render pass", ErrorCode::InvalidState, reader.Index());
    }
    if (enhanced) {
        beginRendering(cmd, &rendering);
    } else {
        LegacyPassDesc desc{};
        desc.colors = pass.colorCount;
        desc.depth = pass.hasDepth != 0;
        VkImageView views[kMaxRenderPassColorAttachments + 1]{};
        VkClearValue clear[kMaxRenderPassColorAttachments + 1]{};
        for (u32 i = 0; i < count; ++i) {
            desc.Set(i, Native(attachments[i]->desc.format), &targets[i],
                     i == desc.colors ? rendering.pStencilAttachment : nullptr);
            views[i] = targets[i].imageView;
            clear[i] = targets[i].clearValue;
        }
        VkRenderPass nativePass{};
        auto result = Status(desc.Create(device, nativePass), "create render pass");
        if (result.IsErr()) {
            return result;
        }
        auto fb = Info<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
        fb.renderPass = nativePass;
        fb.attachmentCount = count;
        fb.pAttachments = views;
        fb.width = rendering.renderArea.extent.width;
        fb.height = rendering.renderArea.extent.height;
        fb.layers = 1;
        VkFramebuffer framebuffer{};
        auto created = Status(vkCreateFramebuffer(device, &fb, nullptr, &framebuffer), "create framebuffer");
        if (created.IsErr()) {
            vkDestroyRenderPass(device, nativePass, nullptr);
            return created;
        }
        void* storage = owner.m_allocator.AllocateRaw(sizeof(LegacyPass), alignof(LegacyPass));
        if (!storage) {
            vkDestroyFramebuffer(device, framebuffer, nullptr);
            vkDestroyRenderPass(device, nativePass, nullptr);
            return Fail("retain render pass", ErrorCode::OutOfMemory);
        }
        auto& frame = frames[slot];
        frame.passes = ::new (storage) LegacyPass{nativePass, framebuffer, frame.passes};
        auto begin = Info<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
        begin.renderPass = nativePass;
        begin.framebuffer = framebuffer;
        begin.renderArea = rendering.renderArea;
        begin.clearValueCount = count;
        begin.pClearValues = clear;
        vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    }
    float height = float(rendering.renderArea.extent.height);
    VkViewport vp{0, height, float(rendering.renderArea.extent.width), -height, 0, 1};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &rendering.renderArea);
    return Ok();
}
