#include "catalog.hpp"

#include "text/utf8.hpp"

namespace nova::resources::detail {
namespace {

int HexDigit(uint8_t c) noexcept {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return -1;
}

// The builder writes UTF-8 directly. Only C0 characters without a short
// escape use lowercase hexadecimal, including the escaped zero byte.
bool Escape(Cursor& next) noexcept {
    if (next.pos == next.size) {
        return false;
    }
    const uint8_t c = next.data[next.pos++];
    if (c != 'u') {
        return c == '"' || c == '\\' || c == 'b' || c == 't' || c == 'n' || c == 'f' || c == 'r';
    }
    if (next.size - next.pos < 4 || !next.Match("00")) {
        return false;
    }
    const int high = HexDigit(next.data[next.pos++]);
    const int low = HexDigit(next.data[next.pos++]);
    if (high < 0 || high > 1 || low < 0) {
        return false;
    }
    const int code = high * 16 + low;
    return code < 8 || code == 11 || code >= 14;
}

// Parse against a private cursor. Each caller checks its own terminator
// before publishing either the value or the new position.
bool Digits(Cursor& next, uint64_t& value) noexcept {
    if (!next.data || next.pos >= next.size) {
        return false;
    }
    const uint32_t start = next.pos;
    value = 0;
    while (next.pos < next.size) {
        const uint8_t c = next.data[next.pos];
        if (c < '0' || c > '9') {
            break;
        }
        const uint64_t digit = c - '0';
        if ((next.pos != start && value == 0) || value > (UINT64_MAX - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
        ++next.pos;
    }
    return next.pos != start;
}

} // namespace

bool Cursor::Take(char c) noexcept {
    if (!data || pos >= size || data[pos] != static_cast<uint8_t>(c)) {
        return false;
    }
    ++pos;
    return true;
}

bool Cursor::Match(const char* literal) noexcept {
    if (!literal || !data || pos > size) {
        return false;
    }
    uint32_t end = pos;
    while (*literal) {
        if (end == size || data[end] != static_cast<uint8_t>(*literal)) {
            return false;
        }
        ++end;
        ++literal;
    }
    pos = end;
    return true;
}

bool Cursor::Field(const char* name) noexcept {
    Cursor next = *this;
    if (!next.Take('"') || !next.Match(name) || !next.Match("\":")) {
        return false;
    }
    pos = next.pos;
    return true;
}

bool Cursor::String(Text& text) noexcept {
    Cursor next = *this;
    if (!next.Take('"')) {
        return false;
    }
    const uint32_t start = next.pos;
    while (next.pos < size) {
        const uint8_t c = data[next.pos];
        if (c == '"') {
            text = {data + start, next.pos - start};
            pos = next.pos + 1;
            return true;
        }
        if (c < 0x20) {
            return false;
        }
        if (c >= 0x80) {
            const Utf8Decoded decoded = DecodeUtf8(data, size, next.pos);
            if (decoded.error != Utf8Error::Ok) {
                return false;
            }
            next.pos += decoded.byteLength;
        } else {
            ++next.pos;
            if (c == '\\' && !Escape(next)) {
                return false;
            }
        }
    }
    return false;
}

bool Cursor::Number(uint64_t& value) noexcept {
    Cursor next = *this;
    uint64_t parsed = 0;
    if (!Digits(next, parsed)) {
        return false;
    }
    if (next.pos < size && data[next.pos] != ',' && data[next.pos] != ']' && data[next.pos] != '}') {
        return false;
    }
    value = parsed;
    pos = next.pos;
    return true;
}

bool Cursor::Number32(uint32_t& value) noexcept {
    Cursor next = *this;
    uint64_t parsed = 0;
    if (!next.Number(parsed) || parsed > UINT32_MAX) {
        return false;
    }
    value = static_cast<uint32_t>(parsed);
    pos = next.pos;
    return true;
}

bool Cursor::Id(uint64_t& value) noexcept {
    Cursor next = *this;
    uint64_t parsed = 0;
    if (!next.Take('"') || !Digits(next, parsed) || !next.Take('"')) {
        return false;
    }
    value = parsed;
    pos = next.pos;
    return true;
}

bool Cursor::Guid(uint64_t& value) noexcept {
    Cursor next = *this;
    if (!next.Take('"') || size - next.pos < 17) {
        return false;
    }
    uint64_t parsed = 0;
    for (uint32_t i = 0; i < 16; ++i) {
        const int digit = HexDigit(data[next.pos++]);
        if (digit < 0) {
            return false;
        }
        parsed = parsed * 16 + static_cast<uint64_t>(digit);
    }
    if (!parsed || !next.Take('"')) {
        return false;
    }
    value = parsed;
    pos = next.pos;
    return true;
}

bool Cursor::Hash(Digest& value) noexcept {
    Cursor next = *this;
    if (!next.Take('"') || size - next.pos < 65 || data[next.pos + 64] != '"' ||
        !ParseDigest({data + next.pos, 64}, value)) {
        return false;
    }
    pos = next.pos + 65;
    return true;
}

bool Equal(Text text, const char* literal) noexcept {
    if (!literal || (!text.data && text.size)) {
        return false;
    }
    for (uint32_t i = 0; i < text.size; ++i) {
        if (!literal[i] || text.data[i] != static_cast<uint8_t>(literal[i])) {
            return false;
        }
    }
    return !literal[text.size];
}

int Compare(Text a, Text b) noexcept {
    for (uint32_t i = 0; i < a.size && i < b.size; ++i) {
        if (a.data[i] != b.data[i]) {
            return a.data[i] < b.data[i] ? -1 : 1;
        }
    }
    if (a.size == b.size) {
        return 0;
    }
    return a.size < b.size ? -1 : 1;
}

bool IsKey(Text text) noexcept {
    if (!text.data) {
        return false;
    }
    bool qualified = false;
    bool segment = false;
    for (uint32_t i = 0; i < text.size; ++i) {
        const uint8_t c = text.data[i];
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
            segment = true;
        } else if (segment && c == (qualified ? '/' : ':')) {
            qualified = true;
            segment = false;
        } else {
            return false;
        }
    }
    return qualified && segment;
}

bool ParseDecimal(Text text, uint64_t& value) noexcept {
    Cursor next{text.data, text.size};
    uint64_t parsed = 0;
    if (!Digits(next, parsed) || next.pos != text.size) {
        return false;
    }
    value = parsed;
    return true;
}

bool ParseDigest(Text text, Digest& value) noexcept {
    if (!text.data || text.size != 64) {
        return false;
    }
    Digest parsed{};
    for (uint32_t i = 0; i < 32; ++i) {
        const int high = HexDigit(text.data[2 * i]);
        const int low = HexDigit(text.data[2 * i + 1]);
        if (high < 0 || low < 0) {
            return false;
        }
        parsed.bytes[i] = static_cast<uint8_t>(high * 16 + low);
    }
    value = parsed;
    return true;
}

} // namespace nova::resources::detail
