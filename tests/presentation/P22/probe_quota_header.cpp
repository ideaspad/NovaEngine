#include "quality_quota.hpp"

int NovaP22ProbeQuotaHeader() noexcept {
    return static_cast<int>(nova::presentation::quality::QualityQuotaAllocator::kMaxGroups);
}
