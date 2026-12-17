#include "core/render_target.hpp"

#include <utility>

namespace nova::render {

RenderTarget::RenderTarget(RenderTarget&& other) noexcept
    : m_color(other.m_color), m_depth(other.m_depth), m_colorView(other.m_colorView),
      m_depthView(other.m_depthView), m_extent(other.m_extent), m_colorFormat(other.m_colorFormat),
      m_depthFormat(other.m_depthFormat), m_sampleCount(other.m_sampleCount),
      m_generation(other.m_generation), m_hasDepth(other.m_hasDepth) {
    other.ResetFields();
}

RenderTarget& RenderTarget::operator=(RenderTarget&& other) noexcept {
    if (this != &other) {
        m_color = other.m_color;
        m_depth = other.m_depth;
        m_colorView = other.m_colorView;
        m_depthView = other.m_depthView;
        m_extent = other.m_extent;
        m_colorFormat = other.m_colorFormat;
        m_depthFormat = other.m_depthFormat;
        m_sampleCount = other.m_sampleCount;
        m_generation = other.m_generation;
        m_hasDepth = other.m_hasDepth;
        other.ResetFields();
    }
    return *this;
}

void RenderTarget::ResetFields() noexcept {
    m_color = rhi::TextureHandle();
    m_depth = rhi::TextureHandle();
    m_colorView = rhi::TextureViewHandle();
    m_depthView = rhi::TextureViewHandle();
    m_extent = rhi::Extent2D{0, 0};
    m_colorFormat = rhi::Format::Undefined;
    m_depthFormat = rhi::Format::Undefined;
    m_sampleCount = 1;
    m_generation = 0;
    m_hasDepth = false;
}

Result<void> RenderTarget::Create(rhi::IDevice& device, const RenderTargetDesc& desc) noexcept {
    if (IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Render.RenderTarget"),
                                           StringView("render target already owns handles"), 1});
    }
    if (desc.extent.width == 0 || desc.extent.height == 0) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("Render.RenderTarget"), StringView("render target extent is zero"), 2});
    }
    if (desc.sampleCount != 1 && desc.sampleCount != 2 && desc.sampleCount != 4 && desc.sampleCount != 8) {
        return Result<void>::Failure(
                Error{ErrorCode::UnsupportedPlatform, StringView("Render.RenderTarget"), StringView("unsupported sample count"), 3});
    }
    if (desc.hasDepth && desc.depthFormat == rhi::Format::Undefined) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("Render.RenderTarget"), StringView("depth target has undefined format"), 4});
    }
    rhi::TextureDesc colorDesc;
    colorDesc.label = StringView("RenderTargetColor");
    colorDesc.dimension = rhi::TextureDimension::Dim2D;
    colorDesc.format = desc.colorFormat;
    colorDesc.extent.width = desc.extent.width;
    colorDesc.extent.height = desc.extent.height;
    colorDesc.extent.depth = 1;
    colorDesc.mipLevels = 1;
    colorDesc.arrayLayers = 1;
    colorDesc.sampleCount = desc.sampleCount;
    colorDesc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    if (desc.sampleCount == 1) {
        colorDesc.usage = colorDesc.usage | rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
    }
    const Result<rhi::TextureHandle> color = device.CreateTexture(colorDesc);
    if (color.IsErr()) {
        return Result<void>::Failure(color.GetError());
    }
    rhi::TextureViewDesc viewDesc;
    viewDesc.label = StringView("RenderTargetColorView");
    const Result<rhi::TextureViewHandle> colorView = device.CreateTextureView(color.Value(), viewDesc);
    if (colorView.IsErr()) {
        (void)device.DestroyTexture(color.Value());
        return Result<void>::Failure(colorView.GetError());
    }
    rhi::TextureHandle depth;
    rhi::TextureViewHandle depthView;
    if (desc.hasDepth) {
        rhi::TextureDesc depthDesc;
        depthDesc.label = StringView("RenderTargetDepth");
        depthDesc.dimension = rhi::TextureDimension::Dim2D;
        depthDesc.format = desc.depthFormat;
        depthDesc.extent.width = desc.extent.width;
        depthDesc.extent.height = desc.extent.height;
        depthDesc.extent.depth = 1;
        depthDesc.mipLevels = 1;
        depthDesc.arrayLayers = 1;
        depthDesc.sampleCount = desc.sampleCount;
        depthDesc.usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::CopySrc;
        if (desc.sampleCount == 1) {
            depthDesc.usage = depthDesc.usage | rhi::TextureUsage::Sampled;
        }
        const Result<rhi::TextureHandle> depthTexture = device.CreateTexture(depthDesc);
        if (depthTexture.IsErr()) {
            (void)device.DestroyTextureView(colorView.Value());
            (void)device.DestroyTexture(color.Value());
            return Result<void>::Failure(depthTexture.GetError());
        }
        depth = depthTexture.Value();
        rhi::TextureViewDesc depthViewDesc;
        depthViewDesc.label = StringView("RenderTargetDepthView");
        depthViewDesc.range.aspect = rhi::TextureAspect::Depth;
        const Result<rhi::TextureViewHandle> createdDepthView = device.CreateTextureView(depth, depthViewDesc);
        if (createdDepthView.IsErr()) {
            (void)device.DestroyTexture(depth);
            (void)device.DestroyTextureView(colorView.Value());
            (void)device.DestroyTexture(color.Value());
            return Result<void>::Failure(createdDepthView.GetError());
        }
        depthView = createdDepthView.Value();
    }
    m_color = color.Value();
    m_depth = depth;
    m_colorView = colorView.Value();
    m_depthView = depthView;
    m_extent = desc.extent;
    m_colorFormat = desc.colorFormat;
    m_depthFormat = desc.hasDepth ? desc.depthFormat : rhi::Format::Undefined;
    m_sampleCount = desc.sampleCount;
    m_hasDepth = desc.hasDepth;
    ++m_generation;
    return Result<void>::Success();
}

Result<void> RenderTarget::Destroy(rhi::IDevice& device) noexcept {
    if (!IsValid() && !m_depth.IsValid()) {
        ResetFields();
        return Result<void>::Success();
    }
    Error firstError;
    bool failed = false;
    auto recordError = [&](const Error& error) {
        if (!failed) {
            failed = true;
            firstError = error;
        }
    };
    if (m_colorView.IsValid()) {
        const Result<void> result = device.DestroyTextureView(m_colorView);
        if (result.IsErr()) {
            recordError(result.GetError());
        }
    }
    if (m_depthView.IsValid()) {
        const Result<void> result = device.DestroyTextureView(m_depthView);
        if (result.IsErr()) {
            recordError(result.GetError());
        }
    }
    if (m_color.IsValid()) {
        const Result<void> result = device.DestroyTexture(m_color);
        if (result.IsErr()) {
            recordError(result.GetError());
        }
    }
    if (m_depth.IsValid()) {
        const Result<void> result = device.DestroyTexture(m_depth);
        if (result.IsErr()) {
            recordError(result.GetError());
        }
    }
    ResetFields();
    if (failed) {
        return Result<void>::Failure(firstError);
    }
    return Result<void>::Success();
}

Result<void> WindowRenderTargets::Resize(rhi::IDevice& device, rhi::Extent2D extent, rhi::Format colorFormat,
                                         rhi::Format depthFormat) noexcept {
    ++m_resizeCount;
    if (extent.width == 0 || extent.height == 0) {
        const Result<void> released = m_current.Destroy(device);
        m_extent = rhi::Extent2D{0, 0};
        ++m_generation;
        return released;
    }
    RenderTargetDesc desc;
    desc.extent = extent;
    desc.colorFormat = colorFormat;
    desc.hasDepth = true;
    desc.depthFormat = depthFormat;
    desc.sampleCount = 1;
    RenderTarget next;
    const Result<void> created = next.Create(device, desc);
    if (created.IsErr()) {
        return created;
    }
    if (m_current.IsValid()) {
        const Result<void> destroyed = m_current.Destroy(device);
        if (destroyed.IsErr()) {
            (void)next.Destroy(device);
            return destroyed;
        }
    }
    m_current = std::move(next);
    m_extent = extent;
    ++m_generation;
    return Result<void>::Success();
}

Result<void> WindowRenderTargets::Release(rhi::IDevice& device) noexcept {
    const Result<void> released = m_current.Destroy(device);
    m_extent = rhi::Extent2D{0, 0};
    ++m_generation;
    return released;
}

} // namespace nova::render
