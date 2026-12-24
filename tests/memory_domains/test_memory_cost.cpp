#include "accounting/tracked_memory_session.hpp"
#include "hash/flat_hash_map.hpp"
#include "sequence/array.hpp"
#include "sequence/queue.hpp"
#include "sequence/small_vector.hpp"
#include "text/string.hpp"
#include <emscripten/emscripten.h>
#include <stdio.h>

namespace {
volatile unsigned calls = 0;
volatile unsigned failNextMallocCount = 0;
void* volatile lastMallocRaw = nullptr;
volatile size_t lastMallocBytes = 0;
void* volatile watchFreeRaw = nullptr;
volatile size_t watchMagicOffset = 0;
volatile bool watchFreeObserved = false;
volatile uint64_t watchMagicAtFree = UINT64_MAX;

struct ImmovableTrivialCost {
    int value = 0;
    ImmovableTrivialCost() = default;
    explicit ImmovableTrivialCost(int v) noexcept : value(v) {}
    ImmovableTrivialCost(const ImmovableTrivialCost&) = delete;
    ImmovableTrivialCost(ImmovableTrivialCost&&) = delete;
    ImmovableTrivialCost& operator=(const ImmovableTrivialCost&) = default;
    ImmovableTrivialCost& operator=(ImmovableTrivialCost&&) = delete;
    ~ImmovableTrivialCost() = default;
};
} // namespace

extern "C" {
void* __real_malloc(size_t);
void* __real_calloc(size_t, size_t);
void* __real_realloc(void*, size_t);
void __real_free(void*);

void* __wrap_malloc(size_t bytes) {
    calls = calls + 1u;
    if (failNextMallocCount != 0u) {
        failNextMallocCount = failNextMallocCount - 1u;
        lastMallocRaw = nullptr;
        lastMallocBytes = 0;
        return nullptr;
    }
    void* ptr = __real_malloc(bytes);
    lastMallocRaw = ptr;
    lastMallocBytes = bytes;
    return ptr;
}

void* __wrap_calloc(size_t count, size_t bytes) {
    calls = calls + 1u;
    return __real_calloc(count, bytes);
}

void* __wrap_realloc(void* ptr, size_t bytes) {
    calls = calls + 1u;
    return __real_realloc(ptr, bytes);
}

void __wrap_free(void* ptr) {
    if (watchFreeRaw != nullptr && ptr == watchFreeRaw) {
        watchFreeObserved = true;
        uint64_t magicVal = UINT64_MAX;
        memcpy(&magicVal, static_cast<const unsigned char*>(ptr) + watchMagicOffset, sizeof(magicVal));
        watchMagicAtFree = magicVal;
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
    // inspected legally inside __wrap_free prior to __real_free (zero UAF, under -O2),
    // across default and over-aligned (16, 32, 64B) allocations.
    {
        constexpr uint64_t kHeapMagic = UINT64_C(0x4E4F56414D454D31);
        const size_t alignments[3] = {16u, 32u, 64u};
        for (size_t align : alignments) {
            lastMallocRaw = nullptr;
            lastMallocBytes = 0;
            void* heapBlock = parent.Allocate(64, align);
            void* rawPtr = lastMallocRaw;
            if (heapBlock == nullptr || rawPtr == nullptr) {
                return 6;
            }
            const uintptr_t payloadAddr = reinterpret_cast<uintptr_t>(heapBlock);
            if ((payloadAddr & (align - 1u)) != 0u) {
                return 6;
            }
            const unsigned char* rawBytes = static_cast<const unsigned char*>(rawPtr);
            const uintptr_t rawAddr = reinterpret_cast<uintptr_t>(rawPtr);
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
            watchFreeRaw = rawPtr;
            watchMagicOffset = magicOffset;
            watchFreeObserved = false;
            watchMagicAtFree = UINT64_MAX;
            const bool freed = parent.Deallocate(heapBlock, 64, align);
            watchFreeRaw = nullptr;
            if (!freed || !watchFreeObserved || watchMagicAtFree != 0u) {
                return 8;
            }
        }
    }

    // Round 12: Verify steady-state zero-heap-allocation guarantees and real-malloc
    // OOM rollback across Array, SmallVector, Queue, FlatHashMap, and String.
    unsigned containerSteadyCalls = 0u;
    unsigned oomChecks = 0u;
    {
        const nova::AllocatorContext alloc = parent.Context();

        // 1. Array steady-state zero-alloc + Round 9 immovable rejection (zero malloc calls)
        {
            nova::Array<uint32_t> arr(alloc);
            if (!arr.Reserve(64u)) {
                return 9;
            }
            const unsigned c0 = calls;
            for (unsigned round = 0u; round < 500u; ++round) {
                for (uint32_t i = 0u; i < 64u; ++i) {
                    if (!arr.TryPushBack(i + round)) {
                        return 9;
                    }
                }
                nova::SwapRemoveResult sr{};
                if (!arr.TrySwapRemove(0u, sr) || !arr.TrySwapRemove(31u, sr)) {
                    return 9;
                }
                arr.Clear();
            }
            containerSteadyCalls += (calls - c0);

            // Real-malloc OOM on growth preserves existing elements
            if (!arr.TryPushBack(111u) || !arr.TryPushBack(222u)) {
                return 9;
            }
            failNextMallocCount = 1u;
            if (arr.Reserve(128u) || arr.Capacity() != 64u || arr.Size() != 2u || arr[0] != 111u || arr[1] != 222u) {
                return 10;
            }
            ++oomChecks;

            // Round 9 immovable Array::Reserve when populated performs ZERO malloc calls
            nova::Array<ImmovableTrivialCost> imm(alloc);
            if (!imm.Reserve(2u) || !imm.TryEmplaceBack(7) || !imm.TryEmplaceBack(9)) {
                return 11;
            }
            const unsigned immCallsBefore = calls;
            if (imm.Reserve(4u) || calls != immCallsBefore || imm.Capacity() != 2u || imm.Size() != 2u ||
                imm[0].value != 7 || imm[1].value != 9) {
                return 11;
            }
            imm.Clear();
            if (!imm.Reserve(4u) || imm.Capacity() != 4u) {
                return 11;
            }
            ++oomChecks;
        }

        // 2. SmallVector inline steady-state zero-alloc + real-malloc OOM on inline->heap transition
        {
            nova::SmallVector<uint32_t, 8> sv(alloc);
            const unsigned c0 = calls;
            for (unsigned round = 0u; round < 500u; ++round) {
                for (uint32_t i = 0u; i < 8u; ++i) {
                    if (!sv.TryPushBack(i ^ round)) {
                        return 12;
                    }
                }
                nova::SwapRemoveResult sr{};
                if (!sv.TrySwapRemove(3u, sr) || !sv.IsInline()) {
                    return 12;
                }
                sv.Clear();
            }
            containerSteadyCalls += (calls - c0);

            if (!sv.TryPushBack(10u) || !sv.TryPushBack(20u)) {
                return 12;
            }
            failNextMallocCount = 1u;
            if (sv.Reserve(16u) || !sv.IsInline() || sv.Size() != 2u || sv[0] != 10u || sv[1] != 20u) {
                return 13;
            }
            if (!sv.Reserve(16u) || sv.IsInline() || sv.Capacity() != 16u || sv[0] != 10u || sv[1] != 20u) {
                return 13;
            }
            ++oomChecks;
        }

        // 3. Queue steady-state wrap-around zero-alloc
        {
            nova::Queue<uint32_t, 12> q;
            const unsigned c0 = calls;
            const uint32_t batch[5] = {1u, 2u, 3u, 4u, 5u};
            for (unsigned round = 0u; round < 500u; ++round) {
                if (!q.TryWrite(batch, 5u) || !q.TryWrite(batch, 5u)) {
                    return 14;
                }
                uint32_t out = 0u;
                for (unsigned k = 0u; k < 10u; ++k) {
                    if (!q.TryRead(out) || out != batch[k % 5u]) {
                        return 14;
                    }
                }
                if (!q.IsEmpty()) {
                    return 14;
                }
            }
            containerSteadyCalls += (calls - c0);
        }

        // 4. FlatHashMap pre-reserved steady-state zero-alloc + real-malloc OOM on rehash
        {
            nova::FlatHashMap<uint64_t, uint32_t> map(alloc);
            if (!map.Reserve(24u)) {
                return 15;
            }
            const unsigned c0 = calls;
            for (unsigned round = 0u; round < 200u; ++round) {
                for (uint64_t k = 1u; k <= 20u; ++k) {
                    if (map.TryInsert(k + round * 100u, uint32_t(k)) != decltype(map)::MapStatus::Ok) {
                        return 15;
                    }
                }
                for (uint64_t k = 1u; k <= 20u; ++k) {
                    const uint32_t* found = map.Find(k + round * 100u);
                    if (!found || *found != uint32_t(k)) {
                        return 15;
                    }
                    if (!map.TryRemove(k + round * 100u)) {
                        return 15;
                    }
                }
            }
            containerSteadyCalls += (calls - c0);

            if (map.TryInsert(77u, 777u) != decltype(map)::MapStatus::Ok) {
                return 16;
            }
            failNextMallocCount = 1u;
            if (map.Reserve(64u) || map.Size() != 1u || !map.Find(77u) || *map.Find(77u) != 777u) {
                return 16;
            }
            if (!map.Reserve(64u) || !map.Find(77u) || *map.Find(77u) != 777u) {
                return 16;
            }
            ++oomChecks;
        }

        // 5. String pre-reserved steady-state zero-alloc + real-malloc OOM on growth
        {
            nova::String str(alloc);
            if (!str.Reserve(64u)) {
                return 17;
            }
            const unsigned c0 = calls;
            for (unsigned round = 0u; round < 500u; ++round) {
                if (!str.TryAssign("nova_cost_probe_") || !str.TryAppend("steady_zero_alloc") ||
                    !str.TryAssign(str.View().Substr(5u, 10u))) {
                    return 17;
                }
                str.Clear();
            }
            containerSteadyCalls += (calls - c0);

            if (!str.TryAssign("keep_me")) {
                return 18;
            }
            failNextMallocCount = 1u;
            if (str.Reserve(256u) || str.View() != "keep_me" || str.Capacity() != 64u) {
                return 18;
            }
            if (!str.Reserve(256u) || str.View() != "keep_me" || str.Capacity() < 256u) {
                return 18;
            }
            ++oomChecks;
        }
    }

    if (containerSteadyCalls != 0u || parent.ActiveCount() != 0u || parent.ActiveBytes() != 0u ||
        parent.InvalidDeallocationCount() != 0u || parent.CrossContextDeallocationCount() != 0u) {
        return 19;
    }

    printf("COST PASS iterations=%u ledger_pair_ms=%.3f copy_ms=%.3f heap_calls=%u "
           "ledger_bytes=%zu session_bytes=%zu snapshot_bytes=%zu magic_zeroed=1 "
           "container_steady_calls=%u oom_checks=%u leaks=0\n",
           kIterations, split - begin, end - split, steadyHeapCalls,
           sizeof(ledger), sizeof(session), sizeof(sample), containerSteadyCalls, oomChecks);
    return 0;
}
