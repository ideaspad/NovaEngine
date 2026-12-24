#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <foundation.hpp>

#include "oom_allocator.hpp"

namespace nova::stress_oom {

inline constexpr uint64_t kFnv1aOffsetBasis64 = UINT64_C(0xCBF29CE484222325);
inline constexpr uint64_t kFnv1aPrime64 = UINT64_C(0x00000100000001B3);
inline constexpr uint32_t kCanonicalQuietNaN32 = UINT32_C(0x7FC00000);
inline constexpr uint64_t kCanonicalQuietNaN64 = UINT64_C(0x7FF8000000000000);

[[nodiscard]] constexpr bool CheckedAddU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b > UINT64_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] constexpr uint64_t SaturatingAddU64(uint64_t a, uint64_t b, bool* overflowed = nullptr) noexcept {
    if (b > UINT64_MAX - a) {
        if (overflowed != nullptr) {
            *overflowed = true;
        }
        return UINT64_MAX;
    }
    return a + b;
}

[[nodiscard]] constexpr uint64_t SaturatingIncU64(uint64_t value, bool* overflowed = nullptr) noexcept {
    return SaturatingAddU64(value, UINT64_C(1), overflowed);
}

[[nodiscard]] inline uint32_t CanonicalizeFloatBits(float v) noexcept {
    uint32_t bits = 0u;
    memcpy(&bits, &v, sizeof(bits));
    if ((bits & UINT32_C(0x7FFFFFFF)) == 0u) {
        return 0u;
    }
    if ((bits & UINT32_C(0x7F800000)) == UINT32_C(0x7F800000) && (bits & UINT32_C(0x007FFFFF)) != 0u) {
        return kCanonicalQuietNaN32;
    }
    return bits;
}

[[nodiscard]] inline uint64_t CanonicalizeDoubleBits(double v) noexcept {
    uint64_t bits = 0u;
    memcpy(&bits, &v, sizeof(bits));
    if ((bits & UINT64_C(0x7FFFFFFFFFFFFFFF)) == 0u) {
        return 0u;
    }
    if ((bits & UINT64_C(0x7FF0000000000000)) == UINT64_C(0x7FF0000000000000) &&
        (bits & UINT64_C(0x000FFFFFFFFFFFFF)) != 0u) {
        return kCanonicalQuietNaN64;
    }
    return bits;
}

// Incremental FNV-1a 64-bit stream hasher for bit-identical x64 / wasm32 digests.
class StreamHasher {
public:
    explicit StreamHasher(uint64_t seed = kFnv1aOffsetBasis64) noexcept : m_hash(seed) {}

    void Reset(uint64_t seed = kFnv1aOffsetBasis64) noexcept {
        m_hash = seed;
        m_bytesMixed = 0u;
        m_nullSliceViolations = 0u;
        m_byteCountOverflowed = false;
    }

    void MixBytes(const void* data, size_t size) noexcept {
        if (size == 0u) {
            return;
        }
        if (data == nullptr) {
            m_nullSliceViolations = SaturatingIncU64(m_nullSliceViolations);
            return;
        }
        m_bytesMixed = SaturatingAddU64(m_bytesMixed, static_cast<uint64_t>(size), &m_byteCountOverflowed);
        const auto* bytes = static_cast<const uint8_t*>(data);
        for (size_t i = 0u; i < size; ++i) {
            m_hash ^= static_cast<uint64_t>(bytes[i]);
            m_hash *= kFnv1aPrime64;
        }
    }

    void MixU8(uint8_t v) noexcept { MixBytes(&v, sizeof(v)); }

    void MixBool(bool v) noexcept { MixU8(v ? 1u : 0u); }

    void MixU64(uint64_t v) noexcept {
        uint8_t le[8]{};
        for (unsigned i = 0u; i < 8u; ++i) {
            le[i] = static_cast<uint8_t>((v >> (i * 8u)) & 0xFFu);
        }
        MixBytes(le, sizeof(le));
    }

    void MixU32(uint32_t v) noexcept {
        uint8_t le[4]{};
        for (unsigned i = 0u; i < 4u; ++i) {
            le[i] = static_cast<uint8_t>((v >> (i * 8u)) & 0xFFu);
        }
        MixBytes(le, sizeof(le));
    }

    void MixI32(int32_t v) noexcept { MixU32(static_cast<uint32_t>(v)); }

    void MixFloat(float v) noexcept { MixU32(CanonicalizeFloatBits(v)); }

    void MixDouble(double v) noexcept { MixU64(CanonicalizeDoubleBits(v)); }

    void MixString(const char* str) noexcept {
        if (str == nullptr) {
            MixU8(0u);
            return;
        }
        const size_t len = strlen(str);
        MixU8(1u);
        MixU64(static_cast<uint64_t>(len));
        if (len > 0u) {
            MixBytes(str, len);
        }
    }

    [[nodiscard]] uint64_t Value() const noexcept { return m_hash; }
    [[nodiscard]] uint64_t BytesMixed() const noexcept { return m_bytesMixed; }
    [[nodiscard]] uint64_t NullSliceViolations() const noexcept { return m_nullSliceViolations; }
    [[nodiscard]] bool ByteCountOverflowed() const noexcept { return m_byteCountOverflowed; }
    [[nodiscard]] bool IsClean() const noexcept { return m_nullSliceViolations == 0u && !m_byteCountOverflowed; }

private:
    uint64_t m_hash = kFnv1aOffsetBasis64;
    uint64_t m_bytesMixed = 0u;
    uint64_t m_nullSliceViolations = 0u;
    bool m_byteCountOverflowed = false;
};

// Known-answer & edge-case self-check for StreamHasher and overflow-safe counters.
[[nodiscard]] inline bool VerifyHarnessSelfTest() noexcept {
    StreamHasher h;
    if (h.Value() != kFnv1aOffsetBasis64 || !h.IsClean()) {
        return false;
    }
    h.MixBytes("foobar", 6u);
    if (h.Value() != UINT64_C(0x85944171F73967E8) || h.BytesMixed() != 6u || !h.IsClean()) {
        return false;
    }

    // Float -0.0f / +0.0f and distinct NaN bit patterns must canonicalize identically.
    StreamHasher hNegZero;
    StreamHasher hPosZero;
    hNegZero.MixFloat(-0.0f);
    hPosZero.MixFloat(+0.0f);
    if (hNegZero.Value() != hPosZero.Value()) {
        return false;
    }

    uint32_t nanBitsA = UINT32_C(0x7FC00001);
    uint32_t nanBitsB = UINT32_C(0xFFC01234);
    float nanA = 0.0f;
    float nanB = 0.0f;
    memcpy(&nanA, &nanBitsA, sizeof(nanA));
    memcpy(&nanB, &nanBitsB, sizeof(nanB));
    StreamHasher hNanA;
    StreamHasher hNanB;
    hNanA.MixFloat(nanA);
    hNanB.MixFloat(nanB);
    if (hNanA.Value() != hNanB.Value()) {
        return false;
    }

    // Length-framed MixString must distinguish ("ab","c") from ("a","bc") and nullptr from "".
    StreamHasher hStr1;
    StreamHasher hStr2;
    hStr1.MixString("ab");
    hStr1.MixString("c");
    hStr2.MixString("a");
    hStr2.MixString("bc");
    if (hStr1.Value() == hStr2.Value()) {
        return false;
    }
    StreamHasher hNullStr;
    StreamHasher hEmptyStr;
    hNullStr.MixString(nullptr);
    hEmptyStr.MixString("");
    if (hNullStr.Value() == hEmptyStr.Value()) {
        return false;
    }

    // Null pointer with non-zero length must be flagged without UB.
    StreamHasher hNullSlice;
    hNullSlice.MixBytes(nullptr, 4u);
    if (hNullSlice.NullSliceViolations() != 1u || hNullSlice.IsClean()) {
        return false;
    }

    // Overflow-safe addition checks.
    uint64_t sum = 0u;
    if (CheckedAddU64(UINT64_MAX, 1u, sum) || !CheckedAddU64(UINT64_MAX - 1u, 1u, sum) || sum != UINT64_MAX) {
        return false;
    }
    bool overflowed = false;
    if (SaturatingAddU64(UINT64_MAX - 2u, 5u, &overflowed) != UINT64_MAX || !overflowed) {
        return false;
    }
    return true;
}

struct ScenarioReport {
    const char* name = "";
    uint64_t checks = 0u;
    uint64_t failures = 0u;
    uint64_t injectedFaults = 0u;
    uint64_t recoveries = 0u;
    uint64_t digest = 0u;
    bool zeroLeak = false;

    [[nodiscard]] bool HasValidName() const noexcept { return name != nullptr && name[0] != '\0'; }
    [[nodiscard]] bool HasNonTrivialDigest() const noexcept { return digest != 0u && digest != kFnv1aOffsetBasis64; }
    [[nodiscard]] bool Passed() const noexcept {
        return HasValidName() && checks > 0u && failures == 0u && injectedFaults > 0u && recoveries > 0u && zeroLeak &&
               HasNonTrivialDigest();
    }
};

class CheckContext {
public:
    explicit CheckContext(const char* scenarioName) noexcept
        : m_name((scenarioName != nullptr && scenarioName[0] != '\0') ? scenarioName : "<unnamed>") {}

    CheckContext(const CheckContext&) = delete;
    CheckContext& operator=(const CheckContext&) = delete;

    void Expect(bool condition, const char* expr, int line) noexcept {
        bool checkOverflow = false;
        m_checks = SaturatingIncU64(m_checks, &checkOverflow);
        if (checkOverflow) {
            m_overflowed = true;
            m_failures = SaturatingIncU64(m_failures);
            fprintf(stderr, "[FAIL] %s:%d check counter overflow\n", m_name, line);
        }
        if (!condition) {
            m_failures = SaturatingIncU64(m_failures, &m_overflowed);
            fprintf(stderr, "[FAIL] %s:%d %s\n", m_name, line, expr != nullptr ? expr : "<null>");
        }
    }

    [[nodiscard]] uint64_t Checks() const noexcept { return m_checks; }
    [[nodiscard]] uint64_t Failures() const noexcept { return m_failures; }
    [[nodiscard]] bool Overflowed() const noexcept { return m_overflowed; }
    [[nodiscard]] bool Passed() const noexcept { return m_checks > 0u && m_failures == 0u && !m_overflowed; }

private:
    const char* m_name = "<unnamed>";
    uint64_t m_checks = 0u;
    uint64_t m_failures = 0u;
    bool m_overflowed = false;
};

#define OOM_CHECK(ctx, cond)                                           \
    do {                                                               \
        (ctx).Expect(static_cast<bool>(cond), #cond, __LINE__);        \
    } while (0)

// Individual subsystem & cross-subsystem OOM / fault-injection endurance scenarios.
[[nodiscard]] ScenarioReport RunS1AssetOomHydration() noexcept;
[[nodiscard]] ScenarioReport RunS3SceneOomRollback() noexcept;
[[nodiscard]] ScenarioReport RunS4VfxOomPressure() noexcept;
[[nodiscard]] ScenarioReport RunS7CrossSubsystemEndurance() noexcept;

// Real target linear-memory / heap-ceiling OOM non-trapping probe (runs outside cross-target hash).
struct LinearCapProbeReport {
    bool hugeRejected = false;
    uint32_t exhaustedBlocks = 0u;
    bool recoveredAfterExhaust = false;
    bool zeroLeak = false;

    [[nodiscard]] bool Passed(bool isSanitizerBuild) const noexcept {
        const bool blocksOk = isSanitizerBuild ? (exhaustedBlocks == 0u) : (exhaustedBlocks > 0u);
        return hugeRejected && recoveredAfterExhaust && zeroLeak && blocksOk;
    }
};
[[nodiscard]] LinearCapProbeReport RunLinearMemoryCapProbe() noexcept;

} // namespace nova::stress_oom
