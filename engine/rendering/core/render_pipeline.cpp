#include "core/render_pipeline.hpp"

#include <string.h>
#include <utility>

#include "resources/format.hpp"
#include "sync/barrier_compiler.hpp"

#if defined(__clang__) || defined(__GNUC__)
#define NOVA_RENDER_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_RENDER_NOINLINE __declspec(noinline)
#else
#define NOVA_RENDER_NOINLINE
#endif

namespace nova::render {

namespace {

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
NOVA_RENDER_NOINLINE Result<void> MakePipeError(ErrorCode code, u32 pos) noexcept {
    return Result<void>::Failure(Error{code, StringView(), StringView(), pos});
}
#define NOVA_RP_ERR(code, msg, pos) MakePipeError((code), (pos))
#define NOVA_RP_MSG(msg) ""
#else
NOVA_RENDER_NOINLINE Result<void> MakePipeError(ErrorCode code, const char* msg, u32 pos) noexcept {
    return Result<void>::Failure(Error{code, StringView("Render.RenderPipeline"), StringView(msg), pos});
}
#define NOVA_RP_ERR(code, msg, pos) MakePipeError((code), (msg), (pos))
#define NOVA_RP_MSG(msg) (msg)
#endif

} // namespace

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
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
    (void)kind;
    return "";
#else
    switch (kind) {
        case DependencyKind::ReadAfterWrite: return "RAW";
        case DependencyKind::WriteAfterRead: return "WAR";
        case DependencyKind::WriteAfterWrite: return "WAW";
    }
    return "Unknown";
#endif
}

const char* PrimaryInvalidationReasonName(PlanInvalidationReason reasons) noexcept {
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
    return reasons == PlanInvalidationReason::None ? "None" : "";
#else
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
    if (HasInvalidation(reasons, PlanInvalidationReason::MergePolicyChanged)) {
        return "MergePolicyChanged";
    }
    if (HasInvalidation(reasons, PlanInvalidationReason::CullingPolicyChanged)) {
        return "CullingPolicyChanged";
    }
    if (HasInvalidation(reasons, PlanInvalidationReason::PlannedUploadsChanged)) {
        return "PlannedUploadsChanged";
    }
    if (HasInvalidation(reasons, PlanInvalidationReason::DirectOutputPolicyChanged)) {
        return "DirectOutputPolicyChanged";
    }
    if (HasInvalidation(reasons, PlanInvalidationReason::DiagnosticPolicyChanged)) {
        return "DiagnosticPolicyChanged";
    }
    if (HasInvalidation(reasons, PlanInvalidationReason::AttachmentTargetDescChanged)) {
        return "AttachmentTargetDescChanged";
    }
    return "Unknown";
#endif
}

const char* PassMergeCutReasonName(PassMergeCutReason reason) noexcept {
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
    return reason == PassMergeCutReason::None ? "None" : "";
#else
    switch (reason) {
        case PassMergeCutReason::None: return "None";
        case PassMergeCutReason::FirstPass: return "FirstPass";
        case PassMergeCutReason::MergingDisabled: return "MergingDisabled";
        case PassMergeCutReason::NotMergeablePass: return "NotMergeablePass";
        case PassMergeCutReason::SegmentBoundary: return "SegmentBoundary";
        case PassMergeCutReason::ForceSegmentBreak: return "ForceSegmentBreak";
        case PassMergeCutReason::TargetMismatch: return "TargetMismatch";
        case PassMergeCutReason::SurfaceChanged: return "SurfaceChanged";
        case PassMergeCutReason::SubsequentClear: return "SubsequentClear";
        case PassMergeCutReason::AttachmentDiscarded: return "AttachmentDiscarded";
        case PassMergeCutReason::SampledDependency: return "SampledDependency";
        case PassMergeCutReason::ReadbackBoundary: return "ReadbackBoundary";
        case PassMergeCutReason::StencilBoundary: return "StencilBoundary";
        case PassMergeCutReason::IncompatibleBarrier: return "IncompatibleBarrier";
        case PassMergeCutReason::ResolveTargetMismatch: return "ResolveTargetMismatch";
        case PassMergeCutReason::PartialViewportClear: return "PartialViewportClear";
    }
    return "Unknown";
#endif
}

PassUsage PassUsage::FromUse(const rhi::ResourceUse& use, bool isAttachment, rhi::LoadOp loadOp,
                             rhi::StoreOp storeOp, bool isTransient, bool isReadback) noexcept {
    PassUsage usage;
    usage.use = use;
    usage.isAttachment = isAttachment;
    usage.loadOp = loadOp;
    usage.storeOp = storeOp;
    usage.isTransient = isTransient;
    usage.isReadback = isReadback;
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

PassUsage PassUsage::ReadbackTextureRead(u64 textureHandle, u32 baseMip, u32 mipCount, u32 baseLayer, u32 layerCount,
                                         rhi::TextureAspect aspect) noexcept {
    PassUsage usage;
    usage.isReadback = true;
    usage.use = rhi::MakeTextureUse(textureHandle, baseMip, mipCount, baseLayer, layerCount, aspect,
                                    rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferRead,
                                    rhi::ResourceLayout::CopySrc, false, true, false, false, false);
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

PassUsage PassUsage::TransientColorAttachmentClear(u64 textureHandle, rhi::StoreOp storeOp, u32 baseMip,
                                                   u32 baseLayer) noexcept {
    PassUsage usage = ColorAttachmentClear(textureHandle, storeOp, baseMip, baseLayer);
    usage.isTransient = true;
    return usage;
}

PassUsage PassUsage::TransientColorAttachmentLoad(u64 textureHandle, rhi::StoreOp storeOp, u32 baseMip,
                                                  u32 baseLayer) noexcept {
    PassUsage usage = ColorAttachmentLoad(textureHandle, storeOp, baseMip, baseLayer);
    usage.isTransient = true;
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

PassUsage PassUsage::StencilAttachmentClear(u64 textureHandle, rhi::StoreOp storeOp, u32 baseMip,
                                            u32 baseLayer) noexcept {
    PassUsage usage;
    usage.isAttachment = true;
    usage.loadOp = rhi::LoadOp::Clear;
    usage.storeOp = storeOp;
    usage.use = rhi::MakeTextureUse(textureHandle, baseMip, 1, baseLayer, 1, rhi::TextureAspect::Stencil,
                                    rhi::PipelineStage::DepthStencilAttachment,
                                    rhi::AccessFlags::DepthStencilWrite,
                                    rhi::ResourceLayout::DepthStencilAttachment, true, false, true, true,
                                    storeOp == rhi::StoreOp::Discard);
    return usage;
}

PassUsage PassUsage::StencilAttachmentLoad(u64 textureHandle, rhi::StoreOp storeOp, u32 baseMip,
                                           u32 baseLayer) noexcept {
    PassUsage usage;
    usage.isAttachment = true;
    usage.loadOp = rhi::LoadOp::Load;
    usage.storeOp = storeOp;
    usage.use = rhi::MakeTextureUse(textureHandle, baseMip, 1, baseLayer, 1, rhi::TextureAspect::Stencil,
                                    rhi::PipelineStage::DepthStencilAttachment,
                                    rhi::AccessFlags::DepthStencilRead | rhi::AccessFlags::DepthStencilWrite,
                                    rhi::ResourceLayout::DepthStencilAttachment, true, true, true, false,
                                    storeOp == rhi::StoreOp::Discard);
    return usage;
}

PassUsage PassUsage::DepthStencilAttachmentClear(u64 textureHandle, rhi::StoreOp storeOp, u32 baseMip,
                                                 u32 baseLayer) noexcept {
    PassUsage usage;
    usage.isAttachment = true;
    usage.loadOp = rhi::LoadOp::Clear;
    usage.storeOp = storeOp;
    usage.use = rhi::MakeTextureUse(textureHandle, baseMip, 1, baseLayer, 1, rhi::TextureAspect::All,
                                    rhi::PipelineStage::DepthStencilAttachment,
                                    rhi::AccessFlags::DepthStencilWrite,
                                    rhi::ResourceLayout::DepthStencilAttachment, true, false, true, true,
                                    storeOp == rhi::StoreOp::Discard);
    return usage;
}

PassUsage PassUsage::DepthStencilAttachmentLoad(u64 textureHandle, rhi::StoreOp storeOp, u32 baseMip,
                                                u32 baseLayer) noexcept {
    PassUsage usage;
    usage.isAttachment = true;
    usage.loadOp = rhi::LoadOp::Load;
    usage.storeOp = storeOp;
    usage.use = rhi::MakeTextureUse(textureHandle, baseMip, 1, baseLayer, 1, rhi::TextureAspect::All,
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
        return NOVA_RP_ERR(ErrorCode::InvalidArgument, "invalid usage list parameters", 0);
    }
    m_entries = Array<PassUsage>(allocator);
    if (!m_entries.Reserve(capacity)) {
        m_entries.Reset();
        return NOVA_RP_ERR(ErrorCode::OutOfMemory, "usage list allocation failed", 1);
    }
    return Result<void>::Success();
}

Result<void> PassUsageList::Add(const PassUsage& usage) noexcept {
    if (!m_entries.GetAllocator().IsValid()) {
        return NOVA_RP_ERR(ErrorCode::InvalidState, "usage list not initialized", 0);
    }
    if (m_entries.Size() >= m_entries.Capacity() && !m_entries.Reserve(m_entries.Size() + 1)) {
        return NOVA_RP_ERR(ErrorCode::OutOfMemory, "usage list allocation failed", 1);
    }
    if (!m_entries.TryPushBack(usage)) {
        return NOVA_RP_ERR(ErrorCode::OutOfMemory, "usage list push failed", 2);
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
[[nodiscard]] bool CopyArrayPreserveCapacity(const rhi::detail::PodVec<T>& src, rhi::detail::PodVec<T>& dst) noexcept {
    return dst.AssignCopy(src.Data(), src.Size());
}

struct SeenAttachmentSubresource {
    u64 texture = 0;
    u32 baseMip = 0;
    u32 mipCount = 0;
    u32 baseLayer = 0;
    u32 layerCount = 0;
    rhi::TextureAspect aspect = rhi::TextureAspect::Color;
};

[[nodiscard]] bool SubresourceRangeEqual(const rhi::SubresourceRange& a, const rhi::SubresourceRange& b) noexcept {
    return a.baseMipLevel == b.baseMipLevel && a.mipLevelCount == b.mipLevelCount &&
           a.baseArrayLayer == b.baseArrayLayer && a.layerCount == b.layerCount && a.aspect == b.aspect;
}

[[nodiscard]] bool ColorAttachmentEqual(const rhi::RenderPassColorAttachment& a,
                                        const rhi::RenderPassColorAttachment& b) noexcept {
    return a.view == b.view && a.resolveTarget == b.resolveTarget && a.loadOp == b.loadOp &&
           a.storeOp == b.storeOp && FloatToBits(a.clearValue.r) == FloatToBits(b.clearValue.r) &&
           FloatToBits(a.clearValue.g) == FloatToBits(b.clearValue.g) &&
           FloatToBits(a.clearValue.b) == FloatToBits(b.clearValue.b) &&
           FloatToBits(a.clearValue.a) == FloatToBits(b.clearValue.a);
}

[[nodiscard]] bool DepthStencilAttachmentEqual(const rhi::RenderPassDepthStencilAttachment& a,
                                               const rhi::RenderPassDepthStencilAttachment& b) noexcept {
    return a.view == b.view && a.depthLoadOp == b.depthLoadOp && a.depthStoreOp == b.depthStoreOp &&
           FloatToBits(a.depthClearValue) == FloatToBits(b.depthClearValue) &&
           a.depthReadOnly == b.depthReadOnly && a.stencilLoadOp == b.stencilLoadOp &&
           a.stencilStoreOp == b.stencilStoreOp && a.stencilClearValue == b.stencilClearValue;
}

[[nodiscard]] bool RenderPassAttachmentDescEqual(const RenderPassAttachmentDesc& a,
                                                 const RenderPassAttachmentDesc& b) noexcept {
    if (a.colorAttachmentCount != b.colorAttachmentCount || a.hasDepthStencil != b.hasDepthStencil ||
        a.targetsDefaultFramebuffer != b.targetsDefaultFramebuffer ||
        a.surfaceExtent.width != b.surfaceExtent.width || a.surfaceExtent.height != b.surfaceExtent.height ||
        a.renderArea.x != b.renderArea.x || a.renderArea.y != b.renderArea.y ||
        a.renderArea.width != b.renderArea.width || a.renderArea.height != b.renderArea.height ||
        a.usesStencil != b.usesStencil || a.isEmptyClearOnly != b.isEmptyClearOnly) {
        return false;
    }
    for (u32 c = 0; c < a.colorAttachmentCount && c < rhi::kMaxRenderPassColorAttachments; ++c) {
        if (!ColorAttachmentEqual(a.colorAttachments[c], b.colorAttachments[c])) {
            return false;
        }
    }
    if (a.hasDepthStencil && !DepthStencilAttachmentEqual(a.depthStencil, b.depthStencil)) {
        return false;
    }
    return true;
}

[[nodiscard]] bool UsesIntersectRaw(const rhi::ResourceUse& a, u64 aBufSize,
                                    const rhi::ResourceUse& b, u64 bBufSize) noexcept {
    if (a.kind != b.kind || a.handle != b.handle) {
        return false;
    }
    if (a.kind == rhi::ResourceKind::Buffer) {
        u64 aEnd = 0;
        u64 bEnd = 0;
        if (!ResolveBufferRange(a.offset, a.sizeBytes, aBufSize, aEnd) ||
            !ResolveBufferRange(b.offset, b.sizeBytes, bBufSize, bEnd)) {
            return true;
        }
        return BufferRangesIntersect(a.offset, aEnd, b.offset, bEnd);
    }
    return TextureSubresourcesIntersect(a, b);
}

[[nodiscard]] bool WriterCoversRaw(const rhi::ResourceUse& writer, u64 wBufSize,
                                   const rhi::ResourceUse& reader, u64 rBufSize) noexcept {
    if (writer.kind != reader.kind || writer.handle != reader.handle) {
        return false;
    }
    if (writer.kind == rhi::ResourceKind::Buffer) {
        u64 wEnd = 0;
        u64 rEnd = 0;
        if (!ResolveBufferRange(writer.offset, writer.sizeBytes, wBufSize, wEnd) ||
            !ResolveBufferRange(reader.offset, reader.sizeBytes, rBufSize, rEnd)) {
            return false;
        }
        return BufferRangeCovers(writer.offset, wEnd, reader.offset, rEnd);
    }
    return TextureSubresourceCovers(writer, reader.baseMipLevel, reader.mipLevelCount, reader.baseArrayLayer,
                                    reader.layerCount, reader.aspect);
}

} // namespace

// ---- RenderPipeline -------------------------------------------------------

Result<void> RenderPipeline::Initialize(AllocatorContext allocator, size_t passCapacity,
                                        size_t pendingUseCapacity) noexcept {
    if (!allocator.IsValid() || passCapacity == 0 || pendingUseCapacity == 0) {
        return NOVA_RP_ERR(ErrorCode::InvalidArgument, "invalid pipeline parameters", 0);
    }
    if (m_hasPendingSubmission) {
        if (m_pendingTracker != nullptr) {
            m_pendingTracker->AbortSubmission();
        }
        m_pendingTracker = nullptr;
        m_hasPendingSubmission = false;
    }
    m_initialized = false;
    m_allocator = allocator;
    m_passes = rhi::detail::PodVec<PassEntry>(allocator);
    m_lastExecutedSlots = rhi::detail::PodVec<PassSlot>(allocator);
    m_scratchPasses = rhi::detail::PodVec<CompiledPassInfo>(allocator);
    m_scratchUses = rhi::detail::PodVec<FrozenUseEntry>(allocator);
    m_scratchUploads = rhi::detail::PodVec<FrozenUploadEntry>(allocator);
    m_scratchAttachments = rhi::detail::PodVec<FrozenPassAttachEntry>(allocator);
    m_scratchEdges = rhi::detail::PodVec<PassDependencyEdge>(allocator);
    m_scratchLifetimes = rhi::detail::PodVec<ResourceLifetimeEntry>(allocator);
    m_scratchMergedBarriers = rhi::detail::PodVec<rhi::Barrier>(allocator);
    m_compiledBarriers = rhi::detail::PodVec<rhi::Barrier>(allocator);
    m_physicalBarriers = rhi::detail::PodVec<rhi::Barrier>(allocator);
    m_compiledPhysicalPasses = rhi::detail::PodVec<PhysicalPassInfo>(allocator);
    m_scratchLiveMask = rhi::detail::PodVec<uint8_t>(allocator);
    m_scratchPreflightSegments = rhi::detail::PodVec<rhi::PlannedSegmentDesc>(allocator);
    m_scratchPreflightUploads = rhi::detail::PodVec<rhi::PlannedUploadDesc>(allocator);
    m_committedVersions = rhi::detail::PodVec<ResourceVersionEntry>(allocator);
    m_passTimings = rhi::detail::PodVec<RenderGraphPassTimingEntry>(allocator);
    m_cachedPasses = rhi::detail::PodVec<CompiledPassInfo>(allocator);
    m_cachedUses = rhi::detail::PodVec<FrozenUseEntry>(allocator);
    m_cachedUploads = rhi::detail::PodVec<FrozenUploadEntry>(allocator);
    m_cachedAttachments = rhi::detail::PodVec<FrozenPassAttachEntry>(allocator);
    m_cachedEdges = rhi::detail::PodVec<PassDependencyEdge>(allocator);
    m_cachedLifetimes = rhi::detail::PodVec<ResourceLifetimeEntry>(allocator);

    auto resetAllTables = [&]() noexcept {
        m_passes.Reset();
        m_lastExecutedSlots.Reset();
        m_scratchPasses.Reset();
        m_scratchUses.Reset();
        m_scratchUploads.Reset();
        m_scratchAttachments.Reset();
        m_scratchEdges.Reset();
        m_scratchLifetimes.Reset();
        m_scratchMergedBarriers.Reset();
        m_compiledBarriers.Reset();
        m_physicalBarriers.Reset();
        m_compiledPhysicalPasses.Reset();
        m_scratchLiveMask.Reset();
        m_scratchPreflightSegments.Reset();
        m_scratchPreflightUploads.Reset();
        m_committedVersions.Reset();
        m_passTimings.Reset();
        m_cachedPasses.Reset();
        m_cachedUses.Reset();
        m_cachedUploads.Reset();
        m_cachedAttachments.Reset();
        m_cachedEdges.Reset();
        m_cachedLifetimes.Reset();
        m_scratchPassUses.Clear();
    };

    const size_t useReserve = pendingUseCapacity < 64u ? 64u : pendingUseCapacity;
    const size_t uploadReserve = 32u;
    if (!m_passes.Reserve(passCapacity) || !m_lastExecutedSlots.Reserve(passCapacity) ||
        !m_scratchPasses.Reserve(passCapacity) || !m_cachedPasses.Reserve(passCapacity) ||
        !m_passTimings.Reserve(passCapacity) ||
        !m_scratchAttachments.Reserve(passCapacity) || !m_cachedAttachments.Reserve(passCapacity) ||
        !m_compiledPhysicalPasses.Reserve(passCapacity) || !m_scratchLiveMask.Reserve(passCapacity) ||
        !m_scratchUses.Reserve(useReserve) || !m_cachedUses.Reserve(useReserve) ||
        !m_scratchUploads.Reserve(uploadReserve) || !m_cachedUploads.Reserve(uploadReserve) ||
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
        !m_scratchEdges.Reserve(useReserve) || !m_cachedEdges.Reserve(useReserve) ||
#endif
        !m_scratchLifetimes.Reserve(useReserve) || !m_cachedLifetimes.Reserve(useReserve) ||
        !m_committedVersions.Reserve(useReserve) ||
        !m_scratchMergedBarriers.Reserve(useReserve) || !m_compiledBarriers.Reserve(useReserve) ||
        !m_physicalBarriers.Reserve(useReserve)) {
        resetAllTables();
        return NOVA_RP_ERR(ErrorCode::OutOfMemory, "pass table allocation failed", 1);
    }
    const Result<void> passUsesInit = m_scratchPassUses.Initialize(allocator, 32u);
    if (passUsesInit.IsErr()) {
        resetAllTables();
        return passUsesInit;
    }
    const Result<void> trackerResult = m_tracker.Initialize(allocator, pendingUseCapacity);
    if (trackerResult.IsErr()) {
        resetAllTables();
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
    m_cachedPeakTransientAttachments = 0;
    m_cachedPeakTransientBytes = 0;
    m_cachedLivePassCount = 0;
    m_cachedCulledPassCount = 0;
    m_cachedSkippedUploadCount = 0;
    m_cachedEnableDeadPassCulling = true;
    m_cachedEnablePassMerging = true;
    m_cachedGenerateDiagnosticEdges = false;
    m_cachedAllowDirectDefaultFramebuffer = false;
    m_cachedHasReadback = false;
    m_cachedHasPostProcess = false;
    m_cachedRequiresRollbackIsolation = false;
    m_cachedHostBlitActive = false;
    m_cachedDefaultFramebufferExtent = rhi::Extent2D{0, 0};
    m_cachedSurfaceGeneration = 0;
    m_hasValidCachedPlan = false;
    m_diagnosticEdgesValid = false;
    m_lastCompileFailed = false;
    m_pendingDeviceEpochReset = false;

    m_registrationRevision = 0;
    m_renderCount = 0;
    m_abortedCount = 0;
    m_nextSequence = 0;
    m_scopeCounter = 0;
    m_cacheHitCount = 0;
    m_cacheMissCount = 0;
    m_recompileCount = 0;
    m_deviceEpochRecoveryCount = 0;
    m_activeDeviceEpoch = 0;
    m_hasPendingSubmission = false;
    m_pendingTracker = nullptr;
    m_lastFailedPassName = StringView();
    m_lastFailure = RenderFailureInfo{};
    m_lastPlanStats = FramePlanStats{};
    m_lastTransientPeakReport = RenderGraphTransientPeakReport{};
    m_lastOutputDecision = OutputTargetDecision{};
    m_hasExecutionDiagnostics = false;
    m_initialized = true;
    return Result<void>::Success();
}

void RenderPipeline::InvalidatePlanCache() noexcept {
    m_hasValidCachedPlan = false;
    m_diagnosticEdgesValid = false;
}

Result<void> RenderPipeline::RecoverFromDeviceEpochReset(u64 newDeviceEpoch) noexcept {
    if (!m_initialized) {
        return NOVA_RP_ERR(ErrorCode::InvalidState, "pipeline not initialized", 0);
    }
    if (newDeviceEpoch == 0u) {
        return NOVA_RP_ERR(ErrorCode::InvalidArgument, "device epoch reset requires nonzero epoch", 1);
    }

    if (m_hasPendingSubmission) {
        if (m_pendingTracker != nullptr) {
            m_pendingTracker->AbortSubmission();
        }
        m_pendingTracker = nullptr;
        m_hasPendingSubmission = false;
    }

    // Release all stale per-epoch tracker registrations, transient attachment refs,
    // committed resource versions, and cached compiled plans cleanly (0 leaks).
    m_tracker.Reset();
    m_committedVersions.Clear();
    m_lastExecutedSlots.Clear();
    m_passTimings.Clear();
    m_cachedPasses.Clear();
    m_cachedUses.Clear();
    m_cachedUploads.Clear();
    m_cachedAttachments.Clear();
    m_cachedEdges.Clear();
    m_cachedLifetimes.Clear();
    m_compiledPhysicalPasses.Clear();
    m_compiledBarriers.Clear();
    m_physicalBarriers.Clear();
    m_scratchPasses.Clear();
    m_scratchUses.Clear();
    m_scratchUploads.Clear();
    m_scratchAttachments.Clear();
    m_scratchEdges.Clear();
    m_scratchLifetimes.Clear();
    m_scratchMergedBarriers.Clear();
    m_scratchLiveMask.Clear();
    m_scratchPreflightSegments.Clear();
    m_scratchPreflightUploads.Clear();
    m_scratchPassUses.Clear();

    m_cachedViewport = ViewportSnapshot{};
    m_cachedSceneColorView = rhi::TextureViewHandle{};
    m_cachedSceneDepthView = rhi::TextureViewHandle{};
    m_cachedSwapchainView = rhi::TextureViewHandle{};
    m_cachedDeviceEpoch = static_cast<rhi::u32>(newDeviceEpoch & UINT64_C(0xFFFFFFFF));
    m_cachedOffscreenPeakBytes = 0u;
    m_cachedPeakTransientAttachments = 0u;
    m_cachedPeakTransientBytes = 0u;
    m_cachedLivePassCount = 0u;
    m_cachedCulledPassCount = 0u;
    m_cachedSkippedUploadCount = 0u;
    m_hasValidCachedPlan = false;
    m_diagnosticEdgesValid = false;
    m_lastCompileFailed = false;
    m_pendingDeviceEpochReset = true;

    ++m_deviceEpochRecoveryCount;
    m_activeDeviceEpoch = newDeviceEpoch;
    m_lastFailedPassName = StringView();
    m_lastFailure = RenderFailureInfo{};
    m_lastOutputDecision = OutputTargetDecision{};

    m_lastPlanStats.deviceEpoch = m_cachedDeviceEpoch;
    m_lastPlanStats.enabledPassCount = 0u;
    m_lastPlanStats.livePassCount = 0u;
    m_lastPlanStats.culledPassCount = 0u;
    m_lastPlanStats.physicalPassCount = 0u;
    m_lastPlanStats.mergedPassCount = 0u;
    m_lastPlanStats.declaredUseCount = 0u;
    m_lastPlanStats.edgeCount = 0u;
    m_lastPlanStats.rawBarrierCount = 0u;
    m_lastPlanStats.barrierCount = 0u;
    m_lastPlanStats.resourceCount = 0u;
    m_lastPlanStats.plannedUploadCount = 0u;
    m_lastPlanStats.skippedPlannedUploadCount = 0u;
    m_lastPlanStats.offscreenTexturePeakBytes = 0u;
    m_lastPlanStats.compileDurationNs = 0u;
    m_lastPlanStats.compileDurationAvailable = false;
    m_lastPlanStats.diagnosticEdgesGenerated = false;
    m_lastPlanStats.cacheHit = false;
    m_lastPlanStats.invalidationReasons = PlanInvalidationReason::DeviceEpochChanged;
    m_lastPlanStats.lastSubmittedToken = rhi::SubmissionToken{};

    m_lastTransientPeakReport = RenderGraphTransientPeakReport{};
    m_lastTransientPeakReport.compiledPlanEpoch = newDeviceEpoch;
    m_lastTransientPeakReport.recompileCount = m_recompileCount;
    m_lastTransientPeakReport.lastInvalidationReason = PlanInvalidationReason::DeviceEpochChanged;
    m_hasExecutionDiagnostics = true;
    return Result<void>::Success();
}

RenderGraphExecutionDiagnostics RenderPipeline::QueryExecutionDiagnostics() const noexcept {
    RenderGraphExecutionDiagnostics snapshot{};
    snapshot.passTimings = m_passTimings.AsSpan();
    snapshot.transientPeak = m_lastTransientPeakReport;
    snapshot.deviceEpochRecoveryCount = m_deviceEpochRecoveryCount;
    snapshot.activeDeviceEpoch = m_activeDeviceEpoch;
    snapshot.valid = m_hasExecutionDiagnostics;
    return snapshot;
}

rhi::u64 RenderPipeline::ContentVersion(rhi::ResourceKind kind, rhi::u64 handle) const noexcept {
    for (size_t i = 0; i < m_committedVersions.Size(); ++i) {
        const ResourceVersionEntry* entry = m_committedVersions.TryGet(i);
        if (entry->kind == kind && entry->handle == handle) {
            return entry->committedVersion;
        }
    }
    return 0u;
}

void RenderPipeline::AdvanceCommittedContentVersion(rhi::ResourceKind kind, rhi::u64 handle) noexcept {
    if (handle == 0u) {
        return;
    }
    for (size_t i = 0; i < m_committedVersions.Size(); ++i) {
        ResourceVersionEntry* entry = m_committedVersions.TryGet(i);
        if (entry->kind == kind && entry->handle == handle) {
            ++entry->committedVersion;
            return;
        }
    }
    if (m_committedVersions.Size() >= m_committedVersions.Capacity() &&
        !m_committedVersions.Reserve(m_committedVersions.Size() + 16u)) {
        return;
    }
    ResourceVersionEntry fresh{};
    fresh.kind = kind;
    fresh.handle = handle;
    fresh.committedVersion = 1u;
    (void)m_committedVersions.TryPushBack(fresh);
}

void RenderPipeline::CommitContentVersionsForPassRange(u32 firstPassIndex, u32 passCount) noexcept {
    const u32 endPass = firstPassIndex + passCount;
    for (u32 p = firstPassIndex; p < endPass && p < static_cast<u32>(m_cachedPasses.Size()); ++p) {
        const CompiledPassInfo& pi = *m_cachedPasses.TryGet(p);
        if (pi.culled) {
            continue;
        }
        for (u32 u = 0; u < pi.usageCount; ++u) {
            const rhi::ResourceUse& use = m_cachedUses.TryGet(static_cast<size_t>(pi.usageStart) + u)->usage.use;
            if (use.writes && !use.discardContents) {
                AdvanceCommittedContentVersion(use.kind, use.handle);
            }
        }
    }
}

void RenderPipeline::CommitContentVersionsForUploads(u32 uploadCount) noexcept {
    for (u32 i = 0; i < uploadCount && i < static_cast<u32>(m_cachedUploads.Size()); ++i) {
        const FrozenUploadEntry& up = *m_cachedUploads.TryGet(i);
        if (up.live && up.buffer.IsValid() && up.sizeBytes > 0u) {
            AdvanceCommittedContentVersion(rhi::ResourceKind::Buffer, up.buffer.value);
        }
    }
}

Result<void> RenderPipeline::RegisterPass(IRenderPass* pass) noexcept {
    if (!m_initialized) {
        return NOVA_RP_ERR(ErrorCode::InvalidState, "pipeline not initialized", 0);
    }
    if (pass == nullptr) {
        return NOVA_RP_ERR(ErrorCode::InvalidArgument, "cannot register null pass", 1);
    }
    const PassSlot slot = pass->Slot();
    if (slot != PassSlot::PreWorld2D && (slot < PassSlot::World2DOpaque || slot > PassSlot::PresentBlit)) {
        return NOVA_RP_ERR(ErrorCode::InvalidArgument, "invalid pass slot", 1);
    }
    for (size_t i = 0; i < m_passes.Size(); ++i) {
        const PassEntry* entry = m_passes.TryGet(i);
        if (entry->pass == pass) {
            return NOVA_RP_ERR(ErrorCode::AlreadyExists, "pass already registered", static_cast<u32>(i + 1));
        }
        if (entry->pass->Name() == pass->Name()) {
            return NOVA_RP_ERR(ErrorCode::AlreadyExists, "pass with duplicate name already registered", static_cast<u32>(i + 1));
        }
    }
    if (!m_passes.Reserve(m_passes.Size() + 1)) {
        return NOVA_RP_ERR(ErrorCode::OutOfMemory, "pass table allocation failed", 2);
    }
    PassEntry entry;
    entry.pass = pass;
    entry.slot = slot;
    entry.sequence = m_nextSequence++;
    if (!m_passes.TryPushBack(entry)) {
        return NOVA_RP_ERR(ErrorCode::OutOfMemory, "pass table push failed", 3);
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
        return NOVA_RP_ERR(ErrorCode::InvalidState, "pipeline not initialized", 0);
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
    return NOVA_RP_ERR(ErrorCode::NotFound, "pass is not registered", 0);
}

IRenderPass* RenderPipeline::PassAt(size_t index) const noexcept {
    const PassEntry* entry = m_passes.TryGet(index);
    return entry != nullptr ? entry->pass : nullptr;
}

NOVA_RENDER_NOINLINE Result<void> RenderPipeline::FailPass(RenderContext& context, rhi::ResourceStateTracker& tracker, IRenderPass* pass,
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
    m_passTimings.Clear();
    m_hasPendingSubmission = false;
    m_pendingTracker = nullptr;
    tracker.AbortSubmission();
    if (context.encoder != nullptr) {
        context.encoder->Abort();
    }
    ++m_abortedCount;
    return Result<void>::Failure(
            Error{code, StringView(NOVA_RP_MSG("Render.RenderPipeline")), StringView(message), passOrdinal});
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

NOVA_RENDER_NOINLINE Result<void> RenderPipeline::FreezeAndValidateInputs(const RenderContext& context, rhi::ResourceStateTracker& tracker,
                                                     Span<const FrameSegmentSpec> segments,
                                                     ViewportSnapshot& outViewport,
                                                     OutputTargetDecision& outOutputDecision,
                                                     u32& outFailedPassOrdinal, IRenderPass*& outFailedPass,
                                                     rhi::ResourceKind& outFailedKind,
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
        const SafeAreaInsets safeArea = context.activeViewport->SafeArea();
        outViewport.safeLeftBits = FloatToBits(safeArea.left);
        outViewport.safeTopBits = FloatToBits(safeArea.top);
        outViewport.safeRightBits = FloatToBits(safeArea.right);
        outViewport.safeBottomBits = FloatToBits(safeArea.bottom);
        outViewport.enabled = context.activeViewport->IsEnabled();
    }

    m_scratchPasses.Clear();
    m_scratchUses.Clear();
    m_scratchUploads.Clear();
    m_scratchAttachments.Clear();

    const rhi::u32 deviceEpoch = context.device->GetEpoch();

    auto failFreeze = [&](ErrorCode code, u32 pos, bool invalidatePlan, u32 passOrd, IRenderPass* passPtr,
                          rhi::ResourceKind kind, u64 handle, const char* msg) noexcept -> Result<void> {
        (void)msg;
        if (invalidatePlan) {
            m_hasValidCachedPlan = false;
        }
        outFailedPassOrdinal = passOrd;
        outFailedPass = passPtr;
        outFailedKind = kind;
        outFailedHandle = handle;
        return NOVA_RP_ERR(code, msg, pos);
    };
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
#define NOVA_FREEZE_FAIL(code, pos, inv, pord, pptr, kind, h, msg) \
    failFreeze((code), (pos), (inv), (pord), (pptr), (kind), (h), nullptr)
#else
#define NOVA_FREEZE_FAIL(code, pos, inv, pord, pptr, kind, h, msg) \
    failFreeze((code), (pos), (inv), (pord), (pptr), (kind), (h), (msg))
#endif

    // Pre-validate planned buffer uploads BEFORE any pass Execute or device write (RFC-0013 §07).
    for (size_t i = 0; i < context.plannedUploads.Size(); ++i) {
        const PlannedBufferUpload& up = context.plannedUploads[i];
        const u32 upPos = static_cast<u32>(i + 1u);
        if ((segments.IsEmpty() && (!context.deferStateCommit || up.segmentIndex != 0u)) ||
            (!segments.IsEmpty() && (!context.autoFlushPlannedUploads || up.segmentIndex >= segments.Size())) ||
            (i > 0u && (up.segmentIndex < context.plannedUploads[i - 1u].segmentIndex ||
                        (up.segmentIndex == context.plannedUploads[i - 1u].segmentIndex &&
                         up.beforePassIndex < context.plannedUploads[i - 1u].beforePassIndex)))) {
            return NOVA_FREEZE_FAIL(ErrorCode::InvalidArgument, upPos, false, 0u, nullptr, rhi::ResourceKind::Buffer,
                                    up.buffer.value, "planned upload has no valid ordered submission point");
        }
        if (!up.buffer.IsValid()) {
            return NOVA_FREEZE_FAIL(ErrorCode::InvalidHandle, upPos, true, 0u, nullptr, rhi::ResourceKind::Buffer,
                                    up.buffer.value, "planned buffer upload handle is invalid");
        }
        if (up.buffer.DeviceEpoch() != deviceEpoch) {
            return NOVA_FREEZE_FAIL(ErrorCode::CrossContext, upPos, true, 0u, nullptr, rhi::ResourceKind::Buffer,
                                    up.buffer.value, "planned buffer upload belongs to another device epoch");
        }
        if (up.bytes.Data() == nullptr || up.bytes.Size() == 0u) {
            return NOVA_FREEZE_FAIL(ErrorCode::InvalidArgument, upPos, true, 0u, nullptr, rhi::ResourceKind::Buffer,
                                    up.buffer.value, "planned buffer upload must supply non-empty source data");
        }
        const Result<rhi::NormalizedBufferDesc> bdesc = context.device->GetBufferDesc(up.buffer);
        if (bdesc.IsErr()) {
            const ErrorCode errCode =
                    bdesc.Code() == ErrorCode::CrossContext ? ErrorCode::CrossContext : ErrorCode::InvalidHandle;
            return NOVA_FREEZE_FAIL(errCode, upPos, true, 0u, nullptr, rhi::ResourceKind::Buffer, up.buffer.value,
                                    "planned buffer upload targets stale or destroyed buffer");
        }
        const u64 uploadSize = static_cast<u64>(up.bytes.Size());
        if (!rhi::HasUsage(bdesc.Value().usage, rhi::BufferUsage::CopyDst) &&
            !rhi::HasUsage(bdesc.Value().usage, rhi::BufferUsage::MapWrite)) {
            return NOVA_FREEZE_FAIL(ErrorCode::InvalidArgument, upPos, false, 0u, nullptr, rhi::ResourceKind::Buffer,
                                    up.buffer.value, "planned upload requires a host-writable buffer");
        }
        if (up.offset > bdesc.Value().size || uploadSize > bdesc.Value().size - up.offset) {
            return NOVA_FREEZE_FAIL(ErrorCode::InvalidArgument, upPos, true, 0u, nullptr, rhi::ResourceKind::Buffer,
                                    up.buffer.value, "planned buffer upload byte range exceeds buffer size");
        }
        if (!tracker.HasResource(rhi::ResourceKind::Buffer, up.buffer.value)) {
            const Result<void> reg = tracker.RegisterBuffer(up.buffer.value, bdesc.Value().size);
            if (reg.IsErr() && reg.Code() != ErrorCode::AlreadyExists) {
                outFailedKind = rhi::ResourceKind::Buffer;
                outFailedHandle = up.buffer.value;
                return reg;
            }
        }
        if (m_scratchUploads.Size() >= m_scratchUploads.Capacity() &&
            !m_scratchUploads.Reserve(m_scratchUploads.Size() + 16u)) {
            return NOVA_FREEZE_FAIL(ErrorCode::OutOfMemory, upPos, false, 0u, nullptr, rhi::ResourceKind::Buffer, 0u,
                                    "planned upload table allocation failed");
        }
        FrozenUploadEntry fu{};
        fu.buffer = up.buffer;
        fu.offset = up.offset;
        fu.sizeBytes = uploadSize;
        fu.segmentIndex = up.segmentIndex;
        fu.beforePassIndex = up.beforePassIndex;
        fu.exclusiveToPass = up.exclusiveToPass;
        fu.dynamicSize = up.dynamicSize;
        fu.live = true;
        (void)m_scratchUploads.TryPushBack(fu);
    }

    // Evaluate safe direct FBO 0 output route decision for this frame.
    OutputTargetRequest routeReq{};
    routeReq.surfaceExtent = context.defaultFramebufferExtent;
    if (routeReq.surfaceExtent.width == 0u && routeReq.surfaceExtent.height == 0u &&
        context.activeViewport != nullptr) {
        routeReq.surfaceExtent = context.activeViewport->TargetExtent();
    }
    if (routeReq.surfaceExtent.width == 0u && routeReq.surfaceExtent.height == 0u &&
        !context.allowDirectDefaultFramebuffer) {
        // Legacy callers that do not specify a surface extent use managed offscreen targets.
        routeReq.surfaceExtent = rhi::Extent2D{1u, 1u};
    }
    if (context.activeViewport != nullptr) {
        routeReq.renderExtent = context.activeViewport->TargetExtent();
    } else {
        routeReq.renderExtent = routeReq.surfaceExtent;
    }
    routeReq.allowDirectDefaultFramebuffer = context.allowDirectDefaultFramebuffer;
    routeReq.surfaceAvailable = routeReq.surfaceExtent.width > 0u && routeReq.surfaceExtent.height > 0u;
    routeReq.hasPostProcess = context.hasPostProcess;
    routeReq.hasReadback = context.hasReadback;
    routeReq.requiresRollbackIsolation =
            context.requiresRollbackIsolation || (segments.Size() > 1u && context.allowDirectDefaultFramebuffer);
    routeReq.hostBlitActive = context.hostBlitActive;
    outOutputDecision = SelectOutputTargetRoute(routeReq);

    auto findSegmentForPass = [&](u32 passIdx) noexcept -> u32 {
        for (size_t s = 0; s < segments.Size(); ++s) {
            if (passIdx >= segments[s].firstPassIndex &&
                passIdx < segments[s].firstPassIndex + segments[s].passCount) {
                return static_cast<u32>(s);
            }
        }
        return 0u;
    };

    auto resolveAttachmentView = [&](u32 passOrd, IRenderPass* passPtr, rhi::TextureViewHandle view, u64& outTex,
                                     rhi::SubresourceRange& outRange, rhi::Extent3D* outExtent,
                                     rhi::Format& outFormat, u32& outSamples) noexcept -> Result<void> {
        if (!view.IsValid()) {
            return NOVA_FREEZE_FAIL(ErrorCode::InvalidHandle, passOrd, false, passOrd, passPtr,
                                    rhi::ResourceKind::TextureView, view.value, "DescribeRenderPass view is invalid");
        }
        if (view.DeviceEpoch() != deviceEpoch) {
            return NOVA_FREEZE_FAIL(ErrorCode::CrossContext, passOrd, true, passOrd, passPtr,
                                    rhi::ResourceKind::TextureView, view.value,
                                    "DescribeRenderPass view belongs to another epoch");
        }
        const Result<rhi::TextureHandle> tex = context.device->GetTextureViewTexture(view);
        const Result<rhi::NormalizedTextureViewDesc> vdesc = context.device->GetTextureViewDesc(view);
        if (tex.IsErr() || vdesc.IsErr()) {
            return NOVA_FREEZE_FAIL(ErrorCode::InvalidHandle, passOrd, true, passOrd, passPtr,
                                    rhi::ResourceKind::TextureView, view.value,
                                    "DescribeRenderPass view is stale or destroyed");
        }
        const Result<rhi::NormalizedTextureDesc> tdesc = context.device->GetTextureDesc(tex.Value());
        if (tdesc.IsErr()) {
            return NOVA_FREEZE_FAIL(ErrorCode::InvalidHandle, passOrd, true, passOrd, passPtr,
                                    rhi::ResourceKind::Texture, tex.Value().value,
                                    "DescribeRenderPass texture is invalid");
        }
        outTex = tex.Value().value;
        outRange = vdesc.Value().range;
        if (outExtent != nullptr) {
            *outExtent = tdesc.Value().extent;
        }
        outFormat = tdesc.Value().format;
        outSamples = tdesc.Value().sampleCount;
        return Result<void>::Success();
    };

    u32 passOrdinal = 0;
    for (size_t i = 0; i < m_passes.Size(); ++i) {
        const PassEntry* entry = m_passes.TryGet(i);
        IRenderPass* pass = entry->pass;
        if (pass == nullptr || !pass->IsEnabled(context)) {
            continue;
        }
        const u32 passIdx = passOrdinal;
        ++passOrdinal;
        const PassFlags flags = pass->Flags(context);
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
        info.flags = flags;
        info.segmentIndex = findSegmentForPass(passIdx);
        info.culled = false;
        info.graphOwnedRenderPass = false;
        info.cutReasonFromPrevious = PassMergeCutReason::FirstPass;

        FrozenPassAttachEntry attachEntry{};
        if (pass->DescribeRenderPass(context, attachEntry.desc)) {
            attachEntry.hasDesc = true;
            if (attachEntry.desc.colorAttachmentCount > rhi::kMaxRenderPassColorAttachments ||
                (attachEntry.desc.colorAttachmentCount == 0u && !attachEntry.desc.hasDepthStencil)) {
                return NOVA_FREEZE_FAIL(ErrorCode::InvalidArgument, passOrdinal, false, passOrdinal, pass,
                                        rhi::ResourceKind::Buffer, 0u, "invalid DescribeRenderPass attachment count");
            }
            if (attachEntry.desc.targetsDefaultFramebuffer &&
                outOutputDecision.route != OutputTargetRoute::DirectDefaultFramebuffer) {
                return NOVA_FREEZE_FAIL(ErrorCode::InvalidState, passOrdinal, false, passOrdinal, pass,
                                        rhi::ResourceKind::Buffer, 0u,
                                        "direct default framebuffer output is blocked by active frame policy");
            }
            for (u32 c = 0; c < attachEntry.desc.colorAttachmentCount; ++c) {
                const Result<void> r = resolveAttachmentView(
                        passOrdinal, pass, attachEntry.desc.colorAttachments[c].view, attachEntry.colorTextures[c],
                        attachEntry.colorRanges[c], &attachEntry.colorExtents[c], attachEntry.colorFormats[c],
                        attachEntry.colorSamples[c]);
                if (r.IsErr()) {
                    return r;
                }
            }
            if (attachEntry.desc.hasDepthStencil) {
                const Result<void> r = resolveAttachmentView(
                        passOrdinal, pass, attachEntry.desc.depthStencil.view, attachEntry.depthTexture,
                        attachEntry.depthRange, nullptr, attachEntry.depthFormat, attachEntry.depthSamples);
                if (r.IsErr()) {
                    return r;
                }
            }
            if (HasPassFlag(flags, PassFlags::AllowPassMerge)) {
                auto findDeclaredAttachment = [&](u64 texHandle, const rhi::SubresourceRange& range, bool needsRead,
                                                  bool needsWrite) noexcept -> const PassUsage* {
                    for (size_t u = 0; u < m_scratchPassUses.Size(); ++u) {
                        const PassUsage* pu = m_scratchPassUses.TryGet(u);
                        const rhi::ResourceUse& decl = pu->use;
                        if (!pu->isAttachment || decl.kind != rhi::ResourceKind::Texture || decl.handle != texHandle) {
                            continue;
                        }
                        if (needsWrite && !decl.writes) {
                            continue;
                        }
                        const bool declRead = !decl.writes || decl.needsOldContents;
                        if (needsRead && !declRead) {
                            continue;
                        }
                        if (TextureSubresourceCovers(decl, range.baseMipLevel, range.mipLevelCount,
                                                     range.baseArrayLayer, range.layerCount, range.aspect)) {
                            return pu;
                        }
                    }
                    return nullptr;
                };
                for (u32 c = 0; c < attachEntry.desc.colorAttachmentCount; ++c) {
                    const rhi::RenderPassColorAttachment& att = attachEntry.desc.colorAttachments[c];
                    const PassUsage* cov = findDeclaredAttachment(
                            attachEntry.colorTextures[c], attachEntry.colorRanges[c], att.loadOp == rhi::LoadOp::Load,
                            true);
                    if (cov == nullptr) {
                        return NOVA_FREEZE_FAIL(ErrorCode::InvalidState, passOrdinal, false, passOrdinal, pass,
                                                rhi::ResourceKind::Texture, attachEntry.colorTextures[c],
                                                "DescribeRenderPass color attachment is not covered by DescribeUses");
                    }
                    if (att.storeOp == rhi::StoreOp::Discard && cov->storeOp != rhi::StoreOp::Discard) {
                        return NOVA_FREEZE_FAIL(ErrorCode::InvalidState, passOrdinal, false, passOrdinal, pass,
                                                rhi::ResourceKind::Texture, attachEntry.colorTextures[c],
                                                "DescribeRenderPass StoreOp::Discard conflicts with DescribeUses");
                    }
                }
                if (attachEntry.desc.hasDepthStencil) {
                    const rhi::RenderPassDepthStencilAttachment& depth = attachEntry.desc.depthStencil;
                    const bool hasStencil = rhi::GetFormatInfo(attachEntry.depthFormat).stencil;
                    const bool actualReads = (depth.depthLoadOp == rhi::LoadOp::Load) ||
                                             (hasStencil && depth.stencilLoadOp == rhi::LoadOp::Load) ||
                                             depth.depthReadOnly;
                    const PassUsage* cov = findDeclaredAttachment(attachEntry.depthTexture, attachEntry.depthRange,
                                                                  actualReads, !depth.depthReadOnly);
                    if (cov == nullptr) {
                        return NOVA_FREEZE_FAIL(ErrorCode::InvalidState, passOrdinal, false, passOrdinal, pass,
                                                rhi::ResourceKind::Texture, attachEntry.depthTexture,
                                                "DescribeRenderPass depth attachment is not covered by DescribeUses");
                    }
                    if (!depth.depthReadOnly && depth.depthStoreOp == rhi::StoreOp::Discard &&
                        cov->storeOp != rhi::StoreOp::Discard) {
                        return NOVA_FREEZE_FAIL(ErrorCode::InvalidState, passOrdinal, false, passOrdinal, pass,
                                                rhi::ResourceKind::Texture, attachEntry.depthTexture,
                                                "DescribeRenderPass depth StoreOp::Discard conflicts with DescribeUses");
                    }
                }
                info.graphOwnedRenderPass = true;
            }
        } else if (HasPassFlag(flags, PassFlags::AllowPassMerge)) {
            return NOVA_FREEZE_FAIL(ErrorCode::InvalidArgument, passOrdinal, false, passOrdinal, pass,
                                    rhi::ResourceKind::Buffer, 0u, "AllowPassMerge pass must provide DescribeRenderPass");
        }

        for (size_t u = 0; u < m_scratchPassUses.Size(); ++u) {
            const PassUsage* usage = m_scratchPassUses.TryGet(u);
            const rhi::ResourceUse& use = usage->use;
            if (use.handle == 0 || use.stages == rhi::PipelineStage::None ||
                use.access == rhi::AccessFlags::None ||
                (use.kind == rhi::ResourceKind::Texture && use.layout == rhi::ResourceLayout::Undefined) ||
                (use.writes && (static_cast<u64>(use.access) & static_cast<u64>(rhi::AllWriteAccess())) == 0u) ||
                !IsAttachmentLayoutValid(*usage)) {
                return NOVA_FREEZE_FAIL(ErrorCode::InvalidArgument, passOrdinal, false, passOrdinal, pass, use.kind,
                                        use.handle, "pass declares an invalid or incomplete resource usage");
            }

            FrozenUseEntry frozen{};
            frozen.usage = *usage;
            if (use.kind == rhi::ResourceKind::Buffer) {
                const rhi::BufferHandle h(use.handle);
                if (h.DeviceEpoch() != deviceEpoch) {
                    return NOVA_FREEZE_FAIL(ErrorCode::CrossContext, passOrdinal, true, passOrdinal, pass, use.kind,
                                            use.handle, "buffer handle belongs to another device epoch");
                }
                const Result<rhi::NormalizedBufferDesc> desc = context.device->GetBufferDesc(h);
                if (desc.IsErr()) {
                    const ErrorCode errCode =
                            desc.Code() == ErrorCode::CrossContext ? ErrorCode::CrossContext : ErrorCode::InvalidHandle;
                    return NOVA_FREEZE_FAIL(errCode, passOrdinal, true, passOrdinal, pass, use.kind, use.handle,
                                            "pass declares a stale or destroyed buffer handle");
                }
                if (use.sizeBytes == 0 && use.offset != 0) {
                    return NOVA_FREEZE_FAIL(ErrorCode::InvalidArgument, passOrdinal, false, passOrdinal, pass, use.kind,
                                            use.handle, "whole-buffer usage must use offset 0");
                }
                u64 rangeEnd = 0;
                if (!ResolveBufferRange(use.offset, use.sizeBytes, desc.Value().size, rangeEnd)) {
                    return NOVA_FREEZE_FAIL(ErrorCode::InvalidArgument, passOrdinal, false, passOrdinal, pass, use.kind,
                                            use.handle, "buffer usage byte range exceeds buffer size");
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
                    return NOVA_FREEZE_FAIL(ErrorCode::CrossContext, passOrdinal, true, passOrdinal, pass, use.kind,
                                            use.handle, "texture handle belongs to another device epoch");
                }
                const Result<rhi::NormalizedTextureDesc> desc = context.device->GetTextureDesc(h);
                if (desc.IsErr()) {
                    const ErrorCode errCode =
                            desc.Code() == ErrorCode::CrossContext ? ErrorCode::CrossContext : ErrorCode::InvalidHandle;
                    return NOVA_FREEZE_FAIL(errCode, passOrdinal, true, passOrdinal, pass, use.kind, use.handle,
                                            "pass declares a stale or destroyed texture handle");
                }
                if (use.mipLevelCount == 0 || use.layerCount == 0 || use.baseMipLevel >= desc.Value().mipLevels ||
                    use.mipLevelCount > desc.Value().mipLevels - use.baseMipLevel ||
                    use.baseArrayLayer >= desc.Value().arrayLayers ||
                    use.layerCount > desc.Value().arrayLayers - use.baseArrayLayer ||
                    !rhi::TextureFormatSupportsAspect(desc.Value().format, use.aspect)) {
                    return NOVA_FREEZE_FAIL(ErrorCode::InvalidArgument, passOrdinal, false, passOrdinal, pass, use.kind,
                                            use.handle, "texture usage subresource or aspect is out of range");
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
                return NOVA_FREEZE_FAIL(ErrorCode::InvalidArgument, passOrdinal, false, passOrdinal, pass, use.kind,
                                        use.handle, "unsupported resource kind in PassUsage");
            }

            if (m_scratchUses.Size() >= m_scratchUses.Capacity() && !m_scratchUses.Reserve(m_scratchUses.Size() + 16u)) {
                return NOVA_FREEZE_FAIL(ErrorCode::OutOfMemory, passOrdinal, false, passOrdinal, pass,
                                        rhi::ResourceKind::Buffer, 0u, "frozen usage table allocation failed");
            }
            (void)m_scratchUses.TryPushBack(frozen);
        }

        if ((m_scratchPasses.Size() >= m_scratchPasses.Capacity() &&
             !m_scratchPasses.Reserve(m_scratchPasses.Size() + 8u)) ||
            (m_scratchAttachments.Size() >= m_scratchAttachments.Capacity() &&
             !m_scratchAttachments.Reserve(m_scratchAttachments.Size() + 8u))) {
            return NOVA_FREEZE_FAIL(ErrorCode::OutOfMemory, passOrdinal, false, passOrdinal, pass,
                                    rhi::ResourceKind::Buffer, 0u, "frozen pass table allocation failed");
        }
        (void)m_scratchPasses.TryPushBack(info);
        (void)m_scratchAttachments.TryPushBack(attachEntry);
    }

    for (size_t i = 0; i < m_scratchUploads.Size(); ++i) {
        const FrozenUploadEntry& up = *m_scratchUploads.TryGet(i);
        if (up.exclusiveToPass && (up.beforePassIndex >= m_scratchPasses.Size() ||
                                   m_scratchPasses.TryGet(up.beforePassIndex)->segmentIndex < up.segmentIndex)) {
            return NOVA_FREEZE_FAIL(ErrorCode::InvalidArgument, static_cast<u32>(i + 1u), false, 0u, nullptr,
                                    rhi::ResourceKind::Buffer, up.buffer.value,
                                    "exclusive upload requires a reachable consumer");
        }
    }
#undef NOVA_FREEZE_FAIL
    return Result<void>::Success();
}

NOVA_RENDER_NOINLINE Result<void> RenderPipeline::ValidateIntraPassConflicts(u32& outFailedPassOrdinal, IRenderPass*& outFailedPass,
                                                        rhi::ResourceKind& outFailedKind,
                                                        rhi::u64& outFailedHandle) const noexcept {
    outFailedPassOrdinal = 0;
    outFailedPass = nullptr;
    outFailedKind = rhi::ResourceKind::Buffer;
    outFailedHandle = 0;

    for (u32 p = 0; p < static_cast<u32>(m_scratchPasses.Size()); ++p) {
        const CompiledPassInfo& passInfo = *m_scratchPasses.TryGet(p);
        for (u32 i = 0; i < passInfo.usageCount; ++i) {
            const FrozenUseEntry& ui = *m_scratchUses.TryGet(static_cast<size_t>(passInfo.usageStart) + i);
            for (u32 j = i + 1u; j < passInfo.usageCount; ++j) {
                const FrozenUseEntry& uj = *m_scratchUses.TryGet(static_cast<size_t>(passInfo.usageStart) + j);
                if (UsesIntersectRaw(ui.usage.use, ui.bufferSize, uj.usage.use, uj.bufferSize) &&
                    (ui.usage.use.writes || uj.usage.use.writes)) {
                    outFailedPassOrdinal = p + 1u;
                    outFailedPass = passInfo.pass;
                    outFailedKind = ui.usage.use.kind;
                    outFailedHandle = ui.usage.use.handle;
                    return NOVA_RP_ERR(ErrorCode::InvalidState, "pass declares conflicting overlapping read/write usage", p + 1u);
                }
            }
        }
    }
    return Result<void>::Success();
}

NOVA_RENDER_NOINLINE PlanInvalidationReason RenderPipeline::ClassifyCacheInvalidation(const RenderContext& context,
                                                                 const ViewportSnapshot& viewport) const noexcept {
    PlanInvalidationReason reasons = PlanInvalidationReason::None;
    if (!m_hasValidCachedPlan) {
        if (m_pendingDeviceEpochReset) {
            reasons = reasons | PlanInvalidationReason::DeviceEpochChanged;
        } else {
            reasons = reasons | (m_lastCompileFailed ? PlanInvalidationReason::PreviousCompileFailed
                                                     : PlanInvalidationReason::InitialCompile);
        }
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
    if (m_cachedEnablePassMerging != context.enablePassMerging) {
        reasons = reasons | PlanInvalidationReason::MergePolicyChanged;
    }
    if (m_cachedEnableDeadPassCulling != context.enableDeadPassCulling) {
        reasons = reasons | PlanInvalidationReason::CullingPolicyChanged;
    }
    if (m_cachedGenerateDiagnosticEdges != context.generateDiagnosticEdges) {
        reasons = reasons | PlanInvalidationReason::DiagnosticPolicyChanged;
    }
    if (m_cachedAllowDirectDefaultFramebuffer != context.allowDirectDefaultFramebuffer ||
        m_cachedHasReadback != context.hasReadback || m_cachedHasPostProcess != context.hasPostProcess ||
        m_cachedRequiresRollbackIsolation != context.requiresRollbackIsolation ||
        m_cachedHostBlitActive != context.hostBlitActive ||
        m_cachedDefaultFramebufferExtent.width != context.defaultFramebufferExtent.width ||
        m_cachedDefaultFramebufferExtent.height != context.defaultFramebufferExtent.height ||
        m_cachedSurfaceGeneration != context.surfaceGeneration) {
        reasons = reasons | PlanInvalidationReason::DirectOutputPolicyChanged;
    }
    if (m_scratchUploads.Size() != m_cachedUploads.Size()) {
        reasons = reasons | PlanInvalidationReason::PlannedUploadsChanged;
    } else {
        for (size_t i = 0; i < m_scratchUploads.Size(); ++i) {
            const FrozenUploadEntry& ua = *m_scratchUploads.TryGet(i);
            const FrozenUploadEntry& ub = *m_cachedUploads.TryGet(i);
            const bool dynamicSizeUpload = ua.dynamicSize && ub.dynamicSize;
            if (ua.buffer != ub.buffer || ua.offset != ub.offset || ua.dynamicSize != ub.dynamicSize ||
                (!dynamicSizeUpload && ua.sizeBytes != ub.sizeBytes) ||
                ua.segmentIndex != ub.segmentIndex || ua.beforePassIndex != ub.beforePassIndex ||
                ua.exclusiveToPass != ub.exclusiveToPass) {
                reasons = reasons | PlanInvalidationReason::PlannedUploadsChanged;
                break;
            }
        }
    }
    if (m_scratchPasses.Size() != m_cachedPasses.Size()) {
        reasons = reasons | PlanInvalidationReason::EnabledPassesChanged;
    }
    const size_t minPasses =
            m_scratchPasses.Size() < m_cachedPasses.Size() ? m_scratchPasses.Size() : m_cachedPasses.Size();
    for (size_t p = 0; p < minPasses; ++p) {
        const CompiledPassInfo& a = *m_scratchPasses.TryGet(p);
        const CompiledPassInfo& b = *m_cachedPasses.TryGet(p);
        if (a.pass != b.pass || a.slot != b.slot || a.registrationSequence != b.registrationSequence ||
            a.segmentIndex != b.segmentIndex || a.flags != b.flags) {
            reasons = reasons | PlanInvalidationReason::EnabledPassesChanged;
        }
        const FrozenPassAttachEntry& aa = *m_scratchAttachments.TryGet(p);
        const FrozenPassAttachEntry& ab = *m_cachedAttachments.TryGet(p);
        if (aa.hasDesc != ab.hasDesc || (aa.hasDesc && !RenderPassAttachmentDescEqual(aa.desc, ab.desc))) {
            reasons = reasons | PlanInvalidationReason::AttachmentTargetDescChanged;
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
                pa.use.discardContents != pb.use.discardContents || pa.isTransient != pb.isTransient ||
                pa.isReadback != pb.isReadback) {
                reasons = reasons | PlanInvalidationReason::AttachmentPolicyChanged;
            }
            const bool dynamicBufSize = pa.use.kind == rhi::ResourceKind::Buffer && pa.dynamicSize && pb.dynamicSize &&
                                        (pa.use.sizeBytes != 0u) == (pb.use.sizeBytes != 0u);
            if (pa.use.offset != pb.use.offset || pa.dynamicSize != pb.dynamicSize ||
                (!dynamicBufSize && pa.use.sizeBytes != pb.use.sizeBytes) ||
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

NOVA_RENDER_NOINLINE Result<void> RenderPipeline::CompileCullingAndLifetimes(const RenderContext& context,
                                                        u32& outLivePassCount, u32& outCulledPassCount,
                                                        u32& outSkippedUploadCount,
                                                        rhi::u64& outOffscreenPeakBytes,
                                                        u32& outPeakTransientAttachments,
                                                        rhi::u64& outPeakTransientBytes) noexcept {
    outLivePassCount = 0u;
    outCulledPassCount = 0u;
    outSkippedUploadCount = 0u;
    outOffscreenPeakBytes = 0u;
    outPeakTransientAttachments = 0u;
    outPeakTransientBytes = 0u;

    m_scratchLifetimes.Clear();
    m_scratchLiveMask.Clear();

    const u32 passCount = static_cast<u32>(m_scratchPasses.Size());
    if (passCount > m_scratchLiveMask.Capacity() && !m_scratchLiveMask.Reserve(passCount)) {
        return NOVA_RP_ERR(ErrorCode::OutOfMemory, "culling live mask allocation failed", 0);
    }

    rhi::u64 swapchainTexRaw = 0u;
    if (context.swapchainView.IsValid()) {
        const Result<rhi::TextureHandle> stex = context.device->GetTextureViewTexture(context.swapchainView);
        if (stex.IsOk()) {
            swapchainTexRaw = stex.Value().value;
        }
    }

    // 1. Seed root (side-effect) passes that can NEVER be culled.
    for (u32 p = 0; p < passCount; ++p) {
        const CompiledPassInfo& pi = *m_scratchPasses.TryGet(p);
        const FrozenPassAttachEntry& att = *m_scratchAttachments.TryGet(p);
        bool isRoot = !context.enableDeadPassCulling;
        if (!isRoot) {
            if (!HasPassFlag(pi.flags, PassFlags::AllowCulling) ||
                HasPassFlag(pi.flags, PassFlags::HasSideEffect) ||
                HasPassFlag(pi.flags, PassFlags::Readback) ||
                pi.slot == PassSlot::PresentBlit ||
                (att.hasDesc && att.desc.targetsDefaultFramebuffer)) {
                isRoot = true;
            } else {
                for (u32 u = 0; u < pi.usageCount; ++u) {
                    const FrozenUseEntry& fu = *m_scratchUses.TryGet(static_cast<size_t>(pi.usageStart) + u);
                    if (fu.usage.isReadback ||
                        (fu.usage.use.writes && !fu.usage.isTransient) ||
                        (swapchainTexRaw != 0u && fu.usage.use.kind == rhi::ResourceKind::Texture &&
                         fu.usage.use.handle == swapchainTexRaw && fu.usage.use.writes)) {
                        isRoot = true;
                        break;
                    }
                }
            }
        }
        (void)m_scratchLiveMask.TryPushBack(isRoot ? 1u : 0u);
    }

    // 2. Propagate liveness backward ONLY along true content-read dependencies (RAW / Load / Blend).
    //    WAR and WAW ordering relationships NEVER keep a dead producer alive (Renderer2D §4).
    if (context.enableDeadPassCulling) {
        for (u32 pRev = passCount; pRev > 0u; --pRev) {
            const u32 p = pRev - 1u;
            if (*m_scratchLiveMask.TryGet(p) == 0u) {
                continue;
            }
            const CompiledPassInfo& consumer = *m_scratchPasses.TryGet(p);
            for (u32 u = 0; u < consumer.usageCount; ++u) {
                const FrozenUseEntry& cu = *m_scratchUses.TryGet(static_cast<size_t>(consumer.usageStart) + u);
                const rhi::ResourceUse& use = cu.usage.use;
                const bool readsExisting = !use.writes || use.needsOldContents;
                if (!readsExisting) {
                    continue;
                }
                bool coveredByFullOverwrite = false;
                for (u32 qRev = p; qRev > 0u; --qRev) {
                    const u32 q = qRev - 1u;
                    const CompiledPassInfo& producer = *m_scratchPasses.TryGet(q);
                    for (u32 k = 0; k < producer.usageCount; ++k) {
                        const FrozenUseEntry& pu = *m_scratchUses.TryGet(static_cast<size_t>(producer.usageStart) + k);
                        if (!pu.usage.use.writes) {
                            continue;
                        }
                        if (!UsesIntersectRaw(pu.usage.use, pu.bufferSize, use, cu.bufferSize)) {
                            continue;
                        }
                        *m_scratchLiveMask.TryGet(q) = 1u;
                        if (WriterCoversRaw(pu.usage.use, pu.bufferSize, use, cu.bufferSize) &&
                            pu.usage.use.fullCoverage && !pu.usage.use.needsOldContents) {
                            coveredByFullOverwrite = true;
                        }
                    }
                    if (coveredByFullOverwrite) {
                        break;
                    }
                }
            }
        }
    }

    for (u32 p = 0; p < passCount; ++p) {
        CompiledPassInfo* pi = m_scratchPasses.TryGet(p);
        pi->culled = (*m_scratchLiveMask.TryGet(p) == 0u);
        if (pi->culled) {
            ++outCulledPassCount;
        } else {
            ++outLivePassCount;
        }
    }

    // 3. Skip planned uploads exclusive to culled passes so dead branches never write the device.
    for (size_t i = 0; i < m_scratchUploads.Size(); ++i) {
        FrozenUploadEntry* up = m_scratchUploads.TryGet(i);
        if (up->exclusiveToPass && up->beforePassIndex < passCount &&
            m_scratchPasses.TryGet(up->beforePassIndex)->culled) {
            up->live = false;
            ++outSkippedUploadCount;
        } else {
            up->live = true;
        }
    }

    // 4. Track first/last use lifetimes across LIVE passes only.
    for (u32 p = 0; p < passCount; ++p) {
        const CompiledPassInfo& passInfo = *m_scratchPasses.TryGet(p);
        if (passInfo.culled) {
            continue;
        }
        for (u32 i = 0; i < passInfo.usageCount; ++i) {
            const FrozenUseEntry& ui = *m_scratchUses.TryGet(static_cast<size_t>(passInfo.usageStart) + i);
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
                entry.isTransient = ui.usage.isTransient;
                entry.contentVersion = ContentVersion(use.kind, use.handle);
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
                    return NOVA_RP_ERR(ErrorCode::OutOfMemory, "resource lifetime table allocation failed", p + 1u);
                }
                (void)m_scratchLifetimes.TryPushBack(entry);
            } else {
                found->lastPassIndex = p;
                found->written = found->written || use.writes;
                found->read = found->read || !use.writes || use.needsOldContents;
                found->isOffscreenAttachment = found->isOffscreenAttachment || ui.usage.isAttachment;
                if (use.writes || ui.usage.isAttachment) {
                    found->isTransient = found->isTransient && ui.usage.isTransient;
                }
            }
        }
    }

    // 5. Compute true concurrent offscreen & transient attachment peaks across live pass intervals [first, last].
    for (u32 p = 0; p < passCount; ++p) {
        if (m_scratchPasses.TryGet(p)->culled) {
            continue;
        }
        u64 activeAtP = 0u;
        u32 transientCountAtP = 0u;
        u64 transientBytesAtP = 0u;
        for (size_t i = 0; i < m_scratchLifetimes.Size(); ++i) {
            const ResourceLifetimeEntry& lt = *m_scratchLifetimes.TryGet(i);
            if (lt.kind == rhi::ResourceKind::Texture && lt.isOffscreenAttachment &&
                p >= lt.firstPassIndex && p <= lt.lastPassIndex) {
                u64 sum = 0u;
                activeAtP = AddU64(activeAtP, lt.estimatedBytes, sum) ? sum : UINT64_MAX;
                if (lt.isTransient) {
                    ++transientCountAtP;
                    u64 tSum = 0u;
                    transientBytesAtP = AddU64(transientBytesAtP, lt.estimatedBytes, tSum) ? tSum : UINT64_MAX;
                }
            }
        }
        if (activeAtP > outOffscreenPeakBytes) {
            outOffscreenPeakBytes = activeAtP;
        }
        if (transientCountAtP > outPeakTransientAttachments) {
            outPeakTransientAttachments = transientCountAtP;
        }
        if (transientBytesAtP > outPeakTransientBytes) {
            outPeakTransientBytes = transientBytesAtP;
        }
    }

    return Result<void>::Success();
}

NOVA_RENDER_NOINLINE Result<void> RenderPipeline::MaterializeDiagnosticEdges(
        const rhi::detail::PodVec<CompiledPassInfo>& passes, const rhi::detail::PodVec<FrozenUseEntry>& uses,
        rhi::detail::PodVec<PassDependencyEdge>& outEdges) noexcept {
    outEdges.Clear();
    auto addEdgeUnique = [&](const PassDependencyEdge& edge) noexcept -> bool {
        for (size_t i = 0; i < outEdges.Size(); ++i) {
            const PassDependencyEdge& ex = *outEdges.TryGet(i);
            if (ex.fromPassIndex == edge.fromPassIndex && ex.toPassIndex == edge.toPassIndex &&
                ex.kind == edge.kind && ex.resourceKind == edge.resourceKind &&
                ex.resourceHandle == edge.resourceHandle && ex.bufferOffset == edge.bufferOffset &&
                ex.bufferSize == edge.bufferSize && ex.baseMipLevel == edge.baseMipLevel &&
                ex.mipLevelCount == edge.mipLevelCount && ex.baseArrayLayer == edge.baseArrayLayer &&
                ex.layerCount == edge.layerCount && ex.aspect == edge.aspect) {
                return true;
            }
        }
        if (outEdges.Size() >= outEdges.Capacity() && !outEdges.Reserve(outEdges.Size() + 16u)) {
            return false;
        }
        return outEdges.TryPushBack(edge);
    };

    for (u32 p = 0; p < static_cast<u32>(passes.Size()); ++p) {
        const CompiledPassInfo& passInfo = *passes.TryGet(p);
        if (passInfo.culled || p == 0u) {
            continue;
        }
        for (u32 i = 0; i < passInfo.usageCount; ++i) {
            const FrozenUseEntry& ui = *uses.TryGet(static_cast<size_t>(passInfo.usageStart) + i);
            const rhi::ResourceUse& use = ui.usage.use;
            bool coveredByWriter = false;
            for (u32 qRev = p; qRev > 0u; --qRev) {
                const u32 q = qRev - 1u;
                const CompiledPassInfo& prevPass = *passes.TryGet(q);
                if (prevPass.culled) {
                    continue;
                }
                for (u32 k = 0; k < prevPass.usageCount; ++k) {
                    const FrozenUseEntry& prevUse =
                            *uses.TryGet(static_cast<size_t>(prevPass.usageStart) + k);
                    if (!UsesIntersectRaw(prevUse.usage.use, prevUse.bufferSize, use, ui.bufferSize)) {
                        continue;
                    }
                    const bool curWrites = use.writes;
                    const bool prevWrites = prevUse.usage.use.writes;
                    if (!curWrites && !prevWrites) {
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
                        return NOVA_RP_ERR(ErrorCode::OutOfMemory, "diagnostic dependency edge allocation failed", p + 1u);
                    }
                    if (prevWrites && WriterCoversRaw(prevUse.usage.use, prevUse.bufferSize, use, ui.bufferSize)) {
                        coveredByWriter = true;
                    }
                }
                if (coveredByWriter) {
                    break;
                }
            }
        }
    }
    return Result<void>::Success();
}

Result<void> RenderPipeline::BuildDiagnosticEdges() noexcept {
    if (!m_initialized) {
        return NOVA_RP_ERR(ErrorCode::InvalidState, "pipeline not initialized", 0);
    }
    if (m_diagnosticEdgesValid) {
        return Result<void>::Success();
    }
    const Result<void> built = MaterializeDiagnosticEdges(m_cachedPasses, m_cachedUses, m_cachedEdges);
    if (built.IsErr()) {
        return built;
    }
    m_diagnosticEdgesValid = true;
    m_lastPlanStats.diagnosticEdgesGenerated = true;
    m_lastPlanStats.edgeCount = static_cast<u32>(m_cachedEdges.Size());
    return Result<void>::Success();
}

NOVA_RENDER_NOINLINE Result<void> RenderPipeline::CompileTrackersAndBarriers(const RenderContext& context,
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
    rhi::detail::PodVec<CompiledPassInfo>& passes = m_scratchPasses;
    const rhi::detail::PodVec<FrozenUseEntry>& uses = m_scratchUses;

    // Offscreen writes are speculative tracker scopes. Do not mark the committed
    // texture as initialized until the complete sequence has passed validation.
    for (const rhi::TextureHandle color : context.prefixColors) {
        outFailedKind = rhi::ResourceKind::Texture;
        outFailedHandle = color.value;
        const auto desc = context.device->GetTextureDesc(color);
        if (!desc) {
            return desc.GetError();
        }
        if (!tracker.HasResource(rhi::ResourceKind::Texture, color.value)) {
            const auto registered = tracker.RegisterTexture(color.value, desc.Value());
            if (!registered) {
                return registered.GetError();
            }
        }
        auto recorded = tracker.BeginScope(++m_scopeCounter);
        if (recorded) {
            recorded = tracker.RecordUse(PassUsage::ColorAttachmentClear(color.value, rhi::StoreOp::Store).use);
        }
        if (recorded) {
            recorded = tracker.EndScope();
        }
        if (!recorded) {
            return recorded;
        }
    }
    outFailedKind = rhi::ResourceKind::Buffer;
    outFailedHandle = 0;

    size_t appliedUploadCursor = 0;
    auto applyLiveUploadsUpTo = [&](u32 segmentIndex, u32 passOrdinal, IRenderPass* pass) noexcept -> Result<void> {
        while (appliedUploadCursor < m_scratchUploads.Size()) {
            const FrozenUploadEntry& up = *m_scratchUploads.TryGet(appliedUploadCursor);
            if (up.segmentIndex > segmentIndex) {
                break;
            }
            ++appliedUploadCursor;
            if (!up.live) {
                continue;
            }
            const rhi::ResourceUse writeUse = rhi::MakeBufferUse(
                    up.buffer.value, up.offset, up.sizeBytes, rhi::PipelineStage::Transfer,
                    rhi::AccessFlags::TransferWrite, rhi::ResourceLayout::Undefined, true, false, true, true);
            const Result<void> begin = tracker.BeginScope(++m_scopeCounter);
            if (begin.IsErr()) {
                outFailedPassOrdinal = passOrdinal;
                outFailedPass = pass;
                outFailedKind = rhi::ResourceKind::Buffer;
                outFailedHandle = up.buffer.value;
                return begin;
            }
            const Result<void> rec = tracker.RecordUse(writeUse);
            if (rec.IsErr()) {
                outFailedPassOrdinal = passOrdinal;
                outFailedPass = pass;
                outFailedKind = rhi::ResourceKind::Buffer;
                outFailedHandle = up.buffer.value;
                return rec;
            }
            const Result<void> end = tracker.EndScope();
            if (end.IsErr()) {
                outFailedPassOrdinal = passOrdinal;
                outFailedPass = pass;
                outFailedKind = rhi::ResourceKind::Buffer;
                outFailedHandle = up.buffer.value;
                return end;
            }
        }
        return Result<void>::Success();
    };

    for (u32 p = 0; p < static_cast<u32>(passes.Size()); ++p) {
        CompiledPassInfo* passInfo = passes.TryGet(p);
        IRenderPass* pass = passInfo->pass;
        const u32 passOrdinal = p + 1u;

        passInfo->barrierStart = static_cast<u32>(m_compiledBarriers.Size());
        passInfo->barrierCount = 0;

        if (passInfo->culled) {
            continue;
        }

        const Result<void> uploadsApplied = applyLiveUploadsUpTo(passInfo->segmentIndex, passOrdinal, pass);
        if (uploadsApplied.IsErr()) {
            return uploadsApplied;
        }

        for (u32 u = 0; u < passInfo->usageCount; ++u) {
            const FrozenUseEntry& entry = *uses.TryGet(static_cast<size_t>(passInfo->usageStart) + u);
            if (!EnsureResourceRegistered(context, tracker, entry)) {
                outFailedPassOrdinal = passOrdinal;
                outFailedPass = pass;
                outFailedKind = entry.usage.use.kind;
                outFailedHandle = entry.usage.use.handle;
                return NOVA_RP_ERR(ErrorCode::InvalidHandle, "failed to register pass resource in state tracker", passOrdinal);
            }
        }

        const rhi::u64 scopeId = ++m_scopeCounter;
        const Result<void> begin = tracker.BeginScope(scopeId);
        if (begin.IsErr()) {
            outFailedPassOrdinal = passOrdinal;
            outFailedPass = pass;
            return NOVA_RP_ERR(begin.Code(), "state tracker rejected scope start", passOrdinal);
        }
        for (u32 u = 0; u < passInfo->usageCount; ++u) {
            const FrozenUseEntry& entry = *uses.TryGet(static_cast<size_t>(passInfo->usageStart) + u);
            const Result<void> recorded = tracker.RecordUse(entry.usage.use);
            if (recorded.IsErr()) {
                outFailedPassOrdinal = passOrdinal;
                outFailedPass = pass;
                outFailedKind = entry.usage.use.kind;
                outFailedHandle = entry.usage.use.handle;
                return NOVA_RP_ERR(recorded.Code(), "pass resource usage overlaps illegally or is invalid", passOrdinal);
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
            return NOVA_RP_ERR(end.Code(), "pass resource usage failed synchronization validation", passOrdinal);
        }

        const Span<const rhi::Barrier> rawBarriers = tracker.LastScopeBarriers();
        outRawBarrierCount += static_cast<u32>(rawBarriers.Size());

        if (!rawBarriers.IsEmpty()) {
            m_scratchMergedBarriers.Clear();
            const Result<void> merged = rhi::BarrierCompiler::Merge(rawBarriers, m_scratchMergedBarriers);
            if (merged.IsErr()) {
                outFailedPassOrdinal = passOrdinal;
                outFailedPass = pass;
                return NOVA_RP_ERR(merged.Code(), "barrier compiler merge failed", passOrdinal);
            }
            const size_t needed = m_compiledBarriers.Size() + m_scratchMergedBarriers.Size();
            if (needed > m_compiledBarriers.Capacity() && !m_compiledBarriers.Reserve(needed)) {
                outFailedPassOrdinal = passOrdinal;
                outFailedPass = pass;
                return NOVA_RP_ERR(ErrorCode::OutOfMemory, "compiled barrier table allocation failed", passOrdinal);
            }
            for (size_t b = 0; b < m_scratchMergedBarriers.Size(); ++b) {
                (void)m_compiledBarriers.TryPushBack(*m_scratchMergedBarriers.TryGet(b));
            }
            passInfo->barrierCount = static_cast<u32>(m_scratchMergedBarriers.Size());
        }
    }

    // Trailing segments may have no live passes but still have nonexclusive writes.
    if (appliedUploadCursor < m_scratchUploads.Size()) {
        const Result<void> tailUploads = applyLiveUploadsUpTo(UINT32_MAX, 0u, nullptr);
        if (tailUploads.IsErr()) {
            return tailUploads;
        }
    }

    return Result<void>::Success();
}

NOVA_RENDER_NOINLINE Result<void> RenderPipeline::BuildPhysicalPasses(const RenderContext& context, u32& outMergedPassCount) noexcept {
    outMergedPassCount = 0u;
    m_compiledPhysicalPasses.Clear();
    m_physicalBarriers.Clear();

    const u32 passCount = static_cast<u32>(m_scratchPasses.Size());
    bool hasOpenPhysical = false;
    u32 openPhysicalIndex = 0u;
    u32 openLastLogicalPass = 0u;

    auto passHasReadbackUsage = [&](const CompiledPassInfo& pi) noexcept -> bool {
        if (HasPassFlag(pi.flags, PassFlags::Readback)) {
            return true;
        }
        for (u32 u = 0; u < pi.usageCount; ++u) {
            const FrozenUseEntry& fu = *m_scratchUses.TryGet(static_cast<size_t>(pi.usageStart) + u);
            if (fu.usage.isReadback || fu.usage.use.layout == rhi::ResourceLayout::CopySrc) {
                return true;
            }
        }
        return false;
    };

    auto isAttachmentInPhysical = [&](const PhysicalPassInfo& phys, const FrozenPassAttachEntry& firstAtt,
                                      u64 texHandle, u32 baseMip, u32 mipCount, u32 baseLayer, u32 layerCount,
                                      rhi::TextureAspect aspect) noexcept -> bool {
        for (u32 c = 0; c < phys.colorAttachmentCount; ++c) {
            if (firstAtt.colorTextures[c] == texHandle) {
                const rhi::ResourceUse attUse = rhi::MakeTextureUse(
                        texHandle, firstAtt.colorRanges[c].baseMipLevel, firstAtt.colorRanges[c].mipLevelCount,
                        firstAtt.colorRanges[c].baseArrayLayer, firstAtt.colorRanges[c].layerCount,
                        firstAtt.colorRanges[c].aspect, rhi::PipelineStage::ColorAttachmentOutput,
                        rhi::AccessFlags::ColorAttachmentWrite, rhi::ResourceLayout::ColorAttachment, true);
                const rhi::ResourceUse probeUse = rhi::MakeTextureUse(
                        texHandle, baseMip, mipCount, baseLayer, layerCount, aspect,
                        rhi::PipelineStage::FragmentShader, rhi::AccessFlags::SampledTextureRead,
                        rhi::ResourceLayout::ShaderReadOnly, false);
                if (TextureSubresourcesIntersect(attUse, probeUse)) {
                    return true;
                }
            }
        }
        if (phys.hasDepthStencil && firstAtt.depthTexture == texHandle) {
            const rhi::ResourceUse attUse = rhi::MakeTextureUse(
                    texHandle, firstAtt.depthRange.baseMipLevel, firstAtt.depthRange.mipLevelCount,
                    firstAtt.depthRange.baseArrayLayer, firstAtt.depthRange.layerCount, firstAtt.depthRange.aspect,
                    rhi::PipelineStage::DepthStencilAttachment, rhi::AccessFlags::DepthStencilWrite,
                    rhi::ResourceLayout::DepthStencilAttachment, true);
            const rhi::ResourceUse probeUse = rhi::MakeTextureUse(
                    texHandle, baseMip, mipCount, baseLayer, layerCount, aspect,
                    rhi::PipelineStage::FragmentShader, rhi::AccessFlags::SampledTextureRead,
                    rhi::ResourceLayout::ShaderReadOnly, false);
            if (TextureSubresourcesIntersect(attUse, probeUse)) {
                return true;
            }
        }
        return false;
    };

    auto resourceAccessedInOpenPhysical = [&](const PhysicalPassInfo& phys, rhi::ResourceKind kind, u64 handle,
                                              u64 offset, u64 sizeBytes, u32 baseMip, u32 mipCount,
                                              u32 baseLayer, u32 layerCount, rhi::TextureAspect aspect) noexcept -> bool {
        const u32 endP = phys.firstLogicalPass + phys.logicalPassCount;
        for (u32 lp = phys.firstLogicalPass; lp < endP; ++lp) {
            const CompiledPassInfo& pi = *m_scratchPasses.TryGet(lp);
            if (pi.culled) {
                continue;
            }
            for (u32 u = 0; u < pi.usageCount; ++u) {
                const FrozenUseEntry& fu = *m_scratchUses.TryGet(static_cast<size_t>(pi.usageStart) + u);
                if (fu.usage.use.kind != kind || fu.usage.use.handle != handle) {
                    continue;
                }
                if (kind == rhi::ResourceKind::Buffer) {
                    u64 wEnd = 0;
                    u64 bEnd = 0;
                    if (!ResolveBufferRange(fu.usage.use.offset, fu.usage.use.sizeBytes, fu.bufferSize, wEnd) ||
                        !ResolveBufferRange(offset, sizeBytes, fu.bufferSize, bEnd) ||
                        BufferRangesIntersect(fu.usage.use.offset, wEnd, offset, bEnd)) {
                        return true;
                    }
                } else {
                    const rhi::ResourceUse probe = rhi::MakeTextureUse(
                            handle, baseMip, mipCount, baseLayer, layerCount, aspect,
                            rhi::PipelineStage::AllCommands, rhi::AccessFlags::MemoryRead,
                            rhi::ResourceLayout::General, false);
                    if (TextureSubresourcesIntersect(fu.usage.use, probe)) {
                        return true;
                    }
                }
            }
        }
        return false;
    };

    auto evaluateMerge = [&](const PhysicalPassInfo& phys, u32 prevIdx, u32 curIdx) noexcept -> PassMergeCutReason {
        const CompiledPassInfo& prev = *m_scratchPasses.TryGet(prevIdx);
        const CompiledPassInfo& cur = *m_scratchPasses.TryGet(curIdx);
        const FrozenPassAttachEntry& prevAtt = *m_scratchAttachments.TryGet(prevIdx);
        const FrozenPassAttachEntry& firstAtt = *m_scratchAttachments.TryGet(phys.firstLogicalPass);
        const FrozenPassAttachEntry& curAtt = *m_scratchAttachments.TryGet(curIdx);

        if (!context.enablePassMerging) {
            return PassMergeCutReason::MergingDisabled;
        }
        if (!phys.graphOwnedRenderPass || !cur.graphOwnedRenderPass || !prevAtt.hasDesc || !curAtt.hasDesc) {
            return PassMergeCutReason::NotMergeablePass;
        }
        if (prev.segmentIndex != cur.segmentIndex) {
            return PassMergeCutReason::SegmentBoundary;
        }
        if (HasPassFlag(prev.flags, PassFlags::ForceSegmentBreak) ||
            HasPassFlag(cur.flags, PassFlags::ForceSegmentBreak)) {
            return PassMergeCutReason::ForceSegmentBreak;
        }
        if (passHasReadbackUsage(prev) || passHasReadbackUsage(cur)) {
            return PassMergeCutReason::ReadbackBoundary;
        }
        if (prevAtt.desc.targetsDefaultFramebuffer != curAtt.desc.targetsDefaultFramebuffer ||
            prevAtt.desc.surfaceExtent.width != curAtt.desc.surfaceExtent.width ||
            prevAtt.desc.surfaceExtent.height != curAtt.desc.surfaceExtent.height) {
            return PassMergeCutReason::SurfaceChanged;
        }
        const bool prevStencil = HasPassFlag(prev.flags, PassFlags::UsesStencil) || prevAtt.desc.usesStencil;
        const bool curStencil = HasPassFlag(cur.flags, PassFlags::UsesStencil) || curAtt.desc.usesStencil;
        if (prevStencil != curStencil || prevStencil) {
            return PassMergeCutReason::StencilBoundary;
        }
        // Check if cur samples or non-attachment-reads any attachment written by the open physical pass
        // before reporting a generic TargetMismatch.
        for (u32 u = 0; u < cur.usageCount; ++u) {
            const FrozenUseEntry& fu = *m_scratchUses.TryGet(static_cast<size_t>(cur.usageStart) + u);
            const rhi::ResourceUse& use = fu.usage.use;
            if (use.kind == rhi::ResourceKind::Texture && !fu.usage.isAttachment) {
                if (isAttachmentInPhysical(phys, firstAtt, use.handle, use.baseMipLevel, use.mipLevelCount,
                                           use.baseArrayLayer, use.layerCount, use.aspect)) {
                    return PassMergeCutReason::SampledDependency;
                }
            }
        }
        if (phys.colorAttachmentCount != curAtt.desc.colorAttachmentCount ||
            phys.hasDepthStencil != curAtt.desc.hasDepthStencil) {
            return PassMergeCutReason::TargetMismatch;
        }
        for (u32 c = 0; c < phys.colorAttachmentCount; ++c) {
            if (phys.colorAttachments[c].view != curAtt.desc.colorAttachments[c].view ||
                firstAtt.colorTextures[c] != curAtt.colorTextures[c] ||
                !SubresourceRangeEqual(firstAtt.colorRanges[c], curAtt.colorRanges[c]) ||
                firstAtt.colorExtents[c].width != curAtt.colorExtents[c].width ||
                firstAtt.colorExtents[c].height != curAtt.colorExtents[c].height ||
                firstAtt.colorFormats[c] != curAtt.colorFormats[c] ||
                firstAtt.colorSamples[c] != curAtt.colorSamples[c]) {
                return PassMergeCutReason::TargetMismatch;
            }
            if (phys.colorAttachments[c].resolveTarget != curAtt.desc.colorAttachments[c].resolveTarget) {
                return PassMergeCutReason::ResolveTargetMismatch;
            }
            if (phys.colorAttachments[c].storeOp == rhi::StoreOp::Discard) {
                return PassMergeCutReason::AttachmentDiscarded;
            }
            if (curAtt.desc.colorAttachments[c].loadOp == rhi::LoadOp::Clear) {
                return PassMergeCutReason::SubsequentClear;
            }
        }
        if (phys.hasDepthStencil) {
            if (phys.depthStencil.view != curAtt.desc.depthStencil.view ||
                firstAtt.depthTexture != curAtt.depthTexture ||
                !SubresourceRangeEqual(firstAtt.depthRange, curAtt.depthRange) ||
                firstAtt.depthFormat != curAtt.depthFormat ||
                firstAtt.depthSamples != curAtt.depthSamples) {
                return PassMergeCutReason::TargetMismatch;
            }
            const bool hasStencil = rhi::GetFormatInfo(firstAtt.depthFormat).stencil;
            if (phys.depthStencil.depthStoreOp == rhi::StoreOp::Discard ||
                (hasStencil && phys.depthStencil.stencilStoreOp == rhi::StoreOp::Discard)) {
                return PassMergeCutReason::AttachmentDiscarded;
            }
            if (curAtt.desc.depthStencil.depthLoadOp == rhi::LoadOp::Clear ||
                (hasStencil && curAtt.desc.depthStencil.stencilLoadOp == rhi::LoadOp::Clear)) {
                return PassMergeCutReason::SubsequentClear;
            }
            if (phys.depthStencil.depthReadOnly != curAtt.desc.depthStencil.depthReadOnly) {
                return PassMergeCutReason::TargetMismatch;
            }
        }
        if ((prevAtt.desc.renderArea.width != 0u || curAtt.desc.renderArea.width != 0u) &&
            (prevAtt.desc.renderArea.x != curAtt.desc.renderArea.x ||
             prevAtt.desc.renderArea.y != curAtt.desc.renderArea.y ||
             prevAtt.desc.renderArea.width != curAtt.desc.renderArea.width ||
             prevAtt.desc.renderArea.height != curAtt.desc.renderArea.height)) {
            return PassMergeCutReason::PartialViewportClear;
        }

        // Cut merge if any live planned upload scheduled before curIdx writes a buffer accessed by openPhys.
        for (size_t u = 0; u < m_scratchUploads.Size(); ++u) {
            const FrozenUploadEntry& fu = *m_scratchUploads.TryGet(u);
            if (!fu.live || fu.beforePassIndex != curIdx) {
                continue;
            }
            if (resourceAccessedInOpenPhysical(phys, rhi::ResourceKind::Buffer, fu.buffer.value, fu.offset,
                                               fu.sizeBytes, 0u, 1u, 0u, 1u, rhi::TextureAspect::Color)) {
                return PassMergeCutReason::IncompatibleBarrier;
            }
        }

        // Check if cur's compiled barriers can be either elided (same-attachment continuation) or hoisted.
        for (u32 b = 0; b < cur.barrierCount; ++b) {
            const rhi::Barrier& bar = *m_compiledBarriers.TryGet(static_cast<size_t>(cur.barrierStart) + b);
            if (bar.kind == rhi::ResourceKind::Texture &&
                isAttachmentInPhysical(phys, firstAtt, bar.handle, bar.baseMipLevel, bar.mipLevelCount,
                                       bar.baseArrayLayer, bar.layerCount, bar.aspect)) {
                const bool sameColorCont = bar.oldLayout == rhi::ResourceLayout::ColorAttachment &&
                                           bar.newLayout == rhi::ResourceLayout::ColorAttachment;
                const bool sameDepthCont = bar.oldLayout == rhi::ResourceLayout::DepthStencilAttachment &&
                                           bar.newLayout == rhi::ResourceLayout::DepthStencilAttachment;
                if (sameColorCont || sameDepthCont) {
                    continue;
                }
                return PassMergeCutReason::IncompatibleBarrier;
            }
            if (resourceAccessedInOpenPhysical(phys, bar.kind, bar.handle, bar.bufferOffset, bar.bufferSize,
                                               bar.baseMipLevel, bar.mipLevelCount, bar.baseArrayLayer,
                                               bar.layerCount, bar.aspect)) {
                return PassMergeCutReason::IncompatibleBarrier;
            }
        }

        return PassMergeCutReason::None;
    };

    auto pushPhysicalBarrier = [&](const rhi::Barrier& bar) noexcept -> bool {
        if (m_physicalBarriers.Size() >= m_physicalBarriers.Capacity() &&
            !m_physicalBarriers.Reserve(m_physicalBarriers.Size() + 16u)) {
            return false;
        }
        return m_physicalBarriers.TryPushBack(bar);
    };

    for (u32 p = 0; p < passCount; ++p) {
        CompiledPassInfo* pi = m_scratchPasses.TryGet(p);
        if (pi->culled) {
            pi->physicalPassIndex = UINT32_MAX;
            pi->cutReasonFromPrevious = PassMergeCutReason::None;
            continue;
        }

        PassMergeCutReason cutReason = PassMergeCutReason::FirstPass;
        if (hasOpenPhysical) {
            PhysicalPassInfo& openPhys = *m_compiledPhysicalPasses.TryGet(openPhysicalIndex);
            cutReason = evaluateMerge(openPhys, openLastLogicalPass, p);
            // Also verify no non-culled logical pass gap broke contiguity inside physical pass span.
            if (cutReason == PassMergeCutReason::None) {
                const FrozenPassAttachEntry& firstAtt = *m_scratchAttachments.TryGet(openPhys.firstLogicalPass);
                const FrozenPassAttachEntry& curAtt = *m_scratchAttachments.TryGet(p);
                // Hoist non-attachment barriers from cur to right before the open physical pass!
                for (u32 b = 0; b < pi->barrierCount; ++b) {
                    const rhi::Barrier& bar = *m_compiledBarriers.TryGet(static_cast<size_t>(pi->barrierStart) + b);
                    if (bar.kind == rhi::ResourceKind::Texture &&
                        isAttachmentInPhysical(openPhys, firstAtt, bar.handle, bar.baseMipLevel, bar.mipLevelCount,
                                               bar.baseArrayLayer, bar.layerCount, bar.aspect)) {
                        continue; // Elided intra-pass ColorAttachment/DepthStencilAttachment continuation.
                    }
                    if (!pushPhysicalBarrier(bar)) {
                        return NOVA_RP_ERR(ErrorCode::OutOfMemory, "physical barrier table allocation failed", p + 1u);
                    }
                    ++openPhys.barrierCount;
                }
                // Update final storeOps of merged physical pass from cur.
                for (u32 c = 0; c < openPhys.colorAttachmentCount; ++c) {
                    openPhys.colorAttachments[c].storeOp = curAtt.desc.colorAttachments[c].storeOp;
                }
                if (openPhys.hasDepthStencil) {
                    openPhys.depthStencil.depthStoreOp = curAtt.desc.depthStencil.depthStoreOp;
                    openPhys.depthStencil.stencilStoreOp = curAtt.desc.depthStencil.stencilStoreOp;
                }
                openPhys.logicalPassCount = (p - openPhys.firstLogicalPass) + 1u;
                pi->physicalPassIndex = openPhysicalIndex;
                pi->cutReasonFromPrevious = PassMergeCutReason::None;
                openLastLogicalPass = p;
                ++outMergedPassCount;
                continue;
            }
        }

        // Start a new physical pass at logical pass p.
        PhysicalPassInfo phys{};
        phys.firstLogicalPass = p;
        phys.logicalPassCount = 1u;
        phys.segmentIndex = pi->segmentIndex;
        phys.graphOwnedRenderPass = pi->graphOwnedRenderPass;
        phys.cutReasonFromPrevious = cutReason;
        phys.barrierStart = static_cast<u32>(m_physicalBarriers.Size());
        phys.barrierCount = 0u;

        const FrozenPassAttachEntry& att = *m_scratchAttachments.TryGet(p);
        if (phys.graphOwnedRenderPass && att.hasDesc) {
            phys.targetsDefaultFramebuffer = att.desc.targetsDefaultFramebuffer;
            phys.colorAttachmentCount = att.desc.colorAttachmentCount;
            for (u32 c = 0; c < phys.colorAttachmentCount; ++c) {
                phys.colorAttachments[c] = att.desc.colorAttachments[c];
            }
            phys.hasDepthStencil = att.desc.hasDepthStencil;
            phys.depthStencil = att.desc.depthStencil;
        }
        for (u32 b = 0; b < pi->barrierCount; ++b) {
            const rhi::Barrier& bar = *m_compiledBarriers.TryGet(static_cast<size_t>(pi->barrierStart) + b);
            if (!pushPhysicalBarrier(bar)) {
                return NOVA_RP_ERR(ErrorCode::OutOfMemory, "physical barrier table allocation failed", p + 1u);
            }
            ++phys.barrierCount;
        }

        if (m_compiledPhysicalPasses.Size() >= m_compiledPhysicalPasses.Capacity() &&
            !m_compiledPhysicalPasses.Reserve(m_compiledPhysicalPasses.Size() + 8u)) {
            return NOVA_RP_ERR(ErrorCode::OutOfMemory, "physical pass table allocation failed", p + 1u);
        }
        openPhysicalIndex = static_cast<u32>(m_compiledPhysicalPasses.Size());
        (void)m_compiledPhysicalPasses.TryPushBack(phys);
        pi->physicalPassIndex = openPhysicalIndex;
        pi->cutReasonFromPrevious = cutReason;
        hasOpenPhysical = true;
        openLastLogicalPass = p;
    }

    return Result<void>::Success();
}

NOVA_RENDER_NOINLINE Result<void> RenderPipeline::CompileFrame(const RenderContext& context, rhi::ResourceStateTracker& tracker,
                                          Span<const FrameSegmentSpec> segments) noexcept {
    const bool hasClock = context.clockNowNs != nullptr;
    const rhi::u64 compileStartNs = hasClock ? context.clockNowNs(context.clockUserData) : 0u;

    ViewportSnapshot viewport{};
    OutputTargetDecision outputDecision{};
    u32 failedPassOrdinal = 0;
    IRenderPass* failedPass = nullptr;
    rhi::ResourceKind failedKind = rhi::ResourceKind::Buffer;
    rhi::u64 failedHandle = 0;

    // 1. Freeze enabled passes & planned uploads, call DescribeUses once per pass, validate every handle & device epoch.
    const Result<void> frozen = FreezeAndValidateInputs(context, tracker, segments, viewport, outputDecision,
                                                        failedPassOrdinal, failedPass, failedKind, failedHandle);
    if (frozen.IsErr()) {
        m_lastCompileFailed = true;
        RenderContext mutableCtx = context;
        mutableCtx.encoder = context.encoder;
        return FailPass(mutableCtx, tracker, failedPass, frozen.Code(),
                        frozen.GetError().message.Data() != nullptr ? frozen.GetError().message.Data()
                                                                    : NOVA_RP_MSG("pass input freeze/validation failed"),
                        failedPassOrdinal, failedKind, failedHandle);
    }

    // 2. Mandatory intra-pass conflict validation runs BEFORE culling and EVEN on plan cache hit!
    const Result<void> conflicts =
            ValidateIntraPassConflicts(failedPassOrdinal, failedPass, failedKind, failedHandle);
    if (conflicts.IsErr()) {
        m_lastCompileFailed = true;
        RenderContext mutableCtx = context;
        return FailPass(mutableCtx, tracker, failedPass, conflicts.Code(),
                        conflicts.GetError().message.Data() != nullptr
                                ? conflicts.GetError().message.Data()
                                : NOVA_RP_MSG("intra-pass resource conflict validation failed"),
                        failedPassOrdinal, failedKind, failedHandle);
    }

    // 3. Classify cache hit vs exact invalidation reason(s).
    const PlanInvalidationReason invalidation = ClassifyCacheInvalidation(context, viewport);
    const bool cacheHit = (invalidation == PlanInvalidationReason::None);
    // DEFECT-CORE50-01: when the active RHI device epoch changes across OnDeviceLost()/RebindDevice(),
    // purge dead-device resource handles from m_committedVersions before compiling lifetimes so
    // repeated device rebuilds maintain 0 B steady-state host memory growth and bounded scan cost.
    const rhi::u64 currentDeviceEpoch = static_cast<rhi::u64>(context.device->GetEpoch());
    if (m_activeDeviceEpoch != 0u && currentDeviceEpoch != 0u && currentDeviceEpoch != m_activeDeviceEpoch) {
        m_committedVersions.Clear();
    }
    rhi::u64 offscreenPeakBytes = m_cachedOffscreenPeakBytes;
    u32 peakTransientAttachments = m_cachedPeakTransientAttachments;
    rhi::u64 peakTransientBytes = m_cachedPeakTransientBytes;
    u32 livePassCount = m_cachedLivePassCount;
    u32 culledPassCount = m_cachedCulledPassCount;
    u32 skippedUploadCount = m_cachedSkippedUploadCount;

    if (cacheHit) {
        // Apply cached culling mask & upload liveness onto fresh scratch passes.
        for (size_t p = 0; p < m_scratchPasses.Size() && p < m_cachedPasses.Size(); ++p) {
            m_scratchPasses.TryGet(p)->culled = m_cachedPasses.TryGet(p)->culled;
        }
        for (size_t u = 0; u < m_scratchUploads.Size() && u < m_cachedUploads.Size(); ++u) {
            m_scratchUploads.TryGet(u)->live = m_cachedUploads.TryGet(u)->live;
        }
    } else {
        const Result<void> culled = CompileCullingAndLifetimes(
                context, livePassCount, culledPassCount, skippedUploadCount, offscreenPeakBytes,
                peakTransientAttachments, peakTransientBytes);
        if (culled.IsErr()) {
            m_lastCompileFailed = true;
            RenderContext mutableCtx = context;
            return FailPass(mutableCtx, tracker, nullptr, culled.Code(),
                            culled.GetError().message.Data() != nullptr
                                    ? culled.GetError().message.Data()
                                    : NOVA_RP_MSG("culling and lifetime compilation failed"),
                            0u, rhi::ResourceKind::Buffer, 0u);
        }
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
        if (context.generateDiagnosticEdges) {
            const Result<void> edgesBuilt = MaterializeDiagnosticEdges(m_scratchPasses, m_scratchUses, m_scratchEdges);
            if (edgesBuilt.IsErr()) {
                m_lastCompileFailed = true;
                RenderContext mutableCtx = context;
                return FailPass(mutableCtx, tracker, nullptr, edgesBuilt.Code(),
                                edgesBuilt.GetError().message.Data() != nullptr
                                        ? edgesBuilt.GetError().message.Data()
                                        : NOVA_RP_MSG("diagnostic edge generation failed"),
                                0u, rhi::ResourceKind::Buffer, 0u);
            }
        } else {
            m_scratchEdges.Clear();
        }
#else
        m_scratchEdges.Clear();
#endif
    }

    // 4. Always run tracker & BarrierCompiler against the tracker's actual committed initial state.
    u32 rawBarrierCount = 0;
    const Result<void> compiledBarriers = CompileTrackersAndBarriers(
            context, tracker, rawBarrierCount, failedPassOrdinal, failedPass, failedKind, failedHandle);
    if (compiledBarriers.IsErr()) {
        m_lastCompileFailed = true;
        RenderContext mutableCtx = context;
        return FailPass(mutableCtx, tracker, failedPass, compiledBarriers.Code(),
                        compiledBarriers.GetError().message.Data() != nullptr
                                ? compiledBarriers.GetError().message.Data()
                                : NOVA_RP_MSG("tracker/barrier compilation failed"),
                        failedPassOrdinal, failedKind, failedHandle);
    }

    // 5. Conditionally merge compatible AllowPassMerge raster passes into physical render passes.
    u32 mergedPassCount = 0;
    const Result<void> physicalBuilt = BuildPhysicalPasses(context, mergedPassCount);
    if (physicalBuilt.IsErr()) {
        m_lastCompileFailed = true;
        RenderContext mutableCtx = context;
        return FailPass(mutableCtx, tracker, nullptr, physicalBuilt.Code(),
                        physicalBuilt.GetError().message.Data() != nullptr
                                ? physicalBuilt.GetError().message.Data()
                                : NOVA_RP_MSG("physical pass compilation failed"),
                        0u, rhi::ResourceKind::Buffer, 0u);
    }

    // 6. Commit structural cache on miss (or update dynamic barrier/physical indices on hit).
    if (cacheHit) {
        ++m_cacheHitCount;
        for (size_t i = 0; i < m_cachedLifetimes.Size(); ++i) {
            ResourceLifetimeEntry& entry = *m_cachedLifetimes.TryGet(i);
            entry.contentVersion = ContentVersion(entry.kind, entry.handle);
        }
        for (size_t p = 0; p < m_cachedPasses.Size(); ++p) {
            CompiledPassInfo* dst = m_cachedPasses.TryGet(p);
            const CompiledPassInfo* src = m_scratchPasses.TryGet(p);
            dst->barrierStart = src->barrierStart;
            dst->barrierCount = src->barrierCount;
            dst->physicalPassIndex = src->physicalPassIndex;
            dst->cutReasonFromPrevious = src->cutReasonFromPrevious;
        }
        // Refresh exact per-frame byte sizes for dynamicSize streaming entries so
        // preflight, VerifyPassEncodedAccesses, and rollback always check this frame's range.
        for (size_t i = 0; i < m_cachedUploads.Size() && i < m_scratchUploads.Size(); ++i) {
            FrozenUploadEntry* dst = m_cachedUploads.TryGet(i);
            const FrozenUploadEntry* src = m_scratchUploads.TryGet(i);
            if (dst->dynamicSize) {
                dst->sizeBytes = src->sizeBytes;
            }
        }
        for (size_t i = 0; i < m_cachedUses.Size() && i < m_scratchUses.Size(); ++i) {
            FrozenUseEntry* dst = m_cachedUses.TryGet(i);
            const FrozenUseEntry* src = m_scratchUses.TryGet(i);
            if (dst->usage.dynamicSize && dst->usage.use.kind == rhi::ResourceKind::Buffer) {
                dst->usage.use.sizeBytes = src->usage.use.sizeBytes;
            }
        }
    } else {
        ++m_cacheMissCount;
        ++m_recompileCount;
        if (!CopyArrayPreserveCapacity(m_scratchPasses, m_cachedPasses) ||
            !CopyArrayPreserveCapacity(m_scratchUses, m_cachedUses) ||
            !CopyArrayPreserveCapacity(m_scratchUploads, m_cachedUploads) ||
            !CopyArrayPreserveCapacity(m_scratchAttachments, m_cachedAttachments) ||
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
            !CopyArrayPreserveCapacity(m_scratchEdges, m_cachedEdges) ||
#endif
            !CopyArrayPreserveCapacity(m_scratchLifetimes, m_cachedLifetimes)) {
            m_hasValidCachedPlan = false;
            m_diagnosticEdgesValid = false;
            m_lastCompileFailed = true;
            RenderContext mutableCtx = context;
            return FailPass(mutableCtx, tracker, nullptr, ErrorCode::OutOfMemory,
                            NOVA_RP_MSG("plan cache storage allocation failed"), 0, rhi::ResourceKind::Buffer, 0);
        }
        m_cachedViewport = viewport;
        m_cachedSceneColorView = context.sceneColorView;
        m_cachedSceneDepthView = context.sceneDepthView;
        m_cachedSwapchainView = context.swapchainView;
        m_cachedDeviceEpoch = context.device->GetEpoch();
        m_cachedResourceVersionHint = context.resourceVersionHint;
        m_cachedRegistrationRevision = m_registrationRevision;
        m_cachedOffscreenPeakBytes = offscreenPeakBytes;
        m_cachedPeakTransientAttachments = peakTransientAttachments;
        m_cachedPeakTransientBytes = peakTransientBytes;
        m_cachedLivePassCount = livePassCount;
        m_cachedCulledPassCount = culledPassCount;
        m_cachedSkippedUploadCount = skippedUploadCount;
        m_cachedEnableDeadPassCulling = context.enableDeadPassCulling;
        m_cachedEnablePassMerging = context.enablePassMerging;
        m_cachedGenerateDiagnosticEdges = context.generateDiagnosticEdges;
        m_cachedAllowDirectDefaultFramebuffer = context.allowDirectDefaultFramebuffer;
        m_cachedHasReadback = context.hasReadback;
        m_cachedHasPostProcess = context.hasPostProcess;
        m_cachedRequiresRollbackIsolation = context.requiresRollbackIsolation;
        m_cachedHostBlitActive = context.hostBlitActive;
        m_cachedDefaultFramebufferExtent = context.defaultFramebufferExtent;
        m_cachedSurfaceGeneration = context.surfaceGeneration;
        m_diagnosticEdgesValid = context.generateDiagnosticEdges;
        m_hasValidCachedPlan = true;
    }
    m_lastCompileFailed = false;
    m_pendingDeviceEpochReset = false;
    m_lastOutputDecision = outputDecision;
    m_activeDeviceEpoch = static_cast<rhi::u64>(context.device->GetEpoch());

    const rhi::u64 compileEndNs = hasClock ? context.clockNowNs(context.clockUserData) : 0u;
    m_lastPlanStats.frameIndex = context.frameIndex;
    m_lastPlanStats.deviceEpoch = context.device->GetEpoch();
    m_lastPlanStats.enabledPassCount = static_cast<u32>(m_cachedPasses.Size());
    m_lastPlanStats.livePassCount = m_cachedLivePassCount;
    m_lastPlanStats.culledPassCount = m_cachedCulledPassCount;
    m_lastPlanStats.physicalPassCount = static_cast<u32>(m_compiledPhysicalPasses.Size());
    m_lastPlanStats.mergedPassCount = mergedPassCount;
    m_lastPlanStats.declaredUseCount = static_cast<u32>(m_cachedUses.Size());
    m_lastPlanStats.edgeCount = m_diagnosticEdgesValid ? static_cast<u32>(m_cachedEdges.Size()) : 0u;
    m_lastPlanStats.rawBarrierCount = rawBarrierCount;
    m_lastPlanStats.barrierCount = static_cast<u32>(m_physicalBarriers.Size());
    m_lastPlanStats.resourceCount = static_cast<u32>(m_cachedLifetimes.Size());
    m_lastPlanStats.plannedUploadCount = static_cast<u32>(m_cachedUploads.Size());
    m_lastPlanStats.skippedPlannedUploadCount = m_cachedSkippedUploadCount;
    m_lastPlanStats.offscreenTexturePeakBytes = m_cachedOffscreenPeakBytes;
    m_lastPlanStats.compileDurationAvailable = hasClock;
    m_lastPlanStats.compileDurationNs = (hasClock && compileEndNs >= compileStartNs) ? (compileEndNs - compileStartNs) : 0u;
    m_lastPlanStats.diagnosticEdgesGenerated = m_diagnosticEdgesValid;
    m_lastPlanStats.cacheHit = cacheHit;
    m_lastPlanStats.invalidationReasons = invalidation;
    m_lastPlanStats.outputRoute = outputDecision.route;
    m_lastPlanStats.directOutputBlockers = outputDecision.blockers;
    m_lastPlanStats.cacheHitCount = m_cacheHitCount;
    m_lastPlanStats.cacheMissCount = m_cacheMissCount;
    m_lastPlanStats.recompileCount = m_recompileCount;

    // Populate zero-STL execution diagnostics snapshot (0 heap allocs when within pre-reserved capacity).
    m_passTimings.Clear();
    if (m_cachedPasses.Size() > m_passTimings.Capacity() && !m_passTimings.Reserve(m_cachedPasses.Size())) {
        m_lastCompileFailed = true;
        RenderContext mutableCtx = context;
        return FailPass(mutableCtx, tracker, nullptr, ErrorCode::OutOfMemory,
                        NOVA_RP_MSG("execution diagnostics timing table allocation failed"), 0u,
                        rhi::ResourceKind::Buffer, 0u);
    }
    m_lastTransientPeakReport = RenderGraphTransientPeakReport{};
    m_lastTransientPeakReport.livePassCount = m_cachedLivePassCount;
    m_lastTransientPeakReport.culledPassCount = m_cachedCulledPassCount;
    m_lastTransientPeakReport.physicalPassCount = static_cast<u32>(m_compiledPhysicalPasses.Size());
    m_lastTransientPeakReport.mergedPassCount = mergedPassCount;
    m_lastTransientPeakReport.peakTransientAttachments = m_cachedPeakTransientAttachments;
    m_lastTransientPeakReport.peakTransientBytes = m_cachedPeakTransientBytes;
    m_lastTransientPeakReport.compiledPlanEpoch = m_activeDeviceEpoch;
    m_lastTransientPeakReport.recompileCount = m_recompileCount;
    m_lastTransientPeakReport.lastInvalidationReason = invalidation;

    for (u32 p = 0; p < static_cast<u32>(m_cachedPasses.Size()); ++p) {
        const CompiledPassInfo& pi = *m_cachedPasses.TryGet(p);
        RenderGraphPassTimingEntry timing{};
        timing.passIndex = p;
        timing.slot = pi.slot;
        timing.mergedPhysicalPassIndex = pi.culled ? rhi::kInvalidIndex32 : pi.physicalPassIndex;
        timing.culled = pi.culled;
        timing.mergeCutReason = pi.culled ? PassMergeCutReason::None : pi.cutReasonFromPrevious;
        timing.lastCpuDurationUs = 0u;
        timing.drawItemCount = 0u;
        (void)m_passTimings.TryPushBack(timing);
        if (!pi.culled) {
            const u32 cutIdx = static_cast<u32>(pi.cutReasonFromPrevious);
            if (cutIdx < kPassMergeCutReasonCount) {
                ++m_lastTransientPeakReport.cutReasonCounts[cutIdx];
            }
        }
    }
    m_hasExecutionDiagnostics = true;
    return Result<void>::Success();
}

NOVA_RENDER_NOINLINE Result<void> RenderPipeline::VerifyPassEncodedAccesses(const RenderContext& context, u32 passIndex, size_t usageStart,
                                                       size_t streamByteStart, bool graphOwnedRenderPass,
                                                       ActiveBindGroupState& activeBindGroups,
                                                       u32& outDrawItemCount,
                                                       rhi::ResourceKind& outFailedKind,
                                                       rhi::u64& outFailedHandle) const noexcept {
    outDrawItemCount = 0u;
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
        return NOVA_RP_ERR(ErrorCode::InternalError, "invalid encoded stream slice", passOrdinal);
    }
    const Span<const rhi::u8> passBytes = allBytes.Subspan(streamByteStart, allBytes.Size() - streamByteStart);
    rhi::CommandStreamReader reader(passBytes);
    rhi::CommandRecordView record{};

    rhi::BindGroupHandle (&boundGroups)[rhi::kEncoderMaxBindGroups] = activeBindGroups.groups;
    bool (&boundGroupValid)[rhi::kEncoderMaxBindGroups] = activeBindGroups.valid;
    rhi::u64 (&boundDynamicOffsets)[rhi::kEncoderMaxBindGroups][rhi::kMaxDynamicOffsets] =
            activeBindGroups.dynamicOffsets;
    rhi::u32 (&boundDynamicOffsetCount)[rhi::kEncoderMaxBindGroups] = activeBindGroups.dynamicOffsetCount;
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
                return NOVA_RP_ERR(ErrorCode::InvalidHandle, "bound bind group became invalid during pass execution", passOrdinal);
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
                        return NOVA_RP_ERR(ErrorCode::InvalidHandle, "bound texture view is invalid", passOrdinal);
                    }
                    const rhi::SubresourceRange& range = vdesc.Value().range;
                    const FrozenUseEntry* cov = findCoveringTexture(
                            tex.Value().value, range.baseMipLevel, range.mipLevelCount, range.baseArrayLayer,
                            range.layerCount, range.aspect, true, false, false, rhi::ResourceLayout::Undefined);
                    if (cov == nullptr) {
                        outFailedKind = rhi::ResourceKind::Texture;
                        outFailedHandle = tex.Value().value;
                        return NOVA_RP_ERR(ErrorCode::InvalidState, "bound texture view subresource is not covered by declared uses", passOrdinal);
                    }
                } else if (entry.resource.kind == rhi::BindGroupResource::Kind::Buffer) {
                    u64 effOffset = entry.resource.offset;
                    u64 appliedDynOffset = 0;
                    if (dynCursor < boundDynamicOffsetCount[g]) {
                        appliedDynOffset = boundDynamicOffsets[g][dynCursor++];
                        if (!AddU64(effOffset, appliedDynOffset, effOffset)) {
                            outFailedKind = rhi::ResourceKind::Buffer;
                            outFailedHandle = entry.resource.handle;
                            return NOVA_RP_ERR(ErrorCode::SizeOverflow, "bind group dynamic offset overflow", passOrdinal);
                        }
                    }
                    const u64 reqSize = entry.resource.size == UINT64_MAX ? 0u : entry.resource.size;
                    if (!findCoveringBuffer(entry.resource.handle, effOffset, reqSize, true, false)) {
                        outFailedKind = rhi::ResourceKind::Buffer;
                        outFailedHandle = entry.resource.handle;
                        return NOVA_RP_ERR(ErrorCode::InvalidState, "bound buffer byte range/offset is not covered by declared uses", passOrdinal);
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
                if (graphOwnedRenderPass) {
                    return NOVA_RP_ERR(ErrorCode::InvalidState, "draw-only AllowPassMerge callback must not call BeginRenderPass", passOrdinal);
                }
                const auto* p = record.TryAs<rhi::CommandBeginRenderPassPayload>();
                if (p == nullptr) {
                    return NOVA_RP_ERR(ErrorCode::InternalError, "corrupt BeginRenderPass payload", passOrdinal);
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
                        return NOVA_RP_ERR(ErrorCode::InvalidHandle, "render pass color attachment view invalid", passOrdinal);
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
                        return NOVA_RP_ERR(ErrorCode::InvalidState, "color attachment subresource or loadOp conflicts with declared uses", passOrdinal);
                    }
                    if (firstInPass && att.loadOp == rhi::LoadOp::Clear && cov->usage.loadOp == rhi::LoadOp::Load) {
                        outFailedKind = rhi::ResourceKind::Texture;
                        outFailedHandle = tex.Value().value;
                        return NOVA_RP_ERR(ErrorCode::InvalidState, "color attachment Clear conflicts with declared LoadOp::Load", passOrdinal);
                    }
                    if (att.storeOp == rhi::StoreOp::Discard && cov->usage.storeOp != rhi::StoreOp::Discard) {
                        outFailedKind = rhi::ResourceKind::Texture;
                        outFailedHandle = tex.Value().value;
                        return NOVA_RP_ERR(ErrorCode::InvalidState, "color attachment StoreOp::Discard conflicts with declared StoreOp::Store", passOrdinal);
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
                            return NOVA_RP_ERR(ErrorCode::InvalidHandle, "resolve target view invalid", passOrdinal);
                        }
                        const rhi::SubresourceRange& rrange = rdesc.Value().range;
                        if (findCoveringTexture(rtex.Value().value, rrange.baseMipLevel, rrange.mipLevelCount,
                                                rrange.baseArrayLayer, rrange.layerCount, rrange.aspect, false, true,
                                                false, rhi::ResourceLayout::Undefined) == nullptr) {
                            outFailedKind = rhi::ResourceKind::Texture;
                            outFailedHandle = rtex.Value().value;
                            return NOVA_RP_ERR(ErrorCode::InvalidState, "resolve target subresource not covered by declared uses", passOrdinal);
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
                        return NOVA_RP_ERR(ErrorCode::InvalidHandle, "render pass depth attachment view invalid", passOrdinal);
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
                        return NOVA_RP_ERR(ErrorCode::InvalidState, "depth attachment subresource or loadOp conflicts with declared uses", passOrdinal);
                    }
                    if (!depth.depthReadOnly && depth.depthStoreOp == rhi::StoreOp::Discard &&
                        cov->usage.storeOp != rhi::StoreOp::Discard) {
                        outFailedKind = rhi::ResourceKind::Texture;
                        outFailedHandle = tex.Value().value;
                        return NOVA_RP_ERR(ErrorCode::InvalidState, "depth attachment StoreOp::Discard conflicts with declared StoreOp::Store", passOrdinal);
                    }
                    markAttachmentSeen(tex.Value().value, range);
                }
                break;
            }
            case rhi::CommandOp::EndRenderPass: {
                if (graphOwnedRenderPass) {
                    return NOVA_RP_ERR(ErrorCode::InvalidState, "draw-only AllowPassMerge callback must not call EndRenderPass", passOrdinal);
                }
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
                if (outDrawItemCount < UINT32_MAX) {
                    ++outDrawItemCount;
                }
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
                        return NOVA_RP_ERR(ErrorCode::InvalidHandle, "copy destination texture invalid", passOrdinal);
                    }
                    const rhi::TextureAspect aspect = DefaultAspectForFormat(tdesc.Value().format);
                    if (findCoveringTexture(p->texture.value, p->mipLevel, 1u, p->arrayLayer, 1u, aspect, false, true,
                                            false, rhi::ResourceLayout::Undefined) == nullptr) {
                        outFailedKind = rhi::ResourceKind::Texture;
                        outFailedHandle = p->texture.value;
                        return NOVA_RP_ERR(ErrorCode::InvalidState, "CopyBufferToTexture target subresource not covered by declared uses", passOrdinal);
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
            return NOVA_RP_ERR(ErrorCode::InvalidState, "pass accessed a resource or byte range not covered by its declared uses", passOrdinal);
        }
    }

    return Result<void>::Success();
}

NOVA_RENDER_NOINLINE Result<void> RenderPipeline::RecordPassRange(RenderContext& context, rhi::ResourceStateTracker& tracker,
                                             u32 firstPassIndex, u32 passCount) noexcept {
    auto runSinglePass = [&](u32 p, bool graphOwned, ActiveBindGroupState& bindState) noexcept -> Result<void> {
        const CompiledPassInfo& passInfo = *m_cachedPasses.TryGet(p);
        IRenderPass* pass = passInfo.pass;
        const u32 passOrdinal = p + 1u;
        const size_t usageStart = context.encoder->UsageCount();
        const size_t streamByteStart = context.encoder->EncodedBytes().Size();
        const bool hasClock = context.clockNowNs != nullptr;
        const rhi::u64 passStartNs = hasClock ? context.clockNowNs(context.clockUserData) : 0u;

        const Result<void> executed = pass->Execute(context);
        const rhi::u64 passEndNs = hasClock ? context.clockNowNs(context.clockUserData) : 0u;
        if (executed.IsErr()) {
            return FailPass(context, tracker, pass, executed.Code(),
                            graphOwned ? NOVA_RP_MSG("draw-only pass Execute failed")
                                       : NOVA_RP_MSG("pass Execute failed"),
                            passOrdinal, rhi::ResourceKind::Buffer, 0);
        }
        if (context.encoder->InRenderPass() != graphOwned) {
            return FailPass(context, tracker, pass, ErrorCode::InvalidState,
                            graphOwned ? NOVA_RP_MSG("draw-only AllowPassMerge pass illegally closed graph-owned render pass")
                                       : NOVA_RP_MSG("pass returned with an unfinished render pass"),
                            passOrdinal, rhi::ResourceKind::Buffer, 0);
        }

        u32 drawItemCount = 0u;
        rhi::ResourceKind failedKind = rhi::ResourceKind::Buffer;
        rhi::u64 failedHandle = 0;
        const Result<void> verified = VerifyPassEncodedAccesses(context, p, usageStart, streamByteStart, graphOwned,
                                                                bindState, drawItemCount, failedKind, failedHandle);
        if (verified.IsErr()) {
            const char* msg = verified.GetError().message.Data() != nullptr
                                      ? verified.GetError().message.Data()
                                      : NOVA_RP_MSG("pass accessed a resource not covered by its declared uses");
            return FailPass(context, tracker, pass, verified.Code(), msg, passOrdinal, failedKind, failedHandle);
        }

        RenderGraphPassTimingEntry* timing = m_passTimings.TryGet(p);
        if (timing != nullptr) {
            timing->lastCpuDurationUs =
                    (hasClock && passEndNs >= passStartNs) ? ((passEndNs - passStartNs) / 1000u) : 0u;
            timing->drawItemCount = drawItemCount;
        }

        if (m_lastExecutedSlots.Size() >= m_lastExecutedSlots.Capacity() &&
            !m_lastExecutedSlots.Reserve(m_lastExecutedSlots.Size() + 1u)) {
            return FailPass(context, tracker, pass, ErrorCode::OutOfMemory,
                            NOVA_RP_MSG("executed slot table allocation failed"), passOrdinal,
                            rhi::ResourceKind::Buffer, 0);
        }
        (void)m_lastExecutedSlots.TryPushBack(passInfo.slot);
        return Result<void>::Success();
    };

    const u32 endPass = firstPassIndex + passCount;
    for (size_t physIdx = 0; physIdx < m_compiledPhysicalPasses.Size(); ++physIdx) {
        const PhysicalPassInfo& phys = *m_compiledPhysicalPasses.TryGet(physIdx);
        if (phys.firstLogicalPass < firstPassIndex || phys.firstLogicalPass >= endPass) {
            continue;
        }
        const CompiledPassInfo& firstPassInfo = *m_cachedPasses.TryGet(phys.firstLogicalPass);
        IRenderPass* firstPass = firstPassInfo.pass;
        const u32 firstPassOrdinal = phys.firstLogicalPass + 1u;

        // Emit merged physical pass barriers right BEFORE BeginRenderPass (in-stream barrier position).
        if (phys.barrierCount > 0u) {
            const Span<const rhi::Barrier> physBarriers =
                    m_physicalBarriers.AsSpan().Subspan(phys.barrierStart, phys.barrierCount);
            const Result<void> barrierRecord = context.encoder->RecordBarriers(physBarriers);
            if (barrierRecord.IsErr()) {
                return FailPass(context, tracker, firstPass, barrierRecord.Code(), NOVA_RP_MSG("failed to record pass barriers"),
                                firstPassOrdinal, rhi::ResourceKind::Buffer, 0);
            }
        }

        ActiveBindGroupState bindState{};
        if (phys.graphOwnedRenderPass) {
            rhi::RenderPassDesc rpd{};
            rpd.label = firstPass != nullptr ? firstPass->Name() : StringView("MergedPass");
            rpd.colorAttachments = Span<const rhi::RenderPassColorAttachment>(phys.colorAttachments,
                                                                            phys.colorAttachmentCount);
            rpd.depthStencil = phys.hasDepthStencil ? &phys.depthStencil : nullptr;

            const Result<void> began = context.encoder->BeginRenderPass(rpd);
            if (began.IsErr()) {
                return FailPass(context, tracker, firstPass, began.Code(),
                                began.GetError().message.Data() != nullptr
                                        ? began.GetError().message.Data()
                                        : NOVA_RP_MSG("graph-owned BeginRenderPass failed"),
                                firstPassOrdinal, rhi::ResourceKind::Texture, 0);
            }

            const u32 physEnd = phys.firstLogicalPass + phys.logicalPassCount;
            for (u32 p = phys.firstLogicalPass; p < physEnd && p < endPass; ++p) {
                if (m_cachedPasses.TryGet(p)->culled) {
                    continue;
                }
                const Result<void> step = runSinglePass(p, true, bindState);
                if (step.IsErr()) {
                    return step;
                }
            }

            const Result<void> ended = context.encoder->EndRenderPass();
            if (ended.IsErr()) {
                return FailPass(context, tracker, firstPass, ended.Code(), NOVA_RP_MSG("graph-owned EndRenderPass failed"),
                                firstPassOrdinal, rhi::ResourceKind::Texture, 0);
            }
        } else {
            // Legacy self-managed render pass (pass emits its own BeginRenderPass/EndRenderPass).
            const Result<void> step = runSinglePass(phys.firstLogicalPass, false, bindState);
            if (step.IsErr()) {
                return step;
            }
        }
    }
    return Result<void>::Success();
}

Result<void> RenderPipeline::Render(RenderContext& context) noexcept {
    if (!context.prefixSegments.IsEmpty() || !context.prefixColors.IsEmpty() ||
        !context.prefixUploads.IsEmpty() || context.submitPrefix != nullptr) {
        return NOVA_RP_ERR(ErrorCode::InvalidArgument, "a prefix requires segmented frame preflight", 0);
    }
    if (!m_initialized) {
        return NOVA_RP_ERR(ErrorCode::InvalidState, "pipeline not initialized", 0);
    }
    if (m_hasPendingSubmission) {
        return NOVA_RP_ERR(ErrorCode::InvalidState, "previous deferred frame submission is still pending", 0);
    }
    if (context.device == nullptr || context.encoder == nullptr) {
        return NOVA_RP_ERR(ErrorCode::InvalidArgument, "render context requires device and encoder", 0);
    }
    if (context.device->IsLost()) {
        return NOVA_RP_ERR(ErrorCode::DeviceLost, "device is lost", 0);
    }
    if (context.encoder->IsFinished()) {
        return NOVA_RP_ERR(ErrorCode::InvalidState, "encoder is already finished", 0);
    }
    if (context.encoder->InRenderPass()) {
        return NOVA_RP_ERR(ErrorCode::InvalidState, "encoder has an open render pass before pipeline execution", 0);
    }
    m_lastExecutedSlots.Clear();
    m_lastFailedPassName = StringView();
    m_lastFailure = RenderFailureInfo{};
    if (context.activeViewport != nullptr && context.activeViewport->IsEmpty()) {
        m_passTimings.Clear();
        m_lastTransientPeakReport.livePassCount = 0u;
        m_lastTransientPeakReport.culledPassCount = 0u;
        m_lastTransientPeakReport.physicalPassCount = 0u;
        m_lastTransientPeakReport.mergedPassCount = 0u;
        m_lastTransientPeakReport.peakTransientAttachments = 0u;
        m_lastTransientPeakReport.peakTransientBytes = 0u;
        for (u32 i = 0; i < kPassMergeCutReasonCount; ++i) {
            m_lastTransientPeakReport.cutReasonCounts[i] = 0u;
        }
        m_lastOutputDecision.route = OutputTargetRoute::SuspendedZeroArea;
        m_lastOutputDecision.blockers = DirectOutputBlocker::ZeroExtent;
        return Result<void>::Success();
    }

    rhi::ResourceStateTracker& tracker = context.stateTracker != nullptr ? *context.stateTracker : m_tracker;

    // Phase 1: Freeze inputs, validate planned writes & conflicts, cull, merge, and compile barriers for ALL passes
    // before ANY pass Execute() or device write is invoked.
    const Result<void> compiled = CompileFrame(context, tracker, Span<const FrameSegmentSpec>());
    if (compiled.IsErr()) {
        return compiled;
    }

    // Phase 2: Record barriers, execute each live pass, and reverse-check encoded views/subresources/offsets.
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
        CommitContentVersionsForUploads(static_cast<u32>(m_cachedUploads.Size()));
        CommitContentVersionsForPassRange(0u, static_cast<u32>(m_cachedPasses.Size()));
        ++m_renderCount;
    }
    return Result<void>::Success();
}

Result<void> RenderPipeline::CommitFrameSubmission(rhi::SubmissionToken token) noexcept {
    if (!m_initialized || !m_hasPendingSubmission || m_pendingTracker == nullptr) {
        return NOVA_RP_ERR(ErrorCode::InvalidState, "no pending frame submission to commit", 0);
    }
    m_pendingTracker->CommitSubmission();
    CommitContentVersionsForUploads(static_cast<u32>(m_cachedUploads.Size()));
    CommitContentVersionsForPassRange(0u, static_cast<u32>(m_cachedPasses.Size()));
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
    m_diagnosticEdgesValid = false;
}

Result<void> RenderPipeline::ExecuteSegmentedFrame(RenderContext& context, Span<const FrameSegmentSpec> segments,
                                                   SegmentPreSubmitFn preSubmit, void* preSubmitUserData,
                                                   SegmentedSubmitResult& outResult) noexcept {
    outResult = SegmentedSubmitResult{};
    outResult.totalSegments = static_cast<u32>(segments.Size());

    if (!m_initialized) {
        return NOVA_RP_ERR(ErrorCode::InvalidState, "pipeline not initialized", 0);
    }
    if (m_hasPendingSubmission) {
        return NOVA_RP_ERR(ErrorCode::InvalidState, "previous deferred frame submission is still pending", 0);
    }
    if (context.device == nullptr || segments.IsEmpty()) {
        return NOVA_RP_ERR(ErrorCode::InvalidArgument, "segmented frame requires device and at least one segment", 0);
    }
    if (context.device->IsLost()) {
        return NOVA_RP_ERR(ErrorCode::DeviceLost, "device is lost", 0);
    }
    const size_t prefixCount = context.prefixSegments.Size();
    if (prefixCount != context.prefixColors.Size() ||
        ((prefixCount != 0u) != (context.submitPrefix != nullptr)) ||
        segments.Size() > UINT32_MAX || prefixCount > UINT32_MAX - segments.Size() ||
        context.plannedUploads.Size() > UINT32_MAX ||
        context.prefixUploads.Size() > UINT32_MAX - context.plannedUploads.Size()) {
        return NOVA_RP_ERR(ErrorCode::InvalidArgument, "invalid frame prefix", 0);
    }
    for (const rhi::PlannedUploadDesc& up : context.prefixUploads) {
        if (up.segmentIndex >= prefixCount) {
            return NOVA_RP_ERR(ErrorCode::InvalidArgument, "upload outside frame prefix", up.segmentIndex);
        }
    }
    for (size_t i = 0; i < prefixCount; ++i) {
        for (size_t prior = 0; prior < i; ++prior) {
            if (context.prefixColors[prior] == context.prefixColors[i]) {
                return NOVA_RP_ERR(ErrorCode::InvalidArgument, "duplicate prefix target", static_cast<u32>(i + 1u));
            }
        }
        const auto& seg = context.prefixSegments[i];
        bool writesColor = false;
        if (seg.commandBuffer != nullptr) {
            for (const auto& usage : seg.commandBuffer->UsageSummary()) {
                if (usage.kind == rhi::ResourceKind::Texture && usage.handle == context.prefixColors[i].value &&
                    usage.writes) {
                    writesColor = true;
                    break;
                }
            }
        }
        if (!writesColor) {
            return NOVA_RP_ERR(ErrorCode::InvalidArgument, "prefix missing attachment write", seg.logicalPassId);
        }
    }
    for (size_t s = 0; s < segments.Size(); ++s) {
        const FrameSegmentSpec& seg = segments[s];
        if (seg.encoder == nullptr || seg.outCommandBuffer == nullptr || seg.passCount == 0u) {
            return NOVA_RP_ERR(ErrorCode::InvalidArgument, "invalid segment specification", static_cast<u32>(s + 1u));
        }
        if (seg.encoder->IsFinished() || seg.encoder->InRenderPass()) {
            return NOVA_RP_ERR(ErrorCode::InvalidState, "segment encoder is finished or has an open pass", static_cast<u32>(s + 1u));
        }
        for (size_t prev = 0; prev < s; ++prev) {
            if (segments[prev].encoder == seg.encoder || segments[prev].outCommandBuffer == seg.outCommandBuffer) {
                return NOVA_RP_ERR(ErrorCode::InvalidArgument, "segments must use distinct encoders and command buffers", static_cast<u32>(s + 1u));
            }
        }
    }

    m_lastExecutedSlots.Clear();
    m_lastFailedPassName = StringView();
    m_lastFailure = RenderFailureInfo{};
    if (context.activeViewport != nullptr && context.activeViewport->IsEmpty()) {
        m_passTimings.Clear();
        m_lastTransientPeakReport.livePassCount = 0u;
        m_lastTransientPeakReport.culledPassCount = 0u;
        m_lastTransientPeakReport.physicalPassCount = 0u;
        m_lastTransientPeakReport.mergedPassCount = 0u;
        m_lastTransientPeakReport.peakTransientAttachments = 0u;
        m_lastTransientPeakReport.peakTransientBytes = 0u;
        for (u32 i = 0; i < kPassMergeCutReasonCount; ++i) {
            m_lastTransientPeakReport.cutReasonCounts[i] = 0u;
        }
        m_lastOutputDecision.route = OutputTargetRoute::SuspendedZeroArea;
        m_lastOutputDecision.blockers = DirectOutputBlocker::ZeroExtent;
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

    // Phase 1: Whole-frame freeze, planned write pre-validation, conflict check, culling, merging & barrier compilation
    // BEFORE any Execute(), WriteBuffer(), or Submit().
    RenderContext localCtx = context;
    localCtx.encoder = segments[0].encoder;
    const Result<void> compiled = CompileFrame(localCtx, tracker, segments);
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
            m_passTimings.Clear();
            ++m_abortedCount;
            return NOVA_RP_ERR(ErrorCode::InvalidArgument, "segments do not contiguously partition enabled passes", static_cast<u32>(s + 1u));
        }
        cursor += segments[s].passCount;
    }
    if (cursor != static_cast<u32>(m_cachedPasses.Size())) {
        tracker.AbortSubmission();
        abortAllSegmentEncoders();
        m_passTimings.Clear();
        ++m_abortedCount;
        return NOVA_RP_ERR(ErrorCode::InvalidArgument, "segments do not cover all enabled passes", cursor);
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
            m_passTimings.Clear();
            ++m_abortedCount;
            return finished;
        }
    }

    auto replayPrefixIntoTracker = [&](u32 confirmedUploadLimit, u32 succeededSegmentCount) noexcept {
        tracker.AbortSubmission();
        // This path is reached only after all prefix commands succeeded. Replay
        // their color writes before any confirmed main uploads and reads.
        for (const rhi::TextureHandle color : context.prefixColors) {
            if (tracker.BeginScope(++m_scopeCounter).IsOk()) {
                (void)tracker.RecordUse(PassUsage::ColorAttachmentClear(color.value, rhi::StoreOp::Store).use);
                (void)tracker.EndScope();
            }
        }
        const bool anyPrefix = prefixCount != 0u || (confirmedUploadLimit > 0u) || (succeededSegmentCount > 0u);
        if (!anyPrefix) {
            return;
        }
        // A later upload can overwrite a range read by an earlier submission. Replay
        // in device order, including completed writes of the failed segment only.
        u32 nextUpload = 0u;
        for (u32 s = 0u; s <= succeededSegmentCount; ++s) {
            while (nextUpload < confirmedUploadLimit) {
                const FrozenUploadEntry& up = *m_cachedUploads.TryGet(nextUpload);
                if (up.segmentIndex > s) {
                    break;
                }
                ++nextUpload;
                if (!up.live) {
                    continue;
                }
                const rhi::ResourceUse writeUse = rhi::MakeBufferUse(
                        up.buffer.value, up.offset, up.sizeBytes, rhi::PipelineStage::Transfer,
                        rhi::AccessFlags::TransferWrite, rhi::ResourceLayout::Undefined, true, false, true, true);
                if (tracker.BeginScope(++m_scopeCounter).IsOk()) {
                    (void)tracker.RecordUse(writeUse);
                    (void)tracker.EndScope();
                }
            }
            if (s == succeededSegmentCount) {
                break;
            }
            const FrameSegmentSpec& segment = segments[s];
            const u32 end = segment.firstPassIndex + segment.passCount;
            for (u32 p = segment.firstPassIndex; p < end; ++p) {
                const CompiledPassInfo& pi = *m_cachedPasses.TryGet(p);
                if (pi.culled) {
                    continue;
                }
                if (tracker.BeginScope(++m_scopeCounter).IsOk()) {
                    for (u32 u = 0; u < pi.usageCount; ++u) {
                        (void)tracker.RecordUse(
                                m_cachedUses.TryGet(static_cast<size_t>(pi.usageStart) + u)->usage.use);
                    }
                    (void)tracker.EndScope();
                }
            }
        }
        tracker.CommitSubmission();
        CommitContentVersionsForUploads(confirmedUploadLimit);
        if (succeededSegmentCount > 0u) {
            const u32 prefixPasses = segments[succeededSegmentCount - 1u].firstPassIndex +
                                     segments[succeededSegmentCount - 1u].passCount;
            CommitContentVersionsForPassRange(0u, prefixPasses);
        }
    };

    // Phase 2.5: RHI whole-frame preflight (validates all segments + planned uploads + upload ring budget
    // BEFORE the first WriteBuffer or Submit).
    const rhi::DevicePreflightHandle effectivePreflight =
            context.preflightHandle.IsValid() ? context.preflightHandle : context.device->GetPreflightHandle();
    rhi::u64 preflightReservationId = 0u;
    if (prefixCount != 0u && !effectivePreflight.IsValid()) {
        tracker.AbortSubmission();
        abortAllSegmentEncoders();
        m_lastExecutedSlots.Clear();
        m_passTimings.Clear();
        ++m_abortedCount;
        return NOVA_RP_ERR(ErrorCode::InvalidState, "frame prefix requires whole-frame preflight", 0);
    }
    if (effectivePreflight.IsValid()) {
        m_scratchPreflightSegments.Clear();
        m_scratchPreflightUploads.Clear();
        if (!m_scratchPreflightSegments.Reserve(prefixCount + segments.Size()) ||
            !m_scratchPreflightUploads.Reserve(context.prefixUploads.Size() + m_cachedUploads.Size())) {
            tracker.AbortSubmission();
            abortAllSegmentEncoders();
            m_lastExecutedSlots.Clear();
            m_passTimings.Clear();
            ++m_abortedCount;
            return NOVA_RP_ERR(ErrorCode::OutOfMemory, "preflight segment list allocation failed", 0);
        }
        for (const auto& seg : context.prefixSegments) {
            (void)m_scratchPreflightSegments.TryPushBack(seg);
        }
        for (const auto& upload : context.prefixUploads) {
            (void)m_scratchPreflightUploads.TryPushBack(upload);
        }
        for (size_t s = 0; s < segments.Size(); ++s) {
            rhi::PlannedSegmentDesc segDesc{};
            segDesc.commandBuffer = segments[s].outCommandBuffer;
            segDesc.logicalPassId = segments[s].firstPassIndex + 1u;
            (void)m_scratchPreflightSegments.TryPushBack(segDesc);
        }
        if (context.autoFlushPlannedUploads && !context.plannedUploads.IsEmpty()) {
            for (size_t i = 0; i < m_cachedUploads.Size() && i < context.plannedUploads.Size(); ++i) {
                const FrozenUploadEntry& fu = *m_cachedUploads.TryGet(i);
                if (!fu.live) {
                    continue;
                }
                rhi::PlannedUploadDesc upDesc{};
                upDesc.segmentIndex = static_cast<u32>(prefixCount) + fu.segmentIndex;
                upDesc.uploadIndex = static_cast<rhi::u32>(i);
                upDesc.commandByteOffset = rhi::kInvalidIndex32;
                upDesc.kind = rhi::ResourceKind::Buffer;
                upDesc.handleRaw = fu.buffer.value;
                upDesc.byteOffset = fu.offset;
                upDesc.byteSize = fu.sizeBytes;
                (void)m_scratchPreflightUploads.TryPushBack(upDesc);
            }
        }
        rhi::FramePreflightRequest req{};
        req.frameId = context.frameIndex;
        req.expectedEpoch = context.device->GetEpoch();
        req.segments = m_scratchPreflightSegments.AsSpan();
        req.uploads = m_scratchPreflightUploads.AsSpan();
        const Result<rhi::FramePreflightResult> pf = effectivePreflight.Preflight(req);
        if (pf.IsErr() || !pf.Value().ok) {
            tracker.AbortSubmission();
            abortAllSegmentEncoders();
            m_lastExecutedSlots.Clear();
            m_passTimings.Clear();
            ++m_abortedCount;
            if (pf.IsOk() && pf.Value().reservationId != 0u) {
                effectivePreflight.Release(pf.Value().reservationId);
            }
            const ErrorCode errCode =
                    pf.IsErr() ? pf.Code()
                               : (pf.Value().firstError.code != ErrorCode::Ok ? pf.Value().firstError.code
                                                                               : ErrorCode::InvalidState);
            const StringView errMsg = pf.IsErr()
                                              ? pf.GetError().message
                                              : (!pf.Value().firstError.message.IsEmpty()
                                                         ? pf.Value().firstError.message
                                                         : StringView(NOVA_RP_MSG("whole-frame preflight rejected frame")));
            m_lastFailure.code = errCode;
            m_lastFailure.reason = errMsg;
            if (pf.IsOk()) {
                m_lastFailure.resourceKind = pf.Value().firstError.resourceKind;
                m_lastFailure.resourceHandle = pf.Value().firstError.resourceHandle;
                m_lastFailure.passOrdinal = pf.Value().firstError.logicalPassId;
                outResult.failedSegmentIndex = pf.Value().firstError.segmentIndex;
                outResult.failedPlannedUploadIndex = pf.Value().firstError.uploadIndex;
            }
            outResult.allSucceeded = false;
            outResult.presented = false;
            return Result<void>::Failure(Error{errCode, StringView(NOVA_RP_MSG("Render.RenderPipeline")), errMsg,
                                               m_lastFailure.passOrdinal});
        }
        preflightReservationId = pf.Value().reservationId;
    }

    auto releasePreflight = [&]() noexcept {
        if (preflightReservationId != 0u && effectivePreflight.IsValid()) {
            effectivePreflight.Release(preflightReservationId);
            preflightReservationId = 0u;
        }
    };

    if (context.submitPrefix != nullptr) {
        const Result<void> submitted = context.submitPrefix(context.prefixContext);
        if (!submitted) {
            tracker.AbortSubmission();
            abortAllSegmentEncoders();
            m_lastExecutedSlots.Clear();
            m_passTimings.Clear();
            ++m_abortedCount;
            releasePreflight();
            return submitted;
        }
    }

    // Phase 3: Submit segments in order. Only after all passes compiled & recorded cleanly do we flush writes & submit.
    rhi::SubmissionToken lastValidToken{};
    u32 confirmedUploadPrefix = 0u;
    u32 succeededUploadsCount = 0u;

    for (size_t s = 0; s < segments.Size(); ++s) {
        // Flush live planned uploads scheduled for segment s before preSubmit / Submit.
        if (context.autoFlushPlannedUploads && !context.plannedUploads.IsEmpty()) {
            for (size_t i = 0; i < context.plannedUploads.Size() && i < m_cachedUploads.Size(); ++i) {
                const FrozenUploadEntry& fu = *m_cachedUploads.TryGet(i);
                if (!fu.live || fu.segmentIndex != static_cast<u32>(s)) {
                    continue;
                }
                const PlannedBufferUpload& up = context.plannedUploads[i];
                const Result<void> wr = context.device->WriteBuffer(up.buffer, up.offset, up.bytes);
                if (wr.IsErr()) {
                    replayPrefixIntoTracker(confirmedUploadPrefix, static_cast<u32>(s));
                    // Conservatively invalidate only the failed upload's target range; leave untouched uploads alone.
                    tracker.InvalidateResourceContents(rhi::ResourceKind::Buffer, up.buffer.value, up.offset,
                                                       static_cast<u64>(up.bytes.Size()));
                    outResult.succeededSegments = static_cast<u32>(s);
                    outResult.failedSegmentIndex = static_cast<u32>(s);
                    outResult.succeededPlannedUploads = succeededUploadsCount;
                    outResult.failedPlannedUploadIndex = static_cast<u32>(i);
                    outResult.lastValidPrefixToken = lastValidToken;
                    outResult.allSucceeded = false;
                    outResult.presented = false;
                    outResult.partialExecutionSuspected = false;
                    m_lastPlanStats.lastSubmittedToken = lastValidToken;
                    m_lastFailure.code = wr.Code();
                    m_lastFailure.passOrdinal = segments[s].firstPassIndex + 1u;
                    m_lastFailure.passName = m_cachedPasses.TryGet(segments[s].firstPassIndex)->pass->Name();
                    m_lastFailure.resourceKind = rhi::ResourceKind::Buffer;
                    m_lastFailure.resourceHandle = up.buffer.value;
                    m_lastFailure.reason = wr.GetError().message;
                    m_lastFailedPassName = m_lastFailure.passName;
                    ++m_abortedCount;
                    releasePreflight();
                    return wr;
                }
                ++succeededUploadsCount;
                if (static_cast<u32>(i + 1u) > confirmedUploadPrefix) {
                    confirmedUploadPrefix = static_cast<u32>(i + 1u);
                }
            }
        }

        if (preSubmit != nullptr) {
            const Result<void> prep = preSubmit(static_cast<u32>(s), preSubmitUserData);
            if (prep.IsErr()) {
                replayPrefixIntoTracker(confirmedUploadPrefix, static_cast<u32>(s));
                outResult.succeededSegments = static_cast<u32>(s);
                outResult.failedSegmentIndex = static_cast<u32>(s);
                outResult.succeededPlannedUploads = succeededUploadsCount;
                outResult.lastValidPrefixToken = lastValidToken;
                outResult.allSucceeded = false;
                outResult.presented = false;
                outResult.partialExecutionSuspected = false;
                m_lastPlanStats.lastSubmittedToken = lastValidToken;
                ++m_abortedCount;
                releasePreflight();
                return prep;
            }
        }

        const Result<rhi::SubmissionToken> submitted = context.device->Submit(*segments[s].outCommandBuffer);
        if (submitted.IsErr()) {
            replayPrefixIntoTracker(confirmedUploadPrefix, static_cast<u32>(s));
            // Conservatively invalidate written targets of the failed segment (matching C07-01 MarkPartialExecutionFailure).
            InvalidateTargetsInTracker(tracker, *segments[s].outCommandBuffer);
            const u32 segFirst = segments[s].firstPassIndex;
            const u32 segEnd = segFirst + segments[s].passCount;
            for (u32 p = segFirst; p < segEnd; ++p) {
                const CompiledPassInfo& pi = *m_cachedPasses.TryGet(p);
                if (pi.culled) {
                    continue;
                }
                for (u32 u = 0; u < pi.usageCount; ++u) {
                    const rhi::ResourceUse& use =
                            m_cachedUses.TryGet(static_cast<size_t>(pi.usageStart) + u)->usage.use;
                    if (use.writes) {
                        tracker.InvalidateResourceContents(use.kind, use.handle, use.offset, use.sizeBytes);
                    }
                }
            }
            m_hasValidCachedPlan = false;
            m_diagnosticEdgesValid = false;
            outResult.succeededSegments = static_cast<u32>(s);
            outResult.failedSegmentIndex = static_cast<u32>(s);
            outResult.succeededPlannedUploads = succeededUploadsCount;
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
            releasePreflight();
            return Result<void>::Failure(submitted.GetError());
        }
        lastValidToken = submitted.Value();
        outResult.succeededSegments = static_cast<u32>(s + 1u);
        outResult.succeededPlannedUploads = succeededUploadsCount;
        outResult.lastValidPrefixToken = lastValidToken;
    }

    // All segments submitted cleanly: commit candidate tracker state, content versions, and publish final token.
    tracker.CommitSubmission();
    CommitContentVersionsForUploads(static_cast<u32>(m_cachedUploads.Size()));
    CommitContentVersionsForPassRange(0u, static_cast<u32>(m_cachedPasses.Size()));
    m_lastPlanStats.lastSubmittedToken = lastValidToken;
    outResult.allSucceeded = true;
    ++m_renderCount;
    releasePreflight();
    return Result<void>::Success();
}

Result<void> RenderPipeline::SeedExternalBufferRange(rhi::IDevice& device, rhi::BufferHandle buffer, rhi::u64 offset,
                                                     rhi::u64 sizeBytes, bool commitImmediately) noexcept {
    if (!m_initialized) {
        return NOVA_RP_ERR(ErrorCode::InvalidState, "render pipeline not initialized", 0);
    }
    if (!buffer.IsValid() || sizeBytes == 0u) {
        return NOVA_RP_ERR(ErrorCode::InvalidArgument, "external buffer seed requires valid handle and nonzero size", 1);
    }
    const Result<rhi::NormalizedBufferDesc> desc = device.GetBufferDesc(buffer);
    if (desc.IsErr()) {
        return Result<void>::Failure(desc.GetError());
    }
    if (!m_tracker.HasResource(rhi::ResourceKind::Buffer, buffer.value)) {
        const Result<void> reg = m_tracker.RegisterBuffer(buffer.value, desc.Value().size);
        if (reg.IsErr()) {
            return reg;
        }
    }
    return m_tracker.MarkExternalBufferWritten(buffer, offset, sizeBytes, commitImmediately);
}

Result<void> RenderPipeline::SeedExternalTextureRegion(rhi::IDevice& device, rhi::TextureHandle texture,
                                                       rhi::u32 mipLevel, rhi::u32 arrayLayer,
                                                       rhi::TextureAspect aspect, rhi::Origin3D origin,
                                                       rhi::Extent3D extent, rhi::ResourceLayout layout,
                                                       bool commitImmediately) noexcept {
    if (!m_initialized) {
        return NOVA_RP_ERR(ErrorCode::InvalidState, "render pipeline not initialized", 0);
    }
    if (!texture.IsValid() || extent.width == 0u || extent.height == 0u || extent.depth == 0u) {
        return NOVA_RP_ERR(ErrorCode::InvalidArgument, "external texture seed requires valid handle and nonzero extent", 1);
    }
    const Result<rhi::NormalizedTextureDesc> desc = device.GetTextureDesc(texture);
    if (desc.IsErr()) {
        return Result<void>::Failure(desc.GetError());
    }
    if (!m_tracker.HasResource(rhi::ResourceKind::Texture, texture.value)) {
        const Result<void> reg = m_tracker.RegisterTexture(texture.value, desc.Value());
        if (reg.IsErr()) {
            return reg;
        }
    }
    return m_tracker.MarkExternalTextureRegionWritten(texture, mipLevel, arrayLayer, aspect, origin, extent, layout,
                                                      commitImmediately);
}

} // namespace nova::render
