#include "material_params2d.hpp"

#include <cmath>
#include <cstring>

namespace nova::render {

namespace {

[[nodiscard]] Error MakeParamError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("Renderer2D.MaterialParams2D"), StringView(message), position};
}

[[nodiscard]] Error MakeCompositeError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("Renderer2D.CompositeSlotTable2D"), StringView(message), position};
}

} // namespace

// ============================================================================
// Material Inline Field Packing & PropertyBlock Override Resolution
// ============================================================================

Result<uint8_t> QuantizeMaterialUnorm8(float value) noexcept {
    if (!IsFiniteFloat2D(value) || value < 0.0f || value > 1.0f) {
        return Result<uint8_t>::Failure(
            MakeParamError(ErrorCode::InvalidArgument, "material normalized field must be finite in [0, 1]", 1u));
    }
    const float scaled = std::floor(value * 255.0f + 0.5f);
    if (scaled <= 0.0f) {
        return static_cast<uint8_t>(0u);
    }
    if (scaled >= 255.0f) {
        return static_cast<uint8_t>(255u);
    }
    return static_cast<uint8_t>(scaled);
}

Result<uint32_t> PackMaterialInlineWord2D(const MaterialInlineFields2D& fields) noexcept {
    const Result<uint8_t> flashQ = QuantizeMaterialUnorm8(fields.flash);
    if (flashQ.IsErr()) {
        return Result<uint32_t>::Failure(MakeParamError(ErrorCode::InvalidArgument, "invalid flash field", 1u));
    }
    const Result<uint8_t> dissolveQ = QuantizeMaterialUnorm8(fields.dissolve);
    if (dissolveQ.IsErr()) {
        return Result<uint32_t>::Failure(MakeParamError(ErrorCode::InvalidArgument, "invalid dissolve field", 2u));
    }
    const Result<uint8_t> opacityQ = QuantizeMaterialUnorm8(fields.opacity);
    if (opacityQ.IsErr()) {
        return Result<uint32_t>::Failure(MakeParamError(ErrorCode::InvalidArgument, "invalid opacity field", 3u));
    }
    if (fields.style > 1u) {
        return Result<uint32_t>::Failure(MakeParamError(ErrorCode::InvalidArgument, "style field must be 0 or 1", 4u));
    }
    const uint32_t packed = static_cast<uint32_t>(flashQ.Value()) |
                            (static_cast<uint32_t>(dissolveQ.Value()) << 8u) |
                            (static_cast<uint32_t>(opacityQ.Value()) << 16u) |
                            (static_cast<uint32_t>(fields.style & 0xFFu) << 24u);
    return packed;
}

MaterialInlineFields2D UnpackMaterialInlineWord2D(uint32_t word) noexcept {
    MaterialInlineFields2D out{};
    out.flash = static_cast<float>(word & 0xFFu) / 255.0f;
    out.dissolve = static_cast<float>((word >> 8u) & 0xFFu) / 255.0f;
    out.opacity = static_cast<float>((word >> 16u) & 0xFFu) / 255.0f;
    out.style = (word >> 24u) & 0xFFu;
    return out;
}

Result<void> ValidateMaterialPropertyBlock2D(const MaterialPropertyBlock2D& block) noexcept {
    const uint32_t fieldBits =
        kMaterialFieldFlash | kMaterialFieldDissolve | kMaterialFieldOpacity | kMaterialFieldStyle;
    const uint32_t validBits = fieldBits | kMaterialFieldRawWord;
    if ((block.fieldMask & ~validBits) != 0u) {
        return MakeParamError(ErrorCode::InvalidArgument, "unknown bits in MaterialPropertyBlock2D fieldMask", 1u);
    }
    if ((block.fieldMask & kMaterialFieldRawWord) != 0u && (block.fieldMask & fieldBits) != 0u) {
        return MakeParamError(ErrorCode::InvalidArgument, "rawWord and named inline fields are mutually exclusive", 2u);
    }
    if ((block.fieldMask & kMaterialFieldFlash) != 0u && QuantizeMaterialUnorm8(block.fields.flash).IsErr()) {
        return MakeParamError(ErrorCode::InvalidArgument, "invalid override flash field", 3u);
    }
    if ((block.fieldMask & kMaterialFieldDissolve) != 0u && QuantizeMaterialUnorm8(block.fields.dissolve).IsErr()) {
        return MakeParamError(ErrorCode::InvalidArgument, "invalid override dissolve field", 4u);
    }
    if ((block.fieldMask & kMaterialFieldOpacity) != 0u && QuantizeMaterialUnorm8(block.fields.opacity).IsErr()) {
        return MakeParamError(ErrorCode::InvalidArgument, "invalid override opacity field", 5u);
    }
    if ((block.fieldMask & kMaterialFieldStyle) != 0u && block.fields.style > 1u) {
        return MakeParamError(ErrorCode::InvalidArgument, "invalid override style field", 6u);
    }
    return Result<void>::Success();
}

Result<uint32_t> ResolveMaterialInlineWord2D(const MaterialInlineFields2D& baseFields,
                                             const MaterialPropertyBlock2D* rendererBlock,
                                             const MaterialPropertyBlock2D* indexBlock) noexcept {
    // Validate both blocks up front so malformed overrides never silently pass when masked by priority.
    if (rendererBlock != nullptr && !rendererBlock->IsEmpty()) {
        const Result<void> v = ValidateMaterialPropertyBlock2D(*rendererBlock);
        if (v.IsErr()) {
            return Result<uint32_t>::Failure(v.GetError());
        }
    }
    if (indexBlock != nullptr && !indexBlock->IsEmpty()) {
        const Result<void> v = ValidateMaterialPropertyBlock2D(*indexBlock);
        if (v.IsErr()) {
            return Result<uint32_t>::Failure(v.GetError());
        }
    }

    const MaterialPropertyBlock2D* activeBlock = nullptr;
    if (indexBlock != nullptr && !indexBlock->IsEmpty()) {
        activeBlock = indexBlock;
    } else if (rendererBlock != nullptr && !rendererBlock->IsEmpty()) {
        activeBlock = rendererBlock;
    }

    if (activeBlock == nullptr) {
        return PackMaterialInlineWord2D(baseFields);
    }
    if ((activeBlock->fieldMask & kMaterialFieldRawWord) != 0u) {
        return activeBlock->rawWord;
    }

    MaterialInlineFields2D resolved = baseFields;
    if ((activeBlock->fieldMask & kMaterialFieldFlash) != 0u) {
        resolved.flash = activeBlock->fields.flash;
    }
    if ((activeBlock->fieldMask & kMaterialFieldDissolve) != 0u) {
        resolved.dissolve = activeBlock->fields.dissolve;
    }
    if ((activeBlock->fieldMask & kMaterialFieldOpacity) != 0u) {
        resolved.opacity = activeBlock->fields.opacity;
    }
    if ((activeBlock->fieldMask & kMaterialFieldStyle) != 0u) {
        resolved.style = activeBlock->fields.style;
    }
    return PackMaterialInlineWord2D(resolved);
}

// ============================================================================
// MaterialParamPagePool2D
// ============================================================================

Result<void> MaterialParamPagePool2D::Initialize(AllocatorContext allocator, size_t maxPages) noexcept {
    if (!allocator.IsValid() || maxPages == 0u) {
        return MakeParamError(ErrorCode::InvalidArgument, "valid allocator and positive maxPages required", 1u);
    }
    m_allocator = allocator;
    m_pages = Array<PageStorage>(allocator);
    if (!m_pages.Reserve(maxPages)) {
        return MakeParamError(ErrorCode::OutOfMemory, "MaterialParamPagePool2D reserve failed", 2u);
    }
    m_maxPages = maxPages;
    m_nextPageId = 1u;
    m_candidateEpoch = 0u;
    m_candidateFrameSlot = 0u;
    m_inCandidate = false;
    m_initialized = true;
    return Result<void>::Success();
}

void MaterialParamPagePool2D::Reset() noexcept {
    m_pages.Clear();
    m_inCandidate = false;
    m_candidateEpoch = 0u;
    m_candidateFrameSlot = 0u;
}

void MaterialParamPagePool2D::InvalidateEpoch(uint32_t deviceEpoch) noexcept {
    for (size_t i = m_pages.Size(); i > 0u; --i) {
        PageStorage* p = m_pages.TryGet(i - 1u);
        if (p->info.deviceEpoch == deviceEpoch) {
            SwapRemoveResult moved{};
            (void)m_pages.TrySwapRemove(i - 1u, moved);
        }
    }
    if (m_inCandidate && m_candidateEpoch == deviceEpoch) {
        m_inCandidate = false;
    }
}

MaterialParamPagePool2D::PageStorage* MaterialParamPagePool2D::FindPageMutable(uint32_t pageId) noexcept {
    if (pageId == 0u) {
        return nullptr;
    }
    for (size_t i = 0u; i < m_pages.Size(); ++i) {
        PageStorage* p = m_pages.TryGet(i);
        if (p->alive && p->info.pageId == pageId) {
            return p;
        }
    }
    return nullptr;
}

const MaterialParamPagePool2D::PageStorage* MaterialParamPagePool2D::FindPageConst(uint32_t pageId) const noexcept {
    if (pageId == 0u) {
        return nullptr;
    }
    for (size_t i = 0u; i < m_pages.Size(); ++i) {
        const PageStorage* p = m_pages.TryGet(i);
        if (p->alive && p->info.pageId == pageId) {
            return p;
        }
    }
    return nullptr;
}

Result<uint32_t> MaterialParamPagePool2D::CreatePage(const MaterialParamPageDesc2D& desc) noexcept {
    if (!m_initialized) {
        return MakeParamError(ErrorCode::InvalidState, "MaterialParamPagePool2D not initialized", 1u);
    }
    if (desc.widthTexels == 0u || desc.heightRows == 0u || desc.rowStrideBytes == 0u ||
        (desc.rowStrideBytes % 16u) != 0u) {
        return MakeParamError(ErrorCode::InvalidArgument, "invalid parameter page dimensions or rowStrideBytes", 2u);
    }
    if (desc.widthTexels > UINT32_MAX / 16u || desc.rowStrideBytes != desc.widthTexels * 16u) {
        return MakeParamError(ErrorCode::InvalidArgument, "rowStrideBytes must equal widthTexels * 16 (RGBA32F)", 3u);
    }
    if (desc.heightRows > UINT32_MAX / desc.rowStrideBytes) {
        return MakeParamError(ErrorCode::OutOfCapacity, "parameter page byteCapacity overflow", 4u);
    }
    if (m_pages.Size() >= m_maxPages) {
        return MakeParamError(ErrorCode::OutOfCapacity, "parameter page pool capacity exhausted", 5u);
    }
    if (m_nextPageId == 0u) {
        return MakeParamError(ErrorCode::OutOfCapacity, "parameter page ID space exhausted", 6u);
    }

    const uint32_t byteCapacity = desc.heightRows * desc.rowStrideBytes;
    PageStorage storage;
    storage.stagingBytes = Array<uint8_t>(m_allocator);
    if (!storage.stagingBytes.Reserve(byteCapacity)) {
        return MakeParamError(ErrorCode::OutOfMemory, "parameter page staging buffer reserve failed", 7u);
    }
    for (uint32_t i = 0u; i < byteCapacity; ++i) {
        (void)storage.stagingBytes.TryPushBack(0u);
    }
    storage.info.pageId = m_nextPageId++;
    storage.info.generation = 1u;
    storage.info.deviceEpoch = desc.deviceEpoch;
    storage.info.frameSlot = desc.frameSlot;
    storage.info.widthTexels = desc.widthTexels;
    storage.info.heightRows = desc.heightRows;
    storage.info.rowStrideBytes = desc.rowStrideBytes;
    storage.info.byteCapacity = byteCapacity;
    storage.info.writtenRows = 0u;
    storage.info.activeReaders = 0u;
    storage.info.texture = desc.texture;
    storage.info.view = desc.view;
    storage.info.sampler = desc.sampler;
    storage.committedWrittenRows = 0u;
    storage.candidateStartRow = 0u;
    storage.dirtyInCandidate = false;
    storage.alive = true;

    const uint32_t assignedId = storage.info.pageId;
    if (!m_pages.TryPushBack(std::move(storage))) {
        return MakeParamError(ErrorCode::OutOfCapacity, "parameter page push failed", 8u);
    }
    return assignedId;
}

Result<void> MaterialParamPagePool2D::DestroyPage(uint32_t pageId) noexcept {
    if (!m_initialized) {
        return MakeParamError(ErrorCode::InvalidState, "MaterialParamPagePool2D not initialized", 1u);
    }
    for (size_t i = 0u; i < m_pages.Size(); ++i) {
        PageStorage* p = m_pages.TryGet(i);
        if (p->alive && p->info.pageId == pageId) {
            if (p->info.activeReaders > 0u) {
                return MakeParamError(ErrorCode::InvalidState, "cannot destroy param page with active readers", pageId);
            }
            SwapRemoveResult moved{};
            (void)m_pages.TrySwapRemove(i, moved);
            return Result<void>::Success();
        }
    }
    return MakeParamError(ErrorCode::NotFound, "parameter page not found", pageId);
}

Result<void> MaterialParamPagePool2D::BeginCandidateFrame(uint32_t deviceEpoch, uint32_t frameSlot) noexcept {
    if (!m_initialized) {
        return MakeParamError(ErrorCode::InvalidState, "MaterialParamPagePool2D not initialized", 1u);
    }
    if (m_inCandidate) {
        return MakeParamError(ErrorCode::InvalidState, "candidate frame already active", 2u);
    }
    m_candidateEpoch = deviceEpoch;
    m_candidateFrameSlot = frameSlot;
    for (size_t i = 0u; i < m_pages.Size(); ++i) {
        PageStorage* p = m_pages.TryGet(i);
        p->committedWrittenRows = p->info.writtenRows;
        p->candidateStartRow = p->info.writtenRows;
        p->dirtyInCandidate = false;
    }
    m_inCandidate = true;
    return Result<void>::Success();
}

Result<MaterialParamRowRef2D> MaterialParamPagePool2D::ReserveRowOnPage(uint32_t pageId,
                                                                        Span<const uint8_t> rowBytes) noexcept {
    if (!m_initialized) {
        return MakeParamError(ErrorCode::InvalidState, "MaterialParamPagePool2D not initialized", 1u);
    }
    if (!m_inCandidate) {
        return MakeParamError(ErrorCode::InvalidState, "BeginCandidateFrame required before ReserveRow", 2u);
    }
    PageStorage* p = FindPageMutable(pageId);
    if (p == nullptr) {
        return MakeParamError(ErrorCode::NotFound, "parameter page not found", pageId);
    }
    if (p->info.deviceEpoch != m_candidateEpoch) {
        return MakeParamError(ErrorCode::CrossContext, "parameter page deviceEpoch mismatch", pageId);
    }
    if (p->info.activeReaders > 0u) {
        return MakeParamError(ErrorCode::InvalidState, "cannot mutate parameter page while readers are active", pageId);
    }
    if (rowBytes.Data() == nullptr || rowBytes.Size() != p->info.rowStrideBytes) {
        return MakeParamError(ErrorCode::InvalidArgument, "rowBytes size must match page rowStrideBytes", 3u);
    }
    if (p->info.writtenRows >= p->info.heightRows) {
        return MakeParamError(ErrorCode::OutOfCapacity, "parameter page row capacity exhausted", pageId);
    }
    const uint32_t rowIndex = p->info.writtenRows;
    const uint32_t byteOffset = rowIndex * p->info.rowStrideBytes;
    if (byteOffset > p->info.byteCapacity || p->info.rowStrideBytes > p->info.byteCapacity - byteOffset) {
        return MakeParamError(ErrorCode::OutOfCapacity, "parameter page byte capacity overflow", pageId);
    }
    std::memcpy(p->stagingBytes.Data() + byteOffset, rowBytes.Data(), p->info.rowStrideBytes);
    p->info.writtenRows += 1u;
    p->dirtyInCandidate = true;

    MaterialParamRowRef2D ref{};
    ref.pageId = p->info.pageId;
    ref.pageGeneration = p->info.generation;
    ref.deviceEpoch = p->info.deviceEpoch;
    ref.rowIndex = rowIndex;
    ref.byteOffset = byteOffset;
    ref.byteSize = p->info.rowStrideBytes;
    return ref;
}

Result<MaterialParamRowRef2D> MaterialParamPagePool2D::ReserveRowAuto(Span<const uint8_t> rowBytes,
                                                                      uint32_t preferredPageId) noexcept {
    if (!m_initialized || !m_inCandidate) {
        return MakeParamError(ErrorCode::InvalidState, "active candidate frame required for ReserveRowAuto", 1u);
    }
    if (preferredPageId != 0u) {
        PageStorage* pref = FindPageMutable(preferredPageId);
        if (pref != nullptr && pref->info.deviceEpoch == m_candidateEpoch &&
            pref->info.frameSlot == m_candidateFrameSlot && pref->info.rowStrideBytes == rowBytes.Size() &&
            pref->info.activeReaders == 0u && pref->info.writtenRows < pref->info.heightRows) {
            return ReserveRowOnPage(preferredPageId, rowBytes);
        }
    }
    for (size_t i = 0u; i < m_pages.Size(); ++i) {
        PageStorage* p = m_pages.TryGet(i);
        if (p->alive && p->info.deviceEpoch == m_candidateEpoch && p->info.frameSlot == m_candidateFrameSlot &&
            p->info.rowStrideBytes == rowBytes.Size() && p->info.activeReaders == 0u &&
            p->info.writtenRows < p->info.heightRows) {
            return ReserveRowOnPage(p->info.pageId, rowBytes);
        }
    }
    return MakeParamError(ErrorCode::OutOfCapacity, "no parameter page with free row capacity for frame slot", 2u);
}

void MaterialParamPagePool2D::RollbackCandidateFrame() noexcept {
    if (!m_inCandidate) {
        return;
    }
    for (size_t i = 0u; i < m_pages.Size(); ++i) {
        PageStorage* p = m_pages.TryGet(i);
        p->info.writtenRows = p->committedWrittenRows;
        p->candidateStartRow = p->committedWrittenRows;
        p->dirtyInCandidate = false;
    }
    m_inCandidate = false;
}

Result<void> MaterialParamPagePool2D::CommitCandidateFrame() noexcept {
    if (!m_initialized || !m_inCandidate) {
        return MakeParamError(ErrorCode::InvalidState, "no active candidate frame to commit", 1u);
    }
    for (size_t i = 0u; i < m_pages.Size(); ++i) {
        PageStorage* p = m_pages.TryGet(i);
        p->committedWrittenRows = p->info.writtenRows;
    }
    m_inCandidate = false;
    return Result<void>::Success();
}

Result<void> MaterialParamPagePool2D::ValidateRead(uint32_t pageId, uint32_t pageGeneration, uint32_t expectedEpoch,
                                                 uint32_t rowIndex, uint32_t rowCount) const noexcept {
    if (!m_initialized) {
        return MakeParamError(ErrorCode::InvalidState, "MaterialParamPagePool2D not initialized", 1u);
    }
    if (rowCount == 0u) {
        return Result<void>::Success();
    }
    const PageStorage* p = FindPageConst(pageId);
    if (p == nullptr) {
        return MakeParamError(ErrorCode::NotFound, "parameter page ID not found", pageId);
    }
    if (expectedEpoch != 0u && p->info.deviceEpoch != expectedEpoch) {
        return MakeParamError(ErrorCode::CrossContext, "parameter page deviceEpoch mismatch", pageId);
    }
    if (p->info.generation != pageGeneration) {
        return MakeParamError(ErrorCode::InvalidState, "parameter page generation mismatch (stale reference)", pageId);
    }
    if (rowIndex > p->info.heightRows || rowCount > p->info.heightRows - rowIndex) {
        return MakeParamError(ErrorCode::OutOfCapacity, "parameter page row range exceeds page height", rowIndex);
    }
    // Critical V02 invariant: reading any unwritten row (even inside pageHeight) MUST be rejected with zero upload.
    if (rowIndex > p->info.writtenRows || rowCount > p->info.writtenRows - rowIndex) {
        return MakeParamError(ErrorCode::OutOfCapacity, "parameter page read targets unwritten row", rowIndex);
    }
    const uint64_t endRow = static_cast<uint64_t>(rowIndex) + static_cast<uint64_t>(rowCount);
    const uint64_t endByte = endRow * static_cast<uint64_t>(p->info.rowStrideBytes);
    if (endByte > static_cast<uint64_t>(p->info.byteCapacity)) {
        return MakeParamError(ErrorCode::OutOfCapacity, "parameter page read exceeds byteCapacity", rowIndex);
    }
    return Result<void>::Success();
}

Result<void> MaterialParamPagePool2D::ValidateReadRef(const MaterialParamRowRef2D& ref,
                                                    uint32_t expectedEpoch) const noexcept {
    if (expectedEpoch != 0u && ref.deviceEpoch != expectedEpoch) {
        return MakeParamError(ErrorCode::CrossContext, "MaterialParamRowRef2D deviceEpoch mismatch", ref.pageId);
    }
    return ValidateRead(ref.pageId, ref.pageGeneration, expectedEpoch != 0u ? expectedEpoch : ref.deviceEpoch,
                        ref.rowIndex, 1u);
}

Result<uint32_t> MaterialParamPagePool2D::CollectUploadRanges(Span<MaterialParamUploadRange2D> outRanges,
                                                            uint64_t* outTotalBytes) const noexcept {
    if (outTotalBytes != nullptr) {
        *outTotalBytes = 0u;
    }
    if (!m_initialized) {
        return MakeParamError(ErrorCode::InvalidState, "MaterialParamPagePool2D not initialized", 1u);
    }
    uint32_t count = 0u;
    uint64_t totalBytes = 0u;
    for (size_t i = 0u; i < m_pages.Size(); ++i) {
        const PageStorage* p = m_pages.TryGet(i);
        if (!p->alive || !p->dirtyInCandidate || p->info.writtenRows <= p->candidateStartRow) {
            continue;
        }
        const uint32_t rowStart = p->candidateStartRow;
        const uint32_t rowCount = p->info.writtenRows - rowStart;
        const uint32_t byteOffset = rowStart * p->info.rowStrideBytes;
        const uint32_t byteSize = rowCount * p->info.rowStrideBytes;
        if (count >= outRanges.Size()) {
            return MakeParamError(ErrorCode::OutOfCapacity, "outRanges span too small for dirty parameter pages",
                                  count + 1u);
        }
        MaterialParamUploadRange2D range{};
        range.pageId = p->info.pageId;
        range.pageGeneration = p->info.generation;
        range.texture = p->info.texture;
        range.rowStart = rowStart;
        range.rowCount = rowCount;
        range.byteOffset = byteOffset;
        range.byteSize = byteSize;
        range.bytes = Span<const uint8_t>(p->stagingBytes.Data() + byteOffset, byteSize);
        outRanges[count++] = range;
        totalBytes += byteSize;
    }
    if (outTotalBytes != nullptr) {
        *outTotalBytes = totalBytes;
    }
    return count;
}

uint64_t MaterialParamPagePool2D::ComputeDirtyUploadBytes() const noexcept {
    if (!m_initialized) {
        return 0u;
    }
    uint64_t totalBytes = 0u;
    for (size_t i = 0u; i < m_pages.Size(); ++i) {
        const PageStorage* p = m_pages.TryGet(i);
        if (!p->alive || !p->dirtyInCandidate || p->info.writtenRows <= p->candidateStartRow) {
            continue;
        }
        const uint64_t rowCount = static_cast<uint64_t>(p->info.writtenRows - p->candidateStartRow);
        totalBytes += rowCount * static_cast<uint64_t>(p->info.rowStrideBytes);
    }
    return totalBytes;
}

Result<void> MaterialParamPagePool2D::AcquireReader(uint32_t pageId, uint32_t expectedGeneration) noexcept {
    PageStorage* p = FindPageMutable(pageId);
    if (p == nullptr) {
        return MakeParamError(ErrorCode::NotFound, "parameter page not found", pageId);
    }
    if (p->info.generation != expectedGeneration) {
        return MakeParamError(ErrorCode::InvalidState, "parameter page generation mismatch", pageId);
    }
    if (p->info.activeReaders == UINT32_MAX) {
        return MakeParamError(ErrorCode::OutOfCapacity, "parameter page reader count overflow", pageId);
    }
    p->info.activeReaders += 1u;
    return Result<void>::Success();
}

Result<void> MaterialParamPagePool2D::ReleaseReader(uint32_t pageId, uint32_t expectedGeneration) noexcept {
    PageStorage* p = FindPageMutable(pageId);
    if (p == nullptr) {
        return MakeParamError(ErrorCode::NotFound, "parameter page not found", pageId);
    }
    if (p->info.generation != expectedGeneration) {
        return MakeParamError(ErrorCode::InvalidState, "parameter page generation mismatch", pageId);
    }
    if (p->info.activeReaders == 0u) {
        return MakeParamError(ErrorCode::InvalidState, "parameter page reader underflow", pageId);
    }
    p->info.activeReaders -= 1u;
    return Result<void>::Success();
}

Result<void> MaterialParamPagePool2D::MarkSubmitted(uint32_t pageId, rhi::SubmissionToken token) noexcept {
    PageStorage* p = FindPageMutable(pageId);
    if (p == nullptr) {
        return MakeParamError(ErrorCode::NotFound, "parameter page not found", pageId);
    }
    p->info.retireToken = token;
    return Result<void>::Success();
}

Result<void> MaterialParamPagePool2D::TryRecyclePage(uint32_t pageId, const rhi::IDevice& device,
                                                     uint32_t newFrameSlot) noexcept {
    PageStorage* p = FindPageMutable(pageId);
    if (p == nullptr) {
        return MakeParamError(ErrorCode::NotFound, "parameter page not found", pageId);
    }
    if (p->info.activeReaders > 0u) {
        return MakeParamError(ErrorCode::InvalidState, "parameter page still has active readers", pageId);
    }
    if (p->info.retireToken.IsValid() && p->info.retireToken.epoch == device.GetEpoch() &&
        !device.IsComplete(p->info.retireToken)) {
        return MakeParamError(ErrorCode::InvalidState, "parameter page GPU fence still in flight", pageId);
    }
    p->info.generation += 1u;
    p->info.frameSlot = newFrameSlot;
    p->info.writtenRows = 0u;
    p->info.retireToken = rhi::SubmissionToken{};
    p->committedWrittenRows = 0u;
    p->candidateStartRow = 0u;
    p->dirtyInCandidate = false;
    return Result<void>::Success();
}

const MaterialParamPageInfo2D* MaterialParamPagePool2D::FindPageInfo(uint32_t pageId) const noexcept {
    const PageStorage* p = FindPageConst(pageId);
    return p != nullptr ? &p->info : nullptr;
}

Result<MaterialParamPageInfo2D> MaterialParamPagePool2D::GetPageInfo(uint32_t pageId) const noexcept {
    const PageStorage* p = FindPageConst(pageId);
    if (p == nullptr) {
        return MakeParamError(ErrorCode::NotFound, "parameter page not found", pageId);
    }
    return p->info;
}

// ============================================================================
// CompositeSlotTable2D
// ============================================================================

Result<void> CompositeSlotTable2D::Initialize(AllocatorContext allocator, size_t maxSlots) noexcept {
    if (!allocator.IsValid() || maxSlots == 0u) {
        return MakeCompositeError(ErrorCode::InvalidArgument, "valid allocator and positive maxSlots required", 1u);
    }
    m_slots = Array<CompositeSlotEntry2D>(allocator);
    if (!m_slots.Reserve(maxSlots)) {
        return MakeCompositeError(ErrorCode::OutOfMemory, "CompositeSlotTable2D reserve failed", 2u);
    }
    m_maxSlots = maxSlots;
    m_nextSlotId = 1u;
    m_nextGeneration = 1u;
    m_nextBindingSeq = 1u;
    m_initialized = true;
    return Result<void>::Success();
}

void CompositeSlotTable2D::Reset() noexcept { m_slots.Clear(); }

void CompositeSlotTable2D::InvalidateEpoch(uint32_t deviceEpoch) noexcept {
    for (size_t i = m_slots.Size(); i > 0u; --i) {
        CompositeSlotEntry2D* s = m_slots.TryGet(i - 1u);
        if (s->identity.deviceEpoch == deviceEpoch) {
            SwapRemoveResult moved{};
            (void)m_slots.TrySwapRemove(i - 1u, moved);
        }
    }
}

CompositeSlotEntry2D* CompositeSlotTable2D::FindSlotMutable(uint32_t slotId) noexcept {
    if (slotId == 0u) {
        return nullptr;
    }
    for (size_t i = 0u; i < m_slots.Size(); ++i) {
        CompositeSlotEntry2D* s = m_slots.TryGet(i);
        if (s->occupied && s->identity.slotId == slotId) {
            return s;
        }
    }
    return nullptr;
}

const CompositeSlotEntry2D* CompositeSlotTable2D::FindSlotConst(uint32_t slotId) const noexcept {
    if (slotId == 0u) {
        return nullptr;
    }
    for (size_t i = 0u; i < m_slots.Size(); ++i) {
        const CompositeSlotEntry2D* s = m_slots.TryGet(i);
        if (s->occupied && s->identity.slotId == slotId) {
            return s;
        }
    }
    return nullptr;
}

Result<CompositeSlotIdentity2D> CompositeSlotTable2D::AcquireSlot(const CompositeSlotDesc2D& desc) noexcept {
    if (!m_initialized) {
        return MakeCompositeError(ErrorCode::InvalidState, "CompositeSlotTable2D not initialized", 1u);
    }
    if (desc.extent.width == 0u || desc.extent.height == 0u || !IsFiniteFloat2D(desc.dpr) || !(desc.dpr > 0.0f) ||
        desc.colorFormat == rhi::Format::Undefined) {
        return MakeCompositeError(ErrorCode::InvalidArgument, "invalid composite slot extent, dpr, or format", 2u);
    }
    if (m_slots.Size() >= m_maxSlots) {
        return MakeCompositeError(ErrorCode::OutOfCapacity, "CompositeSlotTable2D capacity exhausted", 3u);
    }
    if (m_nextSlotId == 0u) {
        return MakeCompositeError(ErrorCode::OutOfCapacity, "CompositeSlotTable2D slot ID exhausted", 4u);
    }

    CompositeSlotEntry2D entry{};
    entry.identity.worldKey = desc.worldKey;
    entry.identity.slotId = m_nextSlotId++;
    entry.identity.generation = m_nextGeneration++;
    entry.identity.descRevision = 1u;
    entry.identity.bindingSeq = m_nextBindingSeq++;
    entry.identity.contentVersion = 0u;
    entry.identity.deviceEpoch = desc.deviceEpoch;
    entry.identity.physicalAllocId = 0u;
    entry.extent = desc.extent;
    entry.dpr = desc.dpr;
    entry.colorFormat = desc.colorFormat;
    entry.hasDepthStencil = desc.hasDepthStencil;
    entry.occupied = true;

    const CompositeSlotIdentity2D id = entry.identity;
    (void)m_slots.TryPushBack(entry);
    return id;
}

Result<CompositeSlotIdentity2D> CompositeSlotTable2D::PublishPhysicalBacking(
    uint32_t slotId, uint64_t expectedGeneration, uint32_t deviceEpoch, rhi::TextureHandle colorTexture,
    rhi::TextureViewHandle colorView, uint64_t physicalAllocId, uint64_t newContentVersion) noexcept {
    if (!m_initialized) {
        return MakeCompositeError(ErrorCode::InvalidState, "CompositeSlotTable2D not initialized", 1u);
    }
    CompositeSlotEntry2D* s = FindSlotMutable(slotId);
    if (s == nullptr || s->identity.generation != expectedGeneration) {
        return MakeCompositeError(ErrorCode::NotFound, "composite slot not found or stale generation", slotId);
    }
    if (s->pendingRetire) {
        return MakeCompositeError(ErrorCode::InvalidState, "cannot publish backing to retiring composite slot", slotId);
    }
    if (s->identity.deviceEpoch != 0u && deviceEpoch != 0u && s->identity.deviceEpoch != deviceEpoch) {
        return MakeCompositeError(ErrorCode::CrossContext, "composite slot deviceEpoch mismatch", slotId);
    }
    if (newContentVersion <= s->identity.contentVersion) {
        return MakeCompositeError(ErrorCode::InvalidArgument, "contentVersion must strictly advance on publish",
                                  slotId);
    }
    s->colorTexture = colorTexture;
    s->colorView = colorView;
    s->identity.deviceEpoch = deviceEpoch != 0u ? deviceEpoch : s->identity.deviceEpoch;
    s->identity.physicalAllocId = physicalAllocId;
    s->identity.contentVersion = newContentVersion;
    s->identity.bindingSeq = m_nextBindingSeq++;
    return s->identity;
}

Result<CompositeSlotIdentity2D> CompositeSlotTable2D::ResizeSlot(uint32_t slotId, uint64_t expectedGeneration,
                                                                 rhi::Extent2D newExtent, float newDpr) noexcept {
    if (!m_initialized) {
        return MakeCompositeError(ErrorCode::InvalidState, "CompositeSlotTable2D not initialized", 1u);
    }
    if (newExtent.width == 0u || newExtent.height == 0u || !IsFiniteFloat2D(newDpr) || !(newDpr > 0.0f)) {
        return MakeCompositeError(ErrorCode::InvalidArgument, "invalid resize extent or dpr", slotId);
    }
    CompositeSlotEntry2D* s = FindSlotMutable(slotId);
    if (s == nullptr || s->identity.generation != expectedGeneration) {
        return MakeCompositeError(ErrorCode::NotFound, "composite slot not found or stale generation", slotId);
    }
    if (s->activeReaders > 0u) {
        return MakeCompositeError(ErrorCode::InvalidState, "cannot resize composite slot while readers are active",
                                  slotId);
    }
    if (s->pendingRetire) {
        return MakeCompositeError(ErrorCode::InvalidState, "cannot resize retiring composite slot", slotId);
    }
    s->extent = newExtent;
    s->dpr = newDpr;
    s->colorTexture = rhi::TextureHandle{};
    s->colorView = rhi::TextureViewHandle{};
    s->identity.descRevision += 1u;
    s->identity.bindingSeq = m_nextBindingSeq++;
    s->identity.physicalAllocId = 0u;
    return s->identity;
}

Result<void> CompositeSlotTable2D::AcquireReader(uint32_t slotId, uint64_t expectedGeneration,
                                                 uint64_t expectedContentVersion) noexcept {
    CompositeSlotEntry2D* s = FindSlotMutable(slotId);
    if (s == nullptr || s->identity.generation != expectedGeneration) {
        return MakeCompositeError(ErrorCode::NotFound, "composite slot not found or stale generation", slotId);
    }
    if (s->pendingRetire) {
        return MakeCompositeError(ErrorCode::InvalidState, "composite slot is pending retirement", slotId);
    }
    if (expectedContentVersion != 0u && s->identity.contentVersion != expectedContentVersion) {
        return MakeCompositeError(ErrorCode::InvalidState, "composite slot contentVersion mismatch", slotId);
    }
    if (s->activeReaders == UINT32_MAX) {
        return MakeCompositeError(ErrorCode::OutOfCapacity, "composite slot reader count overflow", slotId);
    }
    s->activeReaders += 1u;
    return Result<void>::Success();
}

Result<void> CompositeSlotTable2D::ReleaseReader(uint32_t slotId, uint64_t expectedGeneration) noexcept {
    CompositeSlotEntry2D* s = FindSlotMutable(slotId);
    if (s == nullptr || s->identity.generation != expectedGeneration) {
        return MakeCompositeError(ErrorCode::NotFound, "composite slot not found or stale generation", slotId);
    }
    if (s->activeReaders == 0u) {
        return MakeCompositeError(ErrorCode::InvalidState, "composite slot reader underflow", slotId);
    }
    s->activeReaders -= 1u;
    return Result<void>::Success();
}

Result<void> CompositeSlotTable2D::RequestRetire(uint32_t slotId, uint64_t expectedGeneration,
                                                 rhi::SubmissionToken fenceToken) noexcept {
    CompositeSlotEntry2D* s = FindSlotMutable(slotId);
    if (s == nullptr || s->identity.generation != expectedGeneration) {
        return MakeCompositeError(ErrorCode::NotFound, "composite slot not found or stale generation", slotId);
    }
    s->pendingRetire = true;
    s->retireFenceToken = fenceToken;
    return Result<void>::Success();
}

uint32_t CompositeSlotTable2D::PollRetirements(const rhi::IDevice& device) noexcept {
    uint32_t reclaimed = 0u;
    for (size_t i = m_slots.Size(); i > 0u; --i) {
        CompositeSlotEntry2D* s = m_slots.TryGet(i - 1u);
        if (!s->pendingRetire || s->activeReaders > 0u) {
            continue;
        }
        const bool fenceDone = !s->retireFenceToken.IsValid() ||
                               s->retireFenceToken.epoch != device.GetEpoch() ||
                               device.IsComplete(s->retireFenceToken);
        if (fenceDone) {
            SwapRemoveResult moved{};
            (void)m_slots.TrySwapRemove(i - 1u, moved);
            ++reclaimed;
        }
    }
    return reclaimed;
}

const CompositeSlotEntry2D* CompositeSlotTable2D::FindSlot(uint32_t slotId,
                                                           uint64_t expectedGeneration) const noexcept {
    const CompositeSlotEntry2D* s = FindSlotConst(slotId);
    if (s == nullptr) {
        return nullptr;
    }
    if (expectedGeneration != 0u && s->identity.generation != expectedGeneration) {
        return nullptr;
    }
    return s;
}

bool CompositeSlotTable2D::CanBatchTogether(uint32_t slotIdA, uint32_t slotIdB) const noexcept {
    if (slotIdA == 0u && slotIdB == 0u) {
        return true;
    }
    if (slotIdA != slotIdB) {
        // Two distinct logical slots (even if both have null physical handles!) NEVER batch together.
        return false;
    }
    const CompositeSlotEntry2D* s = FindSlotConst(slotIdA);
    return s != nullptr && !s->pendingRetire;
}

size_t CompositeSlotTable2D::ActiveSlotCount() const noexcept {
    size_t n = 0u;
    for (size_t i = 0u; i < m_slots.Size(); ++i) {
        const CompositeSlotEntry2D* s = m_slots.TryGet(i);
        if (s->occupied && !s->pendingRetire) {
            ++n;
        }
    }
    return n;
}

size_t CompositeSlotTable2D::PendingRetireCount() const noexcept {
    size_t n = 0u;
    for (size_t i = 0u; i < m_slots.Size(); ++i) {
        const CompositeSlotEntry2D* s = m_slots.TryGet(i);
        if (s->occupied && s->pendingRetire) {
            ++n;
        }
    }
    return n;
}

} // namespace nova::render
