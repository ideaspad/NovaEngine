#pragma once

#include <stddef.h>
#include <stdint.h>
#include <limits>

namespace nova {

// Capacity rounding and byte-size checks shared by Foundation containers.
// All functions leave the output untouched on failure.

[[nodiscard]] constexpr bool IsPowerOfTwo(size_t value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

[[nodiscard]] constexpr bool IsValidAlignment(size_t alignment) noexcept {
    return IsPowerOfTwo(alignment);
}

// Godot core/typedefs.h nearest_power_of_2 semantics with an explicit upper bound.
// 0 -> 0, 1 -> 1, 5 -> 8, 2^31 -> 2^31, anything above 2^31 fails.
[[nodiscard]] constexpr bool NextPowerOf2(uint32_t count, uint32_t& result) noexcept {
    constexpr uint32_t kMaxRoundedCapacity = UINT32_C(0x80000000);
    if (count > kMaxRoundedCapacity) {
        return false;
    }
    if (count == 0) {
        result = 0;
        return true;
    }
    uint32_t value = count - 1;
    for (uint32_t shift = 1; shift < 32; shift <<= 1) {
        value |= value >> shift;
    }
    result = value + 1;
    return true;
}

// Width-correct nearest power of two for size_t. The largest representable
// power of two (2^(bits-1)) is allowed; requests above it fail explicitly.
[[nodiscard]] constexpr bool NextPowerOf2Size(size_t count, size_t& result) noexcept {
    if (count == 0) {
        result = 0;
        return true;
    }
    constexpr size_t kMaxPowerOfTwo = (std::numeric_limits<size_t>::max() >> 1) + 1;
    if (count > kMaxPowerOfTwo) {
        return false;
    }
    size_t value = count - 1;
    constexpr size_t kBits = sizeof(size_t) * 8;
    for (size_t shift = 1; shift < kBits; shift <<= 1) {
        value |= value >> shift;
    }
    result = value + 1;
    return true;
}

// Overflow-checked count * elementSize. Zero elements or zero-sized elements
// produce zero bytes. On failure outBytes is not modified.
[[nodiscard]] constexpr bool CheckByteSize(size_t count, size_t elementSize, size_t& outBytes) noexcept {
    if (count == 0 || elementSize == 0) {
        outBytes = 0;
        return true;
    }
    if (elementSize > std::numeric_limits<size_t>::max() / count) {
        return false;
    }
    outBytes = count * elementSize;
    return true;
}

// Overflow-checked a + b.
[[nodiscard]] constexpr bool CheckAddSize(size_t a, size_t b, size_t& out) noexcept {
    if (b > std::numeric_limits<size_t>::max() - a) {
        return false;
    }
    out = a + b;
    return true;
}

// Overflow-checked alignment round-up. alignment must be a non-zero power of two.
[[nodiscard]] constexpr bool AlignUpChecked(size_t value, size_t alignment, size_t& out) noexcept {
    if (!IsValidAlignment(alignment)) {
        return false;
    }
    const size_t mask = alignment - 1;
    if (value > std::numeric_limits<size_t>::max() - mask) {
        return false;
    }
    out = (value + mask) & ~mask;
    return true;
}

// Product followed by alignment padding, both overflow-checked.
[[nodiscard]] constexpr bool CheckAlignedByteSize(size_t count, size_t elementSize, size_t alignment,
                                                  size_t& outBytes) noexcept {
    if (!IsValidAlignment(alignment)) {
        return false;
    }
    size_t raw = 0;
    if (!CheckByteSize(count, elementSize, raw)) {
        return false;
    }
    return AlignUpChecked(raw, alignment, outBytes);
}

// Returns true iff alignment is a valid power of two and value is aligned to it.
[[nodiscard]] constexpr bool IsAligned(size_t value, size_t alignment) noexcept {
    if (!IsValidAlignment(alignment)) {
        return false;
    }
    return (value & (alignment - 1u)) == 0u;
}

// Alignment round-down guarded against invalid (zero or non-power-of-two) alignment.
[[nodiscard]] constexpr bool AlignDownChecked(size_t value, size_t alignment, size_t& out) noexcept {
    if (!IsValidAlignment(alignment)) {
        return false;
    }
    out = value & ~(alignment - 1u);
    return true;
}

// Underflow-checked a - b. On failure out is not modified.
[[nodiscard]] constexpr bool CheckSubSize(size_t a, size_t b, size_t& out) noexcept {
    if (b > a) {
        return false;
    }
    out = a - b;
    return true;
}

// Wraparound-safe slice bounds check: offset + count <= capacity without
// unsigned addition overflow (CPP_STYLE.md §4).
[[nodiscard]] constexpr bool CheckRangeSize(size_t capacity, size_t offset, size_t count) noexcept {
    return offset <= capacity && count <= capacity - offset;
}

// Overflow-safe geometric growth (2x clamping cleanly to maxCapacity). Fails
// without modifying outCapacity if requiredCapacity > maxCapacity or if
// currentCapacity already exceeds maxCapacity.
[[nodiscard]] constexpr bool GrowCapacity(size_t currentCapacity, size_t requiredCapacity, size_t maxCapacity,
                                          size_t& outCapacity) noexcept {
    if (requiredCapacity > maxCapacity || currentCapacity > maxCapacity) {
        return false;
    }
    if (currentCapacity >= requiredCapacity) {
        outCapacity = currentCapacity;
        return true;
    }
    size_t grown = requiredCapacity;
    if (currentCapacity != 0u) {
        if (currentCapacity > maxCapacity / 2u) {
            grown = maxCapacity;
        } else {
            const size_t doubled = currentCapacity * 2u;
            grown = doubled > requiredCapacity ? doubled : requiredCapacity;
        }
    }
    outCapacity = grown;
    return true;
}

// Atomic capacity growth + element byte-size + alignment overflow guard.
// Computes the maximum element count whose aligned byte size fits in size_t,
// grows cleanly without doubling wraparound, and writes both outputs only on
// complete success.
[[nodiscard]] constexpr bool GrowCapacityForBytes(size_t currentCapacity, size_t requiredCapacity, size_t elementSize,
                                                  size_t alignment, size_t& outCapacity, size_t& outBytes) noexcept {
    if (!IsValidAlignment(alignment)) {
        return false;
    }
    size_t maxElements = std::numeric_limits<size_t>::max();
    if (elementSize != 0u) {
        const size_t maxAlignedBytes = std::numeric_limits<size_t>::max() & ~(alignment - 1u);
        maxElements = maxAlignedBytes / elementSize;
    }
    size_t nextCapacity = 0u;
    if (!GrowCapacity(currentCapacity, requiredCapacity, maxElements, nextCapacity)) {
        return false;
    }
    size_t bytes = 0u;
    if (!CheckAlignedByteSize(nextCapacity, elementSize, alignment, bytes)) {
        return false;
    }
    outCapacity = nextCapacity;
    outBytes = bytes;
    return true;
}

// Overflow-checked total allocation size for an aligned header followed by
// count * elementSize payload bytes, rounded up to alignment.
[[nodiscard]] constexpr bool CheckHeaderPayloadSize(size_t headerBytes, size_t count, size_t elementSize,
                                                    size_t alignment, size_t& outTotalBytes) noexcept {
    if (!IsValidAlignment(alignment)) {
        return false;
    }
    size_t alignedHeader = 0u;
    if (!AlignUpChecked(headerBytes, alignment, alignedHeader)) {
        return false;
    }
    size_t payloadBytes = 0u;
    if (!CheckByteSize(count, elementSize, payloadBytes)) {
        return false;
    }
    size_t total = 0u;
    if (!CheckAddSize(alignedHeader, payloadBytes, total)) {
        return false;
    }
    return AlignUpChecked(total, alignment, outTotalBytes);
}

} // namespace nova
