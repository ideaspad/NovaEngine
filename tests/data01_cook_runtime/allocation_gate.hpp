#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <foundation.hpp>

namespace nova::data01 {

// Domain-tagged, budget-enforced, OOM-injecting allocator backed by real
// nova::MemoryAccounting. Every block stamps its originating leaf MemoryDomainId
// inside BlockHeader so deallocations (including cross-commit ReadLease drops
// and GPU deferred teardown) always credit the exact originating domain.
class AllocationGate final : public IAllocator {
public:
    AllocationGate(MemoryAccounting& accounting, MemoryDomainId defaultDomain) noexcept
        : m_instanceId(NextAllocatorInstanceId()), m_accounting(accounting), m_activeDomain(defaultDomain) {}

    ~AllocationGate() override = default;

    AllocationGate(const AllocationGate&) = delete;
    AllocationGate& operator=(const AllocationGate&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    void SetActiveDomain(MemoryDomainId domain) noexcept { m_activeDomain = domain; }
    [[nodiscard]] MemoryDomainId ActiveDomain() const noexcept { return m_activeDomain; }

    void SetDomainBudget(MemoryDomainId watchedDomain, uint64_t maxReservedBytes) noexcept {
        m_budgetEnabled = true;
        m_budgetDomain = watchedDomain;
        m_budgetBytes = maxReservedBytes;
    }

    void ClearBudget() noexcept {
        m_budgetEnabled = false;
        m_budgetDomain = kInvalidMemoryDomain;
        m_budgetBytes = UINT64_MAX;
    }

    // Fail the exact 1-based N-th allocation targeting targetDomain (or any domain if invalid).
    void ArmFailOnNth(uint64_t oneBasedNth, MemoryDomainId targetDomain = kInvalidMemoryDomain) noexcept {
        m_failOnNth = oneBasedNth;
        m_failTargetDomain = targetDomain;
        m_armedCounter = 0;
    }

    void DisarmFailOnNth() noexcept {
        m_failOnNth = 0;
        m_failTargetDomain = kInvalidMemoryDomain;
        m_armedCounter = 0;
    }

    // Fail the next allocation whose requested size >= minBytes in targetDomain (one-shot).
    void ArmFailOnMinSize(size_t minBytes, MemoryDomainId targetDomain = kInvalidMemoryDomain) noexcept {
        m_failMinSize = minBytes;
        m_failMinSizeDomain = targetDomain;
        m_failMinSizeTriggered = false;
    }

    void DisarmFailOnMinSize() noexcept {
        m_failMinSize = 0;
        m_failMinSizeDomain = kInvalidMemoryDomain;
        m_failMinSizeTriggered = false;
    }

    void DisarmAll() noexcept {
        ClearBudget();
        DisarmFailOnNth();
        DisarmFailOnMinSize();
    }

    [[nodiscard]] bool IsDescendantOrSame(MemoryDomainId leaf, MemoryDomainId ancestor) const noexcept {
        if (ancestor == kInvalidMemoryDomain) {
            return false;
        }
        for (MemoryDomainId cursor = leaf; cursor != kInvalidMemoryDomain; cursor = m_accounting.ParentOf(cursor)) {
            if (cursor == ancestor) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] void* AllocateInDomain(MemoryDomainId domain, size_t sizeBytes, size_t alignment) noexcept {
        if (m_instanceId == 0 || domain >= m_accounting.DomainCount()) {
            return nullptr;
        }
        if (!IsValidAlignment(alignment)) {
            ++m_invalidAllocFailures;
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::InvalidAlignment);
            return nullptr;
        }

        const size_t effectiveAlignment = alignment > alignof(BlockHeader) ? alignment : alignof(BlockHeader);
        const size_t reservedBytes = DomainBoundAllocator::ReservedSizeFor(sizeBytes, alignment);
        size_t total = 0;
        if (reservedBytes == 0 || !CheckAddSize(sizeof(BlockHeader), effectiveAlignment - 1, total) ||
            !CheckAddSize(total, reservedBytes, total)) {
            ++m_invalidAllocFailures;
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::SizeOverflow);
            return nullptr;
        }

        // 1) Targeted min-size OOM injection (e.g. texture payload allocation)
        if (m_failMinSize != 0 && !m_failMinSizeTriggered && sizeBytes >= m_failMinSize &&
            (m_failMinSizeDomain == kInvalidMemoryDomain || m_failMinSizeDomain == domain)) {
            m_failMinSizeTriggered = true;
            ++m_minSizeFailures;
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::OutOfMemory);
            return nullptr;
        }

        // 2) Exact N-th allocation OOM injection
        if (m_failOnNth != 0 && (m_failTargetDomain == kInvalidMemoryDomain || m_failTargetDomain == domain)) {
            ++m_armedCounter;
            if (m_armedCounter == m_failOnNth) {
                ++m_nthFailures;
                (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                    ErrorCode::OutOfMemory);
                return nullptr;
            }
        }

        // 3) Hard domain budget cap check
        if (m_budgetEnabled && IsDescendantOrSame(domain, m_budgetDomain)) {
            const uint64_t currentReserved = m_accounting.Stats(m_budgetDomain).reservedBytes;
            const uint64_t addBytes = static_cast<uint64_t>(reservedBytes);
            if (addBytes > m_budgetBytes || currentReserved > m_budgetBytes - addBytes) {
                ++m_budgetFailures;
                (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                    ErrorCode::OutOfMemory);
                return nullptr;
            }
        }

        void* rawBase = malloc(total);
        if (rawBase == nullptr) {
            ++m_backendOomFailures;
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::OutOfMemory);
            return nullptr;
        }

        const uintptr_t start = reinterpret_cast<uintptr_t>(rawBase) + sizeof(BlockHeader);
        const uintptr_t aligned =
            (start + (effectiveAlignment - 1)) & ~(static_cast<uintptr_t>(effectiveAlignment) - 1);

        BlockHeader header{};
        header.magic = kMagic;
        header.ownerInstanceId = m_instanceId;
        header.domain = domain;
        header.requestedSize = sizeBytes;
        header.reservedSize = reservedBytes;
        header.requestedAlignment = alignment;
        header.rawBase = rawBase;
        memcpy(reinterpret_cast<void*>(aligned - sizeof(BlockHeader)), &header, sizeof(BlockHeader));

        if (!m_accounting.OnAllocate(domain, static_cast<uint64_t>(sizeBytes),
                                     static_cast<uint64_t>(reservedBytes))) {
            free(rawBase);
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::Overflow);
            return nullptr;
        }

        ++m_activeBlocks;
        ++m_domainActiveBlocks[domain];
        ++m_totalAllocations;
        return reinterpret_cast<void*>(aligned);
    }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        return AllocateInDomain(m_activeDomain, sizeBytes, alignment);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        if (ptr == nullptr || !IsValidAlignment(alignment)) {
            ++m_invalidFreeCount;
            return false;
        }
        BlockHeader header{};
        memcpy(&header, reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(ptr) - sizeof(BlockHeader)),
               sizeof(BlockHeader));
        if (header.magic != kMagic) {
            ++m_invalidFreeCount;
            return false;
        }
        if (header.ownerInstanceId != m_instanceId) {
            ++m_crossContextFreeCount;
            return false;
        }
        if (header.requestedSize != sizeBytes || header.requestedAlignment != alignment) {
            ++m_invalidFreeCount;
            return false;
        }
        if (header.domain >= m_accounting.DomainCount()) {
            ++m_invalidFreeCount;
            return false;
        }
        if (!m_accounting.OnFree(header.domain, static_cast<uint64_t>(header.requestedSize),
                                 static_cast<uint64_t>(header.reservedSize), false)) {
            ++m_invalidFreeCount;
            return false;
        }
        header.magic = 0;
        memcpy(reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(ptr) - sizeof(BlockHeader)), &header,
               sizeof(BlockHeader));
        free(header.rawBase);
        --m_activeBlocks;
        --m_domainActiveBlocks[header.domain];
        ++m_totalDeallocations;
        return true;
    }

    [[nodiscard]] uint64_t ActiveBlocks() const noexcept { return m_activeBlocks; }
    [[nodiscard]] uint64_t ActiveBlocksForDomain(MemoryDomainId domain) const noexcept {
        return domain < MemoryAccounting::kMaxDomains ? m_domainActiveBlocks[domain] : 0;
    }
    [[nodiscard]] uint64_t TotalAllocations() const noexcept { return m_totalAllocations; }
    [[nodiscard]] uint64_t TotalDeallocations() const noexcept { return m_totalDeallocations; }
    [[nodiscard]] uint64_t InvalidFreeCount() const noexcept { return m_invalidFreeCount; }
    [[nodiscard]] uint64_t CrossContextFreeCount() const noexcept { return m_crossContextFreeCount; }
    [[nodiscard]] uint64_t BudgetFailures() const noexcept { return m_budgetFailures; }
    [[nodiscard]] uint64_t NthFailures() const noexcept { return m_nthFailures; }
    [[nodiscard]] uint64_t MinSizeFailures() const noexcept { return m_minSizeFailures; }
    [[nodiscard]] bool MinSizeTriggered() const noexcept { return m_failMinSizeTriggered; }
    [[nodiscard]] uint64_t ArmedCounter() const noexcept { return m_armedCounter; }

    [[nodiscard]] bool IsZeroLeakClean() const noexcept {
        const MemoryGlobalStats g = m_accounting.Global();
        return m_activeBlocks == 0 && m_totalAllocations == m_totalDeallocations && m_invalidFreeCount == 0 &&
               m_crossContextFreeCount == 0 && g.activeBytes == 0 && g.reservedBytes == 0 && g.requestedBytes == 0 &&
               g.pendingFreeBytes == 0;
    }

private:
    struct BlockHeader {
        uint64_t magic;
        uint64_t ownerInstanceId;
        MemoryDomainId domain;
        uint32_t padding;
        size_t requestedSize;
        size_t reservedSize;
        size_t requestedAlignment;
        void* rawBase;
    };
    static_assert(sizeof(BlockHeader) % alignof(BlockHeader) == 0);
    static constexpr uint64_t kMagic = UINT64_C(0x4E4F564144303147);

    uint64_t m_instanceId = 0;
    MemoryAccounting& m_accounting;
    MemoryDomainId m_activeDomain = kInvalidMemoryDomain;

    bool m_budgetEnabled = false;
    MemoryDomainId m_budgetDomain = kInvalidMemoryDomain;
    uint64_t m_budgetBytes = UINT64_MAX;

    uint64_t m_failOnNth = 0;
    MemoryDomainId m_failTargetDomain = kInvalidMemoryDomain;
    uint64_t m_armedCounter = 0;

    size_t m_failMinSize = 0;
    MemoryDomainId m_failMinSizeDomain = kInvalidMemoryDomain;
    bool m_failMinSizeTriggered = false;

    uint64_t m_activeBlocks = 0;
    uint64_t m_domainActiveBlocks[MemoryAccounting::kMaxDomains]{};
    uint64_t m_totalAllocations = 0;
    uint64_t m_totalDeallocations = 0;
    uint64_t m_invalidFreeCount = 0;
    uint64_t m_crossContextFreeCount = 0;
    uint64_t m_invalidAllocFailures = 0;
    uint64_t m_budgetFailures = 0;
    uint64_t m_nthFailures = 0;
    uint64_t m_minSizeFailures = 0;
    uint64_t m_backendOomFailures = 0;
};

class DomainScope {
public:
    DomainScope(AllocationGate& gate, MemoryDomainId domain) noexcept
        : m_gate(gate), m_previous(gate.ActiveDomain()) {
        m_gate.SetActiveDomain(domain);
    }
    ~DomainScope() { m_gate.SetActiveDomain(m_previous); }
    DomainScope(const DomainScope&) = delete;
    DomainScope& operator=(const DomainScope&) = delete;

private:
    AllocationGate& m_gate;
    MemoryDomainId m_previous = kInvalidMemoryDomain;
};

class FixedDomainView final : public IAllocator {
public:
    FixedDomainView(AllocationGate& parent, MemoryDomainId domain) noexcept
        : m_parent(parent), m_domain(domain) {}

    ~FixedDomainView() override = default;
    FixedDomainView(const FixedDomainView&) = delete;
    FixedDomainView& operator=(const FixedDomainView&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_parent.InstanceId(); }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }
    [[nodiscard]] MemoryDomainId Domain() const noexcept { return m_domain; }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        return m_parent.AllocateInDomain(m_domain, sizeBytes, alignment);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        return m_parent.Deallocate(ptr, sizeBytes, alignment);
    }

private:
    AllocationGate& m_parent;
    MemoryDomainId m_domain = kInvalidMemoryDomain;
};

} // namespace nova::data01
