#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#if defined(NOVA_CHECK_LEAK) && defined(__EMSCRIPTEN__) && defined(__has_feature)
#if __has_feature(address_sanitizer)
#include <sanitizer/lsan_interface.h>
#endif
#endif

int main(int argc, char** argv) {
    (void)argv;
#if defined(NOVA_CHECK_UNDEFINED)
    volatile int32_t x = INT32_MAX;
    volatile int32_t y = x + argc;
    printf("ub=%d\n", int(y));
    return 0;
#elif defined(NOVA_CHECK_ADDRESS)
    volatile int* values = static_cast<int*>(malloc(sizeof(int)));
    if (!values) {
        return 2;
    }
    values[argc] = 42;
    int out = values[argc];
    free(const_cast<int*>(values));
    printf("oob=%d\n", out);
    return 0;
#elif defined(NOVA_CHECK_LEAK)
    volatile uint8_t* leaked = static_cast<uint8_t*>(malloc(128u));
    if (!leaked) {
        return 2;
    }
    leaked[0] = static_cast<uint8_t>(argc);
    printf("leaked_first=%u\n", static_cast<unsigned>(leaked[0]));
#if defined(__EMSCRIPTEN__) && defined(__has_feature)
#if __has_feature(address_sanitizer)
    __lsan_do_leak_check();
#endif
#endif
    return 0;
#elif defined(NOVA_CHECK_CLEAN)
    volatile int* values = static_cast<int*>(malloc(sizeof(int) * 2u));
    if (!values) {
        return 2;
    }
    values[0] = argc;
    values[1] = values[0] + 1;
    int out = values[1];
    free(const_cast<int*>(values));
    printf("clean=%d\n", out);
    return 0;
#else
#error "Define NOVA_CHECK_UNDEFINED, NOVA_CHECK_ADDRESS, NOVA_CHECK_LEAK, or NOVA_CHECK_CLEAN"
#endif
}
