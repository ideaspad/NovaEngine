#include "bounded_queue.h"
#include "bridge.h"

#include <atomic>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

namespace {
using nova::probe::BoundedQueue;
using nova::probe::CheckedAddU32;
using nova::probe::CheckedMulSize;
using nova::probe::IsPowerOfTwoU32;
using nova::probe::kMaxRoundCapacity;
using nova::probe::RoundCapacity;

struct alignas(16) AlignedPacket {
    uint64_t seq;
    uint32_t tag;
    uint32_t checksum;
};

static_assert(sizeof(AlignedPacket) == 16u && alignof(AlignedPacket) == 16u,
              "AlignedPacket must keep exact 16-byte size and 16-byte alignment");
static_assert(alignof(BoundedQueue<5u, AlignedPacket>) >= alignof(AlignedPacket),
              "BoundedQueue must preserve over-aligned element alignment");

struct HeapTracker {
    uint64_t liveAllocs = 0u;
    uint64_t liveBytes = 0u;
    uint64_t totalAllocs = 0u;
    uint64_t peakBytes = 0u;

    [[nodiscard]] void* AllocElements(size_t count, size_t elemSize) noexcept {
        size_t totalBytes = 0u;
        if (count == 0u || elemSize == 0u || !CheckedMulSize(count, elemSize, totalBytes)) {
            return nullptr;
        }
        if (liveAllocs == UINT64_MAX || totalAllocs == UINT64_MAX ||
            static_cast<uint64_t>(totalBytes) > UINT64_MAX - liveBytes) {
            return nullptr;
        }
        void* ptr = malloc(totalBytes);
        if (ptr == nullptr) {
            return nullptr;
        }
        ++liveAllocs;
        ++totalAllocs;
        liveBytes += static_cast<uint64_t>(totalBytes);
        if (liveBytes > peakBytes) {
            peakBytes = liveBytes;
        }
        return ptr;
    }

    [[nodiscard]] bool FreeElements(void* ptr, size_t count, size_t elemSize) noexcept {
        size_t totalBytes = 0u;
        if (ptr == nullptr || count == 0u || elemSize == 0u || !CheckedMulSize(count, elemSize, totalBytes)) {
            return false;
        }
        if (liveAllocs == 0u || liveBytes < static_cast<uint64_t>(totalBytes)) {
            return false;
        }
        free(ptr);
        --liveAllocs;
        liveBytes -= static_cast<uint64_t>(totalBytes);
        return true;
    }

    [[nodiscard]] bool IsZeroLeak() const noexcept {
        return liveAllocs == 0u && liveBytes == 0u;
    }
};

constexpr bool CheckCapacity() noexcept {
    uint32_t result = 11u;
    return RoundCapacity(0u, result) && result == 0u && RoundCapacity(1u, result) && result == 1u &&
           RoundCapacity(5u, result) && result == 8u && RoundCapacity(0x80000000u, result) &&
           result == 0x80000000u && !RoundCapacity(0x80000001u, result) && !RoundCapacity(UINT32_MAX, result) &&
           result == 0x80000000u;
}
static_assert(CheckCapacity());

constexpr bool CheckCapacityExhaustivePowers() noexcept {
    uint32_t out = 0u;
    for (uint32_t bit = 0u; bit < 31u; ++bit) {
        const uint32_t p = UINT32_C(1) << bit;
        if (!RoundCapacity(p, out) || out != p || !IsPowerOfTwoU32(out)) {
            return false;
        }
        if (bit >= 2u) {
            if (!RoundCapacity(p - 1u, out) || out != p) {
                return false;
            }
        }
        if (!RoundCapacity(p + 1u, out) || out != (UINT32_C(1) << (bit + 1u))) {
            return false;
        }
    }
    uint32_t sentinel = 0xDEADBEEFu;
    if (RoundCapacity(kMaxRoundCapacity + 1u, sentinel) || sentinel != 0xDEADBEEFu) {
        return false;
    }
    if (RoundCapacity(UINT32_MAX - 1u, sentinel) || sentinel != 0xDEADBEEFu) {
        return false;
    }
    return !RoundCapacity(UINT32_MAX, sentinel) && sentinel == 0xDEADBEEFu;
}
static_assert(CheckCapacityExhaustivePowers());

constexpr bool CheckOverflowHelpers() noexcept {
    uint32_t sum = 0u;
    if (!CheckedAddU32(0u, 0u, sum) || sum != 0u) {
        return false;
    }
    if (!CheckedAddU32(UINT32_MAX - 5u, 5u, sum) || sum != UINT32_MAX) {
        return false;
    }
    sum = 42u;
    if (CheckedAddU32(UINT32_MAX - 5u, 6u, sum) || sum != 42u) {
        return false;
    }
    if (CheckedAddU32(0x80000000u, 0x80000000u, sum) || sum != 42u) {
        return false;
    }
    size_t prod = 0u;
    if (!CheckedMulSize(0u, SIZE_MAX, prod) || prod != 0u) {
        return false;
    }
    if (!CheckedMulSize(SIZE_MAX / 4u, 4u, prod) || prod != (SIZE_MAX / 4u) * 4u) {
        return false;
    }
    prod = 88u;
    if (CheckedMulSize((SIZE_MAX / 4u) + 1u, 4u, prod) || prod != 88u) {
        return false;
    }
    return true;
}
static_assert(CheckOverflowHelpers());

// Preserve the exact FNV-1a digest stream verified by probes/foundation/verify.py.
template <uint32_t Limit> [[nodiscard]] bool CheckQueue(uint32_t& digest) noexcept {
    BoundedQueue<Limit> queue;
    uint32_t next = 1u;
    uint32_t output = 77u;
    if (!queue.IsEmpty() || queue.IsFull() || queue.Count() != 0u || queue.Remaining() != Limit) {
        return false;
    }
    if (queue.TryPeek(output) || queue.TryRead(output) || output != 77u || !queue.TryWrite(nullptr, 0u) ||
        queue.TryWrite(nullptr, 1u) || queue.TryReadBatch(nullptr, 1u) || !queue.TryReadBatch(nullptr, 0u)) {
        return false;
    }
    uint32_t batch[Limit]{};
    for (uint32_t i = 0u; i < Limit; ++i) {
        if (!CheckedAddU32(i, 1u, batch[i])) {
            return false;
        }
    }
    if (!queue.TryWrite(batch, Limit) || !queue.IsFull() || queue.Remaining() != 0u ||
        queue.TryWrite(batch, 1u) || queue.TryWrite(batch, UINT32_MAX) || !queue.TryWrite(nullptr, 0u)) {
        return false;
    }
    for (uint32_t round = 0u; round < 1024u; ++round) {
        const uint32_t count = 1u + (round % Limit);
        for (uint32_t i = 0u; i < count; ++i) {
            uint32_t peeked = 0u;
            if (!queue.TryPeek(peeked) || peeked != next) {
                return false;
            }
            if (!queue.TryRead(output) || output != next) {
                return false;
            }
            if (!CheckedAddU32(next, 1u, next)) {
                return false;
            }
            digest = (digest ^ output) * 16777619u;
            if (!CheckedAddU32(output, Limit, batch[i])) {
                return false;
            }
        }
        // One too many must fail before reading the input range or publishing any item.
        uint32_t overCount = 0u;
        if (!CheckedAddU32(count, 1u, overCount)) {
            return false;
        }
        const uint32_t countBefore = queue.Count();
        if (queue.TryWrite(batch, overCount) || queue.Count() != countBefore || !queue.TryWrite(batch, count) ||
            !queue.IsFull()) {
            return false;
        }
    }
    for (uint32_t i = 0u; i < Limit; ++i) {
        if (!queue.TryRead(output) || output != next) {
            return false;
        }
        if (!CheckedAddU32(next, 1u, next)) {
            return false;
        }
    }
    const bool conservation = (queue.TotalWritten() == queue.TotalRead() + queue.TotalDiscarded() + queue.Count());
    return conservation && queue.IsEmpty() && !queue.TryPeek(output) && !queue.TryRead(output) &&
           output == next - 1u;
}

template <uint32_t Limit> [[nodiscard]] bool CheckQueueBoundariesAndWraparound(HeapTracker& heap) noexcept {
    BoundedQueue<Limit, uint32_t> queue;
    if (queue.Capacity() != Limit || queue.SlotCapacity() < Limit || !IsPowerOfTwoU32(queue.SlotCapacity())) {
        return false;
    }

    // Misaligned external pointer and internal self-overlap rejection.
    alignas(8) uint8_t rawBytes[16]{};
    const uint32_t* misalignedRead = reinterpret_cast<const uint32_t*>(rawBytes + 1u);
    uint32_t* misalignedWrite = reinterpret_cast<uint32_t*>(rawBytes + 1u);
    const uint32_t* selfAlias = reinterpret_cast<const uint32_t*>(&queue);
    if (queue.TryWrite(misalignedRead, 1u) || queue.TryWrite(selfAlias, 1u) || !queue.IsEmpty()) {
        return false;
    }

    // Exact-sized heap buffers expose any 1-element over-read/write to ASan redzones.
    uint32_t* heapIn = static_cast<uint32_t*>(heap.AllocElements(Limit, sizeof(uint32_t)));
    uint32_t* heapOut = static_cast<uint32_t*>(heap.AllocElements(Limit, sizeof(uint32_t)));
    if (heapIn == nullptr || heapOut == nullptr) {
        if (heapIn != nullptr) {
            (void)heap.FreeElements(heapIn, Limit, sizeof(uint32_t));
        }
        if (heapOut != nullptr) {
            (void)heap.FreeElements(heapOut, Limit, sizeof(uint32_t));
        }
        return false;
    }

    bool ok = true;
    uint32_t seq = 100u;
    for (uint32_t cycle = 0u; ok && cycle < 64u; ++cycle) {
        const uint32_t chunk = 1u + (cycle % Limit);
        for (uint32_t i = 0u; i < chunk; ++i) {
            if (!CheckedAddU32(seq, i, heapIn[i])) {
                ok = false;
                break;
            }
        }
        if (!ok) {
            break;
        }
        if (!queue.TryWrite(heapIn, chunk) || queue.Count() != chunk) {
            ok = false;
            break;
        }
        // Oversized write must reject atomically without mutating live slots.
        const uint32_t tooMany = queue.Remaining() + 1u;
        const uint64_t rejBefore = queue.RejectedWrites();
        if (queue.TryWrite(heapIn, tooMany) || queue.RejectedWrites() != rejBefore + 1u || queue.Count() != chunk) {
            ok = false;
            break;
        }
        // Oversized / null / misaligned / self-aliased batch read must reject without mutating output or head.
        heapOut[0] = 0xCAFEBABEu;
        if (queue.TryReadBatch(heapOut, chunk + 1u) || heapOut[0] != 0xCAFEBABEu ||
            queue.TryReadBatch(nullptr, 1u) || queue.TryReadBatch(misalignedWrite, 1u) ||
            queue.TryReadBatch(const_cast<uint32_t*>(selfAlias), 1u) || queue.Count() != chunk) {
            ok = false;
            break;
        }
        if (!queue.TryReadBatch(heapOut, chunk) || !queue.IsEmpty()) {
            ok = false;
            break;
        }
        for (uint32_t i = 0u; i < chunk; ++i) {
            if (heapOut[i] != seq + i) {
                ok = false;
                break;
            }
        }
        if (!CheckedAddU32(seq, chunk, seq)) {
            ok = false;
            break;
        }
    }

    // Mid-wraparound Clear() followed by full refill & drain.
    if (ok) {
        const uint32_t partial = (Limit > 1u) ? (Limit - 1u) : 1u;
        for (uint32_t i = 0u; i < partial; ++i) {
            heapIn[i] = 5000u + i;
        }
        if (!queue.TryWrite(heapIn, partial) || queue.Count() != partial) {
            ok = false;
        } else {
            queue.Clear();
            if (!queue.IsEmpty() || queue.Count() != 0u || queue.Remaining() != Limit ||
                queue.TotalDiscarded() != partial ||
                queue.TotalWritten() != queue.TotalRead() + queue.TotalDiscarded()) {
                ok = false;
            }
        }
    }

    if (ok) {
        for (uint32_t i = 0u; i < Limit; ++i) {
            heapIn[i] = 9000u + i;
        }
        if (!queue.TryWrite(heapIn, Limit) || !queue.IsFull() || !queue.TryReadBatch(heapOut, Limit) ||
            !queue.IsEmpty()) {
            ok = false;
        } else {
            for (uint32_t i = 0u; i < Limit; ++i) {
                if (heapOut[i] != 9000u + i) {
                    ok = false;
                    break;
                }
            }
        }
    }

    const bool freedIn = heap.FreeElements(heapIn, Limit, sizeof(uint32_t));
    const bool freedOut = heap.FreeElements(heapOut, Limit, sizeof(uint32_t));
    return ok && freedIn && freedOut &&
           queue.TotalWritten() == queue.TotalRead() + queue.TotalDiscarded() + queue.Count();
}

[[nodiscard]] bool CheckAlignedStructQueue() noexcept {
    BoundedQueue<5u, AlignedPacket> queue;
    AlignedPacket inputs[5]{};
    AlignedPacket outputs[5]{};
    for (uint32_t round = 0u; round < 32u; ++round) {
        const uint32_t n = 1u + (round % 5u);
        for (uint32_t i = 0u; i < n; ++i) {
            inputs[i].seq = static_cast<uint64_t>(round) * 16u + i;
            inputs[i].tag = round ^ (i * 31u);
            inputs[i].checksum = static_cast<uint32_t>(inputs[i].seq) ^ inputs[i].tag;
        }
        if (!queue.TryWrite(inputs, n) || !queue.TryReadBatch(outputs, n)) {
            return false;
        }
        for (uint32_t i = 0u; i < n; ++i) {
            if (outputs[i].seq != inputs[i].seq || outputs[i].tag != inputs[i].tag ||
                outputs[i].checksum != inputs[i].checksum) {
                return false;
            }
        }
    }
    return queue.IsEmpty() && queue.TotalWritten() == queue.TotalRead();
}

#ifdef NOVA_TEST_BRIDGE
[[nodiscard]] bool CheckBridgeBoundaries(uint32_t digest, HeapTracker& heap) noexcept {
    const uint32_t values[] = {1u, 2u, 3u, 4u, digest};
    uint32_t last = 99u;
    if (nova_probe_last(nullptr, 1u, &last) != NOVA_PROBE_STATUS_INVALID ||
        nova_probe_last(values, 0u, &last) != NOVA_PROBE_STATUS_INVALID ||
        nova_probe_last(values, NOVA_PROBE_LAST_MAX_COUNT + 1u, &last) != NOVA_PROBE_STATUS_INVALID ||
        nova_probe_last(values, UINT32_MAX, &last) != NOVA_PROBE_STATUS_INVALID ||
        nova_probe_last(values, 0x80000000u, &last) != NOVA_PROBE_STATUS_INVALID ||
        nova_probe_last(values, 1u, nullptr) != NOVA_PROBE_STATUS_INVALID ||
        nova_probe_last(nullptr, 0u, nullptr) != NOVA_PROBE_STATUS_INVALID || last != 99u) {
        return false;
    }
    if (nova_probe_last(values, NOVA_PROBE_LAST_MAX_COUNT, &last) != NOVA_PROBE_STATUS_OK || last != digest) {
        return false;
    }

    // Verify all valid lengths [1..NOVA_PROBE_LAST_MAX_COUNT] using exact-sized heap buffers.
    for (uint32_t count = 1u; count <= NOVA_PROBE_LAST_MAX_COUNT; ++count) {
        uint32_t* buf = static_cast<uint32_t*>(heap.AllocElements(count, sizeof(uint32_t)));
        if (buf == nullptr) {
            return false;
        }
        for (uint32_t i = 0u; i < count; ++i) {
            buf[i] = 0x1000u + count * 10u + i;
        }
        uint32_t out = 0xAAAAAAAAu;
        const int32_t status = nova_probe_last(buf, count, &out);
        const uint32_t expected = buf[count - 1u];
        const bool freed = heap.FreeElements(buf, count, sizeof(uint32_t));
        if (!freed || status != NOVA_PROBE_STATUS_OK || out != expected) {
            return false;
        }
    }

    // Self-aliasing calls: output points inside values[0..count-1].
    uint32_t aliasBuf[NOVA_PROBE_LAST_MAX_COUNT] = {11u, 22u, 33u, 44u, 55u};
    if (nova_probe_last(aliasBuf, NOVA_PROBE_LAST_MAX_COUNT, &aliasBuf[0]) != NOVA_PROBE_STATUS_OK ||
        aliasBuf[0] != 55u) {
        return false;
    }
    if (nova_probe_last(aliasBuf, NOVA_PROBE_LAST_MAX_COUNT, &aliasBuf[NOVA_PROBE_LAST_MAX_COUNT - 1u]) !=
            NOVA_PROBE_STATUS_OK ||
        aliasBuf[NOVA_PROBE_LAST_MAX_COUNT - 1u] != 55u) {
        return false;
    }

    // Misaligned input and output pointers must be rejected without mutating memory.
    alignas(8) uint8_t rawBuf[16]{};
    memset(rawBuf, 0x5A, sizeof(rawBuf));
    const uint32_t* badValues = reinterpret_cast<const uint32_t*>(rawBuf + 1u);
    uint32_t* badOutput = reinterpret_cast<uint32_t*>(rawBuf + 1u);
    uint32_t sentinel = 0x13572468u;
    if (nova_probe_last(badValues, 1u, &sentinel) != NOVA_PROBE_STATUS_INVALID || sentinel != 0x13572468u) {
        return false;
    }
    if (nova_probe_last(values, 1u, badOutput) != NOVA_PROBE_STATUS_INVALID) {
        return false;
    }
    for (size_t i = 0u; i < sizeof(rawBuf); ++i) {
        if (rawBuf[i] != 0x5Au) {
            return false;
        }
    }
    return true;
}
#endif

} // namespace

int main() {
    // Single thread: verify primitive availability, not inter-thread ordering.
    std::atomic<uint32_t> published{0u};
    BoundedQueue<1u, uint16_t> small;
    const uint16_t item = 41u;
    uint16_t readBack = 0u;
    if (!small.TryWrite(&item, 1u) || !small.TryRead(readBack)) {
        return 3;
    }
    uint16_t received = 0u;
    std::swap(received, readBack);
    published.store(received, std::memory_order_release);
    if (published.load(std::memory_order_acquire) != 41u || readBack != 0u) {
        return 4;
    }

    uint32_t digest = 2166136261u;
    if (!CheckQueue<1u>(digest) || !CheckQueue<5u>(digest) || !CheckQueue<8u>(digest)) {
        return 1;
    }

    HeapTracker heap{};
    if (!CheckQueueBoundariesAndWraparound<1u>(heap) || !CheckQueueBoundariesAndWraparound<2u>(heap) ||
        !CheckQueueBoundariesAndWraparound<3u>(heap) || !CheckQueueBoundariesAndWraparound<5u>(heap) ||
        !CheckQueueBoundariesAndWraparound<7u>(heap) || !CheckQueueBoundariesAndWraparound<8u>(heap) ||
        !CheckQueueBoundariesAndWraparound<13u>(heap) || !CheckQueueBoundariesAndWraparound<16u>(heap) ||
        !CheckAlignedStructQueue()) {
        return 5;
    }

#ifdef NOVA_TEST_BRIDGE
    if (!CheckBridgeBoundaries(digest, heap)) {
        return 2;
    }
#endif

    if (!heap.IsZeroLeak() || heap.totalAllocs == 0u || heap.peakBytes == 0u) {
        return 6;
    }

    printf("%u\n", static_cast<unsigned>(digest));
    return 0;
}
