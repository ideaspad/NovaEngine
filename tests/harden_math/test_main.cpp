#include "test_harness.hpp"

#include <stdio.h>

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
    NOVA_CHECK(ctx, tag != nullptr && tag[0] != '\0');
    ctx.bitwiseDigest.MixU32(static_cast<uint32_t>(strlen(tag)));
}

} // namespace

} // namespace nova::harden_math

int main() {
    nova::harden_math::TestContext ctx;
    nova::harden_math::RunCase(ctx, "MATH-H00 Foundation static library link check",
                               nova::harden_math::LinkFoundationCheck);
    nova::harden_math::RunVecRect2DTests(ctx);
    nova::harden_math::RunAffineParityTests(ctx);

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

    return (ctx.totalFailures == 0 && ctx.failedCases == 0 && ctx.leaksDetected == 0) ? 0 : 1;
}
