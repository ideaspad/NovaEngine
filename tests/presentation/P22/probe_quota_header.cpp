#include "quality_quota.hpp"

#include <type_traits>

namespace {

using namespace nova::presentation::quality;

static_assert(sizeof(PlanRejectBits) == sizeof(uint32_t));
static_assert(static_cast<uint32_t>(PlanRejectBits::None) == 0u);
static_assert(static_cast<uint32_t>(PlanRejectBits::BudgetExceeded) == (1u << 0));
static_assert(static_cast<uint32_t>(PlanRejectBits::MissingVariant) == (1u << 1));
static_assert(static_cast<uint32_t>(PlanRejectBits::PlanUnavailable) == (1u << 2));
static_assert(static_cast<uint32_t>(PlanRejectBits::UnboundedCapacity) == (1u << 3));
static_assert(static_cast<uint32_t>(PlanRejectBits::BackendSwitchForbidden) == (1u << 4));
static_assert(static_cast<uint32_t>(PlanRejectBits::CrossBackendDependency) == (1u << 5));
static_assert(static_cast<uint32_t>(PlanRejectBits::OverlapPeakExceeded) == (1u << 6));
static_assert(static_cast<uint32_t>(PlanRejectBits::NoDrawForbidden) == (1u << 7));

static_assert(QuotaAllocationResult::kMaxGroups == 64u);
static_assert(QualityQuotaAllocator::kMaxGroups == 64u);
static_assert(QualityQuotaAllocator::kMaxUniqueSharedRefs == 128u);

static_assert(std::is_trivially_copyable_v<GroupAllocationOutcome> &&
              std::is_standard_layout_v<GroupAllocationOutcome> &&
              std::is_trivially_destructible_v<GroupAllocationOutcome>);
static_assert(std::is_trivially_copyable_v<QuotaAllocationResult> &&
              std::is_standard_layout_v<QuotaAllocationResult> &&
              std::is_trivially_destructible_v<QuotaAllocationResult>);
static_assert(std::is_default_constructible_v<QualityQuotaAllocator> &&
              std::is_trivially_copyable_v<QualityQuotaAllocator> &&
              std::is_trivially_destructible_v<QualityQuotaAllocator>);

[[nodiscard]] constexpr bool VerifyQuotaDefaults() noexcept {
    GroupAllocationOutcome out{};
    if (out.coverageBucket != 16u || out.droppedToNoDraw || out.transitionDeferred || !out.visible) {
        return false;
    }
    QuotaAllocationResult res{};
    return res.status == nova::ErrorCode::Ok && res.outcomeCount == 0u && !res.transitionDeferredForOverlap &&
           res.uniqueSharedResourceCount == 0u;
}

static_assert(VerifyQuotaDefaults());

} // namespace

int NovaP22ProbeQuotaHeader() noexcept {
    return static_cast<int>(nova::presentation::quality::QualityQuotaAllocator::kMaxGroups);
}
