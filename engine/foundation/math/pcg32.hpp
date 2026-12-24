#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

namespace nova {

struct Pcg32State {
    uint64_t state = 0;
    uint64_t inc = 1;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return (inc & 1u) != 0u; }
    [[nodiscard]] constexpr bool operator==(const Pcg32State& other) const noexcept {
        return state == other.state && inc == other.inc;
    }
    [[nodiscard]] constexpr bool operator!=(const Pcg32State& other) const noexcept { return !(*this == other); }
};

static_assert(sizeof(Pcg32State) == 16);
static_assert(alignof(Pcg32State) == 8);
static_assert(std::is_trivially_copyable_v<Pcg32State>);
static_assert(std::is_standard_layout_v<Pcg32State>);
static_assert(offsetof(Pcg32State, state) == 0);
static_assert(offsetof(Pcg32State, inc) == 8);

// Deterministic versioned PCG32 random stream (MATH-04). Same seed and stream
// id produce the same sequence regardless of thread, and state snapshots can
// be restored exactly. The algorithm version is part of the replay format.
class Pcg32 {
public:
    static constexpr uint32_t kAlgorithmVersion = 1;

    constexpr Pcg32() noexcept { Seed(0, 1); }
    constexpr Pcg32(uint64_t seed, uint64_t streamId) noexcept { Seed(seed, streamId); }

    constexpr void Seed(uint64_t seed, uint64_t streamId) noexcept {
        m_state = 0;
        m_inc = (streamId << 1u) | 1u;
        Step();
        m_state += seed;
        Step();
    }

    [[nodiscard]] constexpr uint32_t NextU32() noexcept {
        const uint64_t oldState = m_state;
        Step();
        const uint32_t xorshifted = static_cast<uint32_t>(((oldState >> 18u) ^ oldState) >> 27u);
        const uint32_t rotation = static_cast<uint32_t>(oldState >> 59u);
        return (xorshifted >> rotation) | (xorshifted << ((32u - rotation) & 31u));
    }

    // Draws two outputs in a fixed order: high 32 bits first, then low 32 bits.
    [[nodiscard]] constexpr uint64_t NextU64() noexcept {
        const uint64_t high = static_cast<uint64_t>(NextU32());
        const uint64_t low = static_cast<uint64_t>(NextU32());
        return (high << 32) | low;
    }

    // Unbiased bounded sample in [0, bound) via rejection. bound == 0 fails
    // leaving out and RNG state intact.
    [[nodiscard]] constexpr bool NextBound(uint32_t bound, uint32_t& out) noexcept {
        if (bound == 0u) {
            return false;
        }
        const uint32_t threshold = (0u - bound) % bound;
        uint32_t value = 0u;
        do {
            value = NextU32();
        } while (value < threshold);
        out = value % bound;
        return true;
    }

    // Unbiased 64-bit bounded sample in [0, bound) via rejection. bound == 0
    // fails leaving out and RNG state intact.
    [[nodiscard]] constexpr bool NextBound64(uint64_t bound, uint64_t& out) noexcept {
        if (bound == 0u) {
            return false;
        }
        const uint64_t threshold = (UINT64_C(0) - bound) % bound;
        uint64_t value = 0u;
        do {
            value = NextU64();
        } while (value < threshold);
        out = value % bound;
        return true;
    }

    // Unbiased inclusive unsigned range [minInclusive, maxInclusive]. Inverted
    // bounds fail leaving out and RNG state intact. Handles full [0, UINT32_MAX]
    // range without (span + 1) wraparound.
    [[nodiscard]] constexpr bool NextRange(uint32_t minInclusive, uint32_t maxInclusive, uint32_t& out) noexcept {
        if (minInclusive > maxInclusive) {
            return false;
        }
        const uint32_t span = maxInclusive - minInclusive;
        if (span == UINT32_MAX) {
            out = NextU32();
            return true;
        }
        uint32_t offset = 0u;
        (void)NextBound(span + 1u, offset);
        out = minInclusive + offset;
        return true;
    }

    // Unbiased inclusive signed range [minInclusive, maxInclusive]. Inverted
    // bounds fail leaving out and RNG state intact. Handles full
    // [INT32_MIN, INT32_MAX] range without signed subtraction overflow.
    [[nodiscard]] constexpr bool NextRange(int32_t minInclusive, int32_t maxInclusive, int32_t& out) noexcept {
        if (minInclusive > maxInclusive) {
            return false;
        }
        const uint32_t minBits = static_cast<uint32_t>(minInclusive);
        const uint32_t maxBits = static_cast<uint32_t>(maxInclusive);
        const uint32_t span = maxBits - minBits;
        if (span == UINT32_MAX) {
            out = static_cast<int32_t>(NextU32());
            return true;
        }
        uint32_t offset = 0u;
        (void)NextBound(span + 1u, offset);
        out = static_cast<int32_t>(minBits + offset);
        return true;
    }

    // O(log delta) deterministic jump-ahead (or rewind via two's complement
    // negative delta) matching delta calls to Step().
    constexpr void Advance(uint64_t delta) noexcept {
        uint64_t curMult = UINT64_C(6364136223846793005);
        uint64_t curPlus = m_inc;
        uint64_t accMult = 1u;
        uint64_t accPlus = 0u;
        while (delta > 0u) {
            if ((delta & 1u) != 0u) {
                accMult *= curMult;
                accPlus = accPlus * curMult + curPlus;
            }
            curPlus = (curMult + 1u) * curPlus;
            curMult *= curMult;
            delta >>= 1u;
        }
        m_state = accMult * m_state + accPlus;
    }

    [[nodiscard]] constexpr float NextFloat01() noexcept {
        const uint32_t bits = NextU32() >> 8;
        return static_cast<float>(bits) * (1.0f / 16777216.0f);
    }

    [[nodiscard]] constexpr Pcg32State Snapshot() const noexcept { return Pcg32State{m_state, m_inc}; }

    // Rejects corrupt states with even increment (which violate PCG's odd-inc
    // full-period invariant and could cause NextBound rejection loops to stall).
    [[nodiscard]] constexpr bool TryRestore(const Pcg32State& state) noexcept {
        if (!state.IsValid()) {
            return false;
        }
        m_state = state.state;
        m_inc = state.inc;
        return true;
    }

    // Restores state while enforcing PCG's odd-increment invariant.
    constexpr void Restore(const Pcg32State& state) noexcept {
        m_state = state.state;
        m_inc = state.inc | 1u;
    }

    [[nodiscard]] constexpr uint64_t State() const noexcept { return m_state; }
    [[nodiscard]] constexpr uint64_t Increment() const noexcept { return m_inc; }
    [[nodiscard]] constexpr uint32_t Version() const noexcept { return kAlgorithmVersion; }

    [[nodiscard]] constexpr bool operator==(const Pcg32& other) const noexcept {
        return m_state == other.m_state && m_inc == other.m_inc;
    }

private:
    constexpr void Step() noexcept { m_state = m_state * UINT64_C(6364136223846793005) + m_inc; }

    uint64_t m_state = 0;
    uint64_t m_inc = 1;
};

static_assert(sizeof(Pcg32) == 16);
static_assert(alignof(Pcg32) == 8);
static_assert(std::is_trivially_copyable_v<Pcg32>);

} // namespace nova
