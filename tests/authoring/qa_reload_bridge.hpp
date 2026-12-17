#pragma once

#include <foundation.hpp>

namespace nova::qa {

struct QaReloadResult {
    bool ok = false;
    int64_t scoreBeforeReload = 0;
    int64_t scoreAfterMigrate = 0;
    int64_t comboDefault = 0;
    int64_t scoreAfterGoodHit = 0;
    uint32_t preservedFields = 0u;
    uint32_t addedFields = 0u;
    bool badBatchRolledBack = false;
    uint64_t versionAfterBad = 0u;
    int64_t scoreAfterPostRollbackHit = 0;
};

[[nodiscard]] bool RunReloadPurityCheck(AllocatorContext alloc) noexcept;
[[nodiscard]] QaReloadResult RunReloadQa02Flow(AllocatorContext alloc) noexcept;

} // namespace nova::qa
