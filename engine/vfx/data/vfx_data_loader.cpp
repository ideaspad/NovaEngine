#include "vfx_data_loader.hpp"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

namespace nova::vfx {
namespace detail_vfx_loader {

template <typename T>
[[nodiscard]] bool GrowAndPush(Array<T>& arr, const T& value, size_t maxCap) noexcept {
    if (arr.Size() >= maxCap) {
        return false;
    }
    if (arr.Size() == arr.Capacity()) {
        size_t nextCap = arr.Capacity() == 0u ? 4u : arr.Capacity() * 2u;
        if (nextCap > maxCap) {
            nextCap = maxCap;
        }
        if (nextCap < arr.Size() + 1u) {
            nextCap = arr.Size() + 1u;
        }
        if (!arr.Reserve(nextCap)) {
            return false;
        }
    }
    return arr.TryPushBack(value);
}

[[nodiscard]] Error MakeErr(ErrorCode code, const char* msg, uint32_t pos = 0u) noexcept {
    return Error{code, StringView("VFX.DataLoader"), StringView(msg), pos};
}

void MixU8(uint64_t& h, uint8_t v) noexcept {
    h ^= static_cast<uint64_t>(v);
    h *= kFnvPrime64;
}

void MixU32(uint64_t& h, uint32_t v) noexcept {
    for (uint32_t shift = 0u; shift < 32u; shift += 8u) {
        MixU8(h, static_cast<uint8_t>((v >> shift) & 0xFFu));
    }
}

void MixU64(uint64_t& h, uint64_t v) noexcept {
    MixU32(h, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    MixU32(h, static_cast<uint32_t>((v >> 32u) & 0xFFFFFFFFu));
}

void MixF32(uint64_t& h, float v) noexcept { MixU32(h, CanonicalFloatBits(v)); }

void MixStr(uint64_t& h, StringView sv) noexcept {
    MixU32(h, static_cast<uint32_t>(sv.Size()));
    for (size_t i = 0u; i < sv.Size(); ++i) {
        MixU8(h, static_cast<uint8_t>(sv[i]));
    }
}

[[nodiscard]] uint64_t DeriveNonZeroKeyHash64(StringView key) noexcept {
    if (key.IsEmpty()) {
        return 0u;
    }
    const uint64_t h = Fnv1a64(key);
    return h != 0u ? h : 1u;
}

[[nodiscard]] uint32_t DeriveNonZeroKeyHash32(StringView key) noexcept {
    if (key.IsEmpty()) {
        return 0u;
    }
    const uint64_t h = Fnv1a64(key);
    const uint32_t folded = static_cast<uint32_t>(h ^ (h >> 32u));
    return folded != 0u ? folded : 1u;
}

// ============================================================================
// Bounded RFC-8259 Zero-STL JSON Reader
// ============================================================================

class JsonReader {
public:
    explicit JsonReader(StringView src, VfxLoadDiagnostic* diag = nullptr) noexcept : m_src(src), m_diag(diag) {
        if (m_diag != nullptr) {
            m_diag->Reset();
        }
        m_fieldPath[0] = '/';
        m_fieldPath[1] = '\0';
    }

    [[nodiscard]] uint32_t Pos() const noexcept { return m_pos; }
    [[nodiscard]] const Error& GetError() const noexcept { return m_error; }

    void SetEmitterContext(uint32_t emitterIndex, uint64_t emitterId) noexcept {
        m_emitterIndex = emitterIndex;
        m_emitterId = emitterId;
    }

    void SetEmitterId(uint64_t emitterId) noexcept { m_emitterId = emitterId; }

    void SetFieldPath(StringView path) noexcept {
        memset(m_fieldPath, 0, sizeof(m_fieldPath));
        const size_t n = path.Size() < (sizeof(m_fieldPath) - 1u) ? path.Size() : (sizeof(m_fieldPath) - 1u);
        if (n > 0u && path.Data() != nullptr) {
            memcpy(m_fieldPath, path.Data(), n);
        } else {
            m_fieldPath[0] = '/';
        }
    }

    void SetEmitterFieldPath(const char* suffix) noexcept {
        if (m_emitterIndex == UINT32_MAX) {
            snprintf(m_fieldPath, sizeof(m_fieldPath), "%s", suffix);
        } else {
            snprintf(m_fieldPath, sizeof(m_fieldPath), "/emitters/%u%s", m_emitterIndex, suffix);
        }
    }

    void SetEmitterIndexedFieldPath(const char* arrName, uint32_t idx, const char* suffix) noexcept {
        if (m_emitterIndex == UINT32_MAX) {
            snprintf(m_fieldPath, sizeof(m_fieldPath), "/%s/%u%s", arrName, idx, suffix);
        } else {
            snprintf(m_fieldPath, sizeof(m_fieldPath), "/emitters/%u/%s/%u%s", m_emitterIndex, arrName, idx, suffix);
        }
    }

    bool FailWithReason(ErrorCode code, VfxLoadDiagReason reason, const char* msg,
                        uint32_t posOverride = UINT32_MAX) noexcept {
        if (m_error.IsOk()) {
            const uint32_t pos = (posOverride == UINT32_MAX) ? m_pos : posOverride;
            m_error = MakeErr(code, msg, pos);
            if (m_diag != nullptr) {
                m_diag->Reset();
                m_diag->code = code;
                m_diag->reason = reason;
                m_diag->emitterId = m_emitterId;
                m_diag->emitterIndex = m_emitterIndex;
                m_diag->byteOffset = pos;
                m_diag->SetFieldPath(StringView(m_fieldPath, strlen(m_fieldPath)));
                m_diag->SetMessage(StringView(msg));
            }
        }
        return false;
    }

    bool Fail(ErrorCode code, const char* msg) noexcept {
        VfxLoadDiagReason reason = VfxLoadDiagReason::JsonSyntaxError;
        if (code == ErrorCode::DuplicateKey) {
            reason = VfxLoadDiagReason::DuplicateKey;
        } else if (code == ErrorCode::VersionMismatch) {
            reason = VfxLoadDiagReason::UnsupportedSchema;
        } else if (code == ErrorCode::InvalidHandle) {
            reason = VfxLoadDiagReason::InvalidOutputBinding;
        } else if (code == ErrorCode::UnsupportedPlatform) {
            reason = VfxLoadDiagReason::CapabilityUnsupported;
        } else if (code == ErrorCode::OutOfMemory) {
            reason = VfxLoadDiagReason::OutOfMemory;
        } else if (code == ErrorCode::InvalidArgument || code == ErrorCode::OutOfCapacity ||
                   code == ErrorCode::Overflow) {
            reason = VfxLoadDiagReason::InvalidRangeOrValue;
        }
        return FailWithReason(code, reason, msg);
    }

    bool ValidateInput(size_t maxBytes) noexcept {
        if (m_src.Data() == nullptr || m_src.IsEmpty()) {
            return FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::EmptyInput, "empty JSON input");
        }
        if (m_src.Size() > maxBytes) {
            return FailWithReason(ErrorCode::OutOfCapacity, VfxLoadDiagReason::SizeLimitExceeded,
                                  "JSON input exceeds byte limit");
        }
        if (m_src.ContainsEmbeddedNul() || !m_src.CheckUtf8().IsValid()) {
            return FailWithReason(ErrorCode::InvalidEncoding, VfxLoadDiagReason::InvalidUtf8,
                                  "invalid UTF-8 or embedded NUL in JSON");
        }
        return true;
    }

    void SkipWs() noexcept {
        while (m_pos < m_src.Size()) {
            const char c = m_src[m_pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++m_pos;
            } else {
                break;
            }
        }
    }

    [[nodiscard]] char Peek() noexcept {
        SkipWs();
        return m_pos < m_src.Size() ? m_src[m_pos] : '\0';
    }

    bool ExpectEnd() noexcept {
        SkipWs();
        if (m_pos != m_src.Size()) {
            return Fail(ErrorCode::InvalidEncoding, "trailing tokens after JSON document");
        }
        return true;
    }

    bool BeginObject() noexcept {
        SkipWs();
        if (m_pos >= m_src.Size() || m_src[m_pos] != '{') {
            return Fail(ErrorCode::InvalidEncoding, "expected '{'");
        }
        if (m_depth >= kMaxVfxJsonDepth) {
            return Fail(ErrorCode::OutOfCapacity, "JSON nesting depth exceeded");
        }
        ++m_depth;
        ++m_pos;
        return true;
    }

    bool EndObject() noexcept {
        SkipWs();
        if (m_pos >= m_src.Size() || m_src[m_pos] != '}') {
            return Fail(ErrorCode::InvalidEncoding, "expected '}'");
        }
        ++m_pos;
        if (m_depth > 0u) {
            --m_depth;
        }
        return true;
    }

    bool BeginArray() noexcept {
        SkipWs();
        if (m_pos >= m_src.Size() || m_src[m_pos] != '[') {
            return Fail(ErrorCode::InvalidEncoding, "expected '['");
        }
        if (m_depth >= kMaxVfxJsonDepth) {
            return Fail(ErrorCode::OutOfCapacity, "JSON nesting depth exceeded");
        }
        ++m_depth;
        ++m_pos;
        return true;
    }

    bool EndArray() noexcept {
        SkipWs();
        if (m_pos >= m_src.Size() || m_src[m_pos] != ']') {
            return Fail(ErrorCode::InvalidEncoding, "expected ']'");
        }
        ++m_pos;
        if (m_depth > 0u) {
            --m_depth;
        }
        return true;
    }

    bool ConsumeChar(char expected) noexcept {
        SkipWs();
        if (m_pos >= m_src.Size() || m_src[m_pos] != expected) {
            return false;
        }
        ++m_pos;
        return true;
    }

    bool ExpectColon() noexcept {
        if (!ConsumeChar(':')) {
            return Fail(ErrorCode::InvalidEncoding, "expected ':'");
        }
        return true;
    }

    bool ReadString(char* outBuf, size_t capacity, size_t& outLen) noexcept {
        SkipWs();
        if (m_pos >= m_src.Size() || m_src[m_pos] != '"') {
            return Fail(ErrorCode::InvalidEncoding, "expected string");
        }
        ++m_pos;
        size_t len = 0u;
        auto pushByte = [&](char b) noexcept -> bool {
            if (len + 1u >= capacity) {
                return Fail(ErrorCode::OutOfCapacity, "string exceeds maximum field length");
            }
            outBuf[len++] = b;
            return true;
        };

        while (m_pos < m_src.Size()) {
            const unsigned char ch = static_cast<unsigned char>(m_src[m_pos]);
            if (ch == '"') {
                ++m_pos;
                outBuf[len] = '\0';
                outLen = len;
                return true;
            }
            if (ch < 0x20u) {
                return Fail(ErrorCode::InvalidEncoding, "unescaped control character in JSON string");
            }
            if (ch != '\\') {
                if (!pushByte(static_cast<char>(ch))) {
                    return false;
                }
                ++m_pos;
                continue;
            }
            ++m_pos;
            if (m_pos >= m_src.Size()) {
                return Fail(ErrorCode::InvalidEncoding, "unterminated escape sequence");
            }
            const char esc = m_src[m_pos++];
            switch (esc) {
                case '"': if (!pushByte('"')) return false; break;
                case '\\': if (!pushByte('\\')) return false; break;
                case '/': if (!pushByte('/')) return false; break;
                case 'b': if (!pushByte('\b')) return false; break;
                case 'f': if (!pushByte('\f')) return false; break;
                case 'n': if (!pushByte('\n')) return false; break;
                case 'r': if (!pushByte('\r')) return false; break;
                case 't': if (!pushByte('\t')) return false; break;
                case 'u': {
                    if (m_pos + 4u > m_src.Size()) {
                        return Fail(ErrorCode::InvalidEncoding, "truncated \\u escape");
                    }
                    uint32_t cp = 0u;
                    for (uint32_t i = 0u; i < 4u; ++i) {
                        const char h = m_src[m_pos++];
                        uint32_t nibble = 0u;
                        if (h >= '0' && h <= '9') nibble = static_cast<uint32_t>(h - '0');
                        else if (h >= 'a' && h <= 'f') nibble = static_cast<uint32_t>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') nibble = static_cast<uint32_t>(h - 'A' + 10);
                        else return Fail(ErrorCode::InvalidEncoding, "invalid hex in \\u escape");
                        cp = (cp << 4u) | nibble;
                    }
                    if (cp == 0u || (cp >= 0xD800u && cp <= 0xDFFFu)) {
                        return Fail(ErrorCode::InvalidEncoding, "invalid unicode escape");
                    }
                    if (cp < 0x80u) {
                        if (!pushByte(static_cast<char>(cp))) return false;
                    } else if (cp < 0x800u) {
                        if (!pushByte(static_cast<char>(0xC0u | (cp >> 6u))) ||
                            !pushByte(static_cast<char>(0x80u | (cp & 0x3Fu)))) {
                            return false;
                        }
                    } else {
                        if (!pushByte(static_cast<char>(0xE0u | (cp >> 12u))) ||
                            !pushByte(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu))) ||
                            !pushByte(static_cast<char>(0x80u | (cp & 0x3Fu)))) {
                            return false;
                        }
                    }
                    break;
                }
                default:
                    return Fail(ErrorCode::InvalidEncoding, "unsupported JSON escape sequence");
            }
        }
        return Fail(ErrorCode::InvalidEncoding, "unterminated JSON string");
    }

    bool ReadKey(VfxKey& out, bool allowEmpty = false) noexcept {
        char buf[kMaxVfxKeyBytes]{};
        size_t len = 0u;
        if (!ReadString(buf, sizeof(buf), len)) {
            return false;
        }
        if ((!allowEmpty && len == 0u) || !out.TrySet(StringView(buf, len))) {
            return Fail(ErrorCode::InvalidArgument, "empty or invalid VFX key");
        }
        return true;
    }

    bool ReadBool(bool& out) noexcept {
        SkipWs();
        if (m_src.Substr(m_pos, 4u) == StringView("true")) {
            m_pos += 4u;
            out = true;
            return true;
        }
        if (m_src.Substr(m_pos, 5u) == StringView("false")) {
            m_pos += 5u;
            out = false;
            return true;
        }
        return Fail(ErrorCode::InvalidEncoding, "expected boolean");
    }

    bool ReadU64(uint64_t& out) noexcept {
        SkipWs();
        if (m_pos >= m_src.Size()) {
            return Fail(ErrorCode::InvalidEncoding, "expected unsigned integer");
        }
        if (m_src[m_pos] == '-') {
            return Fail(ErrorCode::InvalidArgument, "expected non-negative integer");
        }
        const uint32_t start = m_pos;
        if (!ScanIntegerToken(false)) {
            return false;
        }
        if (m_pos < m_src.Size() && (m_src[m_pos] == '.' || m_src[m_pos] == 'e' || m_src[m_pos] == 'E')) {
            return Fail(ErrorCode::InvalidArgument, "expected integer without fractional or exponent part");
        }
        uint64_t val = 0u;
        for (uint32_t i = start; i < m_pos; ++i) {
            const uint64_t d = static_cast<uint64_t>(m_src[i] - '0');
            if (val > (UINT64_MAX - d) / 10u) {
                return Fail(ErrorCode::Overflow, "uint64 integer overflow");
            }
            val = val * 10u + d;
        }
        out = val;
        return true;
    }

    bool ReadU32(uint32_t& out) noexcept {
        uint64_t val = 0u;
        if (!ReadU64(val)) {
            return false;
        }
        if (val > UINT32_MAX) {
            return Fail(ErrorCode::Overflow, "uint32 integer overflow");
        }
        out = static_cast<uint32_t>(val);
        return true;
    }

    bool ReadI32(int32_t& out) noexcept {
        SkipWs();
        if (m_pos >= m_src.Size()) {
            return Fail(ErrorCode::InvalidEncoding, "expected signed integer");
        }
        const bool neg = (m_src[m_pos] == '-');
        const uint32_t start = m_pos;
        if (!ScanIntegerToken(true)) {
            return false;
        }
        if (m_pos < m_src.Size() && (m_src[m_pos] == '.' || m_src[m_pos] == 'e' || m_src[m_pos] == 'E')) {
            return Fail(ErrorCode::InvalidArgument, "expected integer");
        }
        const uint64_t limit = neg ? (static_cast<uint64_t>(INT32_MAX) + 1u) : static_cast<uint64_t>(INT32_MAX);
        uint64_t mag = 0u;
        for (uint32_t i = start + (neg ? 1u : 0u); i < m_pos; ++i) {
            const uint64_t d = static_cast<uint64_t>(m_src[i] - '0');
            if (mag > (limit - d) / 10u) {
                return Fail(ErrorCode::Overflow, "int32 integer overflow");
            }
            mag = mag * 10u + d;
        }
        if (neg) {
            out = (mag == static_cast<uint64_t>(INT32_MAX) + 1u) ? INT32_MIN : -static_cast<int32_t>(mag);
        } else {
            out = static_cast<int32_t>(mag);
        }
        return true;
    }

    bool ReadFloatWithRawDouble(double& outRaw, float& out) noexcept {
        SkipWs();
        const uint32_t start = m_pos;
        if (m_pos < m_src.Size()) {
            const char c = m_src[m_pos];
            if (c == 'N' || c == 'n' || c == 'I' || c == 'i' ||
                (c == '-' && m_pos + 1u < m_src.Size() && (m_src[m_pos + 1u] == 'I' || m_src[m_pos + 1u] == 'i'))) {
                return FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidRangeOrValue,
                                      "non-finite or invalid float", start);
            }
        }
        if (!ScanNumberToken()) {
            return false;
        }
        const uint32_t len = m_pos - start;
        char buf[64]{};
        if (len == 0u || len >= sizeof(buf)) {
            return FailWithReason(ErrorCode::InvalidEncoding, VfxLoadDiagReason::JsonSyntaxError,
                                  "number token too long", start);
        }
        memcpy(buf, m_src.Data() + start, len);
        buf[len] = '\0';
        char* end = nullptr;
        const double dval = strtod(buf, &end);
        const float val = static_cast<float>(dval);
        if (end != buf + len || isfinite(dval) == 0 || !IsFiniteFloat(val)) {
            return FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidRangeOrValue,
                                  "non-finite or invalid float", start);
        }
        outRaw = (dval == 0.0) ? 0.0 : dval;
        out = (val == 0.0f) ? 0.0f : val;
        return true;
    }

    bool ReadFloat(float& out) noexcept {
        double raw = 0.0;
        return ReadFloatWithRawDouble(raw, out);
    }

    bool ReadVec2(Vec2& out) noexcept {
        if (!BeginArray()) return false;
        float x = 0.0f;
        float y = 0.0f;
        if (!ReadFloat(x)) return false;
        if (!ConsumeChar(',')) return Fail(ErrorCode::InvalidEncoding, "expected ',' in Vec2");
        if (!ReadFloat(y)) return false;
        if (!EndArray()) return false;
        out = Vec2(x, y);
        return true;
    }

    bool ReadVec2OrVec3(Vec3& out) noexcept {
        if (!BeginArray()) return false;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        if (!ReadFloat(x)) return false;
        if (!ConsumeChar(',')) return Fail(ErrorCode::InvalidEncoding, "expected ',' in Vec3");
        if (!ReadFloat(y)) return false;
        if (ConsumeChar(',')) {
            if (!ReadFloat(z)) return false;
        }
        if (!EndArray()) return false;
        out = Vec3(x, y, z);
        return true;
    }

    bool ReadVec4(Vec4& out) noexcept {
        if (!BeginArray()) return false;
        float v[4]{};
        for (uint32_t i = 0u; i < 4u; ++i) {
            if (i > 0u && !ConsumeChar(',')) return Fail(ErrorCode::InvalidEncoding, "expected ',' in Vec4");
            if (!ReadFloat(v[i])) return false;
        }
        if (!EndArray()) return false;
        out = Vec4(v[0], v[1], v[2], v[3]);
        return true;
    }

    bool ReadColorRGBA(uint32_t& out) noexcept {
        const char next = Peek();
        if (next == '"') {
            char buf[16]{};
            size_t len = 0u;
            if (!ReadString(buf, sizeof(buf), len)) return false;
            if ((len != 7u && len != 9u) || buf[0] != '#') {
                return Fail(ErrorCode::InvalidArgument, "color hex string must be #RRGGBB or #RRGGBBAA");
            }
            auto hexByte = [&](size_t idx, uint8_t& byteOut) noexcept -> bool {
                auto nibble = [](char c, uint8_t& n) noexcept -> bool {
                    if (c >= '0' && c <= '9') { n = static_cast<uint8_t>(c - '0'); return true; }
                    if (c >= 'a' && c <= 'f') { n = static_cast<uint8_t>(c - 'a' + 10); return true; }
                    if (c >= 'A' && c <= 'F') { n = static_cast<uint8_t>(c - 'A' + 10); return true; }
                    return false;
                };
                uint8_t hi = 0u;
                uint8_t lo = 0u;
                if (!nibble(buf[idx], hi) || !nibble(buf[idx + 1u], lo)) return false;
                byteOut = static_cast<uint8_t>((hi << 4u) | lo);
                return true;
            };
            uint8_t r = 0u;
            uint8_t g = 0u;
            uint8_t b = 0u;
            uint8_t a = 255u;
            if (!hexByte(1u, r) || !hexByte(3u, g) || !hexByte(5u, b) || (len == 9u && !hexByte(7u, a))) {
                return Fail(ErrorCode::InvalidArgument, "invalid hex digit in color string");
            }
            out = PackRGBA8(r, g, b, a);
            return true;
        }
        if (next == '[') {
            if (!BeginArray()) return false;
            uint32_t ch[4]{0u, 0u, 0u, 255u};
            for (uint32_t i = 0u; i < 4u; ++i) {
                if (i > 0u) {
                    if (i == 3u && Peek() == ']') {
                        break;
                    }
                    if (!ConsumeChar(',')) return Fail(ErrorCode::InvalidEncoding, "expected ',' in color array");
                }
                if (!ReadU32(ch[i]) || ch[i] > 255u) {
                    return Fail(ErrorCode::InvalidArgument, "color channel must be integer in [0, 255]");
                }
            }
            if (!EndArray()) return false;
            out = PackRGBA8(static_cast<uint8_t>(ch[0]), static_cast<uint8_t>(ch[1]), static_cast<uint8_t>(ch[2]),
                            static_cast<uint8_t>(ch[3]));
            return true;
        }
        return Fail(ErrorCode::InvalidArgument, "color must be #RRGGBB/#RRGGBBAA string or [r,g,b,a] array");
    }

private:
    bool IsDigit(char c) const noexcept { return c >= '0' && c <= '9'; }

    bool ScanIntegerToken(bool allowMinus) noexcept {
        if (allowMinus && m_pos < m_src.Size() && m_src[m_pos] == '-') {
            ++m_pos;
        }
        if (m_pos >= m_src.Size() || !IsDigit(m_src[m_pos])) {
            return Fail(ErrorCode::InvalidEncoding, "expected digit");
        }
        if (m_src[m_pos] == '0') {
            ++m_pos;
            if (m_pos < m_src.Size() && IsDigit(m_src[m_pos])) {
                return Fail(ErrorCode::InvalidEncoding, "leading zero in JSON number");
            }
            return true;
        }
        while (m_pos < m_src.Size() && IsDigit(m_src[m_pos])) {
            ++m_pos;
        }
        return true;
    }

    bool ScanNumberToken() noexcept {
        if (!ScanIntegerToken(true)) {
            return false;
        }
        if (m_pos < m_src.Size() && m_src[m_pos] == '.') {
            ++m_pos;
            if (m_pos >= m_src.Size() || !IsDigit(m_src[m_pos])) {
                return Fail(ErrorCode::InvalidEncoding, "expected fractional digit");
            }
            while (m_pos < m_src.Size() && IsDigit(m_src[m_pos])) {
                ++m_pos;
            }
        }
        if (m_pos < m_src.Size() && (m_src[m_pos] == 'e' || m_src[m_pos] == 'E')) {
            ++m_pos;
            if (m_pos < m_src.Size() && (m_src[m_pos] == '+' || m_src[m_pos] == '-')) {
                ++m_pos;
            }
            if (m_pos >= m_src.Size() || !IsDigit(m_src[m_pos])) {
                return Fail(ErrorCode::InvalidEncoding, "expected exponent digit");
            }
            while (m_pos < m_src.Size() && IsDigit(m_src[m_pos])) {
                ++m_pos;
            }
        }
        return true;
    }

    StringView m_src{};
    VfxLoadDiagnostic* m_diag = nullptr;
    uint32_t m_emitterIndex = UINT32_MAX;
    uint64_t m_emitterId = 0u;
    char m_fieldPath[128]{};
    uint32_t m_pos = 0u;
    uint32_t m_depth = 0u;
    Error m_error{};
};

// ============================================================================
// Enum Parsers
// ============================================================================

bool ParseSimMode(StringView s, SimMode& out) noexcept {
    if (s == StringView("cpu_only")) { out = SimMode::CpuOnly; return true; }
    if (s == StringView("auto")) { out = SimMode::Auto; return true; }
    if (s == StringView("force_gpu")) { out = SimMode::ForceGpu; return true; }
    return false;
}

bool ParseInitShapeKind(StringView s, InitShapeKind& out) noexcept {
    if (s == StringView("point")) { out = InitShapeKind::Point; return true; }
    if (s == StringView("circle")) { out = InitShapeKind::Circle; return true; }
    if (s == StringView("ring")) { out = InitShapeKind::Ring; return true; }
    if (s == StringView("box")) { out = InitShapeKind::Box; return true; }
    return false;
}

bool ParseOutputType(StringView s, OutputType& out) noexcept {
    if (s == StringView("canvas_quad")) { out = OutputType::CanvasQuad; return true; }
    if (s == StringView("canvas_trail")) { out = OutputType::CanvasTrail; return true; }
    return false;
}

bool ParseCanvasTarget(StringView s, CanvasTarget& out) noexcept {
    if (s == StringView("world") || s == StringView("world_canvas")) { out = CanvasTarget::WorldCanvas; return true; }
    if (s == StringView("screen") || s == StringView("screen_canvas")) { out = CanvasTarget::ScreenCanvas; return true; }
    return false;
}

bool ParseDrawOrderMode(StringView s, DrawOrderMode& out) noexcept {
    if (s == StringView("auto")) { out = DrawOrderMode::Auto; return true; }
    if (s == StringView("painter") || s == StringView("normal_painter")) {
        out = DrawOrderMode::NormalPainterOrder;
        return true;
    }
    if (s == StringView("transparent_depth_back_to_front") || s == StringView("transparent_back_to_front") ||
        s == StringView("back_to_front")) {
        out = DrawOrderMode::TransparentDepthBackToFront;
        return true;
    }
    if (s == StringView("explicit_depth_opaque_front_to_back") || s == StringView("opaque_front_to_back") ||
        s == StringView("front_to_back")) {
        out = DrawOrderMode::ExplicitDepthOpaqueFrontToBack;
        return true;
    }
    if (s == StringView("local_y_sort") || s == StringView("y_sort")) {
        out = DrawOrderMode::LocalYSort;
        return true;
    }
    return false;
}

bool ParseCurveInterpMode(StringView s, CurveInterpMode& out) noexcept {
    if (s == StringView("linear")) { out = CurveInterpMode::Linear; return true; }
    if (s == StringView("step")) { out = CurveInterpMode::Step; return true; }
    if (s == StringView("smoothstep") || s == StringView("smooth_step")) {
        out = CurveInterpMode::SmoothStep;
        return true;
    }
    return false;
}

bool ParseAttrBit(StringView s, uint32_t& outBit) noexcept {
    if (s == StringView("position")) { outBit = Attr_Position; return true; }
    if (s == StringView("velocity")) { outBit = Attr_Velocity; return true; }
    if (s == StringView("color")) { outBit = Attr_Color; return true; }
    if (s == StringView("age")) { outBit = Attr_Age; return true; }
    if (s == StringView("lifetime")) { outBit = Attr_Lifetime; return true; }
    if (s == StringView("size")) { outBit = Attr_Size; return true; }
    if (s == StringView("rotation")) { outBit = Attr_Rotation; return true; }
    if (s == StringView("sub_uv")) { outBit = Attr_SubUV; return true; }
    if (s == StringView("custom0")) { outBit = Attr_Custom0; return true; }
    return false;
}

// ============================================================================
// Sub-object Parsers
// ============================================================================

bool ParseBurstObject(JsonReader& r, BurstEntry& out) noexcept {
    if (!r.BeginObject()) return false;
    BurstEntry b{};
    uint32_t seen = 0u;
    constexpr uint32_t kTime = 1u << 0;
    constexpr uint32_t kCount = 1u << 1;
    constexpr uint32_t kCycles = 1u << 2;
    constexpr uint32_t kInterval = 1u << 3;

    if (r.Peek() != '}') {
        for (;;) {
            char keyBuf[32]{};
            size_t keyLen = 0u;
            if (!r.ReadString(keyBuf, sizeof(keyBuf), keyLen) || !r.ExpectColon()) return false;
            const StringView key(keyBuf, keyLen);
            if (key == StringView("time")) {
                if (seen & kTime) return r.Fail(ErrorCode::DuplicateKey, "duplicate burst.time");
                seen |= kTime;
                if (!r.ReadFloat(b.time)) return false;
            } else if (key == StringView("count")) {
                if (seen & kCount) return r.Fail(ErrorCode::DuplicateKey, "duplicate burst.count");
                seen |= kCount;
                if (!r.ReadU32(b.count)) return false;
            } else if (key == StringView("cycles")) {
                if (seen & kCycles) return r.Fail(ErrorCode::DuplicateKey, "duplicate burst.cycles");
                seen |= kCycles;
                if (!r.ReadU32(b.cycles)) return false;
            } else if (key == StringView("interval")) {
                if (seen & kInterval) return r.Fail(ErrorCode::DuplicateKey, "duplicate burst.interval");
                seen |= kInterval;
                if (!r.ReadFloat(b.interval)) return false;
            } else {
                return r.Fail(ErrorCode::InvalidArgument, "unknown field in burst");
            }
            if (!r.ConsumeChar(',')) break;
        }
    }
    if (!r.EndObject()) return false;
    if ((seen & (kTime | kCount)) != (kTime | kCount)) {
        return r.Fail(ErrorCode::InvalidArgument, "burst missing required time or count");
    }
    out = b;
    return true;
}

bool ParseInitShapeObject(JsonReader& r, InitShapeConfig& out) noexcept {
    if (!r.BeginObject()) return false;
    InitShapeConfig s{};
    uint32_t seen = 0u;
    constexpr uint32_t kKind = 1u << 0;
    constexpr uint32_t kRadius = 1u << 1;
    constexpr uint32_t kInnerRadius = 1u << 2;
    constexpr uint32_t kHalfExtents = 1u << 3;

    if (r.Peek() != '}') {
        for (;;) {
            char keyBuf[32]{};
            size_t keyLen = 0u;
            if (!r.ReadString(keyBuf, sizeof(keyBuf), keyLen) || !r.ExpectColon()) return false;
            const StringView key(keyBuf, keyLen);
            if (key == StringView("kind")) {
                if (seen & kKind) return r.Fail(ErrorCode::DuplicateKey, "duplicate initShape.kind");
                seen |= kKind;
                char kindBuf[32]{};
                size_t kindLen = 0u;
                if (!r.ReadString(kindBuf, sizeof(kindBuf), kindLen) ||
                    !ParseInitShapeKind(StringView(kindBuf, kindLen), s.kind)) {
                    return r.Fail(ErrorCode::InvalidArgument, "unknown initShape.kind");
                }
            } else if (key == StringView("radius")) {
                if (seen & kRadius) return r.Fail(ErrorCode::DuplicateKey, "duplicate initShape.radius");
                seen |= kRadius;
                if (!r.ReadFloat(s.radius)) return false;
            } else if (key == StringView("innerRadius")) {
                if (seen & kInnerRadius) return r.Fail(ErrorCode::DuplicateKey, "duplicate initShape.innerRadius");
                seen |= kInnerRadius;
                if (!r.ReadFloat(s.innerRadius)) return false;
            } else if (key == StringView("halfExtents")) {
                if (seen & kHalfExtents) return r.Fail(ErrorCode::DuplicateKey, "duplicate initShape.halfExtents");
                seen |= kHalfExtents;
                if (!r.ReadVec2(s.halfExtents)) return false;
            } else {
                return r.Fail(ErrorCode::InvalidArgument, "unknown field in initShape");
            }
            if (!r.ConsumeChar(',')) break;
        }
    }
    if (!r.EndObject()) return false;
    if (!(seen & kKind)) {
        return r.Fail(ErrorCode::InvalidArgument, "initShape missing required kind");
    }
    out = s;
    return true;
}

bool ParseSizeKeyObject(JsonReader& r, SizeKey& out, double& outRawT) noexcept {
    if (!r.BeginObject()) return false;
    SizeKey k{};
    outRawT = 0.0;
    uint32_t seen = 0u;
    constexpr uint32_t kT = 1u << 0;
    constexpr uint32_t kSize = 1u << 1;

    if (r.Peek() != '}') {
        for (;;) {
            char keyBuf[32]{};
            size_t keyLen = 0u;
            if (!r.ReadString(keyBuf, sizeof(keyBuf), keyLen) || !r.ExpectColon()) return false;
            const StringView key(keyBuf, keyLen);
            if (key == StringView("t")) {
                if (seen & kT) return r.Fail(ErrorCode::DuplicateKey, "duplicate sizeKey.t");
                seen |= kT;
                if (!r.ReadFloatWithRawDouble(outRawT, k.t)) return false;
            } else if (key == StringView("size")) {
                if (seen & kSize) return r.Fail(ErrorCode::DuplicateKey, "duplicate sizeKey.size");
                seen |= kSize;
                if (!r.ReadVec2(k.size)) return false;
            } else {
                return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::UnknownField,
                                        "unknown field in sizeOverLife key");
            }
            if (!r.ConsumeChar(',')) break;
        }
    }
    if (!r.EndObject()) return false;
    if ((seen & (kT | kSize)) != (kT | kSize)) {
        return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::MissingRequiredField,
                                "sizeOverLife key missing t or size");
    }
    out = k;
    return true;
}

bool ParseColorKeyObject(JsonReader& r, ColorKey& out, double& outRawT) noexcept {
    if (!r.BeginObject()) return false;
    ColorKey k{};
    outRawT = 0.0;
    uint32_t seen = 0u;
    constexpr uint32_t kT = 1u << 0;
    constexpr uint32_t kColor = 1u << 1;

    if (r.Peek() != '}') {
        for (;;) {
            char keyBuf[32]{};
            size_t keyLen = 0u;
            if (!r.ReadString(keyBuf, sizeof(keyBuf), keyLen) || !r.ExpectColon()) return false;
            const StringView key(keyBuf, keyLen);
            if (key == StringView("t")) {
                if (seen & kT) return r.Fail(ErrorCode::DuplicateKey, "duplicate colorKey.t");
                seen |= kT;
                if (!r.ReadFloatWithRawDouble(outRawT, k.t)) return false;
            } else if (key == StringView("color")) {
                if (seen & kColor) return r.Fail(ErrorCode::DuplicateKey, "duplicate colorKey.color");
                seen |= kColor;
                if (!r.ReadColorRGBA(k.colorRGBA)) return false;
            } else {
                return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::UnknownField,
                                        "unknown field in colorOverLife key");
            }
            if (!r.ConsumeChar(',')) break;
        }
    }
    if (!r.EndObject()) return false;
    if ((seen & (kT | kColor)) != (kT | kColor)) {
        return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::MissingRequiredField,
                                "colorOverLife key missing t or color");
    }
    out = k;
    return true;
}

bool ParseAlphaKeyObject(JsonReader& r, AlphaKey& out, double& outRawT) noexcept {
    if (!r.BeginObject()) return false;
    AlphaKey k{};
    outRawT = 0.0;
    uint32_t seen = 0u;
    constexpr uint32_t kT = 1u << 0;
    constexpr uint32_t kAlpha = 1u << 1;

    if (r.Peek() != '}') {
        for (;;) {
            char keyBuf[32]{};
            size_t keyLen = 0u;
            if (!r.ReadString(keyBuf, sizeof(keyBuf), keyLen) || !r.ExpectColon()) return false;
            const StringView key(keyBuf, keyLen);
            if (key == StringView("t")) {
                if (seen & kT) return r.Fail(ErrorCode::DuplicateKey, "duplicate alphaKey.t");
                seen |= kT;
                if (!r.ReadFloatWithRawDouble(outRawT, k.t)) return false;
            } else if (key == StringView("alpha")) {
                if (seen & kAlpha) return r.Fail(ErrorCode::DuplicateKey, "duplicate alphaKey.alpha");
                seen |= kAlpha;
                if (!r.ReadFloat(k.alpha)) return false;
            } else {
                return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::UnknownField,
                                        "unknown field in alphaOverLife key");
            }
            if (!r.ConsumeChar(',')) break;
        }
    }
    if (!r.EndObject()) return false;
    if ((seen & (kT | kAlpha)) != (kT | kAlpha)) {
        return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::MissingRequiredField,
                                "alphaOverLife key missing t or alpha");
    }
    out = k;
    return true;
}

bool ValidateCurveKeyMonotonicity(JsonReader& r, const char* curveName, uint32_t keyIdx, double prevRawT,
                                  float prevFloatT, double curRawT, float curFloatT, uint32_t keyPos) noexcept {
    r.SetEmitterIndexedFieldPath(curveName, keyIdx, "/t");
    if (curRawT < 0.0 || curRawT > 1.0 || curFloatT < 0.0f || curFloatT > 1.0f) {
        return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidCurveOrGradient,
                                "curve key timestamp t must be in [0, 1]", keyPos);
    }
    if (keyIdx > 0u) {
        if (curRawT < prevRawT) {
            return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidCurveOrGradient,
                                    "curve key timestamps must be non-decreasing", keyPos);
        }
        if (curRawT > prevRawT && curFloatT <= prevFloatT) {
            return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::CurveQuantizationCollapse,
                                    "distinct curve key timestamps collapsed to equal float32 values", keyPos);
        }
    }
    return true;
}

bool ParseSubUvObject(JsonReader& r, const char* objKey, SubUvConfig& out) noexcept {
    char basePath[64]{};
    snprintf(basePath, sizeof(basePath), "/%s", objKey);
    r.SetEmitterFieldPath(basePath);
    if (!r.BeginObject()) return false;
    SubUvConfig s{};
    uint32_t seen = 0u;
    constexpr uint32_t kCols = 1u << 0;
    constexpr uint32_t kRows = 1u << 1;
    constexpr uint32_t kFrames = 1u << 2;
    constexpr uint32_t kFps = 1u << 3;
    constexpr uint32_t kLoop = 1u << 4;
    uint32_t frameCountPos = r.Pos();

    if (r.Peek() != '}') {
        for (;;) {
            char keyBuf[32]{};
            size_t keyLen = 0u;
            if (!r.ReadString(keyBuf, sizeof(keyBuf), keyLen) || !r.ExpectColon()) return false;
            const StringView key(keyBuf, keyLen);
            char fieldSuffix[96]{};
            if (key == StringView("columns") || key == StringView("cols")) {
                snprintf(fieldSuffix, sizeof(fieldSuffix), "/%s/%s", objKey,
                         key == StringView("cols") ? "cols" : "columns");
                r.SetEmitterFieldPath(fieldSuffix);
                if (seen & kCols) return r.Fail(ErrorCode::DuplicateKey, "duplicate flipbook/subUv cols");
                seen |= kCols;
                const uint32_t valPos = r.Pos();
                if (!r.ReadU32(s.columns)) return false;
                if (s.columns < 1u) {
                    return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidRangeOrValue,
                                            "flipbook/subUv cols must be >= 1", valPos);
                }
            } else if (key == StringView("rows")) {
                snprintf(fieldSuffix, sizeof(fieldSuffix), "/%s/rows", objKey);
                r.SetEmitterFieldPath(fieldSuffix);
                if (seen & kRows) return r.Fail(ErrorCode::DuplicateKey, "duplicate flipbook/subUv rows");
                seen |= kRows;
                const uint32_t valPos = r.Pos();
                if (!r.ReadU32(s.rows)) return false;
                if (s.rows < 1u) {
                    return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidRangeOrValue,
                                            "flipbook/subUv rows must be >= 1", valPos);
                }
            } else if (key == StringView("frameCount")) {
                snprintf(fieldSuffix, sizeof(fieldSuffix), "/%s/frameCount", objKey);
                r.SetEmitterFieldPath(fieldSuffix);
                if (seen & kFrames) return r.Fail(ErrorCode::DuplicateKey, "duplicate flipbook/subUv frameCount");
                seen |= kFrames;
                frameCountPos = r.Pos();
                if (!r.ReadU32(s.frameCount)) return false;
                if (s.frameCount < 1u) {
                    return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidRangeOrValue,
                                            "flipbook/subUv frameCount must be >= 1", frameCountPos);
                }
            } else if (key == StringView("fps")) {
                snprintf(fieldSuffix, sizeof(fieldSuffix), "/%s/fps", objKey);
                r.SetEmitterFieldPath(fieldSuffix);
                if (seen & kFps) return r.Fail(ErrorCode::DuplicateKey, "duplicate flipbook/subUv fps");
                seen |= kFps;
                const uint32_t valPos = r.Pos();
                if (!r.ReadFloat(s.fps)) return false;
                if (s.fps < 0.0f) {
                    return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidRangeOrValue,
                                            "flipbook/subUv fps must be finite and >= 0", valPos);
                }
            } else if (key == StringView("loop")) {
                snprintf(fieldSuffix, sizeof(fieldSuffix), "/%s/loop", objKey);
                r.SetEmitterFieldPath(fieldSuffix);
                if (seen & kLoop) return r.Fail(ErrorCode::DuplicateKey, "duplicate flipbook/subUv loop");
                seen |= kLoop;
                if (!r.ReadBool(s.loop)) return false;
            } else {
                r.SetEmitterFieldPath(basePath);
                return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::UnknownField,
                                        "unknown field in flipbook/subUv");
            }
            if (!r.ConsumeChar(',')) break;
        }
    }
    if (!r.EndObject()) return false;
    const uint64_t gridCells = static_cast<uint64_t>(s.columns) * static_cast<uint64_t>(s.rows);
    if (static_cast<uint64_t>(s.frameCount) > gridCells) {
        char fcSuffix[96]{};
        snprintf(fcSuffix, sizeof(fcSuffix), "/%s/frameCount", objKey);
        r.SetEmitterFieldPath(fcSuffix);
        return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidRangeOrValue,
                                "flipbook/subUv frameCount must be <= cols * rows", frameCountPos);
    }
    out = s;
    return true;
}

bool ParseStretchObject(JsonReader& r, const char* objKey) noexcept {
    char basePath[64]{};
    snprintf(basePath, sizeof(basePath), "/%s", objKey);
    r.SetEmitterFieldPath(basePath);
    if (!r.BeginObject()) return false;
    uint32_t seen = 0u;
    constexpr uint32_t kEnabled = 1u << 0;
    constexpr uint32_t kLengthScale = 1u << 1;
    constexpr uint32_t kSpeedScale = 1u << 2;
    constexpr uint32_t kMaxStretch = 1u << 3;

    if (r.Peek() != '}') {
        for (;;) {
            char keyBuf[32]{};
            size_t keyLen = 0u;
            if (!r.ReadString(keyBuf, sizeof(keyBuf), keyLen) || !r.ExpectColon()) return false;
            const StringView key(keyBuf, keyLen);
            char fieldSuffix[96]{};
            if (key == StringView("enabled")) {
                snprintf(fieldSuffix, sizeof(fieldSuffix), "/%s/enabled", objKey);
                r.SetEmitterFieldPath(fieldSuffix);
                if (seen & kEnabled) return r.Fail(ErrorCode::DuplicateKey, "duplicate stretch.enabled");
                seen |= kEnabled;
                bool enabled = true;
                if (!r.ReadBool(enabled)) return false;
            } else if (key == StringView("lengthScale")) {
                snprintf(fieldSuffix, sizeof(fieldSuffix), "/%s/lengthScale", objKey);
                r.SetEmitterFieldPath(fieldSuffix);
                if (seen & kLengthScale) return r.Fail(ErrorCode::DuplicateKey, "duplicate stretch.lengthScale");
                seen |= kLengthScale;
                const uint32_t valPos = r.Pos();
                float lengthScale = 1.0f;
                if (!r.ReadFloat(lengthScale)) return false;
                if (lengthScale < 0.0f) {
                    return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidRangeOrValue,
                                            "stretch.lengthScale must be finite and >= 0", valPos);
                }
            } else if (key == StringView("speedScale")) {
                snprintf(fieldSuffix, sizeof(fieldSuffix), "/%s/speedScale", objKey);
                r.SetEmitterFieldPath(fieldSuffix);
                if (seen & kSpeedScale) return r.Fail(ErrorCode::DuplicateKey, "duplicate stretch.speedScale");
                seen |= kSpeedScale;
                const uint32_t valPos = r.Pos();
                float speedScale = 0.0f;
                if (!r.ReadFloat(speedScale)) return false;
                if (speedScale < 0.0f) {
                    return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidRangeOrValue,
                                            "stretch.speedScale must be finite and >= 0", valPos);
                }
            } else if (key == StringView("maxStretch")) {
                snprintf(fieldSuffix, sizeof(fieldSuffix), "/%s/maxStretch", objKey);
                r.SetEmitterFieldPath(fieldSuffix);
                if (seen & kMaxStretch) return r.Fail(ErrorCode::DuplicateKey, "duplicate stretch.maxStretch");
                seen |= kMaxStretch;
                const uint32_t valPos = r.Pos();
                float maxStretch = 1.0f;
                if (!r.ReadFloat(maxStretch)) return false;
                if (maxStretch < 1.0f) {
                    return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidRangeOrValue,
                                            "stretch.maxStretch must be finite and >= 1.0", valPos);
                }
            } else {
                r.SetEmitterFieldPath(basePath);
                return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::UnknownField,
                                        "unknown field in stretch");
            }
            if (!r.ConsumeChar(',')) break;
        }
    }
    return r.EndObject();
}

bool ParseRibbonObject(JsonReader& r, RibbonTrailConfig& out) noexcept {
    if (!r.BeginObject()) return false;
    RibbonTrailConfig rb{};
    uint32_t seen = 0u;
    constexpr uint32_t kEnabled = 1u << 0;
    constexpr uint32_t kMaxPoints = 1u << 1;
    constexpr uint32_t kPointLife = 1u << 2;
    constexpr uint32_t kMinDist = 1u << 3;
    constexpr uint32_t kWStart = 1u << 4;
    constexpr uint32_t kWEnd = 1u << 5;
    constexpr uint32_t kCStart = 1u << 6;
    constexpr uint32_t kCEnd = 1u << 7;
    constexpr uint32_t kZDepth = 1u << 8;
    constexpr uint32_t kAlphaOverLife = 1u << 9;
    constexpr uint32_t kAlphaCurveMode = 1u << 10;

    if (r.Peek() != '}') {
        for (;;) {
            char keyBuf[32]{};
            size_t keyLen = 0u;
            if (!r.ReadString(keyBuf, sizeof(keyBuf), keyLen) || !r.ExpectColon()) return false;
            const StringView key(keyBuf, keyLen);
            if (key == StringView("enabled")) {
                if (seen & kEnabled) return r.Fail(ErrorCode::DuplicateKey, "duplicate ribbon.enabled");
                seen |= kEnabled;
                if (!r.ReadBool(rb.enabled)) return false;
            } else if (key == StringView("maxPoints")) {
                if (seen & kMaxPoints) return r.Fail(ErrorCode::DuplicateKey, "duplicate ribbon.maxPoints");
                seen |= kMaxPoints;
                if (!r.ReadU32(rb.maxPoints)) return false;
            } else if (key == StringView("pointLifetime")) {
                if (seen & kPointLife) return r.Fail(ErrorCode::DuplicateKey, "duplicate ribbon.pointLifetime");
                seen |= kPointLife;
                if (!r.ReadFloat(rb.pointLifetime)) return false;
            } else if (key == StringView("minVertexDistance")) {
                if (seen & kMinDist) return r.Fail(ErrorCode::DuplicateKey, "duplicate ribbon.minVertexDistance");
                seen |= kMinDist;
                if (!r.ReadFloat(rb.minVertexDistance)) return false;
            } else if (key == StringView("widthStart")) {
                if (seen & kWStart) return r.Fail(ErrorCode::DuplicateKey, "duplicate ribbon.widthStart");
                seen |= kWStart;
                if (!r.ReadFloat(rb.widthStart)) return false;
            } else if (key == StringView("widthEnd")) {
                if (seen & kWEnd) return r.Fail(ErrorCode::DuplicateKey, "duplicate ribbon.widthEnd");
                seen |= kWEnd;
                if (!r.ReadFloat(rb.widthEnd)) return false;
            } else if (key == StringView("colorStart")) {
                if (seen & kCStart) return r.Fail(ErrorCode::DuplicateKey, "duplicate ribbon.colorStart");
                seen |= kCStart;
                if (!r.ReadColorRGBA(rb.colorStartRGBA)) return false;
            } else if (key == StringView("colorEnd")) {
                if (seen & kCEnd) return r.Fail(ErrorCode::DuplicateKey, "duplicate ribbon.colorEnd");
                seen |= kCEnd;
                if (!r.ReadColorRGBA(rb.colorEndRGBA)) return false;
            } else if (key == StringView("zDepth")) {
                if (seen & kZDepth) return r.Fail(ErrorCode::DuplicateKey, "duplicate ribbon.zDepth");
                seen |= kZDepth;
                if (!r.ReadFloat(rb.zDepth)) return false;
            } else if (key == StringView("alphaOverLife")) {
                if (seen & kAlphaOverLife) return r.Fail(ErrorCode::DuplicateKey, "duplicate ribbon.alphaOverLife");
                seen |= kAlphaOverLife;
                if (!r.BeginArray()) return false;
                double prevRawT = 0.0;
                float prevFloatT = 0.0f;
                if (r.Peek() != ']') {
                    for (;;) {
                        if (rb.alphaOverLife.keyCount >= kMaxCurveKeys) {
                            return r.Fail(ErrorCode::OutOfCapacity, "ribbon.alphaOverLife exceeds kMaxCurveKeys");
                        }
                        const uint32_t kIdx = rb.alphaOverLife.keyCount;
                        const uint32_t keyPos = r.Pos();
                        double curRawT = 0.0;
                        if (!ParseAlphaKeyObject(r, rb.alphaOverLife.keys[kIdx], curRawT)) return false;
                        if (!ValidateCurveKeyMonotonicity(r, "ribbon/alphaOverLife", kIdx, prevRawT, prevFloatT,
                                                          curRawT, rb.alphaOverLife.keys[kIdx].t, keyPos)) {
                            return false;
                        }
                        if (rb.alphaOverLife.keys[kIdx].alpha < 0.0f || rb.alphaOverLife.keys[kIdx].alpha > 1.0f) {
                            r.SetEmitterIndexedFieldPath("ribbon/alphaOverLife", kIdx, "/alpha");
                            return r.FailWithReason(ErrorCode::InvalidArgument,
                                                    VfxLoadDiagReason::InvalidCurveOrGradient,
                                                    "ribbon.alphaOverLife alpha must be in [0, 1]", keyPos);
                        }
                        prevRawT = curRawT;
                        prevFloatT = rb.alphaOverLife.keys[kIdx].t;
                        ++rb.alphaOverLife.keyCount;
                        if (!r.ConsumeChar(',')) break;
                    }
                }
                if (!r.EndArray()) return false;
            } else if (key == StringView("alphaCurveMode")) {
                if (seen & kAlphaCurveMode) return r.Fail(ErrorCode::DuplicateKey, "duplicate ribbon.alphaCurveMode");
                seen |= kAlphaCurveMode;
                char buf[32]{};
                size_t len = 0u;
                if (!r.ReadString(buf, sizeof(buf), len) ||
                    !ParseCurveInterpMode(StringView(buf, len), rb.alphaOverLife.interpMode)) {
                    return r.Fail(ErrorCode::InvalidArgument, "unknown ribbon.alphaCurveMode");
                }
            } else {
                return r.Fail(ErrorCode::InvalidArgument, "unknown field in ribbon");
            }
            if (!r.ConsumeChar(',')) break;
        }
    }
    if (!r.EndObject()) return false;
    out = rb;
    return true;
}

void ResolveOutputKeys(OutputConfig& cfg, const VfxOutputResourceKeys& keys, const VfxResourceResolver& res) noexcept {
    cfg.blendMode = keys.blendMode;
    if (!keys.textureKey.IsEmpty()) {
        cfg.texture = (res.resolveTexture != nullptr)
                          ? res.resolveTexture(res.userData, keys.textureKey.View())
                          : rhi::TextureHandle{DeriveNonZeroKeyHash64(keys.textureKey.View())};
    }
    if (!keys.materialKey.IsEmpty()) {
        cfg.materialBindingId = (res.resolveMaterial != nullptr)
                                    ? res.resolveMaterial(res.userData, keys.materialKey.View())
                                    : DeriveNonZeroKeyHash32(keys.materialKey.View());
    }
    if (!keys.samplerKey.IsEmpty()) {
        cfg.sampler = (res.resolveSampler != nullptr)
                          ? res.resolveSampler(res.userData, keys.samplerKey.View())
                          : rhi::SamplerHandle{DeriveNonZeroKeyHash64(keys.samplerKey.View())};
    }
    if (!keys.pipelineKey.IsEmpty()) {
        cfg.pipeline = (res.resolvePipeline != nullptr)
                           ? res.resolvePipeline(res.userData, keys.pipelineKey.View())
                           : rhi::RenderPipelineHandle{DeriveNonZeroKeyHash64(keys.pipelineKey.View())};
    }
}

// Leave user-assigned group numbers (including zero) intact. At the
// same layer and Z index a group can contain exactly one ordering mode.
uint32_t DefaultCanvasGroup(const OutputConfig& output) noexcept {
    if (output.canvasTarget == CanvasTarget::ScreenCanvas) return 0u;
    switch (CanvasDrawOrder(output)) {
        case DrawOrderMode::TransparentDepthBackToFront: return 1u;
        case DrawOrderMode::ExplicitDepthOpaqueFrontToBack: return 2u;
        case DrawOrderMode::LocalYSort: return 3u;
        case DrawOrderMode::Auto:
        case DrawOrderMode::NormalPainterOrder: return 0u;
    }
    return 0u;
}

bool ParseOutputObject(JsonReader& r, uint32_t outputIdx, OutputConfig& outCfg, VfxOutputResourceKeys& outKeys,
                       const VfxLoadOptions& options) noexcept {
    if (!r.BeginObject()) return false;
    OutputConfig o{};
    VfxOutputResourceKeys rk{};
    uint32_t seen = 0u;
    constexpr uint32_t kType = 1u << 0;
    constexpr uint32_t kCanvas = 1u << 1;
    constexpr uint32_t kMat = 1u << 2;
    constexpr uint32_t kTex = 1u << 3;
    constexpr uint32_t kSampler = 1u << 4;
    constexpr uint32_t kPipe = 1u << 5;
    constexpr uint32_t kBlend = 1u << 6;
    constexpr uint32_t kSortLayer = 1u << 7;
    constexpr uint32_t kZIndex = 1u << 8;
    constexpr uint32_t kGroup = 1u << 9;
    constexpr uint32_t kZDepth = 1u << 10;
    constexpr uint32_t kSortB2F = 1u << 11;
    constexpr uint32_t kOpaque = 1u << 12;
    constexpr uint32_t kDrawOrder = 1u << 13;

    if (r.Peek() != '}') {
        for (;;) {
            char keyBuf[32]{};
            size_t keyLen = 0u;
            if (!r.ReadString(keyBuf, sizeof(keyBuf), keyLen) || !r.ExpectColon()) return false;
            const StringView key(keyBuf, keyLen);
            if (key == StringView("type")) {
                r.SetEmitterIndexedFieldPath("outputs", outputIdx, "/type");
                if (seen & kType) return r.Fail(ErrorCode::DuplicateKey, "duplicate output.type");
                seen |= kType;
                char buf[32]{};
                size_t len = 0u;
                if (!r.ReadString(buf, sizeof(buf), len) || !ParseOutputType(StringView(buf, len), o.type)) {
                    return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidOutputBinding,
                                            "unknown output.type");
                }
            } else if (key == StringView("canvasTarget")) {
                r.SetEmitterIndexedFieldPath("outputs", outputIdx, "/canvasTarget");
                if (seen & kCanvas) return r.Fail(ErrorCode::DuplicateKey, "duplicate output.canvasTarget");
                seen |= kCanvas;
                char buf[32]{};
                size_t len = 0u;
                if (!r.ReadString(buf, sizeof(buf), len) || !ParseCanvasTarget(StringView(buf, len), o.canvasTarget)) {
                    return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidOutputBinding,
                                            "unknown output.canvasTarget");
                }
            } else if (key == StringView("materialKey")) {
                r.SetEmitterIndexedFieldPath("outputs", outputIdx, "/materialKey");
                if (seen & kMat) return r.Fail(ErrorCode::DuplicateKey, "duplicate output.materialKey");
                seen |= kMat;
                if (!r.ReadKey(rk.materialKey)) return false;
            } else if (key == StringView("textureKey")) {
                r.SetEmitterIndexedFieldPath("outputs", outputIdx, "/textureKey");
                if (seen & kTex) return r.Fail(ErrorCode::DuplicateKey, "duplicate output.textureKey");
                seen |= kTex;
                if (!r.ReadKey(rk.textureKey)) return false;
            } else if (key == StringView("samplerKey")) {
                r.SetEmitterIndexedFieldPath("outputs", outputIdx, "/samplerKey");
                if (seen & kSampler) return r.Fail(ErrorCode::DuplicateKey, "duplicate output.samplerKey");
                seen |= kSampler;
                if (!r.ReadKey(rk.samplerKey)) return false;
            } else if (key == StringView("pipelineKey")) {
                r.SetEmitterIndexedFieldPath("outputs", outputIdx, "/pipelineKey");
                if (seen & kPipe) return r.Fail(ErrorCode::DuplicateKey, "duplicate output.pipelineKey");
                seen |= kPipe;
                if (!r.ReadKey(rk.pipelineKey)) return false;
            } else if (key == StringView("blendMode")) {
                r.SetEmitterIndexedFieldPath("outputs", outputIdx, "/blendMode");
                if (seen & kBlend) return r.Fail(ErrorCode::DuplicateKey, "duplicate output.blendMode");
                seen |= kBlend;
                char buf[32]{};
                size_t len = 0u;
                if (!r.ReadString(buf, sizeof(buf), len) || !ParseBlendModeName(StringView(buf, len), rk.blendMode)) {
                    return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidBlendOrSortGroup,
                                            "unknown blendMode");
                }
            } else if (key == StringView("sortingLayer")) {
                r.SetEmitterIndexedFieldPath("outputs", outputIdx, "/sortingLayer");
                if (seen & kSortLayer) return r.Fail(ErrorCode::DuplicateKey, "duplicate output.sortingLayer");
                seen |= kSortLayer;
                int32_t v = 0;
                if (!r.ReadI32(v) || v < INT16_MIN || v > INT16_MAX) {
                    return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidBlendOrSortGroup,
                                            "sortingLayer out of int16 range");
                }
                o.sortingLayer = static_cast<int16_t>(v);
            } else if (key == StringView("zIndex")) {
                r.SetEmitterIndexedFieldPath("outputs", outputIdx, "/zIndex");
                if (seen & kZIndex) return r.Fail(ErrorCode::DuplicateKey, "duplicate output.zIndex");
                seen |= kZIndex;
                int32_t v = 0;
                if (!r.ReadI32(v) || v < INT16_MIN || v > INT16_MAX) {
                    return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidBlendOrSortGroup,
                                            "zIndex out of int16 range");
                }
                o.zIndex = static_cast<int16_t>(v);
            } else if (key == StringView("groupOrder")) {
                r.SetEmitterIndexedFieldPath("outputs", outputIdx, "/groupOrder");
                if (seen & kGroup) return r.Fail(ErrorCode::DuplicateKey, "duplicate output.groupOrder");
                seen |= kGroup;
                if (!r.ReadU32(o.groupOrder)) return false;
            } else if (key == StringView("zDepth")) {
                r.SetEmitterIndexedFieldPath("outputs", outputIdx, "/zDepth");
                if (seen & kZDepth) return r.Fail(ErrorCode::DuplicateKey, "duplicate output.zDepth");
                seen |= kZDepth;
                if (!r.ReadFloat(o.zDepth)) return false;
            } else if (key == StringView("sortBackToFront")) {
                r.SetEmitterIndexedFieldPath("outputs", outputIdx, "/sortBackToFront");
                if (seen & kSortB2F) return r.Fail(ErrorCode::DuplicateKey, "duplicate output.sortBackToFront");
                seen |= kSortB2F;
                if (!r.ReadBool(o.sortBackToFront)) return false;
            } else if (key == StringView("isOpaque")) {
                r.SetEmitterIndexedFieldPath("outputs", outputIdx, "/isOpaque");
                if (seen & kOpaque) return r.Fail(ErrorCode::DuplicateKey, "duplicate output.isOpaque");
                seen |= kOpaque;
                if (!r.ReadBool(o.isOpaque)) return false;
            } else if (key == StringView("drawOrderMode")) {
                r.SetEmitterIndexedFieldPath("outputs", outputIdx, "/drawOrderMode");
                if (seen & kDrawOrder) return r.Fail(ErrorCode::DuplicateKey, "duplicate output.drawOrderMode");
                seen |= kDrawOrder;
                char buf[sizeof("explicit_depth_opaque_front_to_back")]{};
                size_t len = 0u;
                if (!r.ReadString(buf, sizeof(buf), len) || !ParseDrawOrderMode(StringView(buf, len), o.drawOrderMode)) {
                    return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidBlendOrSortGroup,
                                            "unknown output.drawOrderMode");
                }
            } else {
                r.SetEmitterIndexedFieldPath("outputs", outputIdx, "");
                return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::UnknownField,
                                        "unknown field in output");
            }
            if (!r.ConsumeChar(',')) break;
        }
    }
    if (!r.EndObject()) return false;
    if (!(seen & kOpaque) && IsOpaqueBlendMode(rk.blendMode)) {
        o.isOpaque = true;
    }
    if (!(seen & kSortB2F) && IsOpaqueBlendMode(rk.blendMode)) {
        o.sortBackToFront = false;
    }
    if (o.isOpaque && !IsOpaqueBlendMode(rk.blendMode)) {
        r.SetEmitterIndexedFieldPath("outputs", outputIdx, "/isOpaque");
        return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidBlendOrSortGroup,
                                "isOpaque=true conflicts with transparent blendMode");
    }
    if (o.zDepth < 0.0f || o.zDepth > 1.0f) {
        r.SetEmitterIndexedFieldPath("outputs", outputIdx, "/zDepth");
        return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidBlendOrSortGroup,
                                "output zDepth must be in [0, 1]");
    }
    if (options.builtinCanvas) {
        if (!IsCanvasSamplerKey(rk.samplerKey.View())) {
            r.SetEmitterIndexedFieldPath("outputs", outputIdx, "/samplerKey");
            return r.FailWithReason(ErrorCode::InvalidHandle, VfxLoadDiagReason::InvalidOutputBinding,
                                    "unknown canvas samplerKey");
        }
        if (!IsCanvasPipelineKey(rk.pipelineKey.View(), o.type)) {
            r.SetEmitterIndexedFieldPath("outputs", outputIdx, "/pipelineKey");
            return r.FailWithReason(ErrorCode::InvalidHandle, VfxLoadDiagReason::InvalidOutputBinding,
                                    "pipelineKey does not match canvas output type");
        }
        if (!(seen & kGroup)) o.groupOrder = DefaultCanvasGroup(o);
    }
    ResolveOutputKeys(o, rk, options.resolver);
    outCfg = o;
    outKeys = rk;
    return true;
}

bool ParseTierOverrideObject(JsonReader& r, VfxTierOverride& out) noexcept {
    if (!r.BeginObject()) return false;
    VfxTierOverride ov{};
    ov.configured = true;
    uint32_t seen = 0u;
    constexpr uint32_t kMaxP = 1u << 0;
    constexpr uint32_t kRateScale = 1u << 1;
    constexpr uint32_t kBurstScale = 1u << 2;
    constexpr uint32_t kRibbon = 1u << 3;

    if (r.Peek() != '}') {
        for (;;) {
            char keyBuf[32]{};
            size_t keyLen = 0u;
            if (!r.ReadString(keyBuf, sizeof(keyBuf), keyLen) || !r.ExpectColon()) return false;
            const StringView key(keyBuf, keyLen);
            if (key == StringView("maxParticles")) {
                if (seen & kMaxP) return r.Fail(ErrorCode::DuplicateKey, "duplicate tier.maxParticles");
                seen |= kMaxP;
                if (!r.ReadU32(ov.maxParticles) || ov.maxParticles == 0u || ov.maxParticles > kMaxParticlesHardCap) {
                    return r.Fail(ErrorCode::InvalidArgument, "tier.maxParticles must be in [1, kMaxParticlesHardCap]");
                }
            } else if (key == StringView("spawnRateScale")) {
                if (seen & kRateScale) return r.Fail(ErrorCode::DuplicateKey, "duplicate tier.spawnRateScale");
                seen |= kRateScale;
                if (!r.ReadFloat(ov.spawnRateScale) || ov.spawnRateScale < 0.0f || ov.spawnRateScale > 1.0f) {
                    return r.Fail(ErrorCode::InvalidArgument, "tier.spawnRateScale must be in [0, 1]");
                }
                ov.hasSpawnRateScale = true;
            } else if (key == StringView("burstCountScale")) {
                if (seen & kBurstScale) return r.Fail(ErrorCode::DuplicateKey, "duplicate tier.burstCountScale");
                seen |= kBurstScale;
                if (!r.ReadFloat(ov.burstCountScale) || ov.burstCountScale < 0.0f || ov.burstCountScale > 1.0f) {
                    return r.Fail(ErrorCode::InvalidArgument, "tier.burstCountScale must be in [0, 1]");
                }
                ov.hasBurstCountScale = true;
            } else if (key == StringView("ribbonEnabled")) {
                if (seen & kRibbon) return r.Fail(ErrorCode::DuplicateKey, "duplicate tier.ribbonEnabled");
                seen |= kRibbon;
                if (!r.ReadBool(ov.ribbonEnabled)) return false;
                ov.hasRibbonOverride = true;
            } else {
                return r.Fail(ErrorCode::InvalidArgument, "unknown field in qualityTier override");
            }
            if (!r.ConsumeChar(',')) break;
        }
    }
    if (!r.EndObject()) return false;
    out = ov;
    return true;
}

void ApplyQualityTier(EmitterDesc& desc, const FixedArray<VfxTierOverride, static_cast<size_t>(VfxQualityTier::Count)>& overrides,
                      const VfxLoadOptions& options) noexcept {
    const uint32_t tierIdx = static_cast<uint32_t>(options.tier);
    const VfxTierOverride& ov = overrides[tierIdx];

    float defaultMaxScale = 1.0f;
    float defaultRateScale = 1.0f;
    float defaultBurstScale = 1.0f;
    bool defaultDisableRibbon = false;
    switch (options.tier) {
        case VfxQualityTier::High:
            break;
        case VfxQualityTier::Medium:
            defaultMaxScale = 0.5f;
            defaultRateScale = 0.75f;
            defaultBurstScale = 0.75f;
            break;
        case VfxQualityTier::Low:
            defaultMaxScale = 0.25f;
            defaultRateScale = 0.5f;
            defaultBurstScale = 0.5f;
            defaultDisableRibbon = true;
            break;
        case VfxQualityTier::Minimal:
            defaultMaxScale = 0.125f;
            defaultRateScale = 0.25f;
            defaultBurstScale = 0.25f;
            defaultDisableRibbon = true;
            break;
        case VfxQualityTier::Count:
            break;
    }

    uint32_t effectiveMax = desc.simulation.maxParticles;
    float rateScale = defaultRateScale;
    float burstScale = defaultBurstScale;
    if (ov.configured) {
        if (ov.maxParticles > 0u) {
            effectiveMax = ov.maxParticles;
        } else {
            const uint32_t scaled = static_cast<uint32_t>(static_cast<float>(effectiveMax) * defaultMaxScale);
            effectiveMax = scaled > 0u ? scaled : 1u;
        }
        if (ov.hasSpawnRateScale) {
            rateScale = ov.spawnRateScale;
        }
        if (ov.hasBurstCountScale) {
            burstScale = ov.burstCountScale;
        }
        if (ov.hasRibbonOverride) {
            if (!ov.ribbonEnabled) {
                desc.ribbon.enabled = false;
            }
        } else if (defaultDisableRibbon) {
            desc.ribbon.enabled = false;
        }
    } else if (options.tier != VfxQualityTier::High) {
        const uint32_t scaled = static_cast<uint32_t>(static_cast<float>(effectiveMax) * defaultMaxScale);
        effectiveMax = scaled > 0u ? scaled : 1u;
        if (defaultDisableRibbon) {
            desc.ribbon.enabled = false;
        }
    }

    if (options.maxParticleBudgetCap > 0u && effectiveMax > options.maxParticleBudgetCap) {
        effectiveMax = options.maxParticleBudgetCap;
    }
    if (effectiveMax == 0u) {
        effectiveMax = 1u;
    }
    desc.simulation.maxParticles = effectiveMax;
    desc.spawnRate *= rateScale;

    if (burstScale < 1.0f) {
        uint32_t writeIdx = 0u;
        for (uint32_t i = 0u; i < desc.burstCount; ++i) {
            BurstEntry b = desc.bursts[i];
            if (burstScale <= 0.0f) {
                continue;
            }
            const uint32_t scaledCount = static_cast<uint32_t>(static_cast<float>(b.count) * burstScale);
            b.count = scaledCount > 0u ? scaledCount : 1u;
            desc.bursts[writeIdx++] = b;
        }
        desc.burstCount = writeIdx;
    }
}

[[nodiscard]] uint64_t ComputeLoadedEmitterDataHash(const LoadedEmitterAsset& asset) noexcept {
    uint64_t h = kFnvOffsetBasis64;
    MixStr(h, asset.name.View());
    MixU64(h, asset.compiled.compiledHash);
    MixU8(h, static_cast<uint8_t>(asset.appliedTier));
    MixU32(h, asset.authoredMaxParticles);
    MixU32(h, asset.outputKeyCount);
    for (uint32_t i = 0u; i < asset.outputKeyCount; ++i) {
        const VfxOutputResourceKeys& rk = asset.outputKeys[i];
        MixStr(h, rk.materialKey.View());
        MixStr(h, rk.textureKey.View());
        MixStr(h, rk.samplerKey.View());
        MixStr(h, rk.pipelineKey.View());
        MixU8(h, rk.blendMode);
    }
    return h;
}

bool ParseEmitterBody(JsonReader& r, bool allowSchema, const VfxLoadOptions& options,
                      LoadedEmitterAsset& outAsset) noexcept {
    outAsset = LoadedEmitterAsset{};
    if (!r.BeginObject()) return false;

    VfxKey& name = outAsset.name;
    EmitterDesc& desc = outAsset.compiled.desc;
    auto& tiers = outAsset.tierOverrides;
    auto& outputKeys = outAsset.outputKeys;
    uint32_t& outputKeyCount = outAsset.outputKeyCount;

    VfxOutputResourceKeys shorthandKeys{};
    bool hasShorthandMat = false;
    bool hasShorthandTex = false;
    bool hasShorthandBlend = false;
    bool hasExplicitAttributes = false;
    bool hasRotationConfig = false;
    bool hasSubUvConfig = false;
    bool hasCustom0Config = false;

    uint64_t seen = 0u;
    constexpr uint64_t kSchema = UINT64_C(1) << 0;
    constexpr uint64_t kName = UINT64_C(1) << 1;
    constexpr uint64_t kEmitterId = UINT64_C(1) << 2;
    constexpr uint64_t kMaxParticles = UINT64_C(1) << 3;
    constexpr uint64_t kLocalSpace = UINT64_C(1) << 4;
    constexpr uint64_t kSimMode = UINT64_C(1) << 5;
    constexpr uint64_t kDimMode = UINT64_C(1) << 6;
    constexpr uint64_t kSeed = UINT64_C(1) << 7;
    constexpr uint64_t kStreamId = UINT64_C(1) << 8;
    constexpr uint64_t kAttributes = UINT64_C(1) << 9;
    constexpr uint64_t kSpawnRate = UINT64_C(1) << 10;
    constexpr uint64_t kBursts = UINT64_C(1) << 11;
    constexpr uint64_t kLifeMin = UINT64_C(1) << 12;
    constexpr uint64_t kLifeMax = UINT64_C(1) << 13;
    constexpr uint64_t kInitShape = UINT64_C(1) << 14;
    constexpr uint64_t kVelMin = UINT64_C(1) << 15;
    constexpr uint64_t kVelMax = UINT64_C(1) << 16;
    constexpr uint64_t kRadMin = UINT64_C(1) << 17;
    constexpr uint64_t kRadMax = UINT64_C(1) << 18;
    constexpr uint64_t kSizeMin = UINT64_C(1) << 19;
    constexpr uint64_t kSizeMax = UINT64_C(1) << 20;
    constexpr uint64_t kInitColor = UINT64_C(1) << 21;
    constexpr uint64_t kRotMin = UINT64_C(1) << 22;
    constexpr uint64_t kRotMax = UINT64_C(1) << 23;
    constexpr uint64_t kAngVel = UINT64_C(1) << 24;
    constexpr uint64_t kDefaultZ = UINT64_C(1) << 25;
    constexpr uint64_t kCustom0 = UINT64_C(1) << 26;
    constexpr uint64_t kGravity = UINT64_C(1) << 27;
    constexpr uint64_t kDrag = UINT64_C(1) << 28;
    constexpr uint64_t kSizeOverLife = UINT64_C(1) << 29;
    constexpr uint64_t kColorOverLife = UINT64_C(1) << 30;
    constexpr uint64_t kSubUv = UINT64_C(1) << 31;
    constexpr uint64_t kRibbon = UINT64_C(1) << 32;
    constexpr uint64_t kOutputs = UINT64_C(1) << 33;
    constexpr uint64_t kMaterialKey = UINT64_C(1) << 34;
    constexpr uint64_t kTextureKey = UINT64_C(1) << 35;
    constexpr uint64_t kBlendMode = UINT64_C(1) << 36;
    constexpr uint64_t kQualityTiers = UINT64_C(1) << 37;
    constexpr uint64_t kDeathSubEmitterKey = UINT64_C(1) << 38;
    constexpr uint64_t kAlphaOverLife = UINT64_C(1) << 39;
    constexpr uint64_t kSizeCurveMode = UINT64_C(1) << 40;
    constexpr uint64_t kColorCurveMode = UINT64_C(1) << 41;
    constexpr uint64_t kAlphaCurveMode = UINT64_C(1) << 42;
    constexpr uint64_t kStretch = UINT64_C(1) << 43;

    if (r.Peek() != '}') {
        for (;;) {
            char keyBuf[32]{};
            size_t keyLen = 0u;
            if (!r.ReadString(keyBuf, sizeof(keyBuf), keyLen) || !r.ExpectColon()) return false;
            const StringView key(keyBuf, keyLen);

            if (allowSchema && key == StringView("schema")) {
                r.SetFieldPath(StringView("/schema"));
                if (seen & kSchema) return r.Fail(ErrorCode::DuplicateKey, "duplicate schema");
                seen |= kSchema;
                uint32_t schema = 0u;
                if (!r.ReadU32(schema)) return false;
                if (schema != 1u) {
                    return r.FailWithReason(ErrorCode::VersionMismatch, VfxLoadDiagReason::UnsupportedSchema,
                                            "unsupported VFX schema version (use NEF1 compiler for schema 2)");
                }
            } else if (key == StringView("name")) {
                r.SetEmitterFieldPath("/name");
                if (seen & kName) return r.Fail(ErrorCode::DuplicateKey, "duplicate emitter.name");
                seen |= kName;
                if (!r.ReadKey(name)) return false;
            } else if (key == StringView("emitterId")) {
                r.SetEmitterFieldPath("/emitterId");
                if (seen & kEmitterId) return r.Fail(ErrorCode::DuplicateKey, "duplicate emitterId");
                seen |= kEmitterId;
                if (!r.ReadU64(desc.emitterId) || desc.emitterId == 0u) {
                    return r.Fail(ErrorCode::InvalidArgument, "emitterId must be > 0");
                }
                r.SetEmitterId(desc.emitterId);
            } else if (key == StringView("maxParticles")) {
                r.SetEmitterFieldPath("/maxParticles");
                if (seen & kMaxParticles) return r.Fail(ErrorCode::DuplicateKey, "duplicate maxParticles");
                seen |= kMaxParticles;
                if (!r.ReadU32(desc.simulation.maxParticles) || desc.simulation.maxParticles == 0u ||
                    desc.simulation.maxParticles > kMaxParticlesHardCap) {
                    return r.Fail(ErrorCode::InvalidArgument, "maxParticles must be in [1, kMaxParticlesHardCap]");
                }
            } else if (key == StringView("localSpace")) {
                if (seen & kLocalSpace) return r.Fail(ErrorCode::DuplicateKey, "duplicate localSpace");
                seen |= kLocalSpace;
                if (!r.ReadBool(desc.simulation.localSpace)) return false;
            } else if (key == StringView("simMode")) {
                if (seen & kSimMode) return r.Fail(ErrorCode::DuplicateKey, "duplicate simMode");
                seen |= kSimMode;
                char buf[32]{};
                size_t len = 0u;
                if (!r.ReadString(buf, sizeof(buf), len) ||
                    !ParseSimMode(StringView(buf, len), desc.simulation.simMode)) {
                    return r.Fail(ErrorCode::InvalidArgument, "unknown simMode");
                }
            } else if (key == StringView("dimensionMode")) {
                if (seen & kDimMode) return r.Fail(ErrorCode::DuplicateKey, "duplicate dimensionMode");
                seen |= kDimMode;
                uint32_t dim = 0u;
                if (!r.ReadU32(dim) || dim != 2u) {
                    return r.Fail(ErrorCode::InvalidArgument, "dimensionMode must be 2");
                }
                desc.simulation.dimensionMode = 2u;
            } else if (key == StringView("seed")) {
                if (seen & kSeed) return r.Fail(ErrorCode::DuplicateKey, "duplicate seed");
                seen |= kSeed;
                if (!r.ReadU64(desc.simulation.seed)) return false;
            } else if (key == StringView("streamId")) {
                if (seen & kStreamId) return r.Fail(ErrorCode::DuplicateKey, "duplicate streamId");
                seen |= kStreamId;
                if (!r.ReadU64(desc.simulation.streamId)) return false;
            } else if (key == StringView("attributes")) {
                if (seen & kAttributes) return r.Fail(ErrorCode::DuplicateKey, "duplicate attributes");
                seen |= kAttributes;
                hasExplicitAttributes = true;
                desc.attributeMask = 0u;
                if (!r.BeginArray()) return false;
                if (r.Peek() != ']') {
                    for (;;) {
                        char attrBuf[32]{};
                        size_t attrLen = 0u;
                        uint32_t bit = 0u;
                        if (!r.ReadString(attrBuf, sizeof(attrBuf), attrLen) ||
                            !ParseAttrBit(StringView(attrBuf, attrLen), bit)) {
                            return r.Fail(ErrorCode::InvalidArgument, "unknown particle attribute name");
                        }
                        if ((desc.attributeMask & bit) != 0u) {
                            return r.Fail(ErrorCode::DuplicateKey, "duplicate particle attribute");
                        }
                        desc.attributeMask |= bit;
                        if (!r.ConsumeChar(',')) break;
                    }
                }
                if (!r.EndArray()) return false;
            } else if (key == StringView("spawnRate")) {
                if (seen & kSpawnRate) return r.Fail(ErrorCode::DuplicateKey, "duplicate spawnRate");
                seen |= kSpawnRate;
                if (!r.ReadFloat(desc.spawnRate)) return false;
            } else if (key == StringView("bursts")) {
                if (seen & kBursts) return r.Fail(ErrorCode::DuplicateKey, "duplicate bursts");
                seen |= kBursts;
                if (!r.BeginArray()) return false;
                if (r.Peek() != ']') {
                    for (;;) {
                        if (desc.burstCount >= kMaxBurstsPerEmitter) {
                            return r.Fail(ErrorCode::OutOfCapacity, "burst count exceeds kMaxBurstsPerEmitter");
                        }
                        if (!ParseBurstObject(r, desc.bursts[desc.burstCount])) return false;
                        ++desc.burstCount;
                        if (!r.ConsumeChar(',')) break;
                    }
                }
                if (!r.EndArray()) return false;
            } else if (key == StringView("lifetimeMin")) {
                if (seen & kLifeMin) return r.Fail(ErrorCode::DuplicateKey, "duplicate lifetimeMin");
                seen |= kLifeMin;
                if (!r.ReadFloat(desc.lifetimeMin)) return false;
            } else if (key == StringView("lifetimeMax")) {
                if (seen & kLifeMax) return r.Fail(ErrorCode::DuplicateKey, "duplicate lifetimeMax");
                seen |= kLifeMax;
                if (!r.ReadFloat(desc.lifetimeMax)) return false;
            } else if (key == StringView("initShape")) {
                if (seen & kInitShape) return r.Fail(ErrorCode::DuplicateKey, "duplicate initShape");
                seen |= kInitShape;
                if (!ParseInitShapeObject(r, desc.initShape)) return false;
            } else if (key == StringView("velocityMin")) {
                if (seen & kVelMin) return r.Fail(ErrorCode::DuplicateKey, "duplicate velocityMin");
                seen |= kVelMin;
                if (!r.ReadVec2OrVec3(desc.velocityMin)) return false;
            } else if (key == StringView("velocityMax")) {
                if (seen & kVelMax) return r.Fail(ErrorCode::DuplicateKey, "duplicate velocityMax");
                seen |= kVelMax;
                if (!r.ReadVec2OrVec3(desc.velocityMax)) return false;
            } else if (key == StringView("radialSpeedMin")) {
                if (seen & kRadMin) return r.Fail(ErrorCode::DuplicateKey, "duplicate radialSpeedMin");
                seen |= kRadMin;
                if (!r.ReadFloat(desc.radialSpeedMin)) return false;
            } else if (key == StringView("radialSpeedMax")) {
                if (seen & kRadMax) return r.Fail(ErrorCode::DuplicateKey, "duplicate radialSpeedMax");
                seen |= kRadMax;
                if (!r.ReadFloat(desc.radialSpeedMax)) return false;
            } else if (key == StringView("initialSizeMin")) {
                if (seen & kSizeMin) return r.Fail(ErrorCode::DuplicateKey, "duplicate initialSizeMin");
                seen |= kSizeMin;
                if (!r.ReadVec2(desc.initialSizeMin)) return false;
            } else if (key == StringView("initialSizeMax")) {
                if (seen & kSizeMax) return r.Fail(ErrorCode::DuplicateKey, "duplicate initialSizeMax");
                seen |= kSizeMax;
                if (!r.ReadVec2(desc.initialSizeMax)) return false;
            } else if (key == StringView("initialColor")) {
                if (seen & kInitColor) return r.Fail(ErrorCode::DuplicateKey, "duplicate initialColor");
                seen |= kInitColor;
                if (!r.ReadColorRGBA(desc.initialColorRGBA)) return false;
            } else if (key == StringView("initialRotationMin")) {
                if (seen & kRotMin) return r.Fail(ErrorCode::DuplicateKey, "duplicate initialRotationMin");
                seen |= kRotMin;
                hasRotationConfig = true;
                if (!r.ReadFloat(desc.initialRotationMin)) return false;
            } else if (key == StringView("initialRotationMax")) {
                if (seen & kRotMax) return r.Fail(ErrorCode::DuplicateKey, "duplicate initialRotationMax");
                seen |= kRotMax;
                hasRotationConfig = true;
                if (!r.ReadFloat(desc.initialRotationMax)) return false;
            } else if (key == StringView("angularVelocity")) {
                if (seen & kAngVel) return r.Fail(ErrorCode::DuplicateKey, "duplicate angularVelocity");
                seen |= kAngVel;
                hasRotationConfig = true;
                if (!r.ReadFloat(desc.angularVelocity)) return false;
            } else if (key == StringView("defaultZDepth")) {
                if (seen & kDefaultZ) return r.Fail(ErrorCode::DuplicateKey, "duplicate defaultZDepth");
                seen |= kDefaultZ;
                if (!r.ReadFloat(desc.defaultZDepth)) return false;
            } else if (key == StringView("initialCustom0")) {
                if (seen & kCustom0) return r.Fail(ErrorCode::DuplicateKey, "duplicate initialCustom0");
                seen |= kCustom0;
                hasCustom0Config = true;
                if (!r.ReadVec4(desc.initialCustom0)) return false;
            } else if (key == StringView("gravity")) {
                if (seen & kGravity) return r.Fail(ErrorCode::DuplicateKey, "duplicate gravity");
                seen |= kGravity;
                if (!r.ReadVec2OrVec3(desc.gravity)) return false;
            } else if (key == StringView("drag")) {
                if (seen & kDrag) return r.Fail(ErrorCode::DuplicateKey, "duplicate drag");
                seen |= kDrag;
                if (!r.ReadFloat(desc.drag)) return false;
            } else if (key == StringView("sizeOverLife")) {
                r.SetEmitterFieldPath("/sizeOverLife");
                if (seen & kSizeOverLife) return r.Fail(ErrorCode::DuplicateKey, "duplicate sizeOverLife");
                seen |= kSizeOverLife;
                if (!r.BeginArray()) return false;
                double prevRawT = 0.0;
                float prevFloatT = 0.0f;
                if (r.Peek() != ']') {
                    for (;;) {
                        if (desc.sizeOverLife.keyCount >= kMaxCurveKeys) {
                            return r.Fail(ErrorCode::OutOfCapacity, "sizeOverLife keyCount exceeds kMaxCurveKeys");
                        }
                        const uint32_t kIdx = desc.sizeOverLife.keyCount;
                        const uint32_t keyPos = r.Pos();
                        double curRawT = 0.0;
                        if (!ParseSizeKeyObject(r, desc.sizeOverLife.keys[kIdx], curRawT)) return false;
                        if (!ValidateCurveKeyMonotonicity(r, "sizeOverLife", kIdx, prevRawT, prevFloatT, curRawT,
                                                          desc.sizeOverLife.keys[kIdx].t, keyPos)) {
                            return false;
                        }
                        prevRawT = curRawT;
                        prevFloatT = desc.sizeOverLife.keys[kIdx].t;
                        ++desc.sizeOverLife.keyCount;
                        if (!r.ConsumeChar(',')) break;
                    }
                }
                if (!r.EndArray()) return false;
            } else if (key == StringView("colorOverLife")) {
                r.SetEmitterFieldPath("/colorOverLife");
                if (seen & kColorOverLife) return r.Fail(ErrorCode::DuplicateKey, "duplicate colorOverLife");
                seen |= kColorOverLife;
                if (!r.BeginArray()) return false;
                double prevRawT = 0.0;
                float prevFloatT = 0.0f;
                if (r.Peek() != ']') {
                    for (;;) {
                        if (desc.colorOverLife.keyCount >= kMaxCurveKeys) {
                            return r.Fail(ErrorCode::OutOfCapacity, "colorOverLife keyCount exceeds kMaxCurveKeys");
                        }
                        const uint32_t kIdx = desc.colorOverLife.keyCount;
                        const uint32_t keyPos = r.Pos();
                        double curRawT = 0.0;
                        if (!ParseColorKeyObject(r, desc.colorOverLife.keys[kIdx], curRawT)) return false;
                        if (!ValidateCurveKeyMonotonicity(r, "colorOverLife", kIdx, prevRawT, prevFloatT, curRawT,
                                                          desc.colorOverLife.keys[kIdx].t, keyPos)) {
                            return false;
                        }
                        prevRawT = curRawT;
                        prevFloatT = desc.colorOverLife.keys[kIdx].t;
                        ++desc.colorOverLife.keyCount;
                        if (!r.ConsumeChar(',')) break;
                    }
                }
                if (!r.EndArray()) return false;
            } else if (key == StringView("subUv") || key == StringView("flipbook")) {
                const char* objKey = (key == StringView("flipbook")) ? "flipbook" : "subUv";
                r.SetEmitterFieldPath(key == StringView("flipbook") ? "/flipbook" : "/subUv");
                if (seen & kSubUv) return r.Fail(ErrorCode::DuplicateKey, "duplicate subUv/flipbook");
                seen |= kSubUv;
                hasSubUvConfig = true;
                if (!ParseSubUvObject(r, objKey, desc.subUv)) return false;
            } else if (key == StringView("stretch") || key == StringView("stretchedBillboard")) {
                const char* objKey = (key == StringView("stretch")) ? "stretch" : "stretchedBillboard";
                r.SetEmitterFieldPath(key == StringView("stretch") ? "/stretch" : "/stretchedBillboard");
                if (seen & kStretch) return r.Fail(ErrorCode::DuplicateKey, "duplicate stretch/stretchedBillboard");
                seen |= kStretch;
                if (!ParseStretchObject(r, objKey)) return false;
            } else if (key == StringView("ribbon")) {
                r.SetEmitterFieldPath("/ribbon");
                if (seen & kRibbon) return r.Fail(ErrorCode::DuplicateKey, "duplicate ribbon");
                seen |= kRibbon;
                if (!ParseRibbonObject(r, desc.ribbon)) return false;
            } else if (key == StringView("outputs")) {
                r.SetEmitterFieldPath("/outputs");
                if (seen & kOutputs) return r.Fail(ErrorCode::DuplicateKey, "duplicate outputs");
                seen |= kOutputs;
                if (!r.BeginArray()) return false;
                if (r.Peek() != ']') {
                    for (;;) {
                        if (desc.outputCount >= kMaxOutputsPerEmitter) {
                            return r.Fail(ErrorCode::OutOfCapacity, "outputCount exceeds kMaxOutputsPerEmitter");
                        }
                        if (!ParseOutputObject(r, desc.outputCount, desc.outputs[desc.outputCount],
                                               outputKeys[outputKeyCount], options)) {
                            return false;
                        }
                        ++desc.outputCount;
                        ++outputKeyCount;
                        if (!r.ConsumeChar(',')) break;
                    }
                }
                if (!r.EndArray()) return false;
            } else if (key == StringView("materialKey")) {
                if (seen & kMaterialKey) return r.Fail(ErrorCode::DuplicateKey, "duplicate materialKey");
                seen |= kMaterialKey;
                hasShorthandMat = true;
                if (!r.ReadKey(shorthandKeys.materialKey)) return false;
            } else if (key == StringView("textureKey")) {
                if (seen & kTextureKey) return r.Fail(ErrorCode::DuplicateKey, "duplicate textureKey");
                seen |= kTextureKey;
                hasShorthandTex = true;
                if (!r.ReadKey(shorthandKeys.textureKey)) return false;
            } else if (key == StringView("blendMode")) {
                if (seen & kBlendMode) return r.Fail(ErrorCode::DuplicateKey, "duplicate blendMode");
                seen |= kBlendMode;
                hasShorthandBlend = true;
                char buf[32]{};
                size_t len = 0u;
                if (!r.ReadString(buf, sizeof(buf), len) ||
                    !ParseBlendModeName(StringView(buf, len), shorthandKeys.blendMode)) {
                    return r.Fail(ErrorCode::InvalidArgument, "unknown blendMode");
                }
            } else if (key == StringView("qualityTiers")) {
                if (seen & kQualityTiers) return r.Fail(ErrorCode::DuplicateKey, "duplicate qualityTiers");
                seen |= kQualityTiers;
                if (!r.BeginObject()) return false;
                uint32_t seenTiers = 0u;
                if (r.Peek() != '}') {
                    for (;;) {
                        char tierBuf[32]{};
                        size_t tierLen = 0u;
                        if (!r.ReadString(tierBuf, sizeof(tierBuf), tierLen) || !r.ExpectColon()) return false;
                        VfxQualityTier tier = VfxQualityTier::High;
                        if (!ParseQualityTierName(StringView(tierBuf, tierLen), tier)) {
                            return r.Fail(ErrorCode::InvalidArgument, "unknown qualityTier name");
                        }
                        const uint32_t tIdx = static_cast<uint32_t>(tier);
                        if ((seenTiers & (1u << tIdx)) != 0u) {
                            return r.Fail(ErrorCode::DuplicateKey, "duplicate qualityTier entry");
                        }
                        seenTiers |= (1u << tIdx);
                        if (!ParseTierOverrideObject(r, tiers[tIdx])) return false;
                        if (!r.ConsumeChar(',')) break;
                    }
                }
                if (!r.EndObject()) return false;
            } else if (key == StringView("deathSubEmitterKey")) {
                if (seen & kDeathSubEmitterKey) {
                    return r.Fail(ErrorCode::DuplicateKey, "duplicate deathSubEmitterKey");
                }
                seen |= kDeathSubEmitterKey;
                if (!r.ReadU64(desc.deathSubEmitterKey) || desc.deathSubEmitterKey == 0u) {
                    return r.Fail(ErrorCode::InvalidArgument, "deathSubEmitterKey must be > 0");
                }
            } else if (key == StringView("alphaOverLife")) {
                r.SetEmitterFieldPath("/alphaOverLife");
                if (seen & kAlphaOverLife) return r.Fail(ErrorCode::DuplicateKey, "duplicate alphaOverLife");
                seen |= kAlphaOverLife;
                if (!r.BeginArray()) return false;
                double prevRawT = 0.0;
                float prevFloatT = 0.0f;
                if (r.Peek() != ']') {
                    for (;;) {
                        if (desc.alphaOverLife.keyCount >= kMaxCurveKeys) {
                            return r.Fail(ErrorCode::OutOfCapacity, "alphaOverLife keyCount exceeds kMaxCurveKeys");
                        }
                        const uint32_t kIdx = desc.alphaOverLife.keyCount;
                        const uint32_t keyPos = r.Pos();
                        double curRawT = 0.0;
                        if (!ParseAlphaKeyObject(r, desc.alphaOverLife.keys[kIdx], curRawT)) return false;
                        if (!ValidateCurveKeyMonotonicity(r, "alphaOverLife", kIdx, prevRawT, prevFloatT, curRawT,
                                                          desc.alphaOverLife.keys[kIdx].t, keyPos)) {
                            return false;
                        }
                        if (desc.alphaOverLife.keys[kIdx].alpha < 0.0f || desc.alphaOverLife.keys[kIdx].alpha > 1.0f) {
                            r.SetEmitterIndexedFieldPath("alphaOverLife", kIdx, "/alpha");
                            return r.FailWithReason(ErrorCode::InvalidArgument,
                                                    VfxLoadDiagReason::InvalidCurveOrGradient,
                                                    "alphaOverLife alpha must be in [0, 1]", keyPos);
                        }
                        prevRawT = curRawT;
                        prevFloatT = desc.alphaOverLife.keys[kIdx].t;
                        ++desc.alphaOverLife.keyCount;
                        if (!r.ConsumeChar(',')) break;
                    }
                }
                if (!r.EndArray()) return false;
            } else if (key == StringView("sizeCurveMode")) {
                if (seen & kSizeCurveMode) return r.Fail(ErrorCode::DuplicateKey, "duplicate sizeCurveMode");
                seen |= kSizeCurveMode;
                char buf[32]{};
                size_t len = 0u;
                if (!r.ReadString(buf, sizeof(buf), len) ||
                    !ParseCurveInterpMode(StringView(buf, len), desc.sizeOverLife.interpMode)) {
                    return r.Fail(ErrorCode::InvalidArgument, "unknown sizeCurveMode");
                }
            } else if (key == StringView("colorCurveMode")) {
                if (seen & kColorCurveMode) return r.Fail(ErrorCode::DuplicateKey, "duplicate colorCurveMode");
                seen |= kColorCurveMode;
                char buf[32]{};
                size_t len = 0u;
                if (!r.ReadString(buf, sizeof(buf), len) ||
                    !ParseCurveInterpMode(StringView(buf, len), desc.colorOverLife.interpMode)) {
                    return r.Fail(ErrorCode::InvalidArgument, "unknown colorCurveMode");
                }
            } else if (key == StringView("alphaCurveMode")) {
                if (seen & kAlphaCurveMode) return r.Fail(ErrorCode::DuplicateKey, "duplicate alphaCurveMode");
                seen |= kAlphaCurveMode;
                char buf[32]{};
                size_t len = 0u;
                if (!r.ReadString(buf, sizeof(buf), len) ||
                    !ParseCurveInterpMode(StringView(buf, len), desc.alphaOverLife.interpMode)) {
                    return r.Fail(ErrorCode::InvalidArgument, "unknown alphaCurveMode");
                }
            } else {
                return r.Fail(ErrorCode::InvalidArgument, "unknown field in emitter");
            }
            if (!r.ConsumeChar(',')) break;
        }
    }
    if (!r.EndObject()) return false;

    constexpr uint64_t kRequired = kName | kMaxParticles | kLifeMin | kLifeMax;
    if ((seen & kRequired) != kRequired) {
        return r.Fail(ErrorCode::InvalidArgument, "emitter missing required name/maxParticles/lifetimeMin/lifetimeMax");
    }
    if ((seen & kOutputs) && (hasShorthandMat || hasShorthandTex || hasShorthandBlend)) {
        return r.Fail(ErrorCode::InvalidArgument,
                      "specify either outputs[] or top-level materialKey/textureKey/blendMode, not both");
    }

    if (!(seen & kEmitterId)) {
        desc.emitterId = DeriveNonZeroKeyHash64(name.View());
        r.SetEmitterId(desc.emitterId);
    }
    if (!hasExplicitAttributes) {
        if (hasRotationConfig) desc.attributeMask |= Attr_Rotation;
        if (hasSubUvConfig) desc.attributeMask |= Attr_SubUV;
        if (hasCustom0Config) desc.attributeMask |= Attr_Custom0;
    }

    // Synthesize default outputs if shorthand material/texture/blendMode was specified.
    if (!(seen & kOutputs) && (hasShorthandMat || hasShorthandTex || hasShorthandBlend)) {
        OutputConfig quadOut{};
        quadOut.type = OutputType::CanvasQuad;
        quadOut.canvasTarget = CanvasTarget::WorldCanvas;
        quadOut.zDepth = desc.defaultZDepth;
        quadOut.isOpaque = IsOpaqueBlendMode(shorthandKeys.blendMode);
        if (quadOut.isOpaque) {
            quadOut.sortBackToFront = false;
        }
        if (options.builtinCanvas) quadOut.groupOrder = DefaultCanvasGroup(quadOut);
        ResolveOutputKeys(quadOut, shorthandKeys, options.resolver);
        desc.outputs[desc.outputCount++] = quadOut;
        outputKeys[outputKeyCount++] = shorthandKeys;

        if (desc.ribbon.enabled && desc.outputCount < kMaxOutputsPerEmitter) {
            OutputConfig trailOut = quadOut;
            trailOut.type = OutputType::CanvasTrail;
            trailOut.zDepth = desc.ribbon.zDepth;
            desc.outputs[desc.outputCount++] = trailOut;
            outputKeys[outputKeyCount++] = shorthandKeys;
        }
    }

    // Validate authored emitter BEFORE tier scaling so bad authored values never hide behind a disabled tier.
    {
        const Result<CompiledEmitter> authoredCheck = CompileEmitter(desc);
        if (authoredCheck.IsErr()) {
            const ErrorCode errCode = authoredCheck.GetError().code;
            outAsset = LoadedEmitterAsset{};
            r.SetEmitterFieldPath("");
            return r.FailWithReason(errCode, VfxLoadDiagReason::CompileValidationFailed, "emitter failed validation");
        }
    }

    const uint32_t authoredMaxParticles = desc.simulation.maxParticles;
    ApplyQualityTier(desc, tiers, options);

    if (options.builtinCanvas) {
        if (!EvaluateSimCapability({}, desc.simulation.simMode).supported) {
            r.SetEmitterFieldPath("/simMode");
            return r.FailWithReason(ErrorCode::UnsupportedPlatform, VfxLoadDiagReason::CapabilityUnsupported,
                                    "simMode requires an unavailable canvas simulator");
        }
        for (uint32_t i = 0u; i < desc.outputCount; ++i) {
            const auto& a = desc.outputs[i];
            if (a.canvasTarget != CanvasTarget::WorldCanvas) continue;
            for (uint32_t j = 0u; j < i; ++j) {
                const auto& b = desc.outputs[j];
                if (a.canvasTarget == b.canvasTarget && a.sortingLayer == b.sortingLayer &&
                    a.zIndex == b.zIndex && a.groupOrder == b.groupOrder &&
                    CanvasDrawOrder(a) != CanvasDrawOrder(b)) {
                    r.SetEmitterIndexedFieldPath("outputs", i, "/groupOrder");
                    return r.FailWithReason(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidBlendOrSortGroup,
                                            "conflicting canvas draw order in output group");
                }
            }
        }
    }

    {
        const Result<CompiledEmitter> compiled = CompileEmitter(desc);
        if (compiled.IsErr()) {
            const ErrorCode errCode = compiled.GetError().code;
            outAsset = LoadedEmitterAsset{};
            return r.Fail(errCode, "degraded emitter failed compilation");
        }
        outAsset.compiled = compiled.Value();
    }

    outAsset.appliedTier = options.tier;
    outAsset.authoredMaxParticles = authoredMaxParticles;
    outAsset.valid = true;
    outAsset.dataHash = ComputeLoadedEmitterDataHash(outAsset);
    return true;
}

} // namespace detail_vfx_loader

bool ParseBlendModeName(StringView name, uint8_t& outBlendMode) noexcept {
    if (name == StringView("alpha")) { outBlendMode = 0u; return true; }
    if (name == StringView("opaque")) { outBlendMode = 1u; return true; }
    if (name == StringView("additive")) { outBlendMode = 2u; return true; }
    if (name == StringView("premultiplied") || name == StringView("premultiplied_alpha")) {
        outBlendMode = 3u;
        return true;
    }
    if (name == StringView("multiply")) { outBlendMode = 4u; return true; }
    return false;
}

bool ParseQualityTierName(StringView name, VfxQualityTier& outTier) noexcept {
    if (name == StringView("high")) { outTier = VfxQualityTier::High; return true; }
    if (name == StringView("medium")) { outTier = VfxQualityTier::Medium; return true; }
    if (name == StringView("low")) { outTier = VfxQualityTier::Low; return true; }
    if (name == StringView("minimal")) { outTier = VfxQualityTier::Minimal; return true; }
    return false;
}

Result<LoadedEmitterAsset> LoadEmitterFromJson(StringView json, const VfxLoadOptions& options) noexcept {
    if (options.diagnostic != nullptr) {
        options.diagnostic->Reset();
    }
    if (static_cast<uint8_t>(options.tier) >= static_cast<uint8_t>(VfxQualityTier::Count)) {
        if (options.diagnostic != nullptr) {
            options.diagnostic->code = ErrorCode::InvalidArgument;
            options.diagnostic->reason = VfxLoadDiagReason::InvalidRangeOrValue;
            options.diagnostic->SetFieldPath(StringView("/qualityTier"));
            options.diagnostic->SetMessage(StringView("invalid VfxQualityTier"));
        }
        return Result<LoadedEmitterAsset>::Failure(
            detail_vfx_loader::MakeErr(ErrorCode::InvalidArgument, "invalid VfxQualityTier"));
    }
    if (options.maxParticleBudgetCap > kMaxParticlesHardCap) {
        if (options.diagnostic != nullptr) {
            options.diagnostic->code = ErrorCode::InvalidArgument;
            options.diagnostic->reason = VfxLoadDiagReason::InvalidRangeOrValue;
            options.diagnostic->SetFieldPath(StringView("/maxParticleBudgetCap"));
            options.diagnostic->SetMessage(StringView("maxParticleBudgetCap exceeds kMaxParticlesHardCap"));
        }
        return Result<LoadedEmitterAsset>::Failure(
            detail_vfx_loader::MakeErr(ErrorCode::InvalidArgument, "maxParticleBudgetCap exceeds kMaxParticlesHardCap"));
    }
    detail_vfx_loader::JsonReader r(json, options.diagnostic);
    if (!r.ValidateInput(kMaxVfxJsonBytes)) {
        return Result<LoadedEmitterAsset>::Failure(r.GetError());
    }
    LoadedEmitterAsset asset{};
    if (!detail_vfx_loader::ParseEmitterBody(r, true, options, asset) || !r.ExpectEnd()) {
        return Result<LoadedEmitterAsset>::Failure(r.GetError());
    }
    return Result<LoadedEmitterAsset>::Success(asset);
}

Result<void> ReloadEmitterFromJson(LoadedEmitterAsset& target, StringView json, const VfxLoadOptions& options) noexcept {
    const Result<LoadedEmitterAsset> candidate = LoadEmitterFromJson(json, options);
    if (candidate.IsErr()) {
        return Result<void>::Failure(candidate.GetError());
    }
    target = candidate.Value();
    return Result<void>::Success();
}

Result<LoadedEffectAsset> LoadEffectFromJson(StringView json, AllocatorContext allocator,
                                             const VfxLoadOptions& options) noexcept {
    if (options.diagnostic != nullptr) {
        options.diagnostic->Reset();
    }
    auto failEffect = [&](ErrorCode code, VfxLoadDiagReason reason, const char* path, const char* msg,
                          uint32_t pos = 0u, uint32_t emIdx = UINT32_MAX, uint64_t emId = 0u) noexcept
        -> Result<LoadedEffectAsset> {
        if (options.diagnostic != nullptr) {
            options.diagnostic->Reset();
            options.diagnostic->code = code;
            options.diagnostic->reason = reason;
            options.diagnostic->emitterIndex = emIdx;
            options.diagnostic->emitterId = emId;
            options.diagnostic->byteOffset = pos;
            options.diagnostic->SetFieldPath(StringView(path));
            options.diagnostic->SetMessage(StringView(msg));
        }
        return Result<LoadedEffectAsset>::Failure(detail_vfx_loader::MakeErr(code, msg, pos));
    };

    if (!allocator.IsValid()) {
        return failEffect(ErrorCode::InvalidArgument, VfxLoadDiagReason::OutOfMemory, "/", "invalid allocator");
    }
    if (static_cast<uint8_t>(options.tier) >= static_cast<uint8_t>(VfxQualityTier::Count)) {
        return failEffect(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidRangeOrValue, "/qualityTier",
                          "invalid VfxQualityTier");
    }
    if (options.maxParticleBudgetCap > kMaxParticlesHardCap) {
        return failEffect(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidRangeOrValue, "/maxParticleBudgetCap",
                          "maxParticleBudgetCap exceeds kMaxParticlesHardCap");
    }

    detail_vfx_loader::JsonReader r(json, options.diagnostic);
    if (!r.ValidateInput(kMaxVfxJsonBytes) || !r.BeginObject()) {
        return Result<LoadedEffectAsset>::Failure(r.GetError());
    }

    VfxKey effectName{};
    uint64_t assetGuid = 0u;
    Array<EmitterDesc> emitterDescs(allocator);
    Array<VfxKey> emitterNames(allocator);
    Array<LoadedEmitterOutputKeys> emitterOutputKeys(allocator);
    uint64_t emitterDataHashMix = kFnvOffsetBasis64;

    uint32_t seen = 0u;
    constexpr uint32_t kSchema = 1u << 0;
    constexpr uint32_t kName = 1u << 1;
    constexpr uint32_t kGuid = 1u << 2;
    constexpr uint32_t kEmitters = 1u << 3;

    if (r.Peek() != '}') {
        for (;;) {
            char keyBuf[32]{};
            size_t keyLen = 0u;
            if (!r.ReadString(keyBuf, sizeof(keyBuf), keyLen) || !r.ExpectColon()) {
                return Result<LoadedEffectAsset>::Failure(r.GetError());
            }
            const StringView key(keyBuf, keyLen);
            if (key == StringView("schema")) {
                r.SetFieldPath(StringView("/schema"));
                if (seen & kSchema) {
                    return failEffect(ErrorCode::DuplicateKey, VfxLoadDiagReason::DuplicateKey, "/schema",
                                      "duplicate schema", r.Pos());
                }
                seen |= kSchema;
                uint32_t schema = 0u;
                if (!r.ReadU32(schema)) return Result<LoadedEffectAsset>::Failure(r.GetError());
                if (schema != 1u) {
                    return failEffect(ErrorCode::VersionMismatch, VfxLoadDiagReason::UnsupportedSchema, "/schema",
                                      "unsupported effect schema (use NEF1 compiler for schema 2)", r.Pos());
                }
            } else if (key == StringView("name")) {
                r.SetFieldPath(StringView("/name"));
                if (seen & kName) {
                    return failEffect(ErrorCode::DuplicateKey, VfxLoadDiagReason::DuplicateKey, "/name",
                                      "duplicate effect.name", r.Pos());
                }
                seen |= kName;
                if (!r.ReadKey(effectName)) return Result<LoadedEffectAsset>::Failure(r.GetError());
            } else if (key == StringView("assetGuid")) {
                r.SetFieldPath(StringView("/assetGuid"));
                if (seen & kGuid) {
                    return failEffect(ErrorCode::DuplicateKey, VfxLoadDiagReason::DuplicateKey, "/assetGuid",
                                      "duplicate assetGuid", r.Pos());
                }
                seen |= kGuid;
                if (!r.ReadU64(assetGuid) || assetGuid == 0u) {
                    return failEffect(ErrorCode::InvalidArgument, VfxLoadDiagReason::InvalidRangeOrValue, "/assetGuid",
                                      "assetGuid must be > 0", r.Pos());
                }
            } else if (key == StringView("emitters")) {
                r.SetFieldPath(StringView("/emitters"));
                if (seen & kEmitters) {
                    return failEffect(ErrorCode::DuplicateKey, VfxLoadDiagReason::DuplicateKey, "/emitters",
                                      "duplicate emitters", r.Pos());
                }
                seen |= kEmitters;
                if (!r.BeginArray()) return Result<LoadedEffectAsset>::Failure(r.GetError());
                if (r.Peek() != ']') {
                    for (;;) {
                        const uint32_t emIdx = static_cast<uint32_t>(emitterDescs.Size());
                        if (emIdx >= kMaxEmittersPerEffect) {
                            return failEffect(ErrorCode::OutOfCapacity, VfxLoadDiagReason::InvalidRangeOrValue,
                                              "/emitters", "emitter count exceeds kMaxEmittersPerEffect", r.Pos(),
                                              emIdx);
                        }
                        r.SetEmitterContext(emIdx, 0u);
                        LoadedEmitterAsset loadedEm{};
                        if (!detail_vfx_loader::ParseEmitterBody(r, false, options, loadedEm)) {
                            return Result<LoadedEffectAsset>::Failure(r.GetError());
                        }
                        for (size_t prev = 0u; prev < emitterNames.Size(); ++prev) {
                            if (emitterNames.Data()[prev] == loadedEm.name) {
                                char p[128]{};
                                snprintf(p, sizeof(p), "/emitters/%u/name", emIdx);
                                return failEffect(ErrorCode::DuplicateKey, VfxLoadDiagReason::DuplicateEmitterNameOrId,
                                                  p, "duplicate emitter name", r.Pos(), emIdx,
                                                  loadedEm.compiled.desc.emitterId);
                            }
                            if (emitterDescs.Data()[prev].emitterId == loadedEm.compiled.desc.emitterId) {
                                char p[128]{};
                                snprintf(p, sizeof(p), "/emitters/%u/emitterId", emIdx);
                                return failEffect(ErrorCode::DuplicateKey, VfxLoadDiagReason::DuplicateEmitterNameOrId,
                                                  p, "duplicate emitterId in effect", r.Pos(), emIdx,
                                                  loadedEm.compiled.desc.emitterId);
                            }
                        }
                        LoadedEmitterOutputKeys emOutKeys{};
                        emOutKeys.outputs = loadedEm.outputKeys;
                        emOutKeys.outputCount = loadedEm.outputKeyCount;
                        if (!detail_vfx_loader::GrowAndPush(emitterDescs, loadedEm.compiled.desc, kMaxEmittersPerEffect) ||
                            !detail_vfx_loader::GrowAndPush(emitterNames, loadedEm.name, kMaxEmittersPerEffect) ||
                            !detail_vfx_loader::GrowAndPush(emitterOutputKeys, emOutKeys, kMaxEmittersPerEffect)) {
                            return failEffect(ErrorCode::OutOfMemory, VfxLoadDiagReason::OutOfMemory, "/emitters",
                                              "effect emitter allocation failed", r.Pos(), emIdx,
                                              loadedEm.compiled.desc.emitterId);
                        }
                        detail_vfx_loader::MixU64(emitterDataHashMix, loadedEm.dataHash);
                        if (!r.ConsumeChar(',')) break;
                    }
                }
                r.SetEmitterContext(UINT32_MAX, 0u);
                if (!r.EndArray()) return Result<LoadedEffectAsset>::Failure(r.GetError());
            } else {
                return failEffect(ErrorCode::InvalidArgument, VfxLoadDiagReason::UnknownField, "/",
                                  "unknown field in effect", r.Pos());
            }
            if (!r.ConsumeChar(',')) break;
        }
    }
    if (!r.EndObject() || !r.ExpectEnd()) {
        return Result<LoadedEffectAsset>::Failure(r.GetError());
    }
    if ((seen & (kName | kEmitters)) != (kName | kEmitters) || emitterDescs.IsEmpty()) {
        return failEffect(ErrorCode::InvalidArgument, VfxLoadDiagReason::MissingRequiredField, "/",
                          "effect requires name and non-empty emitters");
    }

    // Validate internal deathSubEmitterKey cascades for cycles, self-references, and cascade depth <= 2.
    const uint32_t emCount = static_cast<uint32_t>(emitterDescs.Size());
    FixedArray<int16_t, kMaxEmittersPerEffect> nextChildIdx{};
    for (uint32_t i = 0u; i < emCount; ++i) {
        nextChildIdx[i] = -1;
        const uint64_t targetKey = emitterDescs.Data()[i].deathSubEmitterKey;
        if (targetKey == 0u) {
            continue;
        }
        if (targetKey == emitterDescs.Data()[i].emitterId) {
            char p[128]{};
            snprintf(p, sizeof(p), "/emitters/%u/deathSubEmitterKey", i);
            return failEffect(ErrorCode::InvalidArgument, VfxLoadDiagReason::CascadeCycleDetected, p,
                              "self-referencing deathSubEmitterKey", 0u, i, emitterDescs.Data()[i].emitterId);
        }
        for (uint32_t j = 0u; j < emCount; ++j) {
            if (emitterDescs.Data()[j].emitterId == targetKey) {
                nextChildIdx[i] = static_cast<int16_t>(j);
                break;
            }
        }
    }
    for (uint32_t i = 0u; i < emCount; ++i) {
        if (nextChildIdx[i] < 0) {
            continue;
        }
        FixedArray<bool, kMaxEmittersPerEffect> visited{};
        uint32_t cur = i;
        uint32_t depth = 0u;
        while (true) {
            if (visited[cur]) {
                char p[128]{};
                snprintf(p, sizeof(p), "/emitters/%u/deathSubEmitterKey", i);
                return failEffect(ErrorCode::InvalidArgument, VfxLoadDiagReason::CascadeCycleDetected, p,
                                  "cycle detected in deathSubEmitterKey cascade", 0u, i,
                                  emitterDescs.Data()[i].emitterId);
            }
            visited[cur] = true;
            if (nextChildIdx[cur] < 0) {
                break;
            }
            ++depth;
            if (depth > kMaxCascadeDepth) {
                char p[128]{};
                snprintf(p, sizeof(p), "/emitters/%u/deathSubEmitterKey", i);
                return failEffect(ErrorCode::OutOfCapacity, VfxLoadDiagReason::CascadeDepthExceeded, p,
                                  "deathSubEmitterKey cascade depth exceeds 2", 0u, i,
                                  emitterDescs.Data()[i].emitterId);
            }
            cur = static_cast<uint32_t>(nextChildIdx[cur]);
        }
    }

    if (!(seen & kGuid)) {
        assetGuid = detail_vfx_loader::DeriveNonZeroKeyHash64(effectName.View());
    }

    const EffectAssetDesc assetDesc{assetGuid, emitterDescs.AsSpan()};
    Result<CompiledEffectAsset> compiled = CompileEffectAsset(assetDesc, allocator);
    if (compiled.IsErr()) {
        return failEffect(compiled.GetError().code, VfxLoadDiagReason::CompileValidationFailed, "/",
                          "effect failed compilation", compiled.GetError().position);
    }

    uint64_t hash = kFnvOffsetBasis64;
    detail_vfx_loader::MixStr(hash, effectName.View());
    detail_vfx_loader::MixU64(hash, compiled.Value().CompiledHash());
    detail_vfx_loader::MixU8(hash, static_cast<uint8_t>(options.tier));
    detail_vfx_loader::MixU64(hash, emitterDataHashMix);

    LoadedEffectAsset out;
    out.m_name = effectName;
    out.m_appliedTier = options.tier;
    out.m_compiled = std::move(compiled.Value());
    out.m_emitterNames = std::move(emitterNames);
    out.m_emitterOutputKeys = std::move(emitterOutputKeys);
    out.m_dataHash = hash;
    out.m_valid = true;
    return Result<LoadedEffectAsset>::Success(std::move(out));
}

Result<void> ReloadEffectFromJson(LoadedEffectAsset& target, StringView json, AllocatorContext allocator,
                                  const VfxLoadOptions& options) noexcept {
    Result<LoadedEffectAsset> candidate = LoadEffectFromJson(json, allocator, options);
    if (candidate.IsErr()) {
        return Result<void>::Failure(candidate.GetError());
    }
    target = std::move(candidate.Value());
    return Result<void>::Success();
}

} // namespace nova::vfx
