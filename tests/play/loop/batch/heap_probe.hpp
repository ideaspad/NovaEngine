#pragma once

#include <stdint.h>
#include <stdio.h>

// Only in the separate, single-threaded instrumented World build. Counters
// observe successful HeapAllocator requests, not malloc padding or OS pages.
namespace allocation_probe {
struct Sample {
    uint64_t allocated, released, allocations, frees, start, peak, end;
};
inline Sample samples[240]{};
inline Sample current{};
inline uint64_t live = 0;

inline void Allocate(uint64_t bytes) noexcept {
    ++current.allocations;
    current.allocated += bytes;
    live += bytes;
    if (live > current.peak) {
        current.peak = live;
    }
}
inline void Free(uint64_t bytes) noexcept {
    ++current.frees;
    current.released += bytes;
    live -= bytes;
}
inline void Begin() noexcept {
    current = {};
    current.start = current.peak = live;
}
inline void End(uint32_t frame) noexcept {
    current.end = live;
    samples[frame] = current;
}
inline bool Flush() noexcept {
    FILE* file = nullptr;
    if (live || fopen_s(&file, "heap.csv", "wbx")) {
        return false;
    }
    bool ok = fputs("frame,allocated,released,allocations,frees,start,peak,end\n", file) >= 0;
    for (uint32_t i = 0; ok && i < 240; ++i) {
        const auto& s = samples[i];
        ok = fprintf(file, "%u,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n", i + 1, s.allocated, s.released,
                     s.allocations, s.frees, s.start, s.peak, s.end) > 0;
    }
    return fclose(file) == 0 && ok;
}
} // namespace allocation_probe
