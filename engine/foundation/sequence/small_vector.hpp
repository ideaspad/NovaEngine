#pragma once

#include <stddef.h>
#include <stdint.h>
#include <new>
#include <type_traits>
#include <utility>

#include "../memory/allocator.hpp"
#include "../memory/capacity.hpp"
#include "array.hpp"
#include "span.hpp"

namespace nova {

// Small vector with inline storage and heap fallback (ARR-04). Reserve triggers
// the inline->heap transition; a failed or rolled-back transition destroys only
// candidate heap elements and leaves the inline value untouched.
template <typename T, size_t InlineCapacity>
class SmallVector {
public:
    static constexpr size_t kInlineCapacity = InlineCapacity;

    SmallVector() noexcept = default;
    explicit SmallVector(AllocatorContext allocator) noexcept : m_allocator(allocator) {}
    ~SmallVector() { Reset(); }

    SmallVector(const SmallVector&) = delete;
    SmallVector& operator=(const SmallVector&) = delete;

    SmallVector(SmallVector&& other) noexcept { MoveFrom(other); }
    SmallVector& operator=(SmallVector&& other) noexcept {
        if (this != &other) {
            Reset();
            MoveFrom(other);
        }
        return *this;
    }

    [[nodiscard]] bool Reserve(size_t newCapacity) noexcept {
        if (newCapacity <= Capacity()) {
            return true;
        }
        if (!m_allocator.IsValid()) {
            return false;
        }
        size_t candidateBytes = 0;
        if (!CheckByteSize(newCapacity, sizeof(T), candidateBytes)) {
            return false;
        }
        void* candidateStorage = m_allocator.AllocateRaw(candidateBytes, alignof(T));
        if (candidateStorage == nullptr) {
            return false;
        }
        T* candidate = static_cast<T*>(candidateStorage);
        T* oldData = Data();
        size_t constructed = 0;
        for (; constructed < m_size; ++constructed) {
            if (!detail::RelocateConstructElement(candidate + constructed, oldData[constructed])) {
                break;
            }
        }
        if (constructed != m_size) {
            for (size_t i = constructed; i > 0; --i) {
                detail::RollbackRelocatedElement(oldData + (i - 1), candidate + (i - 1));
            }
            m_allocator.DeallocateRaw(candidateStorage, candidateBytes, alignof(T));
            return false;
        }
        for (size_t i = m_size; i > 0; --i) {
            ArrayRelocator<T>::Destroy(oldData + (i - 1));
        }
        if (m_isHeap && m_heapData != nullptr) {
            size_t oldBytes = 0;
            if (CheckByteSize(m_capacity, sizeof(T), oldBytes)) {
                m_allocator.DeallocateRaw(m_heapData, oldBytes, alignof(T));
            }
        }
        m_heapData = candidate;
        m_capacity = newCapacity;
        m_isHeap = true;
        ++m_generation;
        return true;
    }

    [[nodiscard]] bool TryPushBack(const T& value) noexcept {
        if (m_size >= Capacity()) {
            return false;
        }
        ::new (static_cast<void*>(Data() + m_size)) T(value);
        ++m_size;
        return true;
    }

    [[nodiscard]] bool TryPushBack(T&& value) noexcept {
        if (m_size >= Capacity()) {
            return false;
        }
        ::new (static_cast<void*>(Data() + m_size)) T(std::move(value));
        ++m_size;
        return true;
    }

    template <typename... Args>
    [[nodiscard]] bool TryEmplaceBack(Args&&... args) noexcept {
        if (m_size >= Capacity()) {
            return false;
        }
        ::new (static_cast<void*>(Data() + m_size)) T(std::forward<Args>(args)...);
        ++m_size;
        return true;
    }

    void PopBack() noexcept {
        if (m_size != 0) {
            --m_size;
            ArrayRelocator<T>::Destroy(Data() + m_size);
        }
    }

    void Clear() noexcept {
        T* data = Data();
        for (size_t i = m_size; i > 0; --i) {
            ArrayRelocator<T>::Destroy(data + (i - 1));
        }
        m_size = 0;
    }

    [[nodiscard]] bool TrySwapRemove(size_t index, SwapRemoveResult& outResult) noexcept {
        if (index >= m_size) {
            return false;
        }
        T* data = Data();
        outResult = SwapRemoveResult{};
        outResult.removedIndex = index;
        if (index == m_size - 1) {
            --m_size;
            ArrayRelocator<T>::Destroy(data + m_size);
            return true;
        }
        const size_t last = m_size - 1;
        data[index] = std::move(data[last]);
        ArrayRelocator<T>::Destroy(data + last);
        --m_size;
        outResult.movedFrom = last;
        outResult.movedTo = index;
        outResult.moved = true;
        return true;
    }

    void Reset() noexcept {
        Clear();
        if (m_isHeap && m_heapData != nullptr) {
            if (m_allocator.IsValid()) {
                size_t bytes = 0;
                if (CheckByteSize(m_capacity, sizeof(T), bytes)) {
                    m_allocator.DeallocateRaw(m_heapData, bytes, alignof(T));
                }
            }
        }
        m_heapData = nullptr;
        m_capacity = 0;
        m_isHeap = false;
        m_generation = 0;
    }

    [[nodiscard]] size_t Size() const noexcept { return m_size; }
    [[nodiscard]] size_t Capacity() const noexcept { return m_isHeap ? m_capacity : InlineCapacity; }
    [[nodiscard]] bool IsInline() const noexcept { return !m_isHeap; }
    [[nodiscard]] bool IsEmpty() const noexcept { return m_size == 0; }
    [[nodiscard]] T* Data() noexcept { return m_isHeap ? m_heapData : InlineData(); }
    [[nodiscard]] const T* Data() const noexcept { return m_isHeap ? m_heapData : InlineData(); }
    [[nodiscard]] Span<T> AsSpan() noexcept { return Span<T>(Data(), m_size); }
    [[nodiscard]] Span<const T> AsSpan() const noexcept { return Span<const T>(Data(), m_size); }
    [[nodiscard]] T* TryGet(size_t index) noexcept { return index < m_size ? Data() + index : nullptr; }
    [[nodiscard]] const T* TryGet(size_t index) const noexcept {
        return index < m_size ? Data() + index : nullptr;
    }
    [[nodiscard]] uint64_t StorageGeneration() const noexcept { return m_generation; }
    [[nodiscard]] AllocatorContext GetAllocator() const noexcept { return m_allocator; }

private:
    static constexpr size_t kInlineStorageBytes = sizeof(T) * (InlineCapacity == 0 ? 1 : InlineCapacity);

    T* InlineData() noexcept { return std::launder(reinterpret_cast<T*>(m_inlineStorage)); }
    const T* InlineData() const noexcept { return std::launder(reinterpret_cast<const T*>(m_inlineStorage)); }

    void MoveFrom(SmallVector& other) noexcept {
        m_allocator = other.m_allocator;
        m_size = other.m_size;
        m_capacity = other.m_capacity;
        m_isHeap = other.m_isHeap;
        m_generation = other.m_generation;
        if (other.m_isHeap) {
            m_heapData = other.m_heapData;
            other.m_heapData = nullptr;
        } else {
            m_heapData = nullptr;
            for (size_t i = 0; i < other.m_size; ++i) {
                T* source = other.InlineData() + i;
                ::new (static_cast<void*>(InlineData() + i)) T(std::move(*source));
                source->~T();
            }
        }
        other.m_size = 0;
        other.m_capacity = 0;
        other.m_isHeap = false;
        other.m_generation = 0;
    }

    AllocatorContext m_allocator{};
    alignas(T) unsigned char m_inlineStorage[kInlineStorageBytes]{};
    T* m_heapData = nullptr;
    size_t m_size = 0;
    size_t m_capacity = 0;
    bool m_isHeap = false;
    uint64_t m_generation = 0;
};

} // namespace nova
