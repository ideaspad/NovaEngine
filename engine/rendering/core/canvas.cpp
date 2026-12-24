#include "core/canvas.hpp"

namespace nova::render {

namespace {

[[nodiscard]] bool IsValidExtentDimension(u32 value) noexcept { return value <= static_cast<u32>(INT32_MAX); }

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

[[nodiscard]] rhi::Rect2D IntersectRects(const rhi::Rect2D& a, const rhi::Rect2D& b) noexcept {
    rhi::Rect2D result;
    if (a.width == 0u || a.height == 0u || b.width == 0u || b.height == 0u) {
        return result;
    }
    const rhi::i64 aLeft = static_cast<rhi::i64>(a.x);
    const rhi::i64 aTop = static_cast<rhi::i64>(a.y);
    const rhi::i64 aRight = aLeft + static_cast<rhi::i64>(a.width);
    const rhi::i64 aBottom = aTop + static_cast<rhi::i64>(a.height);

    const rhi::i64 bLeft = static_cast<rhi::i64>(b.x);
    const rhi::i64 bTop = static_cast<rhi::i64>(b.y);
    const rhi::i64 bRight = bLeft + static_cast<rhi::i64>(b.width);
    const rhi::i64 bBottom = bTop + static_cast<rhi::i64>(b.height);

    const rhi::i64 left = aLeft > bLeft ? aLeft : bLeft;
    const rhi::i64 top = aTop > bTop ? aTop : bTop;
    const rhi::i64 right = aRight < bRight ? aRight : bRight;
    const rhi::i64 bottom = aBottom < bBottom ? aBottom : bBottom;
    if (right <= left || bottom <= top) {
        return result;
    }
    result.x = static_cast<i32>(left);
    result.y = static_cast<i32>(top);
    result.width = static_cast<u32>(right - left);
    result.height = static_cast<u32>(bottom - top);
    return result;
}

} // namespace

Result<void> Canvas::SetLogicalSize(u32 width, u32 height) noexcept {
    if ((width == 0u) != (height == 0u)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.Canvas",
                                                         "canvas logical size must have both dimensions zero or nonzero",
                                                         1));
    }
    if (!IsValidExtentDimension(width) || !IsValidExtentDimension(height)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.Canvas",
                                                         "canvas logical size exceeds signed pixel bounds", 2));
    }
    Viewport nextViewport = m_viewport;
    const Result<void> refResult = nextViewport.SetReferenceExtent(width, height);
    if (refResult.IsErr()) {
        return refResult;
    }
    const Result<void> targetResult = nextViewport.SetTargetExtent(m_targetExtent);
    if (targetResult.IsErr()) {
        return targetResult;
    }
    const Result<void> rectResult = nextViewport.SetRect(0, 0, width, height);
    if (rectResult.IsErr()) {
        return rectResult;
    }
    m_logicalWidth = width;
    m_logicalHeight = height;
    m_viewport = nextViewport;
    return Result<void>::Success();
}

Result<void> Canvas::SetTargetExtent(rhi::Extent2D extent) noexcept {
    const Result<void> targetResult = m_viewport.SetTargetExtent(extent);
    if (targetResult.IsErr()) {
        return targetResult;
    }
    m_targetExtent = extent;
    return Result<void>::Success();
}

Result<void> Canvas::SetViewportRect(i32 x, i32 y, u32 width, u32 height) noexcept {
    return m_viewport.SetRect(x, y, width, height);
}

Result<void> Canvas::SetClipRect(i32 x, i32 y, u32 width, u32 height) noexcept {
    if (x < 0 || y < 0) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.Canvas", "canvas clip origin is negative", 1));
    }
    m_hasClip = true;
    m_clipRect.x = x;
    m_clipRect.y = y;
    m_clipRect.width = width;
    m_clipRect.height = height;
    return Result<void>::Success();
}

Result<void> Canvas::SetViewportScale(float scale) noexcept { return m_viewport.SetScale(scale); }

float Canvas::Scale() const noexcept {
    if (m_logicalWidth == 0u || m_logicalHeight == 0u || m_targetExtent.width == 0u || m_targetExtent.height == 0u) {
        return 0.0f;
    }
    return static_cast<float>(static_cast<double>(m_targetExtent.width) / static_cast<double>(m_logicalWidth));
}

bool Canvas::IsEmpty() const noexcept {
    if (m_logicalWidth == 0u || m_logicalHeight == 0u || m_targetExtent.width == 0u || m_targetExtent.height == 0u) {
        return true;
    }
    const rhi::Rect2D viewportRect = ResolvedViewportRect();
    return viewportRect.width == 0u || viewportRect.height == 0u;
}

rhi::ViewportRect Canvas::ResolveViewport() const noexcept {
    if (m_logicalWidth == 0u || m_logicalHeight == 0u || m_targetExtent.width == 0u || m_targetExtent.height == 0u) {
        rhi::ViewportRect empty{};
        empty.minDepth = 0.0f;
        empty.maxDepth = 1.0f;
        return empty;
    }
    return m_viewport.ResolveForTarget(m_targetExtent);
}

rhi::Rect2D Canvas::ResolvedViewportRect() const noexcept {
    if (m_logicalWidth == 0u || m_logicalHeight == 0u || m_targetExtent.width == 0u || m_targetExtent.height == 0u) {
        return rhi::Rect2D{};
    }
    return m_viewport.ScissorForTarget(m_targetExtent);
}

rhi::Rect2D Canvas::ResolvedClipRect() const noexcept {
    const rhi::Rect2D viewportRect = ResolvedViewportRect();
    if (viewportRect.width == 0u || viewportRect.height == 0u) {
        return rhi::Rect2D{};
    }
    if (!m_hasClip) {
        return viewportRect;
    }
    if (m_logicalWidth == 0u || m_logicalHeight == 0u || m_targetExtent.width == 0u || m_targetExtent.height == 0u ||
        m_clipRect.width == 0u || m_clipRect.height == 0u || m_clipRect.x < 0 || m_clipRect.y < 0) {
        return rhi::Rect2D{};
    }
    const double scaleX = static_cast<double>(m_targetExtent.width) / static_cast<double>(m_logicalWidth);
    const double scaleY = static_cast<double>(m_targetExtent.height) / static_cast<double>(m_logicalHeight);
    const u32 scaledX = RoundClampedToU32(static_cast<double>(m_clipRect.x) * scaleX, m_targetExtent.width);
    const u32 scaledY = RoundClampedToU32(static_cast<double>(m_clipRect.y) * scaleY, m_targetExtent.height);
    if (scaledX >= m_targetExtent.width || scaledY >= m_targetExtent.height) {
        return rhi::Rect2D{};
    }
    const u32 scaledW =
            RoundClampedToU32(static_cast<double>(m_clipRect.width) * scaleX, m_targetExtent.width - scaledX);
    const u32 scaledH =
            RoundClampedToU32(static_cast<double>(m_clipRect.height) * scaleY, m_targetExtent.height - scaledY);
    if (scaledW == 0u || scaledH == 0u) {
        return rhi::Rect2D{};
    }
    rhi::Rect2D scaledClip;
    scaledClip.x = static_cast<i32>(scaledX);
    scaledClip.y = static_cast<i32>(scaledY);
    scaledClip.width = scaledW;
    scaledClip.height = scaledH;
    return IntersectRects(viewportRect, scaledClip);
}

bool Canvas::ContainsPixel(i32 x, i32 y) const noexcept {
    if (x < 0 || y < 0) {
        return false;
    }
    const rhi::Rect2D clip = ResolvedClipRect();
    if (clip.width == 0u || clip.height == 0u) {
        return false;
    }
    const rhi::i64 px = static_cast<rhi::i64>(x);
    const rhi::i64 py = static_cast<rhi::i64>(y);
    const rhi::i64 clipLeft = static_cast<rhi::i64>(clip.x);
    const rhi::i64 clipTop = static_cast<rhi::i64>(clip.y);
    return px >= clipLeft && py >= clipTop && px < clipLeft + static_cast<rhi::i64>(clip.width) &&
           py < clipTop + static_cast<rhi::i64>(clip.height);
}

} // namespace nova::render
