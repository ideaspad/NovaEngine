#pragma once

#include "math/transform2d.hpp"

namespace nova::runtime2d::internal {

// Common authoring transform used by scripts, scene snapshots and presentation nodes.
[[nodiscard]] inline Transform2D ComposeTransform2D(Vec2 pos, float rotRad, Vec2 scale) noexcept {
    const float c = cosf(rotRad);
    const float s = sinf(rotRad);
    Transform2D tr{};
    tr.m00 = c * scale.x;
    tr.m01 = -s * scale.y;
    tr.m10 = s * scale.x;
    tr.m11 = c * scale.y;
    tr.m02 = pos.x;
    tr.m12 = pos.y;
    return tr;
}

inline void DecomposeTransform(const Transform2D& tr, Vec2& outPos, float& outRot, Vec2& outScale) noexcept {
    outPos = Vec2(tr.m02, tr.m12);
    const float sx = sqrtf(tr.m00 * tr.m00 + tr.m10 * tr.m10);
    const float sy = sqrtf(tr.m01 * tr.m01 + tr.m11 * tr.m11);
    const float det = tr.m00 * tr.m11 - tr.m01 * tr.m10;
    outScale = Vec2(sx > 1e-6f ? sx : 1.0f, sy > 1e-6f ? (det < 0.0f ? -sy : sy) : 1.0f);
    outRot = sx > 1e-6f ? atan2f(tr.m10, tr.m00) : 0.0f;
}

} // namespace nova::runtime2d::internal
