#include "stress_harness.hpp"

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if !defined(__EMSCRIPTEN__)
#error "ADR-0021: nova_stress_wasm_oom requires Emscripten wasm32"
#endif

static_assert(sizeof(void*) == 4u, "nova_stress_wasm_oom requires 32-bit wasm32 pointers");

#if defined(__EMSCRIPTEN__) && defined(__has_feature)
#if __has_feature(address_sanitizer)
#include <sanitizer/lsan_interface.h>
#define NOVA_STRESS_HAS_ASAN 1
extern "C" const char* __asan_default_options() {
    return "allocator_may_return_null=1:detect_leaks=1";
}
#endif
#endif

int main() {
    using namespace nova::stress_oom;

    bool counterOverflow = false;
    uint64_t totalChecks = 0u;
    uint64_t totalFailures = 0u;
    uint64_t totalInjected = 0u;
    uint64_t totalRecoveries = 0u;
    uint64_t leakScenarios = 0u;

    const bool harnessSelfTestOk = VerifyHarnessSelfTest();
    if (!harnessSelfTestOk) {
        fprintf(stderr, "[FAIL] stress_harness self-test failed\n");
        totalFailures = SaturatingIncU64(totalFailures, &counterOverflow);
    }

    const ScenarioReport reports[] = {
        RunS1AssetOomHydration(),
        RunS3SceneOomRollback(),
        RunS4VfxOomPressure(),
        RunS7CrossSubsystemEndurance(),
    };
    constexpr size_t kScenarioCount = sizeof(reports) / sizeof(reports[0]);
    static_assert(kScenarioCount == 4u, "Expected 4 stress_wasm_oom scenarios");

    StreamHasher overall;

    for (size_t i = 0u; i < kScenarioCount; ++i) {
        const ScenarioReport& r = reports[i];
        const char* safeName = r.HasValidName() ? r.name : "<unnamed>";
        bool duplicateName = false;
        if (r.HasValidName()) {
            for (size_t prev = 0u; prev < i; ++prev) {
                if (reports[prev].HasValidName() && strcmp(reports[prev].name, r.name) == 0) {
                    duplicateName = true;
                    break;
                }
            }
        }

        const bool scenarioPassed = r.Passed() && !duplicateName;
        uint64_t effectiveFailures = r.failures;
        if (!scenarioPassed && effectiveFailures == 0u) {
            fprintf(stderr,
                    "[FAIL] %s metadata/invariant check failed (valid_name=%d dup=%d checks=%" PRIu64
                    " injected=%" PRIu64 " recoveries=%" PRIu64 " zero_leak=%d digest=%016" PRIx64 ")\n",
                    safeName, r.HasValidName() ? 1 : 0, duplicateName ? 1 : 0, r.checks, r.injectedFaults,
                    r.recoveries, r.zeroLeak ? 1 : 0, r.digest);
            effectiveFailures = SaturatingIncU64(effectiveFailures, &counterOverflow);
        }

        totalChecks = SaturatingAddU64(totalChecks, r.checks, &counterOverflow);
        totalFailures = SaturatingAddU64(totalFailures, effectiveFailures, &counterOverflow);
        totalInjected = SaturatingAddU64(totalInjected, r.injectedFaults, &counterOverflow);
        totalRecoveries = SaturatingAddU64(totalRecoveries, r.recoveries, &counterOverflow);
        if (!r.zeroLeak) {
            leakScenarios = SaturatingIncU64(leakScenarios, &counterOverflow);
        }

        overall.MixString(safeName);
        overall.MixU64(r.digest);
        overall.MixU64(r.checks);
        overall.MixU64(effectiveFailures);
        overall.MixU64(r.injectedFaults);
        overall.MixU64(r.recoveries);
        overall.MixBool(r.zeroLeak);

        printf("SCENARIO %s status=%s checks=%" PRIu64 " failures=%" PRIu64 " injected=%" PRIu64
               " recoveries=%" PRIu64 " leaks=%d digest=%016" PRIx64 "\n",
               safeName, scenarioPassed ? "PASS" : "FAIL", r.checks, effectiveFailures, r.injectedFaults,
               r.recoveries, r.zeroLeak ? 0 : 1, r.digest);
    }

    if (counterOverflow || !overall.IsClean()) {
        fprintf(stderr, "[FAIL] aggregate counter overflow or hasher violation detected\n");
        totalFailures = SaturatingIncU64(totalFailures);
    }

    constexpr bool kIsSanitizerBuild =
#if defined(NOVA_STRESS_HAS_ASAN)
        true;
#else
        false;
#endif

    const LinearCapProbeReport capProbe = RunLinearMemoryCapProbe();
    const bool capOk = capProbe.Passed(kIsSanitizerBuild);
    if (!capOk) {
        fprintf(stderr, "[FAIL] linear cap probe failed (huge=%d blocks=%u recovered=%d zero_leak=%d)\n",
                capProbe.hugeRejected ? 1 : 0, capProbe.exhaustedBlocks, capProbe.recoveredAfterExhaust ? 1 : 0,
                capProbe.zeroLeak ? 1 : 0);
        totalFailures = SaturatingIncU64(totalFailures);
    }

    // Target-specific diagnostic line (excluded from cross-config parity comparison).
    const char* targetTag = kIsSanitizerBuild ? "wasm32_asan_ubsan_lsan" : "wasm32_capped_release";

    printf("TARGET_CAP_PROBE target=%s ptr_bits=%u huge_rejected=%d exhausted_1mib=%u recovered=%d leaks=%d\n",
           targetTag, static_cast<unsigned>(sizeof(void*) * 8u), capProbe.hugeRejected ? 1 : 0,
           capProbe.exhaustedBlocks, capProbe.recoveredAfterExhaust ? 1 : 0, capProbe.zeroLeak ? 0 : 1);

#if defined(NOVA_STRESS_HAS_ASAN)
    fflush(stdout);
    fflush(stderr);
    __lsan_do_leak_check();
    printf("SANITIZER_LSAN_CHECK status=CLEAN\n");
#endif

    printf("STRESS_WASM_OOM_SUMMARY scenarios=%u checks=%" PRIu64 " failures=%" PRIu64 " injected=%" PRIu64
           " recoveries=%" PRIu64 " leaks=%" PRIu64 " digest=%016" PRIx64 "\n",
           static_cast<unsigned>(kScenarioCount), totalChecks, totalFailures, totalInjected, totalRecoveries,
           leakScenarios, overall.Value());

    fflush(stdout);
    fflush(stderr);

    const bool ok = harnessSelfTestOk && !counterOverflow && overall.IsClean() && capOk && totalFailures == 0u &&
                    leakScenarios == 0u;
    return ok ? 0 : 1;
}
