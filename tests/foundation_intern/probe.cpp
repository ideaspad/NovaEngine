// TEXT-03/04. Native-only test: threads and clocks stay outside Foundation.
#include <atomic>
#include <stdint.h>
#include <stdio.h>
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
