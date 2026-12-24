#include "resources/deferred_deletion.hpp"

namespace nova::rhi {

namespace {

struct BoundedSummaryWriter {
    char* buf = nullptr;
    size_t cap = 0;
    size_t pos = 0;

    void AppendChar(char c) noexcept {
        if (pos + 1u < cap) {
            buf[pos++] = c;
        }
    }

    void AppendStr(const char* text) noexcept {
        if (text == nullptr) {
            return;
        }
        while (*text != '\0' && pos + 1u < cap) {
            buf[pos++] = *text++;
        }
    }

    void AppendU64(u64 value) noexcept {
        char digits[24]{};
        size_t count = 0;
        if (value == 0u) {
            digits[count++] = '0';
        } else {
            while (value != 0u && count < sizeof(digits)) {
                digits[count++] = static_cast<char>('0' + (value % 10u));
                value /= 10u;
            }
        }
        while (count > 0u && pos + 1u < cap) {
            buf[pos++] = digits[--count];
        }
    }

    void Finish() noexcept {
        if (buf != nullptr && cap > 0u) {
            buf[pos < cap ? pos : cap - 1u] = '\0';
        }
    }
};

} // namespace

size_t FormatResourceLeakSummary(const RhiResourceLedgerSnapshot& snapshot, char* outBuf, size_t cap) noexcept {
    if (outBuf == nullptr || cap == 0u) {
        return 0u;
    }
    if (cap == 1u) {
        outBuf[0] = '\0';
        return 0u;
    }

    BoundedSummaryWriter writer{outBuf, cap, 0u};
    writer.AppendStr("rhi_ledger epoch=");
    writer.AppendU64(snapshot.deviceEpoch);
    writer.AppendStr(snapshot.HasLeaks() ? " status=LEAK live=" : " status=CLEAN live=");
    writer.AppendU64(snapshot.totalLiveCount);
    writer.AppendStr(" live_bytes=");
    writer.AppendU64(snapshot.totalLiveBytes);
    writer.AppendStr(" pending=");
    writer.AppendU64(snapshot.totalPendingDeferredCount);
    writer.AppendStr(" pending_bytes=");
    writer.AppendU64(snapshot.totalPendingDeferredBytes);
    writer.AppendStr(" peak_q=");
    writer.AppendU64(snapshot.peakDeferredQueueDepth);
    writer.AppendStr(" forced_drains=");
    writer.AppendU64(snapshot.forcedDrainCount);

    if (snapshot.HasLeaks()) {
        bool wroteSeparator = false;
        for (size_t i = 0; i < kRhiResourceCategoryCount; ++i) {
            const RhiResourceCategoryStats& stats = snapshot.categories[i];
            if (stats.liveCount == 0u && stats.pendingDeferredCount == 0u) {
                continue;
            }
            if (!wroteSeparator) {
                writer.AppendStr(" |");
                wroteSeparator = true;
            }
            writer.AppendChar(' ');
            writer.AppendStr(RhiResourceCategoryName(static_cast<RhiResourceCategory>(i)));
            writer.AppendStr("(live=");
            writer.AppendU64(stats.liveCount);
            writer.AppendStr(",bytes=");
            writer.AppendU64(stats.liveBytes);
            writer.AppendStr(",pending=");
            writer.AppendU64(stats.pendingDeferredCount);
            writer.AppendStr(",pbytes=");
            writer.AppendU64(stats.pendingDeferredBytes);
            writer.AppendStr(",peak=");
            writer.AppendU64(stats.peakCount);
            writer.AppendStr(",created=");
            writer.AppendU64(stats.totalCreated);
            writer.AppendStr(",destroyed=");
            writer.AppendU64(stats.totalDestroyed);
            writer.AppendChar(')');
        }
    }

    writer.Finish();
    return writer.pos;
}

Result<void> DeferredDeletionQueue::Initialize(AllocatorContext allocator, size_t capacity) noexcept {
    Reset();
    if (!allocator.IsValid() || capacity == 0) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.DeferredDeletion", "invalid queue parameters", 1));
    }
    m_records = Array<DeletionRecord>(allocator);
    if (!m_records.Reserve(capacity)) {
        m_records = Array<DeletionRecord>();
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.DeferredDeletion", "queue allocation failed", 2));
    }
    m_nextSequence = 0;
    m_destroyedCount = 0;
    m_pendingCount = 0;
    m_pendingBytes = 0;
    m_peakPendingDepth = 0;
    m_forcedDrainCount = 0;
    m_enqueueRejectCount = 0;
    m_pendingCategoryCount.Fill(0u);
    m_pendingCategoryBytes.Fill(0u);
    return Result<void>::Success();
}

void DeferredDeletionQueue::Reset() noexcept {
    m_records.Reset();
    m_nextSequence = 0;
    m_destroyedCount = 0;
    m_pendingCount = 0;
    m_pendingBytes = 0;
    m_peakPendingDepth = 0;
    m_forcedDrainCount = 0;
    m_enqueueRejectCount = 0;
    m_pendingCategoryCount.Fill(0u);
    m_pendingCategoryBytes.Fill(0u);
}

void DeferredDeletionQueue::MarkRecordDestroyed(DeletionRecord& record) noexcept {
    record.destroyed = true;
    ++m_destroyedCount;
    if (m_pendingCount > 0u) {
        --m_pendingCount;
    }
    if (m_pendingBytes >= record.byteSize) {
        m_pendingBytes -= record.byteSize;
    } else {
        m_pendingBytes = 0u;
    }
    RhiResourceCategory category = RhiResourceCategory::Buffer;
    if (TryResourceKindToCategory(record.kind, category)) {
        const size_t idx = static_cast<size_t>(category);
        if (m_pendingCategoryCount[idx] > 0u) {
            --m_pendingCategoryCount[idx];
        }
        if (m_pendingCategoryBytes[idx] >= record.byteSize) {
            m_pendingCategoryBytes[idx] -= record.byteSize;
        } else {
            m_pendingCategoryBytes[idx] = 0u;
        }
    }
}

Result<void> DeferredDeletionQueue::Enqueue(u64 id, ResourceKind kind, u64 handleRaw, u64 backendObjectId,
                                            SubmissionToken retireAfter, u64 byteSize) noexcept {
    if (id == 0) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.DeferredDeletion", "deletion id must be nonzero", 1));
    }
    for (size_t i = 0; i < m_records.Size(); ++i) {
        if (m_records.TryGet(i)->id == id && !m_records.TryGet(i)->destroyed) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::AlreadyExists, "RHI.DeferredDeletion", "duplicate pending deletion id", 2));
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
        ++m_enqueueRejectCount;
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.DeferredDeletion", "deferred queue full", 3));
    }
    DeletionRecord record;
    record.id = id;
    record.kind = kind;
    record.handleRaw = handleRaw;
    record.backendObjectId = backendObjectId;
    record.retireAfter = retireAfter;
    record.sequence = ++m_nextSequence;
    record.destroyed = false;
    record.byteSize = byteSize;
    if (!m_records.TryPushBack(record)) {
        ++m_enqueueRejectCount;
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.DeferredDeletion", "deferred queue full", 4));
    }
    ++m_pendingCount;
    m_pendingBytes += byteSize;
    if (static_cast<u64>(m_pendingCount) > m_peakPendingDepth) {
        m_peakPendingDepth = static_cast<u64>(m_pendingCount);
    }
    RhiResourceCategory category = RhiResourceCategory::Buffer;
    if (TryResourceKindToCategory(kind, category)) {
        const size_t idx = static_cast<size_t>(category);
        ++m_pendingCategoryCount[idx];
        m_pendingCategoryBytes[idx] += byteSize;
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
        MarkRecordDestroyed(*record);
        ++destroyed;
        if (callback != nullptr) {
            callback(context, *record);
        }
    }
    return destroyed;
}

size_t DeferredDeletionQueue::DestroyAll(DeletionCallback callback, void* context) noexcept {
    return ForceDrain(callback, context);
}

size_t DeferredDeletionQueue::ForceDrain(DeletionCallback callback, void* context) noexcept {
    size_t destroyed = 0;
    for (size_t i = 0; i < m_records.Size(); ++i) {
        DeletionRecord* record = m_records.TryGet(i);
        if (record->destroyed) {
            continue;
        }
        MarkRecordDestroyed(*record);
        ++destroyed;
        if (callback != nullptr) {
            callback(context, *record);
        }
    }
    if (destroyed > 0u) {
        ++m_forcedDrainCount;
    }
    return destroyed;
}

size_t DeferredDeletionQueue::ForceDrainOldest(size_t maxCount, DeletionCallback callback, void* context) noexcept {
    if (maxCount == 0u) {
        return 0u;
    }
    size_t destroyed = 0;
    for (size_t i = 0; i < m_records.Size() && destroyed < maxCount; ++i) {
        DeletionRecord* record = m_records.TryGet(i);
        if (record->destroyed) {
            continue;
        }
        MarkRecordDestroyed(*record);
        ++destroyed;
        if (callback != nullptr) {
            callback(context, *record);
        }
    }
    if (destroyed > 0u) {
        ++m_forcedDrainCount;
    }
    return destroyed;
}

size_t DeferredDeletionQueue::PendingCount() const noexcept {
    return m_pendingCount;
}

size_t DeferredDeletionQueue::DestroyedCount() const noexcept {
    return static_cast<size_t>(m_destroyedCount);
}

u64 DeferredDeletionQueue::PendingCountForCategory(RhiResourceCategory category) const noexcept {
    const size_t idx = static_cast<size_t>(category);
    return idx < kRhiResourceCategoryCount ? m_pendingCategoryCount[idx] : 0u;
}

u64 DeferredDeletionQueue::PendingBytesForCategory(RhiResourceCategory category) const noexcept {
    const size_t idx = static_cast<size_t>(category);
    return idx < kRhiResourceCategoryCount ? m_pendingCategoryBytes[idx] : 0u;
}

u32 DeferredDeletionQueue::UtilizationPercent() const noexcept {
    const size_t cap = m_records.Capacity();
    if (cap == 0u) {
        return 0u;
    }
    const u64 pct = (static_cast<u64>(m_pendingCount) * 100u) / static_cast<u64>(cap);
    return pct > 100u ? 100u : static_cast<u32>(pct);
}

bool DeferredDeletionQueue::IsBackpressured(u32 thresholdPercent) const noexcept {
    const size_t cap = m_records.Capacity();
    if (cap == 0u) {
        return false;
    }
    const u64 clampedThreshold = thresholdPercent > 100u ? 100u : static_cast<u64>(thresholdPercent);
    return static_cast<u64>(m_pendingCount) * 100u >= static_cast<u64>(cap) * clampedThreshold;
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
