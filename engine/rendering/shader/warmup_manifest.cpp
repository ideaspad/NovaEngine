#include "shader/warmup_manifest.hpp"

#include "shader/sorted_index.hpp"

#include <limits>
#include <string.h>
#include <utility>

namespace nova::shader {

namespace {

inline constexpr uint32_t kMaxJsonDepth = 16u;

[[nodiscard]] Error MakeManifestError(ErrorCode code, const char* message, uint32_t pos = 0) noexcept {
    return Error{code, StringView("Shader.WarmupManifest"), StringView(message), pos};
}

[[nodiscard]] bool ParseOrientation(StringView text, ShaderSurfaceKind& outKind) noexcept {
    if (text == StringView("default_fb") || text == StringView("direct")) {
        outKind = ShaderSurfaceKind::Direct;
        return true;
    }
    if (text == StringView("fbo") || text == StringView("offscreen_fbo")) {
        outKind = ShaderSurfaceKind::OffscreenFbo;
        return true;
    }
    return false;
}

class JsonReader {
public:
    JsonReader(StringView input, AllocatorContext allocator) noexcept
        : m_data(input.Data()), m_size(input.Size()), m_allocator(allocator) {}

    [[nodiscard]] uint32_t Pos() const noexcept {
        return m_pos > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(m_pos);
    }

    void SkipWs() noexcept {
        while (m_pos < m_size) {
            const char c = m_data[m_pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++m_pos;
            } else {
                break;
            }
        }
    }

    [[nodiscard]] bool AtEnd() noexcept {
        SkipWs();
        return m_pos >= m_size;
    }

    [[nodiscard]] bool Peek(char& out) noexcept {
        SkipWs();
        if (m_pos >= m_size) {
            return false;
        }
        out = m_data[m_pos];
        return true;
    }

    [[nodiscard]] bool Consume(char expected) noexcept {
        SkipWs();
        if (m_pos >= m_size || m_data[m_pos] != expected) {
            return false;
        }
        ++m_pos;
        return true;
    }

    [[nodiscard]] Result<void> ReadString(String& out) noexcept {
        SkipWs();
        if (m_pos >= m_size || m_data[m_pos] != '"') {
            return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "expected JSON string", Pos()));
        }
        ++m_pos;
        String value(m_allocator);
        while (m_pos < m_size) {
            const char c = m_data[m_pos++];
            if (c == '"') {
                out = std::move(value);
                return Result<void>::Success();
            }
            if (static_cast<unsigned char>(c) < 0x20u) {
                return Result<void>::Failure(
                        MakeManifestError(ErrorCode::InvalidEncoding, "unescaped control character in JSON string", Pos()));
            }
            if (c != '\\') {
                if (!value.TryAppend(StringView(&c, 1u))) {
                    return Result<void>::Failure(MakeManifestError(ErrorCode::OutOfMemory, "JSON string allocation failed", Pos()));
                }
                continue;
            }
            if (m_pos >= m_size) {
                return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "truncated JSON escape", Pos()));
            }
            const char esc = m_data[m_pos++];
            char decoded = '\0';
            switch (esc) {
                case '"': decoded = '"'; break;
                case '\\': decoded = '\\'; break;
                case '/': decoded = '/'; break;
                case 'b': decoded = '\b'; break;
                case 'f': decoded = '\f'; break;
                case 'n': decoded = '\n'; break;
                case 'r': decoded = '\r'; break;
                case 't': decoded = '\t'; break;
                case 'u': {
                    if (m_size - m_pos < 4u) {
                        return Result<void>::Failure(
                                MakeManifestError(ErrorCode::InvalidEncoding, "truncated \\u escape", Pos()));
                    }
                    uint32_t cp = 0;
                    for (size_t i = 0; i < 4u; ++i) {
                        const char h = m_data[m_pos++];
                        uint32_t digit = 0;
                        if (h >= '0' && h <= '9') {
                            digit = static_cast<uint32_t>(h - '0');
                        } else if (h >= 'a' && h <= 'f') {
                            digit = static_cast<uint32_t>(10 + (h - 'a'));
                        } else if (h >= 'A' && h <= 'F') {
                            digit = static_cast<uint32_t>(10 + (h - 'A'));
                        } else {
                            return Result<void>::Failure(
                                    MakeManifestError(ErrorCode::InvalidEncoding, "invalid hex in \\u escape", Pos()));
                        }
                        cp = (cp << 4u) | digit;
                    }
                    if (cp == 0u || (cp >= 0xD800u && cp <= 0xDFFFu)) {
                        return Result<void>::Failure(
                                MakeManifestError(ErrorCode::InvalidEncoding, "unsupported NUL or surrogate escape", Pos()));
                    }
                    char utf8[3]{};
                    size_t utf8Len = 0;
                    if (cp < 0x80u) {
                        utf8[0] = static_cast<char>(cp);
                        utf8Len = 1u;
                    } else if (cp < 0x800u) {
                        utf8[0] = static_cast<char>(0xC0u | (cp >> 6u));
                        utf8[1] = static_cast<char>(0x80u | (cp & 0x3Fu));
                        utf8Len = 2u;
                    } else {
                        utf8[0] = static_cast<char>(0xE0u | (cp >> 12u));
                        utf8[1] = static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu));
                        utf8[2] = static_cast<char>(0x80u | (cp & 0x3Fu));
                        utf8Len = 3u;
                    }
                    if (!value.TryAppend(StringView(utf8, utf8Len))) {
                        return Result<void>::Failure(
                                MakeManifestError(ErrorCode::OutOfMemory, "JSON string allocation failed", Pos()));
                    }
                    continue;
                }
                default:
                    return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "invalid JSON escape", Pos()));
            }
            if (!value.TryAppend(StringView(&decoded, 1u))) {
                return Result<void>::Failure(MakeManifestError(ErrorCode::OutOfMemory, "JSON string allocation failed", Pos()));
            }
        }
        return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "unterminated JSON string", Pos()));
    }

    [[nodiscard]] Result<uint32_t> ReadU32() noexcept {
        SkipWs();
        if (m_pos >= m_size) {
            return Result<uint32_t>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "expected uint32", Pos()));
        }
        if (m_data[m_pos] < '0' || m_data[m_pos] > '9') {
            return Result<uint32_t>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "expected non-negative integer", Pos()));
        }
        if (m_data[m_pos] == '0' && m_pos + 1u < m_size && m_data[m_pos + 1u] >= '0' && m_data[m_pos + 1u] <= '9') {
            return Result<uint32_t>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "leading zero in integer", Pos()));
        }
        uint64_t val = 0;
        while (m_pos < m_size && m_data[m_pos] >= '0' && m_data[m_pos] <= '9') {
            val = val * 10u + static_cast<uint64_t>(m_data[m_pos] - '0');
            if (val > UINT32_MAX) {
                return Result<uint32_t>::Failure(MakeManifestError(ErrorCode::Overflow, "uint32 overflow in JSON", Pos()));
            }
            ++m_pos;
        }
        if (m_pos < m_size && (m_data[m_pos] == '.' || m_data[m_pos] == 'e' || m_data[m_pos] == 'E')) {
            return Result<uint32_t>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "expected integer, got float", Pos()));
        }
        return Result<uint32_t>::Success(static_cast<uint32_t>(val));
    }

    [[nodiscard]] Result<void> SkipValue(uint32_t depth = 0) noexcept {
        if (depth >= kMaxJsonDepth) {
            return Result<void>::Failure(MakeManifestError(ErrorCode::OutOfCapacity, "JSON nesting exceeds depth limit", Pos()));
        }
        char c = '\0';
        if (!Peek(c)) {
            return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "unexpected end of JSON", Pos()));
        }
        if (c == '"') {
            String ignored;
            return ReadString(ignored);
        }
        if (c == '{') {
            ++m_pos;
            if (Consume('}')) {
                return Result<void>::Success();
            }
            for (;;) {
                String key;
                const Result<void> kr = ReadString(key);
                if (kr.IsErr()) {
                    return kr;
                }
                if (!Consume(':')) {
                    return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "expected ':'", Pos()));
                }
                const Result<void> vr = SkipValue(depth + 1u);
                if (vr.IsErr()) {
                    return vr;
                }
                if (Consume(',')) {
                    continue;
                }
                if (Consume('}')) {
                    return Result<void>::Success();
                }
                return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "expected ',' or '}'", Pos()));
            }
        }
        if (c == '[') {
            ++m_pos;
            if (Consume(']')) {
                return Result<void>::Success();
            }
            for (;;) {
                const Result<void> vr = SkipValue(depth + 1u);
                if (vr.IsErr()) {
                    return vr;
                }
                if (Consume(',')) {
                    continue;
                }
                if (Consume(']')) {
                    return Result<void>::Success();
                }
                return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "expected ',' or ']'", Pos()));
            }
        }
        if (c == 't' && m_size - m_pos >= 4u && memcmp(m_data + m_pos, "true", 4u) == 0) {
            m_pos += 4u;
            return Result<void>::Success();
        }
        if (c == 'f' && m_size - m_pos >= 5u && memcmp(m_data + m_pos, "false", 5u) == 0) {
            m_pos += 5u;
            return Result<void>::Success();
        }
        if (c == 'n' && m_size - m_pos >= 4u && memcmp(m_data + m_pos, "null", 4u) == 0) {
            m_pos += 4u;
            return Result<void>::Success();
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            if (m_data[m_pos] == '-') {
                ++m_pos;
            }
            if (m_pos >= m_size || m_data[m_pos] < '0' || m_data[m_pos] > '9') {
                return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "invalid JSON number", Pos()));
            }
            while (m_pos < m_size && m_data[m_pos] >= '0' && m_data[m_pos] <= '9') {
                ++m_pos;
            }
            if (m_pos < m_size && m_data[m_pos] == '.') {
                ++m_pos;
                if (m_pos >= m_size || m_data[m_pos] < '0' || m_data[m_pos] > '9') {
                    return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "invalid JSON fraction", Pos()));
                }
                while (m_pos < m_size && m_data[m_pos] >= '0' && m_data[m_pos] <= '9') {
                    ++m_pos;
                }
            }
            if (m_pos < m_size && (m_data[m_pos] == 'e' || m_data[m_pos] == 'E')) {
                ++m_pos;
                if (m_pos < m_size && (m_data[m_pos] == '+' || m_data[m_pos] == '-')) {
                    ++m_pos;
                }
                if (m_pos >= m_size || m_data[m_pos] < '0' || m_data[m_pos] > '9') {
                    return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "invalid JSON exponent", Pos()));
                }
                while (m_pos < m_size && m_data[m_pos] >= '0' && m_data[m_pos] <= '9') {
                    ++m_pos;
                }
            }
            return Result<void>::Success();
        }
        return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "unexpected JSON token", Pos()));
    }

private:
    const char* m_data = nullptr;
    size_t m_size = 0;
    size_t m_pos = 0;
    AllocatorContext m_allocator{};
};

[[nodiscard]] Result<void> ParseDiskCacheHeader(JsonReader& reader,
                                                AllocatorContext allocator,
                                                DiskCacheHeader& outHeader) noexcept {
    if (!reader.Consume('{')) {
        return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "expected diskCacheHeader object", reader.Pos()));
    }
    DiskCacheHeader header{};
    header.driverVersion = String(allocator);
    header.buildId = String(allocator);
    bool hasBackend = false;
    bool hasEngineCacheVersion = false;

    if (!reader.Consume('}')) {
        for (;;) {
            String key;
            const Result<void> kr = reader.ReadString(key);
            if (kr.IsErr()) {
                return kr;
            }
            if (!reader.Consume(':')) {
                return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "expected ':' in diskCacheHeader", reader.Pos()));
            }
            if (key.View() == StringView("gpuVendorId")) {
                const Result<uint32_t> r = reader.ReadU32();
                if (r.IsErr()) {
                    return Result<void>::Failure(r.GetError());
                }
                header.gpuVendorId = r.Value();
            } else if (key.View() == StringView("deviceId")) {
                const Result<uint32_t> r = reader.ReadU32();
                if (r.IsErr()) {
                    return Result<void>::Failure(r.GetError());
                }
                header.deviceId = r.Value();
            } else if (key.View() == StringView("driverVersion")) {
                const Result<void> r = reader.ReadString(header.driverVersion);
                if (r.IsErr()) {
                    return r;
                }
            } else if (key.View() == StringView("backendType")) {
                String backendText;
                const Result<void> r = reader.ReadString(backendText);
                if (r.IsErr()) {
                    return r;
                }
                if (!ParseBackendTypeName(backendText.View(), header.backendType)) {
                    return Result<void>::Failure(MakeManifestError(
                            ErrorCode::UnsupportedPlatform, "unknown backendType in diskCacheHeader", reader.Pos()));
                }
                hasBackend = true;
            } else if (key.View() == StringView("engineCacheVersion")) {
                const Result<uint32_t> r = reader.ReadU32();
                if (r.IsErr()) {
                    return Result<void>::Failure(r.GetError());
                }
                header.engineCacheVersion = r.Value();
                hasEngineCacheVersion = true;
            } else if (key.View() == StringView("buildId")) {
                const Result<void> r = reader.ReadString(header.buildId);
                if (r.IsErr()) {
                    return r;
                }
            } else {
                const Result<void> sr = reader.SkipValue(2u);
                if (sr.IsErr()) {
                    return sr;
                }
            }
            if (reader.Consume(',')) {
                continue;
            }
            if (reader.Consume('}')) {
                break;
            }
            return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "expected ',' or '}' in diskCacheHeader", reader.Pos()));
        }
    }

    if (!hasBackend || !hasEngineCacheVersion) {
        return Result<void>::Failure(
                MakeManifestError(ErrorCode::InvalidArgument, "diskCacheHeader missing required backendType/engineCacheVersion", reader.Pos()));
    }
    outHeader = std::move(header);
    return Result<void>::Success();
}

[[nodiscard]] Result<void> ParseWarmupTierArray(JsonReader& reader,
                                                AllocatorContext allocator,
                                                WarmupTier tier,
                                                Array<WarmupEntry>& outEntries) noexcept {
    if (!reader.Consume('[')) {
        return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "expected tier array", reader.Pos()));
    }
    if (reader.Consume(']')) {
        return Result<void>::Success();
    }
    for (;;) {
        if (outEntries.Size() >= kMaxWarmupEntries) {
            return Result<void>::Failure(MakeManifestError(ErrorCode::OutOfCapacity, "warmup manifest entry count exceeded", reader.Pos()));
        }
        if (!reader.Consume('{')) {
            return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "expected warmup entry object", reader.Pos()));
        }
        WarmupEntry entry{};
        entry.variantKey = String(allocator);
        entry.shaderHash = String(allocator);
        entry.layout = String(allocator);
        entry.vertexLayout = String(allocator);
        entry.compilerVersion = String(allocator);
        entry.tier = tier;
        bool hasBackend = false;
        bool hasBinaryHash = false;

        if (!reader.Consume('}')) {
            for (;;) {
                String key;
                const Result<void> kr = reader.ReadString(key);
                if (kr.IsErr()) {
                    return kr;
                }
                if (!reader.Consume(':')) {
                    return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "expected ':' in entry", reader.Pos()));
                }
                if (key.View() == StringView("variantKey")) {
                    if (!entry.variantKey.View().IsEmpty()) {
                        return Result<void>::Failure(MakeManifestError(ErrorCode::DuplicateKey, "duplicate variantKey field", reader.Pos()));
                    }
                    const Result<void> r = reader.ReadString(entry.variantKey);
                    if (r.IsErr()) {
                        return r;
                    }
                } else if (key.View() == StringView("stage")) {
                    String value;
                    const Result<void> r = reader.ReadString(value);
                    if (r.IsErr()) {
                        return r;
                    }
                    if (value.View() == StringView("vertex")) {
                        entry.stage = rhi::ShaderStage::Vertex;
                    } else if (value.View() == StringView("fragment")) {
                        entry.stage = rhi::ShaderStage::Fragment;
                    } else if (value.View() == StringView("compute")) {
                        entry.stage = rhi::ShaderStage::Compute;
                    } else {
                        return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidArgument, "invalid stage", reader.Pos()));
                    }
                } else if (key.View() == StringView("reflectionSha256")) {
                    String hex;
                    const Result<void> r = reader.ReadString(hex);
                    if (r.IsErr()) {
                        return r;
                    }
                    if (!ParseDigestHex(hex.View(), entry.reflectionHash) || entry.reflectionHash.IsZero()) {
                        return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "invalid reflection digest", reader.Pos()));
                    }
                } else if (key.View() == StringView("shaderHash")) {
                    const Result<void> r = reader.ReadString(entry.shaderHash);
                    if (r.IsErr()) {
                        return r;
                    }
                } else if (key.View() == StringView("layout")) {
                    const Result<void> r = reader.ReadString(entry.layout);
                    if (r.IsErr()) {
                        return r;
                    }
                } else if (key.View() == StringView("vertexLayout")) {
                    const Result<void> r = reader.ReadString(entry.vertexLayout);
                    if (r.IsErr()) {
                        return r;
                    }
                } else if (key.View() == StringView("compilerVersion")) {
                    const Result<void> r = reader.ReadString(entry.compilerVersion);
                    if (r.IsErr()) {
                        return r;
                    }
                } else if (key.View() == StringView("outputOrientation")) {
                    String orient;
                    const Result<void> r = reader.ReadString(orient);
                    if (r.IsErr()) {
                        return r;
                    }
                    if (!ParseOrientation(orient.View(), entry.outputOrientation)) {
                        return Result<void>::Failure(MakeManifestError(
                                ErrorCode::InvalidArgument, "unknown outputOrientation in warmup entry", reader.Pos()));
                    }
                    entry.hasOutputOrientation = true;
                } else if (key.View() == StringView("backend")) {
                    String bText;
                    const Result<void> r = reader.ReadString(bText);
                    if (r.IsErr()) {
                        return r;
                    }
                    if (!ParseBackendTypeName(bText.View(), entry.backend)) {
                        return Result<void>::Failure(MakeManifestError(
                                ErrorCode::UnsupportedPlatform, "unknown backend in warmup entry", reader.Pos()));
                    }
                    hasBackend = true;
                } else if (key.View() == StringView("samplerSlots")) {
                    const Result<uint32_t> r = reader.ReadU32();
                    if (r.IsErr()) {
                        return Result<void>::Failure(r.GetError());
                    }
                    entry.samplerSlots = r.Value();
                } else if (key.View() == StringView("binaryHash")) {
                    if (hasBinaryHash) {
                        return Result<void>::Failure(MakeManifestError(ErrorCode::DuplicateKey, "duplicate binaryHash field", reader.Pos()));
                    }
                    String hexStr;
                    const Result<void> r = reader.ReadString(hexStr);
                    if (r.IsErr()) {
                        return r;
                    }
                    if (hexStr.View().IsEmpty()) {
                        return Result<void>::Failure(MakeManifestError(
                                ErrorCode::CompileFailed, "warmup entry has empty binaryHash (uncompiled)", reader.Pos()));
                    }
                    if (!ParseDigestHex(hexStr.View(), entry.binaryHash)) {
                        return Result<void>::Failure(MakeManifestError(
                                ErrorCode::InvalidEncoding, "warmup entry binaryHash is not valid 64-hex SHA-256", reader.Pos()));
                    }
                    hasBinaryHash = true;
                } else {
                    const Result<void> sr = reader.SkipValue(3u);
                    if (sr.IsErr()) {
                        return sr;
                    }
                }
                if (reader.Consume(',')) {
                    continue;
                }
                if (reader.Consume('}')) {
                    break;
                }
                return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "expected ',' or '}' in entry", reader.Pos()));
            }
        }

        if (entry.variantKey.View().IsEmpty()) {
            return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidArgument, "warmup entry missing variantKey", reader.Pos()));
        }
        if (!hasBinaryHash) {
            return Result<void>::Failure(
                    MakeManifestError(ErrorCode::CompileFailed, "warmup entry missing binaryHash (uncompiled)", reader.Pos()));
        }
        if (!hasBackend) {
            return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidArgument, "warmup entry missing backend", reader.Pos()));
        }
        if (outEntries.Size() >= outEntries.Capacity()) {
            const size_t nextCap = outEntries.Capacity() == 0 ? 16u : (outEntries.Capacity() * 2u);
            if (!outEntries.Reserve(nextCap > kMaxWarmupEntries ? kMaxWarmupEntries : nextCap)) {
                return Result<void>::Failure(MakeManifestError(ErrorCode::OutOfMemory, "warmup entry reserve failed", reader.Pos()));
            }
        }
        if (!outEntries.TryPushBack(std::move(entry))) {
            return Result<void>::Failure(MakeManifestError(ErrorCode::OutOfMemory, "warmup entry allocation failed", reader.Pos()));
        }
        if (reader.Consume(',')) {
            continue;
        }
        if (reader.Consume(']')) {
            return Result<void>::Success();
        }
        return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "expected ',' or ']' in tier array", reader.Pos()));
    }
}

} // namespace

bool ParseBackendTypeName(StringView text, rhi::BackendType& outBackend) noexcept {
    if (text == StringView("Vulkan")) {
        outBackend = rhi::BackendType::Vulkan;
        return true;
    }
    if (text == StringView("WebGL2")) {
        outBackend = rhi::BackendType::WebGL2;
        return true;
    }
    if (text == StringView("D3D12")) {
        outBackend = rhi::BackendType::D3D12;
        return true;
    }
    if (text == StringView("Metal")) {
        outBackend = rhi::BackendType::Metal;
        return true;
    }
    if (text == StringView("None") || text == StringView("Null")) {
        outBackend = rhi::BackendType::Null;
        return true;
    }
    return false;
}

bool DiskCacheHeader::MatchesRuntime(const DiskCacheIdentity& runtime) const noexcept {
    return gpuVendorId != 0 && deviceId != 0 && engineCacheVersion != 0 &&
           !driverVersion.View().IsEmpty() && driverVersion.View() != StringView("0.0.0") &&
           !buildId.View().IsEmpty() && IsSupportedShaderBackend(backendType) &&
           gpuVendorId == runtime.gpuVendorId && deviceId == runtime.deviceId &&
           backendType == runtime.backendType && engineCacheVersion == runtime.engineCacheVersion &&
           driverVersion.View() == runtime.driverVersion && buildId.View() == runtime.buildId;
}

void WarmupManifest::Reset() noexcept {
    m_schemaVersion = 0;
    m_target.Release();
    m_backend = rhi::BackendType::Null;
    m_header.gpuVendorId = 0;
    m_header.deviceId = 0;
    m_header.driverVersion.Release();
    m_header.backendType = rhi::BackendType::Null;
    m_header.engineCacheVersion = 0;
    m_header.buildId.Release();
    m_order.Reset();
    m_entries.Reset();
    m_filteredOutCount = 0;
    m_loaded = false;
}

size_t WarmupManifest::TierCount(WarmupTier tier) const noexcept {
    size_t count = 0;
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        if (m_entries.TryGet(i)->tier == tier) {
            ++count;
        }
    }
    return count;
}

Result<void> WarmupManifest::LoadFromJson(AllocatorContext allocator, StringView jsonText) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidArgument, "invalid allocator", 0));
    }
    if (jsonText.IsEmpty()) {
        return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "empty warmup manifest JSON", 0));
    }
    if (jsonText.Size() > kMaxWarmupManifestBytes) {
        return Result<void>::Failure(MakeManifestError(ErrorCode::OutOfCapacity, "warmup manifest exceeds size limit", 0));
    }

    JsonReader reader(jsonText, allocator);
    if (!reader.Consume('{')) {
        return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "warmup manifest must be a JSON object", reader.Pos()));
    }

    WarmupManifest staged;
    staged.m_target = String(allocator);
    staged.m_entries = Array<WarmupEntry>(allocator);

    Array<WarmupEntry> bootstrapEntries(allocator);
    Array<WarmupEntry> sceneEntries(allocator);
    Array<WarmupEntry> optionalEntries(allocator);

    bool hasSchema = false;
    bool hasBackend = false;
    bool hasHeader = false;
    bool hasTiers = false;
    bool hasTotalVariants = false;
    uint32_t declaredTotalVariants = 0;

    if (!reader.Consume('}')) {
        for (;;) {
            String key;
            const Result<void> kr = reader.ReadString(key);
            if (kr.IsErr()) {
                return kr;
            }
            if (!reader.Consume(':')) {
                return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "expected ':' in root object", reader.Pos()));
            }
            if (key.View() == StringView("schemaVersion")) {
                if (hasSchema) {
                    return Result<void>::Failure(MakeManifestError(ErrorCode::DuplicateKey, "duplicate schemaVersion", reader.Pos()));
                }
                const Result<uint32_t> r = reader.ReadU32();
                if (r.IsErr()) {
                    return Result<void>::Failure(r.GetError());
                }
                staged.m_schemaVersion = r.Value();
                hasSchema = true;
            } else if (key.View() == StringView("target")) {
                const Result<void> r = reader.ReadString(staged.m_target);
                if (r.IsErr()) {
                    return r;
                }
            } else if (key.View() == StringView("backendType")) {
                String bText;
                const Result<void> r = reader.ReadString(bText);
                if (r.IsErr()) {
                    return r;
                }
                if (!ParseBackendTypeName(bText.View(), staged.m_backend)) {
                    return Result<void>::Failure(MakeManifestError(
                            ErrorCode::UnsupportedPlatform, "unsupported backendType in warmup manifest", reader.Pos()));
                }
                hasBackend = true;
            } else if (key.View() == StringView("diskCacheHeader")) {
                const Result<void> r = ParseDiskCacheHeader(reader, allocator, staged.m_header);
                if (r.IsErr()) {
                    return r;
                }
                hasHeader = true;
            } else if (key.View() == StringView("tiers")) {
                if (!reader.Consume('{')) {
                    return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "expected tiers object", reader.Pos()));
                }
                if (!reader.Consume('}')) {
                    for (;;) {
                        String tierKey;
                        const Result<void> tkr = reader.ReadString(tierKey);
                        if (tkr.IsErr()) {
                            return tkr;
                        }
                        if (!reader.Consume(':')) {
                            return Result<void>::Failure(
                                    MakeManifestError(ErrorCode::InvalidEncoding, "expected ':' in tiers", reader.Pos()));
                        }
                        if (tierKey.View() == StringView("bootstrap")) {
                            const Result<void> r =
                                    ParseWarmupTierArray(reader, allocator, WarmupTier::Bootstrap, bootstrapEntries);
                            if (r.IsErr()) {
                                return r;
                            }
                        } else if (tierKey.View() == StringView("scene")) {
                            const Result<void> r =
                                    ParseWarmupTierArray(reader, allocator, WarmupTier::Scene, sceneEntries);
                            if (r.IsErr()) {
                                return r;
                            }
                        } else if (tierKey.View() == StringView("optional")) {
                            const Result<void> r =
                                    ParseWarmupTierArray(reader, allocator, WarmupTier::Optional, optionalEntries);
                            if (r.IsErr()) {
                                return r;
                            }
                        } else {
                            return Result<void>::Failure(MakeManifestError(
                                    ErrorCode::InvalidArgument, "unknown warmup tier", reader.Pos()));
                        }
                        if (reader.Consume(',')) {
                            continue;
                        }
                        if (reader.Consume('}')) {
                            break;
                        }
                        return Result<void>::Failure(
                                MakeManifestError(ErrorCode::InvalidEncoding, "expected ',' or '}' in tiers", reader.Pos()));
                    }
                }
                hasTiers = true;
            } else if (key.View() == StringView("totalVariants")) {
                const Result<uint32_t> r = reader.ReadU32();
                if (r.IsErr()) {
                    return Result<void>::Failure(r.GetError());
                }
                declaredTotalVariants = r.Value();
                hasTotalVariants = true;
            } else if (key.View() == StringView("filteredOutCount")) {
                const Result<uint32_t> r = reader.ReadU32();
                if (r.IsErr()) {
                    return Result<void>::Failure(r.GetError());
                }
                staged.m_filteredOutCount = r.Value();
            } else {
                const Result<void> sr = reader.SkipValue(1u);
                if (sr.IsErr()) {
                    return sr;
                }
            }
            if (reader.Consume(',')) {
                continue;
            }
            if (reader.Consume('}')) {
                break;
            }
            return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "expected ',' or '}' in root", reader.Pos()));
        }
    }

    if (!reader.AtEnd()) {
        return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidEncoding, "trailing tokens after JSON object", reader.Pos()));
    }
    if (!hasSchema) {
        return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidArgument, "missing schemaVersion", 0));
    }
    if (staged.m_schemaVersion != kWarmupManifestSchemaVersion) {
        return Result<void>::Failure(
                MakeManifestError(ErrorCode::VersionMismatch, "unsupported warmup manifest schemaVersion", staged.m_schemaVersion));
    }
    if (!hasBackend || !hasHeader || !hasTiers) {
        return Result<void>::Failure(
                MakeManifestError(ErrorCode::InvalidArgument, "warmup manifest missing backendType, diskCacheHeader, or tiers", 0));
    }
    // Merge in deterministic tier order: bootstrap -> scene -> optional.
    const size_t total = bootstrapEntries.Size() + sceneEntries.Size() + optionalEntries.Size();
    if (total > kMaxWarmupEntries) {
        return Result<void>::Failure(MakeManifestError(ErrorCode::OutOfCapacity, "total warmup entries exceed limit", 0));
    }
    if (hasTotalVariants && declaredTotalVariants != total) {
        return Result<void>::Failure(
                MakeManifestError(ErrorCode::IncompatibleContent, "declared totalVariants disagrees with tier entries", 0));
    }
    if (!staged.m_entries.Reserve(total)) {
        return Result<void>::Failure(MakeManifestError(ErrorCode::OutOfMemory, "manifest entry array allocation failed", 0));
    }

    auto appendChecked = [&](Array<WarmupEntry>& src) noexcept -> Result<void> {
        for (size_t i = 0; i < src.Size(); ++i) {
            WarmupEntry& item = *src.TryGet(i);
            if (item.backend != staged.m_backend) {
                return Result<void>::Failure(MakeManifestError(
                        ErrorCode::IncompatibleContent, "warmup entry backend mismatches manifest backendType",
                        static_cast<uint32_t>(staged.m_entries.Size() + 1u)));
            }
            (void)staged.m_entries.TryPushBack(std::move(item));
        }
        return Result<void>::Success();
    };

    Result<void> r = appendChecked(bootstrapEntries);
    if (r.IsErr()) {
        return r;
    }
    r = appendChecked(sceneEntries);
    if (r.IsErr()) {
        return r;
    }
    r = appendChecked(optionalEntries);
    if (r.IsErr()) {
        return r;
    }

    staged.m_order = Array<uint32_t>(allocator);
    if (!staged.m_order.Reserve(total)) {
        return Result<void>::Failure(MakeManifestError(ErrorCode::OutOfMemory, "manifest index allocation failed", 0));
    }
    for (uint32_t i = 0; i < total; ++i) {
        (void)staged.m_order.TryPushBack(i);
    }
    const auto keyAt = [&](uint32_t i) noexcept { return staged.Entry(i)->variantKey.View(); };
    detail::SortIndex(staged.m_order, [&](uint32_t a, uint32_t b) noexcept {
        return detail::CompareKey(keyAt(a), keyAt(b)) < 0;
    });
    for (size_t i = 1; i < total; ++i) {
        const uint32_t a = staged.m_order.Data()[i - 1u];
        const uint32_t b = staged.m_order.Data()[i];
        if (keyAt(a) == keyAt(b)) {
            return Result<void>::Failure(MakeManifestError(
                    ErrorCode::DuplicateKey, "duplicate variantKey in warmup manifest", (a > b ? a : b) + 1u));
        }
    }
    staged.m_loaded = true;
    *this = std::move(staged);
    return Result<void>::Success();
}

const WarmupEntry* WarmupManifest::Find(StringView key) const noexcept {
    const size_t i = detail::LowerBound(m_order, [&](uint32_t slot) noexcept {
        return detail::CompareKey(Entry(slot)->variantKey.View(), key) < 0;
    });
    const WarmupEntry* entry = i < m_order.Size() ? Entry(m_order.Data()[i]) : nullptr;
    return entry && entry->variantKey.View() == key ? entry : nullptr;
}

Result<void> WarmupManifest::Require(Span<const StringView> keys, WarmupTier deadline) const noexcept {
    if (!m_loaded || deadline > WarmupTier::Scene || (keys.Size() && !keys.Data())) {
        return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidArgument, "invalid required set"));
    }
    for (size_t i = 0; i < keys.Size(); ++i) {
        const WarmupEntry* row = Find(keys.Data()[i]);
        if (!row || row->tier > deadline) {
            return Result<void>::Failure(MakeManifestError(
                    ErrorCode::NotFound, "missing required module at deadline", static_cast<uint32_t>(i + 1u)));
        }
    }
    return Result<void>::Success();
}

static int ComparePipeline(const PipelineLookup& a, const PipelineLookup& b) noexcept {
    if (a.high != b.high) {
        return a.high < b.high ? -1 : 1;
    }
    if (a.low != b.low) {
        return a.low < b.low ? -1 : 1;
    }
    return detail::CompareKey(a.canonical, b.canonical);
}

Result<void> WarmupPipelineIndex::Build(AllocatorContext allocator, Span<const PipelineLookup> rows,
                                        uint32_t epoch) noexcept {
    if (!allocator.IsValid() || rows.Size() > UINT32_MAX || (rows.Size() && !rows.Data())) {
        return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidArgument, "invalid pipeline table", 0));
    }
    Array<uint32_t> order(allocator);
    if (!order.Reserve(rows.Size())) {
        return Result<void>::Failure(MakeManifestError(ErrorCode::OutOfMemory, "pipeline index allocation failed", 0));
    }
    for (uint32_t i = 0; i < rows.Size(); ++i) {
        if (rows.Data()[i].canonical.IsEmpty()) {
            return Result<void>::Failure(MakeManifestError(ErrorCode::InvalidArgument, "missing pipeline description", i + 1u));
        }
        (void)order.TryPushBack(i);
    }
    detail::SortIndex(order, [&](uint32_t a, uint32_t b) noexcept {
        return ComparePipeline(rows.Data()[a], rows.Data()[b]) < 0;
    });
    for (size_t i = 1; i < order.Size(); ++i) {
        if (!ComparePipeline(rows.Data()[order.Data()[i - 1u]], rows.Data()[order.Data()[i]])) {
            return Result<void>::Failure(MakeManifestError(ErrorCode::DuplicateKey, "duplicate pipeline", order.Data()[i] + 1u));
        }
    }
    m_order = std::move(order);
    m_rows = rows;
    m_epoch = epoch;
    return Result<void>::Success();
}

Result<uint32_t> WarmupPipelineIndex::Find(const PipelineLookup& query, uint32_t epoch) const noexcept {
    if (epoch != m_epoch) {
        return Result<uint32_t>::Failure(MakeManifestError(ErrorCode::InvalidState, "pipeline epoch changed", 0));
    }
    const size_t i = detail::LowerBound(m_order, [&](uint32_t slot) noexcept {
        return ComparePipeline(m_rows.Data()[slot], query) < 0;
    });
    if (i < m_order.Size() && !ComparePipeline(m_rows.Data()[m_order.Data()[i]], query)) {
        return Result<uint32_t>::Success(m_order.Data()[i]);
    }
    return Result<uint32_t>::Failure(MakeManifestError(ErrorCode::NotFound, "pipeline description missing", 0));
}

} // namespace nova::shader
