#pragma once

#include <assert.h>
#include <stddef.h>
#include <string.h>
#include <type_traits>

#include "utf8.hpp"

namespace nova {

// Borrowed UTF-8 byte range (TEXT-02). Not guaranteed NUL-terminated; a
// nullptr data pointer always means an empty view. Slicing validates the start
// offset before comparing the remaining length and never offsets nullptr.
class StringView {
public:
    static constexpr size_t kNpos = static_cast<size_t>(-1);

    constexpr StringView() noexcept = default;

    constexpr StringView(const char* data, size_t byteLength) noexcept
        : m_data(data == nullptr ? nullptr : data), m_size(data == nullptr ? 0 : byteLength) {}

    constexpr StringView(const char* cString) noexcept : m_data(cString), m_size(ComputeCStringLength(cString)) {}

    [[nodiscard]] static constexpr StringView FromBytes(const char* data, size_t byteLength) noexcept {
        return StringView(data, byteLength);
    }

    [[nodiscard]] constexpr const char* Data() const noexcept { return m_data; }
    [[nodiscard]] constexpr size_t Size() const noexcept { return m_size; }
    [[nodiscard]] constexpr size_t ByteLength() const noexcept { return m_size; }
    [[nodiscard]] constexpr bool IsEmpty() const noexcept { return m_size == 0; }
    [[nodiscard]] constexpr const char* begin() const noexcept { return m_data; }
    [[nodiscard]] constexpr const char* end() const noexcept { return m_data != nullptr ? m_data + m_size : nullptr; }

    // Checked in Debug builds. Callers must ensure index < Size().
    [[nodiscard]] constexpr char operator[](size_t index) const noexcept {
        assert(m_data != nullptr && index < m_size && "StringView index out of bounds");
        return m_data[index];
    }

    [[nodiscard]] constexpr const char* TryAccess(size_t index) const noexcept {
        if (m_data == nullptr || index >= m_size) {
            return nullptr;
        }
        return m_data + index;
    }

    [[nodiscard]] constexpr bool Equals(StringView other) const noexcept {
        if (m_size != other.m_size) {
            return false;
        }
        if (m_size == 0) {
            return true;
        }
        if (m_data == nullptr || other.m_data == nullptr) {
            return false;
        }
        return BytesEqual(m_data, other.m_data, m_size);
    }

    [[nodiscard]] constexpr bool operator==(StringView other) const noexcept { return Equals(other); }
    [[nodiscard]] constexpr bool operator!=(StringView other) const noexcept { return !Equals(other); }

    [[nodiscard]] constexpr bool StartsWith(StringView prefix) const noexcept {
        if (prefix.m_size > m_size) {
            return false;
        }
        if (prefix.m_size == 0) {
            return true;
        }
        if (m_data == nullptr || prefix.m_data == nullptr) {
            return false;
        }
        return BytesEqual(m_data, prefix.m_data, prefix.m_size);
    }

    [[nodiscard]] constexpr bool EndsWith(StringView suffix) const noexcept {
        if (suffix.m_size > m_size) {
            return false;
        }
        if (suffix.m_size == 0) {
            return true;
        }
        if (m_data == nullptr || suffix.m_data == nullptr) {
            return false;
        }
        return BytesEqual(m_data + (m_size - suffix.m_size), suffix.m_data, suffix.m_size);
    }

    [[nodiscard]] constexpr bool ContainsEmbeddedNul() const noexcept {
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

    [[nodiscard]] constexpr bool TrySubstr(size_t offset, size_t count, StringView& out) const noexcept {
        if (offset > m_size) {
            return false;
        }
        if (count > m_size - offset) {
            return false;
        }
        if (m_data == nullptr) {
            if (offset != 0 || count != 0) {
                return false;
            }
            out = StringView();
            return true;
        }
        out = StringView(m_data + offset, count);
        return true;
    }

    [[nodiscard]] constexpr StringView Substr(size_t offset, size_t count) const noexcept {
        StringView result;
        if (!TrySubstr(offset, count, result)) {
            return StringView();
        }
        return result;
    }

    // Overflow-safe clamped slice: returns empty when offset >= Size(), and
    // clamps count to Size() - offset without unsigned addition wraparound.
    [[nodiscard]] constexpr StringView SubstrClamped(size_t offset, size_t count = kNpos) const noexcept {
        if (m_data == nullptr || offset >= m_size) {
            return StringView();
        }
        const size_t remaining = m_size - offset;
        const size_t clamped = count < remaining ? count : remaining;
        return StringView(m_data + offset, clamped);
    }

    [[nodiscard]] constexpr StringView First(size_t count) const noexcept { return Substr(0, count); }
    [[nodiscard]] constexpr StringView Last(size_t count) const noexcept {
        if (count > m_size) {
            return StringView();
        }
        return Substr(m_size - count, count);
    }

    [[nodiscard]] constexpr size_t Find(char needle, size_t startOffset = 0) const noexcept {
        if (m_data == nullptr || startOffset >= m_size) {
            return kNpos;
        }
        for (size_t i = startOffset; i < m_size; ++i) {
            if (m_data[i] == needle) {
                return i;
            }
        }
        return kNpos;
    }

    [[nodiscard]] constexpr size_t Find(StringView needle, size_t startOffset = 0) const noexcept {
        if (startOffset > m_size) {
            return kNpos;
        }
        if (needle.m_size == 0) {
            return startOffset;
        }
        if (m_data == nullptr || needle.m_data == nullptr || needle.m_size > m_size - startOffset) {
            return kNpos;
        }
        const size_t lastStart = m_size - needle.m_size;
        for (size_t pos = startOffset; pos <= lastStart; ++pos) {
            if (m_data[pos] == needle.m_data[0] && BytesEqual(m_data + pos, needle.m_data, needle.m_size)) {
                return pos;
            }
        }
        return kNpos;
    }

    [[nodiscard]] constexpr StringView TrimAsciiLeft() const noexcept {
        if (m_data == nullptr || m_size == 0) {
            return StringView();
        }
        size_t start = 0;
        while (start < m_size && IsAsciiWhitespace(m_data[start])) {
            ++start;
        }
        return start == m_size ? StringView() : StringView(m_data + start, m_size - start);
    }

    [[nodiscard]] constexpr StringView TrimAsciiRight() const noexcept {
        if (m_data == nullptr || m_size == 0) {
            return StringView();
        }
        size_t endPos = m_size;
        while (endPos > 0 && IsAsciiWhitespace(m_data[endPos - 1])) {
            --endPos;
        }
        return endPos == 0 ? StringView() : StringView(m_data, endPos);
    }

    [[nodiscard]] constexpr StringView TrimAscii() const noexcept {
        return TrimAsciiLeft().TrimAsciiRight();
    }

private:
    [[nodiscard]] static constexpr size_t ComputeCStringLength(const char* cString) noexcept {
        if (cString == nullptr) {
            return 0;
        }
        if (std::is_constant_evaluated()) {
            size_t len = 0;
            while (cString[len] != '\0') {
                ++len;
            }
            return len;
        }
        return strlen(cString);
    }

    [[nodiscard]] static constexpr bool BytesEqual(const char* lhs, const char* rhs, size_t count) noexcept {
        if (std::is_constant_evaluated()) {
            for (size_t i = 0; i < count; ++i) {
                if (lhs[i] != rhs[i]) {
                    return false;
                }
            }
            return true;
        }
        return memcmp(lhs, rhs, count) == 0;
    }

    [[nodiscard]] static constexpr bool IsAsciiWhitespace(char ch) noexcept {
        return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f';
    }

    const char* m_data = nullptr;
    size_t m_size = 0;
};

static_assert(std::is_trivially_copyable_v<StringView>, "StringView must remain trivially copyable");
static_assert(std::is_trivially_destructible_v<StringView>, "StringView must remain trivially destructible");
static_assert(std::is_standard_layout_v<StringView>, "StringView must remain standard-layout");
static_assert(sizeof(StringView) == sizeof(const char*) + sizeof(size_t), "StringView ABI size invariant");
static_assert(alignof(StringView) == alignof(size_t), "StringView ABI alignment invariant");
static_assert(StringView().IsEmpty() && StringView().Data() == nullptr && StringView().Size() == 0u,
              "Default StringView empty invariant");
static_assert(StringView(nullptr, 5u).IsEmpty() && StringView(nullptr, 5u).Data() == nullptr &&
                  StringView(nullptr, 5u).Size() == 0u,
              "Null-data non-zero-length StringView must clamp to empty");
static_assert(StringView("hello").Size() == 5u && StringView("hello").StartsWith("he") &&
                  StringView("hello").EndsWith("lo") && StringView("hello").Substr(1u, 3u) == StringView("ell") &&
                  StringView("hello").Substr(3u, 3u).IsEmpty() &&
                  StringView("hello").SubstrClamped(3u, StringView::kNpos) == StringView("lo") &&
                  StringView("hello").SubstrClamped(StringView::kNpos, 1u).IsEmpty() &&
                  StringView("hello").Find("ll") == 2u &&
                  StringView("hello").Find("ll", StringView::kNpos) == StringView::kNpos &&
                  StringView("  \t hi \r\n ").TrimAscii() == StringView("hi"),
              "StringView constexpr slice/find/trim invariant");

} // namespace nova
