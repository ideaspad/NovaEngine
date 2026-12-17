#include "stress_harness.hpp"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>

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

    const ScenarioReport reports[] = {
        RunS1AssetOomHydration(),
        RunS3SceneOomRollback(),
        RunS4VfxOomPressure(),
        RunS7CrossSubsystemEndurance(),
    };

    StreamHasher overall;
    uint64_t totalChecks = 0u;
    uint64_t totalFailures = 0u;
    uint64_t totalInjected = 0u;
    uint64_t totalRecoveries = 0u;
    uint64_t leakScenarios = 0u;

    for (const ScenarioReport& r : reports) {
        totalChecks += r.checks;
        totalFailures += r.failures;
        totalInjected += r.injectedFaults;
        totalRecoveries += r.recoveries;
        if (!r.zeroLeak) {
            ++leakScenarios;
        }
        overall.MixU64(r.digest);
        overall.MixU64(r.checks);
        overall.MixU64(r.failures);
        overall.MixU64(r.recoveries);

        printf("SCENARIO %s status=%s checks=%" PRIu64 " failures=%" PRIu64 " injected=%" PRIu64
               " recoveries=%" PRIu64 " leaks=%d digest=%016" PRIx64 "\n",
               r.name, (r.failures == 0u && r.zeroLeak) ? "PASS" : "FAIL", r.checks, r.failures, r.injectedFaults,
               r.recoveries, r.zeroLeak ? 0 : 1, r.digest);
    }

    const LinearCapProbeReport capProbe = RunLinearMemoryCapProbe();
    const bool capOk = capProbe.hugeRejected && capProbe.recoveredAfterExhaust && capProbe.zeroLeak;
    if (!capOk) {
        ++totalFailures;
    }

    // Target-specific diagnostic line (excluded from cross-config parity comparison).
#if !defined(__EMSCRIPTEN__)
#error "ADR-0021: nova_stress_wasm_oom requires Emscripten wasm32"
#endif
    const char* targetTag =
#if defined(NOVA_STRESS_HAS_ASAN)
        "wasm32_asan_ubsan_lsan";
#else
        "wasm32_capped_release";
#endif

    printf("TARGET_CAP_PROBE target=%s ptr_bits=%u huge_rejected=%d exhausted_1mib=%u recovered=%d leaks=%d\n",
           targetTag, static_cast<unsigned>(sizeof(void*) * 8u), capProbe.hugeRejected ? 1 : 0,
           capProbe.exhaustedBlocks, capProbe.recoveredAfterExhaust ? 1 : 0, capProbe.zeroLeak ? 0 : 1);

#if defined(NOVA_STRESS_HAS_ASAN)
    __lsan_do_leak_check();
    printf("SANITIZER_LSAN_CHECK status=CLEAN\n");
#endif

    printf("STRESS_WASM_OOM_SUMMARY scenarios=4 checks=%" PRIu64 " failures=%" PRIu64 " injected=%" PRIu64
           " recoveries=%" PRIu64 " leaks=%" PRIu64 " digest=%016" PRIx64 "\n",
           totalChecks, totalFailures, totalInjected, totalRecoveries, leakScenarios, overall.Value());

    return (totalFailures == 0u && leakScenarios == 0u) ? 0 : 1;
}
