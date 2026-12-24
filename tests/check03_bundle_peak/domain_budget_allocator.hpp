#pragma once

#include <limits>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <foundation.hpp>

namespace nova::check03 {

// Independent shadow oracle for same-instant simultaneous peak verification across
// BundleA, BundleB, and Scratch domains. Updated directly from raw allocate/free
// events so we can cross-check MemoryAccounting::Stats(bundlesDomain).peakActiveBytes.
struct SimultaneousPeakOracle {
    MemoryDomainId domainA = kInvalidMemoryDomain;
    MemoryDomainId domainB = kInvalidMemoryDomain;
    MemoryDomainId domainScratch = kInvalidMemoryDomain;

    uint64_t liveA = 0;
    uint64_t liveB = 0;
    uint64_t liveScratch = 0;

    uint64_t peakA = 0;
    uint64_t peakB = 0;
    uint64_t peakScratch = 0;

    uint64_t peakSimultaneous = 0;
    uint64_t aAtSimultaneousPeak = 0;
    uint64_t bAtSimultaneousPeak = 0;
    uint64_t scratchAtSimultaneousPeak = 0;
    uint64_t eventIndex = 0;
    uint64_t peakEventIndex = 0;
    uint64_t overflowCount = 0;
    uint64_t underflowCount = 0;

    void Configure(MemoryDomainId a, MemoryDomainId b, MemoryDomainId s) noexcept {
        domainA = a;
        domainB = b;
        domainScratch = s;
        liveA = liveB = liveScratch = 0;
        peakA = peakB = peakScratch = 0;
        peakSimultaneous = 0;
        aAtSimultaneousPeak = bAtSimultaneousPeak = scratchAtSimultaneousPeak = 0;
        eventIndex = 0;
        peakEventIndex = 0;
        overflowCount = 0;
        underflowCount = 0;
    }

    [[nodiscard]] static bool CheckedAddU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
        if (b > std::numeric_limits<uint64_t>::max() - a) {
            return false;
        }
        out = a + b;
        return true;
    }

    void OnAlloc(MemoryDomainId domain, uint64_t reservedBytes) noexcept {
        ++eventIndex;
        uint64_t updated = 0;
        if (domain == domainA) {
            if (!CheckedAddU64(liveA, reservedBytes, updated)) {
                ++overflowCount;
                return;
            }
            liveA = updated;
            if (liveA > peakA) {
                peakA = liveA;
            }
        } else if (domain == domainB) {
            if (!CheckedAddU64(liveB, reservedBytes, updated)) {
                ++overflowCount;
                return;
            }
            liveB = updated;
            if (liveB > peakB) {
                peakB = liveB;
            }
        } else if (domain == domainScratch) {
            if (!CheckedAddU64(liveScratch, reservedBytes, updated)) {
                ++overflowCount;
                return;
            }
            liveScratch = updated;
            if (liveScratch > peakScratch) {
                peakScratch = liveScratch;
            }
        } else {
            return;
        }
        uint64_t ab = 0;
        uint64_t simultaneous = 0;
        if (!CheckedAddU64(liveA, liveB, ab) || !CheckedAddU64(ab, liveScratch, simultaneous)) {
            ++overflowCount;
            simultaneous = std::numeric_limits<uint64_t>::max();
        }
        if (simultaneous > peakSimultaneous) {
            peakSimultaneous = simultaneous;
            aAtSimultaneousPeak = liveA;
            bAtSimultaneousPeak = liveB;
            scratchAtSimultaneousPeak = liveScratch;
            peakEventIndex = eventIndex;
        }
    }

    void OnFree(MemoryDomainId domain, uint64_t reservedBytes) noexcept {
        ++eventIndex;
        if (domain == domainA) {
            if (liveA < reservedBytes) {
                ++underflowCount;
                liveA = 0;
            } else {
                liveA -= reservedBytes;
            }
        } else if (domain == domainB) {
            if (liveB < reservedBytes) {
                ++underflowCount;
                liveB = 0;
            } else {
                liveB -= reservedBytes;
            }
        } else if (domain == domainScratch) {
            if (liveScratch < reservedBytes) {
                ++underflowCount;
                liveScratch = 0;
            } else {
                liveScratch -= reservedBytes;
            }
        }
    }
};

// Domain-tagged, budget-enforced, fault-injecting allocator backed by real
// nova::MemoryAccounting. Every allocated block records its originating leaf
// MemoryDomainId inside its BlockHeader so later deallocation (e.g., when
// BundleRuntime::AtomicCommit retires Mount A or an old ReadLease finally drops)
// always credits the exact originating leaf domain.
class ScopedDomainBudgetAllocator final : public IAllocator {
public:
    ScopedDomainBudgetAllocator(MemoryAccounting& accounting, MemoryDomainId defaultDomain) noexcept
        : m_instanceId(NextAllocatorInstanceId()), m_accounting(accounting), m_activeDomain(defaultDomain) {}

    ~ScopedDomainBudgetAllocator() override = default;

    ScopedDomainBudgetAllocator(const ScopedDomainBudgetAllocator&) = delete;
    ScopedDomainBudgetAllocator& operator=(const ScopedDomainBudgetAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    void SetActiveDomain(MemoryDomainId domain) noexcept { m_activeDomain = domain; }
    [[nodiscard]] MemoryDomainId ActiveDomain() const noexcept { return m_activeDomain; }

    void AttachOracle(SimultaneousPeakOracle* oracle) noexcept { m_oracle = oracle; }

    // Enforce a hard reserved-byte cap on a watched domain (including parent rollup,
    // e.g. the Bundles parent domain covering BundleA + BundleB + Scratch).
    void SetDomainBudget(MemoryDomainId watchedDomain, uint64_t maxReservedBytes) noexcept {
        m_budgetEnabled = true;
        m_budgetDomain = watchedDomain;
        m_budgetBytes = maxReservedBytes;
    }

    void ClearBudget() noexcept {
        m_budgetEnabled = false;
        m_budgetDomain = kInvalidMemoryDomain;
        m_budgetBytes = std::numeric_limits<uint64_t>::max();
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

    void DisarmAllFaults() noexcept {
        ClearBudget();
        DisarmFailOnNth();
        m_forceBackendOom = false;
    }

    // Deterministically force the backend malloc() OOM path without exhausting host RAM.
    void SetForceBackendOom(bool enabled) noexcept { m_forceBackendOom = enabled; }
    [[nodiscard]] bool ForceBackendOom() const noexcept { return m_forceBackendOom; }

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
        if (m_instanceId == 0 || domain >= MemoryAccounting::kMaxDomains || domain >= m_accounting.DomainCount()) {
            ++m_invalidAllocFailures;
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

        // 1) N-th allocation fault injection
        if (m_failOnNth != 0 && (m_failTargetDomain == kInvalidMemoryDomain || m_failTargetDomain == domain)) {
            if (m_armedCounter < std::numeric_limits<uint64_t>::max()) {
                ++m_armedCounter;
            }
            if (m_armedCounter == m_failOnNth) {
                ++m_nthFailures;
                (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                    ErrorCode::OutOfMemory);
                return nullptr;
            }
        }

        // 2) Hard budget cap check against watched domain's real reservedBytes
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

        // 3) Backend allocation with OOM guard (supports deterministic OOM simulation)
        void* rawBase = m_forceBackendOom ? nullptr : malloc(total);
        if (rawBase == nullptr) {
            ++m_backendOomFailures;
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::OutOfMemory);
            return nullptr;
        }

        const uintptr_t rawAddr = reinterpret_cast<uintptr_t>(rawBase);
        const uintptr_t alignMask = static_cast<uintptr_t>(effectiveAlignment) - 1u;
        if (rawAddr > std::numeric_limits<uintptr_t>::max() - sizeof(BlockHeader) ||
            (rawAddr + sizeof(BlockHeader)) > std::numeric_limits<uintptr_t>::max() - alignMask) {
            free(rawBase);
            ++m_invalidAllocFailures;
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::SizeOverflow);
            return nullptr;
        }
        const uintptr_t start = rawAddr + sizeof(BlockHeader);
        const uintptr_t aligned = (start + alignMask) & ~alignMask;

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
            ZeroHeaderMagic(reinterpret_cast<void*>(aligned - sizeof(BlockHeader)));
            free(rawBase);
            ++m_invalidAllocFailures;
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::Overflow);
            return nullptr;
        }

        if (m_oracle != nullptr) {
            m_oracle->OnAlloc(domain, static_cast<uint64_t>(reservedBytes));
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
        const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
        const size_t effectiveAlignment = alignment > alignof(BlockHeader) ? alignment : alignof(BlockHeader);
        // Guard against pointer underflow (addr < sizeof(BlockHeader)) and unaligned pointers
        // BEFORE reading the preceding BlockHeader.
        if (addr < sizeof(BlockHeader) || (addr & (static_cast<uintptr_t>(effectiveAlignment) - 1u)) != 0u) {
            ++m_invalidFreeCount;
            return false;
        }
        const uintptr_t headerAddr = addr - sizeof(BlockHeader);
        void* headerPtr = reinterpret_cast<void*>(headerAddr);
        BlockHeader header{};
        memcpy(&header, headerPtr, sizeof(BlockHeader));
        if (header.magic != kMagic) {
            ++m_invalidFreeCount;
            return false;
        }
        if (header.ownerInstanceId != m_instanceId) {
            ++m_crossContextFreeCount;
            return false;
        }
        const size_t expectedReserved = DomainBoundAllocator::ReservedSizeFor(sizeBytes, alignment);
        const uintptr_t baseAddr = reinterpret_cast<uintptr_t>(header.rawBase);
        if (header.requestedSize != sizeBytes || header.requestedAlignment != alignment ||
            header.reservedSize != expectedReserved || header.rawBase == nullptr || baseAddr > headerAddr ||
            (headerAddr - baseAddr) >= effectiveAlignment) {
            ++m_invalidFreeCount;
            return false;
        }
        if (header.domain >= MemoryAccounting::kMaxDomains || header.domain >= m_accounting.DomainCount()) {
            ++m_invalidFreeCount;
            return false;
        }
        // Underflow guard on block counters before mutating accounting or freeing memory.
        if (m_activeBlocks == 0 || m_domainActiveBlocks[header.domain] == 0) {
            ++m_invalidFreeCount;
            return false;
        }
        if (!m_accounting.OnFree(header.domain, static_cast<uint64_t>(header.requestedSize),
                                 static_cast<uint64_t>(header.reservedSize), false)) {
            ++m_invalidFreeCount;
            return false;
        }
        if (m_oracle != nullptr) {
            m_oracle->OnFree(header.domain, static_cast<uint64_t>(header.reservedSize));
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
    [[nodiscard]] uint64_t BudgetFailures() const noexcept { return m_budgetFailures; }
    [[nodiscard]] uint64_t NthFailures() const noexcept { return m_nthFailures; }
    [[nodiscard]] uint64_t BackendOomFailures() const noexcept { return m_backendOomFailures; }
    [[nodiscard]] uint64_t ArmedCounter() const noexcept { return m_armedCounter; }

    [[nodiscard]] bool IsZeroLeakClean() const noexcept {
        const MemoryGlobalStats g = m_accounting.Global();
        return m_activeBlocks == 0 && m_totalAllocations == m_totalDeallocations && m_invalidFreeCount == 0 &&
               m_crossContextFreeCount == 0 && g.activeBytes == 0 && g.reservedBytes == 0 && g.requestedBytes == 0 &&
               g.pendingFreeBytes == 0 &&
               (m_oracle == nullptr || (m_oracle->overflowCount == 0 && m_oracle->underflowCount == 0));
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
    static constexpr uint64_t kMagic = UINT64_C(0x4E4F564143483033);

    static void ZeroHeaderMagic(void* headerPtr) noexcept {
        volatile unsigned char* magicBytes = static_cast<volatile unsigned char*>(headerPtr);
        for (size_t i = 0; i < sizeof(uint64_t); ++i) {
            magicBytes[i] = 0;
        }
    }

    uint64_t m_instanceId = 0;
    MemoryAccounting& m_accounting;
    MemoryDomainId m_activeDomain = kInvalidMemoryDomain;
    SimultaneousPeakOracle* m_oracle = nullptr;

    bool m_budgetEnabled = false;
    MemoryDomainId m_budgetDomain = kInvalidMemoryDomain;
    uint64_t m_budgetBytes = std::numeric_limits<uint64_t>::max();
    bool m_forceBackendOom = false;

    uint64_t m_failOnNth = 0;
    MemoryDomainId m_failTargetDomain = kInvalidMemoryDomain;
    uint64_t m_armedCounter = 0;

    uint64_t m_activeBlocks = 0;
    uint64_t m_domainActiveBlocks[MemoryAccounting::kMaxDomains]{};
    uint64_t m_totalAllocations = 0;
    uint64_t m_totalDeallocations = 0;
    uint64_t m_invalidFreeCount = 0;
    uint64_t m_crossContextFreeCount = 0;
    uint64_t m_invalidAllocFailures = 0;
    uint64_t m_budgetFailures = 0;
    uint64_t m_nthFailures = 0;
    uint64_t m_backendOomFailures = 0;
};

// RAII guard switching the active allocation domain on a ScopedDomainBudgetAllocator.
class DomainScope {
public:
    DomainScope(ScopedDomainBudgetAllocator& alloc, MemoryDomainId domain) noexcept
        : m_alloc(alloc), m_previous(alloc.ActiveDomain()) {
        m_alloc.SetActiveDomain(domain);
    }
    ~DomainScope() { m_alloc.SetActiveDomain(m_previous); }
    DomainScope(const DomainScope&) = delete;
    DomainScope& operator=(const DomainScope&) = delete;

private:
    ScopedDomainBudgetAllocator& m_alloc;
    MemoryDomainId m_previous = kInvalidMemoryDomain;
};

// Dedicated IAllocator view pinned to a single leaf domain (e.g. Scratch or Host)
// sharing the same ScopedDomainBudgetAllocator instanceId and MemoryAccounting ledger.
class FixedDomainView final : public IAllocator {
public:
    FixedDomainView(ScopedDomainBudgetAllocator& parent, MemoryDomainId domain) noexcept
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
    ScopedDomainBudgetAllocator& m_parent;
    MemoryDomainId m_domain = kInvalidMemoryDomain;
};

} // namespace nova::check03
