#pragma once

// NovaEngine P20: Pure deterministic math for UI presentation clipping, fit mapping,
// premultiplied group alpha compositing, zero-alpha zero-glow suppression, and hit testing.
// Zero RmlUi headers, zero STL containers (ADR-0012).

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#include "ui_presentation_types.hpp"

namespace nova::ui_presentation {

[[nodiscard]] constexpr float Clamp01(float v) noexcept {
    if (!IsFiniteFloat(v) || v <= 0.0f) {
        return 0.0f;
    }
    if (v >= 1.0f) {
        return 1.0f;
    }
    return v;
}

[[nodiscard]] inline int32_t FloorToInt32(float v) noexcept { return static_cast<int32_t>(floorf(v)); }

[[nodiscard]] inline int32_t CeilToInt32(float v) noexcept { return static_cast<int32_t>(ceilf(v)); }

// Converts a continuous rect to conservative hard scissor rect: [floor(min), ceil(max)) (rmlui.md §6, order-mask.md §6).
[[nodiscard]] inline PixelRectI ToConservativePixelRect(const RectF& r) noexcept {
    if (r.IsEmpty() || !IsFiniteFloat(r.left) || !IsFiniteFloat(r.top) || !IsFiniteFloat(r.right) ||
        !IsFiniteFloat(r.bottom)) {
        return PixelRectI{};
    }
    PixelRectI out{};
    out.left = FloorToInt32(r.left);
    out.top = FloorToInt32(r.top);
    out.right = CeilToInt32(r.right);
    out.bottom = CeilToInt32(r.bottom);
    return out;
}

// Intersects two half-open pixel rectangles [left, right) x [top, bottom).
[[nodiscard]] constexpr PixelRectI IntersectPixelRects(const PixelRectI& a, const PixelRectI& b) noexcept {
    if (a.IsEmpty() || b.IsEmpty()) {
        return PixelRectI{};
    }
    PixelRectI out{};
    out.left = a.left > b.left ? a.left : b.left;
    out.top = a.top > b.top ? a.top : b.top;
    out.right = a.right < b.right ? a.right : b.right;
    out.bottom = a.bottom < b.bottom ? a.bottom : b.bottom;
    if (out.IsEmpty()) {
        return PixelRectI{};
    }
    return out;
}

// Transforms all 4 corners of an axis-aligned RectF by an affine Transform2D and returns its AABB.
[[nodiscard]] inline RectF TransformRectAabb(const Transform2D& xform, const RectF& r) noexcept {
    if (r.IsEmpty() || !IsFiniteFloat(r.left) || !IsFiniteFloat(r.top) || !IsFiniteFloat(r.right) ||
        !IsFiniteFloat(r.bottom)) {
        return RectF{};
    }
    const Vec2 c0 = xform.Apply(Vec2(r.left, r.top));
    const Vec2 c1 = xform.Apply(Vec2(r.right, r.top));
    const Vec2 c2 = xform.Apply(Vec2(r.right, r.bottom));
    const Vec2 c3 = xform.Apply(Vec2(r.left, r.bottom));
    if (!c0.IsFinite() || !c1.IsFinite() || !c2.IsFinite() || !c3.IsFinite()) {
        return RectF{};
    }
    float minX = c0.x;
    float maxX = c0.x;
    float minY = c0.y;
    float maxY = c0.y;
    const Vec2 corners[3] = {c1, c2, c3};
    for (int i = 0; i < 3; ++i) {
        if (corners[i].x < minX) {
            minX = corners[i].x;
        }
        if (corners[i].x > maxX) {
            maxX = corners[i].x;
        }
        if (corners[i].y < minY) {
            minY = corners[i].y;
        }
        if (corners[i].y > maxY) {
            maxY = corners[i].y;
        }
    }
    return RectF{minX, minY, maxX, maxY};
}

// Computes Contain or Cover fitted image rect inside contentBox (physical pixels) and source->physical affine transform.
// Follows rmlui.md §6 column-vector order: ancestorTransform * T(contentOrigin) * T(centerOffset) * S(scale, scale).
struct FitTransformResult {
    bool valid = false;
    float scale = 0.0f;
    RectF imageRectInContentSpace{};
    Transform2D sourceToPhysical = Transform2D::Identity();
    Transform2D physicalToSource = Transform2D::Identity();
};

[[nodiscard]] inline FitTransformResult ComputeFitTransform(
    Vec2 contentOriginPhysical, Vec2 contentSizePhysical, Vec2 sourceExtent, SlotFitMode fitMode,
    const Transform2D& ancestorTransform = Transform2D::Identity()) noexcept {
    FitTransformResult res{};
    if (!IsFiniteFloat(contentOriginPhysical.x) || !IsFiniteFloat(contentOriginPhysical.y) ||
        !IsFiniteFloat(contentSizePhysical.x) || !IsFiniteFloat(contentSizePhysical.y) ||
        !IsFiniteFloat(sourceExtent.x) || !IsFiniteFloat(sourceExtent.y) || contentSizePhysical.x <= 0.0f ||
        contentSizePhysical.y <= 0.0f || sourceExtent.x <= 0.0f || sourceExtent.y <= 0.0f) {
        return res;
    }

    const float sx = contentSizePhysical.x / sourceExtent.x;
    const float sy = contentSizePhysical.y / sourceExtent.y;
    const float scale = (fitMode == SlotFitMode::Cover) ? (sx > sy ? sx : sy) : (sx < sy ? sx : sy);
    if (!IsFiniteFloat(scale) || scale <= 0.0f) {
        return res;
    }

    const float fittedW = sourceExtent.x * scale;
    const float fittedH = sourceExtent.y * scale;
    const float offsetX = (contentSizePhysical.x - fittedW) * 0.5f;
    const float offsetY = (contentSizePhysical.y - fittedH) * 0.5f;

    res.scale = scale;
    res.imageRectInContentSpace.left = contentOriginPhysical.x + offsetX;
    res.imageRectInContentSpace.top = contentOriginPhysical.y + offsetY;
    res.imageRectInContentSpace.right = res.imageRectInContentSpace.left + fittedW;
    res.imageRectInContentSpace.bottom = res.imageRectInContentSpace.top + fittedH;

    // Column-vector composition: ancestor * T(origin + centerOffset) * S(scale, scale).
    const Transform2D localToCanvas =
        Transform2D::Translation(Vec2(res.imageRectInContentSpace.left, res.imageRectInContentSpace.top))
            .Compose(Transform2D::Scaling(Vec2(scale, scale)));
    res.sourceToPhysical = ancestorTransform.Compose(localToCanvas);

    if (!res.sourceToPhysical.TryInverse(res.physicalToSource)) {
        res.valid = false;
        return res;
    }
    res.valid = true;
    return res;
}

// Soft-edge mask coverage per order-mask.md §6:
// d = (x - L, y - T, R - x, B - y), t = clamp(d / w, 0, 1), f = t^2 * (3 - 2t).
[[nodiscard]] inline float ComputeSoftEdgeCoverage(const RectF& rect, const SoftEdgeWidths& widths,
                                                   Vec2 point) noexcept {
    if (rect.IsEmpty() || !IsFiniteFloat(point.x) || !IsFiniteFloat(point.y)) {
        return 0.0f;
    }
    if (point.x < rect.left || point.x > rect.right || point.y < rect.top || point.y > rect.bottom) {
        return 0.0f;
    }
    auto edgeFactor = [](float dist, float width) noexcept -> float {
        if (!IsFiniteFloat(width) || width < 0.0f) {
            return 0.0f;
        }
        if (width == 0.0f) {
            return 1.0f;
        }
        const float t = Clamp01(dist / width);
        return t * t * (3.0f - 2.0f * t);
    };

    const float fl = edgeFactor(point.x - rect.left, widths.left);
    const float ft = edgeFactor(point.y - rect.top, widths.top);
    const float fr = edgeFactor(rect.right - point.x, widths.right);
    const float fb = edgeFactor(rect.bottom - point.y, widths.bottom);
    return Clamp01(fl * ft * fr * fb);
}

// Validates that soft-edge widths are finite and non-negative.
[[nodiscard]] constexpr bool AreSoftEdgeWidthsValid(const SoftEdgeWidths& w) noexcept {
    return IsFiniteFloat(w.left) && IsFiniteFloat(w.top) && IsFiniteFloat(w.right) && IsFiniteFloat(w.bottom) &&
           w.left >= 0.0f && w.top >= 0.0f && w.right >= 0.0f && w.bottom >= 0.0f;
}

// Linear premultiplied Porter-Duff Over: out = src + dst * (1 - src.a).
[[nodiscard]] constexpr ColorPremulF CompositePremulOver(const ColorPremulF& dst, const ColorPremulF& src) noexcept {
    const float invSrcA = 1.0f - Clamp01(src.a);
    return ColorPremulF{
        src.r + dst.r * invSrcA,
        src.g + dst.g * invSrcA,
        src.b + dst.b * invSrcA,
        src.a + dst.a * invSrcA,
    };
}

// Linear additive blend: out.rgb = dst.rgb + src.rgb, out.a = clamp(dst.a + src.a).
[[nodiscard]] constexpr ColorPremulF CompositeAdditive(const ColorPremulF& dst, const ColorPremulF& src) noexcept {
    return ColorPremulF{
        dst.r + src.r,
        dst.g + src.g,
        dst.b + src.b,
        Clamp01(dst.a + src.a),
    };
}

// Applies effective opacity k ONCE to a premultiplied RGBA color (rmlui.md §5, order-mask.md §6).
[[nodiscard]] constexpr ColorPremulF ScalePremulByOpacity(const ColorPremulF& premul, float k) noexcept {
    const float clamped = Clamp01(k);
    if (clamped <= 0.0f) {
        return ColorPremulF{0.0f, 0.0f, 0.0f, 0.0f};
    }
    return ColorPremulF{
        premul.r * clamped,
        premul.g * clamped,
        premul.b * clamped,
        premul.a * clamped,
    };
}

// Applies effective opacity k to an additive primitive: even when alpha == 0, RGB MUST be scaled by k!
// When k == 0, strictly returns (0, 0, 0, 0) (zero-alpha zero-glow suppression, rmlui.md §5, V16).
[[nodiscard]] constexpr ColorPremulF ScaleAdditiveByOpacity(const ColorPremulF& additiveColor, float k) noexcept {
    const float clamped = Clamp01(k);
    if (clamped <= 0.0f) {
        return ColorPremulF{0.0f, 0.0f, 0.0f, 0.0f};
    }
    return ColorPremulF{
        additiveColor.r * clamped,
        additiveColor.g * clamped,
        additiveColor.b * clamped,
        additiveColor.a * clamped,
    };
}

// Computes combined effective opacity k = rmlEffectiveOpacity * tweenOpacity * outerMaskCoverage.
// Takes RmlUi's computed effective opacity ONCE (never double-multiplies ancestors!).
[[nodiscard]] constexpr float ComputeEffectiveOpacity(float rmlEffectiveOpacity, float tweenOpacity,
                                                      float outerMaskCoverage) noexcept {
    return Clamp01(Clamp01(rmlEffectiveOpacity) * Clamp01(tweenOpacity) * Clamp01(outerMaskCoverage));
}

// Point-in-polygon test (even-odd ray cast) for InputMode::Shape CPU contour hit testing.
[[nodiscard]] inline bool PointInContour(const ShapeContour& contour, Vec2 pt) noexcept {
    if (contour.vertexCount < 3u || contour.vertexCount > kMaxShapeContourVertices || !IsFiniteFloat(pt.x) ||
        !IsFiniteFloat(pt.y)) {
        return false;
    }
    bool inside = false;
    const uint32_t n = contour.vertexCount;
    for (uint32_t i = 0u, j = n - 1u; i < n; j = i++) {
        const Vec2 vi = contour.vertices[i];
        const Vec2 vj = contour.vertices[j];
        const bool crossesY = (vi.y > pt.y) != (vj.y > pt.y);
        if (crossesY) {
            const float xIntersect = vi.x + (pt.y - vi.y) * (vj.x - vi.x) / (vj.y - vi.y);
            if (pt.x < xIntersect) {
                inside = !inside;
            }
        }
    }
    return inside;
}

// Deterministic bounded software linear premultiplied surface for Isolate rendering & V13/V16 pixel verification.
template <uint32_t MaxW, uint32_t MaxH>
class SoftwarePremulSurface {
public:
    void Reset(uint32_t width, uint32_t height, ColorPremulF clearColor = ColorPremulF{0.0f, 0.0f, 0.0f, 0.0f}) noexcept {
        m_width = width <= MaxW ? width : MaxW;
        m_height = height <= MaxH ? height : MaxH;
        const size_t total = static_cast<size_t>(m_width) * static_cast<size_t>(m_height);
        for (size_t i = 0u; i < total; ++i) {
            m_pixels[i] = clearColor;
        }
    }

    [[nodiscard]] uint32_t Width() const noexcept { return m_width; }
    [[nodiscard]] uint32_t Height() const noexcept { return m_height; }

    [[nodiscard]] ColorPremulF SamplePixel(uint32_t x, uint32_t y) const noexcept {
        if (x >= m_width || y >= m_height) {
            return ColorPremulF{};
        }
        return m_pixels[static_cast<size_t>(y) * static_cast<size_t>(m_width) + static_cast<size_t>(x)];
    }

    void FillRect(const PixelRectI& rect, const ColorPremulF& color, render::BlendMode2D blendMode,
                  const PixelRectI* optionalClip = nullptr) noexcept {
        PixelRectI bounds{0, 0, static_cast<int32_t>(m_width), static_cast<int32_t>(m_height)};
        PixelRectI clipped = IntersectPixelRects(rect, bounds);
        if (optionalClip != nullptr) {
            clipped = IntersectPixelRects(clipped, *optionalClip);
        }
        if (clipped.IsEmpty()) {
            return;
        }
        for (int32_t y = clipped.top; y < clipped.bottom; ++y) {
            for (int32_t x = clipped.left; x < clipped.right; ++x) {
                ColorPremulF& dst =
                    m_pixels[static_cast<size_t>(y) * static_cast<size_t>(m_width) + static_cast<size_t>(x)];
                if (blendMode == render::BlendMode2D::Additive) {
                    dst = CompositeAdditive(dst, color);
                } else if (blendMode == render::BlendMode2D::Opaque) {
                    dst = color;
                } else {
                    dst = CompositePremulOver(dst, color);
                }
            }
        }
    }

    // Composites another isolated premultiplied surface onto this surface at destination rect with outer opacity k.
    template <uint32_t SrcW, uint32_t SrcH>
    void CompositeIsolatedSurface(const SoftwarePremulSurface<SrcW, SrcH>& src, const PixelRectI& dstRect,
                                  float outerOpacityK, const PixelRectI* optionalClip = nullptr) noexcept {
        const float k = Clamp01(outerOpacityK);
        if (k <= 0.0f || src.Width() == 0u || src.Height() == 0u) {
            return;
        }
        PixelRectI bounds{0, 0, static_cast<int32_t>(m_width), static_cast<int32_t>(m_height)};
        PixelRectI clipped = IntersectPixelRects(dstRect, bounds);
        if (optionalClip != nullptr) {
            clipped = IntersectPixelRects(clipped, *optionalClip);
        }
        if (clipped.IsEmpty() || dstRect.IsEmpty()) {
            return;
        }
        const float dstW = static_cast<float>(dstRect.Width());
        const float dstH = static_cast<float>(dstRect.Height());
        for (int32_t y = clipped.top; y < clipped.bottom; ++y) {
            const float v = (static_cast<float>(y - dstRect.top) + 0.5f) / dstH;
            uint32_t sy = static_cast<uint32_t>(v * static_cast<float>(src.Height()));
            if (sy >= src.Height()) {
                sy = src.Height() - 1u;
            }
            for (int32_t x = clipped.left; x < clipped.right; ++x) {
                const float u = (static_cast<float>(x - dstRect.left) + 0.5f) / dstW;
                uint32_t sx = static_cast<uint32_t>(u * static_cast<float>(src.Width()));
                if (sx >= src.Width()) {
                    sx = src.Width() - 1u;
                }
                const ColorPremulF sampled = ScalePremulByOpacity(src.SamplePixel(sx, sy), k);
                ColorPremulF& dst =
                    m_pixels[static_cast<size_t>(y) * static_cast<size_t>(m_width) + static_cast<size_t>(x)];
                dst = CompositePremulOver(dst, sampled);
            }
        }
    }

private:
    uint32_t m_width = 0u;
    uint32_t m_height = 0u;
    FixedArray<ColorPremulF, static_cast<size_t>(MaxW) * static_cast<size_t>(MaxH)> m_pixels{};
};

} // namespace nova::ui_presentation
