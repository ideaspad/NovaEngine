#pragma once

#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::rhi {

struct DeletionRecord {
    u64 id = 0;
    ResourceKind kind = ResourceKind::Buffer;
    u64 handleRaw = 0;
    u64 backendObjectId = 0;
    SubmissionToken retireAfter{};
    u64 sequence = 0;
    bool destroyed = false;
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
                                       SubmissionToken retireAfter) noexcept;
    [[nodiscard]] size_t CollectCompleted(SubmissionToken completed, DeletionCallback callback,
                                          void* context) noexcept;
    [[nodiscard]] size_t DestroyAll(DeletionCallback callback, void* context) noexcept;

    [[nodiscard]] size_t PendingCount() const noexcept;
    [[nodiscard]] size_t DestroyedCount() const noexcept;
    [[nodiscard]] size_t RecordCount() const noexcept { return m_records.Size(); }
    [[nodiscard]] size_t Capacity() const noexcept { return m_records.Capacity(); }
    [[nodiscard]] Span<const DeletionRecord> Records() const noexcept { return m_records.AsSpan(); }
    [[nodiscard]] const DeletionRecord* FindById(u64 id) const noexcept;
    [[nodiscard]] bool IsPending(u64 handleRaw) const noexcept;

private:
    u64 m_nextSequence = 0;
    u64 m_destroyedCount = 0;
    Array<DeletionRecord> m_records;
};

} // namespace nova::rhi
