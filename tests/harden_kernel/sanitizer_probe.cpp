#include <limits.h>
#include <stdio.h>
#include <stdlib.h>

namespace {
volatile int g_sink = 0;
} // namespace

int main() {
#if defined(NOVA_CHECK_UNDEFINED)
    volatile int maxVal = INT_MAX;
    int overflowed = maxVal + 1;
    g_sink = overflowed;
    printf("UB_NOT_CAUGHT %d\n", static_cast<int>(g_sink));
    return 0;
#elif defined(NOVA_CHECK_ADDRESS)
    volatile size_t count = 8;
    int* buf = static_cast<int*>(malloc(count * sizeof(int)));
    if (!buf) {
        return 2;
    }
    buf[count] = 42;
    g_sink = buf[count];
    free(buf);
    printf("ASAN_NOT_CAUGHT %d\n", static_cast<int>(g_sink));
    return 0;
#else
    volatile int a = 12;
    volatile int b = 30;
    g_sink = a + b;
    printf("CLEAN_OK %d\n", static_cast<int>(g_sink));
    return 0;
#endif
}
