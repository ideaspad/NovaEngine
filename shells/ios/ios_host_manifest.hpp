#pragma once

// Portable zero-STL, zero-ObjC++ iOS host startup manifest parser, validator, and diagnostic
// formatter (Wave 6 iOS / Metal Host Manifest Parity with Windows DX12 & Android).
//
// Supports:
//   - Optional `runtime.workerThreads` (0..8 or "auto"), clamped deterministically to
//     [0, min(max(hwConcurrency - 1, 0), 8)].
//   - Optional `ui.defaultTheme`, `ui.themesJson`, `ui.themes`, `uiThemesJson`, and
//     `runtime2d.uiThemesJson`, plus `ui/themes.json` document validation (safe theme IDs
//     and safe relative paths).
//   - Optional `plugins[]` with strict iOS App Store static-only policy:
//     * Rejects ANY dynamic runtime plugin path (`.dylib`, `.so`, `.dll`, `.framework`, etc.)
//       or dynamic linkage fail-closed with ErrorCode::UnsupportedPlatform (matching Wave 3
//       nova_extension_loader.c NOVA_EXT_ERR_UNSUPPORTED on TARGET_OS_IPHONE).
//     * Permits declared static built-in plugin entries with validated ID, symbol, ABI, and
//       capability metadata.
//   - Zero-allocation deterministic startup diagnostic line formatting
//     (`FormatIosHostManifestDiagnosticLine`).
//
// Strictly zero-STL (ADR-0012): uses only C standard headers, <type_traits>, and Foundation
// Error/Result/StringView primitives. Safe on Windows/Linux/macOS/iOS without Objective-C++.

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <type_traits>

#include "sequence/error.hpp"
#include "text/string_view.hpp"

namespace nova::ios_host {

inline constexpr int32_t kIosWorkerPolicyAuto = -1;
inline constexpr int32_t kIosWorkerPolicyInlineZero = 0;
inline constexpr int32_t kIosMaxWorkerThreads = 8;
inline constexpr int32_t kIosDefaultWorkerThreads = 2;

inline constexpr size_t kMaxIosThemeIdBytes = 64u;
inline constexpr size_t kMaxIosThemesJsonPathBytes = 256u;
inline constexpr uint32_t kMaxIosThemesInFile = 32u;

inline constexpr uint32_t kMaxIosStaticPlugins = 16u;
inline constexpr size_t kMaxIosPluginIdBytes = 64u;
inline constexpr size_t kMaxIosPluginSymbolBytes = 128u;
inline constexpr size_t kMaxIosDiagnosticBytes = 256u;

// Matches engine/extension/nova_extension_api.h (NOVA_EXT_ABI_MAJOR / MINOR & default caps).
inline constexpr uint32_t kIosPluginAbiMajor = 1u;
inline constexpr uint32_t kIosPluginAbiMinor = 0u;
inline constexpr uint32_t kIosDefaultPluginCapabilities = (1u << 0) | (1u << 2);

enum class IosManifestStatus : uint8_t {
    Ok = 0u,
    MalformedJson = 1u,
    InvalidWorkerThreads = 2u,
    InvalidThemeId = 3u,
    InvalidThemesJsonPath = 4u,
    ConflictingThemesJsonPath = 5u,
    InvalidThemesJsonDocument = 6u,
    DefaultThemeNotFoundInThemesJson = 7u,
    InvalidPluginsArray = 8u,
    TooManyPlugins = 9u,
    InvalidPluginId = 10u,
    DuplicatePluginId = 11u,
    DynamicPluginUnsupported = 12u,
    InvalidPluginLinkage = 13u,
    InvalidPluginSymbol = 14u,
    InvalidPluginAbi = 15u,
    InvalidPluginCapabilities = 16u,
    ManifestMismatch = 17u,
};

[[nodiscard]] inline const char* IosManifestStatusName(IosManifestStatus status) noexcept {
    switch (status) {
        case IosManifestStatus::Ok: return "ok";
        case IosManifestStatus::MalformedJson: return "malformed_json";
        case IosManifestStatus::InvalidWorkerThreads: return "invalid_worker_threads";
        case IosManifestStatus::InvalidThemeId: return "invalid_theme_id";
        case IosManifestStatus::InvalidThemesJsonPath: return "invalid_themes_json_path";
        case IosManifestStatus::ConflictingThemesJsonPath: return "conflicting_themes_json_path";
        case IosManifestStatus::InvalidThemesJsonDocument: return "invalid_themes_json_document";
        case IosManifestStatus::DefaultThemeNotFoundInThemesJson: return "default_theme_not_found";
        case IosManifestStatus::InvalidPluginsArray: return "invalid_plugins_array";
        case IosManifestStatus::TooManyPlugins: return "too_many_plugins";
        case IosManifestStatus::InvalidPluginId: return "invalid_plugin_id";
        case IosManifestStatus::DuplicatePluginId: return "duplicate_plugin_id";
        case IosManifestStatus::DynamicPluginUnsupported: return "dynamic_plugin_unsupported";
        case IosManifestStatus::InvalidPluginLinkage: return "invalid_plugin_linkage";
        case IosManifestStatus::InvalidPluginSymbol: return "invalid_plugin_symbol";
        case IosManifestStatus::InvalidPluginAbi: return "invalid_plugin_abi";
        case IosManifestStatus::InvalidPluginCapabilities: return "invalid_plugin_capabilities";
        case IosManifestStatus::ManifestMismatch: return "manifest_mismatch";
        default: return "unknown";
    }
}

[[nodiscard]] constexpr ErrorCode IosManifestStatusToErrorCode(IosManifestStatus status) noexcept {
    switch (status) {
        case IosManifestStatus::Ok: return ErrorCode::Ok;
        case IosManifestStatus::DynamicPluginUnsupported: return ErrorCode::UnsupportedPlatform;
        case IosManifestStatus::InvalidPluginAbi: return ErrorCode::VersionMismatch;
        case IosManifestStatus::DuplicatePluginId: return ErrorCode::DuplicateKey;
        case IosManifestStatus::TooManyPlugins: return ErrorCode::OutOfCapacity;
        case IosManifestStatus::MalformedJson:
        case IosManifestStatus::ConflictingThemesJsonPath:
        case IosManifestStatus::InvalidThemesJsonDocument:
        case IosManifestStatus::DefaultThemeNotFoundInThemesJson:
        case IosManifestStatus::ManifestMismatch:
            return ErrorCode::IncompatibleContent;
        default:
            return ErrorCode::InvalidArgument;
    }
}

struct IosWorkerThreadConfig {
    bool hasRuntimeBlock = false;
    bool hasWorkerThreads = false;
    int32_t requestedPolicy = kIosDefaultWorkerThreads;
    uint32_t effectiveWorkers = 0u;
    uint32_t hardwareConcurrency = 0u;
    bool clampedForPlatform = false;
    bool valid = false;
};

struct IosUiThemeConfig {
    bool hasUiBlock = false;
    bool hasDefaultTheme = false;
    bool hasThemesJson = false;
    bool hasInlineThemes = false;
    bool themesJsonValidated = false;
    bool valid = true;
    uint32_t validatedThemeCount = 0u;
    char defaultTheme[kMaxIosThemeIdBytes]{};
    char themesJsonPath[kMaxIosThemesJsonPathBytes]{};
};

struct IosStaticPluginEntry {
    char id[kMaxIosPluginIdBytes]{};
    char symbol[kMaxIosPluginSymbolBytes]{};
    uint32_t abiMajor = kIosPluginAbiMajor;
    uint32_t abiMinor = kIosPluginAbiMinor;
    uint32_t minAbiMinor = 0u;
    uint32_t maxAbiMinor = kIosPluginAbiMinor;
    uint32_t requiredCapabilities = kIosDefaultPluginCapabilities;
    bool isBuiltinStatic = true;
};

struct IosStaticPluginManifest {
    bool present = false;
    bool valid = true;
    bool dynamicPluginRejected = false;
    uint32_t abiMajor = kIosPluginAbiMajor;
    uint32_t count = 0u;
    IosStaticPluginEntry entries[kMaxIosStaticPlugins]{};
};

struct IosHostManifestConfig {
    bool parsedOk = false;
    IosManifestStatus status = IosManifestStatus::Ok;
    ErrorCode errorCode = ErrorCode::Ok;
    uint32_t errorIndex = 0u;
    IosWorkerThreadConfig workers{};
    IosUiThemeConfig uiTheme{};
    IosStaticPluginManifest plugins{};
    char diagnostic[kMaxIosDiagnosticBytes]{};

    [[nodiscard]] bool IsOk() const noexcept {
        return parsedOk && status == IosManifestStatus::Ok && errorCode == ErrorCode::Ok;
    }
};

struct IosHostManifestDiagnostics {
    bool manifestParsed = false;
    bool workerFromManifest = false;
    int32_t requestedWorkerPolicy = kIosDefaultWorkerThreads;
    uint32_t activeWorkers = 0u;
    uint32_t hardwareConcurrency = 0u;
    bool workerClamped = false;
    bool uiThemeConfigured = false;
    bool uiThemeMounted = false;
    char defaultTheme[kMaxIosThemeIdBytes]{};
    char themesJsonPath[kMaxIosThemesJsonPathBytes]{};
    bool pluginManifestPresent = false;
    bool dynamicPluginRejected = false;
    uint32_t staticPluginsDeclared = 0u;
    uint32_t staticPluginsRegistered = 0u;
    IosManifestStatus status = IosManifestStatus::Ok;
    ErrorCode errorCode = ErrorCode::Ok;
    char diagnostic[kMaxIosDiagnosticBytes]{};
};

static_assert(std::is_trivially_destructible_v<IosHostManifestConfig>,
              "IosHostManifestConfig must hold zero heap allocations");
static_assert(std::is_trivially_destructible_v<IosHostManifestDiagnostics>,
              "IosHostManifestDiagnostics must hold zero heap allocations");

namespace manifest_detail {

inline constexpr uint32_t kMaxJsonDepth = 32u;

inline void CopyStrBounded(char* dst, size_t cap, const char* src, size_t len) noexcept {
    if (dst == nullptr || cap == 0u) return;
    if (src == nullptr || len == 0u) {
        dst[0] = '\0';
        return;
    }
    const size_t n = len < (cap - 1u) ? len : (cap - 1u);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

inline void CopyCstrBounded(char* dst, size_t cap, const char* src) noexcept {
    CopyStrBounded(dst, cap, src, src != nullptr ? strlen(src) : 0u);
}

[[nodiscard]] constexpr bool IsAsciiAlpha(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

[[nodiscard]] constexpr bool IsAsciiAlnum(char c) noexcept {
    return IsAsciiAlpha(c) || (c >= '0' && c <= '9');
}

[[nodiscard]] constexpr char ToAsciiLower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

[[nodiscard]] constexpr int HexDigit(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

[[nodiscard]] inline bool EndsWithAsciiInsensitive(const char* str, size_t len, const char* suffix) noexcept {
    if (str == nullptr || suffix == nullptr) return false;
    const size_t sufLen = strlen(suffix);
    if (sufLen == 0u || len < sufLen) return false;
    const size_t start = len - sufLen;
    for (size_t i = 0u; i < sufLen; ++i) {
        if (ToAsciiLower(str[start + i]) != ToAsciiLower(suffix[i])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline bool ContainsAsciiInsensitive(const char* str, size_t len, const char* needle) noexcept {
    if (str == nullptr || needle == nullptr) return false;
    const size_t nLen = strlen(needle);
    if (nLen == 0u || len < nLen) return false;
    for (size_t i = 0u; i + nLen <= len; ++i) {
        bool match = true;
        for (size_t j = 0u; j < nLen; ++j) {
            if (ToAsciiLower(str[i + j]) != ToAsciiLower(needle[j])) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

struct JsonCursor {
    const char* data = nullptr;
    size_t size = 0u;
    size_t pos = 0u;

    JsonCursor(const char* d, size_t s) noexcept : data(d), size(s), pos(0u) {}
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
    if (cur.Eof() || cur.Peek() != '"') return false;
    ++cur.pos;
    while (!cur.Eof()) {
        const unsigned char c = static_cast<unsigned char>(cur.data[cur.pos++]);
        if (c == '"') return true;
        if (c < 0x20u) return false;
        if (c == '\\') {
            if (cur.Eof()) return false;
            const char esc = cur.data[cur.pos++];
            if (esc == '"' || esc == '\\' || esc == '/' || esc == 'b' || esc == 'f' ||
                esc == 'n' || esc == 'r' || esc == 't') {
                continue;
            }
            if (esc == 'u') {
                if (cur.pos + 4u > cur.size) return false;
                for (size_t i = 0u; i < 4u; ++i) {
                    if (HexDigit(cur.data[cur.pos++]) < 0) return false;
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
    if (out != nullptr && cap > 0u) out[0] = '\0';
    if (cur.Eof() || cur.Peek() != '"') return false;
    ++cur.pos;
    auto emit = [&](char ch) noexcept -> bool {
        if (out == nullptr || outLen + 1u >= cap) return false;
        out[outLen++] = ch;
        out[outLen] = '\0';
        return true;
    };
    while (!cur.Eof()) {
        const unsigned char c = static_cast<unsigned char>(cur.data[cur.pos++]);
        if (c == '"') return true;
        if (c < 0x20u) return false;
        if (c == '\\') {
            if (cur.Eof()) return false;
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
                    if (cur.pos + 4u > cur.size) return false;
                    uint32_t cp = 0u;
                    for (size_t i = 0u; i < 4u; ++i) {
                        const int d = HexDigit(cur.data[cur.pos++]);
                        if (d < 0) return false;
                        cp = (cp << 4u) | static_cast<uint32_t>(d);
                    }
                    if (cp == 0u) return false;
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
            if (!emit(static_cast<char>(c))) return false;
        }
    }
    return false;
}

[[nodiscard]] inline bool SkipNumber(JsonCursor& cur) noexcept {
    if (cur.Eof()) return false;
    if (cur.Peek() == '-') ++cur.pos;
    if (cur.Eof()) return false;
    if (cur.Peek() == '0') {
        ++cur.pos;
    } else if (cur.Peek() >= '1' && cur.Peek() <= '9') {
        while (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') ++cur.pos;
    } else {
        return false;
    }
    if (!cur.Eof() && cur.Peek() == '.') {
        ++cur.pos;
        if (cur.Eof() || cur.Peek() < '0' || cur.Peek() > '9') return false;
        while (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') ++cur.pos;
    }
    if (!cur.Eof() && (cur.Peek() == 'e' || cur.Peek() == 'E')) {
        ++cur.pos;
        if (!cur.Eof() && (cur.Peek() == '+' || cur.Peek() == '-')) ++cur.pos;
        if (cur.Eof() || cur.Peek() < '0' || cur.Peek() > '9') return false;
        while (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') ++cur.pos;
    }
    return true;
}

[[nodiscard]] inline bool SkipValue(JsonCursor& cur, uint32_t depth) noexcept {
    if (depth > kMaxJsonDepth) return false;
    cur.SkipWs();
    if (cur.Eof()) return false;
    const char c = cur.Peek();
    if (c == '"') return SkipString(cur);
    if (c == '{') {
        ++cur.pos;
        cur.SkipWs();
        if (!cur.Eof() && cur.Peek() == '}') {
            ++cur.pos;
            return true;
        }
        for (;;) {
            cur.SkipWs();
            if (!SkipString(cur)) return false;
            cur.SkipWs();
            if (cur.Eof() || cur.Peek() != ':') return false;
            ++cur.pos;
            if (!SkipValue(cur, depth + 1u)) return false;
            cur.SkipWs();
            if (cur.Eof()) return false;
            if (cur.Peek() == '}') {
                ++cur.pos;
                return true;
            }
            if (cur.Peek() != ',') return false;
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
            if (!SkipValue(cur, depth + 1u)) return false;
            cur.SkipWs();
            if (cur.Eof()) return false;
            if (cur.Peek() == ']') {
                ++cur.pos;
                return true;
            }
            if (cur.Peek() != ',') return false;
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

enum class FieldLookup : uint8_t {
    Found = 0u,
    NotFound = 1u,
    Malformed = 2u,
};

[[nodiscard]] inline FieldLookup FindObjectField(StringView obj, StringView targetKey,
                                                 StringView& outValue) noexcept {
    outValue = StringView();
    if (obj.Data() == nullptr || obj.IsEmpty()) {
        return FieldLookup::Malformed;
    }
    JsonCursor cur(obj);
    cur.SkipWs();
    if (cur.Eof() || cur.Peek() != '{') {
        return FieldLookup::Malformed;
    }
    ++cur.pos;
    cur.SkipWs();
    if (!cur.Eof() && cur.Peek() == '}') {
        ++cur.pos;
        cur.SkipWs();
        return cur.Eof() ? FieldLookup::NotFound : FieldLookup::Malformed;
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
            if (!SkipString(cur)) return FieldLookup::Malformed;
            keyLen = 0u;
        }
        cur.SkipWs();
        if (cur.Eof() || cur.Peek() != ':') return FieldLookup::Malformed;
        ++cur.pos;
        cur.SkipWs();
        const size_t valStart = cur.pos;
        if (!SkipValue(cur, 1u)) return FieldLookup::Malformed;
        const size_t valEnd = cur.pos;
        if (parsedKey && StringView(keyBuf, keyLen) == targetKey) {
            if (found) return FieldLookup::Malformed;
            found = true;
            outValue = StringView(cur.data + valStart, valEnd - valStart);
        }
        cur.SkipWs();
        if (cur.Eof()) return FieldLookup::Malformed;
        if (cur.Peek() == '}') {
            ++cur.pos;
            cur.SkipWs();
            if (!cur.Eof()) return FieldLookup::Malformed;
            return found ? FieldLookup::Found : FieldLookup::NotFound;
        }
        if (cur.Peek() != ',') return FieldLookup::Malformed;
        ++cur.pos;
    }
}

[[nodiscard]] inline bool IsJsonNull(StringView slice) noexcept {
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
    if (!ParseStringInto(cur, out, cap, outLen)) return false;
    cur.SkipWs();
    return cur.Eof();
}

[[nodiscard]] inline bool ParseBoolSlice(StringView slice, bool& out) noexcept {
    JsonCursor cur(slice);
    cur.SkipWs();
    if (cur.pos + 4u <= cur.size && memcmp(cur.data + cur.pos, "true", 4u) == 0) {
        cur.pos += 4u;
        cur.SkipWs();
        if (!cur.Eof()) return false;
        out = true;
        return true;
    }
    if (cur.pos + 5u <= cur.size && memcmp(cur.data + cur.pos, "false", 5u) == 0) {
        cur.pos += 5u;
        cur.SkipWs();
        if (!cur.Eof()) return false;
        out = false;
        return true;
    }
    return false;
}

[[nodiscard]] inline bool ParseU32Slice(StringView slice, uint32_t& out) noexcept {
    JsonCursor cur(slice);
    cur.SkipWs();
    if (cur.Eof() || cur.Peek() < '0' || cur.Peek() > '9') return false;
    uint64_t v = 0u;
    if (cur.Peek() == '0') {
        ++cur.pos;
        if (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') return false;
    } else {
        while (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') {
            v = v * 10u + static_cast<uint64_t>(cur.Peek() - '0');
            if (v > UINT32_MAX) return false;
            ++cur.pos;
        }
    }
    cur.SkipWs();
    if (!cur.Eof()) return false;
    out = static_cast<uint32_t>(v);
    return true;
}

struct LineBuilder {
    char* out = nullptr;
    size_t capacity = 0u;
    size_t total = 0u;

    void Append(const char* text) noexcept {
        if (text == nullptr) return;
        const size_t len = strlen(text);
        if (out != nullptr && capacity > 0u && total < capacity - 1u) {
            const size_t avail = (capacity - 1u) - total;
            const size_t copy = len < avail ? len : avail;
            memcpy(out + total, text, copy);
        }
        total += len;
    }

    void AppendChar(char c) noexcept {
        if (out != nullptr && capacity > 0u && total < capacity - 1u) {
            out[total] = c;
        }
        ++total;
    }

    void AppendU32(uint32_t value) noexcept {
        char buf[16]{};
        snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(value));
        Append(buf);
    }

    void AppendI32(int32_t value) noexcept {
        char buf[16]{};
        snprintf(buf, sizeof(buf), "%d", static_cast<int>(value));
        Append(buf);
    }

    void Finish() noexcept {
        if (out != nullptr && capacity > 0u) {
            const size_t end = total < capacity - 1u ? total : capacity - 1u;
            out[end] = '\0';
        }
    }
};

// Note: `staticLiteralMsg` MUST have static storage duration so Error::message never dangles.
[[nodiscard]] inline Result<void> FailConfig(IosHostManifestConfig& cfg, IosManifestStatus status,
                                             uint32_t idx, const char* staticLiteralMsg) noexcept {
    cfg.parsedOk = false;
    cfg.status = status;
    cfg.errorCode = IosManifestStatusToErrorCode(status);
    cfg.errorIndex = idx;
    CopyCstrBounded(cfg.diagnostic, sizeof(cfg.diagnostic), staticLiteralMsg);
    return Result<void>::Failure(Error{cfg.errorCode, StringView("iOS.HostManifest"),
                                       StringView(staticLiteralMsg), idx});
}

} // namespace manifest_detail

// ---------------------------------------------------------------------------
// Strict validators (parity with Windows DX12 Waves 2/4 and Android Wave 5)
// ---------------------------------------------------------------------------

[[nodiscard]] inline bool ValidateIosUiThemeId(const char* themeId, size_t len) noexcept {
    if (themeId == nullptr || len == 0u || len >= kMaxIosThemeIdBytes) {
        return false;
    }
    if (!manifest_detail::IsAsciiAlnum(themeId[0])) {
        return false;
    }
    for (size_t i = 0u; i < len; ++i) {
        const char c = themeId[i];
        if (!manifest_detail::IsAsciiAlnum(c) && c != '.' && c != '_' && c != '-') {
            return false;
        }
        if (c == '.' && i + 1u < len && themeId[i + 1u] == '.') {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline bool ValidateIosSafeRelativePath(const char* relPath, size_t len) noexcept {
    if (relPath == nullptr || len == 0u || len >= kMaxIosThemesJsonPathBytes) {
        return false;
    }
    if (relPath[0] == '/' || relPath[0] == '\\') {
        return false;
    }
    size_t segStart = 0u;
    for (size_t i = 0u; i <= len; ++i) {
        const char c = (i < len) ? relPath[i] : '/';
        if (c == '\\' || c == ':' || c == '\0' || static_cast<unsigned char>(c) < 0x20u) {
            return false;
        }
        if (c == '/') {
            const size_t segLen = i - segStart;
            if (segLen == 0u) return false;
            if (segLen == 1u && relPath[segStart] == '.') return false;
            if (segLen == 2u && relPath[segStart] == '.' && relPath[segStart + 1u] == '.') return false;
            segStart = i + 1u;
        }
    }
    return true;
}

[[nodiscard]] inline bool ValidateIosPluginId(const char* pluginId, size_t len) noexcept {
    if (pluginId == nullptr || len == 0u || len >= kMaxIosPluginIdBytes) {
        return false;
    }
    if (!manifest_detail::IsAsciiAlnum(pluginId[0])) {
        return false;
    }
    for (size_t i = 0u; i < len; ++i) {
        const char c = pluginId[i];
        if (!manifest_detail::IsAsciiAlnum(c) && c != '.' && c != '_' && c != '-') {
            return false;
        }
        if (c == '.' && i + 1u < len && pluginId[i + 1u] == '.') {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline bool ValidateIosPluginSymbol(const char* symbol, size_t len) noexcept {
    if (symbol == nullptr || len == 0u || len >= kMaxIosPluginSymbolBytes) {
        return false;
    }
    if (!manifest_detail::IsAsciiAlpha(symbol[0]) && symbol[0] != '_') {
        return false;
    }
    for (size_t i = 1u; i < len; ++i) {
        const char c = symbol[i];
        if (!manifest_detail::IsAsciiAlnum(c) && c != '_') {
            return false;
        }
    }
    return true;
}

// Detects dynamic native library extensions forbidden on iOS App Store builds.
[[nodiscard]] inline bool HasForbiddenIosDynamicLibraryExtension(const char* path, size_t len) noexcept {
    if (path == nullptr || len == 0u) return false;
    if (manifest_detail::EndsWithAsciiInsensitive(path, len, ".dylib") ||
        manifest_detail::EndsWithAsciiInsensitive(path, len, ".so") ||
        manifest_detail::EndsWithAsciiInsensitive(path, len, ".dll") ||
        manifest_detail::EndsWithAsciiInsensitive(path, len, ".framework") ||
        manifest_detail::ContainsAsciiInsensitive(path, len, ".framework/") ||
        manifest_detail::ContainsAsciiInsensitive(path, len, ".so.")) {
        return true;
    }
    return false;
}

// Parses standalone JSON value for runtime.workerThreads (exact integer 0..8 or "auto").
[[nodiscard]] inline bool ParseIosWorkerThreadsValue(StringView valueJson, int32_t& outPolicy) noexcept {
    outPolicy = 0;
    if (valueJson.Data() == nullptr || valueJson.IsEmpty()) return false;
    manifest_detail::JsonCursor cur(valueJson);
    cur.SkipWs();
    if (cur.Eof()) return false;
    const char first = cur.Peek();
    if (first == '"') {
        char buf[16]{};
        size_t strLen = 0u;
        if (!manifest_detail::ParseStringInto(cur, buf, sizeof(buf), strLen)) return false;
        cur.SkipWs();
        if (!cur.Eof() || StringView(buf, strLen) != StringView("auto")) return false;
        outPolicy = kIosWorkerPolicyAuto;
        return true;
    }
    if (first >= '0' && first <= '9') {
        int32_t val = 0;
        if (first == '0') {
            ++cur.pos;
            if (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') return false;
            val = 0;
        } else {
            while (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') {
                const int32_t d = static_cast<int32_t>(cur.Peek() - '0');
                if (val > 1000) return false;
                val = val * 10 + d;
                ++cur.pos;
            }
        }
        cur.SkipWs();
        if (!cur.Eof() || val < 0 || val > kIosMaxWorkerThreads) return false;
        outPolicy = val;
        return true;
    }
    return false;
}

// Clamps iOS worker count deterministically to [0, min(max(hwConcurrency - 1, 0), 8)].
[[nodiscard]] inline bool ResolveIosWorkerPolicy(int32_t policy, uint32_t hardwareConcurrency,
                                                 IosWorkerThreadConfig& outResolved) noexcept {
    if (policy < kIosWorkerPolicyAuto || policy > kIosMaxWorkerThreads) {
        outResolved.valid = false;
        return false;
    }
    outResolved.requestedPolicy = policy;
    outResolved.hardwareConcurrency = hardwareConcurrency;
    outResolved.valid = true;

    const uint32_t available = hardwareConcurrency > 1u ? (hardwareConcurrency - 1u) : 0u;
    const uint32_t maxCap = static_cast<uint32_t>(kIosMaxWorkerThreads);
    const uint32_t capped = available > maxCap ? maxCap : available;

    if (policy == kIosWorkerPolicyAuto) {
        outResolved.effectiveWorkers = capped;
        outResolved.clampedForPlatform = (available > maxCap) || (hardwareConcurrency <= 1u);
    } else if (policy == kIosWorkerPolicyInlineZero) {
        outResolved.effectiveWorkers = 0u;
        outResolved.clampedForPlatform = false;
    } else {
        const uint32_t req = static_cast<uint32_t>(policy);
        outResolved.effectiveWorkers = req > capped ? capped : req;
        outResolved.clampedForPlatform = (req > capped);
    }
    return true;
}

// Extracts top-level `"ui"` JSON object slice for Runtime2D theme auto-mount.
[[nodiscard]] inline bool ExtractIosManifestUiObjectSlice(StringView manifestJson,
                                                          StringView& outUiSlice) noexcept {
    outUiSlice = StringView();
    if (manifestJson.Data() == nullptr || manifestJson.IsEmpty()) return false;
    StringView uiSlice{};
    if (manifest_detail::FindObjectField(manifestJson, StringView("ui"), uiSlice) !=
            manifest_detail::FieldLookup::Found ||
        manifest_detail::IsJsonNull(uiSlice)) {
        return false;
    }
    manifest_detail::JsonCursor cur(uiSlice);
    cur.SkipWs();
    if (cur.Eof() || cur.Peek() != '{') return false;
    outUiSlice = uiSlice;
    return true;
}

// Validates a `ui/themes.json` (or inline `ui.themes`) array of theme definitions:
// checks safe unique theme IDs and safe relative stylesheet/rcss/path fields.
[[nodiscard]] inline Result<void> ValidateIosThemesJsonDocument(StringView themesJson,
                                                                IosHostManifestConfig& inOutConfig) noexcept {
    if (themesJson.Data() == nullptr || themesJson.IsEmpty()) {
        inOutConfig.uiTheme.valid = false;
        return manifest_detail::FailConfig(inOutConfig, IosManifestStatus::InvalidThemesJsonDocument, 0u,
                                           "empty ui/themes.json document");
    }

    StringView fileDefaultSlice{};
    const auto dtSt = manifest_detail::FindObjectField(themesJson, StringView("defaultTheme"), fileDefaultSlice);
    if (dtSt == manifest_detail::FieldLookup::Malformed) {
        inOutConfig.uiTheme.valid = false;
        return manifest_detail::FailConfig(inOutConfig, IosManifestStatus::InvalidThemesJsonDocument, 0u,
                                           "malformed ui/themes.json document");
    }
    if (dtSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(fileDefaultSlice)) {
        char fileDefault[kMaxIosThemeIdBytes]{};
        size_t fileDefaultLen = 0u;
        if (!manifest_detail::ParseStringSlice(fileDefaultSlice, fileDefault, sizeof(fileDefault), fileDefaultLen) ||
            !ValidateIosUiThemeId(fileDefault, fileDefaultLen)) {
            inOutConfig.uiTheme.valid = false;
            return manifest_detail::FailConfig(inOutConfig, IosManifestStatus::InvalidThemeId, 0u,
                                               "invalid defaultTheme in ui/themes.json");
        }
        if (!inOutConfig.uiTheme.hasDefaultTheme) {
            manifest_detail::CopyStrBounded(inOutConfig.uiTheme.defaultTheme, sizeof(inOutConfig.uiTheme.defaultTheme),
                                            fileDefault, fileDefaultLen);
            inOutConfig.uiTheme.hasDefaultTheme = true;
        }
    }

    StringView themesArrSlice{};
    const auto arrSt = manifest_detail::FindObjectField(themesJson, StringView("themes"), themesArrSlice);
    if (arrSt == manifest_detail::FieldLookup::Malformed) {
        inOutConfig.uiTheme.valid = false;
        return manifest_detail::FailConfig(inOutConfig, IosManifestStatus::InvalidThemesJsonDocument, 0u,
                                           "malformed themes array in ui/themes.json");
    }
    if (arrSt == manifest_detail::FieldLookup::NotFound || manifest_detail::IsJsonNull(themesArrSlice)) {
        inOutConfig.uiTheme.valid = false;
        return manifest_detail::FailConfig(inOutConfig, IosManifestStatus::InvalidThemesJsonDocument, 0u,
                                           "ui/themes.json missing required 'themes' array");
    }

    manifest_detail::JsonCursor cur(themesArrSlice);
    cur.SkipWs();
    if (cur.Eof() || cur.Peek() != '[') {
        inOutConfig.uiTheme.valid = false;
        return manifest_detail::FailConfig(inOutConfig, IosManifestStatus::InvalidThemesJsonDocument, 0u,
                                           "ui/themes.json 'themes' must be a JSON array");
    }
    ++cur.pos;
    cur.SkipWs();

    char seenIds[kMaxIosThemesInFile][kMaxIosThemeIdBytes]{};
    uint32_t themeCount = 0u;
    bool defaultMatched = false;

    if (!cur.Eof() && cur.Peek() == ']') {
        ++cur.pos;
        cur.SkipWs();
        if (!cur.Eof()) {
            inOutConfig.uiTheme.valid = false;
            return manifest_detail::FailConfig(inOutConfig, IosManifestStatus::InvalidThemesJsonDocument, 0u,
                                               "trailing tokens after themes array in ui/themes.json");
        }
    } else {
        for (;;) {
            if (themeCount >= kMaxIosThemesInFile) {
                inOutConfig.uiTheme.valid = false;
                return manifest_detail::FailConfig(inOutConfig, IosManifestStatus::InvalidThemesJsonDocument,
                                                   themeCount, "ui/themes.json exceeds maximum theme capacity");
            }
            cur.SkipWs();
            const size_t elemStart = cur.pos;
            if (!manifest_detail::SkipValue(cur, 1u)) {
                inOutConfig.uiTheme.valid = false;
                return manifest_detail::FailConfig(inOutConfig, IosManifestStatus::InvalidThemesJsonDocument,
                                                   themeCount, "malformed theme entry in ui/themes.json");
            }
            const StringView elem(cur.data + elemStart, cur.pos - elemStart);
            manifest_detail::JsonCursor elemCur(elem);
            elemCur.SkipWs();
            if (elemCur.Eof() || elemCur.Peek() != '{') {
                inOutConfig.uiTheme.valid = false;
                return manifest_detail::FailConfig(inOutConfig, IosManifestStatus::InvalidThemesJsonDocument,
                                                   themeCount, "theme entry in ui/themes.json must be an object");
            }

            StringView idSlice{};
            char idBuf[kMaxIosThemeIdBytes]{};
            size_t idLen = 0u;
            if (manifest_detail::FindObjectField(elem, StringView("id"), idSlice) !=
                    manifest_detail::FieldLookup::Found ||
                !manifest_detail::ParseStringSlice(idSlice, idBuf, sizeof(idBuf), idLen) ||
                !ValidateIosUiThemeId(idBuf, idLen)) {
                inOutConfig.uiTheme.valid = false;
                return manifest_detail::FailConfig(inOutConfig, IosManifestStatus::InvalidThemeId, themeCount,
                                                   "invalid or missing theme 'id' in ui/themes.json");
            }
            for (uint32_t prev = 0u; prev < themeCount; ++prev) {
                if (strcmp(seenIds[prev], idBuf) == 0) {
                    inOutConfig.uiTheme.valid = false;
                    return manifest_detail::FailConfig(inOutConfig, IosManifestStatus::InvalidThemesJsonDocument,
                                                       themeCount, "duplicate theme 'id' in ui/themes.json");
                }
            }
            manifest_detail::CopyStrBounded(seenIds[themeCount], sizeof(seenIds[themeCount]), idBuf, idLen);
            if (inOutConfig.uiTheme.hasDefaultTheme && strcmp(inOutConfig.uiTheme.defaultTheme, idBuf) == 0) {
                defaultMatched = true;
            }

            // Validate any relative path fields on the theme entry (stylesheet / rcss / path / tokensPath).
            static constexpr const char* kPathKeys[] = {"stylesheet", "rcss", "path", "tokensPath"};
            for (const char* key : kPathKeys) {
                StringView pathSlice{};
                const auto pSt = manifest_detail::FindObjectField(elem, StringView(key), pathSlice);
                if (pSt == manifest_detail::FieldLookup::Malformed) {
                    inOutConfig.uiTheme.valid = false;
                    return manifest_detail::FailConfig(inOutConfig, IosManifestStatus::InvalidThemesJsonDocument,
                                                       themeCount, "malformed theme path field in ui/themes.json");
                }
                if (pSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(pathSlice)) {
                    char pathBuf[kMaxIosThemesJsonPathBytes]{};
                    size_t pathLen = 0u;
                    if (!manifest_detail::ParseStringSlice(pathSlice, pathBuf, sizeof(pathBuf), pathLen) ||
                        !ValidateIosSafeRelativePath(pathBuf, pathLen)) {
                        inOutConfig.uiTheme.valid = false;
                        return manifest_detail::FailConfig(inOutConfig, IosManifestStatus::InvalidThemesJsonPath,
                                                           themeCount, "unsafe relative theme path in ui/themes.json");
                    }
                }
            }

            ++themeCount;
            cur.SkipWs();
            if (cur.Eof()) {
                inOutConfig.uiTheme.valid = false;
                return manifest_detail::FailConfig(inOutConfig, IosManifestStatus::InvalidThemesJsonDocument,
                                                   themeCount, "unterminated themes array in ui/themes.json");
            }
            if (cur.Peek() == ']') {
                ++cur.pos;
                cur.SkipWs();
                if (!cur.Eof()) {
                    inOutConfig.uiTheme.valid = false;
                    return manifest_detail::FailConfig(inOutConfig, IosManifestStatus::InvalidThemesJsonDocument,
                                                       themeCount, "trailing tokens after themes array");
                }
                break;
            }
            if (cur.Peek() != ',') {
                inOutConfig.uiTheme.valid = false;
                return manifest_detail::FailConfig(inOutConfig, IosManifestStatus::InvalidThemesJsonDocument,
                                                   themeCount, "expected ',' or ']' in ui/themes.json themes array");
            }
            ++cur.pos;
        }
    }

    if (inOutConfig.uiTheme.hasDefaultTheme && themeCount > 0u && !defaultMatched) {
        inOutConfig.uiTheme.valid = false;
        return manifest_detail::FailConfig(inOutConfig, IosManifestStatus::DefaultThemeNotFoundInThemesJson, 0u,
                                           "ui.defaultTheme not found in ui/themes.json");
    }

    inOutConfig.uiTheme.themesJsonValidated = true;
    inOutConfig.uiTheme.validatedThemeCount = themeCount;
    inOutConfig.uiTheme.valid = true;
    return Result<void>::Success();
}

// Parses optional `runtime.workerThreads`, `ui.defaultTheme` (+ `ui.themesJson`, `ui.themes`,
// `uiThemesJson`, `runtime2d.uiThemesJson`), and static-only `plugins[]` from an iOS manifest.
// Fail-closed on malformed JSON, invalid worker policies, invalid theme IDs/paths, any dynamic
// `.dylib`/`.so`/`.dll` runtime plugin path (ErrorCode::UnsupportedPlatform), or invalid static
// plugin ABI/ID/symbol metadata.
[[nodiscard]] inline Result<void> ParseIosHostManifest(
    StringView manifestJson, IosHostManifestConfig& outConfig,
    int32_t defaultWorkerPolicy = kIosDefaultWorkerThreads,
    uint32_t hardwareConcurrency = 0u) noexcept {
    outConfig = IosHostManifestConfig{};
    if (!ResolveIosWorkerPolicy(defaultWorkerPolicy, hardwareConcurrency, outConfig.workers)) {
        return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidWorkerThreads, 0u,
                                           "invalid default iOS worker thread policy");
    }
    if (manifestJson.Data() == nullptr || manifestJson.IsEmpty()) {
        outConfig.workers.valid = false;
        return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, 0u,
                                           "empty iOS host manifest JSON");
    }

    // 1. Optional runtime.workerThreads (0..8 or "auto").
    StringView runtimeSlice{};
    const auto rtSt = manifest_detail::FindObjectField(manifestJson, StringView("runtime"), runtimeSlice);
    if (rtSt == manifest_detail::FieldLookup::Malformed) {
        outConfig.workers.valid = false;
        return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, 0u,
                                           "malformed iOS host manifest JSON document");
    }
    if (rtSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(runtimeSlice)) {
        manifest_detail::JsonCursor rtCur(runtimeSlice);
        rtCur.SkipWs();
        if (rtCur.Eof() || rtCur.Peek() != '{') {
            outConfig.workers.valid = false;
            return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidWorkerThreads, 0u,
                                               "manifest 'runtime' must be a JSON object");
        }
        outConfig.workers.hasRuntimeBlock = true;

        StringView wtSlice{};
        const auto wtSt = manifest_detail::FindObjectField(runtimeSlice, StringView("workerThreads"), wtSlice);
        if (wtSt == manifest_detail::FieldLookup::Malformed) {
            outConfig.workers.valid = false;
            return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, 0u,
                                               "malformed manifest 'runtime' object");
        }
        if (wtSt == manifest_detail::FieldLookup::Found) {
            int32_t parsedPolicy = 0;
            if (!ParseIosWorkerThreadsValue(wtSlice, parsedPolicy) ||
                !ResolveIosWorkerPolicy(parsedPolicy, hardwareConcurrency, outConfig.workers)) {
                outConfig.workers.valid = false;
                return manifest_detail::FailConfig(
                    outConfig, IosManifestStatus::InvalidWorkerThreads, 0u,
                    "runtime.workerThreads must be exact integer 0..8 or \"auto\"");
            }
            outConfig.workers.hasWorkerThreads = true;
        }
    }

    // 2. Optional ui.defaultTheme, ui.themesJson, ui.themes, uiThemesJson, runtime2d.uiThemesJson.
    StringView uiSlice{};
    const auto uiSt = manifest_detail::FindObjectField(manifestJson, StringView("ui"), uiSlice);
    if (uiSt == manifest_detail::FieldLookup::Malformed) {
        outConfig.uiTheme.valid = false;
        return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, 0u,
                                           "malformed manifest 'ui' field");
    }
    if (uiSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(uiSlice)) {
        manifest_detail::JsonCursor uiCur(uiSlice);
        uiCur.SkipWs();
        if (uiCur.Eof() || uiCur.Peek() != '{') {
            outConfig.uiTheme.valid = false;
            return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidThemeId, 0u,
                                               "manifest 'ui' must be a JSON object");
        }
        outConfig.uiTheme.hasUiBlock = true;

        StringView dtSlice{};
        const auto dtSt = manifest_detail::FindObjectField(uiSlice, StringView("defaultTheme"), dtSlice);
        if (dtSt == manifest_detail::FieldLookup::Malformed) {
            outConfig.uiTheme.valid = false;
            return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, 0u,
                                               "malformed ui.defaultTheme field");
        }
        if (dtSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(dtSlice)) {
            size_t dtLen = 0u;
            if (!manifest_detail::ParseStringSlice(dtSlice, outConfig.uiTheme.defaultTheme,
                                                   sizeof(outConfig.uiTheme.defaultTheme), dtLen) ||
                !ValidateIosUiThemeId(outConfig.uiTheme.defaultTheme, dtLen)) {
                outConfig.uiTheme.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidThemeId, 0u,
                                                   "invalid ui.defaultTheme identifier");
            }
            outConfig.uiTheme.hasDefaultTheme = true;
        }

        StringView tjSlice{};
        const auto tjSt = manifest_detail::FindObjectField(uiSlice, StringView("themesJson"), tjSlice);
        if (tjSt == manifest_detail::FieldLookup::Malformed) {
            outConfig.uiTheme.valid = false;
            return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, 0u,
                                               "malformed ui.themesJson field");
        }
        if (tjSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(tjSlice)) {
            size_t tjLen = 0u;
            if (!manifest_detail::ParseStringSlice(tjSlice, outConfig.uiTheme.themesJsonPath,
                                                   sizeof(outConfig.uiTheme.themesJsonPath), tjLen) ||
                !ValidateIosSafeRelativePath(outConfig.uiTheme.themesJsonPath, tjLen)) {
                outConfig.uiTheme.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidThemesJsonPath, 0u,
                                                   "unsafe or invalid ui.themesJson relative path");
            }
            outConfig.uiTheme.hasThemesJson = true;
        }

        StringView inlineSlice{};
        const auto itSt = manifest_detail::FindObjectField(uiSlice, StringView("themes"), inlineSlice);
        if (itSt == manifest_detail::FieldLookup::Malformed) {
            outConfig.uiTheme.valid = false;
            return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, 0u,
                                               "malformed ui.themes field");
        }
        if (itSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(inlineSlice)) {
            manifest_detail::JsonCursor itCur(inlineSlice);
            itCur.SkipWs();
            if (itCur.Eof() || itCur.Peek() != '[') {
                outConfig.uiTheme.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidThemeId, 0u,
                                                   "ui.themes must be a JSON array");
            }
            // Validate inline theme entries (IDs & any relative stylesheet paths).
            const Result<void> inlineCheck = ValidateIosThemesJsonDocument(uiSlice, outConfig);
            if (inlineCheck.IsErr()) {
                return inlineCheck;
            }
            outConfig.uiTheme.hasInlineThemes = true;
        }
    }

    auto applyExtraThemesPath = [&](StringView candidate) noexcept -> Result<void> {
        char pathBuf[kMaxIosThemesJsonPathBytes]{};
        size_t pathLen = 0u;
        if (!manifest_detail::ParseStringSlice(candidate, pathBuf, sizeof(pathBuf), pathLen) ||
            !ValidateIosSafeRelativePath(pathBuf, pathLen)) {
            outConfig.uiTheme.valid = false;
            return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidThemesJsonPath, 0u,
                                               "unsafe or invalid uiThemesJson relative path");
        }
        if (outConfig.uiTheme.hasThemesJson && strcmp(outConfig.uiTheme.themesJsonPath, pathBuf) != 0) {
            outConfig.uiTheme.valid = false;
            return manifest_detail::FailConfig(outConfig, IosManifestStatus::ConflictingThemesJsonPath, 0u,
                                               "conflicting uiThemesJson paths in manifest");
        }
        manifest_detail::CopyStrBounded(outConfig.uiTheme.themesJsonPath,
                                        sizeof(outConfig.uiTheme.themesJsonPath), pathBuf, pathLen);
        outConfig.uiTheme.hasThemesJson = true;
        return Result<void>::Success();
    };

    StringView topThemesSlice{};
    const auto topThemesSt = manifest_detail::FindObjectField(manifestJson, StringView("uiThemesJson"), topThemesSlice);
    if (topThemesSt == manifest_detail::FieldLookup::Malformed) {
        outConfig.uiTheme.valid = false;
        return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, 0u,
                                           "malformed top-level uiThemesJson field");
    }
    if (topThemesSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(topThemesSlice)) {
        const Result<void> r = applyExtraThemesPath(topThemesSlice);
        if (r.IsErr()) return r;
    }

    StringView r2dSlice{};
    const auto r2dSt = manifest_detail::FindObjectField(manifestJson, StringView("runtime2d"), r2dSlice);
    if (r2dSt == manifest_detail::FieldLookup::Malformed) {
        outConfig.uiTheme.valid = false;
        return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, 0u,
                                           "malformed runtime2d field");
    }
    if (r2dSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(r2dSlice)) {
        manifest_detail::JsonCursor r2dCur(r2dSlice);
        r2dCur.SkipWs();
        if (!r2dCur.Eof() && r2dCur.Peek() == '{') {
            StringView r2dThemesSlice{};
            const auto r2dThemesSt =
                manifest_detail::FindObjectField(r2dSlice, StringView("uiThemesJson"), r2dThemesSlice);
            if (r2dThemesSt == manifest_detail::FieldLookup::Malformed) {
                outConfig.uiTheme.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, 0u,
                                                   "malformed runtime2d.uiThemesJson field");
            }
            if (r2dThemesSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(r2dThemesSlice)) {
                const Result<void> r = applyExtraThemesPath(r2dThemesSlice);
                if (r.IsErr()) return r;
            }
        }
    }

    // 3. Optional plugins[] with strict iOS static-only App Store compliance:
    //    - Reject any dynamic .dylib / .so / .dll / runtime path or dynamic linkage fail-closed
    //      with ErrorCode::UnsupportedPlatform (matching Wave 3 nova_extension_loader.c).
    //    - Permit declared static built-in plugin entries with safe ID/symbol/ABI metadata.
    StringView pluginsSlice{};
    const auto plSt = manifest_detail::FindObjectField(manifestJson, StringView("plugins"), pluginsSlice);
    if (plSt == manifest_detail::FieldLookup::Malformed) {
        outConfig.plugins.valid = false;
        return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, 0u,
                                           "malformed manifest 'plugins' field");
    }
    if (plSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(pluginsSlice)) {
        manifest_detail::JsonCursor cur(pluginsSlice);
        cur.SkipWs();
        if (cur.Eof() || cur.Peek() != '[') {
            outConfig.plugins.valid = false;
            return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidPluginsArray, 0u,
                                               "manifest 'plugins' must be a JSON array");
        }
        ++cur.pos;
        cur.SkipWs();
        outConfig.plugins.present = true;
        if (!cur.Eof() && cur.Peek() == ']') {
            ++cur.pos;
            cur.SkipWs();
            if (!cur.Eof()) {
                outConfig.plugins.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, 0u,
                                                   "trailing characters after plugins[] array");
            }
            outConfig.parsedOk = true;
            manifest_detail::CopyCstrBounded(outConfig.diagnostic, sizeof(outConfig.diagnostic), "ok");
            return Result<void>::Success();
        }

        for (;;) {
            const uint32_t idx = outConfig.plugins.count;
            if (idx >= kMaxIosStaticPlugins) {
                outConfig.plugins.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::TooManyPlugins, idx,
                                                   "manifest plugins[] exceeds static plugin capacity");
            }
            cur.SkipWs();
            const size_t elemStart = cur.pos;
            if (!manifest_detail::SkipValue(cur, 1u)) {
                outConfig.plugins.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, idx,
                                                   "malformed plugin entry in plugins[]");
            }
            const StringView elem(cur.data + elemStart, cur.pos - elemStart);
            manifest_detail::JsonCursor elemCur(elem);
            elemCur.SkipWs();
            if (elemCur.Eof() || elemCur.Peek() != '{') {
                outConfig.plugins.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidPluginsArray, idx,
                                                   "plugin manifest entry must be a JSON object");
            }

            // 3a. Fail-closed iOS App Store static-only check FIRST:
            //     Any runtime dynamic library path (path / libraryPath / library / sharedLibrary)
            //     — especially .dylib / .so / .dll / .framework — MUST be rejected with
            //     ErrorCode::UnsupportedPlatform (matching Wave 3 nova_extension_loader.c).
            static constexpr const char* kForbiddenPathKeys[] = {
                "path", "libraryPath", "library", "sharedLibrary",
            };
            for (const char* pathKey : kForbiddenPathKeys) {
                StringView dynPathSlice{};
                const auto pSt = manifest_detail::FindObjectField(elem, StringView(pathKey), dynPathSlice);
                if (pSt == manifest_detail::FieldLookup::Malformed) {
                    outConfig.plugins.valid = false;
                    return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, idx,
                                                       "malformed plugin path field");
                }
                if (pSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(dynPathSlice)) {
                    char pathBuf[kMaxIosThemesJsonPathBytes]{};
                    size_t pathLen = 0u;
                    if (manifest_detail::ParseStringSlice(dynPathSlice, pathBuf, sizeof(pathBuf), pathLen)) {
                        outConfig.plugins.valid = false;
                        outConfig.plugins.dynamicPluginRejected = true;
                        if (HasForbiddenIosDynamicLibraryExtension(pathBuf, pathLen)) {
                            return manifest_detail::FailConfig(
                                outConfig, IosManifestStatus::DynamicPluginUnsupported, idx,
                                "dynamic native plugin (.dylib/.so/.dll) is unsupported on iOS static-only host");
                        }
                        if (pathLen > 0u) {
                            return manifest_detail::FailConfig(
                                outConfig, IosManifestStatus::DynamicPluginUnsupported, idx,
                                "runtime plugin binary path is unsupported on iOS static-only host");
                        }
                        outConfig.plugins.dynamicPluginRejected = false;
                        return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidPluginLinkage, idx,
                                                           "empty plugin path is invalid on iOS");
                    }
                    outConfig.plugins.valid = false;
                    return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidPluginLinkage, idx,
                                                       "plugin path field must be omitted or null on iOS");
                }
            }

            // 3b. Check optional linkage / mode / static flags.
            static constexpr const char* kLinkageKeys[] = {"linkage", "mode"};
            for (const char* lkKey : kLinkageKeys) {
                StringView lkSlice{};
                const auto lkSt = manifest_detail::FindObjectField(elem, StringView(lkKey), lkSlice);
                if (lkSt == manifest_detail::FieldLookup::Malformed) {
                    outConfig.plugins.valid = false;
                    return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, idx,
                                                       "malformed plugin linkage field");
                }
                if (lkSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(lkSlice)) {
                    char lkBuf[32]{};
                    size_t lkLen = 0u;
                    if (!manifest_detail::ParseStringSlice(lkSlice, lkBuf, sizeof(lkBuf), lkLen)) {
                        outConfig.plugins.valid = false;
                        return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidPluginLinkage, idx,
                                                           "plugin linkage must be \"static\" or \"builtin\" on iOS");
                    }
                    const StringView lkSv(lkBuf, lkLen);
                    if (lkSv == StringView("dynamic") || lkSv == StringView("shared") ||
                        lkSv == StringView("runtime")) {
                        outConfig.plugins.valid = false;
                        outConfig.plugins.dynamicPluginRejected = true;
                        return manifest_detail::FailConfig(
                            outConfig, IosManifestStatus::DynamicPluginUnsupported, idx,
                            "dynamic plugin linkage is unsupported on iOS static-only host");
                    }
                    if (lkSv != StringView("static") && lkSv != StringView("builtin")) {
                        outConfig.plugins.valid = false;
                        return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidPluginLinkage, idx,
                                                           "plugin linkage must be \"static\" or \"builtin\" on iOS");
                    }
                }
            }

            StringView staticFlagSlice{};
            const auto sfSt = manifest_detail::FindObjectField(elem, StringView("static"), staticFlagSlice);
            if (sfSt == manifest_detail::FieldLookup::Malformed) {
                outConfig.plugins.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, idx,
                                                   "malformed plugin 'static' flag");
            }
            if (sfSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(staticFlagSlice)) {
                bool isStatic = false;
                if (!manifest_detail::ParseBoolSlice(staticFlagSlice, isStatic)) {
                    outConfig.plugins.valid = false;
                    return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidPluginLinkage, idx,
                                                       "plugin 'static' field must be boolean");
                }
                if (!isStatic) {
                    outConfig.plugins.valid = false;
                    outConfig.plugins.dynamicPluginRejected = true;
                    return manifest_detail::FailConfig(
                        outConfig, IosManifestStatus::DynamicPluginUnsupported, idx,
                        "non-static plugin is unsupported on iOS static-only host");
                }
            }

            // 3c. Validate required static plugin ID and uniqueness.
            IosStaticPluginEntry entry{};
            StringView idSlice{};
            size_t idLen = 0u;
            if (manifest_detail::FindObjectField(elem, StringView("id"), idSlice) !=
                    manifest_detail::FieldLookup::Found ||
                !manifest_detail::ParseStringSlice(idSlice, entry.id, sizeof(entry.id), idLen) ||
                !ValidateIosPluginId(entry.id, idLen)) {
                outConfig.plugins.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidPluginId, idx,
                                                   "invalid or missing static plugin 'id'");
            }
            for (uint32_t prev = 0u; prev < idx; ++prev) {
                if (strcmp(outConfig.plugins.entries[prev].id, entry.id) == 0) {
                    outConfig.plugins.valid = false;
                    return manifest_detail::FailConfig(outConfig, IosManifestStatus::DuplicatePluginId, idx,
                                                       "duplicate static plugin 'id' in manifest");
                }
            }

            // 3d. Optional static C entry symbol.
            StringView symSlice{};
            const auto symSt = manifest_detail::FindObjectField(elem, StringView("symbol"), symSlice);
            if (symSt == manifest_detail::FieldLookup::Malformed) {
                outConfig.plugins.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, idx,
                                                   "malformed static plugin 'symbol' field");
            }
            if (symSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(symSlice)) {
                size_t symLen = 0u;
                if (!manifest_detail::ParseStringSlice(symSlice, entry.symbol, sizeof(entry.symbol), symLen) ||
                    !ValidateIosPluginSymbol(entry.symbol, symLen)) {
                    outConfig.plugins.valid = false;
                    return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidPluginSymbol, idx,
                                                       "invalid static plugin 'symbol' identifier");
                }
            }

            // 3e. Optional ABI metadata validation against host ABI (major=1, minor=0).
            StringView abiMajSlice{};
            const auto majSt = manifest_detail::FindObjectField(elem, StringView("abiMajor"), abiMajSlice);
            if (majSt == manifest_detail::FieldLookup::Malformed) {
                outConfig.plugins.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, idx,
                                                   "malformed static plugin 'abiMajor' field");
            }
            if (majSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(abiMajSlice)) {
                uint32_t majorVal = 0u;
                if (!manifest_detail::ParseU32Slice(abiMajSlice, majorVal) || majorVal != kIosPluginAbiMajor) {
                    outConfig.plugins.valid = false;
                    return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidPluginAbi, idx,
                                                       "static plugin abiMajor incompatible with iOS host ABI");
                }
                entry.abiMajor = majorVal;
            }

            StringView abiMinSlice{};
            const auto minSt = manifest_detail::FindObjectField(elem, StringView("abiMinor"), abiMinSlice);
            if (minSt == manifest_detail::FieldLookup::Malformed) {
                outConfig.plugins.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, idx,
                                                   "malformed static plugin 'abiMinor' field");
            }
            if (minSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(abiMinSlice)) {
                uint32_t minorVal = 0u;
                if (!manifest_detail::ParseU32Slice(abiMinSlice, minorVal) || minorVal > kIosPluginAbiMinor) {
                    outConfig.plugins.valid = false;
                    return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidPluginAbi, idx,
                                                       "static plugin abiMinor exceeds iOS host ABI");
                }
                entry.abiMinor = minorVal;
            }

            StringView minRangeSlice{};
            const auto minRSt = manifest_detail::FindObjectField(elem, StringView("minAbiMinor"), minRangeSlice);
            if (minRSt == manifest_detail::FieldLookup::Malformed) {
                outConfig.plugins.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, idx,
                                                   "malformed static plugin 'minAbiMinor' field");
            }
            if (minRSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(minRangeSlice)) {
                uint32_t v = 0u;
                if (!manifest_detail::ParseU32Slice(minRangeSlice, v)) {
                    outConfig.plugins.valid = false;
                    return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidPluginAbi, idx,
                                                       "invalid static plugin 'minAbiMinor'");
                }
                entry.minAbiMinor = v;
            }

            StringView maxRangeSlice{};
            const auto maxRSt = manifest_detail::FindObjectField(elem, StringView("maxAbiMinor"), maxRangeSlice);
            if (maxRSt == manifest_detail::FieldLookup::Malformed) {
                outConfig.plugins.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, idx,
                                                   "malformed static plugin 'maxAbiMinor' field");
            }
            if (maxRSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(maxRangeSlice)) {
                uint32_t v = 0u;
                if (!manifest_detail::ParseU32Slice(maxRangeSlice, v)) {
                    outConfig.plugins.valid = false;
                    return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidPluginAbi, idx,
                                                       "invalid static plugin 'maxAbiMinor'");
                }
                entry.maxAbiMinor = v;
            }
            if (entry.minAbiMinor > entry.maxAbiMinor ||
                kIosPluginAbiMinor < entry.minAbiMinor || kIosPluginAbiMinor > entry.maxAbiMinor) {
                outConfig.plugins.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidPluginAbi, idx,
                                                   "static plugin ABI minor range unsupported by iOS host");
            }

            // 3f. Optional requiredCapabilities bitmask.
            StringView capSlice{};
            const auto capSt = manifest_detail::FindObjectField(elem, StringView("requiredCapabilities"), capSlice);
            if (capSt == manifest_detail::FieldLookup::Malformed) {
                outConfig.plugins.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson, idx,
                                                   "malformed static plugin 'requiredCapabilities' field");
            }
            if (capSt == manifest_detail::FieldLookup::Found && !manifest_detail::IsJsonNull(capSlice)) {
                uint32_t reqCaps = 0u;
                if (!manifest_detail::ParseU32Slice(capSlice, reqCaps)) {
                    outConfig.plugins.valid = false;
                    return manifest_detail::FailConfig(outConfig, IosManifestStatus::InvalidPluginCapabilities, idx,
                                                       "invalid static plugin 'requiredCapabilities' integer");
                }
                entry.requiredCapabilities = reqCaps;
            }

            outConfig.plugins.entries[outConfig.plugins.count++] = entry;

            cur.SkipWs();
            if (cur.Eof()) {
                outConfig.plugins.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson,
                                                   outConfig.plugins.count, "unterminated plugins[] array");
            }
            if (cur.Peek() == ']') {
                ++cur.pos;
                cur.SkipWs();
                if (!cur.Eof()) {
                    outConfig.plugins.valid = false;
                    return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson,
                                                       outConfig.plugins.count,
                                                       "trailing characters after plugins[] array");
                }
                break;
            }
            if (cur.Peek() != ',') {
                outConfig.plugins.valid = false;
                return manifest_detail::FailConfig(outConfig, IosManifestStatus::MalformedJson,
                                                   outConfig.plugins.count, "expected ',' or ']' in plugins[] array");
            }
            ++cur.pos;
        }
    }

    outConfig.parsedOk = true;
    outConfig.status = IosManifestStatus::Ok;
    outConfig.errorCode = ErrorCode::Ok;
    manifest_detail::CopyCstrBounded(outConfig.diagnostic, sizeof(outConfig.diagnostic), "ok");
    return Result<void>::Success();
}

// Parses the iOS host manifest AND (when themesJson is non-empty) validates `ui/themes.json`
// consistency against `ui.defaultTheme` in one atomic preflight call.
[[nodiscard]] inline Result<void> ParseIosHostManifestWithThemes(
    StringView manifestJson, StringView themesJson, IosHostManifestConfig& outConfig,
    int32_t defaultWorkerPolicy = kIosDefaultWorkerThreads,
    uint32_t hardwareConcurrency = 0u) noexcept {
    const Result<void> base =
        ParseIosHostManifest(manifestJson, outConfig, defaultWorkerPolicy, hardwareConcurrency);
    if (base.IsErr()) {
        return base;
    }
    if (!themesJson.IsEmpty()) {
        const Result<void> themesRes = ValidateIosThemesJsonDocument(themesJson, outConfig);
        if (themesRes.IsErr()) {
            return themesRes;
        }
    }
    return Result<void>::Success();
}

[[nodiscard]] inline bool SameIosHostManifest(const IosHostManifestConfig& a,
                                              const IosHostManifestConfig& b) noexcept {
    if (a.workers.hasRuntimeBlock != b.workers.hasRuntimeBlock ||
        a.workers.hasWorkerThreads != b.workers.hasWorkerThreads ||
        (a.workers.hasWorkerThreads && a.workers.requestedPolicy != b.workers.requestedPolicy)) {
        return false;
    }
    if (a.uiTheme.hasUiBlock != b.uiTheme.hasUiBlock ||
        a.uiTheme.hasDefaultTheme != b.uiTheme.hasDefaultTheme ||
        a.uiTheme.hasThemesJson != b.uiTheme.hasThemesJson ||
        a.uiTheme.hasInlineThemes != b.uiTheme.hasInlineThemes ||
        (a.uiTheme.hasDefaultTheme && strcmp(a.uiTheme.defaultTheme, b.uiTheme.defaultTheme) != 0) ||
        (a.uiTheme.hasThemesJson && strcmp(a.uiTheme.themesJsonPath, b.uiTheme.themesJsonPath) != 0)) {
        return false;
    }
    if (a.plugins.present != b.plugins.present || a.plugins.count != b.plugins.count) {
        return false;
    }
    for (uint32_t i = 0u; i < a.plugins.count; ++i) {
        const IosStaticPluginEntry& ea = a.plugins.entries[i];
        const IosStaticPluginEntry& eb = b.plugins.entries[i];
        if (strcmp(ea.id, eb.id) != 0 || strcmp(ea.symbol, eb.symbol) != 0 ||
            ea.abiMajor != eb.abiMajor || ea.abiMinor != eb.abiMinor ||
            ea.minAbiMinor != eb.minAbiMinor || ea.maxAbiMinor != eb.maxAbiMinor ||
            ea.requiredCapabilities != eb.requiredCapabilities) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline IosHostManifestDiagnostics BuildIosHostManifestDiagnostics(
    const IosHostManifestConfig& cfg, bool uiThemeMounted = false,
    uint32_t staticPluginsRegistered = 0u) noexcept {
    IosHostManifestDiagnostics d{};
    d.manifestParsed = cfg.parsedOk;
    d.workerFromManifest = cfg.workers.hasWorkerThreads;
    d.requestedWorkerPolicy = cfg.workers.requestedPolicy;
    d.activeWorkers = cfg.workers.effectiveWorkers;
    d.hardwareConcurrency = cfg.workers.hardwareConcurrency;
    d.workerClamped = cfg.workers.clampedForPlatform;
    d.uiThemeConfigured = cfg.uiTheme.hasDefaultTheme || cfg.uiTheme.hasThemesJson || cfg.uiTheme.hasInlineThemes;
    d.uiThemeMounted = uiThemeMounted;
    manifest_detail::CopyCstrBounded(d.defaultTheme, sizeof(d.defaultTheme), cfg.uiTheme.defaultTheme);
    manifest_detail::CopyCstrBounded(d.themesJsonPath, sizeof(d.themesJsonPath), cfg.uiTheme.themesJsonPath);
    d.pluginManifestPresent = cfg.plugins.present;
    d.dynamicPluginRejected = cfg.plugins.dynamicPluginRejected;
    d.staticPluginsDeclared = cfg.plugins.count;
    d.staticPluginsRegistered = staticPluginsRegistered;
    d.status = cfg.status;
    d.errorCode = cfg.errorCode;
    manifest_detail::CopyCstrBounded(d.diagnostic, sizeof(d.diagnostic), cfg.diagnostic);
    return d;
}

// Writes a deterministic single-line structured iOS host manifest diagnostic log into
// out[0..capacity-1], always null-terminating when capacity > 0. Returns the full
// required length (excluding null terminator), like snprintf. Zero heap allocations.
[[nodiscard]] inline size_t FormatIosHostManifestDiagnosticLine(const IosHostManifestDiagnostics& diag,
                                                                char* out, size_t capacity) noexcept {
    manifest_detail::LineBuilder b{out, capacity, 0u};
    b.Append("IosHostManifest parsed=");
    b.AppendChar(diag.manifestParsed ? '1' : '0');
    b.Append(" workerPolicy=");
    if (diag.requestedWorkerPolicy == kIosWorkerPolicyAuto) {
        b.Append("auto");
    } else {
        b.AppendI32(diag.requestedWorkerPolicy);
    }
    b.Append(" activeWorkers=");
    b.AppendU32(diag.activeWorkers);
    b.Append(" hwConcurrency=");
    b.AppendU32(diag.hardwareConcurrency);
    b.Append(" workerSource=");
    b.Append(diag.workerFromManifest ? "manifest" : "default");
    b.Append(" workerClamped=");
    b.AppendChar(diag.workerClamped ? '1' : '0');
    b.Append(" uiTheme=");
    b.Append(diag.defaultTheme[0] != '\0' ? diag.defaultTheme : "none");
    b.Append(" uiThemeConfigured=");
    b.AppendChar(diag.uiThemeConfigured ? '1' : '0');
    b.Append(" uiThemeMounted=");
    b.AppendChar(diag.uiThemeMounted ? '1' : '0');
    b.Append(" themesJson=");
    b.Append(diag.themesJsonPath[0] != '\0' ? diag.themesJsonPath : "none");
    b.Append(" pluginPolicy=static_only staticPluginsDeclared=");
    b.AppendU32(diag.staticPluginsDeclared);
    b.Append(" staticPluginsRegistered=");
    b.AppendU32(diag.staticPluginsRegistered);
    b.Append(" dynamicPluginRejected=");
    b.AppendChar(diag.dynamicPluginRejected ? '1' : '0');
    b.Append(" status=");
    b.Append(IosManifestStatusName(diag.status));
    b.Finish();
    return b.total;
}

} // namespace nova::ios_host
