#include "device/release_owner.hpp"

#include <utility>

#include "device/device.hpp"

namespace nova::rhi {

DeviceReleaseOwner::DeviceReleaseOwner(IDevice& device, u64 ownerThreadId, AllocatorContext allocator) noexcept {
    (void)Initialize(device, ownerThreadId, allocator);
}

Result<void> DeviceReleaseOwner::Initialize(IDevice& device, u64 ownerThreadId, AllocatorContext allocator) noexcept {
    if (!allocator.IsValid() || ownerThreadId == 0) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.ReleaseOwner", "invalid release owner parameters", 1));
    }
    m_device = &device;
    m_ownerThreadId = ownerThreadId;
    m_allocator = allocator;
    m_entries = Array<Entry>(allocator);
    m_ownerQueue = Array<OwnerRelease>(allocator);
    if (!m_entries.Reserve(64) || !m_ownerQueue.Reserve(64)) {
        m_entries.Reset();
        m_ownerQueue.Reset();
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.ReleaseOwner", "release owner allocation failed", 2));
    }
    m_returnedCount = 0;
    m_transferredCount = 0;
    return Result<void>::Success();
}

DeviceReleaseOwner::Entry* DeviceReleaseOwner::FindEntry(ResourceKind kind, u64 handleRaw) noexcept {
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        Entry* entry = m_entries.TryGet(i);
        if (entry->kind == kind && entry->handleRaw == handleRaw) {
            return entry;
        }
    }
    return nullptr;
}

const DeviceReleaseOwner::Entry* DeviceReleaseOwner::FindEntry(ResourceKind kind, u64 handleRaw) const noexcept {
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        const Entry* entry = m_entries.TryGet(i);
        if (entry->kind == kind && entry->handleRaw == handleRaw) {
            return entry;
        }
    }
    return nullptr;
}

Result<void> DeviceReleaseOwner::Track(ResourceKind kind, u64 handleRaw) noexcept {
    if (m_device == nullptr || handleRaw == 0) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.ReleaseOwner", "invalid track parameters", 1));
    }
    if (FindEntry(kind, handleRaw) != nullptr) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::AlreadyExists, "RHI.ReleaseOwner", "resource is already tracked by this release owner", 2));
    }
    if (m_entries.Size() == SIZE_MAX || !m_entries.Reserve(m_entries.Size() + 1)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.ReleaseOwner", "track allocation failed", 3));
    }
    Entry entry;
    entry.kind = kind;
    entry.handleRaw = handleRaw;
    entry.refCount = 1;
    entry.released = false;
    (void)m_entries.TryPushBack(entry);
    return Result<void>::Success();
}

Result<void> DeviceReleaseOwner::Retain(ResourceKind kind, u64 handleRaw) noexcept {
    Entry* entry = FindEntry(kind, handleRaw);
    if (entry == nullptr) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::NotFound, "RHI.ReleaseOwner", "resource is not tracked", 1));
    }
    if (entry->released) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "RHI.ReleaseOwner", "cannot retain a released resource", 2));
    }
    ++entry->refCount;
    return Result<void>::Success();
}

ReleaseDisposition DeviceReleaseOwner::Release(ResourceKind kind, u64 handleRaw, u64 currentThreadId) noexcept {
    Entry* entry = FindEntry(kind, handleRaw);
    if (entry == nullptr || entry->released || entry->refCount == 0 || m_device == nullptr) {
        return ReleaseDisposition::Invalid;
    }
    if (entry->refCount > 1) {
        --entry->refCount;
        return ReleaseDisposition::Retained;
    }
    if (currentThreadId == m_ownerThreadId) {
        const Result<void> destroyed = m_device->DestroyResource(kind, handleRaw);
        if (destroyed.IsErr()) {
            return ReleaseDisposition::Invalid;
        }
        entry->refCount = 0;
        entry->released = true;
        ++m_returnedCount;
        return ReleaseDisposition::ReturnedToDevice;
    }
    if (m_ownerQueue.Size() == SIZE_MAX || !m_ownerQueue.Reserve(m_ownerQueue.Size() + 1)) {
        return ReleaseDisposition::Invalid;
    }
    entry->refCount = 0;
    entry->released = true;
    OwnerRelease pending;
    pending.kind = kind;
    pending.handleRaw = handleRaw;
    (void)m_ownerQueue.TryPushBack(pending);
    ++m_transferredCount;
    return ReleaseDisposition::DeferredToOwnerThread;
}

size_t DeviceReleaseOwner::FlushOwnerThread(u64 currentThreadId) noexcept {
    if (m_device == nullptr || currentThreadId != m_ownerThreadId) {
        return 0;
    }
    size_t processed = 0;
    for (size_t i = 0; i < m_ownerQueue.Size(); ++i) {
        const OwnerRelease* pending = m_ownerQueue.TryGet(i);
        const Result<void> destroyed = m_device->DestroyResource(pending->kind, pending->handleRaw);
        if (destroyed.IsOk()) {
            ++processed;
            ++m_returnedCount;
        }
    }
    m_ownerQueue.Clear();
    return processed;
}

u64 DeviceReleaseOwner::CpuRefCount(ResourceKind kind, u64 handleRaw) const noexcept {
    const Entry* entry = FindEntry(kind, handleRaw);
    return entry != nullptr ? entry->refCount : 0;
}

} // namespace nova::rhi
