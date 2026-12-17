// Live Emscripten ASan/UBSan sanitizer selfcheck probe for tests/loc_bidi.
// Zero-STL; verifies ASan actually catches a dangling StringView heap-use-after-free
// and UBSan catches signed integer overflow.

#include <foundation.hpp>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static volatile int g_sink = 0;

int main() {
#if defined(NOVA_PROBE_UAF_VIEW)
    // Intentionally hold a StringView across String destruction to verify ASan traps UAF.
    nova::HeapAllocator heap;
    nova::StringView dangling;
    {
        nova::String temp(heap.Context());
        if (!temp.TryAssign(nova::StringView("dangling_locale_payload_for_asan_selfcheck_0123456789"))) {
            return 2;
        }
        dangling = temp.View();
    }
    // Intentional use-after-free read: ASan MUST catch this.
    const char c = dangling.Data()[0];
    g_sink = static_cast<int>(c);
    printf("UNEXPECTED_NO_ASAN_TRAP %d\n", static_cast<int>(g_sink));
    return 0;
#elif defined(NOVA_PROBE_SAFE_OWNED)
    // Copy into an owned String before the source buffer dies: ASan MUST pass with 0 leaks.
    nova::HeapAllocator heap;
    {
        nova::String owned(heap.Context());
        {
            nova::String temp(heap.Context());
            if (!temp.TryAssign(nova::StringView("owned_locale_payload_for_asan_selfcheck_0123456789"))) {
                return 2;
            }
            if (!owned.TryAssign(temp.View())) {
                return 3;
            }
        }
        if (owned.View() != nova::StringView("owned_locale_payload_for_asan_selfcheck_0123456789")) {
            return 4;
        }
        g_sink = static_cast<int>(owned.View()[0]);
    }
    if (heap.ActiveCount() != 0 || heap.ActiveBytes() != 0) {
        return 5;
    }
    printf("SAFE_OWNED_PASS\n");
    return 0;
#elif defined(NOVA_PROBE_UBSAN)
    // Intentional signed integer overflow: UBSan MUST catch this.
    volatile int32_t x = 2147483647;
    int32_t y = x + 1;
    g_sink = y;
    printf("UNEXPECTED_NO_UBSAN_TRAP %d\n", static_cast<int>(g_sink));
    return 0;
#else
#error "Define one of NOVA_PROBE_UAF_VIEW, NOVA_PROBE_SAFE_OWNED, NOVA_PROBE_UBSAN"
#endif
}
