#pragma once

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <type_traits>

#include <foundation.hpp>

namespace nova::harden_math {

inline constexpr uint32_t kCanonicalQuietNaN32 = UINT32_C(0x7FC00000);
inline constexpr uint64_t kCanonicalQuietNaN64 = UINT64_C(0x7FF8000000000000);

inline void SaturatingIncU64(uint64_t& value) noexcept {
    if (value < UINT64_MAX) {
        ++value;
    }
}

// Exact IEEE-754 bit conversion helpers (zero STL, strict-aliasing safe via memcpy).
[[nodiscard]] inline uint32_t FloatToBits(float value) noexcept {
    uint32_t bits = 0u;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

[[nodiscard]] inline float BitsToFloat(uint32_t bits) noexcept {
    float value = 0.0f;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

[[nodiscard]] inline uint64_t DoubleToBits(double value) noexcept {
    uint64_t bits = 0u;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

[[nodiscard]] inline double BitsToDouble(uint64_t bits) noexcept {
    double value = 0.0;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

// Canonical IEEE-754 bit patterns: normalizes -0.0 -> +0.0 and any NaN payload -> canonical quiet NaN.
[[nodiscard]] inline uint32_t CanonicalizeFloatBits(float value) noexcept {
    const uint32_t bits = FloatToBits(value);
    if ((bits & UINT32_C(0x7FFFFFFF)) == 0u) {
        return 0u;
    }
    if ((bits & UINT32_C(0x7F800000)) == UINT32_C(0x7F800000) && (bits & UINT32_C(0x007FFFFF)) != 0u) {
        return kCanonicalQuietNaN32;
    }
    return bits;
}

[[nodiscard]] inline uint64_t CanonicalizeDoubleBits(double value) noexcept {
    const uint64_t bits = DoubleToBits(value);
    if ((bits & UINT64_C(0x7FFFFFFFFFFFFFFF)) == 0u) {
        return 0u;
    }
    if ((bits & UINT64_C(0x7FF0000000000000)) == UINT64_C(0x7FF0000000000000) &&
        (bits & UINT64_C(0x000FFFFFFFFFFFFF)) != 0u) {
        return kCanonicalQuietNaN64;
    }
    return bits;
}

[[nodiscard]] inline float MakeQNaN() noexcept { return BitsToFloat(0x7FC00000u); }
[[nodiscard]] inline float MakeNegQNaN() noexcept { return BitsToFloat(0xFFC00000u); }
[[nodiscard]] inline float MakePayloadNaN() noexcept { return BitsToFloat(0x7FC01234u); }
[[nodiscard]] inline float MakePosInf() noexcept { return BitsToFloat(0x7F800000u); }
[[nodiscard]] inline float MakeNegInf() noexcept { return BitsToFloat(0xFF800000u); }
[[nodiscard]] inline float MakeNegZero() noexcept { return BitsToFloat(0x80000000u); }
[[nodiscard]] inline float MakeSubnormal() noexcept { return BitsToFloat(0x00000001u); }
[[nodiscard]] inline float MakeNegSubnormal() noexcept { return BitsToFloat(0x80000001u); }

[[nodiscard]] inline bool IsNaNFloat(float value) noexcept {
    const uint32_t bits = FloatToBits(value);
    return (bits & UINT32_C(0x7F800000)) == UINT32_C(0x7F800000) && (bits & UINT32_C(0x007FFFFF)) != 0u;
}
[[nodiscard]] inline bool IsInfFloat(float value) noexcept {
    return (FloatToBits(value) & UINT32_C(0x7FFFFFFF)) == UINT32_C(0x7F800000);
}
[[nodiscard]] inline bool IsFiniteFloat(float value) noexcept {
    return (FloatToBits(value) & UINT32_C(0x7F800000)) != UINT32_C(0x7F800000);
}

// Deterministic FNV-1a 64-bit bitwise hasher for cross-profile exact parity.
class BitwiseHasher {
public:
    static constexpr uint64_t kOffsetBasis = UINT64_C(14695981039346656037);
    static constexpr uint64_t kPrime = UINT64_C(1099511628211);

    void MixBytes(const void* data, size_t sizeBytes) noexcept {
        if (sizeBytes == 0u || data == nullptr) {
            return;
        }
        const uint8_t* bytes = static_cast<const uint8_t*>(data);
        for (size_t i = 0u; i < sizeBytes; ++i) {
            m_hash ^= static_cast<uint64_t>(bytes[i]);
            m_hash *= kPrime;
        }
    }

    void MixU8(uint8_t value) noexcept { MixBytes(&value, sizeof(value)); }
    void MixBool(bool value) noexcept { MixU8(value ? 1u : 0u); }
    void MixU32(uint32_t value) noexcept {
        uint8_t le[4] = {
            static_cast<uint8_t>(value & 0xFFu),
            static_cast<uint8_t>((value >> 8u) & 0xFFu),
            static_cast<uint8_t>((value >> 16u) & 0xFFu),
            static_cast<uint8_t>((value >> 24u) & 0xFFu),
        };
        MixBytes(le, sizeof(le));
    }
    void MixI32(int32_t value) noexcept { MixU32(static_cast<uint32_t>(value)); }
    void MixU64(uint64_t value) noexcept {
        MixU32(static_cast<uint32_t>(value & 0xFFFFFFFFu));
        MixU32(static_cast<uint32_t>(value >> 32u));
    }
    void MixI64(int64_t value) noexcept { MixU64(static_cast<uint64_t>(value)); }

    // Canonical IEEE-754 float/double hashing (-0.0 -> +0.0, all NaNs -> canonical quiet NaN).
    void MixFloatBits(float value) noexcept { MixU32(CanonicalizeFloatBits(value)); }
    void MixDoubleBits(double value) noexcept { MixU64(CanonicalizeDoubleBits(value)); }
    void MixRawFloatBits(float value) noexcept { MixU32(FloatToBits(value)); }

    void MixVec2Bits(Vec2 v) noexcept {
        MixFloatBits(v.x);
        MixFloatBits(v.y);
    }

    void MixRect2Bits(const Rect2& r) noexcept {
        MixVec2Bits(r.position);
        MixVec2Bits(r.size);
    }

    void MixTransform2DBits(const Transform2D& t) noexcept {
        MixFloatBits(t.m00);
        MixFloatBits(t.m01);
        MixFloatBits(t.m02);
        MixFloatBits(t.m10);
        MixFloatBits(t.m11);
        MixFloatBits(t.m12);
    }

    void MixMat3Bits(const Mat3& mat) noexcept {
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                MixFloatBits(mat.m[r][c]);
            }
        }
    }

    [[nodiscard]] uint64_t Digest() const noexcept { return m_hash; }

private:
    uint64_t m_hash = kOffsetBasis;
};

template <typename T>
[[nodiscard]] inline bool BitwiseEqual(const T& a, const T& b) noexcept {
    static_assert(std::is_trivially_copyable_v<T>, "BitwiseEqual requires a trivially copyable type");
    return memcmp(&a, &b, sizeof(T)) == 0;
}

struct TestContext {
    uint64_t totalCases = 0u;
    uint64_t failedCases = 0u;
    uint64_t totalChecks = 0u;
    uint64_t totalFailures = 0u;
    uint64_t currentCaseChecks = 0u;
    uint64_t currentCaseFailures = 0u;
    uint64_t leaksDetected = 0u;
    BitwiseHasher bitwiseDigest{};
    BitwiseHasher transcendentalDigest{};
    const char* currentCaseName = nullptr;

    void Check(bool condition, const char* expression, const char* file, int line) noexcept {
        SaturatingIncU64(totalChecks);
        SaturatingIncU64(currentCaseChecks);
        if (!condition) {
            SaturatingIncU64(totalFailures);
            SaturatingIncU64(currentCaseFailures);
            if (currentCaseFailures <= 8u) {
                printf("  FAIL_CHECK [%s] %s:%d: %s\n",
                       currentCaseName != nullptr ? currentCaseName : "?",
                       file != nullptr ? file : "<unknown-file>",
                       line,
                       expression != nullptr ? expression : "<null-expr>");
                fflush(stdout);
            }
        }
    }
};

#define NOVA_CHECK(ctx, ...)                                                                          \
    do {                                                                                              \
        (ctx).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__);                \
    } while (0)

using TestCaseFn = void (*)(TestContext& context);

inline void RunCase(TestContext& context, const char* name, TestCaseFn fn) noexcept {
    const char* safeName = (name != nullptr) ? name : "<unnamed>";
    context.currentCaseName = safeName;
    context.currentCaseChecks = 0u;
    context.currentCaseFailures = 0u;
    SaturatingIncU64(context.totalCases);
    const uint64_t digestBefore = context.bitwiseDigest.Digest();
    if (fn == nullptr) {
        context.Check(false, "RunCase(fn != nullptr)", __FILE__, __LINE__);
    } else {
        fn(context);
    }
    const bool ok = context.currentCaseFailures == 0u;
    if (!ok) {
        SaturatingIncU64(context.failedCases);
    }
    const uint64_t caseDelta = context.bitwiseDigest.Digest() ^ digestBefore;
    printf("%s %s (%llu checks, bits=%016llx)\n",
           ok ? "PASS" : "FAIL",
           safeName,
           static_cast<unsigned long long>(context.currentCaseChecks),
           static_cast<unsigned long long>(caseDelta));
    fflush(stdout);
}

inline void AssertHeapClean(TestContext& context, const HeapAllocator& heap) noexcept {
    const bool clean = heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u &&
                       heap.TotalAllocationCount() == heap.TotalDeallocationCount() &&
                       heap.InvalidDeallocationCount() == 0u && heap.CrossContextDeallocationCount() == 0u;
    if (!clean) {
        SaturatingIncU64(context.leaksDetected);
    }
    NOVA_CHECK(context, clean);
}

void RunVecRect2DTests(TestContext& context);
void RunAffineParityTests(TestContext& context);

} // namespace nova::harden_math
