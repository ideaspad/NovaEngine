#pragma once

#include <nova/world_resources.hpp>

namespace world_test {

// Owner-thread test catalog. Keep it alive through the last WorldService drain.
// A retained reader keeps its original pixels across a version switch. Only the
// selected version can be acquired or pass a submission check.
struct DrawCatalog {
    void* state = nullptr;
    nova::world::Resources resources{};
};

struct DrawCatalogStats {
    uint64_t acquired = 0; // Includes retains. All counts are successful operations.
    uint64_t retained = 0;
    uint64_t released = 0;
    uint64_t live = 0;
    uint64_t reads = 0;
    uint64_t checks = 0;
};

struct DrawVersion {
    bool alternate = false;
    uint64_t mount = 1;
    uint64_t device = 0; // Logical generation only. No device is opened.
};

[[nodiscard]] nova::Status OpenDrawCatalog(DrawCatalog&, nova::RuntimeToken, const char* nrg1) noexcept;
[[nodiscard]] nova::Status InspectDrawCatalog(const DrawCatalog&, DrawCatalogStats&) noexcept;
// Within a mount, the fixture permits A to B and increasing device generations.
// Returning to A requires a new mount. A successful selection cancels any scheduled switch.
[[nodiscard]] nova::Status SelectDrawVersion(DrawCatalog&, DrawVersion) noexcept;
// Switch immediately after the Nth subsequent successful check, counting from one.
[[nodiscard]] nova::Status ChangeOnCheck(DrawCatalog&, uint32_t nth, DrawVersion) noexcept;
// Conflict leaves all outstanding leases and the catalog intact.
[[nodiscard]] nova::Status CloseDrawCatalog(DrawCatalog&) noexcept;

} // namespace world_test
