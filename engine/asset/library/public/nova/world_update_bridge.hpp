#pragma once
#include <nova/resources_change.hpp>
#include <nova/world_resources_bridge.hpp>
#include <nova/world_update.hpp>
namespace nova::resources {
// Keep live on the owner thread until settlement or shutdown. Change the
// generation on revocation and advance write on every override. Do not reuse
// old values. The application display generation is zero for CPU-only clients.
struct UpdateGate {
    uint64_t session = 0;
    uint64_t generation = 0;
    uint64_t device = 0;
    uint64_t write = 0;
    constexpr bool operator==(const UpdateGate&) const noexcept = default;
};
struct UpdateSpec {
    const UpdateGate* live = nullptr;
    UpdateGate expected{};
    Digest sourceMap{};
    const world::TextureUpdate* field = nullptr;
};
struct UpdateTicket {
    Change change{};
    uint64_t replacement = 0;
};
// After EnableChanges and IncludeWorlds, for an approved development delivery.
// The target map accompanies MountInput::delivery. The optional field is copied.
// Inspect or cancel the accepted request via ticket.change.
[[nodiscard]] Result QueueUpdate(Store&, const Version&, const MountInput&, const UpdateSpec&, UpdateTicket&) noexcept;
// Retire after settlement, outside publication. May call the provider.
// Shutdown reclaims outstanding payloads.
[[nodiscard]] Result CollectUpdate(Store&, UpdateTicket&) noexcept;
} // namespace nova::resources
