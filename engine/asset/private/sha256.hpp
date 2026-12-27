#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace nova::asset::integrity {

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

inline uint32_t RotR32(uint32_t x, unsigned n) noexcept {
    return (x >> n) | (x << (32u - n));
}

// All four fields borrow the caller's storage. Reset before the first update and after each finalized digest.
struct StateView {
    uint32_t (&state)[8];
    uint8_t (&buffer)[64];
    uint64_t& totalBytes;
    uint32_t& bufferLen;

    void Reset() noexcept {
        state[0] = 0x6a09e667u;
        state[1] = 0xbb67ae85u;
        state[2] = 0x3c6ef372u;
        state[3] = 0xa54ff53au;
        state[4] = 0x510e527fu;
        state[5] = 0x9b05688cu;
        state[6] = 0x1f83d9abu;
        state[7] = 0x5be0cd19u;
        totalBytes = 0u;
        bufferLen = 0u;
    }

    void CompressBlock(const uint8_t block[64]) noexcept {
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
        uint32_t a = state[0];
        uint32_t b = state[1];
        uint32_t c = state[2];
        uint32_t d = state[3];
        uint32_t e = state[4];
        uint32_t f = state[5];
        uint32_t g = state[6];
        uint32_t h = state[7];
        for (unsigned i = 0u; i < 64u; ++i) {
            const uint32_t sum1 = RotR32(e, 6u) ^ RotR32(e, 11u) ^ RotR32(e, 25u);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = h + sum1 + ch + kSha256K[i] + w[i];
            const uint32_t sum0 = RotR32(a, 2u) ^ RotR32(a, 13u) ^ RotR32(a, 22u);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t temp2 = sum0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        state[0] += a;
        state[1] += b;
        state[2] += c;
        state[3] += d;
        state[4] += e;
        state[5] += f;
        state[6] += g;
        state[7] += h;
    }

    void Update(const void* data, size_t size) noexcept {
        if (!data || size == 0u) {
            return;
        }
        const uint8_t* p = static_cast<const uint8_t*>(data);
        totalBytes += uint64_t(size);
        if (bufferLen > 0u) {
            const size_t take = (64u - bufferLen) < size ? size_t(64u - bufferLen) : size;
            memcpy(buffer + bufferLen, p, take);
            bufferLen += uint32_t(take);
            p += take;
            size -= take;
            if (bufferLen == 64u) {
                CompressBlock(buffer);
                bufferLen = 0u;
            }
        }
        while (size >= 64u) {
            CompressBlock(p);
            p += 64u;
            size -= 64u;
        }
        if (size > 0u) {
            memcpy(buffer, p, size);
            bufferLen = uint32_t(size);
        }
    }

    void Finalize(uint8_t (&out)[32]) noexcept {
        const uint64_t bitLen = totalBytes * 8ull;
        buffer[bufferLen++] = 0x80u;
        if (bufferLen > 56u) {
            memset(buffer + bufferLen, 0, size_t(64u - bufferLen));
            CompressBlock(buffer);
            bufferLen = 0u;
        }
        memset(buffer + bufferLen, 0, size_t(56u - bufferLen));
        for (unsigned i = 0u; i < 8u; ++i) {
            buffer[56u + i] = uint8_t((bitLen >> (56u - 8u * i)) & 0xFFu);
        }
        CompressBlock(buffer);
        for (unsigned i = 0u; i < 8u; ++i) {
            out[i * 4u + 0u] = uint8_t((state[i] >> 24u) & 0xFFu);
            out[i * 4u + 1u] = uint8_t((state[i] >> 16u) & 0xFFu);
            out[i * 4u + 2u] = uint8_t((state[i] >> 8u) & 0xFFu);
            out[i * 4u + 3u] = uint8_t(state[i] & 0xFFu);
        }
    }
};

} // namespace nova::asset::integrity
