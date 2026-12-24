// TEXT-03/04. Native-only test: threads and clocks stay outside Foundation.
#include <atomic>
#include <new>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <thread>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <time.h>
#endif

#include "tests/test_harness.hpp"
#include "text/string_name.hpp"

namespace {
using namespace nova;

double NowSeconds() {
#if defined(_WIN32)
    LARGE_INTEGER ticks;
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&ticks);
    return static_cast<double>(ticks.QuadPart) / static_cast<double>(frequency.QuadPart);
#else
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<double>(now.tv_sec) + static_cast<double>(now.tv_nsec) * 1e-9;
#endif
}

constexpr unsigned kTables = 64;
constexpr unsigned kReaders = 4;
constexpr unsigned kIterations = 100000;
constexpr StringView kText("label", 5);

uint64_t ConstantCollisionHash(void* /*context*/, const char* /*data*/, size_t /*size*/,
                               uint64_t /*seed*/) noexcept {
    return UINT64_C(0x13579BDF2468ACE0);
}

// OOM rollback across every allocation stage (buckets, entries, string bytes,
// growth under hash collisions), embedded NUL / empty-string identity, cross-table
// isolation, and 0-leak teardown.
bool CheckOomRollbackAndRecovery() {
    // 1. Default-constructed table with invalid allocator rejects TryIntern cleanly.
    {
        StringInternTable invalidTable;
        StringName out;
        if (invalidTable.TryIntern(kText, out) || out.IsValid() || invalidTable.Count() != 0 ||
            invalidTable.Find(kText).IsValid()) {
            return false;
        }
        invalidTable.Clear();
        invalidTable.Release();
    }

    // 2. Stage-by-stage OOM on fresh table (attempt 1: GrowBuckets, attempt 2: GrowEntries,
    // attempt 3: string bytes), verifying sentinel preservation and clean recovery.
    for (uint64_t failAttempt = 1; failAttempt <= 3; ++failAttempt) {
        test::TestAllocator allocator;
        {
            StringInternTable table(allocator.Context());
            allocator.FailOnAttempt(failAttempt);
            StringName out;
            if (table.TryIntern(StringView("stage_oom"), out) || out.IsValid() || table.Count() != 0 ||
                table.Find(StringView("stage_oom")).IsValid()) {
                return false;
            }
            allocator.AllowAll();
            if (!table.TryIntern(StringView("stage_oom"), out) || !out.IsValid() ||
                out.View() != StringView("stage_oom") || table.Count() != 1) {
                return false;
            }
        }
        if (allocator.ActiveBlocks() != 0 || allocator.ActiveBytes() != 0) {
            return false;
        }
    }

    // 3. Growth OOM under forced hash collisions + embedded NUL + empty string + cross-table isolation.
    test::TestAllocator allocator;
    {
        StringInternTable table(allocator.Context(), &ConstantCollisionHash, nullptr, 99);
        StringInternTable peer(allocator.Context(), &ConstantCollisionHash, nullptr, 99);

        StringName seeds[6];
        char labels[6][8]{};
        for (unsigned i = 0; i < 6; ++i) {
            snprintf(labels[i], sizeof(labels[i]), "seed_%u", i);
            if (!table.TryIntern(StringView(labels[i]), seeds[i]) || seeds[i].View() != StringView(labels[i])) {
                return false;
            }
        }
        if (table.Count() != 6 || table.BucketCount() != 8) {
            return false;
        }
        const uint32_t genBefore = table.Generation();

        // 7th insert triggers GrowBuckets(16) (+1) then bytes alloc (+2).
        // First fail GrowBuckets(16) (+1), verify exact state intact.
        allocator.FailOnAttempt(allocator.Attempts() + 1);
        StringName sentinel = seeds[0];
        if (table.TryIntern(StringView("grow_fail_bucket"), sentinel) || sentinel != seeds[0] ||
            table.Count() != 6 || table.BucketCount() != 8 || table.Generation() != genBefore) {
            return false;
        }

        // Next let GrowBuckets(16) succeed (+1) and fail bytes alloc (+2).
        allocator.FailOnAttempt(allocator.Attempts() + 2);
        if (table.TryIntern(StringView("grow_fail_bytes"), sentinel) || sentinel != seeds[0] ||
            table.Count() != 6 || table.BucketCount() != 16 || table.Generation() != genBefore ||
            table.Find(StringView("grow_fail_bytes")).IsValid()) {
            return false;
        }
        allocator.AllowAll();

        // Fill entries 7 and 8 (capacity = 8).
        StringName n6;
        StringName n7;
        if (!table.TryIntern(StringView("seed_6"), n6) || !table.TryIntern(StringView("seed_7"), n7)) {
            return false;
        }

        // 9th insert triggers GrowEntries(16) (+1). Fail GrowEntries and verify rollback.
        allocator.FailOnAttempt(allocator.Attempts() + 1);
        if (table.TryIntern(StringView("grow_fail_entries"), sentinel) || sentinel != seeds[0] ||
            table.Count() != 8 || table.Find(StringView("grow_fail_entries")).IsValid()) {
            return false;
        }
        allocator.AllowAll();

        // Verify all 6 original collision-chained entries still resolve cleanly.
        for (unsigned i = 0; i < 6; ++i) {
            if (table.Find(StringView(labels[i])) != seeds[i] || seeds[i].View() != StringView(labels[i])) {
                return false;
            }
        }

        // Embedded NUL & empty string identity & cross-table isolation.
        StringName nulA;
        StringName nulB;
        StringName emptyNull;
        StringName emptyLit;
        StringName peerSeed0;
        if (!table.TryIntern(StringView("k\0a", 3), nulA) || !table.TryIntern(StringView("k\0b", 3), nulB) ||
            nulA == nulB || nulA.View() != StringView("k\0a", 3) || nulB.View() != StringView("k\0b", 3) ||
            !table.TryIntern(StringView(), emptyNull) || !table.TryIntern(StringView(""), emptyLit) ||
            emptyNull != emptyLit || !emptyNull.View().IsEmpty() ||
            !peer.TryIntern(StringView(labels[0]), peerSeed0) || peerSeed0 == seeds[0] ||
            peerSeed0.TableInstanceId() == seeds[0].TableInstanceId()) {
            return false;
        }
    }
    return allocator.ActiveBlocks() == 0 && allocator.ActiveBytes() == 0;
}

// Concurrent placement-new ABA reuse at the exact same address + freed heap table
// safety: stale StringNames must never observe a recycled table's hash or bytes.
bool CheckPlacementNewAbaAndConcurrentDestroy() {
    test::TestAllocator allocator;

    // 1. Heap-allocated table destroyed and freed: stale name must return empty / 0.
    StringName freedHeapName;
    {
        void* raw = malloc(sizeof(StringInternTable));
        if (raw == nullptr) {
            return false;
        }
        StringInternTable* heapTable = ::new (raw) StringInternTable(allocator.Context());
        if (!heapTable->TryIntern(StringView("heap_ephemeral"), freedHeapName) ||
            freedHeapName.View() != StringView("heap_ephemeral") || freedHeapName.Hash() == 0) {
            heapTable->~StringInternTable();
            free(raw);
            return false;
        }
        heapTable->~StringInternTable();
        free(raw);
    }
    if (!freedHeapName.View().IsEmpty() || freedHeapName.Hash() != 0 || allocator.ActiveBlocks() != 0) {
        return false;
    }

    // 2. Same-address placement-new ABA stress with concurrent readers.
    alignas(StringInternTable) unsigned char storage[sizeof(StringInternTable)]{};
    StringInternTable* table = ::new (static_cast<void*>(storage)) StringInternTable(allocator.Context());
    StringName staleFirst;
    StringName staleSecond;
    if (!table->TryIntern(StringView("aba_original_0"), staleFirst) ||
        !table->TryIntern(StringView("aba_original_1"), staleSecond)) {
        table->~StringInternTable();
        return false;
    }
    const uint64_t origHash0 = staleFirst.Hash();
    const uint64_t origHash1 = staleSecond.Hash();

    std::atomic<unsigned> ready{0};
    std::atomic<bool> stop{false};
    std::atomic<bool> ok{true};
    std::thread readers[kReaders];
    for (unsigned r = 0; r < kReaders; ++r) {
        readers[r] = std::thread([&]() {
            ready.fetch_add(1u, std::memory_order_acq_rel);
            while (!stop.load(std::memory_order_acquire)) {
                const uint64_t h0 = staleFirst.Hash();
                const uint64_t h1 = staleSecond.Hash();
                if ((h0 != 0 && h0 != origHash0) || (h1 != 0 && h1 != origHash1)) {
                    ok.store(false, std::memory_order_relaxed);
                    break;
                }
            }
        });
    }
    while (ready.load(std::memory_order_acquire) != kReaders) {
        std::this_thread::yield();
    }

    bool mainOk = true;
    for (unsigned cycle = 0; cycle < 256; ++cycle) {
        table->~StringInternTable();
        table = ::new (static_cast<void*>(storage)) StringInternTable(allocator.Context());
        char buf0[32];
        char buf1[32];
        snprintf(buf0, sizeof(buf0), "aba_recycled_%u_a", cycle);
        snprintf(buf1, sizeof(buf1), "aba_recycled_%u_b", cycle);
        StringName fresh0;
        StringName fresh1;
        if (!table->TryIntern(StringView(buf0), fresh0) || !table->TryIntern(StringView(buf1), fresh1) ||
            fresh0.Index() != staleFirst.Index() || fresh0 == staleFirst ||
            fresh0.Hash() == origHash0 || fresh1.Hash() == origHash1 ||
            !staleFirst.View().IsEmpty() || staleFirst.Hash() != 0 ||
            fresh0.View() != StringView(buf0) || fresh1.View() != StringView(buf1)) {
            mainOk = false;
            break;
        }
    }
    table->~StringInternTable();
    stop.store(true, std::memory_order_release);
    for (unsigned r = 0; r < kReaders; ++r) {
        readers[r].join();
    }
    return mainOk && ok.load(std::memory_order_acquire) && staleFirst.View().IsEmpty() && staleFirst.Hash() == 0 &&
           staleSecond.View().IsEmpty() && staleSecond.Hash() == 0 && allocator.ActiveBlocks() == 0 &&
           allocator.ActiveBytes() == 0;
}

// Multi-table stripe collision stress: destroy/clear odd tables while concurrent
// readers query even tables sharing the same 32-stripe registry buckets.
bool CheckConcurrentStripeLifecycle() {
    test::TestAllocator allocator;
    alignas(StringInternTable) unsigned char storage[kTables][sizeof(StringInternTable)]{};
    StringInternTable* tables[kTables]{};
    StringName names[kTables];
    bool alive[kTables]{};
    uint64_t expectedHashes[kTables]{};

    for (unsigned i = 0; i < kTables; ++i) {
        tables[i] = ::new (static_cast<void*>(storage[i])) StringInternTable(allocator.Context());
        alive[i] = true;
        char buf[32];
        snprintf(buf, sizeof(buf), "stripe_entry_%u", i);
        if (!tables[i]->TryIntern(StringView(buf), names[i])) {
            for (unsigned j = 0; j <= i; ++j) {
                tables[j]->~StringInternTable();
            }
            return false;
        }
        expectedHashes[i] = names[i].Hash();
    }

    std::atomic<unsigned> ready{0};
    std::atomic<bool> stop{false};
    std::atomic<bool> ok{true};
    std::thread readers[kReaders];
    for (unsigned r = 0; r < kReaders; ++r) {
        readers[r] = std::thread([&, r]() {
            ready.fetch_add(1u, std::memory_order_acq_rel);
            while (!stop.load(std::memory_order_acquire)) {
                for (unsigned i = r; i < kTables; i += kReaders) {
                    const uint64_t h = names[i].Hash();
                    if ((i & 1u) == 0u) {
                        // Even tables remain live throughout; View and Hash must stay valid.
                        if (h != expectedHashes[i] || names[i].View().IsEmpty()) {
                            ok.store(false, std::memory_order_relaxed);
                            return;
                        }
                    } else {
                        // Odd tables are cleared/destroyed concurrently; only 0 or original hash is valid.
                        if (h != 0 && h != expectedHashes[i]) {
                            ok.store(false, std::memory_order_relaxed);
                            return;
                        }
                    }
                }
            }
        });
    }
    while (ready.load(std::memory_order_acquire) != kReaders) {
        std::this_thread::yield();
    }

    // Repeatedly clear and re-intern odd tables, then destroy odd tables while readers run.
    bool mainOk = true;
    for (unsigned round = 0; round < 32; ++round) {
        for (unsigned i = 1; i < kTables; i += 2) {
            tables[i]->Clear();
            StringName temp;
            if (!tables[i]->TryIntern(StringView("churn"), temp)) {
                mainOk = false;
            }
        }
    }
    for (unsigned i = 1; i < kTables; i += 2) {
        tables[i]->~StringInternTable();
        alive[i] = false;
    }

    stop.store(true, std::memory_order_release);
    for (unsigned r = 0; r < kReaders; ++r) {
        readers[r].join();
    }

    for (unsigned i = 0; i < kTables; ++i) {
        if ((i & 1u) == 0u) {
            if (names[i].Hash() != expectedHashes[i] || names[i].View().IsEmpty()) {
                mainOk = false;
            }
            if (alive[i]) {
                tables[i]->~StringInternTable();
                alive[i] = false;
            }
        }
        if (!names[i].View().IsEmpty() || names[i].Hash() != 0) {
            mainOk = false;
        }
    }
    return mainOk && ok.load(std::memory_order_acquire) && allocator.ActiveBlocks() == 0 &&
           allocator.ActiveBytes() == 0;
}

// The borrowed view may be consumed during append-only growth. After dropping
// the borrow only Hash (a copied value) may overlap Clear and slot reuse.
bool CheckGrowthAndReset() {
    test::TestAllocator allocator;
    StringInternTable table(allocator.Context());
    StringName first;
    if (!table.TryIntern(kText, first)) {
        return false;
    }
    const uint64_t hash = first.Hash();
    std::atomic<unsigned> phase{0};
    bool valid = true;
    std::thread reader([&]() {
        do {
            if (first.View() != kText || first.Hash() != hash) {
                valid = false;
            }
            if (phase.load() == 0) {
                phase.store(1);
            }
        } while (phase.load() != 2);
        phase.store(3);
        while (phase.load() == 3) {
            const uint64_t observed = first.Hash();
            if (observed != 0 && observed != hash) {
                valid = false;
            }
        }
        if (!first.View().IsEmpty() || first.Hash() != 0) {
            valid = false;
        }
    });
    while (phase.load() != 1) {
        std::this_thread::yield();
    }
    bool success = true;
    for (unsigned i = 0; i < 4096; ++i) {
        char text[16];
        snprintf(text, sizeof(text), "%u", i);
        StringName name;
        if (!table.TryIntern(text, name)) {
            success = false;
        }
    }
    phase.store(2);
    while (phase.load() != 3) {
        std::this_thread::yield();
    }
    for (unsigned i = 0; i < 1024; ++i) {
        table.Clear();
        StringName other;
        if (!table.TryIntern("replacement", other) || other.Hash() == hash) {
            success = false;
        }
    }
    phase.store(4);
    reader.join();
    table.Release();
    return success && valid && allocator.ActiveBlocks() == 0;
}

bool Measure(unsigned count, unsigned readers) {
    test::TestAllocator allocator;
    alignas(StringInternTable) unsigned char storage[kTables][sizeof(StringInternTable)];
    StringInternTable* tables[kTables]{};
    StringName names[kTables];
    for (unsigned i = 0; i < count; ++i) {
        tables[i] = ::new (storage[i]) StringInternTable(allocator.Context());
        if (!tables[i]->TryIntern(kText, names[i])) {
            for (unsigned j = 0; j <= i; ++j) {
                tables[j]->~StringInternTable();
            }
            return false;
        }
    }
    const uint64_t hash = names[0].Hash();
    bool valid = true;
    for (unsigned run = 0; run <= 7; ++run) {
        std::atomic<unsigned> ready{0};
        std::atomic<bool> start{false};
        std::thread workers[kReaders];
        unsigned matches[kReaders]{};
        double finish[kReaders]{};
        for (unsigned r = 0; r < readers; ++r) {
            workers[r] = std::thread([&, r]() {
                ++ready;
                while (!start.load()) {
                    std::this_thread::yield();
                }
                unsigned hits = 0;
                for (unsigned j = 0; j < kIterations; ++j) {
                    const StringName& name = names[(j + r) % count];
                    if (name.Hash() == hash && name.View() == kText) {
                        ++hits;
                    }
                }
                finish[r] = NowSeconds();
                matches[r] = hits;
            });
        }
        while (ready.load() != readers) {
            std::this_thread::yield();
        }
        const double begin = NowSeconds();
        start.store(true);
        double end = begin;
        for (unsigned r = 0; r < readers; ++r) {
            workers[r].join();
            if (matches[r] != kIterations) {
                valid = false;
            }
            if (finish[r] > end) {
                end = finish[r];
            }
        }
        if (run != 0) {
            printf("%u,%u,%u,%.3f\n", count, readers, run,
                   (end - begin) * 1e9 / (kIterations * readers));
        }
    }
    // More live tables than stripes forces collisions. Check that unlinking one
    // table invalidates its names while other live entries remain reachable.
    for (unsigned i = 0; i < count; ++i) {
        tables[i]->~StringInternTable();
        if (!names[i].View().IsEmpty() || names[i].Hash() != 0) {
            valid = false;
        }
        for (unsigned j = i + 1; j < count; ++j) {
            if (names[j].View() != kText || names[j].Hash() != hash) {
                valid = false;
            }
        }
    }
    return valid && allocator.ActiveBlocks() == 0;
}
} // namespace

int main() {
    if (!CheckOomRollbackAndRecovery()) {
        return 1;
    }
    if (!CheckPlacementNewAbaAndConcurrentDestroy()) {
        return 1;
    }
    if (!CheckConcurrentStripeLifecycle()) {
        return 1;
    }
    if (!CheckGrowthAndReset()) {
        return 1;
    }
    puts("tables,readers,run,wall_ns_per_hash_and_view");
    for (unsigned count = 1; count <= kTables; count *= 8) {
        if (!Measure(count, 1) || !Measure(count, kReaders)) {
            return 1;
        }
    }
    return 0;
}
