#pragma once

// P01 Presentation Common Protocol - Wire Primitives, Checked Math & Hashing.
//
// Standalone C++20 header: zero STL containers/strings/algorithms (ADR-0012),
// zero dependencies on Scene, Asset, Runtime2D, or RHI.

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <type_traits>

namespace nova::presentation::contract {

// ============================================================================
// Checked Arithmetic & Byte-Range Bounds (CPP_STYLE §4 / script-bridge §2)
// ============================================================================

enum class RangeCheckStatus : uint8_t {
    Ok = 0u,
    InvalidOffset = 1u,
    OutOfCapacity = 2u,
    InvalidStride = 3u,
    SizeOverflow = 4u,
};

[[nodiscard]] constexpr bool CheckedAddU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b > UINT64_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] constexpr bool CheckedMulU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (a != 0u && b > UINT64_MAX / a) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] constexpr bool CheckedAddU32(uint32_t a, uint32_t b, uint32_t& out) noexcept {
    if (b > UINT32_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] constexpr RangeCheckStatus CheckByteRange(size_t capacity, size_t offset, size_t count) noexcept {
    if (offset > capacity) {
        return RangeCheckStatus::InvalidOffset;
    }
    if (count > capacity - offset) {
        return RangeCheckStatus::OutOfCapacity;
    }
    return RangeCheckStatus::Ok;
}

[[nodiscard]] constexpr RangeCheckStatus CheckStridedRange(size_t capacity,
                                                           size_t offset,
                                                           size_t count,
                                                           size_t stride) noexcept {
    if (stride == 0u) {
        return RangeCheckStatus::InvalidStride;
    }
    if (offset > capacity) {
        return RangeCheckStatus::InvalidOffset;
    }
    const size_t remaining = capacity - offset;
    if (count > remaining / stride) {
        return RangeCheckStatus::OutOfCapacity;
    }
    return RangeCheckStatus::Ok;
}

[[nodiscard]] constexpr RangeCheckStatus CheckIndexSpan(uint32_t tableCount,
                                                        uint32_t startIndex,
                                                        uint32_t itemCount) noexcept {
    if (startIndex > tableCount) {
        return RangeCheckStatus::InvalidOffset;
    }
    if (itemCount > tableCount - startIndex) {
        return RangeCheckStatus::OutOfCapacity;
    }
    return RangeCheckStatus::Ok;
}

static_assert(CheckByteRange(8u, 2u, 6u) == RangeCheckStatus::Ok);
static_assert(CheckByteRange(8u, 8u, 0u) == RangeCheckStatus::Ok);
static_assert(CheckByteRange(8u, 9u, 0u) == RangeCheckStatus::InvalidOffset);
static_assert(CheckByteRange(8u, 7u, 2u) == RangeCheckStatus::OutOfCapacity);
static_assert(CheckByteRange(8u, 1u, SIZE_MAX) == RangeCheckStatus::OutOfCapacity);
static_assert(CheckStridedRange(32u, 8u, 3u, 8u) == RangeCheckStatus::Ok);
static_assert(CheckStridedRange(32u, 8u, 4u, 8u) == RangeCheckStatus::OutOfCapacity);
static_assert(CheckStridedRange(32u, 8u, 1u, 0u) == RangeCheckStatus::InvalidStride);

// ============================================================================
// Float Validation & Canonicalization (Finite IEEE-754, -0.0 -> +0.0)
// ============================================================================

[[nodiscard]] inline bool IsFiniteF32(float v) noexcept {
    return isfinite(v) != 0;
}

[[nodiscard]] inline bool IsFiniteF64(double v) noexcept {
    return isfinite(v) != 0;
}

[[nodiscard]] inline float CanonicalizeF32(float v) noexcept {
    return v == 0.0f ? 0.0f : v;
}

[[nodiscard]] inline double CanonicalizeF64(double v) noexcept {
    return v == 0.0 ? 0.0 : v;
}

[[nodiscard]] inline uint32_t F32ToBits(float v) noexcept {
    uint32_t bits = 0u;
    memcpy(&bits, &v, sizeof(bits));
    return bits;
}

[[nodiscard]] inline float BitsToF32(uint32_t bits) noexcept {
    float v = 0.0f;
    memcpy(&v, &bits, sizeof(v));
    return v;
}

[[nodiscard]] inline uint64_t F64ToBits(double v) noexcept {
    uint64_t bits = 0u;
    memcpy(&bits, &v, sizeof(bits));
    return bits;
}

[[nodiscard]] inline double BitsToF64(uint64_t bits) noexcept {
    double v = 0.0;
    memcpy(&v, &bits, sizeof(v));
    return v;
}

// ============================================================================
// Explicit Little-Endian Wire Readers & Writers (Zero Unaligned UB / Padding)
// ============================================================================

[[nodiscard]] constexpr uint16_t ReadLe16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8u));
}

[[nodiscard]] constexpr uint32_t ReadLe32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8u) | (static_cast<uint32_t>(p[2]) << 16u) |
           (static_cast<uint32_t>(p[3]) << 24u);
}

[[nodiscard]] constexpr int32_t ReadLeI32(const uint8_t* p) noexcept {
    return static_cast<int32_t>(ReadLe32(p));
}

[[nodiscard]] constexpr uint64_t ReadLe64(const uint8_t* p) noexcept {
    return static_cast<uint64_t>(ReadLe32(p)) | (static_cast<uint64_t>(ReadLe32(p + 4u)) << 32u);
}

[[nodiscard]] constexpr int64_t ReadLeI64(const uint8_t* p) noexcept {
    return static_cast<int64_t>(ReadLe64(p));
}

[[nodiscard]] inline float ReadLeF32(const uint8_t* p) noexcept {
    return BitsToF32(ReadLe32(p));
}

[[nodiscard]] inline double ReadLeF64(const uint8_t* p) noexcept {
    return BitsToF64(ReadLe64(p));
}

constexpr void WriteLe16(uint8_t* p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
}

constexpr void WriteLe32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
}

constexpr void WriteLeI32(uint8_t* p, int32_t v) noexcept {
    WriteLe32(p, static_cast<uint32_t>(v));
}

constexpr void WriteLe64(uint8_t* p, uint64_t v) noexcept {
    WriteLe32(p, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    WriteLe32(p + 4u, static_cast<uint32_t>(v >> 32u));
}

constexpr void WriteLeI64(uint8_t* p, int64_t v) noexcept {
    WriteLe64(p, static_cast<uint64_t>(v));
}

inline void WriteLeF32(uint8_t* p, float v) noexcept {
    WriteLe32(p, F32ToBits(CanonicalizeF32(v)));
}

inline void WriteLeF64(uint8_t* p, double v) noexcept {
    WriteLe64(p, F64ToBits(CanonicalizeF64(v)));
}

[[nodiscard]] constexpr uint32_t MakeFourCC(char c0, char c1, char c2, char c3) noexcept {
    return static_cast<uint32_t>(static_cast<uint8_t>(c0)) | (static_cast<uint32_t>(static_cast<uint8_t>(c1)) << 8u) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c2)) << 16u) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c3)) << 24u);
}

// ============================================================================
// Deterministic Mixing & Hashing (Mix64 v1 matches foundation/hash/hash.hpp)
// ============================================================================

inline constexpr uint64_t kFnvOffsetBasis64 = UINT64_C(14695981039346656037);
inline constexpr uint64_t kFnvPrime64 = UINT64_C(1099511628211);

[[nodiscard]] constexpr uint64_t Mix64(uint64_t value) noexcept {
    value ^= value >> 30u;
    value *= UINT64_C(0xBF58476D1CE4E5B9);
    value ^= value >> 27u;
    value *= UINT64_C(0x94D049BB133111EB);
    value ^= value >> 31u;
    return value;
}

[[nodiscard]] inline uint64_t Fnv1a64(const void* data, size_t size) noexcept {
    uint64_t hash = kFnvOffsetBasis64;
    if (data == nullptr || size == 0u) {
        return hash;
    }
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0u; i < size; ++i) {
        hash ^= static_cast<uint64_t>(bytes[i]);
        hash *= kFnvPrime64;
    }
    return hash;
}

// ============================================================================
// SHA-256 Digest & Zero-Allocation Streaming Hasher
// ============================================================================

inline constexpr size_t kSha256Bytes = 32u;
inline constexpr size_t kSha256HexChars = 64u;

struct Sha256Digest {
    uint8_t bytes[kSha256Bytes]{};

    [[nodiscard]] constexpr bool IsZero() const noexcept {
        for (size_t i = 0u; i < kSha256Bytes; ++i) {
            if (bytes[i] != 0u) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] constexpr bool operator==(const Sha256Digest& other) const noexcept {
        for (size_t i = 0u; i < kSha256Bytes; ++i) {
            if (bytes[i] != other.bytes[i]) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] constexpr bool operator!=(const Sha256Digest& other) const noexcept { return !(*this == other); }
};

static_assert(sizeof(Sha256Digest) == 32u);
static_assert(alignof(Sha256Digest) == 1u);
static_assert(std::is_trivially_copyable_v<Sha256Digest>);
static_assert(std::is_standard_layout_v<Sha256Digest>);

[[nodiscard]] constexpr int HexNibbleLower(char c) noexcept {
    if (c >= '0' && c <= '9') {
        return static_cast<int>(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + static_cast<int>(c - 'a');
    }
    return -1;
}

[[nodiscard]] constexpr bool ParseSha256Hex(const char* hex, size_t len, Sha256Digest& out) noexcept {
    if (hex == nullptr || len != kSha256HexChars) {
        return false;
    }
    Sha256Digest tmp{};
    for (size_t i = 0u; i < kSha256Bytes; ++i) {
        const int hi = HexNibbleLower(hex[i * 2u]);
        const int lo = HexNibbleLower(hex[i * 2u + 1u]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        tmp.bytes[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    out = tmp;
    return true;
}

constexpr void FormatSha256Hex(const Sha256Digest& digest, char outBuf[kSha256HexChars + 1u]) noexcept {
    constexpr char kHex[17] = "0123456789abcdef";
    for (size_t i = 0u; i < kSha256Bytes; ++i) {
        outBuf[i * 2u] = kHex[(digest.bytes[i] >> 4u) & 0xFu];
        outBuf[i * 2u + 1u] = kHex[digest.bytes[i] & 0xFu];
    }
    outBuf[kSha256HexChars] = '\0';
}

class Sha256Hasher {
public:
    Sha256Hasher() noexcept { Reset(); }

    void Reset() noexcept {
        m_state[0] = 0x6a09e667u;
        m_state[1] = 0xbb67ae85u;
        m_state[2] = 0x3c6ef372u;
        m_state[3] = 0xa54ff53au;
        m_state[4] = 0x510e527fu;
        m_state[5] = 0x9b05688cu;
        m_state[6] = 0x1f83d9abu;
        m_state[7] = 0x5be0cd19u;
        m_totalBytes = 0u;
        m_bufLen = 0u;
    }

    void Update(const void* data, size_t size) noexcept {
        if (data == nullptr || size == 0u) {
            return;
        }
        const uint8_t* p = static_cast<const uint8_t*>(data);
        m_totalBytes += static_cast<uint64_t>(size);

        if (m_bufLen > 0u) {
            const size_t take = (64u - m_bufLen < size) ? (64u - m_bufLen) : size;
            memcpy(m_buf + m_bufLen, p, take);
            m_bufLen += take;
            p += take;
            size -= take;
            if (m_bufLen == 64u) {
                Transform(m_buf);
                m_bufLen = 0u;
            }
        }
        while (size >= 64u) {
            Transform(p);
            p += 64u;
            size -= 64u;
        }
        if (size > 0u) {
            memcpy(m_buf, p, size);
            m_bufLen = size;
        }
    }

    void UpdateU32Le(uint32_t v) noexcept {
        uint8_t tmp[4]{};
        WriteLe32(tmp, v);
        Update(tmp, 4u);
    }

    void UpdateU64Le(uint64_t v) noexcept {
        uint8_t tmp[8]{};
        WriteLe64(tmp, v);
        Update(tmp, 8u);
    }

    [[nodiscard]] Sha256Digest Finish() noexcept {
        const uint64_t totalBits = m_totalBytes * 8u;
        uint8_t pad = 0x80u;
        Update(&pad, 1u);
        uint8_t zero = 0u;
        while (m_bufLen != 56u) {
            Update(&zero, 1u);
        }
        uint8_t lenBe[8]{};
        for (size_t i = 0u; i < 8u; ++i) {
            lenBe[i] = static_cast<uint8_t>((totalBits >> (56u - i * 8u)) & 0xFFu);
        }
        Update(lenBe, 8u);

        Sha256Digest out{};
        for (size_t i = 0u; i < 8u; ++i) {
            out.bytes[i * 4u + 0u] = static_cast<uint8_t>((m_state[i] >> 24u) & 0xFFu);
            out.bytes[i * 4u + 1u] = static_cast<uint8_t>((m_state[i] >> 16u) & 0xFFu);
            out.bytes[i * 4u + 2u] = static_cast<uint8_t>((m_state[i] >> 8u) & 0xFFu);
            out.bytes[i * 4u + 3u] = static_cast<uint8_t>(m_state[i] & 0xFFu);
        }
        return out;
    }

private:
    static constexpr uint32_t Rotr32(uint32_t x, uint32_t n) noexcept { return (x >> n) | (x << (32u - n)); }

    void Transform(const uint8_t block[64]) noexcept {
        static constexpr uint32_t kRound[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
        uint32_t w[64]{};
        for (size_t i = 0u; i < 16u; ++i) {
            w[i] = (static_cast<uint32_t>(block[i * 4u + 0u]) << 24u) |
                   (static_cast<uint32_t>(block[i * 4u + 1u]) << 16u) |
                   (static_cast<uint32_t>(block[i * 4u + 2u]) << 8u) | static_cast<uint32_t>(block[i * 4u + 3u]);
        }
        for (size_t i = 16u; i < 64u; ++i) {
            const uint32_t s0 = Rotr32(w[i - 15u], 7u) ^ Rotr32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3u);
            const uint32_t s1 = Rotr32(w[i - 2u], 17u) ^ Rotr32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10u);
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
        for (size_t i = 0u; i < 64u; ++i) {
            const uint32_t s1 = Rotr32(e, 6u) ^ Rotr32(e, 11u) ^ Rotr32(e, 25u);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t t1 = h + s1 + ch + kRound[i] + w[i];
            const uint32_t s0 = Rotr32(a, 2u) ^ Rotr32(a, 13u) ^ Rotr32(a, 22u);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = s0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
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

    uint32_t m_state[8]{};
    uint8_t m_buf[64]{};
    uint64_t m_totalBytes = 0u;
    size_t m_bufLen = 0u;
};

[[nodiscard]] inline Sha256Digest Sha256Compute(const void* data, size_t size) noexcept {
    Sha256Hasher h;
    h.Update(data, size);
    return h.Finish();
}

// ============================================================================
// UTF-8 Validation (Zero Allocation, Rejects Overlongs / Surrogates / >0x10FFFF)
// ============================================================================

[[nodiscard]] constexpr bool IsValidUtf8(const uint8_t* data, size_t size) noexcept {
    if (data == nullptr) {
        return size == 0u;
    }
    size_t i = 0u;
    while (i < size) {
        const uint8_t b0 = data[i];
        if (b0 <= 0x7Fu) {
            ++i;
        } else if (b0 >= 0xC2u && b0 <= 0xDFu) {
            if (i + 1u >= size || (data[i + 1u] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 2u;
        } else if (b0 >= 0xE0u && b0 <= 0xEFu) {
            if (i + 2u >= size) {
                return false;
            }
            const uint8_t b1 = data[i + 1u];
            const uint8_t b2 = data[i + 2u];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) {
                return false;
            }
            if (b0 == 0xE0u && b1 < 0xA0u) {
                return false;
            }
            if (b0 == 0xEDu && b1 >= 0xA0u) {
                return false; // Surrogates U+D800..U+DFFF
            }
            i += 3u;
        } else if (b0 >= 0xF0u && b0 <= 0xF4u) {
            if (i + 3u >= size) {
                return false;
            }
            const uint8_t b1 = data[i + 1u];
            const uint8_t b2 = data[i + 2u];
            const uint8_t b3 = data[i + 3u];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) {
                return false;
            }
            if (b0 == 0xF0u && b1 < 0x90u) {
                return false;
            }
            if (b0 == 0xF4u && b1 >= 0x90u) {
                return false; // > U+10FFFF
            }
            i += 4u;
        } else {
            return false;
        }
    }
    return true;
}

} // namespace nova::presentation::contract
