#pragma once

#include <nova/resources.hpp>
#include <nova/world.hpp>

namespace nova::resources {

// Owner thread only. Keep config at a stable address through World cleanup
// and the return of all readers. Start Resources before World on the same
// Runtime. The callbacks look up config.store on each call.
//
// Acquire and retain require empty outputs. Each success owns one reader.
// Acquire creates a live World binding. For a detached draw or snapshot,
// retain the binding or use resources::Acquire directly.
// Read borrows the full RGBA8 image and its selected rectangle until release.
// A failed release leaves the binding unchanged.
[[nodiscard]] world::Resources WorldResources(ServiceConfig& config) noexcept;

// Register the single World service for this Runtime after EnableChanges
// and before the first QueueChange. Keep the configuration stable through
// cleanup. Every live binding must be covered, including frozen Worlds.
// Existing snapshots retain their original versions and readers.
[[nodiscard]] Result IncludeWorlds(Store& store, world::ServiceConfig& worlds) noexcept;

} // namespace nova::resources
