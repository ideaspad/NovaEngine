#include "bounded_queue.h"
#include "bridge.h"

#include <atomic>
#include <stdio.h>
#include <utility>

namespace {
using nova::probe::BoundedQueue;
using nova::probe::RoundCapacity;

constexpr bool CheckCapacity() noexcept {
    uint32_t result = 11;
    return RoundCapacity(0, result) && result == 0 && RoundCapacity(1, result) && result == 1 &&
           RoundCapacity(5, result) && result == 8 && RoundCapacity(0x80000000u, result) && result == 0x80000000u &&
           !RoundCapacity(0x80000001u, result) && !RoundCapacity(UINT32_MAX, result) && result == 0x80000000u;
}
static_assert(CheckCapacity());

template <uint32_t Limit> bool CheckQueue(uint32_t& digest) noexcept {
    BoundedQueue<Limit> queue;
    uint32_t next = 1;
    uint32_t output = 77;
    if (queue.TryRead(output) || output != 77 || !queue.TryWrite(nullptr, 0) || queue.TryWrite(nullptr, 1)) {
        return false;
    }
    uint32_t batch[Limit]{};
    for (uint32_t i = 0; i < Limit; ++i) {
        batch[i] = i + 1;
    }
    if (!queue.TryWrite(batch, Limit) || queue.TryWrite(batch, 1) || queue.TryWrite(batch, UINT32_MAX)) {
        return false;
    }
    for (uint32_t round = 0; round < 1024; ++round) {
        const uint32_t count = 1 + round % Limit;
        for (uint32_t i = 0; i < count; ++i) {
            if (!queue.TryRead(output) || output != next++) {
                return false;
            }
            digest = (digest ^ output) * 16777619u;
            batch[i] = output + Limit;
        }
        // One too many must fail before reading the input range or publishing any item.
        if (queue.TryWrite(batch, count + 1) || !queue.TryWrite(batch, count)) {
            return false;
        }
    }
    for (uint32_t i = 0; i < Limit; ++i) {
        if (!queue.TryRead(output) || output != next++) {
            return false;
        }
    }
    return !queue.TryRead(output) && output == next - 1;
}
} // namespace

int main() {
    // Single thread: verify primitive availability, not inter-thread ordering.
    std::atomic<uint32_t> published{0};
    BoundedQueue<1, uint16_t> small;
    const uint16_t item = 41;
    uint16_t readBack = 0;
    if (!small.TryWrite(&item, 1) || !small.TryRead(readBack)) {
        return 3;
    }
    uint16_t received = 0;
    std::swap(received, readBack);
    published.store(received, std::memory_order_release);
    if (published.load(std::memory_order_acquire) != 41 || readBack != 0) {
        return 4;
    }
    uint32_t digest = 2166136261u;
    if (!CheckQueue<1>(digest) || !CheckQueue<5>(digest) || !CheckQueue<8>(digest)) {
        return 1;
    }
#ifdef NOVA_TEST_BRIDGE
    const uint32_t values[] = {1, 2, 3, 4, digest};
    uint32_t last = 99;
    if (nova_probe_last(nullptr, 1, &last) != -1 || nova_probe_last(values, 0, &last) != -1 ||
        nova_probe_last(values, 6, &last) != -1 || nova_probe_last(values, 1, nullptr) != -1 || last != 99 ||
        nova_probe_last(values, 5, &last) != 0 || last != digest) {
        return 2;
    }
#endif
    printf("%u\n", static_cast<unsigned>(digest));
    return 0;
}
