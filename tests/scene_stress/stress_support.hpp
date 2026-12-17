#pragma once

#include <foundation.hpp>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <time.h>

namespace nova::stress {

// High-resolution monotonic clock in nanoseconds using POSIX/WASI CLOCK_MONOTONIC
// without pulling STL or platform GUI headers.
[[nodiscard]] inline uint64_t NowNanoseconds() noexcept {
    struct timespec ts{};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return static_cast<uint64_t>(ts.tv_sec) * UINT64_C(1000000000) + static_cast<uint64_t>(ts.tv_nsec);
}

struct Sha256Digest {
    uint8_t bytes[32]{};

    bool operator==(const Sha256Digest&) const noexcept = default;

    void ToHex(char out[65]) const noexcept {
        static constexpr char kHex[] = "0123456789abcdef";
        for (size_t i = 0; i < 32; ++i) {
            out[i * 2] = kHex[(bytes[i] >> 4) & 0x0Fu];
            out[i * 2 + 1] = kHex[bytes[i] & 0x0Fu];
        }
        out[64] = '\0';
    }
};

// Pure RFC 6234 SHA-256 incremental hasher (zero STL, zero heap allocation).
class Sha256 {
public:
    Sha256() noexcept { Reset(); }

    void Reset() noexcept {
        m_state[0] = 0x6a09e667u;
        m_state[1] = 0xbb67ae85u;
        m_state[2] = 0x3c6ef372u;
        m_state[3] = 0xa54ff53au;
        m_state[4] = 0x510e527fu;
        m_state[5] = 0x9b05688cu;
        m_state[6] = 0x1f83d9abu;
        m_state[7] = 0x5be0cd19u;
        m_totalBytes = 0;
        m_bufferSize = 0;
    }

    void Update(const uint8_t* data, size_t size) noexcept {
        if (data == nullptr || size == 0) {
            return;
        }
        m_totalBytes += static_cast<uint64_t>(size);
        size_t offset = 0;
        if (m_bufferSize > 0) {
            const size_t space = 64 - m_bufferSize;
            const size_t take = size < space ? size : space;
            memcpy(m_buffer + m_bufferSize, data, take);
            m_bufferSize += take;
            offset += take;
            if (m_bufferSize == 64) {
                Compress(m_buffer);
                m_bufferSize = 0;
            }
        }
        while (offset + 64 <= size) {
            Compress(data + offset);
            offset += 64;
        }
        const size_t remain = size - offset;
        if (remain > 0) {
            memcpy(m_buffer, data + offset, remain);
            m_bufferSize = remain;
        }
    }

    void Update(Span<const uint8_t> bytes) noexcept { Update(bytes.Data(), bytes.Size()); }

    [[nodiscard]] Sha256Digest Finalize() noexcept {
        uint8_t pad[64]{};
        const uint64_t bitLen = m_totalBytes * UINT64_C(8);
        m_buffer[m_bufferSize++] = 0x80u;
        if (m_bufferSize > 56) {
            memset(m_buffer + m_bufferSize, 0, 64 - m_bufferSize);
            Compress(m_buffer);
            m_bufferSize = 0;
        }
        memset(m_buffer + m_bufferSize, 0, 56 - m_bufferSize);
        for (int i = 0; i < 8; ++i) {
            m_buffer[56 + i] = static_cast<uint8_t>((bitLen >> ((7 - i) * 8)) & 0xFFu);
        }
        Compress(m_buffer);
        Sha256Digest out;
        for (size_t i = 0; i < 8; ++i) {
            out.bytes[i * 4 + 0] = static_cast<uint8_t>((m_state[i] >> 24) & 0xFFu);
            out.bytes[i * 4 + 1] = static_cast<uint8_t>((m_state[i] >> 16) & 0xFFu);
            out.bytes[i * 4 + 2] = static_cast<uint8_t>((m_state[i] >> 8) & 0xFFu);
            out.bytes[i * 4 + 3] = static_cast<uint8_t>(m_state[i] & 0xFFu);
        }
        (void)pad;
        return out;
    }

    [[nodiscard]] static Sha256Digest Hash(Span<const uint8_t> bytes) noexcept {
        Sha256 ctx;
        ctx.Update(bytes);
        return ctx.Finalize();
    }

private:
    static constexpr uint32_t RotR(uint32_t x, uint32_t n) noexcept { return (x >> n) | (x << (32u - n)); }

    void Compress(const uint8_t block[64]) noexcept {
        static constexpr uint32_t kRound[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
        };
        uint32_t w[64]{};
        for (size_t i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(block[i * 4 + 0]) << 24) |
                   (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(block[i * 4 + 2]) << 8) | static_cast<uint32_t>(block[i * 4 + 3]);
        }
        for (size_t i = 16; i < 64; ++i) {
            const uint32_t s0 = RotR(w[i - 15], 7) ^ RotR(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = RotR(w[i - 2], 17) ^ RotR(w[i - 2], 19) ^ (w[i - 2] >> 10);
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
            const uint32_t s1 = RotR(e, 6) ^ RotR(e, 11) ^ RotR(e, 25);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = h + s1 + ch + kRound[i] + w[i];
            const uint32_t s0 = RotR(a, 2) ^ RotR(a, 13) ^ RotR(a, 22);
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

    uint32_t m_state[8]{};
    uint64_t m_totalBytes = 0;
    uint8_t m_buffer[64]{};
    size_t m_bufferSize = 0;
};

struct LatencyStats {
    uint64_t count = 0;
    uint64_t totalNs = 0;
    uint64_t minNs = 0;
    uint64_t p50Ns = 0;
    uint64_t p95Ns = 0;
    uint64_t p99Ns = 0;
    uint64_t maxNs = 0;
    double meanUs = 0.0;
    double p50Us = 0.0;
    double p95Us = 0.0;
    double p99Us = 0.0;
    double opsPerSec = 0.0;
};

inline void HeapSortU64(Span<uint64_t> values) noexcept {
    const size_t n = values.Size();
    if (n < 2) {
        return;
    }
    auto siftDown = [&values](size_t start, size_t end) noexcept {
        size_t root = start;
        while (root * 2 + 1 <= end) {
            const size_t child = root * 2 + 1;
            size_t swapIdx = root;
            if (values[swapIdx] < values[child]) {
                swapIdx = child;
            }
            if (child + 1 <= end && values[swapIdx] < values[child + 1]) {
                swapIdx = child + 1;
            }
            if (swapIdx == root) {
                return;
            }
            const uint64_t tmp = values[root];
            values[root] = values[swapIdx];
            values[swapIdx] = tmp;
            root = swapIdx;
        }
    };
    for (size_t i = n / 2; i > 0; --i) {
        siftDown(i - 1, n - 1);
    }
    for (size_t end = n - 1; end > 0; --end) {
        const uint64_t tmp = values[end];
        values[end] = values[0];
        values[0] = tmp;
        siftDown(0, end - 1);
    }
}

[[nodiscard]] inline LatencyStats ComputeLatencyStats(Span<uint64_t> samplesNs) noexcept {
    LatencyStats out;
    const size_t n = samplesNs.Size();
    if (n == 0) {
        return out;
    }
    uint64_t sum = 0;
    for (size_t i = 0; i < n; ++i) {
        sum += samplesNs[i];
    }
    HeapSortU64(samplesNs);
    const size_t i50 = (n * 50) / 100 >= n ? n - 1 : (n * 50) / 100;
    const size_t i95 = (n * 95) / 100 >= n ? n - 1 : (n * 95) / 100;
    const size_t i99 = (n * 99) / 100 >= n ? n - 1 : (n * 99) / 100;
    out.count = static_cast<uint64_t>(n);
    out.totalNs = sum;
    out.minNs = samplesNs[0];
    out.p50Ns = samplesNs[i50];
    out.p95Ns = samplesNs[i95];
    out.p99Ns = samplesNs[i99];
    out.maxNs = samplesNs[n - 1];
    out.meanUs = (static_cast<double>(sum) / static_cast<double>(n)) / 1000.0;
    out.p50Us = static_cast<double>(out.p50Ns) / 1000.0;
    out.p95Us = static_cast<double>(out.p95Ns) / 1000.0;
    out.p99Us = static_cast<double>(out.p99Ns) / 1000.0;
    const double totalSec = static_cast<double>(sum) / 1e9;
    out.opsPerSec = totalSec > 0.0 ? static_cast<double>(n) / totalSec : 0.0;
    return out;
}

} // namespace nova::stress
