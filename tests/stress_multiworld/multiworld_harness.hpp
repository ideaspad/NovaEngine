#pragma once

// Zero-STL end-to-end multi-world integration harness (Scene + VFX).
// Compiles standalone under -std=c++20 -Wall -Wextra -Werror -fno-exceptions -fno-rtti.

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <foundation.hpp>
#include <snapshot/snapshot.hpp>
#include <world/world.hpp>
#include <backends/null/null_device.hpp>
#include <vfx.hpp>

namespace nova::multiworld {

inline constexpr float kFixedDt = 1.0f / 60.0f;
inline constexpr uint32_t kFixedHz = 60u;
inline constexpr uint32_t kCanonicalQuietNaN32 = UINT32_C(0x7FC00000);
inline constexpr uint64_t kCanonicalQuietNaN64 = UINT64_C(0x7FF8000000000000);

[[nodiscard]] constexpr bool CheckedAddU32(uint32_t a, uint32_t b, uint32_t& out) noexcept {
    if (b > UINT32_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] constexpr bool CheckedAddU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b > UINT64_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] constexpr uint64_t SaturatingIncU64(uint64_t value, bool* overflowed = nullptr) noexcept {
    if (value == UINT64_MAX) {
        if (overflowed != nullptr) {
            *overflowed = true;
        }
        return UINT64_MAX;
    }
    return value + UINT64_C(1);
}

struct CheckCounter {
    uint64_t checks = 0u;
    uint64_t failures = 0u;
    bool overflowed = false;

    void Record(bool cond, const char* expr, int line) noexcept {
        bool checkWrap = false;
        checks = SaturatingIncU64(checks, &checkWrap);
        if (checkWrap) {
            overflowed = true;
            failures = SaturatingIncU64(failures);
            printf("FAIL line=%d expr=CheckCounter overflow\n", line);
        }
        if (!cond) {
            failures = SaturatingIncU64(failures, &overflowed);
            printf("FAIL line=%d expr=%s\n", line, expr != nullptr ? expr : "<null>");
        }
    }

    [[nodiscard]] bool AllPassed() const noexcept { return checks > 0u && failures == 0u && !overflowed; }
};

#define MW_CHECK(counter, cond)                                           \
    do {                                                                  \
        (counter).Record(static_cast<bool>(cond), #cond, __LINE__);       \
    } while (0)

struct Sha256Digest {
    uint8_t bytes[32]{};

    bool operator==(const Sha256Digest&) const noexcept = default;

    [[nodiscard]] bool IsZero() const noexcept {
        for (size_t i = 0u; i < 32u; ++i) {
            if (bytes[i] != 0u) {
                return false;
            }
        }
        return true;
    }

    void ToHex(char out[65]) const noexcept {
        if (out == nullptr) {
            return;
        }
        static constexpr char kHex[] = "0123456789abcdef";
        for (size_t i = 0; i < 32u; ++i) {
            out[i * 2u] = kHex[(bytes[i] >> 4u) & 0x0Fu];
            out[i * 2u + 1u] = kHex[bytes[i] & 0x0Fu];
        }
        out[64] = '\0';
    }
};

// Pure RFC 6234 SHA-256 incremental hasher (zero STL, zero heap allocation).
// Finalize() is const and idempotent (operates on a local copy without mutating stream state).
class Sha256 {
public:
    static constexpr uint64_t kMaxHashBytes = UINT64_MAX / UINT64_C(8);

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
        m_totalBytes = 0u;
        m_bufferSize = 0u;
        m_overflowed = false;
        m_nullSliceViolations = 0u;
    }

    void Update(const uint8_t* data, size_t size) noexcept {
        if (size == 0u) {
            return;
        }
        if (data == nullptr) {
            m_nullSliceViolations = SaturatingIncU64(m_nullSliceViolations);
            return;
        }
        const uint64_t sizeU64 = static_cast<uint64_t>(size);
        uint64_t nextTotal = 0u;
        if (sizeU64 > kMaxHashBytes || !CheckedAddU64(m_totalBytes, sizeU64, nextTotal) || nextTotal > kMaxHashBytes) {
            m_overflowed = true;
            return;
        }
        m_totalBytes = nextTotal;
        size_t offset = 0u;
        if (m_bufferSize > 0u) {
            const size_t space = 64u - m_bufferSize;
            const size_t take = size < space ? size : space;
            memcpy(m_buffer + m_bufferSize, data, take);
            m_bufferSize += take;
            offset += take;
            if (m_bufferSize == 64u) {
                Compress(m_state, m_buffer);
                m_bufferSize = 0u;
            }
        }
        while (offset + 64u <= size) {
            Compress(m_state, data + offset);
            offset += 64u;
        }
        const size_t remain = size - offset;
        if (remain > 0u) {
            memcpy(m_buffer, data + offset, remain);
            m_bufferSize = remain;
        }
    }

    void Update(Span<const uint8_t> bytes) noexcept { Update(bytes.Data(), bytes.Size()); }

    void UpdateU32(uint32_t v) noexcept {
        uint8_t le[4] = {
            static_cast<uint8_t>(v & 0xFFu),
            static_cast<uint8_t>((v >> 8u) & 0xFFu),
            static_cast<uint8_t>((v >> 16u) & 0xFFu),
            static_cast<uint8_t>((v >> 24u) & 0xFFu),
        };
        Update(le, sizeof(le));
    }

    void UpdateI32(int32_t v) noexcept { UpdateU32(static_cast<uint32_t>(v)); }

    void UpdateU64(uint64_t v) noexcept {
        UpdateU32(static_cast<uint32_t>(v & 0xFFFFFFFFu));
        UpdateU32(static_cast<uint32_t>((v >> 32u) & 0xFFFFFFFFu));
    }

    void UpdateFloat(float value) noexcept {
        uint32_t bits = vfx::CanonicalFloatBits(value);
        if ((bits & UINT32_C(0x7F800000)) == UINT32_C(0x7F800000) && (bits & UINT32_C(0x007FFFFF)) != 0u) {
            bits = kCanonicalQuietNaN32;
        }
        UpdateU32(bits);
    }

    void UpdateDouble(double value) noexcept {
        uint64_t bits = 0u;
        memcpy(&bits, &value, sizeof(bits));
        if ((bits & UINT64_C(0x7FFFFFFFFFFFFFFF)) == 0u) {
            bits = 0u;
        } else if ((bits & UINT64_C(0x7FF0000000000000)) == UINT64_C(0x7FF0000000000000) &&
                   (bits & UINT64_C(0x000FFFFFFFFFFFFF)) != 0u) {
            bits = kCanonicalQuietNaN64;
        }
        UpdateU64(bits);
    }

    void UpdateString(StringView sv) noexcept {
        UpdateU64(static_cast<uint64_t>(sv.Size()));
        if (sv.Size() > 0u) {
            Update(reinterpret_cast<const uint8_t*>(sv.Data()), sv.Size());
        }
    }

    [[nodiscard]] uint64_t BytesHashed() const noexcept { return m_totalBytes; }
    [[nodiscard]] bool Overflowed() const noexcept { return m_overflowed; }
    [[nodiscard]] uint64_t NullSliceViolations() const noexcept { return m_nullSliceViolations; }
    [[nodiscard]] bool IsValid() const noexcept { return !m_overflowed && m_nullSliceViolations == 0u; }

    [[nodiscard]] Sha256Digest Finalize() const noexcept {
        uint32_t state[8]{};
        memcpy(state, m_state, sizeof(state));
        uint8_t block[64]{};
        if (m_bufferSize > 0u) {
            memcpy(block, m_buffer, m_bufferSize);
        }
        size_t bufSize = m_bufferSize;
        const uint64_t bitLen = m_totalBytes * UINT64_C(8);
        block[bufSize++] = 0x80u;
        if (bufSize > 56u) {
            memset(block + bufSize, 0, 64u - bufSize);
            Compress(state, block);
            bufSize = 0u;
        }
        memset(block + bufSize, 0, 56u - bufSize);
        for (int i = 0; i < 8; ++i) {
            block[56 + i] = static_cast<uint8_t>((bitLen >> ((7 - i) * 8)) & 0xFFu);
        }
        Compress(state, block);
        Sha256Digest out;
        for (size_t i = 0u; i < 8u; ++i) {
            out.bytes[i * 4u] = static_cast<uint8_t>((state[i] >> 24u) & 0xFFu);
            out.bytes[i * 4u + 1u] = static_cast<uint8_t>((state[i] >> 16u) & 0xFFu);
            out.bytes[i * 4u + 2u] = static_cast<uint8_t>((state[i] >> 8u) & 0xFFu);
            out.bytes[i * 4u + 3u] = static_cast<uint8_t>(state[i] & 0xFFu);
        }
        return out;
    }

    [[nodiscard]] static bool VerifySelfTest() noexcept {
        auto checkVec = [](const char* msg, const char* expectedHex) noexcept -> bool {
            Sha256 s;
            const size_t len = strlen(msg);
            if (len > 0u) {
                s.Update(reinterpret_cast<const uint8_t*>(msg), len);
            }
            const Sha256Digest d1 = s.Finalize();
            const Sha256Digest d2 = s.Finalize();
            if (!(d1 == d2) || !s.IsValid()) {
                return false;
            }
            char hex[65]{};
            d1.ToHex(hex);
            return strcmp(hex, expectedHex) == 0;
        };
        return checkVec("", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") &&
               checkVec("abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") &&
               checkVec("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
                        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    }

private:
    static constexpr uint32_t RotR(uint32_t x, uint32_t n) noexcept {
        const uint32_t shift = n & 31u;
        return (shift == 0u) ? x : ((x >> shift) | (x << (32u - shift)));
    }

    static void Compress(uint32_t state[8], const uint8_t block[64]) noexcept {
        static constexpr uint32_t kK[64] = {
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
        for (size_t i = 0u; i < 16u; ++i) {
            w[i] = (static_cast<uint32_t>(block[i * 4u]) << 24u) |
                   (static_cast<uint32_t>(block[i * 4u + 1u]) << 16u) |
                   (static_cast<uint32_t>(block[i * 4u + 2u]) << 8u) |
                   static_cast<uint32_t>(block[i * 4u + 3u]);
        }
        for (size_t i = 16u; i < 64u; ++i) {
            const uint32_t s0 = RotR(w[i - 15u], 7u) ^ RotR(w[i - 15u], 18u) ^ (w[i - 15u] >> 3u);
            const uint32_t s1 = RotR(w[i - 2u], 17u) ^ RotR(w[i - 2u], 19u) ^ (w[i - 2u] >> 10u);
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
        for (size_t i = 0u; i < 64u; ++i) {
            const uint32_t S1 = RotR(e, 6u) ^ RotR(e, 11u) ^ RotR(e, 25u);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = h + S1 + ch + kK[i] + w[i];
            const uint32_t S0 = RotR(a, 2u) ^ RotR(a, 13u) ^ RotR(a, 22u);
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
        state[0] += a;
        state[1] += b;
        state[2] += c;
        state[3] += d;
        state[4] += e;
        state[5] += f;
        state[6] += g;
        state[7] += h;
    }

    uint32_t m_state[8]{};
    uint64_t m_totalBytes = 0u;
    uint8_t m_buffer[64]{};
    size_t m_bufferSize = 0u;
    bool m_overflowed = false;
    uint64_t m_nullSliceViolations = 0u;
};

// Pluggable VFX extraction sink asserting zero cross-world particle/ribbon leakage.
class MultiWorldVfxCollector final : public vfx::IEffectOutput {
public:
    explicit MultiWorldVfxCollector(vfx::OutputType type, WorldKey expectedWorld) noexcept
        : m_type(type), m_expectedWorld(expectedWorld) {}

    [[nodiscard]] vfx::OutputType Type() const noexcept override { return m_type; }

    void ResetFrame() noexcept {
        m_extractedInstances = 0u;
        m_extractedParticles = 0u;
        m_extractedRibbonPoints = 0u;
        m_crossWorldViolations = 0u;
        m_counterOverflow = false;
        m_frameDigest = kFnvOffsetBasis64;
    }

    [[nodiscard]] Result<void> ExtractCPU(const vfx::ParticleBufferSoA& particles,
                                          const vfx::EffectInstanceState& inst,
                                          vfx::RenderExtractionContext& ctx) noexcept override {
        if (m_expectedWorld == 0u || inst.worldKey != m_expectedWorld || ctx.worldKey != m_expectedWorld) {
            if (m_crossWorldViolations < UINT32_MAX) {
                ++m_crossWorldViolations;
            }
            m_totalCrossWorldViolations = SaturatingIncU64(m_totalCrossWorldViolations);
            return Result<void>::Failure(
                Error{ErrorCode::CrossContext, "MultiWorldVfx", "cross-world VFX extraction detected", 1u});
        }
        if (particles.aliveCount > particles.capacity) {
            return Result<void>::Failure(
                Error{ErrorCode::InvalidState, "MultiWorldVfx", "particle aliveCount exceeds capacity", 2u});
        }
        uint32_t nextInstances = 0u;
        uint32_t nextParticles = 0u;
        if (!CheckedAddU32(m_extractedInstances, 1u, nextInstances) ||
            !CheckedAddU32(m_extractedParticles, particles.aliveCount, nextParticles)) {
            m_counterOverflow = true;
            return Result<void>::Failure(
                Error{ErrorCode::SizeOverflow, "MultiWorldVfx", "extracted counter overflow", 3u});
        }
        m_extractedInstances = nextInstances;
        m_extractedParticles = nextParticles;
        const uint64_t pFp = particles.ComputeFingerprint(inst.emitterIndex + 1u);
        m_frameDigest = Mix64(m_frameDigest ^ pFp);
        if (inst.ribbonTrail != nullptr) {
            const size_t ptCount = inst.ribbonTrail->points.Size();
            uint32_t nextRibbonPts = 0u;
            if (ptCount > static_cast<size_t>(UINT32_MAX) ||
                !CheckedAddU32(m_extractedRibbonPoints, static_cast<uint32_t>(ptCount), nextRibbonPts)) {
                m_counterOverflow = true;
                return Result<void>::Failure(
                    Error{ErrorCode::SizeOverflow, "MultiWorldVfx", "ribbon point counter overflow", 4u});
            }
            m_extractedRibbonPoints = nextRibbonPts;
            const uint64_t rFp = inst.ribbonTrail->ComputeFingerprint(inst.emitterIndex + 17u);
            m_frameDigest = Mix64(m_frameDigest ^ rFp);
        }
        return Result<void>::Success();
    }

    [[nodiscard]] uint32_t ExtractedInstances() const noexcept { return m_extractedInstances; }
    [[nodiscard]] uint32_t ExtractedParticles() const noexcept { return m_extractedParticles; }
    [[nodiscard]] uint32_t ExtractedRibbonPoints() const noexcept { return m_extractedRibbonPoints; }
    [[nodiscard]] uint32_t CrossWorldViolations() const noexcept { return m_crossWorldViolations; }
    [[nodiscard]] uint64_t TotalCrossWorldViolations() const noexcept { return m_totalCrossWorldViolations; }
    [[nodiscard]] bool CounterOverflowed() const noexcept { return m_counterOverflow; }
    [[nodiscard]] uint64_t FrameDigest() const noexcept { return m_frameDigest; }

private:
    vfx::OutputType m_type = vfx::OutputType::CanvasQuad;
    WorldKey m_expectedWorld = 0u;
    uint32_t m_extractedInstances = 0u;
    uint32_t m_extractedParticles = 0u;
    uint32_t m_extractedRibbonPoints = 0u;
    uint32_t m_crossWorldViolations = 0u;
    uint64_t m_totalCrossWorldViolations = 0u;
    bool m_counterOverflow = false;
    uint64_t m_frameDigest = kFnvOffsetBasis64;
};

// Stale handle snapshot recorded when a world is torn down, used to bombard surviving worlds.
struct StaleWorldHandles {
    bool valid = false;
    uint32_t worldIndex = 0u;
    WorldKey worldKey = 0u;
    EntityRef heroRef{};
    EntityRef propRef{};
    vfx::EffectInstanceHandle vfxHandle{};
    Completion completion{};
};

// Complete self-contained simultaneous world with its own dedicated HeapAllocator.
// Shares WorldManager and NullDevice caps with peer worlds.
struct FullWorld {
    uint32_t worldIndex = 0u;
    bool alive = false;

    // Dedicated per-world Foundation allocator: MUST hit ActiveCount==0 & ActiveBytes==0
    // immediately upon Teardown() while remaining peer worlds keep advancing!
    HeapAllocator worldAlloc;

    WorldKey key = 0u;
    uint64_t sessionGen = 0u;
    uint64_t ticksAdvanced = 0u;
    uint64_t seed = 0u;
    Unique<Timeline> timeline;

    // Scene entities (owned by SceneWorld inside shared WorldManager).
    EntityHandle rootEntity{};
    EntityHandle heroEntity{};
    EntityHandle propEntity{};
    EntityHandle sensorEntity{};
    EntityUUID rootUuid{};
    EntityUUID heroUuid{};
    EntityUUID propUuid{};
    EntityUUID sensorUuid{};
    Completion pendingCompletion{};
    SnapshotReader retainedSnapshot{};

    // VFX (owned per-world VfxSystem allocated from worldAlloc + collector verifying worldKey).
    Unique<vfx::VfxSystem> vfxSys;
    vfx::CompiledEffectAsset vfxAsset;
    Unique<MultiWorldVfxCollector> quadCollector;
    Unique<MultiWorldVfxCollector> trailCollector;
    vfx::EffectInstanceHandle vfxInstance{};
    uint64_t lastVfxFingerprint = 0u;
    uint32_t lastExtractedParticles = 0u;
    uint32_t lastExtractedRibbonPts = 0u;

    // Fixed-step deterministic gameplay event state (universal clock, zero custom animation).
    uint64_t simDigest = kFnvOffsetBasis64;
    uint32_t fixedStepEvents = 0u;
    uint32_t activePhaseToggles = 0u;
    bool lastPhaseState = false;
    float baseY = 40.0f;

    // Context pointer set during a fixed step so SceneWorld callbacks can drive subsystems.
    WorldManager* activeWorldMgr = nullptr;
    CheckCounter* activeCounter = nullptr;
    bool stepFailed = false;

    FullWorld() noexcept = default;
    ~FullWorld() = default;
    FullWorld(const FullWorld&) = delete;
    FullWorld& operator=(const FullWorld&) = delete;
};

[[nodiscard]] inline bool IsAllocatorZeroClean(const HeapAllocator& alloc) noexcept {
    return alloc.ActiveCount() == 0u && alloc.ActiveBytes() == 0u &&
           alloc.TotalAllocationCount() == alloc.TotalDeallocationCount() &&
           alloc.FailureCount() == 0u &&
           alloc.CrossContextDeallocationCount() == 0u && alloc.InvalidDeallocationCount() == 0u;
}

} // namespace nova::multiworld
