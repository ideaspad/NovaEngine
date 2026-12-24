#include "core/render_target.hpp"

#include <utility>

#include "resources/format.hpp"

namespace nova::render {

namespace {

[[nodiscard]] bool MulU64(rhi::u64 a, rhi::u64 b, rhi::u64& out) noexcept {
    if (a != 0u && b > UINT64_MAX / a) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] bool AddU64(rhi::u64 a, rhi::u64 b, rhi::u64& out) noexcept {
    if (b > UINT64_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] bool TryEstimateAttachmentBytes(rhi::Extent2D extent, rhi::Format format, rhi::u32 sampleCount,
                                              rhi::u64& outBytes) noexcept {
    outBytes = 0u;
    if (extent.width == 0u || extent.height == 0u || format == rhi::Format::Undefined) {
        return true;
    }
    const rhi::FormatInfo info = rhi::GetFormatInfo(format);
    if (!info.known || info.bytesPerBlock == 0u || info.blockWidth == 0u || info.blockHeight == 0u) {
        return true;
    }
    const rhi::u64 blocksX = (static_cast<rhi::u64>(extent.width) + info.blockWidth - 1u) / info.blockWidth;
    const rhi::u64 blocksY = (static_cast<rhi::u64>(extent.height) + info.blockHeight - 1u) / info.blockHeight;
    rhi::u64 blocks = 0u;
    rhi::u64 singleSample = 0u;
    rhi::u64 total = 0u;
    const rhi::u64 samples = sampleCount == 0u ? 1u : static_cast<rhi::u64>(sampleCount);
    if (!MulU64(blocksX, blocksY, blocks) || !MulU64(blocks, info.bytesPerBlock, singleSample) ||
        !MulU64(singleSample, samples, total)) {
        return false;
    }
    outBytes = total;
    return true;
}

[[nodiscard]] rhi::u64 EstimateAttachmentBytes(rhi::Extent2D extent, rhi::Format format, rhi::u32 sampleCount) noexcept {
    rhi::u64 total = 0u;
    return TryEstimateAttachmentBytes(extent, format, sampleCount, total) ? total : UINT64_MAX;
}

[[nodiscard]] bool TryEstimateRenderTargetBytes(const RenderTargetDesc& desc, rhi::u64& outBytes) noexcept {
    outBytes = 0u;
    rhi::u64 colorBytes = 0u;
    if (!TryEstimateAttachmentBytes(desc.extent, desc.colorFormat, desc.sampleCount, colorBytes)) {
        return false;
    }
    if (!desc.hasDepth) {
        outBytes = colorBytes;
        return true;
    }
    rhi::u64 depthBytes = 0u;
    if (!TryEstimateAttachmentBytes(desc.extent, desc.depthFormat, desc.sampleCount, depthBytes)) {
        return false;
    }
    return AddU64(colorBytes, depthBytes, outBytes);
}

[[nodiscard]] bool RenderTargetHasAnyHandle(const RenderTarget& target) noexcept {
    return target.ColorTexture().IsValid() || target.DepthTexture().IsValid() || target.ColorView().IsValid() ||
           target.DepthView().IsValid() || target.StencilView().IsValid();
}

[[nodiscard]] rhi::u32 RenderTargetOwnerEpoch(const RenderTarget& target) noexcept {
    if (target.ColorTexture().IsValid()) {
        return target.ColorTexture().DeviceEpoch();
    }
    if (target.ColorView().IsValid()) {
        return target.ColorView().DeviceEpoch();
    }
    if (target.DepthTexture().IsValid()) {
        return target.DepthTexture().DeviceEpoch();
    }
    if (target.DepthView().IsValid()) {
        return target.DepthView().DeviceEpoch();
    }
    if (target.StencilView().IsValid()) {
        return target.StencilView().DeviceEpoch();
    }
    return 0u;
}

[[nodiscard]] bool IsValidDepthViewAspect(rhi::Format depthFormat, rhi::TextureAspect aspect) noexcept {
    switch (aspect) {
        case rhi::TextureAspect::Depth: return rhi::IsDepthFormat(depthFormat);
        case rhi::TextureAspect::Stencil: return rhi::IsStencilFormat(depthFormat);
        case rhi::TextureAspect::All: return rhi::IsDepthFormat(depthFormat) || rhi::IsStencilFormat(depthFormat);
        case rhi::TextureAspect::Color:
        default: return false;
    }
}

[[nodiscard]] Result<void> ValidateRenderTargetDesc(const rhi::IDevice& device, const RenderTargetDesc& desc,
                                                    rhi::TextureUsage& outColorUsage,
                                                    rhi::TextureUsage& outDepthUsage) noexcept {
    outColorUsage = rhi::TextureUsage::None;
    outDepthUsage = rhi::TextureUsage::None;
    if (device.IsLost()) {
        const ErrorCode lostCode = device.LostReason() != ErrorCode::Ok ? device.LostReason() : ErrorCode::DeviceLost;
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(lostCode, "Render.RenderTarget", "device is lost", 20));
    }
    if (device.GetEpoch() == 0u) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "Render.RenderTarget", "device epoch is invalid", 21));
    }
    if (desc.extent.width == 0u || desc.extent.height == 0u) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget", "render target extent is zero", 2));
    }
    const rhi::Limits& limits = device.GetLimits();
    if (limits.maxTextureDimension2D == 0u || desc.extent.width > limits.maxTextureDimension2D ||
        desc.extent.height > limits.maxTextureDimension2D) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "Render.RenderTarget",
                                                         "render target extent exceeds device limits", 22));
    }
    if (desc.sampleCount == 0u || (desc.sampleCount & (desc.sampleCount - 1u)) != 0u) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget",
                                                         "sample count must be a nonzero power of two", 3));
    }
    if (desc.sampleCount > 8u) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "Render.RenderTarget", "unsupported sample count", 3));
    }
    if (desc.colorFormat == rhi::Format::Undefined || !rhi::IsKnownFormat(desc.colorFormat)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget",
                                                         "color format is undefined or unknown", 23));
    }
    if (!rhi::IsColorFormat(desc.colorFormat)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget",
                                                         "color format must be a color format", 24));
    }
    if (desc.hasDepth) {
        if (desc.depthFormat == rhi::Format::Undefined || !rhi::IsKnownFormat(desc.depthFormat)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget",
                                                             "depth target has undefined or unknown format", 4));
        }
        if (!rhi::IsDepthFormat(desc.depthFormat) && !rhi::IsStencilFormat(desc.depthFormat)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget",
                                                             "depth format must be a depth or stencil format", 25));
        }
    }

    constexpr rhi::u32 kKnownTextureUsage = static_cast<rhi::u32>(rhi::TextureUsage::Sampled) |
                                            static_cast<rhi::u32>(rhi::TextureUsage::ColorAttachment) |
                                            static_cast<rhi::u32>(rhi::TextureUsage::DepthStencilAttachment) |
                                            static_cast<rhi::u32>(rhi::TextureUsage::Storage) |
                                            static_cast<rhi::u32>(rhi::TextureUsage::CopySrc) |
                                            static_cast<rhi::u32>(rhi::TextureUsage::CopyDst) |
                                            static_cast<rhi::u32>(rhi::TextureUsage::Present);

    const rhi::u8 sampleBit = desc.sampleCount == 1u ? 0x01u
                                                     : (desc.sampleCount == 2u ? 0x02u
                                                                               : (desc.sampleCount == 4u ? 0x04u : 0x08u));
    const rhi::FormatCapabilities colorCaps = device.GetFormatCapabilities(desc.colorFormat);
    if (colorCaps.status != rhi::CapabilityStatus::Supported || !colorCaps.renderAttachment) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "Render.RenderTarget",
                                                         "color format is not supported as render attachment", 5));
    }
    if ((colorCaps.msaaSampleMask & sampleBit) == 0u) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "Render.RenderTarget",
                                                         "color format does not support requested MSAA sample count", 6));
    }
    rhi::TextureUsage resolvedColorUsage = desc.colorUsage;
    if (resolvedColorUsage == rhi::TextureUsage::None) {
        resolvedColorUsage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
        if (desc.sampleCount == 1u) {
            resolvedColorUsage = resolvedColorUsage | rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        }
    } else {
        if ((static_cast<rhi::u32>(resolvedColorUsage) & ~kKnownTextureUsage) != 0u) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget",
                                                             "explicit colorUsage contains unknown flags", 7));
        }
        if (!rhi::HasUsage(resolvedColorUsage, rhi::TextureUsage::ColorAttachment) ||
            rhi::HasUsage(resolvedColorUsage, rhi::TextureUsage::DepthStencilAttachment)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget",
                                                             "explicit colorUsage must include ColorAttachment only", 7));
        }
        if (desc.sampleCount > 1u &&
            (rhi::HasUsage(resolvedColorUsage, rhi::TextureUsage::Sampled) ||
             rhi::HasUsage(resolvedColorUsage, rhi::TextureUsage::Storage) ||
             rhi::HasUsage(resolvedColorUsage, rhi::TextureUsage::CopyDst) ||
             rhi::HasUsage(resolvedColorUsage, rhi::TextureUsage::Present))) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget",
                                                             "multisampled color target forbids sampled/storage/copy-dst/present",
                                                             7));
        }
    }
    if ((rhi::HasUsage(resolvedColorUsage, rhi::TextureUsage::Sampled) && !colorCaps.sampled) ||
        (rhi::HasUsage(resolvedColorUsage, rhi::TextureUsage::CopySrc) && !colorCaps.copySrc) ||
        (rhi::HasUsage(resolvedColorUsage, rhi::TextureUsage::CopyDst) && !colorCaps.copyDst) ||
        (rhi::HasUsage(resolvedColorUsage, rhi::TextureUsage::Storage) &&
         (!colorCaps.storage || !rhi::HasFeature(device.GetFeatures(), rhi::Feature::StorageTexture)))) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "Render.RenderTarget",
                                                         "requested colorUsage unsupported for color format", 8));
    }

    rhi::TextureUsage resolvedDepthUsage = rhi::TextureUsage::None;
    if (desc.hasDepth) {
        const rhi::FormatCapabilities depthCaps = device.GetFormatCapabilities(desc.depthFormat);
        if (depthCaps.status != rhi::CapabilityStatus::Supported || !depthCaps.renderAttachment) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "Render.RenderTarget",
                                                             "depth format is not supported as depth-stencil attachment",
                                                             9));
        }
        if ((depthCaps.msaaSampleMask & sampleBit) == 0u) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "Render.RenderTarget",
                                                             "depth format does not support requested MSAA sample count",
                                                             10));
        }
        if (!IsValidDepthViewAspect(desc.depthFormat, desc.depthViewAspect)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget",
                                                             "depthViewAspect is incompatible with depth format", 26));
        }
        if (desc.hasStencilView && !rhi::IsStencilFormat(desc.depthFormat)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget",
                                                             "hasStencilView requires a stencil-capable depth format",
                                                             11));
        }
        resolvedDepthUsage = desc.depthUsage;
        if (resolvedDepthUsage == rhi::TextureUsage::None) {
            resolvedDepthUsage = rhi::TextureUsage::DepthStencilAttachment;
            if (depthCaps.copySrc) {
                resolvedDepthUsage = resolvedDepthUsage | rhi::TextureUsage::CopySrc;
            }
            if (desc.sampleCount == 1u && depthCaps.sampled) {
                resolvedDepthUsage = resolvedDepthUsage | rhi::TextureUsage::Sampled;
            }
        } else {
            if ((static_cast<rhi::u32>(resolvedDepthUsage) & ~kKnownTextureUsage) != 0u) {
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget",
                                                                 "explicit depthUsage contains unknown flags", 12));
            }
            if (!rhi::HasUsage(resolvedDepthUsage, rhi::TextureUsage::DepthStencilAttachment) ||
                rhi::HasUsage(resolvedDepthUsage, rhi::TextureUsage::ColorAttachment) ||
                rhi::HasUsage(resolvedDepthUsage, rhi::TextureUsage::Present)) {
                return Result<void>::Failure(
                        NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget",
                                            "explicit depthUsage must include DepthStencilAttachment only", 12));
            }
            if (desc.sampleCount > 1u &&
                (rhi::HasUsage(resolvedDepthUsage, rhi::TextureUsage::Sampled) ||
                 rhi::HasUsage(resolvedDepthUsage, rhi::TextureUsage::Storage) ||
                 rhi::HasUsage(resolvedDepthUsage, rhi::TextureUsage::CopyDst))) {
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget",
                                                                 "multisampled depth target forbids sampled/storage/copy-dst",
                                                                 12));
            }
        }
        if ((rhi::HasUsage(resolvedDepthUsage, rhi::TextureUsage::Sampled) && !depthCaps.sampled) ||
            (rhi::HasUsage(resolvedDepthUsage, rhi::TextureUsage::CopySrc) && !depthCaps.copySrc) ||
            (rhi::HasUsage(resolvedDepthUsage, rhi::TextureUsage::CopyDst) && !depthCaps.copyDst) ||
            (rhi::HasUsage(resolvedDepthUsage, rhi::TextureUsage::Storage) &&
             (!depthCaps.storage || !rhi::HasFeature(device.GetFeatures(), rhi::Feature::StorageTexture)))) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "Render.RenderTarget",
                                                             "requested depthUsage unsupported for depth format", 13));
        }
    }

    rhi::u64 estimatedBytes = 0u;
    if (!TryEstimateRenderTargetBytes(desc, estimatedBytes)) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::SizeOverflow, "Render.RenderTarget", "render target byte size overflow", 27));
    }

    outColorUsage = resolvedColorUsage;
    outDepthUsage = resolvedDepthUsage;
    return Result<void>::Success();
}

} // namespace

const char* OutputTargetRouteName(OutputTargetRoute route) noexcept {
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
    (void)route;
    return "";
#else
    switch (route) {
        case OutputTargetRoute::SuspendedZeroArea: return "SuspendedZeroArea";
        case OutputTargetRoute::DirectDefaultFramebuffer: return "DirectDefaultFramebuffer";
        case OutputTargetRoute::ManagedOffscreenTarget: return "ManagedOffscreenTarget";
    }
    return "Unknown";
#endif
}

const char* PrimaryDirectOutputBlockerName(DirectOutputBlocker blockers) noexcept {
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
    return blockers == DirectOutputBlocker::None ? "None" : "";
#else
    if (blockers == DirectOutputBlocker::None) {
        return "None";
    }
    if (HasDirectOutputBlocker(blockers, DirectOutputBlocker::ZeroExtent)) {
        return "ZeroExtent";
    }
    if (HasDirectOutputBlocker(blockers, DirectOutputBlocker::DirectOutputDisabled)) {
        return "DirectOutputDisabled";
    }
    if (HasDirectOutputBlocker(blockers, DirectOutputBlocker::SurfaceUnavailable)) {
        return "SurfaceUnavailable";
    }
    if (HasDirectOutputBlocker(blockers, DirectOutputBlocker::HostBlitActive)) {
        return "HostBlitActive";
    }
    if (HasDirectOutputBlocker(blockers, DirectOutputBlocker::RequiresRollbackIsolation)) {
        return "RequiresRollbackIsolation";
    }
    if (HasDirectOutputBlocker(blockers, DirectOutputBlocker::RequiresReadback)) {
        return "RequiresReadback";
    }
    if (HasDirectOutputBlocker(blockers, DirectOutputBlocker::RequiresPostProcess)) {
        return "RequiresPostProcess";
    }
    if (HasDirectOutputBlocker(blockers, DirectOutputBlocker::RequiresIntermediateSample)) {
        return "RequiresIntermediateSample";
    }
    if (HasDirectOutputBlocker(blockers, DirectOutputBlocker::RequiresResolutionScaling)) {
        return "RequiresResolutionScaling";
    }
    if (HasDirectOutputBlocker(blockers, DirectOutputBlocker::RequiresColorConversion)) {
        return "RequiresColorConversion";
    }
    if (HasDirectOutputBlocker(blockers, DirectOutputBlocker::SampleCountMismatch)) {
        return "SampleCountMismatch";
    }
    return "Unknown";
#endif
}

OutputTargetDecision SelectOutputTargetRoute(const OutputTargetRequest& request) noexcept {
    OutputTargetDecision decision{};
    if (request.surfaceExtent.width == 0u || request.surfaceExtent.height == 0u) {
        decision.route = OutputTargetRoute::SuspendedZeroArea;
        decision.blockers = DirectOutputBlocker::ZeroExtent;
        decision.singlePresenterConfirmed = true;
        return decision;
    }

    DirectOutputBlocker blockers = DirectOutputBlocker::None;
    if (!request.allowDirectDefaultFramebuffer) {
        blockers = blockers | DirectOutputBlocker::DirectOutputDisabled;
    }
    if (!request.surfaceAvailable) {
        blockers = blockers | DirectOutputBlocker::SurfaceUnavailable;
    }
    if (request.hostBlitActive) {
        blockers = blockers | DirectOutputBlocker::HostBlitActive;
    }
    if (request.hasPostProcess) {
        blockers = blockers | DirectOutputBlocker::RequiresPostProcess;
    }
    if (request.requiresIntermediateSample) {
        blockers = blockers | DirectOutputBlocker::RequiresIntermediateSample;
    }
    if ((request.renderExtent.width != 0u || request.renderExtent.height != 0u) &&
        (request.renderExtent.width != request.surfaceExtent.width ||
         request.renderExtent.height != request.surfaceExtent.height)) {
        blockers = blockers | DirectOutputBlocker::RequiresResolutionScaling;
    }
    if (request.requiresColorConversion) {
        blockers = blockers | DirectOutputBlocker::RequiresColorConversion;
    }
    if (request.hasReadback) {
        blockers = blockers | DirectOutputBlocker::RequiresReadback;
    }
    if (request.requiresRollbackIsolation) {
        blockers = blockers | DirectOutputBlocker::RequiresRollbackIsolation;
    }
    const rhi::u32 targetSamples = request.targetSampleCount == 0u ? 1u : request.targetSampleCount;
    const rhi::u32 surfaceSamples = request.surfaceSampleCount == 0u ? 1u : request.surfaceSampleCount;
    if (targetSamples != surfaceSamples) {
        blockers = blockers | DirectOutputBlocker::SampleCountMismatch;
    }

    decision.blockers = blockers;
    decision.route = (blockers == DirectOutputBlocker::None) ? OutputTargetRoute::DirectDefaultFramebuffer
                                                             : OutputTargetRoute::ManagedOffscreenTarget;
    decision.singlePresenterConfirmed = !(decision.route == OutputTargetRoute::DirectDefaultFramebuffer &&
                                          request.hostBlitActive);
    return decision;
}

RenderTarget::RenderTarget(RenderTarget&& other) noexcept
    : m_color(other.m_color), m_depth(other.m_depth), m_colorView(other.m_colorView),
      m_depthView(other.m_depthView), m_stencilView(other.m_stencilView), m_extent(other.m_extent),
      m_colorFormat(other.m_colorFormat), m_depthFormat(other.m_depthFormat),
      m_colorUsage(other.m_colorUsage), m_depthUsage(other.m_depthUsage), m_sampleCount(other.m_sampleCount),
      m_generation(other.m_generation), m_hasDepth(other.m_hasDepth) {
    other.ResetFields();
}

RenderTarget& RenderTarget::operator=(RenderTarget&& other) noexcept {
    if (this != &other) {
        m_color = other.m_color;
        m_depth = other.m_depth;
        m_colorView = other.m_colorView;
        m_depthView = other.m_depthView;
        m_stencilView = other.m_stencilView;
        m_extent = other.m_extent;
        m_colorFormat = other.m_colorFormat;
        m_depthFormat = other.m_depthFormat;
        m_colorUsage = other.m_colorUsage;
        m_depthUsage = other.m_depthUsage;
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
    m_stencilView = rhi::TextureViewHandle();
    m_extent = rhi::Extent2D{0, 0};
    m_colorFormat = rhi::Format::Undefined;
    m_depthFormat = rhi::Format::Undefined;
    m_colorUsage = rhi::TextureUsage::None;
    m_depthUsage = rhi::TextureUsage::None;
    m_sampleCount = 1;
    m_generation = 0;
    m_hasDepth = false;
}

rhi::u64 RenderTarget::EstimatedBytes() const noexcept {
    if (!IsValid()) {
        return 0u;
    }
    const rhi::u64 colorBytes = EstimateAttachmentBytes(m_extent, m_colorFormat, m_sampleCount);
    if (!m_hasDepth) {
        return colorBytes;
    }
    const rhi::u64 depthBytes = EstimateAttachmentBytes(m_extent, m_depthFormat, m_sampleCount);
    rhi::u64 sum = 0u;
    return AddU64(colorBytes, depthBytes, sum) ? sum : UINT64_MAX;
}

Result<void> RenderTarget::Create(rhi::IDevice& device, const RenderTargetDesc& desc) noexcept {
    if (RenderTargetHasAnyHandle(*this)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "Render.RenderTarget",
                                                         "render target already owns handles", 1));
    }
    rhi::TextureUsage resolvedColorUsage = rhi::TextureUsage::None;
    rhi::TextureUsage resolvedDepthUsage = rhi::TextureUsage::None;
    const Result<void> validated = ValidateRenderTargetDesc(device, desc, resolvedColorUsage, resolvedDepthUsage);
    if (validated.IsErr()) {
        return validated;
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
    colorDesc.usage = resolvedColorUsage;
    const Result<rhi::TextureHandle> color = device.CreateTexture(colorDesc);
    if (color.IsErr()) {
        return Result<void>::Failure(color.GetError());
    }
    if (!color.Value().IsValid()) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidHandle, "Render.RenderTarget",
                                                         "device returned invalid color texture handle", 28));
    }
    rhi::TextureViewDesc viewDesc;
    viewDesc.label = StringView("RenderTargetColorView");
    const Result<rhi::TextureViewHandle> colorView = device.CreateTextureView(color.Value(), viewDesc);
    if (colorView.IsErr() || !colorView.Value().IsValid()) {
        (void)device.DestroyTexture(color.Value());
        return colorView.IsErr()
                       ? Result<void>::Failure(colorView.GetError())
                       : Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidHandle, "Render.RenderTarget",
                                                                   "device returned invalid color view handle", 29));
    }
    rhi::TextureHandle depth;
    rhi::TextureViewHandle depthView;
    rhi::TextureViewHandle stencilView;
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
        depthDesc.usage = resolvedDepthUsage;
        const Result<rhi::TextureHandle> depthTexture = device.CreateTexture(depthDesc);
        if (depthTexture.IsErr() || !depthTexture.Value().IsValid()) {
            (void)device.DestroyTextureView(colorView.Value());
            (void)device.DestroyTexture(color.Value());
            return depthTexture.IsErr()
                           ? Result<void>::Failure(depthTexture.GetError())
                           : Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidHandle, "Render.RenderTarget",
                                                                       "device returned invalid depth texture handle",
                                                                       30));
        }
        depth = depthTexture.Value();
        rhi::TextureViewDesc depthViewDesc;
        depthViewDesc.label = StringView("RenderTargetDepthView");
        depthViewDesc.range.aspect = desc.depthViewAspect;
        const Result<rhi::TextureViewHandle> createdDepthView = device.CreateTextureView(depth, depthViewDesc);
        if (createdDepthView.IsErr() || !createdDepthView.Value().IsValid()) {
            (void)device.DestroyTexture(depth);
            (void)device.DestroyTextureView(colorView.Value());
            (void)device.DestroyTexture(color.Value());
            return createdDepthView.IsErr()
                           ? Result<void>::Failure(createdDepthView.GetError())
                           : Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidHandle, "Render.RenderTarget",
                                                                       "device returned invalid depth view handle", 31));
        }
        depthView = createdDepthView.Value();
        if (desc.hasStencilView) {
            rhi::TextureViewDesc stencilViewDesc;
            stencilViewDesc.label = StringView("RenderTargetStencilView");
            stencilViewDesc.range.aspect = rhi::TextureAspect::Stencil;
            const Result<rhi::TextureViewHandle> createdStencilView = device.CreateTextureView(depth, stencilViewDesc);
            if (createdStencilView.IsErr() || !createdStencilView.Value().IsValid()) {
                (void)device.DestroyTextureView(depthView);
                (void)device.DestroyTexture(depth);
                (void)device.DestroyTextureView(colorView.Value());
                (void)device.DestroyTexture(color.Value());
                return createdStencilView.IsErr()
                               ? Result<void>::Failure(createdStencilView.GetError())
                               : Result<void>::Failure(NOVA_RHI_MAKE_ERROR(
                                         ErrorCode::InvalidHandle, "Render.RenderTarget",
                                         "device returned invalid stencil view handle", 32));
            }
            stencilView = createdStencilView.Value();
        }
    }
    m_color = color.Value();
    m_depth = depth;
    m_colorView = colorView.Value();
    m_depthView = depthView;
    m_stencilView = stencilView;
    m_extent = desc.extent;
    m_colorFormat = desc.colorFormat;
    m_depthFormat = desc.hasDepth ? desc.depthFormat : rhi::Format::Undefined;
    m_colorUsage = resolvedColorUsage;
    m_depthUsage = resolvedDepthUsage;
    m_sampleCount = desc.sampleCount;
    m_hasDepth = desc.hasDepth;
    ++m_generation;
    return Result<void>::Success();
}

Result<void> RenderTarget::Destroy(rhi::IDevice& device) noexcept {
    if (!RenderTargetHasAnyHandle(*this)) {
        ResetFields();
        return Result<void>::Success();
    }
    const rhi::u32 ownerEpoch = RenderTargetOwnerEpoch(*this);
    if (ownerEpoch != 0u && device.GetEpoch() != ownerEpoch) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::CrossContext, "Render.RenderTarget",
                                                         "render target belongs to a different device epoch", 1));
    }
    if (device.IsLost()) {
        const ErrorCode lostCode = device.LostReason() != ErrorCode::Ok ? device.LostReason() : ErrorCode::DeviceLost;
        ResetFields();
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(lostCode, "Render.RenderTarget", "device is lost", 2));
    }
    Error firstError;
    bool failed = false;
    auto recordError = [&](const Error& error) {
        if (!failed) {
            failed = true;
            firstError = error;
        }
    };
    auto destroyView = [&](rhi::TextureViewHandle& handle) {
        if (!handle.IsValid()) {
            return;
        }
        const Result<void> result = device.DestroyTextureView(handle);
        if (result.IsOk()) {
            handle = rhi::TextureViewHandle();
        } else {
            recordError(result.GetError());
            if (result.Code() == ErrorCode::InvalidHandle) {
                handle = rhi::TextureViewHandle();
            }
        }
    };
    auto destroyTexture = [&](rhi::TextureHandle& handle) {
        if (!handle.IsValid()) {
            return;
        }
        const Result<void> result = device.DestroyTexture(handle);
        if (result.IsOk()) {
            handle = rhi::TextureHandle();
        } else {
            recordError(result.GetError());
            if (result.Code() == ErrorCode::InvalidHandle) {
                handle = rhi::TextureHandle();
            }
        }
    };
    destroyView(m_colorView);
    destroyView(m_depthView);
    destroyView(m_stencilView);
    destroyTexture(m_color);
    destroyTexture(m_depth);
    if (!RenderTargetHasAnyHandle(*this)) {
        ResetFields();
    } else {
        m_hasDepth = m_depth.IsValid() && m_depthView.IsValid();
    }
    if (failed) {
        return Result<void>::Failure(firstError);
    }
    return Result<void>::Success();
}

Result<void> WindowRenderTargets::Resize(rhi::IDevice& device, rhi::Extent2D extent, rhi::Format colorFormat,
                                         rhi::Format depthFormat) noexcept {
    if (RenderTargetHasAnyHandle(m_current)) {
        const rhi::u32 ownerEpoch = RenderTargetOwnerEpoch(m_current);
        if (ownerEpoch != 0u && device.GetEpoch() != ownerEpoch) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::CrossContext, "Render.WindowTargets",
                                                             "window render target belongs to a different device epoch",
                                                             1));
        }
    }
    if (extent.width == 0u || extent.height == 0u) {
        if (RenderTargetHasAnyHandle(m_current)) {
            const Result<void> released = m_current.Destroy(device);
            if (released.IsErr()) {
                if (!RenderTargetHasAnyHandle(m_current)) {
                    m_extent = rhi::Extent2D{0, 0};
                }
                return released;
            }
        }
        m_extent = rhi::Extent2D{0, 0};
        ++m_generation;
        ++m_resizeCount;
        return Result<void>::Success();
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
    if (RenderTargetHasAnyHandle(m_current)) {
        const Result<void> destroyed = m_current.Destroy(device);
        if (destroyed.IsErr()) {
            (void)next.Destroy(device);
            if (!RenderTargetHasAnyHandle(m_current)) {
                m_extent = rhi::Extent2D{0, 0};
            }
            return destroyed;
        }
    }
    m_current = std::move(next);
    m_extent = extent;
    ++m_generation;
    ++m_resizeCount;
    return Result<void>::Success();
}

Result<void> WindowRenderTargets::Release(rhi::IDevice& device) noexcept {
    if (RenderTargetHasAnyHandle(m_current)) {
        const rhi::u32 ownerEpoch = RenderTargetOwnerEpoch(m_current);
        if (ownerEpoch != 0u && device.GetEpoch() != ownerEpoch) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::CrossContext, "Render.WindowTargets",
                                                             "window render target belongs to a different device epoch",
                                                             2));
        }
        const Result<void> released = m_current.Destroy(device);
        if (released.IsErr()) {
            if (!RenderTargetHasAnyHandle(m_current)) {
                m_extent = rhi::Extent2D{0, 0};
            }
            return released;
        }
    }
    m_extent = rhi::Extent2D{0, 0};
    ++m_generation;
    return Result<void>::Success();
}

// ---- TransientRenderTargetPool --------------------------------------------

Result<void> TransientRenderTargetPool::Initialize(AllocatorContext allocator, rhi::u32 maxEntries,
                                                   rhi::u64 maxResidentBytes) noexcept {
    if (!allocator.IsValid() || maxEntries == 0u || maxResidentBytes == 0u) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.TransientPool",
                                                         "invalid transient render target pool parameters", 0));
    }
    if (m_initialized) {
        for (size_t i = 0; i < m_entries.Size(); ++i) {
            const PoolEntry* entry = m_entries.TryGet(i);
            if (entry != nullptr && (entry->inUse || RenderTargetHasAnyHandle(entry->target))) {
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(
                        ErrorCode::InvalidState, "Render.TransientPool",
                        "transient pool still owns live targets; call Reset before re-initializing", 2));
            }
        }
    }
    Array<PoolEntry> nextEntries(allocator);
    if (!nextEntries.Reserve(maxEntries)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "Render.TransientPool",
                                                         "pool entry allocation failed", 1));
    }
    m_allocator = allocator;
    m_entries = std::move(nextEntries);
    m_maxEntries = maxEntries;
    m_maxResidentBytes = maxResidentBytes;
    m_activeCount = 0u;
    m_residentBytes = 0u;
    m_activeBytes = 0u;
    m_peakConcurrentBytes = 0u;
    m_acquireHits = 0u;
    m_acquireMisses = 0u;
    m_initialized = true;
    return Result<void>::Success();
}

Result<rhi::u32> TransientRenderTargetPool::Acquire(rhi::IDevice& device, const RenderTargetDesc& desc) noexcept {
    if (!m_initialized) {
        return Result<rhi::u32>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "Render.TransientPool",
                                                             "transient pool not initialized", 0));
    }
    rhi::TextureUsage unusedColorUsage = rhi::TextureUsage::None;
    rhi::TextureUsage unusedDepthUsage = rhi::TextureUsage::None;
    const Result<void> validated = ValidateRenderTargetDesc(device, desc, unusedColorUsage, unusedDepthUsage);
    if (validated.IsErr()) {
        return Result<rhi::u32>::Failure(validated.GetError());
    }
    const rhi::u32 epoch = device.GetEpoch();

    // Reuse an idle entry with exact descriptor match ONLY if same device epoch AND GPU fence completed.
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        PoolEntry* entry = m_entries.TryGet(i);
        if (entry->inUse || !entry->target.IsValid()) {
            continue;
        }
        if (entry->deviceEpoch != epoch || entry->desc != desc) {
            continue;
        }
        if (entry->hasRetireToken && !device.IsComplete(entry->retireToken)) {
            continue;
        }
        entry->inUse = true;
        entry->hasRetireToken = false;
        entry->retireToken = rhi::SubmissionToken{};
        ++m_activeCount;
        rhi::u64 nextActive = 0u;
        m_activeBytes = AddU64(m_activeBytes, entry->estimatedBytes, nextActive) ? nextActive : UINT64_MAX;
        if (m_activeBytes > m_peakConcurrentBytes) {
            m_peakConcurrentBytes = m_activeBytes;
        }
        ++m_acquireHits;
        return Result<rhi::u32>::Success(static_cast<rhi::u32>(i));
    }

    rhi::u64 neededBytes = 0u;
    if (!TryEstimateRenderTargetBytes(desc, neededBytes)) {
        return Result<rhi::u32>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::SizeOverflow, "Render.TransientPool",
                                                             "transient target size overflow", 1));
    }
    if (neededBytes > m_maxResidentBytes) {
        return Result<rhi::u32>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "Render.TransientPool",
                                                             "transient target exceeds pool residency budget", 2));
    }

    size_t validCount = 0u;
    size_t reclaimableSlots = 0u;
    rhi::u64 reclaimableBytes = 0u;
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        const PoolEntry* entry = m_entries.TryGet(i);
        if (RenderTargetHasAnyHandle(entry->target)) {
            ++validCount;
            if (!entry->inUse) {
                const bool crossEpoch = entry->deviceEpoch != epoch;
                const bool fenceDone = !entry->hasRetireToken || device.IsComplete(entry->retireToken);
                if (crossEpoch || fenceDone) {
                    ++reclaimableSlots;
                    rhi::u64 nextReclaim = 0u;
                    reclaimableBytes = AddU64(reclaimableBytes, entry->estimatedBytes, nextReclaim) ? nextReclaim : UINT64_MAX;
                }
            }
        }
    }

    const rhi::u64 targetResidency = m_maxResidentBytes - neededBytes;
    const size_t minValidAfterReclaim = validCount >= reclaimableSlots ? (validCount - reclaimableSlots) : 0u;
    const rhi::u64 minResidentAfterReclaim =
            m_residentBytes >= reclaimableBytes ? (m_residentBytes - reclaimableBytes) : 0u;
    if (minValidAfterReclaim >= m_maxEntries) {
        return Result<rhi::u32>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "Render.TransientPool",
                                                             "transient target pool entry capacity exhausted", 3));
    }
    if (minResidentAfterReclaim > targetResidency) {
        return Result<rhi::u32>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "Render.TransientPool",
                                                             "transient target pool residency budget exhausted", 4));
    }

    if (validCount >= m_maxEntries || m_residentBytes > targetResidency) {
        const Result<void> reclaimed = ReclaimCompleted(device, targetResidency);
        if (reclaimed.IsErr()) {
            return Result<rhi::u32>::Failure(reclaimed.GetError());
        }
    }

    // Find an empty/destroyed slot or append if under m_maxEntries.
    size_t targetSlot = m_entries.Size();
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        const PoolEntry* entry = m_entries.TryGet(i);
        if (!entry->inUse && !RenderTargetHasAnyHandle(entry->target)) {
            targetSlot = i;
            break;
        }
    }
    if (targetSlot == m_entries.Size() && m_entries.Size() >= m_maxEntries) {
        return Result<rhi::u32>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "Render.TransientPool",
                                                             "transient target pool entry capacity exhausted", 3));
    }
    if (m_residentBytes > targetResidency) {
        return Result<rhi::u32>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "Render.TransientPool",
                                                             "transient target pool residency budget exhausted", 4));
    }
    if (targetSlot == m_entries.Size() && !m_entries.Reserve(m_entries.Size() + 1u)) {
        return Result<rhi::u32>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "Render.TransientPool",
                                                             "pool entry reserve failed", 5));
    }

    PoolEntry fresh{};
    const Result<void> created = fresh.target.Create(device, desc);
    if (created.IsErr()) {
        return Result<rhi::u32>::Failure(created.GetError());
    }
    fresh.desc = desc;
    fresh.deviceEpoch = epoch;
    fresh.estimatedBytes = fresh.target.EstimatedBytes();
    fresh.inUse = true;
    fresh.hasRetireToken = false;

    if (targetSlot == m_entries.Size()) {
        if (!m_entries.TryPushBack(std::move(fresh))) {
            (void)fresh.target.Destroy(device);
            return Result<rhi::u32>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "Render.TransientPool",
                                                                 "pool entry push failed", 6));
        }
    } else {
        *m_entries.TryGet(targetSlot) = std::move(fresh);
    }

    const rhi::u64 addedBytes = m_entries.TryGet(targetSlot)->estimatedBytes;
    ++m_activeCount;
    rhi::u64 nextResident = 0u;
    rhi::u64 nextActive = 0u;
    m_residentBytes = AddU64(m_residentBytes, addedBytes, nextResident) ? nextResident : UINT64_MAX;
    m_activeBytes = AddU64(m_activeBytes, addedBytes, nextActive) ? nextActive : UINT64_MAX;
    if (m_activeBytes > m_peakConcurrentBytes) {
        m_peakConcurrentBytes = m_activeBytes;
    }
    ++m_acquireMisses;
    return Result<rhi::u32>::Success(static_cast<rhi::u32>(targetSlot));
}

Result<void> TransientRenderTargetPool::Release(rhi::u32 entryIndex, rhi::SubmissionToken retireToken) noexcept {
    if (!m_initialized || entryIndex >= m_entries.Size()) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.TransientPool",
                                                         "invalid transient pool entry index", entryIndex));
    }
    PoolEntry* entry = m_entries.TryGet(entryIndex);
    if (!entry->inUse) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "Render.TransientPool",
                                                         "transient pool entry is not currently acquired", entryIndex));
    }
    if ((retireToken.value != 0u) != (retireToken.epoch != 0u)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.TransientPool",
                                                         "retire token is malformed", entryIndex));
    }
    if (retireToken.IsValid() && retireToken.epoch != entry->deviceEpoch) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.TransientPool",
                                                         "retire token epoch mismatches transient pool entry",
                                                         entryIndex));
    }
    entry->inUse = false;
    entry->retireToken = retireToken;
    entry->hasRetireToken = retireToken.IsValid();
    if (m_activeCount > 0u) {
        --m_activeCount;
    }
    m_activeBytes = m_activeBytes >= entry->estimatedBytes ? (m_activeBytes - entry->estimatedBytes) : 0u;
    return Result<void>::Success();
}

Result<void> TransientRenderTargetPool::ReclaimCompleted(rhi::IDevice& device,
                                                         rhi::u64 targetMaxResidentBytes) noexcept {
    if (!m_initialized) {
        return Result<void>::Success();
    }
    const rhi::u32 epoch = device.GetEpoch();
    const bool deviceLost = device.IsLost();
    size_t validCount = 0u;
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        if (RenderTargetHasAnyHandle(m_entries.TryGet(i)->target)) {
            ++validCount;
        }
    }
    Error firstError{};
    bool failed = false;
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        PoolEntry* entry = m_entries.TryGet(i);
        if (entry->inUse || !RenderTargetHasAnyHandle(entry->target)) {
            continue;
        }
        const bool crossEpoch = entry->deviceEpoch != epoch;
        const bool fenceDone = !entry->hasRetireToken || deviceLost || device.IsComplete(entry->retireToken);
        if (!crossEpoch && !fenceDone) {
            continue;
        }
        if (!crossEpoch && !deviceLost && targetMaxResidentBytes > 0u &&
            m_residentBytes <= targetMaxResidentBytes && validCount < m_maxEntries) {
            continue;
        }
        if (!crossEpoch && !deviceLost) {
            const Result<void> destroyed = entry->target.Destroy(device);
            if (destroyed.IsErr() && !failed) {
                failed = true;
                firstError = destroyed.GetError();
            }
            if (RenderTargetHasAnyHandle(entry->target)) {
                continue;
            }
        } else {
            // Cross-epoch or lost-device handles cannot be destroyed on the active device.
            entry->target = RenderTarget{};
        }
        if (validCount > 0u) {
            --validCount;
        }
        m_residentBytes = m_residentBytes >= entry->estimatedBytes ? (m_residentBytes - entry->estimatedBytes) : 0u;
        entry->estimatedBytes = 0u;
        entry->hasRetireToken = false;
        entry->retireToken = rhi::SubmissionToken{};
        entry->deviceEpoch = 0u;
    }
    if (failed) {
        return Result<void>::Failure(firstError);
    }
    return Result<void>::Success();
}

Result<void> TransientRenderTargetPool::Reset(rhi::IDevice& device) noexcept {
    if (!m_initialized) {
        return Result<void>::Success();
    }
    const rhi::u32 epoch = device.GetEpoch();
    const bool deviceLost = device.IsLost();
    Error firstError{};
    bool failed = false;
    bool anySurvivingHandles = false;
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        PoolEntry* entry = m_entries.TryGet(i);
        if (RenderTargetHasAnyHandle(entry->target)) {
            if (entry->deviceEpoch == epoch && !deviceLost) {
                const Result<void> destroyed = entry->target.Destroy(device);
                if (destroyed.IsErr() && !failed) {
                    failed = true;
                    firstError = destroyed.GetError();
                }
                if (RenderTargetHasAnyHandle(entry->target)) {
                    anySurvivingHandles = true;
                    continue;
                }
            } else {
                entry->target = RenderTarget{};
            }
        }
        entry->inUse = false;
        entry->hasRetireToken = false;
        entry->retireToken = rhi::SubmissionToken{};
        entry->estimatedBytes = 0u;
        entry->deviceEpoch = 0u;
    }
    if (!anySurvivingHandles) {
        m_entries.Clear();
        m_activeCount = 0u;
        m_residentBytes = 0u;
        m_activeBytes = 0u;
    } else {
        m_activeCount = 0u;
        m_residentBytes = 0u;
        m_activeBytes = 0u;
        for (size_t i = 0; i < m_entries.Size(); ++i) {
            const PoolEntry* entry = m_entries.TryGet(i);
            if (!RenderTargetHasAnyHandle(entry->target)) {
                continue;
            }
            rhi::u64 nextResident = 0u;
            m_residentBytes = AddU64(m_residentBytes, entry->estimatedBytes, nextResident) ? nextResident : UINT64_MAX;
            if (entry->inUse) {
                ++m_activeCount;
                rhi::u64 nextActive = 0u;
                m_activeBytes = AddU64(m_activeBytes, entry->estimatedBytes, nextActive) ? nextActive : UINT64_MAX;
            }
        }
    }
    if (failed) {
        return Result<void>::Failure(firstError);
    }
    return Result<void>::Success();
}

const RenderTarget* TransientRenderTargetPool::TryGet(rhi::u32 entryIndex) const noexcept {
    const PoolEntry* entry = m_entries.TryGet(entryIndex);
    return (entry != nullptr && entry->target.IsValid()) ? &entry->target : nullptr;
}

RenderTarget* TransientRenderTargetPool::TryGet(rhi::u32 entryIndex) noexcept {
    PoolEntry* entry = m_entries.TryGet(entryIndex);
    return (entry != nullptr && entry->target.IsValid()) ? &entry->target : nullptr;
}

} // namespace nova::render
