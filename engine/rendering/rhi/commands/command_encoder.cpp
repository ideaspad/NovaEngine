#include "commands/command_encoder.hpp"

#include <atomic>
#include <utility>

#include "device/device_base.hpp"
#include "hash/hash.hpp"
#include "resources/format.hpp"
#include "resources/descriptors.hpp"

namespace nova::rhi {

namespace {

#if defined(__clang__) || defined(__GNUC__)
#define NOVA_RHI_NOINLINE [[gnu::noinline]]
#elif defined(_MSC_VER)
#define NOVA_RHI_NOINLINE [[msvc::noinline]]
#else
#define NOVA_RHI_NOINLINE
#endif

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
#define NOVA_RHI_ENC_MSG(lit) ""
#else
#define NOVA_RHI_ENC_MSG(lit) lit
#endif

[[nodiscard]] NOVA_RHI_NOINLINE Error MakeEncoderError(ErrorCode code, const char* domain, const char* message,
                                                       u32 position) noexcept {
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
    (void)domain;
    (void)message;
    return Error{code, StringView(), StringView(), position};
#else
    return Error{code, StringView(domain), StringView(message), position};
#endif
}

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
[[nodiscard]] NOVA_RHI_NOINLINE Result<void> FailEncoderShipping(ErrorCode code, u32 position) noexcept {
    return Result<void>::Failure(Error{code, StringView(), StringView(), position});
}
#endif

std::atomic<u64> g_commandBufferIdCounter{0};

[[nodiscard]] bool IsFinite(float value) noexcept {
    u32 bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    return (bits & 0x7F800000u) != 0x7F800000u;
}

[[nodiscard]] bool IsLoadOpValid(LoadOp op) noexcept {
    return static_cast<u8>(op) <= static_cast<u8>(LoadOp::Discard);
}
[[nodiscard]] bool IsStoreOpValid(StoreOp op) noexcept {
    return static_cast<u8>(op) <= static_cast<u8>(StoreOp::Discard);
}
[[nodiscard]] bool IsIndexFormatValid(IndexFormat format) noexcept {
    return static_cast<u8>(format) <= static_cast<u8>(IndexFormat::Uint32);
}
[[nodiscard]] bool MulAddU64(u64 a, u64 b, u64 c, u64& out) noexcept {
    if (a != 0 && b > UINT64_MAX / a) {
        return false;
    }
    const u64 product = a * b;
    if (c > UINT64_MAX - product) {
        return false;
    }
    out = product + c;
    return true;
}
[[nodiscard]] bool AddU64(u64 a, u64 b, u64& out) noexcept {
    if (b > UINT64_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

struct PendingAttachmentRecords {
    FixedArray<CommandUsageRecord, 12> usages{};
    FixedArray<CommandReference, 12> references{};
    u32 usageCount = 0;
    u32 referenceCount = 0;

    void AddUsage(ResourceKind kind, u64 handle, bool reads, bool writes) noexcept {
        if (usageCount < usages.Size()) {
            CommandUsageRecord record;
            record.kind = kind;
            record.handle = handle;
            record.reads = reads;
            record.writes = writes;
            usages[usageCount++] = record;
        }
    }
    void AddReference(ResourceKind kind, u64 handle) noexcept {
        if (referenceCount < references.Size()) {
            CommandReference reference;
            reference.kind = kind;
            reference.handle = handle;
            references[referenceCount++] = reference;
        }
    }
};

[[nodiscard]] bool SameAllocator(AllocatorContext a, AllocatorContext b) noexcept {
    return a.instanceId != 0 && a.instanceId == b.instanceId && a.state == b.state &&
           a.allocate == b.allocate && a.deallocate == b.deallocate;
}

[[nodiscard]] size_t NextGrowthCapacity(size_t current, size_t needed, size_t minCapacity) noexcept {
    size_t next = current >= minCapacity ? current : minCapacity;
    while (next < needed) {
        if (next > (static_cast<size_t>(UINT32_MAX) / 2u)) {
            return needed;
        }
        next *= 2u;
    }
    return next;
}

// Reserve metadata before appending a command. Once appended the stream cannot
// roll back, so all following metadata writes must fit without allocation.
template <typename T>
[[nodiscard]] bool ReserveRecords(detail::PodVec<T>& records, size_t count) noexcept {
    if (count <= records.Capacity() - records.Size()) {
        return true;
    }
    if (count > SIZE_MAX - records.Size()) {
        return false;
    }
    return records.Reserve(NextGrowthCapacity(records.Capacity(), records.Size() + count, 128u));
}

[[nodiscard]] Result<void> ReserveDrawUsages(detail::PodVec<CommandUsageRecord>& usages, IDevice& device,
                                             const bool* bound, const BindGroupHandle* groups,
                                             size_t bufferCount, u32 position) noexcept {
    // Each slot and each bind group entry contributes at most one usage.
    // Only look up group sizes near the capacity boundary.
    const u64 upperBound = bufferCount + static_cast<u64>(kEncoderMaxBindGroups) *
                                               device.GetLimits().maxBindingsPerBindGroup;
    if (upperBound <= usages.Capacity() - usages.Size()) {
        return Result<void>::Success();
    }
    u64 count = bufferCount;
    for (u32 group = 0; group < kEncoderMaxBindGroups; ++group) {
        if (bound[group]) {
            const auto entries = device.GetBindGroupEntries(groups[group]);
            if (entries.IsErr()) {
                return Result<void>::Failure(entries.GetError());
            }
            count += entries.Value()->Size();
        }
    }
    if (count > SIZE_MAX || !ReserveRecords(usages, static_cast<size_t>(count))) {
        return Result<void>::Failure(MakeEncoderError(ErrorCode::OutOfMemory, NOVA_RHI_ENC_MSG("RHI.CommandEncoder"),
                                                      NOVA_RHI_ENC_MSG("draw usage allocation failed"), position));
    }
    return Result<void>::Success();
}

[[nodiscard]] bool UsesBufferSlot(const RenderPipelineInfo& info, u32 slot) noexcept {
    for (size_t i = 0; i < info.vertexAttributes.Size(); ++i) {
        if (info.vertexAttributes.TryGet(i)->bufferSlot == slot) {
            return true;
        }
    }
    return false;
}

} // namespace

NOVA_RHI_NOINLINE Result<void> CommandEncoder::Fail(ErrorCode code, const char* message, u32 position) noexcept {
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
    (void)message;
    return Result<void>::Failure(Error{code, StringView(), StringView(), position});
#else
    return Result<void>::Failure(Error{code, StringView("RHI.CommandEncoder"), StringView(message), position});
#endif
}

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
#define Fail(code, message, position) FailEncoderShipping((code), (position))
#endif

Result<void> CommandEncoder::Initialize(IDevice& device, AllocatorContext allocator,
                                        const CommandEncoderDescriptor& desc) noexcept {
    if (!allocator.IsValid() || desc.arenaCapacityBytes < kCommandRecordAlignment || desc.commandLimit == 0) {
        return Fail(ErrorCode::InvalidArgument, "invalid command encoder descriptor or allocator", 0);
    }
    const bool reuse = m_initialized && SameAllocator(m_allocator, allocator);
    if (reuse) {
        if ((m_usage.Capacity() < 128u && !m_usage.Reserve(128u)) ||
            (m_barriers.Capacity() < 64u && !m_barriers.Reserve(64u)) ||
            (m_references.Capacity() < 128u && !m_references.Reserve(128u))) {
            return Fail(ErrorCode::OutOfMemory, "command encoder metadata allocation failed", 0);
        }
        if (m_stream.IsValid() && m_stream.CapacityBytes() >= desc.arenaCapacityBytes) {
            m_stream.Reset();
            m_stream.SetCommandLimit(desc.commandLimit);
        } else {
            const Result<void> streamResult = m_stream.Initialize(allocator, desc.arenaCapacityBytes, desc.commandLimit);
            if (streamResult.IsErr()) {
                return streamResult;
            }
        }
        m_usage.Clear();
        m_barriers.Clear();
        m_references.Clear();
    } else {
        detail::PodVec<CommandUsageRecord> usage(allocator);
        detail::PodVec<Barrier> barriers(allocator);
        detail::PodVec<CommandReference> references(allocator);
        if (!usage.Reserve(128u) || !barriers.Reserve(64u) || !references.Reserve(128u)) {
            return Fail(ErrorCode::OutOfMemory, "command encoder metadata allocation failed", 0);
        }
        CommandStream stream;
        const Result<void> streamResult = stream.Initialize(allocator, desc.arenaCapacityBytes, desc.commandLimit);
        if (streamResult.IsErr()) {
            return streamResult;
        }
        m_usage = std::move(usage);
        m_barriers = std::move(barriers);
        m_references = std::move(references);
        m_stream = std::move(stream);
    }
    m_device = &device;
    m_allocator = allocator;
    m_initialized = true;
    m_finished = false;
    m_inPass = false;
    m_passIndex = 0;
    m_activePassIndex = 0;
    ResetPassState();
    return Result<void>::Success();
}

Result<void> CommandEncoder::EnsureOperational() const noexcept {
    if (!m_initialized) {
        return Fail(ErrorCode::InvalidState, "command encoder is not initialized", 0);
    }
    if (m_finished) {
        return Fail(ErrorCode::InvalidState, "command encoder is already finished", NextPosition());
    }
    if (m_device->IsLost()) {
        return Fail(ErrorCode::DeviceLost, "device is lost", NextPosition());
    }
    return Result<void>::Success();
}

Result<void> CommandEncoder::EnsureInPass() const noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (!m_inPass) {
        return Fail(ErrorCode::InvalidState, "command requires an active render pass", NextPosition());
    }
    return Result<void>::Success();
}

void CommandEncoder::RecordUsage(ResourceKind kind, u64 handle, u64 offset, u64 sizeBytes, bool reads,
                                 bool writes) noexcept {
    CommandUsageRecord record;
    record.kind = kind;
    record.handle = handle;
    record.offset = offset;
    record.sizeBytes = sizeBytes;
    record.reads = reads;
    record.writes = writes;
    (void)m_usage.TryPushBack(record);
}

void CommandEncoder::RecordReference(ResourceKind kind, u64 handle) noexcept {
    CommandReference reference;
    reference.kind = kind;
    reference.handle = handle;
    (void)m_references.TryPushBack(reference);
}

void CommandEncoder::RecordBindGroupUsages(BindGroupHandle bindGroup) noexcept {
    const Result<const Array<NormalizedBindGroupEntry>*> entries = m_device->GetBindGroupEntries(bindGroup);
    if (entries.IsErr()) {
        return;
    }
    const Array<NormalizedBindGroupEntry>* list = entries.Value();
    for (size_t i = 0; i < list->Size(); ++i) {
        const NormalizedBindGroupEntry* entry = list->TryGet(i);
        if (entry->resource.kind == BindGroupResource::Kind::Buffer) {
            const u64 size = entry->resource.size == UINT64_MAX ? 0 : entry->resource.size;
            RecordUsage(ResourceKind::Buffer, entry->resource.handle, entry->resource.offset, size, true, false);
        } else if (entry->resource.kind == BindGroupResource::Kind::TextureView) {
            const Result<TextureHandle> texture =
                    m_device->GetTextureViewTexture(TextureViewHandle(entry->resource.handle));
            if (texture.IsOk()) {
                RecordUsage(ResourceKind::Texture, texture.Value().value, 0, 0, true, false);
            }
        }
    }
}

void CommandEncoder::ResetPassState() noexcept {
    m_activeColorCount = 0;
    m_activeHasDepth = false;
    m_targetSampleCount = 1;
    m_targetExtent = Extent2D{};
    m_depthFormat = Format::Undefined;
    for (u32 i = 0; i < kMaxRenderPassColorAttachments; ++i) {
        m_colorFormats[i] = Format::Undefined;
    }
    m_pipeline = RenderPipelineHandle();
    m_hasPipeline = false;
    for (u32 i = 0; i < kEncoderMaxBindGroups; ++i) {
        m_bindGroups[i] = BindGroupHandle();
        m_bindGroupBound[i] = false;
    }
    for (u32 i = 0; i < kEncoderMaxVertexBuffers; ++i) {
        m_vertexBuffers[i] = VertexBinding{};
    }
    m_indexBuffer = IndexBinding{};
    m_viewport = ViewportRect{};
    m_scissor = Rect2D{};
}

Result<void> CommandEncoder::BeginRenderPass(const RenderPassDesc& desc) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    const u32 position = NextPosition();
    if (m_inPass) {
        return Fail(ErrorCode::InvalidState, "nested BeginRenderPass is not allowed", position);
    }
    const Limits& limits = m_device->GetLimits();
    if (desc.colorAttachments.Size() > limits.maxColorAttachments ||
        desc.colorAttachments.Size() > kMaxRenderPassColorAttachments) {
        return Fail(ErrorCode::OutOfCapacity, "render pass color attachment count exceeds limit", position);
    }
    if (!desc.colorAttachments.IsEmpty() && desc.colorAttachments.Data() == nullptr) {
        return Fail(ErrorCode::InvalidArgument, "color attachment span has null data", position);
    }
    if (desc.colorAttachments.IsEmpty() && desc.depthStencil == nullptr) {
        return Fail(ErrorCode::InvalidArgument, "render pass requires at least one attachment", position);
    }
    CommandBeginRenderPassPayload payload;
    memset(&payload, 0, sizeof(payload));
    payload.colorCount = static_cast<u32>(desc.colorAttachments.Size());
    payload.hasDepth = desc.depthStencil != nullptr ? 1u : 0u;
    PendingAttachmentRecords pending;
    Extent2D targetExtent{};
    bool haveExtent = false;
    u32 sampleCount = 1;
    Format colorFormats[kMaxRenderPassColorAttachments]{};
    Format depthFormat = Format::Undefined;
    constexpr u32 kMaxTrackedAttachments = kMaxRenderPassColorAttachments * 2u + 1u;
    u64 attachmentTextures[kMaxTrackedAttachments] = {};
    u32 attachmentBaseMips[kMaxTrackedAttachments] = {};
    u32 attachmentMipCounts[kMaxTrackedAttachments] = {};
    u32 attachmentBaseLayers[kMaxTrackedAttachments] = {};
    u32 attachmentLayerCounts[kMaxTrackedAttachments] = {};
    u32 attachmentCount = 0;
    auto overlapsAttachment = [&](u64 texture, u32 baseMip, u32 mipCount, u32 baseLayer, u32 layerCount) {
        const u64 mipEnd = static_cast<u64>(baseMip) + static_cast<u64>(mipCount);
        const u64 layerEnd = static_cast<u64>(baseLayer) + static_cast<u64>(layerCount);
        for (u32 a = 0; a < attachmentCount; ++a) {
            const u64 existingMipEnd = static_cast<u64>(attachmentBaseMips[a]) + static_cast<u64>(attachmentMipCounts[a]);
            const u64 existingLayerEnd =
                    static_cast<u64>(attachmentBaseLayers[a]) + static_cast<u64>(attachmentLayerCounts[a]);
            const bool mipOverlap = static_cast<u64>(baseMip) < existingMipEnd &&
                                    static_cast<u64>(attachmentBaseMips[a]) < mipEnd;
            const bool layerOverlap = static_cast<u64>(baseLayer) < existingLayerEnd &&
                                      static_cast<u64>(attachmentBaseLayers[a]) < layerEnd;
            if (attachmentTextures[a] == texture && mipOverlap && layerOverlap) {
                return true;
            }
        }
        return false;
    };
    for (size_t i = 0; i < desc.colorAttachments.Size(); ++i) {
        const RenderPassColorAttachment& attachment = desc.colorAttachments[i];
        if (!attachment.view.IsValid()) {
            return Fail(ErrorCode::InvalidHandle, "color attachment view handle is invalid", position);
        }
        const Result<TextureHandle> textureHandle = m_device->GetTextureViewTexture(attachment.view);
        if (textureHandle.IsErr()) {
            return Fail(textureHandle.Code(), "color attachment view is stale or invalid", position);
        }
        const Result<NormalizedTextureDesc> textureDesc = m_device->GetTextureDesc(textureHandle.Value());
        const Result<NormalizedTextureViewDesc> viewDesc = m_device->GetTextureViewDesc(attachment.view);
        if (textureDesc.IsErr() || viewDesc.IsErr()) {
            return Fail(ErrorCode::InvalidHandle, "color attachment view or texture is invalid", position);
        }
        if (!HasUsage(textureDesc.Value().usage, TextureUsage::ColorAttachment)) {
            return Fail(ErrorCode::InvalidArgument, "color attachment texture lacks ColorAttachment usage", position);
        }
        const FormatCapabilities caps = m_device->GetFormatCapabilities(textureDesc.Value().format);
        if (!IsColorFormat(textureDesc.Value().format) || !caps.renderAttachment ||
            caps.status != CapabilityStatus::Supported) {
            return Fail(ErrorCode::UnsupportedPlatform, "color attachment format cannot be rendered", position);
        }
        if (!IsLoadOpValid(attachment.loadOp) || !IsStoreOpValid(attachment.storeOp)) {
            return Fail(ErrorCode::UnsupportedPlatform, "unsupported attachment load/store operation", position);
        }
        if (!IsFinite(attachment.clearValue.r) || !IsFinite(attachment.clearValue.g) ||
            !IsFinite(attachment.clearValue.b) || !IsFinite(attachment.clearValue.a)) {
            return Fail(ErrorCode::InvalidArgument, "color attachment clear value must be finite", position);
        }
        Extent3D mipExtent{};
        const Result<void> extentResult = ComputeMipExtent(textureDesc.Value(), viewDesc.Value().range.baseMipLevel,
                                                           mipExtent);
        if (extentResult.IsErr()) {
            return Fail(ErrorCode::InvalidArgument, "color attachment mip level is invalid", position);
        }
        const Extent2D extent{mipExtent.width, mipExtent.height};
        if (overlapsAttachment(textureHandle.Value().value, viewDesc.Value().range.baseMipLevel,
                               viewDesc.Value().range.mipLevelCount, viewDesc.Value().range.baseArrayLayer,
                               viewDesc.Value().range.layerCount)) {
            return Fail(ErrorCode::InvalidArgument,
                        "render pass attachment subresource overlaps another attachment", position);
        }
        attachmentTextures[attachmentCount] = textureHandle.Value().value;
        attachmentBaseMips[attachmentCount] = viewDesc.Value().range.baseMipLevel;
        attachmentMipCounts[attachmentCount] = viewDesc.Value().range.mipLevelCount;
        attachmentBaseLayers[attachmentCount] = viewDesc.Value().range.baseArrayLayer;
        attachmentLayerCounts[attachmentCount] = viewDesc.Value().range.layerCount;
        ++attachmentCount;
        if (!haveExtent) {
            targetExtent = extent;
            sampleCount = textureDesc.Value().sampleCount;
            haveExtent = true;
        } else if (extent.width != targetExtent.width || extent.height != targetExtent.height ||
                   textureDesc.Value().sampleCount != sampleCount) {
            return Fail(ErrorCode::InvalidArgument, "render pass attachments have mismatched extent or sample count",
                        position);
        }
        if (attachment.resolveTarget.IsValid()) {
            const Result<TextureHandle> resolveTexture = m_device->GetTextureViewTexture(attachment.resolveTarget);
            if (resolveTexture.IsErr()) {
                return Fail(resolveTexture.Code(), "resolve target view is invalid", position);
            }
            const Result<NormalizedTextureDesc> resolveTexDesc = m_device->GetTextureDesc(resolveTexture.Value());
            const Result<NormalizedTextureViewDesc> resolveViewDesc =
                    m_device->GetTextureViewDesc(attachment.resolveTarget);
            if (resolveTexDesc.IsErr() || resolveViewDesc.IsErr()) {
                return Fail(ErrorCode::InvalidHandle, "resolve target view or texture is invalid", position);
            }
            if (textureDesc.Value().sampleCount <= 1u || resolveTexDesc.Value().sampleCount != 1u) {
                return Fail(ErrorCode::InvalidArgument,
                            "resolve target requires multisampled color attachment and single-sampled target",
                            position);
            }
            if (!HasUsage(resolveTexDesc.Value().usage, TextureUsage::ColorAttachment) ||
                resolveTexDesc.Value().format != textureDesc.Value().format) {
                return Fail(ErrorCode::InvalidArgument,
                            "resolve target format or usage does not match color attachment", position);
            }
            Extent3D resolveMipExtent{};
            if (ComputeMipExtent(resolveTexDesc.Value(), resolveViewDesc.Value().range.baseMipLevel, resolveMipExtent)
                        .IsErr() ||
                resolveMipExtent.width != targetExtent.width || resolveMipExtent.height != targetExtent.height) {
                return Fail(ErrorCode::InvalidArgument, "resolve target extent does not match render pass", position);
            }
            if (overlapsAttachment(resolveTexture.Value().value, resolveViewDesc.Value().range.baseMipLevel,
                                   resolveViewDesc.Value().range.mipLevelCount,
                                   resolveViewDesc.Value().range.baseArrayLayer,
                                   resolveViewDesc.Value().range.layerCount)) {
                return Fail(ErrorCode::InvalidArgument,
                            "resolve target subresource overlaps another render pass attachment", position);
            }
            attachmentTextures[attachmentCount] = resolveTexture.Value().value;
            attachmentBaseMips[attachmentCount] = resolveViewDesc.Value().range.baseMipLevel;
            attachmentMipCounts[attachmentCount] = resolveViewDesc.Value().range.mipLevelCount;
            attachmentBaseLayers[attachmentCount] = resolveViewDesc.Value().range.baseArrayLayer;
            attachmentLayerCounts[attachmentCount] = resolveViewDesc.Value().range.layerCount;
            ++attachmentCount;
            pending.AddReference(ResourceKind::TextureView, attachment.resolveTarget.value);
            pending.AddUsage(ResourceKind::Texture, resolveTexture.Value().value, false, true);
        }
        payload.colorAttachments[i] = attachment;
        colorFormats[i] = textureDesc.Value().format;
        pending.AddUsage(ResourceKind::Texture, textureHandle.Value().value, attachment.loadOp == LoadOp::Load, true);
        pending.AddReference(ResourceKind::TextureView, attachment.view.value);
    }
    if (desc.depthStencil != nullptr) {
        const RenderPassDepthStencilAttachment& depth = *desc.depthStencil;
        if (!depth.view.IsValid()) {
            return Fail(ErrorCode::InvalidHandle, "depth attachment view handle is invalid", position);
        }
        const Result<TextureHandle> textureHandle = m_device->GetTextureViewTexture(depth.view);
        if (textureHandle.IsErr()) {
            return Fail(textureHandle.Code(), "depth attachment view is stale or invalid", position);
        }
        const Result<NormalizedTextureDesc> textureDesc = m_device->GetTextureDesc(textureHandle.Value());
        const Result<NormalizedTextureViewDesc> viewDesc = m_device->GetTextureViewDesc(depth.view);
        if (textureDesc.IsErr() || viewDesc.IsErr()) {
            return Fail(ErrorCode::InvalidHandle, "depth attachment view or texture is invalid", position);
        }
        if (!HasUsage(textureDesc.Value().usage, TextureUsage::DepthStencilAttachment)) {
            return Fail(ErrorCode::InvalidArgument,
                        "depth attachment texture lacks DepthStencilAttachment usage", position);
        }
        const FormatInfo info = GetFormatInfo(textureDesc.Value().format);
        const FormatCapabilities caps = m_device->GetFormatCapabilities(textureDesc.Value().format);
        if ((!info.depth && !info.stencil) || !caps.renderAttachment) {
            return Fail(ErrorCode::UnsupportedPlatform, "depth attachment format is not depth/stencil", position);
        }
        if (!IsLoadOpValid(depth.depthLoadOp) || !IsStoreOpValid(depth.depthStoreOp) ||
            !IsLoadOpValid(depth.stencilLoadOp) || !IsStoreOpValid(depth.stencilStoreOp)) {
            return Fail(ErrorCode::UnsupportedPlatform, "unsupported depth/stencil load/store operation", position);
        }
        if (!IsFinite(depth.depthClearValue) || depth.depthClearValue < 0.0f || depth.depthClearValue > 1.0f) {
            return Fail(ErrorCode::InvalidArgument, "depth clear value must be finite and in [0, 1]", position);
        }
        Extent3D mipExtent{};
        const Result<void> extentResult = ComputeMipExtent(textureDesc.Value(), viewDesc.Value().range.baseMipLevel,
                                                           mipExtent);
        if (extentResult.IsErr()) {
            return Fail(ErrorCode::InvalidArgument, "depth attachment mip level is invalid", position);
        }
        const Extent2D extent{mipExtent.width, mipExtent.height};
        if (overlapsAttachment(textureHandle.Value().value, viewDesc.Value().range.baseMipLevel,
                               viewDesc.Value().range.mipLevelCount, viewDesc.Value().range.baseArrayLayer,
                               viewDesc.Value().range.layerCount)) {
            return Fail(ErrorCode::InvalidArgument,
                        "depth attachment subresource overlaps another render pass attachment", position);
        }
        if (!haveExtent) {
            targetExtent = extent;
            sampleCount = textureDesc.Value().sampleCount;
        } else if (extent.width != targetExtent.width || extent.height != targetExtent.height ||
                   textureDesc.Value().sampleCount != sampleCount) {
            return Fail(ErrorCode::InvalidArgument, "render pass attachments have mismatched extent or sample count",
                        position);
        }
        depthFormat = textureDesc.Value().format;
        payload.depthAttachment = depth;
        const bool reads = depth.depthLoadOp == LoadOp::Load || depth.stencilLoadOp == LoadOp::Load;
        const bool writes = !depth.depthReadOnly;
        pending.AddUsage(ResourceKind::Texture, textureHandle.Value().value, reads, writes);
        pending.AddReference(ResourceKind::TextureView, depth.view.value);
    }
    if (!ReserveRecords(m_usage, pending.usageCount) || !ReserveRecords(m_references, pending.referenceCount)) {
        return Fail(ErrorCode::OutOfMemory, "render pass metadata allocation failed", position);
    }
    const Result<size_t> appendResult =
            m_stream.Append(CommandOp::BeginRenderPass, &payload, sizeof(payload));
    if (appendResult.IsErr()) {
        return Fail(appendResult.Code(), "command arena has insufficient capacity for BeginRenderPass", position);
    }
    for (u32 i = 0; i < pending.usageCount; ++i) {
        const CommandUsageRecord& usage = pending.usages[i];
        RecordUsage(usage.kind, usage.handle, usage.offset, usage.sizeBytes, usage.reads, usage.writes);
    }
    for (u32 i = 0; i < pending.referenceCount; ++i) {
        RecordReference(pending.references[i].kind, pending.references[i].handle);
    }
    m_activeColorCount = payload.colorCount;
    m_activeHasDepth = payload.hasDepth != 0;
    m_targetExtent = targetExtent;
    m_targetSampleCount = sampleCount;
    m_depthFormat = depthFormat;
    for (u32 i = 0; i < kMaxRenderPassColorAttachments; ++i) {
        m_colorFormats[i] = colorFormats[i];
    }
    m_pipeline = RenderPipelineHandle();
    m_hasPipeline = false;
    for (u32 i = 0; i < kEncoderMaxBindGroups; ++i) {
        m_bindGroups[i] = BindGroupHandle();
        m_bindGroupBound[i] = false;
    }
    for (u32 i = 0; i < kEncoderMaxVertexBuffers; ++i) {
        m_vertexBuffers[i] = VertexBinding{};
    }
    m_indexBuffer = IndexBinding{};
    m_viewport.x = 0.0f;
    m_viewport.y = 0.0f;
    m_viewport.width = static_cast<float>(m_targetExtent.width);
    m_viewport.height = static_cast<float>(m_targetExtent.height);
    m_viewport.minDepth = 0.0f;
    m_viewport.maxDepth = 1.0f;
    m_scissor.x = 0;
    m_scissor.y = 0;
    m_scissor.width = m_targetExtent.width;
    m_scissor.height = m_targetExtent.height;
    m_inPass = true;
    m_activePassIndex = ++m_passIndex;
    return Result<void>::Success();
}

Result<void> CommandEncoder::EndRenderPass() noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    const u32 position = NextPosition();
    if (!m_inPass) {
        return Fail(ErrorCode::InvalidState, "EndRenderPass without active BeginRenderPass", position);
    }
    CommandEndRenderPassPayload payload;
    memset(&payload, 0, sizeof(payload));
    payload.passIndex = m_activePassIndex;
    const Result<size_t> appendResult = m_stream.Append(CommandOp::EndRenderPass, &payload, sizeof(payload));
    if (appendResult.IsErr()) {
        return Fail(appendResult.Code(), "command arena has insufficient capacity for EndRenderPass", position);
    }
    m_inPass = false;
    ResetPassState();
    return Result<void>::Success();
}

Result<void> CommandEncoder::SetPipeline(RenderPipelineHandle pipeline) noexcept {
    const Result<void> inPass = EnsureInPass();
    if (inPass.IsErr()) {
        return inPass;
    }
    const u32 position = NextPosition();
    const Result<const RenderPipelineInfo*> infoResult = m_device->GetRenderPipelineInfo(pipeline);
    if (infoResult.IsErr()) {
        return Fail(infoResult.Code(), "pipeline handle is stale or invalid", position);
    }
    const RenderPipelineInfo* info = infoResult.Value();
    if (info->colorTargetCount != m_activeColorCount ||
        info->depthFormat != (m_activeHasDepth ? m_depthFormat : Format::Undefined) ||
        info->sampleCount != m_targetSampleCount) {
        return Fail(ErrorCode::InvalidArgument,
                    "pipeline attachment formats or sample count do not match active render pass", position);
    }
    for (u32 i = 0; i < m_activeColorCount; ++i) {
        if (info->colorFormats[i] != m_colorFormats[i]) {
            return Fail(ErrorCode::InvalidArgument, "pipeline color format does not match render pass attachment",
                        position);
        }
    }
    CommandSetPipelinePayload payload;
    payload.pipeline = pipeline;
    if (!ReserveRecords(m_references, 1)) {
        return Fail(ErrorCode::OutOfMemory, "command reference allocation failed", position);
    }
    const Result<size_t> appendResult = m_stream.Append(CommandOp::SetPipeline, &payload, sizeof(payload));
    if (appendResult.IsErr()) {
        return Fail(appendResult.Code(), "command arena full for SetPipeline", position);
    }
    RecordReference(ResourceKind::RenderPipeline, pipeline.value);
    m_pipeline = pipeline;
    m_hasPipeline = true;
    return Result<void>::Success();
}

Result<void> CommandEncoder::SetBindGroup(u32 group, BindGroupHandle bindGroup,
                                          Span<const u32> dynamicOffsets) noexcept {
    const Result<void> inPass = EnsureInPass();
    if (inPass.IsErr()) {
        return inPass;
    }
    const u32 position = NextPosition();
    if (group >= m_device->GetLimits().maxBindGroups || group >= kEncoderMaxBindGroups) {
        return Fail(ErrorCode::OutOfCapacity, "bind group index exceeds maxBindGroups", position);
    }
    const Result<u32> actualGroup = m_device->GetBindGroupGroup(bindGroup);
    if (actualGroup.IsErr()) {
        return Fail(actualGroup.Code(), "bind group handle is stale or invalid", position);
    }
    if (actualGroup.Value() != group) {
        return Fail(ErrorCode::InvalidArgument, "bind group belongs to a different group index", position);
    }
    if (dynamicOffsets.Size() > kMaxDynamicOffsets) {
        return Fail(ErrorCode::OutOfCapacity, "dynamic offset count exceeds limit", position);
    }
    if (!dynamicOffsets.IsEmpty() && dynamicOffsets.Data() == nullptr) {
        return Fail(ErrorCode::InvalidArgument, "dynamic offset span has null data", position);
    }
    CommandSetBindGroupPayload payload;
    memset(&payload, 0, sizeof(payload));
    payload.group = group;
    payload.bindGroup = bindGroup;
    payload.dynamicOffsetCount = static_cast<u32>(dynamicOffsets.Size());
    for (size_t i = 0; i < dynamicOffsets.Size(); ++i) {
        payload.dynamicOffsets[i] = dynamicOffsets[i];
    }
    if (!ReserveRecords(m_references, 1)) {
        return Fail(ErrorCode::OutOfMemory, "command reference allocation failed", position);
    }
    const Result<size_t> appendResult = m_stream.Append(CommandOp::SetBindGroup, &payload, sizeof(payload));
    if (appendResult.IsErr()) {
        return Fail(appendResult.Code(), "command arena full for SetBindGroup", position);
    }
    RecordReference(ResourceKind::BindGroup, bindGroup.value);
    m_bindGroups[group] = bindGroup;
    m_bindGroupBound[group] = true;
    return Result<void>::Success();
}

Result<void> CommandEncoder::SetVertexBuffer(u32 slot, BufferHandle buffer, u64 offset, u64 sizeBytes) noexcept {
    const Result<void> inPass = EnsureInPass();
    if (inPass.IsErr()) {
        return inPass;
    }
    const u32 position = NextPosition();
    const Limits& limits = m_device->GetLimits();
    if (slot >= limits.maxVertexBuffers || slot >= kEncoderMaxVertexBuffers) {
        return Fail(ErrorCode::OutOfCapacity, "vertex buffer slot exceeds maxVertexBuffers", position);
    }
    const Result<NormalizedBufferDesc> desc = m_device->GetBufferDesc(buffer);
    if (desc.IsErr()) {
        return Fail(desc.Code(), "vertex buffer handle is stale or invalid", position);
    }
    if (!HasUsage(desc.Value().usage, BufferUsage::Vertex)) {
        return Fail(ErrorCode::InvalidArgument, "buffer does not declare Vertex usage", position);
    }
    if (offset != 0u && !limits.supportsVertexBufferOffset) {
        return Fail(ErrorCode::UnsupportedPlatform, "non-zero vertex buffer offset is unsupported", position);
    }
    if (offset > limits.maxVertexBufferOffset) {
        return Fail(ErrorCode::OutOfCapacity, "vertex buffer offset exceeds maxVertexBufferOffset", position);
    }
    if (offset > desc.Value().size) {
        return Fail(ErrorCode::InvalidArgument, "vertex buffer offset exceeds buffer size", position);
    }
    if ((offset % 4u) != 0) {
        return Fail(ErrorCode::InvalidAlignment, "vertex buffer offset must be 4-byte aligned", position);
    }
    const u64 maxRemaining = desc.Value().size - offset;
    const u64 boundBytes = sizeBytes == UINT64_MAX ? maxRemaining : sizeBytes;
    if (boundBytes > maxRemaining) {
        return Fail(ErrorCode::InvalidArgument, "vertex buffer bound size exceeds remaining buffer size", position);
    }
    CommandSetVertexBufferPayload payload;
    memset(&payload, 0, sizeof(payload));
    payload.slot = slot;
    payload.buffer = buffer;
    payload.offset = offset;
    if (!ReserveRecords(m_references, 1)) {
        return Fail(ErrorCode::OutOfMemory, "command reference allocation failed", position);
    }
    const Result<size_t> appendResult = m_stream.Append(CommandOp::SetVertexBuffer, &payload, sizeof(payload));
    if (appendResult.IsErr()) {
        return Fail(appendResult.Code(), "command arena full for SetVertexBuffer", position);
    }
    RecordReference(ResourceKind::Buffer, buffer.value);
    VertexBinding& binding = m_vertexBuffers[slot];
    binding.buffer = buffer;
    binding.offset = offset;
    binding.size = offset + boundBytes;
    binding.bound = true;
    return Result<void>::Success();
}

Result<void> CommandEncoder::SetIndexBuffer(BufferHandle buffer, IndexFormat format, u64 offset) noexcept {
    const Result<void> inPass = EnsureInPass();
    if (inPass.IsErr()) {
        return inPass;
    }
    const u32 position = NextPosition();
    if (!IsIndexFormatValid(format)) {
        return Fail(ErrorCode::UnsupportedPlatform, "unsupported index format", position);
    }
    const Result<NormalizedBufferDesc> desc = m_device->GetBufferDesc(buffer);
    if (desc.IsErr()) {
        return Fail(desc.Code(), "index buffer handle is stale or invalid", position);
    }
    if (!HasUsage(desc.Value().usage, BufferUsage::Index)) {
        return Fail(ErrorCode::InvalidArgument, "buffer does not declare Index usage", position);
    }
    const u64 indexSize = format == IndexFormat::Uint16 ? 2u : 4u;
    if (offset > desc.Value().size) {
        return Fail(ErrorCode::InvalidArgument, "index buffer offset exceeds buffer size", position);
    }
    if ((offset % indexSize) != 0) {
        return Fail(ErrorCode::InvalidAlignment, "index buffer offset is not aligned to index size", position);
    }
    CommandSetIndexBufferPayload payload;
    memset(&payload, 0, sizeof(payload));
    payload.buffer = buffer;
    payload.offset = offset;
    payload.format = format;
    if (!ReserveRecords(m_references, 1)) {
        return Fail(ErrorCode::OutOfMemory, "command reference allocation failed", position);
    }
    const Result<size_t> appendResult = m_stream.Append(CommandOp::SetIndexBuffer, &payload, sizeof(payload));
    if (appendResult.IsErr()) {
        return Fail(appendResult.Code(), "command arena full for SetIndexBuffer", position);
    }
    RecordReference(ResourceKind::Buffer, buffer.value);
    m_indexBuffer.buffer = buffer;
    m_indexBuffer.offset = offset;
    m_indexBuffer.format = format;
    m_indexBuffer.size = desc.Value().size;
    m_indexBuffer.bound = true;
    return Result<void>::Success();
}

Result<void> CommandEncoder::SetViewport(const ViewportRect& viewport) noexcept {
    const Result<void> inPass = EnsureInPass();
    if (inPass.IsErr()) {
        return inPass;
    }
    const u32 position = NextPosition();
    if (!IsFinite(viewport.x) || !IsFinite(viewport.y) || !IsFinite(viewport.width) ||
        !IsFinite(viewport.height) || !IsFinite(viewport.minDepth) || !IsFinite(viewport.maxDepth)) {
        return Fail(ErrorCode::InvalidArgument, "viewport contains non-finite values", position);
    }
    if (viewport.width <= 0.0f || viewport.height <= 0.0f || viewport.minDepth < 0.0f || viewport.maxDepth > 1.0f ||
        viewport.minDepth > viewport.maxDepth) {
        return Fail(ErrorCode::InvalidArgument, "viewport size or depth range is invalid", position);
    }
    if (viewport.x < 0.0f || viewport.y < 0.0f ||
        static_cast<double>(viewport.x) + static_cast<double>(viewport.width) >
                static_cast<double>(m_targetExtent.width) ||
        static_cast<double>(viewport.y) + static_cast<double>(viewport.height) >
                static_cast<double>(m_targetExtent.height)) {
        return Fail(ErrorCode::InvalidArgument, "viewport exceeds render target bounds", position);
    }
    CommandSetViewportPayload payload;
    payload.viewport = viewport;
    const Result<size_t> appendResult = m_stream.Append(CommandOp::SetViewport, &payload, sizeof(payload));
    if (appendResult.IsErr()) {
        return Fail(appendResult.Code(), "command arena full for SetViewport", position);
    }
    m_viewport = viewport;
    return Result<void>::Success();
}

Result<void> CommandEncoder::SetScissor(const Rect2D& scissor) noexcept {
    const Result<void> inPass = EnsureInPass();
    if (inPass.IsErr()) {
        return inPass;
    }
    const u32 position = NextPosition();
    if (scissor.x < 0 || scissor.y < 0 || scissor.width == 0 || scissor.height == 0) {
        return Fail(ErrorCode::InvalidArgument, "scissor rect is empty or negative", position);
    }
    const u64 right = static_cast<u64>(scissor.x) + scissor.width;
    const u64 bottom = static_cast<u64>(scissor.y) + scissor.height;
    if (right > m_targetExtent.width || bottom > m_targetExtent.height) {
        return Fail(ErrorCode::InvalidArgument, "scissor rect outside render target", position);
    }
    CommandSetScissorPayload payload;
    payload.scissor = scissor;
    const Result<size_t> appendResult = m_stream.Append(CommandOp::SetScissor, &payload, sizeof(payload));
    if (appendResult.IsErr()) {
        return Fail(appendResult.Code(), "command arena full for SetScissor", position);
    }
    m_scissor = scissor;
    return Result<void>::Success();
}

Result<void> CommandEncoder::ValidateBoundBindGroups(const RenderPipelineInfo& info) const noexcept {
    const Result<u32> groupCount = m_device->GetPipelineLayoutGroupCount(info.layout);
    if (groupCount.IsErr()) {
        return Fail(groupCount.Code(), "pipeline layout handle is stale or invalid", NextPosition());
    }
    for (u32 group = 0; group < groupCount.Value(); ++group) {
        if (group >= kEncoderMaxBindGroups || !m_bindGroupBound[group]) {
            return Fail(ErrorCode::InvalidState, "required bind group is not set", NextPosition());
        }
        const Result<BindGroupLayoutHandle> expected = m_device->GetPipelineLayoutGroup(info.layout, group);
        if (expected.IsErr()) {
            return Fail(expected.Code(), "pipeline layout group lookup failed", NextPosition());
        }
        const Result<BindGroupLayoutHandle> actual = m_device->GetBindGroupLayoutHandle(m_bindGroups[group]);
        if (actual.IsErr()) {
            return Fail(actual.Code(), "bound bind group is stale or invalid", NextPosition());
        }
        if (actual.Value() != expected.Value()) {
            return Fail(ErrorCode::InvalidState, "bound bind group layout does not match pipeline layout",
                        NextPosition());
        }
    }
    return Result<void>::Success();
}

Result<void> CommandEncoder::ValidateVertexInputForDraw(const RenderPipelineInfo& info, u32 firstVertex,
                                                        u32 firstInstance, u32 vertexCount,
                                                        u32 instanceCount) noexcept {
    for (size_t i = 0; i < info.vertexBuffers.Size(); ++i) {
        const NormalizedVertexBuffer* buffer = info.vertexBuffers.TryGet(i);
        if (!UsesBufferSlot(info, buffer->slot)) {
            continue;
        }
        if (buffer->slot >= kEncoderMaxVertexBuffers || !m_vertexBuffers[buffer->slot].bound) {
            return Fail(ErrorCode::InvalidState, "vertex buffer slot required by pipeline is not bound",
                        NextPosition());
        }
        const VertexBinding& binding = m_vertexBuffers[buffer->slot];
        const Result<NormalizedBufferDesc> desc = m_device->GetBufferDesc(binding.buffer);
        if (desc.IsErr()) {
            return Fail(desc.Code(), "bound vertex buffer is stale or invalid", NextPosition());
        }
        const u64 base = buffer->perInstance ? static_cast<u64>(firstInstance) : static_cast<u64>(firstVertex);
        const u64 count = buffer->perInstance ? static_cast<u64>(instanceCount) : static_cast<u64>(vertexCount);
        if (count == 0) {
            continue;
        }
        u64 elements = 0;
        u64 required = 0;
        if (!AddU64(base, count, elements) || !MulAddU64(elements, buffer->stride, binding.offset, required)) {
            return Fail(ErrorCode::SizeOverflow, "vertex range calculation overflow", NextPosition());
        }
        if (required > binding.size) {
            return Fail(ErrorCode::InvalidArgument, "vertex range exceeds bound vertex buffer", NextPosition());
        }
    }
    return Result<void>::Success();
}

Result<void> CommandEncoder::DrawCommon(bool indexed, u32 vertexOrIndexCount, u32 instanceCount,
                                        u32 firstVertexOrIndex, i32 baseVertex, u32 firstInstance) noexcept {
    const Result<void> inPass = EnsureInPass();
    if (inPass.IsErr()) {
        return inPass;
    }
    const u32 position = NextPosition();
    if (!m_hasPipeline) {
        return Fail(ErrorCode::InvalidState, "draw requires a bound pipeline", position);
    }
    const Result<const RenderPipelineInfo*> infoResult = m_device->GetRenderPipelineInfo(m_pipeline);
    if (infoResult.IsErr()) {
        return Fail(infoResult.Code(), "bound pipeline is stale or invalid", position);
    }
    const RenderPipelineInfo& info = *infoResult.Value();
    if ((firstInstance != 0 || (indexed && baseVertex != 0)) &&
        !HasFeature(m_device->GetFeatures(), Feature::BaseVertexFirstInst)) {
        return Fail(ErrorCode::UnsupportedPlatform, "baseVertex/firstInstance requires BaseVertexFirstInst feature",
                    position);
    }
    if (firstVertexOrIndex > UINT32_MAX - vertexOrIndexCount) {
        return Fail(ErrorCode::SizeOverflow,
                    indexed ? "index range calculation overflow" : "vertex range calculation overflow", position);
    }
    if (firstInstance > UINT32_MAX - instanceCount) {
        return Fail(ErrorCode::SizeOverflow, "instance range calculation overflow", position);
    }
    u64 indexStart = 0;
    u64 indexBytes = 0;
    if (indexed) {
        if (!m_indexBuffer.bound) {
            return Fail(ErrorCode::InvalidState, "DrawIndexed requires a bound index buffer", position);
        }
        const Result<NormalizedBufferDesc> indexDesc = m_device->GetBufferDesc(m_indexBuffer.buffer);
        if (indexDesc.IsErr()) {
            return Fail(indexDesc.Code(), "bound index buffer is stale or invalid", position);
        }
        const u64 indexSize = m_indexBuffer.format == IndexFormat::Uint16 ? 2u : 4u;
        u64 indexEnd = 0;
        if (!MulAddU64(static_cast<u64>(firstVertexOrIndex), indexSize, m_indexBuffer.offset, indexStart) ||
            !MulAddU64(static_cast<u64>(vertexOrIndexCount), indexSize, indexStart, indexEnd)) {
            return Fail(ErrorCode::SizeOverflow, "index range calculation overflow", position);
        }
        indexBytes = indexEnd - indexStart;
        if (indexEnd > m_indexBuffer.size) {
            return Fail(ErrorCode::InvalidArgument, "index range exceeds bound index buffer", position);
        }
        const Result<void> vertexCheck =
                ValidateVertexInputForDraw(info, 0u, firstInstance, 0u, instanceCount);
        if (vertexCheck.IsErr()) {
            return vertexCheck;
        }
    } else {
        const u32 effectiveVertexCount = (vertexOrIndexCount != 0 && instanceCount != 0) ? vertexOrIndexCount : 0u;
        const u32 effectiveInstanceCount = (vertexOrIndexCount != 0 && instanceCount != 0) ? instanceCount : 0u;
        const Result<void> vertexCheck = ValidateVertexInputForDraw(info, firstVertexOrIndex, firstInstance,
                                                                    effectiveVertexCount, effectiveInstanceCount);
        if (vertexCheck.IsErr()) {
            return vertexCheck;
        }
    }
    const Result<void> bindCheck = ValidateBoundBindGroups(info);
    if (bindCheck.IsErr()) {
        return bindCheck;
    }
    const Result<void> reserved = ReserveDrawUsages(m_usage, *m_device, m_bindGroupBound, m_bindGroups,
                                                    info.vertexBuffers.Size() + (indexed ? 1u : 0u), position);
    if (reserved.IsErr()) {
        return reserved;
    }
    Result<size_t> appendResult = Result<size_t>::Success(0u);
    if (indexed) {
        CommandDrawIndexedPayload payload{vertexOrIndexCount, instanceCount, firstVertexOrIndex, baseVertex,
                                          firstInstance};
        appendResult = m_stream.Append(CommandOp::DrawIndexed, &payload, sizeof(payload));
    } else {
        CommandDrawPayload payload{vertexOrIndexCount, instanceCount, firstVertexOrIndex, firstInstance};
        appendResult = m_stream.Append(CommandOp::Draw, &payload, sizeof(payload));
    }
    if (appendResult.IsErr()) {
        return Fail(appendResult.Code(), "command arena full for Draw", position);
    }
    if (vertexOrIndexCount != 0 && instanceCount != 0) {
        if (indexed && indexBytes != 0u) {
            RecordUsage(ResourceKind::Buffer, m_indexBuffer.buffer.value, indexStart, indexBytes, true, false);
        }
        for (size_t i = 0; i < info.vertexBuffers.Size(); ++i) {
            const NormalizedVertexBuffer* buffer = info.vertexBuffers.TryGet(i);
            if (UsesBufferSlot(info, buffer->slot) && buffer->slot < kEncoderMaxVertexBuffers &&
                m_vertexBuffers[buffer->slot].bound) {
                const VertexBinding& binding = m_vertexBuffers[buffer->slot];
                if (!indexed || buffer->perInstance) {
                    const u64 base =
                            buffer->perInstance ? static_cast<u64>(firstInstance) : static_cast<u64>(firstVertexOrIndex);
                    const u64 count =
                            buffer->perInstance ? static_cast<u64>(instanceCount) : static_cast<u64>(vertexOrIndexCount);
                    const u64 accessOffset = binding.offset + base * static_cast<u64>(buffer->stride);
                    const u64 accessBytes = count * static_cast<u64>(buffer->stride);
                    if (accessBytes != 0u) {
                        RecordUsage(ResourceKind::Buffer, binding.buffer.value, accessOffset, accessBytes, true, false);
                    }
                } else if (binding.size > binding.offset) {
                    RecordUsage(ResourceKind::Buffer, binding.buffer.value, binding.offset,
                                binding.size - binding.offset, true, false);
                }
            }
        }
    }
    for (u32 group = 0; group < kEncoderMaxBindGroups; ++group) {
        if (m_bindGroupBound[group]) {
            RecordBindGroupUsages(m_bindGroups[group]);
        }
    }
    return Result<void>::Success();
}

Result<void> CommandEncoder::Draw(u32 vertexCount, u32 instanceCount, u32 firstVertex, u32 firstInstance) noexcept {
    return DrawCommon(false, vertexCount, instanceCount, firstVertex, 0, firstInstance);
}

Result<void> CommandEncoder::DrawIndexed(u32 indexCount, u32 instanceCount, u32 firstIndex, i32 baseVertex,
                                         u32 firstInstance) noexcept {
    return DrawCommon(true, indexCount, instanceCount, firstIndex, baseVertex, firstInstance);
}

Result<void> CommandEncoder::CopyBufferToBuffer(BufferHandle source, u64 sourceOffset, BufferHandle destination,
                                                u64 destinationOffset, u64 size) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    const u32 position = NextPosition();
    if (m_inPass) {
        return Fail(ErrorCode::InvalidState, "copy cannot be recorded inside render pass", position);
    }
    if (size == 0) {
        return Fail(ErrorCode::InvalidArgument, "copy size is zero", position);
    }
    const Result<NormalizedBufferDesc> sourceDesc = m_device->GetBufferDesc(source);
    if (sourceDesc.IsErr()) {
        return Fail(sourceDesc.Code(), "copy source buffer handle is stale or invalid", position);
    }
    const Result<NormalizedBufferDesc> destinationDesc = m_device->GetBufferDesc(destination);
    if (destinationDesc.IsErr()) {
        return Fail(destinationDesc.Code(), "copy destination buffer handle is stale or invalid", position);
    }
    if (!HasUsage(sourceDesc.Value().usage, BufferUsage::CopySrc) ||
        !HasUsage(destinationDesc.Value().usage, BufferUsage::CopyDst)) {
        return Fail(ErrorCode::InvalidArgument, "copy buffer usage does not allow source/destination",
                    position);
    }
    u64 sourceEnd = 0;
    u64 destinationEnd = 0;
    if (!AddU64(sourceOffset, size, sourceEnd) || !AddU64(destinationOffset, size, destinationEnd)) {
        return Fail(ErrorCode::SizeOverflow, "copy range overflow", position);
    }
    if (sourceEnd > sourceDesc.Value().size || destinationEnd > destinationDesc.Value().size) {
        return Fail(ErrorCode::InvalidArgument, "copy range exceeds buffer size", position);
    }
    if (source == destination && sourceOffset < destinationEnd && destinationOffset < sourceEnd) {
        return Fail(ErrorCode::InvalidArgument, "copy source and destination ranges overlap", position);
    }
    CommandCopyBufferToBufferPayload payload;
    memset(&payload, 0, sizeof(payload));
    payload.source = source;
    payload.destination = destination;
    payload.sourceOffset = sourceOffset;
    payload.destinationOffset = destinationOffset;
    payload.size = size;
    if (!ReserveRecords(m_usage, 2) || !ReserveRecords(m_references, 2)) {
        return Fail(ErrorCode::OutOfMemory, "copy metadata allocation failed", position);
    }
    const Result<size_t> appendResult = m_stream.Append(CommandOp::CopyBufferToBuffer, &payload, sizeof(payload));
    if (appendResult.IsErr()) {
        return Fail(appendResult.Code(), "command arena full for CopyBufferToBuffer", position);
    }
    RecordUsage(ResourceKind::Buffer, source.value, sourceOffset, size, true, false);
    RecordUsage(ResourceKind::Buffer, destination.value, destinationOffset, size, false, true);
    RecordReference(ResourceKind::Buffer, source.value);
    RecordReference(ResourceKind::Buffer, destination.value);
    return Result<void>::Success();
}

Result<void> CommandEncoder::CopyBufferToTexture(const BufferTextureCopy& copy) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    const u32 position = NextPosition();
    if (m_inPass) {
        return Fail(ErrorCode::InvalidState, "copy cannot be recorded inside render pass", position);
    }
    const Result<NormalizedBufferDesc> bufferDesc = m_device->GetBufferDesc(copy.buffer);
    if (bufferDesc.IsErr()) {
        return Fail(bufferDesc.Code(), "copy source buffer handle is stale or invalid", position);
    }
    const Result<NormalizedTextureDesc> textureDesc = m_device->GetTextureDesc(copy.texture);
    if (textureDesc.IsErr()) {
        return Fail(textureDesc.Code(), "copy destination texture handle is stale or invalid", position);
    }
    if (!HasUsage(bufferDesc.Value().usage, BufferUsage::CopySrc)) {
        return Fail(ErrorCode::InvalidArgument, "copy source buffer lacks CopySrc usage", position);
    }
    if (!HasUsage(textureDesc.Value().usage, TextureUsage::CopyDst)) {
        return Fail(ErrorCode::InvalidArgument, "copy destination texture lacks CopyDst usage", position);
    }
    if (textureDesc.Value().dimension == TextureDimension::Dim3D && copy.arrayLayer != 0) {
        return Fail(ErrorCode::InvalidArgument, "3D texture copy requires arrayLayer 0", position);
    }
    if (textureDesc.Value().dimension != TextureDimension::Dim3D && copy.extent.depth != 1) {
        return Fail(ErrorCode::InvalidArgument, "2D texture copy requires depth 1", position);
    }
    BufferTextureCopyLayout copyLayout{};
    const Result<void> layoutValid = ValidateBufferTextureCopyLayout(
            textureDesc.Value(), copy.mipLevel, copy.arrayLayer, copy.origin, copy.extent, copy.bytesPerRow,
            copy.rowsPerImage, true, true, copyLayout);
    if (layoutValid.IsErr()) {
        return Fail(layoutValid.Code(), "copy layout is invalid", position);
    }
    const u32 bytesPerRow = static_cast<u32>(copyLayout.bytesPerRow);
    const u32 rowsPerImage = static_cast<u32>(copyLayout.rowsPerImage);
    const u64 requiredBytes = copyLayout.requiredBytes;
    u64 bufferEnd = 0;
    if (!AddU64(copy.bufferOffset, requiredBytes, bufferEnd)) {
        return Fail(ErrorCode::SizeOverflow, "copy buffer range overflow", position);
    }
    if (bufferEnd > bufferDesc.Value().size) {
        return Fail(ErrorCode::InvalidArgument, "copy buffer range exceeds buffer size", position);
    }
    CommandCopyBufferToTexturePayload payload;
    memset(&payload, 0, sizeof(payload));
    payload.buffer = copy.buffer;
    payload.bufferOffset = copy.bufferOffset;
    payload.bytesPerRow = bytesPerRow;
    payload.rowsPerImage = rowsPerImage;
    payload.texture = copy.texture;
    payload.mipLevel = copy.mipLevel;
    payload.arrayLayer = copy.arrayLayer;
    payload.origin = copy.origin;
    payload.extent = copy.extent;
    if (!ReserveRecords(m_usage, 2) || !ReserveRecords(m_references, 2)) {
        return Fail(ErrorCode::OutOfMemory, "copy metadata allocation failed", position);
    }
    const Result<size_t> appendResult = m_stream.Append(CommandOp::CopyBufferToTexture, &payload, sizeof(payload));
    if (appendResult.IsErr()) {
        return Fail(appendResult.Code(), "command arena full for CopyBufferToTexture", position);
    }
    RecordUsage(ResourceKind::Buffer, copy.buffer.value, copy.bufferOffset, requiredBytes, true, false);
    RecordUsage(ResourceKind::Texture, copy.texture.value, 0, 0, false, true);
    RecordReference(ResourceKind::Buffer, copy.buffer.value);
    RecordReference(ResourceKind::Texture, copy.texture.value);
    return Result<void>::Success();
}

Result<void> CommandEncoder::RecordBarriers(Span<const Barrier> barriers) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    const u32 position = NextPosition();
    if (m_inPass) {
        return Fail(ErrorCode::InvalidState, "barriers cannot be recorded inside render pass", position);
    }
    // RFC-0013 搂07 / RHI 搂6.1: zero-length barrier records are forbidden; empty input emits no command.
    if (barriers.IsEmpty()) {
        return Result<void>::Success();
    }
    if (barriers.Data() == nullptr) {
        return Fail(ErrorCode::InvalidArgument, "barrier span has null data pointer", position);
    }
    if (barriers.Size() > UINT32_MAX || m_barriers.Size() > static_cast<size_t>(UINT32_MAX) - barriers.Size()) {
        return Fail(ErrorCode::SizeOverflow, "barrier count overflow", position);
    }
    const size_t neededBarriers = m_barriers.Size() + barriers.Size();
    if (neededBarriers > m_barriers.Capacity()) {
        if (!m_barriers.Reserve(NextGrowthCapacity(m_barriers.Capacity(), neededBarriers, 64u))) {
            return Fail(ErrorCode::OutOfMemory, "barrier table allocation failed", position);
        }
    }
    CommandBarriersPayload payload{};
    payload.first = static_cast<u32>(m_barriers.Size());
    payload.count = static_cast<u32>(barriers.Size());
    // Reserve barrier table first, then append stream command so stream failure rolls back
    // cleanly without leaving orphaned barrier entries.
    const Result<size_t> appendResult = m_stream.Append(CommandOp::Barriers, &payload, sizeof(payload));
    if (appendResult.IsErr()) {
        return Fail(appendResult.Code(), "command arena full for RecordBarriers", position);
    }
    for (size_t i = 0; i < barriers.Size(); ++i) {
        (void)m_barriers.TryPushBack(barriers[i]);
    }
    return Result<void>::Success();
}

Result<void> CommandEncoder::FinishInto(CommandBuffer& out) noexcept {
    if (!m_initialized) {
        return Fail(ErrorCode::InvalidState, "encoder not initialized", 0);
    }
    const u32 position = NextPosition();
    if (m_finished) {
        return Fail(ErrorCode::InvalidState, "encoder already finished", position);
    }
    if (m_inPass) {
        return Fail(ErrorCode::InvalidState, "unfinished render pass cannot be submitted", position);
    }
    if (m_device->IsLost()) {
        return Fail(ErrorCode::DeviceLost, "device is lost", position);
    }
    out.m_sealed = false;
    out.m_commandCount = 0;
    out.m_formatVersion = kCommandStreamFormatVersion;
    out.m_deviceEpoch = 0;
    out.m_id = 0;
    out.m_hash = 0;
    const bool reuse = SameAllocator(out.m_allocator, m_allocator);
    if (reuse) {
        out.m_bytes.Clear();
        out.m_barriers.Clear();
        out.m_usage.Clear();
        out.m_references.Clear();
    } else {
        out.m_allocator = m_allocator;
        out.m_bytes = detail::TrivialSlab<u8, kCommandRecordAlignment>(m_allocator);
        out.m_barriers = detail::TrivialSlab<Barrier>(m_allocator);
        out.m_usage = detail::TrivialSlab<CommandUsageRecord>(m_allocator);
        out.m_references = detail::TrivialSlab<CommandReference>(m_allocator);
    }
    auto cleanupFailedOut = [&]() noexcept {
        if (reuse) {
            out.m_bytes.Clear();
            out.m_barriers.Clear();
            out.m_usage.Clear();
            out.m_references.Clear();
        } else {
            out.m_bytes.Reset();
            out.m_barriers.Reset();
            out.m_usage.Reset();
            out.m_references.Reset();
            out.m_allocator = AllocatorContext{};
        }
    };
    const Span<const u8> bytes = m_stream.Bytes();
    if (!out.m_bytes.AssignCopy(bytes.Data(), bytes.Size())) {
        cleanupFailedOut();
        return Fail(ErrorCode::OutOfMemory, "command buffer byte allocation failed", position);
    }
    if (!out.m_barriers.AssignCopy(m_barriers.Data(), m_barriers.Size()) ||
        !out.m_usage.AssignCopy(m_usage.Data(), m_usage.Size()) ||
        !out.m_references.AssignCopy(m_references.Data(), m_references.Size())) {
        cleanupFailedOut();
        return Fail(ErrorCode::OutOfMemory, "command buffer metadata allocation failed", position);
    }
    out.m_commandCount = m_stream.CommandCount();
    out.m_formatVersion = kCommandStreamFormatVersion;
    out.m_deviceEpoch = m_device->GetEpoch();
    out.m_id = g_commandBufferIdCounter.fetch_add(1, std::memory_order_relaxed) + 1;
    out.m_hash = Hash64(out.m_bytes.Data(), out.m_bytes.Size(), 0x434D4442u);
    out.m_sealed = true;
    m_finished = true;
    return Result<void>::Success();
}

Result<CommandBuffer> CommandEncoder::Finish() noexcept {
    CommandBuffer buffer;
    const Result<void> finished = FinishInto(buffer);
    if (finished.IsErr()) {
        return Result<CommandBuffer>::Failure(finished.GetError());
    }
    return Result<CommandBuffer>::Success(std::move(buffer));
}

void CommandEncoder::Abort() noexcept {
    if (!m_initialized) {
        return;
    }
    m_stream.Reset();
    m_usage.Clear();
    m_barriers.Clear();
    m_references.Clear();
    ResetPassState();
    m_inPass = false;
    m_finished = false;
    m_passIndex = 0;
    m_activePassIndex = 0;
}

#if NOVA_RHI_ENABLE_TEST_HOOKS
Result<CommandBuffer> CommandBuffer::CreateSyntheticForTest(
        AllocatorContext allocator, Span<const u8> rawBytes, Span<const Barrier> barriers,
        Span<const CommandUsageRecord> usage, Span<const CommandReference> references, u32 commandCount,
        u32 deviceEpoch, u32 formatVersion, bool sealed) noexcept {
    if (!allocator.IsValid()) {
        return Result<CommandBuffer>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.CommandBuffer"),
                                                    StringView("invalid allocator for synthetic command buffer"), 0});
    }
    if ((!rawBytes.IsEmpty() && rawBytes.Data() == nullptr) || (!barriers.IsEmpty() && barriers.Data() == nullptr) ||
        (!usage.IsEmpty() && usage.Data() == nullptr) || (!references.IsEmpty() && references.Data() == nullptr)) {
        return Result<CommandBuffer>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.CommandBuffer"),
                                                    StringView("synthetic command buffer span has null data"), 0});
    }
    CommandBuffer out;
    out.m_allocator = allocator;
    out.m_bytes = detail::TrivialSlab<u8, kCommandRecordAlignment>(allocator);
    out.m_barriers = detail::TrivialSlab<Barrier>(allocator);
    out.m_usage = detail::TrivialSlab<CommandUsageRecord>(allocator);
    out.m_references = detail::TrivialSlab<CommandReference>(allocator);
    if (!out.m_bytes.AssignCopy(rawBytes.Data(), rawBytes.Size()) ||
        !out.m_barriers.AssignCopy(barriers.Data(), barriers.Size()) ||
        !out.m_usage.AssignCopy(usage.Data(), usage.Size()) ||
        !out.m_references.AssignCopy(references.Data(), references.Size())) {
        return Result<CommandBuffer>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.CommandBuffer"),
                                                    StringView("synthetic command buffer allocation failed"), 0});
    }
    out.m_commandCount = commandCount;
    out.m_formatVersion = formatVersion;
    out.m_deviceEpoch = deviceEpoch;
    out.m_id = g_commandBufferIdCounter.fetch_add(1, std::memory_order_relaxed) + 1;
    out.m_hash = Hash64(out.m_bytes.Data(), out.m_bytes.Size(), 0x434D4442u);
    out.m_sealed = sealed;
    return Result<CommandBuffer>::Success(std::move(out));
}
#endif

SegmentedSubmitResult SubmitCommandSegments(
        DeviceBase& device, Span<const PlannedSegmentDesc> segments, Span<SubmissionToken> outPublishedTokens
#if NOVA_RHI_ENABLE_TEST_HOOKS
        , SegmentFaultInjection injection
#endif
        ) noexcept {
    SegmentedSubmitResult result{};
    if (segments.Size() > UINT32_MAX) {
        result.error = MakeEncoderError(ErrorCode::OutOfCapacity, NOVA_RHI_ENC_MSG("RHI.SubmitSegments"),
                                        NOVA_RHI_ENC_MSG("segment count exceeds 32-bit limit"), 0);
        return result;
    }
    if (!segments.IsEmpty() && segments.Data() == nullptr) {
        result.error = MakeEncoderError(ErrorCode::InvalidArgument, NOVA_RHI_ENC_MSG("RHI.SubmitSegments"),
                                        NOVA_RHI_ENC_MSG("segments span has null data"), 0);
        return result;
    }
    if (outPublishedTokens.Size() < segments.Size()) {
        result.error = MakeEncoderError(ErrorCode::BufferTooSmall, NOVA_RHI_ENC_MSG("RHI.SubmitSegments"),
                                        NOVA_RHI_ENC_MSG("output token buffer smaller than segment count"), 0);
        return result;
    }
    if (!segments.IsEmpty() && outPublishedTokens.Data() == nullptr) {
        result.error = MakeEncoderError(ErrorCode::InvalidArgument, NOVA_RHI_ENC_MSG("RHI.SubmitSegments"),
                                        NOVA_RHI_ENC_MSG("output token buffer has null data"), 0);
        return result;
    }

    // Validate resource liveness and backend constraints before publishing any token.
    FramePreflightRequest request{};
    request.expectedEpoch = device.GetEpoch();
    request.segments = segments;
    const Result<FramePreflightResult> checked = device.PreflightFrame(request);
    if (checked.IsErr()) {
        result.error = checked.GetError();
        return result;
    }
    if (!checked.Value().ok) {
        const FramePreflightError& failure = checked.Value().firstError;
        result.failedSegmentIndex = failure.segmentIndex;
        result.errorByteOffset = failure.commandByteOffset;
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
        result.error = Error{failure.code, StringView(), StringView(), failure.commandByteOffset};
#else
        result.error = Error{failure.code, StringView("RHI.SubmitSegments"), failure.message,
                             failure.commandByteOffset};
#endif
        if (failure.segmentIndex < segments.Size() && failure.commandByteOffset != kInvalidIndex32) {
            const CommandBuffer* buffer = segments[failure.segmentIndex].commandBuffer;
            if (buffer != nullptr) {
                CommandStreamReader reader(buffer->Bytes());
                CommandRecordView record;
                while (reader.Offset() < failure.commandByteOffset && reader.Next(record)) {
                    ++result.errorCommandPosition;
                }
                if (reader.Offset() < buffer->Bytes().Size()) {
                    ++result.errorCommandPosition;
                }
            }
        }
        return result;
    }

    for (u32 s = 0; s < segments.Size(); ++s) {
#if NOVA_RHI_ENABLE_TEST_HOOKS
        if (injection.beforeSubmit != nullptr) {
            injection.beforeSubmit(device, s, injection.context);
        }
#endif
        const Result<SubmissionToken> submitted = device.Submit(*segments[s].commandBuffer);
        if (submitted.IsErr()) {
            result.failedSegmentIndex = s;
            result.error = submitted.GetError();
            result.errorCommandPosition = result.error.position;
            result.errorByteOffset = kInvalidIndex32;
            break;
        }
        outPublishedTokens[s] = submitted.Value();
        result.publishedSegmentCount = s + 1u;
    }
    device.ReleasePreflightReservation(checked.Value().reservationId);
    result.ok = result.publishedSegmentCount == segments.Size();
    return result;
}

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
#undef Fail
#endif
#undef NOVA_RHI_ENC_MSG
#undef NOVA_RHI_NOINLINE

} // namespace nova::rhi
