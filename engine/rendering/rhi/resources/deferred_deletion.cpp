#include "resources/deferred_deletion.hpp"

namespace nova::rhi {

Result<void> DeferredDeletionQueue::Initialize(AllocatorContext allocator, size_t capacity) noexcept {
    Reset();
    if (!allocator.IsValid() || capacity == 0) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.DeferredDeletion"),
                                           StringView("invalid queue parameters"), 1});
    }
    m_records = Array<DeletionRecord>(allocator);
    if (!m_records.Reserve(capacity)) {
        m_records = Array<DeletionRecord>();
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.DeferredDeletion"),
                                           StringView("queue allocation failed"), 2});
    }
    m_nextSequence = 0;
    m_destroyedCount = 0;
    return Result<void>::Success();
}

void DeferredDeletionQueue::Reset() noexcept {
    m_records.Reset();
    m_nextSequence = 0;
    m_destroyedCount = 0;
}

Result<void> DeferredDeletionQueue::Enqueue(u64 id, ResourceKind kind, u64 handleRaw, u64 backendObjectId,
                                            SubmissionToken retireAfter) noexcept {
    if (id == 0) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.DeferredDeletion"),
                                           StringView("deletion id must be nonzero"), 1});
    }
    for (size_t i = 0; i < m_records.Size(); ++i) {
        if (m_records.TryGet(i)->id == id && !m_records.TryGet(i)->destroyed) {
            return Result<void>::Failure(Error{ErrorCode::AlreadyExists, StringView("RHI.DeferredDeletion"),
                                               StringView("duplicate pending deletion id"), 2});
        }
    }
    if (m_records.Size() >= m_records.Capacity()) {
        size_t kept = 0;
        for (size_t i = 0; i < m_records.Size(); ++i) {
            DeletionRecord record = *m_records.TryGet(i);
            if (record.destroyed) {
                continue;
            }
            if (kept != i) {
                *m_records.TryGet(kept) = record;
            }
            ++kept;
        }
        while (m_records.Size() > kept) {
            m_records.PopBack();
        }
    }
    if (m_records.Size() >= m_records.Capacity()) {
        return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("RHI.DeferredDeletion"),
                                           StringView("deferred queue full"), 3});
    }
    DeletionRecord record;
    record.id = id;
    record.kind = kind;
    record.handleRaw = handleRaw;
    record.backendObjectId = backendObjectId;
    record.retireAfter = retireAfter;
    record.sequence = ++m_nextSequence;
    record.destroyed = false;
    if (!m_records.TryPushBack(record)) {
        return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("RHI.DeferredDeletion"),
                                           StringView("deferred queue full"), 4});
    }
    return Result<void>::Success();
}

size_t DeferredDeletionQueue::CollectCompleted(SubmissionToken completed, DeletionCallback callback,
                                               void* context) noexcept {
    size_t destroyed = 0;
    for (size_t i = 0; i < m_records.Size(); ++i) {
        DeletionRecord* record = m_records.TryGet(i);
        if (record->destroyed) {
            continue;
        }
        const bool ready = record->retireAfter.value == 0 ||
                           (completed.value != 0 && record->retireAfter.epoch == completed.epoch &&
                            record->retireAfter.value <= completed.value);
        if (!ready) {
            continue;
        }
        record->destroyed = true;
        ++destroyed;
        ++m_destroyedCount;
        if (callback != nullptr) {
            callback(context, *record);
        }
    }
    return destroyed;
}

size_t DeferredDeletionQueue::DestroyAll(DeletionCallback callback, void* context) noexcept {
    size_t destroyed = 0;
    for (size_t i = 0; i < m_records.Size(); ++i) {
        DeletionRecord* record = m_records.TryGet(i);
        if (record->destroyed) {
            continue;
        }
        record->destroyed = true;
        ++destroyed;
        ++m_destroyedCount;
        if (callback != nullptr) {
            callback(context, *record);
        }
    }
    return destroyed;
}

size_t DeferredDeletionQueue::PendingCount() const noexcept {
    size_t pending = 0;
    for (size_t i = 0; i < m_records.Size(); ++i) {
        if (!m_records.TryGet(i)->destroyed) {
            ++pending;
        }
    }
    return pending;
}

size_t DeferredDeletionQueue::DestroyedCount() const noexcept {
    return static_cast<size_t>(m_destroyedCount);
}

const DeletionRecord* DeferredDeletionQueue::FindById(u64 id) const noexcept {
    for (size_t i = 0; i < m_records.Size(); ++i) {
        if (m_records.TryGet(i)->id == id) {
            return m_records.TryGet(i);
        }
    }
    return nullptr;
}

bool DeferredDeletionQueue::IsPending(u64 handleRaw) const noexcept {
    for (size_t i = 0; i < m_records.Size(); ++i) {
        const DeletionRecord* record = m_records.TryGet(i);
        if (record->handleRaw == handleRaw && !record->destroyed) {
            return true;
        }
    }
    return false;
}

} // namespace nova::rhi
