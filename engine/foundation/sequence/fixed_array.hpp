#pragma once

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <initializer_list>
#include <new>
#include <type_traits>
#include <utility>

#include "span.hpp"

namespace nova {

// Fixed-size inline storage (ARR-01).
// Guards byte-size overflow at compile time, bypasses overloaded T::operator& via
// __builtin_addressof, stages aliased Fill() sources, and clears elements re-entrancy-safely.
template <typename T, size_t N>
class FixedArray {
    static_assert(N > 0, "FixedArray<T, 0> uses the empty specialization");
    static_assert(N <= static_cast<size_t>(-1) / sizeof(T), "FixedArray<T, N> total byte size overflows size_t");

public:
    static constexpr size_t kCapacity = N;

    constexpr FixedArray() noexcept = default;
    constexpr FixedArray(std::initializer_list<T> init) noexcept {
        size_t index = 0;
        for (const T* it = init.begin(); it != init.end() && index < N; ++it, ++index) {
            m_data[index] = *it;
        }
    }

    [[nodiscard]] constexpr size_t Size() const noexcept { return N; }
    [[nodiscard]] constexpr size_t SizeBytes() const noexcept { return N * sizeof(T); }
    [[nodiscard]] constexpr bool IsEmpty() const noexcept { return false; }
    [[nodiscard]] constexpr T* Data() noexcept { return m_data; }
    [[nodiscard]] constexpr const T* Data() const noexcept { return m_data; }
    [[nodiscard]] constexpr T* begin() noexcept { return m_data; }
    [[nodiscard]] constexpr T* end() noexcept { return m_data + N; }
    [[nodiscard]] constexpr const T* begin() const noexcept { return m_data; }
    [[nodiscard]] constexpr const T* end() const noexcept { return m_data + N; }
    [[nodiscard]] constexpr T& operator[](size_t index) noexcept {
        assert(index < N && "FixedArray index out of bounds");
        return m_data[index];
    }
    [[nodiscard]] constexpr const T& operator[](size_t index) const noexcept {
        assert(index < N && "FixedArray index out of bounds");
        return m_data[index];
    }

    [[nodiscard]] constexpr T* TryGet(size_t index) noexcept {
        return index < N ? __builtin_addressof(m_data[index]) : nullptr;
    }
    [[nodiscard]] constexpr const T* TryGet(size_t index) const noexcept {
        return index < N ? __builtin_addressof(m_data[index]) : nullptr;
    }
    [[nodiscard]] constexpr T* TryFront() noexcept { return __builtin_addressof(m_data[0]); }
    [[nodiscard]] constexpr const T* TryFront() const noexcept { return __builtin_addressof(m_data[0]); }
    [[nodiscard]] constexpr T* TryBack() noexcept { return __builtin_addressof(m_data[N - 1]); }
    [[nodiscard]] constexpr const T* TryBack() const noexcept { return __builtin_addressof(m_data[N - 1]); }

    [[nodiscard]] constexpr Span<T> AsSpan() noexcept { return Span<T>(m_data, N); }
    [[nodiscard]] constexpr Span<const T> AsSpan() const noexcept { return Span<const T>(m_data, N); }

    constexpr void Fill(const T& value) noexcept {
        const T* const valueAddr = __builtin_addressof(value);
        if (!std::is_constant_evaluated()) {
            const uintptr_t addr = reinterpret_cast<uintptr_t>(valueAddr);
            const uintptr_t beginAddr = reinterpret_cast<uintptr_t>(m_data);
            if (addr >= beginAddr && (addr - beginAddr) < sizeof(m_data)) {
                if constexpr (std::is_copy_constructible_v<T>) {
                    const T staged(value);
                    for (size_t i = 0; i < N; ++i) {
                        m_data[i] = staged;
                    }
                    return;
                }
            }
        } else if constexpr (std::is_copy_constructible_v<T>) {
            for (size_t i = 0; i < N; ++i) {
                if (__builtin_addressof(m_data[i]) == valueAddr) {
                    const T staged(value);
                    for (size_t j = 0; j < N; ++j) {
                        m_data[j] = staged;
                    }
                    return;
                }
            }
        }
        for (size_t i = 0; i < N; ++i) {
            if (__builtin_addressof(m_data[i]) != valueAddr) {
                m_data[i] = value;
            }
        }
    }

    // Re-entrancy-safe reset: moves each non-trivial element into a local before
    // assigning T{}, so destructors re-entering Clear() observe clean slots.
    constexpr void Clear() noexcept {
        for (size_t i = 0; i < N; ++i) {
            if constexpr (!std::is_trivially_destructible_v<T> && std::is_move_constructible_v<T> &&
                          std::is_move_assignable_v<T>) {
                T previous(std::move(m_data[i]));
                m_data[i] = T{};
                (void)previous;
            } else if constexpr (std::is_move_assignable_v<T>) {
                m_data[i] = T{};
            } else {
                const T fresh{};
                m_data[i] = fresh;
            }
        }
    }

private:
    T m_data[N]{};
};

template <typename T>
class FixedArray<T, 0> {
public:
    static constexpr size_t kCapacity = 0;

    constexpr FixedArray() noexcept = default;
    constexpr FixedArray(std::initializer_list<T> /*init*/) noexcept {}

    [[nodiscard]] constexpr size_t Size() const noexcept { return 0; }
    [[nodiscard]] constexpr size_t SizeBytes() const noexcept { return 0; }
    [[nodiscard]] constexpr bool IsEmpty() const noexcept { return true; }
    [[nodiscard]] constexpr T* Data() noexcept { return nullptr; }
    [[nodiscard]] constexpr const T* Data() const noexcept { return nullptr; }
    [[nodiscard]] constexpr T* begin() noexcept { return nullptr; }
    [[nodiscard]] constexpr T* end() noexcept { return nullptr; }
    [[nodiscard]] constexpr const T* begin() const noexcept { return nullptr; }
    [[nodiscard]] constexpr const T* end() const noexcept { return nullptr; }
    [[nodiscard]] constexpr T* TryGet(size_t /*index*/) noexcept { return nullptr; }
    [[nodiscard]] constexpr const T* TryGet(size_t /*index*/) const noexcept { return nullptr; }
    [[nodiscard]] constexpr T* TryFront() noexcept { return nullptr; }
    [[nodiscard]] constexpr const T* TryFront() const noexcept { return nullptr; }
    [[nodiscard]] constexpr T* TryBack() noexcept { return nullptr; }
    [[nodiscard]] constexpr const T* TryBack() const noexcept { return nullptr; }
    [[nodiscard]] constexpr Span<T> AsSpan() noexcept { return Span<T>(); }
    [[nodiscard]] constexpr Span<const T> AsSpan() const noexcept { return Span<const T>(); }
    constexpr void Fill(const T& /*value*/) noexcept {}
    constexpr void Clear() noexcept {}
};

static_assert(sizeof(FixedArray<uint32_t, 4>) == 4u * sizeof(uint32_t),
              "FixedArray<T, N> must have exact inline array size (ABI layout invariant)");
static_assert(alignof(FixedArray<uint32_t, 4>) == alignof(uint32_t),
              "FixedArray<T, N> alignment must match element alignment");
static_assert(std::is_trivially_copyable_v<FixedArray<uint32_t, 4>>,
              "FixedArray of trivially copyable T must remain trivially copyable");
static_assert(std::is_trivially_copyable_v<FixedArray<uint32_t, 0>>,
              "Empty FixedArray specialization must remain trivially copyable");
static_assert(FixedArray<uint32_t, 4>{}.SizeBytes() == 16u && !FixedArray<uint32_t, 4>{}.IsEmpty());
static_assert(FixedArray<uint32_t, 0>{}.Size() == 0u && FixedArray<uint32_t, 0>{}.SizeBytes() == 0u &&
              FixedArray<uint32_t, 0>{}.IsEmpty() && FixedArray<uint32_t, 0>{}.Data() == nullptr &&
              FixedArray<uint32_t, 0>{}.TryGet(0u) == nullptr && FixedArray<uint32_t, 0>{}.TryFront() == nullptr &&
              FixedArray<uint32_t, 0>{}.TryBack() == nullptr);

} // namespace nova
