#include "accounting/tracked_memory_session.hpp"
#include <emscripten/emscripten.h>
#include <stdio.h>

namespace {
unsigned calls = 0;
}

extern "C" {
void* __real_malloc(size_t);
void* __real_calloc(size_t, size_t);
void* __real_realloc(void*, size_t);

void* __wrap_malloc(size_t bytes) {
    ++calls;
    return __real_malloc(bytes);
}

void* __wrap_calloc(size_t count, size_t bytes) {
    ++calls;
    return __real_calloc(count, bytes);
}

void* __wrap_realloc(void* ptr, size_t bytes) {
    ++calls;
    return __real_realloc(ptr, bytes);
}
}

// Force a real copy into caller-owned storage at every sample.
[[gnu::noinline]] void Sample(const nova::TrackedMemorySession& session,
                              nova::TrackedMemorySnapshot& sample) noexcept {
    session.CopySnapshot(sample);
}

int main() {
    nova::HeapAllocator parent;
    nova::MemoryAccounting ledger;
    const auto root = ledger.CreateDomain("root");
    const auto leaf = ledger.CreateDomain("leaf", root);
    nova::TrackedMemorySession session(ledger, parent.Context());
    nova::TrackedMemorySnapshot sample{};
    const unsigned start = calls;
    void* (*volatile allocate)(size_t) = malloc;
    void* probe = allocate(17);
    void* (*volatile resize)(void*, size_t) = realloc;
    void* (*volatile zeroed)(size_t, size_t) = calloc;
    if (!probe || calls == start) {
        return 1;
    }
    const unsigned afterAllocate = calls;
    probe = resize(probe, 19);
    if (!probe || calls == afterAllocate) {
        return 1;
    }
    free(probe);
    const unsigned afterResize = calls;
    probe = zeroed(3, 7);
    if (!probe || calls == afterResize) {
        return 1;
    }
    free(probe);
    Sample(session, sample);
    constexpr unsigned kIterations = 10000;
    const unsigned before = calls;
    const double begin = emscripten_get_now();
    for (unsigned i = 1; i <= kIterations; ++i) {
        if (!ledger.OnAllocate(leaf, i, i) || !ledger.OnFree(leaf, i, i)) {
            return 2;
        }
    }
    const double split = emscripten_get_now();
    for (unsigned i = 1; i <= kIterations; ++i) {
        Sample(session, sample);
        if (sample.domains[leaf].allocationCount != kIterations || sample.global.activeBytes != 0) {
            return 3;
        }
    }
    const double end = emscripten_get_now();
    for (unsigned i = 0; i < 32; ++i) {
        if (!ledger.OnAllocateFailed(leaf, i, 16)) {
            return 4;
        }
    }
    if (calls != before || ledger.DroppedFailureRecordCount() != 16) {
        return 5;
    }
    printf("COST PASS iterations=%u ledger_pair_ms=%.3f copy_ms=%.3f heap_calls=%u "
           "ledger_bytes=%zu session_bytes=%zu snapshot_bytes=%zu\n",
           kIterations, split - begin, end - split, calls - before,
           sizeof(ledger), sizeof(session), sizeof(sample));
    return 0;
}
