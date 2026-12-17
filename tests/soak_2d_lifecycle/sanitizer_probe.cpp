#include <stdint.h>
#include <stdlib.h>

#if defined(NOVA_CHECK_UNDEFINED)
int main() {
    volatile int32_t value = INT32_MAX;
    volatile int32_t overflowed = value + 1;
    return overflowed == 0 ? 1 : 0;
}
#elif defined(NOVA_CHECK_ADDRESS)
int main() {
    volatile uint8_t* buf = static_cast<uint8_t*>(malloc(8));
    if (buf == nullptr) {
        return 2;
    }
    buf[0] = 1u;
    volatile uint8_t oob = buf[16];
    free(const_cast<uint8_t*>(buf));
    return oob == 0xAAu ? 1 : 0;
}
#elif defined(NOVA_CHECK_LEAK)
#if defined(__EMSCRIPTEN__)
#include <sanitizer/lsan_interface.h>
#endif
static void TriggerLeak() {
    volatile uint8_t* leaked = static_cast<uint8_t*>(malloc(128));
    if (leaked != nullptr) {
        leaked[0] = 0x5Au;
    }
}
int main() {
    TriggerLeak();
#if defined(__EMSCRIPTEN__)
    __lsan_do_leak_check();
#endif
    return 0;
}
#else
int main() {
    volatile int32_t value = 42;
    return value == 42 ? 0 : 1;
}
#endif
