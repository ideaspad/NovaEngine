#include "crypto_verify.hpp"

#include <string.h>

namespace nova::pkg {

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

inline constexpr uint64_t kSha512K[80] = {
    UINT64_C(0x428a2f98d728ae22), UINT64_C(0x7137449123ef65cd), UINT64_C(0xb5c0fbcfec4d3b2f),
    UINT64_C(0xe9b5dba58189dbbc), UINT64_C(0x3956c25bf348b538), UINT64_C(0x59f111f1b605d019),
    UINT64_C(0x923f82a4af194f9b), UINT64_C(0xab1c5ed5da6d8118), UINT64_C(0xd807aa98a3030242),
    UINT64_C(0x12835b0145706fbe), UINT64_C(0x243185be4ee4b28c), UINT64_C(0x550c7dc3d5ffb4e2),
    UINT64_C(0x72be5d74f27b896f), UINT64_C(0x80deb1fe3b1696b1), UINT64_C(0x9bdc06a725c71235),
    UINT64_C(0xc19bf174cf692694), UINT64_C(0xe49b69c19ef14ad2), UINT64_C(0xefbe4786384f25e3),
    UINT64_C(0x0fc19dc68b8cd5b5), UINT64_C(0x240ca1cc77ac9c65), UINT64_C(0x2de92c6f592b0275),
    UINT64_C(0x4a7484aa6ea6e483), UINT64_C(0x5cb0a9dcbd41fbd4), UINT64_C(0x76f988da831153b5),
    UINT64_C(0x983e5152ee66dfab), UINT64_C(0xa831c66d2db43210), UINT64_C(0xb00327c898fb213f),
    UINT64_C(0xbf597fc7beef0ee4), UINT64_C(0xc6e00bf33da88fc2), UINT64_C(0xd5a79147930aa725),
    UINT64_C(0x06ca6351e003826f), UINT64_C(0x142929670a0e6e70), UINT64_C(0x27b70a8546d22ffc),
    UINT64_C(0x2e1b21385c26c926), UINT64_C(0x4d2c6dfc5ac42aed), UINT64_C(0x53380d139d95b3df),
    UINT64_C(0x650a73548baf63de), UINT64_C(0x766a0abb3c77b2a8), UINT64_C(0x81c2c92e47edaee6),
    UINT64_C(0x92722c851482353b), UINT64_C(0xa2bfe8a14cf10364), UINT64_C(0xa81a664bbc423001),
    UINT64_C(0xc24b8b70d0f89791), UINT64_C(0xc76c51a30654be30), UINT64_C(0xd192e819d6ef5218),
    UINT64_C(0xd69906245565a910), UINT64_C(0xf40e35855771202a), UINT64_C(0x106aa07032bbd1b8),
    UINT64_C(0x19a4c116b8d2d0c8), UINT64_C(0x1e376c085141ab53), UINT64_C(0x2748774cdf8eeb99),
    UINT64_C(0x34b0bcb5e19b48a8), UINT64_C(0x391c0cb3c5c95a63), UINT64_C(0x4ed8aa4ae3418acb),
    UINT64_C(0x5b9cca4f7763e373), UINT64_C(0x682e6ff3d6b2b8a3), UINT64_C(0x748f82ee5defb2fc),
    UINT64_C(0x78a5636f43172f60), UINT64_C(0x84c87814a1f0ab72), UINT64_C(0x8cc702081a6439ec),
    UINT64_C(0x90befffa23631e28), UINT64_C(0xa4506cebde82bde9), UINT64_C(0xbef9a3f7b2c67915),
    UINT64_C(0xc67178f2e372532b), UINT64_C(0xca273eceea26619c), UINT64_C(0xd186b8c721c0c207),
    UINT64_C(0xeada7dd6cde0eb1e), UINT64_C(0xf57d4f7fee6ed178), UINT64_C(0x06f067aa72176fba),
    UINT64_C(0x0a637dc5a2c898a6), UINT64_C(0x113f9804bef90dae), UINT64_C(0x1b710b35131c471b),
    UINT64_C(0x28db77f523047d84), UINT64_C(0x32caab7b40c72493), UINT64_C(0x3c9ebe0a15c9bebc),
    UINT64_C(0x431d67c49c100d4c), UINT64_C(0x4cc5d4becb3e42b6), UINT64_C(0x597f299cfc657e2a),
    UINT64_C(0x5fcb6fab3ad6faec), UINT64_C(0x6c44198c4a475817),
};

[[nodiscard]] inline uint32_t Rotr32(uint32_t v, uint32_t n) noexcept {
    return (v >> n) | (v << (32u - n));
}

[[nodiscard]] inline uint64_t Rotr64(uint64_t v, uint32_t n) noexcept {
    return (v >> n) | (v << (64u - n));
}

[[nodiscard]] inline uint32_t ReadBe32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24u) | (static_cast<uint32_t>(p[1]) << 16u) |
           (static_cast<uint32_t>(p[2]) << 8u) | static_cast<uint32_t>(p[3]);
}

[[nodiscard]] inline uint64_t ReadBe64(const uint8_t* p) noexcept {
    return (static_cast<uint64_t>(p[0]) << 56u) | (static_cast<uint64_t>(p[1]) << 48u) |
           (static_cast<uint64_t>(p[2]) << 40u) | (static_cast<uint64_t>(p[3]) << 32u) |
           (static_cast<uint64_t>(p[4]) << 24u) | (static_cast<uint64_t>(p[5]) << 16u) |
           (static_cast<uint64_t>(p[6]) << 8u) | static_cast<uint64_t>(p[7]);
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

class Sha512Hasher {
public:
    Sha512Hasher() noexcept { Reset(); }

    void Reset() noexcept {
        m_state[0] = UINT64_C(0x6a09e667f3bcc908);
        m_state[1] = UINT64_C(0xbb67ae8584caa73b);
        m_state[2] = UINT64_C(0x3c6ef372fe94f82b);
        m_state[3] = UINT64_C(0xa54ff53a5f1d36f1);
        m_state[4] = UINT64_C(0x510e527fade682d1);
        m_state[5] = UINT64_C(0x9b05688c2b3e6c1f);
        m_state[6] = UINT64_C(0x1f83d9abfb41bd6b);
        m_state[7] = UINT64_C(0x5be0cd19137e2179);
        m_lenLow = 0;
        m_lenHigh = 0;
        memset(m_buf, 0, sizeof(m_buf));
        m_bufLen = 0;
    }

    void Update(const uint8_t* data, size_t size) noexcept {
        if (data == nullptr || size == 0) {
            return;
        }
        const uint64_t addBits = static_cast<uint64_t>(size) << 3u;
        const uint64_t prevLow = m_lenLow;
        m_lenLow += addBits;
        if (m_lenLow < prevLow) {
            ++m_lenHigh;
        }
        m_lenHigh += static_cast<uint64_t>(size) >> 61u;

        size_t offset = 0;
        if (m_bufLen > 0) {
            const size_t space = 128u - m_bufLen;
            const size_t take = size < space ? size : space;
            memcpy(m_buf + m_bufLen, data, take);
            m_bufLen += take;
            offset += take;
            if (m_bufLen == 128u) {
                TransformBlock(m_buf);
                m_bufLen = 0;
            }
        }
        while (size - offset >= 128u) {
            TransformBlock(data + offset);
            offset += 128u;
        }
        if (offset < size) {
            const size_t rem = size - offset;
            memcpy(m_buf, data + offset, rem);
            m_bufLen = rem;
        }
    }

    [[nodiscard]] Digest64 Finalize() noexcept {
        if (m_bufLen >= 128u) {
            m_bufLen = 0;
        }
        m_buf[m_bufLen++] = 0x80u;
        if (m_bufLen > 112u) {
            memset(m_buf + m_bufLen, 0, 128u - m_bufLen);
            TransformBlock(m_buf);
            m_bufLen = 0;
        }
        memset(m_buf + m_bufLen, 0, 112u - m_bufLen);
        WriteBe64(m_buf + 112u, m_lenHigh);
        WriteBe64(m_buf + 120u, m_lenLow);
        TransformBlock(m_buf);

        Digest64 out{};
        for (size_t i = 0; i < 8; ++i) {
            WriteBe64(out.bytes + i * 8u, m_state[i]);
        }
        Reset();
        return out;
    }

private:
    void TransformBlock(const uint8_t block[128]) noexcept {
        uint64_t w[80]{};
        for (size_t i = 0; i < 16; ++i) {
            w[i] = ReadBe64(block + i * 8u);
        }
        for (size_t i = 16; i < 80; ++i) {
            const uint64_t s0 = Rotr64(w[i - 15], 1) ^ Rotr64(w[i - 15], 8) ^ (w[i - 15] >> 7u);
            const uint64_t s1 = Rotr64(w[i - 2], 19) ^ Rotr64(w[i - 2], 61) ^ (w[i - 2] >> 6u);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint64_t a = m_state[0];
        uint64_t b = m_state[1];
        uint64_t c = m_state[2];
        uint64_t d = m_state[3];
        uint64_t e = m_state[4];
        uint64_t f = m_state[5];
        uint64_t g = m_state[6];
        uint64_t h = m_state[7];
        for (size_t i = 0; i < 80; ++i) {
            const uint64_t s1 = Rotr64(e, 14) ^ Rotr64(e, 18) ^ Rotr64(e, 41);
            const uint64_t ch = (e & f) ^ ((~e) & g);
            const uint64_t temp1 = h + s1 + ch + kSha512K[i] + w[i];
            const uint64_t s0 = Rotr64(a, 28) ^ Rotr64(a, 34) ^ Rotr64(a, 39);
            const uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint64_t temp2 = s0 + maj;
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

    uint64_t m_state[8]{};
    uint64_t m_lenLow = 0;
    uint64_t m_lenHigh = 0;
    uint8_t m_buf[128]{};
    size_t m_bufLen = 0;
};

// ---- RFC 8032 Ed25519 verification (GF(2^255 - 19), 16 x int64 limbs) ----

using Gf = int64_t[16];

inline constexpr Gf kGf0 = {0};
inline constexpr Gf kGf1 = {1};
inline constexpr Gf kCurveD = {
    0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070,
    0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203,
};
inline constexpr Gf kCurveD2 = {
    0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0,
    0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406,
};
inline constexpr Gf kBaseX = {
    0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c,
    0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169,
};
inline constexpr Gf kBaseY = {
    0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
    0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
};
inline constexpr Gf kSqrtM1 = {
    0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43,
    0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83,
};

inline constexpr uint8_t kGroupOrderL[32] = {
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10,
};

void GfSet(Gf o, const Gf a) noexcept {
    for (int i = 0; i < 16; ++i) {
        o[i] = a[i];
    }
}

void GfCarry(Gf o) noexcept {
    for (int i = 0; i < 16; ++i) {
        o[i] += (INT64_C(1) << 16);
        const int64_t carry = o[i] >> 16;
        if (i < 15) {
            o[i + 1] += carry - 1;
        } else {
            o[0] += (carry - 1) * 38;
        }
        o[i] -= carry << 16;
    }
}

void GfSwap(Gf p, Gf q, int bit) noexcept {
    const int64_t mask = -static_cast<int64_t>(bit & 1);
    for (int i = 0; i < 16; ++i) {
        const int64_t t = mask & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

void GfPack(uint8_t out[32], const Gf n) noexcept {
    Gf t{};
    Gf m{};
    GfSet(t, n);
    GfCarry(t);
    GfCarry(t);
    GfCarry(t);
    for (int j = 0; j < 2; ++j) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; ++i) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        const int borrow = static_cast<int>((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        GfSwap(t, m, 1 - borrow);
    }
    for (int i = 0; i < 16; ++i) {
        out[2 * i] = static_cast<uint8_t>(t[i] & 0xff);
        out[2 * i + 1] = static_cast<uint8_t>((t[i] >> 8) & 0xff);
    }
}

int GfNotEqual(const Gf a, const Gf b) noexcept {
    uint8_t c[32]{};
    uint8_t d[32]{};
    GfPack(c, a);
    GfPack(d, b);
    return ConstantTimeEquals(c, d, 32) ? 0 : 1;
}

uint8_t GfParity(const Gf a) noexcept {
    uint8_t d[32]{};
    GfPack(d, a);
    return d[0] & 1u;
}

void GfUnpack(Gf o, const uint8_t n[32]) noexcept {
    for (int i = 0; i < 16; ++i) {
        o[i] = static_cast<int64_t>(n[2 * i]) + (static_cast<int64_t>(n[2 * i + 1]) << 8);
    }
    o[15] &= 0x7fff;
}

void GfAdd(Gf o, const Gf a, const Gf b) noexcept {
    for (int i = 0; i < 16; ++i) {
        o[i] = a[i] + b[i];
    }
}

void GfSub(Gf o, const Gf a, const Gf b) noexcept {
    for (int i = 0; i < 16; ++i) {
        o[i] = a[i] - b[i];
    }
}

void GfMul(Gf o, const Gf a, const Gf b) noexcept {
    int64_t t[31]{};
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) {
            t[i + j] += a[i] * b[j];
        }
    }
    for (int i = 0; i < 15; ++i) {
        t[i] += 38 * t[i + 16];
    }
    for (int i = 0; i < 16; ++i) {
        o[i] = t[i];
    }
    GfCarry(o);
    GfCarry(o);
}

void GfSq(Gf o, const Gf a) noexcept {
    GfMul(o, a, a);
}

void GfInv(Gf o, const Gf i) noexcept {
    Gf c{};
    GfSet(c, i);
    for (int a = 253; a >= 0; --a) {
        GfSq(c, c);
        if (a != 2 && a != 4) {
            GfMul(c, c, i);
        }
    }
    GfSet(o, c);
}

void GfPow2523(Gf o, const Gf i) noexcept {
    Gf c{};
    GfSet(c, i);
    for (int a = 250; a >= 0; --a) {
        GfSq(c, c);
        if (a != 1) {
            GfMul(c, c, i);
        }
    }
    GfSet(o, c);
}

void PointAdd(Gf p[4], const Gf q[4]) noexcept {
    Gf a{};
    Gf b{};
    Gf c{};
    Gf d{};
    Gf t{};
    Gf e{};
    Gf f{};
    Gf g{};
    Gf h{};

    GfSub(a, p[1], p[0]);
    GfSub(t, q[1], q[0]);
    GfMul(a, a, t);
    GfAdd(b, p[0], p[1]);
    GfAdd(t, q[0], q[1]);
    GfMul(b, b, t);
    GfMul(c, p[3], q[3]);
    GfMul(c, c, kCurveD2);
    GfMul(d, p[2], q[2]);
    GfAdd(d, d, d);
    GfSub(e, b, a);
    GfSub(f, d, c);
    GfAdd(g, d, c);
    GfAdd(h, b, a);

    GfMul(p[0], e, f);
    GfMul(p[1], h, g);
    GfMul(p[2], g, f);
    GfMul(p[3], e, h);
}

void PointSwap(Gf p[4], Gf q[4], int bit) noexcept {
    for (int i = 0; i < 4; ++i) {
        GfSwap(p[i], q[i], bit);
    }
}

void PointPack(uint8_t r[32], const Gf p[4]) noexcept {
    Gf tx{};
    Gf ty{};
    Gf zi{};
    GfInv(zi, p[2]);
    GfMul(tx, p[0], zi);
    GfMul(ty, p[1], zi);
    GfPack(r, ty);
    r[31] ^= static_cast<uint8_t>(GfParity(tx) << 7u);
}

void PointScalarMult(Gf p[4], const Gf qIn[4], const uint8_t s[32]) noexcept {
    Gf q[4]{};
    for (int i = 0; i < 4; ++i) {
        GfSet(q[i], qIn[i]);
    }
    GfSet(p[0], kGf0);
    GfSet(p[1], kGf1);
    GfSet(p[2], kGf1);
    GfSet(p[3], kGf0);
    for (int i = 255; i >= 0; --i) {
        const int bit = (s[i / 8] >> (i & 7)) & 1;
        PointSwap(p, q, bit);
        PointAdd(q, p);
        PointAdd(p, p);
        PointSwap(p, q, bit);
    }
}

void PointScalarBase(Gf p[4], const uint8_t s[32]) noexcept {
    Gf q[4]{};
    GfSet(q[0], kBaseX);
    GfSet(q[1], kBaseY);
    GfSet(q[2], kGf1);
    GfMul(q[3], kBaseX, kBaseY);
    PointScalarMult(p, q, s);
}

[[nodiscard]] bool IsCanonicalY(const uint8_t p[32]) noexcept {
    // Field prime p = 2^255 - 19 -> little-endian [0xed, 0xff, ..., 0xff, 0x7f].
    if ((p[31] & 0x7fu) != 0x7fu) {
        return true;
    }
    for (size_t i = 1; i < 31; ++i) {
        if (p[i] != 0xffu) {
            return true;
        }
    }
    return p[0] < 0xedu;
}

bool PointUnpackNeg(Gf r[4], const uint8_t p[32]) noexcept {
    if (!IsCanonicalY(p)) {
        return false;
    }
    Gf t{};
    Gf chk{};
    Gf num{};
    Gf den{};
    Gf den2{};
    Gf den4{};
    Gf den6{};

    GfSet(r[2], kGf1);
    GfUnpack(r[1], p);
    GfSq(num, r[1]);
    GfMul(den, num, kCurveD);
    GfSub(num, num, r[2]);
    GfAdd(den, r[2], den);

    GfSq(den2, den);
    GfSq(den4, den2);
    GfMul(den6, den4, den2);
    GfMul(t, den6, num);
    GfMul(t, t, den);

    GfPow2523(t, t);
    GfMul(t, t, num);
    GfMul(t, t, den);
    GfMul(t, t, den);
    GfMul(r[0], t, den);

    GfSq(chk, r[0]);
    GfMul(chk, chk, den);
    if (GfNotEqual(chk, num) != 0) {
        GfMul(r[0], r[0], kSqrtM1);
    }
    GfSq(chk, r[0]);
    GfMul(chk, chk, den);
    if (GfNotEqual(chk, num) != 0) {
        return false;
    }
    const uint8_t signBit = static_cast<uint8_t>((p[31] >> 7u) & 1u);
    if (GfNotEqual(r[0], kGf0) == 0 && signBit == 1u) {
        return false;
    }

    if (GfParity(r[0]) == signBit) {
        GfSub(r[0], kGf0, r[0]);
    }
    GfMul(r[3], r[0], r[1]);
    return true;
}

[[nodiscard]] bool IsSmallOrderPoint(const Gf pIn[4]) noexcept {
    Gf p[4]{};
    for (int i = 0; i < 4; ++i) {
        GfSet(p[i], pIn[i]);
    }
    // Multiply by cofactor 8 (three doublings). All 8 small-order torsion points map to identity (X = 0, Y = Z).
    PointAdd(p, p);
    PointAdd(p, p);
    PointAdd(p, p);
    return GfNotEqual(p[0], kGf0) == 0 && GfNotEqual(p[1], p[2]) == 0;
}

void ReduceModL(uint8_t out[32], const uint8_t hash64[64]) noexcept {
    int64_t x[64]{};
    for (int i = 0; i < 64; ++i) {
        x[i] = static_cast<int64_t>(hash64[i]);
    }
    for (int i = 63; i >= 32; --i) {
        int64_t carry = 0;
        for (int j = i - 32; j < i - 12; ++j) {
            x[j] += carry - 16 * x[i] * static_cast<int64_t>(kGroupOrderL[j - (i - 32)]);
            carry = (x[j] + 128) >> 8;
            x[j] -= carry << 8;
        }
        x[i - 12] += carry;
        x[i] = 0;
    }
    int64_t carry = 0;
    for (int j = 0; j < 32; ++j) {
        x[j] += carry - (x[31] >> 4) * static_cast<int64_t>(kGroupOrderL[j]);
        carry = x[j] >> 8;
        x[j] &= 255;
    }
    for (int j = 0; j < 32; ++j) {
        x[j] -= carry * static_cast<int64_t>(kGroupOrderL[j]);
    }
    for (int i = 0; i < 32; ++i) {
        x[i + 1] += x[i] >> 8;
        out[i] = static_cast<uint8_t>(x[i] & 255);
    }
}

[[nodiscard]] bool IsScalarCanonical(const uint8_t s[32]) noexcept {
    // Strictly less than L (little-endian comparison from MSB index 31 down to 0).
    for (int i = 31; i >= 0; --i) {
        if (s[i] < kGroupOrderL[i]) {
            return true;
        }
        if (s[i] > kGroupOrderL[i]) {
            return false;
        }
    }
    return false;
}

[[nodiscard]] int HexNibble(char ch) noexcept {
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return 10 + (ch - 'a');
    }
    if (ch >= 'A' && ch <= 'F') {
        return 10 + (ch - 'A');
    }
    return -1;
}

} // namespace

bool Digest32::Equals(const Digest32& other) const noexcept {
    return ConstantTimeEquals(bytes, other.bytes, kSha256Size);
}

bool Digest32::IsZero() const noexcept {
    const volatile uint8_t* ptr = bytes;
    uint8_t acc = 0;
    for (size_t i = 0; i < kSha256Size; ++i) {
        acc |= ptr[i];
    }
    return acc == 0;
}

bool PublicKey32::Equals(const PublicKey32& other) const noexcept {
    return ConstantTimeEquals(bytes, other.bytes, kEd25519PublicKeySize);
}

bool PublicKey32::IsZero() const noexcept {
    const volatile uint8_t* ptr = bytes;
    uint8_t acc = 0;
    for (size_t i = 0; i < kEd25519PublicKeySize; ++i) {
        acc |= ptr[i];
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
    memset(m_buffer, 0, sizeof(m_buffer));
    m_bufferLen = 0;
}

void Sha256Hasher::TransformBlock(const uint8_t block[64]) noexcept {
    uint32_t w[64]{};
    for (size_t i = 0; i < 16; ++i) {
        w[i] = ReadBe32(block + i * 4u);
    }
    for (size_t i = 16; i < 64; ++i) {
        const uint32_t s0 = Rotr32(w[i - 15], 7) ^ Rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3u);
        const uint32_t s1 = Rotr32(w[i - 2], 17) ^ Rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10u);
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
    while (size - offset >= 64u) {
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
    if (m_bufferLen >= 64u) {
        m_bufferLen = 0;
    }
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
    Reset();
    return out;
}

Digest32 ComputeSha256(Span<const uint8_t> data) noexcept {
    Sha256Hasher hasher;
    hasher.Update(data);
    return hasher.Finalize();
}

Digest64 ComputeSha512(Span<const uint8_t> data) noexcept {
    Sha512Hasher hasher;
    hasher.Update(data.Data(), data.Size());
    return hasher.Finalize();
}

void FormatDigestHex(const Digest32& digest, char outHex[65]) noexcept {
    if (outHex == nullptr) {
        return;
    }
    static constexpr char kHex[] = "0123456789abcdef";
    for (size_t i = 0; i < kSha256Size; ++i) {
        outHex[2 * i] = kHex[(digest.bytes[i] >> 4u) & 0x0fu];
        outHex[2 * i + 1] = kHex[digest.bytes[i] & 0x0fu];
    }
    outHex[64] = '\0';
}

bool ParseHexBytes(StringView hex, uint8_t* outBytes, size_t expectedByteCount) noexcept {
    if (outBytes == nullptr || expectedByteCount > (SIZE_MAX / 2u) || hex.Size() != expectedByteCount * 2u) {
        return false;
    }
    if (expectedByteCount > 0 && hex.Data() == nullptr) {
        return false;
    }
    for (size_t i = 0; i < expectedByteCount; ++i) {
        const int hi = HexNibble(hex[2 * i]);
        const int lo = HexNibble(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            memset(outBytes, 0, expectedByteCount);
            return false;
        }
        outBytes[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

bool ConstantTimeEquals(const uint8_t* lhs, const uint8_t* rhs, size_t length) noexcept {
    if (length == 0) {
        return true;
    }
    if (lhs == nullptr || rhs == nullptr) {
        return false;
    }
    const volatile uint8_t* vlhs = lhs;
    const volatile uint8_t* vrhs = rhs;
    uint8_t diff = 0;
    for (size_t i = 0; i < length; ++i) {
        diff |= static_cast<uint8_t>(vlhs[i] ^ vrhs[i]);
    }
    const volatile uint8_t finalDiff = diff;
    return finalDiff == 0;
}

namespace {

bool Sha512SinkAdapter(void* sinkCtx, const uint8_t* data, size_t size) noexcept {
    if (sinkCtx == nullptr) {
        return false;
    }
    auto* hasher = static_cast<Sha512Hasher*>(sinkCtx);
    if (size > 0 && data == nullptr) {
        return false;
    }
    hasher->Update(data, size);
    return true;
}

bool Ed25519FinishVerify(const Gf negA[4], const Signature64& signature, const Digest64& hFull) noexcept {
    uint8_t hReduced[32]{};
    ReduceModL(hReduced, hFull.bytes);

    Gf p[4]{};
    Gf sb[4]{};
    PointScalarMult(p, negA, hReduced);
    PointScalarBase(sb, signature.bytes + 32);
    PointAdd(p, sb);

    uint8_t checkR[32]{};
    PointPack(checkR, p);
    return ConstantTimeEquals(checkR, signature.bytes, 32);
}

} // namespace

bool Ed25519Verify(const PublicKey32& publicKey,
                   Span<const uint8_t> message,
                   const Signature64& signature) noexcept {
    if (!IsScalarCanonical(signature.bytes + 32) || !IsCanonicalY(signature.bytes)) {
        return false;
    }
    Gf negA[4]{};
    if (!PointUnpackNeg(negA, publicKey.bytes) || IsSmallOrderPoint(negA)) {
        return false;
    }
    Sha512Hasher hasher;
    hasher.Update(signature.bytes, 32);
    hasher.Update(publicKey.bytes, 32);
    if (!message.IsEmpty()) {
        if (message.Data() == nullptr) {
            return false;
        }
        hasher.Update(message.Data(), message.Size());
    }
    return Ed25519FinishVerify(negA, signature, hasher.Finalize());
}

bool Ed25519VerifyFed(const PublicKey32& publicKey,
                      const Signature64& signature,
                      ByteFeedFn feedFn,
                      void* userCtx) noexcept {
    if (feedFn == nullptr || !IsScalarCanonical(signature.bytes + 32) || !IsCanonicalY(signature.bytes)) {
        return false;
    }
    Gf negA[4]{};
    if (!PointUnpackNeg(negA, publicKey.bytes) || IsSmallOrderPoint(negA)) {
        return false;
    }
    Sha512Hasher hasher;
    hasher.Update(signature.bytes, 32);
    hasher.Update(publicKey.bytes, 32);
    if (!feedFn(userCtx, &Sha512SinkAdapter, &hasher)) {
        return false;
    }
    return Ed25519FinishVerify(negA, signature, hasher.Finalize());
}

void ReleaseKeyRing::Reset() noexcept {
    for (size_t i = 0; i < kMaxKeyRingKeys; ++i) {
        m_keys[i] = KeyRingEntry{};
    }
    m_keyCount = 0;
    for (size_t i = 0; i < kMaxRevokedDigests; ++i) {
        m_revokedDigests[i] = Digest32{};
    }
    m_revokedCount = 0;
}

ErrorCode ReleaseKeyRing::RegisterKey(uint32_t keyId,
                                      const PublicKey32& publicKey,
                                      uint32_t minSecurityVersion) noexcept {
    if (keyId == 0 || publicKey.IsZero()) {
        return ErrorCode::InvalidArgument;
    }
    for (size_t i = 0; i < m_keyCount; ++i) {
        if (m_keys[i].keyId == keyId) {
            return ErrorCode::DuplicateKey;
        }
    }
    if (m_keyCount >= kMaxKeyRingKeys) {
        return ErrorCode::OutOfCapacity;
    }
    KeyRingEntry& entry = m_keys[m_keyCount++];
    entry.keyId = keyId;
    entry.publicKey = publicKey;
    entry.minSecurityVersion = minSecurityVersion;
    entry.revoked = false;
    entry.active = true;
    return ErrorCode::Ok;
}

ErrorCode ReleaseKeyRing::RevokeKey(uint32_t keyId) noexcept {
    if (keyId == 0) {
        return ErrorCode::NotFound;
    }
    for (size_t i = 0; i < m_keyCount; ++i) {
        if (m_keys[i].active && m_keys[i].keyId == keyId) {
            m_keys[i].revoked = true;
            return ErrorCode::Ok;
        }
    }
    return ErrorCode::NotFound;
}

ErrorCode ReleaseKeyRing::RevokeContentDigest(const Digest32& contentDigest) noexcept {
    if (contentDigest.IsZero()) {
        return ErrorCode::InvalidArgument;
    }
    for (size_t i = 0; i < m_revokedCount; ++i) {
        if (m_revokedDigests[i].Equals(contentDigest)) {
            return ErrorCode::Ok;
        }
    }
    if (m_revokedCount >= kMaxRevokedDigests) {
        return ErrorCode::OutOfCapacity;
    }
    m_revokedDigests[m_revokedCount++] = contentDigest;
    return ErrorCode::Ok;
}

bool ReleaseKeyRing::IsKeyRevoked(uint32_t keyId) const noexcept {
    if (keyId == 0) {
        return false;
    }
    for (size_t i = 0; i < m_keyCount; ++i) {
        if (m_keys[i].active && m_keys[i].keyId == keyId) {
            return m_keys[i].revoked;
        }
    }
    return false;
}

bool ReleaseKeyRing::IsContentRevoked(const Digest32& contentDigest) const noexcept {
    if (contentDigest.IsZero()) {
        return false;
    }
    for (size_t i = 0; i < m_revokedCount; ++i) {
        if (m_revokedDigests[i].Equals(contentDigest)) {
            return true;
        }
    }
    return false;
}

const KeyRingEntry* ReleaseKeyRing::FindKey(uint32_t keyId) const noexcept {
    if (keyId == 0) {
        return nullptr;
    }
    for (size_t i = 0; i < m_keyCount; ++i) {
        if (m_keys[i].keyId == keyId && m_keys[i].active) {
            return &m_keys[i];
        }
    }
    return nullptr;
}

KeyVerifyStatus ReleaseKeyRing::VerifyDetached(uint32_t keyId,
                                               Span<const uint8_t> message,
                                               const Signature64& signature) const noexcept {
    const KeyRingEntry* entry = FindKey(keyId);
    if (entry == nullptr) {
        return KeyVerifyStatus::UnknownKey;
    }
    if (entry->revoked) {
        return KeyVerifyStatus::KeyRevoked;
    }
    return Ed25519Verify(entry->publicKey, message, signature) ? KeyVerifyStatus::Ok
                                                               : KeyVerifyStatus::InvalidSignature;
}

KeyVerifyStatus ReleaseKeyRing::VerifyDetachedFed(uint32_t keyId,
                                                  const Signature64& signature,
                                                  ByteFeedFn feedFn,
                                                  void* userCtx,
                                                  uint32_t* outMinSecurityVersion) const noexcept {
    if (outMinSecurityVersion != nullptr) {
        *outMinSecurityVersion = 0u;
    }
    const KeyRingEntry* entry = FindKey(keyId);
    if (entry == nullptr) {
        return KeyVerifyStatus::UnknownKey;
    }
    if (entry->revoked) {
        return KeyVerifyStatus::KeyRevoked;
    }
    if (!Ed25519VerifyFed(entry->publicKey, signature, feedFn, userCtx)) {
        return KeyVerifyStatus::InvalidSignature;
    }
    if (outMinSecurityVersion != nullptr) {
        *outMinSecurityVersion = entry->minSecurityVersion;
    }
    return KeyVerifyStatus::Ok;
}

} // namespace nova::pkg
