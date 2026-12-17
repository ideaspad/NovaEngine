#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

// Minimal zero-STL sanitizer liveness probe (ADR-0012).
// Compiled separately with -DNOVA_CHECK_UNDEFINED, -DNOVA_CHECK_ADDRESS,
// or -DNOVA_CHECK_CLEAN to prove sanitizer instrumentation is active.

int main() {
#if defined(NOVA_CHECK_UNDEFINED)
    volatile int value = INT32_MAX;
    volatile int overflowed = value + 1;
    printf("UNEXPECTED_UB_PASS %d\n", overflowed);
    return 0;
#elif defined(NOVA_CHECK_ADDRESS)
    char* buffer = static_cast<char*>(malloc(8));
    if (buffer == nullptr) {
        return 2;
    }
    volatile size_t index = 16;
    buffer[0] = 'A';
    buffer[index] = 'Z';
    printf("UNEXPECTED_ASAN_PASS %d\n", static_cast<int>(buffer[0]));
    free(buffer);
    return 0;
#elif defined(NOVA_CHECK_CLEAN)
    char* buffer = static_cast<char*>(malloc(8));
    if (buffer == nullptr) {
        return 2;
    }
    buffer[0] = 'A';
    buffer[7] = 'Z';
    const int sum = static_cast<int>(buffer[0]) + static_cast<int>(buffer[7]);
    free(buffer);
    printf("CLEAN_PROBE_OK %d\n", sum);
    return 0;
#else
#error "Define NOVA_CHECK_UNDEFINED, NOVA_CHECK_ADDRESS, or NOVA_CHECK_CLEAN"
#endif
}
