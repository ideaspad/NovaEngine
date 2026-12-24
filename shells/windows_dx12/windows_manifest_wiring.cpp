#include "windows_manifest_wiring.hpp"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include "renderer_2d.hpp"
#include "runtime_app.hpp"
#include "sequence/array.hpp"

namespace nova::runtime2d {
[[nodiscard]] Result<void> MountRuntimeUiThemeConfigJson(Runtime2DApp& app,
                                                         StringView themeConfigJsonUtf8) noexcept;
[[nodiscard]] Result<void> SwitchRuntimeUiTheme(Runtime2DApp& app, StringView themeId) noexcept;
} // namespace nova::runtime2d

namespace nova::windows {
namespace {

using namespace nova::runtime2d;
using namespace nova::runtime2d::presentation;

constexpr size_t kMaxManifestBytes = 4u * 1024u * 1024u;
constexpr size_t kMaxBootstrapBytes = 16u * 1024u * 1024u;
constexpr size_t kMaxPayloadBytes = 64u * 1024u * 1024u;
constexpr uint32_t kMaxJsonDepth = 32u;

[[nodiscard]] Error MakeWiringError(ErrorCode code, const char* message, uint32_t pos = 0u) noexcept {
    return Error{code, StringView("Win32.ManifestWiring"), StringView(message), pos};
}

void CopyBounded(char* dst, size_t cap, StringView src) noexcept {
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

[[nodiscard]] bool IsSafeRelativePath(StringView rel) noexcept {
    if (rel.IsEmpty() || rel.Data() == nullptr || rel.Size() >= 256u) {
        return false;
    }
    if (rel[0] == '/' || rel[0] == '\\') {
        return false;
    }
    size_t segStart = 0u;
    for (size_t i = 0u; i <= rel.Size(); ++i) {
        const char c = (i < rel.Size()) ? rel[i] : '/';
        if (c == '\\' || c == ':' || c == '\0' || (static_cast<unsigned char>(c) < 0x20u)) {
            return false;
        }
        if (c == '/') {
            const size_t segLen = i - segStart;
            if (segLen == 0u) {
                return false;
            }
            if (segLen == 2u && rel[segStart] == '.' && rel[segStart + 1u] == '.') {
                return false;
            }
            if (segLen == 1u && rel[segStart] == '.') {
                return false;
            }
            segStart = i + 1u;
        }
    }
    return true;
}

[[nodiscard]] bool JoinPath(char* out, size_t cap, StringView dir, StringView rel) noexcept {
    if (out == nullptr || cap < 4u || dir.IsEmpty() || rel.IsEmpty()) {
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

[[nodiscard]] bool FileExistsRegular(const char* path) noexcept {
    if (path == nullptr || *path == '\0') {
        return false;
    }
    FILE* f = nullptr;
#if defined(_MSC_VER)
    if (fopen_s(&f, path, "rb") != 0 || f == nullptr) {
        return false;
    }
#else
    f = fopen(path, "rb");
    if (f == nullptr) {
        return false;
    }
#endif
    fclose(f);
    return true;
}

[[nodiscard]] Result<void> ReadFileBounded(const char* path, size_t maxBytes, AllocatorContext alloc,
                                           Array<uint8_t>& out) noexcept {
    out = Array<uint8_t>(alloc);
    if (path == nullptr || *path == '\0') {
        return Result<void>::Failure(MakeWiringError(ErrorCode::InvalidArgument, "empty file path", 1u));
    }
    FILE* f = nullptr;
#if defined(_MSC_VER)
    if (fopen_s(&f, path, "rb") != 0 || f == nullptr) {
        return Result<void>::Failure(MakeWiringError(ErrorCode::NotFound, "package file not found", 2u));
    }
#else
    f = fopen(path, "rb");
    if (f == nullptr) {
        return Result<void>::Failure(MakeWiringError(ErrorCode::NotFound, "package file not found", 2u));
    }
#endif
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return Result<void>::Failure(MakeWiringError(ErrorCode::IOError, "fseek failed", 3u));
    }
    const long sz = ftell(f);
    if (sz < 0 || static_cast<size_t>(sz) > maxBytes || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return Result<void>::Failure(MakeWiringError(ErrorCode::OutOfCapacity, "package file exceeds size limit", 4u));
    }
    const size_t total = static_cast<size_t>(sz);
    if (total == 0u) {
        fclose(f);
        return Result<void>::Success();
    }
    if (!out.Reserve(total)) {
        fclose(f);
        return Result<void>::Failure(MakeWiringError(ErrorCode::OutOfMemory, "package file buffer OOM", 5u));
    }
    uint8_t chunk[4096]{};
    size_t remaining = total;
    while (remaining > 0u) {
        const size_t want = remaining < sizeof(chunk) ? remaining : sizeof(chunk);
        const size_t got = fread(chunk, 1u, want, f);
        if (got != want) {
            fclose(f);
            out.Reset();
            return Result<void>::Failure(MakeWiringError(ErrorCode::IOError, "short read on package file", 6u));
        }
        for (size_t i = 0u; i < got; ++i) {
            if (!out.TryPushBack(chunk[i])) {
                fclose(f);
                out.Reset();
                return Result<void>::Failure(MakeWiringError(ErrorCode::OutOfMemory, "package file push OOM", 7u));
            }
        }
        remaining -= got;
    }
    fclose(f);
    return Result<void>::Success();
}

// ============================================================================
// Zero-STL Bounded Strict JSON Scanner
// ============================================================================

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

[[nodiscard]] int HexDigitVal(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

[[nodiscard]] bool SkipJsonString(JsonCursor& cur) noexcept {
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
                    if (HexDigitVal(cur.data[cur.pos++]) < 0) {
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

[[nodiscard]] bool ParseJsonStringInto(JsonCursor& cur, char* out, size_t cap, size_t& outLen) noexcept {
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
                        const int d = HexDigitVal(cur.data[cur.pos++]);
                        if (d < 0) {
                            return false;
                        }
                        cp = (cp << 4u) | static_cast<uint32_t>(d);
                    }
                    if (cp == 0u) {
                        return false; // Reject embedded NUL.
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

[[nodiscard]] bool SkipJsonValue(JsonCursor& cur, uint32_t depth) noexcept;

[[nodiscard]] bool SkipJsonNumber(JsonCursor& cur) noexcept {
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

[[nodiscard]] bool SkipJsonValue(JsonCursor& cur, uint32_t depth) noexcept {
    if (depth > kMaxJsonDepth) {
        return false;
    }
    cur.SkipWs();
    if (cur.Eof()) {
        return false;
    }
    const char c = cur.Peek();
    if (c == '"') {
        return SkipJsonString(cur);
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
            if (!SkipJsonString(cur)) {
                return false;
            }
            cur.SkipWs();
            if (cur.Eof() || cur.Peek() != ':') {
                return false;
            }
            ++cur.pos;
            if (!SkipJsonValue(cur, depth + 1u)) {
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
            if (!SkipJsonValue(cur, depth + 1u)) {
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
    return SkipJsonNumber(cur);
}

[[nodiscard]] bool ValidateJsonDocument(StringView doc) noexcept {
    JsonCursor cur(doc);
    if (!SkipJsonValue(cur, 0u)) {
        return false;
    }
    cur.SkipWs();
    return cur.Eof();
}

enum class FieldLookupStatus : uint8_t {
    Found = 0u,
    NotFound = 1u,
    Malformed = 2u,
};

[[nodiscard]] FieldLookupStatus FindObjectField(StringView objJson, StringView targetKey,
                                                StringView& outValue) noexcept {
    outValue = StringView();
    JsonCursor cur(objJson);
    cur.SkipWs();
    if (cur.Eof() || cur.Peek() != '{') {
        return FieldLookupStatus::Malformed;
    }
    ++cur.pos;
    cur.SkipWs();
    if (!cur.Eof() && cur.Peek() == '}') {
        ++cur.pos;
        cur.SkipWs();
        return cur.Eof() ? FieldLookupStatus::NotFound : FieldLookupStatus::Malformed;
    }
    bool found = false;
    char keyBuf[128]{};
    for (;;) {
        cur.SkipWs();
        size_t keyLen = 0u;
        if (!ParseJsonStringInto(cur, keyBuf, sizeof(keyBuf), keyLen)) {
            return FieldLookupStatus::Malformed;
        }
        cur.SkipWs();
        if (cur.Eof() || cur.Peek() != ':') {
            return FieldLookupStatus::Malformed;
        }
        ++cur.pos;
        cur.SkipWs();
        const size_t valStart = cur.pos;
        if (!SkipJsonValue(cur, 1u)) {
            return FieldLookupStatus::Malformed;
        }
        const size_t valEnd = cur.pos;
        if (StringView(keyBuf, keyLen) == targetKey) {
            if (found) {
                return FieldLookupStatus::Malformed; // Duplicate key rejected.
            }
            found = true;
            outValue = StringView(cur.data + valStart, valEnd - valStart);
        }
        cur.SkipWs();
        if (cur.Eof()) {
            return FieldLookupStatus::Malformed;
        }
        if (cur.Peek() == '}') {
            ++cur.pos;
            cur.SkipWs();
            if (!cur.Eof()) {
                return FieldLookupStatus::Malformed;
            }
            return found ? FieldLookupStatus::Found : FieldLookupStatus::NotFound;
        }
        if (cur.Peek() != ',') {
            return FieldLookupStatus::Malformed;
        }
        ++cur.pos;
    }
}

[[nodiscard]] bool ParseStringSlice(StringView slice, char* out, size_t cap, size_t& outLen) noexcept {
    JsonCursor cur(slice);
    cur.SkipWs();
    if (!ParseJsonStringInto(cur, out, cap, outLen)) {
        return false;
    }
    cur.SkipWs();
    return cur.Eof();
}

[[nodiscard]] bool ParseBoolSlice(StringView slice, bool& out) noexcept {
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

[[nodiscard]] bool ParseU64Slice(StringView slice, uint64_t& out) noexcept {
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
            const uint64_t d = static_cast<uint64_t>(cur.Peek() - '0');
            if (v > (UINT64_MAX - d) / 10u) {
                return false;
            }
            v = v * 10u + d;
            ++cur.pos;
        }
    }
    cur.SkipWs();
    if (!cur.Eof()) {
        return false;
    }
    out = v;
    return true;
}

[[nodiscard]] bool ReadRequiredString(StringView obj, StringView key, char* out, size_t cap,
                                      size_t& outLen) noexcept {
    StringView val{};
    if (FindObjectField(obj, key, val) != FieldLookupStatus::Found) {
        return false;
    }
    return ParseStringSlice(val, out, cap, outLen);
}

[[nodiscard]] bool ReadRequiredBool(StringView obj, StringView key, bool& out) noexcept {
    StringView val{};
    if (FindObjectField(obj, key, val) != FieldLookupStatus::Found) {
        return false;
    }
    return ParseBoolSlice(val, out);
}

[[nodiscard]] bool ReadRequiredU64(StringView obj, StringView key, uint64_t& out) noexcept {
    StringView val{};
    if (FindObjectField(obj, key, val) != FieldLookupStatus::Found) {
        return false;
    }
    return ParseU64Slice(val, out);
}

[[nodiscard]] bool ReadOptionalBool(StringView obj, StringView key, bool defaultVal, bool& out) noexcept {
    StringView val{};
    const FieldLookupStatus st = FindObjectField(obj, key, val);
    if (st == FieldLookupStatus::NotFound) {
        out = defaultVal;
        return true;
    }
    if (st == FieldLookupStatus::Malformed) {
        return false;
    }
    return ParseBoolSlice(val, out);
}

[[nodiscard]] bool VerifyDigestMatches(Span<const uint8_t> bytes, const LayoutDigest32& expected) noexcept {
    return ComputeSha256(bytes) == expected;
}

[[nodiscard]] bool IsJsonNullSlice(StringView slice) noexcept {
    JsonCursor cur(slice);
    cur.SkipWs();
    if (cur.pos + 4u <= cur.size && memcmp(cur.data + cur.pos, "null", 4u) == 0) {
        cur.pos += 4u;
        cur.SkipWs();
        return cur.Eof();
    }
    return false;
}

[[nodiscard]] bool FindArtifactRecordAnyBundle(StringView manifestJson, StringView targetPath,
                                               bool& outFound, uint64_t& outSize,
                                               LayoutDigest32& outSha) noexcept {
    outFound = false;
    outSize = 0u;
    outSha = LayoutDigest32{};
    StringView arrSlice{};
    const FieldLookupStatus st = FindObjectField(manifestJson, StringView("artifacts"), arrSlice);
    if (st == FieldLookupStatus::NotFound) {
        return true;
    }
    if (st == FieldLookupStatus::Malformed) {
        return false;
    }
    JsonCursor cur(arrSlice);
    cur.SkipWs();
    if (cur.Eof() || cur.Peek() != '[') {
        return false;
    }
    ++cur.pos;
    cur.SkipWs();
    if (!cur.Eof() && cur.Peek() == ']') {
        ++cur.pos;
        cur.SkipWs();
        return cur.Eof();
    }
    uint32_t matches = 0u;
    for (;;) {
        cur.SkipWs();
        const size_t elemStart = cur.pos;
        if (!SkipJsonValue(cur, 1u)) {
            return false;
        }
        const StringView elem(cur.data + elemStart, cur.pos - elemStart);
        char pathBuf[256]{};
        size_t pathLen = 0u;
        if (ReadRequiredString(elem, StringView("path"), pathBuf, sizeof(pathBuf), pathLen) &&
            StringView(pathBuf, pathLen) == targetPath) {
            char shaBuf[80]{};
            size_t shaLen = 0u;
            uint64_t sz = 0u;
            if (!ReadRequiredU64(elem, StringView("sizeBytes"), sz) ||
                !ReadRequiredString(elem, StringView("sha256"), shaBuf, sizeof(shaBuf), shaLen) ||
                !ParseSha256Hex(StringView(shaBuf, shaLen), outSha)) {
                return false;
            }
            outSize = sz;
            ++matches;
        }
        cur.SkipWs();
        if (cur.Eof()) {
            return false;
        }
        if (cur.Peek() == ']') {
            ++cur.pos;
            cur.SkipWs();
            if (!cur.Eof() || matches > 1u) {
                return false;
            }
            outFound = (matches == 1u);
            return true;
        }
        if (cur.Peek() != ',') {
            return false;
        }
        ++cur.pos;
    }
}

[[nodiscard]] bool FindArtifactRecord(StringView manifestJson, StringView targetPath, StringView expectedBundleId,
                                      uint64_t& outSize, LayoutDigest32& outSha) noexcept {
    StringView arrSlice{};
    if (FindObjectField(manifestJson, StringView("artifacts"), arrSlice) != FieldLookupStatus::Found) {
        return false;
    }
    JsonCursor cur(arrSlice);
    cur.SkipWs();
    if (cur.Eof() || cur.Peek() != '[') {
        return false;
    }
    ++cur.pos;
    cur.SkipWs();
    if (!cur.Eof() && cur.Peek() == ']') {
        return false;
    }
    uint32_t matches = 0u;
    for (;;) {
        cur.SkipWs();
        const size_t elemStart = cur.pos;
        if (!SkipJsonValue(cur, 1u)) {
            return false;
        }
        const StringView elem(cur.data + elemStart, cur.pos - elemStart);
        char pathBuf[256]{};
        size_t pathLen = 0u;
        if (ReadRequiredString(elem, StringView("path"), pathBuf, sizeof(pathBuf), pathLen) &&
            StringView(pathBuf, pathLen) == targetPath) {
            char bundleBuf[64]{};
            size_t bundleLen = 0u;
            char shaBuf[80]{};
            size_t shaLen = 0u;
            uint64_t sz = 0u;
            if (!ReadRequiredString(elem, StringView("bundleId"), bundleBuf, sizeof(bundleBuf), bundleLen) ||
                StringView(bundleBuf, bundleLen) != expectedBundleId ||
                !ReadRequiredU64(elem, StringView("sizeBytes"), sz) ||
                !ReadRequiredString(elem, StringView("sha256"), shaBuf, sizeof(shaBuf), shaLen) ||
                !ParseSha256Hex(StringView(shaBuf, shaLen), outSha)) {
                return false;
            }
            outSize = sz;
            ++matches;
        }
        cur.SkipWs();
        if (cur.Eof()) {
            return false;
        }
        if (cur.Peek() == ']') {
            ++cur.pos;
            cur.SkipWs();
            return cur.Eof() && matches == 1u;
        }
        if (cur.Peek() != ',') {
            return false;
        }
        ++cur.pos;
    }
}

[[nodiscard]] rhi::RenderPipelineHandle SelectMaterialPipeline(const Renderer2D* renderer, render::BlendMode2D blend,
                                                               bool isMesh) noexcept {
    if (renderer == nullptr) {
        return rhi::RenderPipelineHandle{};
    }
    if (isMesh) {
        switch (blend) {
            case render::BlendMode2D::Alpha: return renderer->MeshAlphaPipeline();
            case render::BlendMode2D::Opaque: return renderer->MeshOpaquePipeline();
            case render::BlendMode2D::Additive: return renderer->MeshAdditivePipeline();
            case render::BlendMode2D::PremultipliedAlpha: return renderer->MeshPremulPipeline();
            case render::BlendMode2D::Multiply: return renderer->MeshMultiplyPipeline();
        }
    } else {
        switch (blend) {
            case render::BlendMode2D::Alpha: return renderer->QuadAlphaPipeline();
            case render::BlendMode2D::Opaque: return renderer->QuadOpaquePipeline();
            case render::BlendMode2D::Additive: return renderer->QuadAdditivePipeline();
            case render::BlendMode2D::PremultipliedAlpha: return renderer->QuadPremulPipeline();
            case render::BlendMode2D::Multiply: return renderer->QuadMultiplyPipeline();
        }
    }
    return rhi::RenderPipelineHandle{};
}

[[nodiscard]] bool ParseBlendModeString(StringView s, render::BlendMode2D& out) noexcept {
    if (s == StringView("Alpha") || s == StringView("alpha")) {
        out = render::BlendMode2D::Alpha;
        return true;
    }
    if (s == StringView("Opaque") || s == StringView("opaque")) {
        out = render::BlendMode2D::Opaque;
        return true;
    }
    if (s == StringView("Additive") || s == StringView("additive")) {
        out = render::BlendMode2D::Additive;
        return true;
    }
    if (s == StringView("PremultipliedAlpha") || s == StringView("premultiplied_alpha") ||
        s == StringView("premultiplied")) {
        out = render::BlendMode2D::PremultipliedAlpha;
        return true;
    }
    if (s == StringView("Multiply") || s == StringView("multiply")) {
        out = render::BlendMode2D::Multiply;
        return true;
    }
    return false;
}

struct ParsedCatalogMeta {
    bool present = false;
    bool explicitEmpty = false;
    bool spineEnabled = false;
    bool computeEnabled = false;
    uint64_t recordCount = 0u;
    uint64_t rootCount = 0u;
    uint64_t catalogBytes = 0u;
    uint64_t payloadBytes = 0u;
    char manifestPath[256]{};
    char catalogPath[256]{};
    char payloadPath[256]{};
    LayoutDigest32 manifestSha{};
    LayoutDigest32 catalogSha{};
    LayoutDigest32 payloadSha{};
};

[[nodiscard]] bool ParseCatalogMetaObject(StringView obj, ParsedCatalogMeta& out) noexcept {
    uint64_t protoVer = 0u;
    char buildIdBuf[128]{};
    size_t buildIdLen = 0u;
    size_t mpLen = 0u, cpLen = 0u, ppLen = 0u;
    char mShaBuf[80]{}, cShaBuf[80]{}, pShaBuf[80]{};
    size_t mShaLen = 0u, cShaLen = 0u, pShaLen = 0u;

    if (!ReadRequiredU64(obj, StringView("protocolVersion"), protoVer) || protoVer != 1u ||
        !ReadRequiredString(obj, StringView("buildId"), buildIdBuf, sizeof(buildIdBuf), buildIdLen) ||
        buildIdLen == 0u ||
        !ReadRequiredBool(obj, StringView("explicitEmpty"), out.explicitEmpty) ||
        !ReadRequiredBool(obj, StringView("spineEnabled"), out.spineEnabled) ||
        !ReadRequiredBool(obj, StringView("computeEnabled"), out.computeEnabled) ||
        !ReadRequiredU64(obj, StringView("recordCount"), out.recordCount) ||
        !ReadRequiredU64(obj, StringView("rootCount"), out.rootCount) ||
        !ReadRequiredU64(obj, StringView("catalogBytes"), out.catalogBytes) ||
        !ReadRequiredU64(obj, StringView("payloadBytes"), out.payloadBytes) ||
        !ReadRequiredString(obj, StringView("manifestPath"), out.manifestPath, sizeof(out.manifestPath), mpLen) ||
        !ReadRequiredString(obj, StringView("catalogPath"), out.catalogPath, sizeof(out.catalogPath), cpLen) ||
        !ReadRequiredString(obj, StringView("payloadPath"), out.payloadPath, sizeof(out.payloadPath), ppLen) ||
        !ReadRequiredString(obj, StringView("manifestSha256"), mShaBuf, sizeof(mShaBuf), mShaLen) ||
        !ReadRequiredString(obj, StringView("catalogSha256"), cShaBuf, sizeof(cShaBuf), cShaLen) ||
        !ReadRequiredString(obj, StringView("payloadSha256"), pShaBuf, sizeof(pShaBuf), pShaLen)) {
        return false;
    }
    if (!ParseSha256Hex(StringView(mShaBuf, mShaLen), out.manifestSha) ||
        !ParseSha256Hex(StringView(cShaBuf, cShaLen), out.catalogSha) ||
        !ParseSha256Hex(StringView(pShaBuf, pShaLen), out.payloadSha)) {
        return false;
    }
    const StringView mp(out.manifestPath, mpLen);
    const StringView cp(out.catalogPath, cpLen);
    const StringView pp(out.payloadPath, ppLen);
    const StringView kPresPrefix("content/presentation/");
    if (!IsSafeRelativePath(mp) || !IsSafeRelativePath(cp) || !IsSafeRelativePath(pp) ||
        !mp.StartsWith(kPresPrefix) || !cp.StartsWith(kPresPrefix) || !pp.StartsWith(kPresPrefix)) {
        return false;
    }
    if (out.recordCount > kNpacMaxRecords || out.rootCount > out.recordCount ||
        out.catalogBytes < kNpacHeaderBytes || out.catalogBytes > kNpacMaxCatalogBytes ||
        out.payloadBytes > kMaxPayloadBytes) {
        return false;
    }
    if (out.explicitEmpty && (out.recordCount != 0u || out.rootCount != 0u || out.payloadBytes != 0u)) {
        return false;
    }
    out.present = true;
    return true;
}

[[nodiscard]] bool SameCatalogMeta(const ParsedCatalogMeta& a, const ParsedCatalogMeta& b) noexcept {
    return a.present == b.present && a.explicitEmpty == b.explicitEmpty && a.spineEnabled == b.spineEnabled &&
           a.computeEnabled == b.computeEnabled && a.recordCount == b.recordCount && a.rootCount == b.rootCount &&
           a.catalogBytes == b.catalogBytes && a.payloadBytes == b.payloadBytes &&
           strcmp(a.manifestPath, b.manifestPath) == 0 && strcmp(a.catalogPath, b.catalogPath) == 0 &&
           strcmp(a.payloadPath, b.payloadPath) == 0 && a.manifestSha == b.manifestSha &&
           a.catalogSha == b.catalogSha && a.payloadSha == b.payloadSha;
}

struct ParsedProfileSwitches {
    bool present = false;
    bool enhancedTier = false;
    bool spineEnabled = false;
    bool spineRequired = false;
    bool spineOfficialVendorAdmitted = false;
    bool spineClaimOfficialV15 = false;
    bool computeEnabled = false;
    bool computeRequiresStateful = false;
    bool computeLiveVerified = false;
    EffectExecutionMode computeMode = EffectExecutionMode::Auto;
    EnhancedComputeDrawMode computeDrawMode = EnhancedComputeDrawMode::None;
    bool hasAnalyticFallback = false;
    LayoutDigest32 summarySha{};
};

[[nodiscard]] bool ParseProfileSwitchesObject(StringView obj, StringView expectedTarget,
                                              StringView expectedBackend, ParsedProfileSwitches& out) noexcept {
    uint64_t schemaVer = 0u;
    char tierBuf[32]{}, targetBuf[32]{}, backendBuf[32]{}, shaBuf[80]{};
    size_t tierLen = 0u, targetLen = 0u, backendLen = 0u, shaLen = 0u;
    if (!ReadRequiredU64(obj, StringView("schemaVersion"), schemaVer) || schemaVer != 1u ||
        !ReadRequiredString(obj, StringView("profileTier"), tierBuf, sizeof(tierBuf), tierLen) ||
        !ReadRequiredString(obj, StringView("target"), targetBuf, sizeof(targetBuf), targetLen) ||
        !ReadRequiredString(obj, StringView("gpuBackend"), backendBuf, sizeof(backendBuf), backendLen) ||
        !ReadRequiredString(obj, StringView("summarySha256"), shaBuf, sizeof(shaBuf), shaLen) ||
        !ParseSha256Hex(StringView(shaBuf, shaLen), out.summarySha)) {
        return false;
    }
    if (StringView(targetBuf, targetLen) != expectedTarget ||
        StringView(backendBuf, backendLen) != expectedBackend) {
        return false;
    }
    const StringView tierView(tierBuf, tierLen);
    if (tierView == StringView("enhanced")) {
        out.enhancedTier = true;
    } else if (tierView == StringView("common-subset")) {
        out.enhancedTier = false;
    } else {
        return false;
    }

    StringView compSlice{};
    StringView spineSlice{};
    if (FindObjectField(obj, StringView("compute"), compSlice) != FieldLookupStatus::Found ||
        FindObjectField(obj, StringView("spine"), spineSlice) != FieldLookupStatus::Found) {
        return false;
    }
    char reqModeBuf[32]{}, drawModeBuf[32]{};
    size_t reqModeLen = 0u, drawModeLen = 0u;
    if (!ReadRequiredBool(compSlice, StringView("enabled"), out.computeEnabled) ||
        !ReadRequiredString(compSlice, StringView("requestedMode"), reqModeBuf, sizeof(reqModeBuf), reqModeLen) ||
        !ReadRequiredString(compSlice, StringView("drawMode"), drawModeBuf, sizeof(drawModeBuf), drawModeLen) ||
        !ReadOptionalBool(compSlice, StringView("requiresStatefulGroups"), false, out.computeRequiresStateful) ||
        !ReadOptionalBool(compSlice, StringView("liveComputeHardwareVerified"), false, out.computeLiveVerified)) {
        return false;
    }
    const StringView reqModeView(reqModeBuf, reqModeLen);
    if (reqModeView == StringView("Auto")) {
        out.computeMode = EffectExecutionMode::Auto;
    } else if (reqModeView == StringView("CpuOnly")) {
        out.computeMode = EffectExecutionMode::CpuOnly;
    } else if (reqModeView == StringView("ForceGpu")) {
        out.computeMode = EffectExecutionMode::ForceGpu;
    } else {
        return false;
    }
    const StringView drawModeView(drawModeBuf, drawModeLen);
    if (drawModeView == StringView("None")) {
        out.computeDrawMode = EnhancedComputeDrawMode::None;
    } else if (drawModeView == StringView("DirectInstanced")) {
        out.computeDrawMode = EnhancedComputeDrawMode::DirectInstanced;
    } else if (drawModeView == StringView("IndirectIndexed")) {
        out.computeDrawMode = EnhancedComputeDrawMode::SingleIndexedIndirect;
    } else {
        return false;
    }

    if (!ReadRequiredBool(spineSlice, StringView("enabled"), out.spineEnabled) ||
        !ReadOptionalBool(spineSlice, StringView("required"), false, out.spineRequired) ||
        !ReadOptionalBool(spineSlice, StringView("officialVendorAdmitted"), false, out.spineOfficialVendorAdmitted) ||
        !ReadOptionalBool(spineSlice, StringView("claimOfficialVendorV15Pass"), false, out.spineClaimOfficialV15)) {
        return false;
    }

    // Optional fallbackAssets array check for ForceGpu stateful fallback validation.
    StringView fbSlice{};
    const FieldLookupStatus fbSt = FindObjectField(obj, StringView("fallbackAssets"), fbSlice);
    if (fbSt == FieldLookupStatus::Malformed) {
        return false;
    }
    if (fbSt == FieldLookupStatus::Found) {
        JsonCursor cur(fbSlice);
        cur.SkipWs();
        if (cur.Eof() || cur.Peek() != '[') {
            return false;
        }
        ++cur.pos;
        cur.SkipWs();
        if (!cur.Eof() && cur.Peek() != ']') {
            for (;;) {
                cur.SkipWs();
                const size_t start = cur.pos;
                if (!SkipJsonValue(cur, 1u)) {
                    return false;
                }
                const StringView elem(cur.data + start, cur.pos - start);
                bool allowSwitch = false;
                bool supportsAnalytic = false;
                if (ReadOptionalBool(elem, StringView("allowSwitch"), false, allowSwitch) &&
                    ReadOptionalBool(elem, StringView("supportsAnalyticGpu"), false, supportsAnalytic) &&
                    allowSwitch && supportsAnalytic) {
                    out.hasAnalyticFallback = true;
                }
                cur.SkipWs();
                if (cur.Eof()) return false;
                if (cur.Peek() == ']') {
                    ++cur.pos;
                    break;
                }
                if (cur.Peek() != ',') return false;
                ++cur.pos;
            }
        }
    }

    // Enforce profile gating invariants.
    if (out.computeEnabled && !out.enhancedTier) {
        return false;
    }
    // Hardware and vendor parity are independently reviewed after export.
    if (out.computeLiveVerified) {
        return false;
    }
    if (!out.computeEnabled && out.computeMode == EffectExecutionMode::ForceGpu && out.computeRequiresStateful &&
        !out.hasAnalyticFallback) {
        return false;
    }
    if ((out.spineRequired || out.spineOfficialVendorAdmitted) && !out.spineEnabled) {
        return false;
    }
    if (out.spineClaimOfficialV15) {
        return false;
    }
    out.present = true;
    return true;
}

[[nodiscard]] bool SameProfileSwitches(const ParsedProfileSwitches& a, const ParsedProfileSwitches& b) noexcept {
    return a.present == b.present && a.enhancedTier == b.enhancedTier && a.spineEnabled == b.spineEnabled &&
           a.spineRequired == b.spineRequired && a.spineOfficialVendorAdmitted == b.spineOfficialVendorAdmitted &&
           a.spineClaimOfficialV15 == b.spineClaimOfficialV15 && a.computeEnabled == b.computeEnabled &&
           a.computeRequiresStateful == b.computeRequiresStateful && a.computeLiveVerified == b.computeLiveVerified &&
           a.computeMode == b.computeMode && a.computeDrawMode == b.computeDrawMode &&
           a.summarySha == b.summarySha;
}

[[nodiscard]] bool ParseMaterialsArray(StringView arrSlice, WindowsColdStartMaterialRecord* outRecs,
                                       uint32_t& outCount) noexcept {
    outCount = 0u;
    JsonCursor cur(arrSlice);
    cur.SkipWs();
    if (cur.Eof() || cur.Peek() != '[') {
        return false;
    }
    ++cur.pos;
    cur.SkipWs();
    if (!cur.Eof() && cur.Peek() == ']') {
        ++cur.pos;
        cur.SkipWs();
        return cur.Eof();
    }
    for (;;) {
        if (outCount >= kDefaultMaterialPipelineSlots) {
            return false;
        }
        cur.SkipWs();
        const size_t start = cur.pos;
        if (!SkipJsonValue(cur, 1u)) {
            return false;
        }
        const StringView elem(cur.data + start, cur.pos - start);
        WindowsColdStartMaterialRecord rec{};
        size_t matIdLen = 0u, passIdLen = 0u;
        char vsBuf[80]{}, fsBuf[80]{}, matBuf[80]{}, vtxBuf[80]{};
        size_t vsLen = 0u, fsLen = 0u, matLen = 0u, vtxLen = 0u;
        if (!ReadRequiredString(elem, StringView("materialId"), rec.materialId, sizeof(rec.materialId), matIdLen) ||
            matIdLen == 0u || StringView(rec.materialId, matIdLen).StartsWith(StringView("Runtime2D.")) ||
            !ReadRequiredString(elem, StringView("passId"), rec.passId, sizeof(rec.passId), passIdLen) ||
            passIdLen == 0u ||
            !ReadRequiredString(elem, StringView("vsLayoutSha256"), vsBuf, sizeof(vsBuf), vsLen) ||
            !ReadRequiredString(elem, StringView("fsLayoutSha256"), fsBuf, sizeof(fsBuf), fsLen) ||
            !ReadRequiredString(elem, StringView("materialLayoutSha256"), matBuf, sizeof(matBuf), matLen) ||
            !ParseSha256Hex(StringView(vsBuf, vsLen), rec.vsLayoutSha256) ||
            !ParseSha256Hex(StringView(fsBuf, fsLen), rec.fsLayoutSha256) ||
            !ParseSha256Hex(StringView(matBuf, matLen), rec.materialLayoutSha256) ||
            rec.vsLayoutSha256.IsZero() || rec.fsLayoutSha256.IsZero() || rec.materialLayoutSha256.IsZero()) {
            return false;
        }
        StringView vtxSlice{};
        const FieldLookupStatus vtxSt = FindObjectField(elem, StringView("vertexLayoutSha256"), vtxSlice);
        if (vtxSt == FieldLookupStatus::Malformed) {
            return false;
        }
        if (vtxSt == FieldLookupStatus::Found) {
            if (!ParseStringSlice(vtxSlice, vtxBuf, sizeof(vtxBuf), vtxLen) ||
                !ParseSha256Hex(StringView(vtxBuf, vtxLen), rec.vertexLayoutSha256) ||
                rec.vertexLayoutSha256.IsZero()) {
                return false;
            }
            rec.checkVertexLayout = true;
        }
        uint64_t slotVal = static_cast<uint64_t>(outCount + 1u);
        StringView slotSlice{};
        const FieldLookupStatus slotSt = FindObjectField(elem, StringView("materialSlotId"), slotSlice);
        if (slotSt == FieldLookupStatus::Malformed) {
            return false;
        }
        if (slotSt == FieldLookupStatus::Found && !ParseU64Slice(slotSlice, slotVal)) {
            return false;
        }
        if (slotVal == 0u || slotVal > kDefaultMaterialPipelineSlots) {
            return false;
        }
        rec.materialSlotId = static_cast<uint32_t>(slotVal);
        bool sameSlotAlreadyRecorded = false;
        for (uint32_t prev = 0u; prev < outCount; ++prev) {
            if (outRecs[prev].materialSlotId == rec.materialSlotId) {
                if (strcmp(outRecs[prev].materialId, rec.materialId) != 0 ||
                    strcmp(outRecs[prev].passId, rec.passId) != 0) {
                    return false;
                }
                sameSlotAlreadyRecorded = true;
                break;
            }
        }
        StringView blendSlice{};
        const FieldLookupStatus blendSt = FindObjectField(elem, StringView("blendMode"), blendSlice);
        if (blendSt == FieldLookupStatus::Malformed) {
            return false;
        }
        if (blendSt == FieldLookupStatus::Found) {
            char blendBuf[32]{};
            size_t blendLen = 0u;
            uint64_t blendCode = 0u;
            if (ParseStringSlice(blendSlice, blendBuf, sizeof(blendBuf), blendLen)) {
                if (!ParseBlendModeString(StringView(blendBuf, blendLen), rec.blendMode)) {
                    return false;
                }
            } else if (ParseU64Slice(blendSlice, blendCode) && blendCode <= 4u) {
                rec.blendMode = static_cast<render::BlendMode2D>(blendCode);
            } else {
                return false;
            }
        }
        if (!ReadOptionalBool(elem, StringView("isMesh"), false, rec.isMesh)) {
            return false;
        }
        rec.active = true;
        if (!sameSlotAlreadyRecorded) {
            outRecs[outCount++] = rec;
        }

        cur.SkipWs();
        if (cur.Eof()) {
            return false;
        }
        if (cur.Peek() == ']') {
            ++cur.pos;
            cur.SkipWs();
            return cur.Eof();
        }
        if (cur.Peek() != ',') {
            return false;
        }
        ++cur.pos;
    }
}

[[nodiscard]] bool SameMaterials(const WindowsColdStartMaterialRecord* a, uint32_t aCount,
                                 const WindowsColdStartMaterialRecord* b, uint32_t bCount) noexcept {
    if (aCount != bCount) {
        return false;
    }
    for (uint32_t i = 0u; i < aCount; ++i) {
        if (a[i].materialSlotId != b[i].materialSlotId || a[i].blendMode != b[i].blendMode ||
            a[i].isMesh != b[i].isMesh || a[i].checkVertexLayout != b[i].checkVertexLayout ||
            a[i].vsLayoutSha256 != b[i].vsLayoutSha256 || a[i].fsLayoutSha256 != b[i].fsLayoutSha256 ||
            a[i].materialLayoutSha256 != b[i].materialLayoutSha256 ||
            a[i].vertexLayoutSha256 != b[i].vertexLayoutSha256 ||
            strcmp(a[i].materialId, b[i].materialId) != 0 || strcmp(a[i].passId, b[i].passId) != 0) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool ResolvePackageDirectory(StringView explicitDir, char* outDir, size_t outCap,
                                           bool& outRequired) noexcept {
    outDir[0] = '\0';
    if (!explicitDir.IsEmpty()) {
        outRequired = true;
        CopyBounded(outDir, outCap, explicitDir);
        return outDir[0] != '\0';
    }
#if defined(_WIN32)
    wchar_t envW[512]{};
    const DWORD envLen = GetEnvironmentVariableW(L"NOVA_WINDOWS_PACKAGE_DIR", envW, 512u);
    if (envLen > 0u && envLen < 512u) {
        const int utf8Len = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, envW, static_cast<int>(envLen),
                                                outDir, static_cast<int>(outCap - 1u), nullptr, nullptr);
        if (utf8Len > 0) {
            outDir[utf8Len] = '\0';
            outRequired = true;
            return true;
        }
    }
    wchar_t exeW[512]{};
    const DWORD exeLen = GetModuleFileNameW(nullptr, exeW, 512u);
    if (exeLen > 0u && exeLen < 512u) {
        DWORD slash = exeLen;
        while (slash > 0u && exeW[slash - 1u] != L'\\' && exeW[slash - 1u] != L'/') {
            --slash;
        }
        if (slash > 1u) {
            char exeDir[512]{};
            const int utf8Len = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, exeW, static_cast<int>(slash - 1u),
                                                    exeDir, static_cast<int>(sizeof(exeDir) - 1u), nullptr, nullptr);
            if (utf8Len > 0) {
                exeDir[utf8Len] = '\0';
                char probe[768]{};
                if (JoinPath(probe, sizeof(probe), StringView(exeDir, static_cast<size_t>(utf8Len)),
                             StringView("build-manifest.json")) &&
                    FileExistsRegular(probe)) {
                    CopyBounded(outDir, outCap, StringView(exeDir, static_cast<size_t>(utf8Len)));
                    return true;
                }
            }
        }
    }
#endif
    if (FileExistsRegular("build-manifest.json")) {
        CopyBounded(outDir, outCap, StringView("."));
        return true;
    }
    return false;
}

} // namespace

bool IsValidWindowsUiThemeId(StringView themeId) noexcept {
    if (themeId.IsEmpty() || themeId.Data() == nullptr || themeId.Size() >= 64u) {
        return false;
    }
    const char first = themeId[0];
    const bool firstOk = (first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z') ||
                         (first >= '0' && first <= '9');
    if (!firstOk) {
        return false;
    }
    for (size_t i = 0u; i < themeId.Size(); ++i) {
        const char c = themeId[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '.' || c == '_' || c == '-';
        if (!ok) {
            return false;
        }
        if (c == '.' && i + 1u < themeId.Size() && themeId[i + 1u] == '.') {
            return false;
        }
    }
    return true;
}

Result<WindowsManifestUiThemeConfig> ParseWindowsManifestUiThemeConfig(StringView manifestJson) noexcept {
    if (!ValidateJsonDocument(manifestJson)) {
        return Result<WindowsManifestUiThemeConfig>::Failure(
            MakeWiringError(ErrorCode::IncompatibleContent, "malformed manifest JSON for UI theme config", 60u));
    }
    WindowsManifestUiThemeConfig out{};

    StringView uiSlice{};
    const FieldLookupStatus uiSt = FindObjectField(manifestJson, StringView("ui"), uiSlice);
    if (uiSt == FieldLookupStatus::Malformed) {
        return Result<WindowsManifestUiThemeConfig>::Failure(
            MakeWiringError(ErrorCode::IncompatibleContent, "malformed manifest 'ui' field", 61u));
    }
    if (uiSt == FieldLookupStatus::Found && !IsJsonNullSlice(uiSlice)) {
        JsonCursor uiCur(uiSlice);
        uiCur.SkipWs();
        if (uiCur.Eof() || uiCur.Peek() != '{') {
            return Result<WindowsManifestUiThemeConfig>::Failure(
                MakeWiringError(ErrorCode::InvalidArgument, "manifest 'ui' must be a JSON object", 62u));
        }
        out.hasUiBlock = true;

        StringView dtSlice{};
        const FieldLookupStatus dtSt = FindObjectField(uiSlice, StringView("defaultTheme"), dtSlice);
        if (dtSt == FieldLookupStatus::Malformed) {
            return Result<WindowsManifestUiThemeConfig>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "malformed ui.defaultTheme field", 63u));
        }
        if (dtSt == FieldLookupStatus::Found && !IsJsonNullSlice(dtSlice)) {
            size_t dtLen = 0u;
            if (!ParseStringSlice(dtSlice, out.defaultTheme, sizeof(out.defaultTheme), dtLen) ||
                !IsValidWindowsUiThemeId(StringView(out.defaultTheme, dtLen))) {
                return Result<WindowsManifestUiThemeConfig>::Failure(
                    MakeWiringError(ErrorCode::InvalidArgument, "invalid ui.defaultTheme identifier", 64u));
            }
            out.hasDefaultTheme = true;
        }

        StringView tjSlice{};
        const FieldLookupStatus tjSt = FindObjectField(uiSlice, StringView("themesJson"), tjSlice);
        if (tjSt == FieldLookupStatus::Malformed) {
            return Result<WindowsManifestUiThemeConfig>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "malformed ui.themesJson field", 65u));
        }
        if (tjSt == FieldLookupStatus::Found && !IsJsonNullSlice(tjSlice)) {
            size_t tjLen = 0u;
            if (!ParseStringSlice(tjSlice, out.themesJsonPath, sizeof(out.themesJsonPath), tjLen) ||
                !IsSafeRelativePath(StringView(out.themesJsonPath, tjLen))) {
                return Result<WindowsManifestUiThemeConfig>::Failure(
                    MakeWiringError(ErrorCode::InvalidArgument, "unsafe or invalid ui.themesJson path", 66u));
            }
            out.hasThemesJson = true;
        }

        StringView inlineThemesSlice{};
        const FieldLookupStatus itSt = FindObjectField(uiSlice, StringView("themes"), inlineThemesSlice);
        if (itSt == FieldLookupStatus::Malformed) {
            return Result<WindowsManifestUiThemeConfig>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "malformed ui.themes field", 67u));
        }
        if (itSt == FieldLookupStatus::Found && !IsJsonNullSlice(inlineThemesSlice)) {
            JsonCursor itCur(inlineThemesSlice);
            itCur.SkipWs();
            if (itCur.Eof() || itCur.Peek() != '[') {
                return Result<WindowsManifestUiThemeConfig>::Failure(
                    MakeWiringError(ErrorCode::InvalidArgument, "ui.themes must be a JSON array", 68u));
            }
            out.hasInlineThemes = true;
        }
    }

    auto applyExtraThemesPath = [&](StringView candidateSlice, uint32_t errPos) noexcept -> Result<void> {
        char pathBuf[256]{};
        size_t pathLen = 0u;
        if (!ParseStringSlice(candidateSlice, pathBuf, sizeof(pathBuf), pathLen) ||
            !IsSafeRelativePath(StringView(pathBuf, pathLen))) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::InvalidArgument, "unsafe or invalid uiThemesJson path", errPos));
        }
        if (out.hasThemesJson && strcmp(out.themesJsonPath, pathBuf) != 0) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "conflicting uiThemesJson paths in manifest", errPos));
        }
        CopyBounded(out.themesJsonPath, sizeof(out.themesJsonPath), StringView(pathBuf, pathLen));
        out.hasThemesJson = true;
        return Result<void>::Success();
    };

    // Optional top-level uiThemesJson.
    StringView topThemesSlice{};
    const FieldLookupStatus topThemesSt = FindObjectField(manifestJson, StringView("uiThemesJson"), topThemesSlice);
    if (topThemesSt == FieldLookupStatus::Malformed) {
        return Result<WindowsManifestUiThemeConfig>::Failure(
            MakeWiringError(ErrorCode::IncompatibleContent, "malformed top-level uiThemesJson", 69u));
    }
    if (topThemesSt == FieldLookupStatus::Found && !IsJsonNullSlice(topThemesSlice)) {
        Result<void> r = applyExtraThemesPath(topThemesSlice, 70u);
        if (r.IsErr()) {
            return r.GetError();
        }
    }

    // Optional runtime2d.uiThemesJson (emitted by project_builder into bootstrap.pak).
    StringView r2dSlice{};
    const FieldLookupStatus r2dSt = FindObjectField(manifestJson, StringView("runtime2d"), r2dSlice);
    if (r2dSt == FieldLookupStatus::Malformed) {
        return Result<WindowsManifestUiThemeConfig>::Failure(
            MakeWiringError(ErrorCode::IncompatibleContent, "malformed runtime2d object", 71u));
    }
    if (r2dSt == FieldLookupStatus::Found && !IsJsonNullSlice(r2dSlice)) {
        JsonCursor r2dCur(r2dSlice);
        r2dCur.SkipWs();
        if (!r2dCur.Eof() && r2dCur.Peek() == '{') {
            StringView r2dThemesSlice{};
            const FieldLookupStatus r2dThemesSt =
                FindObjectField(r2dSlice, StringView("uiThemesJson"), r2dThemesSlice);
            if (r2dThemesSt == FieldLookupStatus::Malformed) {
                return Result<WindowsManifestUiThemeConfig>::Failure(
                    MakeWiringError(ErrorCode::IncompatibleContent, "malformed runtime2d.uiThemesJson", 72u));
            }
            if (r2dThemesSt == FieldLookupStatus::Found && !IsJsonNullSlice(r2dThemesSlice)) {
                Result<void> r = applyExtraThemesPath(r2dThemesSlice, 73u);
                if (r.IsErr()) {
                    return r.GetError();
                }
            }
        }
    }

    return Result<WindowsManifestUiThemeConfig>::Success(out);
}

void UnloadWindowsManifestPlugins(WindowsColdStartState& state,
                                  WindowsPluginUnloadReport* outReport) noexcept {
    state.UnloadPlugins(outReport);
}

Result<ManifestWorkerThreadConfig> LoadWindowsManifestWorkerConfig(StringView explicitPackageDir,
                                                                   AllocatorContext allocator,
                                                                   int32_t defaultPolicy) noexcept {
    Result<ResolvedWorkerThreadConfig> defaultResolved = ResolveWorkerThreadPolicy(defaultPolicy);
    if (defaultResolved.IsErr()) {
        return defaultResolved.GetError();
    }
    ManifestWorkerThreadConfig fallback{};
    fallback.config.policy = defaultPolicy;
    fallback.resolved = defaultResolved.Value();
    if (!allocator.IsValid()) {
        return Result<ManifestWorkerThreadConfig>::Failure(
            MakeWiringError(ErrorCode::InvalidState, "allocator not initialized for manifest worker config", 9u));
    }

    char pkgDir[512]{};
    bool mustHaveManifest = false;
    const bool foundDir = ResolvePackageDirectory(explicitPackageDir, pkgDir, sizeof(pkgDir), mustHaveManifest);
    if (!foundDir) {
        return Result<ManifestWorkerThreadConfig>::Success(fallback);
    }

    char manifestPath[768]{};
    if (!JoinPath(manifestPath, sizeof(manifestPath), StringView(pkgDir), StringView("build-manifest.json"))) {
        return Result<ManifestWorkerThreadConfig>::Failure(
            MakeWiringError(ErrorCode::InvalidArgument, "package directory path too long", 12u));
    }
    Array<uint8_t> manifestRaw(allocator);
    Result<void> readMan = ReadFileBounded(manifestPath, kMaxManifestBytes, allocator, manifestRaw);
    if (readMan.IsErr()) {
        // Missing manifest is deferred to LoadAndWireWindowsPackagePresentation so startup mount order is preserved.
        if (readMan.Code() == ErrorCode::NotFound) {
            return Result<ManifestWorkerThreadConfig>::Success(fallback);
        }
        return readMan.GetError();
    }
    const StringView manifestJson(reinterpret_cast<const char*>(manifestRaw.Data()), manifestRaw.Size());
    return ParseManifestWorkerThreadConfig(manifestJson, defaultPolicy);
}

Result<void> LoadAndWireWindowsPackagePresentation(Runtime2DApp& app, StringView explicitPackageDir,
                                                   WindowsColdStartState& outState, AllocatorContext allocator,
                                                   bool requireManifest) noexcept {
    outState.Reset();
    if (!app.IsInitialized() || !allocator.IsValid()) {
        return Result<void>::Failure(MakeWiringError(ErrorCode::InvalidState, "app or allocator not initialized", 10u));
    }

    char pkgDir[512]{};
    bool mustHaveManifest = requireManifest;
    const bool foundDir = ResolvePackageDirectory(explicitPackageDir, pkgDir, sizeof(pkgDir), mustHaveManifest);
    if (!foundDir) {
        if (mustHaveManifest) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::NotFound, "required build-manifest.json not found in package directory", 11u));
        }
        return Result<void>::Success();
    }

    char manifestPath[768]{};
    if (!JoinPath(manifestPath, sizeof(manifestPath), StringView(pkgDir), StringView("build-manifest.json"))) {
        return Result<void>::Failure(MakeWiringError(ErrorCode::InvalidArgument, "package directory path too long", 12u));
    }
    Array<uint8_t> manifestRaw(allocator);
    Result<void> readMan = ReadFileBounded(manifestPath, kMaxManifestBytes, allocator, manifestRaw);
    if (readMan.IsErr()) {
        if (!mustHaveManifest && readMan.Code() == ErrorCode::NotFound) {
            return Result<void>::Success();
        }
        return readMan;
    }
    const StringView manifestJson(reinterpret_cast<const char*>(manifestRaw.Data()), manifestRaw.Size());
    if (!ValidateJsonDocument(manifestJson)) {
        return Result<void>::Failure(MakeWiringError(ErrorCode::IncompatibleContent, "corrupt build-manifest.json", 13u));
    }

    // Validate top-level identity & target/backend agreement.
    uint64_t schemaVer = 0u, engineAbi = 0u;
    char targetBuf[32]{}, buildIdBuf[128]{}, gameIdBuf[128]{}, apiShaBuf[80]{};
    size_t targetLen = 0u, buildIdLen = 0u, gameIdLen = 0u, apiShaLen = 0u;
    if (!ReadRequiredU64(manifestJson, StringView("schemaVersion"), schemaVer) || schemaVer != 1u ||
        !ReadRequiredU64(manifestJson, StringView("engineABI"), engineAbi) || engineAbi != 1u ||
        !ReadRequiredString(manifestJson, StringView("target"), targetBuf, sizeof(targetBuf), targetLen) ||
        StringView(targetBuf, targetLen) != StringView("windows") ||
        !ReadRequiredString(manifestJson, StringView("buildId"), buildIdBuf, sizeof(buildIdBuf), buildIdLen) ||
        buildIdLen == 0u ||
        !ReadRequiredString(manifestJson, StringView("gameId"), gameIdBuf, sizeof(gameIdBuf), gameIdLen) ||
        gameIdLen == 0u) {
        return Result<void>::Failure(
            MakeWiringError(ErrorCode::IncompatibleContent, "invalid Windows build-manifest.json identity", 14u));
    }
    const StringView activeBuildId = app.ActiveBuildId();
    if (!activeBuildId.IsEmpty() && activeBuildId != StringView(buildIdBuf, buildIdLen)) {
        return Result<void>::Failure(
            MakeWiringError(ErrorCode::IncompatibleContent, "build-manifest buildId disagrees with Runtime2DApp", 15u));
    }
    StringView capsSlice{};
    char gpuBackendBuf[32]{};
    size_t gpuBackendLen = 0u;
    if (FindObjectField(manifestJson, StringView("capabilityTable"), capsSlice) != FieldLookupStatus::Found ||
        !ReadRequiredString(capsSlice, StringView("gpuBackend"), gpuBackendBuf, sizeof(gpuBackendBuf), gpuBackendLen) ||
        StringView(gpuBackendBuf, gpuBackendLen) != StringView("D3D12")) {
        return Result<void>::Failure(
            MakeWiringError(ErrorCode::IncompatibleContent, "build-manifest capabilityTable requires D3D12", 16u));
    }

    LayoutDigest32 apiSchemaSha{};
    if (ReadRequiredString(manifestJson, StringView("apiSchemaSha256"), apiShaBuf, sizeof(apiShaBuf), apiShaLen)) {
        if (!ParseSha256Hex(StringView(apiShaBuf, apiShaLen), apiSchemaSha)) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "invalid apiSchemaSha256 in build-manifest", 17u));
        }
    }
    LayoutDigest32 prewarmSha{};
    StringView prewarmSlice{};
    if (FindObjectField(manifestJson, StringView("prewarmManifest"), prewarmSlice) == FieldLookupStatus::Found) {
        char pwShaBuf[80]{};
        size_t pwShaLen = 0u;
        if (!ReadRequiredString(prewarmSlice, StringView("sha256"), pwShaBuf, sizeof(pwShaBuf), pwShaLen) ||
            !ParseSha256Hex(StringView(pwShaBuf, pwShaLen), prewarmSha)) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "invalid prewarmManifest.sha256", 18u));
        }
    }

    // Verify and load content/bootstrap.pak using manifest.artifacts digest.
    uint64_t bootSize = 0u;
    LayoutDigest32 bootSha{};
    if (!FindArtifactRecord(manifestJson, StringView("content/bootstrap.pak"), StringView("bootstrap"), bootSize, bootSha) ||
        bootSize == 0u || bootSize > kMaxBootstrapBytes) {
        return Result<void>::Failure(
            MakeWiringError(ErrorCode::IncompatibleContent, "missing or invalid bootstrap.pak artifact record", 19u));
    }
    char bootPath[768]{};
    if (!JoinPath(bootPath, sizeof(bootPath), StringView(pkgDir), StringView("content/bootstrap.pak"))) {
        return Result<void>::Failure(MakeWiringError(ErrorCode::InvalidArgument, "bootstrap path too long", 20u));
    }
    Array<uint8_t> bootRaw(allocator);
    Result<void> readBoot = ReadFileBounded(bootPath, kMaxBootstrapBytes, allocator, bootRaw);
    if (readBoot.IsErr()) {
        return readBoot;
    }
    if (bootRaw.Size() != bootSize || !VerifyDigestMatches(bootRaw.AsSpan(), bootSha)) {
        return Result<void>::Failure(
            MakeWiringError(ErrorCode::IncompatibleContent, "bootstrap.pak size or SHA-256 mismatch", 21u));
    }
    const StringView bootJson(reinterpret_cast<const char*>(bootRaw.Data()), bootRaw.Size());
    if (!ValidateJsonDocument(bootJson)) {
        return Result<void>::Failure(MakeWiringError(ErrorCode::IncompatibleContent, "corrupt bootstrap.pak JSON", 22u));
    }
    char bBuildBuf[128]{}, bGameBuf[128]{};
    size_t bBuildLen = 0u, bGameLen = 0u;
    if (!ReadRequiredString(bootJson, StringView("buildId"), bBuildBuf, sizeof(bBuildBuf), bBuildLen) ||
        StringView(bBuildBuf, bBuildLen) != StringView(buildIdBuf, buildIdLen) ||
        !ReadRequiredString(bootJson, StringView("gameId"), bGameBuf, sizeof(bGameBuf), bGameLen) ||
        StringView(bGameBuf, bGameLen) != StringView(gameIdBuf, gameIdLen)) {
        return Result<void>::Failure(
            MakeWiringError(ErrorCode::IncompatibleContent, "bootstrap.pak identity disagrees with build-manifest", 23u));
    }

    // 1. Parse & cross-check presentationCatalog (manifest <-> bootstrap.pak).
    StringView mCatSlice{}, bCatSlice{};
    const FieldLookupStatus mCatSt = FindObjectField(manifestJson, StringView("presentationCatalog"), mCatSlice);
    const FieldLookupStatus bCatSt = FindObjectField(bootJson, StringView("presentationCatalog"), bCatSlice);
    if (mCatSt == FieldLookupStatus::Malformed || bCatSt == FieldLookupStatus::Malformed || mCatSt != bCatSt) {
        return Result<void>::Failure(
            MakeWiringError(ErrorCode::IncompatibleContent, "presentationCatalog mismatch between manifest and bootstrap", 24u));
    }
    ParsedCatalogMeta catMeta{};
    if (mCatSt == FieldLookupStatus::Found) {
        ParsedCatalogMeta bCatMeta{};
        if (!ParseCatalogMetaObject(mCatSlice, catMeta) || !ParseCatalogMetaObject(bCatSlice, bCatMeta) ||
            !SameCatalogMeta(catMeta, bCatMeta)) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "invalid or mismatched presentationCatalog metadata", 25u));
        }
    }

    // 2. Parse & cross-check presentationProfile (Spine/Compute switches).
    StringView mProfSlice{}, bProfSlice{};
    const FieldLookupStatus mProfSt = FindObjectField(manifestJson, StringView("presentationProfile"), mProfSlice);
    const FieldLookupStatus bProfSt = FindObjectField(bootJson, StringView("presentationProfile"), bProfSlice);
    if (mProfSt == FieldLookupStatus::Malformed || bProfSt == FieldLookupStatus::Malformed || mProfSt != bProfSt) {
        return Result<void>::Failure(
            MakeWiringError(ErrorCode::IncompatibleContent, "presentationProfile mismatch between manifest and bootstrap", 26u));
    }
    ParsedProfileSwitches prof{};
    if (mProfSt == FieldLookupStatus::Found) {
        ParsedProfileSwitches bProf{};
        if (!ParseProfileSwitchesObject(mProfSlice, StringView("windows"), StringView("D3D12"), prof) ||
            !ParseProfileSwitchesObject(bProfSlice, StringView("windows"), StringView("D3D12"), bProf) ||
            !SameProfileSwitches(prof, bProf)) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "invalid or mismatched presentationProfile switches", 27u));
        }
        if (catMeta.present && catMeta.spineEnabled && !prof.spineEnabled) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "presentationCatalog spineEnabled conflicts with profile", 28u));
        }
    } else if (catMeta.present) {
        prof.spineEnabled = catMeta.spineEnabled;
        prof.computeEnabled = catMeta.computeEnabled;
    }

    // 2b. Optional presentationFeatures cross-check & fallback (#35 additive contract).
    StringView mFeatSlice{}, bFeatSlice{};
    const FieldLookupStatus mFeatSt = FindObjectField(manifestJson, StringView("presentationFeatures"), mFeatSlice);
    const FieldLookupStatus bFeatSt = FindObjectField(bootJson, StringView("presentationFeatures"), bFeatSlice);
    if (mFeatSt == FieldLookupStatus::Malformed || bFeatSt == FieldLookupStatus::Malformed || mFeatSt != bFeatSt) {
        return Result<void>::Failure(
            MakeWiringError(ErrorCode::IncompatibleContent, "presentationFeatures mismatch between manifest and bootstrap", 28u));
    }
    if (mFeatSt == FieldLookupStatus::Found) {
        bool mSpine = false, mComp = false, mOfficial = false;
        bool bSpine = false, bComp = false, bOfficial = false;
        if (!ReadRequiredBool(mFeatSlice, StringView("spineEnabled"), mSpine) ||
            !ReadRequiredBool(mFeatSlice, StringView("computeEnabled"), mComp) ||
            !ReadOptionalBool(mFeatSlice, StringView("officialSpineVendorAdmitted"), false, mOfficial) ||
            !ReadRequiredBool(bFeatSlice, StringView("spineEnabled"), bSpine) ||
            !ReadRequiredBool(bFeatSlice, StringView("computeEnabled"), bComp) ||
            !ReadOptionalBool(bFeatSlice, StringView("officialSpineVendorAdmitted"), false, bOfficial) ||
            mSpine != bSpine || mComp != bComp || mOfficial != bOfficial) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "invalid or mismatched presentationFeatures", 28u));
        }
        if (prof.present) {
            if (prof.spineEnabled != mSpine || prof.computeEnabled != mComp ||
                prof.spineOfficialVendorAdmitted != mOfficial) {
                return Result<void>::Failure(
                    MakeWiringError(ErrorCode::IncompatibleContent, "presentationFeatures disagrees with presentationProfile", 28u));
            }
        } else {
            prof.present = true;
            prof.spineEnabled = mSpine;
            prof.computeEnabled = mComp;
            prof.spineOfficialVendorAdmitted = mOfficial;
        }
    }

    if ((prof.spineRequired || prof.spineOfficialVendorAdmitted) &&
        (!prof.spineEnabled || !catMeta.present || catMeta.explicitEmpty || !catMeta.spineEnabled)) {
        return Result<void>::Failure(
            MakeWiringError(ErrorCode::IncompatibleContent, "official Spine requires an enabled nonempty catalog", 28u));
    }
    // 3. Parse & cross-check projectShaderMaterials (TD-019).
    StringView mMatSlice{}, bMatSlice{};
    const FieldLookupStatus mMatSt = FindObjectField(manifestJson, StringView("projectShaderMaterials"), mMatSlice);
    const FieldLookupStatus bMatSt = FindObjectField(bootJson, StringView("projectShaderMaterials"), bMatSlice);
    if (mMatSt == FieldLookupStatus::Malformed || bMatSt == FieldLookupStatus::Malformed) {
        return Result<void>::Failure(
            MakeWiringError(ErrorCode::IncompatibleContent, "malformed projectShaderMaterials array", 29u));
    }
    WindowsColdStartMaterialRecord parsedMats[kDefaultMaterialPipelineSlots]{};
    uint32_t parsedMatCount = 0u;
    if (mMatSt == FieldLookupStatus::Found || bMatSt == FieldLookupStatus::Found) {
        if (mMatSt != bMatSt) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "projectShaderMaterials missing in manifest or bootstrap", 30u));
        }
        WindowsColdStartMaterialRecord bootMats[kDefaultMaterialPipelineSlots]{};
        uint32_t bootMatCount = 0u;
        if (!ParseMaterialsArray(mMatSlice, parsedMats, parsedMatCount) ||
            !ParseMaterialsArray(bMatSlice, bootMats, bootMatCount) ||
            !SameMaterials(parsedMats, parsedMatCount, bootMats, bootMatCount)) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "invalid or mismatched projectShaderMaterials", 31u));
        }
    }

    // 3b. Parse & cross-check optional runtime.workerThreads (manifest <-> bootstrap.pak).
    const int32_t currentWorkerPolicy = app.QueryJobDiagnostics().configuredPolicy;
    Result<ManifestWorkerThreadConfig> mWorkerRes =
        ParseManifestWorkerThreadConfig(manifestJson, currentWorkerPolicy);
    if (mWorkerRes.IsErr()) {
        return mWorkerRes.GetError();
    }
    Result<ManifestWorkerThreadConfig> bWorkerRes =
        ParseManifestWorkerThreadConfig(bootJson, currentWorkerPolicy);
    if (bWorkerRes.IsErr()) {
        return bWorkerRes.GetError();
    }
    const ManifestWorkerThreadConfig& mWorker = mWorkerRes.Value();
    const ManifestWorkerThreadConfig& bWorker = bWorkerRes.Value();
    if (mWorker.hasRuntimeBlock != bWorker.hasRuntimeBlock ||
        mWorker.hasWorkerThreads != bWorker.hasWorkerThreads ||
        (mWorker.hasWorkerThreads && mWorker.config.policy != bWorker.config.policy)) {
        return Result<void>::Failure(MakeWiringError(
            ErrorCode::IncompatibleContent, "runtime.workerThreads disagrees between manifest and bootstrap", 31u));
    }

    // 3c. Parse & cross-check optional UI theme config (`ui.defaultTheme`, `ui.themesJson`, `runtime2d.uiThemesJson`).
    Result<WindowsManifestUiThemeConfig> mUiRes = ParseWindowsManifestUiThemeConfig(manifestJson);
    if (mUiRes.IsErr()) {
        return mUiRes.GetError();
    }
    Result<WindowsManifestUiThemeConfig> bUiRes = ParseWindowsManifestUiThemeConfig(bootJson);
    if (bUiRes.IsErr()) {
        return bUiRes.GetError();
    }
    const WindowsManifestUiThemeConfig& mUi = mUiRes.Value();
    const WindowsManifestUiThemeConfig& bUi = bUiRes.Value();
    if (mUi.hasUiBlock != bUi.hasUiBlock || mUi.hasDefaultTheme != bUi.hasDefaultTheme ||
        (mUi.hasDefaultTheme && strcmp(mUi.defaultTheme, bUi.defaultTheme) != 0)) {
        return Result<void>::Failure(MakeWiringError(
            ErrorCode::IncompatibleContent, "ui.defaultTheme disagrees between manifest and bootstrap", 31u));
    }
    if (mUi.hasThemesJson && bUi.hasThemesJson && strcmp(mUi.themesJsonPath, bUi.themesJsonPath) != 0) {
        return Result<void>::Failure(MakeWiringError(
            ErrorCode::IncompatibleContent, "uiThemesJson disagrees between manifest and bootstrap", 31u));
    }
    char resolvedUiThemesRel[256]{};
    if (mUi.hasThemesJson) {
        CopyBounded(resolvedUiThemesRel, sizeof(resolvedUiThemesRel), StringView(mUi.themesJsonPath));
    } else if (bUi.hasThemesJson) {
        CopyBounded(resolvedUiThemesRel, sizeof(resolvedUiThemesRel), StringView(bUi.themesJsonPath));
    }

    Array<uint8_t> uiThemesFileBytes(allocator);
    char uiThemesFileDefault[64]{};
    bool hasUiThemesFile = false;
    if (resolvedUiThemesRel[0] != '\0') {
        const StringView relView(resolvedUiThemesRel);
        char artPathBuf[320]{};
        if (relView.StartsWith(StringView("content/"))) {
            CopyBounded(artPathBuf, sizeof(artPathBuf), relView);
        } else if (!JoinPath(artPathBuf, sizeof(artPathBuf), StringView("content"), relView)) {
            return Result<void>::Failure(MakeWiringError(ErrorCode::InvalidArgument, "uiThemesJson path too long", 31u));
        }
        bool hasArtRecord = false;
        uint64_t artSize = 0u;
        LayoutDigest32 artSha{};
        if (!FindArtifactRecordAnyBundle(manifestJson, StringView(artPathBuf), hasArtRecord, artSize, artSha)) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "invalid uiThemesJson artifact record", 31u));
        }
        char fullThemesPath[768]{};
        if (!JoinPath(fullThemesPath, sizeof(fullThemesPath), StringView(pkgDir), StringView(artPathBuf))) {
            return Result<void>::Failure(MakeWiringError(ErrorCode::InvalidArgument, "uiThemesJson full path too long", 31u));
        }
        if (!FileExistsRegular(fullThemesPath) && !hasArtRecord && !relView.StartsWith(StringView("content/"))) {
            if (!JoinPath(fullThemesPath, sizeof(fullThemesPath), StringView(pkgDir), relView)) {
                return Result<void>::Failure(
                    MakeWiringError(ErrorCode::InvalidArgument, "uiThemesJson fallback path too long", 31u));
            }
        }
        Result<void> readThemes = ReadFileBounded(fullThemesPath, kMaxManifestBytes, allocator, uiThemesFileBytes);
        if (readThemes.IsErr()) {
            return readThemes;
        }
        if (hasArtRecord &&
            (uiThemesFileBytes.Size() != artSize || !VerifyDigestMatches(uiThemesFileBytes.AsSpan(), artSha))) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "uiThemesJson size or SHA-256 mismatch", 31u));
        }
        const StringView themesText(reinterpret_cast<const char*>(uiThemesFileBytes.Data()), uiThemesFileBytes.Size());
        if (themesText.IsEmpty() || !ValidateJsonDocument(themesText)) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "corrupt uiThemesJson document", 31u));
        }
        StringView fileDtSlice{};
        const FieldLookupStatus fileDtSt = FindObjectField(themesText, StringView("defaultTheme"), fileDtSlice);
        if (fileDtSt == FieldLookupStatus::Malformed) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "malformed defaultTheme in uiThemesJson", 31u));
        }
        if (fileDtSt == FieldLookupStatus::Found && !IsJsonNullSlice(fileDtSlice)) {
            size_t fdtLen = 0u;
            if (!ParseStringSlice(fileDtSlice, uiThemesFileDefault, sizeof(uiThemesFileDefault), fdtLen) ||
                !IsValidWindowsUiThemeId(StringView(uiThemesFileDefault, fdtLen))) {
                return Result<void>::Failure(
                    MakeWiringError(ErrorCode::InvalidArgument, "invalid defaultTheme in uiThemesJson", 31u));
            }
        }
        hasUiThemesFile = true;
    }

    // 3d. Parse & cross-check optional native `.dll` plugins[] manifest BEFORE opening any library.
    Result<WindowsPluginManifest> mPluginsRes = ParseWindowsPluginManifest(manifestJson);
    if (mPluginsRes.IsErr()) {
        return mPluginsRes.GetError();
    }
    Result<WindowsPluginManifest> bPluginsRes = ParseWindowsPluginManifest(bootJson);
    if (bPluginsRes.IsErr()) {
        return bPluginsRes.GetError();
    }
    const WindowsPluginManifest& mPlugins = mPluginsRes.Value();
    const WindowsPluginManifest& bPlugins = bPluginsRes.Value();
    if (bPlugins.present && (!mPlugins.present || !SameWindowsPluginManifest(mPlugins, bPlugins))) {
        return Result<void>::Failure(MakeWiringError(
            ErrorCode::IncompatibleContent, "plugins[] manifest disagrees between build-manifest and bootstrap", 31u));
    }

    // 4. Load & SHA-256 verify NPAC catalog + payload + presentation_manifest.json BEFORE mutating Runtime2DApp.
    Array<uint8_t> catBytes(allocator);
    Array<uint8_t> payBytes(allocator);
    if (catMeta.present) {
        uint64_t artManSize = 0u, artCatSize = 0u, artPaySize = 0u;
        LayoutDigest32 artManSha{}, artCatSha{}, artPaySha{};
        if (!FindArtifactRecord(manifestJson, StringView(catMeta.manifestPath), StringView("bootstrap"), artManSize, artManSha) ||
            artManSha != catMeta.manifestSha || artManSize > kMaxManifestBytes ||
            !FindArtifactRecord(manifestJson, StringView(catMeta.catalogPath), StringView("bootstrap"), artCatSize, artCatSha) ||
            artCatSha != catMeta.catalogSha || artCatSize != catMeta.catalogBytes ||
            !FindArtifactRecord(manifestJson, StringView(catMeta.payloadPath), StringView("bootstrap"), artPaySize, artPaySha) ||
            artPaySha != catMeta.payloadSha || artPaySize != catMeta.payloadBytes) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "presentation catalog artifact record mismatch", 32u));
        }
        char pManFull[768]{}, pCatFull[768]{}, pPayFull[768]{};
        if (!JoinPath(pManFull, sizeof(pManFull), StringView(pkgDir), StringView(catMeta.manifestPath)) ||
            !JoinPath(pCatFull, sizeof(pCatFull), StringView(pkgDir), StringView(catMeta.catalogPath)) ||
            !JoinPath(pPayFull, sizeof(pPayFull), StringView(pkgDir), StringView(catMeta.payloadPath))) {
            return Result<void>::Failure(MakeWiringError(ErrorCode::InvalidArgument, "presentation asset path too long", 33u));
        }
        Array<uint8_t> pManBytes(allocator);
        Result<void> rMan = ReadFileBounded(pManFull, kMaxManifestBytes, allocator, pManBytes);
        if (rMan.IsErr()) {
            return rMan;
        }
        if (pManBytes.Size() != artManSize || !VerifyDigestMatches(pManBytes.AsSpan(), catMeta.manifestSha) ||
            !ValidateJsonDocument(StringView(reinterpret_cast<const char*>(pManBytes.Data()), pManBytes.Size()))) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "presentation_manifest.json corrupt or digest mismatch", 34u));
        }
        Result<void> rCat = ReadFileBounded(pCatFull, kNpacMaxCatalogBytes, allocator, catBytes);
        if (rCat.IsErr()) {
            return rCat;
        }
        if (catBytes.Size() != catMeta.catalogBytes || !VerifyDigestMatches(catBytes.AsSpan(), catMeta.catalogSha)) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "catalog.npac size or SHA-256 mismatch", 35u));
        }
        Result<void> rPay = ReadFileBounded(pPayFull, kMaxPayloadBytes, allocator, payBytes);
        if (rPay.IsErr()) {
            return rPay;
        }
        if (payBytes.Size() != catMeta.payloadBytes || !VerifyDigestMatches(payBytes.AsSpan(), catMeta.payloadSha)) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::IncompatibleContent, "payloads.nbl size or SHA-256 mismatch", 36u));
        }
    }

    // 5. Apply cold-start wiring onto live Runtime2DApp (zero manual test C++ wiring).
    if (catMeta.present || prof.present || parsedMatCount > 0u) {
        Result<void> ready = EnsureRuntimePresentationReady(app);
        if (ready.IsErr()) {
            return ready;
        }
    }
    if (catMeta.present) {
        PresentationMountOptions mountOpts{};
        mountOpts.explicitEmptyCatalog = catMeta.explicitEmpty;
        mountOpts.enableSpine = prof.spineEnabled;
        mountOpts.requireOfficialSpineVendor = prof.spineRequired || prof.spineOfficialVendorAdmitted;
        mountOpts.enableCompute = prof.computeEnabled;
        mountOpts.defaultEffectExecutionMode = prof.computeMode;
        mountOpts.apiSchemaSha256 = apiSchemaSha;
        mountOpts.shaderPackageSha256 = prewarmSha;
        Result<void> mRes = MountRuntimePresentationCatalog(app, catBytes.AsSpan(), payBytes.AsSpan(), mountOpts);
        if (mRes.IsErr()) {
            return mRes;
        }
    }
    const Renderer2D* renderer = app.Renderer();
    for (uint32_t i = 0u; i < parsedMatCount; ++i) {
        const WindowsColdStartMaterialRecord& rec = parsedMats[i];
        const rhi::RenderPipelineHandle pipe = SelectMaterialPipeline(renderer, rec.blendMode, rec.isMesh);
        if (!pipe.IsValid()) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::InvalidState, "renderer pipeline unavailable for project material", i));
        }
        MaterialPipelineDesc desc{};
        desc.materialSlotId = rec.materialSlotId;
        desc.deviceGeneration = app.ActiveDeviceGeneration();
        desc.pipeline = pipe;
        desc.blendMode = rec.blendMode;
        desc.isMesh = rec.isMesh;
        desc.vsLayoutSha256 = rec.vsLayoutSha256;
        desc.fsLayoutSha256 = rec.fsLayoutSha256;
        desc.materialLayoutSha256 = rec.materialLayoutSha256;
        desc.vertexLayoutSha256 = rec.vertexLayoutSha256;
        desc.materialId = StringView(rec.materialId);
        desc.passId = StringView(rec.passId);

        ExpectedMaterialLayout expected{};
        expected.vsLayoutSha256 = rec.vsLayoutSha256;
        expected.fsLayoutSha256 = rec.fsLayoutSha256;
        expected.materialLayoutSha256 = rec.materialLayoutSha256;
        expected.vertexLayoutSha256 = rec.vertexLayoutSha256;
        expected.checkVertexLayout = rec.checkVertexLayout;

        Result<void> regRes = RegisterRuntimeMaterialPipeline(app, desc, &expected);
        if (regRes.IsErr()) {
            return regRes;
        }
    }

    // 5b. Auto-mount optional UI theme config via Wave 2 MountRuntimeUiThemeConfigJson / SwitchRuntimeUiTheme.
    const bool uiThemeConfigured = mUi.hasDefaultTheme || mUi.hasInlineThemes || hasUiThemesFile;
    bool uiThemeMounted = false;
    char activeUiThemeBuf[64]{};
    if (uiThemeConfigured) {
        Runtime2DApp::UiGlyphStats uiProbeStats{};
        const bool uiAvailable = app.QueryUiGlyphStats(uiProbeStats);
        if (uiAvailable) {
            if (hasUiThemesFile) {
                const StringView themesJsonView(reinterpret_cast<const char*>(uiThemesFileBytes.Data()),
                                                uiThemesFileBytes.Size());
                Result<void> mountThemes = MountRuntimeUiThemeConfigJson(app, themesJsonView);
                if (mountThemes.IsErr()) {
                    return mountThemes;
                }
                if (uiThemesFileDefault[0] != '\0') {
                    CopyBounded(activeUiThemeBuf, sizeof(activeUiThemeBuf), StringView(uiThemesFileDefault));
                }
            }
            if (mUi.hasInlineThemes || (!hasUiThemesFile && mUi.hasDefaultTheme)) {
                StringView mUiSlice{};
                if (FindObjectField(manifestJson, StringView("ui"), mUiSlice) != FieldLookupStatus::Found) {
                    return Result<void>::Failure(
                        MakeWiringError(ErrorCode::IncompatibleContent, "missing manifest ui block during mount", 37u));
                }
                Result<void> mountUi = MountRuntimeUiThemeConfigJson(app, mUiSlice);
                if (mountUi.IsErr()) {
                    return mountUi;
                }
                if (mUi.hasDefaultTheme) {
                    CopyBounded(activeUiThemeBuf, sizeof(activeUiThemeBuf), StringView(mUi.defaultTheme));
                }
            } else if (hasUiThemesFile && mUi.hasDefaultTheme) {
                Result<void> swRes = SwitchRuntimeUiTheme(app, StringView(mUi.defaultTheme));
                if (swRes.IsErr()) {
                    return swRes;
                }
                CopyBounded(activeUiThemeBuf, sizeof(activeUiThemeBuf), StringView(mUi.defaultTheme));
            }
            uiThemeMounted = true;
        }
    }

    // 5c. Load & negotiate optional native `.dll` plugins via Wave 3 NovaDynamicPlugin_LoadIntoHost.
    WindowsPluginSession* loadedPluginSession = nullptr;
    int32_t pluginStatus = NOVA_EXT_OK;
    char pluginDiag[kMaxPluginDiagnosticBytes]{};
    if (mPlugins.present && mPlugins.count > 0u) {
        Result<void> plugRes = LoadWindowsPluginSession(mPlugins, StringView(pkgDir), allocator,
                                                        loadedPluginSession, pluginStatus, pluginDiag,
                                                        sizeof(pluginDiag));
        if (plugRes.IsErr()) {
            outState.pluginManifestPresent = true;
            outState.loadedPluginCount = 0u;
            outState.pluginLastStatus = pluginStatus;
            CopyBounded(outState.pluginDiagnostic, sizeof(outState.pluginDiagnostic), StringView(pluginDiag));
            return plugRes;
        }
    }

    // 6. Commit resolved cold-start state for telemetry & device-loss rebind.
    const RuntimeJobDiagnostics jobDiag = app.QueryJobDiagnostics();
    outState.manifestLoaded = true;
    outState.catalogMounted = catMeta.present;
    outState.explicitEmptyCatalog = catMeta.present && catMeta.explicitEmpty;
    outState.spineEnabled = prof.spineEnabled;
    outState.spineRequired = prof.spineRequired;
    outState.spineOfficialVendorAdmitted = prof.spineOfficialVendorAdmitted;
    outState.computeEnabled = prof.computeEnabled;
    outState.computeRequestedMode = prof.computeMode;
    outState.computeDrawMode = prof.computeDrawMode;
    outState.catalogRecordCount = static_cast<uint32_t>(catMeta.recordCount);
    outState.registeredMaterialCount = parsedMatCount;
    outState.workerConfigFromManifest = mWorker.hasWorkerThreads;
    outState.requestedWorkerPolicy = jobDiag.configuredPolicy;
    outState.resolvedWorkerThreads = app.WorkerThreadCount();
    outState.hardwareConcurrency = jobDiag.hardwareConcurrency;
    outState.workerClampedForPlatform = mWorker.resolved.clampedForPlatform;
    outState.uiThemeConfigured = uiThemeConfigured;
    outState.uiThemeMounted = uiThemeMounted;
    CopyBounded(outState.activeUiTheme, sizeof(outState.activeUiTheme), StringView(activeUiThemeBuf));
    CopyBounded(outState.uiThemesJsonPath, sizeof(outState.uiThemesJsonPath), StringView(resolvedUiThemesRel));
    outState.pluginManifestPresent = mPlugins.present;
    outState.loadedPluginCount = loadedPluginSession != nullptr ? loadedPluginSession->loadedCount : 0u;
    outState.pluginLastStatus = pluginStatus;
    CopyBounded(outState.pluginDiagnostic, sizeof(outState.pluginDiagnostic), StringView(pluginDiag));
    outState.pluginAllocator = loadedPluginSession != nullptr ? allocator : AllocatorContext{};
    outState.pluginSession = loadedPluginSession;
    CopyBounded(outState.resolvedPackageDir, sizeof(outState.resolvedPackageDir), StringView(pkgDir));
    for (uint32_t i = 0u; i < parsedMatCount; ++i) {
        outState.materials[i] = parsedMats[i];
    }
    return Result<void>::Success();
}

Result<void> RebindWindowsColdStartPresentation(Runtime2DApp& app, WindowsColdStartState& state,
                                                rhi::IDevice* activeDevice) noexcept {
    if (!app.IsInitialized()) {
        return Result<void>::Failure(MakeWiringError(ErrorCode::InvalidState, "app not initialized for rebind", 40u));
    }
    if (!state.manifestLoaded && state.registeredMaterialCount == 0u && !state.catalogMounted) {
        return Result<void>::Success();
    }
    const Renderer2D* renderer = app.Renderer();
    if (renderer == nullptr) {
        return Result<void>::Failure(MakeWiringError(ErrorCode::InvalidState, "renderer unavailable during rebind", 41u));
    }
    const uint32_t newGen = app.ActiveDeviceGeneration();
    const uint32_t newEpoch = activeDevice != nullptr ? static_cast<uint32_t>(activeDevice->GetEpoch()) : 0u;
    for (uint32_t i = 0u; i < state.registeredMaterialCount; ++i) {
        const WindowsColdStartMaterialRecord& rec = state.materials[i];
        if (!rec.active) {
            continue;
        }
        const rhi::RenderPipelineHandle pipe = SelectMaterialPipeline(renderer, rec.blendMode, rec.isMesh);
        if (!pipe.IsValid()) {
            return Result<void>::Failure(
                MakeWiringError(ErrorCode::InvalidState, "rebuilt pipeline handle unavailable for material", i));
        }
        ExpectedMaterialLayout expected{};
        expected.vsLayoutSha256 = rec.vsLayoutSha256;
        expected.fsLayoutSha256 = rec.fsLayoutSha256;
        expected.materialLayoutSha256 = rec.materialLayoutSha256;
        expected.vertexLayoutSha256 = rec.vertexLayoutSha256;
        expected.checkVertexLayout = rec.checkVertexLayout;
        Result<void> rb = RebindRuntimeMaterialPipeline(app, rec.materialSlotId, newGen, newEpoch, pipe, &expected);
        if (rb.IsErr()) {
            return rb;
        }
    }
    ++state.rebindCount;
    return Result<void>::Success();
}

} // namespace nova::windows
