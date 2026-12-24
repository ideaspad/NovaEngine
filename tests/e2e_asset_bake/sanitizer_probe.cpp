// Sanitizer detector self-check probe for tests/e2e_asset_bake/.
// Compiled and executed in isolation per sanitizer mode; never linked into test binaries.
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#if (defined(NOVA_CHECK_ADDRESS) + defined(NOVA_CHECK_UNDEFINED) + defined(NOVA_CHECK_CLEAN)) != 1
#error "Define exactly one of NOVA_CHECK_ADDRESS, NOVA_CHECK_UNDEFINED, or NOVA_CHECK_CLEAN"
#endif

#if defined(__GNUC__) || defined(__clang__)
#define NOVA_PROBE_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_PROBE_NOINLINE __declspec(noinline)
#else
#define NOVA_PROBE_NOINLINE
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
#endif

} // namespace

int main(int argc, char**) {
#if defined(NOVA_CHECK_ADDRESS)
    volatile int32_t* values = static_cast<int32_t*>(malloc(sizeof(int32_t)));
    if (values == nullptr) {
        fflush(stdout);
        fflush(stderr);
        return 2;
    }
    values[0] = 3;
    volatile size_t oobIndex = (argc > 0) ? static_cast<size_t>(1) : static_cast<size_t>(2);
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
#elif defined(NOVA_CHECK_CLEAN)
    volatile int32_t* values = static_cast<int32_t*>(malloc(sizeof(int32_t)));
    if (values == nullptr) {
        fflush(stdout);
        fflush(stderr);
        return 2;
    }
    const int32_t safeArg = (argc >= 0 && argc < 1000) ? static_cast<int32_t>(argc) : INT32_C(1);
    values[0] = safeArg + INT32_C(1);
    g_sink = values[0];
    free(const_cast<int32_t*>(values));
    fflush(stdout);
    fflush(stderr);
    return 0;
#endif
}
