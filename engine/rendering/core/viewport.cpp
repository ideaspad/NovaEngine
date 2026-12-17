#include "core/viewport.hpp"

namespace nova::render {

namespace {

[[nodiscard]] bool IsFinitePositive(float value) noexcept {
    return value == value && value > 0.0f && value < 1.0e30f;
}

[[nodiscard]] u32 RoundToU32(float value) noexcept {
    if (!(value > 0.0f) || value > 1.0e9f) {
        return 0;
    }
    return static_cast<u32>(value + 0.5f);
}

} // namespace

Result<void> Viewport::SetReferenceExtent(u32 width, u32 height) noexcept {
    if ((width == 0) != (height == 0)) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.Viewport"),
                                           StringView("reference extent must have both dimensions zero or nonzero"), 1});
    }
    m_referenceWidth = width;
    m_referenceHeight = height;
    return Result<void>::Success();
}

Result<void> Viewport::SetRect(i32 x, i32 y, u32 width, u32 height) noexcept {
    if (x < 0 || y < 0) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("Render.Viewport"), StringView("viewport origin is negative"), 1});
    }
    m_x = x;
    m_y = y;
    m_width = width;
    m_height = height;
    return Result<void>::Success();
}

Result<void> Viewport::SetScale(float scale) noexcept {
    if (!IsFinitePositive(scale)) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("Render.Viewport"), StringView("viewport scale must be positive finite"), 1});
    }
    m_scale = scale;
    return Result<void>::Success();
}

Result<void> Viewport::SetTargetExtent(rhi::Extent2D extent) noexcept {
    m_targetExtent = extent;
    return Result<void>::Success();
}

rhi::ViewportRect Viewport::ResolveForTarget(rhi::Extent2D target) const noexcept {
    rhi::ViewportRect result;
    result.minDepth = 0.0f;
    result.maxDepth = 1.0f;
    if (!m_enabled || target.width == 0 || target.height == 0 || m_width == 0 || m_height == 0 ||
        !IsFinitePositive(m_scale)) {
        return result;
    }
    float scaleX = 1.0f;
    float scaleY = 1.0f;
    if (m_referenceWidth != 0 && m_referenceHeight != 0) {
        scaleX = static_cast<float>(target.width) / static_cast<float>(m_referenceWidth);
        scaleY = static_cast<float>(target.height) / static_cast<float>(m_referenceHeight);
    }
    const float baseX = static_cast<float>(m_x) * scaleX;
    const float baseY = static_cast<float>(m_y) * scaleY;
    const float width = static_cast<float>(m_width) * scaleX * m_scale;
    const float height = static_cast<float>(m_height) * scaleY * m_scale;
    if (!(baseX >= 0.0f) || !(baseY >= 0.0f) || !(width > 0.0f) || !(height > 0.0f) ||
        baseX >= static_cast<float>(target.width) || baseY >= static_cast<float>(target.height)) {
        return result;
    }
    const float maxWidth = static_cast<float>(target.width) - baseX;
    const float maxHeight = static_cast<float>(target.height) - baseY;
    result.x = baseX;
    result.y = baseY;
    result.width = width < maxWidth ? width : maxWidth;
    result.height = height < maxHeight ? height : maxHeight;
    if (!(result.width > 0.0f) || !(result.height > 0.0f)) {
        result = rhi::ViewportRect{};
        result.minDepth = 0.0f;
        result.maxDepth = 1.0f;
    }
    return result;
}

rhi::ViewportRect Viewport::Resolve() const noexcept { return ResolveForTarget(m_targetExtent); }

bool Viewport::IsEmpty() const noexcept {
    if (!m_enabled || m_targetExtent.width == 0 || m_targetExtent.height == 0 || m_width == 0 || m_height == 0) {
        return true;
    }
    const rhi::ViewportRect resolved = Resolve();
    return !(resolved.width > 0.0f) || !(resolved.height > 0.0f);
}

rhi::Rect2D Viewport::ScissorForTarget(rhi::Extent2D target) const noexcept {
    rhi::Rect2D scissor;
    const rhi::ViewportRect resolved = ResolveForTarget(target);
    if (!(resolved.width > 0.0f) || !(resolved.height > 0.0f)) {
        return scissor;
    }
    const u32 x = RoundToU32(resolved.x);
    const u32 y = RoundToU32(resolved.y);
    u32 width = RoundToU32(resolved.width);
    u32 height = RoundToU32(resolved.height);
    if (x >= target.width || y >= target.height) {
        return rhi::Rect2D{};
    }
    if (width > target.width - x) {
        width = target.width - x;
    }
    if (height > target.height - y) {
        height = target.height - y;
    }
    scissor.x = static_cast<i32>(x);
    scissor.y = static_cast<i32>(y);
    scissor.width = width;
    scissor.height = height;
    return scissor;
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
