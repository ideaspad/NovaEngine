#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int main(void) {
#if defined(NOVA_CHECK_UNDEFINED)
    volatile int x = INT_MAX;
    volatile int y = x + 1;
    printf("UNEXPECTED_UB_PASS %d\n", y);
    return 0;
#elif defined(NOVA_CHECK_ADDRESS)
    volatile uint8_t* p = static_cast<volatile uint8_t*>(malloc(8));
    if (!p) {
        return 2;
    }
    p[8] = 0x5Au;
    volatile uint8_t v = p[8];
    free(const_cast<uint8_t*>(p));
    printf("UNEXPECTED_ASAN_PASS %u\n", unsigned(v));
    return 0;
#elif defined(NOVA_CHECK_CLEAN)
    volatile int x = 4096;
    volatile int y = x + 1;
    uint8_t* p = static_cast<uint8_t*>(malloc(16));
    if (!p) {
        return 2;
    }
    p[0] = uint8_t(y & 0xFF);
    p[15] = 0xA5u;
    const unsigned sum = unsigned(p[0]) + unsigned(p[15]);
    free(p);
    printf("CLEAN_PROBE_OK sum=%u\n", sum);
    return 0;
#else
#error "Define NOVA_CHECK_UNDEFINED, NOVA_CHECK_ADDRESS, or NOVA_CHECK_CLEAN"
#endif
}
