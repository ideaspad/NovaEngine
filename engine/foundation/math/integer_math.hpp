#pragma once

#include <stdint.h>
#include <limits>

namespace nova {

// Strict deterministic integer arithmetic (MATH-03). All results are defined
// identically on 64-bit native and wasm32 targets. Failures leave out unchanged.

[[nodiscard]] constexpr bool DivFloor(int64_t a, int64_t b, int64_t& out) noexcept {
    if (b == 0) {
        return false;
    }
    if (a == std::numeric_limits<int64_t>::min() && b == -1) {
        return false;
    }
    int64_t quotient = a / b;
    const int64_t remainder = a % b;
    if (remainder != 0 && ((remainder < 0) != (b < 0))) {
        --quotient;
    }
    out = quotient;
    return true;
}

[[nodiscard]] constexpr bool ModFloor(int64_t a, int64_t b, int64_t& out) noexcept {
    if (b == 0) {
        return false;
    }
    if (a == std::numeric_limits<int64_t>::min() && b == -1) {
        return false;
    }
    int64_t remainder = a % b;
    if (remainder != 0 && ((remainder < 0) != (b < 0))) {
        remainder += b;
    }
    out = remainder;
    return true;
}

[[nodiscard]] constexpr bool DivFloor(int32_t a, int32_t b, int32_t& out) noexcept {
    int64_t result = 0;
    if (!DivFloor(static_cast<int64_t>(a), static_cast<int64_t>(b), result)) {
        return false;
    }
    if (result < static_cast<int64_t>(std::numeric_limits<int32_t>::min()) ||
        result > static_cast<int64_t>(std::numeric_limits<int32_t>::max())) {
        return false;
    }
    out = static_cast<int32_t>(result);
    return true;
}

[[nodiscard]] constexpr bool ModFloor(int32_t a, int32_t b, int32_t& out) noexcept {
    if (a == std::numeric_limits<int32_t>::min() && b == -1) {
        return false;
    }
    int64_t result = 0;
    if (!ModFloor(static_cast<int64_t>(a), static_cast<int64_t>(b), result)) {
        return false;
    }
    out = static_cast<int32_t>(result);
    return true;
}

[[nodiscard]] constexpr bool CheckedAdd(int64_t a, int64_t b, int64_t& out) noexcept {
    const int64_t maximum = std::numeric_limits<int64_t>::max();
    const int64_t minimum = std::numeric_limits<int64_t>::min();
    if ((b > 0 && a > maximum - b) || (b < 0 && a < minimum - b)) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] constexpr bool CheckedSub(int64_t a, int64_t b, int64_t& out) noexcept {
    const int64_t maximum = std::numeric_limits<int64_t>::max();
    const int64_t minimum = std::numeric_limits<int64_t>::min();
    if ((b < 0 && a > maximum + b) || (b > 0 && a < minimum + b)) {
        return false;
    }
    out = a - b;
    return true;
}

[[nodiscard]] constexpr bool CheckedMul(int64_t a, int64_t b, int64_t& out) noexcept {
    const int64_t maximum = std::numeric_limits<int64_t>::max();
    const int64_t minimum = std::numeric_limits<int64_t>::min();
    if (a == 0 || b == 0) {
        out = 0;
        return true;
    }
    const bool negative = (a < 0) != (b < 0);
    const uint64_t magnitudeA = a < 0 ? static_cast<uint64_t>(-(a + 1)) + 1 : static_cast<uint64_t>(a);
    const uint64_t magnitudeB = b < 0 ? static_cast<uint64_t>(-(b + 1)) + 1 : static_cast<uint64_t>(b);
    const uint64_t limit = negative ? static_cast<uint64_t>(maximum) + 1 : static_cast<uint64_t>(maximum);
    if (magnitudeA > limit / magnitudeB) {
        return false;
    }
    const uint64_t magnitude = magnitudeA * magnitudeB;
    if (negative) {
        if (magnitude == static_cast<uint64_t>(maximum) + 1) {
            out = minimum;
        } else {
            out = -static_cast<int64_t>(magnitude);
        }
    } else {
        out = static_cast<int64_t>(magnitude);
    }
    return true;
}

[[nodiscard]] constexpr bool CheckedAdd(int32_t a, int32_t b, int32_t& out) noexcept {
    int64_t result = 0;
    if (!CheckedAdd(static_cast<int64_t>(a), static_cast<int64_t>(b), result)) {
        return false;
    }
    if (result < static_cast<int64_t>(std::numeric_limits<int32_t>::min()) ||
        result > static_cast<int64_t>(std::numeric_limits<int32_t>::max())) {
        return false;
    }
    out = static_cast<int32_t>(result);
    return true;
}

[[nodiscard]] constexpr bool CheckedSub(int32_t a, int32_t b, int32_t& out) noexcept {
    int64_t result = 0;
    if (!CheckedSub(static_cast<int64_t>(a), static_cast<int64_t>(b), result)) {
        return false;
    }
    if (result < static_cast<int64_t>(std::numeric_limits<int32_t>::min()) ||
        result > static_cast<int64_t>(std::numeric_limits<int32_t>::max())) {
        return false;
    }
    out = static_cast<int32_t>(result);
    return true;
}

[[nodiscard]] constexpr bool CheckedMul(int32_t a, int32_t b, int32_t& out) noexcept {
    int64_t result = 0;
    if (!CheckedMul(static_cast<int64_t>(a), static_cast<int64_t>(b), result)) {
        return false;
    }
    if (result < static_cast<int64_t>(std::numeric_limits<int32_t>::min()) ||
        result > static_cast<int64_t>(std::numeric_limits<int32_t>::max())) {
        return false;
    }
    out = static_cast<int32_t>(result);
    return true;
}

[[nodiscard]] constexpr bool CheckedAdd(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b > std::numeric_limits<uint64_t>::max() - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] constexpr bool CheckedAdd(uint32_t a, uint32_t b, uint32_t& out) noexcept {
    if (b > std::numeric_limits<uint32_t>::max() - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] constexpr bool CheckedSub(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b > a) {
        return false;
    }
    out = a - b;
    return true;
}

[[nodiscard]] constexpr bool CheckedSub(uint32_t a, uint32_t b, uint32_t& out) noexcept {
    if (b > a) {
        return false;
    }
    out = a - b;
    return true;
}

[[nodiscard]] constexpr bool CheckedMul(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (a == 0u || b == 0u) {
        out = 0u;
        return true;
    }
    if (a > std::numeric_limits<uint64_t>::max() / b) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] constexpr bool CheckedMul(uint32_t a, uint32_t b, uint32_t& out) noexcept {
    if (a == 0u || b == 0u) {
        out = 0u;
        return true;
    }
    if (a > std::numeric_limits<uint32_t>::max() / b) {
        return false;
    }
    out = a * b;
    return true;
}

// Overflow- and zero-divisor-checked truncating division and remainder.
[[nodiscard]] constexpr bool CheckedDiv(int64_t a, int64_t b, int64_t& out) noexcept {
    if (b == 0 || (a == std::numeric_limits<int64_t>::min() && b == -1)) {
        return false;
    }
    out = a / b;
    return true;
}

[[nodiscard]] constexpr bool CheckedDiv(int32_t a, int32_t b, int32_t& out) noexcept {
    if (b == 0 || (a == std::numeric_limits<int32_t>::min() && b == -1)) {
        return false;
    }
    out = a / b;
    return true;
}

[[nodiscard]] constexpr bool CheckedDiv(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b == 0u) {
        return false;
    }
    out = a / b;
    return true;
}

[[nodiscard]] constexpr bool CheckedDiv(uint32_t a, uint32_t b, uint32_t& out) noexcept {
    if (b == 0u) {
        return false;
    }
    out = a / b;
    return true;
}

[[nodiscard]] constexpr bool CheckedMod(int64_t a, int64_t b, int64_t& out) noexcept {
    if (b == 0 || (a == std::numeric_limits<int64_t>::min() && b == -1)) {
        return false;
    }
    out = a % b;
    return true;
}

[[nodiscard]] constexpr bool CheckedMod(int32_t a, int32_t b, int32_t& out) noexcept {
    if (b == 0 || (a == std::numeric_limits<int32_t>::min() && b == -1)) {
        return false;
    }
    out = a % b;
    return true;
}

[[nodiscard]] constexpr bool CheckedMod(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b == 0u) {
        return false;
    }
    out = a % b;
    return true;
}

[[nodiscard]] constexpr bool CheckedMod(uint32_t a, uint32_t b, uint32_t& out) noexcept {
    if (b == 0u) {
        return false;
    }
    out = a % b;
    return true;
}

// Overflow-safe unsigned ceiling division ceil(a / b) without (a + b - 1) wrap.
[[nodiscard]] constexpr bool DivCeil(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b == 0u) {
        return false;
    }
    if (a == 0u) {
        out = 0u;
        return true;
    }
    out = (a - 1u) / b + 1u;
    return true;
}

[[nodiscard]] constexpr bool DivCeil(uint32_t a, uint32_t b, uint32_t& out) noexcept {
    if (b == 0u) {
        return false;
    }
    if (a == 0u) {
        out = 0u;
        return true;
    }
    out = (a - 1u) / b + 1u;
    return true;
}

// Checked shifts rejecting shift >= bitwidth (UB) and bit-loss / signed overflow.
[[nodiscard]] constexpr bool CheckedShl(uint64_t value, uint32_t shift, uint64_t& out) noexcept {
    if (shift >= 64u) {
        return false;
    }
    if (shift == 0u) {
        out = value;
        return true;
    }
    if ((value >> (64u - shift)) != 0u) {
        return false;
    }
    out = value << shift;
    return true;
}

[[nodiscard]] constexpr bool CheckedShl(uint32_t value, uint32_t shift, uint32_t& out) noexcept {
    if (shift >= 32u) {
        return false;
    }
    if (shift == 0u) {
        out = value;
        return true;
    }
    if ((value >> (32u - shift)) != 0u) {
        return false;
    }
    out = value << shift;
    return true;
}

[[nodiscard]] constexpr bool CheckedShl(int64_t value, uint32_t shift, int64_t& out) noexcept {
    if (shift >= 64u) {
        return false;
    }
    if (shift == 0u || value == 0) {
        out = value;
        return true;
    }
    if (shift == 63u) {
        if (value == -1) {
            out = std::numeric_limits<int64_t>::min();
            return true;
        }
        return false;
    }
    const int64_t maxAllowed = std::numeric_limits<int64_t>::max() >> shift;
    const int64_t minAllowed = std::numeric_limits<int64_t>::min() >> shift;
    if (value > maxAllowed || value < minAllowed) {
        return false;
    }
    out = static_cast<int64_t>(static_cast<uint64_t>(value) << shift);
    return true;
}

[[nodiscard]] constexpr bool CheckedShl(int32_t value, uint32_t shift, int32_t& out) noexcept {
    if (shift >= 32u) {
        return false;
    }
    if (shift == 0u || value == 0) {
        out = value;
        return true;
    }
    if (shift == 31u) {
        if (value == -1) {
            out = std::numeric_limits<int32_t>::min();
            return true;
        }
        return false;
    }
    const int32_t maxAllowed = std::numeric_limits<int32_t>::max() >> shift;
    const int32_t minAllowed = std::numeric_limits<int32_t>::min() >> shift;
    if (value > maxAllowed || value < minAllowed) {
        return false;
    }
    out = static_cast<int32_t>(static_cast<uint32_t>(value) << shift);
    return true;
}

[[nodiscard]] constexpr bool CheckedShr(uint64_t value, uint32_t shift, uint64_t& out) noexcept {
    if (shift >= 64u) {
        return false;
    }
    out = value >> shift;
    return true;
}

[[nodiscard]] constexpr bool CheckedShr(uint32_t value, uint32_t shift, uint32_t& out) noexcept {
    if (shift >= 32u) {
        return false;
    }
    out = value >> shift;
    return true;
}

[[nodiscard]] constexpr bool CheckedShr(int64_t value, uint32_t shift, int64_t& out) noexcept {
    if (shift >= 64u) {
        return false;
    }
    out = value >> shift;
    return true;
}

[[nodiscard]] constexpr bool CheckedShr(int32_t value, uint32_t shift, int32_t& out) noexcept {
    if (shift >= 32u) {
        return false;
    }
    out = value >> shift;
    return true;
}

// Checked power-of-two align-up rejecting alignment == 0, non-power-of-two,
// and wraparound above the integer maximum.
[[nodiscard]] constexpr bool CheckedAlignUp(uint64_t value, uint64_t alignment, uint64_t& out) noexcept {
    if (alignment == 0u || (alignment & (alignment - 1u)) != 0u) {
        return false;
    }
    const uint64_t mask = alignment - 1u;
    if (value > std::numeric_limits<uint64_t>::max() - mask) {
        return false;
    }
    out = (value + mask) & ~mask;
    return true;
}

[[nodiscard]] constexpr bool CheckedAlignUp(uint32_t value, uint32_t alignment, uint32_t& out) noexcept {
    if (alignment == 0u || (alignment & (alignment - 1u)) != 0u) {
        return false;
    }
    const uint32_t mask = alignment - 1u;
    if (value > std::numeric_limits<uint32_t>::max() - mask) {
        return false;
    }
    out = (value + mask) & ~mask;
    return true;
}

// Checked align-up to any positive multiple (not restricted to powers of two),
// rejecting multiple == 0 and overflow.
[[nodiscard]] constexpr bool CheckedAlignUpMultiple(uint64_t value, uint64_t multiple, uint64_t& out) noexcept {
    if (multiple == 0u) {
        return false;
    }
    const uint64_t rem = value % multiple;
    if (rem == 0u) {
        out = value;
        return true;
    }
    const uint64_t add = multiple - rem;
    if (value > std::numeric_limits<uint64_t>::max() - add) {
        return false;
    }
    out = value + add;
    return true;
}

[[nodiscard]] constexpr bool CheckedAlignUpMultiple(uint32_t value, uint32_t multiple, uint32_t& out) noexcept {
    if (multiple == 0u) {
        return false;
    }
    const uint32_t rem = value % multiple;
    if (rem == 0u) {
        out = value;
        return true;
    }
    const uint32_t add = multiple - rem;
    if (value > std::numeric_limits<uint32_t>::max() - add) {
        return false;
    }
    out = value + add;
    return true;
}

} // namespace nova
