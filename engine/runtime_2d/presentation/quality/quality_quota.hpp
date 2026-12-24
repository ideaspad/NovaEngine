#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "quality_types.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"

namespace nova::presentation::quality {

#if NOVA_DIAG_IS_SHIPPING
static_assert(nova::diag::EffectiveTelemetryMode(nova::diag::TelemetryMode::DevelopmentCorrectness) ==
                  nova::diag::TelemetryMode::Shipping,
              "Shipping builds must strip dev telemetry modes from quality_quota.hpp");
#endif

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
static_assert(sizeof(PlanRejectBits) == sizeof(uint32_t) &&
              std::is_same_v<std::underlying_type_t<PlanRejectBits>, uint32_t>);

inline constexpr uint32_t kKnownPlanRejectBitsMask =
    static_cast<uint32_t>(PlanRejectBits::BudgetExceeded) | static_cast<uint32_t>(PlanRejectBits::MissingVariant) |
    static_cast<uint32_t>(PlanRejectBits::PlanUnavailable) | static_cast<uint32_t>(PlanRejectBits::UnboundedCapacity) |
    static_cast<uint32_t>(PlanRejectBits::BackendSwitchForbidden) |
    static_cast<uint32_t>(PlanRejectBits::CrossBackendDependency) |
    static_cast<uint32_t>(PlanRejectBits::OverlapPeakExceeded) | static_cast<uint32_t>(PlanRejectBits::NoDrawForbidden);
static_assert(kKnownPlanRejectBitsMask == 0xFFu);

[[nodiscard]] constexpr PlanRejectBits operator|(PlanRejectBits a, PlanRejectBits b) noexcept {
    return static_cast<PlanRejectBits>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

[[nodiscard]] constexpr PlanRejectBits operator&(PlanRejectBits a, PlanRejectBits b) noexcept {
    return static_cast<PlanRejectBits>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
}

[[nodiscard]] constexpr bool IsValidPlanRejectMask(uint32_t mask) noexcept {
    return (mask & ~kKnownPlanRejectBitsMask) == 0u;
}

[[nodiscard]] constexpr bool HasPlanRejectBit(uint32_t mask, PlanRejectBits bit) noexcept {
    const uint32_t b = static_cast<uint32_t>(bit);
    return b != 0u && (mask & b) == b;
}

[[nodiscard]] constexpr const char* PlanRejectBitName(PlanRejectBits bit) noexcept {
    switch (bit) {
        case PlanRejectBits::None:
            return "None";
        case PlanRejectBits::BudgetExceeded:
            return "BudgetExceeded";
        case PlanRejectBits::MissingVariant:
            return "MissingVariant";
        case PlanRejectBits::PlanUnavailable:
            return "PlanUnavailable";
        case PlanRejectBits::UnboundedCapacity:
            return "UnboundedCapacity";
        case PlanRejectBits::BackendSwitchForbidden:
            return "BackendSwitchForbidden";
        case PlanRejectBits::CrossBackendDependency:
            return "CrossBackendDependency";
        case PlanRejectBits::OverlapPeakExceeded:
            return "OverlapPeakExceeded";
        case PlanRejectBits::NoDrawForbidden:
            return "NoDrawForbidden";
    }
    return "Unknown";
}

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

    [[nodiscard]] constexpr bool HasRejectReasons() const noexcept { return rejectReasonMask != 0u; }
    [[nodiscard]] constexpr bool HasRejectBit(PlanRejectBits bit) const noexcept {
        return HasPlanRejectBit(rejectReasonMask, bit);
    }
    [[nodiscard]] constexpr bool IsDowngradedFromRequest() const noexcept {
        return IsValidQualityTier(requestedTier) && IsValidQualityTier(actualTier) &&
               IsHigherQuality(requestedTier, actualTier);
    }
    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return stableKey != 0u && dependencyGroupId != 0u && IsValidQualityTier(requestedTier) &&
               IsValidQualityTier(actualTier) && IsValidQualityTier(floorTier) &&
               static_cast<uint8_t>(actualBackend) <=
                   static_cast<uint8_t>(nova::diag::VfxExecPath::ComputeIndirect) &&
               coverageBucket <= 16u && IsValidPlanRejectMask(rejectReasonMask) && (visible == !droppedToNoDraw) &&
               !(isCritical && droppedToNoDraw);
    }
};
static_assert(std::is_trivially_copyable_v<GroupAllocationOutcome> &&
              std::is_standard_layout_v<GroupAllocationOutcome> &&
              std::is_trivially_destructible_v<GroupAllocationOutcome>);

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

    [[nodiscard]] constexpr bool IsOk() const noexcept { return status == ErrorCode::Ok; }

    [[nodiscard]] constexpr uint32_t SafeOutcomeCount() const noexcept {
        return outcomeCount <= static_cast<uint32_t>(kMaxGroups) ? outcomeCount : static_cast<uint32_t>(kMaxGroups);
    }

    [[nodiscard]] constexpr const GroupAllocationOutcome* TryOutcomeAt(uint32_t index) const noexcept {
        return index < SafeOutcomeCount() ? outcomes.TryGet(index) : nullptr;
    }

    [[nodiscard]] constexpr Span<const GroupAllocationOutcome> OutcomesSpan() const noexcept {
        return Span<const GroupAllocationOutcome>(outcomes.Data(), SafeOutcomeCount());
    }

    [[nodiscard]] constexpr const GroupAllocationOutcome* FindOutcomeByStableKey(uint64_t stableKey) const noexcept {
        const uint32_t safeCount = SafeOutcomeCount();
        for (uint32_t i = 0u; i < safeCount; ++i) {
            if (outcomes[i].stableKey == stableKey) {
                return &outcomes[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] constexpr const GroupAllocationOutcome* FindOutcomeByGroupId(
        uint32_t dependencyGroupId) const noexcept {
        if (dependencyGroupId == 0u) {
            return nullptr;
        }
        const uint32_t safeCount = SafeOutcomeCount();
        for (uint32_t i = 0u; i < safeCount; ++i) {
            if (outcomes[i].dependencyGroupId == dependencyGroupId) {
                return &outcomes[i];
            }
        }
        return nullptr;
    }
};
static_assert(QuotaAllocationResult::kMaxGroups == 64u);
static_assert(std::is_trivially_copyable_v<QuotaAllocationResult> &&
              std::is_standard_layout_v<QuotaAllocationResult> &&
              std::is_trivially_destructible_v<QuotaAllocationResult>);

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

    [[nodiscard]] static constexpr bool IsValidGroupCount(size_t groupCount) noexcept {
        return groupCount <= kMaxGroups;
    }

    [[nodiscard]] static constexpr bool IsValidUniqueSharedRefCount(size_t sharedRefCount) noexcept {
        return sharedRefCount <= kMaxUniqueSharedRefs;
    }

    [[nodiscard]] QuotaAllocationResult Allocate(const QualityPolicy& policy, QualityTier adaptiveRequestedTier,
                                                 const ResourceBudgetVector& inFlightAndPendingRetireCost,
                                                 Span<const DependencyGroupSpec> groups) const noexcept;
};

static_assert(QualityQuotaAllocator::kMaxGroups == 64u && QualityQuotaAllocator::kMaxUniqueSharedRefs == 128u);
static_assert(std::is_empty_v<QualityQuotaAllocator> && std::is_default_constructible_v<QualityQuotaAllocator> &&
              std::is_trivially_copyable_v<QualityQuotaAllocator> &&
              std::is_trivially_destructible_v<QualityQuotaAllocator>);

namespace quality_quota_invariants {

[[nodiscard]] constexpr bool VerifyQualityQuotaInvariants() noexcept {
    if (!IsValidPlanRejectMask(0u) || !IsValidPlanRejectMask(kKnownPlanRejectBitsMask) ||
        IsValidPlanRejectMask(1u << 8)) {
        return false;
    }
    const uint32_t mask = static_cast<uint32_t>(PlanRejectBits::BudgetExceeded | PlanRejectBits::OverlapPeakExceeded);
    if (!HasPlanRejectBit(mask, PlanRejectBits::BudgetExceeded) ||
        !HasPlanRejectBit(mask, PlanRejectBits::OverlapPeakExceeded) ||
        HasPlanRejectBit(mask, PlanRejectBits::MissingVariant) ||
        HasPlanRejectBit(mask, PlanRejectBits::None)) {
        return false;
    }
    if (!QualityQuotaAllocator::IsValidGroupCount(QualityQuotaAllocator::kMaxGroups) ||
        QualityQuotaAllocator::IsValidGroupCount(QualityQuotaAllocator::kMaxGroups + 1u) ||
        !QualityQuotaAllocator::IsValidUniqueSharedRefCount(QualityQuotaAllocator::kMaxUniqueSharedRefs) ||
        QualityQuotaAllocator::IsValidUniqueSharedRefCount(QualityQuotaAllocator::kMaxUniqueSharedRefs + 1u)) {
        return false;
    }
    GroupAllocationOutcome outcome{};
    outcome.stableKey = 42u;
    outcome.dependencyGroupId = 7u;
    outcome.requestedTier = QualityTier::High;
    outcome.actualTier = QualityTier::Medium;
    if (!outcome.IsValid() || !outcome.IsDowngradedFromRequest()) {
        return false;
    }
    outcome.isCritical = true;
    outcome.droppedToNoDraw = true;
    outcome.visible = false;
    if (outcome.IsValid()) {
        return false;
    }
    // Verify SafeOutcomeCount / TryOutcomeAt / FindOutcomeByStableKey clamp out-of-range outcomeCount.
    QuotaAllocationResult res{};
    res.outcomes[0].stableKey = 99u;
    res.outcomes[0].dependencyGroupId = 3u;
    res.outcomeCount = static_cast<uint32_t>(QuotaAllocationResult::kMaxGroups + 10u);
    if (res.SafeOutcomeCount() != QuotaAllocationResult::kMaxGroups || res.TryOutcomeAt(0u) == nullptr ||
        res.TryOutcomeAt(static_cast<uint32_t>(QuotaAllocationResult::kMaxGroups)) != nullptr ||
        res.FindOutcomeByStableKey(99u) != &res.outcomes[0] || res.FindOutcomeByStableKey(12345u) != nullptr ||
        res.FindOutcomeByGroupId(3u) != &res.outcomes[0] || res.FindOutcomeByGroupId(0u) != nullptr) {
        return false;
    }
    return true;
}

static_assert(VerifyQualityQuotaInvariants());

} // namespace quality_quota_invariants

} // namespace nova::presentation::quality
