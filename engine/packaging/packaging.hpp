#pragma once

// Nova Packaging & Release Compliance umbrella header.
// Every included header compiles standalone with zero STL and links ONLY nova_foundation.

#include "crypto_verify.hpp"
#include "paired_commit.hpp"
#include "platform_extension.hpp"
#include "release_checklist.hpp"
#include "update_policy.hpp"

namespace nova::pkg {

[[nodiscard]] inline const char* PackagingVersionTag() noexcept {
    return "nova_packaging/0.4-rel";
}

} // namespace nova::pkg
