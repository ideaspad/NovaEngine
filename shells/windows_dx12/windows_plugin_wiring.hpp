#pragma once

// Wave 4 native Windows `.dll` plugin manifest contract, path/SHA-256 preflight validation,
// Wave 3 dynamic loader integration (`NovaDynamicPlugin_Open` / `NovaDynamicPlugin_LoadIntoHost`),
// and deterministic reverse-order shutdown unload (zero leaked DLL handles).
//
// Strictly zero-STL (ADR-0012): uses only ISO C headers, Foundation types, and pure C99 extension ABI.

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../engine/extension/nova_extension_loader.h"
#include "memory/allocator.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "text/string_view.hpp"

namespace nova::windows {

inline constexpr uint32_t kMaxWindowsManifestPlugins = 16u;
inline constexpr size_t kMaxPluginIdBytes = 64u;
inline constexpr size_t kMaxPluginPathBytes = 256u;
inline constexpr size_t kMaxPluginSymbolBytes = 128u;
inline constexpr size_t kMaxPluginDiagnosticBytes = 256u;
inline constexpr size_t kMaxPluginFileBytes = 64u * 1024u * 1024u;

static_assert(NOVA_EXT_MAX_PLUGIN_ID < kMaxPluginIdBytes,
              "kMaxPluginIdBytes must exceed NOVA_EXT_MAX_PLUGIN_ID for NUL termination");

struct WindowsPluginManifestEntry {
    char id[kMaxPluginIdBytes]{};
    char path[kMaxPluginPathBytes]{};
    char symbol[kMaxPluginSymbolBytes]{};
    bool hasSha256 = false;
    runtime2d::presentation::LayoutDigest32 expectedSha256{};
    uint32_t requiredCapabilities =
        NOVA_HOST_CAP_LANGUAGE_REGISTRY | NOVA_HOST_CAP_DOMAIN_ALLOC;
};

struct WindowsPluginManifest {
    bool present = false;
    uint32_t count = 0u;
    WindowsPluginManifestEntry entries[kMaxWindowsManifestPlugins]{};
};

struct WindowsLoadedPluginSlot {
    bool active = false;
    char id[kMaxPluginIdBytes]{};
    char resolvedPath[NOVA_DYNAMIC_PATH_CAPACITY]{};
    NovaExtensionHost host{};
    NovaExtensionToken token{};
    NovaDynamicLibrary library{};
    NovaNegotiationResult negotiation{};
};

struct WindowsPluginSession {
    uint32_t loadedCount = 0u;
    WindowsLoadedPluginSlot slots[kMaxWindowsManifestPlugins]{};
};

struct WindowsPluginUnloadReport {
    uint32_t unloadedCount = 0u;
    uint32_t failedCount = 0u;
    char unloadedIds[kMaxWindowsManifestPlugins][kMaxPluginIdBytes]{};
};

namespace plugin_detail {

constexpr uint32_t kMaxPluginJsonDepth = 32u;

[[nodiscard]] inline Error MakePluginError(ErrorCode code, const char* msg, uint32_t pos = 0u) noexcept {
    return Error{code, StringView("Win32.PluginWiring"), StringView(msg), pos};
}

inline void CopyBounded(char* dst, size_t cap, StringView src) noexcept {
    if (dst == nullptr || cap == 0u) {
        return;
    }
    if (src.Data() == nullptr || src.Size() == 0u) {
        dst[0] = '\0';
        return;
    }
    const size_t n = src.Size() < (cap - 1u) ? src.Size() : (cap - 1u);
    memcpy(dst, src.Data(), n);
    dst[n] = '\0';
}

inline void CopyBoundedCstr(char* dst, size_t cap, const char* src) noexcept {
    if (src == nullptr) {
        if (dst != nullptr && cap > 0u) {
            dst[0] = '\0';
        }
        return;
    }
    CopyBounded(dst, cap, StringView(src, strlen(src)));
}

[[nodiscard]] inline int HexDigit(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

[[nodiscard]] inline bool IsAsciiAlpha(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

[[nodiscard]] inline bool IsAsciiAlnum(char c) noexcept {
    return IsAsciiAlpha(c) || (c >= '0' && c <= '9');
}

struct JsonCursor {
    const char* data = nullptr;
    size_t size = 0u;
    size_t pos = 0u;

    explicit JsonCursor(StringView sv) noexcept : data(sv.Data()), size(sv.Size()), pos(0u) {}

    void SkipWs() noexcept {
        while (pos < size) {
            const char c = data[pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos;
            } else {
                break;
            }
        }
    }

    [[nodiscard]] bool Eof() const noexcept { return pos >= size; }
    [[nodiscard]] char Peek() const noexcept { return pos < size ? data[pos] : '\0'; }
};

[[nodiscard]] inline bool SkipString(JsonCursor& cur) noexcept {
    if (cur.Eof() || cur.Peek() != '"') {
        return false;
    }
    ++cur.pos;
    while (!cur.Eof()) {
        const unsigned char c = static_cast<unsigned char>(cur.data[cur.pos++]);
        if (c == '"') {
            return true;
        }
        if (c < 0x20u) {
            return false;
        }
        if (c == '\\') {
            if (cur.Eof()) {
                return false;
            }
            const char esc = cur.data[cur.pos++];
            if (esc == '"' || esc == '\\' || esc == '/' || esc == 'b' || esc == 'f' || esc == 'n' ||
                esc == 'r' || esc == 't') {
                continue;
            }
            if (esc == 'u') {
                if (cur.pos + 4u > cur.size) {
                    return false;
                }
                for (size_t i = 0u; i < 4u; ++i) {
                    if (HexDigit(cur.data[cur.pos++]) < 0) {
                        return false;
                    }
                }
                continue;
            }
            return false;
        }
    }
    return false;
}

[[nodiscard]] inline bool ParseStringInto(JsonCursor& cur, char* out, size_t cap, size_t& outLen) noexcept {
    outLen = 0u;
    if (out != nullptr && cap > 0u) {
        out[0] = '\0';
    }
    if (cur.Eof() || cur.Peek() != '"') {
        return false;
    }
    ++cur.pos;
    auto emit = [&](char ch) noexcept -> bool {
        if (out == nullptr || outLen + 1u >= cap) {
            return false;
        }
        out[outLen++] = ch;
        out[outLen] = '\0';
        return true;
    };
    while (!cur.Eof()) {
        const unsigned char c = static_cast<unsigned char>(cur.data[cur.pos++]);
        if (c == '"') {
            return true;
        }
        if (c < 0x20u) {
            return false;
        }
        if (c == '\\') {
            if (cur.Eof()) {
                return false;
            }
            const char esc = cur.data[cur.pos++];
            switch (esc) {
                case '"': if (!emit('"')) return false; break;
                case '\\': if (!emit('\\')) return false; break;
                case '/': if (!emit('/')) return false; break;
                case 'b': if (!emit('\b')) return false; break;
                case 'f': if (!emit('\f')) return false; break;
                case 'n': if (!emit('\n')) return false; break;
                case 'r': if (!emit('\r')) return false; break;
                case 't': if (!emit('\t')) return false; break;
                case 'u': {
                    if (cur.pos + 4u > cur.size) {
                        return false;
                    }
                    uint32_t cp = 0u;
                    for (size_t i = 0u; i < 4u; ++i) {
                        const int d = HexDigit(cur.data[cur.pos++]);
                        if (d < 0) {
                            return false;
                        }
                        cp = (cp << 4u) | static_cast<uint32_t>(d);
                    }
                    if (cp == 0u || (cp >= 0xD800u && cp <= 0xDFFFu)) {
                        return false;
                    }
                    if (cp < 0x80u) {
                        if (!emit(static_cast<char>(cp))) return false;
                    } else if (cp < 0x800u) {
                        if (!emit(static_cast<char>(0xC0u | (cp >> 6u))) ||
                            !emit(static_cast<char>(0x80u | (cp & 0x3Fu)))) {
                            return false;
                        }
                    } else {
                        if (!emit(static_cast<char>(0xE0u | (cp >> 12u))) ||
                            !emit(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu))) ||
                            !emit(static_cast<char>(0x80u | (cp & 0x3Fu)))) {
                            return false;
                        }
                    }
                    break;
                }
                default:
                    return false;
            }
        } else {
            if (!emit(static_cast<char>(c))) {
                return false;
            }
        }
    }
    return false;
}

[[nodiscard]] inline bool SkipNumber(JsonCursor& cur) noexcept {
    if (cur.Eof()) {
        return false;
    }
    if (cur.Peek() == '-') {
        ++cur.pos;
    }
    if (cur.Eof()) {
        return false;
    }
    if (cur.Peek() == '0') {
        ++cur.pos;
    } else if (cur.Peek() >= '1' && cur.Peek() <= '9') {
        while (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') {
            ++cur.pos;
        }
    } else {
        return false;
    }
    if (!cur.Eof() && cur.Peek() == '.') {
        ++cur.pos;
        if (cur.Eof() || cur.Peek() < '0' || cur.Peek() > '9') {
            return false;
        }
        while (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') {
            ++cur.pos;
        }
    }
    if (!cur.Eof() && (cur.Peek() == 'e' || cur.Peek() == 'E')) {
        ++cur.pos;
        if (!cur.Eof() && (cur.Peek() == '+' || cur.Peek() == '-')) {
            ++cur.pos;
        }
        if (cur.Eof() || cur.Peek() < '0' || cur.Peek() > '9') {
            return false;
        }
        while (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') {
            ++cur.pos;
        }
    }
    return true;
}

[[nodiscard]] inline bool SkipValue(JsonCursor& cur, uint32_t depth) noexcept {
    if (depth > kMaxPluginJsonDepth) {
        return false;
    }
    cur.SkipWs();
    if (cur.Eof()) {
        return false;
    }
    const char c = cur.Peek();
    if (c == '"') {
        return SkipString(cur);
    }
    if (c == '{') {
        ++cur.pos;
        cur.SkipWs();
        if (!cur.Eof() && cur.Peek() == '}') {
            ++cur.pos;
            return true;
        }
        for (;;) {
            cur.SkipWs();
            if (!SkipString(cur)) {
                return false;
            }
            cur.SkipWs();
            if (cur.Eof() || cur.Peek() != ':') {
                return false;
            }
            ++cur.pos;
            if (!SkipValue(cur, depth + 1u)) {
                return false;
            }
            cur.SkipWs();
            if (cur.Eof()) {
                return false;
            }
            if (cur.Peek() == '}') {
                ++cur.pos;
                return true;
            }
            if (cur.Peek() != ',') {
                return false;
            }
            ++cur.pos;
        }
    }
    if (c == '[') {
        ++cur.pos;
        cur.SkipWs();
        if (!cur.Eof() && cur.Peek() == ']') {
            ++cur.pos;
            return true;
        }
        for (;;) {
            if (!SkipValue(cur, depth + 1u)) {
                return false;
            }
            cur.SkipWs();
            if (cur.Eof()) {
                return false;
            }
            if (cur.Peek() == ']') {
                ++cur.pos;
                return true;
            }
            if (cur.Peek() != ',') {
                return false;
            }
            ++cur.pos;
        }
    }
    if (c == 't') {
        if (cur.pos + 4u <= cur.size && memcmp(cur.data + cur.pos, "true", 4u) == 0) {
            cur.pos += 4u;
            return true;
        }
        return false;
    }
    if (c == 'f') {
        if (cur.pos + 5u <= cur.size && memcmp(cur.data + cur.pos, "false", 5u) == 0) {
            cur.pos += 5u;
            return true;
        }
        return false;
    }
    if (c == 'n') {
        if (cur.pos + 4u <= cur.size && memcmp(cur.data + cur.pos, "null", 4u) == 0) {
            cur.pos += 4u;
            return true;
        }
        return false;
    }
    return SkipNumber(cur);
}

enum class FieldStatus : uint8_t {
    Found = 0u,
    NotFound = 1u,
    Malformed = 2u,
};

[[nodiscard]] inline FieldStatus FindObjectField(StringView objJson, StringView targetKey,
                                                 StringView& outValue) noexcept {
    outValue = StringView();
    if (objJson.Data() == nullptr || objJson.IsEmpty() || objJson.ContainsEmbeddedNul() ||
        targetKey.Data() == nullptr || targetKey.IsEmpty() || targetKey.Size() >= 128u ||
        targetKey.ContainsEmbeddedNul()) {
        return FieldStatus::Malformed;
    }
    JsonCursor cur(objJson);
    cur.SkipWs();
    if (cur.Eof() || cur.Peek() != '{') {
        return FieldStatus::Malformed;
    }
    ++cur.pos;
    cur.SkipWs();
    if (!cur.Eof() && cur.Peek() == '}') {
        ++cur.pos;
        cur.SkipWs();
        return cur.Eof() ? FieldStatus::NotFound : FieldStatus::Malformed;
    }
    bool found = false;
    char keyBuf[128]{};
    for (;;) {
        cur.SkipWs();
        size_t keyLen = 0u;
        const size_t keyStart = cur.pos;
        const bool parsedKey = ParseStringInto(cur, keyBuf, sizeof(keyBuf), keyLen);
        if (!parsedKey) {
            cur.pos = keyStart;
            if (!SkipString(cur)) {
                return FieldStatus::Malformed;
            }
            keyLen = 0u;
        }
        cur.SkipWs();
        if (cur.Eof() || cur.Peek() != ':') {
            return FieldStatus::Malformed;
        }
        ++cur.pos;
        cur.SkipWs();
        const size_t valStart = cur.pos;
        if (!SkipValue(cur, 1u)) {
            return FieldStatus::Malformed;
        }
        const size_t valEnd = cur.pos;
        if (parsedKey && StringView(keyBuf, keyLen) == targetKey) {
            if (found) {
                return FieldStatus::Malformed;
            }
            found = true;
            outValue = StringView(cur.data + valStart, valEnd - valStart);
        }
        cur.SkipWs();
        if (cur.Eof()) {
            return FieldStatus::Malformed;
        }
        if (cur.Peek() == '}') {
            ++cur.pos;
            cur.SkipWs();
            if (!cur.Eof()) {
                return FieldStatus::Malformed;
            }
            return found ? FieldStatus::Found : FieldStatus::NotFound;
        }
        if (cur.Peek() != ',') {
            return FieldStatus::Malformed;
        }
        ++cur.pos;
    }
}

[[nodiscard]] inline bool IsNullSlice(StringView slice) noexcept {
    JsonCursor cur(slice);
    cur.SkipWs();
    if (cur.pos + 4u <= cur.size && memcmp(cur.data + cur.pos, "null", 4u) == 0) {
        cur.pos += 4u;
        cur.SkipWs();
        return cur.Eof();
    }
    return false;
}

[[nodiscard]] inline bool ParseStringSlice(StringView slice, char* out, size_t cap, size_t& outLen) noexcept {
    JsonCursor cur(slice);
    cur.SkipWs();
    if (!ParseStringInto(cur, out, cap, outLen)) {
        return false;
    }
    cur.SkipWs();
    return cur.Eof();
}

[[nodiscard]] inline bool ParseU32Slice(StringView slice, uint32_t& out) noexcept {
    JsonCursor cur(slice);
    cur.SkipWs();
    if (cur.Eof() || cur.Peek() < '0' || cur.Peek() > '9') {
        return false;
    }
    uint64_t v = 0u;
    if (cur.Peek() == '0') {
        ++cur.pos;
    } else {
        while (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') {
            v = v * 10u + static_cast<uint64_t>(cur.Peek() - '0');
            if (v > UINT32_MAX) {
                return false;
            }
            ++cur.pos;
        }
    }
    cur.SkipWs();
    if (!cur.Eof()) {
        return false;
    }
    out = static_cast<uint32_t>(v);
    return true;
}

[[nodiscard]] inline bool JoinPath(char* out, size_t cap, StringView dir, StringView rel) noexcept {
    if (out == nullptr || cap < 4u || dir.Data() == nullptr || rel.Data() == nullptr || dir.IsEmpty() ||
        rel.IsEmpty() || dir.ContainsEmbeddedNul() || rel.ContainsEmbeddedNul()) {
        return false;
    }
    const bool hasSep = (dir[dir.Size() - 1u] == '/' || dir[dir.Size() - 1u] == '\\');
    const size_t need = dir.Size() + (hasSep ? 0u : 1u) + rel.Size();
    if (need >= cap) {
        return false;
    }
    size_t pos = 0u;
    memcpy(out + pos, dir.Data(), dir.Size());
    pos += dir.Size();
    if (!hasSep) {
        out[pos++] = '/';
    }
    memcpy(out + pos, rel.Data(), rel.Size());
    pos += rel.Size();
    out[pos] = '\0';
    return true;
}

[[nodiscard]] inline bool BoundedCstrView(const char* buf, size_t cap, StringView& outView) noexcept {
    outView = StringView();
    if (buf == nullptr || cap == 0u) {
        return false;
    }
    const void* nul = memchr(buf, '\0', cap);
    if (nul == nullptr) {
        return false;
    }
    const size_t len = static_cast<size_t>(static_cast<const char*>(nul) - buf);
    outView = StringView(buf, len);
    return true;
}

[[nodiscard]] inline char ToAsciiLower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

[[nodiscard]] inline bool EqualsAsciiCaseInsensitive(StringView a, const char* b) noexcept {
    if (b == nullptr) {
        return false;
    }
    const size_t bLen = strlen(b);
    if (a.Size() != bLen) {
        return false;
    }
    for (size_t i = 0u; i < bLen; ++i) {
        if (ToAsciiLower(a[i]) != ToAsciiLower(b[i])) {
            return false;
        }
    }
    return true;
}

// Rejects Windows DOS reserved device names (CON, PRN, AUX, NUL, COM1-9, LPT1-9)
// including when followed by an extension (e.g. CON.dll, nul.foo.dll).
[[nodiscard]] inline bool IsWindowsReservedDeviceSegment(StringView segment) noexcept {
    if (segment.IsEmpty() || segment.Data() == nullptr) {
        return false;
    }
    size_t baseLen = segment.Size();
    for (size_t i = 0u; i < segment.Size(); ++i) {
        if (segment[i] == '.') {
            baseLen = i;
            break;
        }
    }
    const StringView base = segment.First(baseLen);
    if (base.Size() == 3u) {
        return EqualsAsciiCaseInsensitive(base, "con") || EqualsAsciiCaseInsensitive(base, "prn") ||
               EqualsAsciiCaseInsensitive(base, "aux") || EqualsAsciiCaseInsensitive(base, "nul");
    }
    if (base.Size() == 4u) {
        const char d = base[3];
        if (d >= '1' && d <= '9') {
            const StringView prefix = base.First(3u);
            return EqualsAsciiCaseInsensitive(prefix, "com") || EqualsAsciiCaseInsensitive(prefix, "lpt");
        }
    }
    return false;
}

inline void FormatDigestHex64Lower(const runtime2d::presentation::LayoutDigest32& digest, char outHex[65]) noexcept {
    static constexpr char kHex[] = "0123456789abcdef";
    for (size_t i = 0u; i < 32u; ++i) {
        outHex[i * 2u] = kHex[(digest.bytes[i] >> 4u) & 0xFu];
        outHex[i * 2u + 1u] = kHex[digest.bytes[i] & 0xFu];
    }
    outHex[64] = '\0';
}

} // namespace plugin_detail

// Validates plugin identifier: ^[A-Za-z0-9][A-Za-z0-9._-]{0,46}$ without ".."
// (bounded to NOVA_EXT_MAX_PLUGIN_ID so process-wide loader tracking always matches).
[[nodiscard]] inline bool ValidateWindowsPluginId(StringView id) noexcept {
    if (id.IsEmpty() || id.Data() == nullptr || id.Size() > NOVA_EXT_MAX_PLUGIN_ID ||
        id.Size() >= kMaxPluginIdBytes || id.ContainsEmbeddedNul()) {
        return false;
    }
    if (!plugin_detail::IsAsciiAlnum(id[0])) {
        return false;
    }
    for (size_t i = 0u; i < id.Size(); ++i) {
        const char c = id[i];
        if (!plugin_detail::IsAsciiAlnum(c) && c != '.' && c != '_' && c != '-') {
            return false;
        }
        if (c == '.' && i + 1u < id.Size() && id[i + 1u] == '.') {
            return false;
        }
    }
    return true;
}

// Validates optional plugin C entry symbol: ^[A-Za-z_][A-Za-z0-9_]{0,126}$.
[[nodiscard]] inline bool ValidateWindowsPluginSymbol(StringView symbol) noexcept {
    if (symbol.IsEmpty() || symbol.Data() == nullptr || symbol.Size() >= kMaxPluginSymbolBytes ||
        symbol.ContainsEmbeddedNul()) {
        return false;
    }
    const char first = symbol[0];
    if (!plugin_detail::IsAsciiAlpha(first) && first != '_') {
        return false;
    }
    for (size_t i = 1u; i < symbol.Size(); ++i) {
        const char c = symbol[i];
        if (!plugin_detail::IsAsciiAlnum(c) && c != '_') {
            return false;
        }
    }
    return true;
}

// Strict safe relative `.dll` path validator:
// Rejects leading `/` or `\`, backslashes, drive letters/ADS `:`, `..` and `.` segments,
// empty segments (`//`), control chars (< 0x20 / 0x7F), Windows wildcard/invalid chars,
// trailing space/dot segment canonicalization tricks, Windows reserved DOS device names,
// invalid UTF-8, embedded NUL, and non-`.dll` extensions or dot-only stems (`..dll`, `...dll`).
[[nodiscard]] inline bool ValidateWindowsPluginRelativePath(StringView rel) noexcept {
    if (rel.IsEmpty() || rel.Data() == nullptr || rel.Size() >= kMaxPluginPathBytes ||
        rel.ContainsEmbeddedNul() || !rel.CheckUtf8().IsValid()) {
        return false;
    }
    if (rel[0] == '/' || rel[0] == '\\') {
        return false;
    }
    size_t segStart = 0u;
    size_t lastSegStart = 0u;
    for (size_t i = 0u; i <= rel.Size(); ++i) {
        const bool atEnd = (i == rel.Size());
        const char c = atEnd ? '/' : rel[i];
        const unsigned char uc = static_cast<unsigned char>(c);
        if (!atEnd) {
            if (c == '\\' || c == ':' || c == '\0' || uc < 0x20u || uc == 0x7Fu || c == '<' || c == '>' ||
                c == '"' || c == '|' || c == '?' || c == '*') {
                return false;
            }
        }
        if (c == '/') {
            const size_t segLen = i - segStart;
            if (segLen == 0u) {
                return false;
            }
            const StringView seg(rel.Data() + segStart, segLen);
            if (segLen == 1u && seg[0] == '.') {
                return false;
            }
            if (segLen == 2u && seg[0] == '.' && seg[1] == '.') {
                return false;
            }
            // Reject trailing space or trailing dot on any segment (Win32 silently strips them).
            if (seg[segLen - 1u] == ' ' || seg[segLen - 1u] == '.') {
                return false;
            }
            if (plugin_detail::IsWindowsReservedDeviceSegment(seg)) {
                return false;
            }
            lastSegStart = segStart;
            segStart = i + 1u;
        }
    }
    // Require a non-empty, safe stem + ".dll" (case-insensitive) in the final path segment.
    const size_t fileLen = rel.Size() - lastSegStart;
    if (fileLen <= 4u) {
        return false;
    }
    const StringView stem(rel.Data() + lastSegStart, fileLen - 4u);
    if ((stem.Size() == 1u && stem[0] == '.') || (stem.Size() == 2u && stem[0] == '.' && stem[1] == '.') ||
        stem[stem.Size() - 1u] == ' ' || stem[stem.Size() - 1u] == '.') {
        return false;
    }
    const char d0 = rel[rel.Size() - 4u];
    const char d1 = rel[rel.Size() - 3u];
    const char d2 = rel[rel.Size() - 2u];
    const char d3 = rel[rel.Size() - 1u];
    const bool isDll = (d0 == '.') && (d1 == 'd' || d1 == 'D') && (d2 == 'l' || d2 == 'L') &&
                       (d3 == 'l' || d3 == 'L');
    return isDll;
}

// Validates package root directory passed to LoadWindowsPluginSession:
// Rejects empty/nullptr, overlong, embedded NUL, invalid UTF-8, control chars, UNC/NT prefixes,
// drive-relative or ADS colons, and `..` traversal segments.
[[nodiscard]] inline bool ValidateWindowsPluginPackageDir(StringView dir) noexcept {
    if (dir.IsEmpty() || dir.Data() == nullptr || dir.Size() >= NOVA_DYNAMIC_PATH_CAPACITY ||
        dir.ContainsEmbeddedNul() || !dir.CheckUtf8().IsValid()) {
        return false;
    }
    for (size_t i = 0u; i < dir.Size(); ++i) {
        const unsigned char uc = static_cast<unsigned char>(dir[i]);
        if (uc < 0x20u || uc == 0x7Fu) {
            return false;
        }
    }
    const auto isSep = [](char ch) noexcept { return ch == '/' || ch == '\\'; };
    if (dir.Size() >= 2u && isSep(dir[0]) && isSep(dir[1])) {
        return false; // Reject UNC (\\server\share, //server/share) and \\?\ or \\.\ prefixes.
    }
    if (dir.Size() >= 4u && isSep(dir[0]) && dir[1] == '?' && dir[2] == '?' && isSep(dir[3])) {
        return false; // Reject NT object namespace \??\ prefix.
    }
    const bool hasDrive = (dir.Size() >= 2u && plugin_detail::IsAsciiAlpha(dir[0]) && dir[1] == ':');
    for (size_t i = 0u; i < dir.Size(); ++i) {
        if (dir[i] == ':') {
            if (!hasDrive || i != 1u || dir.Size() < 3u || !isSep(dir[2])) {
                return false; // Reject drive-relative (C:foo) or NTFS ADS (:stream).
            }
        }
    }
    size_t segStart = hasDrive ? 3u : (isSep(dir[0]) ? 1u : 0u);
    for (size_t i = segStart; i <= dir.Size(); ++i) {
        if (i == dir.Size() || isSep(dir[i])) {
            const size_t segLen = i - segStart;
            if (segLen == 2u && dir[segStart] == '.' && dir[segStart + 1u] == '.') {
                return false;
            }
            segStart = i + 1u;
        }
    }
    return true;
}

// Unloaded-handle guards for safe inspection & symbol resolution against a plugin session.
[[nodiscard]] inline bool IsWindowsPluginHandleOpen(const NovaDynamicLibrary& library) noexcept {
    return library.magic == NOVA_DYNAMIC_LIBRARY_MAGIC && library.os_handle != nullptr;
}

[[nodiscard]] inline bool IsWindowsPluginSlotLoaded(const WindowsLoadedPluginSlot& slot) noexcept {
    return slot.active && IsWindowsPluginHandleOpen(slot.library);
}

[[nodiscard]] inline const WindowsLoadedPluginSlot* FindLoadedWindowsPluginSlot(
    const WindowsPluginSession* session, StringView pluginId) noexcept {
    if (session == nullptr || session->loadedCount == 0u || !ValidateWindowsPluginId(pluginId)) {
        return nullptr;
    }
    const uint32_t count =
        session->loadedCount <= kMaxWindowsManifestPlugins ? session->loadedCount : kMaxWindowsManifestPlugins;
    for (uint32_t i = 0u; i < count; ++i) {
        const WindowsLoadedPluginSlot& slot = session->slots[i];
        if (!IsWindowsPluginSlotLoaded(slot)) {
            continue;
        }
        StringView slotId{};
        if (plugin_detail::BoundedCstrView(slot.id, sizeof(slot.id), slotId) && slotId == pluginId) {
            return &slot;
        }
    }
    return nullptr;
}

[[nodiscard]] inline int32_t ResolveLoadedWindowsPluginProc(WindowsPluginSession* session, StringView pluginId,
                                                            const char* symbolName, NovaProcFn* outProc) noexcept {
    if (outProc != nullptr) {
        *outProc = nullptr;
    }
    if (outProc == nullptr || !ValidateWindowsPluginId(pluginId)) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (symbolName != nullptr) {
        StringView symView{};
        if (!plugin_detail::BoundedCstrView(symbolName, kMaxPluginSymbolBytes, symView) ||
            !ValidateWindowsPluginSymbol(symView)) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
    }
    if (session == nullptr || session->loadedCount == 0u) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    const uint32_t count =
        session->loadedCount <= kMaxWindowsManifestPlugins ? session->loadedCount : kMaxWindowsManifestPlugins;
    for (uint32_t i = 0u; i < count; ++i) {
        WindowsLoadedPluginSlot& slot = session->slots[i];
        StringView slotId{};
        if (!plugin_detail::BoundedCstrView(slot.id, sizeof(slot.id), slotId) || slotId != pluginId) {
            continue;
        }
        if (!IsWindowsPluginSlotLoaded(slot)) {
            return NOVA_EXT_ERR_INVALID_STATE;
        }
        return NovaDynamicPlugin_ResolveProc(&slot.library, symbolName, outProc);
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

// Parses optional top-level `"plugins": [ { "id", "path", "symbol"?, "sha256"? }, ... ]` from
// build-manifest.json or bootstrap.pak. Absent or `null` returns present=false, count=0.
// Malformed entries, duplicate IDs, path traversal, or invalid SHA-256 fail closed.
[[nodiscard]] inline Result<WindowsPluginManifest> ParseWindowsPluginManifest(StringView manifestJson) noexcept {
    StringView arrSlice{};
    const plugin_detail::FieldStatus st =
        plugin_detail::FindObjectField(manifestJson, StringView("plugins"), arrSlice);
    if (st == plugin_detail::FieldStatus::Malformed) {
        return Result<WindowsPluginManifest>::Failure(
            plugin_detail::MakePluginError(ErrorCode::IncompatibleContent, "malformed manifest JSON for plugins", 1u));
    }
    WindowsPluginManifest out{};
    if (st == plugin_detail::FieldStatus::NotFound || plugin_detail::IsNullSlice(arrSlice)) {
        return Result<WindowsPluginManifest>::Success(out);
    }

    plugin_detail::JsonCursor cur(arrSlice);
    cur.SkipWs();
    if (cur.Eof() || cur.Peek() != '[') {
        return Result<WindowsPluginManifest>::Failure(
            plugin_detail::MakePluginError(ErrorCode::InvalidArgument, "manifest 'plugins' must be a JSON array", 2u));
    }
    ++cur.pos;
    cur.SkipWs();
    out.present = true;
    if (!cur.Eof() && cur.Peek() == ']') {
        ++cur.pos;
        cur.SkipWs();
        if (!cur.Eof()) {
            return Result<WindowsPluginManifest>::Failure(plugin_detail::MakePluginError(
                ErrorCode::IncompatibleContent, "trailing characters after plugins array", 3u));
        }
        return Result<WindowsPluginManifest>::Success(out);
    }

    for (;;) {
        if (out.count >= kMaxWindowsManifestPlugins) {
            return Result<WindowsPluginManifest>::Failure(plugin_detail::MakePluginError(
                ErrorCode::OutOfCapacity, "manifest plugins[] exceeds maximum capacity", out.count));
        }
        cur.SkipWs();
        const size_t elemStart = cur.pos;
        if (!plugin_detail::SkipValue(cur, 1u)) {
            return Result<WindowsPluginManifest>::Failure(plugin_detail::MakePluginError(
                ErrorCode::IncompatibleContent, "malformed plugin entry in plugins[]", out.count));
        }
        const StringView elem(cur.data + elemStart, cur.pos - elemStart);
        plugin_detail::JsonCursor elemCur(elem);
        elemCur.SkipWs();
        if (elemCur.Eof() || elemCur.Peek() != '{') {
            return Result<WindowsPluginManifest>::Failure(plugin_detail::MakePluginError(
                ErrorCode::InvalidArgument, "plugin manifest entry must be a JSON object", out.count));
        }

        WindowsPluginManifestEntry entry{};
        StringView idSlice{};
        size_t idLen = 0u;
        if (plugin_detail::FindObjectField(elem, StringView("id"), idSlice) != plugin_detail::FieldStatus::Found ||
            !plugin_detail::ParseStringSlice(idSlice, entry.id, sizeof(entry.id), idLen) ||
            !ValidateWindowsPluginId(StringView(entry.id, idLen))) {
            return Result<WindowsPluginManifest>::Failure(plugin_detail::MakePluginError(
                ErrorCode::InvalidArgument, "invalid or missing plugin 'id'", out.count));
        }
        for (uint32_t prev = 0u; prev < out.count; ++prev) {
            if (strcmp(out.entries[prev].id, entry.id) == 0) {
                return Result<WindowsPluginManifest>::Failure(plugin_detail::MakePluginError(
                    ErrorCode::InvalidArgument, "duplicate plugin 'id' in manifest", out.count));
            }
        }

        StringView pathSlice{};
        size_t pathLen = 0u;
        if (plugin_detail::FindObjectField(elem, StringView("path"), pathSlice) != plugin_detail::FieldStatus::Found ||
            !plugin_detail::ParseStringSlice(pathSlice, entry.path, sizeof(entry.path), pathLen) ||
            !ValidateWindowsPluginRelativePath(StringView(entry.path, pathLen))) {
            return Result<WindowsPluginManifest>::Failure(plugin_detail::MakePluginError(
                ErrorCode::InvalidArgument, "unsafe or invalid relative '.dll' plugin 'path'", out.count));
        }

        StringView symSlice{};
        const plugin_detail::FieldStatus symSt =
            plugin_detail::FindObjectField(elem, StringView("symbol"), symSlice);
        if (symSt == plugin_detail::FieldStatus::Malformed) {
            return Result<WindowsPluginManifest>::Failure(plugin_detail::MakePluginError(
                ErrorCode::IncompatibleContent, "malformed plugin 'symbol' field", out.count));
        }
        if (symSt == plugin_detail::FieldStatus::Found && !plugin_detail::IsNullSlice(symSlice)) {
            size_t symLen = 0u;
            if (!plugin_detail::ParseStringSlice(symSlice, entry.symbol, sizeof(entry.symbol), symLen) ||
                !ValidateWindowsPluginSymbol(StringView(entry.symbol, symLen))) {
                return Result<WindowsPluginManifest>::Failure(plugin_detail::MakePluginError(
                    ErrorCode::InvalidArgument, "invalid plugin 'symbol' identifier", out.count));
            }
        }

        StringView shaSlice{};
        const plugin_detail::FieldStatus shaSt =
            plugin_detail::FindObjectField(elem, StringView("sha256"), shaSlice);
        if (shaSt == plugin_detail::FieldStatus::Malformed) {
            return Result<WindowsPluginManifest>::Failure(plugin_detail::MakePluginError(
                ErrorCode::IncompatibleContent, "malformed plugin 'sha256' field", out.count));
        }
        if (shaSt == plugin_detail::FieldStatus::Found && !plugin_detail::IsNullSlice(shaSlice)) {
            char shaBuf[80]{};
            size_t shaLen = 0u;
            if (!plugin_detail::ParseStringSlice(shaSlice, shaBuf, sizeof(shaBuf), shaLen) ||
                !runtime2d::presentation::ParseSha256Hex(StringView(shaBuf, shaLen), entry.expectedSha256) ||
                entry.expectedSha256.IsZero()) {
                return Result<WindowsPluginManifest>::Failure(plugin_detail::MakePluginError(
                    ErrorCode::InvalidArgument, "invalid plugin 'sha256' hex digest", out.count));
            }
            entry.hasSha256 = true;
        }

        StringView capSlice{};
        const plugin_detail::FieldStatus capSt =
            plugin_detail::FindObjectField(elem, StringView("requiredCapabilities"), capSlice);
        if (capSt == plugin_detail::FieldStatus::Malformed) {
            return Result<WindowsPluginManifest>::Failure(plugin_detail::MakePluginError(
                ErrorCode::IncompatibleContent, "malformed plugin 'requiredCapabilities' field", out.count));
        }
        if (capSt == plugin_detail::FieldStatus::Found && !plugin_detail::IsNullSlice(capSlice)) {
            uint32_t reqCaps = 0u;
            if (!plugin_detail::ParseU32Slice(capSlice, reqCaps)) {
                return Result<WindowsPluginManifest>::Failure(plugin_detail::MakePluginError(
                    ErrorCode::InvalidArgument, "invalid plugin 'requiredCapabilities' integer", out.count));
            }
            entry.requiredCapabilities = reqCaps;
        }

        out.entries[out.count++] = entry;

        cur.SkipWs();
        if (cur.Eof()) {
            return Result<WindowsPluginManifest>::Failure(plugin_detail::MakePluginError(
                ErrorCode::IncompatibleContent, "unterminated plugins[] array", out.count));
        }
        if (cur.Peek() == ']') {
            ++cur.pos;
            cur.SkipWs();
            if (!cur.Eof()) {
                return Result<WindowsPluginManifest>::Failure(plugin_detail::MakePluginError(
                    ErrorCode::IncompatibleContent, "trailing characters after plugins[] array", out.count));
            }
            return Result<WindowsPluginManifest>::Success(out);
        }
        if (cur.Peek() != ',') {
            return Result<WindowsPluginManifest>::Failure(plugin_detail::MakePluginError(
                ErrorCode::IncompatibleContent, "expected ',' or ']' in plugins[] array", out.count));
        }
        ++cur.pos;
    }
}

[[nodiscard]] inline bool SameWindowsPluginManifest(const WindowsPluginManifest& a,
                                                    const WindowsPluginManifest& b) noexcept {
    if (a.present != b.present || a.count != b.count) {
        return false;
    }
    for (uint32_t i = 0u; i < a.count; ++i) {
        if (strcmp(a.entries[i].id, b.entries[i].id) != 0 ||
            strcmp(a.entries[i].path, b.entries[i].path) != 0 ||
            strcmp(a.entries[i].symbol, b.entries[i].symbol) != 0 ||
            a.entries[i].hasSha256 != b.entries[i].hasSha256 ||
            a.entries[i].requiredCapabilities != b.entries[i].requiredCapabilities ||
            (a.entries[i].hasSha256 && a.entries[i].expectedSha256 != b.entries[i].expectedSha256)) {
            return false;
        }
    }
    return true;
}

// Unloads all loaded plugins in strict reverse order (LIFO), revoking host tokens and closing OS
// library handles via Wave 3 NovaDynamicPlugin_Close. Guards against unloaded/corrupt handles and
// out-of-range counts. Safe to call multiple times (idempotent).
inline void UnloadWindowsPluginSession(WindowsPluginSession*& session, AllocatorContext allocator,
                                       WindowsPluginUnloadReport* outReport = nullptr) noexcept {
    if (outReport != nullptr) {
        *outReport = WindowsPluginUnloadReport{};
    }
    if (session == nullptr) {
        return;
    }
    const uint32_t count =
        session->loadedCount <= kMaxWindowsManifestPlugins ? session->loadedCount : kMaxWindowsManifestPlugins;
    for (uint32_t i = count; i > 0u; --i) {
        WindowsLoadedPluginSlot& slot = session->slots[i - 1u];
        const bool handleOpen = IsWindowsPluginHandleOpen(slot.library);
        if (!slot.active && !handleOpen) {
            continue;
        }
        NovaExtensionHost_RevokeToken(&slot.host, &slot.token);
        if (!handleOpen) {
            if (outReport != nullptr) {
                ++outReport->failedCount;
            }
            slot.library = NovaDynamicLibrary{};
            slot.active = false;
            slot.id[0] = '\0';
            slot.resolvedPath[0] = '\0';
            continue;
        }
        const int32_t closeStatus = NovaDynamicPlugin_Close(&slot.library);
        if (outReport != nullptr) {
            if (closeStatus == NOVA_EXT_OK) {
                if (outReport->unloadedCount < kMaxWindowsManifestPlugins) {
                    plugin_detail::CopyBoundedCstr(outReport->unloadedIds[outReport->unloadedCount],
                                                   kMaxPluginIdBytes, slot.id);
                }
                ++outReport->unloadedCount;
            } else {
                ++outReport->failedCount;
            }
        }
        slot.active = false;
        slot.id[0] = '\0';
        slot.resolvedPath[0] = '\0';
    }
    session->loadedCount = 0u;
    if (allocator.IsValid()) {
        (void)allocator.DeallocateRaw(session, sizeof(WindowsPluginSession), alignof(WindowsPluginSession));
    }
    session = nullptr;
}

// Loads and negotiates all entries in `manifest` relative to `packageDir` using Wave 3
// `NovaDynamicPlugin_LoadIntoHost` (which enforces relative path, duplicate plugin_id, and
// built-in FIPS 180-4 SHA-256 preflight BEFORE LoadLibraryW).
// On ANY failure, rolls back all previously loaded plugins in reverse order (zero leaked DLL handles).
[[nodiscard]] inline Result<void> LoadWindowsPluginSession(const WindowsPluginManifest& manifest,
                                                           StringView packageDir, AllocatorContext allocator,
                                                           WindowsPluginSession*& outSession,
                                                           int32_t& outLastStatus,
                                                           char* outDiag, size_t outDiagCap) noexcept {
    outLastStatus = NOVA_EXT_OK;
    if (outDiag != nullptr && outDiagCap > 0u) {
        outDiag[0] = '\0';
    }
    if (!manifest.present || manifest.count == 0u) {
        if (outSession != nullptr) {
            if (!allocator.IsValid()) {
                outLastStatus = NOVA_EXT_ERR_INVALID_ARGUMENT;
                plugin_detail::CopyBoundedCstr(outDiag, outDiagCap,
                                               "invalid allocator unloading previous plugin session");
                return Result<void>::Failure(plugin_detail::MakePluginError(
                    ErrorCode::InvalidArgument, "invalid allocator for plugin session unload", 9u));
            }
            UnloadWindowsPluginSession(outSession, allocator);
        }
        plugin_detail::CopyBoundedCstr(outDiag, outDiagCap, "none");
        return Result<void>::Success();
    }
    if (manifest.count > kMaxWindowsManifestPlugins) {
        outLastStatus = NOVA_EXT_ERR_OUT_OF_CAPACITY;
        plugin_detail::CopyBoundedCstr(outDiag, outDiagCap, "plugin manifest count exceeds maximum capacity");
        return Result<void>::Failure(plugin_detail::MakePluginError(
            ErrorCode::OutOfCapacity, "plugin manifest count exceeds maximum capacity", manifest.count));
    }
    if (!allocator.IsValid() || !ValidateWindowsPluginPackageDir(packageDir)) {
        outLastStatus = NOVA_EXT_ERR_INVALID_ARGUMENT;
        plugin_detail::CopyBoundedCstr(outDiag, outDiagCap, "invalid allocator or packageDir for plugin load");
        return Result<void>::Failure(
            plugin_detail::MakePluginError(ErrorCode::InvalidArgument, "invalid plugin loader arguments", 10u));
    }

    // Structural preflight over all entries BEFORE unloading an existing session or touching the OS loader.
    StringView validatedIds[kMaxWindowsManifestPlugins]{};
    StringView validatedPaths[kMaxWindowsManifestPlugins]{};
    StringView validatedSymbols[kMaxWindowsManifestPlugins]{};
    for (uint32_t i = 0u; i < manifest.count; ++i) {
        const WindowsPluginManifestEntry& entry = manifest.entries[i];
        StringView idView{};
        StringView pathView{};
        StringView symView{};
        if (!plugin_detail::BoundedCstrView(entry.id, sizeof(entry.id), idView) ||
            !ValidateWindowsPluginId(idView) ||
            !plugin_detail::BoundedCstrView(entry.path, sizeof(entry.path), pathView) ||
            !ValidateWindowsPluginRelativePath(pathView) ||
            !plugin_detail::BoundedCstrView(entry.symbol, sizeof(entry.symbol), symView) ||
            (!symView.IsEmpty() && !ValidateWindowsPluginSymbol(symView))) {
            outLastStatus = NOVA_EXT_ERR_VALIDATION_FAILED;
            plugin_detail::CopyBoundedCstr(outDiag, outDiagCap,
                                           "plugin manifest entry failed id/path/symbol validation");
            return Result<void>::Failure(
                plugin_detail::MakePluginError(ErrorCode::InvalidArgument, "unsafe plugin entry fields", i));
        }
        if (entry.hasSha256 && entry.expectedSha256.IsZero()) {
            outLastStatus = NOVA_EXT_ERR_VALIDATION_FAILED;
            plugin_detail::CopyBoundedCstr(outDiag, outDiagCap, "plugin entry has zero SHA-256 digest");
            return Result<void>::Failure(
                plugin_detail::MakePluginError(ErrorCode::InvalidArgument, "zero plugin SHA-256 digest", i));
        }
        for (uint32_t prev = 0u; prev < i; ++prev) {
            if (validatedIds[prev] == idView) {
                outLastStatus = NOVA_EXT_ERR_ALREADY_EXISTS;
                plugin_detail::CopyBoundedCstr(outDiag, outDiagCap, "duplicate plugin 'id' in manifest");
                return Result<void>::Failure(
                    plugin_detail::MakePluginError(ErrorCode::AlreadyExists, "duplicate plugin id", i));
            }
        }
        validatedIds[i] = idView;
        validatedPaths[i] = pathView;
        validatedSymbols[i] = symView;
    }

    if (outSession != nullptr) {
        UnloadWindowsPluginSession(outSession, allocator);
    }
    void* rawSession = allocator.AllocateRaw(sizeof(WindowsPluginSession), alignof(WindowsPluginSession));
    if (rawSession == nullptr) {
        outLastStatus = NOVA_EXT_ERR_OUT_OF_MEMORY;
        plugin_detail::CopyBoundedCstr(outDiag, outDiagCap, "OOM allocating WindowsPluginSession");
        return Result<void>::Failure(
            plugin_detail::MakePluginError(ErrorCode::OutOfMemory, "OOM allocating WindowsPluginSession", 11u));
    }
    memset(rawSession, 0, sizeof(WindowsPluginSession));
    auto* session = static_cast<WindowsPluginSession*>(rawSession);

    NovaExtensionHostProfile hostProfile{};
    NovaExtensionHost_FillDefaultProfile(&hostProfile);

    for (uint32_t i = 0u; i < manifest.count; ++i) {
        const WindowsPluginManifestEntry& entry = manifest.entries[i];
        const StringView idView = validatedIds[i];
        const StringView pathView = validatedPaths[i];
        const StringView symView = validatedSymbols[i];

        WindowsLoadedPluginSlot& slot = session->slots[i];
        slot = WindowsLoadedPluginSlot{};
        if (!plugin_detail::JoinPath(slot.resolvedPath, sizeof(slot.resolvedPath), packageDir, pathView)) {
            UnloadWindowsPluginSession(session, allocator);
            outLastStatus = NOVA_EXT_ERR_INVALID_ARGUMENT;
            plugin_detail::CopyBoundedCstr(outDiag, outDiagCap, "resolved plugin path exceeds capacity");
            return Result<void>::Failure(
                plugin_detail::MakePluginError(ErrorCode::InvalidArgument, "resolved plugin path too long", i));
        }
        plugin_detail::CopyBounded(slot.id, sizeof(slot.id), idView);

        NovaExtensionHost_Init(&slot.host);
        NovaExtensionToken* tok = NovaExtensionHost_IssueToken(&slot.host, &slot.token);
        NovaExtensionInitInfo initInfo{};
        NovaExtensionHost_FillInitInfo(&slot.host, tok, &initInfo);

        NovaPluginContract contract{};
        contract.struct_size = static_cast<uint32_t>(sizeof(contract));
        contract.min_host_abi = {NOVA_EXT_ABI_MAJOR, 0u};
        contract.max_host_abi = {NOVA_EXT_ABI_MAJOR, NOVA_EXT_ABI_MINOR};
        contract.required_capabilities = entry.requiredCapabilities;
        contract.optional_features = 0u;

        char expectedShaHex[65]{};
        NovaDynamicPluginSpec spec{};
        spec.struct_size = static_cast<uint32_t>(sizeof(spec));
        spec.library_path = pathView.Data();
        spec.library_path_len = static_cast<uint32_t>(pathView.Size());
        spec.base_dir = packageDir.Data();
        spec.base_dir_len = static_cast<uint32_t>(packageDir.Size());
        spec.flags = NOVA_DYNAMIC_FLAG_REQUIRE_RELATIVE_PATH;
        spec.plugin_id = slot.id;
        spec.plugin_id_len = static_cast<uint32_t>(idView.Size());
        if (!symView.IsEmpty()) {
            spec.entry_symbol = symView.Data();
            spec.entry_symbol_len = static_cast<uint32_t>(symView.Size());
        }
        if (entry.hasSha256) {
            plugin_detail::FormatDigestHex64Lower(entry.expectedSha256, expectedShaHex);
            spec.expected_sha256 = expectedShaHex;
            spec.expected_sha256_len = 64u;
            spec.flags |= NOVA_DYNAMIC_FLAG_REQUIRE_SHA256;
        }

        const int32_t loadStatus = NovaDynamicPlugin_LoadIntoHost(
            &slot.host, &initInfo, &hostProfile, &contract, &spec, &slot.library, &slot.negotiation);
        if (loadStatus != NOVA_EXT_OK) {
            outLastStatus = loadStatus;
            const char* diagSrc = slot.negotiation.diagnostic[0] != '\0'
                                      ? slot.negotiation.diagnostic
                                      : NovaDynamicPlugin_Diagnostic(&slot.library);
            if (diagSrc != nullptr && diagSrc[0] != '\0') {
                plugin_detail::CopyBoundedCstr(outDiag, outDiagCap, diagSrc);
            } else {
                plugin_detail::CopyBoundedCstr(outDiag, outDiagCap, "native DLL plugin load/negotiation failed");
            }
            NovaExtensionHost_RevokeToken(&slot.host, &slot.token);
            UnloadWindowsPluginSession(session, allocator);
            const ErrorCode errCode =
                (loadStatus == NOVA_EXT_ERR_VALIDATION_FAILED) ? ErrorCode::IncompatibleContent
                : (loadStatus == NOVA_EXT_ERR_ALREADY_EXISTS)  ? ErrorCode::AlreadyExists
                : (loadStatus == NOVA_EXT_ERR_INVALID_ENCODING) ? ErrorCode::InvalidEncoding
                : (loadStatus == NOVA_EXT_ERR_NOT_FOUND || loadStatus == NOVA_EXT_ERR_LOAD_FAILED)
                    ? ErrorCode::NotFound
                    : ErrorCode::InvalidState;
            return Result<void>::Failure(plugin_detail::MakePluginError(
                errCode, outDiag != nullptr && outDiag[0] != '\0' ? outDiag : "plugin load failed", i));
        }

        slot.active = true;
        session->loadedCount = i + 1u;
    }

    outSession = session;
    outLastStatus = NOVA_EXT_OK;
    if (outDiag != nullptr && outDiagCap > 0u) {
        snprintf(outDiag, outDiagCap, "loaded %u plugin(s)", static_cast<unsigned>(session->loadedCount));
    }
    return Result<void>::Success();
}

} // namespace nova::windows
