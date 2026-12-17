#include "core/canvas.hpp"

namespace nova::render {

namespace {

[[nodiscard]] rhi::Rect2D IntersectRects(const rhi::Rect2D& a, const rhi::Rect2D& b) noexcept {
    rhi::Rect2D result;
    if (a.width == 0 || a.height == 0 || b.width == 0 || b.height == 0) {
        return result;
    }
    const i32 left = a.x > b.x ? a.x : b.x;
    const i32 top = a.y > b.y ? a.y : b.y;
    const i32 aRight = a.x + static_cast<i32>(a.width);
    const i32 bRight = b.x + static_cast<i32>(b.width);
    const i32 aBottom = a.y + static_cast<i32>(a.height);
    const i32 bBottom = b.y + static_cast<i32>(b.height);
    const i32 right = aRight < bRight ? aRight : bRight;
    const i32 bottom = aBottom < bBottom ? aBottom : bBottom;
    if (right <= left || bottom <= top) {
        return result;
    }
    result.x = left;
    result.y = top;
    result.width = static_cast<u32>(right - left);
    result.height = static_cast<u32>(bottom - top);
    return result;
}

[[nodiscard]] rhi::Rect2D ViewportToRect(const rhi::ViewportRect& viewport) noexcept {
    rhi::Rect2D rect;
    if (!(viewport.width > 0.0f) || !(viewport.height > 0.0f)) {
        return rect;
    }
    rect.x = static_cast<i32>(viewport.x + 0.5f);
    rect.y = static_cast<i32>(viewport.y + 0.5f);
    rect.width = static_cast<u32>(viewport.width + 0.5f);
    rect.height = static_cast<u32>(viewport.height + 0.5f);
    return rect;
}

} // namespace

Result<void> Canvas::SetLogicalSize(u32 width, u32 height) noexcept {
    m_logicalWidth = width;
    m_logicalHeight = height;
    (void)m_viewport.SetReferenceExtent(width, height);
    (void)m_viewport.SetTargetExtent(m_targetExtent);
    (void)m_viewport.SetRect(0, 0, width, height);
    return Result<void>::Success();
}

Result<void> Canvas::SetTargetExtent(rhi::Extent2D extent) noexcept {
    m_targetExtent = extent;
    (void)m_viewport.SetTargetExtent(extent);
    return Result<void>::Success();
}

Result<void> Canvas::SetViewportRect(i32 x, i32 y, u32 width, u32 height) noexcept {
    return m_viewport.SetRect(x, y, width, height);
}

Result<void> Canvas::SetClipRect(i32 x, i32 y, u32 width, u32 height) noexcept {
    if (x < 0 || y < 0) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("Render.Canvas"), StringView("canvas clip origin is negative"), 1});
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
    if (m_logicalWidth == 0 || m_logicalHeight == 0) {
        return 0.0f;
    }
    return static_cast<float>(m_targetExtent.width) / static_cast<float>(m_logicalWidth);
}

bool Canvas::IsEmpty() const noexcept {
    if (m_logicalWidth == 0 || m_logicalHeight == 0 || m_targetExtent.width == 0 || m_targetExtent.height == 0) {
        return true;
    }
    const rhi::Rect2D viewportRect = ResolvedViewportRect();
    return viewportRect.width == 0 || viewportRect.height == 0;
}

rhi::ViewportRect Canvas::ResolveViewport() const noexcept {
    return m_viewport.ResolveForTarget(m_targetExtent);
}

rhi::Rect2D Canvas::ResolvedViewportRect() const noexcept { return ViewportToRect(ResolveViewport()); }

rhi::Rect2D Canvas::ResolvedClipRect() const noexcept {
    const rhi::Rect2D viewportRect = ResolvedViewportRect();
    if (!m_hasClip) {
        return viewportRect;
    }
    if (m_logicalWidth == 0 || m_logicalHeight == 0) {
        return rhi::Rect2D{};
    }
    const float scaleX = static_cast<float>(m_targetExtent.width) / static_cast<float>(m_logicalWidth);
    const float scaleY = static_cast<float>(m_targetExtent.height) / static_cast<float>(m_logicalHeight);
    rhi::Rect2D scaledClip;
    scaledClip.x = static_cast<i32>(static_cast<float>(m_clipRect.x) * scaleX + 0.5f);
    scaledClip.y = static_cast<i32>(static_cast<float>(m_clipRect.y) * scaleY + 0.5f);
    scaledClip.width = static_cast<u32>(static_cast<float>(m_clipRect.width) * scaleX + 0.5f);
    scaledClip.height = static_cast<u32>(static_cast<float>(m_clipRect.height) * scaleY + 0.5f);
    return IntersectRects(viewportRect, scaledClip);
}

bool Canvas::ContainsPixel(i32 x, i32 y) const noexcept {
    if (x < 0 || y < 0) {
        return false;
    }
    const rhi::Rect2D clip = ResolvedClipRect();
    if (clip.width == 0 || clip.height == 0) {
        return false;
    }
    const i32 ux = x;
    const i32 uy = y;
    return ux >= clip.x && uy >= clip.y && ux < clip.x + static_cast<i32>(clip.width) &&
           uy < clip.y + static_cast<i32>(clip.height);
}

} // namespace nova::render
