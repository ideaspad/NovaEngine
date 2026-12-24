#include "test_harness.hpp"

#include <stdio.h>
#include <string.h>

#if defined(__EMSCRIPTEN__) && defined(__SANITIZE_ADDRESS__)
#include <sanitizer/lsan_interface.h>
#define NOVA_HAS_LSAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#include <sanitizer/lsan_interface.h>
#define NOVA_HAS_LSAN 1
#endif
#endif

#ifndef NOVA_HAS_LSAN
#define NOVA_HAS_LSAN 0
#endif

namespace nova::harden_math {

namespace {

void LinkFoundationCheck(TestContext& ctx) {
    const char* tag = FoundationVersionTag();
    const bool validTag = (tag != nullptr && tag[0] != '\0');
    NOVA_CHECK(ctx, validTag);
    const size_t tagLen = validTag ? strlen(tag) : 0u;
    ctx.bitwiseDigest.MixU32(tagLen <= UINT32_MAX ? static_cast<uint32_t>(tagLen) : UINT32_MAX);

    // Harness self-check: canonical -0.0 / NaN hashing, null-safe MixBytes, and saturating counters.
    NOVA_CHECK(ctx, CanonicalizeFloatBits(0.0f) == 0u && CanonicalizeFloatBits(MakeNegZero()) == 0u);
    NOVA_CHECK(ctx, CanonicalizeFloatBits(MakeQNaN()) == kCanonicalQuietNaN32);
    NOVA_CHECK(ctx, CanonicalizeFloatBits(MakeNegQNaN()) == kCanonicalQuietNaN32);
    NOVA_CHECK(ctx, CanonicalizeFloatBits(MakePayloadNaN()) == kCanonicalQuietNaN32);
    NOVA_CHECK(ctx, CanonicalizeDoubleBits(0.0) == 0u && CanonicalizeDoubleBits(-0.0) == 0u);
    NOVA_CHECK(ctx, CanonicalizeDoubleBits(BitsToDouble(UINT64_C(0xFFF8000000001234))) == kCanonicalQuietNaN64);

    BitwiseHasher hPos;
    BitwiseHasher hNeg;
    hPos.MixFloatBits(0.0f);
    hPos.MixFloatBits(MakeQNaN());
    hPos.MixDoubleBits(0.0);
    hPos.MixBytes(nullptr, 16u);
    hNeg.MixFloatBits(MakeNegZero());
    hNeg.MixFloatBits(MakePayloadNaN());
    hNeg.MixDoubleBits(-0.0);
    NOVA_CHECK(ctx, hPos.Digest() == hNeg.Digest());
    ctx.bitwiseDigest.MixU64(hPos.Digest());

    uint64_t sat = UINT64_MAX;
    SaturatingIncU64(sat);
    NOVA_CHECK(ctx, sat == UINT64_MAX);
}

} // namespace

} // namespace nova::harden_math

int main() {
    nova::harden_math::TestContext ctx;
    nova::harden_math::RunCase(ctx, "MATH-H00 Foundation static library link check",
                               nova::harden_math::LinkFoundationCheck);
    nova::harden_math::RunVecRect2DTests(ctx);
    nova::harden_math::RunAffineParityTests(ctx);

    fflush(stdout);
#if NOVA_HAS_LSAN
    __lsan_do_leak_check();
    const char* sanitizerTag = "asan+ubsan+lsan";
#else
    const char* sanitizerTag = "none";
#endif

    printf("SUMMARY cases=%llu failed_cases=%llu checks=%llu failures=%llu leaks=%llu "
           "ptr_bits=%u bitwise_digest=%016llx transcendental_digest=%016llx sanitizer=%s\n",
           static_cast<unsigned long long>(ctx.totalCases),
           static_cast<unsigned long long>(ctx.failedCases),
           static_cast<unsigned long long>(ctx.totalChecks),
           static_cast<unsigned long long>(ctx.totalFailures),
           static_cast<unsigned long long>(ctx.leaksDetected),
           static_cast<unsigned>(sizeof(void*) * 8u),
           static_cast<unsigned long long>(ctx.bitwiseDigest.Digest()),
           static_cast<unsigned long long>(ctx.transcendentalDigest.Digest()),
           sanitizerTag);
    fflush(stdout);

    return (ctx.totalCases > 0u && ctx.totalFailures == 0u && ctx.failedCases == 0u && ctx.leaksDetected == 0u) ? 0
                                                                                                                : 1;
}
