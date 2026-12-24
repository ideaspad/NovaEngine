#include "nef1_compiler.hpp"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

#include "hash/hash.hpp"
#include "memory/ownership.hpp"

namespace nova::vfx {

namespace {

// ============================================================================
// Parsed Authoring AST (Zero-STL, Bounded Fixed Storage)
// ============================================================================

struct ParsedBurst {
    uint64_t timeNs = 0u;
    uint32_t count = 0u;
    uint32_t authoredOrder = 0u;
    uint32_t byteOffset = 0u;
};

struct ParsedDeathTrigger {
    bool present = false;
    uint32_t sourceEmitterId = 0u;
    uint32_t count = 0u;
    float inheritVelocity = 0.0f;
    uint32_t sourceByteOffset = 0u;
    uint32_t objByteOffset = 0u;
};

struct ParsedHistory {
    bool present = false;
    uint32_t capacity = 32u;
    bool keepTail = false;
    uint64_t lifetimeNs = 0u;
    float spacing = 1.0f;
    float width = 2.0f;
    uint32_t byteOffset = 0u;
};

struct ParsedOutput {
    uint8_t kind = 0u;
    int32_t localOrder = 0;
    uint64_t materialGuid = 0u;
    uint64_t textureGuid = 0u;
    uint32_t materialByteOffset = 0u;
    uint32_t textureByteOffset = 0u;
    uint32_t objByteOffset = 0u;
    ParsedHistory history{};
};

struct ParsedAlphaKeyMeta {
    double rawAge = 0.0;
    double rawMultiplier = 1.0;
    uint32_t byteOffset = 0u;
    bool hasQuantizationDrift = false;
};

struct ParsedFlipbook {
    bool present = false;
    uint32_t cols = 1u;
    uint32_t rows = 1u;
    uint32_t frameCount = 1u;
    uint32_t startFrame = 0u;
    float fps = 0.0f;
    bool loop = true;
    uint32_t byteOffset = 0u;
};

struct ParsedStretch {
    bool present = false;
    bool enabled = true;
    float lengthScale = 1.0f;
    float speedScale = 0.0f;
    float maxStretch = 1.0f;
    uint32_t byteOffset = 0u;
};

struct ParsedEmitter {
    uint32_t sourceIndex = 0u;
    uint32_t objByteOffset = 0u;
    uint32_t lifetimeByteOffset = 0u;
    uint32_t emitterId = 0u;
    uint8_t space = 0u;
    uint32_t maxParticles = 0u;
    uint64_t lifetimeNs = 0u;
    float sizeX = 8.0f;
    float sizeY = 8.0f;
    float velX = 0.0f;
    float velY = 0.0f;
    float angularVelocity = 0.0f;
    float speedLimit = 0.0f;
    bool hasSpeedLimit = false;
    uint32_t speedLimitByteOffset = 0u;
    ParsedFlipbook flipbook{};
    ParsedStretch stretch{};
    FixedArray<ParsedBurst, kNef1MaxBurstsPerNode> bursts{};
    uint32_t burstCount = 0u;
    ParsedDeathTrigger onDeath{};
    FixedArray<Nef1AlphaKeyRow, kNef1MaxCurveKeys> alphaKeys{};
    FixedArray<ParsedAlphaKeyMeta, kNef1MaxCurveKeys> alphaKeyMeta{};
    uint32_t alphaKeyCount = 0u;
    FixedArray<ParsedOutput, kNef1MaxOutputsPerNode> outputs{};
    uint32_t outputCount = 0u;
};

struct ParsedEffectDoc {
    uint16_t schema = 0u;
    uint64_t assetGuid = 0u;
    uint8_t clock = 0u;
    uint16_t stepHz = 0u;
    uint64_t seed = 0u;
    uint8_t mode = 0u;
    uint8_t recovery = 0u;
    FixedArray<ParsedEmitter, kNef1MaxNodes> emitters{};
    uint32_t emitterCount = 0u;
};

// ============================================================================
// Strict Zero-STL JSON Parser with Duplicate-Key Detection & Path/Offset Tracking
// ============================================================================

struct KeySet {
    static constexpr uint32_t kMaxKeys = 32u;
    FixedArray<uint64_t, kMaxKeys> hashes{};
    FixedArray<uint32_t, kMaxKeys> lengths{};
    FixedArray<const char*, kMaxKeys> ptrs{};
    uint32_t count = 0u;

    [[nodiscard]] bool TryInsert(StringView key) noexcept {
        const uint64_t h = Fnv1a64(key);
        for (uint32_t i = 0u; i < count; ++i) {
            if (hashes[i] == h && lengths[i] == key.Size() &&
                (key.Size() == 0u || memcmp(ptrs[i], key.Data(), key.Size()) == 0)) {
                return false;
            }
        }
        if (count >= kMaxKeys) {
            return false;
        }
        hashes[count] = h;
        lengths[count] = static_cast<uint32_t>(key.Size());
        ptrs[count] = key.Data();
        ++count;
        return true;
    }
};

class StrictJsonScanner {
public:
    StrictJsonScanner(StringView src, Nef1Diagnostic* diag, Nef1DiagStage stage) noexcept
        : m_src(src), m_diag(diag), m_stage(stage) {}

    [[nodiscard]] uint32_t Pos() const noexcept { return m_pos; }
    [[nodiscard]] bool HasError() const noexcept { return !m_error.IsOk(); }
    [[nodiscard]] const Error& GetError() const noexcept { return m_error; }

    void SetDiagnosticContext(uint64_t assetGuid, uint32_t emitterId, uint32_t emitterSourceIndex) noexcept {
        m_ctxAssetGuid = assetGuid;
        m_ctxEmitterId = emitterId;
        m_ctxEmitterSourceIndex = emitterSourceIndex;
    }

    bool Fail(ErrorCode code, const char* msg, StringView fieldPath = {}, uint32_t offsetOverride = UINT32_MAX,
              uint32_t emitterId = 0u, uint32_t badValue = 0u, uint64_t assetGuid = 0u,
              Nef1DiagReason reason = Nef1DiagReason::SyntaxError,
              uint32_t emitterSourceIndex = UINT32_MAX) noexcept {
        if (!m_error.IsOk()) {
            return false;
        }
        const uint32_t off = (offsetOverride == UINT32_MAX) ? m_pos : offsetOverride;
        const uint64_t resolvedGuid = (assetGuid != 0u) ? assetGuid : m_ctxAssetGuid;
        const uint32_t resolvedEmitterId = (emitterId != 0u) ? emitterId : m_ctxEmitterId;
        const uint32_t resolvedEmitterIdx =
            (emitterSourceIndex != UINT32_MAX) ? emitterSourceIndex : m_ctxEmitterSourceIndex;
        m_error = Error{code, StringView("VFX.NEF1.Compiler"), StringView(msg), off};
        if (m_diag != nullptr) {
            m_diag->Reset();
            m_diag->code = code;
            m_diag->stage = m_stage;
            m_diag->reason = reason;
            m_diag->assetGuid = resolvedGuid;
            m_diag->emitterId = resolvedEmitterId;
            m_diag->emitterSourceIndex = resolvedEmitterIdx;
            m_diag->badValue = badValue;
            m_diag->byteOffset = off;
            if (!fieldPath.IsEmpty()) {
                m_diag->SetFieldPath(fieldPath);
            }
            m_diag->SetMessage(StringView(msg));
        }
        return false;
    }

    bool ValidateInput() noexcept {
        if (m_src.Data() == nullptr || m_src.IsEmpty()) {
            return Fail(ErrorCode::InvalidArgument, "empty effect JSON input", StringView("/"));
        }
        if (m_src.Size() > kNef1MaxSourceBytes) {
            return Fail(ErrorCode::OutOfCapacity, "effect JSON exceeds 256 KiB limit", StringView("/"));
        }
        if (m_src.ContainsEmbeddedNul() || !m_src.CheckUtf8().IsValid()) {
            return Fail(ErrorCode::InvalidEncoding, "invalid UTF-8 or embedded NUL in effect JSON", StringView("/"));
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
            return Fail(ErrorCode::InvalidEncoding, "trailing tokens after JSON document", StringView("/"));
        }
        return true;
    }

    bool BeginObject(StringView path) noexcept {
        SkipWs();
        if (m_pos >= m_src.Size() || m_src[m_pos] != '{') {
            return Fail(ErrorCode::InvalidEncoding, "expected '{'", path);
        }
        if (m_depth >= kNef1MaxJsonDepth) {
            return Fail(ErrorCode::OutOfCapacity, "JSON nesting depth exceeds 32", path);
        }
        ++m_depth;
        ++m_pos;
        return true;
    }

    bool EndObject(StringView path) noexcept {
        SkipWs();
        if (m_pos >= m_src.Size() || m_src[m_pos] != '}') {
            return Fail(ErrorCode::InvalidEncoding, "expected '}'", path);
        }
        ++m_pos;
        if (m_depth > 0u) {
            --m_depth;
        }
        return true;
    }

    bool BeginArray(StringView path) noexcept {
        SkipWs();
        if (m_pos >= m_src.Size() || m_src[m_pos] != '[') {
            return Fail(ErrorCode::InvalidEncoding, "expected '['", path);
        }
        if (m_depth >= kNef1MaxJsonDepth) {
            return Fail(ErrorCode::OutOfCapacity, "JSON nesting depth exceeds 32", path);
        }
        ++m_depth;
        ++m_pos;
        return true;
    }

    bool EndArray(StringView path) noexcept {
        SkipWs();
        if (m_pos >= m_src.Size() || m_src[m_pos] != ']') {
            return Fail(ErrorCode::InvalidEncoding, "expected ']'", path);
        }
        ++m_pos;
        if (m_depth > 0u) {
            --m_depth;
        }
        return true;
    }

    bool ConsumeChar(char c) noexcept {
        SkipWs();
        if (m_pos < m_src.Size() && m_src[m_pos] == c) {
            ++m_pos;
            return true;
        }
        return false;
    }

    bool ExpectColon(StringView path) noexcept {
        if (!ConsumeChar(':')) {
            return Fail(ErrorCode::InvalidEncoding, "expected ':'", path);
        }
        return true;
    }

    // Reads a simple unescaped ASCII JSON string slice directly from source buffer.
    bool ReadRawString(StringView& outView, uint32_t& outOffset, StringView path) noexcept {
        SkipWs();
        outOffset = m_pos;
        if (m_pos >= m_src.Size() || m_src[m_pos] != '"') {
            return Fail(ErrorCode::InvalidEncoding, "expected string", path);
        }
        ++m_pos;
        const uint32_t start = m_pos;
        while (m_pos < m_src.Size()) {
            const unsigned char ch = static_cast<unsigned char>(m_src[m_pos]);
            if (ch == '"') {
                outView = StringView(m_src.Data() + start, m_pos - start);
                ++m_pos;
                return true;
            }
            if (ch == '\\' || ch < 0x20u) {
                return Fail(ErrorCode::InvalidEncoding, "unsupported escape or control char in string", path);
            }
            ++m_pos;
        }
        return Fail(ErrorCode::InvalidEncoding, "unterminated string", path);
    }

    bool ReadBool(bool& outVal, StringView path) noexcept {
        SkipWs();
        const uint32_t off = m_pos;
        if (m_pos + 4u <= m_src.Size() && memcmp(m_src.Data() + m_pos, "true", 4u) == 0) {
            m_pos += 4u;
            outVal = true;
            return true;
        }
        if (m_pos + 5u <= m_src.Size() && memcmp(m_src.Data() + m_pos, "false", 5u) == 0) {
            m_pos += 5u;
            outVal = false;
            return true;
        }
        return Fail(ErrorCode::InvalidEncoding, "expected boolean", path, off);
    }

    // Reads raw JSON number token (strict RFC-8259 syntax; explicitly rejects NaN/Inf).
    bool ReadNumberToken(StringView& outToken, uint32_t& outOffset, StringView path) noexcept {
        SkipWs();
        outOffset = m_pos;
        if (m_pos >= m_src.Size()) {
            return Fail(ErrorCode::InvalidEncoding, "unexpected end of input while reading number", path, outOffset);
        }
        const uint32_t start = m_pos;
        if (m_src[m_pos] == '-') {
            ++m_pos;
        }
        if (m_pos >= m_src.Size() || m_src[m_pos] < '0' || m_src[m_pos] > '9') {
            return Fail(ErrorCode::InvalidArgument, "invalid or non-finite numeric token", path, outOffset, 0u, 0u, 0u,
                        Nef1DiagReason::InvalidNumericValue);
        }
        if (m_src[m_pos] == '0') {
            ++m_pos;
            if (m_pos < m_src.Size() && m_src[m_pos] >= '0' && m_src[m_pos] <= '9') {
                return Fail(ErrorCode::InvalidEncoding, "leading zeros forbidden in JSON number", path, outOffset);
            }
        } else {
            while (m_pos < m_src.Size() && m_src[m_pos] >= '0' && m_src[m_pos] <= '9') {
                ++m_pos;
            }
        }
        if (m_pos < m_src.Size() && m_src[m_pos] == '.') {
            ++m_pos;
            if (m_pos >= m_src.Size() || m_src[m_pos] < '0' || m_src[m_pos] > '9') {
                return Fail(ErrorCode::InvalidEncoding, "missing fraction digits", path, outOffset);
            }
            while (m_pos < m_src.Size() && m_src[m_pos] >= '0' && m_src[m_pos] <= '9') {
                ++m_pos;
            }
        }
        if (m_pos < m_src.Size() && (m_src[m_pos] == 'e' || m_src[m_pos] == 'E')) {
            ++m_pos;
            if (m_pos < m_src.Size() && (m_src[m_pos] == '+' || m_src[m_pos] == '-')) {
                ++m_pos;
            }
            if (m_pos >= m_src.Size() || m_src[m_pos] < '0' || m_src[m_pos] > '9') {
                return Fail(ErrorCode::InvalidEncoding, "missing exponent digits", path, outOffset);
            }
            while (m_pos < m_src.Size() && m_src[m_pos] >= '0' && m_src[m_pos] <= '9') {
                ++m_pos;
            }
        }
        outToken = StringView(m_src.Data() + start, m_pos - start);
        return true;
    }

    // Strict unsigned 64-bit integer (no float conversion, no sign, no fraction/exponent).
    bool ReadU64(uint64_t& outVal, uint32_t& outOffset, StringView path) noexcept {
        StringView tok;
        if (!ReadNumberToken(tok, outOffset, path)) {
            return false;
        }
        uint64_t v = 0u;
        for (size_t i = 0u; i < tok.Size(); ++i) {
            const char c = tok[i];
            if (c < '0' || c > '9') {
                return Fail(ErrorCode::InvalidArgument, "expected exact unsigned integer", path, outOffset, 0u, 0u, 0u,
                            Nef1DiagReason::InvalidNumericValue);
            }
            const uint64_t digit = static_cast<uint64_t>(c - '0');
            if (v > (UINT64_MAX - digit) / 10u) {
                return Fail(ErrorCode::OutOfCapacity, "unsigned integer overflow", path, outOffset, 0u, 0u, 0u,
                            Nef1DiagReason::InvalidNumericValue);
            }
            v = v * 10u + digit;
        }
        outVal = v;
        return true;
    }

    bool ReadI32(int32_t& outVal, uint32_t& outOffset, StringView path) noexcept {
        StringView tok;
        if (!ReadNumberToken(tok, outOffset, path)) {
            return false;
        }
        bool neg = false;
        size_t i = 0u;
        if (!tok.IsEmpty() && tok[0] == '-') {
            neg = true;
            i = 1u;
        }
        uint64_t v = 0u;
        for (; i < tok.Size(); ++i) {
            const char c = tok[i];
            if (c < '0' || c > '9') {
                return Fail(ErrorCode::InvalidArgument, "expected exact signed 32-bit integer", path, outOffset);
            }
            const uint64_t digit = static_cast<uint64_t>(c - '0');
            if (v > (UINT64_MAX - digit) / 10u) {
                return Fail(ErrorCode::OutOfCapacity, "signed integer overflow", path, outOffset);
            }
            v = v * 10u + digit;
        }
        if (neg) {
            if (v > UINT64_C(2147483648)) {
                return Fail(ErrorCode::OutOfCapacity, "int32 underflow", path, outOffset);
            }
            outVal = (v == UINT64_C(2147483648)) ? INT32_MIN : -static_cast<int32_t>(v);
        } else {
            if (v > static_cast<uint64_t>(INT32_MAX)) {
                return Fail(ErrorCode::OutOfCapacity, "int32 overflow", path, outOffset);
            }
            outVal = static_cast<int32_t>(v);
        }
        return true;
    }

    bool ReadFiniteF64AndF32(double& outDouble, float& outFloat, uint32_t& outOffset, StringView path) noexcept {
        StringView tok;
        if (!ReadNumberToken(tok, outOffset, path)) {
            return false;
        }
        if (tok.Size() >= 96u) {
            return Fail(ErrorCode::InvalidArgument, "numeric token too long", path, outOffset, 0u, 0u, 0u,
                        Nef1DiagReason::InvalidNumericValue);
        }
        char buf[96]{};
        memcpy(buf, tok.Data(), tok.Size());
        buf[tok.Size()] = '\0';
        char* endPtr = nullptr;
        const double d = strtod(buf, &endPtr);
        if (endPtr != buf + tok.Size() || isfinite(d) == 0) {
            return Fail(ErrorCode::InvalidArgument, "non-finite floating point value", path, outOffset, 0u, 0u, 0u,
                        Nef1DiagReason::InvalidNumericValue);
        }
        const float f = static_cast<float>(d);
        if (isfinite(f) == 0) {
            return Fail(ErrorCode::InvalidArgument, "float32 overflow (Inf)", path, outOffset, 0u, 0u, 0u,
                        Nef1DiagReason::InvalidNumericValue);
        }
        outDouble = (d == 0.0) ? 0.0 : d;
        outFloat = (f == 0.0f) ? 0.0f : f;
        return true;
    }

    bool ReadFiniteF32(float& outVal, uint32_t& outOffset, StringView path) noexcept {
        double d = 0.0;
        return ReadFiniteF64AndF32(d, outVal, outOffset, path);
    }

    bool ReadVec2WithRawF64(double& outRawX, double& outRawY, float& outX, float& outY, StringView path) noexcept {
        if (!BeginArray(path)) {
            return false;
        }
        uint32_t off = 0u;
        if (!ReadFiniteF64AndF32(outRawX, outX, off, path)) {
            return false;
        }
        if (!ConsumeChar(',')) {
            return Fail(ErrorCode::InvalidEncoding, "expected ',' in 2-element vector", path);
        }
        if (!ReadFiniteF64AndF32(outRawY, outY, off, path)) {
            return false;
        }
        return EndArray(path);
    }

    // Exact decimal seconds -> integer nanoseconds (effect-cook.md §3.1: rejects non-integer ns!).
    bool ReadExactSecondsToNs(uint64_t& outNs, uint32_t& outOffset, StringView path) noexcept {
        StringView tok;
        if (!ReadNumberToken(tok, outOffset, path)) {
            return false;
        }
        if (tok.IsEmpty() || tok[0] == '-') {
            return Fail(ErrorCode::InvalidArgument, "negative time value forbidden", path, outOffset);
        }
        // Reject scientific notation for exact decimal ns or support only clean decimal digits?
        // Parse integer part + fractional digits up to 9 decimals (trailing zeros beyond 9 ok, non-zero rejected).
        uint64_t wholeSec = 0u;
        uint64_t fracNs = 0u;
        size_t i = 0u;
        while (i < tok.Size() && tok[i] >= '0' && tok[i] <= '9') {
            const uint64_t d = static_cast<uint64_t>(tok[i] - '0');
            if (wholeSec > (UINT64_MAX / kNef1NsPerSecond - d) / 10u) {
                return Fail(ErrorCode::OutOfCapacity, "time seconds overflow nanoseconds", path, outOffset);
            }
            wholeSec = wholeSec * 10u + d;
            ++i;
        }
        if (i < tok.Size() && tok[i] == '.') {
            ++i;
            uint32_t fracDigits = 0u;
            while (i < tok.Size() && tok[i] >= '0' && tok[i] <= '9') {
                const uint64_t d = static_cast<uint64_t>(tok[i] - '0');
                if (fracDigits < 9u) {
                    fracNs = fracNs * 10u + d;
                    ++fracDigits;
                } else if (d != 0u) {
                    return Fail(ErrorCode::InvalidArgument, "time value is not an exact integer number of nanoseconds",
                                path, outOffset, 0u, 0u, 0u, Nef1DiagReason::NonIntegerNanoseconds);
                }
                ++i;
            }
            while (fracDigits < 9u) {
                fracNs *= 10u;
                ++fracDigits;
            }
        }
        if (i != tok.Size()) {
            return Fail(ErrorCode::InvalidArgument, "exponent notation forbidden for exact nanosecond time", path,
                        outOffset);
        }
        if (wholeSec > (UINT64_MAX - fracNs) / kNef1NsPerSecond) {
            return Fail(ErrorCode::OutOfCapacity, "time nanoseconds overflow uint64", path, outOffset);
        }
        outNs = wholeSec * kNef1NsPerSecond + fracNs;
        return true;
    }

    bool ReadVec2(float& outX, float& outY, StringView path) noexcept {
        if (!BeginArray(path)) {
            return false;
        }
        uint32_t off = 0u;
        if (!ReadFiniteF32(outX, off, path)) {
            return false;
        }
        if (!ConsumeChar(',')) {
            return Fail(ErrorCode::InvalidEncoding, "expected ',' in 2-element vector", path);
        }
        if (!ReadFiniteF32(outY, off, path)) {
            return false;
        }
        return EndArray(path);
    }

private:
    StringView m_src{};
    Nef1Diagnostic* m_diag = nullptr;
    Nef1DiagStage m_stage = Nef1DiagStage::Scan;
    uint32_t m_pos = 0u;
    uint32_t m_depth = 0u;
    uint64_t m_ctxAssetGuid = 0u;
    uint32_t m_ctxEmitterId = 0u;
    uint32_t m_ctxEmitterSourceIndex = UINT32_MAX;
    Error m_error{};
};

void MakePath1(char out[128], const char* prefix, uint32_t idx, const char* suffix) noexcept {
    snprintf(out, 128u, "%s%u%s", prefix, idx, suffix);
}

void MakePath2(char out[128], const char* p0, uint32_t i0, const char* p1, uint32_t i1, const char* suffix) noexcept {
    snprintf(out, 128u, "%s%u%s%u%s", p0, i0, p1, i1, suffix);
}

bool ParseSourceDocument(StringView utf8Json, uint64_t expectedGuid, Nef1DiagStage stage, ParsedEffectDoc& outDoc,
                         Nef1Diagnostic* outDiag, Error& outErr) noexcept {
    StrictJsonScanner s(utf8Json, outDiag, stage);
    if (!s.ValidateInput()) {
        outErr = s.GetError();
        return false;
    }

    if (!s.BeginObject(StringView("/"))) {
        outErr = s.GetError();
        return false;
    }

    KeySet rootKeys;
    bool hasSchema = false, hasGuid = false, hasClock = false, hasStepHz = false;
    bool hasSeed = false, hasMode = false, hasRecovery = false, hasEmitters = false;

    if (s.Peek() != '}') {
        for (;;) {
            StringView key;
            uint32_t keyOff = 0u;
            if (!s.ReadRawString(key, keyOff, StringView("/"))) {
                outErr = s.GetError();
                return false;
            }
            if (!rootKeys.TryInsert(key)) {
                s.Fail(ErrorCode::InvalidEncoding, "duplicate root key in effect JSON", StringView("/"), keyOff, 0u,
                       0u, outDoc.assetGuid, Nef1DiagReason::DuplicateKey);
                outErr = s.GetError();
                return false;
            }
            if (!s.ExpectColon(StringView("/"))) {
                outErr = s.GetError();
                return false;
            }

            if (key == StringView("schema")) {
                uint64_t v = 0u;
                uint32_t off = 0u;
                if (!s.ReadU64(v, off, StringView("/schema"))) {
                    outErr = s.GetError();
                    return false;
                }
                if (v != kNef1SourceSchema) {
                    s.Fail(ErrorCode::VersionMismatch, "source schema must be 2", StringView("/schema"), off, 0u,
                           static_cast<uint32_t>(v), outDoc.assetGuid, Nef1DiagReason::InvalidSchemaVersion);
                    outErr = s.GetError();
                    return false;
                }
                outDoc.schema = static_cast<uint16_t>(v);
                hasSchema = true;
            } else if (key == StringView("assetGuid")) {
                StringView sv;
                uint32_t off = 0u;
                if (!s.ReadRawString(sv, off, StringView("/assetGuid"))) {
                    outErr = s.GetError();
                    return false;
                }
                uint64_t guid = 0u;
                if (!ParseNef1GuidHex16(sv, guid)) {
                    s.Fail(ErrorCode::InvalidArgument, "assetGuid must be non-zero 16-char lowercase hex",
                           StringView("/assetGuid"), off, 0u, 0u, 0u, Nef1DiagReason::InvalidGuid);
                    outErr = s.GetError();
                    return false;
                }
                if (expectedGuid != 0u && guid != expectedGuid) {
                    s.Fail(ErrorCode::InvalidArgument, "assetGuid does not match expected GUID",
                           StringView("/assetGuid"), off, 0u, 0u, guid, Nef1DiagReason::GuidMismatch);
                    outErr = s.GetError();
                    return false;
                }
                outDoc.assetGuid = guid;
                s.SetDiagnosticContext(guid, 0u, UINT32_MAX);
                hasGuid = true;
            } else if (key == StringView("clock")) {
                StringView sv;
                uint32_t off = 0u;
                if (!s.ReadRawString(sv, off, StringView("/clock"))) {
                    outErr = s.GetError();
                    return false;
                }
                if (sv != StringView("visual")) {
                    s.Fail(ErrorCode::InvalidArgument, "clock must be 'visual'", StringView("/clock"), off, 0u, 0u,
                           outDoc.assetGuid);
                    outErr = s.GetError();
                    return false;
                }
                outDoc.clock = static_cast<uint8_t>(Nef1ClockKind::Visual);
                hasClock = true;
            } else if (key == StringView("stepHz")) {
                uint64_t v = 0u;
                uint32_t off = 0u;
                if (!s.ReadU64(v, off, StringView("/stepHz"))) {
                    outErr = s.GetError();
                    return false;
                }
                if (v == 0u || v > UINT16_MAX) {
                    s.Fail(ErrorCode::InvalidArgument, "stepHz must be in 1..65535", StringView("/stepHz"), off, 0u, 0u,
                           outDoc.assetGuid);
                    outErr = s.GetError();
                    return false;
                }
                outDoc.stepHz = static_cast<uint16_t>(v);
                hasStepHz = true;
            } else if (key == StringView("seed")) {
                uint64_t v = 0u;
                uint32_t off = 0u;
                if (!s.ReadU64(v, off, StringView("/seed"))) {
                    outErr = s.GetError();
                    return false;
                }
                outDoc.seed = v;
                hasSeed = true;
            } else if (key == StringView("mode")) {
                StringView sv;
                uint32_t off = 0u;
                if (!s.ReadRawString(sv, off, StringView("/mode"))) {
                    outErr = s.GetError();
                    return false;
                }
                if (sv == StringView("cpu_only") || sv == StringView("cpuOnly")) {
                    outDoc.mode = static_cast<uint8_t>(Nef1SimMode::CpuOnly);
                } else if (sv == StringView("auto")) {
                    outDoc.mode = static_cast<uint8_t>(Nef1SimMode::Auto);
                } else if (sv == StringView("force_gpu") || sv == StringView("forceGpu")) {
                    outDoc.mode = static_cast<uint8_t>(Nef1SimMode::ForceGpu);
                } else {
                    s.Fail(ErrorCode::InvalidArgument, "unknown mode value", StringView("/mode"), off, 0u, 0u,
                           outDoc.assetGuid);
                    outErr = s.GetError();
                    return false;
                }
                hasMode = true;
            } else if (key == StringView("recovery")) {
                StringView sv;
                uint32_t off = 0u;
                if (!s.ReadRawString(sv, off, StringView("/recovery"))) {
                    outErr = s.GetError();
                    return false;
                }
                if (sv != StringView("continuous")) {
                    s.Fail(ErrorCode::InvalidArgument, "recovery must be 'continuous'", StringView("/recovery"), off,
                           0u, 0u, outDoc.assetGuid);
                    outErr = s.GetError();
                    return false;
                }
                outDoc.recovery = static_cast<uint8_t>(Nef1RecoveryPolicy::Continuous);
                hasRecovery = true;
            } else if (key == StringView("emitters")) {
                if (!s.BeginArray(StringView("/emitters"))) {
                    outErr = s.GetError();
                    return false;
                }
                hasEmitters = true;
                if (s.Peek() != ']') {
                    for (;;) {
                        if (outDoc.emitterCount >= kNef1MaxNodes) {
                            s.Fail(ErrorCode::OutOfCapacity, "emitters array exceeds 16 nodes",
                                   StringView("/emitters"), s.Pos(), 0u, 0u, outDoc.assetGuid);
                            outErr = s.GetError();
                            return false;
                        }
                        const uint32_t emIdx = outDoc.emitterCount;
                        char emPath[128]{};
                        MakePath1(emPath, "/emitters/", emIdx, "");
                        ParsedEmitter& em = outDoc.emitters[emIdx];
                        em = ParsedEmitter{};
                        em.sourceIndex = emIdx;
                        em.objByteOffset = s.Pos();
                        s.SetDiagnosticContext(outDoc.assetGuid, 0u, emIdx);

                        if (!s.BeginObject(StringView(emPath, strlen(emPath)))) {
                            outErr = s.GetError();
                            return false;
                        }
                        KeySet emKeys;
                        bool hasId = false, hasSpace = false, hasMax = false, hasLife = false, hasOutputs = false;

                        if (s.Peek() != '}') {
                            for (;;) {
                                StringView ek;
                                uint32_t ekOff = 0u;
                                if (!s.ReadRawString(ek, ekOff, StringView(emPath, strlen(emPath)))) {
                                    outErr = s.GetError();
                                    return false;
                                }
                                if (!emKeys.TryInsert(ek)) {
                                    s.Fail(ErrorCode::InvalidEncoding, "duplicate field in emitter object",
                                           StringView(emPath, strlen(emPath)), ekOff, em.emitterId, 0u,
                                           outDoc.assetGuid);
                                    outErr = s.GetError();
                                    return false;
                                }
                                if (!s.ExpectColon(StringView(emPath, strlen(emPath)))) {
                                    outErr = s.GetError();
                                    return false;
                                }
                                char fieldPath[128]{};
                                if (ek == StringView("emitterId")) {
                                    MakePath1(fieldPath, "/emitters/", emIdx, "/emitterId");
                                    uint64_t id64 = 0u;
                                    uint32_t off = 0u;
                                    if (!s.ReadU64(id64, off, StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    if (id64 == 0u || id64 > UINT32_MAX) {
                                        s.Fail(ErrorCode::InvalidArgument, "emitterId must be non-zero uint32",
                                               StringView(fieldPath, strlen(fieldPath)), off, 0u, 0u, outDoc.assetGuid);
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    em.emitterId = static_cast<uint32_t>(id64);
                                    s.SetDiagnosticContext(outDoc.assetGuid, em.emitterId, emIdx);
                                    hasId = true;
                                } else if (ek == StringView("space")) {
                                    MakePath1(fieldPath, "/emitters/", emIdx, "/space");
                                    StringView sv;
                                    uint32_t off = 0u;
                                    if (!s.ReadRawString(sv, off, StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    if (sv == StringView("world")) {
                                        em.space = static_cast<uint8_t>(Nef1SpaceKind::World);
                                    } else if (sv == StringView("local")) {
                                        em.space = static_cast<uint8_t>(Nef1SpaceKind::Local);
                                    } else {
                                        s.Fail(ErrorCode::InvalidArgument, "space must be 'world' or 'local'",
                                               StringView(fieldPath, strlen(fieldPath)), off, em.emitterId, 0u,
                                               outDoc.assetGuid);
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    hasSpace = true;
                                } else if (ek == StringView("maxParticles")) {
                                    MakePath1(fieldPath, "/emitters/", emIdx, "/maxParticles");
                                    uint64_t v = 0u;
                                    uint32_t off = 0u;
                                    if (!s.ReadU64(v, off, StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    if (v == 0u || v > kNef1MaxParticlesHardCap) {
                                        s.Fail(ErrorCode::InvalidArgument, "maxParticles must be in 1..1000000",
                                               StringView(fieldPath, strlen(fieldPath)), off, em.emitterId, 0u,
                                               outDoc.assetGuid);
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    em.maxParticles = static_cast<uint32_t>(v);
                                    hasMax = true;
                                } else if (ek == StringView("lifetime")) {
                                    MakePath1(fieldPath, "/emitters/", emIdx, "/lifetime");
                                    uint32_t off = 0u;
                                    if (!s.ReadExactSecondsToNs(em.lifetimeNs, off,
                                                                StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    if (em.lifetimeNs == 0u) {
                                        s.Fail(ErrorCode::InvalidArgument, "lifetime must be positive",
                                               StringView(fieldPath, strlen(fieldPath)), off, em.emitterId, 0u,
                                               outDoc.assetGuid, Nef1DiagReason::InvalidNumericValue, emIdx);
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    em.lifetimeByteOffset = off;
                                    hasLife = true;
                                } else if (ek == StringView("size")) {
                                    MakePath1(fieldPath, "/emitters/", emIdx, "/size");
                                    const uint32_t off = s.Pos();
                                    if (!s.ReadVec2(em.sizeX, em.sizeY, StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    if (!(em.sizeX > 0.0f) || !(em.sizeY > 0.0f)) {
                                        s.Fail(ErrorCode::InvalidArgument, "size components must be > 0",
                                               StringView(fieldPath, strlen(fieldPath)), off, em.emitterId, 0u,
                                               outDoc.assetGuid);
                                        outErr = s.GetError();
                                        return false;
                                    }
                                } else if (ek == StringView("velocity")) {
                                    MakePath1(fieldPath, "/emitters/", emIdx, "/velocity");
                                    if (!s.ReadVec2(em.velX, em.velY, StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                } else if (ek == StringView("angularVelocity")) {
                                    MakePath1(fieldPath, "/emitters/", emIdx, "/angularVelocity");
                                    uint32_t off = 0u;
                                    if (!s.ReadFiniteF32(em.angularVelocity, off,
                                                         StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                } else if (ek == StringView("speedLimit")) {
                                    MakePath1(fieldPath, "/emitters/", emIdx, "/speedLimit");
                                    uint32_t off = 0u;
                                    if (!s.ReadFiniteF32(em.speedLimit, off,
                                                         StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    if (!(em.speedLimit > 0.0f)) {
                                        s.Fail(ErrorCode::InvalidArgument, "speedLimit when enabled must be > 0",
                                               StringView(fieldPath, strlen(fieldPath)), off, em.emitterId, 0u,
                                               outDoc.assetGuid, Nef1DiagReason::InvalidNumericValue, emIdx);
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    em.hasSpeedLimit = true;
                                    em.speedLimitByteOffset = off;
                                } else if (ek == StringView("flipbook")) {
                                    MakePath1(fieldPath, "/emitters/", emIdx, "/flipbook");
                                    em.flipbook.present = true;
                                    em.flipbook.byteOffset = s.Pos();
                                    if (!s.BeginObject(StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    KeySet fbKeys;
                                    bool hasCols = false, hasRows = false, hasFrameCount = false, hasStartFrame = false;
                                    uint32_t frameCountOff = em.flipbook.byteOffset;
                                    uint32_t startFrameOff = em.flipbook.byteOffset;
                                    if (s.Peek() != '}') {
                                        for (;;) {
                                            StringView fk;
                                            uint32_t fkOff = 0u;
                                            if (!s.ReadRawString(fk, fkOff, StringView(fieldPath, strlen(fieldPath)))) {
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            if (!fbKeys.TryInsert(fk)) {
                                                s.Fail(ErrorCode::InvalidEncoding, "duplicate key in flipbook",
                                                       StringView(fieldPath, strlen(fieldPath)), fkOff, em.emitterId,
                                                       0u, outDoc.assetGuid, Nef1DiagReason::DuplicateKey, emIdx);
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            if (!s.ExpectColon(StringView(fieldPath, strlen(fieldPath)))) {
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            char ffPath[128]{};
                                            if (fk == StringView("cols") || fk == StringView("columns")) {
                                                MakePath1(ffPath, "/emitters/", emIdx,
                                                          fk == StringView("cols") ? "/flipbook/cols"
                                                                                   : "/flipbook/columns");
                                                if (hasCols) {
                                                    s.Fail(ErrorCode::InvalidEncoding,
                                                           "duplicate flipbook cols/columns field",
                                                           StringView(fieldPath, strlen(fieldPath)), fkOff,
                                                           em.emitterId, 0u, outDoc.assetGuid,
                                                           Nef1DiagReason::DuplicateKey, emIdx);
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                                uint64_t v = 0u;
                                                uint32_t off = 0u;
                                                if (!s.ReadU64(v, off, StringView(ffPath, strlen(ffPath)))) {
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                                if (v < 1u || v > UINT32_MAX) {
                                                    s.Fail(ErrorCode::InvalidArgument,
                                                           "flipbook.cols must be >= 1",
                                                           StringView(ffPath, strlen(ffPath)), off, em.emitterId,
                                                           static_cast<uint32_t>(v), outDoc.assetGuid,
                                                           Nef1DiagReason::InvalidNumericValue, emIdx);
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                                em.flipbook.cols = static_cast<uint32_t>(v);
                                                hasCols = true;
                                            } else if (fk == StringView("rows")) {
                                                MakePath1(ffPath, "/emitters/", emIdx, "/flipbook/rows");
                                                uint64_t v = 0u;
                                                uint32_t off = 0u;
                                                if (!s.ReadU64(v, off, StringView(ffPath, strlen(ffPath)))) {
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                                if (v < 1u || v > UINT32_MAX) {
                                                    s.Fail(ErrorCode::InvalidArgument,
                                                           "flipbook.rows must be >= 1",
                                                           StringView(ffPath, strlen(ffPath)), off, em.emitterId,
                                                           static_cast<uint32_t>(v), outDoc.assetGuid,
                                                           Nef1DiagReason::InvalidNumericValue, emIdx);
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                                em.flipbook.rows = static_cast<uint32_t>(v);
                                                hasRows = true;
                                            } else if (fk == StringView("frameCount")) {
                                                MakePath1(ffPath, "/emitters/", emIdx, "/flipbook/frameCount");
                                                uint64_t v = 0u;
                                                uint32_t off = 0u;
                                                if (!s.ReadU64(v, off, StringView(ffPath, strlen(ffPath)))) {
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                                if (v < 1u || v > UINT32_MAX) {
                                                    s.Fail(ErrorCode::InvalidArgument,
                                                           "flipbook.frameCount must be in 1..cols*rows",
                                                           StringView(ffPath, strlen(ffPath)), off, em.emitterId,
                                                           static_cast<uint32_t>(v), outDoc.assetGuid,
                                                           Nef1DiagReason::InvalidNumericValue, emIdx);
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                                em.flipbook.frameCount = static_cast<uint32_t>(v);
                                                frameCountOff = off;
                                                hasFrameCount = true;
                                            } else if (fk == StringView("fps")) {
                                                MakePath1(ffPath, "/emitters/", emIdx, "/flipbook/fps");
                                                uint32_t off = 0u;
                                                if (!s.ReadFiniteF32(em.flipbook.fps, off,
                                                                     StringView(ffPath, strlen(ffPath)))) {
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                                if (em.flipbook.fps < 0.0f) {
                                                    s.Fail(ErrorCode::InvalidArgument,
                                                           "flipbook.fps must be finite and >= 0",
                                                           StringView(ffPath, strlen(ffPath)), off, em.emitterId, 0u,
                                                           outDoc.assetGuid, Nef1DiagReason::InvalidNumericValue,
                                                           emIdx);
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                            } else if (fk == StringView("loop")) {
                                                MakePath1(ffPath, "/emitters/", emIdx, "/flipbook/loop");
                                                if (!s.ReadBool(em.flipbook.loop,
                                                                StringView(ffPath, strlen(ffPath)))) {
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                            } else if (fk == StringView("startFrame")) {
                                                MakePath1(ffPath, "/emitters/", emIdx, "/flipbook/startFrame");
                                                uint64_t v = 0u;
                                                uint32_t off = 0u;
                                                if (!s.ReadU64(v, off, StringView(ffPath, strlen(ffPath)))) {
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                                if (v > UINT32_MAX) {
                                                    s.Fail(ErrorCode::InvalidArgument,
                                                           "flipbook.startFrame exceeds uint32 range",
                                                           StringView(ffPath, strlen(ffPath)), off, em.emitterId, 0u,
                                                           outDoc.assetGuid, Nef1DiagReason::InvalidNumericValue,
                                                           emIdx);
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                                em.flipbook.startFrame = static_cast<uint32_t>(v);
                                                startFrameOff = off;
                                                hasStartFrame = true;
                                            } else {
                                                s.Fail(ErrorCode::InvalidArgument, "unknown field in flipbook",
                                                       StringView(fieldPath, strlen(fieldPath)), fkOff, em.emitterId,
                                                       0u, outDoc.assetGuid, Nef1DiagReason::UnknownField, emIdx);
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            if (!s.ConsumeChar(',')) {
                                                break;
                                            }
                                        }
                                    }
                                    if (!s.EndObject(StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    (void)hasRows;
                                    const uint64_t gridCells =
                                        static_cast<uint64_t>(em.flipbook.cols) * static_cast<uint64_t>(em.flipbook.rows);
                                    if (!hasFrameCount) {
                                        if (gridCells > UINT32_MAX) {
                                            s.Fail(ErrorCode::OutOfCapacity, "flipbook cols * rows overflows uint32",
                                                   StringView(fieldPath, strlen(fieldPath)), em.flipbook.byteOffset,
                                                   em.emitterId, 0u, outDoc.assetGuid,
                                                   Nef1DiagReason::InvalidNumericValue, emIdx);
                                            outErr = s.GetError();
                                            return false;
                                        }
                                        em.flipbook.frameCount = static_cast<uint32_t>(gridCells);
                                    } else if (static_cast<uint64_t>(em.flipbook.frameCount) > gridCells) {
                                        char ffPath[128]{};
                                        MakePath1(ffPath, "/emitters/", emIdx, "/flipbook/frameCount");
                                        s.Fail(ErrorCode::InvalidArgument,
                                               "flipbook.frameCount must be <= cols * rows",
                                               StringView(ffPath, strlen(ffPath)), frameCountOff, em.emitterId,
                                               em.flipbook.frameCount, outDoc.assetGuid,
                                               Nef1DiagReason::InvalidNumericValue, emIdx);
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    if (hasStartFrame && static_cast<uint64_t>(em.flipbook.startFrame) >= gridCells) {
                                        char ffPath[128]{};
                                        MakePath1(ffPath, "/emitters/", emIdx, "/flipbook/startFrame");
                                        s.Fail(ErrorCode::InvalidArgument,
                                               "flipbook.startFrame must be < cols * rows",
                                               StringView(ffPath, strlen(ffPath)), startFrameOff, em.emitterId,
                                               em.flipbook.startFrame, outDoc.assetGuid,
                                               Nef1DiagReason::InvalidNumericValue, emIdx);
                                        outErr = s.GetError();
                                        return false;
                                    }
                                } else if (ek == StringView("stretch") || ek == StringView("stretchedBillboard")) {
                                    const char* stKey =
                                        (ek == StringView("stretch")) ? "/stretch" : "/stretchedBillboard";
                                    MakePath1(fieldPath, "/emitters/", emIdx, stKey);
                                    if (em.stretch.present) {
                                        s.Fail(ErrorCode::InvalidEncoding,
                                               "duplicate stretch/stretchedBillboard field in emitter",
                                               StringView(emPath, strlen(emPath)), ekOff, em.emitterId, 0u,
                                               outDoc.assetGuid, Nef1DiagReason::DuplicateKey, emIdx);
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    em.stretch.present = true;
                                    em.stretch.byteOffset = s.Pos();
                                    if (!s.BeginObject(StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    KeySet stKeys;
                                    if (s.Peek() != '}') {
                                        for (;;) {
                                            StringView sk;
                                            uint32_t skOff = 0u;
                                            if (!s.ReadRawString(sk, skOff, StringView(fieldPath, strlen(fieldPath)))) {
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            if (!stKeys.TryInsert(sk)) {
                                                s.Fail(ErrorCode::InvalidEncoding, "duplicate key in stretch",
                                                       StringView(fieldPath, strlen(fieldPath)), skOff, em.emitterId,
                                                       0u, outDoc.assetGuid, Nef1DiagReason::DuplicateKey, emIdx);
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            if (!s.ExpectColon(StringView(fieldPath, strlen(fieldPath)))) {
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            char sfPath[128]{};
                                            if (sk == StringView("enabled")) {
                                                snprintf(sfPath, sizeof(sfPath), "%s/enabled", fieldPath);
                                                if (!s.ReadBool(em.stretch.enabled,
                                                                StringView(sfPath, strlen(sfPath)))) {
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                            } else if (sk == StringView("lengthScale")) {
                                                snprintf(sfPath, sizeof(sfPath), "%s/lengthScale", fieldPath);
                                                uint32_t off = 0u;
                                                if (!s.ReadFiniteF32(em.stretch.lengthScale, off,
                                                                     StringView(sfPath, strlen(sfPath)))) {
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                                if (em.stretch.lengthScale < 0.0f) {
                                                    s.Fail(ErrorCode::InvalidArgument,
                                                           "stretch.lengthScale must be finite and >= 0",
                                                           StringView(sfPath, strlen(sfPath)), off, em.emitterId, 0u,
                                                           outDoc.assetGuid, Nef1DiagReason::InvalidNumericValue,
                                                           emIdx);
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                            } else if (sk == StringView("speedScale")) {
                                                snprintf(sfPath, sizeof(sfPath), "%s/speedScale", fieldPath);
                                                uint32_t off = 0u;
                                                if (!s.ReadFiniteF32(em.stretch.speedScale, off,
                                                                     StringView(sfPath, strlen(sfPath)))) {
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                                if (em.stretch.speedScale < 0.0f) {
                                                    s.Fail(ErrorCode::InvalidArgument,
                                                           "stretch.speedScale must be finite and >= 0",
                                                           StringView(sfPath, strlen(sfPath)), off, em.emitterId, 0u,
                                                           outDoc.assetGuid, Nef1DiagReason::InvalidNumericValue,
                                                           emIdx);
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                            } else if (sk == StringView("maxStretch")) {
                                                snprintf(sfPath, sizeof(sfPath), "%s/maxStretch", fieldPath);
                                                uint32_t off = 0u;
                                                if (!s.ReadFiniteF32(em.stretch.maxStretch, off,
                                                                     StringView(sfPath, strlen(sfPath)))) {
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                                if (em.stretch.maxStretch < 1.0f) {
                                                    s.Fail(ErrorCode::InvalidArgument,
                                                           "stretch.maxStretch must be finite and >= 1.0",
                                                           StringView(sfPath, strlen(sfPath)), off, em.emitterId, 0u,
                                                           outDoc.assetGuid, Nef1DiagReason::InvalidNumericValue,
                                                           emIdx);
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                            } else {
                                                s.Fail(ErrorCode::InvalidArgument, "unknown field in stretch",
                                                       StringView(fieldPath, strlen(fieldPath)), skOff, em.emitterId,
                                                       0u, outDoc.assetGuid, Nef1DiagReason::UnknownField, emIdx);
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            if (!s.ConsumeChar(',')) {
                                                break;
                                            }
                                        }
                                    }
                                    if (!s.EndObject(StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                } else if (ek == StringView("bursts")) {
                                    MakePath1(fieldPath, "/emitters/", emIdx, "/bursts");
                                    if (!s.BeginArray(StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    if (s.Peek() != ']') {
                                        for (;;) {
                                            if (em.burstCount >= kNef1MaxBurstsPerNode) {
                                                s.Fail(ErrorCode::OutOfCapacity, "bursts exceeds 8 per emitter",
                                                       StringView(fieldPath, strlen(fieldPath)), s.Pos(), em.emitterId,
                                                       0u, outDoc.assetGuid);
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            const uint32_t bIdx = em.burstCount;
                                            char bPath[128]{};
                                            MakePath2(bPath, "/emitters/", emIdx, "/bursts/", bIdx, "");
                                            ParsedBurst& b = em.bursts[bIdx];
                                            b = ParsedBurst{};
                                            b.authoredOrder = bIdx;
                                            b.byteOffset = s.Pos();
                                            if (!s.BeginObject(StringView(bPath, strlen(bPath)))) {
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            KeySet bKeys;
                                            bool hasTime = false, hasCount = false;
                                            if (s.Peek() != '}') {
                                                for (;;) {
                                                    StringView bk;
                                                    uint32_t bkOff = 0u;
                                                    if (!s.ReadRawString(bk, bkOff, StringView(bPath, strlen(bPath)))) {
                                                        outErr = s.GetError();
                                                        return false;
                                                    }
                                                    if (!bKeys.TryInsert(bk)) {
                                                        s.Fail(ErrorCode::InvalidEncoding, "duplicate key in burst",
                                                               StringView(bPath, strlen(bPath)), bkOff, em.emitterId,
                                                               0u, outDoc.assetGuid);
                                                        outErr = s.GetError();
                                                        return false;
                                                    }
                                                    if (!s.ExpectColon(StringView(bPath, strlen(bPath)))) {
                                                        outErr = s.GetError();
                                                        return false;
                                                    }
                                                    char bfPath[128]{};
                                                    if (bk == StringView("time")) {
                                                        MakePath2(bfPath, "/emitters/", emIdx, "/bursts/", bIdx,
                                                                  "/time");
                                                        uint32_t off = 0u;
                                                        if (!s.ReadExactSecondsToNs(
                                                                b.timeNs, off,
                                                                StringView(bfPath, strlen(bfPath)))) {
                                                            outErr = s.GetError();
                                                            return false;
                                                        }
                                                        hasTime = true;
                                                    } else if (bk == StringView("count")) {
                                                        MakePath2(bfPath, "/emitters/", emIdx, "/bursts/", bIdx,
                                                                  "/count");
                                                        uint64_t cnt = 0u;
                                                        uint32_t off = 0u;
                                                        if (!s.ReadU64(cnt, off, StringView(bfPath, strlen(bfPath)))) {
                                                            outErr = s.GetError();
                                                            return false;
                                                        }
                                                        if (cnt == 0u || cnt > kNef1MaxParticlesHardCap) {
                                                            s.Fail(ErrorCode::InvalidArgument,
                                                                   "burst count must be positive",
                                                                   StringView(bfPath, strlen(bfPath)), off,
                                                                   em.emitterId, 0u, outDoc.assetGuid);
                                                            outErr = s.GetError();
                                                            return false;
                                                        }
                                                        b.count = static_cast<uint32_t>(cnt);
                                                        hasCount = true;
                                                    } else {
                                                        s.Fail(ErrorCode::InvalidArgument, "unknown field in burst",
                                                               StringView(bPath, strlen(bPath)), bkOff, em.emitterId,
                                                               0u, outDoc.assetGuid);
                                                        outErr = s.GetError();
                                                        return false;
                                                    }
                                                    if (!s.ConsumeChar(',')) {
                                                        break;
                                                    }
                                                }
                                            }
                                            if (!s.EndObject(StringView(bPath, strlen(bPath)))) {
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            if (!hasTime || !hasCount) {
                                                s.Fail(ErrorCode::InvalidArgument,
                                                       "burst requires both 'time' and 'count'",
                                                       StringView(bPath, strlen(bPath)), b.byteOffset, em.emitterId,
                                                       0u, outDoc.assetGuid);
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            ++em.burstCount;
                                            if (!s.ConsumeChar(',')) {
                                                break;
                                            }
                                        }
                                    }
                                    if (!s.EndArray(StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                } else if (ek == StringView("onDeath")) {
                                    MakePath1(fieldPath, "/emitters/", emIdx, "/onDeath");
                                    em.onDeath.present = true;
                                    em.onDeath.objByteOffset = s.Pos();
                                    if (!s.BeginObject(StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    KeySet dKeys;
                                    bool hasSrc = false, hasCnt = false;
                                    if (s.Peek() != '}') {
                                        for (;;) {
                                            StringView dk;
                                            uint32_t dkOff = 0u;
                                            if (!s.ReadRawString(dk, dkOff, StringView(fieldPath, strlen(fieldPath)))) {
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            if (!dKeys.TryInsert(dk)) {
                                                s.Fail(ErrorCode::InvalidEncoding, "duplicate key in onDeath",
                                                       StringView(fieldPath, strlen(fieldPath)), dkOff, em.emitterId,
                                                       0u, outDoc.assetGuid);
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            if (!s.ExpectColon(StringView(fieldPath, strlen(fieldPath)))) {
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            char dfPath[128]{};
                                            if (dk == StringView("source")) {
                                                MakePath1(dfPath, "/emitters/", emIdx, "/onDeath/source");
                                                uint64_t srcId = 0u;
                                                uint32_t off = 0u;
                                                if (!s.ReadU64(srcId, off, StringView(dfPath, strlen(dfPath)))) {
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                                if (srcId == 0u || srcId > UINT32_MAX) {
                                                    s.Fail(ErrorCode::InvalidArgument,
                                                           "onDeath.source must be non-zero uint32",
                                                           StringView(dfPath, strlen(dfPath)), off, em.emitterId, 0u,
                                                           outDoc.assetGuid);
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                                em.onDeath.sourceEmitterId = static_cast<uint32_t>(srcId);
                                                em.onDeath.sourceByteOffset = off;
                                                hasSrc = true;
                                            } else if (dk == StringView("count")) {
                                                MakePath1(dfPath, "/emitters/", emIdx, "/onDeath/count");
                                                uint64_t cnt = 0u;
                                                uint32_t off = 0u;
                                                if (!s.ReadU64(cnt, off, StringView(dfPath, strlen(dfPath)))) {
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                                if (cnt == 0u || cnt > kNef1MaxParticlesHardCap) {
                                                    s.Fail(ErrorCode::InvalidArgument,
                                                           "onDeath.count must be positive",
                                                           StringView(dfPath, strlen(dfPath)), off, em.emitterId, 0u,
                                                           outDoc.assetGuid);
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                                em.onDeath.count = static_cast<uint32_t>(cnt);
                                                hasCnt = true;
                                            } else if (dk == StringView("inheritVelocity")) {
                                                MakePath1(dfPath, "/emitters/", emIdx, "/onDeath/inheritVelocity");
                                                uint32_t off = 0u;
                                                if (!s.ReadFiniteF32(em.onDeath.inheritVelocity, off,
                                                                     StringView(dfPath, strlen(dfPath)))) {
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                            } else {
                                                s.Fail(ErrorCode::InvalidArgument, "unknown field in onDeath",
                                                       StringView(fieldPath, strlen(fieldPath)), dkOff, em.emitterId,
                                                       0u, outDoc.assetGuid);
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            if (!s.ConsumeChar(',')) {
                                                break;
                                            }
                                        }
                                    }
                                    if (!s.EndObject(StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    if (!hasSrc || !hasCnt) {
                                        s.Fail(ErrorCode::InvalidArgument, "onDeath requires 'source' and 'count'",
                                               StringView(fieldPath, strlen(fieldPath)), em.onDeath.objByteOffset,
                                               em.emitterId, 0u, outDoc.assetGuid);
                                        outErr = s.GetError();
                                        return false;
                                    }
                                } else if (ek == StringView("alpha")) {
                                    MakePath1(fieldPath, "/emitters/", emIdx, "/alpha");
                                    if (!s.BeginArray(StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    if (s.Peek() != ']') {
                                        for (;;) {
                                            if (em.alphaKeyCount >= kNef1MaxCurveKeys) {
                                                s.Fail(ErrorCode::OutOfCapacity, "alpha curve exceeds 8 keys",
                                                       StringView(fieldPath, strlen(fieldPath)), s.Pos(), em.emitterId,
                                                       em.alphaKeyCount + 1u, outDoc.assetGuid,
                                                       Nef1DiagReason::CurveValueOutOfRange, emIdx);
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            const uint32_t kIdx = em.alphaKeyCount;
                                            char kPath[128]{};
                                            MakePath2(kPath, "/emitters/", emIdx, "/alpha/", kIdx, "");
                                            Nef1AlphaKeyRow& kRow = em.alphaKeys[kIdx];
                                            ParsedAlphaKeyMeta& kMeta = em.alphaKeyMeta[kIdx];
                                            kMeta = ParsedAlphaKeyMeta{};
                                            s.SkipWs();
                                            kMeta.byteOffset = s.Pos();
                                            if (!s.ReadVec2WithRawF64(kMeta.rawAge, kMeta.rawMultiplier,
                                                                      kRow.normalizedAge, kRow.multiplier,
                                                                      StringView(kPath, strlen(kPath)))) {
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            if (kMeta.rawAge < 0.0 || kMeta.rawAge > 1.0 || kRow.normalizedAge < 0.0f ||
                                                kRow.normalizedAge > 1.0f || kMeta.rawMultiplier < 0.0 ||
                                                kRow.multiplier < 0.0f) {
                                                s.Fail(ErrorCode::InvalidArgument,
                                                       "alpha key age must be in [0,1] and multiplier >= 0",
                                                       StringView(kPath, strlen(kPath)), kMeta.byteOffset, em.emitterId,
                                                       kIdx, outDoc.assetGuid, Nef1DiagReason::CurveValueOutOfRange,
                                                       emIdx);
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            constexpr double kCurveQuantDriftWarnTol = 1e-5;
                                            if (fabs(kMeta.rawAge - static_cast<double>(kRow.normalizedAge)) >
                                                    kCurveQuantDriftWarnTol ||
                                                fabs(kMeta.rawMultiplier - static_cast<double>(kRow.multiplier)) >
                                                    kCurveQuantDriftWarnTol) {
                                                kMeta.hasQuantizationDrift = true;
                                            }
                                            ++em.alphaKeyCount;
                                            if (!s.ConsumeChar(',')) {
                                                break;
                                            }
                                        }
                                    }
                                    if (!s.EndArray(StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    if (em.alphaKeyCount < 2u) {
                                        s.Fail(ErrorCode::InvalidArgument,
                                               "alpha curve requires 2..8 keys spanning [0, 1]",
                                               StringView(fieldPath, strlen(fieldPath)), ekOff, em.emitterId,
                                               em.alphaKeyCount, outDoc.assetGuid, Nef1DiagReason::CurveEndpointInvalid,
                                               emIdx);
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    if (em.alphaKeys[0u].normalizedAge != 0.0f || em.alphaKeyMeta[0u].rawAge != 0.0) {
                                        char kPath[128]{};
                                        MakePath2(kPath, "/emitters/", emIdx, "/alpha/", 0u, "");
                                        s.Fail(ErrorCode::InvalidArgument, "alpha curve first key age must be 0",
                                               StringView(kPath, strlen(kPath)), em.alphaKeyMeta[0u].byteOffset,
                                               em.emitterId, 0u, outDoc.assetGuid, Nef1DiagReason::CurveEndpointInvalid,
                                               emIdx);
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    const uint32_t lastKi = em.alphaKeyCount - 1u;
                                    if (em.alphaKeys[lastKi].normalizedAge != 1.0f ||
                                        em.alphaKeyMeta[lastKi].rawAge != 1.0) {
                                        char kPath[128]{};
                                        MakePath2(kPath, "/emitters/", emIdx, "/alpha/", lastKi, "");
                                        s.Fail(ErrorCode::InvalidArgument, "alpha curve last key age must be 1",
                                               StringView(kPath, strlen(kPath)), em.alphaKeyMeta[lastKi].byteOffset,
                                               em.emitterId, lastKi, outDoc.assetGuid,
                                               Nef1DiagReason::CurveEndpointInvalid, emIdx);
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    for (uint32_t ki = 1u; ki < em.alphaKeyCount; ++ki) {
                                        char kPath[128]{};
                                        MakePath2(kPath, "/emitters/", emIdx, "/alpha/", ki, "");
                                        if (!(em.alphaKeyMeta[ki].rawAge > em.alphaKeyMeta[ki - 1u].rawAge)) {
                                            s.Fail(ErrorCode::InvalidArgument,
                                                   "alpha curve keys must be strictly increasing",
                                                   StringView(kPath, strlen(kPath)), em.alphaKeyMeta[ki].byteOffset,
                                                   em.emitterId, ki, outDoc.assetGuid,
                                                   Nef1DiagReason::CurveNotStrictlyIncreasing, emIdx);
                                            outErr = s.GetError();
                                            return false;
                                        }
                                        if (!(em.alphaKeys[ki].normalizedAge > em.alphaKeys[ki - 1u].normalizedAge)) {
                                            s.Fail(ErrorCode::InvalidArgument,
                                                   "alpha curve keys collapse after float32 quantization",
                                                   StringView(kPath, strlen(kPath)), em.alphaKeyMeta[ki].byteOffset,
                                                   em.emitterId, ki, outDoc.assetGuid,
                                                   Nef1DiagReason::CurveQuantizationCollapse, emIdx);
                                            outErr = s.GetError();
                                            return false;
                                        }
                                    }
                                } else if (ek == StringView("outputs")) {
                                    MakePath1(fieldPath, "/emitters/", emIdx, "/outputs");
                                    if (!s.BeginArray(StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                    hasOutputs = true;
                                    if (s.Peek() != ']') {
                                        for (;;) {
                                            if (em.outputCount >= kNef1MaxOutputsPerNode) {
                                                s.Fail(ErrorCode::OutOfCapacity, "outputs exceeds 4 per emitter",
                                                       StringView(fieldPath, strlen(fieldPath)), s.Pos(), em.emitterId,
                                                       0u, outDoc.assetGuid);
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            const uint32_t oIdx = em.outputCount;
                                            char oPath[128]{};
                                            MakePath2(oPath, "/emitters/", emIdx, "/outputs/", oIdx, "");
                                            ParsedOutput& po = em.outputs[oIdx];
                                            po = ParsedOutput{};
                                            po.objByteOffset = s.Pos();
                                            if (!s.BeginObject(StringView(oPath, strlen(oPath)))) {
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            KeySet oKeys;
                                            bool hasKind = false, hasOrder = false, hasMat = false, hasTex = false;
                                            if (s.Peek() != '}') {
                                                for (;;) {
                                                    StringView ok;
                                                    uint32_t okOff = 0u;
                                                    if (!s.ReadRawString(ok, okOff, StringView(oPath, strlen(oPath)))) {
                                                        outErr = s.GetError();
                                                        return false;
                                                    }
                                                    if (!oKeys.TryInsert(ok)) {
                                                        s.Fail(ErrorCode::InvalidEncoding, "duplicate key in output",
                                                               StringView(oPath, strlen(oPath)), okOff, em.emitterId,
                                                               0u, outDoc.assetGuid);
                                                        outErr = s.GetError();
                                                        return false;
                                                    }
                                                    if (!s.ExpectColon(StringView(oPath, strlen(oPath)))) {
                                                        outErr = s.GetError();
                                                        return false;
                                                    }
                                                    char ofPath[128]{};
                                                    if (ok == StringView("kind")) {
                                                        MakePath2(ofPath, "/emitters/", emIdx, "/outputs/", oIdx,
                                                                  "/kind");
                                                        StringView sv;
                                                        uint32_t off = 0u;
                                                        if (!s.ReadRawString(sv, off,
                                                                             StringView(ofPath, strlen(ofPath)))) {
                                                            outErr = s.GetError();
                                                            return false;
                                                        }
                                                        if (sv == StringView("quad")) {
                                                            po.kind = static_cast<uint8_t>(Nef1OutputKind::Quad);
                                                        } else if (sv == StringView("trail")) {
                                                            po.kind = static_cast<uint8_t>(Nef1OutputKind::Trail);
                                                        } else {
                                                            s.Fail(ErrorCode::InvalidArgument,
                                                                   "output kind must be 'quad' or 'trail'",
                                                                   StringView(ofPath, strlen(ofPath)), off,
                                                                   em.emitterId, 0u, outDoc.assetGuid);
                                                            outErr = s.GetError();
                                                            return false;
                                                        }
                                                        hasKind = true;
                                                    } else if (ok == StringView("order")) {
                                                        MakePath2(ofPath, "/emitters/", emIdx, "/outputs/", oIdx,
                                                                  "/order");
                                                        uint32_t off = 0u;
                                                        if (!s.ReadI32(po.localOrder, off,
                                                                       StringView(ofPath, strlen(ofPath)))) {
                                                            outErr = s.GetError();
                                                            return false;
                                                        }
                                                        hasOrder = true;
                                                    } else if (ok == StringView("material")) {
                                                        MakePath2(ofPath, "/emitters/", emIdx, "/outputs/", oIdx,
                                                                  "/material");
                                                        StringView sv;
                                                        uint32_t off = 0u;
                                                        if (!s.ReadRawString(sv, off,
                                                                             StringView(ofPath, strlen(ofPath)))) {
                                                            outErr = s.GetError();
                                                            return false;
                                                        }
                                                        if (!ParseNef1GuidHex16(sv, po.materialGuid)) {
                                                            s.Fail(ErrorCode::InvalidArgument,
                                                                   "material GUID must be non-zero 16-char hex",
                                                                   StringView(ofPath, strlen(ofPath)), off,
                                                                   em.emitterId, 0u, outDoc.assetGuid);
                                                            outErr = s.GetError();
                                                            return false;
                                                        }
                                                        po.materialByteOffset = off;
                                                        hasMat = true;
                                                    } else if (ok == StringView("texture")) {
                                                        MakePath2(ofPath, "/emitters/", emIdx, "/outputs/", oIdx,
                                                                  "/texture");
                                                        StringView sv;
                                                        uint32_t off = 0u;
                                                        if (!s.ReadRawString(sv, off,
                                                                             StringView(ofPath, strlen(ofPath)))) {
                                                            outErr = s.GetError();
                                                            return false;
                                                        }
                                                        if (!ParseNef1GuidHex16(sv, po.textureGuid)) {
                                                            s.Fail(ErrorCode::InvalidArgument,
                                                                   "texture GUID must be non-zero 16-char hex",
                                                                   StringView(ofPath, strlen(ofPath)), off,
                                                                   em.emitterId, 0u, outDoc.assetGuid);
                                                            outErr = s.GetError();
                                                            return false;
                                                        }
                                                        po.textureByteOffset = off;
                                                        hasTex = true;
                                                    } else if (ok == StringView("history")) {
                                                        MakePath2(ofPath, "/emitters/", emIdx, "/outputs/", oIdx,
                                                                  "/history");
                                                        po.history.present = true;
                                                        po.history.byteOffset = s.Pos();
                                                        if (!s.BeginObject(StringView(ofPath, strlen(ofPath)))) {
                                                            outErr = s.GetError();
                                                            return false;
                                                        }
                                                        KeySet hKeys;
                                                        bool hasCap = false, hasHLife = false, hasSp = false,
                                                             hasW = false;
                                                        if (s.Peek() != '}') {
                                                            for (;;) {
                                                                StringView hk;
                                                                uint32_t hkOff = 0u;
                                                                if (!s.ReadRawString(
                                                                        hk, hkOff,
                                                                        StringView(ofPath, strlen(ofPath)))) {
                                                                    outErr = s.GetError();
                                                                    return false;
                                                                }
                                                                if (!hKeys.TryInsert(hk)) {
                                                                    s.Fail(ErrorCode::InvalidEncoding,
                                                                           "duplicate key in history",
                                                                           StringView(ofPath, strlen(ofPath)), hkOff,
                                                                           em.emitterId, 0u, outDoc.assetGuid);
                                                                    outErr = s.GetError();
                                                                    return false;
                                                                }
                                                                if (!s.ExpectColon(
                                                                        StringView(ofPath, strlen(ofPath)))) {
                                                                    outErr = s.GetError();
                                                                    return false;
                                                                }
                                                                char hfPath[128]{};
                                                                if (hk == StringView("capacity")) {
                                                                    MakePath2(hfPath, "/emitters/", emIdx, "/outputs/",
                                                                              oIdx, "/history/capacity");
                                                                    uint64_t cap = 0u;
                                                                    uint32_t off = 0u;
                                                                    if (!s.ReadU64(cap, off,
                                                                                   StringView(hfPath,
                                                                                              strlen(hfPath)))) {
                                                                        outErr = s.GetError();
                                                                        return false;
                                                                    }
                                                                    if (cap < 2u || cap > kNef1MaxHistoryCapacity) {
                                                                        s.Fail(ErrorCode::InvalidArgument,
                                                                               "history.capacity must be in 2..32767",
                                                                               StringView(hfPath, strlen(hfPath)), off,
                                                                               em.emitterId, static_cast<uint32_t>(cap),
                                                                               outDoc.assetGuid,
                                                                               Nef1DiagReason::OutputHistoryInvalid,
                                                                               emIdx);
                                                                        outErr = s.GetError();
                                                                        return false;
                                                                    }
                                                                    po.history.capacity = static_cast<uint32_t>(cap);
                                                                    hasCap = true;
                                                                } else if (hk == StringView("spacing")) {
                                                                    MakePath2(hfPath, "/emitters/", emIdx, "/outputs/",
                                                                              oIdx, "/history/spacing");
                                                                    uint32_t off = 0u;
                                                                    if (!s.ReadFiniteF32(
                                                                            po.history.spacing, off,
                                                                            StringView(hfPath, strlen(hfPath)))) {
                                                                        outErr = s.GetError();
                                                                        return false;
                                                                    }
                                                                    if (po.history.spacing < 0.0f) {
                                                                        s.Fail(ErrorCode::InvalidArgument,
                                                                               "history.spacing must be >= 0",
                                                                               StringView(hfPath, strlen(hfPath)), off,
                                                                               em.emitterId, 0u, outDoc.assetGuid,
                                                                               Nef1DiagReason::OutputHistoryInvalid,
                                                                               emIdx);
                                                                        outErr = s.GetError();
                                                                        return false;
                                                                    }
                                                                    hasSp = true;
                                                                } else if (hk == StringView("lifetime")) {
                                                                    MakePath2(hfPath, "/emitters/", emIdx, "/outputs/",
                                                                              oIdx, "/history/lifetime");
                                                                    uint32_t off = 0u;
                                                                    if (!s.ReadExactSecondsToNs(
                                                                            po.history.lifetimeNs, off,
                                                                            StringView(hfPath, strlen(hfPath)))) {
                                                                        outErr = s.GetError();
                                                                        return false;
                                                                    }
                                                                    if (po.history.lifetimeNs == 0u) {
                                                                        s.Fail(ErrorCode::InvalidArgument,
                                                                               "history.lifetime must be > 0",
                                                                               StringView(hfPath, strlen(hfPath)), off,
                                                                               em.emitterId, 0u, outDoc.assetGuid,
                                                                               Nef1DiagReason::OutputHistoryInvalid,
                                                                               emIdx);
                                                                        outErr = s.GetError();
                                                                        return false;
                                                                    }
                                                                    hasHLife = true;
                                                                } else if (hk == StringView("width")) {
                                                                    MakePath2(hfPath, "/emitters/", emIdx, "/outputs/",
                                                                              oIdx, "/history/width");
                                                                    uint32_t off = 0u;
                                                                    if (!s.ReadFiniteF32(
                                                                            po.history.width, off,
                                                                            StringView(hfPath, strlen(hfPath)))) {
                                                                        outErr = s.GetError();
                                                                        return false;
                                                                    }
                                                                    if (!(po.history.width > 0.0f)) {
                                                                        s.Fail(ErrorCode::InvalidArgument,
                                                                               "history.width must be > 0",
                                                                               StringView(hfPath, strlen(hfPath)), off,
                                                                               em.emitterId, 0u, outDoc.assetGuid,
                                                                               Nef1DiagReason::OutputHistoryInvalid,
                                                                               emIdx);
                                                                        outErr = s.GetError();
                                                                        return false;
                                                                    }
                                                                    hasW = true;
                                                                } else if (hk == StringView("keepTail")) {
                                                                    MakePath2(hfPath, "/emitters/", emIdx, "/outputs/",
                                                                              oIdx, "/history/keepTail");
                                                                    if (!s.ReadBool(
                                                                            po.history.keepTail,
                                                                            StringView(hfPath, strlen(hfPath)))) {
                                                                        outErr = s.GetError();
                                                                        return false;
                                                                    }
                                                                } else {
                                                                    s.Fail(ErrorCode::InvalidArgument,
                                                                           "unknown field in history",
                                                                           StringView(ofPath, strlen(ofPath)), hkOff,
                                                                           em.emitterId, 0u, outDoc.assetGuid,
                                                                           Nef1DiagReason::UnknownField, emIdx);
                                                                    outErr = s.GetError();
                                                                    return false;
                                                                }
                                                                if (!s.ConsumeChar(',')) {
                                                                    break;
                                                                }
                                                            }
                                                        }
                                                        if (!s.EndObject(StringView(ofPath, strlen(ofPath)))) {
                                                            outErr = s.GetError();
                                                            return false;
                                                        }
                                                        if (!hasCap || !hasHLife || !hasSp || !hasW) {
                                                            s.Fail(ErrorCode::InvalidArgument,
                                                                   "history requires capacity, lifetime, spacing, width",
                                                                   StringView(ofPath, strlen(ofPath)),
                                                                   po.history.byteOffset, em.emitterId, 0u,
                                                                   outDoc.assetGuid);
                                                            outErr = s.GetError();
                                                            return false;
                                                        }
                                                    } else {
                                                        s.Fail(ErrorCode::InvalidArgument, "unknown field in output",
                                                               StringView(oPath, strlen(oPath)), okOff, em.emitterId,
                                                               0u, outDoc.assetGuid);
                                                        outErr = s.GetError();
                                                        return false;
                                                    }
                                                    if (!s.ConsumeChar(',')) {
                                                        break;
                                                    }
                                                }
                                            }
                                            if (!s.EndObject(StringView(oPath, strlen(oPath)))) {
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            if (!hasKind || !hasOrder || !hasMat || !hasTex) {
                                                s.Fail(ErrorCode::InvalidArgument,
                                                       "output requires kind, order, material, texture",
                                                       StringView(oPath, strlen(oPath)), po.objByteOffset,
                                                       em.emitterId, 0u, outDoc.assetGuid,
                                                       Nef1DiagReason::MissingRequiredField, emIdx);
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            if (po.materialGuid == po.textureGuid) {
                                                char tfPath[128]{};
                                                MakePath2(tfPath, "/emitters/", emIdx, "/outputs/", oIdx, "/texture");
                                                s.Fail(ErrorCode::InvalidArgument,
                                                       "output material and texture GUID cannot be identical",
                                                       StringView(tfPath, strlen(tfPath)), po.textureByteOffset,
                                                       em.emitterId, 0u, outDoc.assetGuid,
                                                       Nef1DiagReason::OutputTextureKindMismatch, emIdx);
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            if (po.kind == static_cast<uint8_t>(Nef1OutputKind::Trail) &&
                                                !po.history.present) {
                                                s.Fail(ErrorCode::InvalidArgument, "trail output requires history",
                                                       StringView(oPath, strlen(oPath)), po.objByteOffset,
                                                       em.emitterId, 0u, outDoc.assetGuid,
                                                       Nef1DiagReason::OutputHistoryInvalid, emIdx);
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            if (po.kind == static_cast<uint8_t>(Nef1OutputKind::Quad) &&
                                                po.history.present) {
                                                s.Fail(ErrorCode::InvalidArgument, "quad output forbids history",
                                                       StringView(oPath, strlen(oPath)), po.history.byteOffset,
                                                       em.emitterId, 0u, outDoc.assetGuid,
                                                       Nef1DiagReason::OutputHistoryInvalid, emIdx);
                                                outErr = s.GetError();
                                                return false;
                                            }
                                            // Check duplicate output on this emitter
                                            for (uint32_t prevO = 0u; prevO < oIdx; ++prevO) {
                                                const ParsedOutput& prev = em.outputs[prevO];
                                                if (prev.kind == po.kind && prev.localOrder == po.localOrder &&
                                                    prev.materialGuid == po.materialGuid &&
                                                    prev.textureGuid == po.textureGuid) {
                                                    s.Fail(ErrorCode::InvalidArgument, "duplicate output on emitter",
                                                           StringView(oPath, strlen(oPath)), po.objByteOffset,
                                                           em.emitterId, oIdx, outDoc.assetGuid,
                                                           Nef1DiagReason::OutputDuplicate, emIdx);
                                                    outErr = s.GetError();
                                                    return false;
                                                }
                                            }
                                            ++em.outputCount;
                                            if (!s.ConsumeChar(',')) {
                                                break;
                                            }
                                        }
                                    }
                                    if (!s.EndArray(StringView(fieldPath, strlen(fieldPath)))) {
                                        outErr = s.GetError();
                                        return false;
                                    }
                                } else {
                                    s.Fail(ErrorCode::InvalidArgument, "unknown field in emitter",
                                           StringView(emPath, strlen(emPath)), ekOff, em.emitterId, 0u,
                                           outDoc.assetGuid);
                                    outErr = s.GetError();
                                    return false;
                                }
                                if (!s.ConsumeChar(',')) {
                                    break;
                                }
                            }
                        }
                        if (!s.EndObject(StringView(emPath, strlen(emPath)))) {
                            outErr = s.GetError();
                            return false;
                        }
                        if (!hasId || !hasSpace || !hasMax || !hasLife || !hasOutputs || em.outputCount == 0u) {
                            s.Fail(ErrorCode::InvalidArgument,
                                   "emitter missing required emitterId/space/maxParticles/lifetime/outputs",
                                   StringView(emPath, strlen(emPath)), em.objByteOffset, em.emitterId, 0u,
                                   outDoc.assetGuid, Nef1DiagReason::MissingRequiredField, emIdx);
                            outErr = s.GetError();
                            return false;
                        }
                        const bool hasBursts = em.burstCount > 0u;
                        const bool hasOnDeath = em.onDeath.present;
                        if (hasBursts == hasOnDeath) {
                            s.Fail(ErrorCode::InvalidArgument,
                                   "emitter must declare either non-empty bursts or onDeath (exclusively)",
                                   StringView(emPath, strlen(emPath)), em.objByteOffset, em.emitterId, 0u,
                                   outDoc.assetGuid, Nef1DiagReason::ModuleDependencyOrderViolation, emIdx);
                            outErr = s.GetError();
                            return false;
                        }
                        ++outDoc.emitterCount;
                        s.SetDiagnosticContext(outDoc.assetGuid, 0u, UINT32_MAX);
                        if (!s.ConsumeChar(',')) {
                            break;
                        }
                    }
                }
                if (!s.EndArray(StringView("/emitters"))) {
                    outErr = s.GetError();
                    return false;
                }
            } else {
                s.Fail(ErrorCode::InvalidArgument, "unknown root field in effect JSON", StringView("/"), keyOff, 0u,
                       0u, outDoc.assetGuid);
                outErr = s.GetError();
                return false;
            }
            if (!s.ConsumeChar(',')) {
                break;
            }
        }
    }

    if (!s.EndObject(StringView("/")) || !s.ExpectEnd()) {
        outErr = s.GetError();
        return false;
    }
    if (!hasSchema || !hasGuid || !hasClock || !hasStepHz || !hasSeed || !hasMode || !hasRecovery || !hasEmitters ||
        outDoc.emitterCount == 0u) {
        s.Fail(ErrorCode::InvalidArgument, "effect JSON missing required root fields or empty emitters",
               StringView("/"), 0u, 0u, 0u, outDoc.assetGuid, Nef1DiagReason::MissingRequiredField);
        outErr = s.GetError();
        return false;
    }

    // Cross-emitter time/step overflow validation and material/texture GUID kind collision detection.
    for (uint32_t i = 0u; i < outDoc.emitterCount; ++i) {
        const ParsedEmitter& em = outDoc.emitters[i];
        uint64_t steps = 0u;
        if (!CheckedLifetimeNsToSteps(em.lifetimeNs, outDoc.stepHz, steps)) {
            char p[128]{};
            MakePath1(p, "/emitters/", i, "/lifetime");
            s.Fail(ErrorCode::OutOfCapacity, "emitter lifetime overflows step count at stepHz",
                   StringView(p, strlen(p)), em.lifetimeByteOffset, em.emitterId, outDoc.stepHz, outDoc.assetGuid,
                   Nef1DiagReason::InvalidNumericValue, i);
            outErr = s.GetError();
            return false;
        }
        for (uint32_t bi = 0u; bi < em.burstCount; ++bi) {
            uint64_t dueStep = 0u;
            uint32_t remNs = 0u;
            if (!CheckedTimeNsToDueStep(em.bursts[bi].timeNs, outDoc.stepHz, dueStep, remNs)) {
                char p[128]{};
                MakePath2(p, "/emitters/", i, "/bursts/", bi, "/time");
                s.Fail(ErrorCode::OutOfCapacity, "burst timestamp overflows step index at stepHz",
                       StringView(p, strlen(p)), em.bursts[bi].byteOffset, em.emitterId, outDoc.stepHz,
                       outDoc.assetGuid, Nef1DiagReason::InvalidNumericValue, i);
                outErr = s.GetError();
                return false;
            }
        }
        for (uint32_t oi = 0u; oi < em.outputCount; ++oi) {
            const ParsedOutput& po = em.outputs[oi];
            if (po.history.present) {
                uint64_t hSteps = 0u;
                if (!CheckedLifetimeNsToSteps(po.history.lifetimeNs, outDoc.stepHz, hSteps)) {
                    char p[128]{};
                    MakePath2(p, "/emitters/", i, "/outputs/", oi, "/history/lifetime");
                    s.Fail(ErrorCode::OutOfCapacity, "history lifetime overflows step count at stepHz",
                           StringView(p, strlen(p)), po.history.byteOffset, em.emitterId, outDoc.stepHz,
                           outDoc.assetGuid, Nef1DiagReason::OutputHistoryInvalid, i);
                    outErr = s.GetError();
                    return false;
                }
            }
            for (uint32_t j = 0u; j < outDoc.emitterCount; ++j) {
                for (uint32_t oj = 0u; oj < outDoc.emitters[j].outputCount; ++oj) {
                    if (po.textureGuid == outDoc.emitters[j].outputs[oj].materialGuid) {
                        char p[128]{};
                        MakePath2(p, "/emitters/", i, "/outputs/", oi, "/texture");
                        s.Fail(ErrorCode::InvalidArgument,
                               "texture GUID conflicts with material GUID declared elsewhere in effect",
                               StringView(p, strlen(p)), po.textureByteOffset, em.emitterId, 0u, outDoc.assetGuid,
                               Nef1DiagReason::OutputTextureKindMismatch, i);
                        outErr = s.GetError();
                        return false;
                    }
                }
            }
        }
    }

    // Graph validation: unique emitterIds, parent resolution, cycles, self-ref, cascade depth <= 2!
    for (uint32_t i = 0u; i < outDoc.emitterCount; ++i) {
        for (uint32_t j = 0u; j < i; ++j) {
            if (outDoc.emitters[j].emitterId == outDoc.emitters[i].emitterId) {
                char p[128]{};
                MakePath1(p, "/emitters/", i, "/emitterId");
                s.Fail(ErrorCode::InvalidArgument, "duplicate emitterId", StringView(p, strlen(p)),
                       outDoc.emitters[i].objByteOffset, outDoc.emitters[i].emitterId, outDoc.emitters[i].emitterId,
                       outDoc.assetGuid, Nef1DiagReason::DuplicateEmitterId, i);
                outErr = s.GetError();
                return false;
            }
        }
    }

    FixedArray<int16_t, kNef1MaxNodes> parentSrcIdx{};
    for (uint32_t i = 0u; i < outDoc.emitterCount; ++i) {
        parentSrcIdx[i] = -1;
        const ParsedEmitter& em = outDoc.emitters[i];
        if (!em.onDeath.present) {
            continue;
        }
        int16_t found = -1;
        for (uint32_t j = 0u; j < outDoc.emitterCount; ++j) {
            if (outDoc.emitters[j].emitterId == em.onDeath.sourceEmitterId) {
                found = static_cast<int16_t>(j);
                break;
            }
        }
        char p[128]{};
        MakePath1(p, "/emitters/", i, "/onDeath/source");
        if (found < 0) {
            s.Fail(ErrorCode::NotFound, "onDeath.source references unknown emitterId", StringView(p, strlen(p)),
                   em.onDeath.sourceByteOffset, em.emitterId, em.onDeath.sourceEmitterId, outDoc.assetGuid,
                   Nef1DiagReason::MissingParentEmitter, i);
            if (outDiag != nullptr) {
                outDiag->PushChainId(em.emitterId);
                outDiag->PushChainId(em.onDeath.sourceEmitterId);
            }
            outErr = s.GetError();
            return false;
        }
        if (static_cast<uint32_t>(found) == i) {
            s.Fail(ErrorCode::InvalidArgument, "self-referencing onDeath.source", StringView(p, strlen(p)),
                   em.onDeath.sourceByteOffset, em.emitterId, em.onDeath.sourceEmitterId, outDoc.assetGuid,
                   Nef1DiagReason::SelfReference, i);
            if (outDiag != nullptr) {
                outDiag->PushChainId(em.emitterId);
                outDiag->PushChainId(em.emitterId);
            }
            outErr = s.GetError();
            return false;
        }
        parentSrcIdx[i] = found;
    }

    // Cycle & cascade depth check (reporting full ID chain!)
    for (uint32_t i = 0u; i < outDoc.emitterCount; ++i) {
        if (parentSrcIdx[i] < 0) {
            continue;
        }
        FixedArray<uint32_t, kNef1MaxNodes + 1u> chain{};
        uint32_t chainLen = 0u;
        FixedArray<bool, kNef1MaxNodes> seen{};
        uint32_t cur = i;
        while (true) {
            chain[chainLen++] = outDoc.emitters[cur].emitterId;
            if (seen[cur]) {
                char p[128]{};
                MakePath1(p, "/emitters/", i, "/onDeath/source");
                s.Fail(ErrorCode::InvalidArgument, "cycle detected in onDeath dependency graph",
                       StringView(p, strlen(p)), outDoc.emitters[i].onDeath.sourceByteOffset,
                       outDoc.emitters[i].emitterId, outDoc.emitters[i].onDeath.sourceEmitterId, outDoc.assetGuid,
                       Nef1DiagReason::DependencyCycle, i);
                if (outDiag != nullptr) {
                    for (uint32_t k = 0u; k < chainLen; ++k) {
                        outDiag->PushChainId(chain[k]);
                    }
                }
                outErr = s.GetError();
                return false;
            }
            seen[cur] = true;
            if (parentSrcIdx[cur] < 0) {
                break;
            }
            cur = static_cast<uint32_t>(parentSrcIdx[cur]);
        }
        const uint32_t depth = chainLen - 1u;
        if (depth > kNef1MaxCascadeDepth) {
            char p[128]{};
            MakePath1(p, "/emitters/", i, "/onDeath/source");
            s.Fail(ErrorCode::OutOfCapacity, "onDeath cascade depth exceeds 2", StringView(p, strlen(p)),
                   outDoc.emitters[i].onDeath.sourceByteOffset, outDoc.emitters[i].emitterId,
                   outDoc.emitters[i].onDeath.sourceEmitterId, outDoc.assetGuid,
                   Nef1DiagReason::CascadeDepthExceeded, i);
            if (outDiag != nullptr) {
                for (uint32_t k = 0u; k < chainLen; ++k) {
                    outDiag->PushChainId(chain[k]);
                }
            }
            outErr = s.GetError();
            return false;
        }
    }

    return true;
}

// ============================================================================
// Binary Serialization Helpers
// ============================================================================

void PushU8(Array<uint8_t>& out, uint8_t v) noexcept { (void)out.TryPushBack(v); }

void PushU16(Array<uint8_t>& out, uint16_t v) noexcept {
    PushU8(out, static_cast<uint8_t>(v & 0xFFu));
    PushU8(out, static_cast<uint8_t>((v >> 8u) & 0xFFu));
}

void PushU32(Array<uint8_t>& out, uint32_t v) noexcept {
    PushU8(out, static_cast<uint8_t>(v & 0xFFu));
    PushU8(out, static_cast<uint8_t>((v >> 8u) & 0xFFu));
    PushU8(out, static_cast<uint8_t>((v >> 16u) & 0xFFu));
    PushU8(out, static_cast<uint8_t>((v >> 24u) & 0xFFu));
}

void PushI32(Array<uint8_t>& out, int32_t v) noexcept {
    uint32_t bits = 0u;
    memcpy(&bits, &v, sizeof(bits));
    PushU32(out, bits);
}

void PushU64(Array<uint8_t>& out, uint64_t v) noexcept {
    PushU32(out, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    PushU32(out, static_cast<uint32_t>((v >> 32u) & 0xFFFFFFFFu));
}

void PushF32(Array<uint8_t>& out, float v) noexcept {
    uint32_t bits = 0u;
    memcpy(&bits, &v, sizeof(bits));
    if (bits == 0x80000000u) {
        bits = 0u;
    }
    PushU32(out, bits);
}

void PushBytes(Array<uint8_t>& out, const uint8_t* data, size_t n) noexcept {
    for (size_t i = 0u; i < n; ++i) {
        PushU8(out, data[i]);
    }
}

[[nodiscard]] bool CheckedMulU32Local(uint32_t a, uint32_t b, uint32_t& out) noexcept {
    const uint64_t prod = static_cast<uint64_t>(a) * static_cast<uint64_t>(b);
    if (prod > UINT32_MAX) {
        return false;
    }
    out = static_cast<uint32_t>(prod);
    return true;
}

[[nodiscard]] bool CheckedAddU32Local(uint32_t a, uint32_t b, uint32_t& out) noexcept {
    if (b > UINT32_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] bool DepLessLocal(const Nef1DepRow& a, const Nef1DepRow& b) noexcept {
    if (a.guid != b.guid) {
        return a.guid < b.guid;
    }
    if (a.variant != b.variant) {
        return a.variant < b.variant;
    }
    return a.catalogKind < b.catalogKind;
}

[[nodiscard]] Sha256Digest MakeTestReflectionDigest(uint32_t outputRow, uint8_t pathBit) noexcept {
    char buf[32]{};
    const int len = snprintf(buf, sizeof(buf), "fx/%u/%u", outputRow, static_cast<unsigned>(pathBit));
    return ComputeSha256(StringView(buf, len > 0 ? static_cast<size_t>(len) : 0u));
}

struct UnionFindCompile {
    uint8_t parent[kNef1MaxNodes]{};
    void Init(uint32_t n) noexcept {
        for (uint32_t i = 0u; i < n && i < kNef1MaxNodes; ++i) {
            parent[i] = static_cast<uint8_t>(i);
        }
    }
    uint8_t Find(uint8_t x) noexcept {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    }
    void Unite(uint8_t a, uint8_t b) noexcept {
        const uint8_t ra = Find(a);
        const uint8_t rb = Find(b);
        if (ra != rb) {
            if (ra < rb) {
                parent[rb] = ra;
            } else {
                parent[ra] = rb;
            }
        }
    }
};

struct CompileScratch {
    struct TempGroup {
        uint8_t root = 0u;
        Nef1GroupRow row{};
    };
    FixedArray<Nef1DepRow, 2u * kNef1MaxOutputsPerNode * kNef1MaxNodes> depRows{};
    FixedArray<Nef1NodeRow, kNef1MaxNodes> nodes{};
    FixedArray<Nef1BurstRow, kNef1MaxBurstsPerNode * kNef1MaxNodes> bursts{};
    FixedArray<Nef1DeathEdgeRow, kNef1MaxNodes> edges{};
    FixedArray<Nef1AlphaKeyRow, kNef1MaxCurveKeys * kNef1MaxNodes> alphaKeys{};
    FixedArray<Nef1OutputRow, kNef1MaxOutputsPerNode * kNef1MaxNodes> outputs{};
    FixedArray<Nef1HistoryRow, kNef1MaxOutputsPerNode * kNef1MaxNodes> histories{};
    FixedArray<Nef1VariantRow, 3u * kNef1MaxOutputsPerNode * kNef1MaxNodes> variants{};
    FixedArray<TempGroup, kNef1MaxNodes> tempGroups{};
};

} // namespace

// ============================================================================
// Stage 1: ScanEffectSourceJson
// ============================================================================

Result<Nef1ScanResult> ScanEffectSourceJson(StringView utf8Json, uint64_t expectedGuid, AllocatorContext allocator,
                                            Nef1Diagnostic* outDiag) noexcept {
    if (outDiag != nullptr) {
        outDiag->Reset();
    }
    if (!allocator.IsValid()) {
        return Result<Nef1ScanResult>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("VFX.NEF1.Scanner"), StringView("invalid allocator"), 0u});
    }

    Unique<ParsedEffectDoc> docBox = MakeUnique<ParsedEffectDoc>(allocator);
    if (!docBox) {
        return Result<Nef1ScanResult>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("VFX.NEF1.Scanner"), StringView("OOM allocating parser doc"), 0u});
    }
    ParsedEffectDoc& doc = *docBox;
    Error err{};
    if (!ParseSourceDocument(utf8Json, expectedGuid, Nef1DiagStage::Scan, doc, outDiag, err)) {
        return Result<Nef1ScanResult>::Failure(err);
    }

    Nef1ScanResult res;
    res.m_deps = Array<Nef1ScannedDependency>(allocator);
    if (!res.m_deps.Reserve(doc.emitterCount * kNef1MaxOutputsPerNode * 2u)) {
        return Result<Nef1ScanResult>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("VFX.NEF1.Scanner"), StringView("OOM reserving scanned deps"), 0u});
    }

    for (uint32_t i = 0u; i < doc.emitterCount; ++i) {
        const ParsedEmitter& em = doc.emitters[i];
        for (uint32_t o = 0u; o < em.outputCount; ++o) {
            const ParsedOutput& po = em.outputs[o];
            Nef1ScannedDependency matDep{};
            matDep.guid = po.materialGuid;
            matDep.expectedKind = static_cast<uint16_t>(Nef1CatalogKind::Material);
            matDep.emitterId = em.emitterId;
            matDep.emitterSourceIndex = i;
            matDep.outputSourceIndex = o;
            matDep.byteOffset = po.materialByteOffset;
            MakePath2(matDep.fieldPath, "/emitters/", i, "/outputs/", o, "/material");
            (void)res.m_deps.TryPushBack(matDep);

            Nef1ScannedDependency texDep{};
            texDep.guid = po.textureGuid;
            texDep.expectedKind = static_cast<uint16_t>(Nef1CatalogKind::Texture);
            texDep.emitterId = em.emitterId;
            texDep.emitterSourceIndex = i;
            texDep.outputSourceIndex = o;
            texDep.byteOffset = po.textureByteOffset;
            MakePath2(texDep.fieldPath, "/emitters/", i, "/outputs/", o, "/texture");
            (void)res.m_deps.TryPushBack(texDep);
        }
    }

    res.m_assetGuid = doc.assetGuid;
    res.m_defaultSeed = doc.seed;
    res.m_stepHz = doc.stepHz;
    res.m_emitterCount = doc.emitterCount;
    res.m_sourceSha256 = ComputeSha256(utf8Json);
    res.m_valid = true;
    return Result<Nef1ScanResult>::Success(std::move(res));
}

// ============================================================================
// Stage 2: CompileEffectSourceToNef1
// ============================================================================

Result<Nef1CompileResult> CompileEffectSourceToNef1(StringView utf8Json, const Nef1CompileRequest& req,
                                                    AllocatorContext allocator, Nef1Diagnostic* outDiag) noexcept {
    if (outDiag != nullptr) {
        outDiag->Reset();
    }
    if (!allocator.IsValid() || req.qualityTier > 3u) {
        return Result<Nef1CompileResult>::Failure(Error{ErrorCode::InvalidArgument, StringView("VFX.NEF1.Compiler"),
                                                        StringView("invalid allocator or qualityTier"), 0u});
    }

    Unique<ParsedEffectDoc> docBox = MakeUnique<ParsedEffectDoc>(allocator);
    if (!docBox) {
        return Result<Nef1CompileResult>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("VFX.NEF1.Compiler"), StringView("OOM allocating parser doc"), 0u});
    }
    ParsedEffectDoc& doc = *docBox;
    Error err{};
    if (!ParseSourceDocument(utf8Json, req.expectedGuid, Nef1DiagStage::Compile, doc, outDiag, err)) {
        return Result<Nef1CompileResult>::Failure(err);
    }

    Unique<CompileScratch> scratchBox = MakeUnique<CompileScratch>(allocator);
    if (!scratchBox) {
        return Result<Nef1CompileResult>::Failure(Error{ErrorCode::OutOfMemory, StringView("VFX.NEF1.Compiler"),
                                                        StringView("OOM allocating compile scratch"), 0u});
    }
    CompileScratch& sc = *scratchBox;

    const uint32_t nCount = doc.emitterCount;

    // 1. Verify registered dependencies if supplied (reports exact source fieldPath & byteOffset!).
    auto findRegisteredDep = [&](uint64_t guid, uint16_t expectedKind, uint32_t& outVariant) noexcept -> bool {
        if (req.registeredDeps.IsEmpty()) {
            outVariant = req.variant;
            return true;
        }
        for (size_t i = 0u; i < req.registeredDeps.Size(); ++i) {
            const Nef1RegisteredDep& d = req.registeredDeps.Data()[i];
            if (d.guid == guid && d.catalogKind == expectedKind) {
                outVariant = d.variant;
                return true;
            }
        }
        return false;
    };

    for (uint32_t i = 0u; i < nCount; ++i) {
        const ParsedEmitter& em = doc.emitters[i];
        for (uint32_t o = 0u; o < em.outputCount; ++o) {
            const ParsedOutput& po = em.outputs[o];
            uint32_t dummyVar = 0u;
            if (!findRegisteredDep(po.materialGuid, static_cast<uint16_t>(Nef1CatalogKind::Material), dummyVar)) {
                char p[128]{};
                MakePath2(p, "/emitters/", i, "/outputs/", o, "/material");
                if (outDiag != nullptr) {
                    outDiag->Reset();
                    outDiag->code = ErrorCode::NotFound;
                    outDiag->stage = Nef1DiagStage::Compile;
                    outDiag->reason = Nef1DiagReason::UnregisteredDependency;
                    outDiag->assetGuid = doc.assetGuid;
                    outDiag->emitterId = em.emitterId;
                    outDiag->emitterSourceIndex = i;
                    outDiag->byteOffset = po.materialByteOffset;
                    outDiag->SetFieldPath(StringView(p, strlen(p)));
                    outDiag->SetMessage(StringView("material GUID not registered in dependency catalog"));
                }
                return Result<Nef1CompileResult>::Failure(Error{ErrorCode::NotFound, StringView("VFX.NEF1.Compiler"),
                                                                StringView("unregistered material GUID"),
                                                                po.materialByteOffset});
            }
            if (!findRegisteredDep(po.textureGuid, static_cast<uint16_t>(Nef1CatalogKind::Texture), dummyVar)) {
                char p[128]{};
                MakePath2(p, "/emitters/", i, "/outputs/", o, "/texture");
                if (outDiag != nullptr) {
                    outDiag->Reset();
                    outDiag->code = ErrorCode::NotFound;
                    outDiag->stage = Nef1DiagStage::Compile;
                    outDiag->reason = Nef1DiagReason::UnregisteredDependency;
                    outDiag->assetGuid = doc.assetGuid;
                    outDiag->emitterId = em.emitterId;
                    outDiag->emitterSourceIndex = i;
                    outDiag->byteOffset = po.textureByteOffset;
                    outDiag->SetFieldPath(StringView(p, strlen(p)));
                    outDiag->SetMessage(StringView("texture GUID not registered in dependency catalog"));
                }
                return Result<Nef1CompileResult>::Failure(Error{ErrorCode::NotFound, StringView("VFX.NEF1.Compiler"),
                                                                StringView("unregistered texture GUID"),
                                                                po.textureByteOffset});
            }
        }
    }

    // 2. Canonical topological sort: parent before child, tie-break ascending emitterId.
    FixedArray<int16_t, kNef1MaxNodes> parentSrc{};
    FixedArray<uint8_t, kNef1MaxNodes> inDeg{};
    for (uint32_t i = 0u; i < nCount; ++i) {
        parentSrc[i] = -1;
        inDeg[i] = 0u;
        if (doc.emitters[i].onDeath.present) {
            for (uint32_t j = 0u; j < nCount; ++j) {
                if (doc.emitters[j].emitterId == doc.emitters[i].onDeath.sourceEmitterId) {
                    parentSrc[i] = static_cast<int16_t>(j);
                    inDeg[i] = 1u;
                    break;
                }
            }
        }
    }

    FixedArray<uint32_t, kNef1MaxNodes> topoSrcIdx{}; // topoRow -> sourceIndex
    FixedArray<uint32_t, kNef1MaxNodes> srcToTopo{};  // sourceIndex -> topoRow
    FixedArray<bool, kNef1MaxNodes> used{};
    for (uint32_t t = 0u; t < nCount; ++t) {
        uint32_t best = nCount;
        for (uint32_t i = 0u; i < nCount; ++i) {
            if (!used[i] && inDeg[i] == 0u) {
                if (best == nCount || doc.emitters[i].emitterId < doc.emitters[best].emitterId) {
                    best = i;
                }
            }
        }
        used[best] = true;
        topoSrcIdx[t] = best;
        srcToTopo[best] = t;
        for (uint32_t i = 0u; i < nCount; ++i) {
            if (parentSrc[i] == static_cast<int16_t>(best) && inDeg[i] > 0u) {
                --inDeg[i];
            }
        }
    }

    // 3. Build sorted unique D table.
    auto& depRows = sc.depRows;
    uint32_t dCount = 0u;
    auto addDep = [&](uint64_t guid, uint16_t kind) noexcept -> void {
        uint32_t depVar = req.variant;
        (void)findRegisteredDep(guid, kind, depVar);
        Nef1DepRow cand{};
        cand.guid = guid;
        cand.variant = depVar;
        cand.catalogKind = kind;
        cand.reserved = 0u;
        for (uint32_t i = 0u; i < dCount; ++i) {
            if (depRows[i].guid == cand.guid && depRows[i].variant == cand.variant &&
                depRows[i].catalogKind == cand.catalogKind) {
                return;
            }
        }
        depRows[dCount++] = cand;
    };

    for (uint32_t t = 0u; t < nCount; ++t) {
        const ParsedEmitter& em = doc.emitters[topoSrcIdx[t]];
        for (uint32_t o = 0u; o < em.outputCount; ++o) {
            addDep(em.outputs[o].materialGuid, static_cast<uint16_t>(Nef1CatalogKind::Material));
            addDep(em.outputs[o].textureGuid, static_cast<uint16_t>(Nef1CatalogKind::Texture));
        }
    }
    for (uint32_t i = 0u; i < dCount; ++i) {
        for (uint32_t j = i + 1u; j < dCount; ++j) {
            if (DepLessLocal(depRows[j], depRows[i])) {
                const Nef1DepRow tmp = depRows[i];
                depRows[i] = depRows[j];
                depRows[j] = tmp;
            }
        }
    }

    auto findDepRow = [&](uint64_t guid, uint16_t kind) noexcept -> uint16_t {
        uint32_t depVar = req.variant;
        (void)findRegisteredDep(guid, kind, depVar);
        for (uint32_t i = 0u; i < dCount; ++i) {
            if (depRows[i].guid == guid && depRows[i].variant == depVar && depRows[i].catalogKind == kind) {
                return static_cast<uint16_t>(i);
            }
        }
        return 0u;
    };

    // 4. Build B, E, K, H, N (initial), O (initial) tables in topological order.
    auto& nodes = sc.nodes;
    auto& bursts = sc.bursts;
    uint32_t bCount = 0u;
    auto& edges = sc.edges;
    uint32_t eCount = 0u;
    auto& alphaKeys = sc.alphaKeys;
    uint32_t kCount = 0u;
    auto& outputs = sc.outputs;
    uint32_t oCount = 0u;
    auto& histories = sc.histories;
    uint32_t hCount = 0u;

    UnionFindCompile uf;
    uf.Init(nCount);

    for (uint32_t t = 0u; t < nCount; ++t) {
        const ParsedEmitter& em = doc.emitters[topoSrcIdx[t]];
        Nef1NodeRow& n = nodes[t];
        n = Nef1NodeRow{};
        n.emitterId = em.emitterId;
        n.space = em.space;
        n.maxParticles = em.maxParticles;
        n.dataNeeds = Nef1Need_BirthIdTime | Nef1Need_MotionInit;
        n.lifetimeNs = em.lifetimeNs;
        n.sizeX = em.sizeX;
        n.sizeY = em.sizeY;
        n.velX = em.velX;
        n.velY = em.velY;
        n.angularVelocity = em.angularVelocity;
        n.speedLimit = em.hasSpeedLimit ? em.speedLimit : 0.0f;

        if (em.hasSpeedLimit) {
            n.featureBits |= static_cast<uint8_t>(Nef1Feature_SpeedLimit);
        }

        // Bursts sorted by (firstTimeNs, authoredOrder)
        n.bursts.first = bCount;
        n.bursts.count = em.burstCount;
        FixedArray<Nef1BurstRow, kNef1MaxBurstsPerNode> localBursts{};
        for (uint32_t bi = 0u; bi < em.burstCount; ++bi) {
            localBursts[bi].firstTimeNs = em.bursts[bi].timeNs;
            localBursts[bi].count = em.bursts[bi].count;
            localBursts[bi].authoredOrder = em.bursts[bi].authoredOrder;
        }
        for (uint32_t i = 0u; i < em.burstCount; ++i) {
            for (uint32_t j = i + 1u; j < em.burstCount; ++j) {
                if (localBursts[j].firstTimeNs < localBursts[i].firstTimeNs ||
                    (localBursts[j].firstTimeNs == localBursts[i].firstTimeNs &&
                     localBursts[j].authoredOrder < localBursts[i].authoredOrder)) {
                    const Nef1BurstRow tmp = localBursts[i];
                    localBursts[i] = localBursts[j];
                    localBursts[j] = tmp;
                }
            }
        }
        for (uint32_t bi = 0u; bi < em.burstCount; ++bi) {
            bursts[bCount++] = localBursts[bi];
        }

        // Death edge
        n.deathEdges.first = eCount;
        n.deathEdges.count = em.onDeath.present ? 1u : 0u;
        if (em.onDeath.present) {
            const uint32_t pTopo = srcToTopo[static_cast<uint32_t>(parentSrc[topoSrcIdx[t]])];
            Nef1DeathEdgeRow edge{};
            edge.parentNodeRow = static_cast<uint16_t>(pTopo);
            edge.childNodeRow = static_cast<uint16_t>(t);
            edge.childCount = em.onDeath.count;
            edge.inheritVelocity = em.onDeath.inheritVelocity;
            edge.reserved = 0u;
            edges[eCount++] = edge;
            n.featureBits |= static_cast<uint8_t>(Nef1Feature_DeathInherit);
            nodes[pTopo].dataNeeds |= Nef1Need_ParentDeathSnapshot;
            uf.Unite(static_cast<uint8_t>(pTopo), static_cast<uint8_t>(t));
        }

        // Alpha curve
        n.alphaKeys.first = kCount;
        n.alphaKeys.count = em.alphaKeyCount;
        if (em.alphaKeyCount > 0u) {
            n.featureBits |= static_cast<uint8_t>(Nef1Feature_AlphaCurve);
            for (uint32_t ki = 0u; ki < em.alphaKeyCount; ++ki) {
                alphaKeys[kCount++] = em.alphaKeys[ki];
            }
        }

        // Outputs & History
        n.outputs.first = oCount;
        n.outputs.count = em.outputCount;
        for (uint32_t oi = 0u; oi < em.outputCount; ++oi) {
            const ParsedOutput& po = em.outputs[oi];
            Nef1OutputRow oRow{};
            oRow.nodeRow = static_cast<uint16_t>(t);
            oRow.kind = po.kind;
            oRow.canvas = 0u;
            oRow.localOrder = po.localOrder;
            oRow.materialDepRow = findDepRow(po.materialGuid, static_cast<uint16_t>(Nef1CatalogKind::Material));
            oRow.textureDepRow = findDepRow(po.textureGuid, static_cast<uint16_t>(Nef1CatalogKind::Texture));
            oRow.sortRule = 0u;
            oRow.paramSource = 0u;
            if (po.kind == static_cast<uint8_t>(Nef1OutputKind::Trail)) {
                oRow.historyRow = static_cast<int32_t>(hCount);
                Nef1HistoryRow hRow{};
                hRow.capacity = po.history.capacity;
                hRow.flags = po.history.keepTail ? Nef1HistoryFlag_KeepTail : Nef1HistoryFlag_None;
                hRow.lifetimeNs = po.history.lifetimeNs;
                hRow.spacing = po.history.spacing;
                hRow.width = po.history.width;
                histories[hCount++] = hRow;
                n.featureBits |= static_cast<uint8_t>(Nef1Feature_TrailHistory);
                n.dataNeeds |= Nef1Need_TrailHistory;
            } else {
                oRow.historyRow = -1;
            }
            outputs[oCount++] = oRow;
        }
    }

    // 5. Build dependency groups G sorted by minEmitterId, compute semanticCandidates & budgets.
    using TempGroup = CompileScratch::TempGroup;
    auto& tempGroups = sc.tempGroups;
    uint32_t gCount = 0u;

    for (uint32_t t = 0u; t < nCount; ++t) {
        const uint8_t root = uf.Find(static_cast<uint8_t>(t));
        uint32_t gIdx = gCount;
        for (uint32_t g = 0u; g < gCount; ++g) {
            if (tempGroups[g].root == root) {
                gIdx = g;
                break;
            }
        }
        if (gIdx == gCount) {
            tempGroups[gIdx] = TempGroup{};
            tempGroups[gIdx].root = root;
            tempGroups[gIdx].row.minEmitterId = UINT32_MAX;
            tempGroups[gIdx].row.semanticCandidates = Nef1Path_AllKnown;
            tempGroups[gIdx].row.bundledCandidates = Nef1Path_AllKnown;
            ++gCount;
        }
        Nef1GroupRow& gr = tempGroups[gIdx].row;
        const Nef1NodeRow& nr = nodes[t];
        if (nr.emitterId < gr.minEmitterId) {
            gr.minEmitterId = nr.emitterId;
        }
        gr.memberBitmap = static_cast<uint16_t>(gr.memberBitmap | (1u << t));
        if ((nr.featureBits & (Nef1Feature_SpeedLimit | Nef1Feature_DeathInherit | Nef1Feature_TrailHistory)) != 0u ||
            (nr.dataNeeds & (Nef1Need_ParentDeathSnapshot | Nef1Need_TrailHistory)) != 0u) {
            gr.semanticCandidates &= static_cast<uint8_t>(~Nef1Path_Analytic);
        }
        if (!CheckedAddU32Local(gr.maxLiveSlots, nr.maxParticles, gr.maxLiveSlots)) {
            return Result<Nef1CompileResult>::Failure(Error{ErrorCode::OutOfCapacity, StringView("VFX.NEF1.Compiler"),
                                                            StringView("group maxLiveSlots overflow"), 0u});
        }
        uint32_t burstSum = 0u;
        for (uint32_t bi = 0u; bi < nr.bursts.count; ++bi) {
            if (!CheckedAddU32Local(burstSum, bursts[nr.bursts.first + bi].count, burstSum)) {
                return Result<Nef1CompileResult>::Failure(Error{ErrorCode::OutOfCapacity,
                                                                StringView("VFX.NEF1.Compiler"),
                                                                StringView("burst sum overflow"), 0u});
            }
        }
        uint32_t strips = burstSum;
        if (nr.deathEdges.count == 1u) {
            const Nef1DeathEdgeRow& edge = edges[nr.deathEdges.first];
            if (!CheckedMulU32Local(nodes[edge.parentNodeRow].maxParticles, edge.childCount, strips)) {
                return Result<Nef1CompileResult>::Failure(Error{ErrorCode::OutOfCapacity,
                                                                StringView("VFX.NEF1.Compiler"),
                                                                StringView("cascade strip count overflow"), 0u});
            }
        }
        if (strips == 0u) {
            strips = nr.maxParticles;
        }
        for (uint32_t oi = 0u; oi < nr.outputs.count; ++oi) {
            const Nef1OutputRow& o = outputs[nr.outputs.first + oi];
            if (o.kind == static_cast<uint8_t>(Nef1OutputKind::Trail)) {
                uint32_t pts = 0u;
                if (!CheckedMulU32Local(histories[static_cast<uint32_t>(o.historyRow)].capacity, strips, pts) ||
                    !CheckedAddU32Local(gr.maxHistoryPoints, pts, gr.maxHistoryPoints)) {
                    return Result<Nef1CompileResult>::Failure(Error{ErrorCode::OutOfCapacity,
                                                                    StringView("VFX.NEF1.Compiler"),
                                                                    StringView("group history points overflow"), 0u});
                }
            }
        }
    }

    for (uint32_t e = 0u; e < eCount; ++e) {
        const Nef1DeathEdgeRow& edge = edges[e];
        const uint8_t root = uf.Find(static_cast<uint8_t>(edge.parentNodeRow));
        for (uint32_t g = 0u; g < gCount; ++g) {
            if (tempGroups[g].root == root) {
                const uint32_t pCap = nodes[edge.parentNodeRow].maxParticles;
                uint32_t reqs = 0u;
                if (!CheckedAddU32Local(tempGroups[g].row.maxParentEventsPerStep, pCap,
                                        tempGroups[g].row.maxParentEventsPerStep) ||
                    !CheckedMulU32Local(pCap, edge.childCount, reqs) ||
                    !CheckedAddU32Local(tempGroups[g].row.maxCascadeBirthRequestsPerStep, reqs,
                                        tempGroups[g].row.maxCascadeBirthRequestsPerStep)) {
                    return Result<Nef1CompileResult>::Failure(Error{ErrorCode::OutOfCapacity,
                                                                    StringView("VFX.NEF1.Compiler"),
                                                                    StringView("cascade reservation overflow"), 0u});
                }
                break;
            }
        }
    }

    for (uint32_t i = 0u; i < gCount; ++i) {
        for (uint32_t j = i + 1u; j < gCount; ++j) {
            if (tempGroups[j].row.minEmitterId < tempGroups[i].row.minEmitterId) {
                const TempGroup tmp = tempGroups[i];
                tempGroups[i] = tempGroups[j];
                tempGroups[j] = tmp;
            }
        }
    }

    for (uint32_t g = 0u; g < gCount; ++g) {
        for (uint32_t t = 0u; t < nCount; ++t) {
            if ((tempGroups[g].row.memberBitmap & (1u << t)) != 0u) {
                nodes[t].groupRow = static_cast<uint16_t>(g);
            }
        }
    }

    // 6. Variant filtering & V table generation (only write bundled candidates valid for group!).
    Nef1CompileResult result;
    result.m_excluded = Array<Nef1ExcludedCandidate>(allocator);
    (void)result.m_excluded.Reserve(gCount * 3u);

    auto findTargetVariant = [&](uint64_t matGuid, uint8_t outKind, uint8_t pathBit, uint32_t oRow,
                                 Nef1VariantRow& outV) noexcept -> bool {
        if (!req.targetVariants.IsEmpty()) {
            for (size_t i = 0u; i < req.targetVariants.Size(); ++i) {
                const Nef1TargetVariantSpec& spec = req.targetVariants.Data()[i];
                if ((spec.materialGuid == 0u || spec.materialGuid == matGuid) && spec.outputKind == outKind &&
                    spec.pathBit == pathBit) {
                    // Built-in burst kernels have no curve, history, scheduled
                    // emission or event buffers. Do not advertise a partial
                    // variant when any node would need a different kernel.
                    if (spec.layoutId == kNef1BurstLayoutV1 &&
                        (pathBit != Nef1Path_Compute || outKind != static_cast<uint8_t>(Nef1OutputKind::Quad) ||
                         nCount != 1u || oCount != 1u || bCount != 1u || kCount != 0u || hCount != 0u ||
                         eCount != 0u || bursts[0].firstTimeNs != 0u || bursts[0].count == 0u ||
                         bursts[0].count > nodes[0].maxParticles || bursts[0].count > 4096u ||
                         spec.variantDigest != Nef1BurstLayoutDigest())) {
                        continue;
                    }
                    if (spec.layoutId == kNef1TimedLayoutV1) {
                        const bool trail = outKind == static_cast<uint8_t>(Nef1OutputKind::Trail);
                        Nef1TimedWindow window{};
                        if (pathBit != Nef1Path_Compute || nCount != 1u || oCount != 1u || bCount != 1u ||
                            kCount != 0u || eCount != 0u || hCount != (trail ? 1u : 0u) ||
                            spec.variantDigest != Nef1TimedLayoutDigest() ||
                            !ResolveTimedWindow(nodes[0], bursts[0], trail ? &histories[0] : nullptr,
                                                doc.stepHz, window)) {
                            continue;
                        }
                    }
                    outV.outputRow = static_cast<uint16_t>(oRow);
                    outV.pathBit = pathBit;
                    outV.reserved = 0u;
                    outV.layoutId = spec.layoutId;
                    outV.variantDigest =
                        spec.useTestReflectionDigest ? MakeTestReflectionDigest(oRow, pathBit) : spec.variantDigest;
                    return outV.layoutId != 0u && !outV.variantDigest.IsZero();
                }
            }
            return false;
        }
        if (req.useDefaultTestReflection) {
            // Base package reflection vector per effect-cook.md §4:
            // All CPU Quad -> layout 1, Analytic Quad -> layout 2, CPU Trail -> layout 3.
            if (outKind == static_cast<uint8_t>(Nef1OutputKind::Quad)) {
                if (pathBit == Nef1Path_Cpu) {
                    outV.outputRow = static_cast<uint16_t>(oRow);
                    outV.pathBit = pathBit;
                    outV.reserved = 0u;
                    outV.layoutId = 1u;
                    outV.variantDigest = MakeTestReflectionDigest(oRow, pathBit);
                    return true;
                }
                if (pathBit == Nef1Path_Analytic) {
                    outV.outputRow = static_cast<uint16_t>(oRow);
                    outV.pathBit = pathBit;
                    outV.reserved = 0u;
                    outV.layoutId = 2u;
                    outV.variantDigest = MakeTestReflectionDigest(oRow, pathBit);
                    return true;
                }
            } else if (outKind == static_cast<uint8_t>(Nef1OutputKind::Trail) && pathBit == Nef1Path_Cpu) {
                outV.outputRow = static_cast<uint16_t>(oRow);
                outV.pathBit = pathBit;
                outV.reserved = 0u;
                outV.layoutId = 3u;
                outV.variantDigest = MakeTestReflectionDigest(oRow, pathBit);
                return true;
            }
        }
        return false;
    };

    // First compute per-group bundled candidate intersection across all outputs in that group.
    static constexpr uint8_t kPathList[3] = {Nef1Path_Cpu, Nef1Path_Analytic, Nef1Path_Compute};
    for (uint32_t g = 0u; g < gCount; ++g) {
        Nef1GroupRow& gr = tempGroups[g].row;
        uint8_t groupBundled = gr.semanticCandidates;
        for (uint32_t pi = 0u; pi < 3u; ++pi) {
            const uint8_t pb = kPathList[pi];
            if ((gr.semanticCandidates & pb) == 0u) {
                Nef1ExcludedCandidate ex{};
                ex.groupRow = g;
                ex.minEmitterId = gr.minEmitterId;
                ex.pathBit = pb;
                snprintf(ex.reason, sizeof(ex.reason), "excluded by group module/dependency semantics");
                (void)result.m_excluded.TryPushBack(ex);
                continue;
            }
            bool allOutputsHaveVariant = true;
            for (uint32_t o = 0u; o < oCount; ++o) {
                if (nodes[outputs[o].nodeRow].groupRow != g) {
                    continue;
                }
                const uint64_t matGuid = depRows[outputs[o].materialDepRow].guid;
                Nef1VariantRow tmp{};
                if (!findTargetVariant(matGuid, outputs[o].kind, pb, o, tmp)) {
                    allOutputsHaveVariant = false;
                    Nef1ExcludedCandidate ex{};
                    ex.groupRow = g;
                    ex.minEmitterId = gr.minEmitterId;
                    ex.pathBit = pb;
                    snprintf(ex.reason, sizeof(ex.reason), "missing target variant for output %u", o);
                    (void)result.m_excluded.TryPushBack(ex);
                    break;
                }
            }
            if (!allOutputsHaveVariant) {
                groupBundled &= static_cast<uint8_t>(~pb);
            }
        }
        if (groupBundled == 0u) {
            if (outDiag != nullptr) {
                outDiag->Reset();
                outDiag->code = ErrorCode::UnsupportedPlatform;
                outDiag->stage = Nef1DiagStage::Compile;
                outDiag->reason = Nef1DiagReason::OutputMissingTargetVariant;
                outDiag->assetGuid = doc.assetGuid;
                outDiag->emitterId = gr.minEmitterId;
                outDiag->SetTableName(StringView("G"));
                outDiag->rowIndex = g;
                outDiag->SetMessage(StringView("no deliverable variant path remains for dependency group"));
            }
            return Result<Nef1CompileResult>::Failure(
                Error{ErrorCode::UnsupportedPlatform, StringView("VFX.NEF1.Compiler"),
                      StringView("no deliverable variant path for dependency group"), g});
        }
        gr.bundledCandidates = groupBundled;
    }

    auto& variants = sc.variants;
    uint32_t vCount = 0u;
    for (uint32_t o = 0u; o < oCount; ++o) {
        const uint32_t g = nodes[outputs[o].nodeRow].groupRow;
        const uint8_t grpBundled = tempGroups[g].row.bundledCandidates;
        const uint64_t matGuid = depRows[outputs[o].materialDepRow].guid;
        outputs[o].variants.first = vCount;
        outputs[o].variants.count = 0u;
        outputs[o].bundledCandidates = grpBundled;
        for (uint32_t pi = 0u; pi < 3u; ++pi) {
            const uint8_t pb = kPathList[pi];
            if ((grpBundled & pb) != 0u) {
                Nef1VariantRow vr{};
                (void)findTargetVariant(matGuid, outputs[o].kind, pb, o, vr);
                variants[vCount++] = vr;
                ++outputs[o].variants.count;
            }
        }
    }

    // 7. Compute totals & check budget caps.
    uint32_t headerFeatureBits = 0u;
    for (uint32_t t = 0u; t < nCount; ++t) {
        headerFeatureBits |= static_cast<uint32_t>(nodes[t].featureBits);
    }
    uint32_t totalLiveSlots = 0u, totalHistoryPoints = 0u, totalParentEvents = 0u, totalCascadeRequests = 0u;
    for (uint32_t g = 0u; g < gCount; ++g) {
        const Nef1GroupRow& gr = tempGroups[g].row;
        if (!CheckedAddU32Local(totalLiveSlots, gr.maxLiveSlots, totalLiveSlots) ||
            !CheckedAddU32Local(totalHistoryPoints, gr.maxHistoryPoints, totalHistoryPoints) ||
            !CheckedAddU32Local(totalParentEvents, gr.maxParentEventsPerStep, totalParentEvents) ||
            !CheckedAddU32Local(totalCascadeRequests, gr.maxCascadeBirthRequestsPerStep, totalCascadeRequests)) {
            return Result<Nef1CompileResult>::Failure(Error{ErrorCode::OutOfCapacity, StringView("VFX.NEF1.Compiler"),
                                                            StringView("total capacity overflow"), 0u});
        }
    }
    const uint32_t parentLimit =
        (req.maxParentEventsLimit == 0u || req.maxParentEventsLimit > kNef1MaxParentEventsPerStep)
            ? kNef1MaxParentEventsPerStep
            : req.maxParentEventsLimit;
    if (totalParentEvents > parentLimit ||
        (req.maxLiveSlotsLimit != 0u && totalLiveSlots > req.maxLiveSlotsLimit) ||
        (req.maxHistoryPointsLimit != 0u && totalHistoryPoints > req.maxHistoryPointsLimit)) {
        const char* budgetMsg = "effect exceeds configured capacity budget";
        uint32_t badVal = totalLiveSlots;
        if (totalParentEvents > parentLimit) {
            budgetMsg = "total parent death events per step exceed configured limit";
            badVal = totalParentEvents;
        } else if (req.maxHistoryPointsLimit != 0u && totalHistoryPoints > req.maxHistoryPointsLimit) {
            budgetMsg = "total trail history points exceed configured limit";
            badVal = totalHistoryPoints;
        }
        if (outDiag != nullptr) {
            outDiag->Reset();
            outDiag->code = ErrorCode::OutOfCapacity;
            outDiag->stage = Nef1DiagStage::Compile;
            outDiag->reason = Nef1DiagReason::BudgetExceeded;
            outDiag->assetGuid = doc.assetGuid;
            outDiag->badValue = badVal;
            outDiag->SetFieldPath(StringView("/emitters"));
            outDiag->SetMessage(StringView(budgetMsg));
        }
        return Result<Nef1CompileResult>::Failure(
            Error{ErrorCode::OutOfCapacity, StringView("VFX.NEF1.Compiler"), StringView(budgetMsg), 0u});
    }

    // 8. Compute section offsets & serialize canonical NBL1 + NEF1 v1 little-endian stream.
    FixedArray<Nef1SectionRange, kNef1SectionCount> secs{};
    const uint32_t counts[kNef1SectionCount] = {gCount, nCount, bCount, eCount, kCount, oCount, hCount, dCount, vCount};
    const uint32_t rowBytes[kNef1SectionCount] = {
        kNef1RowBytesG, kNef1RowBytesN, kNef1RowBytesB, kNef1RowBytesE, kNef1RowBytesK,
        kNef1RowBytesO, kNef1RowBytesH, kNef1RowBytesD, kNef1RowBytesV,
    };
    uint32_t cursor = kNef1HeaderBytes;
    for (uint32_t s = 0u; s < kNef1SectionCount; ++s) {
        secs[s].offset = cursor;
        secs[s].count = counts[s];
        uint32_t secSize = 0u;
        if (!CheckedMulU32Local(counts[s], rowBytes[s], secSize) || !CheckedAddU32Local(cursor, secSize, cursor)) {
            return Result<Nef1CompileResult>::Failure(Error{ErrorCode::OutOfCapacity, StringView("VFX.NEF1.Compiler"),
                                                            StringView("NEF1 body size overflow"), 0u});
        }
    }
    const uint32_t totalBodyBytes = cursor;
    const uint32_t totalBlobBytes = kNbl1EnvelopeBytes + totalBodyBytes;

    result.m_nbl1Blob = Array<uint8_t>(allocator);
    if (!result.m_nbl1Blob.Reserve(totalBlobBytes)) {
        return Result<Nef1CompileResult>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("VFX.NEF1.Compiler"), StringView("OOM allocating NBL1 blob"), 0u});
    }

    // Outer NBL1 magic
    const uint8_t nbl1[4] = {'N', 'B', 'L', '1'};
    const uint8_t nef1[4] = {'N', 'E', 'F', '1'};
    PushBytes(result.m_nbl1Blob, nbl1, 4u);

    // NEF1 Header (144 B)
    PushBytes(result.m_nbl1Blob, nef1, 4u);
    PushU16(result.m_nbl1Blob, kNef1BodyVersion);
    PushU16(result.m_nbl1Blob, kNef1HeaderBytes);
    PushU32(result.m_nbl1Blob, totalBodyBytes);
    PushU16(result.m_nbl1Blob, kNef1SourceSchema);
    PushU8(result.m_nbl1Blob, req.qualityTier);
    PushU8(result.m_nbl1Blob, doc.clock);
    PushU64(result.m_nbl1Blob, doc.assetGuid);
    PushU64(result.m_nbl1Blob, doc.seed);
    PushU32(result.m_nbl1Blob, req.variant);
    PushU16(result.m_nbl1Blob, doc.stepHz);
    PushU8(result.m_nbl1Blob, doc.mode);
    PushU8(result.m_nbl1Blob, doc.recovery);
    PushU32(result.m_nbl1Blob, headerFeatureBits);
    PushU32(result.m_nbl1Blob, totalLiveSlots);
    PushU32(result.m_nbl1Blob, totalHistoryPoints);
    PushU32(result.m_nbl1Blob, totalParentEvents);
    PushU32(result.m_nbl1Blob, totalCascadeRequests);
    PushU32(result.m_nbl1Blob, 0u); // reserved0
    for (uint32_t s = 0u; s < kNef1SectionCount; ++s) {
        PushU32(result.m_nbl1Blob, secs[s].offset);
        PushU32(result.m_nbl1Blob, secs[s].count);
    }
    PushU64(result.m_nbl1Blob, 0u); // reserved1

    // G (24 B)
    for (uint32_t g = 0u; g < gCount; ++g) {
        const Nef1GroupRow& r = tempGroups[g].row;
        PushU32(result.m_nbl1Blob, r.minEmitterId);
        PushU16(result.m_nbl1Blob, r.memberBitmap);
        PushU8(result.m_nbl1Blob, r.semanticCandidates);
        PushU8(result.m_nbl1Blob, r.bundledCandidates);
        PushU32(result.m_nbl1Blob, r.maxLiveSlots);
        PushU32(result.m_nbl1Blob, r.maxHistoryPoints);
        PushU32(result.m_nbl1Blob, r.maxParentEventsPerStep);
        PushU32(result.m_nbl1Blob, r.maxCascadeBirthRequestsPerStep);
    }

    // N (80 B)
    for (uint32_t t = 0u; t < nCount; ++t) {
        const Nef1NodeRow& r = nodes[t];
        PushU32(result.m_nbl1Blob, r.emitterId);
        PushU16(result.m_nbl1Blob, r.groupRow);
        PushU8(result.m_nbl1Blob, r.space);
        PushU8(result.m_nbl1Blob, r.featureBits);
        PushU32(result.m_nbl1Blob, r.maxParticles);
        PushU32(result.m_nbl1Blob, r.dataNeeds);
        PushU64(result.m_nbl1Blob, r.lifetimeNs);
        PushF32(result.m_nbl1Blob, r.sizeX);
        PushF32(result.m_nbl1Blob, r.sizeY);
        PushF32(result.m_nbl1Blob, r.velX);
        PushF32(result.m_nbl1Blob, r.velY);
        PushF32(result.m_nbl1Blob, r.angularVelocity);
        PushF32(result.m_nbl1Blob, r.speedLimit);
        PushU32(result.m_nbl1Blob, r.bursts.first);
        PushU32(result.m_nbl1Blob, r.bursts.count);
        PushU32(result.m_nbl1Blob, r.deathEdges.first);
        PushU32(result.m_nbl1Blob, r.deathEdges.count);
        PushU32(result.m_nbl1Blob, r.alphaKeys.first);
        PushU32(result.m_nbl1Blob, r.alphaKeys.count);
        PushU32(result.m_nbl1Blob, r.outputs.first);
        PushU32(result.m_nbl1Blob, r.outputs.count);
    }

    // B (16 B)
    for (uint32_t i = 0u; i < bCount; ++i) {
        PushU64(result.m_nbl1Blob, bursts[i].firstTimeNs);
        PushU32(result.m_nbl1Blob, bursts[i].count);
        PushU32(result.m_nbl1Blob, bursts[i].authoredOrder);
    }

    // E (16 B)
    for (uint32_t i = 0u; i < eCount; ++i) {
        PushU16(result.m_nbl1Blob, edges[i].parentNodeRow);
        PushU16(result.m_nbl1Blob, edges[i].childNodeRow);
        PushU32(result.m_nbl1Blob, edges[i].childCount);
        PushF32(result.m_nbl1Blob, edges[i].inheritVelocity);
        PushU32(result.m_nbl1Blob, 0u);
    }

    // K (8 B)
    for (uint32_t i = 0u; i < kCount; ++i) {
        PushF32(result.m_nbl1Blob, alphaKeys[i].normalizedAge);
        PushF32(result.m_nbl1Blob, alphaKeys[i].multiplier);
    }

    // O (32 B)
    for (uint32_t i = 0u; i < oCount; ++i) {
        const Nef1OutputRow& r = outputs[i];
        PushU16(result.m_nbl1Blob, r.nodeRow);
        PushU8(result.m_nbl1Blob, r.kind);
        PushU8(result.m_nbl1Blob, r.canvas);
        PushI32(result.m_nbl1Blob, r.localOrder);
        PushU16(result.m_nbl1Blob, r.materialDepRow);
        PushU16(result.m_nbl1Blob, r.textureDepRow);
        PushI32(result.m_nbl1Blob, r.historyRow);
        PushU32(result.m_nbl1Blob, r.variants.first);
        PushU32(result.m_nbl1Blob, r.variants.count);
        PushU16(result.m_nbl1Blob, r.sortRule);
        PushU16(result.m_nbl1Blob, r.paramSource);
        PushU32(result.m_nbl1Blob, r.bundledCandidates);
    }

    // H (24 B)
    for (uint32_t i = 0u; i < hCount; ++i) {
        const Nef1HistoryRow& r = histories[i];
        PushU32(result.m_nbl1Blob, r.capacity);
        PushU32(result.m_nbl1Blob, r.flags);
        PushU64(result.m_nbl1Blob, r.lifetimeNs);
        PushF32(result.m_nbl1Blob, r.spacing);
        PushF32(result.m_nbl1Blob, r.width);
    }

    // D (16 B)
    result.m_emittedDeps = Array<Nef1DepRow>(allocator);
    if (!result.m_emittedDeps.Reserve(dCount)) {
        return Result<Nef1CompileResult>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("VFX.NEF1.Compiler"), StringView("OOM reserving emitted deps"), 0u});
    }
    for (uint32_t i = 0u; i < dCount; ++i) {
        const Nef1DepRow& r = depRows[i];
        PushU64(result.m_nbl1Blob, r.guid);
        PushU32(result.m_nbl1Blob, r.variant);
        PushU16(result.m_nbl1Blob, r.catalogKind);
        PushU16(result.m_nbl1Blob, 0u);
        (void)result.m_emittedDeps.TryPushBack(r);
    }

    // V (40 B)
    for (uint32_t i = 0u; i < vCount; ++i) {
        const Nef1VariantRow& r = variants[i];
        PushU16(result.m_nbl1Blob, r.outputRow);
        PushU8(result.m_nbl1Blob, r.pathBit);
        PushU8(result.m_nbl1Blob, 0u);
        PushU32(result.m_nbl1Blob, r.layoutId);
        PushBytes(result.m_nbl1Blob, r.variantDigest.bytes, 32u);
    }

    result.m_envelopeSha256 = ComputeSha256(result.m_nbl1Blob.AsSpan());
    result.m_bodySha256 = ComputeSha256(result.Nef1Body());
    result.m_planDigest64 = Fnv1a64(result.m_bodySha256.bytes, 32u);

    if (req.verifyRoundTrip) {
        Result<Nef1Plan> rb =
            ValidateAndReadNef1Envelope(result.m_nbl1Blob.AsSpan(), allocator, &result.m_envelopeSha256, outDiag);
        if (rb.IsErr()) {
            return Result<Nef1CompileResult>::Failure(rb.GetError());
        }
        if (rb.Value().PlanDigest64() != result.m_planDigest64 ||
            rb.Value().EnvelopeSha256() != result.m_envelopeSha256) {
            return Result<Nef1CompileResult>::Failure(Error{ErrorCode::InvalidState, StringView("VFX.NEF1.Compiler"),
                                                            StringView("round-trip plan digest mismatch"), 0u});
        }
        result.m_verifiedPlan = std::move(rb.Value());
    }

    result.m_valid = true;
    return Result<Nef1CompileResult>::Success(std::move(result));
}

// ============================================================================
// Stage 3: ReadbackValidateNef1
// ============================================================================

Result<Nef1Plan> ReadbackValidateNef1(Span<const uint8_t> nbl1Blob, const Nef1ReadbackRequest& req,
                                      AllocatorContext allocator, Nef1Diagnostic* outDiag) noexcept {
    Result<Nef1Plan> res = ValidateAndReadNef1Envelope(nbl1Blob, allocator, req.expectedEnvelopeSha256, outDiag);
    if (res.IsErr()) {
        return res;
    }
    const Nef1Header& hdr = res.Value().Header();
    if (req.expectedGuid != 0u && hdr.assetGuid != req.expectedGuid) {
        if (outDiag != nullptr) {
            outDiag->Reset();
            outDiag->code = ErrorCode::InvalidArgument;
            outDiag->stage = Nef1DiagStage::Readback;
            outDiag->reason = Nef1DiagReason::GuidMismatch;
            outDiag->assetGuid = hdr.assetGuid;
            outDiag->SetTableName(StringView("HEADER"));
            outDiag->byteOffset = 16u;
            outDiag->SetMessage(StringView("readback assetGuid mismatch"));
        }
        return Result<Nef1Plan>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("VFX.NEF1.Readback"), StringView("assetGuid mismatch"), 16u});
    }
    if (req.checkVariant && hdr.variant != req.expectedVariant) {
        if (outDiag != nullptr) {
            outDiag->Reset();
            outDiag->code = ErrorCode::InvalidArgument;
            outDiag->stage = Nef1DiagStage::Readback;
            outDiag->reason = Nef1DiagReason::SemanticMismatch;
            outDiag->assetGuid = hdr.assetGuid;
            outDiag->SetTableName(StringView("HEADER"));
            outDiag->byteOffset = 32u;
            outDiag->SetMessage(StringView("readback variant mismatch"));
        }
        return Result<Nef1Plan>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("VFX.NEF1.Readback"), StringView("variant mismatch"), 32u});
    }
    if (req.checkQualityTier && hdr.qualityTier != req.expectedQualityTier) {
        if (outDiag != nullptr) {
            outDiag->Reset();
            outDiag->code = ErrorCode::InvalidArgument;
            outDiag->stage = Nef1DiagStage::Readback;
            outDiag->reason = Nef1DiagReason::SemanticMismatch;
            outDiag->assetGuid = hdr.assetGuid;
            outDiag->SetTableName(StringView("HEADER"));
            outDiag->byteOffset = 14u;
            outDiag->SetMessage(StringView("readback qualityTier mismatch"));
        }
        return Result<Nef1Plan>::Failure(Error{ErrorCode::InvalidArgument, StringView("VFX.NEF1.Readback"),
                                               StringView("qualityTier mismatch"), 14u});
    }
    return res;
}

// ============================================================================
// Artist & CI Preflight Analysis + Deterministic JSON Serialization
// ============================================================================

namespace {

bool AppendStr(Array<char>& out, const char* data, size_t len) noexcept {
    if (len == 0u) {
        return true;
    }
    if (out.Size() + len > out.Capacity()) {
        size_t nextCap = out.Capacity() == 0u ? 1024u : out.Capacity() * 2u;
        while (nextCap < out.Size() + len) {
            if (nextCap > (SIZE_MAX / 2u)) {
                return false;
            }
            nextCap *= 2u;
        }
        if (!out.Reserve(nextCap)) {
            return false;
        }
    }
    for (size_t i = 0u; i < len; ++i) {
        if (!out.TryPushBack(data[i])) {
            return false;
        }
    }
    return true;
}

bool AppendLiteral(Array<char>& out, const char* lit) noexcept {
    return AppendStr(out, lit, strlen(lit));
}

bool AppendJsonEscapedString(Array<char>& out, StringView sv) noexcept {
    if (!AppendLiteral(out, "\"")) {
        return false;
    }
    for (size_t i = 0u; i < sv.Size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(sv[i]);
        if (c == '"' || c == '\\') {
            char esc[2] = {'\\', static_cast<char>(c)};
            if (!AppendStr(out, esc, 2u)) {
                return false;
            }
        } else if (c == '\n') {
            if (!AppendLiteral(out, "\\n")) return false;
        } else if (c == '\r') {
            if (!AppendLiteral(out, "\\r")) return false;
        } else if (c == '\t') {
            if (!AppendLiteral(out, "\\t")) return false;
        } else if (c < 0x20u) {
            char hex[8]{};
            const int n = snprintf(hex, sizeof(hex), "\\u%04x", static_cast<unsigned>(c));
            if (n <= 0 || !AppendStr(out, hex, static_cast<size_t>(n))) return false;
        } else {
            const char ch = static_cast<char>(c);
            if (!AppendStr(out, &ch, 1u)) return false;
        }
    }
    return AppendLiteral(out, "\"");
}

bool AppendU64(Array<char>& out, uint64_t val) noexcept {
    char buf[32]{};
    const int n = snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(val));
    return n > 0 && AppendStr(out, buf, static_cast<size_t>(n));
}

bool AppendPathBitArray(Array<char>& out, uint8_t mask) noexcept {
    if (!AppendLiteral(out, "[")) return false;
    bool first = true;
    static constexpr uint8_t kBits[3] = {Nef1Path_Cpu, Nef1Path_Analytic, Nef1Path_Compute};
    for (uint32_t i = 0u; i < 3u; ++i) {
        if ((mask & kBits[i]) != 0u) {
            if (!first && !AppendLiteral(out, ",")) return false;
            first = false;
            const char* name = Nef1PathBitName(kBits[i]);
            if (!AppendJsonEscapedString(out, StringView(name, strlen(name)))) return false;
        }
    }
    return AppendLiteral(out, "]");
}

void PushWarning(Array<Nef1AuthoringWarning>& warnings, Nef1WarningCode code, uint32_t emitterId, uint32_t byteOffset,
                 StringView fieldPath, StringView message) noexcept {
    Nef1AuthoringWarning w{};
    w.code = code;
    w.emitterId = emitterId;
    w.byteOffset = byteOffset;
    const size_t fpLen = fieldPath.Size() < (sizeof(w.fieldPath) - 1u) ? fieldPath.Size() : (sizeof(w.fieldPath) - 1u);
    if (fpLen > 0u && fieldPath.Data() != nullptr) {
        memcpy(w.fieldPath, fieldPath.Data(), fpLen);
    }
    const size_t msgLen = message.Size() < (sizeof(w.message) - 1u) ? message.Size() : (sizeof(w.message) - 1u);
    if (msgLen > 0u && message.Data() != nullptr) {
        memcpy(w.message, message.Data(), msgLen);
    }
    if (warnings.Size() == warnings.Capacity()) {
        const size_t nextCap = warnings.Capacity() == 0u ? 16u : warnings.Capacity() * 2u;
        if (!warnings.Reserve(nextCap)) {
            return;
        }
    }
    (void)warnings.TryPushBack(w);
}

} // namespace

Result<Nef1PreflightReport> PreflightEffectSourceJson(StringView utf8Json, const Nef1CompileRequest& req,
                                                      AllocatorContext allocator, Nef1Diagnostic* outDiag) noexcept {
    if (outDiag != nullptr) {
        outDiag->Reset();
    }
    if (!allocator.IsValid()) {
        return Result<Nef1PreflightReport>::Failure(Error{ErrorCode::InvalidArgument, StringView("VFX.NEF1.Preflight"),
                                                          StringView("invalid allocator"), 0u});
    }

    // Parse source document for rich source-offset authoring warnings (heap-allocated to keep WASM stack lean).
    Unique<ParsedEffectDoc> docBox = MakeUnique<ParsedEffectDoc>(allocator);
    if (!docBox) {
        return Result<Nef1PreflightReport>::Failure(Error{ErrorCode::OutOfMemory, StringView("VFX.NEF1.Preflight"),
                                                          StringView("OOM allocating parser doc"), 0u});
    }
    ParsedEffectDoc& doc = *docBox;
    Error parseErr{};
    if (!ParseSourceDocument(utf8Json, req.expectedGuid, Nef1DiagStage::Compile, doc, outDiag, parseErr)) {
        return Result<Nef1PreflightReport>::Failure(parseErr);
    }

    Nef1CompileRequest compileReq = req;
    compileReq.verifyRoundTrip = true;
    Result<Nef1CompileResult> compiled = CompileEffectSourceToNef1(utf8Json, compileReq, allocator, outDiag);
    if (compiled.IsErr()) {
        return Result<Nef1PreflightReport>::Failure(compiled.GetError());
    }

    const Nef1CompileResult& cr = compiled.Value();
    const Nef1Plan& plan = cr.VerifiedPlan();
    const Nef1BudgetReport budget = EstimateNef1PlanBudget(plan);

    Nef1PreflightReport report;
    report.m_budget = budget;
    report.m_sourceSha256 = ComputeSha256(utf8Json);
    report.m_bodySha256 = cr.BodySha256();
    report.m_envelopeSha256 = cr.EnvelopeSha256();
    report.m_blobBytes = static_cast<uint32_t>(cr.Nbl1Blob().Size());
    report.m_bodyBytes = static_cast<uint32_t>(cr.Nef1Body().Size());
    report.m_warnings = Array<Nef1AuthoringWarning>(allocator);
    report.m_excluded = Array<Nef1ExcludedCandidate>(allocator);

    const Span<const Nef1ExcludedCandidate> exSpan = cr.ExcludedCandidates();
    if (!exSpan.IsEmpty()) {
        if (!report.m_excluded.Reserve(exSpan.Size())) {
            return Result<Nef1PreflightReport>::Failure(Error{ErrorCode::OutOfMemory, StringView("VFX.NEF1.Preflight"),
                                                              StringView("OOM copying excluded candidates"), 0u});
        }
        for (size_t i = 0u; i < exSpan.Size(); ++i) {
            (void)report.m_excluded.TryPushBack(exSpan.Data()[i]);
        }
    }

    // Collect deterministic authoring & budget warnings in canonical source order.
    for (uint32_t i = 0u; i < doc.emitterCount; ++i) {
        const ParsedEmitter& em = doc.emitters[i];
        char pathBuf[128]{};

        // 1. Alpha curve float32 quantization drift warning.
        for (uint32_t ki = 0u; ki < em.alphaKeyCount; ++ki) {
            if (em.alphaKeyMeta[ki].hasQuantizationDrift) {
                MakePath2(pathBuf, "/emitters/", i, "/alpha/", ki, "");
                PushWarning(report.m_warnings, Nef1WarningCode::CurveQuantizationDrift, em.emitterId,
                            em.alphaKeyMeta[ki].byteOffset, StringView(pathBuf, strlen(pathBuf)),
                            StringView("alpha key value drifts > 1e-5 after float32 quantization"));
            }
        }

        // 2. Burst exceeds maxParticles warning (spawns will be dropped when pool fills).
        uint64_t totalBursts = 0u;
        for (uint32_t bi = 0u; bi < em.burstCount; ++bi) {
            totalBursts += em.bursts[bi].count;
            if (em.bursts[bi].count > em.maxParticles) {
                MakePath2(pathBuf, "/emitters/", i, "/bursts/", bi, "/count");
                PushWarning(report.m_warnings, Nef1WarningCode::BurstExceedsMaxParticles, em.emitterId,
                            em.bursts[bi].byteOffset, StringView(pathBuf, strlen(pathBuf)),
                            StringView("single burst count exceeds emitter maxParticles; excess spawns will drop"));
            }
        }
        if (em.burstCount > 1u && totalBursts > em.maxParticles) {
            MakePath1(pathBuf, "/emitters/", i, "/bursts");
            PushWarning(report.m_warnings, Nef1WarningCode::BurstExceedsMaxParticles, em.emitterId, em.objByteOffset,
                        StringView(pathBuf, strlen(pathBuf)),
                        StringView("cumulative burst spawns exceed maxParticles; overlapping waves may drop spawns"));
        }

        // 3. Single-step lifetime warning.
        uint64_t lifeSteps = 0u;
        if (CheckedLifetimeNsToSteps(em.lifetimeNs, doc.stepHz, lifeSteps) && lifeSteps <= 1u) {
            MakePath1(pathBuf, "/emitters/", i, "/lifetime");
            PushWarning(report.m_warnings, Nef1WarningCode::ShortLifetimeSingleStep, em.emitterId,
                        em.lifetimeByteOffset, StringView(pathBuf, strlen(pathBuf)),
                        StringView("emitter lifetime resolves to <= 1 simulation step at configured stepHz"));
        }

        // 4. Speed limit set on stationary emitter without onDeath inheritance.
        if (em.hasSpeedLimit && !em.onDeath.present && em.velX == 0.0f && em.velY == 0.0f) {
            MakePath1(pathBuf, "/emitters/", i, "/speedLimit");
            PushWarning(report.m_warnings, Nef1WarningCode::UnusedSpeedLimitSlack, em.emitterId,
                        em.speedLimitByteOffset, StringView(pathBuf, strlen(pathBuf)),
                        StringView("speedLimit is set with zero velocity and no death inheritance; disables analytic GPU path"));
        }

        // 5. High per-emitter output count warning.
        if (em.outputCount >= 3u) {
            MakePath1(pathBuf, "/emitters/", i, "/outputs");
            PushWarning(report.m_warnings, Nef1WarningCode::HighOutputCountPerEmitter, em.emitterId, em.objByteOffset,
                        StringView(pathBuf, strlen(pathBuf)),
                        StringView("emitter declares >= 3 outputs; review overdraw and draw-call multiplier"));
        }
    }

    // Group-level & effect-level warnings.
    for (uint32_t g = 0u; g < budget.groupCount; ++g) {
        const Nef1GroupBudgetEstimate& ge = budget.groups[g];
        if ((ge.semanticCandidates & Nef1Path_Analytic) == 0u) {
            PushWarning(report.m_warnings, Nef1WarningCode::AnalyticExcludedByFeature, ge.minEmitterId, 0u,
                        StringView("/emitters"),
                        StringView("dependency group excluded from analytic GPU path by speedLimit, onDeath, or trail"));
        }
        if (doc.mode == static_cast<uint8_t>(Nef1SimMode::ForceGpu) &&
            (ge.bundledCandidates & (Nef1Path_Analytic | Nef1Path_Compute)) == 0u) {
            PushWarning(report.m_warnings, Nef1WarningCode::ForceGpuWithoutBundledGpu, ge.minEmitterId, 0u,
                        StringView("/mode"),
                        StringView("mode is force_gpu but dependency group has no bundled GPU variant"));
        }
    }

    if (budget.totalMaxLiveSlots > 4096u) {
        PushWarning(report.m_warnings, Nef1WarningCode::HighLiveSlotCount, 0u, 0u, StringView("/emitters"),
                    StringView("total maxLiveSlots exceeds 4096 advisory threshold"));
    }
    if (budget.totalMaxHistoryPoints > 4096u || budget.peakCpuBytes > (UINT64_C(1024) * 1024u)) {
        PushWarning(report.m_warnings, Nef1WarningCode::LargeHistoryFootprint, 0u, 0u, StringView("/emitters"),
                    StringView("estimated peak CPU memory or trail history exceeds 1 MiB / 4096-point advisory"));
    }
    if (budget.totalMaxCascadeBirthRequestsPerStep > 64u) {
        PushWarning(report.m_warnings, Nef1WarningCode::CascadeAmplificationHigh, 0u, 0u, StringView("/emitters"),
                    StringView("cascade birth requests per step exceed 64 advisory threshold"));
    }

    report.m_valid = true;
    return Result<Nef1PreflightReport>::Success(std::move(report));
}

Result<void> FormatPreflightReportJson(const Nef1PreflightReport& report, Array<char>& outJson) noexcept {
    if (!report.IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("VFX.NEF1.Preflight"),
                                           StringView("invalid preflight report"), 0u});
    }
    outJson.Clear();

    const Nef1BudgetReport& b = report.Budget();
    char guidHex[17]{};
    char srcSha[65]{};
    char envSha[65]{};
    char bodySha[65]{};
    FormatNef1GuidHex16(b.assetGuid, guidHex);
    FormatSha256Hex(report.SourceSha256(), srcSha);
    FormatSha256Hex(report.EnvelopeSha256(), envSha);
    FormatSha256Hex(report.BodySha256(), bodySha);

    bool ok = true;
    ok = ok && AppendLiteral(outJson, "{\"ok\":true,\"assetGuid\":") &&
         AppendJsonEscapedString(outJson, StringView(guidHex, 16u));
    ok = ok && AppendLiteral(outJson, ",\"sourceSha256\":") &&
         AppendJsonEscapedString(outJson, StringView(srcSha, 64u));
    ok = ok && AppendLiteral(outJson, ",\"envelopeSha256\":") &&
         AppendJsonEscapedString(outJson, StringView(envSha, 64u));
    ok = ok && AppendLiteral(outJson, ",\"bodySha256\":") &&
         AppendJsonEscapedString(outJson, StringView(bodySha, 64u));
    ok = ok && AppendLiteral(outJson, ",\"blobBytes\":") && AppendU64(outJson, report.BlobBytes());
    ok = ok && AppendLiteral(outJson, ",\"bodyBytes\":") && AppendU64(outJson, report.BodyBytes());
    ok = ok && AppendLiteral(outJson, ",\"stepHz\":") && AppendU64(outJson, b.stepHz);
    const char* modeName = Nef1SimModeName(b.simMode);
    const char* tierName = Nef1QualityTierName(b.qualityTier);
    ok = ok && AppendLiteral(outJson, ",\"mode\":") &&
         AppendJsonEscapedString(outJson, StringView(modeName, strlen(modeName)));
    ok = ok && AppendLiteral(outJson, ",\"qualityTier\":") &&
         AppendJsonEscapedString(outJson, StringView(tierName, strlen(tierName)));
    ok = ok && AppendLiteral(outJson, ",\"emitterCount\":") && AppendU64(outJson, b.emitterCount);
    ok = ok && AppendLiteral(outJson, ",\"groupCount\":") && AppendU64(outJson, b.groupCount);
    ok = ok && AppendLiteral(outJson, ",\"outputCount\":") && AppendU64(outJson, b.outputCount);
    ok = ok && AppendLiteral(outJson, ",\"deathEdgeCount\":") && AppendU64(outJson, b.deathEdgeCount);

    ok = ok && AppendLiteral(outJson, ",\"totals\":{\"maxLiveSlots\":") && AppendU64(outJson, b.totalMaxLiveSlots);
    ok = ok && AppendLiteral(outJson, ",\"maxHistoryPoints\":") && AppendU64(outJson, b.totalMaxHistoryPoints);
    ok = ok && AppendLiteral(outJson, ",\"maxParentEventsPerStep\":") &&
         AppendU64(outJson, b.totalMaxParentEventsPerStep);
    ok = ok && AppendLiteral(outJson, ",\"maxCascadeBirthRequestsPerStep\":") &&
         AppendU64(outJson, b.totalMaxCascadeBirthRequestsPerStep);
    ok = ok && AppendLiteral(outJson, "}");

    ok = ok && AppendLiteral(outJson, ",\"estimatedPeakMemoryBytes\":{\"cpu\":") && AppendU64(outJson, b.peakCpuBytes);
    ok = ok && AppendLiteral(outJson, ",\"analytic\":") && AppendU64(outJson, b.peakAnalyticBytes);
    ok = ok && AppendLiteral(outJson, ",\"compute\":") && AppendU64(outJson, b.peakComputeBytes);
    ok = ok && AppendLiteral(outJson, ",\"planBody\":") && AppendU64(outJson, b.planBodyBytes);
    ok = ok && AppendLiteral(outJson, "}");

    ok = ok && AppendLiteral(outJson, ",\"groups\":[");
    for (uint32_t g = 0u; g < b.groupCount && ok; ++g) {
        const Nef1GroupBudgetEstimate& ge = b.groups[g];
        if (g > 0u) ok = ok && AppendLiteral(outJson, ",");
        ok = ok && AppendLiteral(outJson, "{\"groupRow\":") && AppendU64(outJson, ge.groupRow);
        ok = ok && AppendLiteral(outJson, ",\"minEmitterId\":") && AppendU64(outJson, ge.minEmitterId);
        ok = ok && AppendLiteral(outJson, ",\"memberBitmap\":") && AppendU64(outJson, ge.memberBitmap);
        ok = ok && AppendLiteral(outJson, ",\"nodeCount\":") && AppendU64(outJson, ge.nodeCount);
        ok = ok && AppendLiteral(outJson, ",\"maxLiveSlots\":") && AppendU64(outJson, ge.maxLiveSlots);
        ok = ok && AppendLiteral(outJson, ",\"maxHistoryPoints\":") && AppendU64(outJson, ge.maxHistoryPoints);
        ok = ok && AppendLiteral(outJson, ",\"maxParentEventsPerStep\":") &&
             AppendU64(outJson, ge.maxParentEventsPerStep);
        ok = ok && AppendLiteral(outJson, ",\"maxCascadeBirthRequestsPerStep\":") &&
             AppendU64(outJson, ge.maxCascadeBirthRequestsPerStep);
        ok = ok && AppendLiteral(outJson, ",\"semanticCandidates\":") &&
             AppendPathBitArray(outJson, ge.semanticCandidates);
        ok = ok && AppendLiteral(outJson, ",\"bundledCandidates\":") &&
             AppendPathBitArray(outJson, ge.bundledCandidates);
        ok = ok && AppendLiteral(outJson, ",\"peakCpuBytes\":") && AppendU64(outJson, ge.peakCpuBytes);
        ok = ok && AppendLiteral(outJson, ",\"peakAnalyticBytes\":") && AppendU64(outJson, ge.peakAnalyticBytes);
        ok = ok && AppendLiteral(outJson, ",\"peakComputeBytes\":") && AppendU64(outJson, ge.peakComputeBytes);
        ok = ok && AppendLiteral(outJson, "}");
    }
    ok = ok && AppendLiteral(outJson, "]");

    ok = ok && AppendLiteral(outJson, ",\"recommendedPathsByTier\":[");
    for (uint8_t t = 0u; t < 4u && ok; ++t) {
        const Nef1TierPathRecommendation& tr = b.tierRecommendations[t];
        const char* tName = Nef1QualityTierName(t);
        if (t > 0u) ok = ok && AppendLiteral(outJson, ",");
        ok = ok && AppendLiteral(outJson, "{\"tier\":") &&
             AppendJsonEscapedString(outJson, StringView(tName, strlen(tName)));
        ok = ok && AppendLiteral(outJson, ",\"scaledLiveSlots\":") && AppendU64(outJson, tr.scaledLiveSlots);
        ok = ok && AppendLiteral(outJson, ",\"scaledHistoryPoints\":") && AppendU64(outJson, tr.scaledHistoryPoints);
        ok = ok && AppendLiteral(outJson, ",\"estimatedCpuBytes\":") && AppendU64(outJson, tr.estimatedCpuBytes);
        ok = ok && AppendLiteral(outJson, ",\"estimatedAnalyticBytes\":") &&
             AppendU64(outJson, tr.estimatedAnalyticBytes);
        ok = ok && AppendLiteral(outJson, ",\"estimatedComputeBytes\":") &&
             AppendU64(outJson, tr.estimatedComputeBytes);
        ok = ok && AppendLiteral(outJson, ",\"allGroupsSatisfied\":") &&
             AppendLiteral(outJson, tr.allGroupsSatisfied ? "true" : "false");
        ok = ok && AppendLiteral(outJson, ",\"groupPaths\":[");
        for (uint32_t g = 0u; g < b.groupCount && ok; ++g) {
            if (g > 0u) ok = ok && AppendLiteral(outJson, ",");
            const char* pName = Nef1PathBitName(tr.recommendedGroupPaths[g]);
            ok = ok && AppendJsonEscapedString(outJson, StringView(pName, strlen(pName)));
        }
        ok = ok && AppendLiteral(outJson, "]}");
    }
    ok = ok && AppendLiteral(outJson, "]");

    ok = ok && AppendLiteral(outJson, ",\"excludedCandidates\":[");
    const Span<const Nef1ExcludedCandidate> exSpan = report.ExcludedCandidates();
    for (size_t i = 0u; i < exSpan.Size() && ok; ++i) {
        const Nef1ExcludedCandidate& ex = exSpan.Data()[i];
        const char* pName = Nef1PathBitName(ex.pathBit);
        if (i > 0u) ok = ok && AppendLiteral(outJson, ",");
        ok = ok && AppendLiteral(outJson, "{\"groupRow\":") && AppendU64(outJson, ex.groupRow);
        ok = ok && AppendLiteral(outJson, ",\"minEmitterId\":") && AppendU64(outJson, ex.minEmitterId);
        ok = ok && AppendLiteral(outJson, ",\"path\":") &&
             AppendJsonEscapedString(outJson, StringView(pName, strlen(pName)));
        ok = ok && AppendLiteral(outJson, ",\"reason\":") &&
             AppendJsonEscapedString(outJson, StringView(ex.reason, strlen(ex.reason)));
        ok = ok && AppendLiteral(outJson, "}");
    }
    ok = ok && AppendLiteral(outJson, "]");

    ok = ok && AppendLiteral(outJson, ",\"warnings\":[");
    const Span<const Nef1AuthoringWarning> wSpan = report.Warnings();
    for (size_t i = 0u; i < wSpan.Size() && ok; ++i) {
        const Nef1AuthoringWarning& w = wSpan.Data()[i];
        const char* wCode = Nef1WarningCodeName(w.code);
        if (i > 0u) ok = ok && AppendLiteral(outJson, ",");
        ok = ok && AppendLiteral(outJson, "{\"code\":") &&
             AppendJsonEscapedString(outJson, StringView(wCode, strlen(wCode)));
        ok = ok && AppendLiteral(outJson, ",\"emitterId\":") && AppendU64(outJson, w.emitterId);
        ok = ok && AppendLiteral(outJson, ",\"byteOffset\":") && AppendU64(outJson, w.byteOffset);
        ok = ok && AppendLiteral(outJson, ",\"fieldPath\":") && AppendJsonEscapedString(outJson, w.FieldPathView());
        ok = ok && AppendLiteral(outJson, ",\"message\":") && AppendJsonEscapedString(outJson, w.MessageView());
        ok = ok && AppendLiteral(outJson, "}");
    }
    ok = ok && AppendLiteral(outJson, "]}");

    if (!ok) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("VFX.NEF1.Preflight"),
                                           StringView("OOM serializing preflight JSON"), 0u});
    }
    return Result<void>::Success();
}

// ============================================================================
// Production Schema-2 Authoring Presets & NEF1 Binary Inspector Formatters
// ============================================================================

namespace {

inline constexpr const char kPresetBurstSparksJson[] = R"JSON({
  "schema": 2,
  "assetGuid": "c300000000000001",
  "clock": "visual",
  "stepHz": 60,
  "seed": 1001,
  "mode": "auto",
  "recovery": "continuous",
  "emitters": [
    {
      "emitterId": 10,
      "space": "world",
      "maxParticles": 32,
      "bursts": [
        { "time": 0, "count": 24 }
      ],
      "lifetime": 0.4,
      "size": [10, 4],
      "velocity": [0, -140],
      "speedLimit": 240,
      "alpha": [[0, 1], [0.7, 0.85], [1, 0]],
      "stretch": {
        "lengthScale": 1.25,
        "speedScale": 0.02,
        "maxStretch": 4.0
      },
      "outputs": [
        {
          "kind": "quad",
          "order": 0,
          "material": "c300000000000101",
          "texture": "c300000000000201"
        }
      ]
    },
    {
      "emitterId": 20,
      "space": "world",
      "maxParticles": 64,
      "onDeath": {
        "source": 10,
        "count": 2,
        "inheritVelocity": 0.35
      },
      "lifetime": 0.3,
      "size": [4, 4],
      "velocity": [18, 40],
      "alpha": [[0, 0.9], [1, 0]],
      "outputs": [
        {
          "kind": "quad",
          "order": 1,
          "material": "c300000000000101",
          "texture": "c300000000000202"
        }
      ]
    }
  ]
}
)JSON";

inline constexpr const char kPresetSmokePlumeJson[] = R"JSON({
  "schema": 2,
  "assetGuid": "c300000000000002",
  "clock": "visual",
  "stepHz": 60,
  "seed": 2002,
  "mode": "auto",
  "recovery": "continuous",
  "emitters": [
    {
      "emitterId": 10,
      "space": "world",
      "maxParticles": 48,
      "bursts": [
        { "time": 0, "count": 12 },
        { "time": 0.125, "count": 12 },
        { "time": 0.25, "count": 12 }
      ],
      "lifetime": 1.5,
      "size": [40, 40],
      "velocity": [0, -28],
      "angularVelocity": 0.6,
      "alpha": [[0, 0], [0.2, 0.75], [0.8, 0.45], [1, 0]],
      "flipbook": {
        "cols": 4,
        "rows": 4,
        "frameCount": 16,
        "fps": 12,
        "loop": false
      },
      "outputs": [
        {
          "kind": "quad",
          "order": 0,
          "material": "c300000000000102",
          "texture": "c300000000000203"
        }
      ]
    },
    {
      "emitterId": 20,
      "space": "world",
      "maxParticles": 16,
      "bursts": [
        { "time": 0.05, "count": 8 }
      ],
      "lifetime": 1.0,
      "size": [24, 24],
      "velocity": [6, -42],
      "alpha": [[0, 0], [0.3, 0.5], [1, 0]],
      "outputs": [
        {
          "kind": "quad",
          "order": -1,
          "material": "c300000000000102",
          "texture": "c300000000000204"
        }
      ]
    }
  ]
}
)JSON";

inline constexpr const char kPresetHitFlashJson[] = R"JSON({
  "schema": 2,
  "assetGuid": "c300000000000003",
  "clock": "visual",
  "stepHz": 120,
  "seed": 3003,
  "mode": "auto",
  "recovery": "continuous",
  "emitters": [
    {
      "emitterId": 10,
      "space": "local",
      "maxParticles": 4,
      "bursts": [
        { "time": 0, "count": 1 }
      ],
      "lifetime": 0.15,
      "size": [72, 72],
      "angularVelocity": 3.0,
      "alpha": [[0, 1], [0.35, 0.9], [1, 0]],
      "flipbook": {
        "cols": 2,
        "rows": 2,
        "frameCount": 4,
        "fps": 24,
        "loop": false
      },
      "outputs": [
        {
          "kind": "quad",
          "order": 2,
          "material": "c300000000000101",
          "texture": "c300000000000205"
        }
      ]
    },
    {
      "emitterId": 20,
      "space": "world",
      "maxParticles": 16,
      "bursts": [
        { "time": 0, "count": 12 }
      ],
      "lifetime": 0.25,
      "size": [14, 6],
      "velocity": [90, -60],
      "speedLimit": 180,
      "alpha": [[0, 1], [1, 0]],
      "stretch": {
        "lengthScale": 1.5,
        "speedScale": 0.015,
        "maxStretch": 5.0
      },
      "outputs": [
        {
          "kind": "quad",
          "order": 1,
          "material": "c300000000000101",
          "texture": "c300000000000201"
        }
      ]
    },
    {
      "emitterId": 30,
      "space": "world",
      "maxParticles": 32,
      "onDeath": {
        "source": 20,
        "count": 2,
        "inheritVelocity": 0.25
      },
      "lifetime": 0.2,
      "size": [5, 5],
      "velocity": [0, 30],
      "alpha": [[0, 0.8], [1, 0]],
      "outputs": [
        {
          "kind": "quad",
          "order": 0,
          "material": "c300000000000101",
          "texture": "c300000000000202"
        }
      ]
    }
  ]
}
)JSON";

inline constexpr const char kPresetWeaponTrailJson[] = R"JSON({
  "schema": 2,
  "assetGuid": "c300000000000004",
  "clock": "visual",
  "stepHz": 120,
  "seed": 4004,
  "mode": "auto",
  "recovery": "continuous",
  "emitters": [
    {
      "emitterId": 10,
      "space": "world",
      "maxParticles": 8,
      "bursts": [
        { "time": 0, "count": 1 }
      ],
      "lifetime": 0.35,
      "size": [12, 12],
      "velocity": [220, -40],
      "alpha": [[0, 1], [0.8, 0.7], [1, 0]],
      "outputs": [
        {
          "kind": "trail",
          "order": 0,
          "material": "c300000000000103",
          "texture": "c300000000000206",
          "history": {
            "capacity": 24,
            "spacing": 2,
            "lifetime": 0.175,
            "width": 14,
            "keepTail": true
          }
        },
        {
          "kind": "quad",
          "order": 1,
          "material": "c300000000000101",
          "texture": "c300000000000201"
        }
      ]
    },
    {
      "emitterId": 20,
      "space": "world",
      "maxParticles": 24,
      "onDeath": {
        "source": 10,
        "count": 3,
        "inheritVelocity": 0.4
      },
      "lifetime": 0.25,
      "size": [6, 3],
      "velocity": [30, 20],
      "alpha": [[0, 1], [1, 0]],
      "stretch": {
        "lengthScale": 1.1,
        "speedScale": 0.01,
        "maxStretch": 3.0
      },
      "outputs": [
        {
          "kind": "quad",
          "order": 2,
          "material": "c300000000000101",
          "texture": "c300000000000202"
        }
      ]
    }
  ]
}
)JSON";

[[nodiscard]] uint32_t CountPlanCurves(const Nef1Plan& plan) noexcept {
    uint32_t count = 0u;
    const Span<const Nef1NodeRow> nodes = plan.Nodes();
    for (size_t i = 0u; i < nodes.Size(); ++i) {
        if (nodes.Data()[i].alphaKeys.count > 0u) {
            ++count;
        }
    }
    return count;
}

[[nodiscard]] const char* Nef1RecoveryName(uint8_t recovery) noexcept {
    switch (recovery) {
        case static_cast<uint8_t>(Nef1RecoveryPolicy::Restart): return "restart";
        case static_cast<uint8_t>(Nef1RecoveryPolicy::Continuous): return "continuous";
        default: return "unknown";
    }
}

bool AppendFeatureFlagJsonArray(Array<char>& out, uint32_t featureBits) noexcept {
    if (!AppendLiteral(out, "[")) return false;
    bool first = true;
    struct FlagSpec {
        uint32_t bit;
        const char* name;
    };
    static constexpr FlagSpec kFlags[4] = {
        {Nef1Feature_AlphaCurve, "alpha_curve"},
        {Nef1Feature_SpeedLimit, "speed_limit"},
        {Nef1Feature_DeathInherit, "death_inherit"},
        {Nef1Feature_TrailHistory, "trail_history"},
    };
    for (uint32_t i = 0u; i < 4u; ++i) {
        if ((featureBits & kFlags[i].bit) != 0u) {
            if (!first && !AppendLiteral(out, ",")) return false;
            first = false;
            if (!AppendJsonEscapedString(out, StringView(kFlags[i].name, strlen(kFlags[i].name)))) return false;
        }
    }
    return AppendLiteral(out, "]");
}

bool AppendFormattedLine(Array<char>& out, const char* line) noexcept {
    return AppendStr(out, line, strlen(line));
}

} // namespace

[[nodiscard]] bool GetNef1AuthoringPresetJson(StringView presetName, StringView& outJson) noexcept {
    if (presetName == StringView("burst_sparks")) {
        outJson = StringView(kPresetBurstSparksJson, sizeof(kPresetBurstSparksJson) - 1u);
        return true;
    }
    if (presetName == StringView("smoke_plume")) {
        outJson = StringView(kPresetSmokePlumeJson, sizeof(kPresetSmokePlumeJson) - 1u);
        return true;
    }
    if (presetName == StringView("hit_flash")) {
        outJson = StringView(kPresetHitFlashJson, sizeof(kPresetHitFlashJson) - 1u);
        return true;
    }
    if (presetName == StringView("weapon_trail")) {
        outJson = StringView(kPresetWeaponTrailJson, sizeof(kPresetWeaponTrailJson) - 1u);
        return true;
    }
    return false;
}

[[nodiscard]] Result<void> FormatNef1InspectJson(const Nef1Plan& plan, size_t blobBytes, bool hasEnvelope,
                                                 Array<char>& outJson) noexcept {
    if (!plan.IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("VFX.NEF1.Inspect"),
                                           StringView("invalid NEF1 plan"), 0u});
    }
    outJson.Clear();

    const Nef1Header& hdr = plan.Header();
    const Nef1BudgetReport b = EstimateNef1PlanBudget(plan);
    const uint32_t curveCount = CountPlanCurves(plan);
    char guidHex[17]{};
    char bodySha[65]{};
    char envSha[65]{};
    FormatNef1GuidHex16(hdr.assetGuid, guidHex);
    FormatSha256Hex(plan.BodySha256(), bodySha);
    FormatSha256Hex(plan.EnvelopeSha256(), envSha);

    const char* modeName = Nef1SimModeName(hdr.mode);
    const char* tierName = Nef1QualityTierName(hdr.qualityTier);
    const char* recName = Nef1RecoveryName(hdr.recovery);

    bool ok = true;
    ok = ok && AppendLiteral(outJson, "{\"ok\":true,\"headerVersion\":") && AppendU64(outJson, hdr.bodyVersion);
    ok = ok && AppendLiteral(outJson, ",\"headerBytes\":") && AppendU64(outJson, hdr.headerSize);
    ok = ok && AppendLiteral(outJson, ",\"sourceSchema\":") && AppendU64(outJson, hdr.sourceSchema);
    ok = ok && AppendLiteral(outJson, ",\"hasEnvelope\":") && AppendLiteral(outJson, hasEnvelope ? "true" : "false");
    ok = ok && AppendLiteral(outJson, ",\"blobBytes\":") && AppendU64(outJson, blobBytes);
    ok = ok && AppendLiteral(outJson, ",\"bodyBytes\":") && AppendU64(outJson, hdr.totalBodyBytes);
    ok = ok && AppendLiteral(outJson, ",\"assetGuid\":") && AppendJsonEscapedString(outJson, StringView(guidHex, 16u));
    ok = ok && AppendLiteral(outJson, ",\"defaultSeed\":") && AppendU64(outJson, hdr.defaultSeed);
    ok = ok && AppendLiteral(outJson, ",\"variant\":") && AppendU64(outJson, hdr.variant);
    ok = ok && AppendLiteral(outJson, ",\"stepHz\":") && AppendU64(outJson, hdr.stepHz);
    ok = ok && AppendLiteral(outJson, ",\"mode\":") &&
         AppendJsonEscapedString(outJson, StringView(modeName, strlen(modeName)));
    ok = ok && AppendLiteral(outJson, ",\"recovery\":") &&
         AppendJsonEscapedString(outJson, StringView(recName, strlen(recName)));
    ok = ok && AppendLiteral(outJson, ",\"qualityTier\":") &&
         AppendJsonEscapedString(outJson, StringView(tierName, strlen(tierName)));
    ok = ok && AppendLiteral(outJson, ",\"bodySha256\":") && AppendJsonEscapedString(outJson, StringView(bodySha, 64u));
    if (hasEnvelope) {
        ok = ok && AppendLiteral(outJson, ",\"envelopeSha256\":") &&
             AppendJsonEscapedString(outJson, StringView(envSha, 64u));
    }

    ok = ok && AppendLiteral(outJson, ",\"counts\":{\"emitters\":") && AppendU64(outJson, plan.Nodes().Size());
    ok = ok && AppendLiteral(outJson, ",\"groups\":") && AppendU64(outJson, plan.Groups().Size());
    ok = ok && AppendLiteral(outJson, ",\"outputs\":") && AppendU64(outJson, plan.Outputs().Size());
    ok = ok && AppendLiteral(outJson, ",\"curves\":") && AppendU64(outJson, curveCount);
    ok = ok && AppendLiteral(outJson, ",\"alphaKeys\":") && AppendU64(outJson, plan.AlphaKeys().Size());
    ok = ok && AppendLiteral(outJson, ",\"bursts\":") && AppendU64(outJson, plan.Bursts().Size());
    ok = ok && AppendLiteral(outJson, ",\"cascades\":") && AppendU64(outJson, plan.DeathEdges().Size());
    ok = ok && AppendLiteral(outJson, ",\"histories\":") && AppendU64(outJson, plan.Histories().Size());
    ok = ok && AppendLiteral(outJson, ",\"deps\":") && AppendU64(outJson, plan.Deps().Size());
    ok = ok && AppendLiteral(outJson, ",\"variants\":") && AppendU64(outJson, plan.Variants().Size());
    ok = ok && AppendLiteral(outJson, "}");

    ok = ok && AppendLiteral(outJson, ",\"featureFlags\":{\"mask\":") && AppendU64(outJson, hdr.featureBits);
    ok = ok && AppendLiteral(outJson, ",\"names\":") && AppendFeatureFlagJsonArray(outJson, hdr.featureBits);
    ok = ok && AppendLiteral(outJson, "}");

    ok = ok && AppendLiteral(outJson, ",\"totals\":{\"maxLiveSlots\":") && AppendU64(outJson, b.totalMaxLiveSlots);
    ok = ok && AppendLiteral(outJson, ",\"maxHistoryPoints\":") && AppendU64(outJson, b.totalMaxHistoryPoints);
    ok = ok && AppendLiteral(outJson, ",\"maxParentEventsPerStep\":") &&
         AppendU64(outJson, b.totalMaxParentEventsPerStep);
    ok = ok && AppendLiteral(outJson, ",\"maxCascadeBirthRequestsPerStep\":") &&
         AppendU64(outJson, b.totalMaxCascadeBirthRequestsPerStep);
    ok = ok && AppendLiteral(outJson, "}");

    ok = ok && AppendLiteral(outJson, ",\"estimatedPeakMemoryBytes\":{\"cpu\":") && AppendU64(outJson, b.peakCpuBytes);
    ok = ok && AppendLiteral(outJson, ",\"analytic\":") && AppendU64(outJson, b.peakAnalyticBytes);
    ok = ok && AppendLiteral(outJson, ",\"compute\":") && AppendU64(outJson, b.peakComputeBytes);
    ok = ok && AppendLiteral(outJson, ",\"planBody\":") && AppendU64(outJson, b.planBodyBytes);
    ok = ok && AppendLiteral(outJson, "}");

    ok = ok && AppendLiteral(outJson, ",\"groups\":[");
    for (uint32_t g = 0u; g < b.groupCount && ok; ++g) {
        const Nef1GroupBudgetEstimate& ge = b.groups[g];
        if (g > 0u) ok = ok && AppendLiteral(outJson, ",");
        ok = ok && AppendLiteral(outJson, "{\"groupRow\":") && AppendU64(outJson, ge.groupRow);
        ok = ok && AppendLiteral(outJson, ",\"minEmitterId\":") && AppendU64(outJson, ge.minEmitterId);
        ok = ok && AppendLiteral(outJson, ",\"nodeCount\":") && AppendU64(outJson, ge.nodeCount);
        ok = ok && AppendLiteral(outJson, ",\"maxLiveSlots\":") && AppendU64(outJson, ge.maxLiveSlots);
        ok = ok && AppendLiteral(outJson, ",\"maxHistoryPoints\":") && AppendU64(outJson, ge.maxHistoryPoints);
        ok = ok && AppendLiteral(outJson, ",\"semanticCandidates\":") &&
             AppendPathBitArray(outJson, ge.semanticCandidates);
        ok = ok && AppendLiteral(outJson, ",\"bundledCandidates\":") &&
             AppendPathBitArray(outJson, ge.bundledCandidates);
        ok = ok && AppendLiteral(outJson, ",\"peakCpuBytes\":") && AppendU64(outJson, ge.peakCpuBytes);
        ok = ok && AppendLiteral(outJson, ",\"peakAnalyticBytes\":") && AppendU64(outJson, ge.peakAnalyticBytes);
        ok = ok && AppendLiteral(outJson, ",\"peakComputeBytes\":") && AppendU64(outJson, ge.peakComputeBytes);
        ok = ok && AppendLiteral(outJson, "}");
    }
    ok = ok && AppendLiteral(outJson, "]");

    ok = ok && AppendLiteral(outJson, ",\"recommendedPathsByTier\":[");
    for (uint8_t t = 0u; t < 4u && ok; ++t) {
        const Nef1TierPathRecommendation& tr = b.tierRecommendations[t];
        const char* tName = Nef1QualityTierName(t);
        if (t > 0u) ok = ok && AppendLiteral(outJson, ",");
        ok = ok && AppendLiteral(outJson, "{\"tier\":") &&
             AppendJsonEscapedString(outJson, StringView(tName, strlen(tName)));
        ok = ok && AppendLiteral(outJson, ",\"scaledLiveSlots\":") && AppendU64(outJson, tr.scaledLiveSlots);
        ok = ok && AppendLiteral(outJson, ",\"scaledHistoryPoints\":") && AppendU64(outJson, tr.scaledHistoryPoints);
        ok = ok && AppendLiteral(outJson, ",\"estimatedCpuBytes\":") && AppendU64(outJson, tr.estimatedCpuBytes);
        ok = ok && AppendLiteral(outJson, ",\"estimatedAnalyticBytes\":") &&
             AppendU64(outJson, tr.estimatedAnalyticBytes);
        ok = ok && AppendLiteral(outJson, ",\"estimatedComputeBytes\":") &&
             AppendU64(outJson, tr.estimatedComputeBytes);
        ok = ok && AppendLiteral(outJson, ",\"allGroupsSatisfied\":") &&
             AppendLiteral(outJson, tr.allGroupsSatisfied ? "true" : "false");
        ok = ok && AppendLiteral(outJson, ",\"groupPaths\":[");
        for (uint32_t g = 0u; g < b.groupCount && ok; ++g) {
            if (g > 0u) ok = ok && AppendLiteral(outJson, ",");
            const char* pName = Nef1PathBitName(tr.recommendedGroupPaths[g]);
            ok = ok && AppendJsonEscapedString(outJson, StringView(pName, strlen(pName)));
        }
        ok = ok && AppendLiteral(outJson, "]}");
    }
    ok = ok && AppendLiteral(outJson, "]}");

    if (!ok) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("VFX.NEF1.Inspect"),
                                           StringView("OOM serializing NEF1 inspect JSON"), 0u});
    }
    return Result<void>::Success();
}

[[nodiscard]] Result<void> FormatNef1InspectText(const Nef1Plan& plan, size_t blobBytes, bool hasEnvelope,
                                                 Array<char>& outText) noexcept {
    if (!plan.IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("VFX.NEF1.Inspect"),
                                           StringView("invalid NEF1 plan"), 0u});
    }
    outText.Clear();

    const Nef1Header& hdr = plan.Header();
    const Nef1BudgetReport b = EstimateNef1PlanBudget(plan);
    const uint32_t curveCount = CountPlanCurves(plan);
    char guidHex[17]{};
    char bodySha[65]{};
    char envSha[65]{};
    FormatNef1GuidHex16(hdr.assetGuid, guidHex);
    FormatSha256Hex(plan.BodySha256(), bodySha);
    FormatSha256Hex(plan.EnvelopeSha256(), envSha);

    char line[384]{};
    bool ok = AppendLiteral(outText, "NEF1 Binary Summary\n");

    snprintf(line, sizeof(line),
             "  Header Version : %u (schema=%u, headerBytes=%u, bodyBytes=%u, blobBytes=%llu, envelope=%s)\n",
             static_cast<unsigned>(hdr.bodyVersion), static_cast<unsigned>(hdr.sourceSchema),
             static_cast<unsigned>(hdr.headerSize), hdr.totalBodyBytes, static_cast<unsigned long long>(blobBytes),
             hasEnvelope ? "NBL1" : "raw");
    ok = ok && AppendFormattedLine(outText, line);

    snprintf(line, sizeof(line),
             "  Asset GUID     : %s (seed=%llu, variant=%u, tier=%s, stepHz=%u, mode=%s, recovery=%s)\n", guidHex,
             static_cast<unsigned long long>(hdr.defaultSeed), hdr.variant, Nef1QualityTierName(hdr.qualityTier),
             static_cast<unsigned>(hdr.stepHz), Nef1SimModeName(hdr.mode), Nef1RecoveryName(hdr.recovery));
    ok = ok && AppendFormattedLine(outText, line);

    snprintf(line, sizeof(line), "  Body SHA-256   : %s\n", bodySha);
    ok = ok && AppendFormattedLine(outText, line);
    if (hasEnvelope) {
        snprintf(line, sizeof(line), "  Envelope SHA256: %s\n", envSha);
        ok = ok && AppendFormattedLine(outText, line);
    }

    snprintf(line, sizeof(line),
             "  Counts         : emitters=%u groups=%u outputs=%u curves=%u (alphaKeys=%u) bursts=%u cascades=%u "
             "histories=%u deps=%u variants=%u\n",
             static_cast<unsigned>(plan.Nodes().Size()), static_cast<unsigned>(plan.Groups().Size()),
             static_cast<unsigned>(plan.Outputs().Size()), curveCount, static_cast<unsigned>(plan.AlphaKeys().Size()),
             static_cast<unsigned>(plan.Bursts().Size()), static_cast<unsigned>(plan.DeathEdges().Size()),
             static_cast<unsigned>(plan.Histories().Size()), static_cast<unsigned>(plan.Deps().Size()),
             static_cast<unsigned>(plan.Variants().Size()));
    ok = ok && AppendFormattedLine(outText, line);

    snprintf(line, sizeof(line), "  Feature Flags  : 0x%08x [", hdr.featureBits);
    ok = ok && AppendFormattedLine(outText, line);
    {
        bool firstFlag = true;
        struct FlagSpec {
            uint32_t bit;
            const char* name;
        };
        static constexpr FlagSpec kFlags[4] = {
            {Nef1Feature_AlphaCurve, "alpha_curve"},
            {Nef1Feature_SpeedLimit, "speed_limit"},
            {Nef1Feature_DeathInherit, "death_inherit"},
            {Nef1Feature_TrailHistory, "trail_history"},
        };
        for (uint32_t i = 0u; i < 4u && ok; ++i) {
            if ((hdr.featureBits & kFlags[i].bit) != 0u) {
                if (!firstFlag) ok = ok && AppendLiteral(outText, ", ");
                firstFlag = false;
                ok = ok && AppendLiteral(outText, kFlags[i].name);
            }
        }
        if (firstFlag) {
            ok = ok && AppendLiteral(outText, "none");
        }
    }
    ok = ok && AppendLiteral(outText, "]\n");

    snprintf(line, sizeof(line),
             "  Capacities     : maxLiveSlots=%u maxHistoryPoints=%u maxParentEvents=%u maxCascadeBirths=%u\n",
             b.totalMaxLiveSlots, b.totalMaxHistoryPoints, b.totalMaxParentEventsPerStep,
             b.totalMaxCascadeBirthRequestsPerStep);
    ok = ok && AppendFormattedLine(outText, line);

    snprintf(line, sizeof(line), "  Peak Memory (B): cpu=%llu analytic=%llu compute=%llu planBody=%llu\n",
             static_cast<unsigned long long>(b.peakCpuBytes), static_cast<unsigned long long>(b.peakAnalyticBytes),
             static_cast<unsigned long long>(b.peakComputeBytes), static_cast<unsigned long long>(b.planBodyBytes));
    ok = ok && AppendFormattedLine(outText, line);

    ok = ok && AppendLiteral(outText, "  Recommended Paths by Tier:\n");
    for (uint8_t t = 0u; t < 4u && ok; ++t) {
        const Nef1TierPathRecommendation& tr = b.tierRecommendations[t];
        snprintf(line, sizeof(line), "    %-7s : [", Nef1QualityTierName(t));
        ok = ok && AppendFormattedLine(outText, line);
        for (uint32_t g = 0u; g < b.groupCount && ok; ++g) {
            if (g > 0u) ok = ok && AppendLiteral(outText, ", ");
            ok = ok && AppendLiteral(outText, Nef1PathBitName(tr.recommendedGroupPaths[g]));
        }
        snprintf(line, sizeof(line),
                 "] (satisfied=%s, liveSlots=%u, historyPts=%u, cpu=%lluB, analytic=%lluB, compute=%lluB)\n",
                 tr.allGroupsSatisfied ? "yes" : "no", tr.scaledLiveSlots, tr.scaledHistoryPoints,
                 static_cast<unsigned long long>(tr.estimatedCpuBytes),
                 static_cast<unsigned long long>(tr.estimatedAnalyticBytes),
                 static_cast<unsigned long long>(tr.estimatedComputeBytes));
        ok = ok && AppendFormattedLine(outText, line);
    }

    if (!ok) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("VFX.NEF1.Inspect"),
                                           StringView("OOM formatting NEF1 inspect summary"), 0u});
    }
    return Result<void>::Success();
}

} // namespace nova::vfx
