#pragma once

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <type_traits>

namespace nova {

// Clamps a normalized color channel to [0, 1]; NaN, -Inf, -0.0f and negative
// values clamp to +0.0f, while +Inf and values >= 1.0f clamp to 1.0f.
[[nodiscard]] inline constexpr float ClampColorChannel01(float value) noexcept {
    if (!(value > 0.0f)) {
        return 0.0f;
    }
    if (value >= 1.0f) {
        return 1.0f;
    }
    return value;
}

// IEC 61966-2-1 sRGB [0, 1] -> linear [0, 1] with strict NaN/Inf/negative clamping.
[[nodiscard]] inline float SrgbToLinearChannel(float srgb) noexcept {
    const float clamped = ClampColorChannel01(srgb);
    if (clamped == 0.0f) {
        return 0.0f;
    }
    if (clamped == 1.0f) {
        return 1.0f;
    }
    if (clamped <= 0.04045f) {
        return ClampColorChannel01(clamped / 12.92f);
    }
    return ClampColorChannel01(powf((clamped + 0.055f) / 1.055f, 2.4f));
}

// IEC 61966-2-1 linear [0, 1] -> sRGB [0, 1] with strict NaN/Inf/negative clamping.
[[nodiscard]] inline float LinearToSrgbChannel(float linear) noexcept {
    const float clamped = ClampColorChannel01(linear);
    if (clamped == 0.0f) {
        return 0.0f;
    }
    if (clamped == 1.0f) {
        return 1.0f;
    }
    if (clamped <= 0.0031308f) {
        return ClampColorChannel01(clamped * 12.92f);
    }
    return ClampColorChannel01(1.055f * powf(clamped, 1.0f / 2.4f) - 0.055f);
}

[[nodiscard]] inline float SrgbByteToLinear(uint8_t channel) noexcept {
    return SrgbToLinearChannel(static_cast<float>(channel) / 255.0f);
}

[[nodiscard]] inline uint8_t LinearToSrgbByte(float linear) noexcept {
    const float srgb = LinearToSrgbChannel(linear);
    const double scaled = static_cast<double>(srgb) * 255.0 + 0.5;
    if (scaled >= 255.0) {
        return 255u;
    }
    return static_cast<uint8_t>(scaled);
}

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

    // Clamps straight [0, 1] floats (handling NaN/Inf/negative), premultiplies
    // RGB by alpha, and quantizes to RGBA8 with guaranteed r,g,b <= a.
    [[nodiscard]] static constexpr ColorRGBA8 FromFloatsPremultiplied(float red, float green, float blue,
                                                                      float alpha = 1.0f) noexcept {
        const float ca = ClampColorChannel01(alpha);
        const float cr = ClampColorChannel01(red) * ca;
        const float cg = ClampColorChannel01(green) * ca;
        const float cb = ClampColorChannel01(blue) * ca;
        return ColorRGBA8(FloatToByte(cr), FloatToByte(cg), FloatToByte(cb), FloatToByte(ca));
    }

    // Encodes linear RGB [0, 1] to sRGB bytes while keeping alpha linear.
    [[nodiscard]] static inline ColorRGBA8 FromLinearFloats(float red, float green, float blue,
                                                            float alpha = 1.0f) noexcept {
        return ColorRGBA8(LinearToSrgbByte(red), LinearToSrgbByte(green), LinearToSrgbByte(blue), FloatToByte(alpha));
    }

    constexpr void ToFloats(float& outRed, float& outGreen, float& outBlue, float& outAlpha) const noexcept {
        outRed = static_cast<float>(r) / 255.0f;
        outGreen = static_cast<float>(g) / 255.0f;
        outBlue = static_cast<float>(b) / 255.0f;
        outAlpha = static_cast<float>(a) / 255.0f;
    }

    inline void ToLinearFloats(float& outRed, float& outGreen, float& outBlue, float& outAlpha) const noexcept {
        outRed = SrgbByteToLinear(r);
        outGreen = SrgbByteToLinear(g);
        outBlue = SrgbByteToLinear(b);
        outAlpha = static_cast<float>(a) / 255.0f;
    }

    [[nodiscard]] constexpr ColorRGBA8 Premultiplied() const noexcept {
        return ColorRGBA8(static_cast<uint8_t>((static_cast<uint32_t>(r) * static_cast<uint32_t>(a) + 127u) / 255u),
                          static_cast<uint8_t>((static_cast<uint32_t>(g) * static_cast<uint32_t>(a) + 127u) / 255u),
                          static_cast<uint8_t>((static_cast<uint32_t>(b) * static_cast<uint32_t>(a) + 127u) / 255u),
                          a);
    }

    // Recovers straight RGBA8 from premultiplied RGBA8. Zero alpha maps to
    // Transparent() without dividing by zero; super-luminous channels (c >= a)
    // saturate to 255 without uint8_t wraparound.
    [[nodiscard]] constexpr ColorRGBA8 Unpremultiplied() const noexcept {
        if (a == 0u) {
            return Transparent();
        }
        if (a == 255u) {
            return *this;
        }
        return ColorRGBA8(UnpremultiplyByte(r, a), UnpremultiplyByte(g, a), UnpremultiplyByte(b, a), a);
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
        return scaled >= 255.0 ? 255u : static_cast<uint8_t>(scaled);
    }

    [[nodiscard]] static constexpr uint8_t UnpremultiplyByte(uint8_t channel, uint8_t alpha) noexcept {
        if (channel >= alpha) {
            return 255u;
        }
        const uint32_t a32 = static_cast<uint32_t>(alpha);
        return static_cast<uint8_t>((static_cast<uint32_t>(channel) * 255u + (a32 >> 1u)) / a32);
    }
};

static_assert(sizeof(ColorRGBA8) == 4);
static_assert(alignof(ColorRGBA8) == 1);
static_assert(std::is_trivially_copyable_v<ColorRGBA8>);
static_assert(std::is_standard_layout_v<ColorRGBA8>);
static_assert(offsetof(ColorRGBA8, r) == 0);
static_assert(offsetof(ColorRGBA8, g) == 1);
static_assert(offsetof(ColorRGBA8, b) == 2);
static_assert(offsetof(ColorRGBA8, a) == 3);

} // namespace nova
