#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

namespace nova {

// UTF-8 validation and code-point conversion (TEXT-01). Validation reports the
// starting byte offset of the first ill-formed sequence, including truncated
// sequences.

enum class Utf8Error : uint8_t {
    Ok = 0,
    InvalidLeadByte,
    InvalidContinuation,
    TruncatedSequence,
    OverlongEncoding,
    SurrogateCodePoint,
    CodePointOutOfRange,
};

struct Utf8Decoded {
    uint32_t codePoint = 0;
    uint32_t byteLength = 0;
    Utf8Error error = Utf8Error::Ok;
};

struct Utf8Validation {
    Utf8Error error = Utf8Error::Ok;
    size_t errorOffset = 0;
    size_t codePointCount = 0;
    size_t byteCount = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return error == Utf8Error::Ok; }
};

[[nodiscard]] constexpr bool IsUtf8Continuation(uint8_t byte) noexcept {
    return (byte & 0xC0u) == 0x80u;
}

[[nodiscard]] constexpr bool IsValidUnicodeScalar(uint32_t codePoint) noexcept {
    return codePoint <= 0x10FFFFu && (codePoint < 0xD800u || codePoint > 0xDFFFu);
}

// Returns the UTF-8 byte length required to encode codePoint, or 0 for invalid
// scalar values (UTF-16 surrogates U+D800..U+DFFF and values above U+10FFFF).
[[nodiscard]] constexpr uint32_t Utf8EncodedLength(uint32_t codePoint) noexcept {
    if (codePoint <= 0x7Fu) {
        return 1u;
    }
    if (codePoint <= 0x7FFu) {
        return 2u;
    }
    if (codePoint >= 0xD800u && codePoint <= 0xDFFFu) {
        return 0u;
    }
    if (codePoint <= 0xFFFFu) {
        return 3u;
    }
    if (codePoint <= 0x10FFFFu) {
        return 4u;
    }
    return 0u;
}

// Returns the expected sequence length for a lead byte, or 0 when invalid.
[[nodiscard]] constexpr uint32_t Utf8SequenceLength(uint8_t lead) noexcept {
    if (lead < 0x80u) {
        return 1;
    }
    if (lead >= 0xC2u && lead <= 0xDFu) {
        return 2;
    }
    if (lead >= 0xE0u && lead <= 0xEFu) {
        return 3;
    }
    if (lead >= 0xF0u && lead <= 0xF4u) {
        return 4;
    }
    return 0;
}

[[nodiscard]] constexpr Utf8Decoded DecodeUtf8(const uint8_t* data, size_t size, size_t offset) noexcept {
    Utf8Decoded decoded;
    if (offset >= size) {
        decoded.error = Utf8Error::TruncatedSequence;
        return decoded;
    }
    if (data == nullptr) {
        decoded.error = Utf8Error::InvalidLeadByte;
        return decoded;
    }
    const uint8_t lead = data[offset];
    if (lead < 0x80u) {
        decoded.codePoint = lead;
        decoded.byteLength = 1;
        return decoded;
    }
    if (lead == 0xC0u || lead == 0xC1u) {
        decoded.error = Utf8Error::OverlongEncoding;
        return decoded;
    }
    const uint32_t length = Utf8SequenceLength(lead);
    if (length == 0) {
        decoded.error = Utf8Error::InvalidLeadByte;
        return decoded;
    }
    const size_t available = size - offset;
    const uint32_t checkCount =
        available < static_cast<size_t>(length) ? static_cast<uint32_t>(available) : length;
    uint32_t codePoint = 0;
    if (length == 2) {
        codePoint = lead & 0x1Fu;
    } else if (length == 3) {
        codePoint = lead & 0x0Fu;
    } else {
        codePoint = lead & 0x07u;
    }
    // Validate all present continuation bytes (including Unicode Table 3-7
    // second-byte restrictions) before reporting truncation, so ill-formed
    // prefixes never masquerade as valid truncated sequences.
    for (uint32_t i = 1; i < checkCount; ++i) {
        const uint8_t continuation = data[offset + i];
        if (!IsUtf8Continuation(continuation)) {
            decoded.error = Utf8Error::InvalidContinuation;
            return decoded;
        }
        if (i == 1u) {
            if (lead == 0xE0u && continuation < 0xA0u) {
                decoded.error = Utf8Error::OverlongEncoding;
                return decoded;
            }
            if (lead == 0xEDu && continuation >= 0xA0u) {
                decoded.error = Utf8Error::SurrogateCodePoint;
                return decoded;
            }
            if (lead == 0xF0u && continuation < 0x90u) {
                decoded.error = Utf8Error::OverlongEncoding;
                return decoded;
            }
            if (lead == 0xF4u && continuation >= 0x90u) {
                decoded.error = Utf8Error::CodePointOutOfRange;
                return decoded;
            }
        }
        codePoint = (codePoint << 6) | (continuation & 0x3Fu);
    }
    if (available < static_cast<size_t>(length)) {
        decoded.error = Utf8Error::TruncatedSequence;
        return decoded;
    }
    uint32_t minimum = 0;
    if (length == 2) {
        minimum = 0x80u;
    } else if (length == 3) {
        minimum = 0x800u;
    } else if (length == 4) {
        minimum = 0x10000u;
    }
    if (codePoint < minimum) {
        decoded.error = Utf8Error::OverlongEncoding;
        return decoded;
    }
    if (codePoint >= 0xD800u && codePoint <= 0xDFFFu) {
        decoded.error = Utf8Error::SurrogateCodePoint;
        return decoded;
    }
    if (codePoint > 0x10FFFFu) {
        decoded.error = Utf8Error::CodePointOutOfRange;
        return decoded;
    }
    decoded.codePoint = codePoint;
    decoded.byteLength = length;
    return decoded;
}

[[nodiscard]] constexpr Utf8Validation ValidateUtf8(const uint8_t* data, size_t size) noexcept {
    Utf8Validation validation;
    validation.byteCount = size;
    if (size != 0 && data == nullptr) {
        validation.error = Utf8Error::InvalidLeadByte;
        validation.errorOffset = 0;
        return validation;
    }
    size_t offset = 0;
    while (offset < size) {
        const Utf8Decoded decoded = DecodeUtf8(data, size, offset);
        if (decoded.error != Utf8Error::Ok) {
            validation.error = decoded.error;
            validation.errorOffset = offset;
            return validation;
        }
        offset += decoded.byteLength;
        ++validation.codePointCount;
    }
    return validation;
}

[[nodiscard]] inline Utf8Validation ValidateUtf8(const char* data, size_t size) noexcept {
    return ValidateUtf8(reinterpret_cast<const uint8_t*>(data), size);
}

// Bounds-checked UTF-8 encoder. Returns 0 without writing to out when out is
// null, codePoint is not a valid Unicode scalar value, or outCapacity is
// smaller than the required byte length (1..4).
[[nodiscard]] constexpr uint32_t EncodeUtf8(uint32_t codePoint, uint8_t* out, size_t outCapacity) noexcept {
    if (out == nullptr) {
        return 0u;
    }
    const uint32_t needed = Utf8EncodedLength(codePoint);
    if (needed == 0u || static_cast<size_t>(needed) > outCapacity) {
        return 0u;
    }
    if (needed == 1u) {
        out[0] = static_cast<uint8_t>(codePoint);
        return 1u;
    }
    if (needed == 2u) {
        out[0] = static_cast<uint8_t>(0xC0u | (codePoint >> 6));
        out[1] = static_cast<uint8_t>(0x80u | (codePoint & 0x3Fu));
        return 2u;
    }
    if (needed == 3u) {
        out[0] = static_cast<uint8_t>(0xE0u | (codePoint >> 12));
        out[1] = static_cast<uint8_t>(0x80u | ((codePoint >> 6) & 0x3Fu));
        out[2] = static_cast<uint8_t>(0x80u | (codePoint & 0x3Fu));
        return 3u;
    }
    out[0] = static_cast<uint8_t>(0xF0u | (codePoint >> 18));
    out[1] = static_cast<uint8_t>(0x80u | ((codePoint >> 12) & 0x3Fu));
    out[2] = static_cast<uint8_t>(0x80u | ((codePoint >> 6) & 0x3Fu));
    out[3] = static_cast<uint8_t>(0x80u | (codePoint & 0x3Fu));
    return 4u;
}

// Encodes a code point into out[0..3]. Returns 0 for invalid code points
// (surrogates and values above U+10FFFF); out is not modified on failure.
[[nodiscard]] constexpr uint32_t EncodeUtf8(uint32_t codePoint, uint8_t out[4]) noexcept {
    return EncodeUtf8(codePoint, out, 4u);
}

static_assert(sizeof(Utf8Error) == 1u, "Utf8Error enum ABI width invariant");
static_assert(std::is_trivially_copyable_v<Utf8Decoded> && std::is_standard_layout_v<Utf8Decoded>,
              "Utf8Decoded ABI layout invariant");
static_assert(std::is_trivially_copyable_v<Utf8Validation> && std::is_standard_layout_v<Utf8Validation>,
              "Utf8Validation ABI layout invariant");
static_assert(Utf8SequenceLength(0x00u) == 1u && Utf8SequenceLength(0x7Fu) == 1u &&
                  Utf8SequenceLength(0x80u) == 0u && Utf8SequenceLength(0xC0u) == 0u &&
                  Utf8SequenceLength(0xC1u) == 0u && Utf8SequenceLength(0xC2u) == 2u &&
                  Utf8SequenceLength(0xDFu) == 2u && Utf8SequenceLength(0xE0u) == 3u &&
                  Utf8SequenceLength(0xEFu) == 3u && Utf8SequenceLength(0xF0u) == 4u &&
                  Utf8SequenceLength(0xF4u) == 4u && Utf8SequenceLength(0xF5u) == 0u &&
                  Utf8SequenceLength(0xFFu) == 0u,
              "UTF-8 lead byte sequence length table invariant");
static_assert(IsValidUnicodeScalar(0x0u) && IsValidUnicodeScalar(0xD7FFu) && !IsValidUnicodeScalar(0xD800u) &&
                  !IsValidUnicodeScalar(0xDFFFu) && IsValidUnicodeScalar(0xE000u) && IsValidUnicodeScalar(0x10FFFFu) &&
                  !IsValidUnicodeScalar(0x110000u),
              "Unicode scalar value boundary invariant");
static_assert(Utf8EncodedLength(0x0u) == 1u && Utf8EncodedLength(0x7Fu) == 1u && Utf8EncodedLength(0x80u) == 2u &&
                  Utf8EncodedLength(0x7FFu) == 2u && Utf8EncodedLength(0x800u) == 3u &&
                  Utf8EncodedLength(0xD7FFu) == 3u && Utf8EncodedLength(0xD800u) == 0u &&
                  Utf8EncodedLength(0xDFFFu) == 0u && Utf8EncodedLength(0xE000u) == 3u &&
                  Utf8EncodedLength(0xFFFFu) == 3u && Utf8EncodedLength(0x10000u) == 4u &&
                  Utf8EncodedLength(0x10FFFFu) == 4u && Utf8EncodedLength(0x110000u) == 0u,
              "UTF-8 encoded length boundary invariant");
static_assert(ValidateUtf8(static_cast<const uint8_t*>(nullptr), 0u).IsValid() &&
                  !ValidateUtf8(static_cast<const uint8_t*>(nullptr), 1u).IsValid(),
              "UTF-8 null slice validation invariant");

} // namespace nova
