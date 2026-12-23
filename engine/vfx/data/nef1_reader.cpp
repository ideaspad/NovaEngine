#include "nef1_format.hpp"

#include <math.h>
#include <utility>

#include "hash/hash.hpp"

namespace nova::vfx {

namespace {

inline constexpr uint32_t kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

[[nodiscard]] inline uint32_t Rotr32(uint32_t x, uint32_t n) noexcept {
    return (x >> n) | (x << (32u - n));
}

struct Sha256State {
    uint32_t h[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    uint8_t block[64]{};
    uint32_t blockLen = 0u;
    uint64_t totalBits = 0u;

    void ProcessBlock(const uint8_t b[64]) noexcept {
        uint32_t w[64]{};
        for (uint32_t i = 0u; i < 16u; ++i) {
            w[i] = (static_cast<uint32_t>(b[i * 4u + 0u]) << 24u) |
                   (static_cast<uint32_t>(b[i * 4u + 1u]) << 16u) |
                   (static_cast<uint32_t>(b[i * 4u + 2u]) << 8u) |
                   static_cast<uint32_t>(b[i * 4u + 3u]);
        }
        for (uint32_t i = 16u; i < 64u; ++i) {
            const uint32_t s0 = Rotr32(w[i - 15u], 7u) ^ Rotr32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3u);
            const uint32_t s1 = Rotr32(w[i - 2u], 17u) ^ Rotr32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10u);
            w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
        }

        uint32_t a = h[0], bb = h[1], c = h[2], d = h[3];
        uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];

        for (uint32_t i = 0u; i < 64u; ++i) {
            const uint32_t S1 = Rotr32(e, 6u) ^ Rotr32(e, 11u) ^ Rotr32(e, 25u);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = hh + S1 + ch + kSha256K[i] + w[i];
            const uint32_t S0 = Rotr32(a, 2u) ^ Rotr32(a, 13u) ^ Rotr32(a, 22u);
            const uint32_t maj = (a & bb) ^ (a & c) ^ (bb & c);
            const uint32_t temp2 = S0 + maj;

            hh = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = bb;
            bb = a;
            a = temp1 + temp2;
        }

        h[0] += a;
        h[1] += bb;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    }

    void Update(const uint8_t* data, size_t size) noexcept {
        if (data == nullptr || size == 0u) {
            return;
        }
        totalBits += static_cast<uint64_t>(size) * 8u;
        size_t pos = 0u;
        if (blockLen > 0u) {
            const size_t take = (64u - blockLen) < size ? (64u - blockLen) : size;
            memcpy(block + blockLen, data, take);
            blockLen += static_cast<uint32_t>(take);
            pos += take;
            if (blockLen == 64u) {
                ProcessBlock(block);
                blockLen = 0u;
            }
        }
        while (pos + 64u <= size) {
            ProcessBlock(data + pos);
            pos += 64u;
        }
        if (pos < size) {
            const size_t rem = size - pos;
            memcpy(block, data + pos, rem);
            blockLen = static_cast<uint32_t>(rem);
        }
    }

    Sha256Digest Finalize() noexcept {
        block[blockLen++] = 0x80u;
        if (blockLen > 56u) {
            while (blockLen < 64u) {
                block[blockLen++] = 0u;
            }
            ProcessBlock(block);
            blockLen = 0u;
        }
        while (blockLen < 56u) {
            block[blockLen++] = 0u;
        }
        for (uint32_t i = 0u; i < 8u; ++i) {
            block[56u + i] = static_cast<uint8_t>((totalBits >> ((7u - i) * 8u)) & 0xFFu);
        }
        ProcessBlock(block);

        Sha256Digest out{};
        for (uint32_t i = 0u; i < 8u; ++i) {
            out.bytes[i * 4u + 0u] = static_cast<uint8_t>((h[i] >> 24u) & 0xFFu);
            out.bytes[i * 4u + 1u] = static_cast<uint8_t>((h[i] >> 16u) & 0xFFu);
            out.bytes[i * 4u + 2u] = static_cast<uint8_t>((h[i] >> 8u) & 0xFFu);
            out.bytes[i * 4u + 3u] = static_cast<uint8_t>(h[i] & 0xFFu);
        }
        return out;
    }
};

[[nodiscard]] inline uint16_t ReadLe16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) | static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8u);
}

[[nodiscard]] inline uint32_t ReadLe32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8u) |
           (static_cast<uint32_t>(p[2]) << 16u) | (static_cast<uint32_t>(p[3]) << 24u);
}

[[nodiscard]] inline int32_t ReadLeI32(const uint8_t* p) noexcept {
    const uint32_t bits = ReadLe32(p);
    int32_t value = 0;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

[[nodiscard]] inline uint64_t ReadLe64(const uint8_t* p) noexcept {
    return static_cast<uint64_t>(ReadLe32(p)) | (static_cast<uint64_t>(ReadLe32(p + 4u)) << 32u);
}

[[nodiscard]] inline bool ReadFiniteF32(const uint8_t* p, float& outVal) noexcept {
    const uint32_t bits = ReadLe32(p);
    // Reject NaN/Inf (exponent == 0xFF) and reject non-canonical negative zero (0x80000000).
    if ((bits & 0x7F800000u) == 0x7F800000u || bits == 0x80000000u) {
        return false;
    }
    memcpy(&outVal, &bits, sizeof(outVal));
    return isfinite(outVal) != 0;
}

[[nodiscard]] inline bool IsSinglePathBit(uint8_t bit) noexcept {
    return bit == Nef1Path_Cpu || bit == Nef1Path_Analytic || bit == Nef1Path_Compute;
}

[[nodiscard]] inline bool CheckedMulU32(uint32_t a, uint32_t b, uint32_t& out) noexcept {
    const uint64_t prod = static_cast<uint64_t>(a) * static_cast<uint64_t>(b);
    if (prod > UINT32_MAX) {
        return false;
    }
    out = static_cast<uint32_t>(prod);
    return true;
}

[[nodiscard]] inline bool CheckedAddU32(uint32_t a, uint32_t b, uint32_t& out) noexcept {
    if (b > UINT32_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] inline bool CheckedMulU64Local(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (a != 0u && b > UINT64_MAX / a) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] inline bool CheckedAddU64Local(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b > UINT64_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] inline uint64_t SatAddU64(uint64_t a, uint64_t b) noexcept {
    uint64_t out = 0u;
    return CheckedAddU64Local(a, b, out) ? out : UINT64_MAX;
}

[[nodiscard]] inline uint64_t SatMulU64(uint64_t a, uint64_t b) noexcept {
    uint64_t out = 0u;
    return CheckedMulU64Local(a, b, out) ? out : UINT64_MAX;
}

[[nodiscard]] inline uint64_t AlignUpU64Local(uint64_t value, uint64_t align) noexcept {
    if (align == 0u || (align & (align - 1u)) != 0u) {
        return value;
    }
    const uint64_t mask = align - 1u;
    if (value > UINT64_MAX - mask) {
        return UINT64_MAX;
    }
    return (value + mask) & ~mask;
}

Result<Nef1Plan> FailPlan(Nef1Diagnostic* diag, ErrorCode code, Nef1DiagStage stage, uint16_t bodyVersion,
                          uint64_t assetGuid, const char* tableName, uint32_t rowIndex, uint32_t byteOffset,
                          const char* message, uint32_t emitterId = 0u, uint32_t badValue = 0u,
                          Nef1DiagReason reason = Nef1DiagReason::SemanticMismatch) noexcept {
    if (diag != nullptr) {
        diag->Reset();
        diag->code = code;
        diag->stage = stage;
        diag->reason = reason;
        diag->bodyVersion = bodyVersion;
        diag->assetGuid = assetGuid;
        diag->emitterId = emitterId;
        diag->badValue = badValue;
        diag->rowIndex = rowIndex;
        diag->byteOffset = byteOffset;
        if (tableName != nullptr) {
            diag->SetTableName(StringView(tableName));
        }
        diag->SetMessage(StringView(message));
    }
    return Result<Nef1Plan>::Failure(Error{code, StringView("VFX.NEF1.Reader"), StringView(message), byteOffset});
}

[[nodiscard]] bool CheckContiguousSpan(const Nef1RowSpan& span, uint32_t expectedCursor, uint32_t targetCount,
                                       uint32_t& outNextCursor) noexcept {
    if (span.first != expectedCursor) {
        return false;
    }
    if (span.first > targetCount || span.count > targetCount - span.first) {
        return false;
    }
    outNextCursor = span.first + span.count;
    return true;
}

void CopyCString(char* dst, size_t cap, StringView src) noexcept {
    if (dst == nullptr || cap == 0u) {
        return;
    }
    memset(dst, 0, cap);
    const size_t n = src.Size() < (cap - 1u) ? src.Size() : (cap - 1u);
    if (n > 0u && src.Data() != nullptr) {
        memcpy(dst, src.Data(), n);
    }
}

inline constexpr const char* kSectionNames[kNef1SectionCount] = {"G", "N", "B", "E", "K", "O", "H", "D", "V"};
inline constexpr uint32_t kSectionRowSizes[kNef1SectionCount] = {
    kNef1RowBytesG, kNef1RowBytesN, kNef1RowBytesB, kNef1RowBytesE, kNef1RowBytesK,
    kNef1RowBytesO, kNef1RowBytesH, kNef1RowBytesD, kNef1RowBytesV,
};

struct UnionFind16 {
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

[[nodiscard]] bool DepLess(const Nef1DepRow& a, const Nef1DepRow& b) noexcept {
    if (a.guid != b.guid) {
        return a.guid < b.guid;
    }
    return a.variant < b.variant;
}

} // namespace

// ============================================================================
// Public SHA-256, GUID, Time & Diagnostic Utilities
// ============================================================================

Sha256Digest ComputeSha256(Span<const uint8_t> data) noexcept {
    Sha256State state;
    state.Update(data.Data(), data.Size());
    return state.Finalize();
}

Sha256Digest ComputeSha256(StringView text) noexcept {
    Sha256State state;
    state.Update(reinterpret_cast<const uint8_t*>(text.Data()), text.Size());
    return state.Finalize();
}

void FormatSha256Hex(const Sha256Digest& digest, char outHex[65]) noexcept {
    static constexpr char kHex[] = "0123456789abcdef";
    for (size_t i = 0u; i < 32u; ++i) {
        outHex[i * 2u + 0u] = kHex[(digest.bytes[i] >> 4u) & 0xFu];
        outHex[i * 2u + 1u] = kHex[digest.bytes[i] & 0xFu];
    }
    outHex[64] = '\0';
}

bool ParseSha256Hex(StringView hex, Sha256Digest& outDigest) noexcept {
    if (hex.Size() != 64u || hex.Data() == nullptr) {
        return false;
    }
    auto nibble = [](char c, uint8_t& out) noexcept -> bool {
        if (c >= '0' && c <= '9') {
            out = static_cast<uint8_t>(c - '0');
            return true;
        }
        if (c >= 'a' && c <= 'f') {
            out = static_cast<uint8_t>(10 + (c - 'a'));
            return true;
        }
        return false;
    };
    Sha256Digest d{};
    for (size_t i = 0u; i < 32u; ++i) {
        uint8_t hi = 0u, lo = 0u;
        if (!nibble(hex[i * 2u], hi) || !nibble(hex[i * 2u + 1u], lo)) {
            return false;
        }
        d.bytes[i] = static_cast<uint8_t>((hi << 4u) | lo);
    }
    outDigest = d;
    return true;
}

bool ParseNef1GuidHex16(StringView hex, uint64_t& outGuid) noexcept {
    if (hex.Size() != 16u || hex.Data() == nullptr) {
        return false;
    }
    uint64_t val = 0u;
    for (size_t i = 0u; i < 16u; ++i) {
        const char c = hex[i];
        uint64_t digit = 0u;
        if (c >= '0' && c <= '9') {
            digit = static_cast<uint64_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = static_cast<uint64_t>(10 + (c - 'a'));
        } else {
            return false;
        }
        val = (val << 4u) | digit;
    }
    if (val == 0u) {
        return false;
    }
    outGuid = val;
    return true;
}

void FormatNef1GuidHex16(uint64_t guid, char outHex[17]) noexcept {
    static constexpr char kHex[] = "0123456789abcdef";
    for (uint32_t i = 0u; i < 16u; ++i) {
        const uint32_t shift = (15u - i) * 4u;
        outHex[i] = kHex[(guid >> shift) & 0xFu];
    }
    outHex[16] = '\0';
}

bool CheckedTimeNsDivMod(uint64_t timeNs, uint16_t stepHz, uint64_t& outQ, uint32_t& outR) noexcept {
    if (stepHz == 0u) {
        return false;
    }
    // Split timeNs into seconds and sub-second ns to avoid 64-bit multiplication overflow!
    const uint64_t sec = timeNs / kNef1NsPerSecond;
    const uint64_t remNs = timeNs % kNef1NsPerSecond;
    const uint64_t hz = static_cast<uint64_t>(stepHz);
    if (sec > UINT64_MAX / hz) {
        return false;
    }
    const uint64_t wholeSteps = sec * hz;
    // remNs < 1e9 and hz <= 65535 -> remNs * hz < 6.5535e13 (fits cleanly in uint64_t).
    const uint64_t fracProd = remNs * hz;
    const uint64_t extraSteps = fracProd / kNef1NsPerSecond;
    const uint32_t finalRem = static_cast<uint32_t>(fracProd % kNef1NsPerSecond);
    if (extraSteps > UINT64_MAX - wholeSteps) {
        return false;
    }
    outQ = wholeSteps + extraSteps;
    outR = finalRem;
    return true;
}

bool CheckedTimeNsToDueStep(uint64_t timeNs, uint16_t stepHz, uint64_t& outStep, uint32_t& outRemNs) noexcept {
    if (timeNs == 0u) {
        outStep = 0u;
        outRemNs = 0u;
        return stepHz != 0u;
    }
    uint64_t q = 0u;
    uint32_t r = 0u;
    if (!CheckedTimeNsDivMod(timeNs, stepHz, q, r)) {
        return false;
    }
    if (r != 0u) {
        if (q == UINT64_MAX) {
            return false;
        }
        outStep = q + 1u;
    } else {
        outStep = q;
    }
    outRemNs = r;
    return true;
}

bool CheckedLifetimeNsToSteps(uint64_t lifetimeNs, uint16_t stepHz, uint64_t& outSteps) noexcept {
    if (lifetimeNs == 0u || stepHz == 0u) {
        return false;
    }
    uint32_t r = 0u;
    return CheckedTimeNsToDueStep(lifetimeNs, stepHz, outSteps, r) && outSteps > 0u;
}

void Nef1Diagnostic::SetFieldPath(StringView path) noexcept { CopyCString(fieldPath, sizeof(fieldPath), path); }
void Nef1Diagnostic::SetTableName(StringView table) noexcept { CopyCString(tableName, sizeof(tableName), table); }
void Nef1Diagnostic::SetMessage(StringView msg) noexcept { CopyCString(message, sizeof(message), msg); }

void Nef1Diagnostic::PushChainId(uint32_t id) noexcept {
    if (idChainCount < idChain.Size()) {
        idChain[idChainCount++] = id;
    }
}

StringView Nef1Diagnostic::FieldPathView() const noexcept { return StringView(fieldPath, strlen(fieldPath)); }
StringView Nef1Diagnostic::TableNameView() const noexcept { return StringView(tableName, strlen(tableName)); }
StringView Nef1Diagnostic::MessageView() const noexcept { return StringView(message, strlen(message)); }

float Nef1Plan::EvaluateNodeAlpha(uint32_t nodeRow, float normalizedAge) const noexcept {
    if (nodeRow >= m_nodes.Size()) {
        return 1.0f;
    }
    const Nef1RowSpan& kSpan = m_nodes.Data()[nodeRow].alphaKeys;
    if (kSpan.count == 0u) {
        return 1.0f;
    }
    float u = normalizedAge;
    if (!(u > 0.0f)) {
        u = 0.0f;
    } else if (u > 1.0f) {
        u = 1.0f;
    }
    const Nef1AlphaKeyRow* keys = m_alphaKeys.Data() + kSpan.first;
    if (u <= keys[0u].normalizedAge) {
        return keys[0u].multiplier;
    }
    const uint32_t last = kSpan.count - 1u;
    if (u >= keys[last].normalizedAge) {
        return keys[last].multiplier;
    }
    for (uint32_t i = 0u; i < last; ++i) {
        const Nef1AlphaKeyRow& a = keys[i];
        const Nef1AlphaKeyRow& b = keys[i + 1u];
        if (u <= b.normalizedAge) {
            const double span = static_cast<double>(b.normalizedAge) - static_cast<double>(a.normalizedAge);
            if (!(span > 0.0)) {
                return b.multiplier;
            }
            const double alpha = (static_cast<double>(u) - static_cast<double>(a.normalizedAge)) / span;
            const double val = static_cast<double>(a.multiplier) +
                               (static_cast<double>(b.multiplier) - static_cast<double>(a.multiplier)) * alpha;
            return static_cast<float>(val);
        }
    }
    return keys[last].multiplier;
}

// ============================================================================
// NEF1 Structural + Semantic Validator & Reader
// ============================================================================

Result<Nef1Plan> ValidateAndReadNef1Body(Span<const uint8_t> body, AllocatorContext allocator,
                                         Nef1Diagnostic* outDiag) noexcept {
    if (outDiag != nullptr) {
        outDiag->Reset();
    }
    if (!allocator.IsValid()) {
        return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, 0u, 0u, "HEADER", 0u, 0u,
                        "invalid allocator", 0u, 0u, Nef1DiagReason::AllocationFailed);
    }
    if (body.Data() == nullptr || body.Size() < kNef1HeaderBytes) {
        return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, 0u, 0u, "HEADER", 0u, 0u,
                        "NEF1 body truncated below 144-byte header", 0u, 0u, Nef1DiagReason::HeaderTruncated);
    }

    const uint8_t* ptr = body.Data();
    if (ptr[0] != 'N' || ptr[1] != 'E' || ptr[2] != 'F' || ptr[3] != '1') {
        return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, 0u, 0u, "HEADER", 0u, 0u,
                        "invalid NEF1 magic", 0u, 0u, Nef1DiagReason::HeaderBadMagic);
    }

    Nef1Header hdr{};
    hdr.bodyVersion = ReadLe16(ptr + 4u);
    hdr.headerSize = ReadLe16(ptr + 6u);
    hdr.totalBodyBytes = ReadLe32(ptr + 8u);
    hdr.sourceSchema = ReadLe16(ptr + 12u);
    hdr.qualityTier = ptr[14u];
    hdr.clock = ptr[15u];
    hdr.assetGuid = ReadLe64(ptr + 16u);
    hdr.defaultSeed = ReadLe64(ptr + 24u);
    hdr.variant = ReadLe32(ptr + 32u);
    hdr.stepHz = ReadLe16(ptr + 36u);
    hdr.mode = ptr[38u];
    hdr.recovery = ptr[39u];
    hdr.featureBits = ReadLe32(ptr + 40u);
    hdr.maxLiveSlots = ReadLe32(ptr + 44u);
    hdr.maxHistoryPoints = ReadLe32(ptr + 48u);
    hdr.maxParentEventsPerStep = ReadLe32(ptr + 52u);
    hdr.maxCascadeBirthRequestsPerStep = ReadLe32(ptr + 56u);
    hdr.reserved0 = ReadLe32(ptr + 60u);
    for (uint32_t s = 0u; s < kNef1SectionCount; ++s) {
        hdr.sections[s].offset = ReadLe32(ptr + 64u + s * 8u);
        hdr.sections[s].count = ReadLe32(ptr + 68u + s * 8u);
    }
    hdr.reserved1 = ReadLe64(ptr + 136u);

    if (hdr.bodyVersion != kNef1BodyVersion) {
        return FailPlan(outDiag, ErrorCode::VersionMismatch, Nef1DiagStage::Structure, hdr.bodyVersion,
                        hdr.assetGuid, "HEADER", 0u, 4u, "unsupported NEF1 bodyVersion", 0u, hdr.bodyVersion,
                        Nef1DiagReason::HeaderUnsupportedVersion);
    }
    if (hdr.headerSize != kNef1HeaderBytes) {
        return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "HEADER", 0u, 6u, "NEF1 headerSize must be 144", 0u, hdr.headerSize,
                        Nef1DiagReason::HeaderUnsupportedVersion);
    }
    if (static_cast<size_t>(hdr.totalBodyBytes) != body.Size()) {
        return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "HEADER", 0u, 8u, "NEF1 totalBodyBytes does not match payload size", 0u, hdr.totalBodyBytes,
                        Nef1DiagReason::SectionLayoutCorrupt);
    }
    if (hdr.sourceSchema != kNef1SourceSchema) {
        return FailPlan(outDiag, ErrorCode::VersionMismatch, Nef1DiagStage::Structure, hdr.bodyVersion,
                        hdr.assetGuid, "HEADER", 0u, 12u, "NEF1 sourceSchema must be 2", 0u, hdr.sourceSchema,
                        Nef1DiagReason::InvalidSchemaVersion);
    }
    if (hdr.qualityTier > 3u) {
        return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "HEADER", 0u, 14u, "invalid NEF1 qualityTier", 0u, hdr.qualityTier,
                        Nef1DiagReason::HeaderUnknownFlags);
    }
    if (hdr.clock != static_cast<uint8_t>(Nef1ClockKind::Visual)) {
        return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "HEADER", 0u, 15u, "unsupported NEF1 clock", 0u, hdr.clock,
                        Nef1DiagReason::HeaderUnknownFlags);
    }
    if (hdr.assetGuid == 0u) {
        return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "HEADER", 0u, 16u, "NEF1 assetGuid must be non-zero", 0u, 0u,
                        Nef1DiagReason::InvalidGuid);
    }
    if (hdr.stepHz == 0u) {
        return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "HEADER", 0u, 36u, "NEF1 stepHz must be positive", 0u, 0u,
                        Nef1DiagReason::InvalidNumericValue);
    }
    if (hdr.mode > static_cast<uint8_t>(Nef1SimMode::ForceGpu)) {
        return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "HEADER", 0u, 38u, "invalid NEF1 sim mode", 0u, hdr.mode,
                        Nef1DiagReason::HeaderUnknownFlags);
    }
    if (hdr.recovery != static_cast<uint8_t>(Nef1RecoveryPolicy::Continuous)) {
        return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "HEADER", 0u, 39u, "unsupported NEF1 recovery policy", 0u, hdr.recovery,
                        Nef1DiagReason::HeaderUnknownFlags);
    }
    if ((hdr.featureBits & ~Nef1Feature_AllKnown) != 0u) {
        return FailPlan(outDiag, ErrorCode::VersionMismatch, Nef1DiagStage::Structure, hdr.bodyVersion,
                        hdr.assetGuid, "HEADER", 0u, 40u, "unknown NEF1 featureBits", 0u, hdr.featureBits,
                        Nef1DiagReason::HeaderUnknownFlags);
    }
    if (hdr.reserved0 != 0u) {
        return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "HEADER", 0u, 60u, "non-zero NEF1 header reserved0", 0u, hdr.reserved0,
                        Nef1DiagReason::HeaderUnknownFlags);
    }
    if (hdr.reserved1 != 0u) {
        return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "HEADER", 0u, 136u, "non-zero NEF1 header reserved1", 0u,
                        static_cast<uint32_t>(hdr.reserved1 & 0xFFFFFFFFu), Nef1DiagReason::HeaderUnknownFlags);
    }

    // Section count bounds (effect-cook.md §3.3).
    const uint32_t gCount = hdr.sections[0u].count;
    const uint32_t nCount = hdr.sections[1u].count;
    const uint32_t bCount = hdr.sections[2u].count;
    const uint32_t eCount = hdr.sections[3u].count;
    const uint32_t kCount = hdr.sections[4u].count;
    const uint32_t oCount = hdr.sections[5u].count;
    const uint32_t hCount = hdr.sections[6u].count;
    const uint32_t dCount = hdr.sections[7u].count;
    const uint32_t vCount = hdr.sections[8u].count;

    if (nCount == 0u || nCount > kNef1MaxNodes) {
        return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "N", 0u, 76u, "NEF1 node count must be in 1..16");
    }
    if (gCount == 0u || gCount > nCount) {
        return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "G", 0u, 68u, "NEF1 group count must be in 1..N");
    }
    if (bCount > kNef1MaxBurstsPerNode * nCount) {
        return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "B", 0u, 84u, "NEF1 burst count exceeds 8*N");
    }
    if (eCount > nCount) {
        return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "E", 0u, 92u, "NEF1 death edge count exceeds N");
    }
    if (kCount > kNef1MaxCurveKeys * nCount) {
        return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "K", 0u, 100u, "NEF1 alpha key count exceeds 8*N");
    }
    if (oCount < nCount || oCount > kNef1MaxOutputsPerNode * nCount) {
        return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "O", 0u, 108u, "NEF1 output count must be in N..4*N");
    }
    if (hCount > oCount) {
        return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "H", 0u, 116u, "NEF1 history count exceeds O");
    }
    if (dCount > 2u * oCount) {
        return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "D", 0u, 124u, "NEF1 dependency count exceeds 2*O");
    }
    if (vCount < oCount || vCount > 3u * oCount) {
        return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "V", 0u, 132u, "NEF1 variant count must be in O..3*O");
    }

    // Contiguous section layout & overflow-safe remaining-byte check (catches offset 132 V count 5->6!).
    uint32_t cursor = kNef1HeaderBytes;
    for (uint32_t s = 0u; s < kNef1SectionCount; ++s) {
        const uint32_t hdrOffsetPos = 64u + s * 8u;
        const uint32_t hdrCountPos = 68u + s * 8u;
        const Nef1SectionRange& sec = hdr.sections[s];
        if (sec.offset != cursor || sec.offset > hdr.totalBodyBytes) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, kSectionNames[s], 0u, hdrOffsetPos,
                            "NEF1 section offset out of bounds or non-contiguous", 0u, sec.offset,
                            Nef1DiagReason::SectionLayoutCorrupt);
        }
        const uint32_t remainingBytes = hdr.totalBodyBytes - cursor;
        const uint32_t maxRowsFitting = remainingBytes / kSectionRowSizes[s];
        if (sec.count > maxRowsFitting) {
            return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, kSectionNames[s], 0u, hdrCountPos,
                            "NEF1 section row count exceeds remaining body bytes", 0u, sec.count,
                            Nef1DiagReason::SectionLayoutCorrupt);
        }
        cursor += sec.count * kSectionRowSizes[s];
    }
    if (cursor != hdr.totalBodyBytes) {
        return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "HEADER", 0u, 8u, "NEF1 trailing unconsumed bytes after section V", 0u, cursor,
                        Nef1DiagReason::SectionLayoutCorrupt);
    }

    // Allocate & decode all nine tables.
    Nef1Plan plan;
    plan.m_header = hdr;
    plan.m_groups = Array<Nef1GroupRow>(allocator);
    plan.m_nodes = Array<Nef1NodeRow>(allocator);
    plan.m_bursts = Array<Nef1BurstRow>(allocator);
    plan.m_deathEdges = Array<Nef1DeathEdgeRow>(allocator);
    plan.m_alphaKeys = Array<Nef1AlphaKeyRow>(allocator);
    plan.m_outputs = Array<Nef1OutputRow>(allocator);
    plan.m_histories = Array<Nef1HistoryRow>(allocator);
    plan.m_deps = Array<Nef1DepRow>(allocator);
    plan.m_variants = Array<Nef1VariantRow>(allocator);

    if (!plan.m_groups.Reserve(gCount) || !plan.m_nodes.Reserve(nCount) || !plan.m_bursts.Reserve(bCount) ||
        !plan.m_deathEdges.Reserve(eCount) || !plan.m_alphaKeys.Reserve(kCount) || !plan.m_outputs.Reserve(oCount) ||
        !plan.m_histories.Reserve(hCount) || !plan.m_deps.Reserve(dCount) || !plan.m_variants.Reserve(vCount)) {
        return FailPlan(outDiag, ErrorCode::OutOfMemory, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "HEADER", 0u, 0u, "out of memory allocating NEF1 plan tables");
    }

    // Decode G
    for (uint32_t i = 0u; i < gCount; ++i) {
        const uint32_t off = hdr.sections[0u].offset + i * kNef1RowBytesG;
        const uint8_t* r = ptr + off;
        Nef1GroupRow row{};
        row.minEmitterId = ReadLe32(r + 0u);
        row.memberBitmap = ReadLe16(r + 4u);
        row.semanticCandidates = r[6u];
        row.bundledCandidates = r[7u];
        row.maxLiveSlots = ReadLe32(r + 8u);
        row.maxHistoryPoints = ReadLe32(r + 12u);
        row.maxParentEventsPerStep = ReadLe32(r + 16u);
        row.maxCascadeBirthRequestsPerStep = ReadLe32(r + 20u);
        if (row.minEmitterId == 0u || row.memberBitmap == 0u) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "G", i, off, "invalid G minEmitterId or empty memberBitmap");
        }
        if ((row.semanticCandidates & ~Nef1Path_AllKnown) != 0u || (row.bundledCandidates & ~Nef1Path_AllKnown) != 0u ||
            row.semanticCandidates == 0u || row.bundledCandidates == 0u) {
            return FailPlan(outDiag, ErrorCode::VersionMismatch, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "G", i, off + 6u, "unknown or empty path bits in G row", row.minEmitterId,
                            row.bundledCandidates, Nef1DiagReason::HeaderUnknownFlags);
        }
        (void)plan.m_groups.TryPushBack(row);
    }

    // Decode N & verify contiguous B, E, K, O spans.
    uint32_t bCursor = 0u, eCursor = 0u, kCursor = 0u, oCursor = 0u;
    for (uint32_t i = 0u; i < nCount; ++i) {
        const uint32_t off = hdr.sections[1u].offset + i * kNef1RowBytesN;
        const uint8_t* r = ptr + off;
        Nef1NodeRow row{};
        row.emitterId = ReadLe32(r + 0u);
        row.groupRow = ReadLe16(r + 4u);
        row.space = r[6u];
        row.featureBits = r[7u];
        row.maxParticles = ReadLe32(r + 8u);
        row.dataNeeds = ReadLe32(r + 12u);
        row.lifetimeNs = ReadLe64(r + 16u);
        if (!ReadFiniteF32(r + 24u, row.sizeX) || !ReadFiniteF32(r + 28u, row.sizeY) ||
            !ReadFiniteF32(r + 32u, row.velX) || !ReadFiniteF32(r + 36u, row.velY) ||
            !ReadFiniteF32(r + 40u, row.angularVelocity) || !ReadFiniteF32(r + 44u, row.speedLimit)) {
            return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "N", i, off + 24u, "non-finite or non-canonical float in N row",
                            row.emitterId);
        }
        row.bursts.first = ReadLe32(r + 48u);
        row.bursts.count = ReadLe32(r + 52u);
        row.deathEdges.first = ReadLe32(r + 56u);
        row.deathEdges.count = ReadLe32(r + 60u);
        row.alphaKeys.first = ReadLe32(r + 64u);
        row.alphaKeys.count = ReadLe32(r + 68u);
        row.outputs.first = ReadLe32(r + 72u);
        row.outputs.count = ReadLe32(r + 76u);

        if (row.emitterId == 0u) {
            return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "N", i, off, "N emitterId must be non-zero");
        }
        if (row.groupRow >= gCount) {
            return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "N", i, off + 4u, "N groupRow out of bounds", row.emitterId);
        }
        if (row.space > static_cast<uint8_t>(Nef1SpaceKind::Local)) {
            return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "N", i, off + 6u, "invalid N space", row.emitterId);
        }
        if ((row.featureBits & ~static_cast<uint8_t>(Nef1Feature_AllKnown)) != 0u) {
            return FailPlan(outDiag, ErrorCode::VersionMismatch, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "N", i, off + 7u, "unknown N featureBits", row.emitterId);
        }
        if (row.maxParticles == 0u || row.maxParticles > kNef1MaxParticlesHardCap) {
            return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "N", i, off + 8u, "invalid N maxParticles", row.emitterId);
        }
        if ((row.dataNeeds & ~Nef1Need_AllKnown) != 0u) {
            return FailPlan(outDiag, ErrorCode::VersionMismatch, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "N", i, off + 12u, "unknown N dataNeeds bits", row.emitterId);
        }
        uint64_t lifeSteps = 0u;
        if (row.lifetimeNs == 0u || !CheckedLifetimeNsToSteps(row.lifetimeNs, hdr.stepHz, lifeSteps)) {
            return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "N", i, off + 16u, "invalid N lifetimeNs", row.emitterId);
        }
        if (!(row.sizeX > 0.0f) || !(row.sizeY > 0.0f) || row.speedLimit < 0.0f) {
            return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "N", i, off + 24u, "invalid N size or negative speedLimit", row.emitterId);
        }
        if (!CheckContiguousSpan(row.bursts, bCursor, bCount, bCursor)) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "N", i, off + 48u, "invalid or non-contiguous B span in N row",
                            row.emitterId);
        }
        if (!CheckContiguousSpan(row.deathEdges, eCursor, eCount, eCursor)) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "N", i, off + 56u, "invalid or non-contiguous E span in N row",
                            row.emitterId);
        }
        if (!CheckContiguousSpan(row.alphaKeys, kCursor, kCount, kCursor)) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "N", i, off + 64u, "invalid or non-contiguous K span in N row",
                            row.emitterId);
        }
        if (!CheckContiguousSpan(row.outputs, oCursor, oCount, oCursor)) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "N", i, off + 72u, "invalid or non-contiguous O span in N row",
                            row.emitterId);
        }
        (void)plan.m_nodes.TryPushBack(row);
    }
    if (bCursor != bCount || eCursor != eCount || kCursor != kCount || oCursor != oCount) {
        return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "N", nCount - 1u, hdr.sections[1u].offset,
                        "unconsumed rows in B, E, K, or O after scanning all N rows");
    }

    // Decode B
    for (uint32_t i = 0u; i < bCount; ++i) {
        const uint32_t off = hdr.sections[2u].offset + i * kNef1RowBytesB;
        const uint8_t* r = ptr + off;
        Nef1BurstRow row{};
        row.firstTimeNs = ReadLe64(r + 0u);
        row.count = ReadLe32(r + 8u);
        row.authoredOrder = ReadLe32(r + 12u);
        uint64_t step = 0u;
        uint32_t rem = 0u;
        if (row.count == 0u || row.count > kNef1MaxParticlesHardCap ||
            !CheckedTimeNsToDueStep(row.firstTimeNs, hdr.stepHz, step, rem)) {
            return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "B", i, off, "invalid B burst count or timestamp overflow", 0u, row.count,
                            Nef1DiagReason::InvalidNumericValue);
        }
        (void)plan.m_bursts.TryPushBack(row);
    }

    // Decode E
    for (uint32_t i = 0u; i < eCount; ++i) {
        const uint32_t off = hdr.sections[3u].offset + i * kNef1RowBytesE;
        const uint8_t* r = ptr + off;
        Nef1DeathEdgeRow row{};
        row.parentNodeRow = ReadLe16(r + 0u);
        row.childNodeRow = ReadLe16(r + 2u);
        row.childCount = ReadLe32(r + 4u);
        if (!ReadFiniteF32(r + 8u, row.inheritVelocity)) {
            return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "E", i, off + 8u, "non-finite inheritVelocity in E row", 0u, 0u,
                            Nef1DiagReason::InvalidNumericValue);
        }
        row.reserved = ReadLe32(r + 12u);
        if (row.parentNodeRow >= nCount || row.childNodeRow >= nCount || row.childCount == 0u ||
            row.childCount > kNef1MaxParticlesHardCap || row.reserved != 0u) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "E", i, off,
                            "invalid E edge indices, childCount out of range, or non-zero reserved", 0u, row.reserved,
                            row.reserved != 0u ? Nef1DiagReason::HeaderUnknownFlags
                                               : Nef1DiagReason::InvalidNumericValue);
        }
        (void)plan.m_deathEdges.TryPushBack(row);
    }

    // Decode K
    for (uint32_t i = 0u; i < kCount; ++i) {
        const uint32_t off = hdr.sections[4u].offset + i * kNef1RowBytesK;
        const uint8_t* r = ptr + off;
        Nef1AlphaKeyRow row{};
        if (!ReadFiniteF32(r + 0u, row.normalizedAge) || !ReadFiniteF32(r + 4u, row.multiplier)) {
            return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "K", i, off, "non-finite float in K row");
        }
        if (row.normalizedAge < 0.0f || row.normalizedAge > 1.0f || row.multiplier < 0.0f) {
            return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "K", i, off, "K key out of range");
        }
        (void)plan.m_alphaKeys.TryPushBack(row);
    }

    // Decode O & check contiguous V spans and sequential H rows (catches offset 752 O[3].V.first 4->5!).
    uint32_t vCursor = 0u;
    uint32_t hCursor = 0u;
    for (uint32_t i = 0u; i < oCount; ++i) {
        const uint32_t off = hdr.sections[5u].offset + i * kNef1RowBytesO;
        const uint8_t* r = ptr + off;
        Nef1OutputRow row{};
        row.nodeRow = ReadLe16(r + 0u);
        row.kind = r[2u];
        row.canvas = r[3u];
        row.localOrder = ReadLeI32(r + 4u);
        row.materialDepRow = ReadLe16(r + 8u);
        row.textureDepRow = ReadLe16(r + 10u);
        row.historyRow = ReadLeI32(r + 12u);
        row.variants.first = ReadLe32(r + 16u);
        row.variants.count = ReadLe32(r + 20u);
        row.sortRule = ReadLe16(r + 24u);
        row.paramSource = ReadLe16(r + 26u);
        row.bundledCandidates = ReadLe32(r + 28u);

        if (row.nodeRow >= nCount) {
            return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "O", i, off, "O nodeRow out of bounds");
        }
        if (row.kind > static_cast<uint8_t>(Nef1OutputKind::Trail) || row.canvas != 0u || row.sortRule != 0u ||
            row.paramSource != 0u) {
            return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "O", i, off + 2u, "invalid O kind, canvas, sortRule, or paramSource");
        }
        if (row.materialDepRow >= dCount || row.textureDepRow >= dCount) {
            return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "O", i, off + 8u, "O dependency index out of bounds");
        }
        if (row.kind == static_cast<uint8_t>(Nef1OutputKind::Quad)) {
            if (row.historyRow != -1) {
                return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion,
                                hdr.assetGuid, "O", i, off + 12u, "Quad output must have historyRow == -1");
            }
        } else {
            if (row.historyRow < 0 || static_cast<uint32_t>(row.historyRow) != hCursor ||
                static_cast<uint32_t>(row.historyRow) >= hCount) {
                return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion,
                                hdr.assetGuid, "O", i, off + 12u,
                                "Trail output historyRow must exclusively reference sequential H row");
            }
            ++hCursor;
        }
        if (row.variants.count == 0u || row.variants.count > 3u ||
            !CheckContiguousSpan(row.variants, vCursor, vCount, vCursor)) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "O", i, off + 16u, "invalid or non-contiguous V span in O row", 0u,
                            row.variants.first, Nef1DiagReason::SpanOutOfBounds);
        }
        if ((row.bundledCandidates & ~static_cast<uint32_t>(Nef1Path_AllKnown)) != 0u ||
            row.bundledCandidates == 0u) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "O", i, off + 28u, "invalid O bundledCandidates", 0u,
                            row.bundledCandidates, Nef1DiagReason::HeaderUnknownFlags);
        }
        (void)plan.m_outputs.TryPushBack(row);
    }
    if (vCursor != vCount) {
        return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "O", oCount - 1u, hdr.sections[5u].offset, "unconsumed V rows after scanning O");
    }
    if (hCursor != hCount) {
        return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion, hdr.assetGuid,
                        "H", hCursor, hdr.sections[6u].offset, "unconsumed H rows after scanning O");
    }

    // Decode H
    for (uint32_t i = 0u; i < hCount; ++i) {
        const uint32_t off = hdr.sections[6u].offset + i * kNef1RowBytesH;
        const uint8_t* r = ptr + off;
        Nef1HistoryRow row{};
        row.capacity = ReadLe32(r + 0u);
        row.flags = ReadLe32(r + 4u);
        row.lifetimeNs = ReadLe64(r + 8u);
        if (!ReadFiniteF32(r + 16u, row.spacing) || !ReadFiniteF32(r + 20u, row.width)) {
            return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "H", i, off + 16u, "non-finite spacing/width in H row");
        }
        uint64_t histSteps = 0u;
        if (row.capacity < 2u || row.capacity > kNef1MaxHistoryCapacity ||
            (row.flags & ~Nef1HistoryFlag_AllKnown) != 0u ||
            !CheckedLifetimeNsToSteps(row.lifetimeNs, hdr.stepHz, histSteps) || !(row.spacing >= 0.0f) ||
            !(row.width > 0.0f)) {
            return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "H", i, off, "invalid H history parameters", 0u, row.flags,
                            (row.flags & ~Nef1HistoryFlag_AllKnown) != 0u ? Nef1DiagReason::HeaderUnknownFlags
                                                                          : Nef1DiagReason::OutputHistoryInvalid);
        }
        (void)plan.m_histories.TryPushBack(row);
    }

    // Decode D
    for (uint32_t i = 0u; i < dCount; ++i) {
        const uint32_t off = hdr.sections[7u].offset + i * kNef1RowBytesD;
        const uint8_t* r = ptr + off;
        Nef1DepRow row{};
        row.guid = ReadLe64(r + 0u);
        row.variant = ReadLe32(r + 8u);
        row.catalogKind = ReadLe16(r + 12u);
        row.reserved = ReadLe16(r + 14u);
        if (row.guid == 0u || row.reserved != 0u ||
            (row.catalogKind != static_cast<uint16_t>(Nef1CatalogKind::Texture) &&
             row.catalogKind != static_cast<uint16_t>(Nef1CatalogKind::Material))) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "D", i, off, "invalid D guid, kind, or non-zero reserved", 0u,
                            row.reserved != 0u ? row.reserved : row.catalogKind,
                            row.reserved != 0u ? Nef1DiagReason::HeaderUnknownFlags : Nef1DiagReason::InvalidGuid);
        }
        if (i > 0u && !DepLess(plan.m_deps.Data()[i - 1u], row)) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "D", i, off, "D rows must be strictly sorted ascending by (guid, variant)",
                            0u, i, Nef1DiagReason::SectionLayoutCorrupt);
        }
        (void)plan.m_deps.TryPushBack(row);
    }

    // Decode V
    for (uint32_t i = 0u; i < vCount; ++i) {
        const uint32_t off = hdr.sections[8u].offset + i * kNef1RowBytesV;
        const uint8_t* r = ptr + off;
        Nef1VariantRow row{};
        row.outputRow = ReadLe16(r + 0u);
        row.pathBit = r[2u];
        row.reserved = r[3u];
        row.layoutId = ReadLe32(r + 4u);
        memcpy(row.variantDigest.bytes, r + 8u, 32u);
        if (row.outputRow >= oCount || !IsSinglePathBit(row.pathBit) || row.reserved != 0u || row.layoutId == 0u ||
            row.variantDigest.IsZero()) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Structure, hdr.bodyVersion,
                            hdr.assetGuid, "V", i, off, "invalid V outputRow, pathBit, reserved, layoutId, or digest",
                            0u, row.reserved != 0u ? row.reserved : row.pathBit,
                            (!IsSinglePathBit(row.pathBit) || row.reserved != 0u)
                                ? Nef1DiagReason::HeaderUnknownFlags
                                : Nef1DiagReason::SemanticMismatch);
        }
        (void)plan.m_variants.TryPushBack(row);
    }

    // ========================================================================
    // Semantic Verification (P12 Level: Graph, Topo Order, Groups, Bitmasks, Budgets)
    // ========================================================================

    // 1. Unique emitterIds, per-node burst/edge XOR, curves, output ownership, dep references.
    FixedArray<bool, 2u * kNef1MaxOutputsPerNode * kNef1MaxNodes> depUsed{};
    FixedArray<uint8_t, kNef1MaxNodes> expectedNodeFeatures{};
    FixedArray<uint32_t, kNef1MaxNodes> expectedNodeNeeds{};
    FixedArray<uint8_t, kNef1MaxNodes> inDegree{};
    FixedArray<int16_t, kNef1MaxNodes> parentOfNode{};
    for (uint32_t i = 0u; i < nCount; ++i) {
        parentOfNode[i] = -1;
        expectedNodeNeeds[i] = Nef1Need_BirthIdTime | Nef1Need_MotionInit;
    }

    for (uint32_t i = 0u; i < nCount; ++i) {
        const Nef1NodeRow& node = plan.m_nodes.Data()[i];
        const uint32_t nodeOff = hdr.sections[1u].offset + i * kNef1RowBytesN;
        for (uint32_t j = 0u; j < i; ++j) {
            if (plan.m_nodes.Data()[j].emitterId == node.emitterId) {
                return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                hdr.assetGuid, "N", i, nodeOff, "duplicate emitterId in N table", node.emitterId);
            }
        }

        // Bursts XOR DeathEdge
        const bool hasBursts = node.bursts.count > 0u;
        const bool hasDeath = node.deathEdges.count > 0u;
        if (hasBursts == hasDeath) {
            return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Semantic, hdr.bodyVersion,
                            hdr.assetGuid, "N", i, nodeOff + 48u,
                            "node must have either 1..8 bursts or exactly 1 death-inherit edge", node.emitterId);
        }
        if (node.bursts.count > kNef1MaxBurstsPerNode || node.deathEdges.count > 1u) {
            return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Semantic, hdr.bodyVersion,
                            hdr.assetGuid, "N", i, nodeOff + 48u, "node burst or death edge count out of range",
                            node.emitterId);
        }
        uint32_t seenBurstOrders = 0u;
        for (uint32_t b = 0u; b < node.bursts.count; ++b) {
            const Nef1BurstRow& cur = plan.m_bursts.Data()[node.bursts.first + b];
            const uint32_t bOff = hdr.sections[2u].offset + (node.bursts.first + b) * kNef1RowBytesB;
            if (cur.authoredOrder >= node.bursts.count || ((seenBurstOrders & (1u << cur.authoredOrder)) != 0u)) {
                return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                hdr.assetGuid, "B", node.bursts.first + b, bOff + 12u,
                                "burst authoredOrder out of range or duplicated within node", node.emitterId,
                                cur.authoredOrder, Nef1DiagReason::SemanticMismatch);
            }
            seenBurstOrders |= (1u << cur.authoredOrder);
            if (b > 0u) {
                const Nef1BurstRow& prev = plan.m_bursts.Data()[node.bursts.first + b - 1u];
                if (cur.firstTimeNs < prev.firstTimeNs ||
                    (cur.firstTimeNs == prev.firstTimeNs && cur.authoredOrder <= prev.authoredOrder)) {
                    return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                    hdr.assetGuid, "B", node.bursts.first + b, bOff,
                                    "burst rows not sorted by (firstTimeNs, authoredOrder)", node.emitterId,
                                    cur.authoredOrder, Nef1DiagReason::ModuleDependencyOrderViolation);
                }
            }
        }

        if (node.speedLimit > 0.0f) {
            expectedNodeFeatures[i] |= static_cast<uint8_t>(Nef1Feature_SpeedLimit);
        }

        if (node.deathEdges.count == 1u) {
            const uint32_t eRow = node.deathEdges.first;
            const Nef1DeathEdgeRow& edge = plan.m_deathEdges.Data()[eRow];
            const uint32_t eOff = hdr.sections[3u].offset + eRow * kNef1RowBytesE;
            if (edge.childNodeRow != i) {
                return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                hdr.assetGuid, "E", eRow, eOff + 2u, "E childNodeRow does not match owning node",
                                node.emitterId);
            }
            if (edge.parentNodeRow == i) {
                return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                hdr.assetGuid, "E", eRow, eOff, "self-referencing death edge", node.emitterId);
            }
            if (edge.parentNodeRow > i) {
                return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                hdr.assetGuid, "E", eRow, eOff, "parentNodeRow violates topological order",
                                node.emitterId);
            }
            parentOfNode[i] = static_cast<int16_t>(edge.parentNodeRow);
            inDegree[i] = 1u;
            expectedNodeFeatures[i] |= static_cast<uint8_t>(Nef1Feature_DeathInherit);
            expectedNodeNeeds[edge.parentNodeRow] |= Nef1Need_ParentDeathSnapshot;
        }

        // Alpha curve validation
        if (node.alphaKeys.count != 0u) {
            if (node.alphaKeys.count < 2u || node.alphaKeys.count > kNef1MaxCurveKeys) {
                return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                hdr.assetGuid, "K", node.alphaKeys.first,
                                hdr.sections[4u].offset + node.alphaKeys.first * kNef1RowBytesK,
                                "alpha curve must have 0 or 2..8 keys", node.emitterId);
            }
            const Nef1AlphaKeyRow* keys = plan.m_alphaKeys.Data() + node.alphaKeys.first;
            if (keys[0u].normalizedAge != 0.0f || keys[node.alphaKeys.count - 1u].normalizedAge != 1.0f) {
                return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                hdr.assetGuid, "K", node.alphaKeys.first,
                                hdr.sections[4u].offset + node.alphaKeys.first * kNef1RowBytesK,
                                "alpha curve endpoints must be 0 and 1", node.emitterId);
            }
            for (uint32_t k = 1u; k < node.alphaKeys.count; ++k) {
                if (!(keys[k].normalizedAge > keys[k - 1u].normalizedAge)) {
                    return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                    hdr.assetGuid, "K", node.alphaKeys.first + k,
                                    hdr.sections[4u].offset + (node.alphaKeys.first + k) * kNef1RowBytesK,
                                    "alpha curve keys must strictly increase", node.emitterId);
                }
            }
            expectedNodeFeatures[i] |= static_cast<uint8_t>(Nef1Feature_AlphaCurve);
        }

        // Outputs validation
        if (node.outputs.count == 0u || node.outputs.count > kNef1MaxOutputsPerNode) {
            return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Semantic, hdr.bodyVersion,
                            hdr.assetGuid, "N", i, nodeOff + 72u, "node must have 1..4 outputs", node.emitterId);
        }
        for (uint32_t oi = 0u; oi < node.outputs.count; ++oi) {
            const uint32_t oRow = node.outputs.first + oi;
            const Nef1OutputRow& out = plan.m_outputs.Data()[oRow];
            const uint32_t oOff = hdr.sections[5u].offset + oRow * kNef1RowBytesO;
            if (out.nodeRow != i) {
                return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                hdr.assetGuid, "O", oRow, oOff, "O nodeRow does not match owning node", node.emitterId);
            }
            if (plan.m_deps.Data()[out.materialDepRow].catalogKind !=
                static_cast<uint16_t>(Nef1CatalogKind::Material)) {
                return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                hdr.assetGuid, "O", oRow, oOff + 8u, "O materialDepRow does not point to Material dep",
                                node.emitterId);
            }
            if (plan.m_deps.Data()[out.textureDepRow].catalogKind != static_cast<uint16_t>(Nef1CatalogKind::Texture)) {
                return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                hdr.assetGuid, "O", oRow, oOff + 10u, "O textureDepRow does not point to Texture dep",
                                node.emitterId);
            }
            depUsed[out.materialDepRow] = true;
            depUsed[out.textureDepRow] = true;

            if (out.kind == static_cast<uint8_t>(Nef1OutputKind::Trail)) {
                expectedNodeFeatures[i] |= static_cast<uint8_t>(Nef1Feature_TrailHistory);
                expectedNodeNeeds[i] |= Nef1Need_TrailHistory;
            }

            // Duplicate output check within same node
            for (uint32_t prevOi = 0u; prevOi < oi; ++prevOi) {
                const Nef1OutputRow& prevOut = plan.m_outputs.Data()[node.outputs.first + prevOi];
                if (prevOut.kind == out.kind && prevOut.localOrder == out.localOrder &&
                    prevOut.materialDepRow == out.materialDepRow && prevOut.textureDepRow == out.textureDepRow) {
                    return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                    hdr.assetGuid, "O", oRow, oOff, "duplicate output on node", node.emitterId);
                }
            }

            // Verify V rows belong to oRow, strictly ascending pathBit, OR == bundledCandidates
            uint32_t vBits = 0u;
            uint8_t prevBit = 0u;
            for (uint32_t vi = 0u; vi < out.variants.count; ++vi) {
                const uint32_t vRow = out.variants.first + vi;
                const Nef1VariantRow& v = plan.m_variants.Data()[vRow];
                const uint32_t vOff = hdr.sections[8u].offset + vRow * kNef1RowBytesV;
                if (v.outputRow != oRow) {
                    return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                    hdr.assetGuid, "V", vRow, vOff, "V outputRow mismatch", node.emitterId);
                }
                if (v.pathBit <= prevBit) {
                    return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                    hdr.assetGuid, "V", vRow, vOff + 2u,
                                    "V pathBit must be strictly ascending and unique", node.emitterId);
                }
                prevBit = v.pathBit;
                vBits |= static_cast<uint32_t>(v.pathBit);
            }
            if (vBits != out.bundledCandidates) {
                return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                hdr.assetGuid, "O", oRow, oOff + 28u,
                                "O bundledCandidates does not equal union of its V pathBits", node.emitterId);
            }
        }
    }

    // Verify all D rows are referenced (no orphan dependencies)
    for (uint32_t d = 0u; d < dCount; ++d) {
        if (!depUsed[d]) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion,
                            hdr.assetGuid, "D", d, hdr.sections[7u].offset + d * kNef1RowBytesD,
                            "unreferenced entry in D table");
        }
    }

    // 2. Verify cascade depth <= 2 and exact canonical topological ordering (Kahn with min emitterId tie-break).
    for (uint32_t i = 0u; i < nCount; ++i) {
        uint32_t depth = 0u;
        int16_t cur = parentOfNode[i];
        while (cur >= 0) {
            ++depth;
            if (depth > kNef1MaxCascadeDepth) {
                return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                hdr.assetGuid, "E", i, hdr.sections[3u].offset, "cascade depth exceeds 2",
                                plan.m_nodes.Data()[i].emitterId);
            }
            cur = parentOfNode[static_cast<uint32_t>(cur)];
        }
    }
    FixedArray<bool, kNef1MaxNodes> visited{};
    FixedArray<uint8_t, kNef1MaxNodes> remInDeg = inDegree;
    for (uint32_t step = 0u; step < nCount; ++step) {
        uint32_t best = nCount;
        for (uint32_t j = 0u; j < nCount; ++j) {
            if (!visited[j] && remInDeg[j] == 0u) {
                if (best == nCount || plan.m_nodes.Data()[j].emitterId < plan.m_nodes.Data()[best].emitterId) {
                    best = j;
                }
            }
        }
        if (best != step) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion,
                            hdr.assetGuid, "N", step, hdr.sections[1u].offset + step * kNef1RowBytesN,
                            "N rows do not match canonical topological order", plan.m_nodes.Data()[step].emitterId);
        }
        visited[best] = true;
        for (uint32_t e = 0u; e < eCount; ++e) {
            if (plan.m_deathEdges.Data()[e].parentNodeRow == best) {
                const uint16_t child = plan.m_deathEdges.Data()[e].childNodeRow;
                if (remInDeg[child] > 0u) {
                    --remInDeg[child];
                }
            }
        }
    }

    // 3. Verify node featureBits, dataNeeds, and header featureBits.
    uint32_t expectedHeaderFeatures = 0u;
    for (uint32_t i = 0u; i < nCount; ++i) {
        const Nef1NodeRow& node = plan.m_nodes.Data()[i];
        const uint32_t nodeOff = hdr.sections[1u].offset + i * kNef1RowBytesN;
        if (node.featureBits != expectedNodeFeatures[i]) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion,
                            hdr.assetGuid, "N", i, nodeOff + 7u, "N featureBits mismatch recomputed value",
                            node.emitterId);
        }
        if (node.dataNeeds != expectedNodeNeeds[i]) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion,
                            hdr.assetGuid, "N", i, nodeOff + 12u, "N dataNeeds mismatch recomputed value",
                            node.emitterId);
        }
        expectedHeaderFeatures |= static_cast<uint32_t>(expectedNodeFeatures[i]);
    }
    if (hdr.featureBits != expectedHeaderFeatures) {
        return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion, hdr.assetGuid,
                        "HEADER", 0u, 40u, "header featureBits does not equal union of node featureBits");
    }

    // 4. Recompute dependency groups (Union-Find over E edges) & verify G rows, candidates, and capacity bounds!
    UnionFind16 uf;
    uf.Init(nCount);
    for (uint32_t e = 0u; e < eCount; ++e) {
        uf.Unite(static_cast<uint8_t>(plan.m_deathEdges.Data()[e].parentNodeRow),
                 static_cast<uint8_t>(plan.m_deathEdges.Data()[e].childNodeRow));
    }

    struct RecomputedGroup {
        uint8_t root = 0u;
        uint32_t minEmitterId = UINT32_MAX;
        uint16_t memberBitmap = 0u;
        uint8_t semanticCandidates = Nef1Path_AllKnown;
        uint8_t bundledCandidates = Nef1Path_AllKnown;
        uint32_t maxLiveSlots = 0u;
        uint32_t maxHistoryPoints = 0u;
        uint32_t maxParentEvents = 0u;
        uint32_t maxCascadeRequests = 0u;
    };

    FixedArray<RecomputedGroup, kNef1MaxNodes> recGroups{};
    uint32_t recGroupCount = 0u;
    for (uint32_t i = 0u; i < nCount; ++i) {
        const uint8_t root = uf.Find(static_cast<uint8_t>(i));
        uint32_t gIdx = recGroupCount;
        for (uint32_t g = 0u; g < recGroupCount; ++g) {
            if (recGroups[g].root == root) {
                gIdx = g;
                break;
            }
        }
        if (gIdx == recGroupCount) {
            recGroups[gIdx] = RecomputedGroup{};
            recGroups[gIdx].root = root;
            ++recGroupCount;
        }
        RecomputedGroup& rg = recGroups[gIdx];
        const Nef1NodeRow& node = plan.m_nodes.Data()[i];
        if (node.emitterId < rg.minEmitterId) {
            rg.minEmitterId = node.emitterId;
        }
        rg.memberBitmap = static_cast<uint16_t>(rg.memberBitmap | (1u << i));

        // Semantic exclusions: SpeedLimit, DeathInherit, or TrailHistory exclude Analytic!
        if ((node.featureBits & (Nef1Feature_SpeedLimit | Nef1Feature_DeathInherit | Nef1Feature_TrailHistory)) != 0u ||
            (node.dataNeeds & (Nef1Need_ParentDeathSnapshot | Nef1Need_TrailHistory)) != 0u) {
            rg.semanticCandidates &= static_cast<uint8_t>(~Nef1Path_Analytic);
        }

        if (!CheckedAddU32(rg.maxLiveSlots, node.maxParticles, rg.maxLiveSlots)) {
            return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Semantic, hdr.bodyVersion,
                            hdr.assetGuid, "G", gIdx, hdr.sections[0u].offset, "group maxLiveSlots overflow");
        }

        // Output bundled candidates intersection + Trail history reservation proof
        uint32_t nodeTotalBurstSpawns = 0u;
        for (uint32_t bi = 0u; bi < node.bursts.count; ++bi) {
            if (!CheckedAddU32(nodeTotalBurstSpawns, plan.m_bursts.Data()[node.bursts.first + bi].count,
                               nodeTotalBurstSpawns)) {
                return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                hdr.assetGuid, "B", node.bursts.first + bi, hdr.sections[2u].offset,
                                "burst spawn total overflow", node.emitterId);
            }
        }
        // Reserved strips per trail output: min upper bound for finite plan = nodeTotalBurstSpawns (or maxParticles if death-triggered).
        uint32_t reservedStrips = nodeTotalBurstSpawns;
        if (node.deathEdges.count == 1u) {
            const Nef1DeathEdgeRow& edge = plan.m_deathEdges.Data()[node.deathEdges.first];
            uint32_t parentSlots = plan.m_nodes.Data()[edge.parentNodeRow].maxParticles;
            if (!CheckedMulU32(parentSlots, edge.childCount, reservedStrips)) {
                return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                hdr.assetGuid, "E", node.deathEdges.first, hdr.sections[3u].offset,
                                "cascade trail strip count overflow", node.emitterId);
            }
        }
        if (reservedStrips == 0u) {
            reservedStrips = node.maxParticles;
        }

        for (uint32_t oi = 0u; oi < node.outputs.count; ++oi) {
            const Nef1OutputRow& out = plan.m_outputs.Data()[node.outputs.first + oi];
            rg.bundledCandidates &= static_cast<uint8_t>(out.bundledCandidates);
            if (out.kind == static_cast<uint8_t>(Nef1OutputKind::Trail)) {
                const Nef1HistoryRow& hRow = plan.m_histories.Data()[static_cast<uint32_t>(out.historyRow)];
                uint32_t trailPts = 0u;
                if (!CheckedMulU32(hRow.capacity, reservedStrips, trailPts) ||
                    !CheckedAddU32(rg.maxHistoryPoints, trailPts, rg.maxHistoryPoints)) {
                    return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                    hdr.assetGuid, "H", static_cast<uint32_t>(out.historyRow), hdr.sections[6u].offset,
                                    "group maxHistoryPoints overflow", node.emitterId);
                }
            }
        }
    }

    // Add death-edge reservations to groups
    for (uint32_t e = 0u; e < eCount; ++e) {
        const Nef1DeathEdgeRow& edge = plan.m_deathEdges.Data()[e];
        const uint8_t root = uf.Find(static_cast<uint8_t>(edge.parentNodeRow));
        for (uint32_t g = 0u; g < recGroupCount; ++g) {
            if (recGroups[g].root == root) {
                const uint32_t parentCap = plan.m_nodes.Data()[edge.parentNodeRow].maxParticles;
                uint32_t reqs = 0u;
                if (!CheckedAddU32(recGroups[g].maxParentEvents, parentCap, recGroups[g].maxParentEvents) ||
                    !CheckedMulU32(parentCap, edge.childCount, reqs) ||
                    !CheckedAddU32(recGroups[g].maxCascadeRequests, reqs, recGroups[g].maxCascadeRequests)) {
                    return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                    hdr.assetGuid, "E", e, hdr.sections[3u].offset + e * kNef1RowBytesE,
                                    "group cascade event reservation overflow");
                }
                break;
            }
        }
    }

    // Sort recomputed groups by ascending minEmitterId
    for (uint32_t i = 0u; i < recGroupCount; ++i) {
        for (uint32_t j = i + 1u; j < recGroupCount; ++j) {
            if (recGroups[j].minEmitterId < recGroups[i].minEmitterId) {
                const RecomputedGroup tmp = recGroups[i];
                recGroups[i] = recGroups[j];
                recGroups[j] = tmp;
            }
        }
    }

    if (recGroupCount != gCount) {
        return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion, hdr.assetGuid,
                        "G", 0u, hdr.sections[0u].offset, "G group count does not match recomputed dependency groups");
    }

    uint32_t totalLiveSlots = 0u;
    uint32_t totalHistoryPoints = 0u;
    uint32_t totalParentEvents = 0u;
    uint32_t totalCascadeRequests = 0u;

    for (uint32_t g = 0u; g < gCount; ++g) {
        const uint32_t gOff = hdr.sections[0u].offset + g * kNef1RowBytesG;
        const Nef1GroupRow& fileG = plan.m_groups.Data()[g];
        const RecomputedGroup& expG = recGroups[g];
        if (fileG.minEmitterId != expG.minEmitterId || fileG.memberBitmap != expG.memberBitmap) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion,
                            hdr.assetGuid, "G", g, gOff, "G group minEmitterId or memberBitmap mismatch");
        }
        // Catches offset 174 (G[1].semanticCandidates 5 -> 7) due to death dependency!
        if (fileG.semanticCandidates != expG.semanticCandidates) {
            return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Semantic, hdr.bodyVersion,
                            hdr.assetGuid, "G", g, gOff + 6u,
                            "G semanticCandidates conflicts with group module/dependency semantics",
                            fileG.minEmitterId, fileG.semanticCandidates);
        }
        const uint8_t expBundled = static_cast<uint8_t>(expG.bundledCandidates & expG.semanticCandidates);
        if (expBundled == 0u || (fileG.bundledCandidates & ~expG.semanticCandidates) != 0u ||
            fileG.bundledCandidates != expBundled) {
            return FailPlan(outDiag, ErrorCode::InvalidArgument, Nef1DiagStage::Semantic, hdr.bodyVersion,
                            hdr.assetGuid, "G", g, gOff + 7u,
                            "G bundledCandidates does not match intersection of semantic & output candidates",
                            fileG.minEmitterId, fileG.bundledCandidates, Nef1DiagReason::SemanticMismatch);
        }
        // Verify each output belonging to this group advertises the exact group bundledCandidates bitmask.
        for (uint32_t i = 0u; i < nCount; ++i) {
            if ((expG.memberBitmap & (1u << i)) == 0u) {
                continue;
            }
            const Nef1NodeRow& node = plan.m_nodes.Data()[i];
            for (uint32_t oi = 0u; oi < node.outputs.count; ++oi) {
                const uint32_t oRow = node.outputs.first + oi;
                const Nef1OutputRow& out = plan.m_outputs.Data()[oRow];
                if (out.bundledCandidates != fileG.bundledCandidates) {
                    return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                    hdr.assetGuid, "O", oRow,
                                    hdr.sections[5u].offset + oRow * kNef1RowBytesO + 28u,
                                    "O bundledCandidates disagrees with owning group bundledCandidates",
                                    node.emitterId, out.bundledCandidates, Nef1DiagReason::SemanticMismatch);
                }
            }
        }
        if (fileG.maxLiveSlots != expG.maxLiveSlots || fileG.maxHistoryPoints != expG.maxHistoryPoints ||
            fileG.maxParentEventsPerStep != expG.maxParentEvents ||
            fileG.maxCascadeBirthRequestsPerStep != expG.maxCascadeRequests) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion,
                            hdr.assetGuid, "G", g, gOff + 8u, "G reservation caps do not match recomputed bounds",
                            fileG.minEmitterId);
        }
        // Verify each node's groupRow points to this group
        for (uint32_t i = 0u; i < nCount; ++i) {
            if ((expG.memberBitmap & (1u << i)) != 0u && plan.m_nodes.Data()[i].groupRow != g) {
                return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion,
                                hdr.assetGuid, "N", i, hdr.sections[1u].offset + i * kNef1RowBytesN + 4u,
                                "N groupRow does not match recomputed dependency group",
                                plan.m_nodes.Data()[i].emitterId);
            }
        }
        if (!CheckedAddU32(totalLiveSlots, expG.maxLiveSlots, totalLiveSlots) ||
            !CheckedAddU32(totalHistoryPoints, expG.maxHistoryPoints, totalHistoryPoints) ||
            !CheckedAddU32(totalParentEvents, expG.maxParentEvents, totalParentEvents) ||
            !CheckedAddU32(totalCascadeRequests, expG.maxCascadeRequests, totalCascadeRequests)) {
            return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Semantic, hdr.bodyVersion,
                            hdr.assetGuid, "HEADER", 0u, 44u, "total effect capacity reservation overflow");
        }
    }

    if (totalParentEvents > kNef1MaxParentEventsPerStep) {
        return FailPlan(outDiag, ErrorCode::OutOfCapacity, Nef1DiagStage::Semantic, hdr.bodyVersion, hdr.assetGuid,
                        "HEADER", 0u, 52u, "total maxParentEventsPerStep exceeds 64");
    }
    if (hdr.maxLiveSlots != totalLiveSlots || hdr.maxHistoryPoints != totalHistoryPoints ||
        hdr.maxParentEventsPerStep != totalParentEvents ||
        hdr.maxCascadeBirthRequestsPerStep != totalCascadeRequests) {
        return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Semantic, hdr.bodyVersion, hdr.assetGuid,
                        "HEADER", 0u, 44u, "header reservation upper bounds mismatch recomputed sums");
    }

    // Compute canonical body SHA-256, NBL1 envelope SHA-256, and 64-bit plan digest.
    plan.m_bodySha256 = ComputeSha256(body);
    Sha256State envSha;
    const uint8_t nbl1[4] = {'N', 'B', 'L', '1'};
    envSha.Update(nbl1, 4u);
    envSha.Update(body.Data(), body.Size());
    plan.m_envelopeSha256 = envSha.Finalize();
    plan.m_planDigest64 = Fnv1a64(plan.m_bodySha256.bytes, 32u);
    plan.m_valid = true;
    return Result<Nef1Plan>::Success(std::move(plan));
}

Result<Nef1Plan> ValidateAndReadNef1Envelope(Span<const uint8_t> nbl1Blob, AllocatorContext allocator,
                                             const Sha256Digest* expectedEnvelopeSha256,
                                             Nef1Diagnostic* outDiag) noexcept {
    if (outDiag != nullptr) {
        outDiag->Reset();
    }
    if (nbl1Blob.Data() == nullptr || nbl1Blob.Size() < kNbl1EnvelopeBytes + kNef1HeaderBytes) {
        return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Envelope, 0u, 0u, "NBL1", 0u, 0u,
                        "NBL1 blob truncated", 0u, static_cast<uint32_t>(nbl1Blob.Size()),
                        Nef1DiagReason::EnvelopeTruncated);
    }
    if (nbl1Blob[0] != 'N' || nbl1Blob[1] != 'B' || nbl1Blob[2] != 'L' || nbl1Blob[3] != '1') {
        return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Envelope, 0u, 0u, "NBL1", 0u, 0u,
                        "invalid NBL1 envelope magic", 0u, 0u, Nef1DiagReason::EnvelopeBadMagic);
    }
    if (expectedEnvelopeSha256 != nullptr) {
        const Sha256Digest actual = ComputeSha256(nbl1Blob);
        if (actual != *expectedEnvelopeSha256) {
            return FailPlan(outDiag, ErrorCode::InvalidEncoding, Nef1DiagStage::Envelope, 0u, 0u, "NBL1", 0u, 0u,
                            "NBL1 outer SHA-256 digest mismatch", 0u, 0u, Nef1DiagReason::EnvelopeDigestMismatch);
        }
    }
    Span<const uint8_t> body(nbl1Blob.Data() + kNbl1EnvelopeBytes, nbl1Blob.Size() - kNbl1EnvelopeBytes);
    return ValidateAndReadNef1Body(body, allocator, outDiag);
}

// ============================================================================
// Deterministic NEF1 Peak Memory Budget & Per-Tier Path Estimator
// ============================================================================

namespace {

[[nodiscard]] uint64_t ComputeGroupCpuBytes(uint32_t liveSlots, uint32_t quadOutputs, uint32_t historyPoints,
                                            uint32_t parentEvents, uint32_t cascadeRequests) noexcept {
    const uint64_t perSlot = kNef1CpuParticleSlotBytes + kNef1CpuCompactionScratchBytes;
    uint64_t total = SatMulU64(liveSlots, perSlot);
    if (quadOutputs > 0u) {
        total = SatAddU64(total, SatMulU64(SatMulU64(liveSlots, quadOutputs), kNef1CpuQuadUploadBytes));
    }
    if (historyPoints > 0u) {
        const uint64_t trailStore = SatMulU64(historyPoints, kNef1CpuTrailPointBytes);
        const uint64_t trailUpload = SatMulU64(historyPoints, kNef1CpuTrailUploadPerPointBytes);
        total = SatAddU64(total, SatAddU64(trailStore, trailUpload));
    }
    if (parentEvents > 0u) {
        total = SatAddU64(total, SatMulU64(parentEvents, kNef1CpuDeathSnapshotBytes));
    }
    if (cascadeRequests > 0u) {
        total = SatAddU64(total, SatMulU64(cascadeRequests, 16u));
    }
    return total;
}

[[nodiscard]] uint64_t ComputeGroupAnalyticBytes(uint32_t liveSlots, uint32_t alphaCurveCount,
                                                 uint32_t nodeCount) noexcept {
    const uint64_t birthStream = AlignUpU64Local(SatMulU64(liveSlots, kNef1AnalyticBirthRecordBytes), 64u);
    const uint64_t uniforms = SatMulU64(nodeCount > 0u ? nodeCount : 1u, kNef1AnalyticUniformBytes);
    const uint64_t curveRows = SatMulU64(alphaCurveCount, kNef1AnalyticCurveRowBytes);
    return SatAddU64(SatAddU64(birthStream, uniforms), curveRows);
}

[[nodiscard]] uint64_t ComputeGroupComputeBytes(uint32_t liveSlots, uint32_t nodeCount, uint32_t quadOutputs,
                                                uint32_t trailOutputs, uint32_t historyPoints, uint32_t alphaCurves,
                                                uint32_t parentEvents, uint32_t cascadeRequests) noexcept {
    // Double-buffered (ping-pong) resident SoA state pages aligned to 256 bytes.
    const uint64_t singlePageRaw =
        SatAddU64(SatMulU64(nodeCount > 0u ? nodeCount : 1u, kNef1ComputePageHeaderBytes),
                  SatMulU64(liveSlots, kNef1ComputeParticleSlotBytes));
    const uint64_t pingPongPages = SatMulU64(AlignUpU64Local(singlePageRaw, kNef1ComputePageAlignBytes), 2u);
    // Visible index list (u32 per live slot) + indirect draw args per output.
    const uint64_t visibleList = AlignUpU64Local(SatMulU64(liveSlots, sizeof(uint32_t)), kNef1ComputePageAlignBytes);
    const uint64_t indirectArgs =
        AlignUpU64Local(SatMulU64(SatAddU64(quadOutputs, trailOutputs), kNef1ComputeIndirectEntryBytes), 64u);
    uint64_t total = SatAddU64(SatAddU64(pingPongPages, visibleList), indirectArgs);

    if (historyPoints > 0u) {
        const uint64_t histBuf =
            AlignUpU64Local(SatMulU64(historyPoints, kNef1ComputeTrailPointBytes), kNef1ComputePageAlignBytes);
        total = SatAddU64(total, histBuf);
    }
    if (alphaCurves > 0u) {
        total = SatAddU64(total, SatMulU64(alphaCurves, kNef1AnalyticCurveRowBytes));
    }
    if (parentEvents > 0u) {
        const uint64_t evBuf =
            AlignUpU64Local(SatMulU64(parentEvents, kNef1ComputeEventRecordBytes), kNef1ComputePageAlignBytes);
        total = SatAddU64(total, evBuf);
    }
    if (cascadeRequests > 0u) {
        const uint64_t reqBuf =
            AlignUpU64Local(SatMulU64(cascadeRequests, kNef1ComputeBirthRequestBytes), kNef1ComputePageAlignBytes);
        total = SatAddU64(total, reqBuf);
    }
    return total;
}

[[nodiscard]] uint32_t ScaleSlotsForTier(uint32_t slots, uint32_t nodeCount, uint8_t tier) noexcept {
    if (slots == 0u) {
        return 0u;
    }
    uint32_t divisor = 1u;
    switch (tier) {
        case 0u: divisor = 1u; break;
        case 1u: divisor = 2u; break;
        case 2u: divisor = 4u; break;
        case 3u: divisor = 8u; break;
        default: divisor = 1u; break;
    }
    const uint32_t scaled = slots / divisor;
    const uint32_t minFloor = nodeCount > 0u ? nodeCount : 1u;
    return scaled >= minFloor ? scaled : (minFloor <= slots ? minFloor : slots);
}

[[nodiscard]] uint32_t ScaleHistoryForTier(uint32_t historyPoints, uint8_t tier) noexcept {
    if (historyPoints == 0u) {
        return 0u;
    }
    if (tier == 0u) {
        return historyPoints;
    }
    if (tier == 1u) {
        const uint32_t half = historyPoints / 2u;
        return half >= 2u ? half : historyPoints;
    }
    // Low/Minimal preserve trail existence when authored, capping history at 1/4 (min 2 points).
    const uint32_t quarter = historyPoints / 4u;
    return quarter >= 2u ? quarter : (historyPoints >= 2u ? 2u : historyPoints);
}

[[nodiscard]] uint8_t RecommendGroupPathForTier(uint8_t semanticCandidates, uint8_t simMode, uint8_t tier) noexcept {
    if (simMode == static_cast<uint8_t>(Nef1SimMode::CpuOnly)) {
        return (semanticCandidates & Nef1Path_Cpu) != 0u ? static_cast<uint8_t>(Nef1Path_Cpu)
                                                         : static_cast<uint8_t>(Nef1Path_None);
    }
    if (simMode == static_cast<uint8_t>(Nef1SimMode::ForceGpu)) {
        if ((semanticCandidates & Nef1Path_Analytic) != 0u) {
            return Nef1Path_Analytic;
        }
        if ((semanticCandidates & Nef1Path_Compute) != 0u) {
            return Nef1Path_Compute;
        }
        return Nef1Path_None;
    }
    // Auto mode: High/Medium prefer Analytic -> Compute -> CPU; Low prefers Analytic -> CPU; Minimal prefers CPU.
    if (tier <= 1u) {
        if ((semanticCandidates & Nef1Path_Analytic) != 0u) {
            return Nef1Path_Analytic;
        }
        if ((semanticCandidates & Nef1Path_Compute) != 0u) {
            return Nef1Path_Compute;
        }
        return (semanticCandidates & Nef1Path_Cpu) != 0u ? static_cast<uint8_t>(Nef1Path_Cpu)
                                                         : static_cast<uint8_t>(Nef1Path_None);
    }
    if (tier == 2u) {
        if ((semanticCandidates & Nef1Path_Analytic) != 0u) {
            return Nef1Path_Analytic;
        }
        return (semanticCandidates & Nef1Path_Cpu) != 0u ? static_cast<uint8_t>(Nef1Path_Cpu)
                                                         : static_cast<uint8_t>(Nef1Path_None);
    }
    return (semanticCandidates & Nef1Path_Cpu) != 0u ? static_cast<uint8_t>(Nef1Path_Cpu)
                                                     : static_cast<uint8_t>(Nef1Path_None);
}

} // namespace

Nef1BudgetReport EstimateNef1PlanBudget(const Nef1Plan& plan) noexcept {
    Nef1BudgetReport report{};
    if (!plan.IsValid()) {
        return report;
    }

    const Nef1Header& hdr = plan.Header();
    const Span<const Nef1GroupRow> groups = plan.Groups();
    const Span<const Nef1NodeRow> nodes = plan.Nodes();
    const Span<const Nef1OutputRow> outputs = plan.Outputs();

    report.valid = true;
    report.assetGuid = hdr.assetGuid;
    report.stepHz = hdr.stepHz;
    report.simMode = hdr.mode;
    report.qualityTier = hdr.qualityTier;
    report.emitterCount = static_cast<uint32_t>(nodes.Size());
    report.groupCount = static_cast<uint32_t>(groups.Size());
    report.outputCount = static_cast<uint32_t>(outputs.Size());
    report.deathEdgeCount = static_cast<uint32_t>(plan.DeathEdges().Size());
    report.totalMaxLiveSlots = hdr.maxLiveSlots;
    report.totalMaxHistoryPoints = hdr.maxHistoryPoints;
    report.totalMaxParentEventsPerStep = hdr.maxParentEventsPerStep;
    report.totalMaxCascadeBirthRequestsPerStep = hdr.maxCascadeBirthRequestsPerStep;
    report.planBodyBytes = hdr.totalBodyBytes;

    for (uint32_t g = 0u; g < report.groupCount; ++g) {
        const Nef1GroupRow& gr = groups.Data()[g];
        Nef1GroupBudgetEstimate& est = report.groups[g];
        est = Nef1GroupBudgetEstimate{};
        est.groupRow = g;
        est.minEmitterId = gr.minEmitterId;
        est.memberBitmap = gr.memberBitmap;
        est.maxLiveSlots = gr.maxLiveSlots;
        est.maxHistoryPoints = gr.maxHistoryPoints;
        est.maxParentEventsPerStep = gr.maxParentEventsPerStep;
        est.maxCascadeBirthRequestsPerStep = gr.maxCascadeBirthRequestsPerStep;
        est.semanticCandidates = gr.semanticCandidates;
        est.bundledCandidates = gr.bundledCandidates;

        for (size_t ni = 0u; ni < nodes.Size(); ++ni) {
            const Nef1NodeRow& nr = nodes.Data()[ni];
            if (nr.groupRow != g) {
                continue;
            }
            ++est.nodeCount;
            if (nr.alphaKeys.count > 0u) {
                ++est.alphaCurveCount;
            }
            for (uint32_t oi = 0u; oi < nr.outputs.count; ++oi) {
                const Nef1OutputRow& o = outputs.Data()[nr.outputs.first + oi];
                if (o.kind == static_cast<uint8_t>(Nef1OutputKind::Trail)) {
                    ++est.trailOutputCount;
                } else {
                    ++est.quadOutputCount;
                }
            }
        }

        if ((gr.semanticCandidates & Nef1Path_Cpu) != 0u) {
            est.peakCpuBytes = ComputeGroupCpuBytes(est.maxLiveSlots, est.quadOutputCount, est.maxHistoryPoints,
                                                    est.maxParentEventsPerStep, est.maxCascadeBirthRequestsPerStep);
            report.peakCpuBytes = SatAddU64(report.peakCpuBytes, est.peakCpuBytes);
        }
        if ((gr.semanticCandidates & Nef1Path_Analytic) != 0u) {
            est.peakAnalyticBytes = ComputeGroupAnalyticBytes(est.maxLiveSlots, est.alphaCurveCount, est.nodeCount);
            report.peakAnalyticBytes = SatAddU64(report.peakAnalyticBytes, est.peakAnalyticBytes);
        }
        if ((gr.semanticCandidates & Nef1Path_Compute) != 0u) {
            est.peakComputeBytes = ComputeGroupComputeBytes(
                est.maxLiveSlots, est.nodeCount, est.quadOutputCount, est.trailOutputCount, est.maxHistoryPoints,
                est.alphaCurveCount, est.maxParentEventsPerStep, est.maxCascadeBirthRequestsPerStep);
            report.peakComputeBytes = SatAddU64(report.peakComputeBytes, est.peakComputeBytes);
        }
    }

    for (uint8_t tier = 0u; tier < 4u; ++tier) {
        Nef1TierPathRecommendation& tr = report.tierRecommendations[tier];
        tr = Nef1TierPathRecommendation{};
        tr.qualityTier = tier;
        tr.allGroupsSatisfied = true;

        for (uint32_t g = 0u; g < report.groupCount; ++g) {
            const Nef1GroupBudgetEstimate& ge = report.groups[g];
            const uint32_t scaledSlots = ScaleSlotsForTier(ge.maxLiveSlots, ge.nodeCount, tier);
            const uint32_t scaledHist = ScaleHistoryForTier(ge.maxHistoryPoints, tier);
            tr.scaledLiveSlots += scaledSlots;
            tr.scaledHistoryPoints += scaledHist;

            const uint8_t recPath = RecommendGroupPathForTier(ge.semanticCandidates, hdr.mode, tier);
            tr.recommendedGroupPaths[g] = recPath;
            if (recPath == Nef1Path_None) {
                tr.allGroupsSatisfied = false;
            } else if (recPath == Nef1Path_Cpu) {
                const uint64_t b = ComputeGroupCpuBytes(scaledSlots, ge.quadOutputCount, scaledHist,
                                                        ge.maxParentEventsPerStep, ge.maxCascadeBirthRequestsPerStep);
                tr.estimatedCpuBytes = SatAddU64(tr.estimatedCpuBytes, b);
            } else if (recPath == Nef1Path_Analytic) {
                const uint64_t b = ComputeGroupAnalyticBytes(scaledSlots, ge.alphaCurveCount, ge.nodeCount);
                tr.estimatedAnalyticBytes = SatAddU64(tr.estimatedAnalyticBytes, b);
            } else if (recPath == Nef1Path_Compute) {
                const uint64_t b = ComputeGroupComputeBytes(
                    scaledSlots, ge.nodeCount, ge.quadOutputCount, ge.trailOutputCount, scaledHist,
                    ge.alphaCurveCount, ge.maxParentEventsPerStep, ge.maxCascadeBirthRequestsPerStep);
                tr.estimatedComputeBytes = SatAddU64(tr.estimatedComputeBytes, b);
            }
        }
    }

    return report;
}

} // namespace nova::vfx
