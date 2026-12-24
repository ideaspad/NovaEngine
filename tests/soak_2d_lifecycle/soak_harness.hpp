#pragma once

#include <asset.hpp>
#include <backends/null/null_device.hpp>
#include <camera2d.hpp>
#include <diagnostics.hpp>
#include <foundation.hpp>
#include <hydration.hpp>
#include <input.hpp>
#include <kernel.hpp>
#include <localization.hpp>
#include <snapshot/snapshot.hpp>
#include <sync/tracker.hpp>
#include <tick/timeline.hpp>
#include <vfx.hpp>
#include <world/world.hpp>

#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

namespace nova::soak {

// ============================================================================
// Verification Counters, Overflow-Safe Arithmetic & Strict Assertions
// ============================================================================

inline uint64_t gCheckCount = 0;

[[noreturn]] inline void FailHard(const char* expr, int line) noexcept {
    fprintf(stderr, "SOAK_FAIL line=%d expr=%s\n", line, expr != nullptr ? expr : "<null>");
    fflush(stderr);
    exit(1);
}

[[nodiscard]] constexpr bool CheckedAddU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b > UINT64_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] inline uint64_t CheckedAddU64OrFail(uint64_t a, uint64_t b, const char* expr, int line) noexcept {
    uint64_t sum = 0u;
    if (!CheckedAddU64(a, b, sum)) {
        FailHard(expr, line);
    }
    return sum;
}

inline void IncrementCheckCount(int line) noexcept {
    if (gCheckCount == UINT64_MAX) {
        FailHard("gCheckCount overflow", line);
    }
    ++gCheckCount;
}

inline void CheckCond(bool ok, const char* expr, int line) noexcept {
    IncrementCheckCount(line);
    if (!ok) {
        FailHard(expr, line);
    }
}

template <class T>
inline void CheckResultOk(const Result<T>& res, const char* expr, int line) noexcept {
    IncrementCheckCount(line);
    if (!res) {
        const Error e = res.GetError();
        const int tagLen = e.sourceTag.Size() > static_cast<size_t>(INT_MAX) ? INT_MAX
                                                                             : static_cast<int>(e.sourceTag.Size());
        const int msgLen =
            e.message.Size() > static_cast<size_t>(INT_MAX) ? INT_MAX : static_cast<int>(e.message.Size());
        fprintf(stderr, "SOAK_FAIL line=%d expr=%s code=%u tag=%.*s msg=%.*s pos=%u\n", line,
                expr != nullptr ? expr : "<null>", static_cast<unsigned>(e.code), tagLen,
                e.sourceTag.Data() ? e.sourceTag.Data() : "", msgLen, e.message.Data() ? e.message.Data() : "",
                e.position);
        fflush(stderr);
        exit(1);
    }
}

template <class T>
inline T TakeResult(Result<T>&& res, const char* expr, int line) noexcept {
    CheckResultOk(res, expr, line);
    return std::move(res.Value());
}

#define SOAK_CHECK(expr)                                                  \
    do {                                                                  \
        ::nova::soak::CheckCond(static_cast<bool>(expr), #expr, __LINE__); \
    } while (0)
#define SOAK_OK(expr)                                            \
    do {                                                         \
        ::nova::soak::CheckResultOk((expr), #expr, __LINE__);    \
    } while (0)
#define SOAK_TAKE(expr) ::nova::soak::TakeResult((expr), #expr, __LINE__)

// ============================================================================
// Deterministic Zero-STL SHA-256 Stream (Bit-Exact Across x64 and wasm32)
// ============================================================================

class Sha256Stream {
public:
    static constexpr uint32_t kCanonicalQuietNaN32 = UINT32_C(0x7FC00000);
    static constexpr uint64_t kCanonicalQuietNaN64 = UINT64_C(0x7FF8000000000000);
    static constexpr uint64_t kMaxHashBytes = UINT64_MAX / UINT64_C(8);

    Sha256Stream() noexcept { Reset(); }

    void Reset() noexcept {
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
    }

    void UpdateBytes(const uint8_t* data, size_t len) noexcept {
        if (len == 0) {
            return;
        }
        if (data == nullptr) {
            FailHard("Sha256Stream::UpdateBytes null data with non-zero len", __LINE__);
        }
        const uint64_t lenU64 = static_cast<uint64_t>(len);
        if (lenU64 > kMaxHashBytes) {
            FailHard("Sha256Stream::UpdateBytes len bit-count overflow", __LINE__);
        }
        m_bitCount = CheckedAddU64OrFail(m_bitCount, lenU64 * UINT64_C(8), "Sha256Stream bit-count overflow", __LINE__);
        size_t offset = 0;
        if (m_bufferLen > 0) {
            const size_t need = 64u - m_bufferLen;
            const size_t take = len < need ? len : need;
            memcpy(m_buffer + m_bufferLen, data, take);
            m_bufferLen += take;
            offset += take;
            if (m_bufferLen == 64u) {
                Transform(m_buffer);
                m_bufferLen = 0;
            }
        }
        while (offset + 64u <= len) {
            Transform(data + offset);
            offset += 64u;
        }
        if (offset < len) {
            m_bufferLen = len - offset;
            memcpy(m_buffer, data + offset, m_bufferLen);
        }
    }

    void UpdateU8(uint8_t v) noexcept { UpdateBytes(&v, 1); }

    void UpdateU32(uint32_t v) noexcept {
        uint8_t b[4]{
            static_cast<uint8_t>(v & 0xFFu),
            static_cast<uint8_t>((v >> 8u) & 0xFFu),
            static_cast<uint8_t>((v >> 16u) & 0xFFu),
            static_cast<uint8_t>((v >> 24u) & 0xFFu),
        };
        UpdateBytes(b, sizeof(b));
    }

    void UpdateI32(int32_t v) noexcept { UpdateU32(static_cast<uint32_t>(v)); }

    void UpdateU64(uint64_t v) noexcept {
        uint8_t b[8]{};
        for (unsigned i = 0; i < 8u; ++i) {
            b[i] = static_cast<uint8_t>((v >> (8u * i)) & 0xFFu);
        }
        UpdateBytes(b, sizeof(b));
    }

    void UpdateFloatBits(float v) noexcept {
        uint32_t bits = 0;
        memcpy(&bits, &v, sizeof(bits));
        if ((bits & UINT32_C(0x7FFFFFFF)) == 0u) {
            bits = 0u;
        } else if ((bits & UINT32_C(0x7F800000)) == UINT32_C(0x7F800000) && (bits & UINT32_C(0x007FFFFF)) != 0u) {
            bits = kCanonicalQuietNaN32;
        }
        UpdateU32(bits);
    }

    void UpdateDoubleBits(double v) noexcept {
        uint64_t bits = 0;
        memcpy(&bits, &v, sizeof(bits));
        if ((bits & UINT64_C(0x7FFFFFFFFFFFFFFF)) == 0u) {
            bits = 0u;
        } else if ((bits & UINT64_C(0x7FF0000000000000)) == UINT64_C(0x7FF0000000000000) &&
                   (bits & UINT64_C(0x000FFFFFFFFFFFFF)) != 0u) {
            bits = kCanonicalQuietNaN64;
        }
        UpdateU64(bits);
    }

    void UpdateString(StringView sv) noexcept {
        if (sv.Size() > static_cast<size_t>(UINT32_MAX)) {
            FailHard("Sha256Stream::UpdateString length exceeds uint32_t", __LINE__);
        }
        if (sv.Size() > 0u && sv.Data() == nullptr) {
            FailHard("Sha256Stream::UpdateString null data with non-zero size", __LINE__);
        }
        UpdateU32(static_cast<uint32_t>(sv.Size()));
        if (sv.Size() > 0u) {
            UpdateBytes(reinterpret_cast<const uint8_t*>(sv.Data()), sv.Size());
        }
    }

    [[nodiscard]] uint64_t BitCount() const noexcept { return m_bitCount; }

    void FinalHex(char outHex[65]) const noexcept {
        if (outHex == nullptr) {
            FailHard("Sha256Stream::FinalHex null output buffer", __LINE__);
        }
        VerifySelfTestOnce();
        FinalHexUnchecked(outHex);
    }

    [[nodiscard]] static bool VerifySelfTest() noexcept {
        auto checkVec = [](const char* msg, const char* expectedHex) noexcept -> bool {
            Sha256Stream s;
            const size_t len = strlen(msg);
            if (len > 0u) {
                s.UpdateBytes(reinterpret_cast<const uint8_t*>(msg), len);
            }
            char hex[65]{};
            s.FinalHexUnchecked(hex);
            return strcmp(hex, expectedHex) == 0;
        };
        return checkVec("", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") &&
               checkVec("abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") &&
               checkVec("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
                        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    }

private:
    static void VerifySelfTestOnce() noexcept {
        static bool verified = false;
        if (!verified) {
            if (!VerifySelfTest()) {
                FailHard("Sha256Stream RFC 6234 self-test failed", __LINE__);
            }
            verified = true;
        }
    }

    void FinalHexUnchecked(char outHex[65]) const noexcept {
        Sha256Stream copy = *this;
        const uint64_t totalBits = copy.m_bitCount;
        copy.m_buffer[copy.m_bufferLen++] = 0x80u;
        if (copy.m_bufferLen > 56u) {
            memset(copy.m_buffer + copy.m_bufferLen, 0, 64u - copy.m_bufferLen);
            copy.Transform(copy.m_buffer);
            copy.m_bufferLen = 0u;
        }
        memset(copy.m_buffer + copy.m_bufferLen, 0, 56u - copy.m_bufferLen);
        for (unsigned i = 0; i < 8u; ++i) {
            copy.m_buffer[56u + i] = static_cast<uint8_t>((totalBits >> (56u - 8u * i)) & 0xFFu);
        }
        copy.Transform(copy.m_buffer);
        static constexpr char kHex[] = "0123456789abcdef";
        for (unsigned i = 0; i < 8u; ++i) {
            const uint32_t word = copy.m_state[i];
            for (unsigned j = 0; j < 8u; ++j) {
                outHex[i * 8u + j] = kHex[(word >> (28u - 4u * j)) & 0xFu];
            }
        }
        outHex[64] = '\0';
    }

    static constexpr uint32_t RotR(uint32_t x, uint32_t n) noexcept {
        const uint32_t shift = n & 31u;
        return (shift == 0u) ? x : ((x >> shift) | (x << (32u - shift)));
    }

    void Transform(const uint8_t block[64]) noexcept {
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
        for (unsigned i = 0; i < 16u; ++i) {
            w[i] = (static_cast<uint32_t>(block[i * 4u]) << 24u) | (static_cast<uint32_t>(block[i * 4u + 1u]) << 16u) |
                   (static_cast<uint32_t>(block[i * 4u + 2u]) << 8u) | static_cast<uint32_t>(block[i * 4u + 3u]);
        }
        for (unsigned i = 16u; i < 64u; ++i) {
            const uint32_t s0 = RotR(w[i - 15u], 7u) ^ RotR(w[i - 15u], 18u) ^ (w[i - 15u] >> 3u);
            const uint32_t s1 = RotR(w[i - 2u], 17u) ^ RotR(w[i - 2u], 19u) ^ (w[i - 2u] >> 10u);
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
        for (unsigned i = 0; i < 64u; ++i) {
            const uint32_t s1 = RotR(e, 6u) ^ RotR(e, 11u) ^ RotR(e, 25u);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t t1 = h + s1 + ch + kRound[i] + w[i];
            const uint32_t s0 = RotR(a, 2u) ^ RotR(a, 13u) ^ RotR(a, 22u);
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
    uint8_t m_buffer[64]{};
    uint64_t m_bitCount = 0;
    size_t m_bufferLen = 0;
};

// ============================================================================
// Multi-Domain MemoryAccounting Ledger
// ============================================================================

enum class SoakDomain : uint32_t {
    Scene = 0,
    Asset = 1,
    Vfx = 2,
    Localization = 3,
    Input = 4,
    Rhi = 5,
    Count = 6,
};

struct DomainSnapshot {
    uint64_t activeBytes[static_cast<size_t>(SoakDomain::Count)]{};
    uint64_t activeBlocks[static_cast<size_t>(SoakDomain::Count)]{};
    uint64_t globalActiveBytes = 0;
    uint64_t globalReservedBytes = 0;
    uint64_t globalPendingBytes = 0;
    uint64_t globalPeakBytes = 0;
    uint64_t totalActiveBlocks = 0;
};

class SoakMemoryLedger {
public:
    static constexpr size_t kDomainCount = static_cast<size_t>(SoakDomain::Count);

    SoakMemoryLedger() noexcept
        : m_root(m_accounting.CreateDomain("Runtime")),
          m_ids{
              m_accounting.CreateDomain("Scene", m_root),
              m_accounting.CreateDomain("Asset", m_root),
              m_accounting.CreateDomain("Vfx", m_root),
              m_accounting.CreateDomain("Localization", m_root),
              m_accounting.CreateDomain("Input", m_root),
              m_accounting.CreateDomain("Rhi", m_root),
          },
          m_scene(m_accounting, m_ids[0]),
          m_asset(m_accounting, m_ids[1]),
          m_vfx(m_accounting, m_ids[2]),
          m_loc(m_accounting, m_ids[3]),
          m_input(m_accounting, m_ids[4]),
          m_rhi(m_accounting, m_ids[5]) {
        SOAK_CHECK(m_root != kInvalidMemoryDomain);
        for (size_t i = 0; i < kDomainCount; ++i) {
            SOAK_CHECK(m_ids[i] != kInvalidMemoryDomain);
            const SoakDomain d = static_cast<SoakDomain>(i);
            SOAK_CHECK(Allocator(d).InstanceId() != 0u);
        }
    }

    SoakMemoryLedger(const SoakMemoryLedger&) = delete;
    SoakMemoryLedger& operator=(const SoakMemoryLedger&) = delete;

    [[nodiscard]] MemoryAccounting& Accounting() noexcept { return m_accounting; }
    [[nodiscard]] const MemoryAccounting& Accounting() const noexcept { return m_accounting; }

    [[nodiscard]] DomainBoundAllocator& Allocator(SoakDomain d) noexcept {
        switch (d) {
            case SoakDomain::Scene: return m_scene;
            case SoakDomain::Asset: return m_asset;
            case SoakDomain::Vfx: return m_vfx;
            case SoakDomain::Localization: return m_loc;
            case SoakDomain::Input: return m_input;
            case SoakDomain::Rhi: return m_rhi;
            case SoakDomain::Count: break;
        }
        FailHard("SoakMemoryLedger::Allocator invalid SoakDomain", __LINE__);
    }

    [[nodiscard]] const DomainBoundAllocator& Allocator(SoakDomain d) const noexcept {
        switch (d) {
            case SoakDomain::Scene: return m_scene;
            case SoakDomain::Asset: return m_asset;
            case SoakDomain::Vfx: return m_vfx;
            case SoakDomain::Localization: return m_loc;
            case SoakDomain::Input: return m_input;
            case SoakDomain::Rhi: return m_rhi;
            case SoakDomain::Count: break;
        }
        FailHard("SoakMemoryLedger::Allocator invalid SoakDomain", __LINE__);
    }

    [[nodiscard]] AllocatorContext Context(SoakDomain d) noexcept { return Allocator(d).Context(); }

    [[nodiscard]] MemoryDomainId DomainId(SoakDomain d) const noexcept {
        const size_t idx = static_cast<size_t>(d);
        if (idx >= kDomainCount) {
            FailHard("SoakMemoryLedger::DomainId out of range", __LINE__);
        }
        return m_ids[idx];
    }

    [[nodiscard]] DomainSnapshot Capture() const noexcept {
        DomainSnapshot snap{};
        uint64_t sumActiveBytes = 0u;
        uint64_t sumRequestedBytes = 0u;
        uint64_t sumReservedBytes = 0u;
        uint64_t sumPendingBytes = 0u;
        for (size_t i = 0; i < kDomainCount; ++i) {
            const SoakDomain d = static_cast<SoakDomain>(i);
            const DomainBoundAllocator& alloc = Allocator(d);
            const MemoryDomainStats st = m_accounting.Stats(m_ids[i]);
            SOAK_CHECK(alloc.CrossDomainFreeCount() == 0u);
            SOAK_CHECK(alloc.InvalidFreeCount() == 0u);
            SOAK_CHECK(alloc.ActiveReservedBytes() == st.activeBytes);
            SOAK_CHECK(alloc.ActiveRequestedBytes() == st.requestedBytes);
            SOAK_CHECK(alloc.PendingFreeBytes() == st.pendingFreeBytes);
            const uint64_t domainExpectedReserved =
                CheckedAddU64OrFail(st.activeBytes, st.pendingFreeBytes, "domain reserved sum overflow", __LINE__);
            SOAK_CHECK(st.reservedBytes == domainExpectedReserved);
            SOAK_CHECK(st.allocationCount >= st.releaseCount);

            snap.activeBytes[i] = st.activeBytes;
            snap.activeBlocks[i] = alloc.ActiveBlocks();
            snap.totalActiveBlocks =
                CheckedAddU64OrFail(snap.totalActiveBlocks, snap.activeBlocks[i], "totalActiveBlocks overflow", __LINE__);
            sumActiveBytes = CheckedAddU64OrFail(sumActiveBytes, st.activeBytes, "sumActiveBytes overflow", __LINE__);
            sumRequestedBytes =
                CheckedAddU64OrFail(sumRequestedBytes, st.requestedBytes, "sumRequestedBytes overflow", __LINE__);
            sumReservedBytes =
                CheckedAddU64OrFail(sumReservedBytes, st.reservedBytes, "sumReservedBytes overflow", __LINE__);
            sumPendingBytes =
                CheckedAddU64OrFail(sumPendingBytes, st.pendingFreeBytes, "sumPendingBytes overflow", __LINE__);
        }
        const MemoryGlobalStats g = m_accounting.Global();
        const MemoryDomainStats root = m_accounting.Stats(m_root);
        SOAK_CHECK(sumActiveBytes == g.activeBytes && sumActiveBytes == root.activeBytes);
        SOAK_CHECK(sumRequestedBytes == g.requestedBytes && sumRequestedBytes == root.requestedBytes);
        SOAK_CHECK(sumReservedBytes == g.reservedBytes && sumReservedBytes == root.reservedBytes);
        SOAK_CHECK(sumPendingBytes == g.pendingFreeBytes && sumPendingBytes == root.pendingFreeBytes);
        const uint64_t globalExpectedReserved =
            CheckedAddU64OrFail(g.activeBytes, g.pendingFreeBytes, "global reserved sum overflow", __LINE__);
        SOAK_CHECK(g.reservedBytes == globalExpectedReserved);

        snap.globalActiveBytes = g.activeBytes;
        snap.globalReservedBytes = g.reservedBytes;
        snap.globalPendingBytes = g.pendingFreeBytes;
        snap.globalPeakBytes = g.peakActiveBytes;
        return snap;
    }

    void AssertAllClean() const noexcept {
        for (size_t i = 0; i < kDomainCount; ++i) {
            const SoakDomain d = static_cast<SoakDomain>(i);
            const DomainBoundAllocator& alloc = Allocator(d);
            SOAK_CHECK(alloc.IsClean());
            SOAK_CHECK(alloc.ActiveBlocks() == 0u);
            SOAK_CHECK(alloc.PendingFreeBlocks() == 0u);
            SOAK_CHECK(alloc.ActiveRequestedBytes() == 0u);
            SOAK_CHECK(alloc.ActiveReservedBytes() == 0u);
            SOAK_CHECK(alloc.PendingFreeBytes() == 0u);
            SOAK_CHECK(alloc.TotalAllocations() == alloc.TotalDeallocations());
            SOAK_CHECK(alloc.CrossDomainFreeCount() == 0u);
            SOAK_CHECK(alloc.InvalidFreeCount() == 0u);
            SOAK_CHECK(alloc.Failures() == 0u);
            const MemoryDomainStats st = m_accounting.Stats(m_ids[i]);
            SOAK_CHECK(st.activeBytes == 0u);
            SOAK_CHECK(st.requestedBytes == 0u);
            SOAK_CHECK(st.reservedBytes == 0u);
            SOAK_CHECK(st.pendingFreeBytes == 0u);
            SOAK_CHECK(st.allocationCount == st.releaseCount);
            SOAK_CHECK(st.failureCount == 0u);
        }
        const MemoryGlobalStats g = m_accounting.Global();
        SOAK_CHECK(g.activeBytes == 0u);
        SOAK_CHECK(g.requestedBytes == 0u);
        SOAK_CHECK(g.reservedBytes == 0u);
        SOAK_CHECK(g.pendingFreeBytes == 0u);
        SOAK_CHECK(g.failureCount == 0u);
        const MemoryDomainStats root = m_accounting.Stats(m_root);
        SOAK_CHECK(root.activeBytes == 0u);
        SOAK_CHECK(root.requestedBytes == 0u);
        SOAK_CHECK(root.reservedBytes == 0u);
        SOAK_CHECK(root.pendingFreeBytes == 0u);
        SOAK_CHECK(root.allocationCount == root.releaseCount);
        SOAK_CHECK(root.failureCount == 0u);
    }

    void AssertPerRoundDomainsClean() const noexcept { AssertAllClean(); }

private:
    MemoryAccounting m_accounting{};
    MemoryDomainId m_root = kInvalidMemoryDomain;
    MemoryDomainId m_ids[kDomainCount]{};
    DomainBoundAllocator m_scene;
    DomainBoundAllocator m_asset;
    DomainBoundAllocator m_vfx;
    DomainBoundAllocator m_loc;
    DomainBoundAllocator m_input;
    DomainBoundAllocator m_rhi;
};

// ============================================================================
// Shared Asset / VFX / Localization Fixtures
// ============================================================================

inline constexpr uint8_t kTexturePixelsV1[] = {
    'N', 'R', 'G', '1', 2, 0, 2, 0,
    10, 20, 30, 255, 40, 50, 60, 255, 70, 80, 90, 255, 100, 110, 120, 255,
};

inline constexpr uint8_t kTexturePixelsV2[] = {
    'N', 'R', 'G', '1', 2, 0, 2, 0,
    15, 25, 35, 255, 45, 55, 65, 255, 75, 85, 95, 255, 105, 115, 125, 255,
};

inline constexpr uint8_t kBlobBytesA[] = {'N', 'B', 'L', '1', 0x41, 0x01, 0x02, 0x03};
inline constexpr uint8_t kBlobBytesB[] = {'N', 'B', 'L', '1', 0x42, 0x04, 0x05, 0x06};
inline constexpr uint8_t kScriptBytes[] = {'N', 'S', 'R', '1', 0x01};
inline constexpr uint8_t kSceneBytes[] = {'N', 'S', 'C', '1', 0x01};

template <size_t N>
inline Span<const uint8_t> ByteSpan(const uint8_t (&arr)[N]) noexcept {
    return Span<const uint8_t>(arr, N);
}

inline asset::Content MakeAssetContent(asset::AssetVersion version, Span<const uint8_t> bytes) noexcept {
    SOAK_CHECK(bytes.Size() <= static_cast<size_t>(UINT32_MAX));
    SOAK_CHECK(bytes.Size() == 0u || bytes.Data() != nullptr);
    return asset::Content{version, static_cast<uint32_t>(bytes.Size()), Fnv1a64(bytes.Data(), bytes.Size())};
}

inline constexpr const char* kManifestSceneA = R"json({
"bundleFormatVersion":1,"engineAbiMajor":1,"engineAbiMinorMin":0,
"scriptMode":"source","requiredFeatures":["scene"],"gameId":"soak.scene_a","logicalResolution":[640,360],"fixedTickHz":60,
"entryScript":"res://main.das","initialScene":"res://scene_a.json",
"assets":[
{"guid":"0x02","type":"Scene","path":"res://scene_a.json","dependencies":["0x01","0x03"]},
{"guid":"0x01","type":"Script","path":"res://main.das","dependencies":["0x04"]},
{"guid":"0x03","type":"Texture","path":"res://hero_tex","dependencies":["0x04"],"width":2,"height":2},
{"guid":"0x04","type":"Blob","path":"res://config_a"},
{"guid":"0x05","type":"Blob","path":"res://preload_a","preload":true}
]})json";

inline constexpr const char* kManifestSceneB = R"json({
"bundleFormatVersion":1,"engineAbiMajor":1,"engineAbiMinorMin":0,
"scriptMode":"source","requiredFeatures":["scene"],"gameId":"soak.scene_b","logicalResolution":[640,360],"fixedTickHz":60,
"entryScript":"res://main.das","initialScene":"res://scene_b.json",
"assets":[
{"guid":"0x02","type":"Scene","path":"res://scene_b.json","dependencies":["0x01","0x03"]},
{"guid":"0x01","type":"Script","path":"res://main.das","dependencies":["0x04"]},
{"guid":"0x03","type":"Texture","path":"res://hero_tex","dependencies":["0x04"],"width":2,"height":2},
{"guid":"0x04","type":"Blob","path":"res://config_b"},
{"guid":"0x05","type":"Blob","path":"res://preload_b","preload":true}
]})json";

inline constexpr const char* kEnUsCsv =
    "key,text,args,note\n"
    "hud.status,\"Tick {tick} Score {score}\",tick:number;score:number,en hud\n"
    "hud.paused,\"Paused\",,pause banner\n"
    "hud.scene,\"Scene {name}\",name:string,scene label\n";

inline constexpr const char* kZhCnCsv =
    "key,text,args,note\n"
    "hud.status,\"\xE5\xB8\xA7 {tick} \xE5\x88\x86\xE6\x95\xB0 {score}\",tick:number;score:number,zh hud\n"
    "hud.paused,\"\xE5\xB7\xB2\xE6\x9A\x82\xE5\x81\x9C\",,pause banner\n"
    "hud.scene,\"\xE5\x9C\xBA\xE6\x99\xAF {name}\",name:string,scene label\n";

inline constexpr const char* kInvalidDupCsv =
    "key,text,args,note\n"
    "hud.status,\"Bad1\",,\n"
    "hud.status,\"Bad2\",,\n";

// Deterministic VFX output collector (zero heap allocation, pure read-only extraction).
class SoakVfxCollector final : public vfx::IEffectOutput {
public:
    explicit SoakVfxCollector(vfx::OutputType type) noexcept : m_type(type) {}

    [[nodiscard]] vfx::OutputType Type() const noexcept override { return m_type; }

    [[nodiscard]] Result<void> ExtractCPU(const vfx::ParticleBufferSoA& particles,
                                          const vfx::EffectInstanceState& inst,
                                          vfx::RenderExtractionContext& ctx) noexcept override {
        SOAK_CHECK(particles.aliveCount <= particles.capacity);
        if (ctx.worldKey != 0u) {
            SOAK_CHECK(inst.worldKey == ctx.worldKey);
        }
        m_extractCalls = CheckedAddU64OrFail(m_extractCalls, 1u, "SoakVfxCollector extractCalls overflow", __LINE__);
        m_totalParticlesSeen = CheckedAddU64OrFail(m_totalParticlesSeen, static_cast<uint64_t>(particles.aliveCount),
                                                   "SoakVfxCollector totalParticlesSeen overflow", __LINE__);
        m_digest = Mix64(m_digest ^ inst.instanceId ^ Mix64(particles.ComputeFingerprint(inst.simulationTick)));
        if (inst.ribbonTrail != nullptr) {
            m_totalRibbonPointsSeen =
                CheckedAddU64OrFail(m_totalRibbonPointsSeen, static_cast<uint64_t>(inst.ribbonTrail->points.Size()),
                                    "SoakVfxCollector totalRibbonPointsSeen overflow", __LINE__);
            m_digest = Mix64(m_digest ^ inst.ribbonTrail->ComputeFingerprint(inst.simulationTick));
        }
        return Result<void>::Success();
    }

    [[nodiscard]] uint64_t ExtractCalls() const noexcept { return m_extractCalls; }
    [[nodiscard]] uint64_t TotalParticlesSeen() const noexcept { return m_totalParticlesSeen; }
    [[nodiscard]] uint64_t TotalRibbonPointsSeen() const noexcept { return m_totalRibbonPointsSeen; }
    [[nodiscard]] uint64_t Digest() const noexcept { return m_digest; }

private:
    vfx::OutputType m_type = vfx::OutputType::CanvasQuad;
    uint64_t m_extractCalls = 0;
    uint64_t m_totalParticlesSeen = 0;
    uint64_t m_totalRibbonPointsSeen = 0;
    uint64_t m_digest = UINT64_C(0x564658534F414B31);
};

// Transactional locale consumer verifying Prepare/Commit/Rollback consistency.
class SoakLocaleConsumer final : public i18n::ILocaleConsumer {
public:
    [[nodiscard]] Result<void> PrepareLocale(const i18n::LocaleSnapshot& candidate,
                                             const i18n::LocaleSnapshot& current) override {
        (void)current;
        if (m_rejectNext) {
            m_rejectNext = false;
            m_hasStaged = false;
            return Result<void>::Failure(Error{ErrorCode::InvalidState, "SoakLocaleConsumer", "injected_reject"});
        }
        m_stagedGeneration = candidate.generation;
        m_hasStaged = true;
        return Result<void>::Success();
    }

    void CommitLocale(const i18n::LocaleSnapshot& candidate) noexcept override {
        SOAK_CHECK(m_hasStaged && m_stagedGeneration == candidate.generation);
        m_appliedGeneration = candidate.generation;
        m_stagedGeneration = candidate.generation;
        m_hasStaged = false;
        m_commitCount = CheckedAddU64OrFail(m_commitCount, 1u, "SoakLocaleConsumer commitCount overflow", __LINE__);
    }

    void RollbackLocale(const i18n::LocaleSnapshot& previous) noexcept override {
        m_stagedGeneration = previous.generation;
        m_hasStaged = false;
        m_rollbackCount =
            CheckedAddU64OrFail(m_rollbackCount, 1u, "SoakLocaleConsumer rollbackCount overflow", __LINE__);
    }

    [[nodiscard]] uint64_t AppliedGeneration() const noexcept override { return m_appliedGeneration; }
    [[nodiscard]] uint64_t CommitCount() const noexcept { return m_commitCount; }
    [[nodiscard]] uint64_t RollbackCount() const noexcept { return m_rollbackCount; }
    void RejectNextPrepare() noexcept { m_rejectNext = true; }

private:
    uint64_t m_appliedGeneration = 0;
    uint64_t m_stagedGeneration = 0;
    uint64_t m_commitCount = 0;
    uint64_t m_rollbackCount = 0;
    bool m_hasStaged = false;
    bool m_rejectNext = false;
};

inline vfx::CompiledEmitter BuildSoakEmitter(uint64_t emitterId, uint64_t seed, bool enableRibbon) noexcept {
    vfx::EmitterDesc desc{};
    desc.emitterId = emitterId;
    desc.simulation.maxParticles = 96u;
    desc.simulation.localSpace = false;
    desc.simulation.simMode = vfx::SimMode::CpuOnly;
    desc.simulation.dimensionMode = 2u;
    desc.simulation.seed = seed;
    desc.simulation.streamId = emitterId | 1u;

    desc.spawnRate = 48.0f;
    desc.burstCount = 1u;
    desc.bursts[0] = vfx::BurstEntry{0.25f, 8u, 4u, 0.50f};

    desc.lifetimeMin = 0.25f;
    desc.lifetimeMax = 0.65f;
    desc.initShape.kind = vfx::InitShapeKind::Circle;
    desc.initShape.radius = 6.0f;
    desc.velocityMin = vfx::Vec3{-40.0f, -60.0f, 0.0f};
    desc.velocityMax = vfx::Vec3{40.0f, -15.0f, 0.0f};
    desc.radialSpeedMin = 5.0f;
    desc.radialSpeedMax = 18.0f;
    desc.initialSizeMin = Vec2{4.0f, 4.0f};
    desc.initialSizeMax = Vec2{10.0f, 10.0f};
    desc.initialColorRGBA = 0xFFCC88FFu;
    desc.angularVelocity = 1.5f;
    desc.gravity = vfx::Vec3{0.0f, 95.0f, 0.0f};
    desc.drag = 0.35f;

    desc.sizeOverLife.keyCount = 2u;
    desc.sizeOverLife.keys[0] = vfx::SizeKey{0.0f, Vec2{1.0f, 1.0f}};
    desc.sizeOverLife.keys[1] = vfx::SizeKey{1.0f, Vec2{0.2f, 0.2f}};

    desc.colorOverLife.keyCount = 2u;
    desc.colorOverLife.keys[0] = vfx::ColorKey{0.0f, 0xFFCC88FFu};
    desc.colorOverLife.keys[1] = vfx::ColorKey{1.0f, 0x2244AA00u};

    desc.ribbon.enabled = enableRibbon;
    desc.ribbon.maxPoints = 24u;
    desc.ribbon.pointLifetime = 0.4f;
    desc.ribbon.minVertexDistance = 1.0f;
    desc.ribbon.widthStart = 6.0f;
    desc.ribbon.widthEnd = 1.0f;

    desc.outputCount = enableRibbon ? 2u : 1u;
    desc.outputs[0].type = vfx::OutputType::CanvasQuad;
    if (enableRibbon) {
        desc.outputs[1].type = vfx::OutputType::CanvasTrail;
    }
    return SOAK_TAKE(vfx::CompileEmitter(desc));
}

inline void SetupSoakLocalization(i18n::LocalizationServer& loc) noexcept {
    SOAK_OK(loc.AddLocaleNode("en-US"));
    SOAK_OK(loc.AddLocaleNode("zh-CN"));
    SOAK_OK(loc.AddFallbackEdge("zh-CN", "en-US"));
    SOAK_OK(loc.BuildFallbackGraph());
    SOAK_OK(loc.LoadStringTable("en-US", kEnUsCsv, i18n::StringTableFormat::Csv));
    SOAK_OK(loc.LoadStringTable("zh-CN", kZhCnCsv, i18n::StringTableFormat::Csv));
    SOAK_OK(loc.SetActiveLocale("en-US"));
}

inline input::ActionMap BuildSoakActionMap(AllocatorContext alloc) noexcept {
    const input::ActionDef actions[2] = {
        {101u, input::ActionValueType::Button, input::AggregateMode::MaxMagnitude, 4u},
        {102u, input::ActionValueType::Button, input::AggregateMode::MaxMagnitude, 2u},
    };
    const input::InputBinding bindings[2] = {
        {1001u, 101u, input::DeviceKind::Keyboard, 32u, 0u, 0u, 0u, input::kNoSlot, {}},
        {1002u, 102u, input::DeviceKind::Keyboard, 69u, 0u, 0u, 0u, input::kNoSlot, {}},
    };
    input::ActionMap map;
    SOAK_OK(map.Load(alloc, Span<const input::ActionDef>(actions, 2), Span<const input::InputBinding>(bindings, 2)));
    return map;
}

} // namespace nova::soak
