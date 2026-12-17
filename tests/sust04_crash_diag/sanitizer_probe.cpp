#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

// Minimal zero-STL sanitizer liveness probe (ADR-0012).
// Verifies UBSan, ASan, and LSan are genuinely active before trusting clean runs.
int main() {
#if defined(NOVA_CHECK_UNDEFINED)
    volatile int32_t x = 2147483647;
    volatile int32_t y = x + 1;
    printf("ub=%d\n", static_cast<int>(y));
    return 0;
#elif defined(NOVA_CHECK_ADDRESS)
    volatile char* buf = static_cast<volatile char*>(malloc(16u));
    if (buf == nullptr) {
        return 2;
    }
    buf[24] = 42;
    const int v = static_cast<int>(buf[24]);
    free(const_cast<char*>(buf));
    printf("asan=%d\n", v);
    return 0;
#elif defined(NOVA_CHECK_LEAK)
    volatile char* leaked = static_cast<volatile char*>(malloc(128u));
    if (leaked == nullptr) {
        return 2;
    }
    leaked[0] = 7;
    const int v = static_cast<int>(leaked[0]);
    leaked = nullptr;
    printf("lsan=leaked(%d)\n", v);
    return 0;
#else
    volatile int32_t a = 123;
    volatile int32_t b = 456;
    void* buf = malloc(32u);
    if (buf == nullptr) {
        return 2;
    }
    free(buf);
    printf("clean=%d\n", static_cast<int>(a + b));
    return 0;
#endif
}
