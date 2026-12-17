#pragma once

#include <stdint.h>
#include <limits>

namespace nova {

// Strict deterministic integer arithmetic (MATH-03). All results are defined
// identically on 64-bit native and wasm32 targets. Failures leave out unchanged.

[[nodiscard]] inline bool DivFloor(int64_t a, int64_t b, int64_t& out) noexcept {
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

[[nodiscard]] inline bool ModFloor(int64_t a, int64_t b, int64_t& out) noexcept {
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

[[nodiscard]] inline bool DivFloor(int32_t a, int32_t b, int32_t& out) noexcept {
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

[[nodiscard]] inline bool ModFloor(int32_t a, int32_t b, int32_t& out) noexcept {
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

[[nodiscard]] inline bool CheckedAdd(int64_t a, int64_t b, int64_t& out) noexcept {
    const int64_t maximum = std::numeric_limits<int64_t>::max();
    const int64_t minimum = std::numeric_limits<int64_t>::min();
    if ((b > 0 && a > maximum - b) || (b < 0 && a < minimum - b)) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] inline bool CheckedSub(int64_t a, int64_t b, int64_t& out) noexcept {
    const int64_t maximum = std::numeric_limits<int64_t>::max();
    const int64_t minimum = std::numeric_limits<int64_t>::min();
    if ((b < 0 && a > maximum + b) || (b > 0 && a < minimum + b)) {
        return false;
    }
    out = a - b;
    return true;
}

[[nodiscard]] inline bool CheckedMul(int64_t a, int64_t b, int64_t& out) noexcept {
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

[[nodiscard]] inline bool CheckedAdd(int32_t a, int32_t b, int32_t& out) noexcept {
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

[[nodiscard]] inline bool CheckedSub(int32_t a, int32_t b, int32_t& out) noexcept {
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

[[nodiscard]] inline bool CheckedMul(int32_t a, int32_t b, int32_t& out) noexcept {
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

} // namespace nova
