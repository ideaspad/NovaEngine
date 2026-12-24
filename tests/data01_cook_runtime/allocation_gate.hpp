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
        m_failOnNthTriggered = false;
    }

    void DisarmFailOnNth() noexcept {
        m_failOnNth = 0;
        m_failTargetDomain = kInvalidMemoryDomain;
        m_armedCounter = 0;
        m_failOnNthTriggered = false;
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
        if (!IsValidDomain(leaf) || !IsValidDomain(ancestor)) {
            return false;
        }
        MemoryDomainId cursor = leaf;
        for (size_t steps = 0; steps < MemoryAccounting::kMaxDomains && cursor != kInvalidMemoryDomain; ++steps) {
            if (cursor == ancestor) {
                return true;
            }
            cursor = m_accounting.ParentOf(cursor);
        }
        return false;
    }

    [[nodiscard]] void* AllocateInDomain(MemoryDomainId domain, size_t sizeBytes, size_t alignment) noexcept {
        if (m_instanceId == 0 || !IsValidDomain(domain)) {
            SaturatingInc(m_invalidAllocFailures);
            return nullptr;
        }
        if (!IsValidAlignment(alignment)) {
            SaturatingInc(m_invalidAllocFailures);
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::InvalidAlignment);
            return nullptr;
        }

        const size_t effectiveAlignment = alignment > alignof(BlockHeader) ? alignment : alignof(BlockHeader);
        size_t reservedBytes = 0;
        size_t total = 0;
        if (!AlignUpChecked(sizeBytes == 0 ? 1u : sizeBytes, effectiveAlignment, reservedBytes) || reservedBytes == 0 ||
            !CheckAddSize(sizeof(BlockHeader), effectiveAlignment - 1u, total) ||
            !CheckAddSize(total, reservedBytes, total)) {
            SaturatingInc(m_invalidAllocFailures);
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::SizeOverflow);
            return nullptr;
        }

        if (m_activeBlocks == UINT64_MAX || m_domainActiveBlocks[domain] == UINT64_MAX ||
            m_totalAllocations == UINT64_MAX) {
            SaturatingInc(m_invalidAllocFailures);
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::Overflow);
            return nullptr;
        }

        // 1) Targeted min-size OOM injection (e.g. texture payload allocation)
        if (m_failMinSize != 0 && !m_failMinSizeTriggered && sizeBytes >= m_failMinSize &&
            (m_failMinSizeDomain == kInvalidMemoryDomain || m_failMinSizeDomain == domain)) {
            m_failMinSizeTriggered = true;
            SaturatingInc(m_minSizeFailures);
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::OutOfMemory);
            return nullptr;
        }

        // 2) Exact N-th allocation OOM injection (strict one-shot, saturation-safe counter)
        if (m_failOnNth != 0 && (m_failTargetDomain == kInvalidMemoryDomain || m_failTargetDomain == domain)) {
            SaturatingInc(m_armedCounter);
            if (!m_failOnNthTriggered && m_armedCounter == m_failOnNth) {
                m_failOnNthTriggered = true;
                SaturatingInc(m_nthFailures);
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
                SaturatingInc(m_budgetFailures);
                (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                    ErrorCode::OutOfMemory);
                return nullptr;
            }
        }

        void* rawBase = malloc(total);
        if (rawBase == nullptr) {
            SaturatingInc(m_backendOomFailures);
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::OutOfMemory);
            return nullptr;
        }

        const uintptr_t rawAddr = reinterpret_cast<uintptr_t>(rawBase);
        const uintptr_t alignMask = static_cast<uintptr_t>(effectiveAlignment) - 1u;
        if (rawAddr > UINTPTR_MAX - sizeof(BlockHeader) ||
            rawAddr + sizeof(BlockHeader) > UINTPTR_MAX - alignMask) {
            free(rawBase);
            SaturatingInc(m_invalidAllocFailures);
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::SizeOverflow);
            return nullptr;
        }
        const uintptr_t start = rawAddr + sizeof(BlockHeader);
        const uintptr_t aligned = (start + alignMask) & ~alignMask;
        if (aligned < sizeof(BlockHeader) || (aligned & alignMask) != 0u) {
            free(rawBase);
            SaturatingInc(m_invalidAllocFailures);
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::InvalidAlignment);
            return nullptr;
        }
        const uintptr_t headerAddr = aligned - sizeof(BlockHeader);
        if (headerAddr < rawAddr || (headerAddr - rawAddr) >= effectiveAlignment) {
            free(rawBase);
            SaturatingInc(m_invalidAllocFailures);
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::SizeOverflow);
            return nullptr;
        }

        if (!m_accounting.OnAllocate(domain, static_cast<uint64_t>(sizeBytes),
                                     static_cast<uint64_t>(reservedBytes))) {
            free(rawBase);
            SaturatingInc(m_invalidAllocFailures);
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::Overflow);
            return nullptr;
        }

        BlockHeader header{};
        header.magic = kMagic;
        header.ownerInstanceId = m_instanceId;
        header.domain = domain;
        header.padding = 0u;
        header.requestedSize = sizeBytes;
        header.reservedSize = reservedBytes;
        header.requestedAlignment = alignment;
        header.rawBase = rawBase;
        memcpy(reinterpret_cast<void*>(headerAddr), &header, sizeof(BlockHeader));

        ++m_activeBlocks;
        ++m_domainActiveBlocks[domain];
        ++m_totalAllocations;
        return reinterpret_cast<void*>(aligned);
    }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        return AllocateInDomain(m_activeDomain, sizeBytes, alignment);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
        if (m_instanceId == 0 || ptr == nullptr || !IsValidAlignment(alignment)) {
            SaturatingInc(m_invalidFreeCount);
            return false;
        }
        const size_t effectiveAlignment = alignment > alignof(BlockHeader) ? alignment : alignof(BlockHeader);
        if (addr < sizeof(BlockHeader) || (addr & (static_cast<uintptr_t>(effectiveAlignment) - 1u)) != 0u) {
            SaturatingInc(m_invalidFreeCount);
            return false;
        }
        const uintptr_t headerAddr = addr - sizeof(BlockHeader);
        void* headerPtr = reinterpret_cast<void*>(headerAddr);
        BlockHeader header{};
        memcpy(&header, headerPtr, sizeof(BlockHeader));
        if (header.magic != kMagic) {
            SaturatingInc(m_invalidFreeCount);
            return false;
        }
        if (header.ownerInstanceId != m_instanceId) {
            SaturatingInc(m_crossContextFreeCount);
            return false;
        }
        size_t expectedReserved = 0;
        if (!AlignUpChecked(sizeBytes == 0 ? 1u : sizeBytes, effectiveAlignment, expectedReserved) ||
            expectedReserved == 0) {
            SaturatingInc(m_invalidFreeCount);
            return false;
        }
        const uintptr_t baseAddr = reinterpret_cast<uintptr_t>(header.rawBase);
        if (header.requestedSize != sizeBytes || header.requestedAlignment != alignment ||
            header.reservedSize != expectedReserved || header.rawBase == nullptr || baseAddr > headerAddr ||
            (headerAddr - baseAddr) >= effectiveAlignment) {
            SaturatingInc(m_invalidFreeCount);
            return false;
        }
        if (!IsValidDomain(header.domain) || m_activeBlocks == 0 || m_domainActiveBlocks[header.domain] == 0 ||
            m_totalDeallocations == UINT64_MAX) {
            SaturatingInc(m_invalidFreeCount);
            return false;
        }
        if (!m_accounting.OnFree(header.domain, static_cast<uint64_t>(header.requestedSize),
                                 static_cast<uint64_t>(header.reservedSize), false)) {
            SaturatingInc(m_invalidFreeCount);
            return false;
        }
        ZeroHeaderMagic(headerPtr);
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
    [[nodiscard]] uint64_t InvalidAllocFailures() const noexcept { return m_invalidAllocFailures; }
    [[nodiscard]] uint64_t BackendOomFailures() const noexcept { return m_backendOomFailures; }
    [[nodiscard]] uint64_t BudgetFailures() const noexcept { return m_budgetFailures; }
    [[nodiscard]] uint64_t NthFailures() const noexcept { return m_nthFailures; }
    [[nodiscard]] bool NthTriggered() const noexcept { return m_failOnNthTriggered; }
    [[nodiscard]] uint64_t MinSizeFailures() const noexcept { return m_minSizeFailures; }
    [[nodiscard]] bool MinSizeTriggered() const noexcept { return m_failMinSizeTriggered; }
    [[nodiscard]] uint64_t ArmedCounter() const noexcept { return m_armedCounter; }

    [[nodiscard]] bool IsZeroLeakClean() const noexcept {
        for (size_t i = 0; i < MemoryAccounting::kMaxDomains; ++i) {
            if (m_domainActiveBlocks[i] != 0u) {
                return false;
            }
        }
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
    static_assert(offsetof(BlockHeader, magic) == 0);
    static constexpr uint64_t kMagic = UINT64_C(0x4E4F564144303147);

    [[nodiscard]] bool IsValidDomain(MemoryDomainId domain) const noexcept {
        return domain < MemoryAccounting::kMaxDomains && domain < m_accounting.DomainCount();
    }

    static void SaturatingInc(uint64_t& counter) noexcept {
        if (counter < UINT64_MAX) {
            ++counter;
        }
    }

    // Zero header magic via volatile byte writes so DSE cannot eliminate the
    // wipe before free() and stale/reused heap blocks cannot match kMagic.
    static void ZeroHeaderMagic(void* headerPtr) noexcept {
        volatile unsigned char* magicBytes = static_cast<volatile unsigned char*>(headerPtr);
        for (size_t i = 0; i < sizeof(uint64_t); ++i) {
            magicBytes[i] = 0;
        }
    }

    uint64_t m_instanceId = 0;
    MemoryAccounting& m_accounting;
    MemoryDomainId m_activeDomain = kInvalidMemoryDomain;

    bool m_budgetEnabled = false;
    MemoryDomainId m_budgetDomain = kInvalidMemoryDomain;
    uint64_t m_budgetBytes = UINT64_MAX;

    uint64_t m_failOnNth = 0;
    MemoryDomainId m_failTargetDomain = kInvalidMemoryDomain;
    uint64_t m_armedCounter = 0;
    bool m_failOnNthTriggered = false;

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
    ~DomainScope() noexcept { m_gate.SetActiveDomain(m_previous); }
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
