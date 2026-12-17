#include "shader/shader_digest.hpp"

#include <string.h>

namespace nova::shader {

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

[[nodiscard]] inline uint32_t Rotr32(uint32_t value, uint32_t bits) noexcept {
    return (value >> bits) | (value << (32u - bits));
}

[[nodiscard]] inline uint32_t ReadBe32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24u) | (static_cast<uint32_t>(p[1]) << 16u) |
           (static_cast<uint32_t>(p[2]) << 8u) | static_cast<uint32_t>(p[3]);
}

inline void WriteBe32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>((v >> 24u) & 0xffu);
    p[1] = static_cast<uint8_t>((v >> 16u) & 0xffu);
    p[2] = static_cast<uint8_t>((v >> 8u) & 0xffu);
    p[3] = static_cast<uint8_t>(v & 0xffu);
}

inline void WriteBe64(uint8_t* p, uint64_t v) noexcept {
    p[0] = static_cast<uint8_t>((v >> 56u) & 0xffu);
    p[1] = static_cast<uint8_t>((v >> 48u) & 0xffu);
    p[2] = static_cast<uint8_t>((v >> 40u) & 0xffu);
    p[3] = static_cast<uint8_t>((v >> 32u) & 0xffu);
    p[4] = static_cast<uint8_t>((v >> 24u) & 0xffu);
    p[5] = static_cast<uint8_t>((v >> 16u) & 0xffu);
    p[6] = static_cast<uint8_t>((v >> 8u) & 0xffu);
    p[7] = static_cast<uint8_t>(v & 0xffu);
}

[[nodiscard]] inline int HexNibble(char c) noexcept {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

} // namespace

bool Digest32::Equals(const Digest32& other) const noexcept {
    uint8_t diff = 0;
    for (size_t i = 0; i < kSha256Size; ++i) {
        diff |= static_cast<uint8_t>(bytes[i] ^ other.bytes[i]);
    }
    return diff == 0;
}

bool Digest32::IsZero() const noexcept {
    uint8_t acc = 0;
    for (size_t i = 0; i < kSha256Size; ++i) {
        acc |= bytes[i];
    }
    return acc == 0;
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
    m_bitCount = 0;
    m_bufferLen = 0;
    memset(m_buffer, 0, sizeof(m_buffer));
}

void Sha256Hasher::TransformBlock(const uint8_t block[64]) noexcept {
    uint32_t w[64]{};
    for (size_t i = 0; i < 16; ++i) {
        w[i] = ReadBe32(block + i * 4u);
    }
    for (size_t i = 16; i < 64; ++i) {
        const uint32_t s0 = Rotr32(w[i - 15], 7) ^ Rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = Rotr32(w[i - 2], 17) ^ Rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = m_state[0];
    uint32_t b = m_state[1];
    uint32_t c = m_state[2];
    uint32_t d = m_state[3];
    uint32_t e = m_state[4];
    uint32_t f = m_state[5];
    uint32_t g = m_state[6];
    uint32_t h = m_state[7];

    for (size_t i = 0; i < 64; ++i) {
        const uint32_t s1 = Rotr32(e, 6) ^ Rotr32(e, 11) ^ Rotr32(e, 25);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t temp1 = h + s1 + ch + kSha256K[i] + w[i];
        const uint32_t s0 = Rotr32(a, 2) ^ Rotr32(a, 13) ^ Rotr32(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t temp2 = s0 + maj;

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
    if (data == nullptr || size == 0) {
        return;
    }
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    m_bitCount += static_cast<uint64_t>(size) * 8u;

    size_t offset = 0;
    if (m_bufferLen > 0) {
        const size_t space = 64u - m_bufferLen;
        const size_t take = size < space ? size : space;
        memcpy(m_buffer + m_bufferLen, bytes, take);
        m_bufferLen += take;
        offset += take;
        if (m_bufferLen == 64u) {
            TransformBlock(m_buffer);
            m_bufferLen = 0;
        }
    }
    while (offset + 64u <= size) {
        TransformBlock(bytes + offset);
        offset += 64u;
    }
    if (offset < size) {
        const size_t rem = size - offset;
        memcpy(m_buffer, bytes + offset, rem);
        m_bufferLen = rem;
    }
}

Digest32 Sha256Hasher::Finalize() noexcept {
    m_buffer[m_bufferLen++] = 0x80u;
    if (m_bufferLen > 56u) {
        memset(m_buffer + m_bufferLen, 0, 64u - m_bufferLen);
        TransformBlock(m_buffer);
        m_bufferLen = 0;
    }
    memset(m_buffer + m_bufferLen, 0, 56u - m_bufferLen);
    WriteBe64(m_buffer + 56u, m_bitCount);
    TransformBlock(m_buffer);

    Digest32 out{};
    for (size_t i = 0; i < 8; ++i) {
        WriteBe32(out.bytes + i * 4u, m_state[i]);
    }
    return out;
}

Digest32 ComputeSha256(Span<const uint8_t> data) noexcept {
    Sha256Hasher hasher;
    hasher.Update(data);
    return hasher.Finalize();
}

Digest32 ComputeSha256(const void* data, size_t size) noexcept {
    Sha256Hasher hasher;
    hasher.Update(data, size);
    return hasher.Finalize();
}

void FormatDigestHex(const Digest32& digest, char outHex[65]) noexcept {
    static constexpr char kHex[] = "0123456789abcdef";
    for (size_t i = 0; i < kSha256Size; ++i) {
        outHex[i * 2u] = kHex[(digest.bytes[i] >> 4u) & 0x0fu];
        outHex[i * 2u + 1u] = kHex[digest.bytes[i] & 0x0fu];
    }
    outHex[64] = '\0';
}

bool ParseDigestHex(StringView hex, Digest32& outDigest) noexcept {
    if (hex.Size() != 64u) {
        return false;
    }
    Digest32 parsed{};
    for (size_t i = 0; i < kSha256Size; ++i) {
        const int hi = HexNibble(hex.Data()[i * 2u]);
        const int lo = HexNibble(hex.Data()[i * 2u + 1u]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        parsed.bytes[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    outDigest = parsed;
    return true;
}

} // namespace nova::shader
