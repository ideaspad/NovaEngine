#pragma once

#include <limits>
#include <stddef.h>
#include <stdint.h>

#include "memory_accounting.hpp"
#include "tracked_memory_session.hpp"

namespace nova {

// Power-of-two size-class buckets for zero-allocation residency attribution.
// Bucket boundaries: <=64B, <=256B, <=1KB, <=4KB, <=16KB, <=64KB, <=256KB, >256KB.
enum class AllocationSizeBucket : uint8_t {
    UpTo64B = 0,
    UpTo256B = 1,
    UpTo1KB = 2,
    UpTo4KB = 3,
    UpTo16KB = 4,
    UpTo64KB = 5,
    UpTo256KB = 6,
    Over256KB = 7,
    Count = 8,
};

struct AllocationSizeBucketStats {
    uint64_t activeBytes = 0;
    uint64_t peakActiveBytes = 0;
    uint64_t liveAllocations = 0;
    uint64_t peakLiveAllocations = 0;
    uint64_t totalAllocOps = 0;
    uint64_t totalFreeOps = 0;
};

// Fixed-capacity, zero-allocation size-class histogram.
// Checked arithmetic rejects overflow/underflow without mutating existing state.
// High-watermarks persist after frees until explicitly Reset().
struct AllocationSizeHistogram {
    static constexpr size_t kBucketCount = static_cast<size_t>(AllocationSizeBucket::Count);
    static constexpr uint64_t kBucketUpperBounds[kBucketCount - 1] = {
        UINT64_C(64),
        UINT64_C(256),
        UINT64_C(1024),
        UINT64_C(4096),
        UINT64_C(16384),
        UINT64_C(65536),
        UINT64_C(262144),
    };

    AllocationSizeBucketStats buckets[kBucketCount]{};

    [[nodiscard]] static constexpr size_t BucketIndexForSize(uint64_t sizeBytes) noexcept {
        if (sizeBytes <= UINT64_C(64)) {
            return static_cast<size_t>(AllocationSizeBucket::UpTo64B);
        }
        if (sizeBytes <= UINT64_C(256)) {
            return static_cast<size_t>(AllocationSizeBucket::UpTo256B);
        }
        if (sizeBytes <= UINT64_C(1024)) {
            return static_cast<size_t>(AllocationSizeBucket::UpTo1KB);
        }
        if (sizeBytes <= UINT64_C(4096)) {
            return static_cast<size_t>(AllocationSizeBucket::UpTo4KB);
        }
        if (sizeBytes <= UINT64_C(16384)) {
            return static_cast<size_t>(AllocationSizeBucket::UpTo16KB);
        }
        if (sizeBytes <= UINT64_C(65536)) {
            return static_cast<size_t>(AllocationSizeBucket::UpTo64KB);
        }
        if (sizeBytes <= UINT64_C(262144)) {
            return static_cast<size_t>(AllocationSizeBucket::UpTo256KB);
        }
        return static_cast<size_t>(AllocationSizeBucket::Over256KB);
    }

    [[nodiscard]] static constexpr const char* BucketLabel(size_t index) noexcept {
        switch (index) {
        case 0:
            return "<=64B";
        case 1:
            return "<=256B";
        case 2:
            return "<=1KB";
        case 3:
            return "<=4KB";
        case 4:
            return "<=16KB";
        case 5:
            return "<=64KB";
        case 6:
            return "<=256KB";
        case 7:
            return ">256KB";
        default:
            return "";
        }
    }

    [[nodiscard]] static constexpr const char* BucketLabel(AllocationSizeBucket bucket) noexcept {
        return BucketLabel(static_cast<size_t>(bucket));
    }

    [[nodiscard]] bool CanRecordAllocate(uint64_t sizeBytes) const noexcept {
        const AllocationSizeBucketStats& stats = buckets[BucketIndexForSize(sizeBytes)];
        return sizeBytes <= std::numeric_limits<uint64_t>::max() - stats.activeBytes &&
               stats.liveAllocations != std::numeric_limits<uint64_t>::max() &&
               stats.totalAllocOps != std::numeric_limits<uint64_t>::max();
    }

    [[nodiscard]] bool CanRecordFree(uint64_t sizeBytes) const noexcept {
        const AllocationSizeBucketStats& stats = buckets[BucketIndexForSize(sizeBytes)];
        return stats.activeBytes >= sizeBytes && stats.liveAllocations > 0u &&
               stats.totalFreeOps != std::numeric_limits<uint64_t>::max();
    }

    [[nodiscard]] bool RecordAllocate(uint64_t sizeBytes) noexcept {
        if (!CanRecordAllocate(sizeBytes)) {
            return false;
        }
        AllocationSizeBucketStats& stats = buckets[BucketIndexForSize(sizeBytes)];
        stats.activeBytes += sizeBytes;
        ++stats.liveAllocations;
        ++stats.totalAllocOps;
        if (stats.activeBytes > stats.peakActiveBytes) {
            stats.peakActiveBytes = stats.activeBytes;
        }
        if (stats.liveAllocations > stats.peakLiveAllocations) {
            stats.peakLiveAllocations = stats.liveAllocations;
        }
        return true;
    }

    [[nodiscard]] bool RecordFree(uint64_t sizeBytes) noexcept {
        if (!CanRecordFree(sizeBytes)) {
            return false;
        }
        AllocationSizeBucketStats& stats = buckets[BucketIndexForSize(sizeBytes)];
        stats.activeBytes -= sizeBytes;
        --stats.liveAllocations;
        ++stats.totalFreeOps;
        return true;
    }

    [[nodiscard]] const AllocationSizeBucketStats& Bucket(size_t index) const noexcept {
        static constexpr AllocationSizeBucketStats kEmpty{};
        return index < kBucketCount ? buckets[index] : kEmpty;
    }

    [[nodiscard]] const AllocationSizeBucketStats& Bucket(AllocationSizeBucket bucket) const noexcept {
        return Bucket(static_cast<size_t>(bucket));
    }

    [[nodiscard]] uint64_t TotalActiveBytes() const noexcept {
        uint64_t total = 0;
        for (size_t i = 0; i < kBucketCount; ++i) {
            total += buckets[i].activeBytes;
        }
        return total;
    }

    [[nodiscard]] uint64_t TotalLiveAllocations() const noexcept {
        uint64_t total = 0;
        for (size_t i = 0; i < kBucketCount; ++i) {
            total += buckets[i].liveAllocations;
        }
        return total;
    }

    [[nodiscard]] uint64_t TotalAllocOps() const noexcept {
        uint64_t total = 0;
        for (size_t i = 0; i < kBucketCount; ++i) {
            total += buckets[i].totalAllocOps;
        }
        return total;
    }

    [[nodiscard]] uint64_t TotalFreeOps() const noexcept {
        uint64_t total = 0;
        for (size_t i = 0; i < kBucketCount; ++i) {
            total += buckets[i].totalFreeOps;
        }
        return total;
    }

    void Reset() noexcept {
        for (size_t i = 0; i < kBucketCount; ++i) {
            buckets[i] = AllocationSizeBucketStats{};
        }
    }
};

static_assert(AllocationSizeHistogram::kBucketCount == 8u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(0u) == 0u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(1u) == 0u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(64u) == 0u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(65u) == 1u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(256u) == 1u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(257u) == 2u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(1024u) == 2u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(1025u) == 3u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(4096u) == 3u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(4097u) == 4u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(16384u) == 4u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(16385u) == 5u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(65536u) == 5u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(65537u) == 6u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(262144u) == 6u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(262145u) == 7u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(UINT64_MAX) == 7u);

// Per-domain residency and size-class attribution record.
struct MemoryDomainResidencyEntry {
    static constexpr size_t kMaxNameLength = MemoryAccounting::kMaxNameLength;

    MemoryDomainId domain = kInvalidMemoryDomain;
    MemoryDomainId parent = kInvalidMemoryDomain;
    char name[kMaxNameLength + 1]{};
    uint64_t activeBytes = 0;
    uint64_t peakHighWatermarkBytes = 0;
    uint64_t pendingFreeBytes = 0;
    uint64_t liveAllocationCount = 0;
    uint64_t peakLiveAllocationCount = 0;
    uint64_t totalAllocOps = 0;
    uint64_t totalFreeOps = 0;
    uint64_t refusedFreeRetryCount = 0;
    uint64_t allocationFailureCount = 0;
    AllocationSizeHistogram histogram{};
    bool valid = false;
    bool trusted = false;
};

// Fixed-capacity, zero-allocation per-domain residency and histogram report.
// Parent domains roll up child events without double-counting global totals;
// globalPeakHighWatermarkBytes tracks the true same-instant maximum across
// all domains rather than summing independent domain peaks.
//
// Threading: single-owner or externally synchronized. Avoid stacking multiple
// reports on the 64 KiB WASM stack; prefer member or heap-owned storage.
class MemoryDomainResidencyReport {
public:
    static constexpr size_t kMaxDomains = MemoryAccounting::kMaxDomains;
    static constexpr size_t kMaxNameLength = MemoryAccounting::kMaxNameLength;

    MemoryDomainResidencyReport() noexcept = default;

    [[nodiscard]] MemoryDomainId RegisterDomain(const char* name = nullptr,
                                                MemoryDomainId parent = kInvalidMemoryDomain) noexcept {
        if (m_domainCount >= kMaxDomains) {
            return kInvalidMemoryDomain;
        }
        if (parent != kInvalidMemoryDomain && !IsValidDomain(parent)) {
            return kInvalidMemoryDomain;
        }
        const MemoryDomainId id = static_cast<MemoryDomainId>(m_domainCount);
        MemoryDomainResidencyEntry& entry = m_domains[m_domainCount];
        entry = MemoryDomainResidencyEntry{};
        entry.domain = id;
        entry.parent = parent;
        entry.valid = true;
        entry.trusted = true;
        CopyName(entry.name, name);
        ++m_domainCount;
        m_lastSyncedLedger = nullptr;
        return id;
    }

    // Records a successful allocation of sizeBytes in domain and its ancestors.
    // All overflow checks run before any mutation.
    [[nodiscard]] bool RecordAllocate(MemoryDomainId domain, uint64_t sizeBytes) noexcept {
        if (!IsValidDomain(domain)) {
            return false;
        }
        uint64_t newGlobalActive = 0;
        if (!AddChecked(m_globalActiveBytes, sizeBytes, newGlobalActive) ||
            m_globalLiveAllocationCount == kMaxU64 || m_globalTotalAllocOps == kMaxU64 ||
            !m_globalHistogram.CanRecordAllocate(sizeBytes)) {
            return false;
        }
        size_t depth = 0;
        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            if (depth++ >= kMaxDomains) {
                return false;
            }
            const MemoryDomainResidencyEntry& entry = m_domains[cursor];
            uint64_t probeActive = 0;
            if (!AddChecked(entry.activeBytes, sizeBytes, probeActive) ||
                entry.liveAllocationCount == kMaxU64 || entry.totalAllocOps == kMaxU64 ||
                !entry.histogram.CanRecordAllocate(sizeBytes)) {
                return false;
            }
        }

        m_globalActiveBytes = newGlobalActive;
        ++m_globalLiveAllocationCount;
        ++m_globalTotalAllocOps;
        UpdatePeak(m_globalPeakHighWatermarkBytes, m_globalActiveBytes);
        UpdatePeak(m_globalPeakLiveAllocationCount, m_globalLiveAllocationCount);
        (void)m_globalHistogram.RecordAllocate(sizeBytes);

        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            MemoryDomainResidencyEntry& entry = m_domains[cursor];
            entry.activeBytes += sizeBytes;
            ++entry.liveAllocationCount;
            ++entry.totalAllocOps;
            UpdatePeak(entry.peakHighWatermarkBytes, entry.activeBytes);
            UpdatePeak(entry.peakLiveAllocationCount, entry.liveAllocationCount);
            (void)entry.histogram.RecordAllocate(sizeBytes);
        }
        return true;
    }

    // Records a completed free of sizeBytes in domain and its ancestors.
    // High-watermarks persist after frees.
    [[nodiscard]] bool RecordFree(MemoryDomainId domain, uint64_t sizeBytes) noexcept {
        return RecordFreeImpl(domain, sizeBytes, false);
    }

    // Records a CPU-side deferred free: activeBytes/liveAllocationCount drop,
    // pendingFreeBytes rises until RecordDeferredFreeCompleted() is called.
    [[nodiscard]] bool RecordDeferredFree(MemoryDomainId domain, uint64_t sizeBytes) noexcept {
        return RecordFreeImpl(domain, sizeBytes, true);
    }

    // Completes a previously deferred free once readers/fences have exited.
    [[nodiscard]] bool RecordDeferredFreeCompleted(MemoryDomainId domain, uint64_t sizeBytes) noexcept {
        if (!IsValidDomain(domain)) {
            return false;
        }
        uint64_t newGlobalPending = 0;
        if (!SubChecked(m_globalPendingFreeBytes, sizeBytes, newGlobalPending)) {
            return false;
        }
        size_t depth = 0;
        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            if (depth++ >= kMaxDomains) {
                return false;
            }
            uint64_t probePending = 0;
            if (!SubChecked(m_domains[cursor].pendingFreeBytes, sizeBytes, probePending)) {
                return false;
            }
        }
        m_globalPendingFreeBytes = newGlobalPending;
        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            m_domains[cursor].pendingFreeBytes -= sizeBytes;
        }
        return true;
    }

    // Records refused host-return / free retry attempts for domain and ancestors.
    [[nodiscard]] bool RecordRefusedFreeRetry(MemoryDomainId domain, uint64_t count = 1u) noexcept {
        if (!IsValidDomain(domain)) {
            return false;
        }
        if (count == 0u) {
            return true;
        }
        uint64_t newGlobalRetries = 0;
        if (!AddChecked(m_globalRefusedFreeRetryCount, count, newGlobalRetries)) {
            return false;
        }
        size_t depth = 0;
        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            if (depth++ >= kMaxDomains) {
                return false;
            }
            uint64_t probe = 0;
            if (!AddChecked(m_domains[cursor].refusedFreeRetryCount, count, probe)) {
                return false;
            }
        }
        m_globalRefusedFreeRetryCount = newGlobalRetries;
        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            m_domains[cursor].refusedFreeRetryCount += count;
        }
        return true;
    }

    [[nodiscard]] bool RecordAllocationFailure(MemoryDomainId domain, uint64_t count = 1u) noexcept {
        if (!IsValidDomain(domain)) {
            return false;
        }
        if (count == 0u) {
            return true;
        }
        uint64_t newGlobalFailures = 0;
        if (!AddChecked(m_globalAllocationFailureCount, count, newGlobalFailures)) {
            return false;
        }
        size_t depth = 0;
        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            if (depth++ >= kMaxDomains) {
                return false;
            }
            uint64_t probe = 0;
            if (!AddChecked(m_domains[cursor].allocationFailureCount, count, probe)) {
                return false;
            }
        }
        m_globalAllocationFailureCount = newGlobalFailures;
        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            m_domains[cursor].allocationFailureCount += count;
        }
        return true;
    }

    [[nodiscard]] bool MarkDomainUntrusted(MemoryDomainId domain) noexcept {
        if (!IsValidDomain(domain)) {
            return false;
        }
        m_globalTrusted = false;
        size_t depth = 0;
        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            if (depth++ >= kMaxDomains) {
                return false;
            }
            m_domains[cursor].trusted = false;
        }
        return true;
    }

    // Populates domain definitions and aggregate byte/op/failure counters from
    // an existing MemoryAccounting ledger (zero-allocation). Existing histogram
    // data is cleared because MemoryAccounting does not track size buckets.
    // Preserves monotonic peakLiveAllocationCount high-watermarks across repeated
    // syncs from the same ledger and enforces peakLive >= 1 whenever
    // totalAllocOps > 0 so freed allocations never report peakLive == 0.
    void SyncFromLedger(const MemoryAccounting& ledger) noexcept {
        const size_t count = ledger.DomainCount() < kMaxDomains ? ledger.DomainCount() : kMaxDomains;
        const MemoryGlobalStats global = ledger.Global();

        const bool sameLedger = (m_lastSyncedLedger == &ledger) && (count >= static_cast<size_t>(m_domainCount));
        bool canPreserveGlobalPeak = sameLedger;
        const uint64_t prevGlobalPeakLive = m_globalPeakLiveAllocationCount;
        const uint64_t prevGlobalAllocs = m_globalTotalAllocOps;
        const uint64_t prevGlobalFrees = m_globalTotalFreeOps;
        const uint32_t prevDomainCount = m_domainCount;

        m_globalHistogram.Reset();
        m_globalActiveBytes = global.activeBytes;
        m_globalPeakHighWatermarkBytes = global.peakActiveBytes;
        m_globalPendingFreeBytes = global.pendingFreeBytes;
        m_globalAllocationFailureCount = global.failureCount;
        m_globalRefusedFreeRetryCount = 0u;
        m_globalRetainedBlockCount = 0u;
        m_globalInFlightCount = 0u;
        m_globalTrusted = true;

        uint64_t totalAllocs = 0u;
        uint64_t totalFrees = 0u;
        uint64_t maxDomainPeakLive = 0u;
        for (size_t i = 0; i < count; ++i) {
            const MemoryDomainId id = static_cast<MemoryDomainId>(i);
            const MemoryDomainStats stats = ledger.Stats(id);
            const MemoryDomainId parent = ledger.ParentOf(id);
            const char* name = ledger.NameOf(id);

            uint64_t prevPeakLive = 0u;
            if (sameLedger && i < prevDomainCount && m_domains[i].valid && m_domains[i].parent == parent &&
                NamesEqual(m_domains[i].name, name) && stats.allocationCount >= m_domains[i].totalAllocOps &&
                stats.releaseCount >= m_domains[i].totalFreeOps) {
                prevPeakLive = m_domains[i].peakLiveAllocationCount;
            } else if (i < prevDomainCount) {
                canPreserveGlobalPeak = false;
            }

            const uint64_t live = stats.allocationCount >= stats.releaseCount
                                      ? (stats.allocationCount - stats.releaseCount)
                                      : 0u;
            const uint64_t minPeakLive = (stats.allocationCount > 0u && live == 0u) ? UINT64_C(1) : live;
            const uint64_t peakLive = prevPeakLive > minPeakLive ? prevPeakLive : minPeakLive;

            MemoryDomainResidencyEntry& entry = m_domains[i];
            entry = MemoryDomainResidencyEntry{};
            entry.domain = id;
            entry.parent = parent;
            CopyName(entry.name, name);
            entry.activeBytes = stats.activeBytes;
            entry.peakHighWatermarkBytes = stats.peakActiveBytes;
            entry.pendingFreeBytes = stats.pendingFreeBytes;
            entry.totalAllocOps = stats.allocationCount;
            entry.totalFreeOps = stats.releaseCount;
            entry.liveAllocationCount = live;
            entry.peakLiveAllocationCount = peakLive;
            entry.allocationFailureCount = stats.failureCount;
            entry.valid = true;
            entry.trusted = true;
            UpdatePeak(maxDomainPeakLive, peakLive);
            if (entry.parent == kInvalidMemoryDomain) {
                totalAllocs += stats.allocationCount;
                totalFrees += stats.releaseCount;
            }
        }
        for (size_t i = count; i < kMaxDomains; ++i) {
            m_domains[i] = MemoryDomainResidencyEntry{};
        }
        m_domainCount = static_cast<uint32_t>(count);
        m_globalTotalAllocOps = totalAllocs;
        m_globalTotalFreeOps = totalFrees;
        m_globalLiveAllocationCount = totalAllocs >= totalFrees ? (totalAllocs - totalFrees) : 0u;
        const uint64_t minGlobalPeakLive =
            (totalAllocs > 0u && m_globalLiveAllocationCount == 0u) ? UINT64_C(1) : m_globalLiveAllocationCount;
        uint64_t globalPeakLive = minGlobalPeakLive > maxDomainPeakLive ? minGlobalPeakLive : maxDomainPeakLive;
        if (canPreserveGlobalPeak && totalAllocs >= prevGlobalAllocs && totalFrees >= prevGlobalFrees) {
            UpdatePeak(globalPeakLive, prevGlobalPeakLive);
        }
        m_globalPeakLiveAllocationCount = globalPeakLive;
        m_lastSyncedLedger = &ledger;
    }

    // Populates domain residency, trust flags, retained/in-flight counts, and
    // refused-free retry counts from a single atomic TrackedMemorySession
    // snapshot (zero tears under concurrency). Uses ReportGlobal()/ReportDomain()
    // so untrusted/faulted domains expose their last trusted frozen sample rather
    // than raw post-fault zeros, and preserves monotonic peakLiveAllocationCount
    // high-watermarks across repeated syncs from the same ledger.
    // Caller provides scratch snapshot storage to avoid large stack frames.
    void SyncFromSession(const MemoryAccounting& ledger, const TrackedMemorySession& session,
                         TrackedMemorySnapshot& scratchSnapshot) noexcept {
        session.CopySnapshot(scratchSnapshot);
        const size_t count = scratchSnapshot.domainCount < kMaxDomains ? scratchSnapshot.domainCount : kMaxDomains;
        const MemoryGlobalStats& global = scratchSnapshot.ReportGlobal();

        const bool sameLedger = (m_lastSyncedLedger == &ledger) && (count >= static_cast<size_t>(m_domainCount));
        bool canPreserveGlobalPeak = sameLedger;
        const uint64_t prevGlobalPeakLive = m_globalPeakLiveAllocationCount;
        const uint64_t prevGlobalAllocs = m_globalTotalAllocOps;
        const uint64_t prevGlobalFrees = m_globalTotalFreeOps;
        const uint32_t prevDomainCount = m_domainCount;

        m_globalHistogram.Reset();
        m_globalActiveBytes = global.activeBytes;
        m_globalPeakHighWatermarkBytes = global.peakActiveBytes;
        m_globalPendingFreeBytes = global.pendingFreeBytes;
        m_globalAllocationFailureCount = global.failureCount;
        m_globalTrusted = scratchSnapshot.trust.GlobalTrusted();
        m_globalRetainedBlockCount = static_cast<uint64_t>(scratchSnapshot.retained);
        m_globalInFlightCount = static_cast<uint64_t>(scratchSnapshot.inFlight);
        m_globalRefusedFreeRetryCount = session.RefusedFreeRetryCount();

        uint64_t totalAllocs = 0u;
        uint64_t totalFrees = 0u;
        uint64_t maxDomainPeakLive = 0u;
        for (size_t i = 0; i < count; ++i) {
            const MemoryDomainId id = static_cast<MemoryDomainId>(i);
            const MemoryDomainStats& stats = scratchSnapshot.ReportDomain(id);
            const MemoryDomainId parent = ledger.ParentOf(id);
            const char* name = ledger.NameOf(id);

            uint64_t prevPeakLive = 0u;
            if (sameLedger && i < prevDomainCount && m_domains[i].valid && m_domains[i].parent == parent &&
                NamesEqual(m_domains[i].name, name) && stats.allocationCount >= m_domains[i].totalAllocOps &&
                stats.releaseCount >= m_domains[i].totalFreeOps) {
                prevPeakLive = m_domains[i].peakLiveAllocationCount;
            } else if (i < prevDomainCount) {
                canPreserveGlobalPeak = false;
            }

            const uint64_t live = stats.allocationCount >= stats.releaseCount
                                      ? (stats.allocationCount - stats.releaseCount)
                                      : 0u;
            const uint64_t minPeakLive = (stats.allocationCount > 0u && live == 0u) ? UINT64_C(1) : live;
            const uint64_t peakLive = prevPeakLive > minPeakLive ? prevPeakLive : minPeakLive;

            MemoryDomainResidencyEntry& entry = m_domains[i];
            entry = MemoryDomainResidencyEntry{};
            entry.domain = id;
            entry.parent = parent;
            CopyName(entry.name, name);
            entry.activeBytes = stats.activeBytes;
            entry.peakHighWatermarkBytes = stats.peakActiveBytes;
            entry.pendingFreeBytes = stats.pendingFreeBytes;
            entry.totalAllocOps = stats.allocationCount;
            entry.totalFreeOps = stats.releaseCount;
            entry.liveAllocationCount = live;
            entry.peakLiveAllocationCount = peakLive;
            entry.allocationFailureCount = stats.failureCount;
            entry.valid = true;
            entry.trusted = scratchSnapshot.DomainTrusted(id);
            if (m_globalRefusedFreeRetryCount > 0u) {
                entry.refusedFreeRetryCount = session.RefusedFreeRetryCount(id);
                if (entry.refusedFreeRetryCount > m_globalRefusedFreeRetryCount) {
                    m_globalRefusedFreeRetryCount = entry.refusedFreeRetryCount;
                }
            }
            UpdatePeak(maxDomainPeakLive, peakLive);
            if (entry.parent == kInvalidMemoryDomain) {
                totalAllocs += stats.allocationCount;
                totalFrees += stats.releaseCount;
            }
        }
        for (size_t i = count; i < kMaxDomains; ++i) {
            m_domains[i] = MemoryDomainResidencyEntry{};
        }
        m_domainCount = static_cast<uint32_t>(count);
        m_globalTotalAllocOps = totalAllocs;
        m_globalTotalFreeOps = totalFrees;
        m_globalLiveAllocationCount = totalAllocs >= totalFrees ? (totalAllocs - totalFrees) : 0u;
        const uint64_t minGlobalPeakLive =
            (totalAllocs > 0u && m_globalLiveAllocationCount == 0u) ? UINT64_C(1) : m_globalLiveAllocationCount;
        uint64_t globalPeakLive = minGlobalPeakLive > maxDomainPeakLive ? minGlobalPeakLive : maxDomainPeakLive;
        if (canPreserveGlobalPeak && totalAllocs >= prevGlobalAllocs && totalFrees >= prevGlobalFrees) {
            UpdatePeak(globalPeakLive, prevGlobalPeakLive);
        }
        m_globalPeakLiveAllocationCount = globalPeakLive;
        m_lastSyncedLedger = &ledger;
    }

    void Reset() noexcept {
        for (size_t i = 0; i < kMaxDomains; ++i) {
            m_domains[i] = MemoryDomainResidencyEntry{};
        }
        m_domainCount = 0;
        m_globalActiveBytes = 0;
        m_globalPeakHighWatermarkBytes = 0;
        m_globalPendingFreeBytes = 0;
        m_globalLiveAllocationCount = 0;
        m_globalPeakLiveAllocationCount = 0;
        m_globalTotalAllocOps = 0;
        m_globalTotalFreeOps = 0;
        m_globalRefusedFreeRetryCount = 0;
        m_globalAllocationFailureCount = 0;
        m_globalHistogram.Reset();
        m_globalTrusted = true;
        m_globalRetainedBlockCount = 0;
        m_globalInFlightCount = 0;
        m_lastSyncedLedger = nullptr;
    }

    [[nodiscard]] size_t DomainCount() const noexcept { return static_cast<size_t>(m_domainCount); }

    [[nodiscard]] bool IsValidDomain(MemoryDomainId domain) const noexcept {
        if (domain >= kMaxDomains) {
            return false;
        }
        return domain < m_domainCount && m_domains[domain].valid;
    }

    [[nodiscard]] MemoryDomainId ParentOf(MemoryDomainId domain) const noexcept {
        return IsValidDomain(domain) ? m_domains[domain].parent : kInvalidMemoryDomain;
    }

    [[nodiscard]] const MemoryDomainResidencyEntry* FindDomain(MemoryDomainId domain) const noexcept {
        return IsValidDomain(domain) ? &m_domains[domain] : nullptr;
    }

    [[nodiscard]] MemoryDomainResidencyEntry DomainEntry(MemoryDomainId domain) const noexcept {
        return IsValidDomain(domain) ? m_domains[domain] : MemoryDomainResidencyEntry{};
    }

    [[nodiscard]] uint64_t GlobalActiveBytes() const noexcept { return m_globalActiveBytes; }
    [[nodiscard]] uint64_t GlobalPeakHighWatermarkBytes() const noexcept { return m_globalPeakHighWatermarkBytes; }
    [[nodiscard]] uint64_t GlobalPendingFreeBytes() const noexcept { return m_globalPendingFreeBytes; }
    [[nodiscard]] uint64_t GlobalLiveAllocationCount() const noexcept { return m_globalLiveAllocationCount; }
    [[nodiscard]] uint64_t GlobalPeakLiveAllocationCount() const noexcept { return m_globalPeakLiveAllocationCount; }
    [[nodiscard]] uint64_t GlobalTotalAllocOps() const noexcept { return m_globalTotalAllocOps; }
    [[nodiscard]] uint64_t GlobalTotalFreeOps() const noexcept { return m_globalTotalFreeOps; }
    [[nodiscard]] uint64_t GlobalRefusedFreeRetryCount() const noexcept { return m_globalRefusedFreeRetryCount; }
    [[nodiscard]] uint64_t GlobalAllocationFailureCount() const noexcept { return m_globalAllocationFailureCount; }
    [[nodiscard]] const AllocationSizeHistogram& GlobalHistogram() const noexcept { return m_globalHistogram; }
    [[nodiscard]] bool GlobalTrusted() const noexcept { return m_globalTrusted; }
    [[nodiscard]] uint64_t GlobalRetainedBlockCount() const noexcept { return m_globalRetainedBlockCount; }
    [[nodiscard]] uint64_t GlobalInFlightCount() const noexcept { return m_globalInFlightCount; }

    [[nodiscard]] bool IsAllClean() const noexcept {
        if (!m_globalTrusted || m_globalActiveBytes != 0u || m_globalPendingFreeBytes != 0u ||
            m_globalLiveAllocationCount != 0u || m_globalRetainedBlockCount != 0u || m_globalInFlightCount != 0u ||
            m_globalHistogram.TotalActiveBytes() != 0u || m_globalHistogram.TotalLiveAllocations() != 0u) {
            return false;
        }
        for (size_t i = 0; i < m_domainCount; ++i) {
            const MemoryDomainResidencyEntry& entry = m_domains[i];
            if (!entry.valid || !entry.trusted || entry.activeBytes != 0u || entry.pendingFreeBytes != 0u ||
                entry.liveAllocationCount != 0u) {
                return false;
            }
        }
        return true;
    }

private:
    static constexpr uint64_t kMaxU64 = std::numeric_limits<uint64_t>::max();

    [[nodiscard]] bool RecordFreeImpl(MemoryDomainId domain, uint64_t sizeBytes, bool deferred) noexcept {
        if (!IsValidDomain(domain)) {
            return false;
        }
        uint64_t newGlobalActive = 0;
        uint64_t newGlobalPending = m_globalPendingFreeBytes;
        if (!SubChecked(m_globalActiveBytes, sizeBytes, newGlobalActive) ||
            m_globalLiveAllocationCount == 0u || m_globalTotalFreeOps == kMaxU64 ||
            !m_globalHistogram.CanRecordFree(sizeBytes)) {
            return false;
        }
        if (deferred && !AddChecked(m_globalPendingFreeBytes, sizeBytes, newGlobalPending)) {
            return false;
        }
        size_t depth = 0;
        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            if (depth++ >= kMaxDomains) {
                return false;
            }
            const MemoryDomainResidencyEntry& entry = m_domains[cursor];
            uint64_t probe = 0;
            if (!SubChecked(entry.activeBytes, sizeBytes, probe) || entry.liveAllocationCount == 0u ||
                entry.totalFreeOps == kMaxU64 || !entry.histogram.CanRecordFree(sizeBytes)) {
                return false;
            }
            if (deferred && !AddChecked(entry.pendingFreeBytes, sizeBytes, probe)) {
                return false;
            }
        }

        m_globalActiveBytes = newGlobalActive;
        m_globalPendingFreeBytes = newGlobalPending;
        --m_globalLiveAllocationCount;
        ++m_globalTotalFreeOps;
        (void)m_globalHistogram.RecordFree(sizeBytes);

        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            MemoryDomainResidencyEntry& entry = m_domains[cursor];
            entry.activeBytes -= sizeBytes;
            if (deferred) {
                entry.pendingFreeBytes += sizeBytes;
            }
            --entry.liveAllocationCount;
            ++entry.totalFreeOps;
            (void)entry.histogram.RecordFree(sizeBytes);
        }
        return true;
    }

    static void CopyName(char (&dst)[kMaxNameLength + 1], const char* src) noexcept {
        size_t i = 0;
        if (src != nullptr) {
            for (; i < kMaxNameLength && src[i] != '\0'; ++i) {
                dst[i] = src[i];
            }
        }
        dst[i] = '\0';
    }

    [[nodiscard]] static bool NamesEqual(const char* a, const char* b) noexcept {
        if (a == nullptr) {
            a = "";
        }
        if (b == nullptr) {
            b = "";
        }
        size_t i = 0;
        for (; i < kMaxNameLength; ++i) {
            if (a[i] != b[i]) {
                return false;
            }
            if (a[i] == '\0') {
                return true;
            }
        }
        return a[i] == b[i];
    }

    [[nodiscard]] static bool AddChecked(uint64_t a, uint64_t b, uint64_t& out) noexcept {
        if (b > kMaxU64 - a) {
            return false;
        }
        out = a + b;
        return true;
    }

    [[nodiscard]] static bool SubChecked(uint64_t a, uint64_t b, uint64_t& out) noexcept {
        if (a < b) {
            return false;
        }
        out = a - b;
        return true;
    }

    static void UpdatePeak(uint64_t& peak, uint64_t value) noexcept {
        if (value > peak) {
            peak = value;
        }
    }

    MemoryDomainResidencyEntry m_domains[kMaxDomains]{};
    uint32_t m_domainCount = 0;
    uint64_t m_globalActiveBytes = 0;
    uint64_t m_globalPeakHighWatermarkBytes = 0;
    uint64_t m_globalPendingFreeBytes = 0;
    uint64_t m_globalLiveAllocationCount = 0;
    uint64_t m_globalPeakLiveAllocationCount = 0;
    uint64_t m_globalTotalAllocOps = 0;
    uint64_t m_globalTotalFreeOps = 0;
    uint64_t m_globalRefusedFreeRetryCount = 0;
    uint64_t m_globalAllocationFailureCount = 0;
    AllocationSizeHistogram m_globalHistogram{};
    bool m_globalTrusted = true;
    uint64_t m_globalRetainedBlockCount = 0;
    uint64_t m_globalInFlightCount = 0;
    const MemoryAccounting* m_lastSyncedLedger = nullptr;
};

} // namespace nova
