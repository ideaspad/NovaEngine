#include "device/release_owner.hpp"

#include <utility>

#include "device/device.hpp"

namespace nova::rhi {

namespace {

class SpinLockGuard {
public:
    explicit SpinLockGuard(std::atomic<u8>& lock) noexcept : m_lock(lock) { Lock(); }
    ~SpinLockGuard() noexcept { Unlock(); }

    SpinLockGuard(const SpinLockGuard&) = delete;
    SpinLockGuard& operator=(const SpinLockGuard&) = delete;

    void Lock() noexcept {
        if (m_locked) {
            return;
        }
        u32 spins = 1u;
        for (;;) {
            if (m_lock.exchange(1u, std::memory_order_acquire) == 0u) {
                m_locked = true;
                return;
            }
            do {
                const u32 limit = spins < 64u ? spins : 64u;
                for (u32 i = 0u; i < limit; ++i) {
                    CpuPause();
                }
                if (spins < 64u) {
                    spins <<= 1u;
                }
            } while (m_lock.load(std::memory_order_relaxed) != 0u);
        }
    }

    void Unlock() noexcept {
        if (m_locked) {
            m_locked = false;
            m_lock.store(0u, std::memory_order_release);
        }
    }

private:
    static void CpuPause() noexcept {
#if (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(__i386__))
        __builtin_ia32_pause();
#elif (defined(__GNUC__) || defined(__clang__)) && (defined(__aarch64__) || defined(__arm__))
        __asm__ __volatile__("yield" ::: "memory");
#else
        volatile u32 sink = 0u;
        (void)sink;
#endif
    }

    std::atomic<u8>& m_lock;
    bool m_locked = false;
};

[[nodiscard]] constexpr bool IsValidResourceKind(ResourceKind kind) noexcept {
    return static_cast<u8>(kind) <= static_cast<u8>(ResourceKind::Swapchain);
}

[[nodiscard]] constexpr u32 ExtractHandleGeneration(u64 raw) noexcept {
    return (static_cast<u32>(raw >> kHandleGenerationShift)) & kHandleGenerationMask;
}

[[nodiscard]] constexpr u32 ExtractHandleEpoch(u64 raw) noexcept {
    return (static_cast<u32>(raw >> kHandleEpochShift)) & kHandleEpochMask;
}

template <typename T>
[[nodiscard]] bool EnsureCapacityForOneMore(Array<T>& array) noexcept {
    const size_t size = array.Size();
    if (size < array.Capacity()) {
        return true;
    }
    if (size >= static_cast<size_t>(UINT32_MAX)) {
        return false;
    }
    const size_t minNeeded = size + 1u;
    size_t target = array.Capacity() == 0u ? 64u : array.Capacity();
    if (target <= static_cast<size_t>(UINT32_MAX) / 2u) {
        target *= 2u;
    } else {
        target = static_cast<size_t>(UINT32_MAX);
    }
    if (target < minNeeded) {
        target = minNeeded;
    }
    if (array.Reserve(target)) {
        return true;
    }
    if (target != minNeeded) {
        return array.Reserve(minNeeded);
    }
    return false;
}

} // namespace

DeviceReleaseOwner::DeviceReleaseOwner(IDevice& device, u64 ownerThreadId, AllocatorContext allocator) noexcept {
    (void)Initialize(device, ownerThreadId, allocator);
}

Result<void> DeviceReleaseOwner::Initialize(IDevice& device, u64 ownerThreadId, AllocatorContext allocator) noexcept {
    if (!allocator.IsValid() || ownerThreadId == 0u) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.ReleaseOwner", "invalid release owner parameters", 1));
    }
    if (device.GetEpoch() == 0u) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "RHI.ReleaseOwner", "device is not initialized", 1));
    }
    Array<Entry> entries(allocator);
    Array<OwnerRelease> ownerQueue(allocator);
    if (!entries.Reserve(64u) || !ownerQueue.Reserve(64u)) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.ReleaseOwner", "release owner allocation failed", 2));
    }
    SpinLockGuard guard(m_lock);
    m_device = &device;
    m_ownerThreadId = ownerThreadId;
    m_allocator = allocator;
    m_entries = std::move(entries);
    m_ownerQueue = std::move(ownerQueue);
    m_returnedCount = 0;
    m_transferredCount = 0;
    return Result<void>::Success();
}

DeviceReleaseOwner::Entry* DeviceReleaseOwner::FindEntryLocked(ResourceKind kind, u64 handleRaw) noexcept {
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        Entry* entry = m_entries.TryGet(i);
        if (entry != nullptr && entry->kind == kind && entry->handleRaw == handleRaw) {
            return entry;
        }
    }
    return nullptr;
}

const DeviceReleaseOwner::Entry* DeviceReleaseOwner::FindEntryLocked(ResourceKind kind, u64 handleRaw) const noexcept {
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        const Entry* entry = m_entries.TryGet(i);
        if (entry != nullptr && entry->kind == kind && entry->handleRaw == handleRaw) {
            return entry;
        }
    }
    return nullptr;
}

Result<void> DeviceReleaseOwner::Track(ResourceKind kind, u64 handleRaw) noexcept {
    if (!IsValidResourceKind(kind) || handleRaw == 0u) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.ReleaseOwner", "invalid track parameters", 1));
    }
    const u32 generation = ExtractHandleGeneration(handleRaw);
    const u32 epoch = ExtractHandleEpoch(handleRaw);
    if (generation == 0u || epoch == 0u) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidHandle, "RHI.ReleaseOwner", "malformed handle", 1));
    }
    SpinLockGuard guard(m_lock);
    if (m_device == nullptr) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.ReleaseOwner", "release owner is not initialized", 1));
    }
    if (epoch != m_device->GetEpoch()) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::CrossContext, "RHI.ReleaseOwner", "handle belongs to another device epoch", 1));
    }
    if (FindEntryLocked(kind, handleRaw) != nullptr) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::AlreadyExists, "RHI.ReleaseOwner",
                                                         "resource is already tracked by this release owner", 2));
    }
    if (!EnsureCapacityForOneMore(m_entries)) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.ReleaseOwner", "track allocation failed", 3));
    }
    Entry entry;
    entry.kind = kind;
    entry.handleRaw = handleRaw;
    entry.refCount = 1u;
    entry.state = EntryState::Active;
    (void)m_entries.TryPushBack(entry);
    return Result<void>::Success();
}

Result<void> DeviceReleaseOwner::Retain(ResourceKind kind, u64 handleRaw) noexcept {
    if (!IsValidResourceKind(kind) || handleRaw == 0u) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.ReleaseOwner", "invalid retain parameters", 1));
    }
    const u32 generation = ExtractHandleGeneration(handleRaw);
    const u32 epoch = ExtractHandleEpoch(handleRaw);
    if (generation == 0u || epoch == 0u) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidHandle, "RHI.ReleaseOwner", "malformed handle", 1));
    }
    SpinLockGuard guard(m_lock);
    if (m_device == nullptr) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "RHI.ReleaseOwner", "release owner is not initialized", 1));
    }
    if (epoch != m_device->GetEpoch()) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::CrossContext, "RHI.ReleaseOwner", "handle belongs to another device epoch", 1));
    }
    Entry* entry = FindEntryLocked(kind, handleRaw);
    if (entry == nullptr) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::NotFound, "RHI.ReleaseOwner", "resource is not tracked", 1));
    }
    if (entry->state != EntryState::Active || entry->refCount == 0u) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "RHI.ReleaseOwner", "cannot retain a released resource", 2));
    }
    if (entry->refCount == UINT64_MAX) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::SizeOverflow, "RHI.ReleaseOwner", "cpu reference count overflow", 3));
    }
    ++entry->refCount;
    return Result<void>::Success();
}

ReleaseDisposition DeviceReleaseOwner::Release(ResourceKind kind, u64 handleRaw, u64 currentThreadId) noexcept {
    if (currentThreadId == 0u || !IsValidResourceKind(kind) || handleRaw == 0u) {
        return ReleaseDisposition::Invalid;
    }
    const u32 generation = ExtractHandleGeneration(handleRaw);
    const u32 epoch = ExtractHandleEpoch(handleRaw);
    if (generation == 0u || epoch == 0u) {
        return ReleaseDisposition::Invalid;
    }
    SpinLockGuard guard(m_lock);
    if (m_device == nullptr || epoch != m_device->GetEpoch()) {
        return ReleaseDisposition::Invalid;
    }
    Entry* entry = FindEntryLocked(kind, handleRaw);
    if (entry == nullptr || entry->state != EntryState::Active || entry->refCount == 0u) {
        return ReleaseDisposition::Invalid;
    }
    if (entry->refCount > 1u) {
        --entry->refCount;
        return ReleaseDisposition::Retained;
    }
    if (currentThreadId == m_ownerThreadId) {
        entry->state = EntryState::Releasing;
        IDevice* const device = m_device;
        guard.Unlock();

        const Result<void> destroyed = device->DestroyResource(kind, handleRaw);

        guard.Lock();
        Entry* updated = FindEntryLocked(kind, handleRaw);
        if (destroyed.IsOk()) {
            if (updated != nullptr) {
                updated->refCount = 0u;
                updated->state = EntryState::Released;
            }
            ++m_returnedCount;
            return ReleaseDisposition::ReturnedToDevice;
        }
        if (updated != nullptr) {
            const ErrorCode code = destroyed.Code();
            if (code == ErrorCode::InvalidHandle || code == ErrorCode::CrossContext || code == ErrorCode::NotFound) {
                updated->refCount = 0u;
                updated->state = EntryState::Released;
            } else {
                updated->state = EntryState::Active;
            }
        }
        return ReleaseDisposition::Invalid;
    }
    if (!EnsureCapacityForOneMore(m_ownerQueue)) {
        return ReleaseDisposition::Invalid;
    }
    entry->refCount = 0u;
    entry->state = EntryState::Released;
    OwnerRelease pending;
    pending.kind = kind;
    pending.handleRaw = handleRaw;
    (void)m_ownerQueue.TryPushBack(pending);
    ++m_transferredCount;
    return ReleaseDisposition::DeferredToOwnerThread;
}

size_t DeviceReleaseOwner::FlushOwnerThread(u64 currentThreadId) noexcept {
    if (currentThreadId == 0u) {
        return 0u;
    }
    IDevice* device = nullptr;
    u32 deviceEpoch = 0u;
    Array<OwnerRelease> batch;
    {
        SpinLockGuard guard(m_lock);
        if (m_device == nullptr || currentThreadId != m_ownerThreadId || m_ownerQueue.IsEmpty()) {
            return 0u;
        }
        device = m_device;
        deviceEpoch = device->GetEpoch();
        batch = std::move(m_ownerQueue);
        m_ownerQueue = Array<OwnerRelease>(m_allocator);
    }

    size_t processed = 0u;
    size_t remaining = batch.Size();
    while (remaining > 0u) {
        bool madeProgress = false;
        size_t nextRemaining = 0u;
        for (size_t i = 0u; i < remaining; ++i) {
            const OwnerRelease* pending = batch.TryGet(i);
            if (pending == nullptr) {
                continue;
            }
            const OwnerRelease item = *pending;
            if (!IsValidResourceKind(item.kind) || ExtractHandleGeneration(item.handleRaw) == 0u ||
                ExtractHandleEpoch(item.handleRaw) != deviceEpoch) {
                continue;
            }
            const Result<void> destroyed = device->DestroyResource(item.kind, item.handleRaw);
            if (destroyed.IsOk()) {
                ++processed;
                madeProgress = true;
            } else if (destroyed.Code() == ErrorCode::OutOfCapacity || destroyed.Code() == ErrorCode::InvalidState) {
                OwnerRelease* dst = batch.TryGet(nextRemaining++);
                if (dst != nullptr) {
                    *dst = item;
                }
            }
        }
        remaining = nextRemaining;
        if (!madeProgress) {
            break;
        }
    }

    {
        SpinLockGuard guard(m_lock);
        m_returnedCount += processed;
        if (m_ownerQueue.IsEmpty()) {
            while (batch.Size() > remaining) {
                batch.PopBack();
            }
            m_ownerQueue = std::move(batch);
        } else {
            for (size_t i = 0u; i < remaining; ++i) {
                const OwnerRelease* item = batch.TryGet(i);
                if (item != nullptr && EnsureCapacityForOneMore(m_ownerQueue)) {
                    (void)m_ownerQueue.TryPushBack(*item);
                }
            }
        }
    }
    return processed;
}

u64 DeviceReleaseOwner::OwnerThreadId() const noexcept {
    SpinLockGuard guard(m_lock);
    return m_ownerThreadId;
}

u64 DeviceReleaseOwner::CpuRefCount(ResourceKind kind, u64 handleRaw) const noexcept {
    if (!IsValidResourceKind(kind) || handleRaw == 0u || ExtractHandleGeneration(handleRaw) == 0u ||
        ExtractHandleEpoch(handleRaw) == 0u) {
        return 0u;
    }
    SpinLockGuard guard(m_lock);
    if (m_device == nullptr || ExtractHandleEpoch(handleRaw) != m_device->GetEpoch()) {
        return 0u;
    }
    const Entry* entry = FindEntryLocked(kind, handleRaw);
    return (entry != nullptr && entry->state == EntryState::Active) ? entry->refCount : 0u;
}

size_t DeviceReleaseOwner::PendingCrossThreadReleases() const noexcept {
    SpinLockGuard guard(m_lock);
    return m_ownerQueue.Size();
}

size_t DeviceReleaseOwner::TrackedResourceCount() const noexcept {
    SpinLockGuard guard(m_lock);
    return m_entries.Size();
}

u64 DeviceReleaseOwner::ReturnedCount() const noexcept {
    SpinLockGuard guard(m_lock);
    return m_returnedCount;
}

u64 DeviceReleaseOwner::TransferredCount() const noexcept {
    SpinLockGuard guard(m_lock);
    return m_transferredCount;
}

} // namespace nova::rhi
