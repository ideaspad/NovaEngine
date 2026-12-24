#include "batcher2d.hpp"

#include <cstring>

#include "hash/hash.hpp"

namespace nova::render {

namespace {

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
[[nodiscard]] inline Error MakeBatchError(ErrorCode code, const char*, uint32_t position = 0u) noexcept {
    return Error{code, StringView{}, StringView{}, position};
}
#else
[[nodiscard]] Error MakeBatchError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("Renderer2D.Batcher2D"), StringView(message), position};
}
#endif

[[nodiscard]] Result<void> ValidateBatchBindings(rhi::IDevice& device, const DrawBatch2D& batch,
                                                  const BatchBindings2D& binding, uint32_t position) noexcept {
    const auto pipeline = device.GetRenderPipelineInfo(batch.key.pipeline);
    if (!pipeline) {
        return pipeline.GetError();
    }
    if (batch.groupMode == DrawGroupMode::ExplicitDepthOpaqueFrontToBack &&
        pipeline.Value()->depthFormat == rhi::Format::Undefined) {
        return MakeBatchError(ErrorCode::InvalidArgument, "opaque depth group requires depth pipeline", position);
    }
    const auto layout = pipeline.Value()->layout;
    const auto count = device.GetPipelineLayoutGroupCount(layout);
    if (!count) {
        return count.GetError();
    }
    if (binding.groups.Size() != count.Value()) {
        return MakeBatchError(ErrorCode::InvalidArgument, "missing or extra batch bind groups", position);
    }
    if (count.Value() == 0u) {
        return Result<void>::Success();
    }
    if (binding.textureGroup >= count.Value()) {
        return MakeBatchError(ErrorCode::InvalidArgument, "batch texture group out of range", position);
    }
    for (uint32_t i = 0; i < count.Value(); ++i) {
        const auto expected = device.GetPipelineLayoutGroup(layout, i);
        const auto actual = device.GetBindGroupLayoutHandle(binding.groups[i]);
        if (!expected || !actual) {
            return !expected ? expected.GetError() : actual.GetError();
        }
        if (expected.Value() != actual.Value()) {
            return MakeBatchError(ErrorCode::InvalidArgument, "incompatible batch bind group layout", position);
        }
    }
    const auto entries = device.GetBindGroupEntries(binding.groups[binding.textureGroup]);
    if (!entries) {
        return entries.GetError();
    }
    // The RHI normalizes entries by binding number and retains their resources.
    uint32_t slot = 0;
    bool hasSampler = false;
    for (size_t i = 0; i < entries.Value()->Size(); ++i) {
        const auto& resource = entries.Value()->TryGet(i)->resource;
        if (resource.kind == rhi::BindGroupResource::Kind::TextureView) {
            const auto texture = device.GetTextureViewTexture(rhi::TextureViewHandle(resource.handle));
            if (!texture) {
                return texture.GetError();
            }
            if (slot < batch.textureSlotCount && texture.Value() != batch.textureSlots[slot]) {
                return MakeBatchError(ErrorCode::InvalidArgument, "batch texture slot mismatch", position);
            }
            ++slot;
        } else if (resource.kind == rhi::BindGroupResource::Kind::Sampler) {
            if (resource.handle != batch.key.sampler.value) {
                return MakeBatchError(ErrorCode::InvalidArgument, "batch sampler mismatch", position);
            }
            hasSampler = true;
        }
    }
    if (slot < batch.textureSlotCount || !hasSampler) {
        return MakeBatchError(ErrorCode::InvalidArgument, "batch texture slots or sampler missing", position);
    }
    return Result<void>::Success();
}

[[nodiscard]] size_t NextGrowth(size_t current, size_t needed) noexcept {
    size_t next = current > 0 ? current : 64u;
    while (next < needed) {
        if (next > (static_cast<size_t>(-1) / 2u)) {
            return needed;
        }
        next *= 2u;
    }
    return next;
}

[[nodiscard]] bool SameGroup(const DrawItem2D& a, const DrawItem2D& b) noexcept {
    return a.canvasOrder == b.canvasOrder && a.canvasCreateOrder == b.canvasCreateOrder &&
           a.batchKey.canvasId == b.batchKey.canvasId && a.batchKey.viewportId == b.batchKey.viewportId &&
           a.sortingLayer == b.sortingLayer && a.zIndex == b.zIndex && a.groupOrder == b.groupOrder;
}

// Strict weak ordering for DrawItem2D (BATCH-01).
// Never compares sourceTexture so transparent items never interleave for texture grouping.
[[nodiscard]] bool DrawItemBefore(const DrawItem2D& a, const DrawItem2D& b, bool screenCanvasUI) noexcept {
    if (a.batchKey.viewportId != b.batchKey.viewportId) {
        return a.batchKey.viewportId < b.batchKey.viewportId;
    }
    if (a.canvasOrder != b.canvasOrder) {
        return a.canvasOrder < b.canvasOrder;
    }
    if (a.canvasCreateOrder != b.canvasCreateOrder) {
        return a.canvasCreateOrder < b.canvasCreateOrder;
    }
    if (a.batchKey.canvasId != b.batchKey.canvasId) {
        return a.batchKey.canvasId < b.batchKey.canvasId;
    }
    if (screenCanvasUI) {
        return a.stableOrder < b.stableOrder;
    }
    if (a.sortingLayer != b.sortingLayer) {
        return a.sortingLayer < b.sortingLayer;
    }
    if (a.zIndex != b.zIndex) {
        return a.zIndex < b.zIndex;
    }
    if (a.groupOrder != b.groupOrder) {
        return a.groupOrder < b.groupOrder;
    }
    // Conflicting declarations must still form a strict order until the
    // adjacent-group validation rejects them. Never dispatch on one side alone.
    if (a.groupMode != b.groupMode) {
        return a.groupMode < b.groupMode;
    }
    switch (a.groupMode) {
        case DrawGroupMode::NormalPainterOrder:
            return a.stableOrder < b.stableOrder;
        case DrawGroupMode::TransparentDepthBackToFront:
            if (a.zDepth != b.zDepth) {
                return a.zDepth > b.zDepth; // Far to near
            }
            return a.stableOrder < b.stableOrder;
        case DrawGroupMode::ExplicitDepthOpaqueFrontToBack:
            if (a.zDepth != b.zDepth) {
                return a.zDepth < b.zDepth; // Near to far
            }
            return a.stableOrder < b.stableOrder;
        case DrawGroupMode::LocalYSort:
            if (a.sortY != b.sortY) {
                return a.sortY < b.sortY;
            }
            return a.stableOrder < b.stableOrder;
    }
    return a.stableOrder < b.stableOrder;
}

[[nodiscard]] uint32_t ComputeSlotTableBindingId(const FixedArray<rhi::TextureHandle, kMaxTextureSlotsPerBatch>& slots,
                                                 uint32_t count) noexcept {
    uint64_t words[kMaxTextureSlotsPerBatch + 1u] = {};
    words[0] = count;
    for (uint32_t i = 0; i < count && i < kMaxTextureSlotsPerBatch; ++i) {
        words[i + 1u] = slots[i].value;
    }
    const uint64_t h = Hash64(words, sizeof(uint64_t) * (count + 1u), UINT64_C(0x54534C54));
    const uint32_t id = static_cast<uint32_t>(h ^ (h >> 32u));
    return id != 0u ? id : 1u;
}

[[nodiscard]] bool TryClampScissorToExtent(const ClipState2D& clip, rhi::Extent2D extent, rhi::Rect2D& out) noexcept {
    if (clip.empty || clip.rect.width == 0u || clip.rect.height == 0u || extent.width == 0u || extent.height == 0u) {
        return false;
    }
    const int64_t x0 = clip.rect.x < 0 ? 0 : static_cast<int64_t>(clip.rect.x);
    const int64_t y0 = clip.rect.y < 0 ? 0 : static_cast<int64_t>(clip.rect.y);
    const int64_t rx1 = static_cast<int64_t>(clip.rect.x) + static_cast<int64_t>(clip.rect.width);
    const int64_t ry1 = static_cast<int64_t>(clip.rect.y) + static_cast<int64_t>(clip.rect.height);
    const int64_t x1 = rx1 > static_cast<int64_t>(extent.width) ? static_cast<int64_t>(extent.width) : rx1;
    const int64_t y1 = ry1 > static_cast<int64_t>(extent.height) ? static_cast<int64_t>(extent.height) : ry1;
    if (x1 <= x0 || y1 <= y0) {
        return false;
    }
    out.x = static_cast<int32_t>(x0);
    out.y = static_cast<int32_t>(y0);
    out.width = static_cast<uint32_t>(x1 - x0);
    out.height = static_cast<uint32_t>(y1 - y0);
    return true;
}

} // namespace

Result<void> SelectTextureSlotVariant(uint32_t maxSampledTexturesPerShaderStage, uint32_t reservedMaterialTextures,
                                      Span<const uint32_t> publishedVariants, TextureVariantSelection& out) noexcept {
    out = TextureVariantSelection{};
    static constexpr uint32_t kCanonicalK[4] = {1u, 2u, 4u, 8u};
    const uint32_t available = maxSampledTexturesPerShaderStage > reservedMaterialTextures
                                   ? (maxSampledTexturesPerShaderStage - reservedMaterialTextures)
                                   : 0u;
    out.availableSlots = available;

    for (size_t i = 0; i < 4; ++i) {
        TextureVariantCandidate& cand = out.candidates[i];
        cand.slotCount = kCanonicalK[i];
        cand.published = false;
        for (size_t j = 0; j < publishedVariants.Size(); ++j) {
            if (publishedVariants[j] == cand.slotCount) {
                cand.published = true;
                break;
            }
        }
        if (!cand.published) {
            cand.supported = false;
            cand.failureReason = "variant not published";
        } else if (cand.slotCount > available) {
            cand.supported = false;
            cand.failureReason = "exceeds available sampled texture slots per stage";
        } else {
            cand.supported = true;
            cand.failureReason = "";
            out.selectedK = cand.slotCount;
        }
    }

    if (out.selectedK == 0u) {
        return Result<void>::Failure(MakeBatchError(ErrorCode::UnsupportedPlatform,
                                                    "no published texture slot variant fits device stage limits", 1));
    }
    return Result<void>::Success();
}

Result<void> SelectTextureSlotVariantForDevice(const rhi::IDevice& device, uint32_t reservedMaterialTextures,
                                               Span<const uint32_t> publishedVariants,
                                               TextureVariantSelection& out) noexcept {
    if (device.IsLost()) {
        return Result<void>::Failure(MakeBatchError(ErrorCode::DeviceLost, "device lost during variant selection", 1));
    }
    const rhi::Limits& limits = device.GetLimits();
    return SelectTextureSlotVariant(limits.maxSampledTexturesPerShaderStage, reservedMaterialTextures,
                                    publishedVariants, out);
}

Result<void> ApplyTextureVariantSelection(BatcherConfig& config, const TextureVariantSelection& selection) noexcept {
    if (selection.selectedK == 0u || selection.selectedK > kMaxTextureSlotsPerBatch) {
        return Result<void>::Failure(
            MakeBatchError(ErrorCode::InvalidArgument, "invalid TextureVariantSelection selectedK", 1));
    }
    config.maxTextureSlots = selection.selectedK;
    return Result<void>::Success();
}

Result<void> Batcher2D::Initialize(AllocatorContext allocator, size_t initialItemCapacity, size_t initialVertexCapacity,
                                   size_t initialIndexCapacity) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeBatchError(ErrorCode::InvalidArgument, "invalid allocator for Batcher2D", 1));
    }
    m_allocator = allocator;
    m_sortedIndices = Array<uint32_t>(allocator);
    m_mergeScratch = Array<uint32_t>(allocator);
    m_batches = Array<DrawBatch2D>(allocator);
    m_uploadInstances = Array<Instance2D>(allocator);
    m_uploadInlineParams = Array<uint32_t>(allocator);
    m_mergedVertices = Array<Vertex2D>(allocator);
    m_mergedIndices16 = Array<uint16_t>(allocator);
    m_mergedIndices32 = Array<uint32_t>(allocator);
    m_breakRecords = Array<BatchBreakRecord>(allocator);
    m_chunkOffsets = Array<ChunkBindingOffset>(allocator);
    m_uploads = Array<BatchUpload2D>(allocator);
    m_groups = Array<rhi::BindGroupHandle>(allocator);
    m_inFlight = Array<InFlightRange>(allocator);
    m_encoder = rhi::CommandEncoder();
    m_commandBuffer = rhi::CommandBuffer();

    if ((initialItemCapacity > 0 && (!m_sortedIndices.Reserve(initialItemCapacity) ||
                                     !m_mergeScratch.Reserve(initialItemCapacity) ||
                                     !m_uploadInstances.Reserve(initialItemCapacity))) ||
        !m_uploadInlineParams.Reserve(64u) || !m_batches.Reserve(128u) || !m_breakRecords.Reserve(128u) ||
        !m_chunkOffsets.Reserve(128u) ||
        (initialVertexCapacity > 0 && !m_mergedVertices.Reserve(initialVertexCapacity)) ||
        (initialIndexCapacity > 0 && !m_mergedIndices16.Reserve(initialIndexCapacity)) ||
        !m_mergedIndices32.Reserve(64u)) {
        return Result<void>::Failure(MakeBatchError(ErrorCode::OutOfMemory, "Batcher2D initial reserve failed", 2));
    }
    m_initialized = true;
    Reset();
    return Result<void>::Success();
}

void Batcher2D::Reset() noexcept {
    m_compiled = false;
    m_prepared = false;
    m_sortedIndices.Clear();
    m_mergeScratch.Clear();
    m_batches.Clear();
    m_uploadInstances.Clear();
    m_uploadInlineParams.Clear();
    m_mergedVertices.Clear();
    m_mergedIndices16.Clear();
    m_mergedIndices32.Clear();
    m_breakRecords.Clear();
    m_stats = BatchStats{};
    m_breakStats.Reset();
    m_lastOrderHash = 0u;
    m_uniqueSampledTextureCount = 0u;
}

Result<void> Batcher2D::EnsureSortedCapacity(size_t count) noexcept {
    // A previous attempt can grow only the first array before running out of memory.
    if (count > m_sortedIndices.Capacity() || count > m_mergeScratch.Capacity()) {
        const size_t cap = NextGrowth(m_sortedIndices.Capacity(), count);
        if (!m_sortedIndices.Reserve(cap) || !m_mergeScratch.Reserve(cap)) {
            return Result<void>::Failure(MakeBatchError(ErrorCode::OutOfMemory, "sort index buffer growth failed", 1));
        }
    }
    return Result<void>::Success();
}

Result<void> Batcher2D::EnsureUploadInstanceCapacity(size_t count) noexcept {
    if (count > m_uploadInstances.Capacity()) {
        if (!m_uploadInstances.Reserve(NextGrowth(m_uploadInstances.Capacity(), count))) {
            return Result<void>::Failure(
                MakeBatchError(ErrorCode::OutOfMemory, "upload instance buffer growth failed", 2));
        }
    }
    return Result<void>::Success();
}

Result<void> Batcher2D::EnsureUploadInlineParamCapacity(size_t count) noexcept {
    if (count > m_uploadInlineParams.Capacity()) {
        if (!m_uploadInlineParams.Reserve(NextGrowth(m_uploadInlineParams.Capacity(), count))) {
            return Result<void>::Failure(
                MakeBatchError(ErrorCode::OutOfMemory, "upload inline param buffer growth failed", 2));
        }
    }
    return Result<void>::Success();
}

Result<void> Batcher2D::EnsureMergedMeshCapacity(size_t extraVerts, size_t extraIdx16, size_t extraIdx32) noexcept {
    if (extraVerts > 0 && m_mergedVertices.Size() + extraVerts > m_mergedVertices.Capacity()) {
        if (!m_mergedVertices.Reserve(NextGrowth(m_mergedVertices.Capacity(), m_mergedVertices.Size() + extraVerts))) {
            return Result<void>::Failure(MakeBatchError(ErrorCode::OutOfMemory, "merged vertex growth failed", 3));
        }
    }
    if (extraIdx16 > 0 && m_mergedIndices16.Size() + extraIdx16 > m_mergedIndices16.Capacity()) {
        if (!m_mergedIndices16.Reserve(
                NextGrowth(m_mergedIndices16.Capacity(), m_mergedIndices16.Size() + extraIdx16))) {
            return Result<void>::Failure(MakeBatchError(ErrorCode::OutOfMemory, "merged index16 growth failed", 4));
        }
    }
    if (extraIdx32 > 0 && m_mergedIndices32.Size() + extraIdx32 > m_mergedIndices32.Capacity()) {
        if (!m_mergedIndices32.Reserve(
                NextGrowth(m_mergedIndices32.Capacity(), m_mergedIndices32.Size() + extraIdx32))) {
            return Result<void>::Failure(MakeBatchError(ErrorCode::OutOfMemory, "merged index32 growth failed", 5));
        }
    }
    return Result<void>::Success();
}

Result<void> Batcher2D::EnsureBatchCapacity(size_t extra) noexcept {
    if (m_batches.Size() + extra > m_batches.Capacity()) {
        if (!m_batches.Reserve(NextGrowth(m_batches.Capacity(), m_batches.Size() + extra))) {
            return Result<void>::Failure(MakeBatchError(ErrorCode::OutOfMemory, "batch array growth failed", 6));
        }
    }
    return Result<void>::Success();
}

BatchBreakStats SummarizeBatchBreakStats(const BatchStats& stats) noexcept {
    BatchBreakStats out{};
    out.totalBatches = stats.batchCount;
    out.breaksByPipeline = stats.BreakCount(BatchBreakReason::Pipeline);
    out.breaksByTexture = stats.BreakCount(BatchBreakReason::Texture) +
                          stats.BreakCount(BatchBreakReason::TextureSlotsFull) +
                          stats.BreakCount(BatchBreakReason::Sampler);
    out.breaksByBlend = stats.BreakCount(BatchBreakReason::Blend);
    out.breaksByScissorClip = stats.BreakCount(BatchBreakReason::Clip) +
                              stats.BreakCount(BatchBreakReason::StencilOrMask);
    out.breaksByMaterialParams = stats.BreakCount(BatchBreakReason::Material) +
                                 stats.BreakCount(BatchBreakReason::ParamPage);
    out.breaksByCapacity = stats.BreakCount(BatchBreakReason::IndexCapacity) +
                           stats.BreakCount(BatchBreakReason::UploadChunk);
    out.breaksByOther = stats.BreakCount(BatchBreakReason::CanvasOrViewport) +
                        stats.BreakCount(BatchBreakReason::GroupBoundary) +
                        stats.BreakCount(BatchBreakReason::VertexLayout) +
                        stats.BreakCount(BatchBreakReason::BirthStream) +
                        stats.BreakCount(BatchBreakReason::CompositeSlot) +
                        stats.BreakCount(BatchBreakReason::SegmentBoundary);
    out.mergedDrawCalls =
        stats.submittedItems >= stats.batchCount ? (stats.submittedItems - stats.batchCount) : 0u;
    return out;
}

void Batcher2D::RecordBreak(uint32_t batchIndex, uint32_t sortedItemIndex, BatchBreakReason primary, uint32_t diffMask,
                            uint32_t maxRecords, const DrawItem2D& item) noexcept {
    const size_t reasonIdx = static_cast<size_t>(primary);
    if (reasonIdx < m_stats.breakHistogram.Size()) {
        m_stats.breakHistogram[reasonIdx] += 1u;
    }
    switch (primary) {
        case BatchBreakReason::None:
        case BatchBreakReason::FirstBatch:
        case BatchBreakReason::Count:
            break;
        case BatchBreakReason::Pipeline:
            m_breakStats.breaksByPipeline += 1u;
            break;
        case BatchBreakReason::Texture:
        case BatchBreakReason::TextureSlotsFull:
        case BatchBreakReason::Sampler:
            m_breakStats.breaksByTexture += 1u;
            break;
        case BatchBreakReason::Blend:
            m_breakStats.breaksByBlend += 1u;
            break;
        case BatchBreakReason::Clip:
        case BatchBreakReason::StencilOrMask:
            m_breakStats.breaksByScissorClip += 1u;
            break;
        case BatchBreakReason::Material:
        case BatchBreakReason::ParamPage:
            m_breakStats.breaksByMaterialParams += 1u;
            break;
        case BatchBreakReason::IndexCapacity:
        case BatchBreakReason::UploadChunk:
            m_breakStats.breaksByCapacity += 1u;
            break;
        case BatchBreakReason::CanvasOrViewport:
        case BatchBreakReason::GroupBoundary:
        case BatchBreakReason::VertexLayout:
        case BatchBreakReason::BirthStream:
        case BatchBreakReason::CompositeSlot:
        case BatchBreakReason::SegmentBoundary:
            m_breakStats.breaksByOther += 1u;
            break;
    }
    if (m_breakRecords.Size() < maxRecords) {
        if (m_breakRecords.Size() == m_breakRecords.Capacity()) {
            const size_t nextCap = NextGrowth(m_breakRecords.Capacity(), m_breakRecords.Size() + 1u);
            const size_t capped = nextCap > maxRecords ? maxRecords : nextCap;
            (void)m_breakRecords.Reserve(capped);
        }
        BatchBreakRecord rec;
        rec.batchIndex = batchIndex;
        rec.sortedItemIndex = sortedItemIndex;
        rec.primaryReason = primary;
        rec.stateDiffMask = diffMask;
        rec.sortingGroupId = item.batchKey.sortingGroupId;
        rec.materialBindingId = item.batchKey.materialBindingId;
        rec.paramPageId = item.batchKey.paramPageId;
        rec.clipStateId = item.batchKey.clipStateId;
        rec.maskStateId = item.batchKey.maskStateId;
        (void)m_breakRecords.TryPushBack(rec);
    }
}

Result<void> Batcher2D::Compile(const Graphics2D& graphics, const BatcherConfig& config, ClockSource clock) noexcept {
    return CompileCore(graphics, nullptr, config, clock);
}

Result<void> Batcher2D::CompileOrdered(const Graphics2D& graphics, const OrderedDrawPlanView2D& plan,
                                       const BatcherConfig& config, ClockSource clock) noexcept {
    return CompileCore(graphics, &plan, config, clock);
}

Result<void> Batcher2D::CompileCore(const Graphics2D& graphics, const OrderedDrawPlanView2D* orderedPlan,
                                    const BatcherConfig& config, ClockSource clock) noexcept {
    m_compiled = false;
    m_prepared = false;
    const uint64_t sortStartNs = clock.NowNs();
    if (!m_initialized) {
        return Result<void>::Failure(MakeBatchError(ErrorCode::InvalidState, "Batcher2D not initialized", 1));
    }
    if (config.maxTextureSlots == 0u || config.maxTextureSlots > kMaxTextureSlotsPerBatch) {
        return Result<void>::Failure(MakeBatchError(ErrorCode::InvalidArgument, "maxTextureSlots must be in 1..8", 2));
    }
    if (config.uploadChunkBytes < sizeof(Instance2D)) {
        return Result<void>::Failure(
            MakeBatchError(ErrorCode::InvalidArgument, "uploadChunkBytes smaller than one Instance2D", 3));
    }

    Reset();
    const Span<const DrawItem2D> items = graphics.Items();
    if (orderedPlan != nullptr) {
        const Result<void> validPlan = ValidateOrderedDrawPlan2D(*orderedPlan, items.Size());
        if (validPlan.IsErr()) {
            return validPlan;
        }
    }
    const size_t itemCount = orderedPlan != nullptr ? orderedPlan->entries.Size() : items.Size();
    m_stats.submittedItems = static_cast<uint32_t>(itemCount);
    m_stats.extractTimeNs = config.extractTimeNs;
    m_stats.gpuTimeNs = OptionalMetric<uint64_t>::Unavailable();
    m_stats.vramBytes = OptionalMetric<uint64_t>::Unavailable();

    if (itemCount == 0u) {
        if (clock.IsAvailable()) {
            m_stats.sortTimeNs = OptionalMetric<uint64_t>::Available(0u);
            m_stats.batchTimeNs = OptionalMetric<uint64_t>::Available(0u);
            m_stats.fillTimeNs = OptionalMetric<uint64_t>::Available(0u);
        }
        m_compiled = true;
        return Result<void>::Success();
    }

    // Validate depth-group invariants and material param-page bounds preflight BEFORE sorting or filling.
    const bool effectiveUiMode =
        orderedPlan != nullptr ? orderedPlan->domain.screenCanvasUI : config.screenCanvasUI;
    const bool effectiveDepthAtt =
        orderedPlan != nullptr ? (config.hasDepthAttachment || orderedPlan->domain.hasDepthAttachment)
                               : config.hasDepthAttachment;
    for (size_t idx = 0u; idx < itemCount; ++idx) {
        const uint32_t srcIdx = orderedPlan != nullptr ? orderedPlan->entries[idx].itemIndex : static_cast<uint32_t>(idx);
        const DrawItem2D& item = items[srcIdx];
        if (item.usesParamPage) {
            if (config.paramPages == nullptr) {
                return MakeBatchError(ErrorCode::InvalidState,
                                      "item uses material param page but BatcherConfig::paramPages is null",
                                      static_cast<uint32_t>(idx));
            }
            const uint32_t expectedEpoch =
                config.expectedDeviceEpoch != 0u ? config.expectedDeviceEpoch : item.paramPageEpoch;
            const Result<void> readValid = config.paramPages->ValidateRead(
                item.batchKey.paramPageId, item.batchKey.paramPageGeneration, expectedEpoch, item.paramRowIndex, 1u);
            if (readValid.IsErr()) {
                // Zero upload bytes, zero batches published on OOB param page preflight failure (V02).
                Reset();
                return readValid.GetError();
            }
        }
        if (effectiveUiMode) {
            continue;
        }
        if (item.groupMode > DrawGroupMode::LocalYSort ||
            (item.groupMode == DrawGroupMode::LocalYSort && !IsFiniteFloat2D(item.sortY))) {
            return MakeBatchError(ErrorCode::InvalidArgument, "invalid draw group mode or Y", static_cast<uint32_t>(idx));
        }
        if (item.groupMode == DrawGroupMode::TransparentDepthBackToFront) {
            if (!IsFiniteFloat2D(item.zDepth) || item.zDepth < 0.0f || item.zDepth > 1.0f) {
                return Result<void>::Failure(MakeBatchError(
                    ErrorCode::InvalidArgument, "transparent depth group requires finite zDepth in [0, 1]",
                    static_cast<uint32_t>(idx)));
            }
        } else if (item.groupMode == DrawGroupMode::ExplicitDepthOpaqueFrontToBack) {
            const bool translucentInstance = item.batchKey.vertexLayout == Draw2DKind::InstancedQuad48B &&
                item.payloadIndex < graphics.Instances().Size() &&
                (graphics.Instances()[item.payloadIndex].colorRGBA >> 24u) != 255u;
            if (!effectiveDepthAtt || !item.isOpaque || translucentInstance ||
                item.batchKey.blendMode != static_cast<uint8_t>(BlendMode2D::Opaque) ||
                !IsFiniteFloat2D(item.zDepth) || item.zDepth < 0.0f || item.zDepth > 1.0f) {
                return Result<void>::Failure(MakeBatchError(
                    ErrorCode::InvalidArgument,
                    "explicit depth requires depth attachment, opaque input and blend, and finite zDepth in [0,1]",
                    static_cast<uint32_t>(idx)));
            }
        }
    }

    // ---- Stage 1: Consume pre-ordered plan OR run index-only bottom-up iterative stable merge sort ----
    const Result<void> capSort = EnsureSortedCapacity(itemCount);
    if (capSort.IsErr()) {
        return capSort;
    }

    uint64_t sortCopyBytes = static_cast<uint64_t>(itemCount) * 2u * sizeof(uint32_t);
    if (orderedPlan != nullptr) {
        for (size_t i = 0u; i < itemCount; ++i) {
            if (!m_sortedIndices.TryPushBack(orderedPlan->entries[i].itemIndex) ||
                !m_mergeScratch.TryPushBack(0u)) {
                return Result<void>::Failure(MakeBatchError(ErrorCode::OutOfCapacity, "incomplete ordered workspace"));
            }
        }
        m_lastOrderHash = orderedPlan->orderHash;
    } else {
        for (size_t i = 0; i < itemCount; ++i) {
            if (!m_sortedIndices.TryPushBack(static_cast<uint32_t>(i)) ||
                !m_mergeScratch.TryPushBack(static_cast<uint32_t>(i))) {
                return Result<void>::Failure(MakeBatchError(ErrorCode::OutOfCapacity, "incomplete sort workspace"));
            }
        }

        uint32_t* src = m_sortedIndices.Data();
        uint32_t* dst = m_mergeScratch.Data();
        bool swapped = false;
        for (size_t width = 1u; width < itemCount; width *= 2u) {
            for (size_t left = 0u; left < itemCount; left += 2u * width) {
                const size_t mid = (left + width < itemCount) ? (left + width) : itemCount;
                const size_t right = (left + 2u * width < itemCount) ? (left + 2u * width) : itemCount;
                size_t i = left;
                size_t j = mid;
                size_t k = left;
                while (i < mid && j < right) {
                    // Stable merge: take left when !(right < left).
                    if (DrawItemBefore(items[src[j]], items[src[i]], config.screenCanvasUI)) {
                        dst[k++] = src[j++];
                    } else {
                        dst[k++] = src[i++];
                    }
                }
                while (i < mid) {
                    dst[k++] = src[i++];
                }
                while (j < right) {
                    dst[k++] = src[j++];
                }
            }
            uint32_t* tmp = src;
            src = dst;
            dst = tmp;
            swapped = !swapped;
            sortCopyBytes += static_cast<uint64_t>(itemCount) * sizeof(uint32_t);
        }
        if (swapped) {
            std::memcpy(m_sortedIndices.Data(), m_mergeScratch.Data(), itemCount * sizeof(uint32_t));
            sortCopyBytes += static_cast<uint64_t>(itemCount) * sizeof(uint32_t);
        }

        // Verify no group mixes conflicting group modes (prevents non-transitive sorting contracts).
        for (size_t i = 1u; i < itemCount; ++i) {
            const DrawItem2D& prev = items[m_sortedIndices.Data()[i - 1u]];
            const DrawItem2D& cur = items[m_sortedIndices.Data()[i]];
            if (!config.screenCanvasUI && SameGroup(prev, cur) && prev.groupMode != cur.groupMode) {
                return Result<void>::Failure(MakeBatchError(ErrorCode::InvalidArgument,
                                                            "conflicting DrawGroupMode inside the same draw group",
                                                            static_cast<uint32_t>(i)));
            }
        }

        // Compute deterministic order hash over sorted stableOrders + entity IDs + kinds.
        uint64_t orderHash = UINT64_C(0x4F524452);
        for (size_t i = 0; i < itemCount; ++i) {
            const DrawItem2D& it = items[m_sortedIndices.Data()[i]];
            const uint64_t words[4] = {
                static_cast<uint64_t>(static_cast<uint32_t>(it.canvasOrder)) |
                    (static_cast<uint64_t>(static_cast<uint16_t>(it.sortingLayer)) << 32u) |
                    (static_cast<uint64_t>(static_cast<uint16_t>(it.zIndex)) << 48u),
                it.stableOrder,
                it.entityStableId,
                static_cast<uint64_t>(it.batchKey.vertexLayout) | (static_cast<uint64_t>(it.batchKey.clipStateId) << 8u),
            };
            orderHash = Hash64(words, sizeof(words), orderHash);
        }
        m_lastOrderHash = orderHash;
    }

    if (clock.IsAvailable()) {
        const uint64_t sortEndNs = clock.NowNs();
        m_stats.sortTimeNs = OptionalMetric<uint64_t>::Available(sortEndNs >= sortStartNs ? sortEndNs - sortStartNs : 0u);
    }

    // ---- Stage 2: Adjacent batching, multi-texture slots, mesh relocation, dual-stream & chunk planning ----
    const uint64_t batchStartNs = clock.IsAvailable() ? clock.NowNs() : 0u;
    const Span<const Instance2D> srcInstances = graphics.Instances();
    const Span<const RecordedMeshPayload> srcMeshes = graphics.MeshPayloads();
    const Span<const Vertex2D> srcVerts = graphics.MeshVertices();
    const Span<const uint16_t> srcIdx16 = graphics.MeshIndices16();
    const Span<const uint32_t> srcIdx32 = graphics.MeshIndices32();
    const Span<const RecordedAnalyticPayload> srcAnalytic = graphics.AnalyticPayloads();

    const Result<void> capInst = EnsureUploadInstanceCapacity(srcInstances.Size());
    if (capInst.IsErr()) {
        return capInst;
    }

    size_t plannedInlineParams = 0u;
    for (size_t sIdx = 0u; sIdx < itemCount; ++sIdx) {
        const DrawItem2D& it = items[m_sortedIndices.Data()[sIdx]];
        if (it.batchKey.vertexLayout == Draw2DKind::InstancedQuad48B && it.batchKey.usesInlineParamStream) {
            ++plannedInlineParams;
        }
    }
    const Result<void> capInline = EnsureUploadInlineParamCapacity(plannedInlineParams);
    if (capInline.IsErr()) {
        return capInline;
    }

    uint32_t* const fillPlan = m_mergeScratch.Data();
    uint32_t plannedVertices = 0u;
    uint32_t plannedIndices16 = 0u;
    uint32_t plannedIndices32 = 0u;
    uint32_t plannedInlineCursor = 0u;
    uint64_t batchCopyBytes = sortCopyBytes + static_cast<uint64_t>(itemCount) * sizeof(uint32_t);
    uint32_t currentChunkIndex = 0u;
    uint32_t currentChunkBytes = 0u;

    auto sealCurrentBatch = [&]() {
        if (m_batches.IsEmpty()) {
            return;
        }
        DrawBatch2D& b = *m_batches.TryGet(m_batches.Size() - 1u);
        if (b.kind == Draw2DKind::InstancedQuad48B) {
            b.textureBindingId = ComputeSlotTableBindingId(b.textureSlots, b.textureSlotCount);
            b.key.textureBindingId = b.textureBindingId;
            b.inlineParamByteSize = b.usesInlineParamStream ? (b.elementCount * static_cast<uint32_t>(sizeof(uint32_t))) : 0u;
            b.uploadByteSize = b.elementCount * static_cast<uint32_t>(sizeof(Instance2D)) + b.inlineParamByteSize;
        } else if (b.kind == Draw2DKind::IndexedMesh20B && !b.usesExternalGpuBuffers) {
            const uint32_t idxElemSize = (b.indexFormat == rhi::IndexFormat::Uint16) ? 2u : 4u;
            b.uploadByteSize = b.vertexCount * static_cast<uint32_t>(sizeof(Vertex2D)) + b.elementCount * idxElemSize;
        } else if (b.kind == Draw2DKind::AnalyticIndexedInstanced64B) {
            b.uploadByteSize = 0u; // Geometry & 64B birth page live in GPU buffers uploaded separately.
        }
    };

    // Track current segment in orderedPlan (if provided) for physical pass boundary markers.
    size_t segCursor = 0u;

    for (size_t sIdx = 0; sIdx < itemCount; ++sIdx) {
        const DrawItem2D& item = items[m_sortedIndices.Data()[sIdx]];
        const Draw2DKind kind = item.batchKey.vertexLayout;
        const bool isInstance = (kind == Draw2DKind::InstancedQuad48B);
        const bool isMesh = (kind == Draw2DKind::IndexedMesh20B);
        const bool isAnalytic = (kind == Draw2DKind::AnalyticIndexedInstanced64B);

        if (isInstance && item.payloadIndex >= srcInstances.Size()) {
            return Result<void>::Failure(MakeBatchError(ErrorCode::InvalidArgument, "instance payloadIndex out of bounds",
                                                        static_cast<uint32_t>(sIdx)));
        }
        if (isMesh && item.payloadIndex >= srcMeshes.Size()) {
            return Result<void>::Failure(MakeBatchError(ErrorCode::InvalidArgument, "mesh payloadIndex out of bounds",
                                                        static_cast<uint32_t>(sIdx)));
        }
        if (isAnalytic && item.payloadIndex >= srcAnalytic.Size()) {
            return Result<void>::Failure(MakeBatchError(ErrorCode::InvalidArgument, "analytic payloadIndex out of bounds",
                                                        static_cast<uint32_t>(sIdx)));
        }

        bool segmentForcesPassBoundary = false;
        if (orderedPlan != nullptr && segCursor < orderedPlan->segments.Size()) {
            const OrderedSegment2D& seg = orderedPlan->segments[segCursor];
            if (sIdx >= seg.firstEntry + seg.entryCount) {
                ++segCursor;
            }
            if (segCursor < orderedPlan->segments.Size()) {
                const OrderedSegment2D& activeSeg = orderedPlan->segments[segCursor];
                if (sIdx == activeSeg.firstEntry && activeSeg.physicalPassBoundaryBefore) {
                    segmentForcesPassBoundary = true;
                }
            }
        }

        uint32_t incomingBytes = 0u;
        uint32_t maxVertices = config.maxMeshVerticesPerBatch;
        if (isInstance) {
            incomingBytes = static_cast<uint32_t>(sizeof(Instance2D)) +
                            (item.batchKey.usesInlineParamStream ? static_cast<uint32_t>(sizeof(uint32_t)) : 0u);
        } else if (isMesh) {
            const RecordedMeshPayload& mesh = srcMeshes[item.payloadIndex];
            if (!mesh.usesExternalGpuBuffers) {
                const bool narrow = mesh.indexFormat == rhi::IndexFormat::Uint16;
                if (narrow && maxVertices > 65535u) {
                    maxVertices = 65535u;
                }
                const uint64_t bytes = static_cast<uint64_t>(mesh.vertexCount) * sizeof(Vertex2D) +
                                       static_cast<uint64_t>(mesh.indexCount) * (narrow ? 2u : 4u);
                if (bytes > config.uploadChunkBytes || mesh.vertexCount > maxVertices ||
                    mesh.indexCount > config.maxMeshIndicesPerBatch) {
                    return MakeBatchError(ErrorCode::OutOfCapacity, "single mesh exceeds batch or chunk capacity",
                                          static_cast<uint32_t>(sIdx));
                }
                incomingBytes = static_cast<uint32_t>(bytes);
            }
        }

        BatchBreakReason primaryReason = BatchBreakReason::None;
        uint32_t diffMask = 0u;
        uint32_t matchedTexSlot = 0u;
        bool needNewBatch = false;
        const bool advanceChunk = incomingBytes > config.uploadChunkBytes - currentChunkBytes;

        if (m_batches.IsEmpty()) {
            needNewBatch = true;
            primaryReason = BatchBreakReason::FirstBatch;
            diffMask = BatchBreakBit(BatchBreakReason::FirstBatch);
        } else {
            DrawBatch2D& cur = *m_batches.TryGet(m_batches.Size() - 1u);
            auto flagDiff = [&](BatchBreakReason reason) {
                diffMask |= BatchBreakBit(reason);
                if (primaryReason == BatchBreakReason::None) {
                    primaryReason = reason;
                }
            };
            if (segmentForcesPassBoundary) {
                flagDiff(BatchBreakReason::SegmentBoundary);
            }
            if (cur.key.canvasId != item.batchKey.canvasId || cur.key.viewportId != item.batchKey.viewportId ||
                cur.canvasOrder != item.canvasOrder || cur.canvasCreateOrder != item.canvasCreateOrder) {
                flagDiff(BatchBreakReason::CanvasOrViewport);
            }
            if (cur.key.compositeSlotId != item.batchKey.compositeSlotId) {
                flagDiff(BatchBreakReason::CompositeSlot);
            }
            if ((!effectiveUiMode && (cur.sortingLayer != item.sortingLayer || cur.zIndex != item.zIndex)) ||
                cur.groupOrder != item.groupOrder || cur.key.sortingGroupId != item.batchKey.sortingGroupId) {
                flagDiff(BatchBreakReason::GroupBoundary);
            }
            if (cur.key.pipeline != item.batchKey.pipeline) {
                flagDiff(BatchBreakReason::Pipeline);
            }
            if (cur.key.materialBindingId != item.batchKey.materialBindingId) {
                flagDiff(BatchBreakReason::Material);
            }
            if (cur.key.paramPageId != item.batchKey.paramPageId ||
                cur.key.paramPageGeneration != item.batchKey.paramPageGeneration) {
                flagDiff(BatchBreakReason::ParamPage);
            }
            if (cur.key.sampler != item.batchKey.sampler) {
                flagDiff(BatchBreakReason::Sampler);
            }
            if (cur.key.blendMode != item.batchKey.blendMode) {
                flagDiff(BatchBreakReason::Blend);
            }
            if (cur.key.clipStateId != item.batchKey.clipStateId) {
                flagDiff(BatchBreakReason::Clip);
            }
            if (cur.key.maskStateId != item.batchKey.maskStateId) {
                flagDiff(BatchBreakReason::StencilOrMask);
            }
            if (cur.kind != item.batchKey.vertexLayout ||
                cur.usesInlineParamStream != item.batchKey.usesInlineParamStream) {
                flagDiff(BatchBreakReason::VertexLayout);
            }

            if (primaryReason != BatchBreakReason::None) {
                needNewBatch = true;
            } else if (isInstance) {
                if (!advanceChunk) {
                    bool foundTex = false;
                    for (uint32_t t = 0; t < cur.textureSlotCount; ++t) {
                        if (cur.textureSlots[t] == item.sourceTexture) {
                            matchedTexSlot = t;
                            foundTex = true;
                            break;
                        }
                    }
                    if (!foundTex) {
                        if (cur.textureSlotCount < config.maxTextureSlots) {
                            matchedTexSlot = cur.textureSlotCount;
                            cur.textureSlots[cur.textureSlotCount++] = item.sourceTexture;
                        } else {
                            flagDiff(BatchBreakReason::TextureSlotsFull);
                            needNewBatch = true;
                        }
                    }
                }
            } else if (isMesh) {
                const RecordedMeshPayload& mesh = srcMeshes[item.payloadIndex];
                if (cur.usesExternalGpuBuffers || mesh.usesExternalGpuBuffers) {
                    flagDiff(BatchBreakReason::VertexLayout);
                    needNewBatch = true;
                } else if (cur.textureSlots[0] != item.sourceTexture) {
                    flagDiff(BatchBreakReason::Texture);
                    needNewBatch = true;
                } else if (cur.indexFormat != mesh.indexFormat) {
                    flagDiff(BatchBreakReason::VertexLayout);
                    needNewBatch = true;
                } else if (cur.vertexCount > maxVertices - mesh.vertexCount ||
                           cur.elementCount > config.maxMeshIndicesPerBatch - mesh.indexCount) {
                    flagDiff(BatchBreakReason::IndexCapacity);
                    needNewBatch = true;
                }
            } else {
                // AnalyticIndexedInstanced64B: coalesce ONLY when geometry & texture match AND birth slots are contiguous!
                const RecordedAnalyticPayload& ap = srcAnalytic[item.payloadIndex];
                const uint64_t expectedNextOffset =
                    cur.analyticBirthByteOffset +
                    static_cast<uint64_t>(cur.analyticInstanceCount) * sizeof(AnalyticBirthInstance64B);
                const bool sameGeomAndContiguousBirth =
                    cur.textureSlots[0] == item.sourceTexture &&
                    cur.analyticGeomVertexBuffer == ap.geometryVertexBuffer &&
                    cur.analyticGeomVertexByteOffset == ap.geometryVertexByteOffset &&
                    cur.analyticGeomIndexBuffer == ap.geometryIndexBuffer &&
                    cur.analyticGeomIndexByteOffset == ap.geometryIndexByteOffset &&
                    cur.indexFormat == ap.indexFormat && cur.elementCount == ap.indexCount &&
                    cur.analyticFirstIndex == ap.firstIndex && cur.analyticBirthBuffer == ap.birthBuffer &&
                    ap.birthByteOffset == expectedNextOffset &&
                    ap.instanceCount <= UINT32_MAX - cur.analyticInstanceCount;
                if (!sameGeomAndContiguousBirth) {
                    flagDiff(BatchBreakReason::BirthStream);
                    needNewBatch = true;
                }
            }
            if (advanceChunk) {
                flagDiff(BatchBreakReason::UploadChunk);
                needNewBatch = true;
            }
        }

        if (needNewBatch) {
            sealCurrentBatch();
            if (advanceChunk) {
                ++currentChunkIndex;
                currentChunkBytes = 0u;
            }
            const Result<void> capBatch = EnsureBatchCapacity(1u);
            if (capBatch.IsErr()) {
                return capBatch;
            }
            DrawBatch2D nb;
            nb.key = item.batchKey;
            nb.groupMode = effectiveUiMode ? DrawGroupMode::NormalPainterOrder : item.groupMode;
            nb.canvasOrder = item.canvasOrder;
            nb.canvasCreateOrder = item.canvasCreateOrder;
            nb.sortingLayer = item.sortingLayer;
            nb.zIndex = item.zIndex;
            nb.groupOrder = item.groupOrder;
            nb.kind = item.batchKey.vertexLayout;
            nb.textureSlots[0] = item.sourceTexture;
            nb.textureSlotCount = 1u;
            nb.chunkIndex = currentChunkIndex;
            nb.breakReason = primaryReason;
            nb.stateDiffMask = diffMask;
            nb.usesInlineParamStream = item.batchKey.usesInlineParamStream;
            nb.firstInlineParam = plannedInlineCursor;
            nb.paramPageId = item.batchKey.paramPageId;
            nb.paramPageGeneration = item.batchKey.paramPageGeneration;
            nb.usesParamPage = item.usesParamPage;
            nb.minParamRow = item.paramRowIndex;
            nb.maxParamRow = item.paramRowIndex;
            nb.sortingGroupId = item.batchKey.sortingGroupId;
            nb.compositeSlotId = item.batchKey.compositeSlotId;
            nb.maskStateId = item.batchKey.maskStateId;
            nb.physicalPassBoundaryBefore = segmentForcesPassBoundary;
            if (segmentForcesPassBoundary) {
                m_stats.physicalPassBoundaryCount += 1u;
            }

            if (isInstance) {
                nb.firstElement = m_stats.instanceCount;
                nb.elementCount = 0u;
                matchedTexSlot = 0u;
                m_stats.instancedBatchCount += 1u;
            } else if (isMesh) {
                const RecordedMeshPayload& mesh = srcMeshes[item.payloadIndex];
                nb.indexFormat = mesh.indexFormat;
                nb.usesExternalGpuBuffers = mesh.usesExternalGpuBuffers;
                if (mesh.usesExternalGpuBuffers) {
                    nb.externalVertexBuffer = mesh.externalVertexBuffer;
                    nb.externalIndexBuffer = mesh.externalIndexBuffer;
                    nb.externalIndexOffset = mesh.externalIndexOffset;
                    nb.firstVertex = 0u;
                    nb.vertexCount = mesh.vertexCount;
                    nb.firstElement = mesh.externalIndexOffset;
                    nb.elementCount = mesh.indexCount;
                } else {
                    nb.firstVertex = plannedVertices;
                    nb.vertexCount = 0u;
                    nb.firstElement = mesh.indexFormat == rhi::IndexFormat::Uint16 ? plannedIndices16 : plannedIndices32;
                    nb.elementCount = 0u;
                }
                m_stats.meshBatchCount += 1u;
            } else {
                const RecordedAnalyticPayload& ap = srcAnalytic[item.payloadIndex];
                nb.indexFormat = ap.indexFormat;
                nb.usesExternalGpuBuffers = true;
                nb.vertexCount = ap.geometryVertexCount;
                nb.elementCount = ap.indexCount;
                nb.analyticGeomVertexBuffer = ap.geometryVertexBuffer;
                nb.analyticGeomVertexByteOffset = ap.geometryVertexByteOffset;
                nb.analyticGeomIndexBuffer = ap.geometryIndexBuffer;
                nb.analyticGeomIndexByteOffset = ap.geometryIndexByteOffset;
                nb.analyticBirthBuffer = ap.birthBuffer;
                nb.analyticBirthByteOffset = ap.birthByteOffset;
                nb.analyticInstanceCount = 0u;
                nb.analyticFirstIndex = ap.firstIndex;
                m_stats.analyticBatchCount += 1u;
            }

            const uint32_t newBatchIndex = static_cast<uint32_t>(m_batches.Size());
            (void)m_batches.TryPushBack(nb);
            RecordBreak(newBatchIndex, static_cast<uint32_t>(sIdx), primaryReason, diffMask,
                        config.maxDiagnosticBreakRecords, item);
        } else {
            m_breakStats.mergedDrawCalls += 1u;
        }

        DrawBatch2D& active = *m_batches.TryGet(m_batches.Size() - 1u);
        if (item.usesParamPage) {
            if (item.paramRowIndex < active.minParamRow) active.minParamRow = item.paramRowIndex;
            if (item.paramRowIndex > active.maxParamRow) active.maxParamRow = item.paramRowIndex;
        }
        fillPlan[sIdx] = isInstance ? matchedTexSlot : active.vertexCount;
        currentChunkBytes += incomingBytes;
        if (isInstance) {
            active.elementCount += 1u;
            m_stats.instanceCount += 1u;
            if (item.batchKey.usesInlineParamStream) {
                ++plannedInlineCursor;
            }
        } else if (isMesh) {
            const RecordedMeshPayload& mesh = srcMeshes[item.payloadIndex];
            if (!mesh.usesExternalGpuBuffers) {
                uint32_t& indices = mesh.indexFormat == rhi::IndexFormat::Uint16 ? plannedIndices16 : plannedIndices32;
                if (mesh.vertexCount > UINT32_MAX - plannedVertices || mesh.indexCount > UINT32_MAX - indices) {
                    return Result<void>::Failure(MakeBatchError(ErrorCode::OutOfCapacity, "mesh offsets exceed 32 bits"));
                }
                plannedVertices += mesh.vertexCount;
                indices += mesh.indexCount;
                active.vertexCount += mesh.vertexCount;
                active.elementCount += mesh.indexCount;
            }
            m_stats.vertexCount += mesh.vertexCount;
            m_stats.indexCount += mesh.indexCount;
        } else {
            const RecordedAnalyticPayload& ap = srcAnalytic[item.payloadIndex];
            active.analyticInstanceCount += ap.instanceCount;
            m_stats.analyticInstanceCount += ap.instanceCount;
        }
    }
    sealCurrentBatch();
    const auto capMesh = EnsureMergedMeshCapacity(plannedVertices, plannedIndices16, plannedIndices32);
    if (!capMesh) {
        return capMesh;
    }

    // ---- Stage 3: Fill the reserved upload arrays once in final painter order. ----
    const uint64_t fillStartNs = clock.NowNs();
    for (size_t sIdx = 0; sIdx < itemCount; ++sIdx) {
        const DrawItem2D& item = items[m_sortedIndices.Data()[sIdx]];
        if (item.batchKey.vertexLayout == Draw2DKind::InstancedQuad48B) {
            // Write texSlot ONLY into the upload copy (never mutates source cached Instance2D).
            Instance2D copy = srcInstances[item.payloadIndex];
            copy.packedFlags = WithInstanceTexSlot(copy.packedFlags, fillPlan[sIdx]);
            (void)m_uploadInstances.TryPushBack(copy);
            batchCopyBytes += sizeof(Instance2D);
            if (item.batchKey.usesInlineParamStream) {
                (void)m_uploadInlineParams.TryPushBack(item.inlineParamWord);
                batchCopyBytes += sizeof(uint32_t);
            }
        } else if (item.batchKey.vertexLayout == Draw2DKind::IndexedMesh20B) {
            const RecordedMeshPayload& mesh = srcMeshes[item.payloadIndex];
            if (!mesh.usesExternalGpuBuffers) {
                const bool isU16 = (mesh.indexFormat == rhi::IndexFormat::Uint16);
                const uint32_t baseVertex = fillPlan[sIdx];
                for (uint32_t v = 0; v < mesh.vertexCount; ++v) {
                    (void)m_mergedVertices.TryPushBack(srcVerts[mesh.firstVertex + v]);
                }
                if (isU16) {
                    for (uint32_t idx = 0; idx < mesh.indexCount; ++idx) {
                        const uint32_t relocated = baseVertex + static_cast<uint32_t>(srcIdx16[mesh.firstIndex + idx]);
                        (void)m_mergedIndices16.TryPushBack(static_cast<uint16_t>(relocated));
                    }
                    batchCopyBytes += static_cast<uint64_t>(mesh.vertexCount) * sizeof(Vertex2D) +
                                      static_cast<uint64_t>(mesh.indexCount) * 2u;
                } else {
                    for (uint32_t idx = 0; idx < mesh.indexCount; ++idx) {
                        const uint32_t relocated = baseVertex + srcIdx32[mesh.firstIndex + idx];
                        (void)m_mergedIndices32.TryPushBack(relocated);
                    }
                    batchCopyBytes += static_cast<uint64_t>(mesh.vertexCount) * sizeof(Vertex2D) +
                                      static_cast<uint64_t>(mesh.indexCount) * 4u;
                }
            }
        }
    }

    m_stats.batchCount = static_cast<uint32_t>(m_batches.Size());
    m_stats.drawCalls = m_stats.batchCount;
    m_breakStats.totalBatches = m_stats.batchCount;
    m_stats.uploadChunkCount = m_batches.IsEmpty() ? 0u : (currentChunkIndex + 1u);
    m_stats.inlineParamUploadBytes = static_cast<uint64_t>(m_uploadInlineParams.Size()) * sizeof(uint32_t);
    uint64_t totalUploadBytes = 0u;
    for (size_t i = 0; i < m_batches.Size(); ++i) {
        totalUploadBytes += m_batches.TryGet(i)->uploadByteSize;
    }
    if (config.paramPages != nullptr) {
        const uint64_t paramPageBytes = config.paramPages->ComputeDirtyUploadBytes();
        m_stats.paramPageUploadBytes = paramPageBytes;
        totalUploadBytes += paramPageBytes;
    }
    m_stats.uploadBytes = totalUploadBytes;
    m_stats.cpuCopyBytes = batchCopyBytes;

    if (clock.IsAvailable()) {
        const uint64_t fillEndNs = clock.NowNs();
        m_stats.batchTimeNs =
            OptionalMetric<uint64_t>::Available(fillStartNs >= batchStartNs ? fillStartNs - batchStartNs : 0u);
        m_stats.fillTimeNs =
            OptionalMetric<uint64_t>::Available(fillEndNs >= fillStartNs ? fillEndNs - fillStartNs : 0u);
    }
    m_compiled = true;
    return Result<void>::Success();
}

Result<void> Batcher2D::Prepare(const Graphics2D& graphics, const BatchSubmitConfig& config) noexcept {
    const auto planned = Plan(graphics, config, false);
    m_prepared = planned.IsOk();
    return planned;
}

Result<uint32_t> Batcher2D::CollectUniqueSampledTextures(const rhi::IDevice& device,
                                                         Span<const BatchBindings2D> bindings,
                                                         rhi::TextureHandle reservedWhiteTexture,
                                                         Span<rhi::TextureHandle> outTextures) const noexcept {
    if (!m_compiled) {
        return MakeBatchError(ErrorCode::InvalidState, "successful Compile required");
    }
    if (!bindings.IsEmpty() && bindings.Size() != m_batches.Size()) {
        return MakeBatchError(ErrorCode::InvalidArgument, "batch binding count mismatch");
    }
    uint32_t uniqueCount = 0u;
    auto recordUnique = [&](rhi::TextureHandle tex) -> Result<void> {
        if (!tex.IsValid()) {
            return Result<void>::Success();
        }
        for (uint32_t i = 0u; i < uniqueCount; ++i) {
            if (outTextures[i] == tex) {
                return Result<void>::Success();
            }
        }
        if (uniqueCount >= outTextures.Size()) {
            return MakeBatchError(ErrorCode::OutOfCapacity, "exceeds max unique sampled textures per pass",
                                  uniqueCount + 1u);
        }
        outTextures[uniqueCount++] = tex;
        return Result<void>::Success();
    };

    bool hasInstancedBatch = false;
    for (size_t i = 0u; i < m_batches.Size(); ++i) {
        const DrawBatch2D& b = *m_batches.TryGet(i);
        if (b.kind == Draw2DKind::InstancedQuad48B) {
            hasInstancedBatch = true;
        }
        if (!bindings.IsEmpty()) {
            const BatchBindings2D& binding = bindings[i];
            for (size_t g = 0u; g < binding.groups.Size(); ++g) {
                const auto entries = device.GetBindGroupEntries(binding.groups[g]);
                if (!entries) {
                    return entries.GetError();
                }
                for (size_t e = 0u; e < entries.Value()->Size(); ++e) {
                    const auto& resource = entries.Value()->TryGet(e)->resource;
                    if (resource.kind == rhi::BindGroupResource::Kind::TextureView) {
                        const auto tex = device.GetTextureViewTexture(rhi::TextureViewHandle(resource.handle));
                        if (!tex) {
                            return tex.GetError();
                        }
                        const auto added = recordUnique(tex.Value());
                        if (!added) {
                            return added.GetError();
                        }
                    }
                }
            }
        } else {
            for (uint32_t s = 0u; s < b.textureSlotCount && s < kMaxTextureSlotsPerBatch; ++s) {
                const auto added = recordUnique(b.textureSlots[s]);
                if (!added) {
                    return added.GetError();
                }
            }
        }
    }
    if (hasInstancedBatch && reservedWhiteTexture.IsValid()) {
        const auto added = recordUnique(reservedWhiteTexture);
        if (!added) {
            return added.GetError();
        }
    }
    return uniqueCount;
}

Result<void> Batcher2D::Plan(const Graphics2D& graphics, const BatchSubmitConfig& config, bool streaming) noexcept {
    m_prepared = false;
    m_uniqueSampledTextureCount = 0u;
    m_groups.Clear();
    m_chunkOffsets.Clear();
    m_uploads.Clear();
    if (!m_compiled) {
        return MakeBatchError(ErrorCode::InvalidState, "successful Compile required");
    }
    if (!config.device || !config.colorTarget.IsValid() || !config.targetExtent.width || !config.targetExtent.height ||
        (!config.bindings.IsEmpty() && config.bindings.Size() != m_batches.Size())) {
        return MakeBatchError(ErrorCode::InvalidArgument, "invalid pass target or batch binding count");
    }
    if (config.maxSampledTexturesPerPass == 0u || config.maxSampledTexturesPerPass > kMaxSampledTexturesPerPass) {
        return MakeBatchError(ErrorCode::InvalidArgument, "maxSampledTexturesPerPass must be in 1..64");
    }
    auto& device = *config.device;
    device.Poll();
    if (device.IsLost()) {
        return MakeBatchError(ErrorCode::DeviceLost, "batch device lost");
    }
    const auto target = device.GetTextureViewTexture(config.colorTarget);
    if (!target) return target.GetError();
    if (config.depthTarget.IsValid()) {
        const auto depth = device.GetTextureViewTexture(config.depthTarget);
        if (!depth) return depth.GetError();
    }
    const auto& ring = device.GetUploadRing();
    if (!ring.IsValid() || ring.DeviceEpoch() != device.GetEpoch()) {
        return MakeBatchError(ErrorCode::InvalidState, "invalid upload ring");
    }
    size_t kept = 0;
    for (size_t i = 0; i < m_inFlight.Size(); ++i) {
        const auto& r = *m_inFlight.TryGet(i);
        if (r.token.epoch == device.GetEpoch() && !device.IsComplete(r.token)) {
            *m_inFlight.TryGet(kept++) = r;
        }
    }
    while (m_inFlight.Size() > kept) m_inFlight.PopBack();

    const uint32_t stageTextureLimit = device.GetLimits().maxSampledTexturesPerShaderStage;
    size_t groups = 0;
    for (size_t i = 0; i < m_batches.Size(); ++i) {
        const auto& b = *m_batches.TryGet(i);
        if (b.kind == Draw2DKind::InstancedQuad48B && b.textureSlotCount > stageTextureLimit) {
            return MakeBatchError(ErrorCode::UnsupportedPlatform,
                                  "batch texture slot count exceeds device stage limit", static_cast<uint32_t>(i + 1u));
        }
        const auto binding = config.bindings.IsEmpty() ? BatchBindings2D{} : config.bindings[i];
        const auto valid = ValidateBatchBindings(device, b, binding, static_cast<uint32_t>(i + 1));
        if (!valid) return valid.GetError();
        if (binding.groups.Size() > rhi::kEncoderMaxBindGroups || binding.groups.Size() > SIZE_MAX - groups) {
            return MakeBatchError(ErrorCode::OutOfCapacity, "batch group table overflow");
        }
        groups += binding.groups.Size();
        if (b.groupMode == DrawGroupMode::ExplicitDepthOpaqueFrontToBack && !config.depthTarget.IsValid()) {
            return MakeBatchError(ErrorCode::InvalidArgument, "depth group requires depth target");
        }
        if (b.kind == Draw2DKind::AnalyticIndexedInstanced64B) {
            const auto vb = device.GetBufferDesc(b.analyticGeomVertexBuffer);
            const auto ib = device.GetBufferDesc(b.analyticGeomIndexBuffer);
            const auto bb = device.GetBufferDesc(b.analyticBirthBuffer);
            if (!vb) return vb.GetError();
            if (!ib) return ib.GetError();
            if (!bb) return bb.GetError();
            const uint64_t geomBytes = static_cast<uint64_t>(b.vertexCount) * sizeof(Vertex2D);
            const uint64_t idxElemSize = (b.indexFormat == rhi::IndexFormat::Uint16) ? 2u : 4u;
            const uint64_t idxBytes = (static_cast<uint64_t>(b.analyticFirstIndex) + b.elementCount) * idxElemSize;
            const uint64_t birthBytes =
                static_cast<uint64_t>(b.analyticInstanceCount) * sizeof(AnalyticBirthInstance64B);
            if (b.analyticGeomVertexByteOffset > vb.Value().size ||
                geomBytes > vb.Value().size - b.analyticGeomVertexByteOffset ||
                b.analyticGeomIndexByteOffset > ib.Value().size ||
                idxBytes > ib.Value().size - b.analyticGeomIndexByteOffset ||
                b.analyticBirthByteOffset > bb.Value().size ||
                birthBytes > bb.Value().size - b.analyticBirthByteOffset) {
                return MakeBatchError(ErrorCode::OutOfCapacity, "analytic dual-stream range exceeds GPU buffer");
            }
        } else if (b.usesExternalGpuBuffers) {
            const auto vb = device.GetBufferDesc(b.externalVertexBuffer);
            const auto ib = device.GetBufferDesc(b.externalIndexBuffer);
            if (!vb) return vb.GetError();
            if (!ib) return ib.GetError();
            const uint64_t end = static_cast<uint64_t>(b.externalIndexOffset) + b.elementCount;
            if (end > ib.Value().size / (b.indexFormat == rhi::IndexFormat::Uint16 ? 2u : 4u) ||
                b.vertexCount > vb.Value().size / sizeof(Vertex2D)) {
                return MakeBatchError(ErrorCode::OutOfCapacity, "external mesh exceeds buffer");
            }
        }
    }
    // Enforce Test 21 64-underlying-texture-per-pass cap BEFORE planning any device uploads.
    FixedArray<rhi::TextureHandle, kMaxSampledTexturesPerPass> uniqueTextures{};
    const Result<uint32_t> uniqueRes = CollectUniqueSampledTextures(
        device, config.bindings, config.reservedWhiteTexture,
        Span<rhi::TextureHandle>(uniqueTextures.Data(), config.maxSampledTexturesPerPass));
    if (uniqueRes.IsErr()) {
        return uniqueRes.GetError();
    }
    m_uniqueSampledTextureCount = uniqueRes.Value();

    if (!m_groups.Reserve(groups) || !m_chunkOffsets.Reserve(m_batches.Size())) {
        return MakeBatchError(ErrorCode::OutOfMemory, "batch plan reserve failed");
    }

    // DeviceBase::WriteBuffer uses 4-byte staging alignment. Model the cursor without
    // reserving segments. RHI still arbitrates actual occupancy at graph execution.
    uint64_t cursor = ring.Cursor();
    uint64_t budget = ring.FreeBytes();
    const auto capacityError = MakeBatchError(ErrorCode::OutOfCapacity, "upload range unavailable");
    auto append = [&](rhi::BufferHandle buffer, uint64_t offset, const void* data, size_t size,
                      rhi::BufferUsage usage, size_t unit, uint32_t chunk) -> Result<void> {
        if (!size) return Result<void>::Success();
        const auto desc = device.GetBufferDesc(buffer);
        if (!desc) return desc.GetError();
        const auto flags = desc.Value().usage;
        if (!HasUsage(flags, usage) || (!HasUsage(flags, rhi::BufferUsage::CopyDst) &&
                                        !HasUsage(flags, rhi::BufferUsage::MapWrite))) {
            return MakeBatchError(ErrorCode::InvalidArgument, "incompatible batch buffer usage");
        }
        if (offset > desc.Value().size || size > desc.Value().size - offset || size > budget) return capacityError;
        for (size_t i = 0; i < m_inFlight.Size(); ++i) {
            const auto& r = *m_inFlight.TryGet(i);
            if (r.buffer == buffer && offset < r.end && r.start < offset + size) return capacityError;
        }
        const auto* src = static_cast<const rhi::u8*>(data);
        while (size) {
            const uint64_t aligned = (cursor + 3u) & ~uint64_t{3};
            const size_t tail = aligned < ring.CapacityBytes() ? ring.CapacityBytes() - aligned : 0u;
            size_t n = size;
            if (size > tail && unit > 0u && tail >= unit) n = (tail / unit) * unit;
            const bool wrapped = (n > tail);
            if (n > ring.CapacityBytes()) return capacityError;
            const uint64_t start = wrapped ? 0u : aligned;
            const uint64_t padding =
                wrapped ? (ring.CapacityBytes() > cursor ? ring.CapacityBytes() - cursor : 0u) : (aligned - cursor);
            if (n + padding > budget) return capacityError;
            cursor = start + n;
            budget -= n + padding;
            if (m_uploads.Size() == m_uploads.Capacity() &&
                !m_uploads.Reserve(NextGrowth(m_uploads.Capacity(), m_uploads.Size() + 1))) {
                return MakeBatchError(ErrorCode::OutOfMemory, "batch write plan reserve failed");
            }
            (void)m_uploads.TryPushBack(BatchUpload2D{buffer, offset, {src, n}, chunk});
            offset += n;
            src += n;
            size -= n;
        }
        return Result<void>::Success();
    };

    // The four streams and slot constants must be disjoint even when a caller
    // suballocates them from a single buffer. Streaming only aliases the same
    // stream after an explicit wait. Validate before forming any base + offset.
    const auto& constants = config.constants;
    struct Destination {
        rhi::BufferHandle buffer;
        uint64_t offset;
        uint64_t size;
    };
    const Destination ranges[] = {
        {config.instanceGpuBuffer, config.instanceOffset, m_uploadInstances.Size() * sizeof(Instance2D)},
        {config.inlineParamGpuBuffer, config.inlineParamOffset, m_uploadInlineParams.Size() * sizeof(uint32_t)},
        {config.meshVertexGpuBuffer, config.meshVertexOffset, m_mergedVertices.Size() * sizeof(Vertex2D)},
        {config.meshIndex16GpuBuffer, config.meshIndex16Offset, m_mergedIndices16.Size() * sizeof(uint16_t)},
        {config.meshIndex32GpuBuffer, config.meshIndex32Offset, m_mergedIndices32.Size() * sizeof(uint32_t)},
        {constants.buffer, constants.offset, constants.bytes.Size()},
    };
    for (size_t i = 0; i < 6; ++i) {
        const auto& a = ranges[i];
        if (!a.size) continue;
        if (a.offset > UINT64_MAX - a.size) return capacityError;
        for (size_t j = 0; j < i; ++j) {
            const auto& b = ranges[j];
            if (b.size && a.buffer.IsValid() && a.buffer == b.buffer &&
                a.offset < b.offset + b.size && b.offset < a.offset + a.size) {
                return MakeBatchError(ErrorCode::InvalidArgument, "overlapping batch upload destinations");
            }
        }
    }
    if (!constants.bytes.IsEmpty()) {
        const auto align = device.GetLimits().minUniformBufferOffsetAlignment;
        if (!constants.bytes.Data() || (align && constants.offset % align)) {
            return MakeBatchError(ErrorCode::InvalidArgument, "invalid slot uniform range");
        }
        const auto added = append(constants.buffer, constants.offset, constants.bytes.Data(), constants.bytes.Size(),
                                  rhi::BufferUsage::Uniform, constants.bytes.Size(), 0u);
        if (!added) return added;
    }
    struct Stream {
        rhi::BufferHandle buffer;
        uint64_t base;
        const void* data;
        size_t stride;
        size_t count;
        size_t first;
    };
    for (size_t begin = 0; begin < m_batches.Size();) {
        const uint32_t chunk = m_batches.TryGet(begin)->chunkIndex;
        if (streaming && begin != 0) {
            cursor = 0;
            budget = ring.CapacityBytes();
        }
        Stream streams[] = {
            {config.instanceGpuBuffer, config.instanceOffset, m_uploadInstances.Data(), sizeof(Instance2D), 0, 0},
            {config.inlineParamGpuBuffer, config.inlineParamOffset, m_uploadInlineParams.Data(), sizeof(uint32_t), 0, 0},
            {config.meshVertexGpuBuffer, config.meshVertexOffset, m_mergedVertices.Data(), sizeof(Vertex2D), 0, 0},
            {config.meshIndex16GpuBuffer, config.meshIndex16Offset, m_mergedIndices16.Data(), 2, 0, 0},
            {config.meshIndex32GpuBuffer, config.meshIndex32Offset, m_mergedIndices32.Data(), 4, 0, 0},
        };
        auto locate = [&](Stream& stream, size_t first, size_t count) {
            if (!stream.count) stream.first = first;
            stream.count += count;
            return stream.base + (streaming ? first - stream.first : first) * stream.stride;
        };
        uint64_t chunkBytes = 0;
        while (begin < m_batches.Size() && m_batches.TryGet(begin)->chunkIndex == chunk) {
            const auto& b = *m_batches.TryGet(begin);
            ChunkBindingOffset off{};
            off.scissor = {0, 0, config.targetExtent.width, config.targetExtent.height};
            if (b.key.clipStateId) {
                const auto* clip = graphics.TryGetClipState(b.key.clipStateId);
                if (!clip) return MakeBatchError(ErrorCode::InvalidArgument, "missing compiled clip");
                if (!TryClampScissorToExtent(*clip, config.targetExtent, off.scissor)) off.scissor.width = 0;
            }
            if (!config.bindings.IsEmpty()) {
                const auto& binding = config.bindings[begin];
                off.textureGroup = binding.textureGroup;
                off.groupStart = m_groups.Size();
                off.groupCount = static_cast<uint32_t>(binding.groups.Size());
                for (size_t i = 0; i < binding.groups.Size(); ++i) (void)m_groups.TryPushBack(binding.groups[i]);
            }
            if (b.kind == Draw2DKind::InstancedQuad48B) {
                off.vertexByteOffset = locate(streams[0], b.firstElement, b.elementCount);
                if (b.usesInlineParamStream) {
                    off.inlineParamByteOffset = locate(streams[1], b.firstInlineParam, b.elementCount);
                }
            } else if (b.kind == Draw2DKind::IndexedMesh20B && !b.usesExternalGpuBuffers) {
                off.vertexByteOffset = locate(streams[2], b.firstVertex, b.vertexCount);
                off.indexByteOffset = locate(streams[b.indexFormat == rhi::IndexFormat::Uint16 ? 3 : 4],
                                             b.firstElement, b.elementCount);
            }
            (void)m_chunkOffsets.TryPushBack(off);
            ++begin;
        }
        for (size_t i = 0; i < 5; ++i) {
            const auto& stream = streams[i];
            if (!stream.count) continue;
            const size_t bytes = stream.count * stream.stride;
            chunkBytes += bytes;
            if (chunkBytes > config.uploadChunkBytes || stream.base % (i == 3 ? 2 : 4)) return capacityError;
            const size_t firstByte = stream.first * stream.stride;
            const auto* src = static_cast<const rhi::u8*>(stream.data) + firstByte;
            const auto result = append(stream.buffer, stream.base + (streaming ? 0 : firstByte), src, bytes,
                                       i < 3 ? rhi::BufferUsage::Vertex : rhi::BufferUsage::Index,
                                       i < 3 ? stream.stride : 3 * stream.stride, chunk);
            if (!result) return result;
        }
    }
    m_pass = config;
    m_pass.bindings = {};
    m_pass.constants = {};
    return Result<void>::Success();
}

Result<BatchBindings2D> Batcher2D::PreparedBindings(size_t batchIndex) const noexcept {
    if (!m_prepared) return MakeBatchError(ErrorCode::InvalidState, "Prepare required before binding inspection");
    const auto* off = m_chunkOffsets.TryGet(batchIndex);
    if (!off) return MakeBatchError(ErrorCode::InvalidArgument, "batch index out of range");
    return BatchBindings2D{m_groups.AsSpan().Subspan(off->groupStart, off->groupCount), off->textureGroup};
}

Result<rhi::CommandEncoderDescriptor> Batcher2D::ComputeRangeCommandRegionSize(
    size_t begin, size_t end, size_t extraCommands, size_t minArenaBytes, StringView label) const noexcept {
    if (!m_compiled || begin > end || end > m_batches.Size()) {
        return MakeBatchError(ErrorCode::InvalidState, "valid compiled batch range required");
    }
    if (extraCommands >= UINT32_MAX) {
        return MakeBatchError(ErrorCode::OutOfCapacity, "encoder command capacity exceeded");
    }
    uint64_t commands = 1u + static_cast<uint64_t>(extraCommands); // SetViewport + caller overhead
    for (size_t i = begin; i < end; ++i) {
        const DrawBatch2D& b = *m_batches.TryGet(i);
        uint64_t perBatchBase = 4u;
        if (b.kind == Draw2DKind::IndexedMesh20B) {
            perBatchBase = 5u;
        } else if (b.kind == Draw2DKind::AnalyticIndexedInstanced64B) {
            perBatchBase = 6u; // SetScissor, SetPipeline, SetVB0, SetVB1, SetIB, DrawIndexed
        } else if (b.usesInlineParamStream) {
            perBatchBase = 5u; // Extra SetVB1 for 4B inline/param-row stream
        }
        const uint64_t groups =
            (m_prepared && i < m_chunkOffsets.Size()) ? m_chunkOffsets.TryGet(i)->groupCount : rhi::kDefaultMaxBindGroups;
        const uint64_t add = perBatchBase + groups;
        if (commands > UINT32_MAX - add) {
            return MakeBatchError(ErrorCode::OutOfCapacity, "encoder command capacity exceeded");
        }
        commands += add;
    }
    if (commands > SIZE_MAX / rhi::kCommandRecordAlignment || commands > UINT32_MAX) {
        return MakeBatchError(ErrorCode::OutOfCapacity, "encoder command arena size overflow");
    }
    rhi::CommandEncoderDescriptor desc{};
    desc.label = label;
    desc.commandLimit = static_cast<uint32_t>(commands);
    const size_t computedBytes = static_cast<size_t>(commands) * rhi::kCommandRecordAlignment;
    desc.arenaCapacityBytes = computedBytes > minArenaBytes ? computedBytes : minArenaBytes;
    return desc;
}

Result<rhi::CommandEncoderDescriptor> Batcher2D::ComputeCommandRegionSize(size_t extraCommands, size_t minArenaBytes,
                                                                          StringView label) const noexcept {
    return ComputeRangeCommandRegionSize(0u, m_batches.Size(), extraCommands, minArenaBytes, label);
}

Result<BatchSubmitResult> Batcher2D::RecordDraws(rhi::CommandEncoder& encoder) const noexcept {
    return RecordDrawsRange(encoder, 0u, m_batches.Size());
}

Result<BatchSubmitResult> Batcher2D::RecordDrawsRange(rhi::CommandEncoder& encoder, size_t beginBatch,
                                                      size_t endBatch) const noexcept {
    if (!m_prepared) {
        return MakeBatchError(ErrorCode::InvalidState, "Prepare required before RecordDrawsRange");
    }
    if (!encoder.InRenderPass()) {
        return MakeBatchError(ErrorCode::InvalidState,
                              "RecordDrawsRange requires an open render pass owned by caller");
    }
    if (beginBatch > endBatch || endBatch > m_batches.Size()) {
        return MakeBatchError(ErrorCode::InvalidArgument, "invalid batch range for RecordDrawsRange");
    }
    return RecordDrawsRangeUnchecked(encoder, beginBatch, endBatch);
}

bool Batcher2D::CanMergePhysicalPass(const DrawBatch2D& prev, const DrawBatch2D& next) noexcept {
    if (next.physicalPassBoundaryBefore) {
        return false;
    }
    if (prev.key.compositeSlotId != next.key.compositeSlotId) {
        return false;
    }
    if (prev.chunkIndex != next.chunkIndex) {
        return false;
    }
    return true;
}

Result<BatchSubmitResult> Batcher2D::Record(rhi::CommandEncoder& encoder) const noexcept {
    if (!m_prepared) return MakeBatchError(ErrorCode::InvalidState, "Prepare required before Record");
    return RecordRange(encoder, 0, m_batches.Size());
}

Result<BatchSubmitResult> Batcher2D::RecordDrawsRangeUnchecked(rhi::CommandEncoder& encoder, size_t batchCursor,
                                                               size_t chunkEnd) const noexcept {
    const auto& config = m_pass;
    BatchSubmitResult result{};
    if (batchCursor == chunkEnd) {
        return result;
    }

    // Always set viewport and reset local state tracking so a merged physical pass never
    // relies on residual pipeline/scissor/bind-group state from a previous logical pass.
    rhi::ViewportRect vp;
    vp.x = 0.0f;
    vp.y = 0.0f;
    vp.width = static_cast<float>(config.targetExtent.width);
    vp.height = static_cast<float>(config.targetExtent.height);
    const Result<void> setVp = encoder.SetViewport(vp);
    if (setVp.IsErr()) {
        return Result<BatchSubmitResult>::Failure(setVp.GetError());
    }

    rhi::RenderPipelineHandle activePipeline{};
    uint32_t activeClipId = UINT32_MAX;
    for (size_t bi = batchCursor; bi < chunkEnd; ++bi) {
        const DrawBatch2D& b = *m_batches.TryGet(bi);
        const ChunkBindingOffset& off = *m_chunkOffsets.TryGet(bi);

        if (!off.scissor.width) continue;
        const auto& scissor = off.scissor;
        if (b.key.clipStateId != activeClipId) {
            const Result<void> scRes = encoder.SetScissor(scissor);
            if (scRes.IsErr()) {
                return Result<BatchSubmitResult>::Failure(scRes.GetError());
            }
            activeClipId = b.key.clipStateId;
        }
        if (b.key.pipeline != activePipeline) {
            const Result<void> pipeRes = encoder.SetPipeline(b.key.pipeline);
            if (pipeRes.IsErr()) {
                return Result<BatchSubmitResult>::Failure(pipeRes.GetError());
            }
            activePipeline = b.key.pipeline;
        }
        for (uint32_t group = 0; group < off.groupCount; ++group) {
            const auto bound = encoder.SetBindGroup(group, *m_groups.TryGet(off.groupStart + group));
            if (!bound) return bound.GetError();
        }
        if (b.kind == Draw2DKind::InstancedQuad48B) {
            const uint64_t instBytes = static_cast<uint64_t>(b.elementCount) * sizeof(Instance2D);
            const Result<void> vbRes =
                encoder.SetVertexBuffer(0u, config.instanceGpuBuffer, off.vertexByteOffset, instBytes);
            if (vbRes.IsErr()) {
                return Result<BatchSubmitResult>::Failure(vbRes.GetError());
            }
            if (b.usesInlineParamStream) {
                const uint64_t paramBytes = static_cast<uint64_t>(b.elementCount) * sizeof(uint32_t);
                const Result<void> paramVbRes =
                    encoder.SetVertexBuffer(1u, config.inlineParamGpuBuffer, off.inlineParamByteOffset, paramBytes);
                if (paramVbRes.IsErr()) {
                    return Result<BatchSubmitResult>::Failure(paramVbRes.GetError());
                }
            }
            // 6 vertices per quad generated via vertexId, instanced with firstInstance = 0 (Tier 0 compatible).
            const Result<void> drawRes = encoder.Draw(6u, b.elementCount, 0u, 0u);
            if (drawRes.IsErr()) {
                return Result<BatchSubmitResult>::Failure(drawRes.GetError());
            }
            result.drawCallsEncoded += 1u;
            result.instancedDrawsEncoded += 1u;
        } else if (b.kind == Draw2DKind::AnalyticIndexedInstanced64B) {
            // Dual-stream binding: slot 0 = 20B Vertex2D geometry, slot 1 = 64B birth instance page (firstInstance = 0).
            const uint64_t geomBytes =
                b.vertexCount > 0u ? static_cast<uint64_t>(b.vertexCount) * sizeof(Vertex2D) : UINT64_MAX;
            const uint64_t birthBytes =
                static_cast<uint64_t>(b.analyticInstanceCount) * sizeof(AnalyticBirthInstance64B);
            const Result<void> vb0Res =
                encoder.SetVertexBuffer(0u, b.analyticGeomVertexBuffer, b.analyticGeomVertexByteOffset, geomBytes);
            if (vb0Res.IsErr()) {
                return Result<BatchSubmitResult>::Failure(vb0Res.GetError());
            }
            const Result<void> vb1Res =
                encoder.SetVertexBuffer(1u, b.analyticBirthBuffer, b.analyticBirthByteOffset, birthBytes);
            if (vb1Res.IsErr()) {
                return Result<BatchSubmitResult>::Failure(vb1Res.GetError());
            }
            const Result<void> ibRes =
                encoder.SetIndexBuffer(b.analyticGeomIndexBuffer, b.indexFormat, b.analyticGeomIndexByteOffset);
            if (ibRes.IsErr()) {
                return Result<BatchSubmitResult>::Failure(ibRes.GetError());
            }
            const Result<void> drawRes =
                encoder.DrawIndexed(b.elementCount, b.analyticInstanceCount, b.analyticFirstIndex, 0, 0u);
            if (drawRes.IsErr()) {
                return Result<BatchSubmitResult>::Failure(drawRes.GetError());
            }
            result.drawCallsEncoded += 1u;
            result.indexedDrawsEncoded += 1u;
            result.instancedDrawsEncoded += 1u;
        } else {
            const rhi::BufferHandle vb =
                b.usesExternalGpuBuffers ? b.externalVertexBuffer : config.meshVertexGpuBuffer;
            const rhi::BufferHandle ib =
                b.usesExternalGpuBuffers
                    ? b.externalIndexBuffer
                    : (b.indexFormat == rhi::IndexFormat::Uint16 ? config.meshIndex16GpuBuffer
                                                                 : config.meshIndex32GpuBuffer);
            const uint64_t vbOff = b.usesExternalGpuBuffers ? 0u : off.vertexByteOffset;
            const uint64_t vbSize =
                b.vertexCount > 0u ? static_cast<uint64_t>(b.vertexCount) * sizeof(Vertex2D) : UINT64_MAX;
            const uint64_t ibOff = b.usesExternalGpuBuffers ? 0u : off.indexByteOffset;
            const uint32_t firstIndex = b.usesExternalGpuBuffers ? b.externalIndexOffset : 0u;

            const Result<void> vbRes = encoder.SetVertexBuffer(0u, vb, vbOff, vbSize);
            if (vbRes.IsErr()) {
                return Result<BatchSubmitResult>::Failure(vbRes.GetError());
            }
            const Result<void> ibRes = encoder.SetIndexBuffer(ib, b.indexFormat, ibOff);
            if (ibRes.IsErr()) {
                return Result<BatchSubmitResult>::Failure(ibRes.GetError());
            }
            const Result<void> drawRes = encoder.DrawIndexed(b.elementCount, 1u, firstIndex, 0, 0u);
            if (drawRes.IsErr()) {
                return Result<BatchSubmitResult>::Failure(drawRes.GetError());
            }
            result.drawCallsEncoded += 1u;
            result.indexedDrawsEncoded += 1u;
        }
    }
    return Result<BatchSubmitResult>::Success(result);
}

Result<BatchSubmitResult> Batcher2D::RecordRange(rhi::CommandEncoder& encoder, size_t batchCursor,
                                                 size_t chunkEnd) const noexcept {
    const auto& config = m_pass;
    rhi::RenderPassColorAttachment colorAtt;
    colorAtt.view = config.colorTarget;
    colorAtt.loadOp = (batchCursor == 0u) ? config.initialColorLoadOp : rhi::LoadOp::Load;
    colorAtt.storeOp = rhi::StoreOp::Store;
    colorAtt.clearValue = config.clearColor;

    rhi::RenderPassDepthStencilAttachment depthAtt;
    rhi::RenderPassDesc passDesc;
    passDesc.label = StringView("Renderer2D.Pass");
    passDesc.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&colorAtt, 1u);
    if (config.depthTarget.IsValid()) {
        depthAtt.view = config.depthTarget;
        depthAtt.depthLoadOp = (batchCursor == 0u) ? rhi::LoadOp::Clear : rhi::LoadOp::Load;
        depthAtt.depthStoreOp = rhi::StoreOp::Store;
        passDesc.depthStencil = &depthAtt;
    }

    const Result<void> passBegin = encoder.BeginRenderPass(passDesc);
    if (passBegin.IsErr()) {
        return Result<BatchSubmitResult>::Failure(passBegin.GetError());
    }

    const Result<BatchSubmitResult> draws = RecordDrawsRangeUnchecked(encoder, batchCursor, chunkEnd);
    if (draws.IsErr()) {
        return draws;
    }

    const Result<void> passEnd = encoder.EndRenderPass();
    if (passEnd.IsErr()) {
        return Result<BatchSubmitResult>::Failure(passEnd.GetError());
    }
    return draws;
}

Result<BatchSubmitResult> Batcher2D::SubmitToDevice(const Graphics2D& graphics, const BatchSubmitConfig& config,
                                                    ClockSource clock) noexcept {
    m_prefix = {};
    const uint64_t startNs = clock.IsAvailable() ? clock.NowNs() : 0;
    // Never stall a presenting caller, including legacy callers setting allowStallReclaim alone.
    const bool streaming = config.allowStallReclaim && config.completeFinalSubmission;
    const auto planned = Plan(graphics, config, streaming);
    if (!planned) return planned.GetError();
    auto& device = *config.device;
    if (m_uploads.Size() > SIZE_MAX - m_inFlight.Size() ||
        !m_inFlight.Reserve(m_inFlight.Size() + m_uploads.Size())) {
        return MakeBatchError(ErrorCode::OutOfMemory, "submission range reserve failed");
    }
    size_t upload = 0;
    // The stand-alone path owns the attachment operations even on a clear-only frame.
    size_t begin = 0;
    do {
        const auto chunk = m_batches.IsEmpty() ? 0u : m_batches.TryGet(begin)->chunkIndex;
        size_t end = begin;
        while (end < m_batches.Size() && m_batches.TryGet(end)->chunkIndex == chunk) {
            ++end;
        }
        const auto descRes = ComputeRangeCommandRegionSize(begin, end, 16u, config.commandArenaBytes,
                                                           StringView("Renderer2D.ChunkPass"));
        if (!descRes) return descRes.GetError();
        const auto initialized = m_encoder.Initialize(device, m_allocator, descRes.Value());
        if (!initialized) return initialized.GetError();
        const auto recorded = RecordRange(m_encoder, begin, end);
        if (!recorded) {
            m_encoder.Abort();
            return recorded.GetError();
        }
        const auto finished = m_encoder.FinishInto(m_commandBuffer);
        if (!finished) return finished.GetError();
        if (streaming && begin) {
            const auto waited = device.WaitIdle();
            if (!waited) return waited.GetError();
        }
        const size_t firstWrite = upload;
        uint64_t written = 0;
        while (upload < m_uploads.Size() && m_uploads.TryGet(upload)->chunk == chunk) {
            const auto& write = *m_uploads.TryGet(upload++);
            const auto sent = device.WriteBuffer(write.buffer, write.offset, write.bytes);
            if (!sent) return sent.GetError();
            written += write.bytes.Size();
        }
        const auto submitted = device.Submit(m_commandBuffer);
        if (!submitted) return submitted.GetError();
        for (size_t i = firstWrite; i < upload; ++i) {
            const auto& write = *m_uploads.TryGet(i);
            (void)m_inFlight.TryPushBack({write.buffer, write.offset, write.offset + write.bytes.Size(), submitted.Value()});
        }
        m_prefix.lastSubmissionToken = submitted.Value();
        m_prefix.chunksSubmitted++;
        m_prefix.drawCallsEncoded += recorded.Value().drawCallsEncoded;
        m_prefix.instancedDrawsEncoded += recorded.Value().instancedDrawsEncoded;
        m_prefix.indexedDrawsEncoded += recorded.Value().indexedDrawsEncoded;
        m_prefix.uploadBytes += written;
        m_prefix.cpuCopyBytes += written;
        begin = end;
    } while (begin < m_batches.Size());
    if (config.completeFinalSubmission && m_prefix.lastSubmissionToken.IsValid()) {
        const auto waited = device.WaitIdle();
        if (!waited) return waited.GetError();
    }
    m_stats.uploadChunkCount = m_prefix.chunksSubmitted;
    m_stats.uploadBytes = m_prefix.uploadBytes;
    m_stats.cpuCopyBytes += m_prefix.cpuCopyBytes;
    if (clock.IsAvailable()) {
        const uint64_t endNs = clock.NowNs();
        m_stats.encodeUploadTimeNs = OptionalMetric<uint64_t>::Available(endNs >= startNs ? endNs - startNs : 0u);
    }
    return Result<BatchSubmitResult>::Success(m_prefix);
}

} // namespace nova::render
