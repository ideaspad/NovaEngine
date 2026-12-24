#include "quality_quota.hpp"

#include <math.h>

#include "hash/hash.hpp"

namespace nova::presentation::quality {
namespace {

struct SharedRefEntry {
    uint64_t physicalResourceId = 0u;
    uint64_t generation = 0u;
};

[[nodiscard]] const DependencyGroupSpec* FindGroupById(Span<const DependencyGroupSpec> groups,
                                                       uint32_t groupId) noexcept {
    for (size_t i = 0u; i < groups.Size(); ++i) {
        if (groups[i].dependencyGroupId == groupId) {
            return &groups[i];
        }
    }
    return nullptr;
}

[[nodiscard]] bool HasCycleInGroups(Span<const DependencyGroupSpec> groups, uint32_t& outCycleGroupId,
                                    uint64_t& outCycleStableKey) noexcept {
    const size_t n = groups.Size();
    for (size_t i = 0u; i < n; ++i) {
        uint32_t cur = groups[i].parentGroupId;
        size_t hops = 0u;
        while (cur != 0u) {
            if (cur == groups[i].dependencyGroupId || hops > n) {
                outCycleGroupId = groups[i].dependencyGroupId;
                outCycleStableKey = groups[i].stableKey;
                return true;
            }
            const DependencyGroupSpec* parent = FindGroupById(groups, cur);
            if (parent == nullptr) {
                break;
            }
            cur = parent->parentGroupId;
            ++hops;
        }
    }
    return false;
}

[[nodiscard]] bool IsPlanExecutable(const GroupCandidatePlan& plan, bool allowNoDraw) noexcept {
    if (!plan.available || !plan.hasRequiredVariants || plan.unboundedCapacity) {
        return false;
    }
    if (plan.isNoDrawPlan && !allowNoDraw) {
        return false;
    }
    return true;
}

[[nodiscard]] bool ComputeTotalCost(Span<const DependencyGroupSpec> groups, const QualityTier* chosenTiers,
                                    const bool* droppedFlags, ResourceBudgetVector& outCost,
                                    uint32_t& outUniqueSharedCount, bool includeOverlap) noexcept {
    ResourceBudgetVector total{};
    SharedRefEntry seen[QualityQuotaAllocator::kMaxUniqueSharedRefs]{};
    uint32_t seenCount = 0u;

    for (size_t i = 0u; i < groups.Size(); ++i) {
        const DependencyGroupSpec& g = groups[i];
        if (droppedFlags[i]) {
            if (includeOverlap && g.hasActiveOldPool) {
                if (!total.TryAdd(g.oldPoolOverlapCost, total)) {
                    return false;
                }
            }
            continue;
        }
        const GroupCandidatePlan& plan = g.plans[static_cast<size_t>(chosenTiers[i])];
        if (!total.TryAdd(plan.exclusiveCost, total)) {
            return false;
        }

        // Transition overlap peak: when an existing old pool is still active and target tier/backend differs,
        // old and new pools coexist until the old pool drains and retires (quality.md §2.3 & §3).
        if (includeOverlap && g.hasActiveOldPool &&
            (chosenTiers[i] != g.currentActiveTier || plan.simBackend != g.currentActiveBackend)) {
            if (!total.TryAdd(g.oldPoolOverlapCost, total)) {
                return false;
            }
        }

        const uint32_t refCount =
                plan.sharedRefCount < GroupCandidatePlan::kMaxSharedRefs ? plan.sharedRefCount
                                                                         : static_cast<uint32_t>(GroupCandidatePlan::kMaxSharedRefs);
        for (uint32_t r = 0u; r < refCount; ++r) {
            const SharedResourceRef& ref = plan.sharedRefs[r];
            if (ref.physicalResourceId == 0u) {
                continue;
            }
            bool alreadyCounted = false;
            for (uint32_t s = 0u; s < seenCount; ++s) {
                if (seen[s].physicalResourceId == ref.physicalResourceId && seen[s].generation == ref.generation) {
                    alreadyCounted = true;
                    break;
                }
            }
            if (!alreadyCounted) {
                if (seenCount >= QualityQuotaAllocator::kMaxUniqueSharedRefs) {
                    return false;
                }
                seen[seenCount++] = SharedRefEntry{ref.physicalResourceId, ref.generation};
                if (!total.TryAdd(ref.cost, total)) {
                    return false;
                }
            }
        }
    }

    outCost = total;
    outUniqueSharedCount = seenCount;
    return true;
}

[[nodiscard]] bool CompareGroupPriorityBetter(const DependencyGroupSpec& a, const DependencyGroupSpec& b) noexcept {
    if (a.isCritical != b.isCritical) {
        return a.isCritical;
    }
    if (a.criticality != b.criticality) {
        return a.criticality > b.criticality;
    }
    const uint32_t covA = QuantizeCoverageBucket(a.maxViewportCoverage, a.boundsKnown);
    const uint32_t covB = QuantizeCoverageBucket(b.maxViewportCoverage, b.boundsKnown);
    if (covA != covB) {
        return covA > covB;
    }
    if (a.stableKey != b.stableKey) {
        return a.stableKey < b.stableKey;
    }
    return a.spawnSeq < b.spawnSeq;
}

void CollectActiveDependencyComponent(Span<const DependencyGroupSpec> groups, const bool* droppedFlags,
                                      size_t seedIdx, bool* outInComponent) noexcept {
    const size_t n = groups.Size();
    for (size_t i = 0u; i < n; ++i) {
        outInComponent[i] = false;
    }
    outInComponent[seedIdx] = true;
    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t i = 0u; i < n; ++i) {
            if (droppedFlags[i] || outInComponent[i]) {
                continue;
            }
            for (size_t j = 0u; j < n; ++j) {
                if (!outInComponent[j]) {
                    continue;
                }
                if ((groups[i].parentGroupId != 0u && groups[i].parentGroupId == groups[j].dependencyGroupId) ||
                    (groups[j].parentGroupId != 0u && groups[j].parentGroupId == groups[i].dependencyGroupId)) {
                    outInComponent[i] = true;
                    changed = true;
                    break;
                }
            }
        }
    }
}

[[nodiscard]] bool ViolatesDependencyBackendSync(Span<const DependencyGroupSpec> groups, size_t groupIdx,
                                                 nova::diag::VfxExecPath candidateBackend,
                                                 const QualityTier* chosenTiers, const bool* droppedFlags) noexcept {
    bool inComponent[QualityQuotaAllocator::kMaxGroups]{};
    CollectActiveDependencyComponent(groups, droppedFlags, groupIdx, inComponent);
    for (size_t i = 0u; i < groups.Size(); ++i) {
        if (i == groupIdx || !inComponent[i] || droppedFlags[i]) {
            continue;
        }
        const nova::diag::VfxExecPath peerBackend = groups[i].plans[static_cast<size_t>(chosenTiers[i])].simBackend;
        if (peerBackend != candidateBackend) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool HasAnyActiveDependencyBackendSplit(Span<const DependencyGroupSpec> groups,
                                                      const QualityTier* chosenTiers, const bool* droppedFlags,
                                                      uint64_t& outAffectedStableKey) noexcept {
    for (size_t i = 0u; i < groups.Size(); ++i) {
        if (droppedFlags[i] || groups[i].parentGroupId == 0u) {
            continue;
        }
        const nova::diag::VfxExecPath childBackend = groups[i].plans[static_cast<size_t>(chosenTiers[i])].simBackend;
        for (size_t j = 0u; j < groups.Size(); ++j) {
            if (droppedFlags[j] || groups[j].dependencyGroupId != groups[i].parentGroupId) {
                continue;
            }
            const nova::diag::VfxExecPath parentBackend =
                    groups[j].plans[static_cast<size_t>(chosenTiers[j])].simBackend;
            if (parentBackend != childBackend) {
                outAffectedStableKey = groups[i].stableKey;
                return true;
            }
        }
    }
    return false;
}

[[nodiscard]] uint64_t HashAllocationPlan(const QuotaAllocationResult& res) noexcept {
    uint64_t h = kFnvOffsetBasis64;
    const auto mixU64 = [&h](uint64_t v) noexcept {
        h ^= v;
        h *= kFnvPrime64;
    };
    mixU64(static_cast<uint64_t>(res.worldRequestedTier));
    mixU64(static_cast<uint64_t>(res.effectiveCeilingTier));
    for (uint32_t i = 0u; i < res.outcomeCount; ++i) {
        const GroupAllocationOutcome& o = res.outcomes[i];
        mixU64(o.stableKey);
        mixU64(static_cast<uint64_t>(o.dependencyGroupId));
        mixU64(static_cast<uint64_t>(o.actualTier));
        mixU64(static_cast<uint64_t>(o.actualBackend));
        mixU64(o.droppedToNoDraw ? 1u : 0u);
        mixU64(o.planDigest);
    }
    return h;
}

} // namespace

bool ValidateQualityPolicy(const QualityPolicy& policy, Span<const DependencyGroupSpec> groups,
                           PolicyValidationError& outError) noexcept {
    outError = PolicyValidationError{};
    if (policy.policyVersion == 0u) {
        outError = PolicyValidationError{ErrorCode::InvalidArgument, 0u, 0u, "policyVersion must be non-zero"};
        return false;
    }
    if (policy.mode != QualityPolicyMode::RecordOnly && policy.mode != QualityPolicyMode::LockedTier &&
        policy.mode != QualityPolicyMode::AdaptiveAuto) {
        outError = PolicyValidationError{ErrorCode::InvalidArgument, 0u, 0u, "invalid QualityPolicyMode enum"};
        return false;
    }
    if (policy.timingMode != TimingPolicyMode::CpuAndGpu && policy.timingMode != TimingPolicyMode::CpuOnly) {
        outError = PolicyValidationError{ErrorCode::InvalidArgument, 0u, 0u, "invalid TimingPolicyMode enum"};
        return false;
    }
    if (!IsValidQualityTier(policy.userMaxTier) || !IsValidQualityTier(policy.userMinTier) ||
        !IsValidQualityTier(policy.lockedTier)) {
        outError = PolicyValidationError{ErrorCode::InvalidArgument, 0u, 0u, "invalid QualityTier enum"};
        return false;
    }
    if (static_cast<uint8_t>(policy.userMaxTier) > static_cast<uint8_t>(policy.userMinTier)) {
        outError = PolicyValidationError{ErrorCode::InvalidArgument, 0u, 0u, "userMaxTier lower than userMinTier"};
        return false;
    }
    if (policy.windowFrameCount == 0u || policy.windowFrameCount > QualityPolicy::kMaxWindowFrames) {
        outError = PolicyValidationError{ErrorCode::InvalidArgument, 0u, 0u, "windowFrameCount out of range"};
        return false;
    }
    if (!isfinite(policy.downgradeRatioThreshold) || !isfinite(policy.upgradeRatioThreshold) ||
        !(policy.upgradeRatioThreshold > 0.0) || !(policy.upgradeRatioThreshold < policy.downgradeRatioThreshold)) {
        outError = PolicyValidationError{ErrorCode::InvalidArgument, 0u, 0u, "invalid hysteresis thresholds"};
        return false;
    }
    if (policy.downgradeConsecutiveWindows == 0u || policy.upgradeConsecutiveWindows == 0u) {
        outError = PolicyValidationError{ErrorCode::InvalidArgument, 0u, 0u, "consecutive window count must be > 0"};
        return false;
    }
    if (policy.hasCostTarget) {
        if (!isfinite(policy.cpuTargetMs) || !(policy.cpuTargetMs > 0.0)) {
            outError = PolicyValidationError{ErrorCode::InvalidArgument, 0u, 0u, "cpuTargetMs must be finite > 0"};
            return false;
        }
        if (policy.timingMode == TimingPolicyMode::CpuAndGpu &&
            (!isfinite(policy.gpuTargetMs) || !(policy.gpuTargetMs > 0.0))) {
            outError = PolicyValidationError{ErrorCode::InvalidArgument, 0u, 0u, "gpuTargetMs must be finite > 0"};
            return false;
        }
    }
    if (groups.Size() > QualityQuotaAllocator::kMaxGroups) {
        outError = PolicyValidationError{ErrorCode::OutOfCapacity, 0u, 0u, "group count exceeds kMaxGroups"};
        return false;
    }
    if (!groups.IsEmpty() && groups.Data() == nullptr) {
        outError = PolicyValidationError{ErrorCode::InvalidArgument, 0u, 0u, "null groups span with non-zero size"};
        return false;
    }

    // Check duplicate keys, duplicate group IDs, unbounded capacity, and required variants.
    for (size_t i = 0u; i < groups.Size(); ++i) {
        const DependencyGroupSpec& g = groups[i];
        if (g.stableKey == 0u || g.dependencyGroupId == 0u) {
            outError = PolicyValidationError{ErrorCode::InvalidArgument, g.stableKey, g.dependencyGroupId,
                                             "stableKey and dependencyGroupId must be non-zero"};
            return false;
        }
        if (g.hasActiveOldPool && !IsValidQualityTier(g.currentActiveTier)) {
            outError = PolicyValidationError{ErrorCode::InvalidArgument, g.stableKey, g.dependencyGroupId,
                                             "invalid currentActiveTier on active old pool"};
            return false;
        }
        for (size_t j = i + 1u; j < groups.Size(); ++j) {
            if (groups[j].stableKey == g.stableKey) {
                outError = PolicyValidationError{ErrorCode::DuplicateKey, g.stableKey, g.dependencyGroupId,
                                                 "duplicate stableKey"};
                return false;
            }
            if (groups[j].dependencyGroupId == g.dependencyGroupId) {
                outError = PolicyValidationError{ErrorCode::DuplicateKey, g.stableKey, g.dependencyGroupId,
                                                 "duplicate dependencyGroupId"};
                return false;
            }
        }

        bool hasAnyValidFloor = false;
        for (size_t t = 0u; t < static_cast<size_t>(QualityTier::Count); ++t) {
            const GroupCandidatePlan& p = g.plans[t];
            if (p.unboundedCapacity) {
                outError = PolicyValidationError{ErrorCode::InvalidArgument, g.stableKey, g.dependencyGroupId,
                                                 "unbounded capacity rejected"};
                return false;
            }
            if (p.sharedRefCount > GroupCandidatePlan::kMaxSharedRefs) {
                outError = PolicyValidationError{ErrorCode::InvalidArgument, g.stableKey, g.dependencyGroupId,
                                                 "sharedRefCount out of bounds"};
                return false;
            }
            if (IsPlanExecutable(p, false)) {
                hasAnyValidFloor = true;
            }
        }

        if (g.isCritical && !hasAnyValidFloor) {
            outError = PolicyValidationError{ErrorCode::MissingDependency, g.stableKey, g.dependencyGroupId,
                                             "critical group missing executable safety-floor variant"};
            return false;
        }
        if (policy.mode == QualityPolicyMode::LockedTier) {
            const GroupCandidatePlan& lockedPlan = g.plans[static_cast<size_t>(policy.lockedTier)];
            if (!IsPlanExecutable(lockedPlan, g.allowDropToNoDraw && !g.isCritical)) {
                outError = PolicyValidationError{ErrorCode::MissingDependency, g.stableKey, g.dependencyGroupId,
                                                 "locked tier plan unavailable or missing required variants"};
                return false;
            }
        }
    }

    uint32_t cycleGroupId = 0u;
    uint64_t cycleStableKey = 0u;
    if (HasCycleInGroups(groups, cycleGroupId, cycleStableKey)) {
        outError = PolicyValidationError{ErrorCode::CyclicDependency, cycleStableKey, cycleGroupId,
                                         "dependency group cycle detected"};
        return false;
    }

    return true;
}

QuotaAllocationResult QualityQuotaAllocator::Allocate(const QualityPolicy& policy, QualityTier adaptiveRequestedTier,
                                                      const ResourceBudgetVector& inFlightAndPendingRetireCost,
                                                      Span<const DependencyGroupSpec> groups) const noexcept {
    QuotaAllocationResult res{};
    res.worldRequestedTier = adaptiveRequestedTier;

    PolicyValidationError valErr{};
    if (!ValidateQualityPolicy(policy, groups, valErr)) {
        res.status = valErr.code;
        res.affectedStableKey = valErr.affectedStableKey;
        return res;
    }
    if (!IsValidQualityTier(adaptiveRequestedTier)) {
        res.status = ErrorCode::InvalidArgument;
        return res;
    }

    // Effective ceiling: LockedTier forces exact lockedTier; otherwise clamp adaptive into [userMaxTier..userMinTier].
    QualityTier effectiveCeiling = policy.userMaxTier;
    if (policy.mode == QualityPolicyMode::LockedTier) {
        effectiveCeiling = policy.lockedTier;
    } else if (policy.mode == QualityPolicyMode::AdaptiveAuto) {
        effectiveCeiling = ClampTierByCeiling(adaptiveRequestedTier, policy.userMaxTier);
        if (IsHigherQuality(policy.userMinTier, effectiveCeiling)) {
            effectiveCeiling = policy.userMinTier;
        }
    }
    res.effectiveCeilingTier = effectiveCeiling;

    // Step 0: Deduct in-flight pages, old pools, and pending-retirement leases FIRST.
    ResourceBudgetVector availableAfterInFlight{};
    if (!policy.globalHardCap.TrySubtractClampedCheck(inFlightAndPendingRetireCost, availableAfterInFlight,
                                                      res.firstExceededDimension, res.exceededRequired,
                                                      res.exceededAvailable)) {
        res.status = ErrorCode::QuotaExceeded;
        return res;
    }

    const size_t n = groups.Size();
    QualityTier chosenTiers[kMaxGroups]{};
    QualityTier floorTiers[kMaxGroups]{};
    bool droppedFlags[kMaxGroups]{};
    uint32_t rejectMasks[kMaxGroups]{};

    // Step 1: Reserve executable minimum safety floor for all groups atomically.
    for (size_t i = 0u; i < n; ++i) {
        const DependencyGroupSpec& g = groups[i];
        if (policy.mode == QualityPolicyMode::LockedTier) {
            const GroupCandidatePlan& p = g.plans[static_cast<size_t>(policy.lockedTier)];
            if (!p.isNoDrawPlan && !policy.allowGraphicsBackendChangeWithQuality && g.hasActiveOldPool &&
                p.simBackend != g.currentActiveBackend) {
                res.status = ErrorCode::IncompatibleContent;
                res.affectedStableKey = g.stableKey;
                return res;
            }
            chosenTiers[i] = policy.lockedTier;
            floorTiers[i] = policy.lockedTier;
            droppedFlags[i] = p.isNoDrawPlan;
            continue;
        }

        if (!g.isCritical && g.allowDropToNoDraw) {
            // Explicitly droppable non-critical group starts at no-draw floor, upgradeable in Step 2.
            chosenTiers[i] = policy.userMinTier;
            floorTiers[i] = policy.userMinTier;
            droppedFlags[i] = true;
            continue;
        }

        // Find lowest-cost legal plan from userMinTier up to effectiveCeiling (guaranteed non-no-draw).
        bool foundFloor = false;
        for (int t = static_cast<int>(policy.userMinTier); t >= static_cast<int>(effectiveCeiling); --t) {
            const auto tier = static_cast<QualityTier>(t);
            const GroupCandidatePlan& p = g.plans[static_cast<size_t>(tier)];
            if (!policy.allowGraphicsBackendChangeWithQuality && g.hasActiveOldPool &&
                p.simBackend != g.currentActiveBackend) {
                continue;
            }
            if (IsPlanExecutable(p, false)) {
                chosenTiers[i] = tier;
                floorTiers[i] = tier;
                droppedFlags[i] = false;
                foundFloor = true;
                break;
            }
        }
        // If no plan exists within [effectiveCeiling..userMinTier], fall back to Minimal..High safety floor for critical.
        if (!foundFloor) {
            for (int t = static_cast<int>(QualityTier::Minimal); t >= static_cast<int>(QualityTier::High); --t) {
                const auto tier = static_cast<QualityTier>(t);
                const GroupCandidatePlan& p = g.plans[static_cast<size_t>(tier)];
                if (!policy.allowGraphicsBackendChangeWithQuality && g.hasActiveOldPool &&
                    p.simBackend != g.currentActiveBackend) {
                    continue;
                }
                if (IsPlanExecutable(p, false)) {
                    chosenTiers[i] = tier;
                    floorTiers[i] = tier;
                    droppedFlags[i] = false;
                    foundFloor = true;
                    break;
                }
            }
        }
        if (!foundFloor) {
            res.status = ErrorCode::MissingDependency;
            res.affectedStableKey = g.stableKey;
            return res;
        }
    }

    // Reject any active parent-child cross-backend split in the initial floor/locked assignment.
    {
        uint64_t splitKey = 0u;
        if (HasAnyActiveDependencyBackendSplit(groups, chosenTiers, droppedFlags, splitKey)) {
            res.status = ErrorCode::IncompatibleContent;
            res.affectedStableKey = splitKey;
            return res;
        }
    }

    ResourceBudgetVector floorWithOverlap{};
    uint32_t uniqueShared = 0u;
    if (!ComputeTotalCost(groups, chosenTiers, droppedFlags, floorWithOverlap, uniqueShared, true)) {
        res.status = ErrorCode::SizeOverflow;
        return res;
    }

    if (!floorWithOverlap.FitsWithin(availableAfterInFlight, res.firstExceededDimension, res.exceededRequired,
                                     res.exceededAvailable)) {
        // Check whether the floor alone fits without transition overlap (quality.md §2.3 352+88=440 > 400 KiB case).
        ResourceBudgetVector floorNoOverlap{};
        uint32_t tmpShared = 0u;
        BudgetDimension dummyDim = BudgetDimension::CpuResidentBytes;
        uint64_t dummyReq = 0u;
        uint64_t dummyAvail = 0u;
        if (ComputeTotalCost(groups, chosenTiers, droppedFlags, floorNoOverlap, tmpShared, false) &&
            floorNoOverlap.FitsWithin(availableAfterInFlight, dummyDim, dummyReq, dummyAvail)) {
            res.transitionDeferredForOverlap = true;
        }
        // Identify the first group contributing to the exceeded dimension.
        for (size_t i = 0u; i < n; ++i) {
            bool contributes = false;
            if (droppedFlags[i]) {
                contributes = groups[i].hasActiveOldPool &&
                              groups[i].oldPoolOverlapCost.Get(res.firstExceededDimension) > 0u;
            } else {
                const GroupCandidatePlan& p = groups[i].plans[static_cast<size_t>(chosenTiers[i])];
                if (p.exclusiveCost.Get(res.firstExceededDimension) > 0u) {
                    contributes = true;
                } else if (groups[i].hasActiveOldPool &&
                           (chosenTiers[i] != groups[i].currentActiveTier ||
                            p.simBackend != groups[i].currentActiveBackend) &&
                           groups[i].oldPoolOverlapCost.Get(res.firstExceededDimension) > 0u) {
                    contributes = true;
                } else {
                    const uint32_t refCount =
                            p.sharedRefCount < GroupCandidatePlan::kMaxSharedRefs
                                    ? p.sharedRefCount
                                    : static_cast<uint32_t>(GroupCandidatePlan::kMaxSharedRefs);
                    for (uint32_t r = 0u; r < refCount; ++r) {
                        if (p.sharedRefs[r].physicalResourceId != 0u &&
                            p.sharedRefs[r].cost.Get(res.firstExceededDimension) > 0u) {
                            contributes = true;
                            break;
                        }
                    }
                }
            }
            if (contributes) {
                res.affectedStableKey = groups[i].stableKey;
                break;
            }
        }
        if (res.affectedStableKey == 0u && n > 0u) {
            res.affectedStableKey = groups[0].stableKey;
        }
        res.status = ErrorCode::QuotaExceeded;
        return res;
    }

    // Step 2: Stable deterministic priority ordering and greedy upgrade from effectiveCeiling down to floor.
    size_t order[kMaxGroups]{};
    for (size_t i = 0u; i < n; ++i) {
        order[i] = i;
    }
    for (size_t i = 1u; i < n; ++i) {
        const size_t keyIdx = order[i];
        size_t j = i;
        while (j > 0u && CompareGroupPriorityBetter(groups[keyIdx], groups[order[j - 1u]])) {
            order[j] = order[j - 1u];
            --j;
        }
        order[j] = keyIdx;
    }

    if (policy.mode != QualityPolicyMode::LockedTier) {
        for (size_t ordIdx = 0u; ordIdx < n; ++ordIdx) {
            const size_t i = order[ordIdx];
            const DependencyGroupSpec& g = groups[i];
            const int startTier = static_cast<int>(effectiveCeiling);
            const int endTier = droppedFlags[i] ? static_cast<int>(policy.userMinTier)
                                                : static_cast<int>(chosenTiers[i]) - 1;
            for (int t = startTier; t <= endTier; ++t) {
                const auto candidateTier = static_cast<QualityTier>(t);
                const GroupCandidatePlan& plan = g.plans[static_cast<size_t>(candidateTier)];
                if (!plan.available) {
                    rejectMasks[i] |= static_cast<uint32_t>(PlanRejectBits::PlanUnavailable);
                    continue;
                }
                if (!plan.hasRequiredVariants) {
                    rejectMasks[i] |= static_cast<uint32_t>(PlanRejectBits::MissingVariant);
                    continue;
                }
                if (plan.unboundedCapacity) {
                    rejectMasks[i] |= static_cast<uint32_t>(PlanRejectBits::UnboundedCapacity);
                    continue;
                }
                if (plan.isNoDrawPlan) {
                    rejectMasks[i] |= static_cast<uint32_t>(PlanRejectBits::NoDrawForbidden);
                    continue;
                }
                if (!policy.allowGraphicsBackendChangeWithQuality && g.hasActiveOldPool &&
                    plan.simBackend != g.currentActiveBackend) {
                    rejectMasks[i] |= static_cast<uint32_t>(PlanRejectBits::BackendSwitchForbidden);
                    continue;
                }
                if (ViolatesDependencyBackendSync(groups, i, plan.simBackend, chosenTiers, droppedFlags)) {
                    // Attempt atomic whole-chain backend switch across all active members of the connected
                    // parent-child dependency component (quality.md §2.2: never split a parent-child chain).
                    bool inComponent[kMaxGroups]{};
                    CollectActiveDependencyComponent(groups, droppedFlags, i, inComponent);

                    QualityTier savedTiers[kMaxGroups]{};
                    bool savedDropped[kMaxGroups]{};
                    for (size_t k = 0u; k < n; ++k) {
                        savedTiers[k] = chosenTiers[k];
                        savedDropped[k] = droppedFlags[k];
                    }

                    bool allPeersHaveMatchingPlan = true;
                    chosenTiers[i] = candidateTier;
                    droppedFlags[i] = false;

                    for (size_t k = 0u; k < n; ++k) {
                        if (k == i || !inComponent[k] || droppedFlags[k]) {
                            continue;
                        }
                        const DependencyGroupSpec& peer = groups[k];
                        bool foundPeerPlan = false;
                        // Pick highest-quality legal plan within [effectiveCeiling..userMinTier] matching backend.
                        for (int pt = static_cast<int>(effectiveCeiling); pt <= static_cast<int>(policy.userMinTier);
                             ++pt) {
                            const auto peerTier = static_cast<QualityTier>(pt);
                            const GroupCandidatePlan& peerPlan = peer.plans[static_cast<size_t>(peerTier)];
                            if (!IsPlanExecutable(peerPlan, false)) {
                                continue;
                            }
                            if (peerPlan.simBackend != plan.simBackend) {
                                continue;
                            }
                            if (!policy.allowGraphicsBackendChangeWithQuality && peer.hasActiveOldPool &&
                                peerPlan.simBackend != peer.currentActiveBackend) {
                                continue;
                            }
                            chosenTiers[k] = peerTier;
                            droppedFlags[k] = false;
                            foundPeerPlan = true;
                            break;
                        }
                        if (!foundPeerPlan) {
                            allPeersHaveMatchingPlan = false;
                            break;
                        }
                    }

                    if (!allPeersHaveMatchingPlan) {
                        for (size_t k = 0u; k < n; ++k) {
                            chosenTiers[k] = savedTiers[k];
                            droppedFlags[k] = savedDropped[k];
                        }
                        rejectMasks[i] |= static_cast<uint32_t>(PlanRejectBits::CrossBackendDependency);
                        continue;
                    }

                    ResourceBudgetVector chainTrialCost{};
                    uint32_t chainTrialShared = 0u;
                    BudgetDimension chainExceedDim = BudgetDimension::CpuResidentBytes;
                    uint64_t chainExceedReq = 0u;
                    uint64_t chainExceedAvail = 0u;
                    if (ComputeTotalCost(groups, chosenTiers, droppedFlags, chainTrialCost, chainTrialShared, true) &&
                        chainTrialCost.FitsWithin(availableAfterInFlight, chainExceedDim, chainExceedReq,
                                                  chainExceedAvail)) {
                        // Whole connected dependency chain upgraded atomically on the same backend!
                        break;
                    }

                    // Restore entire component atomically on budget failure.
                    for (size_t k = 0u; k < n; ++k) {
                        chosenTiers[k] = savedTiers[k];
                        droppedFlags[k] = savedDropped[k];
                    }
                    rejectMasks[i] |= static_cast<uint32_t>(PlanRejectBits::CrossBackendDependency) |
                                      static_cast<uint32_t>(PlanRejectBits::BudgetExceeded);
                    continue;
                }

                const QualityTier prevTier = chosenTiers[i];
                const bool prevDropped = droppedFlags[i];
                chosenTiers[i] = candidateTier;
                droppedFlags[i] = false;

                ResourceBudgetVector trialCost{};
                uint32_t trialShared = 0u;
                BudgetDimension exceedDim = BudgetDimension::CpuResidentBytes;
                uint64_t exceedReq = 0u;
                uint64_t exceedAvail = 0u;
                if (ComputeTotalCost(groups, chosenTiers, droppedFlags, trialCost, trialShared, true) &&
                    trialCost.FitsWithin(availableAfterInFlight, exceedDim, exceedReq, exceedAvail)) {
                    // Accepted! Stop searching lower tiers for this group.
                    break;
                }

                // Rejected: restore previous plan and record reason.
                chosenTiers[i] = prevTier;
                droppedFlags[i] = prevDropped;
                rejectMasks[i] |= static_cast<uint32_t>(PlanRejectBits::BudgetExceeded);
                if (g.hasActiveOldPool &&
                    (candidateTier != g.currentActiveTier || plan.simBackend != g.currentActiveBackend)) {
                    rejectMasks[i] |= static_cast<uint32_t>(PlanRejectBits::OverlapPeakExceeded);
                }
            }
        }
    }

    ResourceBudgetVector finalGroupCost{};
    uint32_t finalShared = 0u;
    if (!ComputeTotalCost(groups, chosenTiers, droppedFlags, finalGroupCost, finalShared, true)) {
        res.status = ErrorCode::SizeOverflow;
        return res;
    }

    ResourceBudgetVector totalCommitted{};
    if (!finalGroupCost.TryAdd(inFlightAndPendingRetireCost, totalCommitted)) {
        res.status = ErrorCode::SizeOverflow;
        return res;
    }

    ResourceBudgetVector remaining{};
    BudgetDimension dummyDim = BudgetDimension::CpuResidentBytes;
    uint64_t dummyReq = 0u;
    uint64_t dummyAvail = 0u;
    if (!policy.globalHardCap.TrySubtractClampedCheck(totalCommitted, remaining, dummyDim, dummyReq, dummyAvail)) {
        res.status = ErrorCode::QuotaExceeded;
        res.firstExceededDimension = dummyDim;
        res.exceededRequired = dummyReq;
        res.exceededAvailable = dummyAvail;
        return res;
    }

    res.status = ErrorCode::Ok;
    res.committedUsage = totalCommitted;
    res.remainingBudget = remaining;
    res.uniqueSharedResourceCount = finalShared;
    res.outcomeCount = static_cast<uint32_t>(n);

    for (size_t i = 0u; i < n; ++i) {
        const DependencyGroupSpec& g = groups[i];
        GroupAllocationOutcome& out = res.outcomes[i];
        out.stableKey = g.stableKey;
        out.dependencyGroupId = g.dependencyGroupId;
        out.requestedTier = effectiveCeiling;
        out.actualTier = chosenTiers[i];
        out.floorTier = floorTiers[i];
        out.coverageBucket = QuantizeCoverageBucket(g.maxViewportCoverage, g.boundsKnown);
        out.rejectReasonMask = rejectMasks[i];
        out.isCritical = g.isCritical;
        out.droppedToNoDraw = droppedFlags[i];
        out.visible = !droppedFlags[i];
        if (!droppedFlags[i]) {
            const GroupCandidatePlan& p = g.plans[static_cast<size_t>(chosenTiers[i])];
            out.actualBackend = p.simBackend;
            out.planDigest = p.planDigest;
        } else {
            out.actualBackend = nova::diag::VfxExecPath::None;
            out.planDigest = 0u;
        }
    }

    res.combinedPlanDigest = HashAllocationPlan(res);
    return res;
}

} // namespace nova::presentation::quality
