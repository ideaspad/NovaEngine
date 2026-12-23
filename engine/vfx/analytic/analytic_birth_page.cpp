#include "analytic_birth_page.hpp"

#include <string.h>
#include <utility>

namespace nova::vfx::analytic {
namespace {

[[nodiscard]] Error MakePageError(ErrorCode code, const char* msg, uint32_t pos = 0u) noexcept {
    return Error{code, StringView("Vfx.AnalyticPage"), StringView(msg), pos};
}

// Overflow-safe byte range check: verifies offset <= capacity && count * elemSize <= capacity - offset.
[[nodiscard]] bool CheckByteSlice(uint64_t capacityBytes, uint64_t offsetBytes, uint64_t count,
                                  uint64_t elemBytes) noexcept {
    if (offsetBytes > capacityBytes) {
        return false;
    }
    if (elemBytes == 0u) {
        return true;
    }
    if (count > (capacityBytes - offsetBytes) / elemBytes) {
        return false;
    }
    return true;
}

template <typename T>
[[nodiscard]] bool FillArray(Array<T>& arr, size_t count, const T& value = T{}) noexcept {
    arr.Clear();
    if (count > arr.Capacity() && !arr.Reserve(count)) {
        return false;
    }
    for (size_t i = 0u; i < count; ++i) {
        if (!arr.TryPushBack(value)) {
            return false;
        }
    }
    return true;
}

template <typename T>
[[nodiscard]] bool EnsurePushCapacity(Array<T>& arr) noexcept {
    if (arr.Size() < arr.Capacity()) {
        return true;
    }
    const size_t nextCap = arr.Capacity() == 0u ? 8u : arr.Capacity() * 2u;
    return arr.Reserve(nextCap);
}

template <typename T>
void ShrinkArray(Array<T>& arr, size_t newSize) noexcept {
    while (arr.Size() > newSize) {
        arr.PopBack();
    }
}

} // namespace

Result<void> AnalyticBirthPagePool::Initialize(AllocatorContext allocator, uint32_t maxParticles,
                                               uint64_t initialDeviceGeneration) noexcept {
    if (!allocator.IsValid() || maxParticles == 0u || initialDeviceGeneration == 0u) {
        return Result<void>::Failure(
            MakePageError(ErrorCode::InvalidArgument, "invalid allocator, maxParticles, or device generation", 1u));
    }

    Array<AnalyticLogicalSlot> slots(allocator);
    Array<uint32_t> liveOrder(allocator);
    Array<AnalyticPhysicalPage> pages(allocator);
    if (!FillArray(slots, maxParticles) || !liveOrder.Reserve(maxParticles) || !pages.Reserve(4u)) {
        return Result<void>::Failure(
            MakePageError(ErrorCode::OutOfMemory, "failed to allocate analytic birth slot pool", 2u));
    }

    m_allocator = allocator;
    m_slots = std::move(slots);
    m_liveOrder = std::move(liveOrder);
    m_pages = std::move(pages);
    m_maxParticles = maxParticles;
    m_deviceGeneration = initialDeviceGeneration;
    m_nextMirrorVersion = 1u;
    m_nextBirthSeq = 0u;
    m_totalSpawned = 0u;
    m_totalExpired = 0u;
    m_droppedSpawns = 0u;
    m_initialized = true;
    return Result<void>::Success();
}

void AnalyticBirthPagePool::Reset() noexcept {
    m_slots.Reset();
    m_liveOrder.Reset();
    m_pages.Reset();
    m_maxParticles = 0u;
    m_deviceGeneration = 0u;
    m_nextMirrorVersion = 1u;
    m_nextBirthSeq = 0u;
    m_totalSpawned = 0u;
    m_totalExpired = 0u;
    m_droppedSpawns = 0u;
    m_initialized = false;
}

Result<uint32_t> AnalyticBirthPagePool::RegisterPhysicalPage(rhi::BufferHandle buffer, uint64_t bufferByteSize,
                                                             uint64_t baseByteOffset,
                                                             bool isCompactScratch) noexcept {
    if (!m_initialized) {
        return Result<uint32_t>::Failure(MakePageError(ErrorCode::InvalidState, "AnalyticBirthPagePool uninitialized", 1u));
    }
    if (!buffer.IsValid()) {
        return Result<uint32_t>::Failure(MakePageError(ErrorCode::InvalidHandle, "invalid birth page buffer handle", 2u));
    }
    if (!CheckByteSlice(bufferByteSize, baseByteOffset, m_maxParticles, kAnalyticBirthRecordBytes)) {
        return Result<uint32_t>::Failure(
            MakePageError(ErrorCode::InvalidArgument, "birth page buffer too small for maxParticles * 64 B", 3u));
    }

    AnalyticPhysicalPage page{};
    page.buffer = buffer;
    page.baseByteOffset = baseByteOffset;
    page.bufferByteSize = bufferByteSize;
    page.deviceGeneration = m_deviceGeneration;
    page.capacitySlots = m_maxParticles;
    page.isCompactScratch = isCompactScratch;
    page.valid = true;
    page.writtenSlotVersions = Array<uint64_t>(m_allocator);
    if (!FillArray<uint64_t>(page.writtenSlotVersions, m_maxParticles, 0u)) {
        return Result<uint32_t>::Failure(
            MakePageError(ErrorCode::OutOfMemory, "failed to allocate physical page version table", 4u));
    }

    const uint32_t idx = static_cast<uint32_t>(m_pages.Size());
    if (!EnsurePushCapacity(m_pages) || !m_pages.TryPushBack(std::move(page))) {
        return Result<uint32_t>::Failure(MakePageError(ErrorCode::OutOfMemory, "failed to push physical page", 5u));
    }
    return Result<uint32_t>::Success(idx);
}

Result<bool> AnalyticBirthPagePool::TrySpawn(const AnalyticBirthRecord& record, uint64_t birthStep,
                                             uint64_t lifetimeSteps, uint32_t& outSlotIndex,
                                             uint64_t& outBirthSeq) noexcept {
    outSlotIndex = 0u;
    outBirthSeq = 0u;
    if (!m_initialized) {
        return Result<bool>::Failure(MakePageError(ErrorCode::InvalidState, "AnalyticBirthPagePool uninitialized", 1u));
    }
    if (lifetimeSteps == 0u || lifetimeSteps > kAnalyticMaxLiveAgeSteps) {
        return Result<bool>::Failure(
            MakePageError(ErrorCode::InvalidArgument, "lifetimeSteps must be in 1..2^24", 2u));
    }
    if (birthStep > UINT64_MAX - lifetimeSteps) {
        return Result<bool>::Failure(MakePageError(ErrorCode::InvalidArgument, "expiryStep uint64 overflow", 3u));
    }

    // Acquire lowest unoccupied physical slot index (deterministic ascending order).
    uint32_t freeIdx = m_maxParticles;
    for (uint32_t i = 0u; i < m_maxParticles; ++i) {
        if (!m_slots[i].occupied) {
            freeIdx = i;
            break;
        }
    }
    if (freeIdx == m_maxParticles) {
        // Pool full: drop spawn without consuming birthSeq (vfx.md §3.1).
        ++m_droppedSpawns;
        return Result<bool>::Success(false);
    }

    const uint64_t seq = m_nextBirthSeq++;
    const uint64_t version = m_nextMirrorVersion++;

    AnalyticLogicalSlot& slot = m_slots[freeIdx];
    slot.occupied = true;
    ++slot.generation;
    slot.birthSeq = seq;
    slot.birthStep = birthStep;
    slot.expiryStep = birthStep + lifetimeSteps;
    slot.mirrorVersion = version;
    slot.record = record;
    slot.record.birthStepLo = static_cast<uint32_t>(birthStep & UINT64_C(0xFFFFFFFF));
    slot.record.birthSeqLo = static_cast<uint32_t>(seq & UINT64_C(0xFFFFFFFF));
    slot.record.birthSeqHi = static_cast<uint32_t>((seq >> 32u) & UINT64_C(0xFFFFFFFF));

    (void)m_liveOrder.TryPushBack(freeIdx);
    ++m_totalSpawned;

    outSlotIndex = freeIdx;
    outBirthSeq = seq;
    return Result<bool>::Success(true);
}

uint32_t AnalyticBirthPagePool::ExpireAtStep(uint64_t currentStep) noexcept {
    if (!m_initialized || m_liveOrder.IsEmpty()) {
        return 0u;
    }
    uint32_t expiredCount = 0u;
    size_t writeIdx = 0u;
    for (size_t i = 0u; i < m_liveOrder.Size(); ++i) {
        const uint32_t slotIdx = m_liveOrder[i];
        AnalyticLogicalSlot& slot = m_slots[slotIdx];
        const bool exceededAgeBound =
            (currentStep >= slot.birthStep) && ((currentStep - slot.birthStep) >= kAnalyticMaxLiveAgeSteps);
        if (!slot.occupied || currentStep >= slot.expiryStep || exceededAgeBound) {
            if (slot.occupied) {
                slot.occupied = false;
                ++expiredCount;
                ++m_totalExpired;
            }
        } else {
            m_liveOrder[writeIdx++] = slotIdx;
        }
    }
    ShrinkArray(m_liveOrder, writeIdx);
    return expiredCount;
}

bool AnalyticBirthPagePool::KillSlot(uint32_t slotIndex) noexcept {
    if (!m_initialized || slotIndex >= m_maxParticles || !m_slots[slotIndex].occupied) {
        return false;
    }
    m_slots[slotIndex].occupied = false;
    ++m_totalExpired;
    size_t writeIdx = 0u;
    for (size_t i = 0u; i < m_liveOrder.Size(); ++i) {
        if (m_liveOrder[i] != slotIndex) {
            m_liveOrder[writeIdx++] = m_liveOrder[i];
        }
    }
    ShrinkArray(m_liveOrder, writeIdx);
    return true;
}

void AnalyticBirthPagePool::ClearAllParticles() noexcept {
    for (uint32_t i = 0u; i < m_maxParticles; ++i) {
        m_slots[i].occupied = false;
    }
    m_liveOrder.Clear();
}

Result<void> AnalyticBirthPagePool::AcquireSnapshotReader(uint32_t pageIndex) noexcept {
    if (!m_initialized || pageIndex >= m_pages.Size()) {
        return Result<void>::Failure(MakePageError(ErrorCode::InvalidArgument, "invalid page index", pageIndex));
    }
    ++m_pages[pageIndex].activeSnapshotReaders;
    return Result<void>::Success();
}

Result<void> AnalyticBirthPagePool::ReleaseSnapshotReader(uint32_t pageIndex) noexcept {
    if (!m_initialized || pageIndex >= m_pages.Size() || m_pages[pageIndex].activeSnapshotReaders == 0u) {
        return Result<void>::Failure(MakePageError(ErrorCode::InvalidState, "no active snapshot reader on page", pageIndex));
    }
    --m_pages[pageIndex].activeSnapshotReaders;
    return Result<void>::Success();
}

Result<void> AnalyticBirthPagePool::MarkPageReadByFence(uint32_t pageIndex, uint64_t fenceValue) noexcept {
    if (!m_initialized || pageIndex >= m_pages.Size()) {
        return Result<void>::Failure(MakePageError(ErrorCode::InvalidArgument, "invalid page index", pageIndex));
    }
    if (fenceValue > m_pages[pageIndex].lastReadFenceValue) {
        m_pages[pageIndex].lastReadFenceValue = fenceValue;
    }
    return Result<void>::Success();
}

uint32_t AnalyticBirthPagePool::CountDirtySlotsForPage(const AnalyticPhysicalPage& page,
                                                       Span<const uint32_t> requiredSlots) const noexcept {
    uint32_t dirty = 0u;
    for (size_t i = 0u; i < requiredSlots.Size(); ++i) {
        const uint32_t s = requiredSlots[i];
        if (s < m_maxParticles && m_slots[s].occupied) {
            if (page.deviceGeneration != m_deviceGeneration ||
                page.writtenSlotVersions[s] != m_slots[s].mirrorVersion) {
                ++dirty;
            }
        }
    }
    return dirty;
}

Result<uint32_t> AnalyticBirthPagePool::SelectWritableBasePage(uint64_t completedFenceValue,
                                                               Span<const uint32_t> requiredSlots) const noexcept {
    if (!m_initialized) {
        return Result<uint32_t>::Failure(MakePageError(ErrorCode::InvalidState, "AnalyticBirthPagePool uninitialized", 1u));
    }
    uint32_t bestIdx = static_cast<uint32_t>(m_pages.Size());
    uint32_t bestDirty = UINT32_MAX;
    for (uint32_t i = 0u; i < m_pages.Size(); ++i) {
        const AnalyticPhysicalPage& page = m_pages[i];
        if (page.isCompactScratch || !page.IsWritable(completedFenceValue)) {
            continue;
        }
        const uint32_t dirty = CountDirtySlotsForPage(page, requiredSlots);
        if (dirty < bestDirty) {
            bestDirty = dirty;
            bestIdx = i;
        }
    }
    if (bestIdx == m_pages.Size()) {
        return Result<uint32_t>::Failure(
            MakePageError(ErrorCode::OutOfCapacity, "all base birth pages are in-flight or leased", 10u));
    }
    return Result<uint32_t>::Success(bestIdx);
}

Result<uint32_t> AnalyticBirthPagePool::SelectWritableCompactPage(uint64_t completedFenceValue) const noexcept {
    if (!m_initialized) {
        return Result<uint32_t>::Failure(MakePageError(ErrorCode::InvalidState, "AnalyticBirthPagePool uninitialized", 1u));
    }
    for (uint32_t i = 0u; i < m_pages.Size(); ++i) {
        if (m_pages[i].isCompactScratch && m_pages[i].IsWritable(completedFenceValue)) {
            return Result<uint32_t>::Success(i);
        }
    }
    return Result<uint32_t>::Failure(
        MakePageError(ErrorCode::OutOfCapacity, "no writable compact scratch page available", 11u));
}

Result<void> AnalyticBirthPagePool::PlanIncrementalUpload(uint32_t pageIndex, Span<const uint32_t> requiredSlots,
                                                          AnalyticUploadPlan& outPlan) const noexcept {
    outPlan.Clear();
    if (!m_initialized || pageIndex >= m_pages.Size()) {
        return Result<void>::Failure(MakePageError(ErrorCode::InvalidArgument, "invalid page index", pageIndex));
    }
    const AnalyticPhysicalPage& page = m_pages[pageIndex];
    if (!page.valid || !page.buffer.IsValid()) {
        return Result<void>::Failure(MakePageError(ErrorCode::InvalidState, "physical page invalid", pageIndex));
    }
    outPlan.pageIndex = pageIndex;
    outPlan.isCompactUpload = false;

    if (requiredSlots.IsEmpty()) {
        return Result<void>::Success();
    }

    // Build deterministic dirty slot bitmap in physical slot order 0..maxParticles-1.
    Array<uint8_t> dirtyFlags(m_allocator);
    if (!FillArray<uint8_t>(dirtyFlags, m_maxParticles, 0u)) {
        return Result<void>::Failure(MakePageError(ErrorCode::OutOfMemory, "dirty flag scratch alloc failed", 12u));
    }

    const bool genMismatch = (page.deviceGeneration != m_deviceGeneration);
    for (size_t i = 0u; i < requiredSlots.Size(); ++i) {
        const uint32_t s = requiredSlots[i];
        if (s >= m_maxParticles) {
            return Result<void>::Failure(MakePageError(ErrorCode::InvalidArgument, "required slot out of bounds", s));
        }
        if (!m_slots[s].occupied) {
            continue;
        }
        if (genMismatch || page.writtenSlotVersions[s] != m_slots[s].mirrorVersion) {
            dirtyFlags[s] = 1u;
        }
    }

    // Merge contiguous dirty slots into half-open byte intervals [first*64, (last+1)*64).
    uint32_t s = 0u;
    while (s < m_maxParticles) {
        if (dirtyFlags[s] == 0u) {
            ++s;
            continue;
        }
        const uint32_t first = s;
        while (s < m_maxParticles && dirtyFlags[s] != 0u) {
            if (!EnsurePushCapacity(outPlan.dirtySlots) || !outPlan.dirtySlots.TryPushBack(s)) {
                return Result<void>::Failure(MakePageError(ErrorCode::OutOfMemory, "dirtySlots push failed", s));
            }
            ++s;
        }
        const uint32_t count = s - first;
        const uint64_t relOffset = static_cast<uint64_t>(first) * kAnalyticBirthRecordBytes;
        const uint64_t byteSize = static_cast<uint64_t>(count) * kAnalyticBirthRecordBytes;
        if (!CheckByteSlice(page.bufferByteSize, page.baseByteOffset + relOffset, count, kAnalyticBirthRecordBytes)) {
            return Result<void>::Failure(
                MakePageError(ErrorCode::InvalidArgument, "dirty upload range exceeds physical page bounds", first));
        }
        AnalyticDirtyByteRange range{};
        range.firstSlot = first;
        range.slotCount = count;
        range.byteOffset = page.baseByteOffset + relOffset;
        range.byteSize = byteSize;
        if (!EnsurePushCapacity(outPlan.ranges) || !outPlan.ranges.TryPushBack(range)) {
            return Result<void>::Failure(MakePageError(ErrorCode::OutOfMemory, "dirty ranges push failed", first));
        }
        outPlan.totalUploadBytes += byteSize;
    }

    return Result<void>::Success();
}

Result<void> AnalyticBirthPagePool::ExecuteUploadToDevice(rhi::IDevice& device, const AnalyticUploadPlan& plan,
                                                          uint64_t completedFenceValue) noexcept {
    if (!m_initialized || plan.pageIndex >= m_pages.Size()) {
        return Result<void>::Failure(MakePageError(ErrorCode::InvalidArgument, "invalid upload plan page index", 1u));
    }
    AnalyticPhysicalPage& page = m_pages[plan.pageIndex];
    if (!page.IsWritable(completedFenceValue)) {
        return Result<void>::Failure(
            MakePageError(ErrorCode::InvalidState, "refusing write to in-flight or reader-leased birth page", plan.pageIndex));
    }
    if (plan.ranges.IsEmpty()) {
        return Result<void>::Success();
    }

    // Gather contiguous records per range and write to RHI buffer.
    Array<AnalyticBirthRecord> staging(m_allocator);
    for (size_t r = 0u; r < plan.ranges.Size(); ++r) {
        const AnalyticDirtyByteRange& range = plan.ranges[r];
        if (!CheckByteSlice(page.bufferByteSize, range.byteOffset, range.slotCount, kAnalyticBirthRecordBytes)) {
            return Result<void>::Failure(
                MakePageError(ErrorCode::InvalidArgument, "upload range exceeds page buffer bounds", range.firstSlot));
        }
        staging.Clear();
        if (range.slotCount > staging.Capacity() && !staging.Reserve(range.slotCount)) {
            return Result<void>::Failure(MakePageError(ErrorCode::OutOfMemory, "staging reserve failed", range.firstSlot));
        }
        for (uint32_t k = 0u; k < range.slotCount; ++k) {
            (void)staging.TryPushBack(m_slots[range.firstSlot + k].record);
        }
        const Span<const rhi::u8> bytes(reinterpret_cast<const rhi::u8*>(staging.Data()),
                                        static_cast<size_t>(range.byteSize));
        const Result<void> writeRes = device.WriteBuffer(page.buffer, range.byteOffset, bytes);
        if (writeRes.IsErr()) {
            // Mark all touched ranges up through this failed range as unknown (version 0) so retry refills from mirror.
            for (size_t prev = 0u; prev <= r; ++prev) {
                const AnalyticDirtyByteRange& touched = plan.ranges[prev];
                for (uint32_t k = 0u; k < touched.slotCount; ++k) {
                    page.writtenSlotVersions[touched.firstSlot + k] = 0u;
                }
            }
            return writeRes;
        }
    }
    return Result<void>::Success();
}

Result<void> AnalyticBirthPagePool::CommitUploadedVersions(const AnalyticUploadPlan& plan,
                                                           uint64_t readFenceValue) noexcept {
    if (!m_initialized || plan.pageIndex >= m_pages.Size()) {
        return Result<void>::Failure(MakePageError(ErrorCode::InvalidArgument, "invalid commit page index", 1u));
    }
    AnalyticPhysicalPage& page = m_pages[plan.pageIndex];
    if (page.deviceGeneration != m_deviceGeneration) {
        for (uint32_t i = 0u; i < m_maxParticles; ++i) {
            page.writtenSlotVersions[i] = 0u;
        }
        page.deviceGeneration = m_deviceGeneration;
    }
    for (size_t i = 0u; i < plan.dirtySlots.Size(); ++i) {
        const uint32_t s = plan.dirtySlots[i];
        if (s < m_maxParticles && m_slots[s].occupied) {
            page.writtenSlotVersions[s] = m_slots[s].mirrorVersion;
        }
    }
    if (readFenceValue > page.lastReadFenceValue) {
        page.lastReadFenceValue = readFenceValue;
    }
    return Result<void>::Success();
}

void AnalyticBirthPagePool::MarkRangeUnknown(uint32_t pageIndex, Span<const uint32_t> slots) noexcept {
    if (!m_initialized || pageIndex >= m_pages.Size()) {
        return;
    }
    AnalyticPhysicalPage& page = m_pages[pageIndex];
    for (size_t i = 0u; i < slots.Size(); ++i) {
        if (slots[i] < m_maxParticles) {
            page.writtenSlotVersions[slots[i]] = 0u;
        }
    }
}

Result<void> AnalyticBirthPagePool::BuildDrawSegments(uint32_t basePageIndex,
                                                      Span<const uint32_t> visibleOrderedSlots,
                                                      Span<const uint32_t> batchStateKeys,
                                                      uint32_t maxSegmentsBudget, uint64_t completedFenceValue,
                                                      AnalyticSegmentPlan& outPlan) const noexcept {
    outPlan.Clear();
    if (!m_initialized || basePageIndex >= m_pages.Size()) {
        return Result<void>::Failure(MakePageError(ErrorCode::InvalidArgument, "invalid base page index", basePageIndex));
    }
    const AnalyticPhysicalPage& basePage = m_pages[basePageIndex];
    if (!basePage.valid || !basePage.buffer.IsValid()) {
        return Result<void>::Failure(MakePageError(ErrorCode::InvalidState, "base page invalid", basePageIndex));
    }
    if (!batchStateKeys.IsEmpty() && batchStateKeys.Size() != visibleOrderedSlots.Size()) {
        return Result<void>::Failure(
            MakePageError(ErrorCode::InvalidArgument, "batchStateKeys size must match visibleOrderedSlots", 2u));
    }
    if (visibleOrderedSlots.IsEmpty()) {
        return Result<void>::Success();
    }

    auto stateKeyAt = [&](size_t idx) noexcept -> uint32_t {
        return batchStateKeys.IsEmpty() ? 0u : batchStateKeys[idx];
    };

    // 1. Build order-preserving segments directly on basePage.
    size_t i = 0u;
    while (i < visibleOrderedSlots.Size()) {
        const uint32_t firstSlot = visibleOrderedSlots[i];
        const uint32_t stateKey = stateKeyAt(i);
        if (firstSlot >= m_maxParticles || !m_slots[firstSlot].occupied) {
            return Result<void>::Failure(
                MakePageError(ErrorCode::InvalidArgument, "visible slot invalid or unoccupied", firstSlot));
        }
        uint32_t runLen = 1u;
        while (i + runLen < visibleOrderedSlots.Size()) {
            const uint32_t nextSlot = visibleOrderedSlots[i + runLen];
            const uint32_t nextState = stateKeyAt(i + runLen);
            if (nextSlot >= m_maxParticles || !m_slots[nextSlot].occupied) {
                return Result<void>::Failure(
                    MakePageError(ErrorCode::InvalidArgument, "visible slot invalid or unoccupied", nextSlot));
            }
            if (nextSlot == firstSlot + runLen && nextState == stateKey) {
                ++runLen;
            } else {
                break;
            }
        }
        const uint64_t segOffset = basePage.baseByteOffset + static_cast<uint64_t>(firstSlot) * kAnalyticBirthRecordBytes;
        if (!CheckByteSlice(basePage.bufferByteSize, segOffset, runLen, kAnalyticBirthRecordBytes)) {
            return Result<void>::Failure(
                MakePageError(ErrorCode::InvalidArgument, "draw segment exceeds birth page bounds", firstSlot));
        }
        AnalyticDrawSegment seg{};
        seg.pageIndex = basePageIndex;
        seg.birthBuffer = basePage.buffer;
        seg.firstSlot = firstSlot;
        seg.instanceCount = runLen;
        seg.byteOffset = segOffset;
        seg.batchStateKey = stateKey;
        seg.usesCompactPage = false;
        if (!EnsurePushCapacity(outPlan.segments) || !outPlan.segments.TryPushBack(seg)) {
            return Result<void>::Failure(MakePageError(ErrorCode::OutOfMemory, "segment push failed", firstSlot));
        }
        outPlan.totalInstances += runLen;
        i += runLen;
    }

    // 2. If segment count fits budget (or budget == 0 meaning unbounded), return direct segments.
    if (maxSegmentsBudget == 0u || outPlan.segments.Size() <= maxSegmentsBudget) {
        return Result<void>::Success();
    }

    // 3. Fragmentation exceeded budget: compact 64 B birth records in visible order into a writable scratch page.
    //    State/material/clip boundaries still split segments; base page written versions are NOT modified.
    const Result<uint32_t> compactIdxRes = SelectWritableCompactPage(completedFenceValue);
    if (compactIdxRes.IsErr()) {
        return Result<void>::Failure(compactIdxRes.GetError());
    }
    const uint32_t compactIdx = compactIdxRes.Value();
    const AnalyticPhysicalPage& compactPage = m_pages[compactIdx];
    const uint32_t visibleCount = static_cast<uint32_t>(visibleOrderedSlots.Size());
    if (!CheckByteSlice(compactPage.bufferByteSize, compactPage.baseByteOffset, visibleCount,
                        kAnalyticBirthRecordBytes)) {
        return Result<void>::Failure(
            MakePageError(ErrorCode::OutOfCapacity, "compact scratch page too small for visible instances", visibleCount));
    }

    outPlan.segments.Clear();
    outPlan.compactRecords.Clear();
    outPlan.compactSourceSlots.Clear();
    if (!outPlan.compactRecords.Reserve(visibleCount) || !outPlan.compactSourceSlots.Reserve(visibleCount)) {
        return Result<void>::Failure(MakePageError(ErrorCode::OutOfMemory, "compact buffer reserve failed", visibleCount));
    }

    for (uint32_t k = 0u; k < visibleCount; ++k) {
        const uint32_t srcSlot = visibleOrderedSlots[k];
        (void)outPlan.compactRecords.TryPushBack(m_slots[srcSlot].record);
        (void)outPlan.compactSourceSlots.TryPushBack(srcSlot);
    }

    uint32_t pos = 0u;
    while (pos < visibleCount) {
        const uint32_t stateKey = stateKeyAt(pos);
        uint32_t runLen = 1u;
        while (pos + runLen < visibleCount && stateKeyAt(pos + runLen) == stateKey) {
            ++runLen;
        }
        AnalyticDrawSegment seg{};
        seg.pageIndex = compactIdx;
        seg.birthBuffer = compactPage.buffer;
        seg.firstSlot = pos;
        seg.instanceCount = runLen;
        seg.byteOffset = compactPage.baseByteOffset + static_cast<uint64_t>(pos) * kAnalyticBirthRecordBytes;
        seg.batchStateKey = stateKey;
        seg.usesCompactPage = true;
        if (!EnsurePushCapacity(outPlan.segments) || !outPlan.segments.TryPushBack(seg)) {
            return Result<void>::Failure(MakePageError(ErrorCode::OutOfMemory, "compact segment push failed", pos));
        }
        pos += runLen;
    }

    if (outPlan.segments.Size() > maxSegmentsBudget) {
        return Result<void>::Failure(MakePageError(
            ErrorCode::OutOfCapacity, "even after compaction, material/clip breaks exceed maxSegmentsBudget",
            static_cast<uint32_t>(outPlan.segments.Size())));
    }

    outPlan.compactPageIndex = compactIdx;
    outPlan.compactUploadBytes = static_cast<uint64_t>(visibleCount) * kAnalyticBirthRecordBytes;
    outPlan.usedCompaction = true;
    return Result<void>::Success();
}

Result<void> AnalyticBirthPagePool::ExecuteCompactUploadToDevice(rhi::IDevice& device,
                                                                 const AnalyticSegmentPlan& plan,
                                                                 uint64_t completedFenceValue) noexcept {
    if (!plan.usedCompaction || plan.compactRecords.IsEmpty()) {
        return Result<void>::Success();
    }
    if (!m_initialized || plan.compactPageIndex >= m_pages.Size()) {
        return Result<void>::Failure(MakePageError(ErrorCode::InvalidArgument, "invalid compact page index", 1u));
    }
    AnalyticPhysicalPage& page = m_pages[plan.compactPageIndex];
    if (!page.IsWritable(completedFenceValue)) {
        return Result<void>::Failure(
            MakePageError(ErrorCode::InvalidState, "compact scratch page is in-flight or leased", plan.compactPageIndex));
    }
    const Span<const rhi::u8> bytes(reinterpret_cast<const rhi::u8*>(plan.compactRecords.Data()),
                                    static_cast<size_t>(plan.compactUploadBytes));
    return device.WriteBuffer(page.buffer, page.baseByteOffset, bytes);
}

Result<AnalyticDrawSegment> AnalyticBirthPagePool::BuildSharedCompactSubRange(
    const AnalyticSegmentPlan& primaryCompactPlan, Span<const uint32_t> secondaryVisibleSlots,
    uint32_t batchStateKey) const noexcept {
    if (!m_initialized || !primaryCompactPlan.usedCompaction || primaryCompactPlan.compactPageIndex >= m_pages.Size()) {
        return Result<AnalyticDrawSegment>::Failure(
            MakePageError(ErrorCode::InvalidState, "primary plan did not produce a compact page", 1u));
    }
    if (secondaryVisibleSlots.IsEmpty()) {
        return Result<AnalyticDrawSegment>::Success(AnalyticDrawSegment{});
    }
    const Span<const uint32_t> src = primaryCompactPlan.compactSourceSlots.AsSpan();
    if (secondaryVisibleSlots.Size() > src.Size()) {
        return Result<AnalyticDrawSegment>::Failure(
            MakePageError(ErrorCode::InvalidArgument, "secondary visible slots exceed compact page", 2u));
    }

    // Locate contiguous match of secondaryVisibleSlots inside primary compactSourceSlots.
    for (size_t start = 0u; start + secondaryVisibleSlots.Size() <= src.Size(); ++start) {
        bool match = true;
        for (size_t k = 0u; k < secondaryVisibleSlots.Size(); ++k) {
            if (src[start + k] != secondaryVisibleSlots[k]) {
                match = false;
                break;
            }
        }
        if (match) {
            const AnalyticPhysicalPage& page = m_pages[primaryCompactPlan.compactPageIndex];
            AnalyticDrawSegment seg{};
            seg.pageIndex = primaryCompactPlan.compactPageIndex;
            seg.birthBuffer = page.buffer;
            seg.firstSlot = static_cast<uint32_t>(start);
            seg.instanceCount = static_cast<uint32_t>(secondaryVisibleSlots.Size());
            seg.byteOffset = page.baseByteOffset + static_cast<uint64_t>(start) * kAnalyticBirthRecordBytes;
            seg.batchStateKey = batchStateKey;
            seg.usesCompactPage = true;
            return Result<AnalyticDrawSegment>::Success(seg);
        }
    }
    return Result<AnalyticDrawSegment>::Failure(
        MakePageError(ErrorCode::InvalidArgument, "secondary visible slots are not contiguous in compact page", 3u));
}

void AnalyticBirthPagePool::InvalidateDeviceGeneration(uint64_t nextDeviceGeneration) noexcept {
    if (nextDeviceGeneration > m_deviceGeneration) {
        m_deviceGeneration = nextDeviceGeneration;
    } else {
        ++m_deviceGeneration;
    }
    for (size_t p = 0u; p < m_pages.Size(); ++p) {
        m_pages[p].lastReadFenceValue = 0u;
        m_pages[p].activeSnapshotReaders = 0u;
        for (size_t s = 0u; s < m_pages[p].writtenSlotVersions.Size(); ++s) {
            m_pages[p].writtenSlotVersions[s] = 0u;
        }
    }
}

Result<void> AnalyticBirthPagePool::RebindPhysicalPageBuffer(uint32_t pageIndex, rhi::BufferHandle newBuffer,
                                                             uint64_t bufferByteSize,
                                                             uint64_t baseByteOffset) noexcept {
    if (!m_initialized || pageIndex >= m_pages.Size()) {
        return Result<void>::Failure(MakePageError(ErrorCode::InvalidArgument, "invalid page index", pageIndex));
    }
    if (!newBuffer.IsValid()) {
        return Result<void>::Failure(MakePageError(ErrorCode::InvalidHandle, "invalid rebound buffer handle", pageIndex));
    }
    if (!CheckByteSlice(bufferByteSize, baseByteOffset, m_maxParticles, kAnalyticBirthRecordBytes)) {
        return Result<void>::Failure(
            MakePageError(ErrorCode::InvalidArgument, "rebound buffer too small for maxParticles * 64 B", pageIndex));
    }
    AnalyticPhysicalPage& page = m_pages[pageIndex];
    page.buffer = newBuffer;
    page.baseByteOffset = baseByteOffset;
    page.bufferByteSize = bufferByteSize;
    page.deviceGeneration = m_deviceGeneration;
    page.lastReadFenceValue = 0u;
    page.activeSnapshotReaders = 0u;
    page.valid = true;
    for (size_t s = 0u; s < page.writtenSlotVersions.Size(); ++s) {
        page.writtenSlotVersions[s] = 0u;
    }
    return Result<void>::Success();
}

} // namespace nova::vfx::analytic
