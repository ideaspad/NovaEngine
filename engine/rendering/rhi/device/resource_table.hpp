#pragma once

#include <new>
#include <stddef.h>
#include <utility>

#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::rhi {

namespace detail {

struct ResourceSlotHeader {
    bool alive = false;
    bool quarantined = false;
    // An accepted transfer owns the live slot until normal destruction succeeds.
    bool retiring = false;
    u32 generation = 0;
    u32 nextFree = kInvalidIndex32;
    u64 backendId = 0;
};

struct ResourceTableOps {
    size_t slotSize = 0;
    size_t slotAlign = 1;
    void (*relocateSlot)(void* dst, void* src) noexcept = nullptr;
    void (*destroySlot)(void* slot) noexcept = nullptr;
    void (*constructNewSlot)(void* slot, void* record) noexcept = nullptr;
    void (*assignOrResetRecord)(void* slot, void* recordOrNull) noexcept = nullptr;
};

class RawResourceTable {
public:
    RawResourceTable() noexcept = default;
    ~RawResourceTable() noexcept;

    RawResourceTable(const RawResourceTable&) = delete;
    RawResourceTable& operator=(const RawResourceTable&) = delete;

    RawResourceTable(RawResourceTable&& other) noexcept;
    RawResourceTable& operator=(RawResourceTable&& other) noexcept;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialCapacity, u32 epoch,
                                          size_t maxCapacity, size_t defaultMaxCapacity,
                                          const ResourceTableOps* ops) noexcept;
    [[nodiscard]] Result<u64> Add(void* record, u64 backendObjectId) noexcept;
    [[nodiscard]] const ResourceSlotHeader* ResolveConst(u64 handleRaw, ErrorCode& outError) const noexcept;
    [[nodiscard]] const ResourceSlotHeader* ResolveDependency(u64 handleRaw, ErrorCode& outError) const noexcept;
    [[nodiscard]] bool Remove(u64 handleRaw, ErrorCode& outError, u64& outBackendId) noexcept;
    [[nodiscard]] bool GetBackendId(u64 handleRaw, u64& outBackendId, ErrorCode& outError) const noexcept;

    [[nodiscard]] void* Data() noexcept { return m_data; }
    [[nodiscard]] const void* Data() const noexcept { return m_data; }
    [[nodiscard]] size_t Size() const noexcept { return m_size; }
    [[nodiscard]] size_t Capacity() const noexcept { return m_capacity; }
    [[nodiscard]] size_t MaxCapacity() const noexcept { return m_maxCapacity; }
    [[nodiscard]] size_t LiveCount() const noexcept { return m_liveCount; }
    [[nodiscard]] size_t QuarantinedCount() const noexcept { return m_quarantinedCount; }
    [[nodiscard]] u32 Epoch() const noexcept { return m_epoch; }

private:
    void ReleaseStorage() noexcept;
    [[nodiscard]] bool Reserve(size_t newCapacity) noexcept;

    AllocatorContext m_allocator{};
    const ResourceTableOps* m_ops = nullptr;
    void* m_data = nullptr;
    size_t m_size = 0;
    size_t m_capacity = 0;
    size_t m_liveCount = 0;
    size_t m_quarantinedCount = 0;
    size_t m_maxCapacity = 0;
    u32 m_epoch = 0;
    u32 m_freeHead = kInvalidIndex32;
    u32 m_freeTail = kInvalidIndex32;
};

} // namespace detail

// Budgeted growable generational object table with O(1) FIFO free-list reuse
// and O(1) handle resolution. Handles embed device epoch, slot generation and
// slot index. Exhausted generations (65535) permanently quarantine the slot
// without wrap-around so stale handles can never alias a newly created object.
template <typename Tag, typename Record>
class ResourceTable {
public:
    using HandleType = Handle<Tag>;
    static constexpr size_t kDefaultMaxCapacity = 4096u;

    struct Slot : detail::ResourceSlotHeader {
        Record record{};
    };

    ResourceTable() noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialCapacity, u32 epoch,
                                          size_t maxCapacity = 0) noexcept {
        static constexpr detail::ResourceTableOps kOps{
                sizeof(Slot),
                alignof(Slot),
                &RelocateSlot,
                &DestroySlot,
                &ConstructNewSlot,
                &AssignOrResetRecord,
        };
        return m_raw.Initialize(allocator, initialCapacity, epoch, maxCapacity, kDefaultMaxCapacity, &kOps);
    }

    [[nodiscard]] Result<HandleType> Add(Record&& record, u64 backendObjectId) noexcept {
        const Result<u64> raw = m_raw.Add(&record, backendObjectId);
        if (raw.IsErr()) {
            return Result<HandleType>::Failure(raw.GetError());
        }
        return Result<HandleType>::Success(HandleType(raw.Value()));
    }

    [[nodiscard]] Record* Find(HandleType handle, ErrorCode& outError) noexcept {
        const Slot* slot = static_cast<const Slot*>(m_raw.ResolveConst(handle.value, outError));
        return slot != nullptr ? &const_cast<Slot*>(slot)->record : nullptr;
    }

    [[nodiscard]] const Record* Find(HandleType handle, ErrorCode& outError) const noexcept {
        const Slot* slot = static_cast<const Slot*>(m_raw.ResolveConst(handle.value, outError));
        return slot != nullptr ? &slot->record : nullptr;
    }

    [[nodiscard]] bool Remove(HandleType handle, ErrorCode& outError, u64& outBackendId) noexcept {
        return m_raw.Remove(handle.value, outError, outBackendId);
    }

    [[nodiscard]] bool IsAlive(HandleType handle, ErrorCode& outError) const noexcept {
        return m_raw.ResolveConst(handle.value, outError) != nullptr;
    }

    [[nodiscard]] bool GetBackendId(HandleType handle, u64& outBackendId, ErrorCode& outError) const noexcept {
        return m_raw.GetBackendId(handle.value, outBackendId, outError);
    }

    [[nodiscard]] size_t Size() const noexcept { return m_raw.Size(); }
    [[nodiscard]] size_t Capacity() const noexcept { return m_raw.Capacity(); }
    [[nodiscard]] size_t MaxCapacity() const noexcept { return m_raw.MaxCapacity(); }
    [[nodiscard]] size_t LiveCount() const noexcept { return m_raw.LiveCount(); }
    [[nodiscard]] size_t QuarantinedCount() const noexcept { return m_raw.QuarantinedCount(); }
    [[nodiscard]] u32 Epoch() const noexcept { return m_raw.Epoch(); }
    [[nodiscard]] Span<Slot> Slots() noexcept { return Span<Slot>(static_cast<Slot*>(m_raw.Data()), m_raw.Size()); }
    [[nodiscard]] Span<const Slot> Slots() const noexcept {
        return Span<const Slot>(static_cast<const Slot*>(m_raw.Data()), m_raw.Size());
    }

private:
    friend class DeviceBase;
    // Existing references keep a live dependency until the owning group,
    // layout or pipeline leaves the table. Never use this for new bindings.
    [[nodiscard]] const Record* FindDependency(HandleType handle, ErrorCode& code) const noexcept {
        const Slot* slot = static_cast<const Slot*>(m_raw.ResolveDependency(handle.value, code));
        return slot ? &slot->record : nullptr;
    }

    static void RelocateSlot(void* dst, void* src) noexcept {
        Slot* s = static_cast<Slot*>(src);
        ::new (dst) Slot(std::move(*s));
        s->~Slot();
    }

    static void DestroySlot(void* slot) noexcept { static_cast<Slot*>(slot)->~Slot(); }

    static void ConstructNewSlot(void* slot, void* record) noexcept {
        ::new (slot) Slot{{}, std::move(*static_cast<Record*>(record))};
    }

    static void AssignOrResetRecord(void* slot, void* recordOrNull) noexcept {
        Slot* s = static_cast<Slot*>(slot);
        s->record.~Record();
        if (recordOrNull != nullptr) {
            ::new (&s->record) Record(std::move(*static_cast<Record*>(recordOrNull)));
        } else {
            ::new (&s->record) Record();
        }
    }

    detail::RawResourceTable m_raw;
};

} // namespace nova::rhi
