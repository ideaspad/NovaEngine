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

[[nodiscard]] rhi::u64 EstimateAttachmentBytes(rhi::Extent2D extent, rhi::Format format, rhi::u32 sampleCount) noexcept {
    if (extent.width == 0u || extent.height == 0u || format == rhi::Format::Undefined) {
        return 0u;
    }
    const rhi::FormatInfo info = rhi::GetFormatInfo(format);
    if (!info.known || info.bytesPerBlock == 0u || info.blockWidth == 0u || info.blockHeight == 0u) {
        return 0u;
    }
    const rhi::u64 blocksX = (static_cast<rhi::u64>(extent.width) + info.blockWidth - 1u) / info.blockWidth;
    const rhi::u64 blocksY = (static_cast<rhi::u64>(extent.height) + info.blockHeight - 1u) / info.blockHeight;
    rhi::u64 blocks = 0u;
    rhi::u64 singleSample = 0u;
    rhi::u64 total = 0u;
    const rhi::u64 samples = sampleCount == 0u ? 1u : static_cast<rhi::u64>(sampleCount);
    if (!MulU64(blocksX, blocksY, blocks) || !MulU64(blocks, info.bytesPerBlock, singleSample) ||
        !MulU64(singleSample, samples, total)) {
        return UINT64_MAX;
    }
    return total;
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
    if (IsValid()) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "Render.RenderTarget", "render target already owns handles", 1));
    }
    if (desc.extent.width == 0 || desc.extent.height == 0) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget", "render target extent is zero", 2));
    }
    if (desc.sampleCount != 1 && desc.sampleCount != 2 && desc.sampleCount != 4 && desc.sampleCount != 8) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "Render.RenderTarget", "unsupported sample count", 3));
    }
    if (desc.hasDepth && desc.depthFormat == rhi::Format::Undefined) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget", "depth target has undefined format", 4));
    }
    const rhi::u8 sampleBit = desc.sampleCount == 1u ? 0x01u
                                                     : (desc.sampleCount == 2u ? 0x02u
                                                                               : (desc.sampleCount == 4u ? 0x04u : 0x08u));
    const rhi::FormatCapabilities colorCaps = device.GetFormatCapabilities(desc.colorFormat);
    if (colorCaps.status != rhi::CapabilityStatus::Supported || !colorCaps.renderAttachment) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "Render.RenderTarget", "color format is not supported as render attachment", 5));
    }
    if ((colorCaps.msaaSampleMask & sampleBit) == 0u) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "Render.RenderTarget", "color format does not support requested MSAA sample count", 6));
    }
    rhi::TextureUsage resolvedColorUsage = desc.colorUsage;
    if (resolvedColorUsage == rhi::TextureUsage::None) {
        resolvedColorUsage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
        if (desc.sampleCount == 1u) {
            resolvedColorUsage = resolvedColorUsage | rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        }
    } else if (!rhi::HasUsage(resolvedColorUsage, rhi::TextureUsage::ColorAttachment)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget", "explicit colorUsage must include ColorAttachment", 7));
    }
    if ((rhi::HasUsage(resolvedColorUsage, rhi::TextureUsage::Sampled) && !colorCaps.sampled) ||
        (rhi::HasUsage(resolvedColorUsage, rhi::TextureUsage::CopySrc) && !colorCaps.copySrc) ||
        (rhi::HasUsage(resolvedColorUsage, rhi::TextureUsage::CopyDst) && !colorCaps.copyDst) ||
        (rhi::HasUsage(resolvedColorUsage, rhi::TextureUsage::Storage) && !colorCaps.storage)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "Render.RenderTarget", "requested colorUsage unsupported for color format", 8));
    }

    rhi::TextureUsage resolvedDepthUsage = rhi::TextureUsage::None;
    if (desc.hasDepth) {
        const rhi::FormatCapabilities depthCaps = device.GetFormatCapabilities(desc.depthFormat);
        if (depthCaps.status != rhi::CapabilityStatus::Supported || !depthCaps.renderAttachment) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "Render.RenderTarget", "depth format is not supported as depth-stencil attachment", 9));
        }
        if ((depthCaps.msaaSampleMask & sampleBit) == 0u) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "Render.RenderTarget", "depth format does not support requested MSAA sample count", 10));
        }
        if (desc.hasStencilView && !rhi::IsStencilFormat(desc.depthFormat)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget", "hasStencilView requires a stencil-capable depth format", 11));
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
        } else if (!rhi::HasUsage(resolvedDepthUsage, rhi::TextureUsage::DepthStencilAttachment)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.RenderTarget", "explicit depthUsage must include DepthStencilAttachment", 12));
        }
        if ((rhi::HasUsage(resolvedDepthUsage, rhi::TextureUsage::Sampled) && !depthCaps.sampled) ||
            (rhi::HasUsage(resolvedDepthUsage, rhi::TextureUsage::CopySrc) && !depthCaps.copySrc) ||
            (rhi::HasUsage(resolvedDepthUsage, rhi::TextureUsage::CopyDst) && !depthCaps.copyDst)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "Render.RenderTarget", "requested depthUsage unsupported for depth format", 13));
        }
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
    rhi::TextureViewDesc viewDesc;
    viewDesc.label = StringView("RenderTargetColorView");
    const Result<rhi::TextureViewHandle> colorView = device.CreateTextureView(color.Value(), viewDesc);
    if (colorView.IsErr()) {
        (void)device.DestroyTexture(color.Value());
        return Result<void>::Failure(colorView.GetError());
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
        if (depthTexture.IsErr()) {
            (void)device.DestroyTextureView(colorView.Value());
            (void)device.DestroyTexture(color.Value());
            return Result<void>::Failure(depthTexture.GetError());
        }
        depth = depthTexture.Value();
        rhi::TextureViewDesc depthViewDesc;
        depthViewDesc.label = StringView("RenderTargetDepthView");
        depthViewDesc.range.aspect = desc.depthViewAspect;
        const Result<rhi::TextureViewHandle> createdDepthView = device.CreateTextureView(depth, depthViewDesc);
        if (createdDepthView.IsErr()) {
            (void)device.DestroyTexture(depth);
            (void)device.DestroyTextureView(colorView.Value());
            (void)device.DestroyTexture(color.Value());
            return Result<void>::Failure(createdDepthView.GetError());
        }
        depthView = createdDepthView.Value();
        if (desc.hasStencilView) {
            rhi::TextureViewDesc stencilViewDesc;
            stencilViewDesc.label = StringView("RenderTargetStencilView");
            stencilViewDesc.range.aspect = rhi::TextureAspect::Stencil;
            const Result<rhi::TextureViewHandle> createdStencilView = device.CreateTextureView(depth, stencilViewDesc);
            if (createdStencilView.IsErr()) {
                (void)device.DestroyTextureView(depthView);
                (void)device.DestroyTexture(depth);
                (void)device.DestroyTextureView(colorView.Value());
                (void)device.DestroyTexture(color.Value());
                return Result<void>::Failure(createdStencilView.GetError());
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
    if (m_stencilView.IsValid()) {
        const Result<void> result = device.DestroyTextureView(m_stencilView);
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

// ---- TransientRenderTargetPool --------------------------------------------

Result<void> TransientRenderTargetPool::Initialize(AllocatorContext allocator, rhi::u32 maxEntries,
                                                   rhi::u64 maxResidentBytes) noexcept {
    if (!allocator.IsValid() || maxEntries == 0u || maxResidentBytes == 0u) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.TransientPool", "invalid transient render target pool parameters", 0));
    }
    m_allocator = allocator;
    m_entries = Array<PoolEntry>(allocator);
    if (!m_entries.Reserve(maxEntries)) {
        m_entries.Reset();
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "Render.TransientPool", "pool entry allocation failed", 1));
    }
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
        return Result<rhi::u32>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "Render.TransientPool", "transient pool not initialized", 0));
    }
    if (device.IsLost()) {
        return Result<rhi::u32>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::DeviceLost, "Render.TransientPool", "device is lost", 0));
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

    // Reclaim completed idle entries if we are at entry cap or would exceed residency budget.
    const rhi::u64 colorEst = EstimateAttachmentBytes(desc.extent, desc.colorFormat, desc.sampleCount);
    const rhi::u64 depthEst = desc.hasDepth ? EstimateAttachmentBytes(desc.extent, desc.depthFormat, desc.sampleCount) : 0u;
    rhi::u64 neededBytes = 0u;
    if (!AddU64(colorEst, depthEst, neededBytes)) {
        return Result<rhi::u32>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::SizeOverflow, "Render.TransientPool", "transient target size overflow", 1));
    }
    if (neededBytes > m_maxResidentBytes) {
        return Result<rhi::u32>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "Render.TransientPool", "transient target exceeds pool residency budget", 2));
    }
    size_t validCount = 0u;
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        if (m_entries.TryGet(i)->target.IsValid()) {
            ++validCount;
        }
    }
    if (validCount >= m_maxEntries ||
        (m_residentBytes > m_maxResidentBytes - neededBytes)) {
        const rhi::u64 targetResidency = m_maxResidentBytes - neededBytes;
        const Result<void> reclaimed = ReclaimCompleted(device, targetResidency);
        if (reclaimed.IsErr()) {
            return Result<rhi::u32>::Failure(reclaimed.GetError());
        }
    }

    // Find an empty/destroyed slot or append if under m_maxEntries.
    size_t targetSlot = m_entries.Size();
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        if (!m_entries.TryGet(i)->inUse && !m_entries.TryGet(i)->target.IsValid()) {
            targetSlot = i;
            break;
        }
    }
    if (targetSlot == m_entries.Size() && m_entries.Size() >= m_maxEntries) {
        return Result<rhi::u32>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "Render.TransientPool", "transient target pool entry capacity exhausted", 3));
    }
    if (m_residentBytes > m_maxResidentBytes - neededBytes) {
        return Result<rhi::u32>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "Render.TransientPool", "transient target pool residency budget exhausted", 4));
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
        if (!m_entries.Reserve(m_entries.Size() + 1u)) {
            (void)fresh.target.Destroy(device);
            return Result<rhi::u32>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "Render.TransientPool", "pool entry reserve failed", 5));
        }
        (void)m_entries.TryPushBack(std::move(fresh));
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
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.TransientPool", "invalid transient pool entry index", entryIndex));
    }
    PoolEntry* entry = m_entries.TryGet(entryIndex);
    if (!entry->inUse) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "Render.TransientPool", "transient pool entry is not currently acquired", entryIndex));
    }
    if (retireToken.IsValid() && retireToken.epoch != entry->deviceEpoch) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "Render.TransientPool", "retire token epoch mismatches transient pool entry", entryIndex));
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
        if (m_entries.TryGet(i)->target.IsValid()) {
            ++validCount;
        }
    }
    Error firstError{};
    bool failed = false;
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        PoolEntry* entry = m_entries.TryGet(i);
        if (entry->inUse || !entry->target.IsValid()) {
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
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        PoolEntry* entry = m_entries.TryGet(i);
        if (entry->target.IsValid()) {
            if (entry->deviceEpoch == epoch && !deviceLost) {
                const Result<void> destroyed = entry->target.Destroy(device);
                if (destroyed.IsErr() && !failed) {
                    failed = true;
                    firstError = destroyed.GetError();
                }
            } else {
                entry->target = RenderTarget{};
            }
        }
    }
    m_entries.Clear();
    m_activeCount = 0u;
    m_residentBytes = 0u;
    m_activeBytes = 0u;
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
