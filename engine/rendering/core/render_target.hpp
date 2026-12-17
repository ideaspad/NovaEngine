#pragma once

#include "device/device.hpp"
#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "sequence/error.hpp"

namespace nova::render {

struct RenderTargetDesc {
    rhi::Extent2D extent{0, 0};
    rhi::Format colorFormat = rhi::Format::RGBA8Unorm;
    bool hasDepth = true;
    rhi::Format depthFormat = rhi::Format::D32Float;
    rhi::u32 sampleCount = 1;
};

// Owns a color texture (and optional depth texture) plus their default views.
class RenderTarget {
public:
    RenderTarget() noexcept = default;
    ~RenderTarget() = default;
    RenderTarget(const RenderTarget&) = delete;
    RenderTarget& operator=(const RenderTarget&) = delete;
    RenderTarget(RenderTarget&& other) noexcept;
    RenderTarget& operator=(RenderTarget&& other) noexcept;

    [[nodiscard]] Result<void> Create(rhi::IDevice& device, const RenderTargetDesc& desc) noexcept;
    [[nodiscard]] Result<void> Destroy(rhi::IDevice& device) noexcept;

    [[nodiscard]] bool IsValid() const noexcept { return m_color.IsValid() && m_colorView.IsValid(); }
    [[nodiscard]] bool HasDepth() const noexcept { return m_hasDepth; }
    [[nodiscard]] rhi::Extent2D Extent() const noexcept { return m_extent; }
    [[nodiscard]] rhi::Format ColorFormat() const noexcept { return m_colorFormat; }
    [[nodiscard]] rhi::Format DepthFormat() const noexcept { return m_depthFormat; }
    [[nodiscard]] rhi::u32 SampleCount() const noexcept { return m_sampleCount; }
    [[nodiscard]] rhi::TextureHandle ColorTexture() const noexcept { return m_color; }
    [[nodiscard]] rhi::TextureViewHandle ColorView() const noexcept { return m_colorView; }
    [[nodiscard]] rhi::TextureHandle DepthTexture() const noexcept { return m_depth; }
    [[nodiscard]] rhi::TextureViewHandle DepthView() const noexcept { return m_depthView; }
    [[nodiscard]] rhi::u64 Generation() const noexcept { return m_generation; }

private:
    void ResetFields() noexcept;

    rhi::TextureHandle m_color{};
    rhi::TextureHandle m_depth{};
    rhi::TextureViewHandle m_colorView{};
    rhi::TextureViewHandle m_depthView{};
    rhi::Extent2D m_extent{0, 0};
    rhi::Format m_colorFormat = rhi::Format::Undefined;
    rhi::Format m_depthFormat = rhi::Format::Undefined;
    rhi::u32 m_sampleCount = 1;
    rhi::u64 m_generation = 0;
    bool m_hasDepth = false;
};

// Window/main render-target lifecycle: resizing creates a new pair of targets,
// recomputes attachments, and retires old handles through the device's
// fence-gated deferred deletion queue so in-flight submissions keep them alive.
class WindowRenderTargets {
public:
    WindowRenderTargets() noexcept = default;
    ~WindowRenderTargets() = default;
    WindowRenderTargets(const WindowRenderTargets&) = delete;
    WindowRenderTargets& operator=(const WindowRenderTargets&) = delete;

    [[nodiscard]] Result<void> Resize(rhi::IDevice& device, rhi::Extent2D extent,
                                      rhi::Format colorFormat = rhi::Format::RGBA8Unorm,
                                      rhi::Format depthFormat = rhi::Format::D32Float) noexcept;
    [[nodiscard]] Result<void> Release(rhi::IDevice& device) noexcept;

    [[nodiscard]] bool IsValid() const noexcept { return m_current.IsValid(); }
    [[nodiscard]] rhi::Extent2D Extent() const noexcept { return m_extent; }
    [[nodiscard]] const RenderTarget& Current() const noexcept { return m_current; }
    [[nodiscard]] RenderTarget& Current() noexcept { return m_current; }
    [[nodiscard]] rhi::u64 Generation() const noexcept { return m_generation; }
    [[nodiscard]] rhi::u32 ResizeCount() const noexcept { return m_resizeCount; }

private:
    RenderTarget m_current;
    rhi::Extent2D m_extent{0, 0};
    rhi::u64 m_generation = 0;
    rhi::u32 m_resizeCount = 0;
};

} // namespace nova::render
