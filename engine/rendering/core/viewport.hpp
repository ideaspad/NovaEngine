#pragma once

#include "device/rhi_types.hpp"
#include "sequence/error.hpp"

namespace nova::render {

using u32 = rhi::u32;
using i32 = rhi::i32;
using u64 = rhi::u64;

// Logical viewport supporting independent resolution scaling: ResolveForTarget
// computes pixel coordinates for a target without mutating stored state, so an
// offscreen target size never disturbs the main viewport.
class Viewport {
public:
    Viewport() noexcept = default;

    [[nodiscard]] Result<void> SetReferenceExtent(u32 width, u32 height) noexcept;
    [[nodiscard]] Result<void> SetRect(i32 x, i32 y, u32 width, u32 height) noexcept;
    [[nodiscard]] Result<void> SetScale(float scale) noexcept;
    [[nodiscard]] Result<void> SetTargetExtent(rhi::Extent2D extent) noexcept;
    void SetEnabled(bool enabled) noexcept { m_enabled = enabled; }

    [[nodiscard]] bool IsEnabled() const noexcept { return m_enabled; }
    [[nodiscard]] bool IsEmpty() const noexcept;
    [[nodiscard]] rhi::Extent2D TargetExtent() const noexcept { return m_targetExtent; }
    [[nodiscard]] u32 ReferenceWidth() const noexcept { return m_referenceWidth; }
    [[nodiscard]] u32 ReferenceHeight() const noexcept { return m_referenceHeight; }
    [[nodiscard]] i32 X() const noexcept { return m_x; }
    [[nodiscard]] i32 Y() const noexcept { return m_y; }
    [[nodiscard]] u32 Width() const noexcept { return m_width; }
    [[nodiscard]] u32 Height() const noexcept { return m_height; }
    [[nodiscard]] float Scale() const noexcept { return m_scale; }

    [[nodiscard]] rhi::ViewportRect ResolveForTarget(rhi::Extent2D target) const noexcept;
    [[nodiscard]] rhi::ViewportRect Resolve() const noexcept;
    [[nodiscard]] rhi::Rect2D ScissorForTarget(rhi::Extent2D target) const noexcept;
    [[nodiscard]] bool ContainsPixel(u32 x, u32 y) const noexcept;

private:
    u32 m_referenceWidth = 0;
    u32 m_referenceHeight = 0;
    i32 m_x = 0;
    i32 m_y = 0;
    u32 m_width = 0;
    u32 m_height = 0;
    float m_scale = 1.0f;
    rhi::Extent2D m_targetExtent{0, 0};
    bool m_enabled = true;
};

} // namespace nova::render
