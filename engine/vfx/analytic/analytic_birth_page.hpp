#pragma once

#include <stddef.h>
#include <stdint.h>

#include "analytic_types.hpp"
#include "device/device.hpp"
#include "device/handles.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::vfx::analytic {

// Half-open byte range [byteOffset, byteOffset + byteSize) for coalesced birth-page upload.
struct AnalyticDirtyByteRange {
    uint32_t firstSlot = 0u;
    uint32_t slotCount = 0u;
    uint64_t byteOffset = 0u;
    uint64_t byteSize = 0u;
};

// One contiguous indexed-instanced draw segment referencing a physical birth page.
struct AnalyticDrawSegment {
    uint32_t pageIndex = 0u;
    rhi::BufferHandle birthBuffer{};
    uint32_t firstSlot = 0u;
    uint32_t instanceCount = 0u;
    uint64_t byteOffset = 0u;
    uint32_t batchStateKey = 0u;
    bool usesCompactPage = false;
};

struct AnalyticUploadPlan {
    uint32_t pageIndex = 0u;
    Array<AnalyticDirtyByteRange> ranges;
    Array<uint32_t> dirtySlots;
    uint64_t totalUploadBytes = 0u;
    bool isCompactUpload = false;

    AnalyticUploadPlan() noexcept = default;
    explicit AnalyticUploadPlan(AllocatorContext allocator) noexcept : ranges(allocator), dirtySlots(allocator) {}
    ~AnalyticUploadPlan() = default;
    AnalyticUploadPlan(const AnalyticUploadPlan&) = delete;
    AnalyticUploadPlan& operator=(const AnalyticUploadPlan&) = delete;
    AnalyticUploadPlan(AnalyticUploadPlan&&) noexcept = default;
    AnalyticUploadPlan& operator=(AnalyticUploadPlan&&) noexcept = default;

    void Clear() noexcept {
        ranges.Clear();
        dirtySlots.Clear();
        totalUploadBytes = 0u;
        isCompactUpload = false;
    }
};

struct AnalyticSegmentPlan {
    Array<AnalyticDrawSegment> segments;
    Array<AnalyticBirthRecord> compactRecords;
    Array<uint32_t> compactSourceSlots;
    uint32_t compactPageIndex = 0u;
    uint32_t totalInstances = 0u;
    uint64_t compactUploadBytes = 0u;
    bool usedCompaction = false;

    AnalyticSegmentPlan() noexcept = default;
    explicit AnalyticSegmentPlan(AllocatorContext allocator) noexcept
        : segments(allocator), compactRecords(allocator), compactSourceSlots(allocator) {}
    ~AnalyticSegmentPlan() = default;
    AnalyticSegmentPlan(const AnalyticSegmentPlan&) = delete;
    AnalyticSegmentPlan& operator=(const AnalyticSegmentPlan&) = delete;
    AnalyticSegmentPlan(AnalyticSegmentPlan&&) noexcept = default;
    AnalyticSegmentPlan& operator=(AnalyticSegmentPlan&&) noexcept = default;

    void Clear() noexcept {
        segments.Clear();
        compactRecords.Clear();
        compactSourceSlots.Clear();
        compactPageIndex = 0u;
        totalInstances = 0u;
        compactUploadBytes = 0u;
        usedCompaction = false;
    }
};

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324) // structure padded due to alignas(16) on AnalyticBirthRecord
#endif
struct AnalyticLogicalSlot {
    bool occupied = false;
    uint32_t generation = 0u;
    uint64_t birthSeq = 0u;
    uint64_t birthStep = 0u;
    uint64_t expiryStep = 0u;
    uint64_t mirrorVersion = 0u;
    AnalyticBirthRecord record{};
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

struct AnalyticPhysicalPage {
    rhi::BufferHandle buffer{};
    uint64_t baseByteOffset = 0u;
    uint64_t bufferByteSize = 0u;
    uint64_t deviceGeneration = 0u;
    uint32_t capacitySlots = 0u;
    uint64_t lastReadFenceValue = 0u;
    uint32_t activeSnapshotReaders = 0u;
    bool isCompactScratch = false;
    bool valid = false;
    Array<uint64_t> writtenSlotVersions;

    AnalyticPhysicalPage() noexcept = default;
    ~AnalyticPhysicalPage() = default;
    AnalyticPhysicalPage(const AnalyticPhysicalPage&) = delete;
    AnalyticPhysicalPage& operator=(const AnalyticPhysicalPage&) = delete;
    AnalyticPhysicalPage(AnalyticPhysicalPage&&) noexcept = default;
    AnalyticPhysicalPage& operator=(AnalyticPhysicalPage&&) noexcept = default;

    [[nodiscard]] bool IsWritable(uint64_t completedFenceValue) const noexcept {
        if (!valid || !buffer.IsValid() || activeSnapshotReaders > 0u) {
            return false;
        }
        return lastReadFenceValue == 0u || completedFenceValue >= lastReadFenceValue;
    }
};

// Bounded logical birth-slot mirror + fence-gated physical page pool + coalesced dirty uploader +
// order-preserving segment builder with compact scratch-page fallback (particle-analytic.md §4.1 & §4.2).
class AnalyticBirthPagePool {
public:
    AnalyticBirthPagePool() noexcept = default;
    ~AnalyticBirthPagePool() = default;
    AnalyticBirthPagePool(const AnalyticBirthPagePool&) = delete;
    AnalyticBirthPagePool& operator=(const AnalyticBirthPagePool&) = delete;
    AnalyticBirthPagePool(AnalyticBirthPagePool&&) noexcept = default;
    AnalyticBirthPagePool& operator=(AnalyticBirthPagePool&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, uint32_t maxParticles,
                                          uint64_t initialDeviceGeneration = 1u) noexcept;
    void Reset() noexcept;

    // Register a physical GPU vertex buffer as a base page or temporary compact scratch page.
    [[nodiscard]] Result<uint32_t> RegisterPhysicalPage(rhi::BufferHandle buffer, uint64_t bufferByteSize,
                                                        uint64_t baseByteOffset = 0u,
                                                        bool isCompactScratch = false) noexcept;

    // Logical slot lifecycle: ascending free-slot reuse, strict birth-order live list, expiry cleanup.
    // Full-pool spawn increments droppedSpawns without consuming birthSeq.
    [[nodiscard]] Result<bool> TrySpawn(const AnalyticBirthRecord& record, uint64_t birthStep,
                                        uint64_t lifetimeSteps, uint32_t& outSlotIndex,
                                        uint64_t& outBirthSeq) noexcept;
    [[nodiscard]] uint32_t ExpireAtStep(uint64_t currentStep) noexcept;
    [[nodiscard]] bool KillSlot(uint32_t slotIndex) noexcept;
    void ClearAllParticles() noexcept;

    // Fence & reader lease management: prevents overwriting pages still read by GPU or snapshots.
    [[nodiscard]] Result<void> AcquireSnapshotReader(uint32_t pageIndex) noexcept;
    [[nodiscard]] Result<void> ReleaseSnapshotReader(uint32_t pageIndex) noexcept;
    [[nodiscard]] Result<void> MarkPageReadByFence(uint32_t pageIndex, uint64_t fenceValue) noexcept;
    [[nodiscard]] Result<uint32_t> SelectWritableBasePage(uint64_t completedFenceValue,
                                                          Span<const uint32_t> requiredSlots) const noexcept;
    [[nodiscard]] Result<uint32_t> SelectWritableCompactPage(uint64_t completedFenceValue) const noexcept;

    // Incremental dirty-range planning, RHI upload with failure rollback, and atomic version commit.
    [[nodiscard]] Result<void> PlanIncrementalUpload(uint32_t pageIndex, Span<const uint32_t> requiredSlots,
                                                     AnalyticUploadPlan& outPlan) const noexcept;
    [[nodiscard]] Result<void> ExecuteUploadToDevice(rhi::IDevice& device, const AnalyticUploadPlan& plan,
                                                     uint64_t completedFenceValue) noexcept;
    [[nodiscard]] Result<void> CommitUploadedVersions(const AnalyticUploadPlan& plan,
                                                      uint64_t readFenceValue = 0u) noexcept;
    void MarkRangeUnknown(uint32_t pageIndex, Span<const uint32_t> slots) noexcept;

    // Order-preserving segment building with optional fragmentation-budget compaction to a scratch page.
    // If batchStateKeys is empty, all visible slots share batch state key 0.
    // Compaction copies ONLY 64-byte birth records and never modifies base-page written versions.
    [[nodiscard]] Result<void> BuildDrawSegments(uint32_t basePageIndex, Span<const uint32_t> visibleOrderedSlots,
                                                 Span<const uint32_t> batchStateKeys, uint32_t maxSegmentsBudget,
                                                 uint64_t completedFenceValue,
                                                 AnalyticSegmentPlan& outPlan) const noexcept;
    [[nodiscard]] Result<void> ExecuteCompactUploadToDevice(rhi::IDevice& device,
                                                            const AnalyticSegmentPlan& plan,
                                                            uint64_t completedFenceValue) noexcept;

    // Helper for a second viewport to read a contiguous subset from an already-uploaded compact page
    // while acquiring a shared reader lease.
    [[nodiscard]] Result<AnalyticDrawSegment> BuildSharedCompactSubRange(
        const AnalyticSegmentPlan& primaryCompactPlan, Span<const uint32_t> secondaryVisibleSlots,
        uint32_t batchStateKey = 0u) const noexcept;

    // Device loss & recovery: invalidates all physical page versions; next commit re-uploads live slots.
    void InvalidateDeviceGeneration(uint64_t nextDeviceGeneration) noexcept;
    [[nodiscard]] Result<void> RebindPhysicalPageBuffer(uint32_t pageIndex, rhi::BufferHandle newBuffer,
                                                        uint64_t bufferByteSize, uint64_t baseByteOffset = 0u) noexcept;

    // Inspection accessors.
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] uint32_t MaxParticles() const noexcept { return m_maxParticles; }
    [[nodiscard]] uint32_t AliveCount() const noexcept { return static_cast<uint32_t>(m_liveOrder.Size()); }
    [[nodiscard]] uint32_t FreeSlotCount() const noexcept {
        return m_maxParticles >= AliveCount() ? (m_maxParticles - AliveCount()) : 0u;
    }
    [[nodiscard]] Span<const uint32_t> LiveSlotsInBirthOrder() const noexcept { return m_liveOrder.AsSpan(); }
    [[nodiscard]] Span<const AnalyticLogicalSlot> LogicalSlots() const noexcept { return m_slots.AsSpan(); }
    [[nodiscard]] const AnalyticPhysicalPage* TryGetPage(uint32_t pageIndex) const noexcept {
        return pageIndex < m_pages.Size() ? &m_pages[pageIndex] : nullptr;
    }
    [[nodiscard]] uint32_t PageCount() const noexcept { return static_cast<uint32_t>(m_pages.Size()); }
    [[nodiscard]] uint64_t DeviceGeneration() const noexcept { return m_deviceGeneration; }
    [[nodiscard]] uint64_t NextBirthSeq() const noexcept { return m_nextBirthSeq; }
    [[nodiscard]] uint64_t TotalSpawned() const noexcept { return m_totalSpawned; }
    [[nodiscard]] uint64_t TotalExpired() const noexcept { return m_totalExpired; }
    [[nodiscard]] uint64_t DroppedSpawns() const noexcept { return m_droppedSpawns; }

private:
    [[nodiscard]] uint32_t CountDirtySlotsForPage(const AnalyticPhysicalPage& page,
                                                  Span<const uint32_t> requiredSlots) const noexcept;

    AllocatorContext m_allocator{};
    Array<AnalyticLogicalSlot> m_slots;
    Array<uint32_t> m_liveOrder;
    Array<AnalyticPhysicalPage> m_pages;
    uint32_t m_maxParticles = 0u;
    uint64_t m_deviceGeneration = 1u;
    uint64_t m_nextMirrorVersion = 1u;
    uint64_t m_nextBirthSeq = 0u;
    uint64_t m_totalSpawned = 0u;
    uint64_t m_totalExpired = 0u;
    uint64_t m_droppedSpawns = 0u;
    bool m_initialized = false;
};

} // namespace nova::vfx::analytic
