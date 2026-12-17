#pragma once

#include <math.h>

#include "vec2.hpp"

namespace nova {

// Axis-aligned 2D rectangle (MATH-01). Size is expected to be non-negative.
// Boundary convention follows Godot Rect2::has_point: minimum edge inclusive,
// maximum edge exclusive (half-open). Intersection requires positive overlap;
// touching edges do not intersect.
struct Rect2 {
    Vec2 position{};
    Vec2 size{};

    constexpr Rect2() noexcept = default;
    constexpr Rect2(Vec2 positionValue, Vec2 sizeValue) noexcept : position(positionValue), size(sizeValue) {}

    [[nodiscard]] static constexpr Rect2 FromMinMax(Vec2 minimum, Vec2 maximum) noexcept {
        return Rect2(minimum, maximum - minimum);
    }

    [[nodiscard]] constexpr Vec2 End() const noexcept { return position + size; }
    [[nodiscard]] constexpr Vec2 Center() const noexcept { return position + size * 0.5f; }
    [[nodiscard]] constexpr float Area() const noexcept { return size.x * size.y; }
    [[nodiscard]] constexpr bool IsEmpty() const noexcept { return !(size.x > 0.0f) || !(size.y > 0.0f); }

    [[nodiscard]] constexpr bool HasPoint(Vec2 point) const noexcept {
        if (IsEmpty()) {
            return false;
        }
        return point.x >= position.x && point.x < position.x + size.x && point.y >= position.y &&
               point.y < position.y + size.y;
    }

    [[nodiscard]] constexpr bool Intersects(const Rect2& other) const noexcept {
        if (IsEmpty() || other.IsEmpty()) {
            return false;
        }
        const float left = position.x > other.position.x ? position.x : other.position.x;
        const float top = position.y > other.position.y ? position.y : other.position.y;
        const float right = End().x < other.End().x ? End().x : other.End().x;
        const float bottom = End().y < other.End().y ? End().y : other.End().y;
        return left < right && top < bottom;
    }

    [[nodiscard]] constexpr bool TryIntersect(const Rect2& other, Rect2& out) const noexcept {
        if (!Intersects(other)) {
            return false;
        }
        const float left = position.x > other.position.x ? position.x : other.position.x;
        const float top = position.y > other.position.y ? position.y : other.position.y;
        const float right = End().x < other.End().x ? End().x : other.End().x;
        const float bottom = End().y < other.End().y ? End().y : other.End().y;
        out = Rect2(Vec2(left, top), Vec2(right - left, bottom - top));
        return true;
    }

    [[nodiscard]] constexpr Rect2 Merge(const Rect2& other) const noexcept {
        if (IsEmpty()) {
            return other;
        }
        if (other.IsEmpty()) {
            return *this;
        }
        const float left = position.x < other.position.x ? position.x : other.position.x;
        const float top = position.y < other.position.y ? position.y : other.position.y;
        const float right = End().x > other.End().x ? End().x : other.End().x;
        const float bottom = End().y > other.End().y ? End().y : other.End().y;
        return Rect2(Vec2(left, top), Vec2(right - left, bottom - top));
    }

    [[nodiscard]] constexpr bool Contains(const Rect2& inner) const noexcept {
        if (IsEmpty() || inner.IsEmpty()) {
            return false;
        }
        return inner.position.x >= position.x && inner.position.y >= position.y && inner.End().x <= End().x &&
               inner.End().y <= End().y;
    }

    [[nodiscard]] constexpr bool ApproxEquals(const Rect2& other, float epsilon = 1e-5f) const noexcept {
        return position.ApproxEquals(other.position, epsilon) && size.ApproxEquals(other.size, epsilon);
    }
};

using AABB2D = Rect2;

} // namespace nova
