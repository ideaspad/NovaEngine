#include "sync/tracker.hpp"

#include <utility>

#include "resources/format.hpp"

namespace nova::rhi {

ResourceStateTracker::ResourceStateTracker(AllocatorContext allocator, size_t pendingUseCapacity) noexcept {
    (void)Initialize(allocator, pendingUseCapacity);
}

Result<void> ResourceStateTracker::Initialize(AllocatorContext allocator, size_t pendingUseCapacity) noexcept {
    if (!allocator.IsValid() || pendingUseCapacity == 0) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "invalid tracker allocator or capacity", 1));
    }
    m_allocator = allocator;
    m_buffers = Array<BufferRecord>(allocator);
    m_textures = Array<TextureRecord>(allocator);
    m_pendingUses = detail::PodVec<ResourceUse>(allocator);
    m_barriers = detail::PodVec<Barrier>(allocator);
    if (!m_buffers.Reserve(16) || !m_textures.Reserve(16) || !m_pendingUses.Reserve(pendingUseCapacity) ||
        !m_barriers.Reserve(pendingUseCapacity * 2)) {
        m_buffers.Reset();
        m_textures.Reset();
        m_pendingUses.Reset();
        m_barriers.Reset();
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.StateTracker", "tracker allocation failed", 2));
    }
    m_scopeActive = false;
    m_currentScope = 0;
    m_lastScopeBarrierStart = 0;
    m_lastScopeBarrierCount = 0;
    m_commitCount = 0;
    m_abortCount = 0;
    return Result<void>::Success();
}

ResourceStateTracker::BufferRecord* ResourceStateTracker::FindBuffer(u64 handleRaw) noexcept {
    for (size_t i = 0; i < m_buffers.Size(); ++i) {
        BufferRecord* record = m_buffers.TryGet(i);
        if (record->handle == handleRaw) {
            return record;
        }
    }
    return nullptr;
}

const ResourceStateTracker::BufferRecord* ResourceStateTracker::FindBuffer(u64 handleRaw) const noexcept {
    for (size_t i = 0; i < m_buffers.Size(); ++i) {
        const BufferRecord* record = m_buffers.TryGet(i);
        if (record->handle == handleRaw) {
            return record;
        }
    }
    return nullptr;
}

ResourceStateTracker::TextureRecord* ResourceStateTracker::FindTexture(u64 handleRaw) noexcept {
    for (size_t i = 0; i < m_textures.Size(); ++i) {
        TextureRecord* record = m_textures.TryGet(i);
        if (record->handle == handleRaw) {
            return record;
        }
    }
    return nullptr;
}

const ResourceStateTracker::TextureRecord* ResourceStateTracker::FindTexture(u64 handleRaw) const noexcept {
    for (size_t i = 0; i < m_textures.Size(); ++i) {
        const TextureRecord* record = m_textures.TryGet(i);
        if (record->handle == handleRaw) {
            return record;
        }
    }
    return nullptr;
}

ResourceStateTracker::TextureSubresource* ResourceStateTracker::FindSubresource(TextureRecord& texture, u32 mip,
                                                                                u32 layer,
                                                                                TextureAspect aspect) noexcept {
    for (size_t i = 0; i < texture.subresources.Size(); ++i) {
        TextureSubresource* sub = texture.subresources.TryGet(i);
        if (sub->mip == mip && sub->layer == layer && sub->aspect == aspect) {
            return sub;
        }
    }
    return nullptr;
}

const ResourceStateTracker::TextureSubresource* ResourceStateTracker::FindSubresource(
        const TextureRecord& texture, u32 mip, u32 layer, TextureAspect aspect) const noexcept {
    for (size_t i = 0; i < texture.subresources.Size(); ++i) {
        const TextureSubresource* sub = texture.subresources.TryGet(i);
        if (sub->mip == mip && sub->layer == layer && sub->aspect == aspect) {
            return sub;
        }
    }
    return nullptr;
}

ResourceStateTracker::TextureSubresource* ResourceStateTracker::EnsureSubresource(TextureRecord& texture, u32 mip,
                                                                                  u32 layer,
                                                                                  TextureAspect aspect) noexcept {
    TextureSubresource* existing = FindSubresource(texture, mip, layer, aspect);
    if (existing != nullptr) {
        return existing;
    }
    if (!texture.subresources.Reserve(texture.subresources.Size() + 1)) {
        return nullptr;
    }
    TextureSubresource created;
    created.mip = mip;
    created.layer = layer;
    created.aspect = aspect;
    created.committedRegions = detail::PodVec<Rect2U>(m_allocator);
    created.candidateRegions = detail::PodVec<Rect2U>(m_allocator);
    if (!texture.subresources.TryPushBack(std::move(created))) {
        return nullptr;
    }
    return texture.subresources.TryGet(texture.subresources.Size() - 1);
}

Result<void> ResourceStateTracker::RegisterBuffer(u64 handleRaw, u64 sizeBytes) noexcept {
    if (handleRaw == 0 || sizeBytes == 0) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "invalid buffer registration", 1));
    }
    if (FindBuffer(handleRaw) != nullptr) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::AlreadyExists, "RHI.StateTracker", "buffer already registered", 2));
    }
    if (!m_buffers.Reserve(m_buffers.Size() + 1)) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.StateTracker", "buffer table allocation failed", 3));
    }
    BufferRecord record;
    record.handle = handleRaw;
    record.size = sizeBytes;
    record.committedValid = detail::PodVec<ByteInterval>(m_allocator);
    record.candidateValid = detail::PodVec<ByteInterval>(m_allocator);
    if (!record.committedValid.Reserve(16) || !record.candidateValid.Reserve(16)) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.StateTracker", "buffer range allocation failed", 4));
    }
    if (!m_buffers.TryPushBack(std::move(record))) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.StateTracker", "buffer table push failed", 5));
    }
    return Result<void>::Success();
}

Result<void> ResourceStateTracker::RegisterTexture(u64 handleRaw, const NormalizedTextureDesc& desc) noexcept {
    if (handleRaw == 0 || desc.mipLevels == 0 || desc.arrayLayers == 0) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "invalid texture registration", 1));
    }
    if (FindTexture(handleRaw) != nullptr) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::AlreadyExists, "RHI.StateTracker", "texture already registered", 2));
    }
    if (!m_textures.Reserve(m_textures.Size() + 1)) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.StateTracker", "texture table allocation failed", 3));
    }
    TextureRecord record;
    record.handle = handleRaw;
    record.desc = desc;
    record.subresources = Array<TextureSubresource>(m_allocator);
    if (!m_textures.TryPushBack(std::move(record))) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.StateTracker", "texture table push failed", 4));
    }
    return Result<void>::Success();
}

bool ResourceStateTracker::UnregisterBuffer(u64 handleRaw) noexcept {
    if (handleRaw == 0 || m_scopeActive) {
        return false;
    }
    for (size_t i = 0; i < m_buffers.Size(); ++i) {
        if (m_buffers.TryGet(i)->handle == handleRaw) {
            if (i + 1u < m_buffers.Size()) {
                *m_buffers.TryGet(i) = std::move(*m_buffers.TryGet(m_buffers.Size() - 1u));
            }
            m_buffers.PopBack();
            return true;
        }
    }
    return false;
}

bool ResourceStateTracker::UnregisterTexture(u64 handleRaw) noexcept {
    if (handleRaw == 0 || m_scopeActive) {
        return false;
    }
    for (size_t i = 0; i < m_textures.Size(); ++i) {
        if (m_textures.TryGet(i)->handle == handleRaw) {
            if (i + 1u < m_textures.Size()) {
                *m_textures.TryGet(i) = std::move(*m_textures.TryGet(m_textures.Size() - 1u));
            }
            m_textures.PopBack();
            return true;
        }
    }
    return false;
}

bool ResourceStateTracker::UnregisterResource(ResourceKind kind, u64 handleRaw) noexcept {
    if (kind == ResourceKind::Buffer) {
        return UnregisterBuffer(handleRaw);
    }
    if (kind == ResourceKind::Texture) {
        return UnregisterTexture(handleRaw);
    }
    return false;
}

void ResourceStateTracker::Reset() noexcept {
    m_buffers.Clear();
    m_textures.Clear();
    m_pendingUses.Clear();
    m_barriers.Clear();
    m_scopeActive = false;
    m_currentScope = 0;
    m_lastScopeBarrierStart = 0;
    m_lastScopeBarrierCount = 0;
    m_commitCount = 0;
    m_abortCount = 0;
}

bool ResourceStateTracker::HasResource(ResourceKind kind, u64 handleRaw) const noexcept {
    if (kind == ResourceKind::Buffer) {
        return FindBuffer(handleRaw) != nullptr;
    }
    if (kind == ResourceKind::Texture) {
        return FindTexture(handleRaw) != nullptr;
    }
    return false;
}

bool ResourceStateTracker::ResolveAspects(Format format, TextureAspect requested, TextureAspect* out,
                                          u32& outCount) noexcept {
    const FormatInfo info = GetFormatInfo(format);
    if (!info.known) {
        return false;
    }
    if (requested == TextureAspect::Color) {
        if (info.depth || info.stencil) {
            return false;
        }
        out[0] = TextureAspect::Color;
        outCount = 1;
        return true;
    }
    if (requested == TextureAspect::Depth) {
        if (!info.depth) {
            return false;
        }
        out[0] = TextureAspect::Depth;
        outCount = 1;
        return true;
    }
    if (requested == TextureAspect::Stencil) {
        if (!info.stencil) {
            return false;
        }
        out[0] = TextureAspect::Stencil;
        outCount = 1;
        return true;
    }
    if (requested == TextureAspect::All) {
        if (info.depth && info.stencil) {
            out[0] = TextureAspect::Depth;
            out[1] = TextureAspect::Stencil;
            outCount = 2;
            return true;
        }
        if (info.depth) {
            out[0] = TextureAspect::Depth;
            outCount = 1;
            return true;
        }
        if (info.stencil) {
            out[0] = TextureAspect::Stencil;
            outCount = 1;
            return true;
        }
        out[0] = TextureAspect::Color;
        outCount = 1;
        return true;
    }
    return false;
}

bool ResourceStateTracker::BufferRangesOverlap(u64 aOffset, u64 aSize, u64 bOffset, u64 bSize) noexcept {
    const u64 aEnd = aOffset + aSize;
    const u64 bEnd = bOffset + bSize;
    return aOffset < bEnd && bOffset < aEnd;
}

bool ResourceStateTracker::TextureRangesOverlap(const ResourceUse& a, const ResourceUse& b) noexcept {
    if (a.baseMipLevel >= b.baseMipLevel + b.mipLevelCount || b.baseMipLevel >= a.baseMipLevel + a.mipLevelCount) {
        return false;
    }
    if (a.baseArrayLayer >= b.baseArrayLayer + b.layerCount ||
        b.baseArrayLayer >= a.baseArrayLayer + a.layerCount) {
        return false;
    }
    const bool aspectOverlap =
            a.aspect == TextureAspect::All || b.aspect == TextureAspect::All || a.aspect == b.aspect;
    return aspectOverlap;
}

Result<void> ResourceStateTracker::BeginScope(u64 scopeId) noexcept {
    if (m_scopeActive) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "RHI.StateTracker", "scope already active", 1));
    }
    m_pendingUses.Clear();
    m_currentScope = scopeId;
    m_scopeActive = true;
    m_lastScopeBarrierStart = m_barriers.Size();
    m_lastScopeBarrierCount = 0;
    return Result<void>::Success();
}

Result<void> ResourceStateTracker::RecordUse(const ResourceUse& use) noexcept {
    if (!m_scopeActive) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "RHI.StateTracker", "use recorded outside scope", 1));
    }
    if (use.handle == 0 || use.stages == PipelineStage::None || use.access == AccessFlags::None) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "undeclared pipeline stage or access in usage", 2));
    }
    if (use.writes && (static_cast<u64>(use.access) & static_cast<u64>(AllWriteAccess())) == 0) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "write use declares no write access", 3));
    }
    if (use.kind == ResourceKind::Buffer) {
        BufferRecord* buffer = FindBuffer(use.handle);
        if (buffer == nullptr) {
            return Result<void>::Failure(
                    NOVA_RHI_MAKE_ERROR(ErrorCode::NotFound, "RHI.StateTracker", "buffer is not registered", 4));
        }
        if (use.sizeBytes == 0) {
            if (use.offset != 0) {
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "whole-buffer use must have offset 0", 5));
            }
        } else if (use.offset > buffer->size || use.sizeBytes > buffer->size - use.offset) {
            return Result<void>::Failure(
                    NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "buffer use range exceeds size", 6));
        }
        for (size_t i = 0; i < m_pendingUses.Size(); ++i) {
            const ResourceUse* other = m_pendingUses.TryGet(i);
            if (other->kind != ResourceKind::Buffer || other->handle != use.handle) {
                continue;
            }
            const u64 aOff = other->offset;
            const u64 aSize = other->sizeBytes == 0 ? buffer->size - other->offset : other->sizeBytes;
            const u64 bOff = use.offset;
            const u64 bSize = use.sizeBytes == 0 ? buffer->size - use.offset : use.sizeBytes;
            if (BufferRangesOverlap(aOff, aSize, bOff, bSize) && (other->writes || use.writes)) {
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "RHI.StateTracker", "overlapping read/write buffer use in same scope", static_cast<u32>(i + 1)));
            }
        }
    } else if (use.kind == ResourceKind::Texture) {
        TextureRecord* texture = FindTexture(use.handle);
        if (texture == nullptr) {
            return Result<void>::Failure(
                    NOVA_RHI_MAKE_ERROR(ErrorCode::NotFound, "RHI.StateTracker", "texture is not registered", 7));
        }
        if (use.layout == ResourceLayout::Undefined) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "image usage must declare a layout", 8));
        }
        if (use.mipLevelCount == 0 || use.layerCount == 0 || use.baseMipLevel >= texture->desc.mipLevels ||
            use.mipLevelCount > texture->desc.mipLevels - use.baseMipLevel ||
            use.baseArrayLayer >= texture->desc.arrayLayers ||
            use.layerCount > texture->desc.arrayLayers - use.baseArrayLayer) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "texture use subresource range exceeds texture", 9));
        }
        if (!TextureFormatSupportsAspect(texture->desc.format, use.aspect)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "texture use aspect incompatible with format", 10));
        }
        for (size_t i = 0; i < m_pendingUses.Size(); ++i) {
            const ResourceUse* other = m_pendingUses.TryGet(i);
            if (other->kind != ResourceKind::Texture || other->handle != use.handle) {
                continue;
            }
            if (TextureRangesOverlap(*other, use) && (other->writes || use.writes)) {
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "RHI.StateTracker", "overlapping read/write texture use in same scope", static_cast<u32>(i + 1)));
            }
        }
    } else {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "unsupported resource kind", 11));
    }
    if (!m_pendingUses.Reserve(m_pendingUses.Size() + 1)) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.StateTracker", "pending use table allocation failed", 12));
    }
    if (!m_pendingUses.TryPushBack(use)) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.StateTracker", "pending use push failed", 13));
    }
    return Result<void>::Success();
}

bool ResourceStateTracker::RangeCovered(const detail::PodVec<ByteInterval>& intervals, u64 offset, u64 end) noexcept {
    if (offset >= end) {
        return true;
    }
    u64 position = offset;
    for (size_t i = 0; i < intervals.Size(); ++i) {
        const ByteInterval* interval = intervals.TryGet(i);
        if (interval->end <= position) {
            continue;
        }
        if (interval->offset > position) {
            return false;
        }
        if (interval->end >= end) {
            return true;
        }
        position = interval->end;
    }
    return position >= end;
}

bool ResourceStateTracker::AddInterval(detail::PodVec<ByteInterval>& intervals, u64 offset, u64 end) noexcept {
    if (offset >= end) {
        return true;
    }
    if (!intervals.Reserve(intervals.Size() + 1)) {
        return false;
    }
    ByteInterval incoming;
    incoming.offset = offset;
    incoming.end = end;
    size_t pos = 0;
    while (pos < intervals.Size() && intervals.TryGet(pos)->offset < offset) {
        ++pos;
    }
    if (!intervals.TryPushBack(incoming)) {
        return false;
    }
    for (size_t i = intervals.Size() - 1; i > pos; --i) {
        *intervals.TryGet(i) = *intervals.TryGet(i - 1);
    }
    *intervals.TryGet(pos) = incoming;
    // Merge with next while overlapping/adjacent.
    while (pos + 1 < intervals.Size()) {
        ByteInterval* current = intervals.TryGet(pos);
        ByteInterval* next = intervals.TryGet(pos + 1);
        if (next->offset > current->end) {
            break;
        }
        if (next->end > current->end) {
            current->end = next->end;
        }
        for (size_t i = pos + 1; i + 1 < intervals.Size(); ++i) {
            *intervals.TryGet(i) = *intervals.TryGet(i + 1);
        }
        intervals.PopBack();
    }
    while (pos > 0) {
        ByteInterval* previous = intervals.TryGet(pos - 1);
        ByteInterval* current = intervals.TryGet(pos);
        if (current->offset > previous->end) {
            break;
        }
        if (current->end > previous->end) {
            previous->end = current->end;
        }
        for (size_t i = pos; i + 1 < intervals.Size(); ++i) {
            *intervals.TryGet(i) = *intervals.TryGet(i + 1);
        }
        intervals.PopBack();
        --pos;
    }
    return true;
}

bool ResourceStateTracker::RemoveInterval(detail::PodVec<ByteInterval>& intervals, u64 offset, u64 end) noexcept {
    if (offset >= end) {
        return true;
    }
    size_t i = 0;
    while (i < intervals.Size()) {
        ByteInterval* current = intervals.TryGet(i);
        if (current->end <= offset || current->offset >= end) {
            ++i;
            continue;
        }
        if (offset <= current->offset && end >= current->end) {
            // Entire interval removed.
            for (size_t k = i; k + 1 < intervals.Size(); ++k) {
                *intervals.TryGet(k) = *intervals.TryGet(k + 1);
            }
            intervals.PopBack();
            continue;
        }
        if (offset <= current->offset) {
            // Trim left.
            current->offset = end;
            ++i;
            continue;
        }
        if (end >= current->end) {
            // Trim right.
            current->end = offset;
            ++i;
            continue;
        }
        // Split into [current->offset, offset) and [end, current->end).
        const ByteInterval right{end, current->end};
        if (!intervals.Reserve(intervals.Size() + 1)) {
            return false;
        }
        current = intervals.TryGet(i);
        current->end = offset;
        if (!intervals.TryPushBack(right)) {
            return false;
        }
        for (size_t k = intervals.Size() - 1; k > i + 1; --k) {
            *intervals.TryGet(k) = *intervals.TryGet(k - 1);
        }
        *intervals.TryGet(i + 1) = right;
        i += 2;
    }
    return true;
}

bool ResourceStateTracker::CopyIntervals(const detail::PodVec<ByteInterval>& from,
                                         detail::PodVec<ByteInterval>& to) noexcept {
    return to.AssignCopy(from.Data(), from.Size());
}

bool ResourceStateTracker::CopyRects(const detail::PodVec<Rect2U>& from, detail::PodVec<Rect2U>& to) noexcept {
    return to.AssignCopy(from.Data(), from.Size());
}

bool ResourceStateTracker::AddRect(detail::PodVec<Rect2U>& rects, Rect2U rect) noexcept {
    if (rect.x0 >= rect.x1 || rect.y0 >= rect.y1) {
        return true;
    }
    size_t i = 0;
    while (i < rects.Size()) {
        const Rect2U* r = rects.TryGet(i);
        if (r->x0 <= rect.x0 && r->y0 <= rect.y0 && r->x1 >= rect.x1 && r->y1 >= rect.y1) {
            return true;
        }
        if (rect.x0 <= r->x0 && rect.y0 <= r->y0 && rect.x1 >= r->x1 && rect.y1 >= r->y1) {
            if (i + 1u < rects.Size()) {
                *rects.TryGet(i) = *rects.TryGet(rects.Size() - 1u);
            }
            rects.PopBack();
            continue;
        }
        ++i;
    }
    if (!rects.Reserve(rects.Size() + 1u)) {
        return false;
    }
    return rects.TryPushBack(rect);
}

bool ResourceStateTracker::IsBookedUseContentValid(const ResourceUse& use, u32 useIndex) const noexcept {
    if (!use.needsOldContents) {
        return true;
    }
    if (use.kind == ResourceKind::Buffer) {
        const BufferRecord* buffer = FindBuffer(use.handle);
        if (buffer == nullptr) {
            return false;
        }
        const u64 offset = use.offset;
        const u64 end = use.sizeBytes == 0 ? buffer->size : use.offset + use.sizeBytes;
        if (!RangeCovered(buffer->candidateValid, offset, end)) {
            return false;
        }
        return true;
    }
    if (use.kind == ResourceKind::Texture) {
        const TextureRecord* texture = FindTexture(use.handle);
        if (texture == nullptr) {
            return false;
        }
        TextureAspect aspects[2] = {TextureAspect::Color, TextureAspect::Color};
        u32 aspectCount = 0;
        if (!ResolveAspects(texture->desc.format, use.aspect, aspects, aspectCount)) {
            return false;
        }
        for (u32 mip = use.baseMipLevel; mip < use.baseMipLevel + use.mipLevelCount; ++mip) {
            for (u32 layer = use.baseArrayLayer; layer < use.baseArrayLayer + use.layerCount; ++layer) {
                for (u32 a = 0; a < aspectCount; ++a) {
                    const TextureSubresource* sub = FindSubresource(*texture, mip, layer, aspects[a]);
                    if (sub == nullptr || !sub->candidate.contentsValid) {
                        return false;
                    }
                }
            }
        }
        return true;
    }
    (void)useIndex;
    return false;
}

bool ResourceStateTracker::EmitBarrier(TrackedState& previous, const ResourceUse& use, ResourceKind kind, u64 handle,
                                       u32 mip, u32 layer, TextureAspect aspect, bool isImage, u64 bufferOffset,
                                       u64 bufferSize) noexcept {
    const bool transition = isImage && previous.layout != use.layout;
    const bool hazard = previous.lastWasWrite || (previous.hasReaders && use.writes);
    if (transition || hazard) {
        Barrier barrier;
        barrier.kind = kind;
        barrier.handle = handle;
        if (kind == ResourceKind::Buffer) {
            barrier.bufferOffset = bufferOffset;
            barrier.bufferSize = bufferSize;
        } else {
            barrier.baseMipLevel = mip;
            barrier.mipLevelCount = 1;
            barrier.baseArrayLayer = layer;
            barrier.layerCount = 1;
            barrier.aspect = aspect;
            barrier.oldLayout = previous.layout;
            barrier.newLayout = use.layout;
        }
        barrier.srcStageMask = AnyStage(previous.frontierStages) ? previous.frontierStages : PipelineStage::TopOfPipe;
        barrier.srcAccessMask = previous.lastWasWrite || previous.hasReaders ? previous.frontierAccess
                                                                               : AccessFlags::None;
        if (use.writes) {
            barrier.dstStageMask = use.stages;
            barrier.dstAccessMask = use.access;
        } else {
            barrier.dstStageMask = PipelineStage::AllCommands;
            barrier.dstAccessMask = AccessFlags::MemoryRead;
        }
        if (!m_barriers.Reserve(m_barriers.Size() + 1) || !m_barriers.TryPushBack(barrier)) {
            return false;
        }
        previous.frontierStages = PipelineStage::None;
        previous.frontierAccess = AccessFlags::None;
        previous.hasReaders = false;
    }
    if (use.writes) {
        previous.frontierStages = use.stages;
        previous.frontierAccess = use.access;
        previous.hasReaders = false;
        previous.lastWasWrite = true;
    } else {
        previous.frontierStages = previous.frontierStages | use.stages;
        previous.frontierAccess = previous.frontierAccess | use.access;
        previous.hasReaders = true;
        previous.lastWasWrite = false;
    }
    previous.layout = use.layout;
    return true;
}

Result<void> ResourceStateTracker::EndScope() noexcept {
    if (!m_scopeActive) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "RHI.StateTracker", "no active scope", 1));
    }
    for (size_t i = 0; i < m_pendingUses.Size(); ++i) {
        const ResourceUse* use = m_pendingUses.TryGet(i);
        if (!IsBookedUseContentValid(*use, static_cast<u32>(i + 1))) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "RHI.StateTracker", "uninitialized read of resource contents", static_cast<u32>(i + 1)));
        }
    }
    const size_t start = m_barriers.Size();
    for (size_t i = 0; i < m_pendingUses.Size(); ++i) {
        const ResourceUse* use = m_pendingUses.TryGet(i);
        if (use->kind == ResourceKind::Buffer) {
            BufferRecord* buffer = FindBuffer(use->handle);
            if (buffer == nullptr) {
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::NotFound, "RHI.StateTracker", "buffer unregistered before EndScope", 1));
            }
            const u64 offset = use->offset;
            const u64 size = use->sizeBytes == 0 ? buffer->size : use->sizeBytes;
            if (!EmitBarrier(buffer->candidate, *use, ResourceKind::Buffer, use->handle, 0, 0, TextureAspect::Color,
                             false, offset, size)) {
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.StateTracker", "barrier table allocation failed", 2));
            }
            if (use->discardContents) {
                if (!RemoveInterval(buffer->candidateValid, offset, offset + size)) {
                    return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.StateTracker", "valid range discard allocation failed", 6));
                }
                buffer->candidate.contentsValid = RangeCovered(buffer->candidateValid, 0, buffer->size);
            } else if (use->writes) {
                if (!AddInterval(buffer->candidateValid, offset, offset + size)) {
                    return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.StateTracker", "valid range allocation failed", 3));
                }
                buffer->candidate.contentsValid = RangeCovered(buffer->candidateValid, 0, buffer->size);
            }
        } else if (use->kind == ResourceKind::Texture) {
            TextureRecord* texture = FindTexture(use->handle);
            if (texture == nullptr) {
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::NotFound, "RHI.StateTracker", "texture unregistered before EndScope", 4));
            }
            TextureAspect aspects[2] = {TextureAspect::Color, TextureAspect::Color};
            u32 aspectCount = 0;
            (void)ResolveAspects(texture->desc.format, use->aspect, aspects, aspectCount);
            for (u32 mip = use->baseMipLevel; mip < use->baseMipLevel + use->mipLevelCount; ++mip) {
                for (u32 layer = use->baseArrayLayer; layer < use->baseArrayLayer + use->layerCount; ++layer) {
                    for (u32 a = 0; a < aspectCount; ++a) {
                        TextureSubresource* sub = EnsureSubresource(*texture, mip, layer, aspects[a]);
                        if (sub == nullptr) {
                            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.StateTracker", "subresource table allocation failed", 4));
                        }
                        if (!EmitBarrier(sub->candidate, *use, ResourceKind::Texture, use->handle, mip, layer,
                                         aspects[a], true, 0, 0)) {
                            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.StateTracker", "barrier table allocation failed", 5));
                        }
                        if (use->discardContents) {
                            sub->candidate.contentsValid = false;
                            sub->candidateRegions.Clear();
                        } else if (use->writes) {
                            const bool nowValid =
                                    use->fullCoverage || (sub->candidate.contentsValid && use->needsOldContents);
                            sub->candidate.contentsValid = nowValid;
                            if (use->fullCoverage) {
                                Extent3D mipExt{};
                                if (ComputeMipExtent(texture->desc, mip, mipExt).IsOk()) {
                                    sub->candidateRegions.Clear();
                                    (void)AddRect(sub->candidateRegions, Rect2U{0, 0, mipExt.width, mipExt.height});
                                }
                            } else if (!nowValid) {
                                sub->candidateRegions.Clear();
                            }
                        }
                    }
                }
            }
        }
    }
    m_lastScopeBarrierStart = start;
    m_lastScopeBarrierCount = m_barriers.Size() - start;
    m_scopeActive = false;
    m_pendingUses.Clear();
    return Result<void>::Success();
}

Span<const Barrier> ResourceStateTracker::LastScopeBarriers() const noexcept {
    if (m_lastScopeBarrierCount == 0 || m_lastScopeBarrierStart > m_barriers.Size()) {
        return Span<const Barrier>();
    }
    return m_barriers.AsSpan().Subspan(m_lastScopeBarrierStart, m_lastScopeBarrierCount);
}

void ResourceStateTracker::CommitSubmission() noexcept {
    for (size_t i = 0; i < m_buffers.Size(); ++i) {
        BufferRecord* buffer = m_buffers.TryGet(i);
        buffer->committed = buffer->candidate;
        (void)CopyIntervals(buffer->candidateValid, buffer->committedValid);
    }
    for (size_t i = 0; i < m_textures.Size(); ++i) {
        TextureRecord* texture = m_textures.TryGet(i);
        for (size_t j = 0; j < texture->subresources.Size(); ++j) {
            TextureSubresource* sub = texture->subresources.TryGet(j);
            sub->committed = sub->candidate;
            (void)CopyRects(sub->candidateRegions, sub->committedRegions);
        }
    }
    m_pendingUses.Clear();
    m_barriers.Clear();
    m_scopeActive = false;
    m_lastScopeBarrierStart = 0;
    m_lastScopeBarrierCount = 0;
    ++m_commitCount;
}

void ResourceStateTracker::AbortSubmission() noexcept {
    for (size_t i = 0; i < m_buffers.Size(); ++i) {
        BufferRecord* buffer = m_buffers.TryGet(i);
        buffer->candidate = buffer->committed;
        (void)CopyIntervals(buffer->committedValid, buffer->candidateValid);
    }
    for (size_t i = 0; i < m_textures.Size(); ++i) {
        TextureRecord* texture = m_textures.TryGet(i);
        for (size_t j = 0; j < texture->subresources.Size(); ++j) {
            TextureSubresource* sub = texture->subresources.TryGet(j);
            sub->candidate = sub->committed;
            (void)CopyRects(sub->committedRegions, sub->candidateRegions);
        }
    }
    m_pendingUses.Clear();
    m_barriers.Clear();
    m_scopeActive = false;
    m_lastScopeBarrierStart = 0;
    m_lastScopeBarrierCount = 0;
    ++m_abortCount;
}

void ResourceStateTracker::InvalidateResourceContents(ResourceKind kind, u64 handleRaw, u64 bufferOffset,
                                                      u64 bufferSize) noexcept {
    if (kind == ResourceKind::Buffer) {
        BufferRecord* buffer = FindBuffer(handleRaw);
        if (buffer == nullptr) {
            return;
        }
        const u64 offset = bufferSize == 0 ? 0 : bufferOffset;
        const u64 end = bufferSize == 0 ? buffer->size
                                        : (bufferOffset <= buffer->size && bufferSize <= buffer->size - bufferOffset
                                                   ? bufferOffset + bufferSize
                                                   : buffer->size);
        if (offset == 0 && end >= buffer->size) {
            buffer->committedValid.Clear();
            buffer->candidateValid.Clear();
        } else {
            if (!RemoveInterval(buffer->committedValid, offset, end)) {
                buffer->committedValid.Clear();
            }
            if (!RemoveInterval(buffer->candidateValid, offset, end)) {
                buffer->candidateValid.Clear();
            }
        }
        buffer->committed.contentsValid = RangeCovered(buffer->committedValid, 0, buffer->size);
        buffer->candidate.contentsValid = RangeCovered(buffer->candidateValid, 0, buffer->size);
    } else if (kind == ResourceKind::Texture) {
        TextureRecord* texture = FindTexture(handleRaw);
        if (texture == nullptr) {
            return;
        }
        for (size_t j = 0; j < texture->subresources.Size(); ++j) {
            TextureSubresource* sub = texture->subresources.TryGet(j);
            sub->committed.contentsValid = false;
            sub->candidate.contentsValid = false;
            sub->committedRegions.Clear();
            sub->candidateRegions.Clear();
        }
    }
}

Result<void> ResourceStateTracker::MarkExternalBufferWritten(BufferHandle handle, u64 offset, u64 sizeBytes,
                                                             bool commitImmediately) noexcept {
    if (!handle.IsValid() || sizeBytes == 0u) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "external buffer write requires valid handle and nonzero size", 1));
    }
    BufferRecord* buffer = FindBuffer(handle.value);
    if (buffer == nullptr) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::NotFound, "RHI.StateTracker", "buffer not registered", 2));
    }
    if (offset > buffer->size || sizeBytes > buffer->size - offset) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "external buffer write exceeds buffer size", 3));
    }
    if (!AddInterval(buffer->candidateValid, offset, offset + sizeBytes)) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.StateTracker", "range allocation failed", 4));
    }
    buffer->candidate.contentsValid = RangeCovered(buffer->candidateValid, 0, buffer->size);
    if (commitImmediately) {
        if (!AddInterval(buffer->committedValid, offset, offset + sizeBytes)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.StateTracker", "committed range allocation failed", 5));
        }
        buffer->committed.contentsValid = RangeCovered(buffer->committedValid, 0, buffer->size);
    }
    return Result<void>::Success();
}

Result<void> ResourceStateTracker::MarkExternalTextureRegionWritten(TextureHandle handle, u32 mipLevel, u32 arrayLayer,
                                                                    TextureAspect aspect, Origin3D origin,
                                                                    Extent3D extent, ResourceLayout layout,
                                                                    bool commitImmediately) noexcept {
    if (!handle.IsValid() || extent.width == 0u || extent.height == 0u || extent.depth == 0u) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "external texture write requires valid handle and nonzero extent", 1));
    }
    TextureRecord* texture = FindTexture(handle.value);
    if (texture == nullptr) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::NotFound, "RHI.StateTracker", "texture not registered", 2));
    }
    if (mipLevel >= texture->desc.mipLevels || arrayLayer >= texture->desc.arrayLayers) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "external texture mip or layer out of range", 3));
    }
    Extent3D mipExtent{};
    if (ComputeMipExtent(texture->desc, mipLevel, mipExtent).IsErr() || origin.x > mipExtent.width ||
        extent.width > mipExtent.width - origin.x || origin.y > mipExtent.height ||
        extent.height > mipExtent.height - origin.y || origin.z > mipExtent.depth ||
        extent.depth > mipExtent.depth - origin.z) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "external texture write region out of bounds", 4));
    }
    TextureAspect aspects[2] = {TextureAspect::Color, TextureAspect::Color};
    u32 aspectCount = 0;
    if (!ResolveAspects(texture->desc.format, aspect, aspects, aspectCount)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "external texture write aspect incompatible with format", 5));
    }
    const Rect2U region{origin.x, origin.y, origin.x + extent.width, origin.y + extent.height};
    const Rect2U fullMip{0, 0, mipExtent.width, mipExtent.height};
    auto applyLayoutFrontier = [](TrackedState& state, ResourceLayout targetLayout) noexcept {
        if (targetLayout == ResourceLayout::Undefined) {
            return;
        }
        state.layout = targetLayout;
        switch (targetLayout) {
            case ResourceLayout::CopyDst:
                state.frontierStages = PipelineStage::Transfer;
                state.frontierAccess = AccessFlags::TransferWrite;
                state.hasReaders = false;
                state.lastWasWrite = true;
                break;
            case ResourceLayout::ColorAttachment:
                state.frontierStages = PipelineStage::ColorAttachmentOutput;
                state.frontierAccess = AccessFlags::ColorAttachmentWrite;
                state.hasReaders = false;
                state.lastWasWrite = true;
                break;
            case ResourceLayout::DepthStencilAttachment:
                state.frontierStages = PipelineStage::DepthStencilAttachment;
                state.frontierAccess = AccessFlags::DepthStencilWrite;
                state.hasReaders = false;
                state.lastWasWrite = true;
                break;
            case ResourceLayout::General:
                state.frontierStages = PipelineStage::AllCommands;
                state.frontierAccess = AccessFlags::MemoryWrite;
                state.hasReaders = false;
                state.lastWasWrite = true;
                break;
            case ResourceLayout::ShaderReadOnly:
            case ResourceLayout::DepthStencilReadOnly:
            case ResourceLayout::CopySrc:
            case ResourceLayout::Present:
                state.frontierStages = PipelineStage::None;
                state.frontierAccess = AccessFlags::None;
                state.hasReaders = false;
                state.lastWasWrite = false;
                break;
            case ResourceLayout::Undefined:
                break;
        }
    };
    for (u32 a = 0; a < aspectCount; ++a) {
        TextureSubresource* sub = EnsureSubresource(*texture, mipLevel, arrayLayer, aspects[a]);
        if (sub == nullptr) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.StateTracker", "subresource table allocation failed", 6));
        }
        if (!AddRect(sub->candidateRegions, region)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.StateTracker", "candidate region allocation failed", 7));
        }
        applyLayoutFrontier(sub->candidate, layout);
        sub->candidate.contentsValid = IsRectCoveredByUnion2D(sub->candidateRegions.AsSpan(), fullMip);
        if (commitImmediately) {
            if (!AddRect(sub->committedRegions, region)) {
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.StateTracker", "committed region allocation failed", 8));
            }
            applyLayoutFrontier(sub->committed, layout);
            sub->committed.contentsValid = IsRectCoveredByUnion2D(sub->committedRegions.AsSpan(), fullMip);
        }
    }
    return Result<void>::Success();
}

Result<ResourceSnapshot> ResourceStateTracker::Query(ResourceKind kind, u64 handleRaw, u32 mipLevel, u32 arrayLayer,
                                                     TextureAspect aspect, bool candidate) const noexcept {
    ResourceSnapshot snapshot;
    if (kind == ResourceKind::Buffer) {
        const BufferRecord* buffer = FindBuffer(handleRaw);
        if (buffer == nullptr) {
            return Result<ResourceSnapshot>::Failure(
                    NOVA_RHI_MAKE_ERROR(ErrorCode::NotFound, "RHI.StateTracker", "buffer not registered", 1));
        }
        const TrackedState& state = candidate ? buffer->candidate : buffer->committed;
        snapshot.frontierStages = state.frontierStages;
        snapshot.frontierAccess = state.frontierAccess;
        snapshot.layout = state.layout;
        snapshot.hasReaders = state.hasReaders;
        snapshot.lastWasWrite = state.lastWasWrite;
        snapshot.contentsValid = RangeCovered(candidate ? buffer->candidateValid : buffer->committedValid, 0,
                                              buffer->size);
        return Result<ResourceSnapshot>::Success(snapshot);
    }
    if (kind == ResourceKind::Texture) {
        const TextureRecord* texture = FindTexture(handleRaw);
        if (texture == nullptr) {
            return Result<ResourceSnapshot>::Failure(
                    NOVA_RHI_MAKE_ERROR(ErrorCode::NotFound, "RHI.StateTracker", "texture not registered", 2));
        }
        const TextureSubresource* sub = FindSubresource(*texture, mipLevel, arrayLayer, aspect);
        if (sub == nullptr) {
            return Result<ResourceSnapshot>::Success(snapshot);
        }
        const TrackedState& state = candidate ? sub->candidate : sub->committed;
        snapshot.frontierStages = state.frontierStages;
        snapshot.frontierAccess = state.frontierAccess;
        snapshot.layout = state.layout;
        snapshot.hasReaders = state.hasReaders;
        snapshot.lastWasWrite = state.lastWasWrite;
        snapshot.contentsValid = state.contentsValid;
        return Result<ResourceSnapshot>::Success(snapshot);
    }
    return Result<ResourceSnapshot>::Failure(
            NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "unsupported resource kind", 3));
}

Result<bool> ResourceStateTracker::IsBufferRangeValid(u64 handleRaw, u64 offset, u64 sizeBytes,
                                                      bool candidate) const noexcept {
    const BufferRecord* buffer = FindBuffer(handleRaw);
    if (buffer == nullptr) {
        return Result<bool>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::NotFound, "RHI.StateTracker", "buffer not registered", 1));
    }
    if (sizeBytes == 0) {
        if (offset != 0) {
            return Result<bool>::Failure(
                    NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "invalid whole range", 2));
        }
        sizeBytes = buffer->size;
    } else if (offset > buffer->size || sizeBytes > buffer->size - offset) {
        return Result<bool>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "range exceeds buffer", 3));
    }
    return Result<bool>::Success(RangeCovered(candidate ? buffer->candidateValid : buffer->committedValid, offset,
                                              offset + sizeBytes));
}

Result<bool> ResourceStateTracker::IsTextureRegionValid(TextureHandle handle, u32 mipLevel, u32 arrayLayer,
                                                        TextureAspect aspect, Origin3D origin, Extent3D extent,
                                                        bool candidate) const noexcept {
    if (!handle.IsValid() || extent.width == 0u || extent.height == 0u || extent.depth == 0u) {
        return Result<bool>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "invalid texture region query", 1));
    }
    const TextureRecord* texture = FindTexture(handle.value);
    if (texture == nullptr) {
        return Result<bool>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::NotFound, "RHI.StateTracker", "texture not registered", 2));
    }
    if (mipLevel >= texture->desc.mipLevels || arrayLayer >= texture->desc.arrayLayers) {
        return Result<bool>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "mip or layer out of range", 3));
    }
    Extent3D mipExtent{};
    if (ComputeMipExtent(texture->desc, mipLevel, mipExtent).IsErr() || origin.x > mipExtent.width ||
        extent.width > mipExtent.width - origin.x || origin.y > mipExtent.height ||
        extent.height > mipExtent.height - origin.y || origin.z > mipExtent.depth ||
        extent.depth > mipExtent.depth - origin.z) {
        return Result<bool>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "region out of bounds", 4));
    }
    TextureAspect aspects[2] = {TextureAspect::Color, TextureAspect::Color};
    u32 aspectCount = 0;
    if (!ResolveAspects(texture->desc.format, aspect, aspects, aspectCount)) {
        return Result<bool>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "invalid aspect", 5));
    }
    const Rect2U target{origin.x, origin.y, origin.x + extent.width, origin.y + extent.height};
    for (u32 a = 0; a < aspectCount; ++a) {
        const TextureSubresource* sub = FindSubresource(*texture, mipLevel, arrayLayer, aspects[a]);
        if (sub == nullptr) {
            return Result<bool>::Success(false);
        }
        const TrackedState& state = candidate ? sub->candidate : sub->committed;
        if (state.contentsValid) {
            continue;
        }
        const detail::PodVec<Rect2U>& regions = candidate ? sub->candidateRegions : sub->committedRegions;
        if (!IsRectCoveredByUnion2D(regions.AsSpan(), target)) {
            return Result<bool>::Success(false);
        }
    }
    return Result<bool>::Success(true);
}

Result<bool> ResourceStateTracker::IsTextureSubresourceValid(TextureHandle handle, u32 mipLevel, u32 arrayLayer,
                                                             TextureAspect aspect, bool candidate) const noexcept {
    if (!handle.IsValid()) {
        return Result<bool>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "invalid texture handle", 1));
    }
    const TextureRecord* texture = FindTexture(handle.value);
    if (texture == nullptr) {
        return Result<bool>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::NotFound, "RHI.StateTracker", "texture not registered", 2));
    }
    if (mipLevel >= texture->desc.mipLevels || arrayLayer >= texture->desc.arrayLayers) {
        return Result<bool>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "mip or layer out of range", 3));
    }
    Extent3D mipExtent{};
    if (ComputeMipExtent(texture->desc, mipLevel, mipExtent).IsErr()) {
        return Result<bool>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.StateTracker", "invalid mip extent", 4));
    }
    return IsTextureRegionValid(handle, mipLevel, arrayLayer, aspect, Origin3D{0, 0, 0},
                                Extent3D{mipExtent.width, mipExtent.height, 1}, candidate);
}

} // namespace nova::rhi
