#pragma once

#include <stddef.h>
#include <stdint.h>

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

[[nodiscard]] inline Utf8Decoded DecodeUtf8(const uint8_t* data, size_t size, size_t offset) noexcept {
    Utf8Decoded decoded;
    if (data == nullptr || offset >= size) {
        decoded.error = Utf8Error::TruncatedSequence;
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
    if (static_cast<size_t>(length) > size - offset) {
        decoded.error = Utf8Error::TruncatedSequence;
        return decoded;
    }
    uint32_t codePoint = 0;
    if (length == 2) {
        codePoint = lead & 0x1Fu;
    } else if (length == 3) {
        codePoint = lead & 0x0Fu;
    } else {
        codePoint = lead & 0x07u;
    }
    for (uint32_t i = 1; i < length; ++i) {
        const uint8_t continuation = data[offset + i];
        if (!IsUtf8Continuation(continuation)) {
            decoded.error = Utf8Error::InvalidContinuation;
            return decoded;
        }
        codePoint = (codePoint << 6) | (continuation & 0x3Fu);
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

[[nodiscard]] inline Utf8Validation ValidateUtf8(const uint8_t* data, size_t size) noexcept {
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

// Encodes a code point into out[0..3]. Returns 0 for invalid code points
// (surrogates and values above U+10FFFF); out is not modified on failure.
[[nodiscard]] inline uint32_t EncodeUtf8(uint32_t codePoint, uint8_t out[4]) noexcept {
    if (out == nullptr) {
        return 0;
    }
    if (codePoint <= 0x7Fu) {
        out[0] = static_cast<uint8_t>(codePoint);
        return 1;
    }
    if (codePoint >= 0xD800u && codePoint <= 0xDFFFu) {
        return 0;
    }
    if (codePoint <= 0x7FFu) {
        out[0] = static_cast<uint8_t>(0xC0u | (codePoint >> 6));
        out[1] = static_cast<uint8_t>(0x80u | (codePoint & 0x3Fu));
        return 2;
    }
    if (codePoint <= 0xFFFFu) {
        out[0] = static_cast<uint8_t>(0xE0u | (codePoint >> 12));
        out[1] = static_cast<uint8_t>(0x80u | ((codePoint >> 6) & 0x3Fu));
        out[2] = static_cast<uint8_t>(0x80u | (codePoint & 0x3Fu));
        return 3;
    }
    if (codePoint <= 0x10FFFFu) {
        out[0] = static_cast<uint8_t>(0xF0u | (codePoint >> 18));
        out[1] = static_cast<uint8_t>(0x80u | ((codePoint >> 12) & 0x3Fu));
        out[2] = static_cast<uint8_t>(0x80u | ((codePoint >> 6) & 0x3Fu));
        out[3] = static_cast<uint8_t>(0x80u | (codePoint & 0x3Fu));
        return 4;
    }
    return 0;
}

} // namespace nova
