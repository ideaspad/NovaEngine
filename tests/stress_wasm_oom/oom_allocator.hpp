#pragma once

#include <stddef.h>
#include <stdint.h>
#include <limits>
#include <atomic>

#include <foundation.hpp>

namespace nova::stress_oom {

// Snapshot of live allocator state for strict three-phase OOM rollback checks.
struct AllocatorSnapshot {
    uint64_t activeCount = 0u;
    uint64_t activeBytes = 0u;
    uint64_t totalAllocations = 0u;
    uint64_t totalDeallocations = 0u;
    uint64_t invalidDeallocations = 0u;
    uint64_t crossContextDeallocations = 0u;
    uint64_t injectedFailures = 0u;
    uint64_t accountingMismatches = 0u;
    uint64_t alignmentViolations = 0u;
};

// Deterministic byte-capped and fault-injecting allocator wrapping nova::HeapAllocator.
// Supports:
//   - Hard live-byte cap (SetBudgetBytes / ClearBudget) with overflow-safe headroom math
//   - Exact N-th allocation failure sweep (ArmFailOnNth) & sticky failure (ArmFailFromNth)
//   - Periodic fault injection (ArmPeriodicFault) with wrap-free modular stepping
//   - Pre-fault alignment validation, returned-pointer alignment verification, zero-size guard,
//     and size_t/uint64_t overflow guards
//   - Per-subsystem MemoryAccounting domain attribution & strict ledger-parity leak checking
// Strictly zero-STL and safe under -fno-exceptions -fno-rtti.
class BudgetFaultAllocator final : public IAllocator {
public:
    BudgetFaultAllocator() noexcept : m_instanceId(NextAllocatorInstanceId()) {
        m_rootDomain = m_accounting.CreateDomain("Root");
    }

    ~BudgetFaultAllocator() override = default;

    BudgetFaultAllocator(const BudgetFaultAllocator&) = delete;
    BudgetFaultAllocator& operator=(const BudgetFaultAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    [[nodiscard]] MemoryDomainId RootDomain() const noexcept { return m_rootDomain; }

    [[nodiscard]] MemoryDomainId CreateSubDomain(const char* name) noexcept {
        return m_accounting.CreateDomain(name, m_rootDomain);
    }

    [[nodiscard]] const MemoryAccounting& Accounting() const noexcept { return m_accounting; }
    [[nodiscard]] MemoryAccounting& Accounting() noexcept { return m_accounting; }

    void SetRejectZeroSize(bool reject) noexcept { m_rejectZeroSize = reject; }
    [[nodiscard]] bool RejectsZeroSize() const noexcept { return m_rejectZeroSize; }

    void SetBudgetBytes(uint64_t maxLiveBytes) noexcept {
        m_budgetEnabled = true;
        m_budgetBytes = maxLiveBytes;
    }

    void ClearBudget() noexcept {
        m_budgetEnabled = false;
        m_budgetBytes = std::numeric_limits<uint64_t>::max();
    }

    [[nodiscard]] bool IsBudgetEnabled() const noexcept { return m_budgetEnabled; }
    [[nodiscard]] uint64_t BudgetBytes() const noexcept { return m_budgetBytes; }

    // One-shot exact N-th valid allocation failure (1-based; 0 disarms).
    // Calls 1..(N-1) succeed, call N fails with OutOfMemory, calls (N+1).. succeed.
    void ArmFailOnNth(uint64_t oneBasedNth) noexcept {
        m_failOnNth = oneBasedNth;
        m_armedCallCounter = 0u;
        m_nthFaultTriggered = false;
        m_failSubsequentAfterNth = false;
    }

    // Sticky exact N-th valid allocation failure (1-based; 0 disarms).
    // Calls 1..(N-1) succeed; call N and every subsequent valid allocation fail until disarmed.
    void ArmFailFromNth(uint64_t oneBasedNth) noexcept {
        m_failOnNth = oneBasedNth;
        m_armedCallCounter = 0u;
        m_nthFaultTriggered = false;
        m_failSubsequentAfterNth = (oneBasedNth != 0u);
    }

    void DisarmFailOnNth() noexcept {
        m_failOnNth = 0u;
        m_armedCallCounter = 0u;
        m_nthFaultTriggered = false;
        m_failSubsequentAfterNth = false;
    }

    void ArmPeriodicFault(uint32_t period, uint32_t phaseOffset = 0u) noexcept {
        m_periodicPeriod = period;
        m_periodicCounter = (period != 0u) ? (phaseOffset % period) : 0u;
    }

    void DisarmPeriodicFault() noexcept {
        m_periodicPeriod = 0u;
        m_periodicCounter = 0u;
    }

    void DisarmAllFaults() noexcept {
        ClearBudget();
        DisarmFailOnNth();
        DisarmPeriodicFault();
    }

    void ResetWindowPeak() noexcept { m_windowPeakBytes = m_heap.ActiveBytes(); }

    [[nodiscard]] void* AllocateForDomain(MemoryDomainId domain, size_t sizeBytes, size_t alignment) noexcept {
        ++m_totalRequests;
        const uint64_t req = static_cast<uint64_t>(sizeBytes);

        // 0. Reject invalid accounting domains before touching fault counters.
        if (domain >= m_accounting.DomainCount()) {
            ++m_accountingMismatchCount;
            return nullptr;
        }

        // 1. Validate alignment (must be non-zero power of two) BEFORE fault counters.
        if (!IsValidAlignment(alignment)) {
            ++m_invalidAlignmentFailures;
            (void)m_accounting.OnAllocateFailed(domain, req, alignment, ErrorCode::InvalidAlignment);
            return nullptr;
        }

        // 2. Zero-size guard (strict rejection by default; tracked when permitted).
        if (sizeBytes == 0u) {
            if (m_rejectZeroSize) {
                ++m_zeroSizeRejections;
                (void)m_accounting.OnAllocateFailed(domain, 0u, alignment, ErrorCode::InvalidArgument);
                return nullptr;
            }
            ++m_zeroSizeAllocations;
        }

        // 3. Overflow guards (alignment round-up, header+padding total, and uint64_t live sum)
        //    BEFORE advancing fault counters so malformed requests never consume an N-th slot.
        size_t alignedCheck = 0u;
        if (!AlignUpChecked(sizeBytes, alignment, alignedCheck)) {
            ++m_overflowFailures;
            (void)m_accounting.OnAllocateFailed(domain, req, alignment, ErrorCode::SizeOverflow);
            return nullptr;
        }
        constexpr size_t kHeaderAlignment = alignof(uint64_t);
        constexpr size_t kRawHeaderBytes = sizeof(uint64_t) * 2u + sizeof(size_t) * 2u + sizeof(void*);
        constexpr size_t kHeaderReserveBytes =
            ((kRawHeaderBytes + kHeaderAlignment - 1u) / kHeaderAlignment) * kHeaderAlignment;
        const size_t effectiveAlign = alignment > kHeaderAlignment ? alignment : kHeaderAlignment;
        size_t overhead = 0u;
        size_t totalWithHeader = 0u;
        if (!CheckAddSize(kHeaderReserveBytes, effectiveAlign - 1u, overhead) ||
            !CheckAddSize(overhead, sizeBytes, totalWithHeader)) {
            ++m_overflowFailures;
            (void)m_accounting.OnAllocateFailed(domain, req, alignment, ErrorCode::SizeOverflow);
            return nullptr;
        }
        const uint64_t live = m_heap.ActiveBytes();
        if (req > std::numeric_limits<uint64_t>::max() - live) {
            ++m_overflowFailures;
            (void)m_accounting.OnAllocateFailed(domain, req, alignment, ErrorCode::SizeOverflow);
            return nullptr;
        }

        // 4. Deterministic exact N-th (or sticky from-N-th) OOM fault injection.
        if (m_failOnNth != 0u) {
            if (m_armedCallCounter < std::numeric_limits<uint64_t>::max()) {
                ++m_armedCallCounter;
            }
            const bool shouldFail = m_failSubsequentAfterNth ? (m_armedCallCounter >= m_failOnNth)
                                                             : (m_armedCallCounter == m_failOnNth);
            if (shouldFail) {
                m_nthFaultTriggered = true;
                ++m_injectedFailures;
                ++m_nthFailures;
                (void)m_accounting.OnAllocateFailed(domain, req, alignment, ErrorCode::OutOfMemory);
                return nullptr;
            }
        }

        // 5. Periodic OOM fault injection (modular increment prevents uint32 wrap issues).
        if (m_periodicPeriod != 0u) {
            m_periodicCounter = (m_periodicCounter + 1u) % m_periodicPeriod;
            if (m_periodicCounter == 0u) {
                ++m_injectedFailures;
                ++m_periodicFailures;
                (void)m_accounting.OnAllocateFailed(domain, req, alignment, ErrorCode::OutOfMemory);
                return nullptr;
            }
        }

        // 6. Hard live-byte cap (overflow-safe subtraction check).
        if (m_budgetEnabled && (req > m_budgetBytes || live > m_budgetBytes - req)) {
            ++m_injectedFailures;
            ++m_budgetFailures;
            (void)m_accounting.OnAllocateFailed(domain, req, alignment, ErrorCode::OutOfMemory);
            return nullptr;
        }

        // 7. Backing allocation + returned-pointer alignment verification + atomic ledger booking.
        void* ptr = m_heap.Allocate(sizeBytes, alignment);
        if (ptr == nullptr) {
            ++m_backendOomFailures;
            (void)m_accounting.OnAllocateFailed(domain, req, alignment, ErrorCode::OutOfMemory);
            return nullptr;
        }
        const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
        if ((addr & (static_cast<uintptr_t>(alignment) - 1u)) != 0u) {
            (void)m_heap.Deallocate(ptr, sizeBytes, alignment);
            ++m_alignmentViolations;
            (void)m_accounting.OnAllocateFailed(domain, req, alignment, ErrorCode::InvalidAlignment);
            return nullptr;
        }
        if (!m_accounting.OnAllocate(domain, req, req)) {
            (void)m_heap.Deallocate(ptr, sizeBytes, alignment);
            ++m_accountingMismatchCount;
            return nullptr;
        }
        if (alignment > m_maxObservedAlignment) {
            m_maxObservedAlignment = alignment;
        }
        const uint64_t nowActive = m_heap.ActiveBytes();
        if (nowActive > m_peakBytes) {
            m_peakBytes = nowActive;
        }
        if (nowActive > m_windowPeakBytes) {
            m_windowPeakBytes = nowActive;
        }
        return ptr;
    }

    [[nodiscard]] bool DeallocateForDomain(MemoryDomainId domain, void* ptr, size_t sizeBytes,
                                           size_t alignment) noexcept {
        if (domain >= m_accounting.DomainCount()) {
            ++m_accountingMismatchCount;
            return false;
        }
        const bool ok = m_heap.Deallocate(ptr, sizeBytes, alignment);
        if (ok) {
            const uint64_t req = static_cast<uint64_t>(sizeBytes);
            if (!m_accounting.OnFree(domain, req, req, false)) {
                ++m_accountingMismatchCount;
                return false;
            }
        }
        return ok;
    }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        return AllocateForDomain(m_rootDomain, sizeBytes, alignment);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        return DeallocateForDomain(m_rootDomain, ptr, sizeBytes, alignment);
    }

    [[nodiscard]] uint64_t ActiveCount() const noexcept { return m_heap.ActiveCount(); }
    [[nodiscard]] uint64_t ActiveBytes() const noexcept { return m_heap.ActiveBytes(); }
    [[nodiscard]] uint64_t TotalAllocations() const noexcept { return m_heap.TotalAllocationCount(); }
    [[nodiscard]] uint64_t TotalDeallocations() const noexcept { return m_heap.TotalDeallocationCount(); }
    [[nodiscard]] uint64_t InvalidDeallocations() const noexcept { return m_heap.InvalidDeallocationCount(); }
    [[nodiscard]] uint64_t CrossContextDeallocations() const noexcept { return m_heap.CrossContextDeallocationCount(); }
    [[nodiscard]] uint64_t TotalRequests() const noexcept { return m_totalRequests; }
    [[nodiscard]] uint64_t InjectedFailures() const noexcept { return m_injectedFailures; }
    [[nodiscard]] uint64_t NthFailures() const noexcept { return m_nthFailures; }
    [[nodiscard]] uint64_t PeriodicFailures() const noexcept { return m_periodicFailures; }
    [[nodiscard]] uint64_t BudgetFailures() const noexcept { return m_budgetFailures; }
    [[nodiscard]] uint64_t BackendOomFailures() const noexcept { return m_backendOomFailures; }
    [[nodiscard]] uint64_t InvalidAlignmentFailures() const noexcept { return m_invalidAlignmentFailures; }
    [[nodiscard]] uint64_t ZeroSizeRejections() const noexcept { return m_zeroSizeRejections; }
    [[nodiscard]] uint64_t ZeroSizeAllocations() const noexcept { return m_zeroSizeAllocations; }
    [[nodiscard]] uint64_t OverflowFailures() const noexcept { return m_overflowFailures; }
    [[nodiscard]] uint64_t AccountingMismatches() const noexcept { return m_accountingMismatchCount; }
    [[nodiscard]] uint64_t AlignmentViolations() const noexcept { return m_alignmentViolations; }
    [[nodiscard]] size_t MaxObservedAlignment() const noexcept { return m_maxObservedAlignment; }
    [[nodiscard]] uint64_t PeakBytes() const noexcept { return m_peakBytes; }
    [[nodiscard]] uint64_t WindowPeakBytes() const noexcept { return m_windowPeakBytes; }
    [[nodiscard]] bool NthFaultTriggered() const noexcept { return m_nthFaultTriggered; }
    [[nodiscard]] uint64_t ArmedCallCount() const noexcept { return m_armedCallCounter; }
    [[nodiscard]] bool IsFailOnNthArmed() const noexcept { return m_failOnNth != 0u; }

    [[nodiscard]] AllocatorSnapshot Snapshot() const noexcept {
        return AllocatorSnapshot{
            m_heap.ActiveCount(),
            m_heap.ActiveBytes(),
            m_heap.TotalAllocationCount(),
            m_heap.TotalDeallocationCount(),
            m_heap.InvalidDeallocationCount(),
            m_heap.CrossContextDeallocationCount(),
            m_injectedFailures,
            m_accountingMismatchCount,
            m_alignmentViolations,
        };
    }

    // Verifies live heap counters match MemoryAccounting global + root + all sub-domains,
    // with zero invalid/cross-context frees, zero mismatches, and zero alignment violations.
    [[nodiscard]] bool VerifyLedgerParity() const noexcept {
        if (m_accountingMismatchCount != 0u || m_alignmentViolations != 0u ||
            m_heap.InvalidDeallocationCount() != 0u || m_heap.CrossContextDeallocationCount() != 0u) {
            return false;
        }
        const uint64_t heapBytes = m_heap.ActiveBytes();
        const uint64_t heapCount = m_heap.ActiveCount();
        const MemoryGlobalStats g = m_accounting.Global();
        if (g.activeBytes != heapBytes || g.requestedBytes != heapBytes || g.reservedBytes != heapBytes ||
            g.pendingFreeBytes != 0u) {
            return false;
        }
        const MemoryDomainStats root = m_accounting.Stats(m_rootDomain);
        if (root.activeBytes != heapBytes || root.requestedBytes != heapBytes || root.reservedBytes != heapBytes ||
            root.pendingFreeBytes != 0u || root.allocationCount < root.releaseCount ||
            (root.allocationCount - root.releaseCount) != heapCount) {
            return false;
        }
        const size_t domainCount = m_accounting.DomainCount();
        for (size_t i = 0u; i < domainCount; ++i) {
            const MemoryDomainStats st = m_accounting.Stats(static_cast<MemoryDomainId>(i));
            if (st.activeBytes != st.requestedBytes || st.activeBytes != st.reservedBytes ||
                st.pendingFreeBytes != 0u || st.allocationCount < st.releaseCount) {
                return false;
            }
        }
        return true;
    }

    // Strict three-phase rollback check: live count/bytes unchanged, no new error counters,
    // and full heap-vs-accounting parity preserved.
    [[nodiscard]] bool MatchesLiveSnapshot(const AllocatorSnapshot& before) const noexcept {
        return m_heap.ActiveCount() == before.activeCount && m_heap.ActiveBytes() == before.activeBytes &&
               m_heap.InvalidDeallocationCount() == before.invalidDeallocations &&
               m_heap.CrossContextDeallocationCount() == before.crossContextDeallocations &&
               m_accountingMismatchCount == before.accountingMismatches &&
               m_alignmentViolations == before.alignmentViolations && VerifyLedgerParity();
    }

    [[nodiscard]] bool IsZeroLeakClean() const noexcept {
        if (!VerifyLedgerParity()) {
            return false;
        }
        if (m_heap.ActiveCount() != 0u || m_heap.ActiveBytes() != 0u ||
            m_heap.TotalAllocationCount() != m_heap.TotalDeallocationCount()) {
            return false;
        }
        const size_t domainCount = m_accounting.DomainCount();
        for (size_t i = 0u; i < domainCount; ++i) {
            const MemoryDomainStats st = m_accounting.Stats(static_cast<MemoryDomainId>(i));
            if (st.activeBytes != 0u || st.reservedBytes != 0u || st.pendingFreeBytes != 0u ||
                st.requestedBytes != 0u || st.allocationCount != st.releaseCount) {
                return false;
            }
        }
        return true;
    }

private:
    uint64_t m_instanceId = 0u;
    HeapAllocator m_heap{};
    MemoryAccounting m_accounting{};
    MemoryDomainId m_rootDomain = kInvalidMemoryDomain;

    bool m_rejectZeroSize = true;
    bool m_budgetEnabled = false;
    uint64_t m_budgetBytes = std::numeric_limits<uint64_t>::max();
    uint64_t m_failOnNth = 0u;
    uint64_t m_armedCallCounter = 0u;
    bool m_nthFaultTriggered = false;
    bool m_failSubsequentAfterNth = false;
    uint32_t m_periodicPeriod = 0u;
    uint32_t m_periodicCounter = 0u;

    uint64_t m_totalRequests = 0u;
    uint64_t m_injectedFailures = 0u;
    uint64_t m_nthFailures = 0u;
    uint64_t m_periodicFailures = 0u;
    uint64_t m_budgetFailures = 0u;
    uint64_t m_backendOomFailures = 0u;
    uint64_t m_invalidAlignmentFailures = 0u;
    uint64_t m_zeroSizeRejections = 0u;
    uint64_t m_zeroSizeAllocations = 0u;
    uint64_t m_overflowFailures = 0u;
    uint64_t m_accountingMismatchCount = 0u;
    uint64_t m_alignmentViolations = 0u;
    size_t m_maxObservedAlignment = 0u;
    uint64_t m_peakBytes = 0u;
    uint64_t m_windowPeakBytes = 0u;
};

// Lightweight domain adapter sharing one parent BudgetFaultAllocator while attributing
// allocations to a dedicated subsystem MemoryDomainId.
class DomainAllocatorAdapter final : public IAllocator {
public:
    DomainAllocatorAdapter(BudgetFaultAllocator& parent, MemoryDomainId domain) noexcept
        : m_parent(parent), m_domain(domain), m_instanceId(parent.InstanceId()) {}

    ~DomainAllocatorAdapter() override = default;

    DomainAllocatorAdapter(const DomainAllocatorAdapter&) = delete;
    DomainAllocatorAdapter& operator=(const DomainAllocatorAdapter&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }
    [[nodiscard]] MemoryDomainId Domain() const noexcept { return m_domain; }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        return m_parent.AllocateForDomain(m_domain, sizeBytes, alignment);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        return m_parent.DeallocateForDomain(m_domain, ptr, sizeBytes, alignment);
    }

private:
    BudgetFaultAllocator& m_parent;
    MemoryDomainId m_domain = kInvalidMemoryDomain;
    uint64_t m_instanceId = 0u;
};

} // namespace nova::stress_oom
