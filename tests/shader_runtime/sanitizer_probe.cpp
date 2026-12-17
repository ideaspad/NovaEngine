#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#if defined(NOVA_CHECK_UNDEFINED)
static int TriggerSignedOverflow(int x) { return x + 1; }
#endif

int main() {
#if defined(NOVA_CHECK_UNDEFINED)
    volatile int maxVal = 2147483647;
    const int res = TriggerSignedOverflow(maxVal);
    printf("ub=%d\n", res);
    return 0;
#elif defined(NOVA_CHECK_ADDRESS)
    volatile int idx = 16;
    uint8_t* buf = static_cast<uint8_t*>(malloc(16));
    if (buf == nullptr) {
        return 2;
    }
    buf[idx] = 0x5au;
    printf("asan=%u\n", static_cast<unsigned>(buf[0]));
    free(buf);
    return 0;
#elif defined(NOVA_CHECK_LEAK)
    void* leaked = malloc(128);
    if (leaked == nullptr) {
        return 2;
    }
    static_cast<volatile uint8_t*>(leaked)[0] = 0x42u;
    printf("lsan_alloc=%p\n", leaked);
    return 0;
#elif defined(NOVA_CHECK_CLEAN)
    uint8_t* buf = static_cast<uint8_t*>(malloc(16));
    if (buf == nullptr) {
        return 2;
    }
    buf[0] = 0x11u;
    const unsigned val = buf[0];
    free(buf);
    printf("clean=%u\n", val);
    return 0;
#else
#error "Define one of NOVA_CHECK_UNDEFINED, NOVA_CHECK_ADDRESS, NOVA_CHECK_LEAK, or NOVA_CHECK_CLEAN"
#endif
}
