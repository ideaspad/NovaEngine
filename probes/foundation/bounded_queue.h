// Adapted from Godot 4.5.1 core/typedefs.h and core/templates/ring_buffer.h.
// Copyright (c) 2014-present Godot Engine contributors.
// Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.
// MIT license and pinned sources: LICENSE-Godot.txt and sources.json.
#pragma once

#include <stdint.h>
#include <type_traits>

namespace nova::probe {

// Preserve zero. Reject overflow before updating the caller's output.
[[nodiscard]] constexpr bool RoundCapacity(uint32_t count, uint32_t& result) noexcept {
    if (count > (UINT32_C(1) << 31)) {
        return false;
    }
    if (count != 0) {
        --count;
        for (uint32_t shift = 1; shift < 32; shift *= 2) {
            count |= count >> shift;
        }
        ++count;
    }
    result = count;
    return true;
}

// Single owner, trivial values only. No partial write, no reserved empty slot.
template <uint32_t Limit, typename T = uint32_t> class BoundedQueue {
    static_assert(std::is_trivially_copyable_v<T> && std::is_trivially_default_constructible_v<T> &&
                  std::is_trivially_copy_assignable_v<T>);

    static constexpr uint32_t SlotCount() noexcept {
        uint32_t slots = 0;
        return RoundCapacity(Limit, slots) ? slots : 0;
    }
    static constexpr uint32_t kSlots = SlotCount();
    static_assert(kSlots != 0 && kSlots <= SIZE_MAX / sizeof(T));
    static constexpr uint32_t kMask = kSlots - 1;

public:
    [[nodiscard]] bool TryWrite(const T* values, uint32_t count) noexcept {
        if (count > Limit - m_count || (count != 0 && !values)) {
            return false;
        }
        for (uint32_t i = 0; i < count; ++i) {
            m_data[(m_head + m_count + i) & kMask] = values[i];
        }
        m_count += count;
        return true;
    }

    [[nodiscard]] bool TryRead(T& out) noexcept {
        if (m_count == 0) {
            return false;
        }
        out = m_data[m_head];
        m_head = (m_head + 1) & kMask;
        --m_count;
        return true;
    }

private:
    T m_data[kSlots]{};
    uint32_t m_head = 0;
    uint32_t m_count = 0;
};
} // namespace nova::probe
