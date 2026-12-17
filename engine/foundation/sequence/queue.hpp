#pragma once

#include <stddef.h>
#include <stdint.h>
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
        uint32_t constructed = 0;
        for (; constructed < count; ++constructed) {
            const uint32_t slotIndex = (m_head + m_count + constructed) & kMask;
            if (!ArrayRelocator<T>::CopyConstruct(Slot(slotIndex), values[constructed])) {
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

    [[nodiscard]] bool TryWrite(Span<const T> values) noexcept {
        if (values.Size() > static_cast<size_t>(LogicalCapacity - m_count)) {
            return false;
        }
        return TryWrite(values.Data(), static_cast<uint32_t>(values.Size()));
    }

    [[nodiscard]] bool TryWrite(const T& value) noexcept { return TryWrite(&value, 1); }

    [[nodiscard]] bool TryRead(T& out) noexcept {
        if (m_count == 0) {
            return false;
        }
        T* slot = Slot(m_head);
        out = std::move(*slot);
        ArrayRelocator<T>::Destroy(slot);
        m_head = (m_head + 1) & kMask;
        --m_count;
        return true;
    }

    void Clear() noexcept {
        for (uint32_t i = 0; i < m_count; ++i) {
            ArrayRelocator<T>::Destroy(Slot((m_head + i) & kMask));
        }
        m_head = 0;
        m_count = 0;
    }

    [[nodiscard]] uint32_t Size() const noexcept { return m_count; }
    [[nodiscard]] constexpr uint32_t Capacity() const noexcept { return LogicalCapacity; }
    [[nodiscard]] constexpr uint32_t PhysicalSlots() const noexcept { return kPhysicalCapacity; }
    [[nodiscard]] bool IsEmpty() const noexcept { return m_count == 0; }
    [[nodiscard]] bool IsFull() const noexcept { return m_count == LogicalCapacity; }

private:
    T* Slot(uint32_t index) noexcept {
        return std::launder(reinterpret_cast<T*>(m_storage + static_cast<size_t>(index) * sizeof(T)));
    }

    alignas(T) unsigned char m_storage[kStorageBytes]{};
    uint32_t m_head = 0;
    uint32_t m_count = 0;
};

} // namespace nova
