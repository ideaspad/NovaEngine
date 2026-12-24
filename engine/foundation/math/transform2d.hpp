#pragma once

#include <math.h>

#include "vec2.hpp"

namespace nova {

// 2D affine transform stored as a row-major 2x3 matrix applied to column
// vectors: p' = M * p. Compose(parent, child) applies child first, then parent.
struct Transform2D {
    float m00 = 1.0f;
    float m01 = 0.0f;
    float m02 = 0.0f;
    float m10 = 0.0f;
    float m11 = 1.0f;
    float m12 = 0.0f;

    constexpr Transform2D() noexcept = default;
    constexpr Transform2D(float a00, float a01, float a02, float a10, float a11, float a12) noexcept
        : m00(a00), m01(a01), m02(a02), m10(a10), m11(a11), m12(a12) {}

    [[nodiscard]] static constexpr Transform2D Identity() noexcept { return Transform2D(); }
    [[nodiscard]] static constexpr Transform2D Translation(Vec2 offset) noexcept {
        return Transform2D(1.0f, 0.0f, offset.x, 0.0f, 1.0f, offset.y);
    }
    [[nodiscard]] static constexpr Transform2D Scaling(Vec2 scale) noexcept {
        return Transform2D(scale.x, 0.0f, 0.0f, 0.0f, scale.y, 0.0f);
    }
    [[nodiscard]] static inline Transform2D Rotation(float radians) noexcept {
        const float cosine = cosf(radians);
        const float sine = sinf(radians);
        return Transform2D(cosine, -sine, 0.0f, sine, cosine, 0.0f);
    }

    [[nodiscard]] constexpr Vec2 Apply(Vec2 point) const noexcept {
        return Vec2(m00 * point.x + m01 * point.y + m02, m10 * point.x + m11 * point.y + m12);
    }

    [[nodiscard]] constexpr Vec2 ApplyVector(Vec2 vector) const noexcept {
        return Vec2(m00 * vector.x + m01 * vector.y, m10 * vector.x + m11 * vector.y);
    }

    // Returns this * child; result.Apply(p) == this->Apply(child.Apply(p)).
    [[nodiscard]] constexpr Transform2D Compose(const Transform2D& child) const noexcept {
        Transform2D result;
        result.m00 = m00 * child.m00 + m01 * child.m10;
        result.m01 = m00 * child.m01 + m01 * child.m11;
        result.m02 = m00 * child.m02 + m01 * child.m12 + m02;
        result.m10 = m10 * child.m00 + m11 * child.m10;
        result.m11 = m10 * child.m01 + m11 * child.m11;
        result.m12 = m10 * child.m02 + m11 * child.m12 + m12;
        return result;
    }

    [[nodiscard]] constexpr float Determinant() const noexcept { return m00 * m11 - m01 * m10; }

    // Singular (or near-singular within |det| <= 1e-12), non-finite, or
    // overflow-producing matrices fail and leave out unchanged.
    [[nodiscard]] bool TryInverse(Transform2D& out) const noexcept {
        if (!IsFiniteFloat(m00) || !IsFiniteFloat(m01) || !IsFiniteFloat(m02) ||
            !IsFiniteFloat(m10) || !IsFiniteFloat(m11) || !IsFiniteFloat(m12)) {
            return false;
        }
        const float determinant = Determinant();
        if (!IsFiniteFloat(determinant) || (!(determinant > 1e-12f) && !(determinant < -1e-12f))) {
            return false;
        }
        const float invDet = 1.0f / determinant;
        if (!IsFiniteFloat(invDet)) {
            return false;
        }
        Transform2D inverse;
        inverse.m00 = m11 * invDet;
        inverse.m01 = -m01 * invDet;
        inverse.m10 = -m10 * invDet;
        inverse.m11 = m00 * invDet;
        inverse.m02 = -(inverse.m00 * m02 + inverse.m01 * m12);
        inverse.m12 = -(inverse.m10 * m02 + inverse.m11 * m12);
        if (!IsFiniteFloat(inverse.m00) || !IsFiniteFloat(inverse.m01) || !IsFiniteFloat(inverse.m02) ||
            !IsFiniteFloat(inverse.m10) || !IsFiniteFloat(inverse.m11) || !IsFiniteFloat(inverse.m12)) {
            return false;
        }
        out = inverse;
        return true;
    }

    [[nodiscard]] constexpr bool ApproxEquals(const Transform2D& other, float epsilon = 1e-5f) const noexcept {
        return IsFiniteFloat(epsilon) && AbsFloat(m00 - other.m00) <= epsilon && AbsFloat(m01 - other.m01) <= epsilon &&
               AbsFloat(m02 - other.m02) <= epsilon && AbsFloat(m10 - other.m10) <= epsilon &&
               AbsFloat(m11 - other.m11) <= epsilon && AbsFloat(m12 - other.m12) <= epsilon;
    }
};

// General 3x3 matrix with row-major storage; affine transforms embed as the
// last row (0, 0, 1). Used for explicit affine composition/inverse checks.
struct Mat3 {
    float m[3][3] = {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}};

    constexpr Mat3() noexcept = default;
    [[nodiscard]] static constexpr Mat3 Identity() noexcept { return Mat3(); }

    [[nodiscard]] static constexpr Mat3 FromTransform2D(const Transform2D& transform) noexcept {
        Mat3 result;
        result.m[0][0] = transform.m00;
        result.m[0][1] = transform.m01;
        result.m[0][2] = transform.m02;
        result.m[1][0] = transform.m10;
        result.m[1][1] = transform.m11;
        result.m[1][2] = transform.m12;
        result.m[2][0] = 0.0f;
        result.m[2][1] = 0.0f;
        result.m[2][2] = 1.0f;
        return result;
    }

    [[nodiscard]] constexpr Mat3 Multiply(const Mat3& other) const noexcept {
        Mat3 result;
        for (int row = 0; row < 3; ++row) {
            for (int column = 0; column < 3; ++column) {
                float sum = 0.0f;
                for (int k = 0; k < 3; ++k) {
                    sum += m[row][k] * other.m[k][column];
                }
                result.m[row][column] = sum;
            }
        }
        return result;
    }

    [[nodiscard]] constexpr Vec2 ApplyPoint(Vec2 point) const noexcept {
        return Vec2(m[0][0] * point.x + m[0][1] * point.y + m[0][2],
                    m[1][0] * point.x + m[1][1] * point.y + m[1][2]);
    }

    [[nodiscard]] constexpr float Determinant() const noexcept {
        return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
               m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
               m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    }

    // Singular, non-finite, or overflow-producing matrices fail and leave out unchanged.
    [[nodiscard]] bool TryInverse(Mat3& out) const noexcept {
        for (int row = 0; row < 3; ++row) {
            for (int column = 0; column < 3; ++column) {
                if (!IsFiniteFloat(m[row][column])) {
                    return false;
                }
            }
        }
        const float det = Determinant();
        if (!IsFiniteFloat(det) || (!(det > 1e-12f) && !(det < -1e-12f))) {
            return false;
        }
        const float invDet = 1.0f / det;
        if (!IsFiniteFloat(invDet)) {
            return false;
        }
        Mat3 inverse;
        inverse.m[0][0] = (m[1][1] * m[2][2] - m[1][2] * m[2][1]) * invDet;
        inverse.m[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) * invDet;
        inverse.m[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * invDet;
        inverse.m[1][0] = (m[1][2] * m[2][0] - m[1][0] * m[2][2]) * invDet;
        inverse.m[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * invDet;
        inverse.m[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) * invDet;
        inverse.m[2][0] = (m[1][0] * m[2][1] - m[1][1] * m[2][0]) * invDet;
        inverse.m[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) * invDet;
        inverse.m[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * invDet;
        for (int row = 0; row < 3; ++row) {
            for (int column = 0; column < 3; ++column) {
                if (!IsFiniteFloat(inverse.m[row][column])) {
                    return false;
                }
            }
        }
        out = inverse;
        return true;
    }

    [[nodiscard]] bool ApproxEquals(const Mat3& other, float epsilon = 1e-5f) const noexcept {
        if (!IsFiniteFloat(epsilon)) {
            return false;
        }
        for (int row = 0; row < 3; ++row) {
            for (int column = 0; column < 3; ++column) {
                if (!(AbsFloat(m[row][column] - other.m[row][column]) <= epsilon)) {
                    return false;
                }
            }
        }
        return true;
    }
};

} // namespace nova
