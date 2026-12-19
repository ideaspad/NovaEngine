// Included by vulkan_device.cpp inside nova::rhi. Both paths consume RHI masks directly.
namespace {
template <class Mask> struct BarrierBit {
    Mask bit;
    u64 sync2;
    u32 legacy;
};

constexpr BarrierBit<PipelineStage> kBarrierStages[] = {
    {PipelineStage::TopOfPipe, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT},
    {PipelineStage::VertexInput, VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT},
    {PipelineStage::VertexShader, VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT},
    {PipelineStage::FragmentShader, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT},
    {PipelineStage::ColorAttachmentOutput, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT},
    {PipelineStage::DepthStencilAttachment,
     VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
     VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT},
    {PipelineStage::ComputeShader, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT},
    {PipelineStage::Transfer, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT},
    {PipelineStage::Host, VK_PIPELINE_STAGE_2_HOST_BIT, VK_PIPELINE_STAGE_HOST_BIT},
    {PipelineStage::DrawIndirect, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT},
};

// Sampled/storage bits exceed the legacy mask width. Vulkan 1.1 uses coarser shader accesses.
constexpr BarrierBit<AccessFlags> kBarrierAccess[] = {
    {AccessFlags::VertexBufferRead, VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT, VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT},
    {AccessFlags::IndexBufferRead, VK_ACCESS_2_INDEX_READ_BIT, VK_ACCESS_INDEX_READ_BIT},
    {AccessFlags::UniformRead, VK_ACCESS_2_UNIFORM_READ_BIT, VK_ACCESS_UNIFORM_READ_BIT},
    {AccessFlags::SampledTextureRead, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_ACCESS_SHADER_READ_BIT},
    {AccessFlags::StorageRead, VK_ACCESS_2_SHADER_STORAGE_READ_BIT, VK_ACCESS_SHADER_READ_BIT},
    {AccessFlags::StorageWrite, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_ACCESS_SHADER_WRITE_BIT},
    {AccessFlags::ColorAttachmentRead, VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT},
    {AccessFlags::ColorAttachmentWrite, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT},
    {AccessFlags::DepthStencilRead, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
     VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT},
    {AccessFlags::DepthStencilWrite, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
     VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT},
    {AccessFlags::TransferRead, VK_ACCESS_2_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT},
    {AccessFlags::TransferWrite, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT},
    {AccessFlags::IndirectRead, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT},
    {AccessFlags::MemoryRead, VK_ACCESS_2_MEMORY_READ_BIT, VK_ACCESS_MEMORY_READ_BIT},
    {AccessFlags::MemoryWrite, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_WRITE_BIT},
    {AccessFlags::HostRead, VK_ACCESS_2_HOST_READ_BIT, VK_ACCESS_HOST_READ_BIT},
};

template <class Mask, size_t N>
constexpr bool MapBarrierBits(Mask mask, const BarrierBit<Mask> (&map)[N], u64& sync2, u32& legacy) {
    u64 remaining = static_cast<u64>(mask);
    sync2 = 0;
    legacy = 0;
    for (const auto& entry : map) {
        const u64 bit = static_cast<u64>(entry.bit);
        if (remaining & bit) {
            sync2 |= entry.sync2;
            legacy |= entry.legacy;
            remaining &= ~bit;
        }
    }
    return remaining == 0;
}

struct BarrierScope {
    VkPipelineStageFlags2 stages{};
    VkAccessFlags2 access{};
    VkPipelineStageFlags legacyStages{};
    VkAccessFlags legacyAccess{};

    constexpr bool Map(PipelineStage stageMask, AccessFlags accessMask, bool source) {
        if (!MapBarrierBits(stageMask, kBarrierStages, stages, legacyStages) ||
            !MapBarrierBits(accessMask, kBarrierAccess, access, legacyAccess))
            return false;
        if (stageMask == PipelineStage::AllCommands) {
            stages = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            legacyStages = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        } else if (stageMask == PipelineStage::None) {
            // Synchronization2 permits NONE. The first/second legacy scopes must be nonzero.
            legacyStages = source ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
            return accessMask == AccessFlags::None;
        }
        return true;
    }
};

// A newly registered graph view can be seeded as CopyDst even though
// EncodePass already made this very upload visible to vertex/fragment reads.
// Only reconcile the repeated read of an intact upload on the same object.
constexpr bool RepeatedUploadRead(bool external, bool valid, bool sampledUpload,
                                  ResourceLayout physical, const Barrier& b) {
    return !external && valid && sampledUpload && physical == ResourceLayout::ShaderReadOnly &&
           b.oldLayout == ResourceLayout::CopyDst && b.newLayout == ResourceLayout::ShaderReadOnly &&
           b.srcStageMask == PipelineStage::Transfer && b.srcAccessMask == AccessFlags::TransferWrite &&
           b.dstStageMask == PipelineStage::AllCommands && b.dstAccessMask == AccessFlags::MemoryRead;
}
#include "test_vulkan_barriers.inc"

VkImageLayout Layout(ResourceLayout layout) {
    constexpr VkImageLayout map[] = {VK_IMAGE_LAYOUT_UNDEFINED,
                                     VK_IMAGE_LAYOUT_GENERAL,
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                     VK_IMAGE_LAYOUT_PRESENT_SRC_KHR};
    const u32 index = static_cast<u32>(layout);
    return index < sizeof(map) / sizeof(map[0]) ? map[index] : VK_IMAGE_LAYOUT_UNDEFINED;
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
    if (!o || (!o->image && !o->buffer) || b.oldLayout > ResourceLayout::Present ||
        b.newLayout > ResourceLayout::Present)
        return Fail("invalid barrier resource");
    BarrierScope src{}, dst{};
    if (!src.Map(b.srcStageMask, b.srcAccessMask, true) || !dst.Map(b.dstStageMask, b.dstAccessMask, false))
        return Fail("unsupported barrier stage or access mask", ErrorCode::InvalidArgument);
    if (o->image) {
        if (RepeatedUploadRead(o->external, o->nextValid, o->nextSampledUpload, o->next.layout, b)) {
            // Keep all subresource checks and the destination scope. Reissue
            // the dependency with the actual physical source layout/visibility.
            Barrier read = b;
            read.oldLayout = o->next.layout;
            read.srcStageMask = o->next.stages;
            read.srcAccessMask = o->next.access;
            return Barrier2(cmd, read);
        }
        if (b.oldLayout != o->next.layout || b.newLayout == ResourceLayout::Undefined || b.baseMipLevel ||
            b.baseArrayLayer || b.mipLevelCount != 1 || b.layerCount != 1 ||
            (o->external && current.texture.value != o->raw) ||
            (!o->external && b.newLayout == ResourceLayout::Present))
            return Fail("invalid image transition");
    } else {
        const auto desc = owner.GetBufferDesc(BufferHandle(o->raw));
        if (desc.IsErr() || b.bufferOffset >= desc.Value().size || b.bufferSize > desc.Value().size - b.bufferOffset)
            return Fail("buffer barrier bounds");
    }
    auto fill = [&](auto& image, auto& buffer) {
        if (o->image) {
            image.srcQueueFamilyIndex = image.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            image.image = o->image;
            image.subresourceRange = {Aspect(o->desc.format), 0, 1, 0, 1};
            image.oldLayout = Layout(b.oldLayout);
            image.newLayout = Layout(b.newLayout);
        } else {
            buffer.srcQueueFamilyIndex = buffer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            buffer.buffer = o->buffer;
            buffer.offset = b.bufferOffset;
            buffer.size = b.bufferSize ? b.bufferSize : VK_WHOLE_SIZE;
        }
    };
    if (enhanced) {
        if (!pipelineBarrier2)
            return Fail("missing synchronization2 dispatch");
        auto image = Info<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
        auto buffer = Info<VkBufferMemoryBarrier2>(VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2);
        fill(image, buffer);
        image.srcStageMask = buffer.srcStageMask = src.stages;
        image.dstStageMask = buffer.dstStageMask = dst.stages;
        image.srcAccessMask = buffer.srcAccessMask = src.access;
        image.dstAccessMask = buffer.dstAccessMask = dst.access;
        auto dep = Info<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
        if (o->image) {
            dep.imageMemoryBarrierCount = 1;
            dep.pImageMemoryBarriers = &image;
        } else {
            dep.bufferMemoryBarrierCount = 1;
            dep.pBufferMemoryBarriers = &buffer;
        }
        pipelineBarrier2(cmd, &dep);
    } else {
        auto image = Info<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
        auto buffer = Info<VkBufferMemoryBarrier>(VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER);
        fill(image, buffer);
        image.srcAccessMask = buffer.srcAccessMask = src.legacyAccess;
        image.dstAccessMask = buffer.dstAccessMask = dst.legacyAccess;
        vkCmdPipelineBarrier(cmd, src.legacyStages, dst.legacyStages, 0, 0, nullptr, o->image ? 0u : 1u,
                             o->image ? nullptr : &buffer, o->image ? 1u : 0u, o->image ? &image : nullptr);
    }
    if (o->image)
        ++log.imageBarriers;
    else
        ++log.bufferBarriers;
    if (o->image) {
        o->nextSampledUpload = b.newLayout == ResourceLayout::ShaderReadOnly &&
            (b.oldLayout == ResourceLayout::CopyDst || o->nextSampledUpload);
    }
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
