#pragma once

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

} // namespace nova::rhi
