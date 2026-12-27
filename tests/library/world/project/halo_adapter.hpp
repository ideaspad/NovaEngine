#pragma once

#include <nova/world.hpp>

namespace world_test {

inline constexpr uint64_t kHaloType = 0xa001002003004005ULL;
inline constexpr uint64_t kAnchorType = 0xd500000000000002ULL;

// Keep one project per Runtime, on the owner thread. The service borrows types until cleanup.
struct Project {
    void* state = nullptr;
    nova::world::TypeOps types[2]{}; // Multiple Halos, at most one Anchor per entity.
};

struct ProjectStats {
    uint64_t prepared = 0;
    uint64_t retired = 0;
    uint64_t live = 0;
    uint32_t contexts = 0; // Currently open Halo contexts.
};

// Open into an empty project. Close after the last retire. Conflict leaves the project usable.
[[nodiscard]] nova::Status OpenProject(Project&) noexcept;
[[nodiscard]] nova::Status InspectProject(const Project&, ProjectStats&) noexcept;
[[nodiscard]] nova::Status CloseProject(Project&) noexcept;

} // namespace world_test
