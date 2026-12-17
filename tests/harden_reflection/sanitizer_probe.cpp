#include <limits.h>
#include <stdint.h>
#include <stdlib.h>

int main() {
#if defined(NOVA_CHECK_UNDEFINED)
    volatile int value = INT_MAX;
    volatile int overflowed = value + 1;
    return overflowed == 0 ? 0 : 0;
#elif defined(NOVA_CHECK_ADDRESS)
    volatile unsigned char* buffer = static_cast<volatile unsigned char*>(malloc(8));
    if (buffer == nullptr) {
        return 2;
    }
    buffer[8] = 0x5Au;
    const unsigned char readBack = buffer[8];
    free(const_cast<unsigned char*>(buffer));
    return readBack == 0 ? 1 : 0;
#elif defined(NOVA_CHECK_CLEAN)
    volatile unsigned char* buffer = static_cast<volatile unsigned char*>(malloc(8));
    if (buffer == nullptr) {
        return 2;
    }
    buffer[0] = 0x2Au;
    const int ok = (buffer[0] == 0x2Au) ? 0 : 1;
    free(const_cast<unsigned char*>(buffer));
    return ok;
#else
#error "Define NOVA_CHECK_UNDEFINED, NOVA_CHECK_ADDRESS, or NOVA_CHECK_CLEAN"
#endif
}
