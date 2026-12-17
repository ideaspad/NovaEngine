#pragma once

#include <math.h>

namespace nova {

[[nodiscard]] inline constexpr float AbsFloat(float value) noexcept { return value < 0.0f ? -value : value; }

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
    [[nodiscard]] inline float Length() const noexcept { return sqrtf(LengthSquared()); }
    [[nodiscard]] constexpr float Dot(Vec2 other) const noexcept { return x * other.x + y * other.y; }
    [[nodiscard]] constexpr float Cross(Vec2 other) const noexcept { return x * other.y - y * other.x; }
    [[nodiscard]] constexpr Vec2 Perpendicular() const noexcept { return Vec2(-y, x); }

    // Explicit zero/tiny vector handling: normalizing a zero-length vector
    // fails and leaves out unchanged. Never produces NaN or Infinity.
    [[nodiscard]] inline bool TryNormalize(Vec2& out, float epsilon = 1e-6f) const noexcept {
        const float lengthSquared = LengthSquared();
        if (!(lengthSquared > 0.0f) || !(lengthSquared > epsilon * epsilon)) {
            return false;
        }
        const float length = sqrtf(lengthSquared);
        if (!(length > 0.0f)) {
            return false;
        }
        out = Vec2(x / length, y / length);
        return true;
    }

    [[nodiscard]] constexpr bool ApproxEquals(Vec2 other, float epsilon = 1e-5f) const noexcept {
        return AbsFloat(x - other.x) <= epsilon && AbsFloat(y - other.y) <= epsilon;
    }
};

[[nodiscard]] constexpr Vec2 operator*(float scalar, Vec2 vector) noexcept { return vector * scalar; }

} // namespace nova
