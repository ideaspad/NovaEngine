#include "core/render_pipeline.hpp"

#include <string.h>
#include <utility>

#include "resources/format.hpp"
#include "sync/barrier_compiler.hpp"

namespace nova::render {

// ---- RenderWorld ----------------------------------------------------------

Result<void> RenderWorld::Initialize(AllocatorContext allocator, size_t capacity) noexcept {
    if (!allocator.IsValid() || capacity == 0) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.RenderWorld"),
                                           StringView("invalid render world parameters"), 0});
    }
    m_items = Array<Item>(allocator);
    if (!m_items.Reserve(capacity)) {
        m_items.Reset();
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("Render.RenderWorld"), StringView("item allocation failed"), 1});
    }
    m_frameIndex = 0;
    return Result<void>::Success();
}

Result<void> RenderWorld::AddItem(u64 objectId, const Material* material, u32 layer) noexcept {
    if (material == nullptr) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.RenderWorld"),
                                           StringView("render item requires a material"), 0});
    }
    if (!m_items.Reserve(m_items.Size() + 1)) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("Render.RenderWorld"), StringView("item allocation failed"), 1});
    }
    Item item;
    item.objectId = objectId;
    item.material = material;
    item.layer = layer;
    if (!m_items.TryPushBack(item)) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("Render.RenderWorld"), StringView("item push failed"), 2});
    }
    return Result<void>::Success();
}

// ---- Material -------------------------------------------------------------

Result<void> Material::Initialize(AllocatorContext allocator, StringView name, ShaderDomain domain,
                                  rhi::RenderPipelineHandle pipeline, rhi::BindGroupLayoutHandle layout,
                                  Span<const rhi::BindGroupHandle> bindGroups) noexcept {
    if (!IsValidShaderDomain(domain)) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("Render.Material"), StringView("invalid shader domain"), 0});
    }
    if (!allocator.IsValid() || name.IsEmpty() || !pipeline.IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.Material"),
                                           StringView("material requires allocator, name and pipeline"), 0});
    }
    m_name = String(allocator);
    if (!m_name.TryAssign(name)) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("Render.Material"), StringView("material name allocation failed"), 1});
    }
    m_groups = Array<rhi::BindGroupHandle>(allocator);
    if (!m_groups.Reserve(bindGroups.Size())) {
        m_name.Release();
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("Render.Material"), StringView("bind group allocation failed"), 2});
    }
    for (size_t i = 0; i < bindGroups.Size(); ++i) {
        if (!bindGroups[i].IsValid()) {
            m_name.Release();
            m_groups.Reset();
            return Result<void>::Failure(Error{ErrorCode::InvalidHandle, StringView("Render.Material"),
                                               StringView("material bind group handle is invalid"),
                                               static_cast<u32>(i + 1)});
        }
        (void)m_groups.TryPushBack(bindGroups[i]);
    }
    m_domain = domain;
    m_pipeline = pipeline;
    m_layout = layout;
    m_valid = true;
    return Result<void>::Success();
}

Result<rhi::BindGroupHandle> Material::BindGroup(u32 group) const noexcept {
    if (!m_valid || group >= m_groups.Size()) {
        return Result<rhi::BindGroupHandle>::Failure(Error{ErrorCode::NotFound, StringView("Render.Material"),
                                                           StringView("material bind group index not found"),
                                                           group});
    }
    return Result<rhi::BindGroupHandle>::Success(*m_groups.TryGet(group));
}

// ---- PassSlot / DependencyKind / PlanInvalidationReason / PassUsage ------

const char* PassSlotName(PassSlot slot) noexcept {
    switch (slot) {
        case PassSlot::PreWorld2D: return "PreWorld2D";
        case PassSlot::World2DOpaque: return "World2DOpaque";
        case PassSlot::World2DTransparent: return "World2DTransparent";
        case PassSlot::PostProcess: return "PostProcess";
        case PassSlot::ScreenCanvasUI: return "ScreenCanvasUI";
        case PassSlot::Overlay: return "Overlay";
        case PassSlot::PresentBlit: return "PresentBlit";
    }
    return "Unknown";
}

const char* DependencyKindName(DependencyKind kind) noexcept {
    switch (kind) {
        case DependencyKind::ReadAfterWrite: return "RAW";
        case DependencyKind::WriteAfterRead: return "WAR";
        case DependencyKind::WriteAfterWrite: return "WAW";
    }
    return "Unknown";
}

const char* PrimaryInvalidationReasonName(PlanInvalidationReason reasons) noexcept {
    if (reasons == PlanInvalidationReason::None) {
        return "None";
    }
    if (HasInvalidation(reasons, PlanInvalidationReason::InitialCompile)) {
        return "InitialCompile";
    }
    if (HasInvalidation(reasons, PlanInvalidationReason::PreviousCompileFailed)) {
        return "PreviousCompileFailed";
    }
    if (HasInvalidation(reasons, PlanInvalidationReason::DeviceEpochChanged)) {
        return "DeviceEpochChanged";
    }
    if (HasInvalidation(reasons, PlanInvalidationReason::PassRegistrationChanged)) {
        return "PassRegistrationChanged";
    }
    if (HasInvalidation(reasons, PlanInvalidationReason::EnabledPassesChanged)) {
        return "EnabledPassesChanged";
    }
    if (HasInvalidation(reasons, PlanInvalidationReason::ViewportChanged)) {
        return "ViewportChanged";
    }
    if (HasInvalidation(reasons, PlanInvalidationReason::TargetsChanged)) {
        return "TargetsChanged";
    }
    if (HasInvalidation(reasons, PlanInvalidationReason::SampleCountChanged)) {
        return "SampleCountChanged";
    }
    if (HasInvalidation(reasons, PlanInvalidationReason::AttachmentPolicyChanged)) {
        return "AttachmentPolicyChanged";
    }
    if (HasInvalidation(reasons, PlanInvalidationReason::ResourceHandleChanged)) {
        return "ResourceHandleChanged";
    }
    if (HasInvalidation(reasons, PlanInvalidationReason::ResourceVersionChanged)) {
        return "ResourceVersionChanged";
    }
    if (HasInvalidation(reasons, PlanInvalidationReason::AccessRangeChanged)) {
        return "AccessRangeChanged";
    }
    if (HasInvalidation(reasons, PlanInvalidationReason::UsageFlagsChanged)) {
        return "UsageFlagsChanged";
    }
    return "Unknown";
}

PassUsage PassUsage::FromUse(const rhi::ResourceUse& use, bool isAttachment, rhi::LoadOp loadOp,
                             rhi::StoreOp storeOp) noexcept {
    PassUsage usage;
    usage.use = use;
    usage.isAttachment = isAttachment;
    usage.loadOp = loadOp;
    usage.storeOp = storeOp;
    return usage;
}

PassUsage PassUsage::BufferRead(u64 handle, rhi::PipelineStage stage, rhi::AccessFlags access, u64 offset,
                                u64 sizeBytes) noexcept {
    PassUsage usage;
    usage.use = rhi::MakeBufferUse(handle, offset, sizeBytes, stage, access, rhi::ResourceLayout::Undefined, false,
                                   true, false, false);
    return usage;
}

PassUsage PassUsage::BufferWrite(u64 handle, rhi::PipelineStage stage, rhi::AccessFlags access, u64 offset,
                                 u64 sizeBytes) noexcept {
    PassUsage usage;
    usage.use = rhi::MakeBufferUse(handle, offset, sizeBytes, stage, access, rhi::ResourceLayout::Undefined, true,
                                   false, true, true);
    return usage;
}

PassUsage PassUsage::SampledTextureRead(u64 textureHandle, rhi::PipelineStage stage, u32 baseMip, u32 mipCount,
                                        u32 baseLayer, u32 layerCount, rhi::TextureAspect aspect) noexcept {
    PassUsage usage;
    usage.use = rhi::MakeTextureUse(textureHandle, baseMip, mipCount, baseLayer, layerCount, aspect, stage,
                                    rhi::AccessFlags::SampledTextureRead, rhi::ResourceLayout::ShaderReadOnly, false,
                                    true, false, false, false);
    return usage;
}

PassUsage PassUsage::ColorAttachmentClear(u64 textureHandle, rhi::StoreOp storeOp, u32 baseMip,
                                          u32 baseLayer) noexcept {
    PassUsage usage;
    usage.isAttachment = true;
    usage.loadOp = rhi::LoadOp::Clear;
    usage.storeOp = storeOp;
    usage.use = rhi::MakeTextureUse(textureHandle, baseMip, 1, baseLayer, 1, rhi::TextureAspect::Color,
                                    rhi::PipelineStage::ColorAttachmentOutput, rhi::AccessFlags::ColorAttachmentWrite,
                                    rhi::ResourceLayout::ColorAttachment, true, false, true, true,
                                    storeOp == rhi::StoreOp::Discard);
    return usage;
}

PassUsage PassUsage::ColorAttachmentLoad(u64 textureHandle, rhi::StoreOp storeOp, u32 baseMip,
                                         u32 baseLayer) noexcept {
    PassUsage usage;
    usage.isAttachment = true;
    usage.loadOp = rhi::LoadOp::Load;
    usage.storeOp = storeOp;
    usage.use = rhi::MakeTextureUse(textureHandle, baseMip, 1, baseLayer, 1, rhi::TextureAspect::Color,
                                    rhi::PipelineStage::ColorAttachmentOutput,
                                    rhi::AccessFlags::ColorAttachmentRead | rhi::AccessFlags::ColorAttachmentWrite,
                                    rhi::ResourceLayout::ColorAttachment, true, true, true, false,
                                    storeOp == rhi::StoreOp::Discard);
    return usage;
}

PassUsage PassUsage::DepthAttachmentClear(u64 textureHandle, rhi::StoreOp storeOp, u32 baseMip,
                                          u32 baseLayer) noexcept {
    PassUsage usage;
    usage.isAttachment = true;
    usage.loadOp = rhi::LoadOp::Clear;
    usage.storeOp = storeOp;
    usage.use = rhi::MakeTextureUse(textureHandle, baseMip, 1, baseLayer, 1, rhi::TextureAspect::Depth,
                                    rhi::PipelineStage::DepthStencilAttachment,
                                    rhi::AccessFlags::DepthStencilWrite,
                                    rhi::ResourceLayout::DepthStencilAttachment, true, false, true, true,
                                    storeOp == rhi::StoreOp::Discard);
    return usage;
}

PassUsage PassUsage::DepthAttachmentLoad(u64 textureHandle, rhi::StoreOp storeOp, u32 baseMip,
                                         u32 baseLayer) noexcept {
    PassUsage usage;
    usage.isAttachment = true;
    usage.loadOp = rhi::LoadOp::Load;
    usage.storeOp = storeOp;
    usage.use = rhi::MakeTextureUse(textureHandle, baseMip, 1, baseLayer, 1, rhi::TextureAspect::Depth,
                                    rhi::PipelineStage::DepthStencilAttachment,
                                    rhi::AccessFlags::DepthStencilRead | rhi::AccessFlags::DepthStencilWrite,
                                    rhi::ResourceLayout::DepthStencilAttachment, true, true, true, false,
                                    storeOp == rhi::StoreOp::Discard);
    return usage;
}

// ---- PassUsageList --------------------------------------------------------

PassUsageList::PassUsageList(AllocatorContext allocator, size_t capacity) noexcept {
    (void)Initialize(allocator, capacity);
}

Result<void> PassUsageList::Initialize(AllocatorContext allocator, size_t capacity) noexcept {
    if (!allocator.IsValid() || capacity == 0) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.PassUsage"),
                                           StringView("invalid usage list parameters"), 0});
    }
    m_entries = Array<PassUsage>(allocator);
    if (!m_entries.Reserve(capacity)) {
        m_entries.Reset();
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("Render.PassUsage"), StringView("usage list allocation failed"), 1});
    }
    return Result<void>::Success();
}

Result<void> PassUsageList::Add(const PassUsage& usage) noexcept {
    if (!m_entries.GetAllocator().IsValid()) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Render.PassUsage"), StringView("usage list not initialized"), 0});
    }
    if (m_entries.Size() >= m_entries.Capacity() && !m_entries.Reserve(m_entries.Size() + 1)) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("Render.PassUsage"), StringView("usage list allocation failed"), 1});
    }
    if (!m_entries.TryPushBack(usage)) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("Render.PassUsage"), StringView("usage list push failed"), 2});
    }
    return Result<void>::Success();
}

// ---- Helpers --------------------------------------------------------------

namespace {

[[nodiscard]] bool AddU64(u64 a, u64 b, u64& out) noexcept {
    if (b > UINT64_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] bool MulU64(u64 a, u64 b, u64& out) noexcept {
    if (a != 0 && b > UINT64_MAX / a) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] u32 FloatToBits(float v) noexcept {
    u32 bits = 0;
    static_assert(sizeof(float) == sizeof(u32), "float must be 32 bits");
    memcpy(&bits, &v, sizeof(u32));
    return bits;
}

[[nodiscard]] bool IsAttachmentLayoutValid(const PassUsage& usage) noexcept {
    if (!usage.isAttachment) {
        return true;
    }
    if (usage.use.kind != rhi::ResourceKind::Texture) {
        return false;
    }
    if (usage.use.layout != rhi::ResourceLayout::ColorAttachment &&
        usage.use.layout != rhi::ResourceLayout::DepthStencilAttachment) {
        return false;
    }
    if (static_cast<rhi::u8>(usage.loadOp) > static_cast<rhi::u8>(rhi::LoadOp::Discard) ||
        static_cast<rhi::u8>(usage.storeOp) > static_cast<rhi::u8>(rhi::StoreOp::Discard)) {
        return false;
    }
    if (usage.loadOp == rhi::LoadOp::Load && !usage.use.needsOldContents) {
        return false;
    }
    if (usage.loadOp == rhi::LoadOp::Clear &&
        (!usage.use.writes || !usage.use.fullCoverage || usage.use.needsOldContents)) {
        return false;
    }
    if (usage.loadOp == rhi::LoadOp::Discard && usage.use.needsOldContents) {
        return false;
    }
    if ((usage.storeOp == rhi::StoreOp::Discard) != usage.use.discardContents) {
        return false;
    }
    return true;
}

[[nodiscard]] bool ResolveBufferRange(u64 offset, u64 sizeBytes, u64 bufferSize, u64& outEnd) noexcept {
    if (offset > bufferSize) {
        return false;
    }
    if (sizeBytes == 0) {
        outEnd = bufferSize;
        return true;
    }
    if (sizeBytes > bufferSize - offset) {
        return false;
    }
    outEnd = offset + sizeBytes;
    return true;
}

[[nodiscard]] bool BufferRangesIntersect(u64 aOff, u64 aEnd, u64 bOff, u64 bEnd) noexcept {
    return aOff < bEnd && bOff < aEnd;
}

[[nodiscard]] bool BufferRangeCovers(u64 declOff, u64 declEnd, u64 reqOff, u64 reqEnd) noexcept {
    return reqOff >= declOff && reqEnd <= declEnd;
}

[[nodiscard]] bool TextureSubresourcesIntersect(const rhi::ResourceUse& a, const rhi::ResourceUse& b) noexcept {
    if (a.baseMipLevel >= b.baseMipLevel + b.mipLevelCount || b.baseMipLevel >= a.baseMipLevel + a.mipLevelCount) {
        return false;
    }
    if (a.baseArrayLayer >= b.baseArrayLayer + b.layerCount ||
        b.baseArrayLayer >= a.baseArrayLayer + a.layerCount) {
        return false;
    }
    return a.aspect == rhi::TextureAspect::All || b.aspect == rhi::TextureAspect::All || a.aspect == b.aspect;
}

[[nodiscard]] bool TextureSubresourceCovers(const rhi::ResourceUse& declared, u32 baseMip, u32 mipCount, u32 baseLayer,
                                            u32 layerCount, rhi::TextureAspect aspect) noexcept {
    if (mipCount == 0 || layerCount == 0 || declared.mipLevelCount == 0 || declared.layerCount == 0) {
        return false;
    }
    if (baseMip < declared.baseMipLevel || mipCount > declared.mipLevelCount ||
        (baseMip - declared.baseMipLevel) > (declared.mipLevelCount - mipCount)) {
        return false;
    }
    if (baseLayer < declared.baseArrayLayer || layerCount > declared.layerCount ||
        (baseLayer - declared.baseArrayLayer) > (declared.layerCount - layerCount)) {
        return false;
    }
    return declared.aspect == rhi::TextureAspect::All || declared.aspect == aspect;
}

[[nodiscard]] rhi::TextureAspect DefaultAspectForFormat(rhi::Format format) noexcept {
    const rhi::FormatInfo info = rhi::GetFormatInfo(format);
    if (info.depth && info.stencil) {
        return rhi::TextureAspect::All;
    }
    if (info.depth) {
        return rhi::TextureAspect::Depth;
    }
    if (info.stencil) {
        return rhi::TextureAspect::Stencil;
    }
    return rhi::TextureAspect::Color;
}

[[nodiscard]] u64 EstimateTextureBytes(const rhi::NormalizedTextureDesc& desc) noexcept {
    const rhi::FormatInfo info = rhi::GetFormatInfo(desc.format);
    if (!info.known || info.bytesPerBlock == 0 || info.blockWidth == 0 || info.blockHeight == 0) {
        return 0;
    }
    u64 perLayerBytes = 0;
    for (u32 mip = 0; mip < desc.mipLevels; ++mip) {
        rhi::Extent3D mipExt{};
        if (rhi::ComputeMipExtent(desc, mip, mipExt).IsErr()) {
            break;
        }
        const u64 blocksX = (static_cast<u64>(mipExt.width) + info.blockWidth - 1u) / info.blockWidth;
        const u64 blocksY = (static_cast<u64>(mipExt.height) + info.blockHeight - 1u) / info.blockHeight;
        u64 slice = 0;
        u64 vol = 0;
        u64 mipBytes = 0;
        if (!MulU64(blocksX, blocksY, slice) || !MulU64(slice, mipExt.depth, vol) ||
            !MulU64(vol, info.bytesPerBlock, mipBytes) || !AddU64(perLayerBytes, mipBytes, perLayerBytes)) {
            return UINT64_MAX;
        }
    }
    u64 layersAndSamples = 0;
    u64 total = 0;
    if (!MulU64(desc.arrayLayers, desc.sampleCount == 0 ? 1u : desc.sampleCount, layersAndSamples) ||
        !MulU64(perLayerBytes, layersAndSamples, total)) {
        return UINT64_MAX;
    }
    return total;
}

template <typename T>
[[nodiscard]] bool CopyArrayPreserveCapacity(const Array<T>& src, Array<T>& dst) noexcept {
    dst.Clear();
    if (src.Size() > dst.Capacity() && !dst.Reserve(src.Size())) {
        return false;
    }
    for (size_t i = 0; i < src.Size(); ++i) {
        if (!dst.TryPushBack(*src.TryGet(i))) {
            return false;
        }
    }
    return true;
}

struct SeenAttachmentSubresource {
    u64 texture = 0;
    u32 baseMip = 0;
    u32 mipCount = 0;
    u32 baseLayer = 0;
    u32 layerCount = 0;
    rhi::TextureAspect aspect = rhi::TextureAspect::Color;
};

} // namespace

// ---- RenderPipeline -------------------------------------------------------

Result<void> RenderPipeline::Initialize(AllocatorContext allocator, size_t passCapacity,
                                        size_t pendingUseCapacity) noexcept {
    if (!allocator.IsValid() || passCapacity == 0 || pendingUseCapacity == 0) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.RenderPipeline"),
                                           StringView("invalid pipeline parameters"), 0});
    }
    m_allocator = allocator;
    m_passes = Array<PassEntry>(allocator);
    m_lastExecutedSlots = Array<PassSlot>(allocator);
    m_scratchPasses = Array<CompiledPassInfo>(allocator);
    m_scratchUses = Array<FrozenUseEntry>(allocator);
    m_scratchEdges = Array<PassDependencyEdge>(allocator);
    m_scratchLifetimes = Array<ResourceLifetimeEntry>(allocator);
    m_scratchMergedBarriers = Array<rhi::Barrier>(allocator);
    m_compiledBarriers = Array<rhi::Barrier>(allocator);
    m_cachedPasses = Array<CompiledPassInfo>(allocator);
    m_cachedUses = Array<FrozenUseEntry>(allocator);
    m_cachedEdges = Array<PassDependencyEdge>(allocator);
    m_cachedLifetimes = Array<ResourceLifetimeEntry>(allocator);

    const size_t useReserve = pendingUseCapacity < 64u ? 64u : pendingUseCapacity;
    if (!m_passes.Reserve(passCapacity) || !m_lastExecutedSlots.Reserve(passCapacity) ||
        !m_scratchPasses.Reserve(passCapacity) || !m_cachedPasses.Reserve(passCapacity) ||
        !m_scratchUses.Reserve(useReserve) || !m_cachedUses.Reserve(useReserve) ||
        !m_scratchEdges.Reserve(useReserve) || !m_cachedEdges.Reserve(useReserve) ||
        !m_scratchLifetimes.Reserve(useReserve) || !m_cachedLifetimes.Reserve(useReserve) ||
        !m_scratchMergedBarriers.Reserve(useReserve) || !m_compiledBarriers.Reserve(useReserve)) {
        m_passes.Reset();
        m_lastExecutedSlots.Reset();
        m_scratchPasses.Reset();
        m_scratchUses.Reset();
        m_scratchEdges.Reset();
        m_scratchLifetimes.Reset();
        m_scratchMergedBarriers.Reset();
        m_compiledBarriers.Reset();
        m_cachedPasses.Reset();
        m_cachedUses.Reset();
        m_cachedEdges.Reset();
        m_cachedLifetimes.Reset();
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("Render.RenderPipeline"), StringView("pass table allocation failed"), 1});
    }
    const Result<void> passUsesInit = m_scratchPassUses.Initialize(allocator, 32u);
    if (passUsesInit.IsErr()) {
        return passUsesInit;
    }
    const Result<void> trackerResult = m_tracker.Initialize(allocator, pendingUseCapacity);
    if (trackerResult.IsErr()) {
        return trackerResult;
    }

    m_cachedViewport = ViewportSnapshot{};
    m_cachedSceneColorView = rhi::TextureViewHandle{};
    m_cachedSceneDepthView = rhi::TextureViewHandle{};
    m_cachedSwapchainView = rhi::TextureViewHandle{};
    m_cachedDeviceEpoch = 0;
    m_cachedResourceVersionHint = 0;
    m_cachedRegistrationRevision = 0;
    m_cachedOffscreenPeakBytes = 0;
    m_hasValidCachedPlan = false;
    m_lastCompileFailed = false;

    m_registrationRevision = 0;
    m_renderCount = 0;
    m_abortedCount = 0;
    m_nextSequence = 0;
    m_scopeCounter = 0;
    m_cacheHitCount = 0;
    m_cacheMissCount = 0;
    m_recompileCount = 0;
    m_hasPendingSubmission = false;
    m_pendingTracker = nullptr;
    m_lastFailedPassName = StringView();
    m_lastFailure = RenderFailureInfo{};
    m_lastPlanStats = FramePlanStats{};
    m_initialized = true;
    return Result<void>::Success();
}

void RenderPipeline::InvalidatePlanCache() noexcept {
    m_hasValidCachedPlan = false;
}

Result<void> RenderPipeline::RegisterPass(IRenderPass* pass) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"), StringView("pipeline not initialized"), 0});
    }
    if (pass == nullptr) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("Render.RenderPipeline"), StringView("cannot register null pass"), 1});
    }
    const PassSlot slot = pass->Slot();
    if (slot != PassSlot::PreWorld2D && (slot < PassSlot::World2DOpaque || slot > PassSlot::PresentBlit)) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("Render.RenderPipeline"), StringView("invalid pass slot"), 1});
    }
    for (size_t i = 0; i < m_passes.Size(); ++i) {
        const PassEntry* entry = m_passes.TryGet(i);
        if (entry->pass == pass) {
            return Result<void>::Failure(
                    Error{ErrorCode::AlreadyExists, StringView("Render.RenderPipeline"),
                          StringView("pass already registered"), static_cast<u32>(i + 1)});
        }
        if (entry->pass->Name() == pass->Name()) {
            return Result<void>::Failure(
                    Error{ErrorCode::AlreadyExists, StringView("Render.RenderPipeline"),
                          StringView("pass with duplicate name already registered"), static_cast<u32>(i + 1)});
        }
    }
    if (!m_passes.Reserve(m_passes.Size() + 1)) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("Render.RenderPipeline"), StringView("pass table allocation failed"), 2});
    }
    PassEntry entry;
    entry.pass = pass;
    entry.slot = slot;
    entry.sequence = m_nextSequence++;
    if (!m_passes.TryPushBack(entry)) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("Render.RenderPipeline"), StringView("pass table push failed"), 3});
    }
    // Stable insertion sort by (slot, registration sequence).
    for (size_t i = m_passes.Size() - 1; i > 0; --i) {
        PassEntry* current = m_passes.TryGet(i);
        PassEntry* previous = m_passes.TryGet(i - 1);
        if (static_cast<rhi::u8>(previous->slot) < static_cast<rhi::u8>(current->slot) ||
            (previous->slot == current->slot && previous->sequence <= current->sequence)) {
            break;
        }
        PassEntry swap = *previous;
        *previous = *current;
        *current = swap;
    }
    ++m_registrationRevision;
    return Result<void>::Success();
}

Result<void> RenderPipeline::UnregisterPass(IRenderPass* pass) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"), StringView("pipeline not initialized"), 0});
    }
    for (size_t i = 0; i < m_passes.Size(); ++i) {
        if (m_passes.TryGet(i)->pass == pass) {
            for (size_t j = i; j + 1 < m_passes.Size(); ++j) {
                *m_passes.TryGet(j) = *m_passes.TryGet(j + 1);
            }
            m_passes.PopBack();
            ++m_registrationRevision;
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(
            Error{ErrorCode::NotFound, StringView("Render.RenderPipeline"), StringView("pass is not registered"), 0});
}

IRenderPass* RenderPipeline::PassAt(size_t index) const noexcept {
    const PassEntry* entry = m_passes.TryGet(index);
    return entry != nullptr ? entry->pass : nullptr;
}

Result<void> RenderPipeline::FailPass(RenderContext& context, rhi::ResourceStateTracker& tracker, IRenderPass* pass,
                                      ErrorCode code, const char* message, u32 passOrdinal,
                                      rhi::ResourceKind resourceKind, rhi::u64 resourceHandle) noexcept {
    const StringView passName = pass != nullptr ? pass->Name() : StringView();
    m_lastFailedPassName = passName;
    m_lastFailure.code = code;
    m_lastFailure.passOrdinal = passOrdinal;
    m_lastFailure.passName = passName;
    m_lastFailure.resourceKind = resourceKind;
    m_lastFailure.resourceHandle = resourceHandle;
    m_lastFailure.reason = StringView(message);
    m_lastExecutedSlots.Clear();
    m_hasPendingSubmission = false;
    m_pendingTracker = nullptr;
    tracker.AbortSubmission();
    if (context.encoder != nullptr) {
        context.encoder->Abort();
    }
    ++m_abortedCount;
    return Result<void>::Failure(
            Error{code, StringView("Render.RenderPipeline"), StringView(message), passOrdinal});
}

bool RenderPipeline::EnsureResourceRegistered(const RenderContext& context, rhi::ResourceStateTracker& tracker,
                                              const FrozenUseEntry& entry) noexcept {
    const rhi::ResourceUse& use = entry.usage.use;
    if (use.kind == rhi::ResourceKind::Buffer) {
        if (tracker.HasResource(use.kind, use.handle)) {
            return true;
        }
        const Result<void> registered = tracker.RegisterBuffer(use.handle, entry.bufferSize);
        return registered.IsOk() || registered.Code() == ErrorCode::AlreadyExists;
    }
    if (use.kind == rhi::ResourceKind::Texture) {
        if (tracker.HasResource(use.kind, use.handle)) {
            return true;
        }
        const Result<rhi::NormalizedTextureDesc> desc =
                context.device->GetTextureDesc(rhi::TextureHandle(use.handle));
        if (desc.IsErr()) {
            return false;
        }
        const Result<void> registered = tracker.RegisterTexture(use.handle, desc.Value());
        return registered.IsOk() || registered.Code() == ErrorCode::AlreadyExists;
    }
    return false;
}

Result<void> RenderPipeline::FreezeAndValidateInputs(const RenderContext& context, rhi::ResourceStateTracker& tracker,
                                                     ViewportSnapshot& outViewport, u32& outFailedPassOrdinal,
                                                     IRenderPass*& outFailedPass, rhi::ResourceKind& outFailedKind,
                                                     rhi::u64& outFailedHandle) noexcept {
    outFailedPassOrdinal = 0;
    outFailedPass = nullptr;
    outFailedKind = rhi::ResourceKind::Buffer;
    outFailedHandle = 0;

    outViewport = ViewportSnapshot{};
    if (context.activeViewport != nullptr) {
        outViewport.present = true;
        outViewport.refWidth = context.activeViewport->ReferenceWidth();
        outViewport.refHeight = context.activeViewport->ReferenceHeight();
        outViewport.x = context.activeViewport->X();
        outViewport.y = context.activeViewport->Y();
        outViewport.width = context.activeViewport->Width();
        outViewport.height = context.activeViewport->Height();
        outViewport.targetExtent = context.activeViewport->TargetExtent();
        outViewport.scaleBits = FloatToBits(context.activeViewport->Scale());
        outViewport.enabled = context.activeViewport->IsEnabled();
    }

    m_scratchPasses.Clear();
    m_scratchUses.Clear();

    const rhi::u32 deviceEpoch = context.device->GetEpoch();
    u32 passOrdinal = 0;
    for (size_t i = 0; i < m_passes.Size(); ++i) {
        const PassEntry* entry = m_passes.TryGet(i);
        IRenderPass* pass = entry->pass;
        if (pass == nullptr || !pass->IsEnabled(context)) {
            continue;
        }
        ++passOrdinal;
        m_scratchPassUses.Clear();
        const Result<void> describe = pass->DescribeUses(context, m_scratchPassUses);
        if (describe.IsErr()) {
            outFailedPassOrdinal = passOrdinal;
            outFailedPass = pass;
            return describe;
        }

        CompiledPassInfo info{};
        info.pass = pass;
        info.slot = entry->slot;
        info.registrationSequence = entry->sequence;
        info.usageStart = static_cast<u32>(m_scratchUses.Size());
        info.usageCount = static_cast<u32>(m_scratchPassUses.Size());

        for (size_t u = 0; u < m_scratchPassUses.Size(); ++u) {
            const PassUsage* usage = m_scratchPassUses.TryGet(u);
            const rhi::ResourceUse& use = usage->use;
            if (use.handle == 0 || use.stages == rhi::PipelineStage::None ||
                use.access == rhi::AccessFlags::None ||
                (use.kind == rhi::ResourceKind::Texture && use.layout == rhi::ResourceLayout::Undefined) ||
                (use.writes && (static_cast<u64>(use.access) & static_cast<u64>(rhi::AllWriteAccess())) == 0u) ||
                !IsAttachmentLayoutValid(*usage)) {
                outFailedPassOrdinal = passOrdinal;
                outFailedPass = pass;
                outFailedKind = use.kind;
                outFailedHandle = use.handle;
                return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.RenderPipeline"),
                                                   StringView("pass declares an invalid or incomplete resource usage"),
                                                   passOrdinal});
            }

            FrozenUseEntry frozen{};
            frozen.usage = *usage;
            if (use.kind == rhi::ResourceKind::Buffer) {
                const rhi::BufferHandle h(use.handle);
                if (h.DeviceEpoch() != deviceEpoch) {
                    m_hasValidCachedPlan = false;
                    outFailedPassOrdinal = passOrdinal;
                    outFailedPass = pass;
                    outFailedKind = use.kind;
                    outFailedHandle = use.handle;
                    return Result<void>::Failure(Error{ErrorCode::CrossContext, StringView("Render.RenderPipeline"),
                                                       StringView("buffer handle belongs to another device epoch"),
                                                       passOrdinal});
                }
                const Result<rhi::NormalizedBufferDesc> desc = context.device->GetBufferDesc(h);
                if (desc.IsErr()) {
                    m_hasValidCachedPlan = false;
                    outFailedPassOrdinal = passOrdinal;
                    outFailedPass = pass;
                    outFailedKind = use.kind;
                    outFailedHandle = use.handle;
                    const ErrorCode errCode =
                            desc.Code() == ErrorCode::CrossContext ? ErrorCode::CrossContext : ErrorCode::InvalidHandle;
                    return Result<void>::Failure(Error{errCode, StringView("Render.RenderPipeline"),
                                                       StringView("pass declares a stale or destroyed buffer handle"),
                                                       passOrdinal});
                }
                if (use.sizeBytes == 0 && use.offset != 0) {
                    outFailedPassOrdinal = passOrdinal;
                    outFailedPass = pass;
                    outFailedKind = use.kind;
                    outFailedHandle = use.handle;
                    return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.RenderPipeline"),
                                                       StringView("whole-buffer usage must use offset 0"),
                                                       passOrdinal});
                }
                u64 rangeEnd = 0;
                if (!ResolveBufferRange(use.offset, use.sizeBytes, desc.Value().size, rangeEnd)) {
                    outFailedPassOrdinal = passOrdinal;
                    outFailedPass = pass;
                    outFailedKind = use.kind;
                    outFailedHandle = use.handle;
                    return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.RenderPipeline"),
                                                       StringView("buffer usage byte range exceeds buffer size"),
                                                       passOrdinal});
                }
                frozen.bufferSize = desc.Value().size;
                if (!tracker.HasResource(rhi::ResourceKind::Buffer, use.handle)) {
                    const Result<void> reg = tracker.RegisterBuffer(use.handle, desc.Value().size);
                    if (reg.IsErr() && reg.Code() != ErrorCode::AlreadyExists) {
                        outFailedPassOrdinal = passOrdinal;
                        outFailedPass = pass;
                        outFailedKind = use.kind;
                        outFailedHandle = use.handle;
                        return reg;
                    }
                }
            } else if (use.kind == rhi::ResourceKind::Texture) {
                const rhi::TextureHandle h(use.handle);
                if (h.DeviceEpoch() != deviceEpoch) {
                    m_hasValidCachedPlan = false;
                    outFailedPassOrdinal = passOrdinal;
                    outFailedPass = pass;
                    outFailedKind = use.kind;
                    outFailedHandle = use.handle;
                    return Result<void>::Failure(Error{ErrorCode::CrossContext, StringView("Render.RenderPipeline"),
                                                       StringView("texture handle belongs to another device epoch"),
                                                       passOrdinal});
                }
                const Result<rhi::NormalizedTextureDesc> desc = context.device->GetTextureDesc(h);
                if (desc.IsErr()) {
                    m_hasValidCachedPlan = false;
                    outFailedPassOrdinal = passOrdinal;
                    outFailedPass = pass;
                    outFailedKind = use.kind;
                    outFailedHandle = use.handle;
                    const ErrorCode errCode =
                            desc.Code() == ErrorCode::CrossContext ? ErrorCode::CrossContext : ErrorCode::InvalidHandle;
                    return Result<void>::Failure(Error{errCode, StringView("Render.RenderPipeline"),
                                                       StringView("pass declares a stale or destroyed texture handle"),
                                                       passOrdinal});
                }
                if (use.mipLevelCount == 0 || use.layerCount == 0 || use.baseMipLevel >= desc.Value().mipLevels ||
                    use.mipLevelCount > desc.Value().mipLevels - use.baseMipLevel ||
                    use.baseArrayLayer >= desc.Value().arrayLayers ||
                    use.layerCount > desc.Value().arrayLayers - use.baseArrayLayer ||
                    !rhi::TextureFormatSupportsAspect(desc.Value().format, use.aspect)) {
                    outFailedPassOrdinal = passOrdinal;
                    outFailedPass = pass;
                    outFailedKind = use.kind;
                    outFailedHandle = use.handle;
                    return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.RenderPipeline"),
                                                       StringView("texture usage subresource or aspect is out of range"),
                                                       passOrdinal});
                }
                frozen.textureExtent = desc.Value().extent;
                frozen.textureFormat = desc.Value().format;
                frozen.textureMipLevels = desc.Value().mipLevels;
                frozen.textureArrayLayers = desc.Value().arrayLayers;
                frozen.sampleCount = desc.Value().sampleCount;
                if (!tracker.HasResource(rhi::ResourceKind::Texture, use.handle)) {
                    const Result<void> reg = tracker.RegisterTexture(use.handle, desc.Value());
                    if (reg.IsErr() && reg.Code() != ErrorCode::AlreadyExists) {
                        outFailedPassOrdinal = passOrdinal;
                        outFailedPass = pass;
                        outFailedKind = use.kind;
                        outFailedHandle = use.handle;
                        return reg;
                    }
                }
            } else {
                outFailedPassOrdinal = passOrdinal;
                outFailedPass = pass;
                outFailedKind = use.kind;
                outFailedHandle = use.handle;
                return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.RenderPipeline"),
                                                   StringView("unsupported resource kind in PassUsage"), passOrdinal});
            }

            if (m_scratchUses.Size() >= m_scratchUses.Capacity() && !m_scratchUses.Reserve(m_scratchUses.Size() + 16u)) {
                outFailedPassOrdinal = passOrdinal;
                outFailedPass = pass;
                return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Render.RenderPipeline"),
                                                   StringView("frozen usage table allocation failed"), passOrdinal});
            }
            (void)m_scratchUses.TryPushBack(frozen);
        }

        if (m_scratchPasses.Size() >= m_scratchPasses.Capacity() &&
            !m_scratchPasses.Reserve(m_scratchPasses.Size() + 8u)) {
            outFailedPassOrdinal = passOrdinal;
            outFailedPass = pass;
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Render.RenderPipeline"),
                                               StringView("frozen pass table allocation failed"), passOrdinal});
        }
        (void)m_scratchPasses.TryPushBack(info);
    }

    return Result<void>::Success();
}

PlanInvalidationReason RenderPipeline::ClassifyCacheInvalidation(const RenderContext& context,
                                                                 const ViewportSnapshot& viewport) const noexcept {
    PlanInvalidationReason reasons = PlanInvalidationReason::None;
    if (!m_hasValidCachedPlan) {
        reasons = reasons | (m_lastCompileFailed ? PlanInvalidationReason::PreviousCompileFailed
                                                 : PlanInvalidationReason::InitialCompile);
        return reasons;
    }
    if (m_cachedRegistrationRevision != m_registrationRevision) {
        reasons = reasons | PlanInvalidationReason::PassRegistrationChanged;
    }
    if (m_cachedDeviceEpoch != context.device->GetEpoch()) {
        reasons = reasons | PlanInvalidationReason::DeviceEpochChanged;
    }
    if (m_cachedViewport != viewport) {
        reasons = reasons | PlanInvalidationReason::ViewportChanged;
    }
    if (m_cachedSceneColorView != context.sceneColorView || m_cachedSceneDepthView != context.sceneDepthView ||
        m_cachedSwapchainView != context.swapchainView) {
        reasons = reasons | PlanInvalidationReason::TargetsChanged;
    }
    if (m_cachedResourceVersionHint != context.resourceVersionHint) {
        reasons = reasons | PlanInvalidationReason::ResourceVersionChanged;
    }
    if (m_scratchPasses.Size() != m_cachedPasses.Size()) {
        reasons = reasons | PlanInvalidationReason::EnabledPassesChanged;
    }
    const size_t minPasses =
            m_scratchPasses.Size() < m_cachedPasses.Size() ? m_scratchPasses.Size() : m_cachedPasses.Size();
    for (size_t p = 0; p < minPasses; ++p) {
        const CompiledPassInfo& a = *m_scratchPasses.TryGet(p);
        const CompiledPassInfo& b = *m_cachedPasses.TryGet(p);
        if (a.pass != b.pass || a.slot != b.slot || a.registrationSequence != b.registrationSequence) {
            reasons = reasons | PlanInvalidationReason::EnabledPassesChanged;
        }
        if (a.usageCount != b.usageCount) {
            reasons = reasons | PlanInvalidationReason::UsageFlagsChanged;
            continue;
        }
        for (u32 u = 0; u < a.usageCount; ++u) {
            const FrozenUseEntry& fa = *m_scratchUses.TryGet(static_cast<size_t>(a.usageStart) + u);
            const FrozenUseEntry& fb = *m_cachedUses.TryGet(static_cast<size_t>(b.usageStart) + u);
            const PassUsage& pa = fa.usage;
            const PassUsage& pb = fb.usage;
            if (pa.use.kind != pb.use.kind || pa.use.handle != pb.use.handle) {
                reasons = reasons | PlanInvalidationReason::ResourceHandleChanged;
            }
            if (fa.sampleCount != fb.sampleCount) {
                reasons = reasons | PlanInvalidationReason::SampleCountChanged;
            }
            if (fa.bufferSize != fb.bufferSize || fa.textureFormat != fb.textureFormat ||
                fa.textureExtent.width != fb.textureExtent.width ||
                fa.textureExtent.height != fb.textureExtent.height ||
                fa.textureExtent.depth != fb.textureExtent.depth ||
                fa.textureMipLevels != fb.textureMipLevels ||
                fa.textureArrayLayers != fb.textureArrayLayers) {
                reasons = reasons | PlanInvalidationReason::ResourceVersionChanged;
            }
            if (pa.isAttachment != pb.isAttachment || pa.loadOp != pb.loadOp || pa.storeOp != pb.storeOp ||
                pa.use.discardContents != pb.use.discardContents) {
                reasons = reasons | PlanInvalidationReason::AttachmentPolicyChanged;
            }
            if (pa.use.offset != pb.use.offset || pa.use.sizeBytes != pb.use.sizeBytes ||
                pa.use.baseMipLevel != pb.use.baseMipLevel || pa.use.mipLevelCount != pb.use.mipLevelCount ||
                pa.use.baseArrayLayer != pb.use.baseArrayLayer || pa.use.layerCount != pb.use.layerCount ||
                pa.use.aspect != pb.use.aspect) {
                reasons = reasons | PlanInvalidationReason::AccessRangeChanged;
            }
            if (pa.use.stages != pb.use.stages || pa.use.access != pb.use.access || pa.use.layout != pb.use.layout ||
                pa.use.writes != pb.use.writes || pa.use.needsOldContents != pb.use.needsOldContents ||
                pa.use.fullCoverage != pb.use.fullCoverage ||
                pa.use.initializesContents != pb.use.initializesContents) {
                reasons = reasons | PlanInvalidationReason::UsageFlagsChanged;
            }
        }
    }
    return reasons;
}

Result<void> RenderPipeline::BuildDependencyGraph(u32& outFailedPassOrdinal, IRenderPass*& outFailedPass,
                                                  rhi::ResourceKind& outFailedKind, rhi::u64& outFailedHandle,
                                                  rhi::u64& outOffscreenPeakBytes) noexcept {
    outFailedPassOrdinal = 0;
    outFailedPass = nullptr;
    outFailedKind = rhi::ResourceKind::Buffer;
    outFailedHandle = 0;
    outOffscreenPeakBytes = 0;

    m_scratchEdges.Clear();
    m_scratchLifetimes.Clear();

    auto usesIntersect = [](const FrozenUseEntry& a, const FrozenUseEntry& b) noexcept -> bool {
        if (a.usage.use.kind != b.usage.use.kind || a.usage.use.handle != b.usage.use.handle) {
            return false;
        }
        if (a.usage.use.kind == rhi::ResourceKind::Buffer) {
            u64 aEnd = 0;
            u64 bEnd = 0;
            if (!ResolveBufferRange(a.usage.use.offset, a.usage.use.sizeBytes, a.bufferSize, aEnd) ||
                !ResolveBufferRange(b.usage.use.offset, b.usage.use.sizeBytes, b.bufferSize, bEnd)) {
                return true;
            }
            return BufferRangesIntersect(a.usage.use.offset, aEnd, b.usage.use.offset, bEnd);
        }
        return TextureSubresourcesIntersect(a.usage.use, b.usage.use);
    };

    auto writerCovers = [](const FrozenUseEntry& writer, const FrozenUseEntry& reader) noexcept -> bool {
        if (writer.usage.use.kind != reader.usage.use.kind || writer.usage.use.handle != reader.usage.use.handle) {
            return false;
        }
        if (writer.usage.use.kind == rhi::ResourceKind::Buffer) {
            u64 wEnd = 0;
            u64 rEnd = 0;
            if (!ResolveBufferRange(writer.usage.use.offset, writer.usage.use.sizeBytes, writer.bufferSize, wEnd) ||
                !ResolveBufferRange(reader.usage.use.offset, reader.usage.use.sizeBytes, reader.bufferSize, rEnd)) {
                return false;
            }
            return BufferRangeCovers(writer.usage.use.offset, wEnd, reader.usage.use.offset, rEnd);
        }
        const rhi::ResourceUse& ru = reader.usage.use;
        return TextureSubresourceCovers(writer.usage.use, ru.baseMipLevel, ru.mipLevelCount, ru.baseArrayLayer,
                                        ru.layerCount, ru.aspect);
    };

    auto addEdgeUnique = [&](const PassDependencyEdge& edge) noexcept -> bool {
        for (size_t i = 0; i < m_scratchEdges.Size(); ++i) {
            const PassDependencyEdge& ex = *m_scratchEdges.TryGet(i);
            if (ex.fromPassIndex == edge.fromPassIndex && ex.toPassIndex == edge.toPassIndex &&
                ex.kind == edge.kind && ex.resourceKind == edge.resourceKind &&
                ex.resourceHandle == edge.resourceHandle && ex.bufferOffset == edge.bufferOffset &&
                ex.bufferSize == edge.bufferSize && ex.baseMipLevel == edge.baseMipLevel &&
                ex.mipLevelCount == edge.mipLevelCount && ex.baseArrayLayer == edge.baseArrayLayer &&
                ex.layerCount == edge.layerCount && ex.aspect == edge.aspect) {
                return true;
            }
        }
        if (m_scratchEdges.Size() >= m_scratchEdges.Capacity() &&
            !m_scratchEdges.Reserve(m_scratchEdges.Size() + 16u)) {
            return false;
        }
        return m_scratchEdges.TryPushBack(edge);
    };

    for (u32 p = 0; p < static_cast<u32>(m_scratchPasses.Size()); ++p) {
        const CompiledPassInfo& passInfo = *m_scratchPasses.TryGet(p);
        // 1. Check intra-pass conflicts (e.g., same texture as attachment + sampled texture feedback loop).
        for (u32 i = 0; i < passInfo.usageCount; ++i) {
            const FrozenUseEntry& ui = *m_scratchUses.TryGet(static_cast<size_t>(passInfo.usageStart) + i);
            for (u32 j = i + 1u; j < passInfo.usageCount; ++j) {
                const FrozenUseEntry& uj = *m_scratchUses.TryGet(static_cast<size_t>(passInfo.usageStart) + j);
                if (usesIntersect(ui, uj) && (ui.usage.use.writes || uj.usage.use.writes)) {
                    outFailedPassOrdinal = p + 1u;
                    outFailedPass = passInfo.pass;
                    outFailedKind = ui.usage.use.kind;
                    outFailedHandle = ui.usage.use.handle;
                    return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"),
                                                       StringView("pass declares conflicting overlapping read/write usage"),
                                                       p + 1u});
                }
            }

            // 2. Track first/last use lifetime and offscreen peak bytes.
            const rhi::ResourceUse& use = ui.usage.use;
            ResourceLifetimeEntry* found = nullptr;
            for (size_t l = 0; l < m_scratchLifetimes.Size(); ++l) {
                ResourceLifetimeEntry* entry = m_scratchLifetimes.TryGet(l);
                if (entry->kind == use.kind && entry->handle == use.handle) {
                    found = entry;
                    break;
                }
            }
            if (found == nullptr) {
                ResourceLifetimeEntry entry{};
                entry.kind = use.kind;
                entry.handle = use.handle;
                entry.firstPassIndex = p;
                entry.lastPassIndex = p;
                entry.written = use.writes;
                entry.read = !use.writes || use.needsOldContents;
                entry.isOffscreenAttachment = ui.usage.isAttachment;
                if (use.kind == rhi::ResourceKind::Buffer) {
                    entry.estimatedBytes = ui.bufferSize;
                } else {
                    rhi::NormalizedTextureDesc fakeDesc{};
                    fakeDesc.extent = ui.textureExtent;
                    fakeDesc.format = ui.textureFormat;
                    fakeDesc.mipLevels = ui.textureMipLevels;
                    fakeDesc.arrayLayers = ui.textureArrayLayers;
                    fakeDesc.sampleCount = ui.sampleCount;
                    entry.estimatedBytes = EstimateTextureBytes(fakeDesc);
                }
                if (m_scratchLifetimes.Size() >= m_scratchLifetimes.Capacity() &&
                    !m_scratchLifetimes.Reserve(m_scratchLifetimes.Size() + 16u)) {
                    outFailedPassOrdinal = p + 1u;
                    outFailedPass = passInfo.pass;
                    return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Render.RenderPipeline"),
                                                       StringView("resource lifetime table allocation failed"), p + 1u});
                }
                (void)m_scratchLifetimes.TryPushBack(entry);
            } else {
                found->lastPassIndex = p;
                found->written = found->written || use.writes;
                found->read = found->read || !use.writes || use.needsOldContents;
                found->isOffscreenAttachment = found->isOffscreenAttachment || ui.usage.isAttachment;
            }

            // 3. Scan prior passes in draw order for RAW / WAR / WAW edges on intersecting intervals.
            if (p == 0) {
                continue;
            }
            bool coveredByWriter = false;
            for (u32 qRev = p; qRev > 0; --qRev) {
                const u32 q = qRev - 1u;
                const CompiledPassInfo& prevPass = *m_scratchPasses.TryGet(q);
                for (u32 k = 0; k < prevPass.usageCount; ++k) {
                    const FrozenUseEntry& prevUse =
                            *m_scratchUses.TryGet(static_cast<size_t>(prevPass.usageStart) + k);
                    if (!usesIntersect(prevUse, ui)) {
                        continue;
                    }
                    const bool curWrites = use.writes;
                    const bool prevWrites = prevUse.usage.use.writes;
                    if (!curWrites && !prevWrites) {
                        // Reader -> Reader on same resource needs no dependency edge.
                        continue;
                    }
                    PassDependencyEdge edge{};
                    edge.fromPassIndex = q;
                    edge.toPassIndex = p;
                    edge.resourceKind = use.kind;
                    edge.resourceHandle = use.handle;
                    if (use.kind == rhi::ResourceKind::Buffer) {
                        u64 curEnd = 0;
                        u64 prevEnd = 0;
                        (void)ResolveBufferRange(use.offset, use.sizeBytes, ui.bufferSize, curEnd);
                        (void)ResolveBufferRange(prevUse.usage.use.offset, prevUse.usage.use.sizeBytes,
                                                 prevUse.bufferSize, prevEnd);
                        const u64 interStart =
                                use.offset > prevUse.usage.use.offset ? use.offset : prevUse.usage.use.offset;
                        const u64 interEnd = curEnd < prevEnd ? curEnd : prevEnd;
                        edge.bufferOffset = interStart;
                        edge.bufferSize = interEnd > interStart ? interEnd - interStart : 0;
                    } else {
                        edge.baseMipLevel = use.baseMipLevel;
                        edge.mipLevelCount = use.mipLevelCount;
                        edge.baseArrayLayer = use.baseArrayLayer;
                        edge.layerCount = use.layerCount;
                        edge.aspect = use.aspect;
                    }
                    if (!curWrites) {
                        edge.kind = DependencyKind::ReadAfterWrite;
                    } else if (!prevWrites) {
                        edge.kind = DependencyKind::WriteAfterRead;
                    } else {
                        edge.kind = use.needsOldContents ? DependencyKind::ReadAfterWrite
                                                         : DependencyKind::WriteAfterWrite;
                    }
                    if (!addEdgeUnique(edge)) {
                        outFailedPassOrdinal = p + 1u;
                        outFailedPass = passInfo.pass;
                        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Render.RenderPipeline"),
                                                           StringView("dependency edge table allocation failed"),
                                                           p + 1u});
                    }
                    if (prevWrites && writerCovers(prevUse, ui)) {
                        coveredByWriter = true;
                    }
                }
                if (coveredByWriter) {
                    break;
                }
            }
        }
    }

    for (size_t i = 0; i < m_scratchLifetimes.Size(); ++i) {
        const ResourceLifetimeEntry& lt = *m_scratchLifetimes.TryGet(i);
        if (lt.kind == rhi::ResourceKind::Texture && lt.isOffscreenAttachment) {
            u64 sum = 0;
            if (AddU64(outOffscreenPeakBytes, lt.estimatedBytes, sum)) {
                outOffscreenPeakBytes = sum;
            } else {
                outOffscreenPeakBytes = UINT64_MAX;
            }
        }
    }

    return Result<void>::Success();
}

Result<void> RenderPipeline::CompileTrackersAndBarriers(const RenderContext& context,
                                                        rhi::ResourceStateTracker& tracker, u32& outRawBarrierCount,
                                                        u32& outFailedPassOrdinal, IRenderPass*& outFailedPass,
                                                        rhi::ResourceKind& outFailedKind,
                                                        rhi::u64& outFailedHandle) noexcept {
    outRawBarrierCount = 0;
    outFailedPassOrdinal = 0;
    outFailedPass = nullptr;
    outFailedKind = rhi::ResourceKind::Buffer;
    outFailedHandle = 0;

    m_compiledBarriers.Clear();
    Array<CompiledPassInfo>& passes = m_scratchPasses;
    const Array<FrozenUseEntry>& uses = m_scratchUses;

    for (u32 p = 0; p < static_cast<u32>(passes.Size()); ++p) {
        CompiledPassInfo* passInfo = passes.TryGet(p);
        IRenderPass* pass = passInfo->pass;
        const u32 passOrdinal = p + 1u;

        for (u32 u = 0; u < passInfo->usageCount; ++u) {
            const FrozenUseEntry& entry = *uses.TryGet(static_cast<size_t>(passInfo->usageStart) + u);
            if (!EnsureResourceRegistered(context, tracker, entry)) {
                outFailedPassOrdinal = passOrdinal;
                outFailedPass = pass;
                outFailedKind = entry.usage.use.kind;
                outFailedHandle = entry.usage.use.handle;
                return Result<void>::Failure(Error{ErrorCode::InvalidHandle, StringView("Render.RenderPipeline"),
                                                   StringView("failed to register pass resource in state tracker"),
                                                   passOrdinal});
            }
        }

        const rhi::u64 scopeId = ++m_scopeCounter;
        const Result<void> begin = tracker.BeginScope(scopeId);
        if (begin.IsErr()) {
            outFailedPassOrdinal = passOrdinal;
            outFailedPass = pass;
            return Result<void>::Failure(Error{begin.Code(), StringView("Render.RenderPipeline"),
                                               StringView("state tracker rejected scope start"), passOrdinal});
        }
        for (u32 u = 0; u < passInfo->usageCount; ++u) {
            const FrozenUseEntry& entry = *uses.TryGet(static_cast<size_t>(passInfo->usageStart) + u);
            const Result<void> recorded = tracker.RecordUse(entry.usage.use);
            if (recorded.IsErr()) {
                outFailedPassOrdinal = passOrdinal;
                outFailedPass = pass;
                outFailedKind = entry.usage.use.kind;
                outFailedHandle = entry.usage.use.handle;
                return Result<void>::Failure(Error{recorded.Code(), StringView("Render.RenderPipeline"),
                                                   StringView("pass resource usage overlaps illegally or is invalid"),
                                                   passOrdinal});
            }
        }
        const Result<void> end = tracker.EndScope();
        if (end.IsErr()) {
            outFailedPassOrdinal = passOrdinal;
            outFailedPass = pass;
            const u32 failingUsePos = end.GetError().position;
            if (failingUsePos > 0u && failingUsePos <= passInfo->usageCount) {
                const FrozenUseEntry& failingEntry =
                        *uses.TryGet(static_cast<size_t>(passInfo->usageStart) + (failingUsePos - 1u));
                outFailedKind = failingEntry.usage.use.kind;
                outFailedHandle = failingEntry.usage.use.handle;
            }
            return Result<void>::Failure(Error{end.Code(), StringView("Render.RenderPipeline"),
                                               StringView("pass resource usage failed synchronization validation"),
                                               passOrdinal});
        }

        const Span<const rhi::Barrier> rawBarriers = tracker.LastScopeBarriers();
        outRawBarrierCount += static_cast<u32>(rawBarriers.Size());
        passInfo->barrierStart = static_cast<u32>(m_compiledBarriers.Size());
        passInfo->barrierCount = 0;

        if (!rawBarriers.IsEmpty()) {
            m_scratchMergedBarriers.Clear();
            const Result<void> merged = rhi::BarrierCompiler::Merge(rawBarriers, m_scratchMergedBarriers);
            if (merged.IsErr()) {
                outFailedPassOrdinal = passOrdinal;
                outFailedPass = pass;
                return Result<void>::Failure(Error{merged.Code(), StringView("Render.RenderPipeline"),
                                                   StringView("barrier compiler merge failed"), passOrdinal});
            }
            const size_t needed = m_compiledBarriers.Size() + m_scratchMergedBarriers.Size();
            if (needed > m_compiledBarriers.Capacity() && !m_compiledBarriers.Reserve(needed)) {
                outFailedPassOrdinal = passOrdinal;
                outFailedPass = pass;
                return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Render.RenderPipeline"),
                                                   StringView("compiled barrier table allocation failed"),
                                                   passOrdinal});
            }
            for (size_t b = 0; b < m_scratchMergedBarriers.Size(); ++b) {
                (void)m_compiledBarriers.TryPushBack(*m_scratchMergedBarriers.TryGet(b));
            }
            passInfo->barrierCount = static_cast<u32>(m_scratchMergedBarriers.Size());
        }
    }

    return Result<void>::Success();
}

Result<void> RenderPipeline::CompileFrame(const RenderContext& context, rhi::ResourceStateTracker& tracker) noexcept {
    const bool hasClock = context.clockNowNs != nullptr;
    const rhi::u64 compileStartNs = hasClock ? context.clockNowNs(context.clockUserData) : 0u;

    ViewportSnapshot viewport{};
    u32 failedPassOrdinal = 0;
    IRenderPass* failedPass = nullptr;
    rhi::ResourceKind failedKind = rhi::ResourceKind::Buffer;
    rhi::u64 failedHandle = 0;

    // 1. Freeze enabled passes, call DescribeUses once per pass, validate every handle & device epoch.
    const Result<void> frozen = FreezeAndValidateInputs(context, tracker, viewport, failedPassOrdinal, failedPass,
                                                        failedKind, failedHandle);
    if (frozen.IsErr()) {
        m_lastCompileFailed = true;
        RenderContext mutableCtx = context;
        mutableCtx.encoder = context.encoder;
        return FailPass(mutableCtx, tracker, failedPass, frozen.Code(),
                        frozen.GetError().message.Data() != nullptr ? frozen.GetError().message.Data()
                                                                    : "pass input freeze/validation failed",
                        failedPassOrdinal, failedKind, failedHandle);
    }

    // 2. Classify cache hit vs exact invalidation reason(s).
    const PlanInvalidationReason invalidation = ClassifyCacheInvalidation(context, viewport);
    const bool cacheHit = (invalidation == PlanInvalidationReason::None);
    rhi::u64 offscreenPeakBytes = m_cachedOffscreenPeakBytes;

    if (!cacheHit) {
        const Result<void> graphBuilt =
                BuildDependencyGraph(failedPassOrdinal, failedPass, failedKind, failedHandle, offscreenPeakBytes);
        if (graphBuilt.IsErr()) {
            m_lastCompileFailed = true;
            RenderContext mutableCtx = context;
            return FailPass(mutableCtx, tracker, failedPass, graphBuilt.Code(),
                            graphBuilt.GetError().message.Data() != nullptr
                                    ? graphBuilt.GetError().message.Data()
                                    : "dependency graph compilation failed",
                            failedPassOrdinal, failedKind, failedHandle);
        }
    }

    // 3. Always run tracker & BarrierCompiler against the tracker's actual committed initial state.
    u32 rawBarrierCount = 0;
    const Result<void> compiledBarriers = CompileTrackersAndBarriers(
            context, tracker, rawBarrierCount, failedPassOrdinal, failedPass, failedKind, failedHandle);
    if (compiledBarriers.IsErr()) {
        m_lastCompileFailed = true;
        RenderContext mutableCtx = context;
        return FailPass(mutableCtx, tracker, failedPass, compiledBarriers.Code(),
                        compiledBarriers.GetError().message.Data() != nullptr
                                ? compiledBarriers.GetError().message.Data()
                                : "tracker/barrier compilation failed",
                        failedPassOrdinal, failedKind, failedHandle);
    }

    // 4. Commit structural cache on miss (or update barrier ranges on hit).
    if (cacheHit) {
        ++m_cacheHitCount;
        for (size_t p = 0; p < m_cachedPasses.Size(); ++p) {
            m_cachedPasses.TryGet(p)->barrierStart = m_scratchPasses.TryGet(p)->barrierStart;
            m_cachedPasses.TryGet(p)->barrierCount = m_scratchPasses.TryGet(p)->barrierCount;
        }
    } else {
        ++m_cacheMissCount;
        ++m_recompileCount;
        if (!CopyArrayPreserveCapacity(m_scratchPasses, m_cachedPasses) ||
            !CopyArrayPreserveCapacity(m_scratchUses, m_cachedUses) ||
            !CopyArrayPreserveCapacity(m_scratchEdges, m_cachedEdges) ||
            !CopyArrayPreserveCapacity(m_scratchLifetimes, m_cachedLifetimes)) {
            m_hasValidCachedPlan = false;
            m_lastCompileFailed = true;
            RenderContext mutableCtx = context;
            return FailPass(mutableCtx, tracker, nullptr, ErrorCode::OutOfMemory,
                            "plan cache storage allocation failed", 0, rhi::ResourceKind::Buffer, 0);
        }
        m_cachedViewport = viewport;
        m_cachedSceneColorView = context.sceneColorView;
        m_cachedSceneDepthView = context.sceneDepthView;
        m_cachedSwapchainView = context.swapchainView;
        m_cachedDeviceEpoch = context.device->GetEpoch();
        m_cachedResourceVersionHint = context.resourceVersionHint;
        m_cachedRegistrationRevision = m_registrationRevision;
        m_cachedOffscreenPeakBytes = offscreenPeakBytes;
        m_hasValidCachedPlan = true;
    }
    m_lastCompileFailed = false;

    const rhi::u64 compileEndNs = hasClock ? context.clockNowNs(context.clockUserData) : 0u;
    m_lastPlanStats.frameIndex = context.frameIndex;
    m_lastPlanStats.deviceEpoch = context.device->GetEpoch();
    m_lastPlanStats.enabledPassCount = static_cast<u32>(m_cachedPasses.Size());
    m_lastPlanStats.declaredUseCount = static_cast<u32>(m_cachedUses.Size());
    m_lastPlanStats.edgeCount = static_cast<u32>(m_cachedEdges.Size());
    m_lastPlanStats.rawBarrierCount = rawBarrierCount;
    m_lastPlanStats.barrierCount = static_cast<u32>(m_compiledBarriers.Size());
    m_lastPlanStats.resourceCount = static_cast<u32>(m_cachedLifetimes.Size());
    m_lastPlanStats.offscreenTexturePeakBytes = m_cachedOffscreenPeakBytes;
    m_lastPlanStats.compileDurationAvailable = hasClock;
    m_lastPlanStats.compileDurationNs = (hasClock && compileEndNs >= compileStartNs) ? (compileEndNs - compileStartNs) : 0u;
    m_lastPlanStats.cacheHit = cacheHit;
    m_lastPlanStats.invalidationReasons = invalidation;
    m_lastPlanStats.cacheHitCount = m_cacheHitCount;
    m_lastPlanStats.cacheMissCount = m_cacheMissCount;
    m_lastPlanStats.recompileCount = m_recompileCount;
    return Result<void>::Success();
}

Result<void> RenderPipeline::VerifyPassEncodedAccesses(const RenderContext& context, u32 passIndex, size_t usageStart,
                                                       size_t streamByteStart, rhi::ResourceKind& outFailedKind,
                                                       rhi::u64& outFailedHandle) const noexcept {
    outFailedKind = rhi::ResourceKind::Buffer;
    outFailedHandle = 0;

    const CompiledPassInfo& passInfo = *m_cachedPasses.TryGet(passIndex);
    const u32 passOrdinal = passIndex + 1u;

    auto findCoveringBuffer = [&](u64 handle, u64 reqOffset, u64 reqSize, bool needsRead, bool needsWrite) noexcept
            -> bool {
        for (u32 j = 0; j < passInfo.usageCount; ++j) {
            const FrozenUseEntry& entry = *m_cachedUses.TryGet(static_cast<size_t>(passInfo.usageStart) + j);
            const rhi::ResourceUse& decl = entry.usage.use;
            if (decl.kind != rhi::ResourceKind::Buffer || decl.handle != handle) {
                continue;
            }
            if (needsWrite && !decl.writes) {
                continue;
            }
            const bool declRead = !decl.writes || decl.needsOldContents;
            if (needsRead && !declRead) {
                continue;
            }
            u64 declEnd = 0;
            u64 reqEnd = 0;
            if (!ResolveBufferRange(decl.offset, decl.sizeBytes, entry.bufferSize, declEnd)) {
                continue;
            }
            if (!ResolveBufferRange(reqOffset, reqSize, entry.bufferSize, reqEnd)) {
                continue;
            }
            if (BufferRangeCovers(decl.offset, declEnd, reqOffset, reqEnd)) {
                return true;
            }
        }
        return false;
    };

    auto findCoveringTexture = [&](u64 texHandle, u32 baseMip, u32 mipCount, u32 baseLayer, u32 layerCount,
                                   rhi::TextureAspect aspect, bool needsRead, bool needsWrite,
                                   bool requireAttachment, rhi::ResourceLayout requiredLayout) noexcept
            -> const FrozenUseEntry* {
        for (u32 j = 0; j < passInfo.usageCount; ++j) {
            const FrozenUseEntry& entry = *m_cachedUses.TryGet(static_cast<size_t>(passInfo.usageStart) + j);
            const rhi::ResourceUse& decl = entry.usage.use;
            if (decl.kind != rhi::ResourceKind::Texture || decl.handle != texHandle) {
                continue;
            }
            if (requireAttachment && !entry.usage.isAttachment) {
                continue;
            }
            if (requiredLayout != rhi::ResourceLayout::Undefined && decl.layout != requiredLayout) {
                continue;
            }
            if (needsWrite && !decl.writes) {
                continue;
            }
            const bool declRead = !decl.writes || decl.needsOldContents;
            if (needsRead && !declRead) {
                continue;
            }
            if (TextureSubresourceCovers(decl, baseMip, mipCount, baseLayer, layerCount, aspect)) {
                return &entry;
            }
        }
        return nullptr;
    };

    // 1. Reverse-check actual encoded CommandStream records FIRST: bound TextureViews (subresources: mip/layer/aspect),
    //    attachment Load/Store consistency, BindGroup buffer dynamic offsets, and CopyBufferToTexture subresources.
    struct VerifiedDynamicBufferRead {
        u64 handle = 0;
        u64 baseOffset = 0;
        u64 sizeBytes = 0;
    };
    VerifiedDynamicBufferRead verifiedDynamicReads[16]{};
    u32 verifiedDynamicReadCount = 0;

    const Span<const rhi::u8> allBytes = context.encoder->EncodedBytes();
    if (streamByteStart > allBytes.Size()) {
        return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("Render.RenderPipeline"),
                                           StringView("invalid encoded stream slice"), passOrdinal});
    }
    const Span<const rhi::u8> passBytes = allBytes.Subspan(streamByteStart, allBytes.Size() - streamByteStart);
    rhi::CommandStreamReader reader(passBytes);
    rhi::CommandRecordView record{};

    rhi::BindGroupHandle boundGroups[rhi::kEncoderMaxBindGroups]{};
    bool boundGroupValid[rhi::kEncoderMaxBindGroups]{};
    rhi::u64 boundDynamicOffsets[rhi::kEncoderMaxBindGroups][rhi::kMaxDynamicOffsets]{};
    rhi::u32 boundDynamicOffsetCount[rhi::kEncoderMaxBindGroups]{};
    SeenAttachmentSubresource seenAttachments[16]{};
    u32 seenAttachmentCount = 0;

    auto wasAttachmentSeen = [&](u64 tex, const rhi::SubresourceRange& range) noexcept -> bool {
        for (u32 s = 0; s < seenAttachmentCount; ++s) {
            const SeenAttachmentSubresource& ex = seenAttachments[s];
            if (ex.texture == tex && ex.baseMip == range.baseMipLevel && ex.mipCount == range.mipLevelCount &&
                ex.baseLayer == range.baseArrayLayer && ex.layerCount == range.layerCount &&
                ex.aspect == range.aspect) {
                return true;
            }
        }
        return false;
    };

    auto markAttachmentSeen = [&](u64 tex, const rhi::SubresourceRange& range) noexcept {
        if (seenAttachmentCount < 16u && !wasAttachmentSeen(tex, range)) {
            seenAttachments[seenAttachmentCount++] = SeenAttachmentSubresource{
                    tex, range.baseMipLevel, range.mipLevelCount, range.baseArrayLayer, range.layerCount, range.aspect};
        }
    };

    auto verifyBoundBindGroups = [&]() noexcept -> Result<void> {
        for (u32 g = 0; g < rhi::kEncoderMaxBindGroups; ++g) {
            if (!boundGroupValid[g]) {
                continue;
            }
            const Result<const Array<rhi::NormalizedBindGroupEntry>*> entries =
                    context.device->GetBindGroupEntries(boundGroups[g]);
            if (entries.IsErr()) {
                outFailedKind = rhi::ResourceKind::BindGroup;
                outFailedHandle = boundGroups[g].value;
                return Result<void>::Failure(Error{ErrorCode::InvalidHandle, StringView("Render.RenderPipeline"),
                                                   StringView("bound bind group became invalid during pass execution"),
                                                   passOrdinal});
            }
            u32 dynCursor = 0;
            const Array<rhi::NormalizedBindGroupEntry>* list = entries.Value();
            for (size_t e = 0; e < list->Size(); ++e) {
                const rhi::NormalizedBindGroupEntry& entry = *list->TryGet(e);
                if (entry.resource.kind == rhi::BindGroupResource::Kind::TextureView) {
                    const rhi::TextureViewHandle view(entry.resource.handle);
                    const Result<rhi::TextureHandle> tex = context.device->GetTextureViewTexture(view);
                    const Result<rhi::NormalizedTextureViewDesc> vdesc = context.device->GetTextureViewDesc(view);
                    if (tex.IsErr() || vdesc.IsErr()) {
                        outFailedKind = rhi::ResourceKind::TextureView;
                        outFailedHandle = view.value;
                        return Result<void>::Failure(Error{ErrorCode::InvalidHandle, StringView("Render.RenderPipeline"),
                                                           StringView("bound texture view is invalid"), passOrdinal});
                    }
                    const rhi::SubresourceRange& range = vdesc.Value().range;
                    const FrozenUseEntry* cov = findCoveringTexture(
                            tex.Value().value, range.baseMipLevel, range.mipLevelCount, range.baseArrayLayer,
                            range.layerCount, range.aspect, true, false, false, rhi::ResourceLayout::Undefined);
                    if (cov == nullptr) {
                        outFailedKind = rhi::ResourceKind::Texture;
                        outFailedHandle = tex.Value().value;
                        return Result<void>::Failure(
                                Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"),
                                      StringView("bound texture view subresource is not covered by declared uses"),
                                      passOrdinal});
                    }
                } else if (entry.resource.kind == rhi::BindGroupResource::Kind::Buffer) {
                    u64 effOffset = entry.resource.offset;
                    u64 appliedDynOffset = 0;
                    if (dynCursor < boundDynamicOffsetCount[g]) {
                        appliedDynOffset = boundDynamicOffsets[g][dynCursor++];
                        if (!AddU64(effOffset, appliedDynOffset, effOffset)) {
                            outFailedKind = rhi::ResourceKind::Buffer;
                            outFailedHandle = entry.resource.handle;
                            return Result<void>::Failure(
                                    Error{ErrorCode::SizeOverflow, StringView("Render.RenderPipeline"),
                                          StringView("bind group dynamic offset overflow"), passOrdinal});
                        }
                    }
                    const u64 reqSize = entry.resource.size == UINT64_MAX ? 0u : entry.resource.size;
                    if (!findCoveringBuffer(entry.resource.handle, effOffset, reqSize, true, false)) {
                        outFailedKind = rhi::ResourceKind::Buffer;
                        outFailedHandle = entry.resource.handle;
                        return Result<void>::Failure(
                                Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"),
                                      StringView("bound buffer byte range/offset is not covered by declared uses"),
                                      passOrdinal});
                    }
                    if (appliedDynOffset != 0u && verifiedDynamicReadCount < 16u) {
                        verifiedDynamicReads[verifiedDynamicReadCount++] =
                                VerifiedDynamicBufferRead{entry.resource.handle, entry.resource.offset, reqSize};
                    }
                }
            }
        }
        return Result<void>::Success();
    };

    while (reader.Next(record)) {
        switch (record.op) {
            case rhi::CommandOp::BeginRenderPass: {
                const auto* p = record.TryAs<rhi::CommandBeginRenderPassPayload>();
                if (p == nullptr) {
                    return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("Render.RenderPipeline"),
                                                       StringView("corrupt BeginRenderPass payload"), passOrdinal});
                }
                for (u32 g = 0; g < rhi::kEncoderMaxBindGroups; ++g) {
                    boundGroupValid[g] = false;
                    boundDynamicOffsetCount[g] = 0;
                }
                for (u32 c = 0; c < p->colorCount && c < rhi::kMaxRenderPassColorAttachments; ++c) {
                    const rhi::RenderPassColorAttachment& att = p->colorAttachments[c];
                    const Result<rhi::TextureHandle> tex = context.device->GetTextureViewTexture(att.view);
                    const Result<rhi::NormalizedTextureViewDesc> vdesc = context.device->GetTextureViewDesc(att.view);
                    if (tex.IsErr() || vdesc.IsErr()) {
                        outFailedKind = rhi::ResourceKind::TextureView;
                        outFailedHandle = att.view.value;
                        return Result<void>::Failure(Error{ErrorCode::InvalidHandle, StringView("Render.RenderPipeline"),
                                                           StringView("render pass color attachment view invalid"),
                                                           passOrdinal});
                    }
                    const rhi::SubresourceRange& range = vdesc.Value().range;
                    const bool firstInPass = !wasAttachmentSeen(tex.Value().value, range);
                    const bool needsInitialRead = firstInPass && (att.loadOp == rhi::LoadOp::Load);
                    const FrozenUseEntry* cov = findCoveringTexture(
                            tex.Value().value, range.baseMipLevel, range.mipLevelCount, range.baseArrayLayer,
                            range.layerCount, range.aspect, needsInitialRead, true, true,
                            rhi::ResourceLayout::ColorAttachment);
                    if (cov == nullptr) {
                        outFailedKind = rhi::ResourceKind::Texture;
                        outFailedHandle = tex.Value().value;
                        return Result<void>::Failure(
                                Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"),
                                      StringView("color attachment subresource or loadOp conflicts with declared uses"),
                                      passOrdinal});
                    }
                    if (firstInPass && att.loadOp == rhi::LoadOp::Clear && cov->usage.loadOp == rhi::LoadOp::Load) {
                        outFailedKind = rhi::ResourceKind::Texture;
                        outFailedHandle = tex.Value().value;
                        return Result<void>::Failure(
                                Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"),
                                      StringView("color attachment Clear conflicts with declared LoadOp::Load"),
                                      passOrdinal});
                    }
                    if (att.storeOp == rhi::StoreOp::Discard && cov->usage.storeOp != rhi::StoreOp::Discard) {
                        outFailedKind = rhi::ResourceKind::Texture;
                        outFailedHandle = tex.Value().value;
                        return Result<void>::Failure(
                                Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"),
                                      StringView("color attachment StoreOp::Discard conflicts with declared StoreOp::Store"),
                                      passOrdinal});
                    }
                    markAttachmentSeen(tex.Value().value, range);

                    if (att.resolveTarget.IsValid()) {
                        const Result<rhi::TextureHandle> rtex =
                                context.device->GetTextureViewTexture(att.resolveTarget);
                        const Result<rhi::NormalizedTextureViewDesc> rdesc =
                                context.device->GetTextureViewDesc(att.resolveTarget);
                        if (rtex.IsErr() || rdesc.IsErr()) {
                            outFailedKind = rhi::ResourceKind::TextureView;
                            outFailedHandle = att.resolveTarget.value;
                            return Result<void>::Failure(
                                    Error{ErrorCode::InvalidHandle, StringView("Render.RenderPipeline"),
                                          StringView("resolve target view invalid"), passOrdinal});
                        }
                        const rhi::SubresourceRange& rrange = rdesc.Value().range;
                        if (findCoveringTexture(rtex.Value().value, rrange.baseMipLevel, rrange.mipLevelCount,
                                                rrange.baseArrayLayer, rrange.layerCount, rrange.aspect, false, true,
                                                false, rhi::ResourceLayout::Undefined) == nullptr) {
                            outFailedKind = rhi::ResourceKind::Texture;
                            outFailedHandle = rtex.Value().value;
                            return Result<void>::Failure(
                                    Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"),
                                          StringView("resolve target subresource not covered by declared uses"),
                                          passOrdinal});
                        }
                    }
                }
                if (p->hasDepth != 0u) {
                    const rhi::RenderPassDepthStencilAttachment& depth = p->depthAttachment;
                    const Result<rhi::TextureHandle> tex = context.device->GetTextureViewTexture(depth.view);
                    const Result<rhi::NormalizedTextureViewDesc> vdesc = context.device->GetTextureViewDesc(depth.view);
                    if (tex.IsErr() || vdesc.IsErr()) {
                        outFailedKind = rhi::ResourceKind::TextureView;
                        outFailedHandle = depth.view.value;
                        return Result<void>::Failure(Error{ErrorCode::InvalidHandle, StringView("Render.RenderPipeline"),
                                                           StringView("render pass depth attachment view invalid"),
                                                           passOrdinal});
                    }
                    const rhi::SubresourceRange& range = vdesc.Value().range;
                    const bool firstInPass = !wasAttachmentSeen(tex.Value().value, range);
                    const bool actualReads =
                            (firstInPass && (depth.depthLoadOp == rhi::LoadOp::Load ||
                                             depth.stencilLoadOp == rhi::LoadOp::Load)) ||
                            depth.depthReadOnly;
                    const bool actualWrites = !depth.depthReadOnly;
                    const FrozenUseEntry* cov = findCoveringTexture(
                            tex.Value().value, range.baseMipLevel, range.mipLevelCount, range.baseArrayLayer,
                            range.layerCount, range.aspect, actualReads, actualWrites, true,
                            rhi::ResourceLayout::Undefined);
                    if (cov == nullptr) {
                        outFailedKind = rhi::ResourceKind::Texture;
                        outFailedHandle = tex.Value().value;
                        return Result<void>::Failure(
                                Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"),
                                      StringView("depth attachment subresource or loadOp conflicts with declared uses"),
                                      passOrdinal});
                    }
                    if (!depth.depthReadOnly && depth.depthStoreOp == rhi::StoreOp::Discard &&
                        cov->usage.storeOp != rhi::StoreOp::Discard) {
                        outFailedKind = rhi::ResourceKind::Texture;
                        outFailedHandle = tex.Value().value;
                        return Result<void>::Failure(
                                Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"),
                                      StringView("depth attachment StoreOp::Discard conflicts with declared StoreOp::Store"),
                                      passOrdinal});
                    }
                    markAttachmentSeen(tex.Value().value, range);
                }
                break;
            }
            case rhi::CommandOp::EndRenderPass: {
                for (u32 g = 0; g < rhi::kEncoderMaxBindGroups; ++g) {
                    boundGroupValid[g] = false;
                    boundDynamicOffsetCount[g] = 0;
                }
                break;
            }
            case rhi::CommandOp::SetBindGroup: {
                const auto* p = record.TryAs<rhi::CommandSetBindGroupPayload>();
                if (p != nullptr && p->group < rhi::kEncoderMaxBindGroups) {
                    boundGroups[p->group] = p->bindGroup;
                    boundGroupValid[p->group] = true;
                    const rhi::u32 cnt =
                            p->dynamicOffsetCount <= rhi::kMaxDynamicOffsets ? p->dynamicOffsetCount : rhi::kMaxDynamicOffsets;
                    boundDynamicOffsetCount[p->group] = cnt;
                    for (rhi::u32 d = 0; d < cnt; ++d) {
                        boundDynamicOffsets[p->group][d] = p->dynamicOffsets[d];
                    }
                }
                break;
            }
            case rhi::CommandOp::Draw:
            case rhi::CommandOp::DrawIndexed: {
                const Result<void> bgCheck = verifyBoundBindGroups();
                if (bgCheck.IsErr()) {
                    return bgCheck;
                }
                break;
            }
            case rhi::CommandOp::CopyBufferToTexture: {
                const auto* p = record.TryAs<rhi::CommandCopyBufferToTexturePayload>();
                if (p != nullptr) {
                    const Result<rhi::NormalizedTextureDesc> tdesc = context.device->GetTextureDesc(p->texture);
                    if (tdesc.IsErr()) {
                        outFailedKind = rhi::ResourceKind::Texture;
                        outFailedHandle = p->texture.value;
                        return Result<void>::Failure(Error{ErrorCode::InvalidHandle, StringView("Render.RenderPipeline"),
                                                           StringView("copy destination texture invalid"), passOrdinal});
                    }
                    const rhi::TextureAspect aspect = DefaultAspectForFormat(tdesc.Value().format);
                    if (findCoveringTexture(p->texture.value, p->mipLevel, 1u, p->arrayLayer, 1u, aspect, false, true,
                                            false, rhi::ResourceLayout::Undefined) == nullptr) {
                        outFailedKind = rhi::ResourceKind::Texture;
                        outFailedHandle = p->texture.value;
                        return Result<void>::Failure(
                                Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"),
                                      StringView("CopyBufferToTexture target subresource not covered by declared uses"),
                                      passOrdinal});
                    }
                }
                break;
            }
            default:
                break;
        }
    }

    // 2. Reverse-check CommandEncoder's UsageSummary (covers vertex/index/copy buffers and any remaining uses).
    const Span<const rhi::CommandUsageRecord> recordedUsages = context.encoder->UsageSummary();
    for (size_t i = usageStart; i < recordedUsages.Size(); ++i) {
        const rhi::CommandUsageRecord& rec = recordedUsages[i];
        bool covered = false;
        if (rec.kind == rhi::ResourceKind::Buffer) {
            covered = findCoveringBuffer(rec.handle, rec.offset, rec.sizeBytes, rec.reads, rec.writes);
            if (!covered && rec.reads && !rec.writes) {
                for (u32 d = 0; d < verifiedDynamicReadCount; ++d) {
                    const VerifiedDynamicBufferRead& vr = verifiedDynamicReads[d];
                    if (vr.handle == rec.handle && vr.baseOffset == rec.offset && vr.sizeBytes == rec.sizeBytes) {
                        covered = true;
                        break;
                    }
                }
            }
        } else if (rec.kind == rhi::ResourceKind::Texture) {
            for (u32 j = 0; j < passInfo.usageCount; ++j) {
                const FrozenUseEntry& entry = *m_cachedUses.TryGet(static_cast<size_t>(passInfo.usageStart) + j);
                const rhi::ResourceUse& decl = entry.usage.use;
                if (decl.kind == rhi::ResourceKind::Texture && decl.handle == rec.handle) {
                    const bool declRead = !decl.writes || decl.needsOldContents;
                    if ((!rec.writes || decl.writes) && (!rec.reads || declRead)) {
                        covered = true;
                        break;
                    }
                }
            }
        }
        if (!covered) {
            outFailedKind = rec.kind;
            outFailedHandle = rec.handle;
            return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"),
                                               StringView("pass accessed a resource or byte range not covered by its declared uses"),
                                               passOrdinal});
        }
    }

    return Result<void>::Success();
}

Result<void> RenderPipeline::RecordPassRange(RenderContext& context, rhi::ResourceStateTracker& tracker,
                                             u32 firstPassIndex, u32 passCount) noexcept {
    const u32 endPass = firstPassIndex + passCount;
    for (u32 p = firstPassIndex; p < endPass; ++p) {
        const CompiledPassInfo& passInfo = *m_cachedPasses.TryGet(p);
        IRenderPass* pass = passInfo.pass;
        const u32 passOrdinal = p + 1u;

        if (passInfo.barrierCount > 0u) {
            const Span<const rhi::Barrier> passBarriers =
                    m_compiledBarriers.AsSpan().Subspan(passInfo.barrierStart, passInfo.barrierCount);
            const Result<void> barrierRecord = context.encoder->RecordBarriers(passBarriers);
            if (barrierRecord.IsErr()) {
                return FailPass(context, tracker, pass, barrierRecord.Code(), "failed to record pass barriers",
                                passOrdinal, rhi::ResourceKind::Buffer, 0);
            }
        }

        const size_t usageStart = context.encoder->UsageCount();
        const size_t streamByteStart = context.encoder->EncodedBytes().Size();
        const Result<void> executed = pass->Execute(context);
        if (executed.IsErr()) {
            return FailPass(context, tracker, pass, executed.Code(), "pass Execute failed", passOrdinal,
                            rhi::ResourceKind::Buffer, 0);
        }
        if (context.encoder->InRenderPass()) {
            return FailPass(context, tracker, pass, ErrorCode::InvalidState,
                            "pass returned with an unfinished render pass", passOrdinal, rhi::ResourceKind::Buffer, 0);
        }

        rhi::ResourceKind failedKind = rhi::ResourceKind::Buffer;
        rhi::u64 failedHandle = 0;
        const Result<void> verified =
                VerifyPassEncodedAccesses(context, p, usageStart, streamByteStart, failedKind, failedHandle);
        if (verified.IsErr()) {
            const char* msg = verified.GetError().message.Data() != nullptr
                                      ? verified.GetError().message.Data()
                                      : "pass accessed a resource not covered by its declared uses";
            return FailPass(context, tracker, pass, verified.Code(), msg, passOrdinal, failedKind, failedHandle);
        }

        if (m_lastExecutedSlots.Size() >= m_lastExecutedSlots.Capacity() &&
            !m_lastExecutedSlots.Reserve(m_lastExecutedSlots.Size() + 1u)) {
            return FailPass(context, tracker, pass, ErrorCode::OutOfMemory, "executed slot table allocation failed",
                            passOrdinal, rhi::ResourceKind::Buffer, 0);
        }
        (void)m_lastExecutedSlots.TryPushBack(passInfo.slot);
    }
    return Result<void>::Success();
}

Result<void> RenderPipeline::Render(RenderContext& context) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"), StringView("pipeline not initialized"), 0});
    }
    if (m_hasPendingSubmission) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"),
                      StringView("previous deferred frame submission is still pending"), 0});
    }
    if (context.device == nullptr || context.encoder == nullptr) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("Render.RenderPipeline"),
                      StringView("render context requires device and encoder"), 0});
    }
    if (context.device->IsLost()) {
        return Result<void>::Failure(
                Error{ErrorCode::DeviceLost, StringView("Render.RenderPipeline"), StringView("device is lost"), 0});
    }
    if (context.encoder->IsFinished()) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"), StringView("encoder is already finished"), 0});
    }
    if (context.encoder->InRenderPass()) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"),
                      StringView("encoder has an open render pass before pipeline execution"), 0});
    }
    m_lastExecutedSlots.Clear();
    m_lastFailedPassName = StringView();
    m_lastFailure = RenderFailureInfo{};
    if (context.activeViewport != nullptr && context.activeViewport->IsEmpty()) {
        return Result<void>::Success();
    }

    rhi::ResourceStateTracker& tracker = context.stateTracker != nullptr ? *context.stateTracker : m_tracker;

    // Phase 1: Freeze inputs, compile dependency graph, validate content validity, and compile barriers for ALL passes
    // before ANY pass Execute() is invoked.
    const Result<void> compiled = CompileFrame(context, tracker);
    if (compiled.IsErr()) {
        return compiled;
    }

    // Phase 2: Record barriers, execute each pass, and reverse-check encoded views/subresources/offsets.
    const Result<void> recorded = RecordPassRange(context, tracker, 0u, static_cast<u32>(m_cachedPasses.Size()));
    if (recorded.IsErr()) {
        return recorded;
    }

    // Phase 3: Commit state immediately (legacy mode) or defer until caller's device->Submit() succeeds.
    if (context.deferStateCommit) {
        m_hasPendingSubmission = true;
        m_pendingTracker = &tracker;
    } else {
        tracker.CommitSubmission();
        ++m_renderCount;
    }
    return Result<void>::Success();
}

Result<void> RenderPipeline::CommitFrameSubmission(rhi::SubmissionToken token) noexcept {
    if (!m_initialized || !m_hasPendingSubmission || m_pendingTracker == nullptr) {
        return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"),
                                           StringView("no pending frame submission to commit"), 0});
    }
    m_pendingTracker->CommitSubmission();
    m_pendingTracker = nullptr;
    m_hasPendingSubmission = false;
    m_lastPlanStats.lastSubmittedToken = token;
    ++m_renderCount;
    return Result<void>::Success();
}

void RenderPipeline::AbortFrameSubmission() noexcept {
    if (!m_hasPendingSubmission || m_pendingTracker == nullptr) {
        return;
    }
    m_pendingTracker->AbortSubmission();
    m_pendingTracker = nullptr;
    m_hasPendingSubmission = false;
    ++m_abortedCount;
}

void RenderPipeline::InvalidateTargetsInTracker(rhi::ResourceStateTracker& tracker,
                                                const rhi::CommandBuffer& failedCommandBuffer) noexcept {
    const Span<const rhi::CommandUsageRecord> usages = failedCommandBuffer.UsageSummary();
    for (size_t i = 0; i < usages.Size(); ++i) {
        const rhi::CommandUsageRecord& rec = usages[i];
        if (rec.writes) {
            tracker.InvalidateResourceContents(rec.kind, rec.handle, rec.offset, rec.sizeBytes);
        }
    }
}

void RenderPipeline::HandlePartialSubmissionFailure(const rhi::CommandBuffer& failedCommandBuffer) noexcept {
    rhi::ResourceStateTracker* tracker = m_pendingTracker != nullptr ? m_pendingTracker : &m_tracker;
    if (m_hasPendingSubmission) {
        tracker->AbortSubmission();
        m_hasPendingSubmission = false;
        m_pendingTracker = nullptr;
        ++m_abortedCount;
    }
    InvalidateTargetsInTracker(*tracker, failedCommandBuffer);
    m_hasValidCachedPlan = false;
}

Result<void> RenderPipeline::ExecuteSegmentedFrame(RenderContext& context, Span<const FrameSegmentSpec> segments,
                                                   SegmentPreSubmitFn preSubmit, void* preSubmitUserData,
                                                   SegmentedSubmitResult& outResult) noexcept {
    outResult = SegmentedSubmitResult{};
    outResult.totalSegments = static_cast<u32>(segments.Size());

    if (!m_initialized) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"), StringView("pipeline not initialized"), 0});
    }
    if (m_hasPendingSubmission) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"),
                      StringView("previous deferred frame submission is still pending"), 0});
    }
    if (context.device == nullptr || segments.IsEmpty()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.RenderPipeline"),
                                           StringView("segmented frame requires device and at least one segment"), 0});
    }
    if (context.device->IsLost()) {
        return Result<void>::Failure(
                Error{ErrorCode::DeviceLost, StringView("Render.RenderPipeline"), StringView("device is lost"), 0});
    }
    for (size_t s = 0; s < segments.Size(); ++s) {
        const FrameSegmentSpec& seg = segments[s];
        if (seg.encoder == nullptr || seg.outCommandBuffer == nullptr || seg.passCount == 0u) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.RenderPipeline"),
                                               StringView("invalid segment specification"), static_cast<u32>(s + 1u)});
        }
        if (seg.encoder->IsFinished() || seg.encoder->InRenderPass()) {
            return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Render.RenderPipeline"),
                                               StringView("segment encoder is finished or has an open pass"),
                                               static_cast<u32>(s + 1u)});
        }
        for (size_t prev = 0; prev < s; ++prev) {
            if (segments[prev].encoder == seg.encoder || segments[prev].outCommandBuffer == seg.outCommandBuffer) {
                return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.RenderPipeline"),
                                                   StringView("segments must use distinct encoders and command buffers"),
                                                   static_cast<u32>(s + 1u)});
            }
        }
    }

    m_lastExecutedSlots.Clear();
    m_lastFailedPassName = StringView();
    m_lastFailure = RenderFailureInfo{};
    if (context.activeViewport != nullptr && context.activeViewport->IsEmpty()) {
        outResult.allSucceeded = true;
        return Result<void>::Success();
    }

    rhi::ResourceStateTracker& tracker = context.stateTracker != nullptr ? *context.stateTracker : m_tracker;
    auto abortAllSegmentEncoders = [&]() noexcept {
        for (size_t s = 0; s < segments.Size(); ++s) {
            if (segments[s].encoder != nullptr) {
                segments[s].encoder->Abort();
            }
        }
    };

    // Phase 1: Whole-frame freeze, dependency compile, content validity & barrier compilation BEFORE any Execute/Submit.
    RenderContext localCtx = context;
    localCtx.encoder = segments[0].encoder;
    const Result<void> compiled = CompileFrame(localCtx, tracker);
    if (compiled.IsErr()) {
        abortAllSegmentEncoders();
        return compiled;
    }

    // Validate segments partition [0 .. enabledPassCount) contiguously.
    u32 cursor = 0;
    for (size_t s = 0; s < segments.Size(); ++s) {
        if (segments[s].firstPassIndex != cursor ||
            segments[s].passCount > m_cachedPasses.Size() - cursor) {
            tracker.AbortSubmission();
            abortAllSegmentEncoders();
            ++m_abortedCount;
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.RenderPipeline"),
                                               StringView("segments do not contiguously partition enabled passes"),
                                               static_cast<u32>(s + 1u)});
        }
        cursor += segments[s].passCount;
    }
    if (cursor != static_cast<u32>(m_cachedPasses.Size())) {
        tracker.AbortSubmission();
        abortAllSegmentEncoders();
        ++m_abortedCount;
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.RenderPipeline"),
                                           StringView("segments do not cover all enabled passes"), cursor});
    }

    // Phase 2: Record & reverse-check ALL segments and seal all CommandBuffers BEFORE any device write or Submit.
    for (size_t s = 0; s < segments.Size(); ++s) {
        localCtx.encoder = segments[s].encoder;
        const Result<void> rec = RecordPassRange(localCtx, tracker, segments[s].firstPassIndex, segments[s].passCount);
        if (rec.IsErr()) {
            abortAllSegmentEncoders();
            return rec;
        }
        const Result<void> finished = segments[s].encoder->FinishInto(*segments[s].outCommandBuffer);
        if (finished.IsErr()) {
            tracker.AbortSubmission();
            abortAllSegmentEncoders();
            m_lastExecutedSlots.Clear();
            ++m_abortedCount;
            return finished;
        }
    }

    // Phase 3: Submit segments in order. Only after all passes compiled & recorded cleanly do we flush writes & submit.
    rhi::SubmissionToken lastValidToken{};
    for (size_t s = 0; s < segments.Size(); ++s) {
        if (preSubmit != nullptr) {
            const Result<void> prep = preSubmit(static_cast<u32>(s), preSubmitUserData);
            if (prep.IsErr()) {
                tracker.AbortSubmission();
                if (s > 0u) {
                    // Replay and commit ONLY the already-submitted prefix segments [0 .. s-1].
                    const u32 prefixPasses = segments[s].firstPassIndex;
                    for (u32 p = 0; p < prefixPasses; ++p) {
                        const CompiledPassInfo& pi = *m_cachedPasses.TryGet(p);
                        if (tracker.BeginScope(++m_scopeCounter).IsOk()) {
                            for (u32 u = 0; u < pi.usageCount; ++u) {
                                (void)tracker.RecordUse(
                                        m_cachedUses.TryGet(static_cast<size_t>(pi.usageStart) + u)->usage.use);
                            }
                            (void)tracker.EndScope();
                        }
                    }
                    tracker.CommitSubmission();
                }
                outResult.succeededSegments = static_cast<u32>(s);
                outResult.failedSegmentIndex = static_cast<u32>(s);
                outResult.lastValidPrefixToken = lastValidToken;
                outResult.allSucceeded = false;
                outResult.presented = false;
                outResult.partialExecutionSuspected = false;
                m_lastPlanStats.lastSubmittedToken = lastValidToken;
                ++m_abortedCount;
                return prep;
            }
        }

        const Result<rhi::SubmissionToken> submitted = context.device->Submit(*segments[s].outCommandBuffer);
        if (submitted.IsErr()) {
            tracker.AbortSubmission();
            if (s > 0u) {
                // Commit exact state of succeeded prefix segments [0 .. s-1].
                const u32 prefixPasses = segments[s].firstPassIndex;
                for (u32 p = 0; p < prefixPasses; ++p) {
                    const CompiledPassInfo& pi = *m_cachedPasses.TryGet(p);
                    if (tracker.BeginScope(++m_scopeCounter).IsOk()) {
                        for (u32 u = 0; u < pi.usageCount; ++u) {
                            (void)tracker.RecordUse(
                                    m_cachedUses.TryGet(static_cast<size_t>(pi.usageStart) + u)->usage.use);
                        }
                        (void)tracker.EndScope();
                    }
                }
                tracker.CommitSubmission();
            }
            // Conservatively invalidate written targets of the failed segment (matching C07-01 MarkPartialExecutionFailure).
            InvalidateTargetsInTracker(tracker, *segments[s].outCommandBuffer);
            const u32 segFirst = segments[s].firstPassIndex;
            const u32 segEnd = segFirst + segments[s].passCount;
            for (u32 p = segFirst; p < segEnd; ++p) {
                const CompiledPassInfo& pi = *m_cachedPasses.TryGet(p);
                for (u32 u = 0; u < pi.usageCount; ++u) {
                    const rhi::ResourceUse& use =
                            m_cachedUses.TryGet(static_cast<size_t>(pi.usageStart) + u)->usage.use;
                    if (use.writes) {
                        tracker.InvalidateResourceContents(use.kind, use.handle, use.offset, use.sizeBytes);
                    }
                }
            }
            m_hasValidCachedPlan = false;
            outResult.succeededSegments = static_cast<u32>(s);
            outResult.failedSegmentIndex = static_cast<u32>(s);
            outResult.lastValidPrefixToken = lastValidToken;
            outResult.allSucceeded = false;
            outResult.presented = false;
            outResult.partialExecutionSuspected = true;
            m_lastPlanStats.lastSubmittedToken = lastValidToken;
            m_lastFailure.code = submitted.Code();
            m_lastFailure.passOrdinal = segFirst + 1u;
            m_lastFailure.passName = m_cachedPasses.TryGet(segFirst)->pass->Name();
            m_lastFailure.reason = submitted.GetError().message;
            m_lastFailedPassName = m_lastFailure.passName;
            ++m_abortedCount;
            return Result<void>::Failure(submitted.GetError());
        }
        lastValidToken = submitted.Value();
        outResult.succeededSegments = static_cast<u32>(s + 1u);
        outResult.lastValidPrefixToken = lastValidToken;
    }

    // All segments submitted cleanly: commit candidate tracker state and publish final token.
    tracker.CommitSubmission();
    m_lastPlanStats.lastSubmittedToken = lastValidToken;
    outResult.allSucceeded = true;
    ++m_renderCount;
    return Result<void>::Success();
}

} // namespace nova::render
