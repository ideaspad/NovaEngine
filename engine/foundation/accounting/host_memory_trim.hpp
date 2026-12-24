#pragma once

#include <limits>
#include <stddef.h>
#include <stdint.h>

#include "memory_accounting.hpp"
#include "memory_residency.hpp"

namespace nova {

// Priority tiers for HostMemoryTrimCoordinator. Higher numeric values are
// trimmed first; ties break deterministically by registration order.
inline constexpr uint32_t kTrimPriorityLow = 10u;
inline constexpr uint32_t kTrimPriorityNormal = 50u;
inline constexpr uint32_t kTrimPriorityHigh = 100u;
inline constexpr uint32_t kTrimPriorityCritical = 200u;

enum class MemoryPoolTrimStatus : uint8_t {
    Trimmed = 0,
    PinnedOrInFlight = 1,
    RefusedHostReturn = 2,
    Failed = 3,
};

struct MemoryPoolTrimOutcome {
    MemoryPoolTrimStatus status = MemoryPoolTrimStatus::Trimmed;
    uint64_t reclaimedBytes = 0;
    uint64_t residentBytesAfter = 0;
    uint64_t refusedHostReturnRetries = 0;
};

// Reclaimable memory pool boundary (C02 host-memory reclaim / trim policy).
// Implementations must never release pages while pinned or in-flight, and
// must honestly report partial reclaims and refused host-return retries.
class IReclaimableMemoryPool {
public:
    virtual ~IReclaimableMemoryPool() = default;

    [[nodiscard]] virtual const char* PoolName() const noexcept = 0;
    [[nodiscard]] virtual MemoryDomainId Domain() const noexcept = 0;
    [[nodiscard]] virtual uint64_t ResidentBytes() const noexcept = 0;
    [[nodiscard]] virtual uint64_t ReclaimableBytes() const noexcept = 0;
    [[nodiscard]] virtual bool IsPinnedOrInFlight() const noexcept = 0;

    // Attempt to reclaim up to targetBytes (UINT64_MAX = reclaim all eligible).
    [[nodiscard]] virtual MemoryPoolTrimOutcome TrimBytes(uint64_t targetBytes) noexcept = 0;
};

// Aggregate outcome of HostMemoryTrimCoordinator::TrimReclaimableMemory().
struct MemoryTrimResult {
    uint64_t reclaimedBytes = 0;
    uint64_t remainingResidentBytes = 0;
    uint32_t skippedPinnedPools = 0;
    uint32_t failedPools = 0;
    uint32_t trimmedPools = 0;
    uint64_t refusedHostReturnRetries = 0;
};

// Generational handle identifying a registered pool slot.
struct TrimPoolHandle {
    static constexpr uint32_t kInvalidIndex = 0xFFFFFFFFu;

    uint32_t index = kInvalidIndex;
    uint32_t generation = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return index != kInvalidIndex && generation != 0u;
    }

    [[nodiscard]] constexpr bool operator==(const TrimPoolHandle& other) const noexcept = default;
};

// Fixed-capacity, zero-allocation coordinator for explicit host-memory trim.
// Registers up to kMaxPools pools with explicit priority and pinned/in-flight
// protection. Higher priority pools are trimmed first, stopping once
// targetBytes have been reclaimed. Pinned or in-flight pools are safely
// skipped without invoking TrimBytes(). Refused host-return retries are
// recorded honestly on both the coordinator and any attached residency report.
//
// Ownership: registered pools must outlive their registration (call
// UnregisterPool before destroying a pool). Single-owner / externally synced.
class HostMemoryTrimCoordinator {
public:
    static constexpr size_t kMaxPools = 32;

    HostMemoryTrimCoordinator() noexcept = default;
    HostMemoryTrimCoordinator(const HostMemoryTrimCoordinator&) = delete;
    HostMemoryTrimCoordinator& operator=(const HostMemoryTrimCoordinator&) = delete;

    // Optionally attach a non-owning residency report to receive refused
    // host-return retry attribution per pool domain. Pass nullptr to detach.
    void AttachResidencyReport(MemoryDomainResidencyReport* report) noexcept { m_residencyReport = report; }

    [[nodiscard]] TrimPoolHandle RegisterPool(IReclaimableMemoryPool* pool, uint32_t priority = kTrimPriorityNormal,
                                              bool initiallyPinned = false) noexcept {
        if (pool == nullptr || m_trimming) {
            return TrimPoolHandle{};
        }
        size_t freeIndex = kMaxPools;
        for (size_t i = 0; i < kMaxPools; ++i) {
            if (m_slots[i].active) {
                if (m_slots[i].pool == pool) {
                    return TrimPoolHandle{};
                }
            } else if (freeIndex == kMaxPools) {
                freeIndex = i;
            }
        }
        if (freeIndex == kMaxPools) {
            return TrimPoolHandle{};
        }
        Slot& slot = m_slots[freeIndex];
        slot.generation = NextGeneration(slot.generation);
        slot.pool = pool;
        slot.priority = priority;
        slot.registrationOrder = ++m_nextRegistrationOrder;
        slot.inFlightCount = 0u;
        slot.refusedHostReturnRetries = 0u;
        slot.pinned = initiallyPinned;
        slot.active = true;
        ++m_registeredCount;
        return TrimPoolHandle{static_cast<uint32_t>(freeIndex), slot.generation};
    }

    // Unregisters a previously registered pool. Refused while trimming or while
    // coordinator-tracked in-flight references remain active.
    [[nodiscard]] bool UnregisterPool(TrimPoolHandle handle) noexcept {
        if (m_trimming) {
            return false;
        }
        Slot* slot = ResolveSlot(handle);
        if (slot == nullptr || slot->inFlightCount != 0u) {
            return false;
        }
        slot->pool = nullptr;
        slot->priority = 0u;
        slot->registrationOrder = 0u;
        slot->inFlightCount = 0u;
        slot->refusedHostReturnRetries = 0u;
        slot->pinned = false;
        slot->active = false;
        --m_registeredCount;
        return true;
    }

    [[nodiscard]] bool SetPoolPinned(TrimPoolHandle handle, bool pinned) noexcept {
        Slot* slot = ResolveSlot(handle);
        if (slot == nullptr) {
            return false;
        }
        slot->pinned = pinned;
        return true;
    }

    [[nodiscard]] bool SetPoolPriority(TrimPoolHandle handle, uint32_t priority) noexcept {
        Slot* slot = ResolveSlot(handle);
        if (slot == nullptr) {
            return false;
        }
        slot->priority = priority;
        return true;
    }

    [[nodiscard]] bool BeginPoolInFlight(TrimPoolHandle handle) noexcept {
        Slot* slot = ResolveSlot(handle);
        if (slot == nullptr || slot->inFlightCount == std::numeric_limits<uint32_t>::max()) {
            return false;
        }
        ++slot->inFlightCount;
        return true;
    }

    [[nodiscard]] bool EndPoolInFlight(TrimPoolHandle handle) noexcept {
        Slot* slot = ResolveSlot(handle);
        if (slot == nullptr || slot->inFlightCount == 0u) {
            return false;
        }
        --slot->inFlightCount;
        return true;
    }

    [[nodiscard]] bool IsPoolRegistered(TrimPoolHandle handle) const noexcept { return ResolveSlot(handle) != nullptr; }

    [[nodiscard]] bool IsPoolPinnedOrInFlight(TrimPoolHandle handle) const noexcept {
        const Slot* slot = ResolveSlot(handle);
        if (slot == nullptr) {
            return false;
        }
        return IsSlotProtected(*slot);
    }

    [[nodiscard]] uint64_t PoolRefusedHostReturnRetries(TrimPoolHandle handle) const noexcept {
        const Slot* slot = ResolveSlot(handle);
        return slot != nullptr ? slot->refusedHostReturnRetries : 0u;
    }

    // Explicitly trims reclaimable memory up to targetBytes across registered
    // pools in descending priority order (FIFO tie-breaking).
    [[nodiscard]] MemoryTrimResult TrimReclaimableMemory(uint64_t targetBytes) noexcept {
        MemoryTrimResult result{};
        if (m_trimming) {
            result.remainingResidentBytes = TotalResidentBytes();
            result.failedPools = 1u;
            return result;
        }

        m_trimming = true;
        size_t order[kMaxPools]{};
        size_t activeCount = 0u;
        for (size_t i = 0; i < kMaxPools; ++i) {
            if (m_slots[i].active) {
                order[activeCount++] = i;
            }
        }

        // Deterministic insertion sort (zero STL): priority desc, registrationOrder asc.
        for (size_t i = 1; i < activeCount; ++i) {
            const size_t key = order[i];
            size_t j = i;
            while (j > 0u && ComesBefore(key, order[j - 1u])) {
                order[j] = order[j - 1u];
                --j;
            }
            order[j] = key;
        }

        uint64_t remainingTarget = targetBytes;
        for (size_t i = 0; i < activeCount && remainingTarget > 0u; ++i) {
            Slot& slot = m_slots[order[i]];
            IReclaimableMemoryPool* pool = slot.pool;
            if (pool == nullptr) {
                continue;
            }
            if (IsSlotProtected(slot)) {
                ++result.skippedPinnedPools;
                continue;
            }
            if (pool->ReclaimableBytes() == 0u) {
                continue;
            }

            const MemoryPoolTrimOutcome outcome = pool->TrimBytes(remainingTarget);
            result.reclaimedBytes = AddSaturating(result.reclaimedBytes, outcome.reclaimedBytes);
            if (remainingTarget != kMaxU64) {
                remainingTarget = outcome.reclaimedBytes >= remainingTarget ? 0u : (remainingTarget - outcome.reclaimedBytes);
            }

            const uint64_t retries =
                (outcome.status == MemoryPoolTrimStatus::RefusedHostReturn && outcome.refusedHostReturnRetries == 0u)
                    ? 1u
                    : outcome.refusedHostReturnRetries;
            if (retries > 0u) {
                result.refusedHostReturnRetries = AddSaturating(result.refusedHostReturnRetries, retries);
                slot.refusedHostReturnRetries = AddSaturating(slot.refusedHostReturnRetries, retries);
                m_totalRefusedHostReturnRetries = AddSaturating(m_totalRefusedHostReturnRetries, retries);
                if (m_residencyReport != nullptr && pool->Domain() != kInvalidMemoryDomain) {
                    (void)m_residencyReport->RecordRefusedFreeRetry(pool->Domain(), retries);
                }
            }

            switch (outcome.status) {
            case MemoryPoolTrimStatus::Trimmed:
                if (outcome.reclaimedBytes > 0u) {
                    ++result.trimmedPools;
                }
                break;
            case MemoryPoolTrimStatus::PinnedOrInFlight:
                ++result.skippedPinnedPools;
                break;
            case MemoryPoolTrimStatus::RefusedHostReturn:
            case MemoryPoolTrimStatus::Failed:
            default:
                ++result.failedPools;
                break;
            }
        }

        result.remainingResidentBytes = TotalResidentBytes();
        m_trimming = false;

        m_totalTrimPasses = AddSaturating(m_totalTrimPasses, 1u);
        m_totalReclaimedBytes = AddSaturating(m_totalReclaimedBytes, result.reclaimedBytes);
        m_totalSkippedPinnedPools = AddSaturating(m_totalSkippedPinnedPools, result.skippedPinnedPools);
        m_totalFailedPools = AddSaturating(m_totalFailedPools, result.failedPools);
        return result;
    }

    [[nodiscard]] MemoryTrimResult TrimAllReclaimableMemory() noexcept {
        return TrimReclaimableMemory(kMaxU64);
    }

    [[nodiscard]] size_t RegisteredPoolCount() const noexcept { return m_registeredCount; }

    [[nodiscard]] uint64_t TotalResidentBytes() const noexcept {
        uint64_t total = 0u;
        for (size_t i = 0; i < kMaxPools; ++i) {
            if (m_slots[i].active && m_slots[i].pool != nullptr) {
                total = AddSaturating(total, m_slots[i].pool->ResidentBytes());
            }
        }
        return total;
    }

    [[nodiscard]] uint64_t TotalReclaimableBytes() const noexcept {
        uint64_t total = 0u;
        for (size_t i = 0; i < kMaxPools; ++i) {
            if (m_slots[i].active && m_slots[i].pool != nullptr && !IsSlotProtected(m_slots[i])) {
                total = AddSaturating(total, m_slots[i].pool->ReclaimableBytes());
            }
        }
        return total;
    }

    [[nodiscard]] uint64_t TotalTrimPasses() const noexcept { return m_totalTrimPasses; }
    [[nodiscard]] uint64_t TotalReclaimedBytes() const noexcept { return m_totalReclaimedBytes; }
    [[nodiscard]] uint64_t TotalRefusedHostReturnRetries() const noexcept { return m_totalRefusedHostReturnRetries; }
    [[nodiscard]] uint64_t TotalSkippedPinnedPools() const noexcept { return m_totalSkippedPinnedPools; }
    [[nodiscard]] uint64_t TotalFailedPools() const noexcept { return m_totalFailedPools; }

private:
    static constexpr uint64_t kMaxU64 = std::numeric_limits<uint64_t>::max();

    struct Slot {
        IReclaimableMemoryPool* pool = nullptr;
        uint64_t registrationOrder = 0u;
        uint64_t refusedHostReturnRetries = 0u;
        uint32_t generation = 0u;
        uint32_t priority = 0u;
        uint32_t inFlightCount = 0u;
        bool pinned = false;
        bool active = false;
    };

    [[nodiscard]] static uint32_t NextGeneration(uint32_t current) noexcept {
        const uint32_t next = current + 1u;
        return next == 0u ? 1u : next;
    }

    [[nodiscard]] static uint64_t AddSaturating(uint64_t a, uint64_t b) noexcept {
        return b > kMaxU64 - a ? kMaxU64 : (a + b);
    }

    [[nodiscard]] static bool IsSlotProtected(const Slot& slot) noexcept {
        return slot.pinned || slot.inFlightCount != 0u || (slot.pool != nullptr && slot.pool->IsPinnedOrInFlight());
    }

    [[nodiscard]] bool ComesBefore(size_t lhs, size_t rhs) const noexcept {
        const Slot& a = m_slots[lhs];
        const Slot& b = m_slots[rhs];
        if (a.priority != b.priority) {
            return a.priority > b.priority;
        }
        return a.registrationOrder < b.registrationOrder;
    }

    [[nodiscard]] Slot* ResolveSlot(TrimPoolHandle handle) noexcept {
        if (!handle.IsValid() || handle.index >= kMaxPools) {
            return nullptr;
        }
        Slot& slot = m_slots[handle.index];
        return (slot.active && slot.generation == handle.generation) ? &slot : nullptr;
    }

    [[nodiscard]] const Slot* ResolveSlot(TrimPoolHandle handle) const noexcept {
        if (!handle.IsValid() || handle.index >= kMaxPools) {
            return nullptr;
        }
        const Slot& slot = m_slots[handle.index];
        return (slot.active && slot.generation == handle.generation) ? &slot : nullptr;
    }

    Slot m_slots[kMaxPools]{};
    size_t m_registeredCount = 0u;
    uint64_t m_nextRegistrationOrder = 0u;
    uint64_t m_totalTrimPasses = 0u;
    uint64_t m_totalReclaimedBytes = 0u;
    uint64_t m_totalRefusedHostReturnRetries = 0u;
    uint64_t m_totalSkippedPinnedPools = 0u;
    uint64_t m_totalFailedPools = 0u;
    MemoryDomainResidencyReport* m_residencyReport = nullptr;
    bool m_trimming = false;
};

} // namespace nova
