// Isolated sanitizer detector self-check probe for tests/stress_wasm_oom/.
// Compiled and executed in isolation per sanitizer mode; never linked into stress binaries.
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#if (defined(NOVA_CHECK_ADDRESS) + defined(NOVA_CHECK_UNDEFINED) + defined(NOVA_CHECK_LEAK) + \
     defined(NOVA_CHECK_CLEAN)) != 1
#error "Define exactly one of NOVA_CHECK_ADDRESS, NOVA_CHECK_UNDEFINED, NOVA_CHECK_LEAK, or NOVA_CHECK_CLEAN"
#endif

#if defined(__GNUC__) || defined(__clang__)
#define NOVA_PROBE_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_PROBE_NOINLINE __declspec(noinline)
#else
#define NOVA_PROBE_NOINLINE
#endif

#if defined(__EMSCRIPTEN__) && defined(__has_feature)
#if __has_feature(address_sanitizer)
#include <sanitizer/lsan_interface.h>
#define NOVA_PROBE_HAS_LSAN 1
#endif
#endif

namespace {

volatile int32_t g_sink = 0;

#if defined(NOVA_CHECK_ADDRESS)
NOVA_PROBE_NOINLINE int32_t TriggerHeapOverflow(volatile int32_t* values, size_t oobIndex) {
    values[oobIndex] = 7;
    return values[oobIndex];
}
#elif defined(NOVA_CHECK_UNDEFINED)
NOVA_PROBE_NOINLINE int32_t TriggerSignedOverflow(int32_t value, int32_t delta) {
    return value + delta;
}
#elif defined(NOVA_CHECK_LEAK)
NOVA_PROBE_NOINLINE int32_t TriggerDeliberateLeak(int32_t seed) {
    volatile uint8_t* leaked = static_cast<uint8_t*>(malloc(128u));
    if (leaked == nullptr) {
        return -1;
    }
    leaked[0] = static_cast<uint8_t>(0x42u ^ static_cast<uint32_t>(seed & 0xFF));
    leaked[127] = 0x5Au;
    const int32_t tag = static_cast<int32_t>(leaked[0]) + static_cast<int32_t>(leaked[127]);
    leaked = nullptr;
    return tag;
}
#endif

} // namespace

int main(int argc, char**) {
#if defined(NOVA_CHECK_ADDRESS)
    volatile int32_t* values = static_cast<int32_t*>(malloc(sizeof(int32_t)));
    if (values == nullptr) {
        return 2;
    }
    values[0] = 3;
    const size_t oobIndex = (argc > 0) ? static_cast<size_t>(argc) : static_cast<size_t>(1);
    g_sink = TriggerHeapOverflow(values, oobIndex);
    printf("NOVA_SAN_PROBE_DEFECT_NOT_CAUGHT mode=address sink=%d\n", static_cast<int>(g_sink));
    fflush(stdout);
    fflush(stderr);
    free(const_cast<int32_t*>(values));
    return 0;
#elif defined(NOVA_CHECK_UNDEFINED)
    volatile int32_t value = INT32_MAX;
    volatile int32_t delta = (argc > 0) ? INT32_C(1) : INT32_C(2);
    g_sink = TriggerSignedOverflow(value, delta);
    printf("NOVA_SAN_PROBE_DEFECT_NOT_CAUGHT mode=undefined sink=%d\n", static_cast<int>(g_sink));
    fflush(stdout);
    fflush(stderr);
    return 0;
#elif defined(NOVA_CHECK_LEAK)
    const int32_t seed = (argc > 0 && argc < 1000) ? static_cast<int32_t>(argc) : INT32_C(1);
    const int32_t tag = TriggerDeliberateLeak(seed);
    if (tag < 0) {
        return 2;
    }
    g_sink = tag;
#if defined(NOVA_PROBE_HAS_LSAN)
    __lsan_do_leak_check();
#endif
    printf("NOVA_SAN_PROBE_DEFECT_NOT_CAUGHT mode=leak sink=%d\n", static_cast<int>(g_sink));
    fflush(stdout);
    fflush(stderr);
    return 0;
#elif defined(NOVA_CHECK_CLEAN)
    volatile int32_t* values = static_cast<int32_t*>(malloc(sizeof(int32_t)));
    if (values == nullptr) {
        return 2;
    }
    const int32_t safeArg = (argc >= 0 && argc < 1000) ? static_cast<int32_t>(argc) : INT32_C(1);
    values[0] = safeArg + INT32_C(1);
    g_sink = values[0];
    free(const_cast<int32_t*>(values));
#if defined(NOVA_PROBE_HAS_LSAN)
    __lsan_do_leak_check();
#endif
    fflush(stdout);
    fflush(stderr);
    return 0;
#endif
}
