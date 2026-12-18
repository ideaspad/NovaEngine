#pragma once

#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include <utility>

namespace nova::rhi {

namespace detail {

[[nodiscard]] inline size_t ComputeNextTableCapacity(size_t currentCap, size_t size, size_t maxCap) noexcept {
    size_t nextCap = currentCap == 0 ? 1u : currentCap;
    if (nextCap <= maxCap / 2u) {
        nextCap *= 2u;
    } else {
        nextCap = maxCap;
    }
    if (nextCap <= size) {
        nextCap = size + 1u;
    }
    if (nextCap > maxCap) {
        nextCap = maxCap;
    }
    return nextCap;
}

[[nodiscard]] inline Error MakeTableError(ErrorCode code, const char* msg, u32 pos) noexcept {
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
    (void)msg;
    return Error{code, StringView(), StringView(), pos};
#else
    return Error{code, StringView("RHI.ResourceTable"), StringView(msg), pos};
#endif
}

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

    struct Slot {
        bool alive = false;
        bool quarantined = false;
        u32 generation = 0;
        u32 nextFree = kInvalidIndex32;
        u64 backendId = 0;
        Record record{};
    };

    ResourceTable() noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialCapacity, u32 epoch,
                                          size_t maxCapacity = 0) noexcept {
        constexpr size_t kHardLimit = static_cast<size_t>(kHandleIndexMask) + 1u;
        if (!allocator.IsValid() || initialCapacity == 0 || epoch == 0 || epoch > kHandleEpochMask ||
            initialCapacity > kHardLimit) {
            return Result<void>::Failure(detail::MakeTableError(ErrorCode::InvalidArgument, "invalid table init parameters", 1));
        }
        size_t effectiveMax = maxCapacity;
        if (effectiveMax == 0) {
            effectiveMax = initialCapacity > kDefaultMaxCapacity ? initialCapacity : kDefaultMaxCapacity;
        }
        if (effectiveMax < initialCapacity || effectiveMax > kHardLimit) {
            return Result<void>::Failure(
                    detail::MakeTableError(ErrorCode::InvalidArgument, "invalid table max capacity budget", 2));
        }
        m_slots = Array<Slot>(allocator);
        if (!m_slots.Reserve(initialCapacity)) {
            return Result<void>::Failure(detail::MakeTableError(ErrorCode::OutOfMemory, "table allocation failed", 3));
        }
        m_epoch = epoch;
        m_liveCount = 0;
        m_quarantinedCount = 0;
        m_maxCapacity = effectiveMax;
        m_freeHead = kInvalidIndex32;
        m_freeTail = kInvalidIndex32;
        return Result<void>::Success();
    }

#if defined(__GNUC__) || defined(__clang__)
#define NOVA_RHI_RT_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_RHI_RT_NOINLINE __declspec(noinline)
#else
#define NOVA_RHI_RT_NOINLINE
#endif

    [[nodiscard]] NOVA_RHI_RT_NOINLINE Result<HandleType> Add(Record&& record, u64 backendObjectId) noexcept {
        if (m_epoch == 0) {
            return Result<HandleType>::Failure(detail::MakeTableError(ErrorCode::InvalidState, "table not initialized", 1));
        }
        // O(1) FIFO free-list reuse: preserves deterministic slot order and
        // spreads generation churn evenly across retired slots.
        while (m_freeHead != kInvalidIndex32) {
            const u32 index = m_freeHead;
            Slot* slot = m_slots.TryGet(index);
            if (slot == nullptr) {
                m_freeHead = kInvalidIndex32;
                m_freeTail = kInvalidIndex32;
                break;
            }
            m_freeHead = slot->nextFree;
            if (m_freeHead == kInvalidIndex32) {
                m_freeTail = kInvalidIndex32;
            }
            slot->nextFree = kInvalidIndex32;
            if (slot->alive || slot->quarantined) {
                continue;
            }
            if (slot->generation >= kHandleGenerationMask) {
                slot->quarantined = true;
                ++m_quarantinedCount;
                continue;
            }
            slot->generation = slot->generation == 0 ? 1u : slot->generation + 1u;
            slot->record = static_cast<Record&&>(record);
            slot->backendId = backendObjectId;
            slot->alive = true;
            ++m_liveCount;
            return Result<HandleType>::Success(MakeHandle<Tag>(m_epoch, index, slot->generation));
        }

        // Grow within budget when no free slot is available.
        if (m_slots.Size() >= m_maxCapacity) {
            return Result<HandleType>::Failure(
                    detail::MakeTableError(ErrorCode::OutOfCapacity, "resource table capacity budget exceeded", 2));
        }
        if (m_slots.Size() >= m_slots.Capacity()) {
            const size_t nextCap = detail::ComputeNextTableCapacity(m_slots.Capacity(), m_slots.Size(), m_maxCapacity);
            if (!m_slots.Reserve(nextCap)) {
                return Result<HandleType>::Failure(
                        detail::MakeTableError(ErrorCode::OutOfMemory, "table growth allocation failed", 3));
            }
        }
        Slot created;
        created.generation = 1;
        created.nextFree = kInvalidIndex32;
        created.record = static_cast<Record&&>(record);
        created.backendId = backendObjectId;
        created.alive = true;
        const size_t index = m_slots.Size();
        if (!m_slots.TryPushBack(std::move(created))) {
            record = static_cast<Record&&>(created.record);
            return Result<HandleType>::Failure(detail::MakeTableError(ErrorCode::OutOfMemory, "table push failed", 4));
        }
        ++m_liveCount;
        return Result<HandleType>::Success(MakeHandle<Tag>(m_epoch, static_cast<u32>(index), 1u));
    }

    [[nodiscard]] Record* Find(HandleType handle, ErrorCode& outError) noexcept {
        Slot* slot = ResolveSlot(handle, outError);
        return slot != nullptr ? &slot->record : nullptr;
    }
    [[nodiscard]] const Record* Find(HandleType handle, ErrorCode& outError) const noexcept {
        const Slot* slot = ResolveConst(handle, outError);
        return slot != nullptr ? &slot->record : nullptr;
    }

    [[nodiscard]] bool Remove(HandleType handle, ErrorCode& outError, u64& outBackendId) noexcept {
        Slot* slot = ResolveSlot(handle, outError);
        if (slot == nullptr) {
            return false;
        }
        const u32 index = handle.Index();
        outBackendId = slot->backendId;
        slot->alive = false;
        slot->backendId = 0;
        slot->record = Record{};
        --m_liveCount;
        if (slot->generation >= kHandleGenerationMask) {
            slot->quarantined = true;
            slot->nextFree = kInvalidIndex32;
            ++m_quarantinedCount;
        } else {
            slot->nextFree = kInvalidIndex32;
            if (m_freeTail == kInvalidIndex32) {
                m_freeHead = index;
                m_freeTail = index;
            } else {
                Slot* tail = m_slots.TryGet(m_freeTail);
                if (tail != nullptr) {
                    tail->nextFree = index;
                    m_freeTail = index;
                } else {
                    m_freeHead = index;
                    m_freeTail = index;
                }
            }
        }
        return true;
    }

    [[nodiscard]] bool IsAlive(HandleType handle, ErrorCode& outError) const noexcept {
        return ResolveConst(handle, outError) != nullptr;
    }

    [[nodiscard]] bool GetBackendId(HandleType handle, u64& outBackendId, ErrorCode& outError) const noexcept {
        const Slot* slot = ResolveConst(handle, outError);
        if (slot == nullptr) {
            return false;
        }
        outBackendId = slot->backendId;
        return true;
    }

    [[nodiscard]] size_t Size() const noexcept { return m_slots.Size(); }
    [[nodiscard]] size_t Capacity() const noexcept { return m_slots.Capacity(); }
    [[nodiscard]] size_t MaxCapacity() const noexcept { return m_maxCapacity; }
    [[nodiscard]] size_t LiveCount() const noexcept { return m_liveCount; }
    [[nodiscard]] size_t QuarantinedCount() const noexcept { return m_quarantinedCount; }
    [[nodiscard]] u32 Epoch() const noexcept { return m_epoch; }
    [[nodiscard]] Span<Slot> Slots() noexcept { return m_slots.AsSpan(); }
    [[nodiscard]] Span<const Slot> Slots() const noexcept { return m_slots.AsSpan(); }

private:
    [[nodiscard]] Slot* ResolveSlot(HandleType handle, ErrorCode& outError) noexcept {
        const Slot* slot = ResolveConst(handle, outError);
        return slot != nullptr ? const_cast<Slot*>(slot) : nullptr;
    }
    [[nodiscard]] const Slot* ResolveConst(HandleType handle, ErrorCode& outError) const noexcept {
        if (!handle.IsValid()) {
            outError = ErrorCode::InvalidHandle;
            return nullptr;
        }
        if (m_epoch == 0 || handle.DeviceEpoch() != m_epoch) {
            outError = ErrorCode::CrossContext;
            return nullptr;
        }
        const u32 index = handle.Index();
        if (index >= m_slots.Size()) {
            outError = ErrorCode::InvalidHandle;
            return nullptr;
        }
        const Slot* slot = m_slots.TryGet(index);
        if (!slot->alive || slot->generation != handle.Generation()) {
            outError = ErrorCode::InvalidHandle;
            return nullptr;
        }
        outError = ErrorCode::Ok;
        return slot;
    }

    Array<Slot> m_slots;
    size_t m_liveCount = 0;
    size_t m_quarantinedCount = 0;
    size_t m_maxCapacity = 0;
    u32 m_epoch = 0;
    u32 m_freeHead = kInvalidIndex32;
    u32 m_freeTail = kInvalidIndex32;
};

} // namespace nova::rhi
