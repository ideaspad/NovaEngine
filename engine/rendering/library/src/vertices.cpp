#include "graphics_internal.hpp"

#include "math/vec2.hpp"

#include <float.h>

namespace nova::graphics::detail {
namespace {
bool Fits(const Rect& rect, uint32_t width, uint32_t height) noexcept {
    return rect.width && rect.height && rect.x < width && rect.y < height && rect.width <= width - rect.x &&
           rect.height <= height - rect.y;
}
} // namespace

Status Vertices(const Surface& surface, const Rect& area, const world::DrawRecord& record, Quad& quad) noexcept {
    const world::TextureView& image = record.image;
    const Rect slice{image.x, image.y, image.sliceWidth, image.sliceHeight};
    if (!Fits(area, surface.width, surface.height) || !Fits(slice, image.width, image.height) ||
        !IsFiniteFloat(record.style.depth) || !(record.opacity >= 0.0f && record.opacity <= 1.0f)) {
        return Status::Invalid;
    }

    const uint32_t rgba = record.style.rgba;
    const float red = static_cast<float>(rgba >> 24) / 255.0f;
    const float green = static_cast<float>((rgba >> 16) & 255u) / 255.0f;
    const float blue = static_cast<float>((rgba >> 8) & 255u) / 255.0f;
    const float alpha = static_cast<float>(rgba & 255u) / 255.0f * record.opacity;

    // Keep edge coordinates for interpolation. A mirrored edge may own a pixel center at the exclusive end.
    const uint32_t endX = slice.x + slice.width;
    const uint32_t endY = slice.y + slice.height;
    const float minX = static_cast<float>(slice.x);
    const float minY = static_cast<float>(slice.y);
    const float maxX = static_cast<float>(endX - 1);
    const float maxY = static_cast<float>(endY - 1);

    // Both backends use a full-surface viewport. The scissor clips fragments, not the quad or its texel edges.
    const double scaleX = 2.0 / surface.width;
    const double scaleY = 2.0 / surface.height;
    const world::Matrix& m = record.transform;
    Vertex corners[4]{};
    for (uint32_t i = 0; i < 4; ++i) {
        const float u = static_cast<float>(i & 1u);
        const float v = static_cast<float>(i >> 1);
        const float x = m.m00 * u + m.m01 * v + m.m02;
        const float y = m.m10 * u + m.m11 * v + m.m12;
        const double clipX = (static_cast<double>(x) + area.x) * scaleX - 1.0;
        const double clipY = 1.0 - (static_cast<double>(y) + area.y) * scaleY;
        if (!(clipX >= -FLT_MAX && clipX <= FLT_MAX && clipY >= -FLT_MAX && clipY <= FLT_MAX)) {
            return Status::Invalid;
        }
        const float texelX = u == 0.0f ? minX : static_cast<float>(endX);
        const float texelY = v == 0.0f ? minY : static_cast<float>(endY);
        corners[i] = {static_cast<float>(clipX), static_cast<float>(clipY), texelX, texelY,
                      {red, green, blue, alpha}, {minX, minY, maxX, maxY}};
    }

    quad.clip = area;
    constexpr uint32_t kIndices[]{0, 1, 2, 2, 1, 3};
    for (uint32_t i = 0; i < 6; ++i) {
        quad.vertices[i] = corners[kIndices[i]];
    }
    return Status::Ok;
}
} // namespace nova::graphics::detail
