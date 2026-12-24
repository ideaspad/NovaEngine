#pragma once

#include "core/viewport.hpp"

namespace nova::render {

// 2D Canvas: logical coordinate space mapped onto a target extent with an
// optional logical clip rectangle. World/Screen canvas state is independent of
// other viewports and targets.
class Canvas {
public:
    Canvas() noexcept = default;

    [[nodiscard]] Result<void> SetLogicalSize(u32 width, u32 height) noexcept;
    [[nodiscard]] Result<void> SetTargetExtent(rhi::Extent2D extent) noexcept;
    [[nodiscard]] Result<void> SetViewportRect(i32 x, i32 y, u32 width, u32 height) noexcept;
    [[nodiscard]] Result<void> SetClipRect(i32 x, i32 y, u32 width, u32 height) noexcept;
    void ClearClipRect() noexcept {
        m_hasClip = false;
        m_clipRect = rhi::Rect2D{};
    }
    [[nodiscard]] Result<void> SetViewportScale(float scale) noexcept;

    [[nodiscard]] u32 LogicalWidth() const noexcept { return m_logicalWidth; }
    [[nodiscard]] u32 LogicalHeight() const noexcept { return m_logicalHeight; }
    [[nodiscard]] rhi::Extent2D TargetExtent() const noexcept { return m_targetExtent; }
    [[nodiscard]] float Scale() const noexcept;
    [[nodiscard]] bool IsEmpty() const noexcept;
    [[nodiscard]] rhi::ViewportRect ResolveViewport() const noexcept;
    [[nodiscard]] rhi::Rect2D ResolvedViewportRect() const noexcept;
    [[nodiscard]] rhi::Rect2D ResolvedClipRect() const noexcept;
    [[nodiscard]] bool ContainsPixel(i32 x, i32 y) const noexcept;
    [[nodiscard]] const Viewport& GetViewport() const noexcept { return m_viewport; }

private:
    u32 m_logicalWidth = 0;
    u32 m_logicalHeight = 0;
    rhi::Extent2D m_targetExtent{0, 0};
    Viewport m_viewport;
    bool m_hasClip = false;
    rhi::Rect2D m_clipRect{};
};

} // namespace nova::render
