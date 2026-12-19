#pragma once

#include <cstddef>
#include <cstdint>

#include "device/device.hpp"
#include "device/handles.hpp"
#include "draw_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::render {

// ============================================================================
// Material Inline Field Packing & PropertyBlock Override Resolution (material.md §2.2-2.3)
// ============================================================================

inline constexpr uint32_t kMaterialFieldFlash = 1u << 0u;
inline constexpr uint32_t kMaterialFieldDissolve = 1u << 1u;
inline constexpr uint32_t kMaterialFieldOpacity = 1u << 2u;
inline constexpr uint32_t kMaterialFieldStyle = 1u << 3u;
inline constexpr uint32_t kMaterialFieldRawWord = 1u << 4u;

struct MaterialInlineFields2D {
    float flash = 0.0f;    // [0, 1] -> bits 0..7
    float dissolve = 0.0f; // [0, 1] -> bits 8..15
    float opacity = 1.0f;  // [0, 1] -> bits 16..23
    uint32_t style = 0u;   // {0, 1} -> bits 24..31
};

struct MaterialPropertyBlock2D {
    uint32_t fieldMask = 0u;
    MaterialInlineFields2D fields{};
    uint32_t rawWord = 0u;

    [[nodiscard]] constexpr bool IsEmpty() const noexcept { return fieldMask == 0u; }
    void Clear() noexcept {
        fieldMask = 0u;
        fields = MaterialInlineFields2D{};
        rawWord = 0u;
    }
    void SetFlash(float value) noexcept {
        fieldMask |= kMaterialFieldFlash;
        fields.flash = value;
    }
    void SetDissolve(float value) noexcept {
        fieldMask |= kMaterialFieldDissolve;
        fields.dissolve = value;
    }
    void SetOpacity(float value) noexcept {
        fieldMask |= kMaterialFieldOpacity;
        fields.opacity = value;
    }
    void SetStyle(uint32_t value) noexcept {
        fieldMask |= kMaterialFieldStyle;
        fields.style = value;
    }
    void SetRawWord(uint32_t word) noexcept {
        fieldMask |= kMaterialFieldRawWord;
        rawWord = word;
    }
};

// Quantizes finite x in [0, 1] via floor(x * 255 + 0.5). Rejects NaN/Inf/out-of-range.
[[nodiscard]] Result<uint8_t> QuantizeMaterialUnorm8(float value) noexcept;

// Packs MaterialInlineFields2D into a 32-bit unsigned word (u32, never via float).
[[nodiscard]] Result<uint32_t> PackMaterialInlineWord2D(const MaterialInlineFields2D& fields) noexcept;

// Unpacks a 32-bit inline word back to normalized float fields and integer style.
[[nodiscard]] MaterialInlineFields2D UnpackMaterialInlineWord2D(uint32_t word) noexcept;

// Validates a MaterialPropertyBlock2D (rejects rawWord + field conflict, NaN/Inf, invalid range/style).
[[nodiscard]] Result<void> ValidateMaterialPropertyBlock2D(const MaterialPropertyBlock2D& block) noexcept;

// Resolves effective 32-bit inline word using Unity 7 SetPropertyBlock priority (material.md §2.3):
// - If indexBlock is non-null and non-empty, ONLY indexBlock overrides baseFields (unspecified fields fall back to base).
// - Otherwise, if rendererBlock is non-null and non-empty, rendererBlock overrides baseFields.
// - Otherwise, baseFields is packed directly.
[[nodiscard]] Result<uint32_t> ResolveMaterialInlineWord2D(const MaterialInlineFields2D& baseFields,
                                                           const MaterialPropertyBlock2D* rendererBlock,
                                                           const MaterialPropertyBlock2D* indexBlock) noexcept;

// ============================================================================
// Material Parameter Pages with Bounds Preflight (material.md §4.1-4.2, V02)
// ============================================================================

inline constexpr uint32_t kDefaultParamPageWidthTexels = 2u;   // 2 RGBA32F texels = 32 B/row
inline constexpr uint32_t kDefaultParamPageHeightRows = 128u;  // 128 rows = 4096 B/page
inline constexpr uint32_t kDefaultParamRowStrideBytes = 32u;

struct MaterialParamPageDesc2D {
    uint32_t deviceEpoch = 0u;
    uint32_t frameSlot = 0u;
    uint32_t widthTexels = kDefaultParamPageWidthTexels;
    uint32_t heightRows = kDefaultParamPageHeightRows;
    uint32_t rowStrideBytes = kDefaultParamRowStrideBytes;
    rhi::TextureHandle texture{};
    rhi::TextureViewHandle view{};
    rhi::SamplerHandle sampler{};
};

struct MaterialParamRowRef2D {
    uint32_t pageId = 0u;
    uint32_t pageGeneration = 0u;
    uint32_t deviceEpoch = 0u;
    uint32_t rowIndex = 0u;
    uint32_t byteOffset = 0u;
    uint32_t byteSize = 0u;
};

struct MaterialParamUploadRange2D {
    uint32_t pageId = 0u;
    uint32_t pageGeneration = 0u;
    rhi::TextureHandle texture{};
    uint32_t rowStart = 0u;
    uint32_t rowCount = 0u;
    uint32_t byteOffset = 0u;
    uint32_t byteSize = 0u;
    Span<const uint8_t> bytes{};
};

struct MaterialParamPageInfo2D {
    uint32_t pageId = 0u;
    uint32_t generation = 0u;
    uint32_t deviceEpoch = 0u;
    uint32_t frameSlot = 0u;
    uint32_t widthTexels = 0u;
    uint32_t heightRows = 0u;
    uint32_t rowStrideBytes = 0u;
    uint32_t byteCapacity = 0u;
    uint32_t writtenRows = 0u;
    uint32_t activeReaders = 0u;
    rhi::SubmissionToken retireToken{};
    rhi::TextureHandle texture{};
    rhi::TextureViewHandle view{};
    rhi::SamplerHandle sampler{};
};

// Bounded, STL-free material parameter page pool with candidate-frame staging,
// atomic rollback, strict OOB read preflight (rejecting unwritten rows with zero upload),
// reader lease tracking, and fence-gated reuse.
class MaterialParamPagePool2D {
public:
    MaterialParamPagePool2D() noexcept = default;
    ~MaterialParamPagePool2D() = default;
    MaterialParamPagePool2D(const MaterialParamPagePool2D&) = delete;
    MaterialParamPagePool2D& operator=(const MaterialParamPagePool2D&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t maxPages = 32u) noexcept;
    void Reset() noexcept;
    void InvalidateEpoch(uint32_t deviceEpoch) noexcept;

    [[nodiscard]] Result<uint32_t> CreatePage(const MaterialParamPageDesc2D& desc) noexcept;
    [[nodiscard]] Result<void> DestroyPage(uint32_t pageId) noexcept;

    // Candidate-frame staging lifecycle: any preflight error rolls back candidate writes
    // so zero bytes are uploaded and committed state remains intact.
    [[nodiscard]] Result<void> BeginCandidateFrame(uint32_t deviceEpoch, uint32_t frameSlot) noexcept;
    [[nodiscard]] Result<MaterialParamRowRef2D> ReserveRowOnPage(uint32_t pageId,
                                                                 Span<const uint8_t> rowBytes) noexcept;
    // Automatically allocates/spills across existing pages matching (deviceEpoch, frameSlot, rowStrideBytes).
    [[nodiscard]] Result<MaterialParamRowRef2D> ReserveRowAuto(Span<const uint8_t> rowBytes,
                                                               uint32_t preferredPageId = 0u) noexcept;
    void RollbackCandidateFrame() noexcept;
    [[nodiscard]] Result<void> CommitCandidateFrame() noexcept;

    // Strict bounds preflight: validates epoch, generation, rowIndex < writtenRows (unwritten rows rejected!),
    // rowIndex < heightRows, and overflow-safe byte range <= byteCapacity.
    [[nodiscard]] Result<void> ValidateRead(uint32_t pageId, uint32_t pageGeneration, uint32_t expectedEpoch,
                                            uint32_t rowIndex, uint32_t rowCount = 1u) const noexcept;
    [[nodiscard]] Result<void> ValidateReadRef(const MaterialParamRowRef2D& ref,
                                               uint32_t expectedEpoch) const noexcept;

    // Collects exact upload byte ranges for all dirty pages in the current candidate/committed frame.
    // Returns 0 ranges if candidate was rolled back or no rows were written.
    [[nodiscard]] Result<uint32_t> CollectUploadRanges(Span<MaterialParamUploadRange2D> outRanges,
                                                       uint64_t* outTotalBytes = nullptr) const noexcept;
    [[nodiscard]] uint64_t ComputeDirtyUploadBytes() const noexcept;

    // Reader lease & fence-gated reuse.
    [[nodiscard]] Result<void> AcquireReader(uint32_t pageId, uint32_t expectedGeneration) noexcept;
    [[nodiscard]] Result<void> ReleaseReader(uint32_t pageId, uint32_t expectedGeneration) noexcept;
    [[nodiscard]] Result<void> MarkSubmitted(uint32_t pageId, rhi::SubmissionToken token) noexcept;
    [[nodiscard]] Result<void> TryRecyclePage(uint32_t pageId, const rhi::IDevice& device,
                                              uint32_t newFrameSlot) noexcept;

    [[nodiscard]] const MaterialParamPageInfo2D* FindPageInfo(uint32_t pageId) const noexcept;
    [[nodiscard]] Result<MaterialParamPageInfo2D> GetPageInfo(uint32_t pageId) const noexcept;
    [[nodiscard]] size_t PageCount() const noexcept { return m_pages.Size(); }
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] bool InCandidateFrame() const noexcept { return m_inCandidate; }

private:
    struct PageStorage {
        MaterialParamPageInfo2D info{};
        Array<uint8_t> stagingBytes;
        uint32_t committedWrittenRows = 0u;
        uint32_t candidateStartRow = 0u;
        bool dirtyInCandidate = false;
        bool alive = false;
    };

    [[nodiscard]] PageStorage* FindPageMutable(uint32_t pageId) noexcept;
    [[nodiscard]] const PageStorage* FindPageConst(uint32_t pageId) const noexcept;

    AllocatorContext m_allocator{};
    Array<PageStorage> m_pages;
    size_t m_maxPages = 0u;
    uint32_t m_nextPageId = 1u;
    uint32_t m_candidateEpoch = 0u;
    uint32_t m_candidateFrameSlot = 0u;
    bool m_inCandidate = false;
    bool m_initialized = false;
};

// ============================================================================
// Logical Composite Slot Table (presentation-plan.md §3, P11 -> P13 handoff)
// ============================================================================

struct CompositeSlotIdentity2D {
    uint64_t worldKey = 0u;
    uint32_t slotId = 0u;
    uint64_t generation = 0u;
    uint32_t descRevision = 0u;
    uint64_t bindingSeq = 0u;
    uint64_t contentVersion = 0u;
    uint32_t deviceEpoch = 0u;
    uint64_t physicalAllocId = 0u;

    [[nodiscard]] constexpr bool operator==(const CompositeSlotIdentity2D&) const noexcept = default;
};

struct CompositeSlotDesc2D {
    uint64_t worldKey = 0u;
    uint32_t deviceEpoch = 0u;
    rhi::Extent2D extent{0u, 0u};
    float dpr = 1.0f;
    rhi::Format colorFormat = rhi::Format::RGBA8Unorm;
    bool hasDepthStencil = false;
};

struct CompositeSlotEntry2D {
    CompositeSlotIdentity2D identity{};
    rhi::Extent2D extent{0u, 0u};
    float dpr = 1.0f;
    rhi::Format colorFormat = rhi::Format::RGBA8Unorm;
    bool hasDepthStencil = false;
    rhi::TextureHandle colorTexture{};
    rhi::TextureViewHandle colorView{};
    uint32_t activeReaders = 0u;
    bool pendingRetire = false;
    bool occupied = false;
    rhi::SubmissionToken retireFenceToken{};
};

// Prevents unresolved null-handle offscreen targets from falsely batching together,
// tracks reader leases and deferred fence-gated retirement for P13/P14/P16/P20.
class CompositeSlotTable2D {
public:
    CompositeSlotTable2D() noexcept = default;
    ~CompositeSlotTable2D() = default;
    CompositeSlotTable2D(const CompositeSlotTable2D&) = delete;
    CompositeSlotTable2D& operator=(const CompositeSlotTable2D&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t maxSlots = 64u) noexcept;
    void Reset() noexcept;
    void InvalidateEpoch(uint32_t deviceEpoch) noexcept;

    [[nodiscard]] Result<CompositeSlotIdentity2D> AcquireSlot(const CompositeSlotDesc2D& desc) noexcept;
    [[nodiscard]] Result<CompositeSlotIdentity2D> PublishPhysicalBacking(uint32_t slotId, uint64_t expectedGeneration,
                                                                         uint32_t deviceEpoch,
                                                                         rhi::TextureHandle colorTexture,
                                                                         rhi::TextureViewHandle colorView,
                                                                         uint64_t physicalAllocId,
                                                                         uint64_t newContentVersion) noexcept;
    [[nodiscard]] Result<CompositeSlotIdentity2D> ResizeSlot(uint32_t slotId, uint64_t expectedGeneration,
                                                             rhi::Extent2D newExtent, float newDpr) noexcept;
    [[nodiscard]] Result<void> AcquireReader(uint32_t slotId, uint64_t expectedGeneration,
                                             uint64_t expectedContentVersion) noexcept;
    [[nodiscard]] Result<void> ReleaseReader(uint32_t slotId, uint64_t expectedGeneration) noexcept;
    [[nodiscard]] Result<void> RequestRetire(uint32_t slotId, uint64_t expectedGeneration,
                                             rhi::SubmissionToken fenceToken) noexcept;
    // Reclaims slots whose pendingRetire is set, activeReaders == 0, and GPU fence is complete.
    [[nodiscard]] uint32_t PollRetirements(const rhi::IDevice& device) noexcept;

    [[nodiscard]] const CompositeSlotEntry2D* FindSlot(uint32_t slotId, uint64_t expectedGeneration = 0u) const noexcept;
    [[nodiscard]] bool CanBatchTogether(uint32_t slotIdA, uint32_t slotIdB) const noexcept;
    [[nodiscard]] size_t ActiveSlotCount() const noexcept;
    [[nodiscard]] size_t PendingRetireCount() const noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }

private:
    [[nodiscard]] CompositeSlotEntry2D* FindSlotMutable(uint32_t slotId) noexcept;
    [[nodiscard]] const CompositeSlotEntry2D* FindSlotConst(uint32_t slotId) const noexcept;

    Array<CompositeSlotEntry2D> m_slots;
    size_t m_maxSlots = 0u;
    uint32_t m_nextSlotId = 1u;
    uint64_t m_nextGeneration = 1u;
    uint64_t m_nextBindingSeq = 1u;
    bool m_initialized = false;
};

} // namespace nova::render
