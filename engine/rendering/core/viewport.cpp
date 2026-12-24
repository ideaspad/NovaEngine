#include "core/viewport.hpp"

#include <string.h>

namespace nova::render {

namespace {

[[nodiscard]] bool IsFiniteFloat(float value) noexcept {
    u32 bits = 0u;
    static_assert(sizeof(float) == sizeof(u32), "float must be 32 bits");
    memcpy(&bits, &value, sizeof(u32));
    return (bits & 0x7F800000u) != 0x7F800000u;
}

[[nodiscard]] float NormalizeZero(float value) noexcept { return value == 0.0f ? 0.0f : value; }

[[nodiscard]] bool IsFinitePositive(float value) noexcept {
    return IsFiniteFloat(value) && value > 0.0f && value < 1.0e30f;
}

[[nodiscard]] bool IsFiniteNonNegative(float value) noexcept { return IsFiniteFloat(value) && value >= 0.0f; }

[[nodiscard]] bool IsValidSafeArea(SafeAreaInsets insets) noexcept {
    return IsFiniteNonNegative(insets.left) && IsFiniteNonNegative(insets.top) &&
           IsFiniteNonNegative(insets.right) && IsFiniteNonNegative(insets.bottom);
}

[[nodiscard]] bool IsSafeAreaZero(SafeAreaInsets insets) noexcept {
    return insets.left == 0.0f && insets.top == 0.0f && insets.right == 0.0f && insets.bottom == 0.0f;
}

[[nodiscard]] bool IsValidSurfaceExtent(rhi::Extent2D extent) noexcept {
    return extent.width <= static_cast<u32>(INT32_MAX) && extent.height <= static_cast<u32>(INT32_MAX);
}

[[nodiscard]] u32 RoundClampedToU32(double value, u32 limit) noexcept {
    if (!(value > 0.0)) {
        return 0u;
    }
    const double rounded = value + 0.5;
    if (rounded >= static_cast<double>(limit)) {
        return limit;
    }
    return static_cast<u32>(rounded);
}

[[nodiscard]] u32 CeilClampedToU32(double value, u32 limit) noexcept {
    if (!(value > 0.0)) {
        return 0u;
    }
    if (value >= static_cast<double>(limit)) {
        return limit;
    }
    u32 truncated = static_cast<u32>(value);
    if (static_cast<double>(truncated) < value && truncated < limit) {
        ++truncated;
    }
    return truncated;
}

[[nodiscard]] u32 FloorClampedToU32(double value, u32 limit) noexcept {
    if (!(value > 0.0)) {
        return 0u;
    }
    if (value >= static_cast<double>(limit)) {
        return limit;
    }
    return static_cast<u32>(value);
}

struct SafePixelBounds {
    rhi::i64 left = 0;
    rhi::i64 top = 0;
    rhi::i64 right = 0;
    rhi::i64 bottom = 0;
    bool empty = true;
};

[[nodiscard]] SafePixelBounds ComputeSafePixelBounds(rhi::Extent2D surfaceExtent, SafeAreaInsets safeArea) noexcept {
    SafePixelBounds bounds{};
    if (surfaceExtent.width == 0u || surfaceExtent.height == 0u) {
        return bounds;
    }
    const u32 left = CeilClampedToU32(static_cast<double>(safeArea.left), surfaceExtent.width);
    const u32 top = CeilClampedToU32(static_cast<double>(safeArea.top), surfaceExtent.height);
    const u32 right =
            FloorClampedToU32(static_cast<double>(surfaceExtent.width) - static_cast<double>(safeArea.right),
                              surfaceExtent.width);
    const u32 bottom =
            FloorClampedToU32(static_cast<double>(surfaceExtent.height) - static_cast<double>(safeArea.bottom),
                              surfaceExtent.height);
    if (left >= right || top >= bottom) {
        return bounds;
    }
    bounds.left = static_cast<rhi::i64>(left);
    bounds.top = static_cast<rhi::i64>(top);
    bounds.right = static_cast<rhi::i64>(right);
    bounds.bottom = static_cast<rhi::i64>(bottom);
    bounds.empty = false;
    return bounds;
}

[[nodiscard]] rhi::Rect2D IntersectRectWithBounds(const rhi::Rect2D& rect, const SafePixelBounds& bounds) noexcept {
    rhi::Rect2D out{};
    if (bounds.empty || rect.width == 0u || rect.height == 0u) {
        return out;
    }
    const rhi::i64 rLeft = static_cast<rhi::i64>(rect.x);
    const rhi::i64 rTop = static_cast<rhi::i64>(rect.y);
    const rhi::i64 rRight = rLeft + static_cast<rhi::i64>(rect.width);
    const rhi::i64 rBottom = rTop + static_cast<rhi::i64>(rect.height);

    const rhi::i64 left = rLeft > bounds.left ? rLeft : bounds.left;
    const rhi::i64 top = rTop > bounds.top ? rTop : bounds.top;
    const rhi::i64 right = rRight < bounds.right ? rRight : bounds.right;
    const rhi::i64 bottom = rBottom < bounds.bottom ? rBottom : bounds.bottom;
    if (right <= left || bottom <= top) {
        return out;
    }
    out.x = static_cast<i32>(left);
    out.y = static_cast<i32>(top);
    out.width = static_cast<u32>(right - left);
    out.height = static_cast<u32>(bottom - top);
    return out;
}

[[nodiscard]] rhi::ViewportRect ClampDoubleRectToSafeArea(double rawX, double rawY, double rawW, double rawH,
                                                          float minDepth, float maxDepth, rhi::Extent2D surfaceExtent,
                                                          SafeAreaInsets safeArea) noexcept {
    rhi::ViewportRect out{};
    out.minDepth = minDepth;
    out.maxDepth = maxDepth;
    if (surfaceExtent.width == 0u || surfaceExtent.height == 0u || !(rawW > 0.0) || !(rawH > 0.0)) {
        return out;
    }
    const double safeLeft = static_cast<double>(safeArea.left);
    const double safeTop = static_cast<double>(safeArea.top);
    const double safeRight = static_cast<double>(surfaceExtent.width) - static_cast<double>(safeArea.right);
    const double safeBottom = static_cast<double>(surfaceExtent.height) - static_cast<double>(safeArea.bottom);
    if (safeLeft >= safeRight || safeTop >= safeBottom) {
        return out;
    }
    const double rawRight = rawX + rawW;
    const double rawBottom = rawY + rawH;
    const double clampedLeft = rawX > safeLeft ? rawX : safeLeft;
    const double clampedTop = rawY > safeTop ? rawY : safeTop;
    const double clampedRight = rawRight < safeRight ? rawRight : safeRight;
    const double clampedBottom = rawBottom < safeBottom ? rawBottom : safeBottom;
    if (clampedRight <= clampedLeft || clampedBottom <= clampedTop) {
        return out;
    }
    const float fx = NormalizeZero(static_cast<float>(clampedLeft));
    const float fy = NormalizeZero(static_cast<float>(clampedTop));
    const float fw = NormalizeZero(static_cast<float>(clampedRight - clampedLeft));
    const float fh = NormalizeZero(static_cast<float>(clampedBottom - clampedTop));
    if (!IsFiniteFloat(fx) || !IsFiniteFloat(fy) || !IsFiniteFloat(fw) || !IsFiniteFloat(fh) || !(fw > 0.0f) ||
        !(fh > 0.0f)) {
        return out;
    }
    out.x = fx;
    out.y = fy;
    out.width = fw;
    out.height = fh;
    return out;
}

[[nodiscard]] rhi::Rect2D ViewportRectToClampedScissor(const rhi::ViewportRect& resolved, rhi::Extent2D target,
                                                       SafeAreaInsets safeArea) noexcept {
    rhi::Rect2D scissor{};
    if (!(resolved.width > 0.0f) || !(resolved.height > 0.0f) || target.width == 0u || target.height == 0u ||
        !IsValidSurfaceExtent(target)) {
        return scissor;
    }
    if (IsSafeAreaZero(safeArea)) {
        const u32 x = RoundClampedToU32(static_cast<double>(resolved.x), target.width);
        const u32 y = RoundClampedToU32(static_cast<double>(resolved.y), target.height);
        if (x >= target.width || y >= target.height) {
            return rhi::Rect2D{};
        }
        const u32 width = RoundClampedToU32(static_cast<double>(resolved.width), target.width - x);
        const u32 height = RoundClampedToU32(static_cast<double>(resolved.height), target.height - y);
        if (width == 0u || height == 0u) {
            return rhi::Rect2D{};
        }
        scissor.x = static_cast<i32>(x);
        scissor.y = static_cast<i32>(y);
        scissor.width = width;
        scissor.height = height;
        return scissor;
    }
    const SafePixelBounds safeBounds = ComputeSafePixelBounds(target, safeArea);
    if (safeBounds.empty) {
        return scissor;
    }
    const u32 left = CeilClampedToU32(static_cast<double>(resolved.x), target.width);
    const u32 top = CeilClampedToU32(static_cast<double>(resolved.y), target.height);
    const u32 right = FloorClampedToU32(static_cast<double>(resolved.x) + static_cast<double>(resolved.width),
                                        target.width);
    const u32 bottom = FloorClampedToU32(static_cast<double>(resolved.y) + static_cast<double>(resolved.height),
                                         target.height);
    if (right <= left || bottom <= top) {
        return scissor;
    }
    rhi::Rect2D raw{};
    raw.x = static_cast<i32>(left);
    raw.y = static_cast<i32>(top);
    raw.width = right - left;
    raw.height = bottom - top;
    return IntersectRectWithBounds(raw, safeBounds);
}

} // namespace

Result<void> Viewport::SetReferenceExtent(u32 width, u32 height) noexcept {
    if ((width == 0) != (height == 0)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.Viewport",
                                                         "reference extent must have both dimensions zero or nonzero",
                                                         1));
    }
    m_referenceWidth = width;
    m_referenceHeight = height;
    return Result<void>::Success();
}

Result<void> Viewport::SetRect(i32 x, i32 y, u32 width, u32 height) noexcept {
    if (x < 0 || y < 0) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.Viewport", "viewport origin is negative", 1));
    }
    m_x = x;
    m_y = y;
    m_width = width;
    m_height = height;
    return Result<void>::Success();
}

Result<void> Viewport::SetScale(float scale) noexcept {
    if (!IsFinitePositive(scale)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.Viewport",
                                                         "viewport scale must be positive finite", 1));
    }
    m_scale = scale;
    return Result<void>::Success();
}

Result<void> Viewport::SetTargetExtent(rhi::Extent2D extent) noexcept {
    if (!IsValidSurfaceExtent(extent)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.Viewport",
                                                         "viewport target extent exceeds signed pixel bounds", 1));
    }
    m_targetExtent = extent;
    return Result<void>::Success();
}

Result<void> Viewport::SetSafeAreaInsets(SafeAreaInsets insets) noexcept {
    if (!IsValidSafeArea(insets)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.Viewport",
                                                         "safe-area insets must be finite non-negative", 1));
    }
    m_safeArea.left = NormalizeZero(insets.left);
    m_safeArea.top = NormalizeZero(insets.top);
    m_safeArea.right = NormalizeZero(insets.right);
    m_safeArea.bottom = NormalizeZero(insets.bottom);
    return Result<void>::Success();
}

Result<rhi::ViewportRect> Viewport::ClampViewportRect(const rhi::ViewportRect& rect, rhi::Extent2D surfaceExtent,
                                                      SafeAreaInsets safeArea) noexcept {
    if (!IsFiniteFloat(rect.x) || !IsFiniteFloat(rect.y) || !IsFiniteFloat(rect.width) || !IsFiniteFloat(rect.height) ||
        !IsFiniteFloat(rect.minDepth) || !IsFiniteFloat(rect.maxDepth)) {
        return Result<rhi::ViewportRect>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.Viewport",
                                                                      "viewport rect contains NaN or Inf", 1));
    }
    if (rect.width < 0.0f || rect.height < 0.0f) {
        return Result<rhi::ViewportRect>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.Viewport",
                                                                      "viewport rect has negative extent", 2));
    }
    if (rect.minDepth < 0.0f || rect.maxDepth > 1.0f || rect.minDepth > rect.maxDepth) {
        return Result<rhi::ViewportRect>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.Viewport",
                                                                      "viewport depth range is invalid", 3));
    }
    if (!IsValidSafeArea(safeArea)) {
        return Result<rhi::ViewportRect>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.Viewport",
                                                                      "safe-area insets must be finite non-negative",
                                                                      4));
    }
    if (!IsValidSurfaceExtent(surfaceExtent)) {
        return Result<rhi::ViewportRect>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.Viewport",
                                                                      "surface extent exceeds signed pixel bounds", 5));
    }
    const rhi::ViewportRect clamped = ClampDoubleRectToSafeArea(
            static_cast<double>(rect.x), static_cast<double>(rect.y), static_cast<double>(rect.width),
            static_cast<double>(rect.height), NormalizeZero(rect.minDepth), NormalizeZero(rect.maxDepth), surfaceExtent,
            safeArea);
    return Result<rhi::ViewportRect>::Success(clamped);
}

Result<rhi::Rect2D> Viewport::ClampScissorRect(const rhi::Rect2D& scissor, rhi::Extent2D surfaceExtent,
                                               SafeAreaInsets safeArea) noexcept {
    if (!IsValidSafeArea(safeArea)) {
        return Result<rhi::Rect2D>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.Viewport",
                                                                "safe-area insets must be finite non-negative", 1));
    }
    if (!IsValidSurfaceExtent(surfaceExtent)) {
        return Result<rhi::Rect2D>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.Viewport",
                                                                "surface extent exceeds signed pixel bounds", 2));
    }
    const SafePixelBounds safeBounds = ComputeSafePixelBounds(surfaceExtent, safeArea);
    return Result<rhi::Rect2D>::Success(IntersectRectWithBounds(scissor, safeBounds));
}

Result<ClampedViewportResult> Viewport::ResolveClampedForTarget(rhi::Extent2D target,
                                                                SafeAreaInsets safeArea) const noexcept {
    if (!IsValidSafeArea(safeArea)) {
        return Result<ClampedViewportResult>::Failure(NOVA_RHI_MAKE_ERROR(
                ErrorCode::InvalidArgument, "Render.Viewport", "safe-area insets must be finite non-negative", 1));
    }
    if (!IsValidSurfaceExtent(target)) {
        return Result<ClampedViewportResult>::Failure(NOVA_RHI_MAKE_ERROR(
                ErrorCode::InvalidArgument, "Render.Viewport", "target extent exceeds signed pixel bounds", 2));
    }
    if (!IsFinitePositive(m_scale)) {
        return Result<ClampedViewportResult>::Failure(NOVA_RHI_MAKE_ERROR(
                ErrorCode::InvalidState, "Render.Viewport", "viewport scale is not positive finite", 3));
    }

    ClampedViewportResult out{};
    out.viewport.minDepth = 0.0f;
    out.viewport.maxDepth = 1.0f;
    if (!m_enabled || target.width == 0u || target.height == 0u || m_width == 0u || m_height == 0u) {
        return Result<ClampedViewportResult>::Success(out);
    }

    double scaleX = 1.0;
    double scaleY = 1.0;
    if (m_referenceWidth != 0u && m_referenceHeight != 0u) {
        scaleX = static_cast<double>(target.width) / static_cast<double>(m_referenceWidth);
        scaleY = static_cast<double>(target.height) / static_cast<double>(m_referenceHeight);
    }
    const double rawX = static_cast<double>(m_x) * scaleX;
    const double rawY = static_cast<double>(m_y) * scaleY;
    const double rawW = static_cast<double>(m_width) * scaleX * static_cast<double>(m_scale);
    const double rawH = static_cast<double>(m_height) * scaleY * static_cast<double>(m_scale);

    out.viewport = ClampDoubleRectToSafeArea(rawX, rawY, rawW, rawH, 0.0f, 1.0f, target, safeArea);
    out.scissor = ViewportRectToClampedScissor(out.viewport, target, safeArea);
    out.valid = (out.viewport.width > 0.0f && out.viewport.height > 0.0f && out.scissor.width > 0u &&
                 out.scissor.height > 0u);
    if (!out.valid) {
        out.viewport = rhi::ViewportRect{};
        out.viewport.minDepth = 0.0f;
        out.viewport.maxDepth = 1.0f;
        out.scissor = rhi::Rect2D{};
    }
    return Result<ClampedViewportResult>::Success(out);
}

Result<ClampedViewportResult> Viewport::ResolveClampedForTarget(rhi::Extent2D target) const noexcept {
    return ResolveClampedForTarget(target, m_safeArea);
}

Result<rhi::Rect2D> Viewport::ClampSubScissorForTarget(const rhi::Rect2D& subScissor, rhi::Extent2D target,
                                                       SafeAreaInsets safeArea) const noexcept {
    const Result<ClampedViewportResult> resolved = ResolveClampedForTarget(target, safeArea);
    if (resolved.IsErr()) {
        return Result<rhi::Rect2D>::Failure(resolved.GetError());
    }
    if (!resolved.Value().valid) {
        return Result<rhi::Rect2D>::Success(rhi::Rect2D{});
    }
    const rhi::Rect2D& vpScissor = resolved.Value().scissor;
    SafePixelBounds vpBounds{};
    vpBounds.left = static_cast<rhi::i64>(vpScissor.x);
    vpBounds.top = static_cast<rhi::i64>(vpScissor.y);
    vpBounds.right = vpBounds.left + static_cast<rhi::i64>(vpScissor.width);
    vpBounds.bottom = vpBounds.top + static_cast<rhi::i64>(vpScissor.height);
    vpBounds.empty = false;
    return Result<rhi::Rect2D>::Success(IntersectRectWithBounds(subScissor, vpBounds));
}

Result<rhi::Rect2D> Viewport::ClampSubScissorForTarget(const rhi::Rect2D& subScissor,
                                                       rhi::Extent2D target) const noexcept {
    return ClampSubScissorForTarget(subScissor, target, m_safeArea);
}

rhi::ViewportRect Viewport::ResolveForTarget(rhi::Extent2D target) const noexcept {
    rhi::ViewportRect result;
    result.minDepth = 0.0f;
    result.maxDepth = 1.0f;
    if (!m_enabled || target.width == 0 || target.height == 0 || m_width == 0 || m_height == 0 ||
        !IsFinitePositive(m_scale) || !IsValidSurfaceExtent(target) || !IsValidSafeArea(m_safeArea)) {
        return result;
    }
    double scaleX = 1.0;
    double scaleY = 1.0;
    if (m_referenceWidth != 0 && m_referenceHeight != 0) {
        scaleX = static_cast<double>(target.width) / static_cast<double>(m_referenceWidth);
        scaleY = static_cast<double>(target.height) / static_cast<double>(m_referenceHeight);
    }
    const double baseX = static_cast<double>(m_x) * scaleX;
    const double baseY = static_cast<double>(m_y) * scaleY;
    const double width = static_cast<double>(m_width) * scaleX * static_cast<double>(m_scale);
    const double height = static_cast<double>(m_height) * scaleY * static_cast<double>(m_scale);
    if (!(baseX >= 0.0) || !(baseY >= 0.0) || !(width > 0.0) || !(height > 0.0) ||
        baseX >= static_cast<double>(target.width) || baseY >= static_cast<double>(target.height)) {
        return result;
    }
    return ClampDoubleRectToSafeArea(baseX, baseY, width, height, 0.0f, 1.0f, target, m_safeArea);
}

rhi::ViewportRect Viewport::Resolve() const noexcept { return ResolveForTarget(m_targetExtent); }

bool Viewport::IsEmpty() const noexcept {
    if (!m_enabled || m_targetExtent.width == 0 || m_targetExtent.height == 0 || m_width == 0 || m_height == 0) {
        return true;
    }
    const rhi::ViewportRect resolved = Resolve();
    if (!(resolved.width > 0.0f) || !(resolved.height > 0.0f)) {
        return true;
    }
    if (!IsSafeAreaZero(m_safeArea)) {
        const rhi::Rect2D scissor = ViewportRectToClampedScissor(resolved, m_targetExtent, m_safeArea);
        return scissor.width == 0u || scissor.height == 0u;
    }
    return false;
}

rhi::Rect2D Viewport::ScissorForTarget(rhi::Extent2D target) const noexcept {
    const rhi::ViewportRect resolved = ResolveForTarget(target);
    return ViewportRectToClampedScissor(resolved, target, m_safeArea);
}

bool Viewport::ContainsPixel(u32 x, u32 y) const noexcept {
    const rhi::ViewportRect resolved = ResolveForTarget(m_targetExtent);
    if (!(resolved.width > 0.0f) || !(resolved.height > 0.0f)) {
        return false;
    }
    const float px = static_cast<float>(x) + 0.5f;
    const float py = static_cast<float>(y) + 0.5f;
    return px >= resolved.x && py >= resolved.y && px < resolved.x + resolved.width &&
           py < resolved.y + resolved.height;
}

} // namespace nova::render
