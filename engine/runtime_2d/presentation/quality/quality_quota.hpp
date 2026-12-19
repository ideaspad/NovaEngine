#pragma once

#include <stddef.h>
#include <stdint.h>

#include "quality_types.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"

namespace nova::presentation::quality {

enum class PlanRejectBits : uint32_t {
    None = 0u,
    BudgetExceeded = 1u << 0,
    MissingVariant = 1u << 1,
    PlanUnavailable = 1u << 2,
    UnboundedCapacity = 1u << 3,
    BackendSwitchForbidden = 1u << 4,
    CrossBackendDependency = 1u << 5,
    OverlapPeakExceeded = 1u << 6,
    NoDrawForbidden = 1u << 7,
};

struct GroupAllocationOutcome {
    uint64_t stableKey = 0u;
    uint32_t dependencyGroupId = 0u;
    QualityTier requestedTier = QualityTier::High;
    QualityTier actualTier = QualityTier::High;
    QualityTier floorTier = QualityTier::Minimal;
    nova::diag::VfxExecPath actualBackend = nova::diag::VfxExecPath::Cpu;
    uint64_t planDigest = 0u;
    uint32_t coverageBucket = 16u;
    uint32_t rejectReasonMask = 0u;
    bool isCritical = false;
    bool visible = true;
    bool droppedToNoDraw = false;
    bool transitionDeferred = false;
};

struct QuotaAllocationResult {
    static constexpr size_t kMaxGroups = 64u;

    ErrorCode status = ErrorCode::Ok;
    QualityTier worldRequestedTier = QualityTier::High;
    QualityTier effectiveCeilingTier = QualityTier::High;
    bool transitionDeferredForOverlap = false;

    BudgetDimension firstExceededDimension = BudgetDimension::CpuResidentBytes;
    uint64_t exceededRequired = 0u;
    uint64_t exceededAvailable = 0u;
    uint64_t affectedStableKey = 0u;

    ResourceBudgetVector committedUsage{};
    ResourceBudgetVector remainingBudget{};
    uint32_t uniqueSharedResourceCount = 0u;
    uint64_t combinedPlanDigest = 0u;

    FixedArray<GroupAllocationOutcome, kMaxGroups> outcomes{};
    uint32_t outcomeCount = 0u;

    [[nodiscard]] const GroupAllocationOutcome* FindOutcomeByStableKey(uint64_t stableKey) const noexcept {
        for (uint32_t i = 0u; i < outcomeCount; ++i) {
            if (outcomes[i].stableKey == stableKey) {
                return &outcomes[i];
            }
        }
        return nullptr;
    }
};

// Global hard-quota & local dependency-group plan allocator (docs/architecture/presentation/quality.md §2.2 & §3).
// - Deducts in-flight pages, old pools, and pending-retirement leases FIRST.
// - Atomically reserves executable minimum safety floor for all critical groups (exact tier when LockedTier).
// - Deduplicates shared physical resources by (physicalResourceId, generation).
// - Upgrades eligible groups in deterministic priority order:
//   (isCritical desc, criticality desc, quantizedCoverageBucket desc, stableKey asc, spawnSeq asc).
// - Enforces transition overlap peaks (old + new pool coexistence); defers transition cleanly rather than exceeding cap.
class QualityQuotaAllocator {
public:
    static constexpr size_t kMaxGroups = QuotaAllocationResult::kMaxGroups;
    static constexpr size_t kMaxUniqueSharedRefs = 128u;

    QualityQuotaAllocator() noexcept = default;

    [[nodiscard]] QuotaAllocationResult Allocate(const QualityPolicy& policy, QualityTier adaptiveRequestedTier,
                                                 const ResourceBudgetVector& inFlightAndPendingRetireCost,
                                                 Span<const DependencyGroupSpec> groups) const noexcept;
};

} // namespace nova::presentation::quality
