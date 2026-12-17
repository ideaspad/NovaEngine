#pragma once

#include <stddef.h>
#include <stdint.h>
#include <new>
#include <type_traits>
#include <utility>

#include "../memory/allocator.hpp"
#include "../memory/capacity.hpp"
#include "span.hpp"

namespace nova {

// Relocation / copy policy for containers (ARR-03). The default never fails
// for ordinary types. Tests (and fallible payloads) can specialize this trait
// to fail on the k-th element; Array then destroys constructed candidates in
// reverse order and preserves the old storage.
template <typename T>
struct ArrayRelocator {
    static constexpr bool kPrimaryRelocator = true;

    [[nodiscard]] static bool MoveConstruct(T* destination, T& source) noexcept {
        if constexpr (std::is_nothrow_move_constructible_v<T>) {
            ::new (static_cast<void*>(destination)) T(std::move(source));
            return true;
        } else if constexpr (std::is_copy_constructible_v<T>) {
            ::new (static_cast<void*>(destination)) T(source);
            return true;
        } else {
            ::new (static_cast<void*>(destination)) T(std::move(source));
            return true;
        }
    }

    [[nodiscard]] static bool CopyConstruct(T* destination, const T& source) noexcept {
        if constexpr (std::is_copy_constructible_v<T>) {
            ::new (static_cast<void*>(destination)) T(source);
            return true;
        } else {
            (void)destination;
            (void)source;
            return false;
        }
    }

    static void Destroy(T* object) noexcept { object->~T(); }
};

namespace detail {

template <typename T, typename = void>
struct HasPreferCopyOnRelocate : std::false_type {};

template <typename T>
struct HasPreferCopyOnRelocate<T, std::void_t<decltype(ArrayRelocator<T>::kPreferCopyOnRelocate)>>
    : std::bool_constant<static_cast<bool>(ArrayRelocator<T>::kPreferCopyOnRelocate)> {};

template <typename T, typename = void>
struct HasRollbackMove : std::false_type {};

template <typename T>
struct HasRollbackMove<
        T, std::void_t<decltype(ArrayRelocator<T>::RollbackMove(static_cast<T*>(nullptr), static_cast<T*>(nullptr)))>>
    : std::true_type {};

template <typename T, typename = void>
struct HasPrimaryRelocator : std::false_type {};

template <typename T>
struct HasPrimaryRelocator<T, std::void_t<decltype(ArrayRelocator<T>::kPrimaryRelocator)>>
    : std::bool_constant<static_cast<bool>(ArrayRelocator<T>::kPrimaryRelocator)> {};

template <typename T>
[[nodiscard]] inline bool RelocateConstructElement(T* destination, T& source) noexcept {
    if constexpr (HasPreferCopyOnRelocate<T>::value) {
        return ArrayRelocator<T>::CopyConstruct(destination, source);
    } else {
        return ArrayRelocator<T>::MoveConstruct(destination, source);
    }
}

template <typename T>
inline void RollbackRelocatedElement(T* source, T* candidate) noexcept {
    constexpr bool kMovedByRelocator =
        HasPrimaryRelocator<T>::value
            ? (std::is_nothrow_move_constructible_v<T> || !std::is_copy_constructible_v<T>)
            : !std::is_copy_constructible_v<T>;
    if constexpr (HasPreferCopyOnRelocate<T>::value) {
        (void)source;
        ArrayRelocator<T>::Destroy(candidate);
    } else if constexpr (HasRollbackMove<T>::value) {
        ArrayRelocator<T>::RollbackMove(source, candidate);
        ArrayRelocator<T>::Destroy(candidate);
    } else if constexpr (kMovedByRelocator && std::is_nothrow_move_assignable_v<T>) {
        *source = std::move(*candidate);
        ArrayRelocator<T>::Destroy(candidate);
    } else if constexpr (kMovedByRelocator && std::is_nothrow_move_constructible_v<T>) {
        // Elements moved via nothrow move construction (including copyable + nothrow-movable
        // values without move assignment) must be restored in place without invoking fallible hooks.
        ArrayRelocator<T>::Destroy(source);
        ::new (static_cast<void*>(source)) T(std::move(*candidate));
        ArrayRelocator<T>::Destroy(candidate);
    } else {
        (void)source;
        ArrayRelocator<T>::Destroy(candidate);
    }
}

} // namespace detail

struct SwapRemoveResult {
    size_t removedIndex = static_cast<size_t>(-1);
    size_t movedFrom = static_cast<size_t>(-1);
    size_t movedTo = static_cast<size_t>(-1);
    bool moved = false;
};

// Owning contiguous array with explicit Reserve (ARR-02, ARR-03, ARR-05).
// Append operations never grow implicitly; reserve first. A failed Reserve
// leaves size, capacity, values and borrowed addresses unchanged.
template <typename T>
class Array {
public:
    static constexpr size_t kInvalidIndex = static_cast<size_t>(-1);

    Array() noexcept = default;
    explicit Array(AllocatorContext allocator) noexcept : m_allocator(allocator) {}
    ~Array() { Reset(); }

    Array(const Array&) = delete;
    Array& operator=(const Array&) = delete;

    Array(Array&& other) noexcept
        : m_allocator(other.m_allocator), m_data(other.m_data), m_size(other.m_size),
          m_capacity(other.m_capacity), m_generation(other.m_generation) {
        other.m_data = nullptr;
        other.m_size = 0;
        other.m_capacity = 0;
        other.m_generation = 0;
    }
    Array& operator=(Array&& other) noexcept {
        if (this != &other) {
            Reset();
            m_allocator = other.m_allocator;
            m_data = other.m_data;
            m_size = other.m_size;
            m_capacity = other.m_capacity;
            m_generation = other.m_generation;
            other.m_data = nullptr;
            other.m_size = 0;
            other.m_capacity = 0;
            other.m_generation = 0;
        }
        return *this;
    }

    [[nodiscard]] bool Reserve(size_t newCapacity) noexcept {
        if (newCapacity <= m_capacity) {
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
        size_t constructed = 0;
        for (; constructed < m_size; ++constructed) {
            if (!detail::RelocateConstructElement(candidate + constructed, m_data[constructed])) {
                break;
            }
        }
        if (constructed != m_size) {
            for (size_t i = constructed; i > 0; --i) {
                detail::RollbackRelocatedElement(m_data + (i - 1), candidate + (i - 1));
            }
            m_allocator.DeallocateRaw(candidateStorage, candidateBytes, alignof(T));
            return false;
        }
        for (size_t i = m_size; i > 0; --i) {
            ArrayRelocator<T>::Destroy(m_data + (i - 1));
        }
        if (m_data != nullptr) {
            size_t oldBytes = 0;
            const bool checked = CheckByteSize(m_capacity, sizeof(T), oldBytes);
            if (checked) {
                m_allocator.DeallocateRaw(m_data, oldBytes, alignof(T));
            }
        }
        m_data = candidate;
        m_capacity = newCapacity;
        ++m_generation;
        return true;
    }

    [[nodiscard]] bool TryPushBack(const T& value) noexcept {
        if (m_size >= m_capacity) {
            return false;
        }
        ::new (static_cast<void*>(m_data + m_size)) T(value);
        ++m_size;
        return true;
    }

    [[nodiscard]] bool TryPushBack(T&& value) noexcept {
        if (m_size >= m_capacity) {
            return false;
        }
        ::new (static_cast<void*>(m_data + m_size)) T(std::move(value));
        ++m_size;
        return true;
    }

    template <typename... Args>
    [[nodiscard]] bool TryEmplaceBack(Args&&... args) noexcept {
        if (m_size >= m_capacity) {
            return false;
        }
        ::new (static_cast<void*>(m_data + m_size)) T(std::forward<Args>(args)...);
        ++m_size;
        return true;
    }

    void PopBack() noexcept {
        if (m_size != 0) {
            --m_size;
            ArrayRelocator<T>::Destroy(m_data + m_size);
        }
    }

    void Clear() noexcept {
        for (size_t i = m_size; i > 0; --i) {
            ArrayRelocator<T>::Destroy(m_data + (i - 1));
        }
        m_size = 0;
    }

    [[nodiscard]] bool TrySwapRemove(size_t index, SwapRemoveResult& outResult) noexcept {
        if (index >= m_size) {
            return false;
        }
        outResult = SwapRemoveResult{};
        outResult.removedIndex = index;
        if (index == m_size - 1) {
            --m_size;
            ArrayRelocator<T>::Destroy(m_data + m_size);
            return true;
        }
        const size_t last = m_size - 1;
        m_data[index] = std::move(m_data[last]);
        ArrayRelocator<T>::Destroy(m_data + last);
        --m_size;
        outResult.movedFrom = last;
        outResult.movedTo = index;
        outResult.moved = true;
        return true;
    }

    void Reset() noexcept {
        Clear();
        if (m_data != nullptr) {
            size_t bytes = 0;
            if (m_allocator.IsValid() && CheckByteSize(m_capacity, sizeof(T), bytes)) {
                m_allocator.DeallocateRaw(m_data, bytes, alignof(T));
            }
        }
        m_data = nullptr;
        m_capacity = 0;
        m_generation = 0;
    }

    [[nodiscard]] size_t Size() const noexcept { return m_size; }
    [[nodiscard]] size_t Capacity() const noexcept { return m_capacity; }
    [[nodiscard]] bool IsEmpty() const noexcept { return m_size == 0; }
    [[nodiscard]] T* Data() noexcept { return m_data; }
    [[nodiscard]] const T* Data() const noexcept { return m_data; }
    [[nodiscard]] Span<T> AsSpan() noexcept { return Span<T>(m_data, m_size); }
    [[nodiscard]] Span<const T> AsSpan() const noexcept { return Span<const T>(m_data, m_size); }
    [[nodiscard]] T* TryGet(size_t index) noexcept { return index < m_size ? m_data + index : nullptr; }
    [[nodiscard]] const T* TryGet(size_t index) const noexcept { return index < m_size ? m_data + index : nullptr; }
    [[nodiscard]] uint64_t StorageGeneration() const noexcept { return m_generation; }
    [[nodiscard]] AllocatorContext GetAllocator() const noexcept { return m_allocator; }

private:
    AllocatorContext m_allocator{};
    T* m_data = nullptr;
    size_t m_size = 0;
    size_t m_capacity = 0;
    uint64_t m_generation = 0;
};

} // namespace nova
