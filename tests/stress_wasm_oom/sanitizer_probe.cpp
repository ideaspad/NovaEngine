// Isolated sanitizer detector self-check probe for tests/stress_wasm_oom/.
// Compiled and executed in isolation per sanitizer mode; never linked into stress binaries.
#include <stdint.h>
#include <stdlib.h>

#if defined(__EMSCRIPTEN__) && defined(__has_feature)
#if __has_feature(address_sanitizer)
#include <sanitizer/lsan_interface.h>
#define NOVA_PROBE_HAS_LSAN 1
#endif
#endif

#if defined(NOVA_CHECK_LEAK)
static volatile uintptr_t g_sink = 0u;

static void TriggerDeliberateLeak(void) {
    void* leaked = malloc(128u);
    if (leaked != nullptr) {
        static_cast<volatile uint8_t*>(leaked)[0] = 0x5Au;
        g_sink = reinterpret_cast<uintptr_t>(leaked) & static_cast<uintptr_t>(0xFFu);
    }
}
#endif

int main(int argc, char**) {
#if defined(NOVA_CHECK_ADDRESS)
    volatile int* values = static_cast<int*>(malloc(sizeof(int)));
    if (values == nullptr) {
        return 2;
    }
    values[argc] = 7;
    free(const_cast<int*>(values));
#elif defined(NOVA_CHECK_UNDEFINED)
    volatile int32_t value = INT32_MAX;
    volatile int32_t overflow = value + argc;
    (void)overflow;
#elif defined(NOVA_CHECK_LEAK)
    (void)argc;
    TriggerDeliberateLeak();
#if defined(NOVA_PROBE_HAS_LSAN)
    __lsan_do_leak_check();
#endif
#else
    volatile int32_t safe = argc;
    (void)safe;
#if defined(NOVA_PROBE_HAS_LSAN)
    __lsan_do_leak_check();
#endif
#endif
    return 0;
}
