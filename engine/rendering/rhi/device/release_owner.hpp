#pragma once

#include <atomic>

#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"

namespace nova::rhi {

class IDevice;

enum class ReleaseDisposition : u8 {
    Retained = 0,
    ReturnedToDevice,
    DeferredToOwnerThread,
    Invalid,
};

// CPU-side release ownership binding for DEV-06. The last CPU reference returns
// a resource to its device; a release observed on a non-owner thread is
// transferred to the owner queue and flushed by the owner thread.
class DeviceReleaseOwner {
public:
    DeviceReleaseOwner() noexcept = default;
    DeviceReleaseOwner(IDevice& device, u64 ownerThreadId, AllocatorContext allocator) noexcept;
    DeviceReleaseOwner(const DeviceReleaseOwner&) = delete;
    DeviceReleaseOwner& operator=(const DeviceReleaseOwner&) = delete;
    DeviceReleaseOwner(DeviceReleaseOwner&&) = delete;
    DeviceReleaseOwner& operator=(DeviceReleaseOwner&&) = delete;

    [[nodiscard]] Result<void> Initialize(IDevice& device, u64 ownerThreadId, AllocatorContext allocator) noexcept;
    [[nodiscard]] Result<void> Track(ResourceKind kind, u64 handleRaw) noexcept;
    [[nodiscard]] Result<void> Retain(ResourceKind kind, u64 handleRaw) noexcept;
    [[nodiscard]] ReleaseDisposition Release(ResourceKind kind, u64 handleRaw, u64 currentThreadId) noexcept;
    [[nodiscard]] size_t FlushOwnerThread(u64 currentThreadId) noexcept;

    [[nodiscard]] u64 OwnerThreadId() const noexcept;
    [[nodiscard]] u64 CpuRefCount(ResourceKind kind, u64 handleRaw) const noexcept;
    [[nodiscard]] size_t PendingCrossThreadReleases() const noexcept;
    [[nodiscard]] size_t TrackedResourceCount() const noexcept;
    [[nodiscard]] u64 ReturnedCount() const noexcept;
    [[nodiscard]] u64 TransferredCount() const noexcept;

private:
    enum class EntryState : u8 {
        Active = 0,
        Releasing,
        Released,
    };
    struct Entry {
        ResourceKind kind = ResourceKind::Buffer;
        u64 handleRaw = 0;
        u64 refCount = 0;
        EntryState state = EntryState::Active;
    };
    struct OwnerRelease {
        ResourceKind kind = ResourceKind::Buffer;
        u64 handleRaw = 0;
    };

    [[nodiscard]] Entry* FindEntryLocked(ResourceKind kind, u64 handleRaw) noexcept;
    [[nodiscard]] const Entry* FindEntryLocked(ResourceKind kind, u64 handleRaw) const noexcept;

    mutable std::atomic<u8> m_lock{0};
    IDevice* m_device = nullptr;
    u64 m_ownerThreadId = 0;
    AllocatorContext m_allocator{};
    Array<Entry> m_entries;
    Array<OwnerRelease> m_ownerQueue;
    u64 m_returnedCount = 0;
    u64 m_transferredCount = 0;
};

} // namespace nova::rhi
