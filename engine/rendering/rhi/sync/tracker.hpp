#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "resources/descriptors.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "sync/resource_state.hpp"

namespace nova::rhi {

struct ResourceSnapshot {
    PipelineStage frontierStages = PipelineStage::None;
    AccessFlags frontierAccess = AccessFlags::None;
    ResourceLayout layout = ResourceLayout::Undefined;
    bool hasReaders = false;
    bool lastWasWrite = false;
    bool contentsValid = false;
};

// Three-axis automatic synchronization tracker: (pipeline stage, access,
// texture layout). Tracks texture subresources (mip/layer/aspect) independently
// and buffers by byte-range for content validity. Committed state is replaced
// only by CommitSubmission(); AbortSubmission() discards candidate state.
class ResourceStateTracker {
public:
    ResourceStateTracker() noexcept = default;
    ResourceStateTracker(AllocatorContext allocator, size_t pendingUseCapacity = 64) noexcept;

    ResourceStateTracker(const ResourceStateTracker&) = delete;
    ResourceStateTracker& operator=(const ResourceStateTracker&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t pendingUseCapacity = 64) noexcept;

    [[nodiscard]] Result<void> RegisterBuffer(u64 handleRaw, u64 sizeBytes) noexcept;
    [[nodiscard]] Result<void> RegisterTexture(u64 handleRaw, const NormalizedTextureDesc& desc) noexcept;
    [[nodiscard]] bool UnregisterBuffer(u64 handleRaw) noexcept;
    [[nodiscard]] bool UnregisterTexture(u64 handleRaw) noexcept;
    [[nodiscard]] bool UnregisterResource(ResourceKind kind, u64 handleRaw) noexcept;
    void Reset() noexcept;
    [[nodiscard]] bool HasResource(ResourceKind kind, u64 handleRaw) const noexcept;

    [[nodiscard]] Result<void> BeginScope(u64 scopeId) noexcept;
    [[nodiscard]] Result<void> RecordUse(const ResourceUse& use) noexcept;
    [[nodiscard]] Result<void> EndScope() noexcept;

    void CommitSubmission() noexcept;
    void AbortSubmission() noexcept;
    void InvalidateResourceContents(ResourceKind kind, u64 handleRaw, u64 bufferOffset = 0,
                                    u64 bufferSize = 0) noexcept;
    [[nodiscard]] Result<void> MarkExternalBufferWritten(BufferHandle handle, u64 offset, u64 sizeBytes,
                                                         bool commitImmediately = true) noexcept;
    [[nodiscard]] Result<void> MarkExternalTextureRegionWritten(TextureHandle handle, u32 mipLevel, u32 arrayLayer,
                                                                TextureAspect aspect, Origin3D origin, Extent3D extent,
                                                                ResourceLayout layout,
                                                                bool commitImmediately = true) noexcept;

    [[nodiscard]] Span<const Barrier> Barriers() const noexcept { return m_barriers.AsSpan(); }
    [[nodiscard]] Span<const Barrier> LastScopeBarriers() const noexcept;
    [[nodiscard]] bool IsScopeActive() const noexcept { return m_scopeActive; }
    [[nodiscard]] u64 CurrentScope() const noexcept { return m_currentScope; }
    [[nodiscard]] size_t PendingUseCount() const noexcept { return m_pendingUses.Size(); }
    [[nodiscard]] u64 CommitCount() const noexcept { return m_commitCount; }
    [[nodiscard]] u64 AbortCount() const noexcept { return m_abortCount; }
    [[nodiscard]] size_t BufferCount() const noexcept { return m_buffers.Size(); }
    [[nodiscard]] size_t TextureCount() const noexcept { return m_textures.Size(); }

    [[nodiscard]] Result<ResourceSnapshot> Query(ResourceKind kind, u64 handleRaw, u32 mipLevel = 0,
                                                 u32 arrayLayer = 0, TextureAspect aspect = TextureAspect::Color,
                                                 bool candidate = true) const noexcept;
    [[nodiscard]] Result<bool> IsBufferRangeValid(u64 handleRaw, u64 offset, u64 sizeBytes,
                                                  bool candidate = true) const noexcept;
    [[nodiscard]] Result<bool> IsTextureSubresourceValid(TextureHandle handle, u32 mipLevel, u32 arrayLayer,
                                                         TextureAspect aspect = TextureAspect::Color,
                                                         bool candidate = true) const noexcept;
    [[nodiscard]] Result<bool> IsTextureRegionValid(TextureHandle handle, u32 mipLevel, u32 arrayLayer,
                                                    TextureAspect aspect, Origin3D origin, Extent3D extent,
                                                    bool candidate = true) const noexcept;

private:
    struct TrackedState {
        PipelineStage frontierStages = PipelineStage::None;
        AccessFlags frontierAccess = AccessFlags::None;
        ResourceLayout layout = ResourceLayout::Undefined;
        bool hasReaders = false;
        bool lastWasWrite = false;
        bool contentsValid = false;
    };

    struct ByteInterval {
        u64 offset = 0;
        u64 end = 0;
    };

    struct BufferRecord {
        u64 handle = 0;
        u64 size = 0;
        TrackedState committed{};
        TrackedState candidate{};
        detail::PodVec<ByteInterval> committedValid;
        detail::PodVec<ByteInterval> candidateValid;
    };

    struct TextureSubresource {
        u32 mip = 0;
        u32 layer = 0;
        TextureAspect aspect = TextureAspect::Color;
        TrackedState committed{};
        TrackedState candidate{};
        detail::PodVec<Rect2U> committedRegions;
        detail::PodVec<Rect2U> candidateRegions;
    };

    struct TextureRecord {
        u64 handle = 0;
        NormalizedTextureDesc desc{};
        Array<TextureSubresource> subresources;
    };

    [[nodiscard]] BufferRecord* FindBuffer(u64 handleRaw) noexcept;
    [[nodiscard]] const BufferRecord* FindBuffer(u64 handleRaw) const noexcept;
    [[nodiscard]] TextureRecord* FindTexture(u64 handleRaw) noexcept;
    [[nodiscard]] const TextureRecord* FindTexture(u64 handleRaw) const noexcept;
    [[nodiscard]] TextureSubresource* FindSubresource(TextureRecord& texture, u32 mip, u32 layer,
                                                      TextureAspect aspect) noexcept;
    [[nodiscard]] const TextureSubresource* FindSubresource(const TextureRecord& texture, u32 mip, u32 layer,
                                                            TextureAspect aspect) const noexcept;
    [[nodiscard]] TextureSubresource* EnsureSubresource(TextureRecord& texture, u32 mip, u32 layer,
                                                        TextureAspect aspect) noexcept;
    [[nodiscard]] static bool ResolveAspects(Format format, TextureAspect requested, TextureAspect* out,
                                             u32& outCount) noexcept;
    [[nodiscard]] bool IsBookedUseContentValid(const ResourceUse& use, u32 useIndex) const noexcept;
    [[nodiscard]] static bool AddInterval(detail::PodVec<ByteInterval>& intervals, u64 offset, u64 end) noexcept;
    [[nodiscard]] static bool RemoveInterval(detail::PodVec<ByteInterval>& intervals, u64 offset, u64 end) noexcept;
    [[nodiscard]] static bool CopyIntervals(const detail::PodVec<ByteInterval>& from,
                                            detail::PodVec<ByteInterval>& to) noexcept;
    [[nodiscard]] static bool CopyRects(const detail::PodVec<Rect2U>& from, detail::PodVec<Rect2U>& to) noexcept;
    [[nodiscard]] static bool AddRect(detail::PodVec<Rect2U>& rects, Rect2U rect) noexcept;
    [[nodiscard]] static bool RangeCovered(const detail::PodVec<ByteInterval>& intervals, u64 offset, u64 end) noexcept;
    [[nodiscard]] static bool BufferRangesOverlap(u64 aOffset, u64 aSize, u64 bOffset, u64 bSize) noexcept;
    [[nodiscard]] static bool TextureRangesOverlap(const ResourceUse& a, const ResourceUse& b) noexcept;
    [[nodiscard]] bool EmitBarrier(TrackedState& previous, const ResourceUse& use, ResourceKind kind, u64 handle,
                                   u32 mip, u32 layer, TextureAspect aspect, bool isImage, u64 bufferOffset,
                                   u64 bufferSize) noexcept;

    AllocatorContext m_allocator{};
    Array<BufferRecord> m_buffers;
    Array<TextureRecord> m_textures;
    detail::PodVec<ResourceUse> m_pendingUses;
    detail::PodVec<Barrier> m_barriers;
    bool m_scopeActive = false;
    u64 m_currentScope = 0;
    size_t m_lastScopeBarrierStart = 0;
    size_t m_lastScopeBarrierCount = 0;
    u64 m_commitCount = 0;
    u64 m_abortCount = 0;
};

inline constexpr size_t kDefaultTrackerPendingUseCapacity = 64u;
inline constexpr u32 kMaxTrackerTextureMipLevels = 32u;

[[nodiscard]] constexpr bool IsDefaultResourceSnapshot(const ResourceSnapshot& snapshot) noexcept {
    return snapshot.frontierStages == PipelineStage::None && snapshot.frontierAccess == AccessFlags::None &&
           snapshot.layout == ResourceLayout::Undefined && !snapshot.hasReaders && !snapshot.lastWasWrite &&
           !snapshot.contentsValid;
}

[[nodiscard]] constexpr bool IsValidResourceSnapshot(const ResourceSnapshot& snapshot) noexcept {
    return IsValidPipelineStageMask(snapshot.frontierStages) && IsValidAccessFlags(snapshot.frontierAccess) &&
           IsKnownResourceLayout(snapshot.layout) && !(snapshot.hasReaders && snapshot.lastWasWrite);
}

[[nodiscard]] constexpr bool ResourceSnapshotsEqual(const ResourceSnapshot& a, const ResourceSnapshot& b) noexcept {
    return a.frontierStages == b.frontierStages && a.frontierAccess == b.frontierAccess && a.layout == b.layout &&
           a.hasReaders == b.hasReaders && a.lastWasWrite == b.lastWasWrite && a.contentsValid == b.contentsValid;
}

[[nodiscard]] constexpr bool IsValidTrackerBufferRange(u64 bufferSize, u64 offset, u64 sizeBytes) noexcept {
    if (bufferSize == 0u) {
        return false;
    }
    if (sizeBytes == 0u) {
        return offset == 0u;
    }
    return offset <= bufferSize && sizeBytes <= bufferSize - offset;
}

[[nodiscard]] constexpr bool TrackerBufferRangesOverlap(u64 aOffset, u64 aSize, u64 bOffset, u64 bSize) noexcept {
    if (aSize == 0u || bSize == 0u) {
        return false;
    }
    if (aOffset < bOffset) {
        return aSize > bOffset - aOffset;
    }
    return bSize > aOffset - bOffset;
}

[[nodiscard]] constexpr bool IsValidTrackerTextureSubresource(u32 mipLevels, u32 arrayLayers, u32 mipLevel,
                                                              u32 arrayLayer, TextureAspect aspect) noexcept {
    return mipLevels != 0u && mipLevels <= kMaxTrackerTextureMipLevels && arrayLayers != 0u &&
           mipLevel < mipLevels && arrayLayer < arrayLayers && IsKnownTextureAspect(aspect);
}

[[nodiscard]] constexpr bool IsValidTrackerTextureRegion(u32 mipWidth, u32 mipHeight, u32 mipDepth, Origin3D origin,
                                                         Extent3D extent) noexcept {
    if (mipWidth == 0u || mipHeight == 0u || mipDepth == 0u || extent.width == 0u || extent.height == 0u ||
        extent.depth == 0u) {
        return false;
    }
    return origin.x <= mipWidth && extent.width <= mipWidth - origin.x && origin.y <= mipHeight &&
           extent.height <= mipHeight - origin.y && origin.z <= mipDepth && extent.depth <= mipDepth - origin.z;
}

// ABI / layout, ownership, and constexpr validator invariants.
static_assert(std::is_trivially_copyable_v<ResourceSnapshot> && std::is_standard_layout_v<ResourceSnapshot>,
              "ResourceSnapshot must remain trivially copyable and standard layout");
static_assert(sizeof(ResourceSnapshot) == 24u && alignof(ResourceSnapshot) == 8u,
              "ResourceSnapshot ABI layout mismatch");
static_assert(!std::is_copy_constructible_v<ResourceStateTracker> && !std::is_copy_assignable_v<ResourceStateTracker> &&
                      !std::is_move_constructible_v<ResourceStateTracker> &&
                      !std::is_move_assignable_v<ResourceStateTracker>,
              "ResourceStateTracker must be non-copyable and non-movable");

static_assert(IsDefaultResourceSnapshot(ResourceSnapshot{}) && IsValidResourceSnapshot(ResourceSnapshot{}));
static_assert(!IsValidResourceSnapshot(ResourceSnapshot{PipelineStage::Transfer, AccessFlags::TransferWrite,
                                                        ResourceLayout::CopyDst, true, true, true}));
static_assert(!IsValidResourceSnapshot(
        ResourceSnapshot{static_cast<PipelineStage>(UINT64_C(1) << 10), AccessFlags::None, ResourceLayout::Undefined}));
static_assert(IsValidTrackerBufferRange(1024u, 0u, 0u) && !IsValidTrackerBufferRange(1024u, 16u, 0u));
static_assert(IsValidTrackerBufferRange(1024u, 512u, 512u) && !IsValidTrackerBufferRange(1024u, 512u, 513u));
static_assert(!IsValidTrackerBufferRange(1024u, UINT64_MAX, 1u) && !IsValidTrackerBufferRange(0u, 0u, 0u));
static_assert(TrackerBufferRangesOverlap(0u, 64u, 32u, 64u) && !TrackerBufferRangesOverlap(0u, 64u, 64u, 64u));
static_assert(TrackerBufferRangesOverlap(UINT64_MAX - 10u, 10u, UINT64_MAX - 5u, 5u));
static_assert(IsValidTrackerTextureSubresource(4u, 2u, 3u, 1u, TextureAspect::Color));
static_assert(!IsValidTrackerTextureSubresource(33u, 1u, 0u, 0u, TextureAspect::Color));
static_assert(!IsValidTrackerTextureSubresource(4u, 2u, 4u, 0u, TextureAspect::Color));
static_assert(IsValidTrackerTextureRegion(64u, 32u, 1u, Origin3D{16u, 8u, 0u}, Extent3D{48u, 24u, 1u}));
static_assert(!IsValidTrackerTextureRegion(64u, 32u, 1u, Origin3D{UINT32_MAX, 0u, 0u}, Extent3D{1u, 1u, 1u}));

} // namespace nova::rhi
