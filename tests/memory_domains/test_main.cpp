#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "foundation.hpp"
#include "test_harness.hpp"

#if defined(__EMSCRIPTEN__)
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define NOVA_MEMTEST_HAS_LSAN 1
#endif
#endif
#if !defined(NOVA_MEMTEST_HAS_LSAN) && defined(__SANITIZE_ADDRESS__)
#define NOVA_MEMTEST_HAS_LSAN 1
#endif
#endif

#if defined(NOVA_MEMTEST_HAS_LSAN)
#include <sanitizer/lsan_interface.h>
#endif

int main() {
    nova::memtest::TestContext context;

    // Prove nova_foundation static library symbol is linked and usable
    const char* versionTag = nova::FoundationVersionTag();
    context.BeginCase("LINK-00 foundation static library link");
    NOVA_MCHECK(context, versionTag != nullptr && strlen(versionTag) > 0);
    context.EndCase();

    nova::memtest::RunDomainAccountingSuite(context);
    nova::memtest::RunCapacityBoundariesSuite(context);
    nova::memtest::RunLedgerOrderSuite(context);
    nova::memtest::RunTrackedSessionSuite(context);
    nova::memtest::RunArenaAndLeaseSuite(context);
    nova::memtest::RunDeferredFenceSuite(context);
    nova::memtest::RunOomContainerSuite(context);

    const int rawLive = nova::memtest::TrackedElement::live;
    const uint64_t liveElements =
        (rawLive < 0) ? static_cast<uint64_t>(-static_cast<int64_t>(rawLive)) : static_cast<uint64_t>(rawLive);

    fflush(stdout);

#if defined(NOVA_MEMTEST_HAS_LSAN)
    __lsan_do_leak_check();
    const char* sanitizerTag = "asan+ubsan+lsan";
#else
    const char* sanitizerTag = "none";
#endif

    printf("SUMMARY cases=%llu failed_cases=%llu checks=%llu failures=%llu leaks=%llu ptr_bits=%u digest=%016llx sanitizer=%s\n",
           static_cast<unsigned long long>(context.cases),
           static_cast<unsigned long long>(context.failedCases),
           static_cast<unsigned long long>(context.checks),
           static_cast<unsigned long long>(context.failures),
           static_cast<unsigned long long>(liveElements),
           static_cast<unsigned>(sizeof(size_t) * 8u),
           static_cast<unsigned long long>(context.digest),
           nova::memtest::SafeLabel(sanitizerTag, "unknown"));
    fflush(stdout);

    return (context.failures == 0 && context.failedCases == 0 && rawLive == 0) ? 0 : 1;
}
