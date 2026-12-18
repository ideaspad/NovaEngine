#pragma once

#include <assert.h>
#include <stddef.h>
#include <initializer_list>
#include <new>
#include <type_traits>
#include <utility>

#include "span.hpp"

namespace nova {

// Fixed-size inline storage (ARR-01).
template <typename T, size_t N>
class FixedArray {
    static_assert(N > 0, "FixedArray<T, 0> uses the empty specialization");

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

    [[nodiscard]] constexpr T* TryGet(size_t index) noexcept { return index < N ? m_data + index : nullptr; }
    [[nodiscard]] constexpr const T* TryGet(size_t index) const noexcept {
        return index < N ? m_data + index : nullptr;
    }

    [[nodiscard]] constexpr Span<T> AsSpan() noexcept { return Span<T>(m_data, N); }
    [[nodiscard]] constexpr Span<const T> AsSpan() const noexcept { return Span<const T>(m_data, N); }

    void Fill(const T& value) noexcept {
        for (size_t i = 0; i < N; ++i) {
            m_data[i] = value;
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
    [[nodiscard]] constexpr T* Data() noexcept { return nullptr; }
    [[nodiscard]] constexpr const T* Data() const noexcept { return nullptr; }
    [[nodiscard]] constexpr T* begin() noexcept { return nullptr; }
    [[nodiscard]] constexpr T* end() noexcept { return nullptr; }
    [[nodiscard]] constexpr const T* begin() const noexcept { return nullptr; }
    [[nodiscard]] constexpr const T* end() const noexcept { return nullptr; }
    [[nodiscard]] constexpr T* TryGet(size_t /*index*/) noexcept { return nullptr; }
    [[nodiscard]] constexpr const T* TryGet(size_t /*index*/) const noexcept { return nullptr; }
    [[nodiscard]] constexpr Span<T> AsSpan() noexcept { return Span<T>(); }
    [[nodiscard]] constexpr Span<const T> AsSpan() const noexcept { return Span<const T>(); }
    void Fill(const T& /*value*/) noexcept {}
};

} // namespace nova
