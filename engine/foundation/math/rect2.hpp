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
    [[nodiscard]] constexpr bool IsFinite() const noexcept {
        return position.IsFinite() && size.IsFinite() && End().IsFinite();
    }

    [[nodiscard]] constexpr bool HasPoint(Vec2 point) const noexcept {
        if (IsEmpty() || !IsFinite() || !point.IsFinite()) {
            return false;
        }
        const Vec2 end = End();
        return point.x >= position.x && point.x < end.x && point.y >= position.y && point.y < end.y;
    }

    [[nodiscard]] constexpr bool Intersects(const Rect2& other) const noexcept {
        if (IsEmpty() || other.IsEmpty() || !IsFinite() || !other.IsFinite()) {
            return false;
        }
        const Vec2 end = End();
        const Vec2 otherEnd = other.End();
        return position.x < otherEnd.x && other.position.x < end.x && position.y < otherEnd.y &&
               other.position.y < end.y;
    }

    [[nodiscard]] constexpr bool TryIntersect(const Rect2& other, Rect2& out) const noexcept {
        if (!Intersects(other)) {
            return false;
        }
        const Vec2 end = End();
        const Vec2 otherEnd = other.End();
        const float left = position.x > other.position.x ? position.x : other.position.x;
        const float top = position.y > other.position.y ? position.y : other.position.y;
        const float right = end.x < otherEnd.x ? end.x : otherEnd.x;
        const float bottom = end.y < otherEnd.y ? end.y : otherEnd.y;
        const float width = right - left;
        const float height = bottom - top;
        if (!(width > 0.0f) || !(height > 0.0f) || !IsFiniteFloat(width) || !IsFiniteFloat(height)) {
            return false;
        }
        out = Rect2(Vec2(left, top), Vec2(width, height));
        return true;
    }

    [[nodiscard]] constexpr bool TryMerge(const Rect2& other, Rect2& out) const noexcept {
        const bool selfValid = !IsEmpty() && IsFinite();
        const bool otherValid = !other.IsEmpty() && other.IsFinite();
        if (!selfValid && !otherValid) {
            return false;
        }
        if (!selfValid) {
            out = other;
            return true;
        }
        if (!otherValid) {
            out = *this;
            return true;
        }
        const Vec2 end = End();
        const Vec2 otherEnd = other.End();
        const float left = position.x < other.position.x ? position.x : other.position.x;
        const float top = position.y < other.position.y ? position.y : other.position.y;
        const float right = end.x > otherEnd.x ? end.x : otherEnd.x;
        const float bottom = end.y > otherEnd.y ? end.y : otherEnd.y;
        const Rect2 candidate(Vec2(left, top), Vec2(right - left, bottom - top));
        if (!candidate.IsFinite() || candidate.IsEmpty()) {
            return false;
        }
        out = candidate;
        return true;
    }

    [[nodiscard]] constexpr Rect2 Merge(const Rect2& other) const noexcept {
        Rect2 result;
        if (!TryMerge(other, result)) {
            return Rect2();
        }
        return result;
    }

    [[nodiscard]] constexpr bool Contains(const Rect2& inner) const noexcept {
        if (IsEmpty() || inner.IsEmpty() || !IsFinite() || !inner.IsFinite()) {
            return false;
        }
        const Vec2 end = End();
        const Vec2 innerEnd = inner.End();
        return inner.position.x >= position.x && inner.position.y >= position.y && innerEnd.x <= end.x &&
               innerEnd.y <= end.y;
    }

    [[nodiscard]] constexpr bool ApproxEquals(const Rect2& other, float epsilon = 1e-5f) const noexcept {
        return position.ApproxEquals(other.position, epsilon) && size.ApproxEquals(other.size, epsilon);
    }
};

using AABB2D = Rect2;

} // namespace nova
