#include "log_crash.hpp"

#include <string.h>
#if defined(_MSC_VER)
#    include <intrin.h>
#endif
#if !NOVA_DIAG_IS_SHIPPING
#    include <stdio.h>
#endif

#include "hash/hash.hpp"

namespace nova::diag {
namespace {

constexpr char ToLowerAscii(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

constexpr bool IsAlphaAscii(char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

constexpr bool IsWordChar(char c) noexcept {
    return IsAlphaAscii(c) || (c >= '0' && c <= '9') || c == '_';
}

constexpr bool IsHorizontalWhitespace(char c) noexcept {
    return c == ' ' || c == '\t';
}

constexpr bool IsWhitespace(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

constexpr bool IsValueStopChar(char c) noexcept {
    return IsWhitespace(c) || c == ',' || c == ';' || c == '&' || c == ')' || c == ']' || c == '}' || c == '"' ||
           c == '\'';
}

constexpr bool CanStartSecretValue(char c) noexcept {
    return c == '"' || c == '\'' || !IsValueStopChar(c);
}

constexpr bool IsPathStopChar(char c) noexcept {
    return IsWhitespace(c) || c == ',' || c == ';' || c == ')' || c == ']' || c == '}' || c == '"' || c == '\'';
}

constexpr bool IsAlphaNumAscii(char c) noexcept {
    return IsAlphaAscii(c) || (c >= '0' && c <= '9');
}

bool MatchPercentHex(const char* data, size_t size, size_t offset, char hi, char lo) noexcept {
    return offset + 2 < size && data[offset] == '%' && ToLowerAscii(data[offset + 1]) == ToLowerAscii(hi) &&
           ToLowerAscii(data[offset + 2]) == ToLowerAscii(lo);
}

bool IsPercentValueStop(const char* data, size_t size, size_t offset) noexcept {
    return MatchPercentHex(data, size, offset, '2', '6') || MatchPercentHex(data, size, offset, '2', '0') ||
           MatchPercentHex(data, size, offset, '0', 'a') || MatchPercentHex(data, size, offset, '0', 'd') ||
           MatchPercentHex(data, size, offset, '2', '2') || MatchPercentHex(data, size, offset, '2', '7') ||
           MatchPercentHex(data, size, offset, '3', 'b') || MatchPercentHex(data, size, offset, '2', 'c');
}

bool HasWordBoundaryBefore(const char* data, size_t size, size_t offset) noexcept {
    if (offset == 0 || !IsWordChar(data[offset - 1])) {
        return true;
    }
    if (offset >= 3) {
        const size_t p = offset - 3;
        return MatchPercentHex(data, size, p, '3', 'f') || MatchPercentHex(data, size, p, '2', '6') ||
               MatchPercentHex(data, size, p, '2', '0') || MatchPercentHex(data, size, p, '3', 'b') ||
               MatchPercentHex(data, size, p, '2', '2') || MatchPercentHex(data, size, p, '2', '7') ||
               MatchPercentHex(data, size, p, '2', 'c') || MatchPercentHex(data, size, p, '0', 'a') ||
               MatchPercentHex(data, size, p, '0', 'd') || MatchPercentHex(data, size, p, '3', 'd') ||
               MatchPercentHex(data, size, p, '3', 'a');
    }
    return false;
}

bool MatchAsciiICase(const char* data, size_t size, size_t offset, const char* literal) noexcept {
    const size_t litLen = strlen(literal);
    if (offset > size || litLen > size - offset) {
        return false;
    }
    for (size_t i = 0; i < litLen; ++i) {
        if (ToLowerAscii(data[offset + i]) != ToLowerAscii(literal[i])) {
            return false;
        }
    }
    return true;
}

bool EqualsAsciiICase(StringView view, const char* literal) noexcept {
    const size_t litLen = strlen(literal);
    if (view.Size() != litLen) {
        return false;
    }
    for (size_t i = 0; i < litLen; ++i) {
        if (ToLowerAscii(view[i]) != ToLowerAscii(literal[i])) {
            return false;
        }
    }
    return true;
}

struct Writer {
    char* buf = nullptr;
    size_t cap = 0;
    size_t pos = 0;

    void PutChar(char c) noexcept {
        if (buf != nullptr && cap > 1 && pos < cap - 1) {
            buf[pos] = c;
            ++pos;
        }
    }

    void PutBytes(const char* data, size_t len) noexcept {
        if (data == nullptr || len == 0 || buf == nullptr || cap <= 1) {
            return;
        }
        const size_t avail = (cap - 1) - pos;
        const size_t n = len < avail ? len : avail;
        if (n > 0) {
            memcpy(buf + pos, data, n);
            pos += n;
        }
    }

    void PutCStr(const char* s) noexcept {
        if (s != nullptr) {
            PutBytes(s, strlen(s));
        }
    }

    void PutView(StringView v) noexcept { PutBytes(v.Data(), v.Size()); }

    void PutSanitizedView(StringView v) noexcept {
        if (v.Data() == nullptr || v.IsEmpty()) {
            return;
        }
        for (size_t i = 0; i < v.Size(); ++i) {
            const char c = v[i];
            PutChar((c == '\0' || c == '\r' || c == '\n') ? ' ' : c);
        }
    }

    void PutU64(uint64_t v) noexcept {
        char digits[24];
        size_t count = 0;
        if (v == 0) {
            digits[count++] = '0';
        } else {
            while (v > 0 && count < sizeof(digits)) {
                digits[count++] = static_cast<char>('0' + (v % 10u));
                v /= 10u;
            }
        }
        while (count > 0) {
            PutChar(digits[--count]);
        }
    }

    void PutI32(int32_t v) noexcept {
        if (v < 0) {
            PutChar('-');
            const uint64_t mag = static_cast<uint64_t>(-(static_cast<int64_t>(v)));
            PutU64(mag);
        } else {
            PutU64(static_cast<uint64_t>(v));
        }
    }

    void Finish() noexcept {
        if (buf != nullptr && cap > 0) {
            buf[pos] = '\0';
        }
    }
};

enum class SecretCategory : uint8_t {
    None = 0,
    Token,
    Password,
    Payment,
    Chat,
    Path,
    SensitiveField,
};

struct KeyPattern {
    const char* key = nullptr;
    SecretCategory category = SecretCategory::None;
    bool supportsAuthSchemes = false;
    bool isCookieHeader = false;
};

constexpr KeyPattern kKeyPatterns[] = {
        {"proxy-authorization", SecretCategory::Token, true, false},
        {"proxy_authorization", SecretCategory::Token, true, false},
        {"authorization", SecretCategory::Token, true, false},
        {"access_token", SecretCategory::Token, false, false},
        {"access-token", SecretCategory::Token, false, false},
        {"accesstoken", SecretCategory::Token, false, false},
        {"refresh_token", SecretCategory::Token, false, false},
        {"refresh-token", SecretCategory::Token, false, false},
        {"refreshtoken", SecretCategory::Token, false, false},
        {"auth_token", SecretCategory::Token, false, false},
        {"auth-token", SecretCategory::Token, false, false},
        {"authtoken", SecretCategory::Token, false, false},
        {"session_token", SecretCategory::Token, false, false},
        {"session-token", SecretCategory::Token, false, false},
        {"sessiontoken", SecretCategory::Token, false, false},
        {"id_token", SecretCategory::Token, false, false},
        {"id-token", SecretCategory::Token, false, false},
        {"idtoken", SecretCategory::Token, false, false},
        {"csrf_token", SecretCategory::Token, false, false},
        {"csrf-token", SecretCategory::Token, false, false},
        {"x-api-key", SecretCategory::Token, false, false},
        {"x_api_key", SecretCategory::Token, false, false},
        {"x-auth-token", SecretCategory::Token, false, false},
        {"x_auth_token", SecretCategory::Token, false, false},
        {"x-access-token", SecretCategory::Token, false, false},
        {"x_access_token", SecretCategory::Token, false, false},
        {"api_key", SecretCategory::Token, false, false},
        {"api-key", SecretCategory::Token, false, false},
        {"apikey", SecretCategory::Token, false, false},
        {"session_key", SecretCategory::Token, false, false},
        {"session-key", SecretCategory::Token, false, false},
        {"sessionkey", SecretCategory::Token, false, false},
        {"session_id", SecretCategory::Token, false, false},
        {"session-id", SecretCategory::Token, false, false},
        {"sessionid", SecretCategory::Token, false, false},
        {"set-cookie", SecretCategory::Token, false, true},
        {"set_cookie", SecretCategory::Token, false, true},
        {"cookie", SecretCategory::Token, false, true},
        {"bearer", SecretCategory::Token, false, false},
        {"token", SecretCategory::Token, false, false},
        {"jwt", SecretCategory::Token, false, false},
        {"auth", SecretCategory::Token, true, false},
        {"private_key", SecretCategory::Password, false, false},
        {"private-key", SecretCategory::Password, false, false},
        {"privatekey", SecretCategory::Password, false, false},
        {"signing_key", SecretCategory::Password, false, false},
        {"signing-key", SecretCategory::Password, false, false},
        {"signingkey", SecretCategory::Password, false, false},
        {"signing_seed", SecretCategory::Password, false, false},
        {"signing-seed", SecretCategory::Password, false, false},
        {"signingseed", SecretCategory::Password, false, false},
        {"secret_key", SecretCategory::Password, false, false},
        {"secret-key", SecretCategory::Password, false, false},
        {"secretkey", SecretCategory::Password, false, false},
        {"client_secret", SecretCategory::Password, false, false},
        {"client-secret", SecretCategory::Password, false, false},
        {"clientsecret", SecretCategory::Password, false, false},
        {"app_secret", SecretCategory::Password, false, false},
        {"app-secret", SecretCategory::Password, false, false},
        {"appsecret", SecretCategory::Password, false, false},
        {"passphrase", SecretCategory::Password, false, false},
        {"password", SecretCategory::Password, false, false},
        {"passwd", SecretCategory::Password, false, false},
        {"pwd", SecretCategory::Password, false, false},
        {"secret", SecretCategory::Password, false, false},
        {"card_number", SecretCategory::Payment, false, false},
        {"card-number", SecretCategory::Payment, false, false},
        {"cardnumber", SecretCategory::Payment, false, false},
        {"payment", SecretCategory::Payment, false, false},
        {"card", SecretCategory::Payment, false, false},
        {"cvv", SecretCategory::Payment, false, false},
        {"cvc", SecretCategory::Payment, false, false},
        {"pan", SecretCategory::Payment, false, false},
        {"iban", SecretCategory::Payment, false, false},
        {"player_payload", SecretCategory::Chat, false, false},
        {"player-payload", SecretCategory::Chat, false, false},
        {"user_payload", SecretCategory::Chat, false, false},
        {"user-payload", SecretCategory::Chat, false, false},
        {"userpayload", SecretCategory::Chat, false, false},
        {"raw_payload", SecretCategory::Chat, false, false},
        {"player_chat", SecretCategory::Chat, false, false},
        {"chat_payload", SecretCategory::Chat, false, false},
        {"chat_message", SecretCategory::Chat, false, false},
        {"chat-message", SecretCategory::Chat, false, false},
        {"chat_msg", SecretCategory::Chat, false, false},
        {"chat_text", SecretCategory::Chat, false, false},
        {"chat", SecretCategory::Chat, false, false},
        {"local_path", SecretCategory::Path, false, false},
        {"user_path", SecretCategory::Path, false, false},
        {"home_path", SecretCategory::Path, false, false},
        {"openid", SecretCategory::SensitiveField, false, false},
        {"unionid", SecretCategory::SensitiveField, false, false},
        {"email", SecretCategory::SensitiveField, false, false},
        {"phone", SecretCategory::SensitiveField, false, false},
        {"mobile", SecretCategory::SensitiveField, false, false},
};

constexpr const char* kAuthSchemes[] = {
        "bearer", "basic", "token", "digest", "apikey", "api-key", "oauth", "negotiate", "ntlm", "aws4-hmac-sha256",
};

void IncrementStat(RedactionStats* stats, SecretCategory cat) noexcept {
    if (stats == nullptr) {
        return;
    }
    switch (cat) {
        case SecretCategory::Token:
            ++stats->tokensRedacted;
            break;
        case SecretCategory::Password:
            ++stats->passwordsRedacted;
            break;
        case SecretCategory::Payment:
            ++stats->paymentsRedacted;
            break;
        case SecretCategory::Chat:
            ++stats->chatsRedacted;
            break;
        case SecretCategory::Path:
            ++stats->pathsRedacted;
            break;
        case SecretCategory::SensitiveField:
            ++stats->sensitiveFieldsRedacted;
            break;
        case SecretCategory::None:
            break;
    }
}

size_t ConsumeSecretValue(const char* data, size_t size, size_t start, bool stopAtPercentDelim = false) noexcept {
    size_t i = start;
    // Escaped JSON string value: \"...\"
    if (i + 1 < size && data[i] == '\\' && data[i + 1] == '"') {
        i += 2;
        while (i < size) {
            if (data[i] == '\\' && i + 1 < size) {
                if (data[i + 1] == '"') {
                    return i + 2;
                }
                i += 2;
            } else {
                ++i;
            }
        }
        return i;
    }
    if (i < size && (data[i] == '"' || data[i] == '\'')) {
        const char quote = data[i];
        ++i;
        while (i < size && data[i] != quote) {
            if (data[i] == '\\' && i + 1 < size) {
                i += 2;
            } else {
                ++i;
            }
        }
        if (i < size && data[i] == quote) {
            ++i;
        }
        return i;
    }
    while (i < size && !IsValueStopChar(data[i])) {
        if (stopAtPercentDelim && IsPercentValueStop(data, size, i)) {
            break;
        }
        ++i;
    }
    return i;
}

bool TryMatchPemBlock(const char* data, size_t size, size_t pos, size_t& outEnd) noexcept {
    if (!MatchAsciiICase(data, size, pos, "-----begin ")) {
        return false;
    }
    // Find closing "-----" of BEGIN banner on the same line (bounded scan).
    const size_t scanLimit = (pos + 96 < size) ? (pos + 96) : size;
    size_t bannerEnd = 0;
    bool hasKeyWord = false;
    for (size_t k = pos + 11; k + 5 <= scanLimit; ++k) {
        if (data[k] == '\r' || data[k] == '\n') {
            break;
        }
        if (MatchAsciiICase(data, size, k, "key")) {
            hasKeyWord = true;
        }
        if (memcmp(data + k, "-----", 5) == 0) {
            bannerEnd = k + 5;
            break;
        }
    }
    if (bannerEnd == 0 || !hasKeyWord) {
        return false;
    }
    // Consume through matching "-----END ...-----" or to end of buffer if truncated.
    size_t cursor = bannerEnd;
    while (cursor + 9 <= size) {
        if (MatchAsciiICase(data, size, cursor, "-----end ")) {
            const size_t endLimit = (cursor + 96 < size) ? (cursor + 96) : size;
            for (size_t k = cursor + 9; k + 5 <= endLimit; ++k) {
                if (data[k] == '\r' || data[k] == '\n') {
                    break;
                }
                if (memcmp(data + k, "-----", 5) == 0) {
                    outEnd = k + 5;
                    return true;
                }
            }
        }
        ++cursor;
    }
    outEnd = size;
    return true;
}

bool SegmentHasDotExtension(const char* data, size_t segStart, size_t segEnd) noexcept {
    if (segEnd <= segStart + 2) {
        return false;
    }
    size_t dot = segEnd;
    for (size_t k = segEnd; k > segStart; --k) {
        if (data[k - 1] == '.') {
            dot = k - 1;
            break;
        }
    }
    if (dot == segEnd || dot == segStart) {
        return false;
    }
    const size_t extLen = segEnd - (dot + 1);
    if (extLen == 0 || extLen > 5) {
        return false;
    }
    for (size_t k = dot + 1; k < segEnd; ++k) {
        if (!IsAlphaNumAscii(data[k])) {
            return false;
        }
    }
    return true;
}

size_t ScanUnquotedLocalPath(const char* data, size_t size, size_t startAfterPrefix) noexcept {
    size_t end = startAfterPrefix;
    while (end < size && !IsPathStopChar(data[end])) {
        ++end;
    }
    auto lastSegmentHasDot = [&](size_t pathEnd) noexcept -> bool {
        size_t segStart = startAfterPrefix;
        for (size_t k = pathEnd; k > startAfterPrefix; --k) {
            if (data[k - 1] == '\\' || data[k - 1] == '/') {
                segStart = k;
                break;
            }
        }
        return SegmentHasDotExtension(data, segStart, pathEnd);
    };

    bool hasDot = lastSegmentHasDot(end);
    while (end < size && data[end] == ' ') {
        size_t tokStart = end;
        while (tokStart < size && data[tokStart] == ' ') {
            ++tokStart;
        }
        if (tokStart >= size || IsPathStopChar(data[tokStart])) {
            break;
        }
        // Stop before a separate root path or drive-letter path.
        if (data[tokStart] == '/' || data[tokStart] == '\\') {
            break;
        }
        if (tokStart + 2 < size && IsAlphaAscii(data[tokStart]) && data[tokStart + 1] == ':' &&
            (data[tokStart + 2] == '\\' || data[tokStart + 2] == '/')) {
            break;
        }
        if (MatchAsciiICase(data, size, tokStart, "bearer") && tokStart + 6 < size &&
            IsHorizontalWhitespace(data[tokStart + 6])) {
            break;
        }
        size_t tokEnd = tokStart;
        bool hasSep = false;
        bool hasKeyDelim = false;
        while (tokEnd < size && !IsPathStopChar(data[tokEnd])) {
            const char c = data[tokEnd];
            if (c == '=' || c == ':') {
                hasKeyDelim = true;
                break;
            }
            if (c == '\\' || c == '/') {
                hasSep = true;
            }
            ++tokEnd;
        }
        if (hasKeyDelim) {
            break;
        }
        if (hasSep) {
            end = tokEnd;
            hasDot = lastSegmentHasDot(end);
            continue;
        }
        if (!hasDot && SegmentHasDotExtension(data, tokStart, tokEnd)) {
            end = tokEnd;
            hasDot = true;
            continue;
        }
        break;
    }
    return end;
}

bool IsBase64UrlChar(char c) noexcept {
    return IsAlphaNumAscii(c) || c == '-' || c == '_';
}

bool TryMatchUrlCredentials(const char* data, size_t size, size_t pos, size_t& outAtPos) noexcept {
    if (pos + 3 >= size || data[pos] != ':' || data[pos + 1] != '/' || data[pos + 2] != '/') {
        return false;
    }
    if (pos == 0 || !IsAlphaNumAscii(data[pos - 1])) {
        return false;
    }
    size_t scan = pos + 3;
    bool sawColon = false;
    while (scan < size) {
        const char c = data[scan];
        if (c == '@') {
            if (sawColon && scan > pos + 3) {
                outAtPos = scan;
                return true;
            }
            return false;
        }
        if (c == '/' || c == '?' || c == '#' || IsWhitespace(c) || c == '"' || c == '\'' || c == ',' || c == ';') {
            return false;
        }
        if (c == ':') {
            sawColon = true;
        }
        ++scan;
    }
    return false;
}

bool TryMatchBareJwt(const char* data, size_t size, size_t pos, size_t& outEnd) noexcept {
    if (!HasWordBoundaryBefore(data, size, pos)) {
        return false;
    }
    if (pos + 3 > size || data[pos] != 'e' || data[pos + 1] != 'y' || data[pos + 2] != 'J') {
        return false;
    }
    size_t cursor = pos;
    size_t segLens[3]{};
    for (int seg = 0; seg < 3; ++seg) {
        const size_t segStart = cursor;
        while (cursor < size && IsBase64UrlChar(data[cursor])) {
            ++cursor;
        }
        segLens[seg] = cursor - segStart;
        if (segLens[seg] < 10) {
            return false;
        }
        if (seg < 2) {
            if (cursor >= size || data[cursor] != '.') {
                return false;
            }
            ++cursor;
        }
    }
    if (cursor < size && (IsBase64UrlChar(data[cursor]) || data[cursor] == '.')) {
        return false;
    }
    outEnd = cursor;
    return true;
}

size_t ConsumeCookieHeaderValue(const char* data, size_t size, size_t start) noexcept {
    size_t i = start;
    if (i < size && (data[i] == '"' || data[i] == '\'' || (i + 1 < size && data[i] == '\\' && data[i + 1] == '"'))) {
        return ConsumeSecretValue(data, size, start, false);
    }
    while (i < size && data[i] != '\r' && data[i] != '\n') {
        ++i;
    }
    return i;
}

bool TryMatchLocalPath(const char* data, size_t size, size_t pos, size_t& outEnd) noexcept {
    size_t prefixEnd = 0;
    // Windows personal path: X:\Users\..., X:/Users/..., or JSON-escaped X:\\Users\\...
    if (pos + 9 <= size && IsAlphaAscii(data[pos]) && data[pos + 1] == ':') {
        size_t sep1End = 0;
        if (pos + 3 < size && data[pos + 2] == '\\' && data[pos + 3] == '\\') {
            sep1End = pos + 4;
        } else if (data[pos + 2] == '\\' || data[pos + 2] == '/') {
            sep1End = pos + 3;
        }
        if (sep1End != 0 && MatchAsciiICase(data, size, sep1End, "users")) {
            const size_t afterUsers = sep1End + 5;
            size_t sep2End = 0;
            if (afterUsers + 1 < size && data[afterUsers] == '\\' && data[afterUsers + 1] == '\\') {
                sep2End = afterUsers + 2;
            } else if (afterUsers < size && (data[afterUsers] == '\\' || data[afterUsers] == '/')) {
                sep2End = afterUsers + 1;
            }
            if (sep2End != 0) {
                if (pos > 0 && IsWordChar(data[pos - 1])) {
                    return false;
                }
                prefixEnd = sep2End;
            }
        }
    }
    if (prefixEnd == 0 && pos + 7 <= size && MatchAsciiICase(data, size, pos, "/users/")) {
        // macOS personal path: /Users/... (also allow file:///Users/...)
        const bool isFileUri = (pos >= 7 && MatchAsciiICase(data, size, pos - 7, "file://"));
        if (!isFileUri && pos > 0 && (IsWordChar(data[pos - 1]) || data[pos - 1] == ':' || data[pos - 1] == '/')) {
            return false;
        }
        prefixEnd = pos + 7;
    } else if (prefixEnd == 0 && pos + 6 <= size && MatchAsciiICase(data, size, pos, "/home/")) {
        // Linux personal path: /home/... (also allow file:///home/...)
        const bool isFileUri = (pos >= 7 && MatchAsciiICase(data, size, pos - 7, "file://"));
        if (!isFileUri && pos > 0 && (IsWordChar(data[pos - 1]) || data[pos - 1] == ':' || data[pos - 1] == '/')) {
            return false;
        }
        prefixEnd = pos + 6;
    }
    if (prefixEnd == 0) {
        return false;
    }

    // Quoted path with spaces (e.g. "C:\Users\John Doe\save.dat").
    if (pos > 0 && (data[pos - 1] == '"' || data[pos - 1] == '\'')) {
        const char quote = data[pos - 1];
        size_t end = prefixEnd;
        while (end < size && data[end] != quote && data[end] != '\r' && data[end] != '\n') {
            if (data[end] == '\\' && end + 1 < size && data[end + 1] == quote) {
                break;
            }
            ++end;
        }
        outEnd = end;
        return true;
    }

    outEnd = ScanUnquotedLocalPath(data, size, prefixEnd);
    return true;
}

bool TryMatchAuthSchemePrefix(const char* data, size_t size, size_t valStart, bool allowAllSchemes,
                              size_t& outTokStart, bool& outPercentSpace) noexcept {
    const size_t schemeCount = allowAllSchemes ? (sizeof(kAuthSchemes) / sizeof(kAuthSchemes[0])) : 1u;
    for (size_t s = 0; s < schemeCount; ++s) {
        const char* scheme = kAuthSchemes[s];
        const size_t schemeLen = strlen(scheme);
        if (!MatchAsciiICase(data, size, valStart, scheme)) {
            continue;
        }
        const size_t afterScheme = valStart + schemeLen;
        if (afterScheme < size && IsHorizontalWhitespace(data[afterScheme])) {
            size_t tokStart = afterScheme;
            while (tokStart < size && IsHorizontalWhitespace(data[tokStart])) {
                ++tokStart;
            }
            if (tokStart < size && CanStartSecretValue(data[tokStart])) {
                outTokStart = tokStart;
                outPercentSpace = false;
                return true;
            }
        } else if (MatchPercentHex(data, size, afterScheme, '2', '0')) {
            const size_t tokStart = afterScheme + 3;
            if (tokStart < size && CanStartSecretValue(data[tokStart]) && !IsPercentValueStop(data, size, tokStart)) {
                outTokStart = tokStart;
                outPercentSpace = true;
                return true;
            }
        }
    }
    return false;
}

void CopyCStringBounded(char* dst, size_t dstCap, StringView src) noexcept {
    if (dst == nullptr || dstCap == 0) {
        return;
    }
    memset(dst, 0, dstCap);
    const size_t n = src.Size() < (dstCap - 1) ? src.Size() : (dstCap - 1);
    if (n > 0 && src.Data() != nullptr) {
        for (size_t i = 0; i < n; ++i) {
            const char c = src.Data()[i];
            dst[i] = (c == '\0' || c == '\r' || c == '\n') ? ' ' : c;
        }
    }
    dst[n] = '\0';
}

inline void CpuSpinRelax() noexcept {
#if defined(_MSC_VER)
#if defined(_M_X64) || defined(_M_IX86)
    _mm_pause();
#elif defined(_M_ARM64) || defined(_M_ARM)
    __yield();
#else
    _ReadWriteBarrier();
#endif
#elif defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(__arm__)
    asm volatile("yield" ::: "memory");
#elif defined(__GNUC__) || defined(__clang__)
    asm volatile("" ::: "memory");
#endif
}

struct SpinGuard {
    std::atomic<uint32_t>& lock;
    explicit SpinGuard(std::atomic<uint32_t>& target) noexcept : lock(target) {
        uint32_t backoff = 1u;
        for (;;) {
            if (lock.load(std::memory_order_relaxed) == 0u &&
                lock.exchange(1u, std::memory_order_acquire) == 0u) {
                return;
            }
            for (uint32_t i = 0u; i < backoff; ++i) {
                CpuSpinRelax();
            }
            if (backoff < 64u) {
                backoff <<= 1u;
            }
        }
    }
    ~SpinGuard() noexcept { lock.store(0u, std::memory_order_release); }
    SpinGuard(const SpinGuard&) = delete;
    SpinGuard& operator=(const SpinGuard&) = delete;
};

} // namespace

const char* LogLevelName(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::Trace:
            return "TRACE";
        case LogLevel::Debug:
            return "DEBUG";
        case LogLevel::Info:
            return "INFO";
        case LogLevel::Warn:
            return "WARN";
        case LogLevel::Error:
            return "ERROR";
        case LogLevel::Fatal:
            return "FATAL";
    }
    return "UNKNOWN";
}

bool IsSensitiveFieldKey(StringView key) noexcept {
    if (key.IsEmpty()) {
        return false;
    }
    for (const KeyPattern& p : kKeyPatterns) {
        if (EqualsAsciiICase(key, p.key)) {
            return true;
        }
    }
    return EqualsAsciiICase(key, "payment") || EqualsAsciiICase(key, "local_path") ||
           EqualsAsciiICase(key, "user_path") || EqualsAsciiICase(key, "home_path") ||
           EqualsAsciiICase(key, "chat_message");
}

size_t RedactText(StringView input, char* outBuf, size_t outCapacity, RedactionStats* outStats) noexcept {
    Writer w{outBuf, outCapacity, 0};
    if (input.IsEmpty() || input.Data() == nullptr) {
        w.Finish();
        return 0;
    }

    const char* data = input.Data();
    const size_t size = input.Size();
    size_t i = 0;

    while (i < size) {
        // 1. Check PEM private key blocks (-----BEGIN ... KEY----- ... -----END ...-----).
        size_t pemEnd = 0;
        if (TryMatchPemBlock(data, size, i, pemEnd)) {
            w.PutCStr("[REDACTED]");
            IncrementStat(outStats, SecretCategory::Password);
            i = pemEnd;
            continue;
        }

        // 2. Check standalone "Bearer <token>" or "Bearer%20<token>" (case-insensitive, word boundary before Bearer).
        if (HasWordBoundaryBefore(data, size, i) && MatchAsciiICase(data, size, i, "bearer")) {
            if (i + 6 < size && IsHorizontalWhitespace(data[i + 6])) {
                size_t j = i + 6;
                while (j < size && IsHorizontalWhitespace(data[j])) {
                    ++j;
                }
                if (j < size && CanStartSecretValue(data[j])) {
                    w.PutBytes(data + i, j - i);
                    w.PutCStr("[REDACTED]");
                    IncrementStat(outStats, SecretCategory::Token);
                    i = ConsumeSecretValue(data, size, j, false);
                    continue;
                }
            } else if (MatchPercentHex(data, size, i + 6, '2', '0')) {
                const size_t j = i + 9;
                if (j < size && CanStartSecretValue(data[j]) && !IsPercentValueStop(data, size, j)) {
                    w.PutBytes(data + i, j - i);
                    w.PutCStr("[REDACTED]");
                    IncrementStat(outStats, SecretCategory::Token);
                    i = ConsumeSecretValue(data, size, j, true);
                    continue;
                }
            }
        }

        // 3. Check personal local paths (C:\Users\..., C:\\Users\\..., /Users/..., /home/...), including spaces & file://.
        size_t pathEnd = 0;
        if (TryMatchLocalPath(data, size, i, pathEnd)) {
            w.PutCStr("[REDACTED]");
            IncrementStat(outStats, SecretCategory::Path);
            i = pathEnd;
            continue;
        }

        // 3b. Check URL embedded credentials (scheme://user:pass@host).
        size_t urlAtPos = 0;
        if (TryMatchUrlCredentials(data, size, i, urlAtPos)) {
            w.PutBytes(data + i, 3);
            w.PutCStr("[REDACTED]");
            IncrementStat(outStats, SecretCategory::Password);
            i = urlAtPos;
            continue;
        }

        // 3c. Check standalone bare JWT (eyJ<hdr>.<payload>.<sig>).
        size_t jwtEnd = 0;
        if (TryMatchBareJwt(data, size, i, jwtEnd)) {
            w.PutCStr("[REDACTED]");
            IncrementStat(outStats, SecretCategory::Token);
            i = jwtEnd;
            continue;
        }

        // 4. Check key=value / key: value / JSON "key": "value" / URL-encoded key%3Dvalue secret patterns.
        bool matchedKey = false;
        if (HasWordBoundaryBefore(data, size, i)) {
            for (const KeyPattern& pattern : kKeyPatterns) {
                const size_t keyLen = strlen(pattern.key);
                if (!MatchAsciiICase(data, size, i, pattern.key)) {
                    continue;
                }
                size_t cursor = i + keyLen;
                // Allow closing quote for JSON/escaped-JSON keys: "token": ... or \"token\": ...
                if (i >= 1 && (data[i - 1] == '"' || data[i - 1] == '\'')) {
                    const char quote = data[i - 1];
                    if (i >= 2 && data[i - 2] == '\\' && cursor + 1 < size && data[cursor] == '\\' &&
                        data[cursor + 1] == quote) {
                        cursor += 2;
                    } else if (cursor < size && data[cursor] == quote) {
                        ++cursor;
                    }
                }
                while (cursor < size && IsHorizontalWhitespace(data[cursor])) {
                    ++cursor;
                }

                size_t sepEnd = 0;
                bool percentEncoded = false;
                if (cursor < size && (data[cursor] == '=' || data[cursor] == ':')) {
                    sepEnd = cursor + 1;
                } else if (MatchPercentHex(data, size, cursor, '3', 'd') ||
                           MatchPercentHex(data, size, cursor, '3', 'a')) {
                    sepEnd = cursor + 3;
                    percentEncoded = true;
                } else {
                    continue;
                }

                size_t valStart = sepEnd;
                while (valStart < size && IsHorizontalWhitespace(data[valStart])) {
                    ++valStart;
                }

                // Copy key and separator verbatim, redact the value.
                w.PutBytes(data + i, valStart - i);

                size_t tokStart = 0;
                bool schemePercentSpace = false;
                if (pattern.isCookieHeader && !percentEncoded && data[cursor] == ':') {
                    w.PutCStr("[REDACTED]");
                    IncrementStat(outStats, SecretCategory::Token);
                    i = ConsumeCookieHeaderValue(data, size, valStart);
                } else if (pattern.category == SecretCategory::Token &&
                           TryMatchAuthSchemePrefix(data, size, valStart, pattern.supportsAuthSchemes, tokStart,
                                                    schemePercentSpace)) {
                    w.PutBytes(data + valStart, tokStart - valStart);
                    w.PutCStr("[REDACTED]");
                    IncrementStat(outStats, SecretCategory::Token);
                    i = ConsumeSecretValue(data, size, tokStart, percentEncoded || schemePercentSpace);
                } else {
                    w.PutCStr("[REDACTED]");
                    IncrementStat(outStats, pattern.category);
                    i = ConsumeSecretValue(data, size, valStart, percentEncoded);
                }
                matchedKey = true;
                break;
            }
        }
        if (matchedKey) {
            continue;
        }

        w.PutChar(data[i] == '\0' ? ' ' : data[i]);
        ++i;
    }

    w.Finish();
    return w.pos;
}

#if !NOVA_DIAG_IS_SHIPPING
void WebDevConsoleLogSink(void* userData, const LogRecord& record) noexcept {
    (void)userData;
#    if defined(__EMSCRIPTEN__)
    const char* line = record.serializedLine;
    const size_t len = strlen(line);
    if (len > 0u) {
        (void)fwrite(line, 1u, len, stderr);
        (void)fputc('\n', stderr);
    }
#    else
    (void)record;
#    endif
}
#endif

void StructuredLogger::Reset() noexcept {
    SpinGuard guard(m_lock);
    for (size_t i = 0; i < kRateLimitSlots; ++i) {
        m_rateSlots[i] = RateLimitEntry{};
    }
    m_rateNextEvict = 0;
    for (size_t i = 0; i < kMaxRecords; ++i) {
        m_records[i] = LogRecord{};
    }
    m_recordHead = 0;
    m_recordCount = 0;
    m_totalEmitted = 0;
    m_totalSuppressedDuplicates = 0;
    m_overwrittenRecords = 0;
    m_redactions = RedactionStats{};
}

void StructuredLogger::ConfigureRateLimit(const RateLimitConfig& config) noexcept {
    SpinGuard guard(m_lock);
    m_rateLimit = config;
    if (config.windowMs == 0 || config.maxDuplicatesPerWindow == 0) {
        for (auto& slot : m_rateSlots) {
            // Keep only counts that still need to be reported on the next matching event.
            slot.used = slot.suppressedSinceEmit != 0;
            slot.emittedInWindow = 0;
        }
    }
}

RateLimitConfig StructuredLogger::GetRateLimitConfig() const noexcept {
    SpinGuard guard(m_lock);
    return m_rateLimit;
}

void StructuredLogger::SetSink(LogSinkFn sink, void* userData) noexcept {
    SpinGuard guard(m_lock);
    m_sink = sink;
    m_sinkUserData = userData;
}

void StructuredLogger::SetWebConsoleSinkEnabled(bool enabled) noexcept {
#if !NOVA_DIAG_IS_SHIPPING
    SpinGuard guard(m_lock);
    m_webConsoleSinkEnabled = enabled;
#else
    (void)enabled;
#endif
}

bool StructuredLogger::IsWebConsoleSinkEnabled() const noexcept {
#if !NOVA_DIAG_IS_SHIPPING
    SpinGuard guard(m_lock);
    return m_webConsoleSinkEnabled;
#else
    return false;
#endif
}

bool StructuredLogger::Log(LogLevel level, StringView category, ErrorCode errorCode, StringView localizationKey,
                           StringView msgTemplate, Span<const LogField> fields, uint64_t timestampMs, uint64_t frameId,
                           uint64_t simTick, uint64_t worldKey) noexcept {
    LogRecord rec{};
    LogSinkFn sink = nullptr;
    void* sinkUserData = nullptr;
#if !NOVA_DIAG_IS_SHIPPING
    bool emitWebConsole = false;
#endif
    {
        SpinGuard guard(m_lock);
        // A warning must never consume the quota for an error of higher severity.
        uint64_t keyHash = Fnv1a64(category.Data(), category.Size());
        const uint32_t rawCode = (static_cast<uint32_t>(level) << 16u) | static_cast<uint16_t>(errorCode);
        keyHash ^=
                Fnv1a64(&rawCode, sizeof(rawCode)) + UINT64_C(0x9E3779B97F4A7C15) + (keyHash << 6u) + (keyHash >> 2u);
        keyHash ^= Fnv1a64(msgTemplate.Data(), msgTemplate.Size()) + UINT64_C(0xBF58476D1CE4E5B9) + (keyHash << 6u) +
                   (keyHash >> 2u);

        uint32_t suppressedSinceLastEmit = 0;
        const bool limitEnabled = m_rateLimit.windowMs > 0 && m_rateLimit.maxDuplicatesPerWindow > 0;
        RateLimitEntry* slot = nullptr;
        if (limitEnabled || m_totalSuppressedDuplicates > 0) {
            for (size_t i = 0; i < kRateLimitSlots; ++i) {
                if (m_rateSlots[i].used && m_rateSlots[i].keyHash == keyHash) {
                    slot = &m_rateSlots[i];
                    break;
                }
            }
        }
        if (limitEnabled) {
            if (slot == nullptr) {
                for (size_t i = 0; i < kRateLimitSlots; ++i) {
                    if (!m_rateSlots[i].used) {
                        slot = &m_rateSlots[i];
                        break;
                    }
                }
            }
            if (slot == nullptr) {
                slot = &m_rateSlots[m_rateNextEvict];
                m_rateNextEvict = (m_rateNextEvict + 1) % kRateLimitSlots;
            }
            if (!slot->used || slot->keyHash != keyHash) {
                slot->used = true;
                slot->keyHash = keyHash;
                slot->windowStartMs = timestampMs;
                slot->emittedInWindow = 0;
                slot->suppressedSinceEmit = 0;
            } else if (timestampMs >= slot->windowStartMs &&
                       (timestampMs - slot->windowStartMs) >= m_rateLimit.windowMs) {
                slot->windowStartMs = timestampMs;
                slot->emittedInWindow = 0;
            }
            if (slot->emittedInWindow >= m_rateLimit.maxDuplicatesPerWindow) {
                if (slot->suppressedSinceEmit < UINT32_MAX) {
                    ++slot->suppressedSinceEmit;
                }
                ++m_totalSuppressedDuplicates;
                return false;
            }
            ++slot->emittedInWindow;
        }
        // A quota increase or disabling the limiter can also resume emission within a window.
        if (slot != nullptr) {
            suppressedSinceLastEmit = slot->suppressedSinceEmit;
            slot->suppressedSinceEmit = 0;
            if (!limitEnabled) {
                slot->used = false;
            }
        }

        rec.level = level;
        rec.errorCode = errorCode;
        rec.timestampMs = timestampMs;
        rec.frameId = frameId;
        rec.simTick = simTick;
        rec.worldKey = worldKey;
        rec.suppressedSinceLastEmit = suppressedSinceLastEmit;
        CopyCStringBounded(rec.category, sizeof(rec.category), category);
        CopyCStringBounded(rec.localizationKey, sizeof(rec.localizationKey), localizationKey);
        (void)RedactText(msgTemplate, rec.redactedMessage, sizeof(rec.redactedMessage), &m_redactions);

        Writer line{rec.serializedLine, sizeof(rec.serializedLine), 0};
        line.PutCStr("level=");
        line.PutCStr(LogLevelName(level));
        line.PutCStr(" cat=");
        line.PutCStr(rec.category);
        line.PutCStr(" err=");
        line.PutU64(static_cast<uint64_t>(errorCode));
        if (rec.localizationKey[0] != '\0') {
            line.PutCStr(" loc=");
            line.PutCStr(rec.localizationKey);
        }
        line.PutCStr(" frame=");
        line.PutU64(frameId);
        line.PutCStr(" tick=");
        line.PutU64(simTick);
        line.PutCStr(" world=");
        line.PutU64(worldKey);
        if (suppressedSinceLastEmit > 0) {
            line.PutCStr(" suppressed=");
            line.PutU64(suppressedSinceLastEmit);
        }
        line.PutCStr(" msg=\"");
        line.PutCStr(rec.redactedMessage);
        line.PutChar('"');

        char fieldScratch[192];
        if (fields.Data() != nullptr) {
            for (size_t i = 0; i < fields.Size(); ++i) {
                const LogField& f = fields[i];
                line.PutChar(' ');
                line.PutSanitizedView(f.key);
                line.PutChar('=');
                if (f.sensitive || IsSensitiveFieldKey(f.key)) {
                    line.PutCStr("[REDACTED]");
                    ++m_redactions.sensitiveFieldsRedacted;
                } else {
                    const size_t n = RedactText(f.value, fieldScratch, sizeof(fieldScratch), &m_redactions);
                    line.PutBytes(fieldScratch, n);
                }
            }
        }
        line.Finish();

        const size_t writeIdx = (m_recordHead + m_recordCount) % kMaxRecords;
        m_records[writeIdx] = rec;
        if (m_recordCount < kMaxRecords) {
            ++m_recordCount;
        } else {
            m_recordHead = (m_recordHead + 1) % kMaxRecords;
            ++m_overwrittenRecords;
        }
        ++m_totalEmitted;
        sink = m_sink;
        sinkUserData = m_sinkUserData;
#if !NOVA_DIAG_IS_SHIPPING
        emitWebConsole = m_webConsoleSinkEnabled;
#endif
    }

    if (sink != nullptr) {
        sink(sinkUserData, rec);
    }
#if !NOVA_DIAG_IS_SHIPPING
    if (emitWebConsole) {
        WebDevConsoleLogSink(nullptr, rec);
    }
#endif
    return true;
}

size_t StructuredLogger::RecordCount() const noexcept {
    SpinGuard guard(m_lock);
    return m_recordCount;
}

Optional<LogRecord> StructuredLogger::RecordAt(size_t index) const noexcept {
    LogRecord copy{};
    if (!CopyRecordAt(index, copy)) {
        return Optional<LogRecord>{};
    }
    return Optional<LogRecord>(copy);
}

bool StructuredLogger::CopyRecordAt(size_t index, LogRecord& outRecord) const noexcept {
    SpinGuard guard(m_lock);
    if (index >= m_recordCount) {
        return false;
    }
    outRecord = m_records[(m_recordHead + index) % kMaxRecords];
    return true;
}

uint64_t StructuredLogger::TotalEmitted() const noexcept {
    SpinGuard guard(m_lock);
    return m_totalEmitted;
}

uint64_t StructuredLogger::TotalSuppressedDuplicates() const noexcept {
    SpinGuard guard(m_lock);
    return m_totalSuppressedDuplicates;
}

uint64_t StructuredLogger::OverwrittenRecordCount() const noexcept {
    SpinGuard guard(m_lock);
    return m_overwrittenRecords;
}

RedactionStats StructuredLogger::CumulativeRedactions() const noexcept {
    SpinGuard guard(m_lock);
    return m_redactions;
}

void FailureCaptureBuffer::Reset() noexcept {
    uint32_t state = m_state.load(std::memory_order_acquire);
    for (;;) {
        if (state == 1u) {
            CpuSpinRelax();
            state = m_state.load(std::memory_order_acquire);
            continue;
        }
        if (m_state.compare_exchange_weak(state, 1u, std::memory_order_acq_rel, std::memory_order_acquire)) {
            break;
        }
        CpuSpinRelax();
    }
    m_subsequentAttempts.store(0u, std::memory_order_relaxed);
    m_firstErrorCode = ErrorCode::Ok;
    m_signalOrExceptionCode = 0;
    m_frameId = 0;
    m_simTick = 0;
    m_worldKey = 0;
    m_memoryHighWaterBytes = 0;
    m_memoryTrusted = false;
    m_diagnosticsSelfBytes = 0;
    m_redactionStats = RedactionStats{};
    memset(m_buildId, 0, sizeof(m_buildId));
    memset(m_redactedMessage, 0, sizeof(m_redactedMessage));
    memset(m_serializedSummary, 0, sizeof(m_serializedSummary));
    m_serializedLength = 0;
    m_state.store(0u, std::memory_order_release);
}

bool FailureCaptureBuffer::CaptureSignalSafe(const FailureCaptureInput& input) noexcept {
    uint32_t expected = 0u;
    if (!m_state.compare_exchange_strong(expected, 1u, std::memory_order_acq_rel, std::memory_order_acquire)) {
        m_subsequentAttempts.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }

    m_firstErrorCode = input.errorCode;
    m_signalOrExceptionCode = input.signalOrExceptionCode;
    m_frameId = input.frameId;
    m_simTick = input.simTick;
    m_worldKey = input.worldKey;
    m_memoryHighWaterBytes = input.memoryHighWaterBytes;
    m_memoryTrusted = input.memoryTrusted;
    m_diagnosticsSelfBytes = input.diagnosticsSelfBytes;
    m_redactionStats = RedactionStats{};

    CopyCStringBounded(m_buildId, sizeof(m_buildId), input.buildId);
    (void)RedactText(input.rawMessage, m_redactedMessage, sizeof(m_redactedMessage), &m_redactionStats);

    // Format serialized failure summary using strictly async-signal-safe Writer (zero malloc/locks/stdio).
    Writer w{m_serializedSummary, sizeof(m_serializedSummary), 0};
    w.PutCStr("first_error=");
    w.PutU64(static_cast<uint64_t>(m_firstErrorCode));
    w.PutCStr("\nsignal=");
    w.PutI32(m_signalOrExceptionCode);
    w.PutCStr("\nbuild_id=");
    w.PutCStr(m_buildId);
    w.PutCStr("\nframe=");
    w.PutU64(m_frameId);
    w.PutCStr("\ntick=");
    w.PutU64(m_simTick);
    w.PutCStr("\nworld=");
    w.PutU64(m_worldKey);
    w.PutCStr("\nmem_high_water=");
    w.PutU64(m_memoryHighWaterBytes);
    w.PutCStr(m_memoryTrusted ? "\nmem_trusted=1" : "\nmem_trusted=0");
    w.PutCStr("\ndiag_self_bytes=");
    w.PutU64(m_diagnosticsSelfBytes);
    w.PutCStr("\nmessage=");
    w.PutCStr(m_redactedMessage);
    w.PutChar('\n');
    w.Finish();
    m_serializedLength = w.pos;

    m_state.store(2u, std::memory_order_release);
    return true;
}

const char* CrashMarkerOutcomeName(CrashMarkerOutcome outcome) noexcept {
    switch (outcome) {
        case CrashMarkerOutcome::CleanSession:
            return "CleanSession";
        case CrashMarkerOutcome::ConfirmedCrash:
            return "ConfirmedCrash";
        case CrashMarkerOutcome::OsMemoryTermination:
            return "OsMemoryTermination";
        case CrashMarkerOutcome::UserClosed:
            return "UserClosed";
        case CrashMarkerOutcome::UnknownInterrupt:
            return "UnknownInterrupt";
    }
    return "Unknown";
}

const char* CrashMarkerIntegrityStatusName(CrashMarkerIntegrityStatus status) noexcept {
    switch (status) {
        case CrashMarkerIntegrityStatus::Valid:
            return "Valid";
        case CrashMarkerIntegrityStatus::InvalidMagic:
            return "InvalidMagic";
        case CrashMarkerIntegrityStatus::UnsupportedVersion:
            return "UnsupportedVersion";
        case CrashMarkerIntegrityStatus::InvalidSessionId:
            return "InvalidSessionId";
        case CrashMarkerIntegrityStatus::InvalidBuildId:
            return "InvalidBuildId";
        case CrashMarkerIntegrityStatus::InvalidFlags:
            return "InvalidFlags";
        case CrashMarkerIntegrityStatus::ChecksumMismatch:
            return "ChecksumMismatch";
    }
    return "Unknown";
}

uint64_t CrashMarkerStateMachine::ComputeChecksum(const CrashMarkerRecord& record) noexcept {
    CrashMarkerRecord normalized{};
    memset(static_cast<void*>(&normalized), 0, sizeof(normalized));
    normalized.magic = record.magic;
    normalized.version = record.version;
    normalized.sessionId = record.sessionId;
    memcpy(normalized.buildId, record.buildId, sizeof(normalized.buildId));
    normalized.active = record.active;
    normalized.cleanShutdown = record.cleanShutdown;
    normalized.confirmedCrashFlag = record.confirmedCrashFlag;
    normalized.userCloseSignalFlag = record.userCloseSignalFlag;
    normalized.firstErrorCode = record.firstErrorCode;
    normalized.lastTick = record.lastTick;
    normalized.checksum = 0;
    return Fnv1a64(&normalized, sizeof(normalized));
}

CrashMarkerIntegrityStatus CrashMarkerStateMachine::InspectIntegrity(const CrashMarkerRecord& record) noexcept {
    if (record.magic != CrashMarkerRecord::kMagic) {
        return CrashMarkerIntegrityStatus::InvalidMagic;
    }
    if (record.version != CrashMarkerRecord::kVersion) {
        return CrashMarkerIntegrityStatus::UnsupportedVersion;
    }
    if (!IsValidSessionId(record.sessionId)) {
        return CrashMarkerIntegrityStatus::InvalidSessionId;
    }
    size_t nulPos = sizeof(record.buildId);
    for (size_t i = 0u; i < sizeof(record.buildId); ++i) {
        if (record.buildId[i] == '\0') {
            nulPos = i;
            break;
        }
        if (record.buildId[i] == '\r' || record.buildId[i] == '\n') {
            return CrashMarkerIntegrityStatus::InvalidBuildId;
        }
    }
    if (nulPos == 0u || nulPos >= sizeof(record.buildId)) {
        return CrashMarkerIntegrityStatus::InvalidBuildId;
    }
    for (size_t i = nulPos + 1u; i < sizeof(record.buildId); ++i) {
        if (record.buildId[i] != '\0') {
            return CrashMarkerIntegrityStatus::InvalidBuildId;
        }
    }
    if (record.active > 1u || record.cleanShutdown > 1u || record.confirmedCrashFlag > 1u ||
        record.userCloseSignalFlag > 1u || (record.active == 1u && record.cleanShutdown == 1u)) {
        return CrashMarkerIntegrityStatus::InvalidFlags;
    }
    if (ComputeChecksum(record) != record.checksum) {
        return CrashMarkerIntegrityStatus::ChecksumMismatch;
    }
    return CrashMarkerIntegrityStatus::Valid;
}

bool CrashMarkerStateMachine::VerifyIntegrity(const CrashMarkerRecord& record) noexcept {
    return InspectIntegrity(record) == CrashMarkerIntegrityStatus::Valid;
}

ErrorCode CrashMarkerStateMachine::TryBeginSession(CrashMarkerRecord& record, uint64_t sessionId,
                                                   StringView buildId) noexcept {
    memset(static_cast<void*>(&record), 0, sizeof(record));
    if (!IsValidSessionId(sessionId) || !IsValidBuildId(buildId)) {
        return ErrorCode::InvalidArgument;
    }
    record.magic = CrashMarkerRecord::kMagic;
    record.version = CrashMarkerRecord::kVersion;
    record.sessionId = sessionId;
    memcpy(record.buildId, buildId.Data(), buildId.Size());
    record.buildId[buildId.Size()] = '\0';
    record.active = 1;
    record.cleanShutdown = 0;
    record.confirmedCrashFlag = 0;
    record.userCloseSignalFlag = 0;
    record.firstErrorCode = ErrorCode::Ok;
    record.lastTick = 0;
    record.checksum = ComputeChecksum(record);
    return ErrorCode::Ok;
}

void CrashMarkerStateMachine::BeginSession(CrashMarkerRecord& record, uint64_t sessionId, StringView buildId) noexcept {
    (void)TryBeginSession(record, sessionId, buildId);
}

void CrashMarkerStateMachine::MarkConfirmedCrash(CrashMarkerRecord& record, ErrorCode firstError,
                                                 uint64_t tick) noexcept {
    if (!VerifyIntegrity(record)) {
        return;
    }
    if (record.confirmedCrashFlag == 0) {
        record.firstErrorCode = firstError;
    }
    record.confirmedCrashFlag = 1;
    record.lastTick = tick;
    record.checksum = ComputeChecksum(record);
}

void CrashMarkerStateMachine::MarkUserCloseRequested(CrashMarkerRecord& record, uint64_t tick) noexcept {
    if (!VerifyIntegrity(record)) {
        return;
    }
    record.userCloseSignalFlag = 1;
    record.lastTick = tick;
    record.checksum = ComputeChecksum(record);
}

void CrashMarkerStateMachine::EndSessionCleanly(CrashMarkerRecord& record, uint64_t tick) noexcept {
    if (!VerifyIntegrity(record)) {
        return;
    }
    record.active = 0;
    if (record.confirmedCrashFlag == 0) {
        record.cleanShutdown = 1;
    }
    record.lastTick = tick;
    record.checksum = ComputeChecksum(record);
}

CrashMarkerOutcome CrashMarkerStateMachine::ClassifyResidualMarker(const CrashMarkerRecord& previous,
                                                                   const PlatformExitEvidence& evidence) noexcept {
    if (!VerifyIntegrity(previous)) {
        return CrashMarkerOutcome::UnknownInterrupt;
    }
    // 1. Confirmed crash ALWAYS takes precedence (cannot be masked by a subsequent teardown EndSessionCleanly).
    if (previous.confirmedCrashFlag != 0 || evidence.hasNativeCrashReport || evidence.hasWasmTrap) {
        return CrashMarkerOutcome::ConfirmedCrash;
    }
    if (previous.active == 0 && previous.cleanShutdown == 1) {
        return CrashMarkerOutcome::CleanSession;
    }
    // 2. OS memory termination requires explicit OS OOM evidence (NEVER inferred from residual marker alone).
    if (evidence.osReportedOomKill) {
        return CrashMarkerOutcome::OsMemoryTermination;
    }
    // 3. User-initiated close (WM_CLOSE / SIGTERM / host quit).
    if (previous.userCloseSignalFlag != 0 || evidence.userInitiatedClose) {
        return CrashMarkerOutcome::UserClosed;
    }
    // 4. Residual marker alone without corroborated crash/OOM/user-close evidence -> UnknownInterrupt.
    return CrashMarkerOutcome::UnknownInterrupt;
}

} // namespace nova::diag
