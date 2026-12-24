#pragma once

#include "transform2d.hpp"
#include "vec2.hpp"

namespace nova {

// 4x4 matrix stored row-major (m[row][col]), applied to column vectors
// p' = M * p, matching Transform2D and Mat3 conventions (kernel.md §2).
// Use ToColumnMajor() when uploading to std140 GLSL/WGSL column-major UBOs.
struct Mat4 {
    float m[4][4] = {
        {1.0f, 0.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, 1.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, 1.0f},
    };

    constexpr Mat4() noexcept = default;

    [[nodiscard]] static constexpr Mat4 Identity() noexcept { return Mat4(); }

    [[nodiscard]] static constexpr Mat4 FromTransform2D(const Transform2D& transform) noexcept {
        Mat4 result;
        result.m[0][0] = transform.m00;
        result.m[0][1] = transform.m01;
        result.m[0][3] = transform.m02;
        result.m[1][0] = transform.m10;
        result.m[1][1] = transform.m11;
        result.m[1][3] = transform.m12;
        return result;
    }

    [[nodiscard]] static constexpr Mat4 FromMat3(const Mat3& matrix) noexcept {
        Mat4 result;
        result.m[0][0] = matrix.m[0][0];
        result.m[0][1] = matrix.m[0][1];
        result.m[0][3] = matrix.m[0][2];
        result.m[1][0] = matrix.m[1][0];
        result.m[1][1] = matrix.m[1][1];
        result.m[1][3] = matrix.m[1][2];
        result.m[3][0] = matrix.m[2][0];
        result.m[3][1] = matrix.m[2][1];
        result.m[3][3] = matrix.m[2][2];
        return result;
    }

    // 2D orthographic projection mapping [left, right] -> [-1, 1],
    // [bottom, top] -> [-1, 1] (pass bottom = height, top = 0 for +Y down
    // 2D screen coordinates so y = 0 maps to +1 and y = height maps to -1),
    // and [nearZ, farZ] -> [0, 1] (Nova NDC depth [0, 1] per kernel.md §2).
    // Fails without modifying out on degenerate or non-finite bounds.
    [[nodiscard]] static constexpr bool TryOrtho2D(float left, float right, float bottom, float top, Mat4& out,
                                                   float nearZ = 0.0f, float farZ = 1.0f) noexcept {
        if (!IsFiniteFloat(left) || !IsFiniteFloat(right) || !IsFiniteFloat(bottom) || !IsFiniteFloat(top) ||
            !IsFiniteFloat(nearZ) || !IsFiniteFloat(farZ)) {
            return false;
        }
        const float dx = right - left;
        const float dy = top - bottom;
        const float dz = farZ - nearZ;
        if (!IsFiniteFloat(dx) || !IsFiniteFloat(dy) || !IsFiniteFloat(dz) || dx == 0.0f || dy == 0.0f ||
            dz == 0.0f) {
            return false;
        }
        const float m00 = 2.0f / dx;
        const float m11 = 2.0f / dy;
        const float m22 = 1.0f / dz;
        const float m03 = -(right / dx + left / dx);
        const float m13 = -(top / dy + bottom / dy);
        const float m23 = -nearZ / dz;
        if (!IsFiniteFloat(m00) || !IsFiniteFloat(m11) || !IsFiniteFloat(m22) || !IsFiniteFloat(m03) ||
            !IsFiniteFloat(m13) || !IsFiniteFloat(m23)) {
            return false;
        }
        Mat4 result;
        result.m[0][0] = m00;
        result.m[0][3] = m03;
        result.m[1][1] = m11;
        result.m[1][3] = m13;
        result.m[2][2] = m22;
        result.m[2][3] = m23;
        out = result;
        return true;
    }

    // Convenience wrapper over TryOrtho2D; returns Identity() on degenerate or
    // non-finite bounds so callers never receive NaN or Infinity.
    [[nodiscard]] static constexpr Mat4 Ortho2D(float left, float right, float bottom, float top,
                                                float nearZ = 0.0f, float farZ = 1.0f) noexcept {
        Mat4 result;
        if (!TryOrtho2D(left, right, bottom, top, result, nearZ, farZ)) {
            return Identity();
        }
        return result;
    }

    [[nodiscard]] constexpr Mat4 Multiply(const Mat4& other) const noexcept {
        Mat4 result;
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                float sum = 0.0f;
                for (int k = 0; k < 4; ++k) {
                    sum += m[row][k] * other.m[k][col];
                }
                result.m[row][col] = sum;
            }
        }
        return result;
    }

    [[nodiscard]] constexpr Mat4 Transpose() const noexcept {
        Mat4 result;
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                result.m[row][col] = m[col][row];
            }
        }
        return result;
    }

    // Writes 16 floats in column-major order for std140 UBO upload.
    constexpr void ToColumnMajor(float out[16]) const noexcept {
        if (out == nullptr) {
            return;
        }
        for (int col = 0; col < 4; ++col) {
            for (int row = 0; row < 4; ++row) {
                out[col * 4 + row] = m[row][col];
            }
        }
    }

    [[nodiscard]] constexpr Vec2 ApplyPoint2D(Vec2 point) const noexcept {
        return Vec2(m[0][0] * point.x + m[0][1] * point.y + m[0][3],
                    m[1][0] * point.x + m[1][1] * point.y + m[1][3]);
    }

    constexpr void ApplyPoint3D(float x, float y, float z, float& outX, float& outY, float& outZ) const noexcept {
        outX = m[0][0] * x + m[0][1] * y + m[0][2] * z + m[0][3];
        outY = m[1][0] * x + m[1][1] * y + m[1][2] * z + m[1][3];
        outZ = m[2][0] * x + m[2][1] * y + m[2][2] * z + m[2][3];
    }

    [[nodiscard]] constexpr bool IsFinite() const noexcept {
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                if (!IsFiniteFloat(m[row][col])) {
                    return false;
                }
            }
        }
        return true;
    }

    [[nodiscard]] constexpr bool ApproxEquals(const Mat4& other, float epsilon = 1e-5f) const noexcept {
        if (!IsFiniteFloat(epsilon)) {
            return false;
        }
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                if (!(AbsFloat(m[row][col] - other.m[row][col]) <= epsilon)) {
                    return false;
                }
            }
        }
        return true;
    }
};

static_assert(sizeof(Mat4) == 64);

} // namespace nova
