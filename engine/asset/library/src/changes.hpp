#pragma once

#include "store.hpp"

namespace nova::resources::detail {
// Each operation runs on the owner inside a resource Guard. Only the complete
// candidate may be published. A failure never consumes a new mount number.
Result PlanChange(Store&, Candidate&) noexcept;
Result AllocateCandidate(Store&, Candidate&) noexcept;
Result ReadCandidate(Store&, Candidate&, File) noexcept;
} // namespace nova::resources::detail
