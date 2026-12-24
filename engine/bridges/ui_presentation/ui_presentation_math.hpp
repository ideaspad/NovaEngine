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

inline constexpr int32_t kMaxSafePixelCoord = INT32_MAX / 2;

[[nodiscard]] constexpr int32_t ClampPixelCoordToSafeRange(int32_t v) noexcept {
    if (v < -kMaxSafePixelCoord) {
        return -kMaxSafePixelCoord;
    }
    if (v > kMaxSafePixelCoord) {
        return kMaxSafePixelCoord;
    }
    return v;
}

[[nodiscard]] constexpr PixelRectI ClampPixelRectToSafeRange(const PixelRectI& r) noexcept {
    if (r.IsEmpty()) {
        return PixelRectI{};
    }
    PixelRectI out{};
    out.left = ClampPixelCoordToSafeRange(r.left);
    out.top = ClampPixelCoordToSafeRange(r.top);
    out.right = ClampPixelCoordToSafeRange(r.right);
    out.bottom = ClampPixelCoordToSafeRange(r.bottom);
    if (out.IsEmpty()) {
        return PixelRectI{};
    }
    return out;
}

[[nodiscard]] inline int32_t FloorToInt32(float v) noexcept {
    if (!IsFiniteFloat(v)) {
        return 0;
    }
    const double floored = floor(static_cast<double>(v));
    if (floored <= static_cast<double>(INT32_MIN)) {
        return INT32_MIN;
    }
    if (floored >= static_cast<double>(INT32_MAX)) {
        return INT32_MAX;
    }
    return static_cast<int32_t>(floored);
}

[[nodiscard]] inline int32_t CeilToInt32(float v) noexcept {
    if (!IsFiniteFloat(v)) {
        return 0;
    }
    const double ceiled = ceil(static_cast<double>(v));
    if (ceiled <= static_cast<double>(INT32_MIN)) {
        return INT32_MIN;
    }
    if (ceiled >= static_cast<double>(INT32_MAX)) {
        return INT32_MAX;
    }
    return static_cast<int32_t>(ceiled);
}

// Converts a continuous rect to conservative hard scissor rect: [floor(min), ceil(max)) (rmlui.md §6, order-mask.md §6).
// Clamps coordinates to [-kMaxSafePixelCoord, +kMaxSafePixelCoord] so Width()/Height() never overflow int32_t.
[[nodiscard]] inline PixelRectI ToConservativePixelRect(const RectF& r) noexcept {
    if (!IsFiniteFloat(r.left) || !IsFiniteFloat(r.top) || !IsFiniteFloat(r.right) || !IsFiniteFloat(r.bottom) ||
        r.IsEmpty()) {
        return PixelRectI{};
    }
    PixelRectI out{};
    out.left = ClampPixelCoordToSafeRange(FloorToInt32(r.left));
    out.top = ClampPixelCoordToSafeRange(FloorToInt32(r.top));
    out.right = ClampPixelCoordToSafeRange(CeilToInt32(r.right));
    out.bottom = ClampPixelCoordToSafeRange(CeilToInt32(r.bottom));
    if (out.IsEmpty()) {
        return PixelRectI{};
    }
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

// Clamps a pixel rectangle to a physical viewport [0, viewportWidth) x [0, viewportHeight).
[[nodiscard]] constexpr PixelRectI ClampPixelRectToViewport(const PixelRectI& r, int32_t viewportWidth,
                                                            int32_t viewportHeight) noexcept {
    if (viewportWidth <= 0 || viewportHeight <= 0 || r.IsEmpty()) {
        return PixelRectI{};
    }
    const PixelRectI viewport{0, 0, ClampPixelCoordToSafeRange(viewportWidth),
                              ClampPixelCoordToSafeRange(viewportHeight)};
    return IntersectPixelRects(ClampPixelRectToSafeRange(r), viewport);
}

// Transforms all 4 corners of an axis-aligned RectF by an affine Transform2D and returns its AABB.
[[nodiscard]] inline RectF TransformRectAabb(const Transform2D& xform, const RectF& r) noexcept {
    if (!IsFiniteFloat(r.left) || !IsFiniteFloat(r.top) || !IsFiniteFloat(r.right) || !IsFiniteFloat(r.bottom) ||
        r.IsEmpty() || !IsFiniteFloat(xform.m00) || !IsFiniteFloat(xform.m01) || !IsFiniteFloat(xform.m02) ||
        !IsFiniteFloat(xform.m10) || !IsFiniteFloat(xform.m11) || !IsFiniteFloat(xform.m12)) {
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
    if (maxX <= minX || maxY <= minY || !IsFiniteFloat(maxX - minX) || !IsFiniteFloat(maxY - minY)) {
        return RectF{};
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
    if ((fitMode != SlotFitMode::Contain && fitMode != SlotFitMode::Cover) ||
        !IsFiniteFloat(contentOriginPhysical.x) || !IsFiniteFloat(contentOriginPhysical.y) ||
        !IsFiniteFloat(contentSizePhysical.x) || !IsFiniteFloat(contentSizePhysical.y) ||
        !IsFiniteFloat(sourceExtent.x) || !IsFiniteFloat(sourceExtent.y) || contentSizePhysical.x <= 0.0f ||
        contentSizePhysical.y <= 0.0f || sourceExtent.x <= 0.0f || sourceExtent.y <= 0.0f) {
        return res;
    }

    Transform2D invAncestor = Transform2D::Identity();
    if (!ancestorTransform.TryInverse(invAncestor)) {
        return res;
    }

    const float sx = contentSizePhysical.x / sourceExtent.x;
    const float sy = contentSizePhysical.y / sourceExtent.y;
    if (!IsFiniteFloat(sx) || !IsFiniteFloat(sy) || sx <= 0.0f || sy <= 0.0f) {
        return res;
    }
    const float scale = (fitMode == SlotFitMode::Cover) ? (sx > sy ? sx : sy) : (sx < sy ? sx : sy);
    if (!IsFiniteFloat(scale) || scale <= 0.0f) {
        return res;
    }

    const float fittedW = sourceExtent.x * scale;
    const float fittedH = sourceExtent.y * scale;
    if (!IsFiniteFloat(fittedW) || !IsFiniteFloat(fittedH) || fittedW <= 0.0f || fittedH <= 0.0f) {
        return res;
    }
    const float offsetX = (contentSizePhysical.x - fittedW) * 0.5f;
    const float offsetY = (contentSizePhysical.y - fittedH) * 0.5f;
    const float imgLeft = contentOriginPhysical.x + offsetX;
    const float imgTop = contentOriginPhysical.y + offsetY;
    const float imgRight = imgLeft + fittedW;
    const float imgBottom = imgTop + fittedH;
    if (!IsFiniteFloat(offsetX) || !IsFiniteFloat(offsetY) || !IsFiniteFloat(imgLeft) || !IsFiniteFloat(imgTop) ||
        !IsFiniteFloat(imgRight) || !IsFiniteFloat(imgBottom) || imgRight <= imgLeft || imgBottom <= imgTop ||
        !IsFiniteFloat(imgRight - imgLeft) || !IsFiniteFloat(imgBottom - imgTop)) {
        return res;
    }

    // Column-vector composition: ancestor * T(origin + centerOffset) * S(scale, scale).
    const Transform2D localToCanvas =
        Transform2D::Translation(Vec2(imgLeft, imgTop)).Compose(Transform2D::Scaling(Vec2(scale, scale)));
    const Transform2D sourceToPhysical = ancestorTransform.Compose(localToCanvas);
    Transform2D physicalToSource = Transform2D::Identity();
    if (!sourceToPhysical.TryInverse(physicalToSource)) {
        return res;
    }

    res.scale = scale;
    res.imageRectInContentSpace.left = imgLeft;
    res.imageRectInContentSpace.top = imgTop;
    res.imageRectInContentSpace.right = imgRight;
    res.imageRectInContentSpace.bottom = imgBottom;
    res.sourceToPhysical = sourceToPhysical;
    res.physicalToSource = physicalToSource;
    res.valid = true;
    return res;
}

// Validates that soft-edge widths are finite and non-negative.
[[nodiscard]] constexpr bool AreSoftEdgeWidthsValid(const SoftEdgeWidths& w) noexcept {
    return IsFiniteFloat(w.left) && IsFiniteFloat(w.top) && IsFiniteFloat(w.right) && IsFiniteFloat(w.bottom) &&
           w.left >= 0.0f && w.top >= 0.0f && w.right >= 0.0f && w.bottom >= 0.0f;
}

// Soft-edge mask coverage per order-mask.md §6:
// d = (x - L, y - T, R - x, B - y), t = clamp(d / w, 0, 1), f = t^2 * (3 - 2t).
[[nodiscard]] inline float ComputeSoftEdgeCoverage(const RectF& rect, const SoftEdgeWidths& widths,
                                                   Vec2 point) noexcept {
    if (!IsFiniteFloat(rect.left) || !IsFiniteFloat(rect.top) || !IsFiniteFloat(rect.right) ||
        !IsFiniteFloat(rect.bottom) || rect.IsEmpty() || !AreSoftEdgeWidthsValid(widths) || !IsFiniteFloat(point.x) ||
        !IsFiniteFloat(point.y)) {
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
        if (!IsFiniteFloat(dist) || dist <= 0.0f) {
            return 0.0f;
        }
        if (dist >= width) {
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
    const uint32_t n = contour.vertexCount;
    for (uint32_t i = 0u; i < n; ++i) {
        if (!contour.vertices[i].IsFinite()) {
            return false;
        }
    }
    bool inside = false;
    for (uint32_t i = 0u, j = n - 1u; i < n; j = i++) {
        const Vec2 vi = contour.vertices[i];
        const Vec2 vj = contour.vertices[j];
        const bool crossesY = (vi.y > pt.y) != (vj.y > pt.y);
        if (crossesY) {
            const double dy = static_cast<double>(vj.y) - static_cast<double>(vi.y);
            const double xIntersect =
                static_cast<double>(vi.x) +
                (static_cast<double>(pt.y) - static_cast<double>(vi.y)) *
                    (static_cast<double>(vj.x) - static_cast<double>(vi.x)) / dy;
            if (static_cast<double>(pt.x) < xIntersect) {
                inside = !inside;
            }
        }
    }
    return inside;
}

// Deterministic bounded software linear premultiplied surface for Isolate rendering & V13/V16 pixel verification.
template <uint32_t MaxW, uint32_t MaxH>
class SoftwarePremulSurface {
    static_assert(MaxW <= static_cast<uint32_t>(INT32_MAX) && MaxH <= static_cast<uint32_t>(INT32_MAX),
                  "SoftwarePremulSurface dimensions must fit in int32_t");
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
        const double dstW = static_cast<double>(dstRect.right) - static_cast<double>(dstRect.left);
        const double dstH = static_cast<double>(dstRect.bottom) - static_cast<double>(dstRect.top);
        if (!(dstW > 0.0) || !(dstH > 0.0)) {
            return;
        }
        for (int32_t y = clipped.top; y < clipped.bottom; ++y) {
            double v = ((static_cast<double>(y) - static_cast<double>(dstRect.top)) + 0.5) / dstH;
            if (v < 0.0) {
                v = 0.0;
            }
            uint32_t sy = static_cast<uint32_t>(v * static_cast<double>(src.Height()));
            if (sy >= src.Height()) {
                sy = src.Height() - 1u;
            }
            for (int32_t x = clipped.left; x < clipped.right; ++x) {
                double u = ((static_cast<double>(x) - static_cast<double>(dstRect.left)) + 0.5) / dstW;
                if (u < 0.0) {
                    u = 0.0;
                }
                uint32_t sx = static_cast<uint32_t>(u * static_cast<double>(src.Width()));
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
