#pragma once

#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"

namespace nova::rhi {

enum class RhiResourceCategory : u8 {
    Buffer = 0,
    Texture,
    Sampler,
    BindGroupLayout,
    BindGroup,
    ShaderModule,
    RenderPipeline,
    ComputePipeline,
    Swapchain,
    Count,
};

inline constexpr size_t kRhiResourceCategoryCount = static_cast<size_t>(RhiResourceCategory::Count);

[[nodiscard]] inline const char* RhiResourceCategoryName(RhiResourceCategory category) noexcept {
    switch (category) {
        case RhiResourceCategory::Buffer: return "Buffer";
        case RhiResourceCategory::Texture: return "Texture";
        case RhiResourceCategory::Sampler: return "Sampler";
        case RhiResourceCategory::BindGroupLayout: return "BindGroupLayout";
        case RhiResourceCategory::BindGroup: return "BindGroup";
        case RhiResourceCategory::ShaderModule: return "ShaderModule";
        case RhiResourceCategory::RenderPipeline: return "RenderPipeline";
        case RhiResourceCategory::ComputePipeline: return "ComputePipeline";
        case RhiResourceCategory::Swapchain: return "Swapchain";
        case RhiResourceCategory::Count: break;
    }
    return "Unknown";
}

[[nodiscard]] inline bool TryResourceKindToCategory(ResourceKind kind, RhiResourceCategory& outCategory) noexcept {
    switch (kind) {
        case ResourceKind::Buffer:
            outCategory = RhiResourceCategory::Buffer;
            return true;
        case ResourceKind::Texture:
            outCategory = RhiResourceCategory::Texture;
            return true;
        case ResourceKind::Sampler:
            outCategory = RhiResourceCategory::Sampler;
            return true;
        case ResourceKind::BindGroupLayout:
            outCategory = RhiResourceCategory::BindGroupLayout;
            return true;
        case ResourceKind::BindGroup:
            outCategory = RhiResourceCategory::BindGroup;
            return true;
        case ResourceKind::ShaderModule:
            outCategory = RhiResourceCategory::ShaderModule;
            return true;
        case ResourceKind::RenderPipeline:
            outCategory = RhiResourceCategory::RenderPipeline;
            return true;
        case ResourceKind::Swapchain:
            outCategory = RhiResourceCategory::Swapchain;
            return true;
        case ResourceKind::TextureView:
        case ResourceKind::PipelineLayout:
        case ResourceKind::Fence:
            return false;
    }
    return false;
}

struct RhiResourceCategoryStats {
    u64 liveCount = 0;
    u64 liveBytes = 0;
    u64 peakCount = 0;
    u64 peakBytes = 0;
    u64 totalCreated = 0;
    u64 totalDestroyed = 0;
    u64 pendingDeferredCount = 0;
    u64 pendingDeferredBytes = 0;
};

struct RhiResourceLedgerSnapshot {
    FixedArray<RhiResourceCategoryStats, kRhiResourceCategoryCount> categories{};
    u64 totalLiveCount = 0;
    u64 totalLiveBytes = 0;
    u64 totalPendingDeferredCount = 0;
    u64 totalPendingDeferredBytes = 0;
    u64 peakDeferredQueueDepth = 0;
    u64 forcedDrainCount = 0;
    u32 deviceEpoch = 0;

    [[nodiscard]] const RhiResourceCategoryStats& At(RhiResourceCategory category) const noexcept {
        const size_t idx = static_cast<size_t>(category);
        return categories[idx < kRhiResourceCategoryCount ? idx : 0u];
    }

    [[nodiscard]] bool HasLeaks() const noexcept {
        return totalLiveCount != 0u || totalPendingDeferredCount != 0u;
    }
};

// Safe bounded ASCII summary formatter (zero STL, zero heap allocation, Shipping-safe).
// Always NUL-terminates when outBuf != nullptr && cap > 0. Returns bytes written excluding NUL.
[[nodiscard]] size_t FormatResourceLeakSummary(const RhiResourceLedgerSnapshot& snapshot,
                                               char* outBuf, size_t cap) noexcept;

struct DeletionRecord {
    u64 id = 0;
    ResourceKind kind = ResourceKind::Buffer;
    u64 handleRaw = 0;
    u64 backendObjectId = 0;
    SubmissionToken retireAfter{};
    u64 sequence = 0;
    bool destroyed = false;
    u64 byteSize = 0;
};

using DeletionCallback = void (*)(void* context, const DeletionRecord& record) noexcept;

// Fence-gated reclamation queue. Each record is destroyed exactly once, in FIFO
// enqueue order, when a completed submission token covers retireAfter.
class DeferredDeletionQueue {
public:
    DeferredDeletionQueue() noexcept = default;
    ~DeferredDeletionQueue() = default;

    DeferredDeletionQueue(const DeferredDeletionQueue&) = delete;
    DeferredDeletionQueue& operator=(const DeferredDeletionQueue&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t capacity = 256) noexcept;
    void Reset() noexcept;

    [[nodiscard]] Result<void> Enqueue(u64 id, ResourceKind kind, u64 handleRaw, u64 backendObjectId,
                                       SubmissionToken retireAfter, u64 byteSize = 0) noexcept;
    [[nodiscard]] size_t CollectCompleted(SubmissionToken completed, DeletionCallback callback,
                                          void* context) noexcept;
    [[nodiscard]] size_t DestroyAll(DeletionCallback callback, void* context) noexcept;
    [[nodiscard]] size_t ForceDrain(DeletionCallback callback, void* context) noexcept;
    [[nodiscard]] size_t ForceDrainOldest(size_t maxCount, DeletionCallback callback, void* context) noexcept;

    [[nodiscard]] size_t PendingCount() const noexcept;
    [[nodiscard]] size_t DestroyedCount() const noexcept;
    [[nodiscard]] u64 PendingBytes() const noexcept { return m_pendingBytes; }
    [[nodiscard]] u64 PendingCountForCategory(RhiResourceCategory category) const noexcept;
    [[nodiscard]] u64 PendingBytesForCategory(RhiResourceCategory category) const noexcept;
    [[nodiscard]] u64 PeakDepth() const noexcept { return m_peakPendingDepth; }
    [[nodiscard]] u64 ForcedDrainCount() const noexcept { return m_forcedDrainCount; }
    [[nodiscard]] u64 EnqueueRejectCount() const noexcept { return m_enqueueRejectCount; }
    [[nodiscard]] u32 UtilizationPercent() const noexcept;
    [[nodiscard]] bool IsBackpressured(u32 thresholdPercent = 75u) const noexcept;
    [[nodiscard]] size_t RecordCount() const noexcept { return m_records.Size(); }
    [[nodiscard]] size_t Capacity() const noexcept { return m_records.Capacity(); }
    [[nodiscard]] Span<const DeletionRecord> Records() const noexcept { return m_records.AsSpan(); }
    [[nodiscard]] const DeletionRecord* FindById(u64 id) const noexcept;
    [[nodiscard]] bool IsPending(u64 handleRaw) const noexcept;

private:
    void MarkRecordDestroyed(DeletionRecord& record) noexcept;

    u64 m_nextSequence = 0;
    u64 m_destroyedCount = 0;
    size_t m_pendingCount = 0;
    u64 m_pendingBytes = 0;
    u64 m_peakPendingDepth = 0;
    u64 m_forcedDrainCount = 0;
    u64 m_enqueueRejectCount = 0;
    FixedArray<u64, kRhiResourceCategoryCount> m_pendingCategoryCount{};
    FixedArray<u64, kRhiResourceCategoryCount> m_pendingCategoryBytes{};
    Array<DeletionRecord> m_records;
};

} // namespace nova::rhi
