#include "presentation_catalog.hpp"

#include <math.h>
#include <string.h>

namespace nova::asset {
namespace {

constexpr uint32_t kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

uint32_t RotR32(uint32_t x, unsigned n) noexcept {
    return (x >> n) | (x << (32u - n));
}

uint16_t ReadU16Le(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(uint32_t(p[0]) | (uint32_t(p[1]) << 8u));
}

uint32_t ReadU32Le(const uint8_t* p) noexcept {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8u) | (uint32_t(p[2]) << 16u) | (uint32_t(p[3]) << 24u);
}

int32_t ReadI32Le(const uint8_t* p) noexcept {
    const uint32_t raw = ReadU32Le(p);
    int32_t value = 0;
    memcpy(&value, &raw, sizeof(value));
    return value;
}

uint64_t ReadU64Le(const uint8_t* p) noexcept {
    return uint64_t(ReadU32Le(p)) | (uint64_t(ReadU32Le(p + 4u)) << 32u);
}

float ReadF32Le(const uint8_t* p) noexcept {
    const uint32_t raw = ReadU32Le(p);
    float value = 0.0f;
    memcpy(&value, &raw, sizeof(value));
    return value;
}

double ReadF64Le(const uint8_t* p) noexcept {
    const uint64_t raw = ReadU64Le(p);
    double value = 0.0;
    memcpy(&value, &raw, sizeof(value));
    return value;
}

void WriteU32Le(uint8_t out[4], uint32_t v) noexcept {
    out[0] = uint8_t(v & 0xFFu);
    out[1] = uint8_t((v >> 8u) & 0xFFu);
    out[2] = uint8_t((v >> 16u) & 0xFFu);
    out[3] = uint8_t((v >> 24u) & 0xFFu);
}

bool HasMagic4(Bytes bytes, const char magic[4]) noexcept {
    return bytes.Data() != nullptr && bytes.Size() >= 4u && memcmp(bytes.Data(), magic, 4u) == 0;
}

uint32_t Gcd32(uint32_t a, uint32_t b) noexcept {
    while (b != 0u) {
        const uint32_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

Error FailDiag(CatalogDiagnostic* diag, CatalogErrorLayer layer, ErrorCode code, const char* tableName,
               const char* detail, AssetGUID guid = 0u, uint32_t variant = 0u, uint32_t recordIndex = UINT32_MAX,
               uint32_t itemIndex = UINT32_MAX, uint64_t byteOffset = 0u) noexcept {
    if (diag != nullptr) {
        diag->layer = layer;
        diag->code = code;
        diag->guid = guid;
        diag->variant = variant;
        diag->recordIndex = recordIndex;
        diag->itemIndex = itemIndex;
        diag->byteOffset = byteOffset;
        diag->tableName = tableName;
        diag->detail = detail;
    }
    const uint32_t pos = byteOffset <= UINT32_MAX ? uint32_t(byteOffset) : UINT32_MAX;
    return Error{code, "PresentationCatalog", detail, pos};
}

// Min-heap of uint32_t record indices using Foundation Array (zero STL).
bool MinHeapPush(Array<uint32_t>& heap, uint32_t value) noexcept {
    if (!heap.TryPushBack(value)) {
        return false;
    }
    size_t idx = heap.Size() - 1u;
    uint32_t* data = heap.Data();
    while (idx > 0u) {
        const size_t parent = (idx - 1u) / 2u;
        if (data[parent] <= data[idx]) {
            break;
        }
        const uint32_t tmp = data[parent];
        data[parent] = data[idx];
        data[idx] = tmp;
        idx = parent;
    }
    return true;
}

uint32_t MinHeapPop(Array<uint32_t>& heap) noexcept {
    uint32_t* data = heap.Data();
    const uint32_t result = data[0];
    const size_t lastIdx = heap.Size() - 1u;
    data[0] = data[lastIdx];
    heap.PopBack();
    const size_t n = heap.Size();
    size_t idx = 0u;
    for (;;) {
        const size_t left = idx * 2u + 1u;
        const size_t right = left + 1u;
        size_t smallest = idx;
        if (left < n && data[left] < data[smallest]) {
            smallest = left;
        }
        if (right < n && data[right] < data[smallest]) {
            smallest = right;
        }
        if (smallest == idx) {
            break;
        }
        const uint32_t tmp = data[idx];
        data[idx] = data[smallest];
        data[smallest] = tmp;
        idx = smallest;
    }
    return result;
}

bool ScaleSpriteAxis(uint32_t dim, uint32_t num, uint32_t den, uint32_t& outScaled) noexcept {
    if (dim == 0u || num == 0u || den == 0u) {
        return false;
    }
    const uint64_t twoDim = 2ull * uint64_t(dim);
    if (uint64_t(num) > (UINT64_MAX - uint64_t(den)) / twoDim) {
        return false;
    }
    const uint64_t numerator = twoDim * uint64_t(num) + uint64_t(den);
    const uint64_t denominator = 2ull * uint64_t(den);
    uint64_t scaled = numerator / denominator;
    if (scaled == 0u) {
        scaled = 1u;
    }
    if (scaled > 4096u) {
        return false;
    }
    outScaled = uint32_t(scaled);
    return true;
}

Result<void> ValidateTaggedModuleBody(Bytes body, const char magic[4], uint16_t expectedBodyVersion,
                                      const char* tableName, CatalogDiagnostic* diag) noexcept {
    if (!body.Data() || body.Size() < 12u || memcmp(body.Data(), magic, 4u) != 0) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, tableName, "body header");
    }
    const uint16_t ver = ReadU16Le(body.Data() + 4u);
    const uint16_t hdrOrRes = ReadU16Le(body.Data() + 6u);
    const uint32_t totalBytes = ReadU32Le(body.Data() + 8u);
    if (ver != expectedBodyVersion) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::VersionMismatch, tableName, "body version", 0u,
                        0u, UINT32_MAX, UINT32_MAX, 4u);
    }
    if (totalBytes != body.Size()) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, tableName,
                        "body size mismatch", 0u, 0u, UINT32_MAX, UINT32_MAX, 8u);
    }
    if (memcmp(magic, "NMT1", 4u) == 0 && hdrOrRes == 112u) {
        // Full P09 NMT1 v1 binary material format (112B header + materialId + passId + fields[48B] + deps[16B]).
        if (body.Size() < 112u) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, tableName,
                            "truncated NMT1 112B header", 0u, 0u, UINT32_MAX, UINT32_MAX, 6u);
        }
        const uint8_t* p = body.Data();
        const uint32_t res0 = ReadU32Le(p + 12u);
        const uint64_t assetGuid = ReadU64Le(p + 16u);
        Sha256Digest fieldSha{};
        Sha256Digest depSha{};
        memcpy(fieldSha.bytes, p + 24u, 32u);
        memcpy(depSha.bytes, p + 56u, 32u);
        const uint16_t matLen = ReadU16Le(p + 88u);
        const uint16_t passLen = ReadU16Le(p + 90u);
        const uint16_t fieldCnt = ReadU16Le(p + 92u);
        const uint16_t depCnt = ReadU16Le(p + 94u);
        const uint32_t fixedBytes = ReadU32Le(p + 96u);
        const uint32_t blend = ReadU32Le(p + 100u);
        const uint32_t flags = ReadU32Le(p + 104u);
        const uint32_t res1 = ReadU32Le(p + 108u);
        if (res0 != 0u || res1 != 0u || assetGuid == 0u || matLen == 0u || passLen == 0u || fixedBytes > 256u ||
            blend > 6u || (flags & ~3u) != 0u) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, tableName,
                            "invalid NMT1 112B header fields", assetGuid, 0u, UINT32_MAX, UINT32_MAX, 12u);
        }
        const uint64_t expectedLen =
            112ull + uint64_t(matLen) + uint64_t(passLen) + uint64_t(fieldCnt) * 48ull + uint64_t(depCnt) * 16ull;
        if (expectedLen != uint64_t(body.Size())) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, tableName,
                            "NMT1 section length mismatch", assetGuid, 0u, UINT32_MAX, UINT32_MAX, 88u);
        }
        const size_t matOff = 112u;
        const size_t passOff = matOff + matLen;
        const size_t fieldOff = passOff + passLen;
        const size_t fieldBytes = size_t(fieldCnt) * 48u;
        const size_t depOff = fieldOff + fieldBytes;
        const size_t depBytes = size_t(depCnt) * 16u;
        if (!ValidateUtf8(reinterpret_cast<const char*>(p + matOff), matLen).IsValid() ||
            !ValidateUtf8(reinterpret_cast<const char*>(p + passOff), passLen).IsValid()) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::InvalidEncoding, tableName,
                            "invalid UTF-8 in NMT1 materialId or passId", assetGuid, 0u, UINT32_MAX, UINT32_MAX,
                            matOff);
        }
        if (ComputeSha256({p + fieldOff, fieldBytes}) != fieldSha ||
            ComputeSha256({p + depOff, depBytes}) != depSha) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, tableName,
                            "NMT1 field or dependency table SHA-256 mismatch", assetGuid, 0u, UINT32_MAX, UINT32_MAX,
                            fieldOff);
        }
        return {};
    }
    if (hdrOrRes != 0u && hdrOrRes != 12u) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, tableName,
                        "body reserved or header size invalid", 0u, 0u, UINT32_MAX, UINT32_MAX, 6u);
    }
    return {};
}

bool StrictPresentationContentValidator(void*, AssetType type, Span<const uint8_t> bytes, uint32_t maxDim) noexcept {
    if (!bytes.Data() || bytes.Size() == 0u) {
        return false;
    }
    if (type == AssetType::Texture) {
        if (HasMagic4(bytes, "NRG1")) {
            return bool(Nrg1TextureView::Parse(bytes, maxDim));
        }
        if (HasMagic4(bytes, "NAT2")) {
            return bool(Nat2AtlasView::Parse(bytes, maxDim));
        }
        return false;
    }
    if (type == AssetType::Blob) {
        auto bodyRes = UnwrapNbl1Envelope(bytes);
        if (!bodyRes) {
            return false;
        }
        const Bytes body = bodyRes.Value();
        // Require a recognized structured presentation payload header (never accept 1-byte raw NBL1).
        if (body.Size() < 12u) {
            return false;
        }
        return HasMagic4(body, "NSM1") || HasMagic4(body, "NPTR") || HasMagic4(body, "NEF1") ||
               HasMagic4(body, "NMT1") || HasMagic4(body, "NMS1") || HasMagic4(body, "SPN1");
    }
    return false;
}

} // namespace

// ============================================================================
// SHA-256 & GUID Utilities
// ============================================================================

bool Sha256Digest::IsZero() const noexcept {
    for (uint32_t i = 0u; i < 32u; ++i) {
        if (bytes[i] != 0u) {
            return false;
        }
    }
    return true;
}

bool Sha256Digest::operator==(const Sha256Digest& other) const noexcept {
    return memcmp(bytes, other.bytes, 32u) == 0;
}

Sha256Hasher::Sha256Hasher() noexcept {
    Reset();
}

void Sha256Hasher::Reset() noexcept {
    m_state[0] = 0x6a09e667u;
    m_state[1] = 0xbb67ae85u;
    m_state[2] = 0x3c6ef372u;
    m_state[3] = 0xa54ff53au;
    m_state[4] = 0x510e527fu;
    m_state[5] = 0x9b05688cu;
    m_state[6] = 0x1f83d9abu;
    m_state[7] = 0x5be0cd19u;
    m_totalBytes = 0u;
    m_bufferLen = 0u;
}

void Sha256Hasher::CompressBlock(const uint8_t block[64]) noexcept {
    uint32_t w[64]{};
    for (unsigned i = 0u; i < 16u; ++i) {
        const size_t off = size_t(i) * 4u;
        w[i] = (uint32_t(block[off]) << 24u) | (uint32_t(block[off + 1u]) << 16u) |
               (uint32_t(block[off + 2u]) << 8u) | uint32_t(block[off + 3u]);
    }
    for (unsigned i = 16u; i < 64u; ++i) {
        const uint32_t x = w[i - 15u];
        const uint32_t y = w[i - 2u];
        const uint32_t s0 = RotR32(x, 7u) ^ RotR32(x, 18u) ^ (x >> 3u);
        const uint32_t s1 = RotR32(y, 17u) ^ RotR32(y, 19u) ^ (y >> 10u);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }
    uint32_t a = m_state[0];
    uint32_t b = m_state[1];
    uint32_t c = m_state[2];
    uint32_t d = m_state[3];
    uint32_t e = m_state[4];
    uint32_t f = m_state[5];
    uint32_t g = m_state[6];
    uint32_t h = m_state[7];
    for (unsigned i = 0u; i < 64u; ++i) {
        const uint32_t S1 = RotR32(e, 6u) ^ RotR32(e, 11u) ^ RotR32(e, 25u);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t temp1 = h + S1 + ch + kSha256K[i] + w[i];
        const uint32_t S0 = RotR32(a, 2u) ^ RotR32(a, 13u) ^ RotR32(a, 22u);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t temp2 = S0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }
    m_state[0] += a;
    m_state[1] += b;
    m_state[2] += c;
    m_state[3] += d;
    m_state[4] += e;
    m_state[5] += f;
    m_state[6] += g;
    m_state[7] += h;
}

void Sha256Hasher::Update(const void* data, size_t size) noexcept {
    if (!data || size == 0u) {
        return;
    }
    const uint8_t* p = static_cast<const uint8_t*>(data);
    m_totalBytes += uint64_t(size);
    if (m_bufferLen > 0u) {
        const size_t take = (64u - m_bufferLen) < size ? size_t(64u - m_bufferLen) : size;
        memcpy(m_buffer + m_bufferLen, p, take);
        m_bufferLen += uint32_t(take);
        p += take;
        size -= take;
        if (m_bufferLen == 64u) {
            CompressBlock(m_buffer);
            m_bufferLen = 0u;
        }
    }
    while (size >= 64u) {
        CompressBlock(p);
        p += 64u;
        size -= 64u;
    }
    if (size > 0u) {
        memcpy(m_buffer, p, size);
        m_bufferLen = uint32_t(size);
    }
}

Sha256Digest Sha256Hasher::Finalize() noexcept {
    const uint64_t bitLen = m_totalBytes * 8ull;
    m_buffer[m_bufferLen++] = 0x80u;
    if (m_bufferLen > 56u) {
        memset(m_buffer + m_bufferLen, 0, size_t(64u - m_bufferLen));
        CompressBlock(m_buffer);
        m_bufferLen = 0u;
    }
    memset(m_buffer + m_bufferLen, 0, size_t(56u - m_bufferLen));
    for (unsigned i = 0u; i < 8u; ++i) {
        m_buffer[56u + i] = uint8_t((bitLen >> (56u - 8u * i)) & 0xFFu);
    }
    CompressBlock(m_buffer);
    Sha256Digest out{};
    for (unsigned i = 0u; i < 8u; ++i) {
        out.bytes[i * 4u + 0u] = uint8_t((m_state[i] >> 24u) & 0xFFu);
        out.bytes[i * 4u + 1u] = uint8_t((m_state[i] >> 16u) & 0xFFu);
        out.bytes[i * 4u + 2u] = uint8_t((m_state[i] >> 8u) & 0xFFu);
        out.bytes[i * 4u + 3u] = uint8_t(m_state[i] & 0xFFu);
    }
    return out;
}

Sha256Digest ComputeSha256(Bytes data) noexcept {
    Sha256Hasher hasher;
    hasher.Update(data);
    return hasher.Finalize();
}

void FormatSha256Hex(const Sha256Digest& digest, char outHex[64]) noexcept {
    static constexpr char kHex[] = "0123456789abcdef";
    for (unsigned i = 0u; i < 32u; ++i) {
        outHex[i * 2u + 0u] = kHex[(digest.bytes[i] >> 4u) & 0xFu];
        outHex[i * 2u + 1u] = kHex[digest.bytes[i] & 0xFu];
    }
}

bool ParseSha256Hex(StringView hex, Sha256Digest& outDigest) noexcept {
    if (hex.Size() != 64u) {
        return false;
    }
    Sha256Digest tmp{};
    for (unsigned i = 0u; i < 32u; ++i) {
        uint8_t byteVal = 0u;
        for (unsigned nib = 0u; nib < 2u; ++nib) {
            const char c = hex[i * 2u + nib];
            uint8_t v = 0u;
            if (c >= '0' && c <= '9') {
                v = uint8_t(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                v = uint8_t(c - 'a' + 10);
            } else {
                return false;
            }
            byteVal = uint8_t((byteVal << 4u) | v);
        }
        tmp.bytes[i] = byteVal;
    }
    outDigest = tmp;
    return true;
}

bool ParseAssetGuidHex(StringView hex, AssetGUID& outGuid) noexcept {
    if (hex.Size() != 16u) {
        return false;
    }
    uint64_t val = 0u;
    for (unsigned i = 0u; i < 16u; ++i) {
        const char c = hex[i];
        uint64_t digit = 0u;
        if (c >= '0' && c <= '9') {
            digit = uint64_t(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = uint64_t(c - 'a' + 10);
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

void FormatAssetGuidHex(AssetGUID guid, char outHex[16]) noexcept {
    static constexpr char kHex[] = "0123456789abcdef";
    for (unsigned i = 0u; i < 16u; ++i) {
        const unsigned shift = 60u - i * 4u;
        outHex[i] = kHex[(guid >> shift) & 0xFu];
    }
}

Result<AssetType> MapCatalogKindToAssetType(CatalogKind kind) noexcept {
    switch (kind) {
        case CatalogKind::TextureNrg1:
        case CatalogKind::AtlasNat2:
            return AssetType::Texture;
        case CatalogKind::SpriteMap:
        case CatalogKind::PrefabTree:
        case CatalogKind::Material:
        case CatalogKind::Effect:
        case CatalogKind::Mesh:
        case CatalogKind::Spine:
            return AssetType::Blob;
        case CatalogKind::Unknown:
            break;
    }
    return Error{ErrorCode::IncompatibleContent, "PresentationCatalog", "unknown catalog kind"};
}

uint16_t ExpectedCatalogBodyVersion(CatalogKind kind) noexcept {
    switch (kind) {
        case CatalogKind::TextureNrg1:
            return 1u;
        case CatalogKind::AtlasNat2:
            return 2u;
        case CatalogKind::SpriteMap:
        case CatalogKind::PrefabTree:
        case CatalogKind::Material:
        case CatalogKind::Effect:
        case CatalogKind::Mesh:
        case CatalogKind::Spine:
            return 1u;
        case CatalogKind::Unknown:
            break;
    }
    return 0u;
}

// ============================================================================
// NPAC v1 PresentationCatalog
// ============================================================================

Result<PresentationCatalog> PresentationCatalog::Parse(AllocatorContext allocator, Bytes catalogBytes,
                                                       bool hasPayloadTotalBytes, uint64_t payloadTotalBytes,
                                                       CatalogLimits limits, CatalogDiagnostic* diag) {
    if (diag != nullptr) {
        *diag = CatalogDiagnostic{};
    }
    if (!allocator.IsValid()) {
        return FailDiag(diag, CatalogErrorLayer::Header, ErrorCode::InvalidArgument, "NPAC", "invalid allocator");
    }
    if (!catalogBytes.Data() || catalogBytes.Size() < kHeaderBytes || catalogBytes.Size() > limits.maxCatalogBytes) {
        return FailDiag(diag, CatalogErrorLayer::Header, ErrorCode::IncompatibleContent, "NPAC", "catalog header bounds");
    }
    const uint8_t* p = catalogBytes.Data();
    if (memcmp(p, "NPAC", 4u) != 0) {
        return FailDiag(diag, CatalogErrorLayer::Header, ErrorCode::IncompatibleContent, "NPAC", "invalid magic");
    }
    const uint16_t major = ReadU16Le(p + 4u);
    const uint16_t minor = ReadU16Le(p + 6u);
    if (major != kMajorVersion || minor != kMinorVersion) {
        return FailDiag(diag, CatalogErrorLayer::Header, ErrorCode::VersionMismatch, "NPAC", "unsupported version", 0u,
                        0u, UINT32_MAX, UINT32_MAX, 4u);
    }
    const uint32_t features = ReadU32Le(p + 8u);
    const uint32_t recordCount = ReadU32Le(p + 12u);
    const uint32_t edgeCount = ReadU32Le(p + 16u);
    const uint32_t rootCount = ReadU32Le(p + 20u);
    const uint32_t res0 = ReadU32Le(p + 24u);
    const uint32_t res1 = ReadU32Le(p + 28u);
    if (features != 0u || res0 != 0u || res1 != 0u) {
        return FailDiag(diag, CatalogErrorLayer::Header, ErrorCode::IncompatibleContent, "NPAC",
                        "nonzero feature or reserved header fields", 0u, 0u, UINT32_MAX, UINT32_MAX, 8u);
    }
    if (recordCount == 0u) {
        if (!limits.allowEmptyCatalog || edgeCount != 0u || rootCount != 0u ||
            catalogBytes.Size() != kHeaderBytes || (hasPayloadTotalBytes && payloadTotalBytes != 0u)) {
            return FailDiag(diag, CatalogErrorLayer::Header, ErrorCode::OutOfCapacity, "NPAC", "empty catalog rejected",
                            0u, 0u, UINT32_MAX, UINT32_MAX, 12u);
        }
        PresentationCatalog emptyCat;
        emptyCat.m_major = major;
        emptyCat.m_minor = minor;
        emptyCat.m_featureFlags = features;
        emptyCat.m_catalogDigest = ComputeSha256(catalogBytes);
        emptyCat.m_records = Array<CatalogRecord>(allocator);
        emptyCat.m_edges = Array<uint32_t>(allocator);
        emptyCat.m_roots = Array<uint32_t>(allocator);
        emptyCat.m_topoOrder = Array<uint32_t>(allocator);
        emptyCat.m_closureDigests = Array<Sha256Digest>(allocator);
        return emptyCat;
    }
    if (recordCount > limits.maxRecords || edgeCount > limits.maxEdges || rootCount == 0u || rootCount > recordCount) {
        return FailDiag(diag, CatalogErrorLayer::Header, ErrorCode::OutOfCapacity, "NPAC", "header table counts", 0u,
                        0u, UINT32_MAX, UINT32_MAX, 12u);
    }
    // Checked 64-bit size calculation: 32 + 80*N + 4*E + 4*R == catalogBytes.Size().
    const uint64_t recordsBytes = uint64_t(recordCount) * uint64_t(kRecordBytes);
    const uint64_t edgesBytes = uint64_t(edgeCount) * 4ull;
    const uint64_t rootsBytes = uint64_t(rootCount) * 4ull;
    const uint64_t expectedCatalogBytes = uint64_t(kHeaderBytes) + recordsBytes + edgesBytes + rootsBytes;
    if (expectedCatalogBytes != uint64_t(catalogBytes.Size())) {
        return FailDiag(diag, CatalogErrorLayer::Header, ErrorCode::IncompatibleContent, "NPAC",
                        "catalog byte length mismatch", 0u, 0u, UINT32_MAX, UINT32_MAX, 0u);
    }

    PresentationCatalog cat;
    cat.m_major = major;
    cat.m_minor = minor;
    cat.m_featureFlags = features;
    cat.m_catalogDigest = ComputeSha256(catalogBytes);
    cat.m_records = Array<CatalogRecord>(allocator);
    cat.m_edges = Array<uint32_t>(allocator);
    cat.m_roots = Array<uint32_t>(allocator);
    cat.m_topoOrder = Array<uint32_t>(allocator);
    cat.m_closureDigests = Array<Sha256Digest>(allocator);

    if (!cat.m_records.Reserve(recordCount) || !cat.m_edges.Reserve(edgeCount) || !cat.m_roots.Reserve(rootCount) ||
        !cat.m_topoOrder.Reserve(recordCount) || !cat.m_closureDigests.Reserve(recordCount)) {
        return FailDiag(diag, CatalogErrorLayer::Header, ErrorCode::OutOfMemory, "NPAC", "catalog table allocation");
    }

    // Parse & validate records table.
    uint64_t prevGuid = 0u;
    uint32_t prevVariant = 0u;
    uint32_t edgeCursor = 0u;
    uint64_t payloadCursor = 0u;
    for (uint32_t i = 0u; i < recordCount; ++i) {
        const uint64_t recOff = uint64_t(kHeaderBytes) + uint64_t(i) * uint64_t(kRecordBytes);
        const uint8_t* r = p + size_t(recOff);
        CatalogRecord rec{};
        rec.guid = ReadU64Le(r + 0u);
        rec.variant = ReadU32Le(r + 8u);
        const uint16_t rawKind = ReadU16Le(r + 12u);
        rec.bodyVersion = ReadU16Le(r + 14u);
        rec.contentVersion = ReadU64Le(r + 16u);
        rec.payloadOffset = ReadU64Le(r + 24u);
        rec.payloadBytes = ReadU32Le(r + 32u);
        rec.edgeStart = ReadU32Le(r + 36u);
        rec.edgeCount = ReadU32Le(r + 40u);
        const uint32_t recReserved = ReadU32Le(r + 44u);
        memcpy(rec.sha256.bytes, r + 48u, 32u);

        if (rec.guid == 0u) {
            return FailDiag(diag, CatalogErrorLayer::RecordTable, ErrorCode::InvalidArgument, "records",
                            "zero asset GUID", 0u, rec.variant, i, i, recOff);
        }
        if (i > 0u) {
            if (rec.guid == prevGuid && rec.variant == prevVariant) {
                return FailDiag(diag, CatalogErrorLayer::RecordTable, ErrorCode::DuplicateKey, "records",
                                "duplicate (guid, variant)", rec.guid, rec.variant, i, i, recOff);
            }
            if (rec.guid < prevGuid || (rec.guid == prevGuid && rec.variant < prevVariant)) {
                return FailDiag(diag, CatalogErrorLayer::RecordTable, ErrorCode::IncompatibleContent, "records",
                                "records not strictly ascending by (guid, variant)", rec.guid, rec.variant, i, i,
                                recOff);
            }
        }
        prevGuid = rec.guid;
        prevVariant = rec.variant;

        if (!IsValidCatalogKind(rawKind)) {
            return FailDiag(diag, CatalogErrorLayer::RecordTable, ErrorCode::IncompatibleContent, "records",
                            "unknown catalog kind", rec.guid, rec.variant, i, i, recOff + 12u);
        }
        rec.kind = static_cast<CatalogKind>(rawKind);
        if (rec.bodyVersion == 0u || rec.bodyVersion != ExpectedCatalogBodyVersion(rec.kind)) {
            return FailDiag(diag, CatalogErrorLayer::RecordTable, ErrorCode::VersionMismatch, "records",
                            "invalid or mismatched bodyVersion", rec.guid, rec.variant, i, i, recOff + 14u);
        }
        if (rec.contentVersion == 0u) {
            return FailDiag(diag, CatalogErrorLayer::RecordTable, ErrorCode::InvalidArgument, "records",
                            "zero contentVersion", rec.guid, rec.variant, i, i, recOff + 16u);
        }
        if (recReserved != 0u) {
            return FailDiag(diag, CatalogErrorLayer::RecordTable, ErrorCode::IncompatibleContent, "records",
                            "nonzero record reserved field", rec.guid, rec.variant, i, i, recOff + 44u);
        }
        if (rec.payloadBytes == 0u || rec.payloadBytes > limits.maxPayloadBytes) {
            return FailDiag(diag, CatalogErrorLayer::PayloadBounds, ErrorCode::OutOfCapacity, "records",
                            "payloadBytes out of bounds", rec.guid, rec.variant, i, i, recOff + 32u);
        }
        if (rec.payloadOffset != payloadCursor) {
            return FailDiag(diag, CatalogErrorLayer::PayloadBounds, ErrorCode::IncompatibleContent, "records",
                            "payload range overlap or gap", rec.guid, rec.variant, i, i, recOff + 24u);
        }
        if (uint64_t(rec.payloadBytes) > limits.maxTotalPayloadBytes - payloadCursor) {
            return FailDiag(diag, CatalogErrorLayer::PayloadBounds, ErrorCode::OutOfCapacity, "records",
                            "total payload budget exceeded", rec.guid, rec.variant, i, i, recOff + 32u);
        }
        if (hasPayloadTotalBytes) {
            if (rec.payloadOffset > payloadTotalBytes || uint64_t(rec.payloadBytes) > payloadTotalBytes - rec.payloadOffset) {
                return FailDiag(diag, CatalogErrorLayer::PayloadBounds, ErrorCode::IncompatibleContent, "records",
                                "payload exceeds payload blob size", rec.guid, rec.variant, i, i, recOff + 24u);
            }
        }
        payloadCursor += uint64_t(rec.payloadBytes);

        if (rec.edgeCount > limits.maxEdgesPerRecord || rec.edgeStart != edgeCursor ||
            rec.edgeCount > edgeCount - edgeCursor) {
            return FailDiag(diag, CatalogErrorLayer::EdgeTable, ErrorCode::IncompatibleContent, "records",
                            "edge range mismatch or overflow", rec.guid, rec.variant, i, i, recOff + 36u);
        }
        edgeCursor += rec.edgeCount;

        if (!cat.m_records.TryPushBack(rec)) {
            return FailDiag(diag, CatalogErrorLayer::RecordTable, ErrorCode::OutOfMemory, "records", "push record");
        }
    }
    if (edgeCursor != edgeCount) {
        return FailDiag(diag, CatalogErrorLayer::EdgeTable, ErrorCode::IncompatibleContent, "edges",
                        "unconsumed edges in edge table");
    }
    if (hasPayloadTotalBytes && payloadCursor != payloadTotalBytes) {
        return FailDiag(diag, CatalogErrorLayer::PayloadBounds, ErrorCode::IncompatibleContent, "records",
                        "payload blob trailing or missing bytes", 0u, 0u, UINT32_MAX, UINT32_MAX, payloadCursor);
    }
    cat.m_totalPayloadBytes = payloadCursor;

    // Parse & validate edges table (strictly ascending unique per row, no self-loops).
    const uint64_t edgesOffset = uint64_t(kHeaderBytes) + recordsBytes;
    for (uint32_t i = 0u; i < recordCount; ++i) {
        const CatalogRecord& rec = cat.m_records.Data()[i];
        uint32_t prevTarget = 0u;
        for (uint32_t j = 0u; j < rec.edgeCount; ++j) {
            const uint32_t edgeIdx = rec.edgeStart + j;
            const uint64_t off = edgesOffset + uint64_t(edgeIdx) * 4ull;
            const uint32_t target = ReadU32Le(p + size_t(off));
            if (target >= recordCount) {
                return FailDiag(diag, CatalogErrorLayer::EdgeTable, ErrorCode::MissingDependency, "edges",
                                "dangling edge target index", rec.guid, rec.variant, i, j, off);
            }
            if (target == i) {
                if (diag != nullptr) {
                    diag->cycleGuids[0] = rec.guid;
                    diag->cycleGuids[1] = rec.guid;
                    diag->cycleCount = 2u;
                }
                return FailDiag(diag, CatalogErrorLayer::DependencyGraph, ErrorCode::CyclicDependency, "edges",
                                "self-loop dependency", rec.guid, rec.variant, i, j, off);
            }
            if (j > 0u && target <= prevTarget) {
                return FailDiag(diag, CatalogErrorLayer::EdgeTable, ErrorCode::IncompatibleContent, "edges",
                                "edges not strictly ascending unique", rec.guid, rec.variant, i, j, off);
            }
            prevTarget = target;
            if (!cat.m_edges.TryPushBack(target)) {
                return FailDiag(diag, CatalogErrorLayer::EdgeTable, ErrorCode::OutOfMemory, "edges", "push edge");
            }
        }
    }

    // Parse & validate roots table (strictly ascending unique, all records reachable).
    const uint64_t rootsOffset = edgesOffset + edgesBytes;
    Array<uint8_t> reachable(allocator);
    Array<uint32_t> stack(allocator);
    if (!reachable.Reserve(recordCount) || !stack.Reserve(recordCount)) {
        return FailDiag(diag, CatalogErrorLayer::RootTable, ErrorCode::OutOfMemory, "roots", "reachability scratch");
    }
    for (uint32_t i = 0u; i < recordCount; ++i) {
        (void)reachable.TryPushBack(0u);
    }
    uint32_t prevRoot = 0u;
    for (uint32_t r = 0u; r < rootCount; ++r) {
        const uint64_t off = rootsOffset + uint64_t(r) * 4ull;
        const uint32_t rootIdx = ReadU32Le(p + size_t(off));
        if (rootIdx >= recordCount) {
            return FailDiag(diag, CatalogErrorLayer::RootTable, ErrorCode::MissingDependency, "roots",
                            "root index out of range", 0u, 0u, rootIdx, r, off);
        }
        if (r > 0u && rootIdx <= prevRoot) {
            return FailDiag(diag, CatalogErrorLayer::RootTable, ErrorCode::IncompatibleContent, "roots",
                            "roots not strictly ascending unique", cat.m_records.Data()[rootIdx].guid,
                            cat.m_records.Data()[rootIdx].variant, rootIdx, r, off);
        }
        prevRoot = rootIdx;
        if (!cat.m_roots.TryPushBack(rootIdx)) {
            return FailDiag(diag, CatalogErrorLayer::RootTable, ErrorCode::OutOfMemory, "roots", "push root");
        }
        if (reachable.Data()[rootIdx] == 0u) {
            reachable.Data()[rootIdx] = 1u;
            (void)stack.TryPushBack(rootIdx);
        }
    }
    while (!stack.IsEmpty()) {
        const uint32_t cur = stack.Data()[stack.Size() - 1u];
        stack.PopBack();
        const Span<const uint32_t> deps = cat.Edges(cur);
        for (size_t j = 0u; j < deps.Size(); ++j) {
            const uint32_t dep = deps[j];
            if (reachable.Data()[dep] == 0u) {
                reachable.Data()[dep] = 1u;
                (void)stack.TryPushBack(dep);
            }
        }
    }
    for (uint32_t i = 0u; i < recordCount; ++i) {
        if (reachable.Data()[i] == 0u) {
            const CatalogRecord& rec = cat.m_records.Data()[i];
            return FailDiag(diag, CatalogErrorLayer::RootTable, ErrorCode::IncompatibleContent, "roots",
                            "record unreachable from declared roots", rec.guid, rec.variant, i, i,
                            uint64_t(kHeaderBytes) + uint64_t(i) * uint64_t(kRecordBytes));
        }
    }

    // Kahn topological sort with min-heap by record index (= ascending (guid, variant)) + cycle extraction.
    Array<uint32_t> remainingDeps(allocator);
    Array<uint32_t> revOffsets(allocator);
    Array<uint32_t> revCursor(allocator);
    Array<uint32_t> revUsers(allocator);
    Array<uint32_t> readyHeap(allocator);
    if (!remainingDeps.Reserve(recordCount) || !revOffsets.Reserve(size_t(recordCount) + 1u) ||
        !revCursor.Reserve(recordCount) || !revUsers.Reserve(edgeCount) || !readyHeap.Reserve(recordCount)) {
        return FailDiag(diag, CatalogErrorLayer::DependencyGraph, ErrorCode::OutOfMemory, "graph", "topo scratch");
    }
    for (uint32_t i = 0u; i <= recordCount; ++i) {
        (void)revOffsets.TryPushBack(0u);
    }
    for (uint32_t i = 0u; i < recordCount; ++i) {
        const uint32_t deg = cat.m_records.Data()[i].edgeCount;
        (void)remainingDeps.TryPushBack(deg);
        (void)revCursor.TryPushBack(0u);
    }
    for (uint32_t e = 0u; e < edgeCount; ++e) {
        const uint32_t dep = cat.m_edges.Data()[e];
        ++revOffsets.Data()[dep + 1u];
    }
    for (uint32_t i = 1u; i <= recordCount; ++i) {
        revOffsets.Data()[i] += revOffsets.Data()[i - 1u];
    }
    for (uint32_t i = 0u; i < recordCount; ++i) {
        revCursor.Data()[i] = revOffsets.Data()[i];
    }
    for (uint32_t e = 0u; e < edgeCount; ++e) {
        (void)revUsers.TryPushBack(0u);
    }
    for (uint32_t u = 0u; u < recordCount; ++u) {
        const Span<const uint32_t> deps = cat.Edges(u);
        for (size_t j = 0u; j < deps.Size(); ++j) {
            const uint32_t dep = deps[j];
            revUsers.Data()[revCursor.Data()[dep]++] = u;
        }
    }
    for (uint32_t i = 0u; i < recordCount; ++i) {
        if (remainingDeps.Data()[i] == 0u) {
            (void)MinHeapPush(readyHeap, i);
        }
    }
    while (!readyHeap.IsEmpty()) {
        const uint32_t u = MinHeapPop(readyHeap);
        (void)cat.m_topoOrder.TryPushBack(u);
        const uint32_t begin = revOffsets.Data()[u];
        const uint32_t end = revOffsets.Data()[u + 1u];
        for (uint32_t k = begin; k < end; ++k) {
            const uint32_t user = revUsers.Data()[k];
            if (--remainingDeps.Data()[user] == 0u) {
                (void)MinHeapPush(readyHeap, user);
            }
        }
    }
    if (cat.m_topoOrder.Size() != recordCount) {
        // Extract an actual dependency cycle from the residual subgraph where remainingDeps > 0.
        uint32_t start = UINT32_MAX;
        for (uint32_t i = 0u; i < recordCount; ++i) {
            if (remainingDeps.Data()[i] > 0u) {
                start = i;
                break;
            }
        }
        Array<uint32_t> path(allocator);
        Array<uint32_t> posInPath(allocator);
        if (start != UINT32_MAX && path.Reserve(recordCount + 1u) && posInPath.Reserve(recordCount)) {
            for (uint32_t i = 0u; i < recordCount; ++i) {
                (void)posInPath.TryPushBack(UINT32_MAX);
            }
            uint32_t cur = start;
            while (posInPath.Data()[cur] == UINT32_MAX) {
                posInPath.Data()[cur] = uint32_t(path.Size());
                (void)path.TryPushBack(cur);
                const Span<const uint32_t> deps = cat.Edges(cur);
                uint32_t nextNode = UINT32_MAX;
                for (size_t j = 0u; j < deps.Size(); ++j) {
                    if (remainingDeps.Data()[deps[j]] > 0u) {
                        nextNode = deps[j];
                        break;
                    }
                }
                if (nextNode == UINT32_MAX) {
                    break;
                }
                cur = nextNode;
            }
            if (diag != nullptr && cur < recordCount && posInPath.Data()[cur] != UINT32_MAX) {
                const uint32_t cycleStart = posInPath.Data()[cur];
                const uint32_t cycleLen = uint32_t(path.Size()) - cycleStart + 1u;
                const uint32_t copyLen =
                    cycleLen <= CatalogDiagnostic::kMaxCycleChain ? cycleLen : CatalogDiagnostic::kMaxCycleChain;
                for (uint32_t c = 0u; c < copyLen; ++c) {
                    const uint32_t nodeIdx = (cycleStart + c < path.Size()) ? path.Data()[cycleStart + c] : cur;
                    diag->cycleGuids[c] = cat.m_records.Data()[nodeIdx].guid;
                }
                diag->cycleCount = copyLen;
                diag->cycleTruncated = cycleLen > CatalogDiagnostic::kMaxCycleChain;
            }
        }
        const uint32_t reportIdx = start != UINT32_MAX ? start : 0u;
        const CatalogRecord& rec = cat.m_records.Data()[reportIdx];
        return FailDiag(diag, CatalogErrorLayer::DependencyGraph, ErrorCode::CyclicDependency, "edges",
                        "cyclic asset dependency detected", rec.guid, rec.variant, reportIdx, reportIdx, 0u);
    }

    // Compute per-record NPAC-closure-v1 SHA-256 digests in topological order (asset-catalog.md §3.4).
    for (uint32_t i = 0u; i < recordCount; ++i) {
        (void)cat.m_closureDigests.TryPushBack(Sha256Digest{});
    }
    static constexpr char kClosurePrefix[15] = {'N', 'P', 'A', 'C', '-', 'c', 'l', 'o',
                                                's', 'u', 'r', 'e', '-', 'v', '1'};
    for (uint32_t t = 0u; t < recordCount; ++t) {
        const uint32_t idx = cat.m_topoOrder.Data()[t];
        const CatalogRecord& rec = cat.m_records.Data()[idx];
        const uint8_t* rawRec = p + size_t(uint64_t(kHeaderBytes) + uint64_t(idx) * uint64_t(kRecordBytes));
        Sha256Hasher h;
        h.Update(kClosurePrefix, sizeof(kClosurePrefix));
        h.Update(rawRec, 24u); // guid(8) + variant(4) + kind(2) + bodyVersion(2) + contentVersion(8)
        h.Update(rec.sha256.bytes, 32u);
        uint8_t depCountLe[4]{};
        WriteU32Le(depCountLe, rec.edgeCount);
        h.Update(depCountLe, 4u);
        const Span<const uint32_t> deps = cat.Edges(idx);
        for (size_t j = 0u; j < deps.Size(); ++j) {
            h.Update(cat.m_closureDigests.Data()[deps[j]].bytes, 32u);
        }
        cat.m_closureDigests.Data()[idx] = h.Finalize();
    }

    return cat;
}

Span<const uint32_t> PresentationCatalog::Edges(uint32_t recordIndex) const noexcept {
    if (recordIndex >= m_records.Size()) {
        return {};
    }
    const CatalogRecord& rec = m_records.Data()[recordIndex];
    if (rec.edgeCount == 0u || rec.edgeStart > m_edges.Size() || rec.edgeCount > m_edges.Size() - rec.edgeStart) {
        return {};
    }
    return {m_edges.Data() + rec.edgeStart, rec.edgeCount};
}

const Sha256Digest& PresentationCatalog::ClosureDigest(uint32_t recordIndex) const noexcept {
    static constexpr Sha256Digest kZero{};
    if (recordIndex >= m_closureDigests.Size()) {
        return kZero;
    }
    return m_closureDigests.Data()[recordIndex];
}

uint32_t PresentationCatalog::FindRecordIndex(AssetGUID guid, uint32_t variant) const noexcept {
    if (guid == 0u) {
        return UINT32_MAX;
    }
    uint32_t lo = 0u;
    uint32_t hi = uint32_t(m_records.Size());
    const CatalogRecord* data = m_records.Data();
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        const CatalogRecord& rec = data[mid];
        if (rec.guid == guid && rec.variant == variant) {
            return mid;
        }
        if (rec.guid < guid || (rec.guid == guid && rec.variant < variant)) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return UINT32_MAX;
}

const CatalogRecord* PresentationCatalog::FindRecord(AssetGUID guid, uint32_t variant) const noexcept {
    const uint32_t idx = FindRecordIndex(guid, variant);
    return idx != UINT32_MAX ? (m_records.Data() + idx) : nullptr;
}

bool PresentationCatalog::IsRootIndex(uint32_t recordIndex) const noexcept {
    uint32_t lo = 0u;
    uint32_t hi = uint32_t(m_roots.Size());
    const uint32_t* data = m_roots.Data();
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        if (data[mid] == recordIndex) {
            return true;
        }
        if (data[mid] < recordIndex) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return false;
}

uint32_t PresentationCatalog::FindRootRecordIndex(AssetGUID guid, uint32_t variant) const noexcept {
    const uint32_t idx = FindRecordIndex(guid, variant);
    if (idx == UINT32_MAX || !IsRootIndex(idx)) {
        return UINT32_MAX;
    }
    return idx;
}

Result<Array<uint32_t>> PresentationCatalog::CollectRootClosure(AllocatorContext allocator,
                                                                Span<const RootRequest> roots, size_t maxEntries,
                                                                CatalogDiagnostic* diag) const {
    if (!allocator.IsValid() || maxEntries == 0u || !roots.Data() || roots.Size() == 0u) {
        return FailDiag(diag, CatalogErrorLayer::RootTable, ErrorCode::InvalidArgument, "roots",
                        "invalid closure request");
    }
    const size_t total = m_records.Size();
    Array<uint8_t> needed(allocator);
    Array<uint32_t> work(allocator);
    if (!needed.Reserve(total) || !work.Reserve(total)) {
        return FailDiag(diag, CatalogErrorLayer::DependencyGraph, ErrorCode::OutOfMemory, "closure", "closure flags");
    }
    for (size_t i = 0u; i < total; ++i) {
        (void)needed.TryPushBack(0u);
    }
    for (size_t i = 0u; i < roots.Size(); ++i) {
        const RootRequest req = roots[i];
        if (req.guid == 0u) {
            return FailDiag(diag, CatalogErrorLayer::RootTable, ErrorCode::InvalidArgument, "roots", "zero root GUID",
                            0u, req.variant, UINT32_MAX, uint32_t(i), 0u);
        }
        const uint32_t idx = FindRecordIndex(req.guid, req.variant);
        if (idx == UINT32_MAX) {
            return FailDiag(diag, CatalogErrorLayer::RootTable, ErrorCode::NotFound, "roots", "unknown root GUID",
                            req.guid, req.variant, UINT32_MAX, uint32_t(i), 0u);
        }
        if (!IsRootIndex(idx)) {
            return FailDiag(diag, CatalogErrorLayer::RootTable, ErrorCode::InvalidArgument, "roots",
                            "requested record is not an exposed root", req.guid, req.variant, idx, uint32_t(i), 0u);
        }
        if (needed.Data()[idx] == 0u) {
            needed.Data()[idx] = 1u;
            (void)work.TryPushBack(idx);
        }
    }
    while (!work.IsEmpty()) {
        const uint32_t cur = work.Data()[work.Size() - 1u];
        work.PopBack();
        const Span<const uint32_t> deps = Edges(cur);
        for (size_t j = 0u; j < deps.Size(); ++j) {
            const uint32_t dep = deps[j];
            if (needed.Data()[dep] == 0u) {
                needed.Data()[dep] = 1u;
                (void)work.TryPushBack(dep);
            }
        }
    }
    size_t closureCount = 0u;
    for (size_t i = 0u; i < total; ++i) {
        if (needed.Data()[i] != 0u) {
            ++closureCount;
        }
    }
    if (closureCount > maxEntries) {
        return FailDiag(diag, CatalogErrorLayer::DependencyGraph, ErrorCode::OutOfCapacity, "closure",
                        "closure exceeds runtime capacity", 0u, 0u, UINT32_MAX, uint32_t(closureCount), 0u);
    }
    Array<uint32_t> order(allocator);
    if (!order.Reserve(closureCount)) {
        return FailDiag(diag, CatalogErrorLayer::DependencyGraph, ErrorCode::OutOfMemory, "closure", "closure order");
    }
    // Emit in precomputed dependency-first topological order.
    for (size_t t = 0u; t < m_topoOrder.Size(); ++t) {
        const uint32_t idx = m_topoOrder.Data()[t];
        if (needed.Data()[idx] != 0u) {
            (void)order.TryPushBack(idx);
        }
    }
    return order;
}

Result<Bytes> PresentationCatalog::SlicePayload(uint32_t recordIndex, Bytes payloadBlob,
                                                CatalogDiagnostic* diag) const noexcept {
    if (recordIndex >= m_records.Size()) {
        return FailDiag(diag, CatalogErrorLayer::PayloadBounds, ErrorCode::NotFound, "records",
                        "record index out of range", 0u, 0u, recordIndex);
    }
    const CatalogRecord& rec = m_records.Data()[recordIndex];
    if (!payloadBlob.Data() || rec.payloadOffset > payloadBlob.Size() ||
        uint64_t(rec.payloadBytes) > uint64_t(payloadBlob.Size()) - rec.payloadOffset) {
        return FailDiag(diag, CatalogErrorLayer::PayloadBounds, ErrorCode::IncompatibleContent, "payload",
                        "record payload out of blob bounds", rec.guid, rec.variant, recordIndex, recordIndex,
                        rec.payloadOffset);
    }
    return Bytes{payloadBlob.Data() + size_t(rec.payloadOffset), size_t(rec.payloadBytes)};
}

// ============================================================================
// NBL1 Envelope & Kind 1 (NRG1) / Kind 2 (NAT2)
// ============================================================================

Result<Bytes> UnwrapNbl1Envelope(Bytes wirePayload, CatalogDiagnostic* diag) noexcept {
    if (!wirePayload.Data() || wirePayload.Size() < 4u || memcmp(wirePayload.Data(), "NBL1", 4u) != 0) {
        return FailDiag(diag, CatalogErrorLayer::EnvelopeNbl1, ErrorCode::IncompatibleContent, "NBL1",
                        "missing NBL1 envelope magic");
    }
    if (wirePayload.Size() <= 4u) {
        return FailDiag(diag, CatalogErrorLayer::EnvelopeNbl1, ErrorCode::IncompatibleContent, "NBL1",
                        "empty NBL1 body", 0u, 0u, UINT32_MAX, UINT32_MAX, 4u);
    }
    return Bytes{wirePayload.Data() + 4u, wirePayload.Size() - 4u};
}

Result<Nrg1TextureView> Nrg1TextureView::Parse(Bytes payload, uint32_t maxDimension, CatalogDiagnostic* diag) noexcept {
    if (!payload.Data() || payload.Size() < 8u || memcmp(payload.Data(), "NRG1", 4u) != 0) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NRG1",
                        "invalid NRG1 header");
    }
    const uint16_t w = ReadU16Le(payload.Data() + 4u);
    const uint16_t h = ReadU16Le(payload.Data() + 6u);
    if (w == 0u || h == 0u || w > maxDimension || h > maxDimension) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NRG1",
                        "NRG1 dimensions out of bounds", 0u, 0u, UINT32_MAX, UINT32_MAX, 4u);
    }
    const uint64_t expectedPixels = 4ull * uint64_t(w) * uint64_t(h);
    if (expectedPixels != uint64_t(payload.Size()) - 8ull) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NRG1",
                        "NRG1 pixel byte size mismatch", 0u, 0u, UINT32_MAX, UINT32_MAX, 8u);
    }
    Nrg1TextureView view;
    view.m_width = w;
    view.m_height = h;
    view.m_pixels = {payload.Data() + 8u, size_t(expectedPixels)};
    return view;
}

Result<Nat2AtlasView> Nat2AtlasView::Parse(Bytes payload, uint32_t maxDimension, CatalogDiagnostic* diag) noexcept {
    if (!payload.Data() || payload.Size() < 20u || memcmp(payload.Data(), "NAT2", 4u) != 0) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NAT2",
                        "invalid NAT2 header");
    }
    const uint8_t* p = payload.Data();
    const uint32_t flags = ReadU32Le(p + 4u);
    const uint32_t pageCount = ReadU32Le(p + 8u);
    const uint32_t tileCount = ReadU32Le(p + 12u);
    const uint32_t reserved = ReadU32Le(p + 16u);
    if ((flags & ~3u) != 0u || reserved != 0u || pageCount == 0u || pageCount > kMaxPages || tileCount == 0u ||
        tileCount > kMaxTiles) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NAT2",
                        "NAT2 header bounds or flags", 0u, 0u, UINT32_MAX, UINT32_MAX, 4u);
    }
    const uint64_t pageTableOff = 20ull;
    const uint64_t tileTableOff = pageTableOff + uint64_t(pageCount) * 16ull;
    const uint64_t pixelStart = tileTableOff + uint64_t(tileCount) * 20ull;
    if (pixelStart > uint64_t(payload.Size())) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NAT2",
                        "NAT2 truncated tables", 0u, 0u, UINT32_MAX, UINT32_MAX, 20u);
    }
    uint64_t cursor = pixelStart;
    for (uint32_t pg = 0u; pg < pageCount; ++pg) {
        const uint64_t off = pageTableOff + uint64_t(pg) * 16ull;
        const uint8_t* desc = p + size_t(off);
        const uint16_t pw = ReadU16Le(desc + 0u);
        const uint16_t ph = ReadU16Le(desc + 2u);
        const uint32_t pOff = ReadU32Le(desc + 4u);
        const uint32_t pBytes = ReadU32Le(desc + 8u);
        const uint32_t pRes = ReadU32Le(desc + 12u);
        if (pRes != 0u || pw < 3u || ph < 3u || pw > maxDimension || ph > maxDimension) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NAT2.pages",
                            "NAT2 page bounds or reserved", 0u, 0u, UINT32_MAX, pg, off);
        }
        const uint64_t expectedBytes = 4ull * uint64_t(pw) * uint64_t(ph);
        if (uint64_t(pOff) != cursor || uint64_t(pBytes) != expectedBytes ||
            expectedBytes > uint64_t(payload.Size()) - cursor) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NAT2.pages",
                            "NAT2 page offset or byte length mismatch", 0u, 0u, UINT32_MAX, pg, off + 4u);
        }
        cursor += expectedBytes;
    }
    if (cursor != uint64_t(payload.Size())) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NAT2.pixels",
                        "NAT2 trailing or missing pixel bytes", 0u, 0u, UINT32_MAX, UINT32_MAX, cursor);
    }
    uint64_t prevGuid = 0u;
    const uint8_t* tileBase = p + size_t(tileTableOff);
    for (uint32_t i = 0u; i < tileCount; ++i) {
        const uint64_t off = tileTableOff + uint64_t(i) * 20ull;
        const uint8_t* t = tileBase + size_t(i) * 20u;
        const uint64_t guid = ReadU64Le(t + 0u);
        const uint32_t tx = ReadU16Le(t + 8u);
        const uint32_t ty = ReadU16Le(t + 10u);
        const uint32_t tw = ReadU16Le(t + 12u);
        const uint32_t th = ReadU16Le(t + 14u);
        const uint16_t pageIdx = ReadU16Le(t + 16u);
        const uint16_t tileRes = ReadU16Le(t + 18u);
        if (guid == 0u || guid <= prevGuid) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NAT2.tiles",
                            "NAT2 tile GUID zero or not strictly ascending", guid, 0u, UINT32_MAX, i, off);
        }
        if (tileRes != 0u || pageIdx >= pageCount) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NAT2.tiles",
                            "NAT2 tile page index or reserved invalid", guid, 0u, UINT32_MAX, i, off + 16u);
        }
        const uint8_t* pageDesc = p + size_t(pageTableOff + uint64_t(pageIdx) * 16ull);
        const uint32_t pw = ReadU16Le(pageDesc + 0u);
        const uint32_t ph = ReadU16Le(pageDesc + 2u);
        if (tw == 0u || th == 0u || tx == 0u || ty == 0u || tx + tw >= pw || ty + th >= ph) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NAT2.tiles",
                            "NAT2 tile rect violates 1px border margin", guid, 0u, UINT32_MAX, i, off + 8u);
        }
        const uint32_t tx2 = tx + tw + 2u;
        const uint32_t ty2 = ty + th + 2u;
        for (uint32_t j = 0u; j < i; ++j) {
            const uint8_t* oj = tileBase + size_t(j) * 20u;
            if (ReadU16Le(oj + 16u) != pageIdx) {
                continue;
            }
            const uint32_t ox = ReadU16Le(oj + 8u);
            const uint32_t ow = ReadU16Le(oj + 12u);
            if (tx < ox + ow + 2u && ox < tx2) {
                const uint32_t oy = ReadU16Le(oj + 10u);
                const uint32_t oh = ReadU16Le(oj + 14u);
                if (ty < oy + oh + 2u && oy < ty2) {
                    return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NAT2.tiles",
                                    "NAT2 extruded tile regions overlap", guid, 0u, UINT32_MAX, i, off + 8u);
                }
            }
        }
        prevGuid = guid;
    }

    Nat2AtlasView view;
    view.m_premultiplied = (flags & 1u) != 0u;
    view.m_extruded = (flags & 2u) != 0u;
    view.m_pageCount = pageCount;
    view.m_tileCount = tileCount;
    view.m_raw = payload;
    view.m_pages = {p + size_t(pageTableOff), size_t(pageCount) * 16u};
    view.m_tiles = {p + size_t(tileTableOff), size_t(tileCount) * 20u};
    return view;
}

Result<Nat2Page> Nat2AtlasView::Page(uint32_t pageIndex) const noexcept {
    if (pageIndex >= m_pageCount) {
        return Error{ErrorCode::NotFound, "Nat2AtlasView", "page index out of range", pageIndex};
    }
    const uint8_t* desc = m_pages.Data() + size_t(pageIndex) * 16u;
    const uint16_t w = ReadU16Le(desc + 0u);
    const uint16_t h = ReadU16Le(desc + 2u);
    const uint32_t off = ReadU32Le(desc + 4u);
    const uint32_t bytes = ReadU32Le(desc + 8u);
    return Nat2Page{w, h, off, {m_raw.Data() + off, bytes}};
}

Nat2Tile Nat2AtlasView::DecodeTileUnchecked(uint32_t index) const noexcept {
    const uint8_t* t = m_tiles.Data() + size_t(index) * 20u;
    return Nat2Tile{ReadU64Le(t + 0u),  ReadU16Le(t + 8u),  ReadU16Le(t + 10u),
                    ReadU16Le(t + 12u), ReadU16Le(t + 14u), ReadU16Le(t + 16u)};
}

Result<Nat2Tile> Nat2AtlasView::TileAt(uint32_t tileIndex) const noexcept {
    if (tileIndex >= m_tileCount) {
        return Error{ErrorCode::NotFound, "Nat2AtlasView", "tile index out of range", tileIndex};
    }
    return DecodeTileUnchecked(tileIndex);
}

Result<Nat2Tile> Nat2AtlasView::FindTile(AssetGUID spriteGuid) const noexcept {
    if (spriteGuid == 0u) {
        return Error{ErrorCode::InvalidArgument, "Nat2AtlasView", "zero sprite GUID"};
    }
    uint32_t lo = 0u;
    uint32_t hi = m_tileCount;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        const uint64_t midGuid = ReadU64Le(m_tiles.Data() + size_t(mid) * 20u);
        if (midGuid == spriteGuid) {
            return DecodeTileUnchecked(mid);
        }
        if (midGuid < spriteGuid) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return Error{ErrorCode::NotFound, "Nat2AtlasView", "sprite GUID not in NAT2"};
}

// ============================================================================
// Kind 3: NSM1 SpriteMap & SpriteMapIndex (sprite.md §2.2-2.3)
// ============================================================================

Result<SpriteMapView> SpriteMapView::Parse(Bytes body, uint16_t expectedBodyVersion, uint32_t expectedVariant,
                                           CatalogDiagnostic* diag) noexcept {
    if (!body.Data() || body.Size() < kHeaderBytes || memcmp(body.Data(), "NSM1", 4u) != 0) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NSM1",
                        "invalid NSM1 header");
    }
    const uint8_t* p = body.Data();
    const uint16_t version = ReadU16Le(p + 4u);
    const uint16_t rowStride = ReadU16Le(p + 6u);
    const uint32_t variant = ReadU32Le(p + 8u);
    const uint32_t rowCount = ReadU32Le(p + 12u);
    const uint64_t atlasGuid = ReadU64Le(p + 16u);
    Sha256Digest nat2Sha{};
    memcpy(nat2Sha.bytes, p + 24u, 32u);
    const uint32_t contourBytes = ReadU32Le(p + 56u);
    const uint32_t headerReserved = ReadU32Le(p + 60u);

    if (version != kVersion || version != expectedBodyVersion) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::VersionMismatch, "NSM1",
                        "NSM1 version mismatch", 0u, variant, UINT32_MAX, UINT32_MAX, 4u);
    }
    if (rowStride != kRowStride || variant != expectedVariant || rowCount == 0u || rowCount > kMaxRows ||
        headerReserved != 0u) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NSM1",
                        "NSM1 header stride, variant, rowCount, or reserved invalid", 0u, variant, UINT32_MAX,
                        UINT32_MAX, 6u);
    }
    const uint64_t rowsSectionBytes = uint64_t(rowCount) * uint64_t(kRowStride);
    const uint64_t contourStart = uint64_t(kHeaderBytes) + rowsSectionBytes;
    if (contourStart > uint64_t(body.Size()) || uint64_t(contourBytes) != uint64_t(body.Size()) - contourStart) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NSM1",
                        "NSM1 byte length mismatch", 0u, variant, UINT32_MAX, UINT32_MAX, 56u);
    }

    const uint8_t* rowsPtr = p + kHeaderBytes;
    const uint8_t* contourPtr = p + size_t(contourStart);
    uint64_t prevSpriteGuid = 0u;
    uint32_t nonEmptyCount = 0u;
    uint32_t contourCursor = 0u;

    for (uint32_t i = 0u; i < rowCount; ++i) {
        const uint64_t rowOff = uint64_t(kHeaderBytes) + uint64_t(i) * uint64_t(kRowStride);
        const uint8_t* r = rowsPtr + size_t(i) * kRowStride;
        const uint64_t spriteGuid = ReadU64Le(r + 0u);
        const uint64_t srcGuid = ReadU64Le(r + 8u);
        const uint16_t sliceW = ReadU16Le(r + 20u);
        const uint16_t sliceH = ReadU16Le(r + 22u);
        const uint16_t cropX = ReadU16Le(r + 24u);
        const uint16_t cropY = ReadU16Le(r + 26u);
        const uint16_t cropW = ReadU16Le(r + 28u);
        const uint16_t cropH = ReadU16Le(r + 30u);
        const float ppu = ReadF32Le(r + 32u);
        const float pivotX = ReadF32Le(r + 36u);
        const float pivotY = ReadF32Le(r + 40u);
        const uint16_t bLeft = ReadU16Le(r + 44u);
        const uint16_t bTop = ReadU16Le(r + 46u);
        const uint16_t bRight = ReadU16Le(r + 48u);
        const uint16_t bBottom = ReadU16Le(r + 50u);
        const uint32_t flags = ReadU32Le(r + 52u);
        const uint32_t scaleNum = ReadU32Le(r + 56u);
        const uint32_t scaleDen = ReadU32Le(r + 60u);
        const uint32_t cOff = ReadU32Le(r + 64u);
        const uint32_t cVerts = ReadU32Le(r + 68u);
        const uint32_t cIndices = ReadU32Le(r + 72u);
        const uint32_t rowRes = ReadU32Le(r + 76u);

        if (spriteGuid == 0u || spriteGuid <= prevSpriteGuid || srcGuid == 0u) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NSM1.rows",
                            "NSM1 spriteGuid/sourceGuid invalid or unsorted", spriteGuid, variant, UINT32_MAX, i,
                            rowOff);
        }
        prevSpriteGuid = spriteGuid;

        if (sliceW == 0u || sliceH == 0u || !isfinite(ppu) || ppu <= 0.0f || !isfinite(pivotX) || !isfinite(pivotY)) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NSM1.rows",
                            "NSM1 slice dimensions, ppu, or pivot invalid", spriteGuid, variant, UINT32_MAX, i,
                            rowOff + 20u);
        }
        if (uint32_t(bLeft) + uint32_t(bRight) > uint32_t(sliceW) ||
            uint32_t(bTop) + uint32_t(bBottom) > uint32_t(sliceH)) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NSM1.rows",
                            "NSM1 9-slice borders exceed slice dimensions", spriteGuid, variant, UINT32_MAX, i,
                            rowOff + 44u);
        }
        if ((flags & ~3u) != 0u || rowRes != 0u) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NSM1.rows",
                            "NSM1 unknown flag bits or nonzero reserved", spriteGuid, variant, UINT32_MAX, i,
                            rowOff + 52u);
        }

        const bool transparent = (flags & 2u) != 0u;
        if (transparent) {
            if ((flags & 1u) != 0u || cropX != 0u || cropY != 0u || cropW != 0u || cropH != 0u || cOff != 0u ||
                cVerts != 0u || cIndices != 0u) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NSM1.rows",
                                "NSM1 transparent row must zero crop, rotation, and contour fields", spriteGuid,
                                variant, UINT32_MAX, i, rowOff + 24u);
            }
            if ((scaleNum != 0u || scaleDen != 0u) && (scaleNum == 0u || scaleDen == 0u || Gcd32(scaleNum, scaleDen) != 1u)) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NSM1.rows",
                                "NSM1 transparent row invalid scale fraction", spriteGuid, variant, UINT32_MAX, i,
                                rowOff + 56u);
            }
            continue;
        }

        ++nonEmptyCount;
        if (cropW == 0u || cropH == 0u || uint32_t(cropX) + uint32_t(cropW) > uint32_t(sliceW) ||
            uint32_t(cropY) + uint32_t(cropH) > uint32_t(sliceH)) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NSM1.rows",
                            "NSM1 crop rectangle out of slice bounds", spriteGuid, variant, UINT32_MAX, i,
                            rowOff + 24u);
        }
        if (scaleNum == 0u || scaleDen == 0u || Gcd32(scaleNum, scaleDen) != 1u) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NSM1.rows",
                            "NSM1 scale must be positive reduced fraction", spriteGuid, variant, UINT32_MAX, i,
                            rowOff + 56u);
        }
        uint32_t scaledW = 0u;
        uint32_t scaledH = 0u;
        if (!ScaleSpriteAxis(cropW, scaleNum, scaleDen, scaledW) ||
            !ScaleSpriteAxis(cropH, scaleNum, scaleDen, scaledH)) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::Overflow, "NSM1.rows",
                            "NSM1 scaled dimensions overflow or exceed 4096", spriteGuid, variant, UINT32_MAX, i,
                            rowOff + 56u);
        }

        if (cVerts == 0u && cIndices == 0u) {
            if (cOff != 0u) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NSM1.contours",
                                "NSM1 empty contour must have zero offset", spriteGuid, variant, UINT32_MAX, i,
                                rowOff + 64u);
            }
        } else {
            if (cVerts < 3u || cIndices < 3u || (cIndices % 3u) != 0u || cOff != contourCursor) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NSM1.contours",
                                "NSM1 contour counts or offset invalid", spriteGuid, variant, UINT32_MAX, i,
                                rowOff + 64u);
            }
            const uint32_t remaining = contourBytes - contourCursor;
            if (cVerts > remaining / 8u) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NSM1.contours",
                                "NSM1 contour vertices exceed contourBytes", spriteGuid, variant, UINT32_MAX, i,
                                rowOff + 68u);
            }
            const uint32_t vertBytes = cVerts * 8u;
            if (cIndices > (remaining - vertBytes) / 4u) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NSM1.contours",
                                "NSM1 contour indices exceed contourBytes", spriteGuid, variant, UINT32_MAX, i,
                                rowOff + 72u);
            }
            const uint32_t idxBytes = cIndices * 4u;
            const uint8_t* vPtr = contourPtr + cOff;
            const float minX = float(cropX);
            const float maxX = float(uint32_t(cropX) + uint32_t(cropW));
            const float minY = float(cropY);
            const float maxY = float(uint32_t(cropY) + uint32_t(cropH));
            for (uint32_t v = 0u; v < cVerts; ++v) {
                const float vx = ReadF32Le(vPtr + size_t(v) * 8u);
                const float vy = ReadF32Le(vPtr + size_t(v) * 8u + 4u);
                if (!isfinite(vx) || !isfinite(vy) || vx < minX || vx > maxX || vy < minY || vy > maxY) {
                    return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent,
                                    "NSM1.contours", "NSM1 contour vertex non-finite or out of crop bounds", spriteGuid,
                                    variant, UINT32_MAX, i, contourStart + cOff + uint64_t(v) * 8ull);
                }
            }
            const uint8_t* iPtr = vPtr + vertBytes;
            for (uint32_t idx = 0u; idx < cIndices; ++idx) {
                const uint32_t vi = ReadU32Le(iPtr + size_t(idx) * 4u);
                if (vi >= cVerts) {
                    return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent,
                                    "NSM1.contours", "NSM1 contour triangle index out of bounds", spriteGuid, variant,
                                    UINT32_MAX, i, contourStart + cOff + vertBytes + uint64_t(idx) * 4ull);
                }
            }
            contourCursor += vertBytes + idxBytes;
        }
    }

    if (contourCursor != contourBytes) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NSM1.contours",
                        "NSM1 unconsumed contour bytes", 0u, variant, UINT32_MAX, UINT32_MAX,
                        contourStart + contourCursor);
    }

    if (nonEmptyCount == 0u) {
        if (atlasGuid != 0u || !nat2Sha.IsZero()) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NSM1",
                            "all-transparent NSM1 must have zero atlasGuid and zero nat2Sha256", atlasGuid, variant,
                            UINT32_MAX, UINT32_MAX, 16u);
        }
    } else {
        if (atlasGuid == 0u || nat2Sha.IsZero()) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NSM1",
                            "non-empty NSM1 must declare non-zero atlasGuid and nat2Sha256", atlasGuid, variant,
                            UINT32_MAX, UINT32_MAX, 16u);
        }
    }

    SpriteMapView view;
    view.m_version = version;
    view.m_variant = variant;
    view.m_rowCount = rowCount;
    view.m_nonEmptyRowCount = nonEmptyCount;
    view.m_atlasGuid = atlasGuid;
    view.m_nat2Sha256 = nat2Sha;
    view.m_contourBytes = contourBytes;
    view.m_rows = {rowsPtr, size_t(rowsSectionBytes)};
    view.m_contours = {contourPtr, size_t(contourBytes)};
    return view;
}

SpriteMapRow SpriteMapView::DecodeRowUnchecked(uint32_t index) const noexcept {
    const uint8_t* r = m_rows.Data() + size_t(index) * kRowStride;
    SpriteMapRow row{};
    row.spriteGuid = ReadU64Le(r + 0u);
    row.sourceTextureGuid = ReadU64Le(r + 8u);
    row.sliceX = ReadU16Le(r + 16u);
    row.sliceY = ReadU16Le(r + 18u);
    row.sliceW = ReadU16Le(r + 20u);
    row.sliceH = ReadU16Le(r + 22u);
    row.cropX = ReadU16Le(r + 24u);
    row.cropY = ReadU16Le(r + 26u);
    row.cropW = ReadU16Le(r + 28u);
    row.cropH = ReadU16Le(r + 30u);
    row.pixelsPerUnit = ReadF32Le(r + 32u);
    row.pivotX = ReadF32Le(r + 36u);
    row.pivotY = ReadF32Le(r + 40u);
    row.borderLeft = ReadU16Le(r + 44u);
    row.borderTop = ReadU16Le(r + 46u);
    row.borderRight = ReadU16Le(r + 48u);
    row.borderBottom = ReadU16Le(r + 50u);
    row.flags = ReadU32Le(r + 52u);
    row.scaleNum = ReadU32Le(r + 56u);
    row.scaleDen = ReadU32Le(r + 60u);
    row.contourOffset = ReadU32Le(r + 64u);
    row.contourVertexCount = ReadU32Le(r + 68u);
    row.contourIndexCount = ReadU32Le(r + 72u);
    return row;
}

Result<SpriteMapRow> SpriteMapView::RowAt(uint32_t index) const noexcept {
    if (index >= m_rowCount) {
        return Error{ErrorCode::NotFound, "SpriteMapView", "row index out of range", index};
    }
    return DecodeRowUnchecked(index);
}

Result<SpriteMapRow> SpriteMapView::FindSprite(AssetGUID spriteGuid) const noexcept {
    if (spriteGuid == 0u) {
        return Error{ErrorCode::InvalidArgument, "SpriteMapView", "zero sprite GUID"};
    }
    uint32_t lo = 0u;
    uint32_t hi = m_rowCount;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        const uint64_t midGuid = ReadU64Le(m_rows.Data() + size_t(mid) * kRowStride);
        if (midGuid == spriteGuid) {
            return DecodeRowUnchecked(mid);
        }
        if (midGuid < spriteGuid) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return Error{ErrorCode::NotFound, "SpriteMapView", "sprite GUID not found"};
}

Result<Bytes> SpriteMapView::ContourVerticesBytes(const SpriteMapRow& row) const noexcept {
    if (row.contourVertexCount == 0u) {
        return Bytes{};
    }
    const uint64_t bytes = uint64_t(row.contourVertexCount) * 8ull;
    if (row.contourOffset > m_contours.Size() || bytes > uint64_t(m_contours.Size()) - row.contourOffset) {
        return Error{ErrorCode::InvalidArgument, "SpriteMapView", "contour vertex range"};
    }
    return Bytes{m_contours.Data() + row.contourOffset, size_t(bytes)};
}

Result<Bytes> SpriteMapView::ContourIndicesBytes(const SpriteMapRow& row) const noexcept {
    if (row.contourIndexCount == 0u) {
        return Bytes{};
    }
    const uint64_t vertBytes = uint64_t(row.contourVertexCount) * 8ull;
    const uint64_t idxBytes = uint64_t(row.contourIndexCount) * 4ull;
    if (row.contourOffset > m_contours.Size() || vertBytes > uint64_t(m_contours.Size()) - row.contourOffset ||
        idxBytes > uint64_t(m_contours.Size()) - row.contourOffset - vertBytes) {
        return Error{ErrorCode::InvalidArgument, "SpriteMapView", "contour index range"};
    }
    return Bytes{m_contours.Data() + row.contourOffset + size_t(vertBytes), size_t(idxBytes)};
}

Result<void> SpriteMapView::CrossValidateWithAtlas(Bytes nat2Payload, const Nat2AtlasView& atlas,
                                                   CatalogDiagnostic* diag) const noexcept {
    if (IsAllTransparent()) {
        return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::IncompatibleContent, "NSM1",
                        "all-transparent NSM1 must not bind a NAT2 atlas", m_atlasGuid, m_variant);
    }
    const Sha256Digest actualDigest = ComputeSha256(nat2Payload);
    if (actualDigest != m_nat2Sha256) {
        return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::IncompatibleContent, "NSM1",
                        "NAT2 payload SHA-256 mismatch against NSM1 header", m_atlasGuid, m_variant);
    }
    if (m_nonEmptyRowCount != atlas.TileCount()) {
        return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::IncompatibleContent, "NSM1",
                        "NSM1 non-empty row count disagrees with NAT2 tile count", m_atlasGuid, m_variant);
    }
    uint32_t tileIdx = 0u;
    for (uint32_t i = 0u; i < m_rowCount; ++i) {
        const SpriteMapRow row = DecodeRowUnchecked(i);
        if (row.IsFullyTransparent()) {
            continue;
        }
        auto tileRes = atlas.TileAt(tileIdx);
        if (!tileRes) {
            return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::MissingDependency, "NSM1",
                            "missing NAT2 tile for NSM1 row", row.spriteGuid, m_variant, UINT32_MAX, i);
        }
        const Nat2Tile tile = tileRes.Value();
        if (tile.guid != row.spriteGuid) {
            return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::IncompatibleContent, "NSM1",
                            "NSM1 row spriteGuid mismatches NAT2 tile GUID", row.spriteGuid, m_variant, UINT32_MAX, i);
        }
        uint32_t scaledW = 0u;
        uint32_t scaledH = 0u;
        if (!ScaleSpriteAxis(row.cropW, row.scaleNum, row.scaleDen, scaledW) ||
            !ScaleSpriteAxis(row.cropH, row.scaleNum, row.scaleDen, scaledH)) {
            return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::Overflow, "NSM1",
                            "NSM1 scaled size overflow", row.spriteGuid, m_variant, UINT32_MAX, i);
        }
        const uint32_t expectedW = row.IsRotated90CW() ? scaledH : scaledW;
        const uint32_t expectedH = row.IsRotated90CW() ? scaledW : scaledH;
        if (tile.width != expectedW || tile.height != expectedH) {
            return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::IncompatibleContent, "NSM1",
                            "NAT2 physical tile dimensions mismatch NSM1 scaled/rotated crop", row.spriteGuid,
                            m_variant, UINT32_MAX, i);
        }
        ++tileIdx;
    }
    return {};
}

Result<void> SpriteMapIndex::AddSpriteMap(uint32_t mapRecordIndex, const SpriteMapView& view,
                                          CatalogDiagnostic* diag) {
    // Preflight all rows for duplicates and reserve capacity BEFORE mutating m_map (atomic add).
    const uint32_t rowCount = view.RowCount();
    for (uint32_t i = 0u; i < rowCount; ++i) {
        auto rowRes = view.RowAt(i);
        if (!rowRes) {
            return rowRes.GetError();
        }
        const SpriteMapRow row = rowRes.Value();
        const LookupKey key{row.spriteGuid, view.Variant()};
        if (m_map.Find(key) != nullptr) {
            return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::DuplicateKey, "SpriteMapIndex",
                            "duplicate (spriteGuid, variant) across SpriteMaps", row.spriteGuid, view.Variant(),
                            mapRecordIndex, i);
        }
    }
    if (uint64_t(rowCount) > uint64_t(SIZE_MAX) - uint64_t(m_map.Size()) ||
        !m_map.Reserve(m_map.Size() + size_t(rowCount))) {
        return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::OutOfMemory, "SpriteMapIndex",
                        "index reserve failed", view.AtlasGuid(), view.Variant(), mapRecordIndex);
    }
    for (uint32_t i = 0u; i < rowCount; ++i) {
        const SpriteMapRow row = view.RowAt(i).Value();
        const LookupKey key{row.spriteGuid, view.Variant()};
        const auto status = m_map.TryInsert(key, Entry{mapRecordIndex, i, view.AtlasGuid()});
        if (status != decltype(m_map)::MapStatus::Ok) {
            for (uint32_t j = 0u; j < i; ++j) {
                const SpriteMapRow prevRow = view.RowAt(j).Value();
                (void)m_map.TryRemove(LookupKey{prevRow.spriteGuid, view.Variant()});
            }
            return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::OutOfMemory, "SpriteMapIndex",
                            "index insertion failed", row.spriteGuid, view.Variant(), mapRecordIndex, i);
        }
    }
    return {};
}

const SpriteMapIndex::Entry* SpriteMapIndex::Find(AssetGUID spriteGuid, uint32_t variant) const noexcept {
    if (spriteGuid == 0u) {
        return nullptr;
    }
    return m_map.Find(LookupKey{spriteGuid, variant});
}

// ============================================================================
// Kind 4: NPTR PrefabTree (components.md)
// ============================================================================

Result<PrefabTreeView> PrefabTreeView::Parse(Bytes body, uint16_t expectedBodyVersion,
                                             PrefabSchemaValidator schemaValidator, CatalogDiagnostic* diag) noexcept {
    if (!body.Data() || body.Size() < kHeaderBytes || memcmp(body.Data(), "NPTR", 4u) != 0) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR",
                        "invalid NPTR header");
    }
    const uint8_t* p = body.Data();
    const uint16_t version = ReadU16Le(p + 4u);
    const uint16_t headerBytes = ReadU16Le(p + 6u);
    const uint32_t totalBodyBytes = ReadU32Le(p + 8u);
    const uint32_t reserved = ReadU32Le(p + 12u);
    if (version != kVersion || version != expectedBodyVersion) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::VersionMismatch, "NPTR",
                        "NPTR version mismatch", 0u, 0u, UINT32_MAX, UINT32_MAX, 4u);
    }
    if (headerBytes != kHeaderBytes || totalBodyBytes != body.Size() || reserved != 0u) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR",
                        "NPTR header size, totalBodyBytes, or reserved invalid", 0u, 0u, UINT32_MAX, UINT32_MAX, 6u);
    }

    static constexpr uint32_t kStrides[6] = {16u, 64u, 40u, 24u, 32u, 1u};
    uint32_t offsets[6]{};
    uint32_t counts[6]{};
    uint32_t cursor = kHeaderBytes;
    for (uint32_t s = 0u; s < 6u; ++s) {
        offsets[s] = ReadU32Le(p + 16u + s * 8u);
        counts[s] = ReadU32Le(p + 20u + s * 8u);
        if (offsets[s] != cursor) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.header",
                            "NPTR section offset non-contiguous", 0u, 0u, UINT32_MAX, s, 16u + s * 8u);
        }
        const uint32_t remaining = totalBodyBytes - cursor;
        if (counts[s] > remaining / kStrides[s]) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.header",
                            "NPTR section count exceeds remaining bytes", 0u, 0u, UINT32_MAX, s, 20u + s * 8u);
        }
        cursor += counts[s] * kStrides[s];
    }
    if (cursor != totalBodyBytes) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.header",
                        "NPTR trailing bytes after value pool", 0u, 0u, UINT32_MAX, UINT32_MAX, cursor);
    }
    if (counts[1] == 0u || counts[1] > kMaxNodes) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.nodes",
                        "NPTR node count out of bounds", 0u, 0u, UINT32_MAX, UINT32_MAX, 28u);
    }

    const uint8_t* sitesPtr = p + offsets[0];
    const uint8_t* nodesPtr = p + offsets[1];
    const uint8_t* compsPtr = p + offsets[2];
    const uint8_t* fieldsPtr = p + offsets[3];
    const uint8_t* refsPtr = p + offsets[4];
    const uint8_t* valsPtr = p + offsets[5];

    // 1. Validate site chain entries (16 B each: high, low non-zero).
    for (uint32_t i = 0u; i < counts[0]; ++i) {
        const uint8_t* sp = sitesPtr + size_t(i) * 16u;
        const Uuid128 u{ReadU64Le(sp), ReadU64Le(sp + 8u)};
        if (u.IsZero()) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::InvalidArgument, "NPTR.sites",
                            "zero site UUID", 0u, 0u, UINT32_MAX, i, offsets[0] + uint64_t(i) * 16ull);
        }
    }

    // 2. Validate nodes (64 B each).
    uint32_t siteCursor = 0u;
    for (uint32_t i = 0u; i < counts[1]; ++i) {
        const uint64_t off = uint64_t(offsets[1]) + uint64_t(i) * 64ull;
        const uint8_t* np = nodesPtr + size_t(i) * 64u;
        const Uuid128 nodeUuid{ReadU64Le(np + 0u), ReadU64Le(np + 8u)};
        const uint32_t siteStart = ReadU32Le(np + 16u);
        const uint32_t siteCount = ReadU32Le(np + 20u);
        const uint32_t parentIndex = ReadU32Le(np + 24u);
        const uint32_t siblingOrder = ReadU32Le(np + 28u);
        const uint32_t flags = ReadU32Le(np + 56u);
        const uint32_t nodeRes = ReadU32Le(np + 60u);

        if (nodeUuid.IsZero()) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::InvalidArgument, "NPTR.nodes",
                            "zero node UUID", 0u, 0u, UINT32_MAX, i, off);
        }
        if (siteStart != siteCursor || siteCount > counts[0] - siteCursor) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.nodes",
                            "node site chain slice non-contiguous or out of range", 0u, 0u, UINT32_MAX, i, off + 16u);
        }
        siteCursor += siteCount;

        if (i == 0u) {
            if (parentIndex != UINT32_MAX || siblingOrder != 0u) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.nodes",
                                "root node must have parent=0xFFFFFFFF and siblingOrder=0", 0u, 0u, UINT32_MAX, i,
                                off + 24u);
            }
        } else {
            if (parentIndex >= i) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.nodes",
                                "node parentIndex invalid, multi-root, or forward reference", 0u, 0u, UINT32_MAX, i,
                                off + 24u);
            }
        }
        for (uint32_t m = 0u; m < 6u; ++m) {
            const float v = ReadF32Le(np + 32u + m * 4u);
            if (!isfinite(v)) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.nodes",
                                "non-finite node affine matrix entry", 0u, 0u, UINT32_MAX, i, off + 32u + m * 4u);
            }
        }
        if ((flags & ~3u) != 0u || nodeRes != 0u) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.nodes",
                            "unknown node flags or nonzero reserved", 0u, 0u, UINT32_MAX, i, off + 56u);
        }

        // Verify unique (siteChain, nodeUuid) across all nodes (zero heap allocations).
        for (uint32_t prev = 0u; prev < i; ++prev) {
            const uint8_t* pp = nodesPtr + size_t(prev) * 64u;
            const Uuid128 prevUuid{ReadU64Le(pp + 0u), ReadU64Le(pp + 8u)};
            const uint32_t prevSiteStart = ReadU32Le(pp + 16u);
            const uint32_t prevSiteCount = ReadU32Le(pp + 20u);
            if (prevUuid == nodeUuid && prevSiteCount == siteCount &&
                (siteCount == 0u ||
                 memcmp(sitesPtr + size_t(prevSiteStart) * 16u, sitesPtr + size_t(siteStart) * 16u,
                        size_t(siteCount) * 16u) == 0)) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::DuplicateKey, "NPTR.nodes",
                                "duplicate (siteChain, nodeUuid) key", 0u, 0u, UINT32_MAX, i, off);
            }
        }
    }
    if (siteCursor != counts[0]) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.sites",
                        "unconsumed site chain entries", 0u, 0u, UINT32_MAX, siteCursor, offsets[0]);
    }

    // 3. Validate components (40 B each) and their fields (24 B each) and value pool slices.
    uint32_t fieldCursor = 0u;
    uint32_t valueCursor = 0u;
    for (uint32_t c = 0u; c < counts[2]; ++c) {
        const uint64_t cOff = uint64_t(offsets[2]) + uint64_t(c) * 40ull;
        const uint8_t* cp = compsPtr + size_t(c) * 40u;
        PrefabComponentRecord comp{};
        comp.nodeIndex = ReadU32Le(cp + 0u);
        comp.authorOrder = ReadU32Le(cp + 4u);
        comp.componentKey = ReadU64Le(cp + 8u);
        comp.typeGuid = ReadU64Le(cp + 16u);
        comp.schemaVersion = ReadU32Le(cp + 24u);
        comp.flags = ReadU32Le(cp + 28u);
        comp.fieldStart = ReadU32Le(cp + 32u);
        comp.fieldCount = ReadU32Le(cp + 36u);

        if (comp.nodeIndex >= counts[1] || comp.componentKey == 0u || comp.typeGuid == 0u || comp.schemaVersion == 0u ||
            (comp.flags & ~1u) != 0u) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.components",
                            "invalid component nodeIndex, keys, schema, or flags", comp.typeGuid, 0u, UINT32_MAX, c,
                            cOff);
        }
        // Check componentKey uniqueness within same node.
        for (uint32_t prev = 0u; prev < c; ++prev) {
            const uint8_t* pcp = compsPtr + size_t(prev) * 40u;
            if (ReadU32Le(pcp + 0u) == comp.nodeIndex && ReadU64Le(pcp + 8u) == comp.componentKey) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::DuplicateKey, "NPTR.components",
                                "duplicate componentKey on same node", comp.componentKey, 0u, UINT32_MAX, c,
                                cOff + 8u);
            }
        }
        if (comp.fieldStart != fieldCursor || comp.fieldCount > counts[3] - fieldCursor) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.components",
                            "component field slice non-contiguous or out of range", comp.typeGuid, 0u, UINT32_MAX, c,
                            cOff + 32u);
        }

        uint64_t prevFieldId = 0u;
        constexpr uint32_t kInlineSchemaCheckCap = 64u;
        PrefabFieldRecord localFields[kInlineSchemaCheckCap]{};
        for (uint32_t f = 0u; f < comp.fieldCount; ++f) {
            const uint32_t fIdx = comp.fieldStart + f;
            const uint64_t fOff = uint64_t(offsets[3]) + uint64_t(fIdx) * 24ull;
            const uint8_t* fp = fieldsPtr + size_t(fIdx) * 24u;
            const uint64_t fieldId = ReadU64Le(fp + 0u);
            const uint16_t rawType = ReadU16Le(fp + 8u);
            const uint16_t fRes0 = ReadU16Le(fp + 10u);
            const uint32_t vOff = ReadU32Le(fp + 12u);
            const uint32_t vLen = ReadU32Le(fp + 16u);
            const uint32_t fRes1 = ReadU32Le(fp + 20u);

            if (fieldId == 0u || fieldId <= prevFieldId) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.fields",
                                "fieldId zero or not strictly ascending", fieldId, 0u, UINT32_MAX, fIdx, fOff);
            }
            prevFieldId = fieldId;
            if (rawType < 1u || rawType > 7u || fRes0 != 0u || fRes1 != 0u) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.fields",
                                "invalid field valueType or nonzero reserved", fieldId, 0u, UINT32_MAX, fIdx,
                                fOff + 8u);
            }
            if (vOff != valueCursor || vLen > counts[5] - valueCursor) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.fields",
                                "field value slice non-contiguous or out of value pool", fieldId, 0u, UINT32_MAX, fIdx,
                                fOff + 12u);
            }
            const uint8_t* vp = valsPtr + vOff;
            switch (static_cast<PrefabFieldValueType>(rawType)) {
                case PrefabFieldValueType::Bool:
                    if (vLen != 1u || vp[0] > 1u) {
                        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent,
                                        "NPTR.values", "invalid bool field value", fieldId, 0u, UINT32_MAX, fIdx,
                                        offsets[5] + vOff);
                    }
                    break;
                case PrefabFieldValueType::Int64:
                    if (vLen != 8u) {
                        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent,
                                        "NPTR.values", "invalid int64 field length", fieldId, 0u, UINT32_MAX, fIdx,
                                        offsets[5] + vOff);
                    }
                    break;
                case PrefabFieldValueType::Float64:
                    if (vLen != 8u || !isfinite(ReadF64Le(vp))) {
                        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent,
                                        "NPTR.values", "invalid or non-finite float64 field", fieldId, 0u, UINT32_MAX,
                                        fIdx, offsets[5] + vOff);
                    }
                    break;
                case PrefabFieldValueType::Utf8String:
                    if (vLen > 0u && !ValidateUtf8(reinterpret_cast<const char*>(vp), vLen).IsValid()) {
                        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::InvalidEncoding, "NPTR.values",
                                        "invalid UTF-8 string field", fieldId, 0u, UINT32_MAX, fIdx, offsets[5] + vOff);
                    }
                    break;
                case PrefabFieldValueType::Vec4:
                    if (vLen != 16u || !isfinite(ReadF32Le(vp + 0u)) || !isfinite(ReadF32Le(vp + 4u)) ||
                        !isfinite(ReadF32Le(vp + 8u)) || !isfinite(ReadF32Le(vp + 12u))) {
                        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent,
                                        "NPTR.values", "invalid or non-finite Vec4 field", fieldId, 0u, UINT32_MAX,
                                        fIdx, offsets[5] + vOff);
                    }
                    break;
                case PrefabFieldValueType::RefIndex:
                    if (vLen != 4u || ReadU32Le(vp) >= counts[4]) {
                        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent,
                                        "NPTR.values", "field ref index out of bounds", fieldId, 0u, UINT32_MAX, fIdx,
                                        offsets[5] + vOff);
                    }
                    break;
                case PrefabFieldValueType::AssetRef:
                    if (vLen != 12u || ReadU64Le(vp) == 0u) {
                        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent,
                                        "NPTR.values", "invalid or zero AssetRef field", fieldId, 0u, UINT32_MAX, fIdx,
                                        offsets[5] + vOff);
                    }
                    break;
            }
            if (f < kInlineSchemaCheckCap) {
                localFields[f] = PrefabFieldRecord{fieldId, static_cast<PrefabFieldValueType>(rawType), vOff, vLen};
            }
            valueCursor += vLen;
        }
        fieldCursor += comp.fieldCount;

        if (schemaValidator.validateComponent != nullptr) {
            if (comp.fieldCount > kInlineSchemaCheckCap) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::OutOfCapacity, "NPTR.components",
                                "component field count exceeds schema validator capacity", comp.typeGuid, 0u,
                                UINT32_MAX, c, cOff + 36u);
            }
            auto schemaRes = schemaValidator.validateComponent(
                schemaValidator.context, comp, {localFields, comp.fieldCount}, diag);
            if (!schemaRes) {
                return schemaRes.GetError();
            }
        }
    }
    if (fieldCursor != counts[3]) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.fields",
                        "unconsumed fields", 0u, 0u, UINT32_MAX, fieldCursor, offsets[3]);
    }
    if (valueCursor != counts[5]) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.values",
                        "unconsumed value pool bytes", 0u, 0u, UINT32_MAX, valueCursor, offsets[5]);
    }

    // 4. Validate reference table (32 B each), including forward internal component references.
    for (uint32_t r = 0u; r < counts[4]; ++r) {
        const uint64_t rOff = uint64_t(offsets[4]) + uint64_t(r) * 32ull;
        const uint8_t* rp = refsPtr + size_t(r) * 32u;
        const uint32_t scope = ReadU32Le(rp + 0u);
        const uint32_t internalNode = ReadU32Le(rp + 4u);
        const uint64_t compKey = ReadU64Le(rp + 8u);
        const Uuid128 extUuid{ReadU64Le(rp + 16u), ReadU64Le(rp + 24u)};

        if (scope == 0u) {
            if (internalNode >= counts[1] || !extUuid.IsZero()) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.refs",
                                "invalid internal reference target or nonzero external UUID", compKey, 0u, UINT32_MAX,
                                r, rOff);
            }
            if (compKey != 0u) {
                bool foundComp = false;
                for (uint32_t c = 0u; c < counts[2]; ++c) {
                    const uint8_t* cp = compsPtr + size_t(c) * 40u;
                    if (ReadU32Le(cp + 0u) == internalNode && ReadU64Le(cp + 8u) == compKey) {
                        foundComp = true;
                        break;
                    }
                }
                if (!foundComp) {
                    return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::MissingDependency, "NPTR.refs",
                                    "internal component reference target not found", compKey, 0u, UINT32_MAX, r, rOff);
                }
            }
        } else if (scope == 1u) {
            if (internalNode != UINT32_MAX || extUuid.IsZero()) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.refs",
                                "external reference must have internalNode=0xFFFFFFFF and non-zero UUID", compKey, 0u,
                                UINT32_MAX, r, rOff);
            }
        } else {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NPTR.refs",
                            "unknown reference scope", compKey, 0u, UINT32_MAX, r, rOff);
        }
    }

    PrefabTreeView view;
    view.m_version = version;
    view.m_siteCount = counts[0];
    view.m_nodeCount = counts[1];
    view.m_componentCount = counts[2];
    view.m_fieldCount = counts[3];
    view.m_refCount = counts[4];
    view.m_valuePoolBytes = counts[5];
    view.m_sites = {sitesPtr, size_t(counts[0]) * 16u};
    view.m_nodes = {nodesPtr, size_t(counts[1]) * 64u};
    view.m_components = {compsPtr, size_t(counts[2]) * 40u};
    view.m_fields = {fieldsPtr, size_t(counts[3]) * 24u};
    view.m_refs = {refsPtr, size_t(counts[4]) * 32u};
    view.m_values = {valsPtr, size_t(counts[5])};
    return view;
}

Result<Uuid128> PrefabTreeView::SiteAt(uint32_t index) const noexcept {
    if (index >= m_siteCount) {
        return Error{ErrorCode::NotFound, "PrefabTreeView", "site index out of range", index};
    }
    const uint8_t* sp = m_sites.Data() + size_t(index) * 16u;
    return Uuid128{ReadU64Le(sp), ReadU64Le(sp + 8u)};
}

Result<PrefabNodeRecord> PrefabTreeView::NodeAt(uint32_t index) const noexcept {
    if (index >= m_nodeCount) {
        return Error{ErrorCode::NotFound, "PrefabTreeView", "node index out of range", index};
    }
    const uint8_t* np = m_nodes.Data() + size_t(index) * 64u;
    PrefabNodeRecord rec{};
    rec.nodeUuid = {ReadU64Le(np + 0u), ReadU64Le(np + 8u)};
    rec.siteStart = ReadU32Le(np + 16u);
    rec.siteCount = ReadU32Le(np + 20u);
    rec.parentIndex = ReadU32Le(np + 24u);
    rec.siblingOrder = ReadU32Le(np + 28u);
    for (uint32_t m = 0u; m < 6u; ++m) {
        rec.affine[m] = ReadF32Le(np + 32u + m * 4u);
    }
    rec.flags = ReadU32Le(np + 56u);
    return rec;
}

Result<PrefabComponentRecord> PrefabTreeView::ComponentAt(uint32_t index) const noexcept {
    if (index >= m_componentCount) {
        return Error{ErrorCode::NotFound, "PrefabTreeView", "component index out of range", index};
    }
    const uint8_t* cp = m_components.Data() + size_t(index) * 40u;
    return PrefabComponentRecord{ReadU32Le(cp + 0u),  ReadU32Le(cp + 4u),  ReadU64Le(cp + 8u),  ReadU64Le(cp + 16u),
                                 ReadU32Le(cp + 24u), ReadU32Le(cp + 28u), ReadU32Le(cp + 32u), ReadU32Le(cp + 36u)};
}

Result<PrefabFieldRecord> PrefabTreeView::FieldAt(uint32_t index) const noexcept {
    if (index >= m_fieldCount) {
        return Error{ErrorCode::NotFound, "PrefabTreeView", "field index out of range", index};
    }
    const uint8_t* fp = m_fields.Data() + size_t(index) * 24u;
    return PrefabFieldRecord{ReadU64Le(fp + 0u), static_cast<PrefabFieldValueType>(ReadU16Le(fp + 8u)),
                             ReadU32Le(fp + 12u), ReadU32Le(fp + 16u)};
}

Result<PrefabRefRecord> PrefabTreeView::RefAt(uint32_t index) const noexcept {
    if (index >= m_refCount) {
        return Error{ErrorCode::NotFound, "PrefabTreeView", "ref index out of range", index};
    }
    const uint8_t* rp = m_refs.Data() + size_t(index) * 32u;
    return PrefabRefRecord{ReadU32Le(rp + 0u), ReadU32Le(rp + 4u), ReadU64Le(rp + 8u),
                           Uuid128{ReadU64Le(rp + 16u), ReadU64Le(rp + 24u)}};
}

Result<Bytes> PrefabTreeView::FieldValueBytes(const PrefabFieldRecord& field) const noexcept {
    if (field.valueOffset > m_values.Size() || field.valueLength > m_values.Size() - field.valueOffset) {
        return Error{ErrorCode::InvalidArgument, "PrefabTreeView", "field value range"};
    }
    return Bytes{m_values.Data() + field.valueOffset, field.valueLength};
}

Result<bool> PrefabTreeView::ReadBool(const PrefabFieldRecord& field) const noexcept {
    if (field.valueType != PrefabFieldValueType::Bool || field.valueLength != 1u) {
        return Error{ErrorCode::IncompatibleContent, "PrefabTreeView", "not a bool field"};
    }
    auto bytes = FieldValueBytes(field);
    if (!bytes) {
        return bytes.GetError();
    }
    return bytes.Value()[0] != 0u;
}

Result<int64_t> PrefabTreeView::ReadInt64(const PrefabFieldRecord& field) const noexcept {
    if (field.valueType != PrefabFieldValueType::Int64 || field.valueLength != 8u) {
        return Error{ErrorCode::IncompatibleContent, "PrefabTreeView", "not an int64 field"};
    }
    auto bytes = FieldValueBytes(field);
    if (!bytes) {
        return bytes.GetError();
    }
    const uint64_t raw = ReadU64Le(bytes.Value().Data());
    int64_t v = 0;
    memcpy(&v, &raw, sizeof(v));
    return v;
}

Result<double> PrefabTreeView::ReadFloat64(const PrefabFieldRecord& field) const noexcept {
    if (field.valueType != PrefabFieldValueType::Float64 || field.valueLength != 8u) {
        return Error{ErrorCode::IncompatibleContent, "PrefabTreeView", "not a float64 field"};
    }
    auto bytes = FieldValueBytes(field);
    if (!bytes) {
        return bytes.GetError();
    }
    return ReadF64Le(bytes.Value().Data());
}

Result<StringView> PrefabTreeView::ReadUtf8(const PrefabFieldRecord& field) const noexcept {
    if (field.valueType != PrefabFieldValueType::Utf8String) {
        return Error{ErrorCode::IncompatibleContent, "PrefabTreeView", "not a string field"};
    }
    auto bytes = FieldValueBytes(field);
    if (!bytes) {
        return bytes.GetError();
    }
    return StringView{reinterpret_cast<const char*>(bytes.Value().Data()), bytes.Value().Size()};
}

Result<PrefabVec4> PrefabTreeView::ReadVec4(const PrefabFieldRecord& field) const noexcept {
    if (field.valueType != PrefabFieldValueType::Vec4 || field.valueLength != 16u) {
        return Error{ErrorCode::IncompatibleContent, "PrefabTreeView", "not a Vec4 field"};
    }
    auto bytes = FieldValueBytes(field);
    if (!bytes) {
        return bytes.GetError();
    }
    const uint8_t* p = bytes.Value().Data();
    return PrefabVec4{ReadF32Le(p + 0u), ReadF32Le(p + 4u), ReadF32Le(p + 8u), ReadF32Le(p + 12u)};
}

Result<uint32_t> PrefabTreeView::ReadRefIndex(const PrefabFieldRecord& field) const noexcept {
    if (field.valueType != PrefabFieldValueType::RefIndex || field.valueLength != 4u) {
        return Error{ErrorCode::IncompatibleContent, "PrefabTreeView", "not a RefIndex field"};
    }
    auto bytes = FieldValueBytes(field);
    if (!bytes) {
        return bytes.GetError();
    }
    return ReadU32Le(bytes.Value().Data());
}

Result<PrefabAssetRefValue> PrefabTreeView::ReadAssetRef(const PrefabFieldRecord& field) const noexcept {
    if (field.valueType != PrefabFieldValueType::AssetRef || field.valueLength != 12u) {
        return Error{ErrorCode::IncompatibleContent, "PrefabTreeView", "not an AssetRef field"};
    }
    auto bytes = FieldValueBytes(field);
    if (!bytes) {
        return bytes.GetError();
    }
    const uint8_t* p = bytes.Value().Data();
    return PrefabAssetRefValue{ReadU64Le(p + 0u), ReadU32Le(p + 8u)};
}

Uuid128 DerivePrefabEntityUuid(uint64_t uuidSalt, uint64_t instanceId, AssetGUID rootAssetGuid,
                               Span<const Uuid128> siteChain, Uuid128 nodeUuid) noexcept {
    uint64_t h = UINT64_C(0x50544631);
    uint64_t l = UINT64_C(0x4e4f5641);
    auto step = [&h, &l](uint64_t word) noexcept {
        h = Mix64(h ^ word);
        l = Mix64(l + word + h);
    };
    step(uuidSalt);
    step(instanceId);
    step(rootAssetGuid);
    step(uint64_t(siteChain.Size()));
    for (size_t i = 0u; i < siteChain.Size(); ++i) {
        step(siteChain[i].high);
        step(siteChain[i].low);
    }
    step(nodeUuid.high);
    step(nodeUuid.low);
    return Uuid128{h, l};
}

// ============================================================================
// Kind 6: NEF1 Effect Structural Reader (effect-cook.md §2-§3)
// ============================================================================

Result<EffectBodyView> EffectBodyView::Parse(Bytes body, uint16_t expectedBodyVersion, AssetGUID expectedGuid,
                                             uint32_t expectedVariant, CatalogDiagnostic* diag) noexcept {
    if (!body.Data() || body.Size() < kHeaderBytes || memcmp(body.Data(), "NEF1", 4u) != 0) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1",
                        "invalid NEF1 header");
    }
    const uint8_t* p = body.Data();
    const uint16_t version = ReadU16Le(p + 4u);
    const uint16_t headerBytes = ReadU16Le(p + 6u);
    const uint32_t totalBodyBytes = ReadU32Le(p + 8u);
    const uint16_t sourceSchema = ReadU16Le(p + 12u);
    const uint8_t qualityTier = p[14];
    const uint8_t clockDomain = p[15];
    const uint64_t guid = ReadU64Le(p + 16u);
    const uint64_t defaultSeed = ReadU64Le(p + 24u);
    const uint32_t variant = ReadU32Le(p + 32u);
    const uint16_t stepHz = ReadU16Le(p + 36u);
    const uint8_t mode = p[38];
    const uint8_t recovery = p[39];
    const uint32_t featureBits = ReadU32Le(p + 40u);
    const uint32_t maxLiveSlots = ReadU32Le(p + 44u);
    const uint32_t maxParentEvents = ReadU32Le(p + 52u);
    const uint32_t headerRes0 = ReadU32Le(p + 60u);
    const uint64_t headerRes1 = ReadU64Le(p + 136u);

    if (version != kVersion || version != expectedBodyVersion) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::VersionMismatch, "NEF1",
                        "NEF1 bodyVersion mismatch", guid, variant, UINT32_MAX, UINT32_MAX, 4u);
    }
    if (headerBytes != kHeaderBytes || totalBodyBytes != body.Size() || sourceSchema != kSourceSchema ||
        qualityTier > 3u || clockDomain > 1u || guid == 0u ||
        (expectedGuid != 0u && guid != expectedGuid) || variant != expectedVariant || stepHz == 0u || mode > 2u ||
        recovery > 1u || (featureBits & ~0xFu) != 0u || maxLiveSlots == 0u || maxParentEvents > 64u ||
        headerRes0 != 0u || headerRes1 != 0u) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1",
                        "NEF1 header field validation failed", guid, variant, UINT32_MAX, UINT32_MAX, 6u);
    }

    static constexpr uint32_t kStrides[9] = {24u, 80u, 16u, 16u, 8u, 32u, 24u, 16u, 40u};
    uint32_t offsets[9]{};
    uint32_t counts[9]{};
    uint32_t cursor = kHeaderBytes;
    for (uint32_t s = 0u; s < 9u; ++s) {
        offsets[s] = ReadU32Le(p + 64u + s * 8u);
        counts[s] = ReadU32Le(p + 68u + s * 8u);
        if (offsets[s] != cursor) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.header",
                            "NEF1 section offset non-contiguous", guid, variant, UINT32_MAX, s, 64u + s * 8u);
        }
        const uint32_t remaining = totalBodyBytes - cursor;
        if (counts[s] > remaining / kStrides[s]) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.header",
                            "NEF1 section count exceeds remaining bytes", guid, variant, UINT32_MAX, s, 68u + s * 8u);
        }
        cursor += counts[s] * kStrides[s];
    }
    if (cursor != totalBodyBytes) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.header",
                        "NEF1 trailing bytes", guid, variant, UINT32_MAX, UINT32_MAX, cursor);
    }

    const uint32_t gCount = counts[0];
    const uint32_t nCount = counts[1];
    const uint32_t bCount = counts[2];
    const uint32_t eCount = counts[3];
    const uint32_t kCount = counts[4];
    const uint32_t oCount = counts[5];
    const uint32_t hCount = counts[6];
    const uint32_t dCount = counts[7];
    const uint32_t vCount = counts[8];
    if (nCount == 0u || nCount > 16u || gCount == 0u || gCount > nCount || bCount > 8u * nCount || eCount > nCount ||
        kCount > 8u * nCount || oCount < nCount || oCount > 4u * nCount || hCount > oCount || dCount > 2u * oCount ||
        vCount < oCount || vCount > 3u * oCount) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.counts",
                        "NEF1 section count relationships invalid", guid, variant, UINT32_MAX, UINT32_MAX, 64u);
    }

    const uint8_t* gPtr = p + offsets[0];
    const uint8_t* nPtr = p + offsets[1];
    const uint8_t* bPtr = p + offsets[2];
    const uint8_t* ePtr = p + offsets[3];
    const uint8_t* kPtr = p + offsets[4];
    const uint8_t* oPtr = p + offsets[5];
    const uint8_t* hPtr = p + offsets[6];
    const uint8_t* dPtr = p + offsets[7];
    const uint8_t* vPtr = p + offsets[8];

    // G section
    for (uint32_t i = 0u; i < gCount; ++i) {
        const uint8_t* r = gPtr + size_t(i) * 24u;
        const uint16_t mask = ReadU16Le(r + 4u);
        const uint8_t sem = r[6];
        const uint8_t bun = r[7];
        if (mask == 0u || (sem & ~7u) != 0u || (bun & ~7u) != 0u || (bun & ~sem) != 0u) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.G",
                            "invalid NEF1 dependency group", guid, variant, UINT32_MAX, i, offsets[0] + i * 24u);
        }
    }

    // N section + contiguous B/E/K/O segments
    uint32_t bCursor = 0u;
    uint32_t eCursor = 0u;
    uint32_t kCursor = 0u;
    uint32_t oCursor = 0u;
    uint32_t unionFeatures = 0u;
    uint64_t sumMaxParticles = 0u;
    for (uint32_t i = 0u; i < nCount; ++i) {
        const uint64_t nOff = uint64_t(offsets[1]) + uint64_t(i) * 80ull;
        const uint8_t* r = nPtr + size_t(i) * 80u;
        const uint32_t emitterId = ReadU32Le(r + 0u);
        const uint16_t groupRow = ReadU16Le(r + 4u);
        const uint8_t space = r[6];
        const uint8_t nFeat = r[7];
        const uint32_t maxP = ReadU32Le(r + 8u);
        const uint32_t dataNeeds = ReadU32Le(r + 12u);
        const uint64_t lifeNs = ReadU64Le(r + 16u);
        const float sizeX = ReadF32Le(r + 24u);
        const float sizeY = ReadF32Le(r + 28u);
        const float velX = ReadF32Le(r + 32u);
        const float velY = ReadF32Le(r + 36u);
        const float angVel = ReadF32Le(r + 40u);
        const float speedLimit = ReadF32Le(r + 44u);
        const uint32_t bStart = ReadU32Le(r + 48u);
        const uint32_t bCnt = ReadU32Le(r + 52u);
        const uint32_t eStart = ReadU32Le(r + 56u);
        const uint32_t eCnt = ReadU32Le(r + 60u);
        const uint32_t kStart = ReadU32Le(r + 64u);
        const uint32_t kCnt = ReadU32Le(r + 68u);
        const uint32_t oStart = ReadU32Le(r + 72u);
        const uint32_t oCnt = ReadU32Le(r + 76u);

        if (emitterId == 0u || groupRow >= gCount || space > 1u || (nFeat & ~0xFu) != 0u || maxP == 0u ||
            (dataNeeds & ~0xFu) != 0u || lifeNs == 0u || !isfinite(sizeX) || sizeX <= 0.0f || !isfinite(sizeY) ||
            sizeY <= 0.0f || !isfinite(velX) || !isfinite(velY) || !isfinite(angVel) || !isfinite(speedLimit) ||
            speedLimit < 0.0f) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.N",
                            "invalid NEF1 node fields", guid, variant, UINT32_MAX, i, nOff);
        }
        unionFeatures |= uint32_t(nFeat);
        sumMaxParticles += uint64_t(maxP);
        const bool validBurst = (bCnt >= 1u && bCnt <= 8u && eCnt == 0u);
        const bool validDeath = (bCnt == 0u && eCnt == 1u);
        if ((!validBurst && !validDeath) || (kCnt != 0u && (kCnt < 2u || kCnt > 8u)) || oCnt == 0u || oCnt > 4u) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.N",
                            "invalid NEF1 node segment counts", guid, variant, UINT32_MAX, i, nOff + 48u);
        }
        if (bStart != bCursor || bCnt > bCount - bCursor || eStart != eCursor || eCnt > eCount - eCursor ||
            kStart != kCursor || kCnt > kCount - kCursor || oStart != oCursor || oCnt > oCount - oCursor) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.N",
                            "non-contiguous or out-of-range NEF1 node segments", guid, variant, UINT32_MAX, i,
                            nOff + 48u);
        }
        for (uint32_t b = 0u; b < bCnt; ++b) {
            const uint8_t* br = bPtr + size_t(bStart + b) * 16u;
            if (ReadU32Le(br + 8u) == 0u) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.B",
                                "NEF1 burst count zero", guid, variant, UINT32_MAX, bStart + b,
                                offsets[2] + (bStart + b) * 16u);
            }
        }
        for (uint32_t e = 0u; e < eCnt; ++e) {
            const uint8_t* er = ePtr + size_t(eStart + e) * 16u;
            const uint16_t parentRow = ReadU16Le(er + 0u);
            const uint16_t childRow = ReadU16Le(er + 2u);
            const uint32_t spawnCnt = ReadU32Le(er + 4u);
            const float velInh = ReadF32Le(er + 8u);
            const uint32_t eRes = ReadU32Le(er + 12u);
            if (childRow != i || parentRow >= i || spawnCnt == 0u || !isfinite(velInh) || eRes != 0u) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.E",
                                "invalid NEF1 death inheritance edge", guid, variant, UINT32_MAX, eStart + e,
                                offsets[3] + (eStart + e) * 16u);
            }
        }
        float prevAge = -1.0f;
        for (uint32_t k = 0u; k < kCnt; ++k) {
            const uint8_t* kr = kPtr + size_t(kStart + k) * 8u;
            const float age = ReadF32Le(kr + 0u);
            const float mult = ReadF32Le(kr + 4u);
            if (!isfinite(age) || !isfinite(mult) || mult < 0.0f || age < 0.0f || age > 1.0f ||
                (k > 0u && age <= prevAge) || (k == 0u && age != 0.0f) || (k + 1u == kCnt && age != 1.0f)) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.K",
                                "invalid NEF1 alpha curve key", guid, variant, UINT32_MAX, kStart + k,
                                offsets[4] + (kStart + k) * 8u);
            }
            prevAge = age;
        }
        for (uint32_t o = 0u; o < oCnt; ++o) {
            const uint8_t* orow = oPtr + size_t(oStart + o) * 32u;
            if (ReadU16Le(orow + 0u) != i) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.O",
                                "NEF1 output owner node mismatch", guid, variant, UINT32_MAX, oStart + o,
                                offsets[5] + (oStart + o) * 32u);
            }
        }
        bCursor += bCnt;
        eCursor += eCnt;
        kCursor += kCnt;
        oCursor += oCnt;
    }
    if (bCursor != bCount || eCursor != eCount || kCursor != kCount || oCursor != oCount) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.N",
                        "unconsumed NEF1 B/E/K/O rows", guid, variant);
    }
    if (unionFeatures != featureBits) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1",
                        "NEF1 header featureBits must equal union of node featureBits", guid, variant, UINT32_MAX,
                        UINT32_MAX, 40u);
    }
    if (sumMaxParticles > uint64_t(maxLiveSlots)) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1",
                        "NEF1 header maxLiveSlots smaller than sum of node maxParticles", guid, variant, UINT32_MAX,
                        UINT32_MAX, 44u);
    }

    // D section (sorted strictly ascending by (guid, variant))
    uint64_t prevDepGuid = 0u;
    uint32_t prevDepVar = 0u;
    uint8_t depUsed[128]{};
    if (dCount > 128u) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::OutOfCapacity, "NEF1.D",
                        "NEF1 dependency count exceeds structural cap", guid, variant);
    }
    for (uint32_t d = 0u; d < dCount; ++d) {
        const uint64_t dOff = uint64_t(offsets[7]) + uint64_t(d) * 16ull;
        const uint8_t* dr = dPtr + size_t(d) * 16u;
        const uint64_t dGuid = ReadU64Le(dr + 0u);
        const uint32_t dVar = ReadU32Le(dr + 8u);
        const uint16_t dKind = ReadU16Le(dr + 12u);
        const uint16_t dRes = ReadU16Le(dr + 14u);
        if (dGuid == 0u || !IsValidCatalogKind(dKind) || dRes != 0u) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.D",
                            "invalid NEF1 dependency row", dGuid, dVar, UINT32_MAX, d, dOff);
        }
        if (d > 0u && (dGuid < prevDepGuid || (dGuid == prevDepGuid && dVar <= prevDepVar))) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.D",
                            "NEF1 dependencies not strictly ascending", dGuid, dVar, UINT32_MAX, d, dOff);
        }
        prevDepGuid = dGuid;
        prevDepVar = dVar;
    }

    // O, H, V sections
    uint32_t hCursor = 0u;
    uint32_t vCursor = 0u;
    for (uint32_t o = 0u; o < oCount; ++o) {
        const uint64_t oOff = uint64_t(offsets[5]) + uint64_t(o) * 32ull;
        const uint8_t* r = oPtr + size_t(o) * 32u;
        const uint8_t kind = r[2];
        const uint8_t canvas = r[3];
        const uint16_t matDep = ReadU16Le(r + 8u);
        const uint16_t texDep = ReadU16Le(r + 10u);
        const int32_t histRow = ReadI32Le(r + 12u);
        const uint32_t vStart = ReadU32Le(r + 16u);
        const uint32_t vCnt = ReadU32Le(r + 20u);
        const uint16_t sortRule = ReadU16Le(r + 24u);
        const uint16_t paramSrc = ReadU16Le(r + 26u);
        const uint32_t bun = ReadU32Le(r + 28u);

        if (kind > 1u || canvas != 0u || sortRule != 0u || paramSrc != 0u || (bun & ~7u) != 0u || matDep >= dCount ||
            texDep >= dCount) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.O",
                            "invalid NEF1 output row", guid, variant, UINT32_MAX, o, oOff);
        }
        const uint16_t matKind = ReadU16Le(dPtr + size_t(matDep) * 16u + 12u);
        const uint16_t texKind = ReadU16Le(dPtr + size_t(texDep) * 16u + 12u);
        if (matKind != uint16_t(CatalogKind::Material) ||
            (texKind != uint16_t(CatalogKind::TextureNrg1) && texKind != uint16_t(CatalogKind::AtlasNat2) &&
             texKind != uint16_t(CatalogKind::SpriteMap))) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.O",
                            "NEF1 output dependency kind mismatch", guid, variant, UINT32_MAX, o, oOff + 8u);
        }
        depUsed[matDep] = 1u;
        depUsed[texDep] = 1u;

        if (kind == 0u) {
            if (histRow != -1) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.O",
                                "NEF1 Quad output must have historyRow == -1", guid, variant, UINT32_MAX, o,
                                oOff + 12u);
            }
        } else {
            if (histRow < 0 || uint32_t(histRow) != hCursor || hCursor >= hCount) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.O",
                                "NEF1 Trail output historyRow mismatch", guid, variant, UINT32_MAX, o, oOff + 12u);
            }
            const uint8_t* hr = hPtr + size_t(hCursor) * 24u;
            const uint32_t hCap = ReadU32Le(hr + 0u);
            const uint32_t hFlags = ReadU32Le(hr + 4u);
            const uint64_t hLife = ReadU64Le(hr + 8u);
            const float hSpacing = ReadF32Le(hr + 16u);
            const float hWidth = ReadF32Le(hr + 20u);
            if (hCap == 0u || (hFlags & ~1u) != 0u || hLife == 0u || !isfinite(hSpacing) || hSpacing <= 0.0f ||
                !isfinite(hWidth) || hWidth <= 0.0f) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.H",
                                "invalid NEF1 history row", guid, variant, UINT32_MAX, hCursor,
                                offsets[6] + hCursor * 24u);
            }
            ++hCursor;
        }

        if (vCnt == 0u || vStart != vCursor || vCnt > vCount - vCursor) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.O",
                            "NEF1 output V segment non-contiguous or out of range", guid, variant, UINT32_MAX, o,
                            oOff + 16u);
        }
        uint8_t prevPathBit = 0u;
        uint32_t pathMask = 0u;
        for (uint32_t vi = 0u; vi < vCnt; ++vi) {
            const uint32_t vIdx = vStart + vi;
            const uint64_t vOff = uint64_t(offsets[8]) + uint64_t(vIdx) * 40ull;
            const uint8_t* vr = vPtr + size_t(vIdx) * 40u;
            const uint16_t vOut = ReadU16Le(vr + 0u);
            const uint8_t pathBit = vr[2];
            const uint8_t vRes = vr[3];
            const uint32_t layoutId = ReadU32Le(vr + 4u);
            if (vOut != o || vRes != 0u || layoutId == 0u || (pathBit != 1u && pathBit != 2u && pathBit != 4u) ||
                pathBit <= prevPathBit) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.V",
                                "invalid NEF1 variant row", guid, variant, UINT32_MAX, vIdx, vOff);
            }
            prevPathBit = pathBit;
            pathMask |= uint32_t(pathBit);
        }
        if (pathMask != bun) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.O",
                            "NEF1 output bundledCandidates disagrees with V segment path bits", guid, variant,
                            UINT32_MAX, o, oOff + 28u);
        }
        vCursor += vCnt;
    }
    if (hCursor != hCount || vCursor != vCount) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.O",
                        "unconsumed NEF1 H or V rows", guid, variant);
    }
    for (uint32_t d = 0u; d < dCount; ++d) {
        if (depUsed[d] == 0u) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "NEF1.D",
                            "unreferenced NEF1 dependency row", guid, variant, UINT32_MAX, d, offsets[7] + d * 16u);
        }
    }

    EffectBodyView view;
    view.m_bodyVersion = version;
    view.m_guid = guid;
    view.m_defaultSeed = defaultSeed;
    view.m_variant = variant;
    view.m_stepHz = stepHz;
    view.m_featureBits = featureBits;
    for (uint32_t s = 0u; s < 9u; ++s) {
        view.m_counts[s] = counts[s];
        view.m_sections[s] = {p + offsets[s], size_t(counts[s]) * kStrides[s]};
    }
    return view;
}

Result<EffectGroupRow> EffectBodyView::GroupAt(uint32_t index) const noexcept {
    if (index >= m_counts[0]) {
        return Error{ErrorCode::NotFound, "EffectBodyView", "group index out of range", index};
    }
    const uint8_t* r = m_sections[0].Data() + size_t(index) * 24u;
    return EffectGroupRow{ReadU32Le(r + 0u),  ReadU16Le(r + 4u),  r[6],               r[7],
                          ReadU32Le(r + 8u),  ReadU32Le(r + 12u), ReadU32Le(r + 16u), ReadU32Le(r + 20u)};
}

Result<EffectOutputRow> EffectBodyView::OutputAt(uint32_t index) const noexcept {
    if (index >= m_counts[5]) {
        return Error{ErrorCode::NotFound, "EffectBodyView", "output index out of range", index};
    }
    const uint8_t* r = m_sections[5].Data() + size_t(index) * 32u;
    return EffectOutputRow{ReadU16Le(r + 0u),  r[2],               r[3],               ReadI32Le(r + 4u),
                           ReadU16Le(r + 8u),  ReadU16Le(r + 10u), ReadI32Le(r + 12u), ReadU32Le(r + 16u),
                           ReadU32Le(r + 20u), ReadU16Le(r + 24u), ReadU16Le(r + 26u), ReadU32Le(r + 28u)};
}

Result<EffectDependencyRow> EffectBodyView::DependencyAt(uint32_t index) const noexcept {
    if (index >= m_counts[7]) {
        return Error{ErrorCode::NotFound, "EffectBodyView", "dependency index out of range", index};
    }
    const uint8_t* r = m_sections[7].Data() + size_t(index) * 16u;
    return EffectDependencyRow{ReadU64Le(r + 0u), ReadU32Le(r + 8u), static_cast<CatalogKind>(ReadU16Le(r + 12u))};
}

// ============================================================================
// Kind 8: SPN1 Spine Structural Envelope (spine.md §2.3)
// ============================================================================

Result<SpineManifestView> SpineManifestView::Parse(Bytes body, uint16_t expectedBodyVersion,
                                                   CatalogDiagnostic* diag) noexcept {
    if (!body.Data() || body.Size() < kHeaderBytes || memcmp(body.Data(), "SPN1", 4u) != 0) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "SPN1",
                        "invalid SPN1 header");
    }
    const uint8_t* p = body.Data();
    const uint16_t version = ReadU16Le(p + 4u);
    const uint8_t format = p[6];
    const uint8_t res0 = p[7];
    const uint32_t totalBytes = ReadU32Le(p + 8u);
    const float scale = ReadF32Le(p + 12u);
    const uint16_t expRes = ReadU16Le(p + 22u);
    const uint32_t capBits = ReadU32Le(p + 24u);
    const uint32_t res1 = ReadU32Le(p + 28u);

    if (version != kVersion || version != expectedBodyVersion) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::VersionMismatch, "SPN1",
                        "SPN1 version mismatch", 0u, 0u, UINT32_MAX, UINT32_MAX, 4u);
    }
    if ((format != 1u && format != 2u) || res0 != 0u || totalBytes != body.Size() || !isfinite(scale) ||
        scale <= 0.0f || expRes != 0u || (capBits & ~0xFu) != 0u || res1 != 0u) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "SPN1",
                        "SPN1 header fields invalid", 0u, 0u, UINT32_MAX, UINT32_MAX, 6u);
    }

    uint32_t starts[4]{};
    uint32_t lens[4]{};
    uint32_t cursor = kHeaderBytes;
    for (uint32_t s = 0u; s < 4u; ++s) {
        starts[s] = ReadU32Le(p + 32u + s * 8u);
        lens[s] = ReadU32Le(p + 36u + s * 8u);
        if (starts[s] != cursor || lens[s] > totalBytes - cursor) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "SPN1.sections",
                            "SPN1 section range non-contiguous or out of bounds", 0u, 0u, UINT32_MAX, s, 32u + s * 8u);
        }
        cursor += lens[s];
    }
    if (cursor != totalBytes || lens[0] == 0u || lens[1] == 0u || lens[2] == 0u ||
        (lens[2] % kPageRecordBytes) != 0u || lens[3] != kCapacityTableBytes) {
        return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "SPN1.sections",
                        "SPN1 section size constraints violated", 0u, 0u, UINT32_MAX, UINT32_MAX, 32u);
    }

    const uint32_t pageCount = lens[2] / kPageRecordBytes;
    const uint8_t* pagesPtr = p + starts[2];
    for (uint32_t i = 0u; i < pageCount; ++i) {
        const uint64_t off = uint64_t(starts[2]) + uint64_t(i) * kPageRecordBytes;
        const uint8_t* pr = pagesPtr + size_t(i) * kPageRecordBytes;
        const uint64_t texGuid = ReadU64Le(pr + 0u);
        const uint32_t w = ReadU32Le(pr + 8u);
        const uint32_t h = ReadU32Le(pr + 12u);
        if (texGuid == 0u || w == 0u || h == 0u || pr[16] > 1u || pr[17] > 1u || pr[18] > 1u || pr[19] > 1u ||
            pr[20] > 1u || pr[21] != 0u || pr[22] != 0u || pr[23] != 0u) {
            return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::IncompatibleContent, "SPN1.pages",
                            "invalid SPN1 page record", texGuid, 0u, UINT32_MAX, i, off);
        }
    }

    SpineManifestView view;
    view.m_version = version;
    view.m_format = format;
    view.m_scale = scale;
    view.m_capabilityBits = capBits;
    view.m_pageCount = pageCount;
    view.m_skeleton = {p + starts[0], lens[0]};
    view.m_atlas = {p + starts[1], lens[1]};
    view.m_pages = {pagesPtr, lens[2]};
    return view;
}

Result<SpinePageRecord> SpineManifestView::PageAt(uint32_t index) const noexcept {
    if (index >= m_pageCount) {
        return Error{ErrorCode::NotFound, "SpineManifestView", "page index out of range", index};
    }
    const uint8_t* pr = m_pages.Data() + size_t(index) * kPageRecordBytes;
    return SpinePageRecord{ReadU64Le(pr + 0u), ReadU32Le(pr + 8u), ReadU32Le(pr + 12u),
                           pr[16], pr[17], pr[18], pr[19], pr[20]};
}

// ============================================================================
// Full Record Payload Verification & Edge Cross-Checks
// ============================================================================

Result<void> VerifyCatalogRecordPayload(const PresentationCatalog& catalog, uint32_t recordIndex, Bytes wirePayload,
                                        const CatalogValidationHooks& hooks, CatalogDiagnostic* diag) {
    if (recordIndex >= catalog.Records().Size()) {
        return FailDiag(diag, CatalogErrorLayer::RecordTable, ErrorCode::NotFound, "records",
                        "record index out of bounds", 0u, 0u, recordIndex);
    }
    const CatalogRecord& rec = catalog.Records()[recordIndex];
    if (!wirePayload.Data() || wirePayload.Size() != rec.payloadBytes) {
        return FailDiag(diag, CatalogErrorLayer::PayloadBounds, ErrorCode::IncompatibleContent, "payload",
                        "payload byte length mismatches record", rec.guid, rec.variant, recordIndex, recordIndex,
                        rec.payloadOffset);
    }
    const Sha256Digest digest = ComputeSha256(wirePayload);
    if (digest != rec.sha256) {
        return FailDiag(diag, CatalogErrorLayer::PayloadDigest, ErrorCode::IncompatibleContent, "payload",
                        "payload SHA-256 mismatch", rec.guid, rec.variant, recordIndex, recordIndex, rec.payloadOffset);
    }

    const Span<const uint32_t> edges = catalog.Edges(recordIndex);
    const Span<const CatalogRecord> allRecords = catalog.Records();

    if (rec.kind == CatalogKind::TextureNrg1) {
        if (edges.Size() != 0u) {
            return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::IncompatibleContent, "NRG1",
                            "NRG1 texture must have zero dependencies", rec.guid, rec.variant, recordIndex);
        }
        auto tex = Nrg1TextureView::Parse(wirePayload, hooks.maxTextureDimension, diag);
        if (!tex) {
            if (diag != nullptr) {
                diag->guid = rec.guid;
                diag->variant = rec.variant;
                diag->recordIndex = recordIndex;
            }
            return tex.GetError();
        }
        return {};
    }

    if (rec.kind == CatalogKind::AtlasNat2) {
        if (edges.Size() != 0u) {
            return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::IncompatibleContent, "NAT2",
                            "NAT2 atlas must have zero dependencies", rec.guid, rec.variant, recordIndex);
        }
        auto atlas = Nat2AtlasView::Parse(wirePayload, hooks.maxTextureDimension, diag);
        if (!atlas) {
            if (diag != nullptr) {
                diag->guid = rec.guid;
                diag->variant = rec.variant;
                diag->recordIndex = recordIndex;
            }
            return atlas.GetError();
        }
        return {};
    }

    // Kinds 3..8 MUST use a single NBL1 envelope.
    auto bodyRes = UnwrapNbl1Envelope(wirePayload, diag);
    if (!bodyRes) {
        if (diag != nullptr) {
            diag->guid = rec.guid;
            diag->variant = rec.variant;
            diag->recordIndex = recordIndex;
        }
        return bodyRes.GetError();
    }
    const Bytes body = bodyRes.Value();

    switch (rec.kind) {
        case CatalogKind::SpriteMap: {
            auto smRes = SpriteMapView::Parse(body, rec.bodyVersion, rec.variant, diag);
            if (!smRes) {
                if (diag != nullptr) {
                    diag->guid = rec.guid;
                    diag->variant = rec.variant;
                    diag->recordIndex = recordIndex;
                }
                return smRes.GetError();
            }
            const SpriteMapView& sm = smRes.Value();
            if (sm.IsAllTransparent()) {
                if (edges.Size() != 0u) {
                    return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::IncompatibleContent, "NSM1",
                                    "all-transparent SpriteMap must declare zero edges", rec.guid, rec.variant,
                                    recordIndex);
                }
            } else {
                if (edges.Size() != 1u) {
                    return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::MissingDependency, "NSM1",
                                    "non-empty SpriteMap must declare exactly one NAT2 edge", rec.guid, rec.variant,
                                    recordIndex);
                }
                const CatalogRecord& dep = allRecords[edges[0]];
                if (dep.kind != CatalogKind::AtlasNat2 || dep.guid != sm.AtlasGuid() || dep.variant != rec.variant) {
                    return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::IncompatibleContent, "NSM1",
                                    "SpriteMap edge must match NAT2 atlasGuid and variant", rec.guid, rec.variant,
                                    recordIndex);
                }
            }
            return {};
        }

        case CatalogKind::PrefabTree: {
            auto pfRes = PrefabTreeView::Parse(body, rec.bodyVersion, hooks.prefabSchema, diag);
            if (!pfRes) {
                if (diag != nullptr) {
                    diag->guid = rec.guid;
                    diag->variant = rec.variant;
                    diag->recordIndex = recordIndex;
                }
                return pfRes.GetError();
            }
            const PrefabTreeView& pf = pfRes.Value();
            // Verify every type-7 AssetRef field matches a direct edge AND no extra edge exists.
            uint8_t edgeMatched[4096]{};
            if (edges.Size() > 4096u) {
                return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::OutOfCapacity, "NPTR",
                                "too many edges", rec.guid, rec.variant, recordIndex);
            }
            for (uint32_t f = 0u; f < pf.FieldCount(); ++f) {
                auto fieldRes = pf.FieldAt(f);
                if (!fieldRes) {
                    return fieldRes.GetError();
                }
                if (fieldRes.Value().valueType != PrefabFieldValueType::AssetRef) {
                    continue;
                }
                auto refRes = pf.ReadAssetRef(fieldRes.Value());
                if (!refRes) {
                    return refRes.GetError();
                }
                const PrefabAssetRefValue aref = refRes.Value();
                bool found = false;
                for (size_t e = 0u; e < edges.Size(); ++e) {
                    const CatalogRecord& dep = allRecords[edges[e]];
                    if (dep.guid == aref.guid && dep.variant == aref.variant) {
                        edgeMatched[e] = 1u;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::MissingDependency, "NPTR",
                                    "PrefabTree AssetRef missing from NPAC edges", aref.guid, aref.variant, recordIndex,
                                    f);
                }
            }
            for (size_t e = 0u; e < edges.Size(); ++e) {
                if (edgeMatched[e] == 0u) {
                    const CatalogRecord& dep = allRecords[edges[e]];
                    return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::IncompatibleContent, "NPTR",
                                    "extra NPAC edge not referenced by PrefabTree", dep.guid, dep.variant, recordIndex,
                                    uint32_t(e));
                }
            }
            return {};
        }

        case CatalogKind::Material: {
            auto matRes = ValidateTaggedModuleBody(body, "NMT1", rec.bodyVersion, "NMT1", diag);
            if (!matRes) {
                if (diag != nullptr) {
                    diag->guid = rec.guid;
                    diag->variant = rec.variant;
                    diag->recordIndex = recordIndex;
                }
                return matRes;
            }
            if (hooks.materialValidator.validate != nullptr) {
                auto custom =
                    hooks.materialValidator.validate(hooks.materialValidator.context, rec.kind, rec.bodyVersion, body,
                                                     diag);
                if (!custom) {
                    return custom;
                }
            }
            return {};
        }

        case CatalogKind::Effect: {
            auto efRes = EffectBodyView::Parse(body, rec.bodyVersion, rec.guid, rec.variant, diag);
            if (!efRes) {
                if (diag != nullptr) {
                    diag->guid = rec.guid;
                    diag->variant = rec.variant;
                    diag->recordIndex = recordIndex;
                }
                return efRes.GetError();
            }
            const EffectBodyView& ef = efRes.Value();
            // Verify D-table matches NPAC direct edges 1:1 (both are sorted ascending by (guid, variant)).
            if (ef.DependencyCount() != edges.Size()) {
                return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::IncompatibleContent, "NEF1.D",
                                "NEF1 dependency count disagrees with NPAC direct edges", rec.guid, rec.variant,
                                recordIndex);
            }
            for (uint32_t d = 0u; d < ef.DependencyCount(); ++d) {
                const EffectDependencyRow drow = ef.DependencyAt(d).Value();
                const CatalogRecord& dep = allRecords[edges[d]];
                if (dep.guid != drow.guid || dep.variant != drow.variant || dep.kind != drow.kind) {
                    return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::IncompatibleContent, "NEF1.D",
                                    "NEF1 dependency row disagrees with NPAC direct edge", drow.guid, drow.variant,
                                    recordIndex, d);
                }
            }
            if (hooks.effectValidator.validate != nullptr) {
                auto custom =
                    hooks.effectValidator.validate(hooks.effectValidator.context, rec.kind, rec.bodyVersion, body,
                                                   diag);
                if (!custom) {
                    return custom;
                }
            }
            return {};
        }

        case CatalogKind::Mesh: {
            auto meshRes = ValidateTaggedModuleBody(body, "NMS1", rec.bodyVersion, "NMS1", diag);
            if (!meshRes) {
                if (diag != nullptr) {
                    diag->guid = rec.guid;
                    diag->variant = rec.variant;
                    diag->recordIndex = recordIndex;
                }
                return meshRes;
            }
            if (hooks.meshValidator.validate != nullptr) {
                auto custom =
                    hooks.meshValidator.validate(hooks.meshValidator.context, rec.kind, rec.bodyVersion, body, diag);
                if (!custom) {
                    return custom;
                }
            }
            return {};
        }

        case CatalogKind::Spine: {
            if (hooks.spineValidator.validate == nullptr) {
                return FailDiag(diag, CatalogErrorLayer::BodyDecode, ErrorCode::UnsupportedPlatform, "SPN1",
                                "Spine extension disabled; no P03 private validator registered", rec.guid, rec.variant,
                                recordIndex);
            }
            auto spnRes = SpineManifestView::Parse(body, rec.bodyVersion, diag);
            if (!spnRes) {
                if (diag != nullptr) {
                    diag->guid = rec.guid;
                    diag->variant = rec.variant;
                    diag->recordIndex = recordIndex;
                }
                return spnRes.GetError();
            }
            const SpineManifestView& spn = spnRes.Value();
            // Verify each SPN1 page texture GUID matches a unique texture edge in NPAC, with no extra edges.
            uint8_t edgeMatched[4096]{};
            if (edges.Size() > 4096u) {
                return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::OutOfCapacity, "SPN1",
                                "too many edges", rec.guid, rec.variant, recordIndex);
            }
            for (uint32_t pg = 0u; pg < spn.PageCount(); ++pg) {
                const SpinePageRecord page = spn.PageAt(pg).Value();
                uint32_t matchCount = 0u;
                for (size_t e = 0u; e < edges.Size(); ++e) {
                    const CatalogRecord& dep = allRecords[edges[e]];
                    if (dep.guid == page.textureGuid) {
                        if (dep.kind != CatalogKind::TextureNrg1 && dep.kind != CatalogKind::AtlasNat2) {
                            return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::IncompatibleContent,
                                            "SPN1.pages", "SPN1 page edge must be texture kind", page.textureGuid,
                                            dep.variant, recordIndex, pg);
                        }
                        edgeMatched[e] = 1u;
                        ++matchCount;
                    }
                }
                if (matchCount != 1u) {
                    return FailDiag(diag, CatalogErrorLayer::CrossReference,
                                    matchCount == 0u ? ErrorCode::MissingDependency : ErrorCode::DuplicateKey,
                                    "SPN1.pages", "SPN1 page texture GUID must map uniquely to one NPAC edge",
                                    page.textureGuid, 0u, recordIndex, pg);
                }
            }
            for (size_t e = 0u; e < edges.Size(); ++e) {
                if (edgeMatched[e] == 0u) {
                    const CatalogRecord& dep = allRecords[edges[e]];
                    return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::IncompatibleContent,
                                    "SPN1.pages", "extra NPAC edge not referenced by SPN1 pages", dep.guid,
                                    dep.variant, recordIndex, uint32_t(e));
                }
            }
            auto p03Res = hooks.spineValidator.validate(hooks.spineValidator.context, rec.bodyVersion, body, diag);
            if (!p03Res) {
                if (diag != nullptr) {
                    diag->guid = rec.guid;
                    diag->variant = rec.variant;
                    diag->recordIndex = recordIndex;
                }
                return p03Res;
            }
            return {};
        }

        case CatalogKind::TextureNrg1:
        case CatalogKind::AtlasNat2:
        case CatalogKind::Unknown:
            break;
    }
    return FailDiag(diag, CatalogErrorLayer::RecordTable, ErrorCode::IncompatibleContent, "records",
                    "unhandled catalog kind", rec.guid, rec.variant, recordIndex);
}

// ============================================================================
// PresentationCatalogMount (Runtime AssetManager Integration & Atomic Rollback)
// ============================================================================

PresentationCatalogMount::PresentationCatalogMount(AllocatorContext allocator, uint64_t session, uint64_t world,
                                                   uint64_t initialMountEpoch) noexcept
    : m_allocator(allocator), m_session(session), m_world(world),
      m_nextMountEpoch(initialMountEpoch ? initialMountEpoch : 1u) {}

PresentationCatalogMount::~PresentationCatalogMount() {
    Reset();
}

void PresentationCatalogMount::RollbackCandidate() noexcept {
    if (m_candidate) {
        m_candidate->ReleaseLeasesReverse();
        m_candidate = {};
    }
}

void PresentationCatalogMount::Reset() noexcept {
    RollbackCandidate();
    if (m_active) {
        m_active->ReleaseLeasesReverse();
        m_active = {};
    }
}

Result<void> PresentationCatalogMount::PrepareCandidate(Bytes catalogBytes, Bytes payloadBlob,
                                                        Span<const PresentationCatalog::RootRequest> roots,
                                                        const CatalogValidationHooks& hooks, size_t maxClosureEntries,
                                                        Limits assetLimits, CatalogLimits catalogLimits,
                                                        CatalogDiagnostic* diag) {
    if (diag != nullptr) {
        *diag = CatalogDiagnostic{};
    }
    if (!m_allocator.IsValid() || m_session == 0u || m_world == 0u) {
        return FailDiag(diag, CatalogErrorLayer::RuntimeMount, ErrorCode::InvalidArgument, "Mount",
                        "invalid mount session or world");
    }
    RollbackCandidate();

    const uint64_t activeEpoch = ActiveEpoch();
    const uint64_t candidateEpoch = m_nextMountEpoch++;
    if (m_nextMountEpoch == 0u) {
        m_nextMountEpoch = 1u;
    }

    auto populateMountDiag = [&](CatalogDiagnostic* d, MountState* st) noexcept {
        if (d != nullptr) {
            d->activeEpoch = activeEpoch;
            d->candidateEpoch = candidateEpoch;
            d->activeLeaseCount = ActiveLeaseCount();
            d->inFlightBytes = st ? uint64_t(st->manager.PendingBytes()) : 0u;
        }
    };

    auto catRes = PresentationCatalog::Parse(m_allocator, catalogBytes, true, uint64_t(payloadBlob.Size()),
                                             catalogLimits, diag);
    if (!catRes) {
        populateMountDiag(diag, nullptr);
        return catRes.GetError();
    }

    const size_t effectiveCap =
        maxClosureEntries < AssetManager::kCapacity ? maxClosureEntries : size_t(AssetManager::kCapacity);
    auto closureRes = catRes.Value().CollectRootClosure(m_allocator, roots, effectiveCap, diag);
    if (!closureRes) {
        populateMountDiag(diag, nullptr);
        return closureRes.GetError();
    }

    const Domain candDomain{m_session, candidateEpoch, m_world};
    const ContentValidator strictValidator{nullptr, &StrictPresentationContentValidator};
    Unique<MountState> candidate = MakeUnique<MountState>(m_allocator, m_allocator, candDomain, assetLimits,
                                                          strictValidator);
    if (!candidate || !candidate->manager.IsValid() || !candidate->entries.Reserve(closureRes.Value().Size())) {
        populateMountDiag(diag, candidate.Get());
        return FailDiag(diag, CatalogErrorLayer::RuntimeMount, ErrorCode::OutOfMemory, "Mount",
                        "candidate mount allocation failed");
    }
    candidate->catalog = std::move(catRes.Value());

    // Helper to find an already-mounted entry in the candidate closure (topological order guarantees
    // dependencies are already mounted before their dependents).
    auto findMounted = [&candidate](uint32_t recIdx) noexcept -> const MountedEntry* {
        for (size_t k = 0u; k < candidate->entries.Size(); ++k) {
            if (candidate->entries.Data()[k].recordIndex == recIdx) {
                return candidate->entries.Data() + k;
            }
        }
        return nullptr;
    };

    const Array<uint32_t>& closure = closureRes.Value();
    for (size_t i = 0u; i < closure.Size(); ++i) {
        const uint32_t recIdx = closure.Data()[i];
        const CatalogRecord& rec = candidate->catalog.Records()[recIdx];

        if (hooks.faultHook.injectFailure != nullptr) {
            const ErrorCode injected = hooks.faultHook.injectFailure(hooks.faultHook.context, recIdx, rec);
            if (injected != ErrorCode::Ok) {
                candidate->ReleaseLeasesReverse();
                populateMountDiag(diag, candidate.Get());
                return FailDiag(diag, CatalogErrorLayer::RuntimeMount, injected, "Mount", "injected failure", rec.guid,
                                rec.variant, recIdx, uint32_t(i), rec.payloadOffset);
            }
        }

        auto sliceRes = candidate->catalog.SlicePayload(recIdx, payloadBlob, diag);
        if (!sliceRes) {
            candidate->ReleaseLeasesReverse();
            populateMountDiag(diag, candidate.Get());
            return sliceRes.GetError();
        }
        const Bytes wirePayload = sliceRes.Value();

        auto verifyRes = VerifyCatalogRecordPayload(candidate->catalog, recIdx, wirePayload, hooks, diag);
        if (!verifyRes) {
            candidate->ReleaseLeasesReverse();
            populateMountDiag(diag, candidate.Get());
            return verifyRes.GetError();
        }

        // Cross-validate NSM1 SpriteMap against its already-mounted NAT2 atlas pixel payload.
        if (rec.kind == CatalogKind::SpriteMap) {
            const Bytes smBody = UnwrapNbl1Envelope(wirePayload).Value();
            const SpriteMapView sm = SpriteMapView::Parse(smBody, rec.bodyVersion, rec.variant).Value();
            if (!sm.IsAllTransparent()) {
                const Span<const uint32_t> edges = candidate->catalog.Edges(recIdx);
                const MountedEntry* atlasEntry = edges.Size() == 1u ? findMounted(edges[0]) : nullptr;
                if (!atlasEntry || !atlasEntry->lease) {
                    candidate->ReleaseLeasesReverse();
                    populateMountDiag(diag, candidate.Get());
                    return FailDiag(diag, CatalogErrorLayer::CrossReference, ErrorCode::MissingDependency, "NSM1",
                                    "referenced NAT2 lease not mounted", rec.guid, rec.variant, recIdx, uint32_t(i));
                }
                const Bytes nat2Bytes = atlasEntry->lease.Bytes();
                auto nat2View = Nat2AtlasView::Parse(nat2Bytes, hooks.maxTextureDimension, diag);
                if (!nat2View) {
                    candidate->ReleaseLeasesReverse();
                    populateMountDiag(diag, candidate.Get());
                    return nat2View.GetError();
                }
                auto xval = sm.CrossValidateWithAtlas(nat2Bytes, nat2View.Value(), diag);
                if (!xval) {
                    candidate->ReleaseLeasesReverse();
                    populateMountDiag(diag, candidate.Get());
                    return xval;
                }
            }
        }

        // Load, Complete, Publish, Acquire through AssetManager using explicit AssetType mapping
        // and runtime FNV-1a 64-bit digest (never truncating SHA-256).
        auto typeRes = MapCatalogKindToAssetType(rec.kind);
        if (!typeRes) {
            candidate->ReleaseLeasesReverse();
            populateMountDiag(diag, candidate.Get());
            return typeRes.GetError();
        }
        const AssetType assetType = typeRes.Value();
        const AssetKey key{rec.guid, assetType, rec.variant};
        const Content content{rec.contentVersion, rec.payloadBytes, Fnv1a64(wirePayload.Data(), wirePayload.Size())};

        auto failMountStep = [&](Error err, const char* detail) noexcept -> Error {
            candidate->ReleaseLeasesReverse();
            (void)FailDiag(diag, CatalogErrorLayer::RuntimeMount, err.code, "Mount", detail, rec.guid, rec.variant,
                           recIdx, uint32_t(i), rec.payloadOffset);
            populateMountDiag(diag, candidate.Get());
            return err;
        };

        ReadLease lease;
        if (assetType == AssetType::Texture) {
            auto req = candidate->manager.Load<Texture>(key, content);
            if (!req) {
                return failMountStep(req.GetError(), "texture load failed");
            }
            const LoadTicket ticket = req.Value().subscription.ticket;
            if (req.Value().started) {
                auto comp = candidate->manager.Complete(ticket, wirePayload);
                if (!comp) {
                    (void)candidate->manager.Cancel(req.Value().subscription);
                    return failMountStep(comp.GetError(), "texture complete failed");
                }
                auto pub = candidate->manager.Publish(ticket);
                if (!pub) {
                    (void)candidate->manager.Cancel(req.Value().subscription);
                    return failMountStep(pub.GetError(), "texture publish failed");
                }
            }
            auto acq = candidate->manager.Acquire(req.Value().handle);
            if (!acq) {
                return failMountStep(acq.GetError(), "texture acquire failed");
            }
            lease = std::move(acq.Value());
        } else {
            auto req = candidate->manager.Load<Blob>(key, content);
            if (!req) {
                return failMountStep(req.GetError(), "blob load failed");
            }
            const LoadTicket ticket = req.Value().subscription.ticket;
            if (req.Value().started) {
                auto comp = candidate->manager.Complete(ticket, wirePayload);
                if (!comp) {
                    (void)candidate->manager.Cancel(req.Value().subscription);
                    return failMountStep(comp.GetError(), "blob complete failed");
                }
                auto pub = candidate->manager.Publish(ticket);
                if (!pub) {
                    (void)candidate->manager.Cancel(req.Value().subscription);
                    return failMountStep(pub.GetError(), "blob publish failed");
                }
            }
            auto acq = candidate->manager.Acquire(req.Value().handle);
            if (!acq) {
                return failMountStep(acq.GetError(), "blob acquire failed");
            }
            lease = std::move(acq.Value());
        }

        MountedEntry entry{};
        entry.recordIndex = recIdx;
        entry.guid = rec.guid;
        entry.variant = rec.variant;
        entry.kind = rec.kind;
        entry.assetType = assetType;
        entry.closureDigest = candidate->catalog.ClosureDigest(recIdx);
        entry.lease = std::move(lease);
        if (!candidate->entries.TryPushBack(std::move(entry))) {
            candidate->ReleaseLeasesReverse();
            populateMountDiag(diag, candidate.Get());
            return FailDiag(diag, CatalogErrorLayer::RuntimeMount, ErrorCode::OutOfMemory, "Mount",
                            "push mounted entry");
        }
    }

    m_candidate = std::move(candidate);
    return {};
}

Result<void> PresentationCatalogMount::CommitCandidate() noexcept {
    if (!m_candidate) {
        return Error{ErrorCode::InvalidState, "PresentationCatalogMount", "no prepared candidate"};
    }
    Unique<MountState> retired = std::move(m_active);
    m_active = std::move(m_candidate);
    if (retired) {
        retired->ReleaseLeasesReverse();
        retired = {};
    }
    return {};
}

uint64_t PresentationCatalogMount::ActiveEpoch() const noexcept {
    return m_active ? m_active->manager.Identity().mountEpoch : 0u;
}

uint64_t PresentationCatalogMount::CandidateEpoch() const noexcept {
    return m_candidate ? m_candidate->manager.Identity().mountEpoch : 0u;
}

uint32_t PresentationCatalogMount::ActiveLeaseCount() const noexcept {
    return m_active ? uint32_t(m_active->entries.Size()) : 0u;
}

uint32_t PresentationCatalogMount::CandidateLeaseCount() const noexcept {
    return m_candidate ? uint32_t(m_candidate->entries.Size()) : 0u;
}

const PresentationCatalog* PresentationCatalogMount::ActiveCatalog() const noexcept {
    return m_active ? &m_active->catalog : nullptr;
}

AssetManager* PresentationCatalogMount::ActiveManager() noexcept {
    return m_active ? &m_active->manager : nullptr;
}

const PresentationCatalogMount::MountedEntry* PresentationCatalogMount::FindActiveEntry(AssetGUID guid,
                                                                                        uint32_t variant) const noexcept {
    if (!m_active || guid == 0u) {
        return nullptr;
    }
    for (size_t i = 0u; i < m_active->entries.Size(); ++i) {
        const MountedEntry& e = m_active->entries.Data()[i];
        if (e.guid == guid && e.variant == variant) {
            return &e;
        }
    }
    return nullptr;
}

Result<ReadLease> PresentationCatalogMount::AcquireActiveLease(AssetGUID guid, uint32_t variant) const noexcept {
    const MountedEntry* entry = FindActiveEntry(guid, variant);
    if (!entry || !entry->lease) {
        return Error{ErrorCode::NotFound, "PresentationCatalogMount", "active lease not found"};
    }
    return entry->lease;
}

} // namespace nova::asset
