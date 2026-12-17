#include <stdint.h>
#include <stdlib.h>

#if defined(NOVA_CHECK_UNDEFINED)
int main() {
    volatile int32_t x = 2147483647;
    volatile int32_t y = x + 1;
    return y == 0 ? 0 : 1;
}
#elif defined(NOVA_CHECK_ADDRESS)
int main() {
    volatile uint8_t* buf = static_cast<uint8_t*>(malloc(8));
    if (buf == nullptr) {
        return 2;
    }
    buf[8] = 0x5Au;
    const uint8_t v = buf[0];
    free(const_cast<uint8_t*>(buf));
    return v == 0xFFu ? 1 : 0;
}
#else
int main() {
    volatile int32_t x = 42;
    return x == 42 ? 0 : 1;
}
#endif
