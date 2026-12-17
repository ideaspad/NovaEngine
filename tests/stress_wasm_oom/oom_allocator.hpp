#pragma once

#include <stddef.h>
#include <stdint.h>
#include <limits>
#include <atomic>

#include <foundation.hpp>

namespace nova::stress_oom {

// Deterministic byte-capped and fault-injecting allocator wrapping nova::HeapAllocator.
// Supports:
//   - Hard live-byte cap (SetBudgetBytes / ClearBudget)
//   - Exact N-th allocation failure sweep (ArmFailOnNth)
//   - Periodic fault injection (ArmPeriodicFault)
//   - Per-subsystem MemoryAccounting domain attribution via DomainAllocatorAdapter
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

    void SetBudgetBytes(uint64_t maxLiveBytes) noexcept {
        m_budgetEnabled = true;
        m_budgetBytes = maxLiveBytes;
    }

    void ClearBudget() noexcept {
        m_budgetEnabled = false;
        m_budgetBytes = std::numeric_limits<uint64_t>::max();
    }

    void ArmFailOnNth(uint64_t oneBasedNth) noexcept {
        m_failOnNth = oneBasedNth;
        m_armedCallCounter = 0u;
    }

    void DisarmFailOnNth() noexcept {
        m_failOnNth = 0u;
        m_armedCallCounter = 0u;
    }

    void ArmPeriodicFault(uint32_t period, uint32_t phaseOffset = 0u) noexcept {
        m_periodicPeriod = period;
        m_periodicCounter = phaseOffset;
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
        if (m_failOnNth != 0u) {
            ++m_armedCallCounter;
            if (m_armedCallCounter == m_failOnNth) {
                ++m_injectedFailures;
                ++m_nthFailures;
                (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                    ErrorCode::OutOfMemory);
                return nullptr;
            }
        }
        if (m_periodicPeriod != 0u) {
            ++m_periodicCounter;
            if ((m_periodicCounter % m_periodicPeriod) == 0u) {
                ++m_injectedFailures;
                ++m_periodicFailures;
                (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                    ErrorCode::OutOfMemory);
                return nullptr;
            }
        }
        const uint64_t live = m_heap.ActiveBytes();
        const uint64_t req = static_cast<uint64_t>(sizeBytes);
        if (m_budgetEnabled && (req > m_budgetBytes || live > m_budgetBytes - req)) {
            ++m_injectedFailures;
            ++m_budgetFailures;
            (void)m_accounting.OnAllocateFailed(domain, req, alignment, ErrorCode::OutOfMemory);
            return nullptr;
        }
        void* ptr = m_heap.Allocate(sizeBytes, alignment);
        if (ptr == nullptr) {
            ++m_backendOomFailures;
            (void)m_accounting.OnAllocateFailed(domain, req, alignment, ErrorCode::OutOfMemory);
            return nullptr;
        }
        (void)m_accounting.OnAllocate(domain, req, req);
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
        const bool ok = m_heap.Deallocate(ptr, sizeBytes, alignment);
        if (ok) {
            const uint64_t req = static_cast<uint64_t>(sizeBytes);
            (void)m_accounting.OnFree(domain, req, req, false);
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
    [[nodiscard]] uint64_t PeakBytes() const noexcept { return m_peakBytes; }
    [[nodiscard]] uint64_t WindowPeakBytes() const noexcept { return m_windowPeakBytes; }

    [[nodiscard]] bool IsZeroLeakClean() const noexcept {
        const MemoryGlobalStats g = m_accounting.Global();
        return m_heap.ActiveCount() == 0u && m_heap.ActiveBytes() == 0u &&
               m_heap.TotalAllocationCount() == m_heap.TotalDeallocationCount() &&
               m_heap.InvalidDeallocationCount() == 0u && m_heap.CrossContextDeallocationCount() == 0u &&
               g.activeBytes == 0u && g.reservedBytes == 0u && g.pendingFreeBytes == 0u;
    }

private:
    uint64_t m_instanceId = 0u;
    HeapAllocator m_heap{};
    MemoryAccounting m_accounting{};
    MemoryDomainId m_rootDomain = kInvalidMemoryDomain;

    bool m_budgetEnabled = false;
    uint64_t m_budgetBytes = std::numeric_limits<uint64_t>::max();
    uint64_t m_failOnNth = 0u;
    uint64_t m_armedCallCounter = 0u;
    uint32_t m_periodicPeriod = 0u;
    uint32_t m_periodicCounter = 0u;

    uint64_t m_totalRequests = 0u;
    uint64_t m_injectedFailures = 0u;
    uint64_t m_nthFailures = 0u;
    uint64_t m_periodicFailures = 0u;
    uint64_t m_budgetFailures = 0u;
    uint64_t m_backendOomFailures = 0u;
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
