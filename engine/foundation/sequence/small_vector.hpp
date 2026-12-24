#pragma once

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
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
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)
#endif
template <typename T, size_t InlineCapacity>
class SmallVector {
    static_assert(InlineCapacity <= UINT32_MAX, "SmallVector inline capacity must fit in uint32_t");

public:
    static constexpr size_t kInlineCapacity = InlineCapacity;

    SmallVector() noexcept = default;
    explicit SmallVector(AllocatorContext allocator) noexcept : m_allocator(allocator) {}
    ~SmallVector() { Reset(); }

    SmallVector(const SmallVector&) = delete;
    SmallVector& operator=(const SmallVector&) = delete;

    SmallVector(SmallVector&& other) noexcept
        requires(InlineCapacity == 0 || std::is_move_constructible_v<T> || std::is_copy_constructible_v<T>)
    {
        MoveFrom(other);
    }
    SmallVector& operator=(SmallVector&& other) noexcept
        requires(InlineCapacity == 0 || std::is_move_constructible_v<T> || std::is_copy_constructible_v<T>)
    {
        if (this != &other) {
            if (other.m_heapData != nullptr) {
                const AllocatorContext nextAllocator = other.m_allocator;
                T* nextHeap = other.m_heapData;
                const uint32_t nextSize = other.m_size;
                const uint32_t nextCapacity = other.m_capacity;
                const uint32_t nextGeneration = other.m_generation;
                other.m_heapData = nullptr;
                other.m_size = 0;
                other.m_capacity = 0;
                other.m_generation = 0;
                Reset();
                m_allocator = nextAllocator;
                m_heapData = nextHeap;
                m_size = nextSize;
                m_capacity = nextCapacity;
                m_generation = nextGeneration;
            } else {
                // Stage inline source before destroying *this to prevent self-nested UAF.
                SmallVector staged(std::move(other));
                Reset();
                MoveFrom(staged);
            }
        }
        return *this;
    }

    [[nodiscard]] bool Reserve(size_t newCapacity) noexcept {
        if (newCapacity <= Capacity()) {
            return true;
        }
        if (newCapacity > UINT32_MAX || !m_allocator.IsValid()) {
            return false;
        }
        if constexpr (!(std::is_move_constructible_v<T> || std::is_copy_constructible_v<T> ||
                        !detail::HasPrimaryRelocator<T>::value)) {
            if (m_size != 0) {
                return false;
            }
        }
        size_t candidateBytes = 0;
        if (!CheckByteSize(newCapacity, sizeof(T), candidateBytes)) {
            return false;
        }
        void* candidateStorage = m_allocator.AllocateRaw(candidateBytes, alignof(T));
        if (candidateStorage == nullptr) {
            return false;
        }
        if ((reinterpret_cast<uintptr_t>(candidateStorage) & (alignof(T) - 1)) != 0) {
            (void)m_allocator.DeallocateRaw(candidateStorage, candidateBytes, alignof(T));
            return false;
        }
        T* candidate = static_cast<T*>(candidateStorage);
        T* oldData = Data();
        if constexpr (detail::kCanTriviallyRelocate<T> &&
                      (std::is_trivially_move_constructible_v<T> || std::is_trivially_copy_constructible_v<T>)) {
            if (m_size != 0) {
                memcpy(candidateStorage, oldData, static_cast<size_t>(m_size) * sizeof(T));
            }
        } else if constexpr (std::is_move_constructible_v<T> || std::is_copy_constructible_v<T> ||
                             !detail::HasPrimaryRelocator<T>::value) {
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
            if constexpr (!detail::kCanSkipDestroy<T>) {
                for (size_t i = m_size; i > 0; --i) {
                    ArrayRelocator<T>::Destroy(oldData + (i - 1));
                }
            }
        } else {
            // Immovable types can reserve initial heap capacity while empty, but cannot be relocated once populated.
            if (m_size != 0) {
                m_allocator.DeallocateRaw(candidateStorage, candidateBytes, alignof(T));
                return false;
            }
        }
        if (m_heapData != nullptr) {
            size_t oldBytes = 0;
            if (CheckByteSize(m_capacity, sizeof(T), oldBytes)) {
                m_allocator.DeallocateRaw(m_heapData, oldBytes, alignof(T));
            }
        }
        m_heapData = candidate;
        m_capacity = static_cast<uint32_t>(newCapacity);
        ++m_generation;
        return true;
    }

    [[nodiscard]] bool TryPushBack(const T& value) noexcept
        requires std::is_copy_constructible_v<T>
    {
        if (m_size >= Capacity()) {
            return false;
        }
        ::new (static_cast<void*>(Data() + m_size)) T(value);
        ++m_size;
        return true;
    }

    [[nodiscard]] bool TryPushBack(T&& value) noexcept
        requires std::is_move_constructible_v<T>
    {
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
            if constexpr (!detail::kCanSkipDestroy<T>) {
                ArrayRelocator<T>::Destroy(Data() + m_size);
            }
        }
    }

    void Clear() noexcept {
        if constexpr (!detail::kCanSkipDestroy<T>) {
            T* data = Data();
            while (m_size != 0) {
                --m_size;
                ArrayRelocator<T>::Destroy(data + m_size);
            }
        } else {
            m_size = 0;
        }
    }

    [[nodiscard]] bool TrySwapRemove(size_t index, SwapRemoveResult& outResult) noexcept {
        if (index >= m_size) {
            return false;
        }
        T* data = Data();
        outResult = SwapRemoveResult{};
        outResult.removedIndex = index;
        if (index == static_cast<size_t>(m_size) - 1) {
            --m_size;
            if constexpr (!detail::kCanSkipDestroy<T>) {
                ArrayRelocator<T>::Destroy(data + m_size);
            }
            return true;
        }
        const size_t last = static_cast<size_t>(m_size) - 1;
        detail::TransferAssignElement(data + index, data[last]);
        if constexpr (!detail::kCanSkipDestroy<T>) {
            ArrayRelocator<T>::Destroy(data + last);
        }
        --m_size;
        outResult.movedFrom = last;
        outResult.movedTo = index;
        outResult.moved = true;
        return true;
    }

    void Reset() noexcept {
        Clear();
        if (m_heapData != nullptr) {
            if (m_allocator.IsValid()) {
                size_t bytes = 0;
                if (CheckByteSize(m_capacity, sizeof(T), bytes)) {
                    m_allocator.DeallocateRaw(m_heapData, bytes, alignof(T));
                }
            }
        }
        m_heapData = nullptr;
        m_capacity = 0;
        m_generation = 0;
    }

    [[nodiscard]] size_t Size() const noexcept { return m_size; }
    [[nodiscard]] size_t Capacity() const noexcept { return m_heapData != nullptr ? m_capacity : InlineCapacity; }
    [[nodiscard]] bool IsInline() const noexcept { return m_heapData == nullptr; }
    [[nodiscard]] bool IsEmpty() const noexcept { return m_size == 0; }
    [[nodiscard]] T* Data() noexcept { return m_heapData != nullptr ? m_heapData : InlineData(); }
    [[nodiscard]] const T* Data() const noexcept { return m_heapData != nullptr ? m_heapData : InlineData(); }
    [[nodiscard]] T* begin() noexcept { return Data(); }
    [[nodiscard]] T* end() noexcept { return Data() + m_size; }
    [[nodiscard]] const T* begin() const noexcept { return Data(); }
    [[nodiscard]] const T* end() const noexcept { return Data() + m_size; }
    [[nodiscard]] T& operator[](size_t index) noexcept {
        assert(index < m_size && "SmallVector index out of bounds");
        return Data()[index];
    }
    [[nodiscard]] const T& operator[](size_t index) const noexcept {
        assert(index < m_size && "SmallVector index out of bounds");
        return Data()[index];
    }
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

    T* InlineData() noexcept {
        T* storage = reinterpret_cast<T*>(m_inlineStorage);
        return m_size != 0 ? std::launder(storage) : storage;
    }
    const T* InlineData() const noexcept {
        const T* storage = reinterpret_cast<const T*>(m_inlineStorage);
        return m_size != 0 ? std::launder(storage) : storage;
    }

    void MoveFrom(SmallVector& other) noexcept {
        m_allocator = other.m_allocator;
        m_size = other.m_size;
        m_capacity = other.m_capacity;
        m_generation = other.m_generation;
        if (other.m_heapData != nullptr) {
            m_heapData = other.m_heapData;
            other.m_heapData = nullptr;
        } else {
            m_heapData = nullptr;
            if constexpr (InlineCapacity > 0 && (std::is_move_constructible_v<T> || std::is_copy_constructible_v<T>)) {
                if constexpr (detail::kCanTriviallyRelocate<T> &&
                              (std::is_trivially_move_constructible_v<T> ||
                               std::is_trivially_copy_constructible_v<T>)) {
                    if (other.m_size != 0) {
                        memcpy(m_inlineStorage, other.m_inlineStorage, static_cast<size_t>(other.m_size) * sizeof(T));
                    }
                } else {
                    T* source = other.InlineData();
                    for (size_t i = 0; i < other.m_size; ++i) {
                        detail::TransferConstructElement(
                            reinterpret_cast<T*>(m_inlineStorage + i * sizeof(T)), source[i]);
                        ArrayRelocator<T>::Destroy(source + i);
                    }
                }
            }
        }
        other.m_size = 0;
        other.m_capacity = 0;
        other.m_generation = 0;
    }

    AllocatorContext m_allocator{};
    alignas(T) unsigned char m_inlineStorage[kInlineStorageBytes];
    T* m_heapData = nullptr;
    uint32_t m_size = 0;
    uint32_t m_capacity = 0;
    uint32_t m_generation = 0;
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

} // namespace nova
