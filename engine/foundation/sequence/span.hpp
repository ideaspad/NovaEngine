#pragma once

#include <assert.h>
#include <stddef.h>
#include <type_traits>

namespace nova {

// Non-owning contiguous view (ARR-01). nullptr data always implies size zero.
// Slices validate the start offset before comparing the remaining length and
// never perform pointer arithmetic on nullptr.
template <typename T>
class Span {
public:
    using ElementType = T;

    constexpr Span() noexcept = default;
    constexpr Span(T* data, size_t size) noexcept
        : m_data(data == nullptr ? nullptr : data), m_size(data == nullptr ? 0 : size) {}

    template <typename U, typename = std::enable_if_t<std::is_convertible_v<U (*)[], T (*)[]>>>
    constexpr Span(Span<U> other) noexcept : m_data(other.Data()), m_size(other.Size()) {}

    [[nodiscard]] constexpr T* Data() const noexcept { return m_data; }
    [[nodiscard]] constexpr size_t Size() const noexcept { return m_size; }
    [[nodiscard]] constexpr size_t SizeBytes() const noexcept { return m_size * sizeof(T); }
    [[nodiscard]] constexpr bool IsEmpty() const noexcept { return m_size == 0; }
    [[nodiscard]] constexpr T* begin() const noexcept { return m_data; }
    [[nodiscard]] constexpr T* end() const noexcept { return m_data != nullptr ? m_data + m_size : nullptr; }

    // Checked in Debug builds. Callers must ensure index < Size().
    [[nodiscard]] constexpr T& operator[](size_t index) const noexcept {
        assert(index < m_size && "Span index out of bounds");
        return m_data[index];
    }

    [[nodiscard]] constexpr T* TryAccess(size_t index) const noexcept {
        if (index >= m_size) {
            return nullptr;
        }
        return m_data + index;
    }

    [[nodiscard]] constexpr bool TrySubspan(size_t offset, size_t count, Span& out) const noexcept {
        if (offset > m_size) {
            return false;
        }
        if (count > m_size - offset) {
            return false;
        }
        if (m_data == nullptr) {
            out = Span();
            return true;
        }
        out = Span(m_data + offset, count);
        return true;
    }

    [[nodiscard]] constexpr Span Subspan(size_t offset, size_t count) const noexcept {
        Span result;
        if (!TrySubspan(offset, count, result)) {
            return Span();
        }
        return result;
    }

    [[nodiscard]] constexpr Span First(size_t count) const noexcept { return Subspan(0, count); }
    [[nodiscard]] constexpr Span Last(size_t count) const noexcept {
        if (count > m_size) {
            return Span();
        }
        return Subspan(m_size - count, count);
    }

private:
    T* m_data = nullptr;
    size_t m_size = 0;
};

} // namespace nova
