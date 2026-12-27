#pragma once

#include <nova/world_resources.hpp>

namespace world_test {

// One Catalog per Runtime, on its owner thread. Keep it alive until WorldService
// has drained. Each successful acquire or retain owns one independent lease.
struct Catalog {
    void* state = nullptr;
    nova::world::Resources resources{};
};

struct CatalogStats {
    uint64_t acquired = 0;
    uint64_t released = 0;
    uint64_t live = 0;
    uint64_t reads = 0;
};

// Open verifies the complete V05 blade payload before publishing a service.
// The input path is borrowed during Open only. A rejected open leaves Catalog unchanged.
[[nodiscard]] nova::Status OpenCatalog(Catalog&, nova::RuntimeToken, const char* nrg1Path) noexcept;
[[nodiscard]] nova::Status InspectCatalog(const Catalog&, CatalogStats&) noexcept;
// Conflict leaves the service and its readers intact. Return all leases and retry.
[[nodiscard]] nova::Status CloseCatalog(Catalog&) noexcept;

} // namespace world_test
