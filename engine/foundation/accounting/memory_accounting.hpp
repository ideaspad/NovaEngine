#pragma once

#include <stddef.h>
#include <stdint.h>
#include <atomic>
#include <limits>

#include "../sequence/error.hpp"
#include "allocation_size_histogram.hpp"

namespace nova {

using MemoryDomainId = uint32_t;
inline constexpr MemoryDomainId kInvalidMemoryDomain = 0xFFFFFFFFu;

// Per-domain statistics (STAT-01..03). All byte counters describe the current
// state except peakActiveBytes (same-instant maximum) and totalRequestedBytes
// (cumulative successful requests). Invariant:
//   reservedBytes == activeBytes + pendingFreeBytes
struct MemoryDomainStats {
    uint64_t requestedBytes = 0;
    uint64_t reservedBytes = 0;
    uint64_t activeBytes = 0;
    uint64_t peakActiveBytes = 0;
    uint64_t failureCount = 0;
    uint64_t pendingFreeBytes = 0;
    uint64_t allocationCount = 0;
    uint64_t releaseCount = 0;
    uint64_t totalRequestedBytes = 0;
};

struct MemoryGlobalStats {
    uint64_t requestedBytes = 0;
    uint64_t reservedBytes = 0;
    uint64_t activeBytes = 0;
    uint64_t peakActiveBytes = 0;
    uint64_t pendingFreeBytes = 0;
    uint64_t failureCount = 0;
};

enum class MemoryFailureKind : uint8_t {
    Allocation = 0,
    DeferredRelease = 1,
    Reservation = 2,
};

struct MemoryFailureRecord {
    MemoryDomainId domain = kInvalidMemoryDomain;
    uint64_t requestedBytes = 0;
    size_t alignment = 0;
    ErrorCode error = ErrorCode::OutOfMemory;
    uint64_t sequence = 0;
    uint8_t kind = 0;
};

// Fixed-storage memory accounting ledger (STAT-01..03). Parent domains roll up
// child events; each allocation belongs to exactly one target domain so no
// byte is counted twice. Global peak is updated on every event from the
// simultaneously active total, never by summing independent domain peaks.
// Failure diagnostics live in a pre-allocated array; recording a failure never
// allocates and stops accepting records when full (counting the drops).
class MemoryAccounting {
public:
    static constexpr size_t kMaxDomains = 32;
    static constexpr size_t kMaxFailureRecords = 16;
    static constexpr size_t kMaxNameLength = 31;

    // Optional, exclusively borrowed for the entire ledger lifetime. Keep the
    // storage off small worker stacks. Copies never alias live statistics.
    struct HistogramStorage {
        AllocationSizeHistogram global{};
        AllocationSizeHistogram domains[kMaxDomains]{};
    };

    MemoryAccounting() noexcept = default;
    explicit MemoryAccounting(HistogramStorage& storage) noexcept : m_histograms(&storage) {
        storage.global.Reset();
        for (auto& domain : storage.domains) {
            domain.Reset();
        }
    }
    MemoryAccounting(const MemoryAccounting& other) noexcept {
        Guard guard(other);
        m_global = other.m_global;
        m_domainCount = other.m_domainCount;
        m_failureRecordCount = other.m_failureRecordCount;
        m_droppedFailures = other.m_droppedFailures;
        m_failureSequence = other.m_failureSequence;
        for (size_t i = 0; i < kMaxDomains; ++i) {
            m_domains[i] = other.m_domains[i];
        }
        for (size_t i = 0; i < kMaxFailureRecords; ++i) {
            m_failures[i] = other.m_failures[i];
        }
    }
    MemoryAccounting& operator=(const MemoryAccounting& other) noexcept {
        if (this != &other) {
            const bool thisFirst = reinterpret_cast<uintptr_t>(this) < reinterpret_cast<uintptr_t>(&other);
            const MemoryAccounting& first = thisFirst ? *this : other;
            const MemoryAccounting& second = thisFirst ? other : *this;
            Guard firstGuard(first);
            Guard secondGuard(second);
            if (m_histograms && other.m_histograms) {
                *m_histograms = *other.m_histograms;
            } else {
                m_histograms = nullptr;
            }
            m_global = other.m_global;
            for (size_t i = 0; i < kMaxDomains; ++i) {
                m_domains[i] = other.m_domains[i];
            }
            for (size_t i = 0; i < kMaxFailureRecords; ++i) {
                m_failures[i] = other.m_failures[i];
            }
            m_domainCount = other.m_domainCount;
            m_failureRecordCount = other.m_failureRecordCount;
            m_droppedFailures = other.m_droppedFailures;
            m_failureSequence = other.m_failureSequence;
        }
        return *this;
    }

    // Finish domain creation before starting workers. Names and parent links
    // are immutable thereafter. Borrow records only at rest.
    [[nodiscard]] MemoryDomainId CreateDomain(const char* name = nullptr,
                                              MemoryDomainId parent = kInvalidMemoryDomain) noexcept {
        Guard guard(*this);
        if (m_domainCount >= kMaxDomains) {
            return kInvalidMemoryDomain;
        }
        if (parent != kInvalidMemoryDomain && !IsValidDomain(parent)) {
            return kInvalidMemoryDomain;
        }
        const MemoryDomainId id = static_cast<MemoryDomainId>(m_domainCount);
        Domain& domain = m_domains[m_domainCount];
        domain = Domain{};
        domain.parent = parent;
        domain.valid = true;
        if (name != nullptr) {
            size_t i = 0;
            for (; i < kMaxNameLength && name[i] != '\0'; ++i) {
                domain.name[i] = name[i];
            }
            domain.name[i] = '\0';
        }
        ++m_domainCount;
        return id;
    }

    [[nodiscard]] bool OnAllocate(MemoryDomainId domain, uint64_t requestedBytes, uint64_t reservedBytes) noexcept {
        Guard guard(*this);
        return AllocateLocked(domain, requestedBytes, reservedBytes);
    }

    [[nodiscard]] bool OnFree(MemoryDomainId domain, uint64_t requestedBytes, uint64_t reservedBytes,
                              bool deferred = false) noexcept {
        Guard guard(*this);
        return FreeLocked(domain, requestedBytes, reservedBytes, deferred);
    }

    [[nodiscard]] bool OnPendingFreeReleased(MemoryDomainId domain, uint64_t bytes) noexcept {
        Guard guard(*this);
        return CompleteLocked(domain, bytes);
    }

    [[nodiscard]] bool OnFailure(MemoryDomainId domain, uint64_t requestedBytes, size_t alignment,
                                 ErrorCode error = ErrorCode::OutOfMemory,
                                 MemoryFailureKind kind = MemoryFailureKind::Allocation) noexcept {
        Guard guard(*this);
        return FailureLocked(domain, requestedBytes, alignment, error, kind);
    }

private:
    friend class DomainBoundAllocator;
    friend class TrackedMemorySession;
    friend class MemoryDomainResidencyReport;

    // Standard C++20 TTAS atomic spinlock with bounded exponential backoff.
    // Never enter an allocator, diagnostic, or device callback while held.
    class Guard {
    public:
        explicit Guard(const MemoryAccounting& ledger) noexcept : m_lock(ledger.m_lock) {
            uint32_t spins = 1u;
            for (;;) {
                if (m_lock.exchange(1u, std::memory_order_acquire) == 0u) {
                    return;
                }
                do {
                    const uint32_t limit = spins < 64u ? spins : 64u;
                    for (uint32_t i = 0u; i < limit; ++i) {
                        CpuPause();
                    }
                    if (spins < 64u) {
                        spins <<= 1u;
                    }
                } while (m_lock.load(std::memory_order_relaxed) != 0u);
            }
        }
        ~Guard() noexcept { m_lock.store(0u, std::memory_order_release); }
        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;

    private:
        static void CpuPause() noexcept {
#if (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(__i386__))
            __builtin_ia32_pause();
#elif (defined(__GNUC__) || defined(__clang__)) && (defined(__aarch64__) || defined(__arm__))
            __asm__ __volatile__("yield" ::: "memory");
#else
            volatile uint32_t sink = 0u;
            (void)sink;
#endif
        }

        std::atomic<uint8_t>& m_lock;
    };

    [[nodiscard]] bool AllocateLocked(MemoryDomainId domain, uint64_t requestedBytes, uint64_t reservedBytes) noexcept {
        if (!IsValidDomain(domain)) {
            return false;
        }
        uint64_t newGlobalRequested = 0;
        uint64_t newGlobalReserved = 0;
        uint64_t newGlobalActive = 0;
        if (!AddChecked(m_global.requestedBytes, requestedBytes, newGlobalRequested) ||
            !AddChecked(m_global.reservedBytes, reservedBytes, newGlobalReserved) ||
            !AddChecked(m_global.activeBytes, reservedBytes, newGlobalActive)) {
            return false;
        }
        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            const MemoryDomainStats& stats = m_domains[cursor].stats;
            uint64_t probeRequested = 0;
            uint64_t probeReserved = 0;
            uint64_t probeActive = 0;
            uint64_t probeTotal = 0;
            if (!AddChecked(stats.requestedBytes, requestedBytes, probeRequested) ||
                !AddChecked(stats.reservedBytes, reservedBytes, probeReserved) ||
                !AddChecked(stats.activeBytes, reservedBytes, probeActive) ||
                !AddChecked(stats.totalRequestedBytes, requestedBytes, probeTotal) ||
                stats.allocationCount == UINT64_MAX) {
                return false;
            }
        }
        if (m_histograms) {
            RecordSizeLocked(domain, reservedBytes, true);
        }
        m_global.requestedBytes = newGlobalRequested;
        m_global.reservedBytes = newGlobalReserved;
        m_global.activeBytes = newGlobalActive;
        UpdatePeak(m_global.peakActiveBytes, m_global.activeBytes);
        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            MemoryDomainStats& stats = m_domains[cursor].stats;
            stats.requestedBytes += requestedBytes;
            stats.reservedBytes += reservedBytes;
            stats.activeBytes += reservedBytes;
            stats.totalRequestedBytes += requestedBytes;
            ++stats.allocationCount;
            UpdatePeak(stats.peakActiveBytes, stats.activeBytes);
        }
        return true;
    }

    [[nodiscard]] bool FreeLocked(MemoryDomainId domain, uint64_t requestedBytes, uint64_t reservedBytes,
                              bool deferred = false) noexcept {
        if (!IsValidDomain(domain)) {
            return false;
        }
        uint64_t newGlobalRequested = 0;
        uint64_t newGlobalActive = 0;
        uint64_t newGlobalReserved = m_global.reservedBytes;
        uint64_t newGlobalPending = m_global.pendingFreeBytes;
        if (!SubChecked(m_global.requestedBytes, requestedBytes, newGlobalRequested) ||
            !SubChecked(m_global.activeBytes, reservedBytes, newGlobalActive)) {
            return false;
        }
        if (deferred) {
            if (!AddChecked(newGlobalPending, reservedBytes, newGlobalPending)) {
                return false;
            }
        } else if (!SubChecked(newGlobalReserved, reservedBytes, newGlobalReserved)) {
            return false;
        }
        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            const MemoryDomainStats& stats = m_domains[cursor].stats;
            uint64_t probe = 0;
            if ((requestedBytes == 0u && reservedBytes == 0u && stats.releaseCount >= stats.allocationCount) ||
                !SubChecked(stats.requestedBytes, requestedBytes, probe) ||
                !SubChecked(stats.activeBytes, reservedBytes, probe) || stats.releaseCount == UINT64_MAX) {
                return false;
            }
            if (deferred) {
                if (!AddChecked(stats.pendingFreeBytes, reservedBytes, probe)) {
                    return false;
                }
            } else if (!SubChecked(stats.reservedBytes, reservedBytes, probe)) {
                return false;
            }
        }
        if (m_histograms) {
            RecordSizeLocked(domain, reservedBytes, false);
        }
        m_global.requestedBytes = newGlobalRequested;
        m_global.activeBytes = newGlobalActive;
        m_global.reservedBytes = newGlobalReserved;
        m_global.pendingFreeBytes = newGlobalPending;
        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            MemoryDomainStats& stats = m_domains[cursor].stats;
            stats.requestedBytes -= requestedBytes;
            stats.activeBytes -= reservedBytes;
            if (deferred) {
                stats.pendingFreeBytes += reservedBytes;
            } else {
                stats.reservedBytes -= reservedBytes;
            }
            ++stats.releaseCount;
        }
        return true;
    }

    [[nodiscard]] bool CompleteLocked(MemoryDomainId domain, uint64_t bytes) noexcept {
        if (!IsValidDomain(domain)) {
            return false;
        }
        uint64_t newGlobalPending = 0;
        uint64_t newGlobalReserved = 0;
        if (!SubChecked(m_global.pendingFreeBytes, bytes, newGlobalPending) ||
            !SubChecked(m_global.reservedBytes, bytes, newGlobalReserved)) {
            return false;
        }
        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            const MemoryDomainStats& stats = m_domains[cursor].stats;
            uint64_t probe = 0;
            if (!SubChecked(stats.pendingFreeBytes, bytes, probe) ||
                !SubChecked(stats.reservedBytes, bytes, probe)) {
                return false;
            }
        }
        m_global.pendingFreeBytes = newGlobalPending;
        m_global.reservedBytes = newGlobalReserved;
        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            MemoryDomainStats& stats = m_domains[cursor].stats;
            stats.pendingFreeBytes -= bytes;
            stats.reservedBytes -= bytes;
        }
        return true;
    }

    [[nodiscard]] bool FailureLocked(MemoryDomainId domain, uint64_t requestedBytes, size_t alignment,
                                 ErrorCode error = ErrorCode::OutOfMemory,
                                 MemoryFailureKind kind = MemoryFailureKind::Allocation) noexcept {
        if (!IsValidDomain(domain)) {
            return false;
        }
        if (m_global.failureCount == std::numeric_limits<uint64_t>::max()) {
            return false;
        }
        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            if (m_domains[cursor].stats.failureCount == std::numeric_limits<uint64_t>::max()) {
                return false;
            }
        }
        ++m_global.failureCount;
        for (MemoryDomainId cursor = domain; cursor != kInvalidMemoryDomain; cursor = ParentOf(cursor)) {
            ++m_domains[cursor].stats.failureCount;
        }
        const uint64_t sequence = ++m_failureSequence;
        if (m_failureRecordCount < kMaxFailureRecords) {
            MemoryFailureRecord& record = m_failures[m_failureRecordCount];
            record.domain = domain;
            record.requestedBytes = requestedBytes;
            record.alignment = alignment;
            record.error = error;
            record.sequence = sequence;
            record.kind = static_cast<uint8_t>(kind);
            ++m_failureRecordCount;
        } else {
            ++m_droppedFailures;
        }
        return true;
    }

public:
    [[nodiscard]] bool OnAllocateFailed(MemoryDomainId domain, uint64_t requestedBytes, size_t alignment,
                                        ErrorCode error = ErrorCode::OutOfMemory) noexcept {
        return OnFailure(domain, requestedBytes, alignment, error, MemoryFailureKind::Allocation);
    }

    [[nodiscard]] MemoryDomainStats Stats(MemoryDomainId domain) const noexcept {
        Guard guard(*this);
        if (!IsValidDomain(domain)) {
            return MemoryDomainStats{};
        }
        return m_domains[domain].stats;
    }

    [[nodiscard]] MemoryGlobalStats Global() const noexcept {
        Guard guard(*this);
        return m_global;
    }

    [[nodiscard]] MemoryDomainId ParentOf(MemoryDomainId domain) const noexcept {
        if (!IsValidDomain(domain)) {
            return kInvalidMemoryDomain;
        }
        return m_domains[domain].parent;
    }

    [[nodiscard]] const char* NameOf(MemoryDomainId domain) const noexcept {
        if (!IsValidDomain(domain)) {
            return "";
        }
        return m_domains[domain].name;
    }

    [[nodiscard]] size_t DomainCount() const noexcept { return static_cast<size_t>(m_domainCount); }
    [[nodiscard]] const MemoryFailureRecord* FailureRecords() const noexcept { return m_failures; }
    [[nodiscard]] size_t FailureRecordCount() const noexcept {
        Guard guard(*this);
        return static_cast<size_t>(m_failureRecordCount);
    }
    [[nodiscard]] uint64_t DroppedFailureRecordCount() const noexcept {
        Guard guard(*this);
        return m_droppedFailures;
    }
    [[nodiscard]] uint64_t FailureSequence() const noexcept {
        Guard guard(*this);
        return m_failureSequence;
    }

private:
    struct Domain {
        MemoryDomainStats stats{};
        MemoryDomainId parent = kInvalidMemoryDomain;
        char name[kMaxNameLength + 1]{};
        bool valid = false;
    };

    [[nodiscard]] bool IsValidDomain(MemoryDomainId domain) const noexcept {
        // Check physical capacity before MSVC can fold the count and slot tests into an eager load.
        if (domain >= kMaxDomains) {
            return false;
        }
        return domain < m_domainCount && m_domains[domain].valid;
    }

    [[nodiscard]] static bool AddChecked(uint64_t a, uint64_t b, uint64_t& out) noexcept {
        if (b > std::numeric_limits<uint64_t>::max() - a) {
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

    // Aggregate-only users may split a free across allocations. In that case
    // discard the unavailable breakdown without changing the ledger result.
    void RecordSizeLocked(MemoryDomainId domain, uint64_t bytes, bool allocate) noexcept {
        auto record = [bytes, allocate](AllocationSizeHistogram& histogram) noexcept {
            return allocate ? histogram.RecordAllocate(bytes) : histogram.RecordFree(bytes);
        };
        if (!record(m_histograms->global)) {
            m_histograms = nullptr;
            return;
        }
        for (MemoryDomainId id = domain; id != kInvalidMemoryDomain; id = ParentOf(id)) {
            if (!record(m_histograms->domains[id])) {
                m_histograms = nullptr;
                return;
            }
        }
    }

    HistogramStorage* m_histograms = nullptr;
    MemoryGlobalStats m_global{};
    Domain m_domains[kMaxDomains]{};
    MemoryFailureRecord m_failures[kMaxFailureRecords]{};
    uint32_t m_domainCount = 0;
    uint16_t m_failureRecordCount = 0;
    mutable std::atomic<uint8_t> m_lock{0};
    uint64_t m_droppedFailures = 0;
    uint64_t m_failureSequence = 0;
};

} // namespace nova
