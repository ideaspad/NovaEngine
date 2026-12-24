// Sanitizer live-detection probe for tests/check02_asset_evict/.
// Compiled in isolation per sanitizer profile (UBSan / ASan / Clean) under strict zero-STL (ADR-0012).
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(NOVA_CHECK_UNDEFINED)
#define NOVA_CHECK_UNDEFINED_FLAG 1
#else
#define NOVA_CHECK_UNDEFINED_FLAG 0
#endif

#if defined(NOVA_CHECK_ADDRESS)
#define NOVA_CHECK_ADDRESS_FLAG 1
#else
#define NOVA_CHECK_ADDRESS_FLAG 0
#endif

#if defined(NOVA_CHECK_CLEAN)
#define NOVA_CHECK_CLEAN_FLAG 1
#else
#define NOVA_CHECK_CLEAN_FLAG 0
#endif

#if (NOVA_CHECK_UNDEFINED_FLAG + NOVA_CHECK_ADDRESS_FLAG + NOVA_CHECK_CLEAN_FLAG) != 1
#error "Define exactly one of NOVA_CHECK_UNDEFINED, NOVA_CHECK_ADDRESS, or NOVA_CHECK_CLEAN"
#endif

namespace {

#if defined(__GNUC__) || defined(__clang__)
#define NOVA_PROBE_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_PROBE_NOINLINE __declspec(noinline)
#else
#define NOVA_PROBE_NOINLINE
#endif

#if defined(NOVA_CHECK_UNDEFINED)
NOVA_PROBE_NOINLINE int TriggerSignedOverflow(int lhs, int rhs) {
    return lhs + rhs;
}

NOVA_PROBE_NOINLINE int TriggerBadShift(int value, int shift) {
    return value << shift;
}

NOVA_PROBE_NOINLINE int TriggerNullLoad(const int* ptr) {
    return *ptr;
}
#elif defined(NOVA_CHECK_ADDRESS)
NOVA_PROBE_NOINLINE uint8_t* AllocateHeapBuffer(size_t sizeBytes) {
    return static_cast<uint8_t*>(malloc(sizeBytes));
}

NOVA_PROBE_NOINLINE uint8_t TriggerHeapBufferOverflow(volatile uint8_t* buffer, size_t oobIndex) {
    buffer[oobIndex] = 0x5Au;
    return buffer[oobIndex];
}

NOVA_PROBE_NOINLINE void ReleaseHeapBuffer(void* buffer) {
    free(buffer);
}

NOVA_PROBE_NOINLINE uint8_t TriggerHeapUseAfterFree(volatile uint8_t* buffer) {
    buffer[0] = 0xA5u;
    return buffer[0];
}
#elif defined(NOVA_CHECK_CLEAN)
NOVA_PROBE_NOINLINE int SafeAdd(int lhs, int rhs) {
    return lhs + rhs;
}

NOVA_PROBE_NOINLINE uint32_t SafeShiftLeft(uint32_t value, uint32_t shift) {
    return value << shift;
}

NOVA_PROBE_NOINLINE uint8_t* AllocateCleanBuffer(size_t sizeBytes) {
    return static_cast<uint8_t*>(malloc(sizeBytes));
}
#endif

} // namespace

int main(int argc, char** argv) {
    const char* const mode = (argc > 1 && argv != nullptr && argv[1] != nullptr) ? argv[1] : "";

#if defined(NOVA_CHECK_UNDEFINED)
    if (mode[0] == '\0' || strcmp(mode, "overflow") == 0) {
        volatile int x = INT_MAX;
        volatile int delta = (argc > 0) ? 1 : 2;
        const int y = TriggerSignedOverflow(x, delta);
        printf("UNEXPECTED_UB_PASS mode=overflow val=%d\n", y);
        return 0;
    }
    if (strcmp(mode, "shift") == 0) {
        volatile int base = 1;
        volatile int shift = 32;
        const int y = TriggerBadShift(base, shift);
        printf("UNEXPECTED_UB_PASS mode=shift val=%d\n", y);
        return 0;
    }
    if (strcmp(mode, "null") == 0) {
        const int* volatile ptr = nullptr;
        const int y = TriggerNullLoad(ptr);
        printf("UNEXPECTED_UB_PASS mode=null val=%d\n", y);
        return 0;
    }
    printf("UNKNOWN_UB_PROBE_MODE %s\n", mode);
    return 3;
#elif defined(NOVA_CHECK_ADDRESS)
    if (mode[0] == '\0' || strcmp(mode, "hbo") == 0) {
        constexpr size_t kAllocSize = 8u;
        uint8_t* const raw = AllocateHeapBuffer(kAllocSize);
        if (raw == nullptr) {
            return 2;
        }
        volatile size_t oobIndex = (argc > 0) ? kAllocSize : (kAllocSize + 1u);
        const uint8_t v = TriggerHeapBufferOverflow(raw, oobIndex);
        ReleaseHeapBuffer(raw);
        printf("UNEXPECTED_ASAN_PASS mode=hbo val=%u\n", static_cast<unsigned>(v));
        return 0;
    }
    if (strcmp(mode, "uaf") == 0) {
        constexpr size_t kAllocSize = 16u;
        uint8_t* const raw = AllocateHeapBuffer(kAllocSize);
        if (raw == nullptr) {
            return 2;
        }
        raw[0] = 0x11u;
        ReleaseHeapBuffer(raw);
        const uint8_t v = TriggerHeapUseAfterFree(raw);
        printf("UNEXPECTED_ASAN_PASS mode=uaf val=%u\n", static_cast<unsigned>(v));
        return 0;
    }
    if (strcmp(mode, "leak") == 0) {
        constexpr size_t kLeakSize = 64u;
        volatile uint8_t* const raw = AllocateHeapBuffer(kLeakSize);
        if (raw == nullptr) {
            return 2;
        }
        raw[0] = 0x5Au;
        raw[kLeakSize - 1u] = static_cast<uint8_t>(argc & 0xFF);
        printf("UNEXPECTED_LSAN_PASS mode=leak byte0=%u\n", static_cast<unsigned>(raw[0]));
        return 0;
    }
    printf("UNKNOWN_ASAN_PROBE_MODE %s\n", mode);
    return 3;
#elif defined(NOVA_CHECK_CLEAN)
    if (mode[0] != '\0' && strcmp(mode, "clean") != 0) {
        printf("UNKNOWN_CLEAN_PROBE_MODE %s\n", mode);
        return 3;
    }
    volatile int x = 4096;
    volatile int delta = (argc > 0) ? 1 : 0;
    const int y = SafeAdd(x, delta);
    const uint32_t shifted = SafeShiftLeft(1u, 4u);
    constexpr size_t kCleanSize = 16u;
    uint8_t* const p = AllocateCleanBuffer(kCleanSize);
    if (p == nullptr) {
        return 2;
    }
    p[0] = static_cast<uint8_t>(y & 0xFF);
    p[kCleanSize / 2u] = static_cast<uint8_t>(shifted & 0xFFu);
    p[kCleanSize - 1u] = 0xA5u;
    const unsigned sum = static_cast<unsigned>(p[0]) +
                         static_cast<unsigned>(p[kCleanSize / 2u]) +
                         static_cast<unsigned>(p[kCleanSize - 1u]);
    free(p);
    printf("CLEAN_PROBE_OK sum=%u\n", sum);
    return 0;
#endif
}
