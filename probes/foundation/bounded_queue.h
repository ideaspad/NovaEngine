/* Adapted from Godot 4.5.1 core/typedefs.h and core/templates/ring_buffer.h.
   Copyright (c) 2014-present Godot Engine contributors.
   Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.
   MIT license and pinned sources: LICENSE-Godot.txt and sources.json. */
#ifndef NOVA_PROBE_FOUNDATION_BOUNDED_QUEUE_H
#define NOVA_PROBE_FOUNDATION_BOUNDED_QUEUE_H

#include <stddef.h>
#include <stdint.h>

#if defined(_LIBCPP_VECTOR) || defined(_LIBCPP_STRING) || defined(_LIBCPP_STRING_VIEW) || defined(_LIBCPP_SPAN) || \
    defined(_LIBCPP_MAP) || defined(_LIBCPP_UNORDERED_MAP) || defined(_LIBCPP_DEQUE) || defined(_LIBCPP_LIST) ||   \
    defined(_LIBCPP_SET) || defined(_LIBCPP_IOSTREAM) || defined(_GLIBCXX_VECTOR) || defined(_GLIBCXX_STRING) ||   \
    defined(_GLIBCXX_STRING_VIEW) || defined(_GLIBCXX_SPAN) || defined(_GLIBCXX_MAP) ||                            \
    defined(_GLIBCXX_UNORDERED_MAP) || defined(_GLIBCXX_DEQUE) || defined(_GLIBCXX_LIST) ||                        \
    defined(_GLIBCXX_SET) || defined(_GLIBCXX_IOSTREAM) || defined(_VECTOR_) || defined(_STRING_) ||               \
    defined(_STRING_VIEW_) || defined(_SPAN_) || defined(_MAP_) || defined(_UNORDERED_MAP_) || defined(_DEQUE_) || \
    defined(_LIST_) || defined(_SET_) || defined(_IOSTREAM_)
#error "bounded_queue.h must not pull in STL container or string headers (ADR-0012)"
#endif

#if defined(RMLUI_CORE_SPAN_H) || defined(RMLUI_CORE_DEBUG_H) || defined(RMLUI_CORE_HEADER_H) || \
    defined(RMLUI_CONFIG_CONFIG_H)
#error "bounded_queue.h must not pull in vendor RmlUi headers (ADR-0012)"
#endif

#define NOVA_PROBE_MAX_ROUND_CAPACITY (UINT32_C(1) << 31)

#ifndef __cplusplus

typedef struct nova_probe_queue_u32_align_probe_ {
    char pad;
    uint32_t value;
} nova_probe_queue_u32_align_probe_;

#define NOVA_PROBE_QUEUE_ALIGNOF_U32 offsetof(nova_probe_queue_u32_align_probe_, value)
#define NOVA_PROBE_QUEUE_SA(cond, label) typedef char nova_probe_queue_sa_##label[(cond) ? 1 : -1]

NOVA_PROBE_QUEUE_SA(sizeof(uint32_t) == 4u, u32_size);
NOVA_PROBE_QUEUE_SA(NOVA_PROBE_MAX_ROUND_CAPACITY == UINT32_C(0x80000000), max_round_capacity);
NOVA_PROBE_QUEUE_SA(SIZE_MAX >= sizeof(uint32_t), size_max_at_least_u32);
NOVA_PROBE_QUEUE_SA(NOVA_PROBE_QUEUE_ALIGNOF_U32 >= 1u &&
                        (NOVA_PROBE_QUEUE_ALIGNOF_U32 & (NOVA_PROBE_QUEUE_ALIGNOF_U32 - 1u)) == 0u &&
                        NOVA_PROBE_QUEUE_ALIGNOF_U32 <= sizeof(uint32_t),
                    u32_align);

#undef NOVA_PROBE_QUEUE_SA
#undef NOVA_PROBE_QUEUE_ALIGNOF_U32

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 199901L
#define NOVA_PROBE_QUEUE_INLINE static inline
#elif defined(_MSC_VER)
#define NOVA_PROBE_QUEUE_INLINE static __inline
#else
#define NOVA_PROBE_QUEUE_INLINE static
#endif

/* C99 power-of-two capacity rounder. Preserves zero; rejects null or overflow
   before modifying *result. Returns 1 on success, 0 on failure. */
NOVA_PROBE_QUEUE_INLINE int nova_probe_round_capacity(uint32_t count, uint32_t* result) {
    uint32_t shift;
    if (result == NULL || count > NOVA_PROBE_MAX_ROUND_CAPACITY) {
        return 0;
    }
    if (count != UINT32_C(0)) {
        --count;
        for (shift = UINT32_C(1); shift < UINT32_C(32); shift *= UINT32_C(2)) {
            count |= count >> shift;
        }
        ++count;
    }
    *result = count;
    return 1;
}

#undef NOVA_PROBE_QUEUE_INLINE

#else /* __cplusplus */

#include <type_traits>

namespace nova::probe {

inline constexpr uint32_t kMaxRoundCapacity = NOVA_PROBE_MAX_ROUND_CAPACITY;

[[nodiscard]] constexpr bool IsPowerOfTwoU32(uint32_t value) noexcept {
    return value != 0u && (value & (value - 1u)) == 0u;
}

[[nodiscard]] constexpr bool IsPowerOfTwoSize(size_t value) noexcept {
    return value != 0u && (value & (value - 1u)) == 0u;
}

// Overflow-safe arithmetic helpers. Failure leaves out untouched.
[[nodiscard]] constexpr bool CheckedAddU32(uint32_t left, uint32_t right, uint32_t& out) noexcept {
    if (right > UINT32_MAX - left) {
        return false;
    }
    out = left + right;
    return true;
}

[[nodiscard]] constexpr bool CheckedMulSize(size_t left, size_t right, size_t& out) noexcept {
    if (right != 0u && left > SIZE_MAX / right) {
        return false;
    }
    out = left * right;
    return true;
}

// Preserve zero. Reject overflow before updating the caller's output.
[[nodiscard]] constexpr bool RoundCapacity(uint32_t count, uint32_t& result) noexcept {
    if (count > kMaxRoundCapacity) {
        return false;
    }
    if (count != 0u) {
        --count;
        for (uint32_t shift = 1u; shift < 32u; shift *= 2u) {
            count |= count >> shift;
        }
        ++count;
    }
    result = count;
    return true;
}

// Single owner, trivial values only. No partial write or read, no reserved empty slot.
template <uint32_t Limit, typename T = uint32_t> class BoundedQueue {
    static_assert(std::is_object_v<T> && !std::is_const_v<T> && !std::is_volatile_v<T>,
                  "BoundedQueue element type must be a non-cv-qualified object type");
    static_assert(std::is_trivially_copyable_v<T> && std::is_trivially_default_constructible_v<T> &&
                      std::is_trivially_copy_assignable_v<T> && std::is_trivially_destructible_v<T>,
                  "BoundedQueue requires trivial element types");
    static_assert(sizeof(T) > 0u && IsPowerOfTwoSize(alignof(T)) && (sizeof(T) % alignof(T)) == 0u,
                  "BoundedQueue element alignment and size invariants failed");
    static_assert(Limit > 0u && Limit <= kMaxRoundCapacity,
                  "BoundedQueue Limit must be in [1, 2^31]");

    static constexpr uint32_t SlotCount() noexcept {
        uint32_t slots = 0u;
        return RoundCapacity(Limit, slots) ? slots : 0u;
    }
    static constexpr uint32_t kSlots = SlotCount();
    static_assert(kSlots != 0u && kSlots >= Limit && IsPowerOfTwoU32(kSlots),
                  "BoundedQueue slot count must be a power of two >= Limit");
    static_assert(kSlots <= SIZE_MAX / sizeof(T),
                  "BoundedQueue storage byte size overflows size_t");
    static constexpr uint32_t kMask = kSlots - 1u;
    static_assert((kMask & kSlots) == 0u && (kMask + 1u) == kSlots,
                  "BoundedQueue wraparound mask invariant failed");

public:
    static constexpr uint32_t kLimit = Limit;
    static constexpr uint32_t kSlotCount = kSlots;
    static constexpr size_t kElementAlignment = alignof(T);

    constexpr BoundedQueue() noexcept = default;
    BoundedQueue(const BoundedQueue&) = delete;
    BoundedQueue& operator=(const BoundedQueue&) = delete;
    BoundedQueue(BoundedQueue&&) = delete;
    BoundedQueue& operator=(BoundedQueue&&) = delete;

    [[nodiscard]] constexpr uint32_t Count() const noexcept {
        return m_count;
    }

    [[nodiscard]] constexpr uint32_t Capacity() const noexcept {
        return Limit;
    }

    [[nodiscard]] constexpr uint32_t SlotCapacity() const noexcept {
        return kSlots;
    }

    [[nodiscard]] constexpr uint32_t Remaining() const noexcept {
        return (m_count <= Limit) ? (Limit - m_count) : 0u;
    }

    [[nodiscard]] constexpr bool IsEmpty() const noexcept {
        return m_count == 0u;
    }

    [[nodiscard]] constexpr bool IsFull() const noexcept {
        return m_count >= Limit;
    }

    [[nodiscard]] constexpr uint64_t TotalWritten() const noexcept {
        return m_totalWritten;
    }

    [[nodiscard]] constexpr uint64_t TotalRead() const noexcept {
        return m_totalRead;
    }

    [[nodiscard]] constexpr uint64_t TotalDiscarded() const noexcept {
        return m_totalDiscarded;
    }

    [[nodiscard]] constexpr uint64_t RejectedWrites() const noexcept {
        return m_rejectedWrites;
    }

    [[nodiscard]] constexpr uint64_t RejectedReads() const noexcept {
        return m_rejectedReads;
    }

    [[nodiscard]] constexpr bool TryWrite(const T* values, uint32_t count) noexcept {
        if (m_count > Limit || count > Limit - m_count) {
            AddSaturating(m_rejectedWrites, 1u);
            return false;
        }
        if (count == 0u) {
            return true;
        }
        if (values == nullptr || !IsValidExternalRange(values, count)) {
            AddSaturating(m_rejectedWrites, 1u);
            return false;
        }
        // m_head & kMask <= kSlots - 1 and m_count < Limit <= kSlots, so their sum <= 2^32 - 2.
        uint32_t slot = ((m_head & kMask) + m_count) & kMask;
        for (uint32_t i = 0u; i < count; ++i) {
            m_data[slot] = values[i];
            slot = (slot + 1u) & kMask;
        }
        m_count += count;
        AddSaturating(m_totalWritten, count);
        return true;
    }

    [[nodiscard]] constexpr bool TryPeek(T& out) const noexcept {
        if (m_count == 0u || m_count > Limit) {
            return false;
        }
        out = m_data[m_head & kMask];
        return true;
    }

    [[nodiscard]] constexpr bool TryRead(T& out) noexcept {
        if (m_count == 0u || m_count > Limit) {
            AddSaturating(m_rejectedReads, 1u);
            return false;
        }
        const uint32_t head = m_head & kMask;
        out = m_data[head];
        m_head = (head + 1u) & kMask;
        --m_count;
        AddSaturating(m_totalRead, 1u);
        return true;
    }

    [[nodiscard]] constexpr bool TryReadBatch(T* outValues, uint32_t count) noexcept {
        if (m_count > Limit || count > m_count) {
            AddSaturating(m_rejectedReads, 1u);
            return false;
        }
        if (count == 0u) {
            return true;
        }
        if (outValues == nullptr || !IsValidExternalRange(outValues, count)) {
            AddSaturating(m_rejectedReads, 1u);
            return false;
        }
        uint32_t slot = m_head & kMask;
        for (uint32_t i = 0u; i < count; ++i) {
            outValues[i] = m_data[slot];
            slot = (slot + 1u) & kMask;
        }
        m_head = slot;
        m_count -= count;
        AddSaturating(m_totalRead, count);
        return true;
    }

    constexpr void Clear() noexcept {
        if (m_count <= Limit) {
            AddSaturating(m_totalDiscarded, m_count);
        }
        for (uint32_t i = 0u; i < kSlots; ++i) {
            m_data[i] = T{};
        }
        m_head = 0u;
        m_count = 0u;
    }

private:
    static constexpr void AddSaturating(uint64_t& counter, uint64_t delta) noexcept {
        if (delta > UINT64_MAX - counter) {
            counter = UINT64_MAX;
        } else {
            counter += delta;
        }
    }

    [[nodiscard]] constexpr bool IsValidExternalRange(const T* ptr, uint32_t count) const noexcept {
        if (std::is_constant_evaluated()) {
            return ptr != nullptr && count <= Limit;
        }
        const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
        if ((addr & static_cast<uintptr_t>(alignof(T) - 1u)) != 0u) {
            return false;
        }
        const size_t byteCount = static_cast<size_t>(count) * sizeof(T);
        if (byteCount == 0u || static_cast<uintptr_t>(UINTPTR_MAX) - addr < static_cast<uintptr_t>(byteCount - 1u)) {
            return false;
        }
        const uintptr_t rangeLast = addr + static_cast<uintptr_t>(byteCount - 1u);
        const uintptr_t bufBegin = reinterpret_cast<uintptr_t>(m_data);
        const uintptr_t bufLast = bufBegin + static_cast<uintptr_t>(sizeof(m_data) - 1u);
        return !(addr <= bufLast && bufBegin <= rangeLast);
    }

    alignas(T) T m_data[kSlots]{};
    uint32_t m_head = 0u;
    uint32_t m_count = 0u;
    uint64_t m_totalWritten = 0u;
    uint64_t m_totalRead = 0u;
    uint64_t m_totalDiscarded = 0u;
    uint64_t m_rejectedWrites = 0u;
    uint64_t m_rejectedReads = 0u;
};

namespace detail {

constexpr bool VerifyHeaderInvariants() noexcept {
    uint32_t cap = 17u;
    if (!RoundCapacity(0u, cap) || cap != 0u) {
        return false;
    }
    if (!RoundCapacity(1u, cap) || cap != 1u || !RoundCapacity(2u, cap) || cap != 2u ||
        !RoundCapacity(3u, cap) || cap != 4u || !RoundCapacity(5u, cap) || cap != 8u ||
        !RoundCapacity(0x7FFFFFFFu, cap) || cap != 0x80000000u ||
        !RoundCapacity(0x80000000u, cap) || cap != 0x80000000u) {
        return false;
    }
    if (RoundCapacity(0x80000001u, cap) || RoundCapacity(UINT32_MAX, cap) || cap != 0x80000000u) {
        return false;
    }

    uint32_t sum = 99u;
    if (!CheckedAddU32(UINT32_MAX, 0u, sum) || sum != UINT32_MAX) {
        return false;
    }
    sum = 77u;
    if (CheckedAddU32(UINT32_MAX, 1u, sum) || sum != 77u) {
        return false;
    }

    size_t prod = 55u;
    if (!CheckedMulSize(SIZE_MAX, 0u, prod) || prod != 0u) {
        return false;
    }
    prod = 33u;
    if (CheckedMulSize(SIZE_MAX, 2u, prod) || prod != 33u) {
        return false;
    }

    BoundedQueue<5u, uint32_t> q;
    if (!q.IsEmpty() || q.IsFull() || q.Capacity() != 5u || q.SlotCapacity() != 8u || q.Remaining() != 5u) {
        return false;
    }
    uint32_t out = 123u;
    if (q.TryPeek(out) || q.TryRead(out) || out != 123u) {
        return false;
    }
    const uint32_t batchA[5] = {10u, 20u, 30u, 40u, 50u};
    if (!q.TryWrite(nullptr, 0u) || q.TryWrite(nullptr, 1u) || !q.TryWrite(batchA, 5u) || !q.IsFull()) {
        return false;
    }
    if (q.TryWrite(batchA, 1u) || q.TryWrite(batchA, UINT32_MAX) || !q.TryWrite(nullptr, 0u)) {
        return false;
    }
    uint32_t popped[3] = {0u, 0u, 0u};
    if (!q.TryPeek(out) || out != 10u || !q.TryReadBatch(popped, 3u) ||
        popped[0] != 10u || popped[1] != 20u || popped[2] != 30u || q.Count() != 2u) {
        return false;
    }
    const uint32_t batchB[3] = {60u, 70u, 80u};
    if (q.TryWrite(batchB, 4u) || !q.TryWrite(batchB, 3u) || !q.IsFull()) {
        return false;
    }
    if (q.TryReadBatch(popped, 6u) || q.Count() != 5u) {
        return false;
    }
    uint32_t expected = 40u;
    for (uint32_t i = 0u; i < 5u; ++i) {
        if (!q.TryRead(out) || out != expected) {
            return false;
        }
        expected += 10u;
    }
    return q.IsEmpty() && q.TotalWritten() == 8u && q.TotalRead() == 8u &&
           q.TotalDiscarded() == 0u && q.RejectedWrites() == 4u && q.RejectedReads() == 2u;
}

static_assert(VerifyHeaderInvariants(), "BoundedQueue header constexpr invariants failed");
static_assert(alignof(BoundedQueue<5u, uint32_t>) >= alignof(uint32_t), "Queue alignment must satisfy uint32_t");
static_assert(alignof(BoundedQueue<4u, uint64_t>) >= alignof(uint64_t), "Queue alignment must satisfy uint64_t");
static_assert(!std::is_copy_constructible_v<BoundedQueue<4u, uint32_t>> &&
                  !std::is_copy_assignable_v<BoundedQueue<4u, uint32_t>> &&
                  !std::is_move_constructible_v<BoundedQueue<4u, uint32_t>> &&
                  !std::is_move_assignable_v<BoundedQueue<4u, uint32_t>>,
              "BoundedQueue must remain non-copyable and non-movable (single owner)");

} // namespace detail
} // namespace nova::probe

#endif /* __cplusplus */

#endif /* NOVA_PROBE_FOUNDATION_BOUNDED_QUEUE_H */
