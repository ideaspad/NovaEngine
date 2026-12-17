// Sanitizer detector self-check probe for tests/harden_containers/.
// Compiled and executed in isolation per sanitizer mode; never linked into test binaries.
#include <stdint.h>
#include <stdlib.h>

int main(int argc, char**) {
#if defined(NOVA_CHECK_ADDRESS)
    volatile int* values = static_cast<int*>(malloc(sizeof(int)));
    if (values == nullptr) {
        return 2;
    }
    values[argc] = 7;
    free(const_cast<int*>(values));
#elif defined(NOVA_CHECK_UNDEFINED)
    volatile int32_t value = INT32_MAX;
    volatile int32_t overflow = value + argc;
    (void)overflow;
#else
    volatile int32_t safe = argc;
    (void)safe;
#endif
    return 0;
}
