#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "foundation.hpp"

namespace {

#if defined(__GNUC__) || defined(__clang__)
#define SUST01_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define SUST01_NOINLINE __declspec(noinline)
#else
#define SUST01_NOINLINE
#endif

volatile int g_sinkInt = 0;
volatile uint8_t g_sinkU8 = 0u;

SUST01_NOINLINE int TriggerSignedOverflow(int a, int b) {
    return a + b;
}

SUST01_NOINLINE int TriggerBadShift(int base, int shift) {
    return base << shift;
}

SUST01_NOINLINE int TriggerNullDeref(const int* ptr) {
    return *ptr;
}

SUST01_NOINLINE uint8_t TriggerHeapOverflow(volatile uint8_t* ptr, size_t idx) {
    ptr[idx] = 0x5Au;
    return ptr[idx];
}

SUST01_NOINLINE void ReleaseRaw(void* ptr) {
    free(ptr);
}

SUST01_NOINLINE uint8_t TriggerUseAfterFree(volatile uint8_t* ptr) {
    ptr[0] = 0xA5u;
    return ptr[0];
}

SUST01_NOINLINE int AllocateAndDropLeak(uint8_t tag, uint8_t& outFirstByte) {
    volatile uint8_t* leaked = static_cast<uint8_t*>(malloc(128u));
    if (leaked == nullptr) {
        return 2;
    }
    leaked[0] = 0x5Au;
    leaked[127] = tag;
    outFirstByte = leaked[0];
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    const char* mode = (argc > 1 && argv != nullptr && argv[1] != nullptr) ? argv[1] : "clean";

    if (strcmp(mode, "clean") == 0) {
        nova::HeapAllocator heap;
        {
            nova::Array<int> arr(heap.Context());
            if (!arr.Reserve(8u)) {
                return 2;
            }
            for (int i = 0; i < 8; ++i) {
                if (!arr.TryPushBack(i * 3 + 1)) {
                    return 3;
                }
            }
            nova::String str(heap.Context());
            if (!str.TryAssign(nova::StringView("sust01-probe"))) {
                return 4;
            }
            if (!str.TryAppend(str.View())) {
                return 5;
            }
            if (str.Size() != 24u) {
                return 6;
            }
        }
        const bool clean = (heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u &&
                            heap.InvalidDeallocationCount() == 0u &&
                            heap.CrossContextDeallocationCount() == 0u);
        printf("SUST01_SAN_PROBE mode=clean ok=%d leaks=%llu\n", clean ? 1 : 0,
               static_cast<unsigned long long>(heap.ActiveCount()));
        fflush(stdout);
        return clean ? 0 : 7;
    }

    if (strcmp(mode, "ub_overflow") == 0) {
        volatile int a = INT_MAX;
        volatile int b = (argc > 0) ? 1 : 2;
        const int r = TriggerSignedOverflow(a, b);
        g_sinkInt = r;
        printf("SUST01_DEFECT_NOT_CAUGHT mode=ub_overflow val=%d\n", r);
        fflush(stdout);
        return 0;
    }

    if (strcmp(mode, "ub_shift") == 0) {
        volatile int base = 1;
        volatile int shift = static_cast<int>(sizeof(int) * static_cast<size_t>(CHAR_BIT));
        const int r = TriggerBadShift(base, shift);
        g_sinkInt = r;
        printf("SUST01_DEFECT_NOT_CAUGHT mode=ub_shift val=%d\n", r);
        fflush(stdout);
        return 0;
    }

    if (strcmp(mode, "ub_null") == 0) {
        const int* volatile p = nullptr;
        const int r = TriggerNullDeref(p);
        g_sinkInt = r;
        printf("SUST01_DEFECT_NOT_CAUGHT mode=ub_null val=%d\n", r);
        fflush(stdout);
        return 0;
    }

    if (strcmp(mode, "asan_hbo") == 0) {
        volatile uint8_t* buf = static_cast<uint8_t*>(malloc(32u));
        if (buf == nullptr) {
            return 2;
        }
        const size_t safeArgc = (argc >= 2) ? static_cast<size_t>(argc) : static_cast<size_t>(2);
        volatile size_t oobIdx = safeArgc + 30u;
        const uint8_t v = TriggerHeapOverflow(buf, oobIdx);
        g_sinkU8 = v;
        printf("SUST01_DEFECT_NOT_CAUGHT mode=asan_hbo val=%u\n", static_cast<unsigned>(v));
        fflush(stdout);
        ReleaseRaw(const_cast<uint8_t*>(buf));
        return 0;
    }

    if (strcmp(mode, "asan_uaf") == 0) {
        volatile uint8_t* buf = static_cast<uint8_t*>(malloc(64u));
        if (buf == nullptr) {
            return 2;
        }
        buf[0] = 7u;
        ReleaseRaw(const_cast<uint8_t*>(buf));
        const uint8_t v = TriggerUseAfterFree(buf);
        g_sinkU8 = v;
        printf("SUST01_DEFECT_NOT_CAUGHT mode=asan_uaf val=%u\n", static_cast<unsigned>(v));
        fflush(stdout);
        return 0;
    }

    if (strcmp(mode, "asan_nova_uaf") == 0) {
        nova::HeapAllocator heap;
        void* raw = heap.Allocate(64u, 16u);
        if (raw == nullptr) {
            return 2;
        }
        volatile uint8_t* bytes = static_cast<uint8_t*>(raw);
        bytes[0] = 11u;
        if (!heap.Deallocate(raw, 64u, 16u)) {
            return 3;
        }
        const uint8_t v = TriggerUseAfterFree(bytes);
        g_sinkU8 = v;
        printf("SUST01_DEFECT_NOT_CAUGHT mode=asan_nova_uaf val=%u\n", static_cast<unsigned>(v));
        fflush(stdout);
        return 0;
    }

    if (strcmp(mode, "lsan_leak") == 0) {
        uint8_t firstByte = 0u;
        const int rc = AllocateAndDropLeak(static_cast<uint8_t>(argc & 0xFF), firstByte);
        if (rc != 0) {
            return rc;
        }
        g_sinkU8 = firstByte;
        printf("SUST01_SAN_PROBE mode=lsan_leak allocated=128 byte0=%u\n",
               static_cast<unsigned>(firstByte));
        fflush(stdout);
        return 0;
    }

    printf("SUST01_SAN_PROBE unknown_mode=%s\n", mode);
    fflush(stdout);
    return 1;
}
