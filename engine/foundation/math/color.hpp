#pragma once

#include <stdint.h>

namespace nova {

// 32-bit RGBA8 color value with memory-order bytes [R, G, B, A], matching GPU
// Unorm8x4 vertex attributes and little-endian packed 0xAABBGGRR layout.
struct ColorRGBA8 {
    uint8_t r = 255u;
    uint8_t g = 255u;
    uint8_t b = 255u;
    uint8_t a = 255u;

    constexpr ColorRGBA8() noexcept = default;
    constexpr ColorRGBA8(uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha = 255u) noexcept
        : r(red), g(green), b(blue), a(alpha) {}

    [[nodiscard]] constexpr uint32_t PackRGBA() const noexcept {
        return static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8u) |
               (static_cast<uint32_t>(b) << 16u) | (static_cast<uint32_t>(a) << 24u);
    }

    [[nodiscard]] static constexpr ColorRGBA8 UnpackRGBA(uint32_t packed) noexcept {
        return ColorRGBA8(static_cast<uint8_t>(packed & 0xFFu), static_cast<uint8_t>((packed >> 8u) & 0xFFu),
                          static_cast<uint8_t>((packed >> 16u) & 0xFFu),
                          static_cast<uint8_t>((packed >> 24u) & 0xFFu));
    }

    // Converts normalized [0, 1] floats to 8-bit channels; NaN and values <= 0
    // clamp to 0, values >= 1 (including +Inf) clamp to 255.
    [[nodiscard]] static constexpr ColorRGBA8 FromFloats(float red, float green, float blue,
                                                         float alpha = 1.0f) noexcept {
        return ColorRGBA8(FloatToByte(red), FloatToByte(green), FloatToByte(blue), FloatToByte(alpha));
    }

    [[nodiscard]] constexpr ColorRGBA8 Premultiplied() const noexcept {
        return ColorRGBA8(static_cast<uint8_t>((static_cast<uint32_t>(r) * static_cast<uint32_t>(a) + 127u) / 255u),
                          static_cast<uint8_t>((static_cast<uint32_t>(g) * static_cast<uint32_t>(a) + 127u) / 255u),
                          static_cast<uint8_t>((static_cast<uint32_t>(b) * static_cast<uint32_t>(a) + 127u) / 255u),
                          a);
    }

    [[nodiscard]] constexpr bool operator==(ColorRGBA8 other) const noexcept {
        return r == other.r && g == other.g && b == other.b && a == other.a;
    }
    [[nodiscard]] constexpr bool operator!=(ColorRGBA8 other) const noexcept { return !(*this == other); }

    [[nodiscard]] static constexpr ColorRGBA8 White() noexcept { return ColorRGBA8(255u, 255u, 255u, 255u); }
    [[nodiscard]] static constexpr ColorRGBA8 Black() noexcept { return ColorRGBA8(0u, 0u, 0u, 255u); }
    [[nodiscard]] static constexpr ColorRGBA8 Transparent() noexcept { return ColorRGBA8(0u, 0u, 0u, 0u); }

private:
    [[nodiscard]] static constexpr uint8_t FloatToByte(float value) noexcept {
        if (!(value > 0.0f)) {
            return 0u;
        }
        if (value >= 1.0f) {
            return 255u;
        }
        const double scaled = static_cast<double>(value) * 255.0 + 0.5;
        return static_cast<uint8_t>(scaled);
    }
};

static_assert(sizeof(ColorRGBA8) == 4);
static_assert(alignof(ColorRGBA8) == 1);

} // namespace nova
