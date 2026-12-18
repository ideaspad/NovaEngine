#include "accounting/tracked_memory_session.hpp"
#include <emscripten/emscripten.h>
#include <stdio.h>

namespace {
unsigned calls = 0;
void* lastMallocRaw = nullptr;
size_t lastMallocBytes = 0;
void* watchFreeRaw = nullptr;
size_t watchMagicOffset = 0;
bool watchFreeObserved = false;
uint64_t watchMagicAtFree = UINT64_MAX;
}

extern "C" {
void* __real_malloc(size_t);
void* __real_calloc(size_t, size_t);
void* __real_realloc(void*, size_t);
void __real_free(void*);

void* __wrap_malloc(size_t bytes) {
    ++calls;
    void* ptr = __real_malloc(bytes);
    lastMallocRaw = ptr;
    lastMallocBytes = bytes;
    return ptr;
}

void* __wrap_calloc(size_t count, size_t bytes) {
    ++calls;
    return __real_calloc(count, bytes);
}

void* __wrap_realloc(void* ptr, size_t bytes) {
    ++calls;
    return __real_realloc(ptr, bytes);
}

void __wrap_free(void* ptr) {
    if (watchFreeRaw != nullptr && ptr == watchFreeRaw) {
        watchFreeObserved = true;
        memcpy(&watchMagicAtFree, static_cast<const unsigned char*>(ptr) + watchMagicOffset, sizeof(watchMagicAtFree));
    }
    __real_free(ptr);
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
    const unsigned steadyHeapCalls = calls - before;
    // Verify HeapAllocator::Deallocate zeroes header magic BEFORE calling free(),
    // inspected legally inside __wrap_free prior to __real_free (zero UAF, under -O2).
    {
        constexpr uint64_t kHeapMagic = UINT64_C(0x4E4F56414D454D31);
        lastMallocRaw = nullptr;
        lastMallocBytes = 0;
        void* heapBlock = parent.Allocate(64, 16);
        if (heapBlock == nullptr || lastMallocRaw == nullptr) {
            return 6;
        }
        const unsigned char* rawBytes = static_cast<const unsigned char*>(lastMallocRaw);
        const uintptr_t rawAddr = reinterpret_cast<uintptr_t>(lastMallocRaw);
        const uintptr_t payloadAddr = reinterpret_cast<uintptr_t>(heapBlock);
        if (payloadAddr < rawAddr + sizeof(uint64_t)) {
            return 6;
        }
        const size_t headerWindow = static_cast<size_t>(payloadAddr - rawAddr);
        bool foundMagic = false;
        size_t magicOffset = 0;
        for (size_t off = 0; off + sizeof(uint64_t) <= headerWindow; off += sizeof(uint64_t)) {
            uint64_t word = 0;
            memcpy(&word, rawBytes + off, sizeof(word));
            if (word == kHeapMagic) {
                foundMagic = true;
                magicOffset = off;
                break;
            }
        }
        if (!foundMagic) {
            return 7;
        }
        watchFreeRaw = lastMallocRaw;
        watchMagicOffset = magicOffset;
        watchFreeObserved = false;
        watchMagicAtFree = UINT64_MAX;
        const bool freed = parent.Deallocate(heapBlock, 64, 16);
        watchFreeRaw = nullptr;
        if (!freed || !watchFreeObserved || watchMagicAtFree != 0u) {
            return 8;
        }
    }
    printf("COST PASS iterations=%u ledger_pair_ms=%.3f copy_ms=%.3f heap_calls=%u "
           "ledger_bytes=%zu session_bytes=%zu snapshot_bytes=%zu magic_zeroed=1\n",
           kIterations, split - begin, end - split, steadyHeapCalls,
           sizeof(ledger), sizeof(session), sizeof(sample));
    return 0;
}
