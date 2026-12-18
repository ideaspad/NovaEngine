#pragma once

#include <stdint.h>

namespace nova {

struct Pcg32State {
    uint64_t state = 0;
    uint64_t inc = 1;
};

// Deterministic versioned PCG32 random stream (MATH-04). Same seed and stream
// id produce the same sequence regardless of thread, and state snapshots can
// be restored exactly. The algorithm version is part of the replay format.
class Pcg32 {
public:
    static constexpr uint32_t kAlgorithmVersion = 1;

    Pcg32() noexcept { Seed(0, 1); }
    Pcg32(uint64_t seed, uint64_t streamId) noexcept { Seed(seed, streamId); }

    void Seed(uint64_t seed, uint64_t streamId) noexcept {
        m_state = 0;
        m_inc = (streamId << 1u) | 1u;
        Step();
        m_state += seed;
        Step();
    }

    [[nodiscard]] uint32_t NextU32() noexcept {
        const uint64_t oldState = m_state;
        Step();
        const uint32_t xorshifted = static_cast<uint32_t>(((oldState >> 18u) ^ oldState) >> 27u);
        const uint32_t rotation = static_cast<uint32_t>(oldState >> 59u);
        return (xorshifted >> rotation) | (xorshifted << ((32u - rotation) & 31u));
    }

    // Draws two outputs in a fixed order: high 32 bits first, then low 32 bits.
    [[nodiscard]] uint64_t NextU64() noexcept {
        const uint64_t high = static_cast<uint64_t>(NextU32());
        const uint64_t low = static_cast<uint64_t>(NextU32());
        return (high << 32) | low;
    }

    // Unbiased bounded sample via rejection. bound == 0 fails leaving out intact.
    [[nodiscard]] bool NextBound(uint32_t bound, uint32_t& out) noexcept {
        if (bound == 0) {
            return false;
        }
        const uint32_t threshold = (0u - bound) % bound;
        uint32_t value = 0;
        do {
            value = NextU32();
        } while (value < threshold);
        out = value % bound;
        return true;
    }

    [[nodiscard]] float NextFloat01() noexcept {
        const uint32_t bits = NextU32() >> 8;
        return static_cast<float>(bits) * (1.0f / 16777216.0f);
    }

    [[nodiscard]] Pcg32State Snapshot() const noexcept { return Pcg32State{m_state, m_inc}; }

    // Rejects corrupt states with even increment (which violate PCG's odd-inc
    // full-period invariant and could cause NextBound rejection loops to stall).
    [[nodiscard]] bool TryRestore(const Pcg32State& state) noexcept {
        if ((state.inc & 1u) == 0u) {
            return false;
        }
        m_state = state.state;
        m_inc = state.inc;
        return true;
    }

    // Restores state while enforcing PCG's odd-increment invariant.
    void Restore(const Pcg32State& state) noexcept {
        m_state = state.state;
        m_inc = state.inc | 1u;
    }

    [[nodiscard]] uint64_t State() const noexcept { return m_state; }
    [[nodiscard]] uint64_t Increment() const noexcept { return m_inc; }
    [[nodiscard]] constexpr uint32_t Version() const noexcept { return kAlgorithmVersion; }

    [[nodiscard]] bool operator==(const Pcg32& other) const noexcept {
        return m_state == other.m_state && m_inc == other.m_inc;
    }

private:
    void Step() noexcept { m_state = m_state * UINT64_C(6364136223846793005) + m_inc; }

    uint64_t m_state = 0;
    uint64_t m_inc = 1;
};

} // namespace nova
