#pragma once

#include <math.h>
#include <limits>

namespace nova {

[[nodiscard]] inline constexpr float AbsFloat(float value) noexcept { return value < 0.0f ? -value : value; }

[[nodiscard]] inline constexpr bool IsFiniteFloat(float value) noexcept {
    return value >= -std::numeric_limits<float>::max() && value <= std::numeric_limits<float>::max();
}

// 2D vector. 2D coordinates use +Y down per kernel.md §2.
struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;

    constexpr Vec2() noexcept = default;
    constexpr Vec2(float xValue, float yValue) noexcept : x(xValue), y(yValue) {}

    [[nodiscard]] constexpr Vec2 operator+(Vec2 other) const noexcept { return Vec2(x + other.x, y + other.y); }
    [[nodiscard]] constexpr Vec2 operator-(Vec2 other) const noexcept { return Vec2(x - other.x, y - other.y); }
    [[nodiscard]] constexpr Vec2 operator-() const noexcept { return Vec2(-x, -y); }
    [[nodiscard]] constexpr Vec2 operator*(float scalar) const noexcept { return Vec2(x * scalar, y * scalar); }
    [[nodiscard]] constexpr Vec2 operator/(float scalar) const noexcept { return Vec2(x / scalar, y / scalar); }
    constexpr Vec2& operator+=(Vec2 other) noexcept {
        x += other.x;
        y += other.y;
        return *this;
    }
    constexpr Vec2& operator-=(Vec2 other) noexcept {
        x -= other.x;
        y -= other.y;
        return *this;
    }
    constexpr Vec2& operator*=(float scalar) noexcept {
        x *= scalar;
        y *= scalar;
        return *this;
    }

    [[nodiscard]] constexpr float LengthSquared() const noexcept { return x * x + y * y; }
    [[nodiscard]] inline float Length() const noexcept {
        if (!IsFinite()) {
            return sqrtf(LengthSquared());
        }
        const float lengthSquared = LengthSquared();
        if (IsFiniteFloat(lengthSquared) && lengthSquared > 0.0f) {
            return sqrtf(lengthSquared);
        }
        const float absX = AbsFloat(x);
        const float absY = AbsFloat(y);
        const float maxAbs = absX > absY ? absX : absY;
        if (!(maxAbs > 0.0f)) {
            return 0.0f;
        }
        const float sx = x / maxAbs;
        const float sy = y / maxAbs;
        return maxAbs * sqrtf(sx * sx + sy * sy);
    }
    [[nodiscard]] constexpr float Dot(Vec2 other) const noexcept { return x * other.x + y * other.y; }
    [[nodiscard]] constexpr float Cross(Vec2 other) const noexcept { return x * other.y - y * other.x; }
    [[nodiscard]] constexpr Vec2 Perpendicular() const noexcept { return Vec2(-y, x); }

    [[nodiscard]] constexpr bool IsFinite() const noexcept { return IsFiniteFloat(x) && IsFiniteFloat(y); }

    // Explicit zero/tiny/NaN/Inf handling: normalizing a zero-length, tiny, or
    // non-finite vector fails and leaves out unchanged. Large finite vectors
    // whose squared length would overflow float are rescaled before normalizing.
    // Never produces NaN or Infinity.
    [[nodiscard]] inline bool TryNormalize(Vec2& out, float epsilon = 1e-6f) const noexcept {
        if (!IsFinite() || !IsFiniteFloat(epsilon) || epsilon < 0.0f) {
            return false;
        }
        const float lengthSquared = LengthSquared();
        const float epsSquared = epsilon * epsilon;
        if (IsFiniteFloat(lengthSquared) && lengthSquared > 0.0f && IsFiniteFloat(epsSquared)) {
            if (!(lengthSquared > epsSquared)) {
                return false;
            }
            const float length = sqrtf(lengthSquared);
            if (!IsFiniteFloat(length) || !(length > 0.0f)) {
                return false;
            }
            const float nx = x / length;
            const float ny = y / length;
            if (!IsFiniteFloat(nx) || !IsFiniteFloat(ny)) {
                return false;
            }
            out = Vec2(nx, ny);
            return true;
        }
        const float absX = AbsFloat(x);
        const float absY = AbsFloat(y);
        const float maxAbs = absX > absY ? absX : absY;
        if (!(maxAbs > 0.0f)) {
            return false;
        }
        const float sx = x / maxAbs;
        const float sy = y / maxAbs;
        const float scaledLength = sqrtf(sx * sx + sy * sy);
        if (!IsFiniteFloat(scaledLength) || !(scaledLength > 0.0f)) {
            return false;
        }
        if (!(maxAbs > epsilon / scaledLength)) {
            return false;
        }
        const float nx = sx / scaledLength;
        const float ny = sy / scaledLength;
        if (!IsFiniteFloat(nx) || !IsFiniteFloat(ny)) {
            return false;
        }
        out = Vec2(nx, ny);
        return true;
    }

    [[nodiscard]] constexpr bool ApproxEquals(Vec2 other, float epsilon = 1e-5f) const noexcept {
        return AbsFloat(x - other.x) <= epsilon && AbsFloat(y - other.y) <= epsilon;
    }
};

[[nodiscard]] constexpr Vec2 operator*(float scalar, Vec2 vector) noexcept { return vector * scalar; }

} // namespace nova
