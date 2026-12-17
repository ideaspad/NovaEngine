#pragma once

#include <stddef.h>
#include <string.h>

#include "utf8.hpp"

namespace nova {

// Borrowed UTF-8 byte range (TEXT-02). Not guaranteed NUL-terminated; a
// nullptr data pointer always means an empty view. Slicing validates the start
// offset before comparing the remaining length and never offsets nullptr.
class StringView {
public:
    constexpr StringView() noexcept = default;

    constexpr StringView(const char* data, size_t byteLength) noexcept
        : m_data(data == nullptr ? nullptr : data), m_size(data == nullptr ? 0 : byteLength) {}

    StringView(const char* cString) noexcept : m_data(cString), m_size(cString == nullptr ? 0 : strlen(cString)) {}

    [[nodiscard]] static constexpr StringView FromBytes(const char* data, size_t byteLength) noexcept {
        return StringView(data, byteLength);
    }

    [[nodiscard]] constexpr const char* Data() const noexcept { return m_data; }
    [[nodiscard]] constexpr size_t Size() const noexcept { return m_size; }
    [[nodiscard]] constexpr size_t ByteLength() const noexcept { return m_size; }
    [[nodiscard]] constexpr bool IsEmpty() const noexcept { return m_size == 0; }

    // Unchecked indexing. Callers must ensure index < Size().
    [[nodiscard]] constexpr char operator[](size_t index) const noexcept { return m_data[index]; }

    [[nodiscard]] bool Equals(StringView other) const noexcept {
        if (m_size != other.m_size) {
            return false;
        }
        if (m_size == 0) {
            return true;
        }
        if (m_data == nullptr || other.m_data == nullptr) {
            return false;
        }
        return memcmp(m_data, other.m_data, m_size) == 0;
    }

    [[nodiscard]] bool operator==(StringView other) const noexcept { return Equals(other); }
    [[nodiscard]] bool operator!=(StringView other) const noexcept { return !Equals(other); }

    [[nodiscard]] bool StartsWith(StringView prefix) const noexcept {
        if (prefix.m_size > m_size) {
            return false;
        }
        if (prefix.m_size == 0) {
            return true;
        }
        return memcmp(m_data, prefix.m_data, prefix.m_size) == 0;
    }

    [[nodiscard]] bool EndsWith(StringView suffix) const noexcept {
        if (suffix.m_size > m_size) {
            return false;
        }
        if (suffix.m_size == 0) {
            return true;
        }
        return memcmp(m_data + (m_size - suffix.m_size), suffix.m_data, suffix.m_size) == 0;
    }

    [[nodiscard]] bool ContainsEmbeddedNul() const noexcept {
        if (m_data == nullptr) {
            return false;
        }
        for (size_t i = 0; i < m_size; ++i) {
            if (m_data[i] == '\0') {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] Utf8Validation CheckUtf8() const noexcept { return ValidateUtf8(m_data, m_size); }

    [[nodiscard]] bool TrySubstr(size_t offset, size_t count, StringView& out) const noexcept {
        if (offset > m_size) {
            return false;
        }
        if (count > m_size - offset) {
            return false;
        }
        if (m_data == nullptr) {
            out = StringView();
            return true;
        }
        out = StringView(m_data + offset, count);
        return true;
    }

    [[nodiscard]] StringView Substr(size_t offset, size_t count) const noexcept {
        StringView result;
        if (!TrySubstr(offset, count, result)) {
            return StringView();
        }
        return result;
    }

    [[nodiscard]] StringView First(size_t count) const noexcept { return Substr(0, count); }
    [[nodiscard]] StringView Last(size_t count) const noexcept {
        if (count > m_size) {
            return StringView();
        }
        return Substr(m_size - count, count);
    }

private:
    const char* m_data = nullptr;
    size_t m_size = 0;
};

} // namespace nova
