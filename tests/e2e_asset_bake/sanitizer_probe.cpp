#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int main() {
#if defined(NOVA_CHECK_UNDEFINED)
    volatile int x = 2147483647;
    volatile int y = x + 1;
    printf("ub=%d\n", y);
    return 0;
#elif defined(NOVA_CHECK_ADDRESS)
    volatile uint8_t* buf = static_cast<volatile uint8_t*>(malloc(4));
    if (!buf) {
        return 2;
    }
    buf[4] = 0xABu;
    printf("oob=%u\n", unsigned(buf[4]));
    free(const_cast<uint8_t*>(buf));
    return 0;
#else
    volatile int a = 40;
    volatile int b = 2;
    printf("clean=%d\n", a + b);
    return 0;
#endif
}
