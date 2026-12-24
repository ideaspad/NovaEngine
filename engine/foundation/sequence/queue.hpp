#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <new>
#include <type_traits>
#include <utility>

#include "../memory/capacity.hpp"
#include "array.hpp"
#include "span.hpp"

namespace nova {

namespace detail {

[[nodiscard]] constexpr bool CanRepresentQueueCapacity(uint32_t logicalCapacity, size_t elementSize) noexcept {
    if (logicalCapacity == 0) {
        return false;
    }
    uint32_t rounded = 0;
    if (!NextPowerOf2(logicalCapacity, rounded) || rounded == 0 || rounded < logicalCapacity) {
        return false;
    }
    size_t storageBytes = 0;
    return CheckByteSize(static_cast<size_t>(rounded), elementSize, storageBytes);
}

[[nodiscard]] constexpr uint32_t QueuePhysicalSlots(uint32_t logicalCapacity) noexcept {
    uint32_t rounded = 0;
    const bool ok = NextPowerOf2(logicalCapacity, rounded);
    return (ok && rounded != 0 && rounded >= logicalCapacity) ? rounded : 1;
}

[[nodiscard]] constexpr size_t QueueStorageBytes(uint32_t physicalSlots, size_t elementSize) noexcept {
    size_t bytes = 0;
    const bool ok = CheckByteSize(static_cast<size_t>(physicalSlots), elementSize, bytes);
    return (ok && bytes != 0) ? bytes : 1;
}

} // namespace detail

// Bounded single-owner batch ring queue (ARR-07). Logical capacity is exposed
// to callers; physical slots are the next power of two so wrapping is masked.
// Batches are accepted all-or-nothing, and an empty read leaves out untouched.
template <typename T, uint32_t LogicalCapacity>
class Queue {
    static_assert(LogicalCapacity > 0, "Queue requires a positive logical capacity");
    static_assert(detail::CanRepresentQueueCapacity(LogicalCapacity, sizeof(T)),
                  "Queue logical capacity cannot be represented as power-of-two storage without overflow");

public:
    static constexpr uint32_t kLogicalCapacity = LogicalCapacity;

private:
    static constexpr uint32_t kPhysicalCapacity = detail::QueuePhysicalSlots(LogicalCapacity);
    static constexpr size_t kStorageBytes = detail::QueueStorageBytes(kPhysicalCapacity, sizeof(T));

public:
    static constexpr uint32_t kPhysicalSlots = kPhysicalCapacity;
    static constexpr uint32_t kMask = kPhysicalCapacity - 1;

    Queue() noexcept = default;
    ~Queue() { Clear(); }

    Queue(const Queue&) = delete;
    Queue& operator=(const Queue&) = delete;
    Queue(Queue&&) = delete;
    Queue& operator=(Queue&&) = delete;

    [[nodiscard]] bool TryWrite(const T* values, uint32_t count) noexcept {
        if (count == 0) {
            return true;
        }
        if (values == nullptr || count > LogicalCapacity - m_count) {
            return false;
        }
        if constexpr (detail::kCanTriviallyRelocate<T> && std::is_trivially_copy_constructible_v<T>) {
            const uint32_t start = (m_head + m_count) & kMask;
            const uint32_t firstChunk = kPhysicalCapacity - start;
            const uint32_t firstCount = count < firstChunk ? count : firstChunk;
            memcpy(m_storage + static_cast<size_t>(start) * sizeof(T), values,
                   static_cast<size_t>(firstCount) * sizeof(T));
            if (count > firstCount) {
                memcpy(m_storage, values + firstCount, static_cast<size_t>(count - firstCount) * sizeof(T));
            }
            m_count += count;
            return true;
        } else {
            uint32_t constructed = 0;
            for (; constructed < count; ++constructed) {
                const uint32_t slotIndex = (m_head + m_count + constructed) & kMask;
                if (!ArrayRelocator<T>::CopyConstruct(SlotStorage(slotIndex), values[constructed])) {
                    break;
                }
            }
            if (constructed != count) {
                for (uint32_t i = constructed; i > 0; --i) {
                    const uint32_t slotIndex = (m_head + m_count + (i - 1)) & kMask;
                    ArrayRelocator<T>::Destroy(Slot(slotIndex));
                }
                return false;
            }
            m_count += count;
            return true;
        }
    }

    [[nodiscard]] bool TryWrite(Span<const T> values) noexcept {
        if (values.Size() > static_cast<size_t>(LogicalCapacity - m_count)) {
            return false;
        }
        return TryWrite(values.Data(), static_cast<uint32_t>(values.Size()));
    }

    [[nodiscard]] bool TryWrite(const T& value) noexcept { return TryWrite(&value, 1); }

    [[nodiscard]] bool TryWrite(T&& value) noexcept
        requires std::is_move_constructible_v<T>
    {
        if (m_count >= LogicalCapacity) {
            return false;
        }
        const uint32_t slotIndex = (m_head + m_count) & kMask;
        if (!detail::RelocateConstructElement(SlotStorage(slotIndex), value)) {
            return false;
        }
        ++m_count;
        return true;
    }

    [[nodiscard]] bool TryRead(T& out) noexcept {
        if (m_count == 0) {
            return false;
        }
        T* slot = Slot(m_head);
        detail::TransferAssignElement(&out, *slot);
        m_head = (m_head + 1) & kMask;
        --m_count;
        if constexpr (!detail::kCanSkipDestroy<T>) {
            ArrayRelocator<T>::Destroy(slot);
        }
        return true;
    }

    void Clear() noexcept {
        if constexpr (!detail::kCanSkipDestroy<T>) {
            const uint32_t head = m_head;
            const uint32_t count = m_count;
            m_head = 0;
            m_count = 0;
            for (uint32_t i = 0; i < count; ++i) {
                ArrayRelocator<T>::Destroy(Slot((head + i) & kMask));
            }
        } else {
            m_head = 0;
            m_count = 0;
        }
    }

    [[nodiscard]] uint32_t Size() const noexcept { return m_count; }
    [[nodiscard]] constexpr uint32_t Capacity() const noexcept { return LogicalCapacity; }
    [[nodiscard]] constexpr uint32_t PhysicalSlots() const noexcept { return kPhysicalCapacity; }
    [[nodiscard]] bool IsEmpty() const noexcept { return m_count == 0; }
    [[nodiscard]] bool IsFull() const noexcept { return m_count == LogicalCapacity; }

private:
    T* SlotStorage(uint32_t index) noexcept {
        return reinterpret_cast<T*>(m_storage + static_cast<size_t>(index) * sizeof(T));
    }

    T* Slot(uint32_t index) noexcept {
        return std::launder(SlotStorage(index));
    }

    alignas(T) unsigned char m_storage[kStorageBytes];
    uint32_t m_head = 0;
    uint32_t m_count = 0;
};

} // namespace nova
