#include "bundle_package.hpp"

#include <string.h>

namespace nova::bundle_test {
namespace {

Error PkgError(ErrorCode code, const char* message, uint32_t position = 0) {
    return Error{code, StringView("BundlePackage"), StringView(message), position};
}

uint32_t RotateRight(uint32_t value, uint32_t bits) noexcept {
    return (value >> bits) | (value << (32u - bits));
}

struct Sha256State {
    uint32_t hash[8];
    uint8_t block[64]{};
    size_t blockLength = 0;
    uint64_t totalBytes = 0;
};

constexpr uint32_t kSha256Round[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

void Sha256Init(Sha256State& state) noexcept {
    state.hash[0] = 0x6a09e667u;
    state.hash[1] = 0xbb67ae85u;
    state.hash[2] = 0x3c6ef372u;
    state.hash[3] = 0xa54ff53au;
    state.hash[4] = 0x510e527fu;
    state.hash[5] = 0x9b05688cu;
    state.hash[6] = 0x1f83d9abu;
    state.hash[7] = 0x5be0cd19u;
    state.blockLength = 0;
    state.totalBytes = 0;
}

void Sha256Block(Sha256State& state, const uint8_t* block) noexcept {
    uint32_t w[64]{};
    for (unsigned i = 0; i < 16; ++i) {
        w[i] = (uint32_t(block[i * 4]) << 24) | (uint32_t(block[i * 4 + 1]) << 16) |
               (uint32_t(block[i * 4 + 2]) << 8) | uint32_t(block[i * 4 + 3]);
    }
    for (unsigned i = 16; i < 64; ++i) {
        const uint32_t x = w[i - 15];
        const uint32_t y = w[i - 2];
        w[i] = w[i - 16] + (RotateRight(x, 7) ^ RotateRight(x, 18) ^ (x >> 3)) + w[i - 7] +
               (RotateRight(y, 17) ^ RotateRight(y, 19) ^ (y >> 10));
    }
    uint32_t a = state.hash[0];
    uint32_t b = state.hash[1];
    uint32_t c = state.hash[2];
    uint32_t d = state.hash[3];
    uint32_t e = state.hash[4];
    uint32_t f = state.hash[5];
    uint32_t g = state.hash[6];
    uint32_t h = state.hash[7];
    for (unsigned i = 0; i < 64; ++i) {
        const uint32_t u = h + (RotateRight(e, 6) ^ RotateRight(e, 11) ^ RotateRight(e, 25)) +
                           ((e & f) ^ (~e & g)) + kSha256Round[i] + w[i];
        const uint32_t v = (RotateRight(a, 2) ^ RotateRight(a, 13) ^ RotateRight(a, 22)) +
                           ((a & b) ^ (b & c) ^ (a & c));
        h = g;
        g = f;
        f = e;
        e = d + u;
        d = c;
        c = b;
        b = a;
        a = u + v;
    }
    state.hash[0] += a;
    state.hash[1] += b;
    state.hash[2] += c;
    state.hash[3] += d;
    state.hash[4] += e;
    state.hash[5] += f;
    state.hash[6] += g;
    state.hash[7] += h;
}

void Sha256Update(Sha256State& state, const uint8_t* data, size_t length) noexcept {
    if (data == nullptr || length == 0) {
        return;
    }
    state.totalBytes += length;
    size_t offset = 0;
    if (state.blockLength != 0) {
        const size_t need = 64 - state.blockLength;
        const size_t take = length < need ? length : need;
        memcpy(state.block + state.blockLength, data, take);
        state.blockLength += take;
        offset += take;
        if (state.blockLength == 64) {
            Sha256Block(state, state.block);
            state.blockLength = 0;
        }
    }
    while (offset + 64 <= length) {
        Sha256Block(state, data + offset);
        offset += 64;
    }
    if (offset < length) {
        state.blockLength = length - offset;
        memcpy(state.block, data + offset, state.blockLength);
    }
}

void Sha256Final(Sha256State& state, uint8_t out[32]) noexcept {
    const uint64_t bits = state.totalBytes * 8u;
    uint8_t pad[128]{};
    pad[0] = 0x80;
    const size_t padLength = state.blockLength < 56 ? (56 - state.blockLength) : (120 - state.blockLength);
    Sha256Update(state, pad, padLength);
    uint8_t lengthBytes[8];
    for (unsigned i = 0; i < 8; ++i) {
        lengthBytes[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
    }
    Sha256Update(state, lengthBytes, 8);
    for (unsigned i = 0; i < 8; ++i) {
        out[i * 4] = static_cast<uint8_t>(state.hash[i] >> 24);
        out[i * 4 + 1] = static_cast<uint8_t>(state.hash[i] >> 16);
        out[i * 4 + 2] = static_cast<uint8_t>(state.hash[i] >> 8);
        out[i * 4 + 3] = static_cast<uint8_t>(state.hash[i]);
    }
}

bool HexLower(StringView text, size_t length) noexcept {
    if (text.Size() != length) {
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        const char c = text[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    return true;
}

bool IsAlphaNum(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

char FoldAsciiLower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

bool SamePathFolded(StringView a, StringView b) noexcept {
    if (a.Size() != b.Size()) {
        return false;
    }
    for (size_t i = 0; i < a.Size(); ++i) {
        if (FoldAsciiLower(a[i]) != FoldAsciiLower(b[i])) {
            return false;
        }
    }
    return true;
}

uint32_t SaturatePosition(size_t pos) noexcept {
    return pos > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(pos);
}

class PackageJsonParser {
public:
    PackageJsonParser(AllocatorContext allocator, StringView text, BundlePackage& out)
        : m_allocator(allocator), m_text(text), m_out(out) {}

    Result<void> Parse() noexcept {
        SkipWhitespace();
        if (!Expect('{')) {
            return Fail("expected package JSON object");
        }
        SkipWhitespace();
        if (Peek() == '}') {
            return Fail("empty package JSON");
        }
        while (true) {
            SkipWhitespace();
            String key(m_allocator);
            if (!ParseString(key)) {
                return Fail("expected package field name");
            }
            SkipWhitespace();
            if (!Expect(':')) {
                return Fail("expected ':'");
            }
            SkipWhitespace();
            if (key.View() == StringView("packageFormat")) {
                if (seenFormat) return FailCode(ErrorCode::DuplicateKey, "duplicate packageFormat field");
                if (!ParseUint(m_out.packageFormat, ErrorCode::Overflow)) return Fail("packageFormat must be an integer");
                seenFormat = true;
            } else if (key.View() == StringView("version")) {
                if (seenVersion) return FailCode(ErrorCode::DuplicateKey, "duplicate version field");
                if (!ParseUint(m_out.version, ErrorCode::Overflow)) return Fail("version must be an integer");
                seenVersion = true;
            } else if (key.View() == StringView("bundleId")) {
                if (seenBundleId) return FailCode(ErrorCode::DuplicateKey, "duplicate bundleId field");
                if (!ParseString(m_out.bundleId)) return Fail("bundleId must be a string");
                seenBundleId = true;
            } else if (key.View() == StringView("gameId")) {
                if (seenGameId) return FailCode(ErrorCode::DuplicateKey, "duplicate gameId field");
                if (!ParseString(m_out.gameId)) return Fail("gameId must be a string");
                seenGameId = true;
            } else if (key.View() == StringView("ruleset")) {
                if (seenRuleset) return FailCode(ErrorCode::DuplicateKey, "duplicate ruleset field");
                if (!ParseString(m_out.ruleset)) return Fail("ruleset must be a string");
                seenRuleset = true;
            } else if (key.View() == StringView("entry")) {
                if (seenEntry) return FailCode(ErrorCode::DuplicateKey, "duplicate entry field");
                if (!ParseString(m_out.entry)) return Fail("entry must be a string");
                seenEntry = true;
            } else if (key.View() == StringView("rules")) {
                if (seenRules) return FailCode(ErrorCode::DuplicateKey, "duplicate rules field");
                if (!ParseString(m_out.rules)) return Fail("rules must be a string");
                seenRules = true;
            } else if (key.View() == StringView("dynamicDependencies")) {
                if (seenDeps) return FailCode(ErrorCode::DuplicateKey, "duplicate dynamicDependencies field");
                if (!ParseStringList(m_out.dynamicDependencies, m_out.dynamicDependencyCount,
                                     BundlePackage::kMaxDynamicDependencies))
                    return Fail("invalid dynamicDependencies");
                seenDeps = true;
            } else if (key.View() == StringView("files")) {
                if (seenFiles) return FailCode(ErrorCode::DuplicateKey, "duplicate files field");
                if (!ParseFiles()) return Fail("invalid files array");
                seenFiles = true;
            } else {
                return Fail("unknown package field");
            }
            SkipWhitespace();
            if (Peek() == ',') {
                ++m_pos;
                SkipWhitespace();
                if (Peek() == '}') return Fail("trailing comma in package JSON");
                continue;
            }
            if (Peek() == '}') {
                ++m_pos;
                break;
            }
            return Fail("expected ',' or '}'");
        }
        SkipWhitespace();
        if (m_pos != m_text.Size()) {
            return Fail("trailing data after package JSON");
        }
        if (!seenFormat || !seenVersion || !seenBundleId || !seenGameId || !seenRuleset ||
            !seenEntry || !seenRules || !seenDeps || !seenFiles) {
            return Fail("package JSON is missing required fields");
        }
        return Result<void>::Success();
    }

private:
    Error Fail(const char* message) const noexcept {
        return PkgError(m_errorCode, m_errorDetail != nullptr ? m_errorDetail : message, SaturatePosition(m_pos));
    }
    Error FailCode(ErrorCode code, const char* message) const noexcept {
        return PkgError(code, message, SaturatePosition(m_pos));
    }
    void NoteError(ErrorCode code, const char* detail) noexcept {
        if (m_errorCode == ErrorCode::InvalidEncoding) {
            m_errorCode = code;
            m_errorDetail = detail;
        }
    }
    char Peek() const noexcept { return m_pos < m_text.Size() ? m_text[m_pos] : '\0'; }
    void SkipWhitespace() noexcept {
        while (m_pos < m_text.Size()) {
            const char c = m_text[m_pos];
            if (c != ' ' && c != '\t' && c != '\r' && c != '\n') break;
            ++m_pos;
        }
    }
    bool Expect(char c) noexcept {
        if (Peek() != c) return false;
        ++m_pos;
        return true;
    }
    bool ParseUint(uint32_t& out, ErrorCode overflowCode) noexcept {
        if (Peek() < '0' || Peek() > '9') return false;
        const size_t start = m_pos;
        uint32_t value = 0;
        while (m_pos < m_text.Size() && m_text[m_pos] >= '0' && m_text[m_pos] <= '9') {
            const uint32_t digit = static_cast<uint32_t>(m_text[m_pos] - '0');
            if (value > (0xFFFFFFFFu - digit) / 10u) {
                NoteError(overflowCode, "integer field overflow");
                return false;
            }
            value = value * 10u + digit;
            ++m_pos;
        }
        if (m_pos - start > 1 && m_text[start] == '0') {
            return false;
        }
        out = value;
        return true;
    }
    bool ParseString(String& out) noexcept {
        SkipWhitespace();
        if (!Expect('"')) return false;
        out.Clear();
        while (m_pos < m_text.Size()) {
            const char c = m_text[m_pos++];
            if (c == '"') return true;
            if (c == '\\') {
                if (m_pos >= m_text.Size()) return false;
                const char escape = m_text[m_pos++];
                char decoded = escape;
                switch (escape) {
                    case '"': decoded = '"'; break;
                    case '\\': decoded = '\\'; break;
                    case '/': decoded = '/'; break;
                    case 'b': decoded = '\b'; break;
                    case 'f': decoded = '\f'; break;
                    case 'n': decoded = '\n'; break;
                    case 'r': decoded = '\r'; break;
                    case 't': decoded = '\t'; break;
                    default: return false;
                }
                if (!out.TryAppend(StringView(&decoded, 1))) {
                    NoteError(ErrorCode::OutOfMemory, "package JSON string allocation");
                    return false;
                }
            } else if (static_cast<unsigned char>(c) < 0x20) {
                return false;
            } else if (!out.TryAppend(StringView(&c, 1))) {
                NoteError(ErrorCode::OutOfMemory, "package JSON string allocation");
                return false;
            }
        }
        return false;
    }
    bool ParseStringList(FixedArray<String, 8>& list, uint32_t& count, uint32_t capacity) noexcept {
        if (!Expect('[')) return false;
        count = 0;
        SkipWhitespace();
        if (Peek() == ']') {
            ++m_pos;
            return true;
        }
        while (true) {
            if (count >= capacity) {
                NoteError(ErrorCode::OutOfCapacity, "dynamicDependencies exceeds capacity");
                return false;
            }
            String item(m_allocator);
            if (!ParseString(item)) return false;
            list[count] = std::move(item);
            ++count;
            SkipWhitespace();
            if (Peek() == ',') {
                ++m_pos;
                SkipWhitespace();
                if (Peek() == ']') return false;
                continue;
            }
            if (Peek() == ']') {
                ++m_pos;
                return true;
            }
            return false;
        }
    }
    bool ParseFiles() noexcept {
        if (!Expect('[')) return false;
        m_out.fileCount = 0;
        SkipWhitespace();
        if (Peek() == ']') {
            ++m_pos;
            return true;
        }
        while (true) {
            if (m_out.fileCount >= BundlePackage::kMaxFiles) {
                NoteError(ErrorCode::OutOfCapacity, "files array exceeds capacity");
                return false;
            }
            SkipWhitespace();
            if (!Expect('{')) return false;
            bool hasPath = false;
            bool hasSha = false;
            bool hasSize = false;
            PackageFileDecl decl(m_allocator);
            String sha(m_allocator);
            SkipWhitespace();
            if (Peek() == '}') return false;
            while (true) {
                SkipWhitespace();
                String field(m_allocator);
                if (!ParseString(field)) return false;
                SkipWhitespace();
                if (!Expect(':')) return false;
                SkipWhitespace();
                if (field.View() == StringView("path")) {
                    if (hasPath) {
                        NoteError(ErrorCode::DuplicateKey, "duplicate file path field");
                        return false;
                    }
                    if (!ParseString(decl.path)) return false;
                    hasPath = true;
                } else if (field.View() == StringView("sha256")) {
                    if (hasSha) {
                        NoteError(ErrorCode::DuplicateKey, "duplicate file sha256 field");
                        return false;
                    }
                    if (!ParseString(sha)) return false;
                    hasSha = true;
                } else if (field.View() == StringView("size")) {
                    if (hasSize) {
                        NoteError(ErrorCode::DuplicateKey, "duplicate file size field");
                        return false;
                    }
                    if (!ParseUint(decl.size, ErrorCode::SizeOverflow)) return false;
                    hasSize = true;
                } else {
                    return false;
                }
                SkipWhitespace();
                if (Peek() == ',') {
                    ++m_pos;
                    SkipWhitespace();
                    if (Peek() == '}') return false;
                    continue;
                }
                if (Peek() == '}') {
                    ++m_pos;
                    break;
                }
                return false;
            }
            if (!hasPath || !hasSha || !hasSize || sha.Size() != 64) return false;
            memcpy(decl.sha256, sha.Data(), 64);
            decl.sha256[64] = '\0';
            decl.used = true;
            m_out.files[m_out.fileCount] = std::move(decl);
            ++m_out.fileCount;
            SkipWhitespace();
            if (Peek() == ',') {
                ++m_pos;
                SkipWhitespace();
                if (Peek() == ']') return false;
                continue;
            }
            if (Peek() == ']') {
                ++m_pos;
                return true;
            }
            return false;
        }
    }

    AllocatorContext m_allocator;
    StringView m_text;
    size_t m_pos = 0;
    BundlePackage& m_out;
    ErrorCode m_errorCode = ErrorCode::InvalidEncoding;
    const char* m_errorDetail = nullptr;
    bool seenFormat = false;
    bool seenVersion = false;
    bool seenBundleId = false;
    bool seenGameId = false;
    bool seenRuleset = false;
    bool seenEntry = false;
    bool seenRules = false;
    bool seenDeps = false;
    bool seenFiles = false;
};

} // namespace

Sha256Digest Sha256(Span<const uint8_t> data) noexcept {
    Sha256State state{};
    Sha256Init(state);
    if (data.Data() != nullptr && data.Size() != 0) {
        Sha256Update(state, data.Data(), data.Size());
    }
    Sha256Digest digest{};
    Sha256Final(state, digest.bytes);
    return digest;
}

String Sha256Hex(AllocatorContext allocator, Span<const uint8_t> data) noexcept {
    if (!allocator.IsValid()) {
        return String();
    }
    const Sha256Digest digest = Sha256(data);
    static const char* alphabet = "0123456789abcdef";
    char hex[65]{};
    for (unsigned i = 0; i < 32; ++i) {
        hex[i * 2] = alphabet[digest.bytes[i] >> 4];
        hex[i * 2 + 1] = alphabet[digest.bytes[i] & 0x0F];
    }
    String result(allocator);
    if (!result.TryAssign(StringView(hex, 64))) {
        return String();
    }
    return result;
}

bool Sha256HexMatches(Span<const uint8_t> data, StringView expectedHex) noexcept {
    if (!HexLower(expectedHex, 64)) {
        return false;
    }
    const Sha256Digest digest = Sha256(data);
    static const char* alphabet = "0123456789abcdef";
    char hex[65]{};
    for (unsigned i = 0; i < 32; ++i) {
        hex[i * 2] = alphabet[digest.bytes[i] >> 4];
        hex[i * 2 + 1] = alphabet[digest.bytes[i] & 0x0F];
    }
    uint8_t diff = 0;
    for (size_t i = 0; i < 64; ++i) {
        diff |= static_cast<uint8_t>(hex[i] ^ expectedHex[i]);
    }
    return diff == 0;
}

Result<void> VirtualFs::RegisterFile(StringView bundle, StringView virtualPath, Span<const uint8_t> bytes) noexcept {
    if (!m_allocator.IsValid()) {
        return PkgError(ErrorCode::InvalidState, "allocator unavailable");
    }
    if (bundle.Data() == nullptr || virtualPath.Data() == nullptr ||
        (bytes.Size() != 0 && bytes.Data() == nullptr) ||
        bundle.IsEmpty() || bundle.Size() > 64 || virtualPath.IsEmpty() || virtualPath.Size() > 160 ||
        bundle.ContainsEmbeddedNul() || virtualPath.ContainsEmbeddedNul()) {
        return PkgError(ErrorCode::InvalidArgument, "invalid runtime file registration");
    }
    if (bytes.Size() > 0xFFFFFFFFu) {
        return PkgError(ErrorCode::SizeOverflow, "runtime file exceeds u32 size");
    }
    for (uint32_t i = 0; i < m_count; ++i) {
        const Entry& existing = m_entries[i];
        if (existing.used && existing.bundle.View() == bundle && SamePathFolded(existing.path.View(), virtualPath)) {
            return PkgError(ErrorCode::AlreadyExists, "duplicate runtime file");
        }
    }
    if (m_count >= kMaxFiles) {
        return PkgError(ErrorCode::OutOfCapacity, "runtime file map capacity");
    }
    // Transactional staging: keep m_entries[m_count] clean on OOM rollback.
    String bundleCopy(m_allocator);
    String pathCopy(m_allocator);
    Array<uint8_t> bytesCopy(m_allocator);
    if (!bundleCopy.TryAssign(bundle) || !pathCopy.TryAssign(virtualPath) || !bytesCopy.Reserve(bytes.Size())) {
        return PkgError(ErrorCode::OutOfMemory, "runtime file storage");
    }
    for (size_t i = 0; i < bytes.Size(); ++i) {
        if (!bytesCopy.TryPushBack(bytes[i])) {
            return PkgError(ErrorCode::OutOfMemory, "runtime file data");
        }
    }
    Entry& entry = m_entries[m_count];
    entry.bundle = std::move(bundleCopy);
    entry.path = std::move(pathCopy);
    entry.bytes = std::move(bytesCopy);
    entry.used = true;
    ++m_count;
    return Result<void>::Success();
}

const Array<uint8_t>* VirtualFs::Find(StringView bundle, StringView virtualPath) const noexcept {
    for (uint32_t i = 0; i < m_count; ++i) {
        const Entry& entry = m_entries[i];
        if (entry.used && entry.bundle.View() == bundle && entry.path.View() == virtualPath) {
            return &entry.bytes;
        }
    }
    return nullptr;
}

bool VirtualFs::HasBundle(StringView bundle) const noexcept {
    for (uint32_t i = 0; i < m_count; ++i) {
        if (m_entries[i].used && m_entries[i].bundle.View() == bundle) {
            return true;
        }
    }
    return false;
}

void VirtualFs::Clear() noexcept {
    for (uint32_t i = 0; i < kMaxFiles; ++i) {
        m_entries[i].bundle = String();
        m_entries[i].path = String();
        m_entries[i].bytes = Array<uint8_t>();
        m_entries[i].used = false;
    }
    m_count = 0;
}

BundlePackage::BundlePackage(AllocatorContext allocator) noexcept
    : bundleId(allocator), gameId(allocator), ruleset(allocator), entry(allocator),
      rules(allocator) {}

const PackageFileDecl* BundlePackage::FindFile(StringView path) const noexcept {
    for (uint32_t i = 0; i < fileCount; ++i) {
        if (files[i].used && files[i].path.View() == path) {
            return &files[i];
        }
    }
    return nullptr;
}

bool BundlePackage::IsDynamicDependency(StringView path) const noexcept {
    for (uint32_t i = 0; i < dynamicDependencyCount; ++i) {
        if (dynamicDependencies[i].View() == path) {
            return true;
        }
    }
    return false;
}

bool IsSafeIdentifier(StringView text) noexcept {
    if (text.Data() == nullptr || text.IsEmpty() || text.Size() > 64 || text.ContainsEmbeddedNul()) {
        return false;
    }
    if (text[0] == '.' || text[text.Size() - 1] == '.') {
        return false;
    }
    for (size_t i = 0; i < text.Size(); ++i) {
        const char c = text[i];
        if (c == '.' && i > 0 && text[i - 1] == '.') {
            return false;
        }
        if (IsAlphaNum(c) || c == '.' || c == '_' || c == '-') {
            continue;
        }
        return false;
    }
    return true;
}

bool IsSafeVirtualPath(StringView path) noexcept {
    if (path.Data() == nullptr || path.Size() <= 6 || path.Size() > 128 || path.ContainsEmbeddedNul() ||
        path.Substr(0, 6) != StringView("res://")) {
        return false;
    }
    const StringView rest = path.Substr(6, path.Size() - 6);
    if (rest.IsEmpty() || rest.Data()[rest.Size() - 1] == '/') {
        return false;
    }
    size_t segmentStart = 0;
    for (size_t i = 0; i <= rest.Size(); ++i) {
        if (i == rest.Size() || rest[i] == '/') {
            const size_t length = i - segmentStart;
            if (length == 0 || length > 64) {
                return false;
            }
            if (rest[segmentStart] == '.' || rest[i - 1] == '.') {
                return false;
            }
            for (size_t j = segmentStart; j < i; ++j) {
                const char c = rest[j];
                if (c == '.' && j > segmentStart && rest[j - 1] == '.') {
                    return false;
                }
                if (!(IsAlphaNum(c) || c == '.' || c == '_' || c == '-')) {
                    return false;
                }
            }
            segmentStart = i + 1;
        }
    }
    return true;
}

Result<BundlePackage> ParseBundlePackage(AllocatorContext allocator, StringView json) noexcept {
    if (!allocator.IsValid()) {
        return PkgError(ErrorCode::InvalidState, "allocator unavailable");
    }
    if (json.Size() != 0 && json.Data() == nullptr) {
        return PkgError(ErrorCode::InvalidArgument, "null package JSON buffer");
    }
    if (json.ContainsEmbeddedNul()) {
        return PkgError(ErrorCode::InvalidEncoding, "embedded NUL in package JSON");
    }
    if (!ValidateUtf8(json.Data(), json.Size()).IsValid()) {
        return PkgError(ErrorCode::InvalidEncoding, "invalid UTF-8 in package JSON");
    }
    StringView input = json;
    if (input.Size() >= 3 && static_cast<unsigned char>(input.Data()[0]) == 0xEF &&
        static_cast<unsigned char>(input.Data()[1]) == 0xBB &&
        static_cast<unsigned char>(input.Data()[2]) == 0xBF) {
        input = input.Substr(3, input.Size() - 3);
    }
    BundlePackage package(allocator);
    PackageJsonParser parser(allocator, input, package);
    auto status = parser.Parse();
    if (!status) {
        return status.GetError();
    }
    return Result<BundlePackage>::Success(std::move(package));
}

Result<Span<const uint8_t>> ReadBundleFile(const VirtualFs& fs, StringView bundle, StringView virtualPath) noexcept {
    if ((bundle.Size() != 0 && bundle.Data() == nullptr) ||
        (virtualPath.Size() != 0 && virtualPath.Data() == nullptr)) {
        return PkgError(ErrorCode::InvalidArgument, "null bundle file lookup key");
    }
    const Array<uint8_t>* bytes = fs.Find(bundle, virtualPath);
    if (bytes == nullptr) {
        return PkgError(ErrorCode::NotFound, "runtime bundle file missing");
    }
    if (bytes->Size() != 0 && bytes->Data() == nullptr) {
        return PkgError(ErrorCode::InvalidState, "corrupt runtime file buffer");
    }
    return Result<Span<const uint8_t>>::Success(Span<const uint8_t>(bytes->Data(), bytes->Size()));
}

Result<BundlePackage> ValidateBundlePackage(AllocatorContext allocator, const VirtualFs& fs,
                                            StringView bundle) noexcept {
    if (bundle.Size() != 0 && bundle.Data() == nullptr) {
        return PkgError(ErrorCode::InvalidArgument, "null bundle name");
    }
    auto packageBytes = ReadBundleFile(fs, bundle, StringView("package.json"));
    if (!packageBytes) {
        return packageBytes.GetError();
    }
    auto parsed = ParseBundlePackage(
        allocator, StringView(reinterpret_cast<const char*>(packageBytes.Value().Data()), packageBytes.Value().Size()));
    if (!parsed) {
        return parsed.GetError();
    }
    BundlePackage& package = parsed.Value();
    if (package.packageFormat != 1 || package.version != 1) {
        return PkgError(ErrorCode::VersionMismatch, "unsupported bundle package version");
    }
    if (!IsSafeIdentifier(package.bundleId.View()) || !IsSafeIdentifier(package.gameId.View()) ||
        !IsSafeIdentifier(package.ruleset.View())) {
        return PkgError(ErrorCode::InvalidArgument, "invalid bundle identifier");
    }
    if (!IsSafeVirtualPath(package.entry.View()) || !IsSafeVirtualPath(package.rules.View())) {
        return PkgError(ErrorCode::InvalidArgument, "invalid or traversing bundle entry path");
    }
    if (SamePathFolded(package.entry.View(), package.rules.View()) ||
        SamePathFolded(package.entry.View(), StringView("res://manifest.json")) ||
        SamePathFolded(package.rules.View(), StringView("res://manifest.json"))) {
        return PkgError(ErrorCode::InvalidArgument, "colliding bundle entry/rules/manifest paths");
    }
    if (package.dynamicDependencyCount == 0 ||
        package.dynamicDependencyCount > BundlePackage::kMaxDynamicDependencies) {
        return PkgError(ErrorCode::MissingDependency, "bundle declares invalid dynamic dependencies");
    }
    if (package.fileCount > BundlePackage::kMaxFiles) {
        return PkgError(ErrorCode::OutOfCapacity, "bundle file count exceeds capacity");
    }
    for (uint32_t i = 0; i < package.dynamicDependencyCount; ++i) {
        const StringView dep = package.dynamicDependencies[i].View();
        if (!IsSafeVirtualPath(dep)) {
            return PkgError(ErrorCode::InvalidArgument, "path traversal in dynamic dependency", i);
        }
        for (uint32_t j = 0; j < i; ++j) {
            if (SamePathFolded(package.dynamicDependencies[j].View(), dep)) {
                return PkgError(ErrorCode::DuplicateKey, "duplicate dynamic dependency", i);
            }
        }
    }
    // Every file declaration must be a safe canonical res:// path, unique (case-folded), and overflow-safe.
    uint32_t totalDeclaredBytes = 0;
    for (uint32_t i = 0; i < package.fileCount; ++i) {
        const PackageFileDecl& decl = package.files[i];
        if (!decl.used) {
            continue;
        }
        if (!IsSafeVirtualPath(decl.path.View())) {
            return PkgError(ErrorCode::InvalidArgument, "path traversal in bundle file list", i);
        }
        if (!HexLower(StringView(decl.sha256, 64), 64)) {
            return PkgError(ErrorCode::InvalidArgument, "invalid sha256 digest", i);
        }
        if (decl.size > 0xFFFFFFFFu - totalDeclaredBytes) {
            return PkgError(ErrorCode::SizeOverflow, "bundle total declared size overflow", i);
        }
        totalDeclaredBytes += decl.size;
        for (uint32_t j = 0; j < i; ++j) {
            if (package.files[j].used && SamePathFolded(package.files[j].path.View(), decl.path.View())) {
                return PkgError(ErrorCode::DuplicateKey, "duplicate bundle file declaration", i);
            }
        }
    }
    if (package.FindFile(StringView("res://manifest.json")) == nullptr) {
        return PkgError(ErrorCode::MissingDependency, "engine manifest is not declared in files");
    }
    if (package.FindFile(package.entry.View()) == nullptr || package.FindFile(package.rules.View()) == nullptr) {
        return PkgError(ErrorCode::MissingDependency, "entry or rules file is not declared in files");
    }
    // Declared dynamic dependencies must be listed and present in the runtime file map.
    for (uint32_t i = 0; i < package.dynamicDependencyCount; ++i) {
        const StringView dep = package.dynamicDependencies[i].View();
        if (package.FindFile(dep) == nullptr) {
            return PkgError(ErrorCode::MissingDependency, "declared dynamic dependency is not in files", i);
        }
        if (fs.Find(bundle, dep) == nullptr) {
            return PkgError(ErrorCode::MissingDependency, "declared dynamic dependency file is missing", i);
        }
    }
    // Verify presence, size and SHA-256 of every declared file.
    for (uint32_t i = 0; i < package.fileCount; ++i) {
        const PackageFileDecl& decl = package.files[i];
        if (!decl.used) {
            continue;
        }
        const Array<uint8_t>* bytes = fs.Find(bundle, decl.path.View());
        if (bytes == nullptr) {
            if (package.IsDynamicDependency(decl.path.View()) || decl.path.View() == StringView("res://manifest.json") ||
                decl.path.View() == package.entry.View() || decl.path.View() == package.rules.View()) {
                return PkgError(ErrorCode::MissingDependency, "declared bundle file is missing", i);
            }
            return PkgError(ErrorCode::NotFound, "bundle file is missing", i);
        }
        if (bytes->Size() != static_cast<size_t>(decl.size)) {
            return PkgError(ErrorCode::IncompatibleContent, "bundle file size mismatch", i);
        }
        if (bytes->Size() != 0 && bytes->Data() == nullptr) {
            return PkgError(ErrorCode::InvalidState, "corrupt runtime file buffer", i);
        }
        const Span<const uint8_t> span(bytes->Data(), bytes->Size());
        if (!Sha256HexMatches(span, StringView(decl.sha256, 64))) {
            return PkgError(ErrorCode::IncompatibleContent, "bundle file sha256 mismatch", i);
        }
    }
    return Result<BundlePackage>::Success(std::move(package));
}

const char* ErrorCodeText(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok: return "OK";
        case ErrorCode::InvalidArgument: return "INVALIDARGUMENT";
        case ErrorCode::NotFound: return "NOTFOUND";
        case ErrorCode::AlreadyExists: return "ALREADYEXISTS";
        case ErrorCode::OutOfCapacity: return "OUTCAPACITY";
        case ErrorCode::CyclicDependency: return "CYCLICDEPENDENCY";
        case ErrorCode::MissingDependency: return "MISSINGDEPENDENCY";
        case ErrorCode::InvalidHandle: return "INVALIDHANDLE";
        case ErrorCode::InvalidState: return "INVALIDSTATE";
        case ErrorCode::VersionMismatch: return "VERSIONMISMATCH";
        case ErrorCode::CompileFailed: return "COMPILEFAILED";
        case ErrorCode::IOError: return "IOERROR";
        case ErrorCode::UnsupportedPlatform: return "UNSUPPORTEDPLATFORM";
        case ErrorCode::DeviceLost: return "DEVICELOST";
        case ErrorCode::SurfaceLost: return "SURFACELOST";
        case ErrorCode::InternalError: return "INTERNALERROR";
        case ErrorCode::Canceled: return "CANCELED";
        case ErrorCode::QuotaExceeded: return "QUOTAEXCEEDED";
        case ErrorCode::IncompatibleContent: return "INCOMPATIBLECONTENT";
        case ErrorCode::OutOfMemory: return "OUTOFMEMORY";
        case ErrorCode::SizeOverflow: return "SIZEOVERFLOW";
        case ErrorCode::InvalidAlignment: return "INVALIDALIGNMENT";
        case ErrorCode::CrossContext: return "CROSSCONTEXT";
        case ErrorCode::DuplicateKey: return "DUPLICATEKEY";
        case ErrorCode::InvalidEncoding: return "INVALIDENCODING";
        case ErrorCode::Overflow: return "OVERFLOW";
        case ErrorCode::SingularMatrix: return "SINGULARMATRIX";
        case ErrorCode::StaleLease: return "STALELEASE";
        case ErrorCode::BufferTooSmall: return "BUFFERTOOSMALL";
    }
    return "UNKNOWN";
}

} // namespace nova::bundle_test
