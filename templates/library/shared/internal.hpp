#pragma once

#include "application.hpp"
#include "world_objects.hpp"

#include <nova/world_resources_bridge.hpp>

namespace nova::app {
// Long-lived source and service contexts cannot move while the runtime is alive.
struct Delivery {
#if defined(_WIN32)
    using Character = wchar_t;
#else
    using Character = char;
#endif
    Character* paths[4]{};
    resources::MountInput mount{};
    uint32_t references = 0;
    bool releaseError = false;

    Delivery() noexcept = default;
    ~Delivery() noexcept;
    Delivery(const Delivery&) = delete;
    Delivery& operator=(const Delivery&) = delete;
};

struct State {
    Delivery deliveries[2]{};
    // Only a prepared package has a concrete target.
    uint32_t DeliveryCount() const noexcept {
        return deliveries[1].mount.target == resources::Target::None ? 1u : 2u;
    }

    resources::ServiceConfig assets{};
    world::ServiceConfig worlds{};
    WorldObjects objects{};
    graphics::Config graphics{};
    project::Game game{};
    // Slot zero is tracked before Attach and is also used by legacy projects.
    // Keep the accepted bindings independent of mutable game state through Stop.
    resources::Key texture{};
    resources::Batch batch{};
    resources::Key extraTextures[project::kMaxTextures - 1]{};
    resources::Batch extraBatches[project::kMaxTextures - 1]{};
    uint32_t textureCount = 0;

    const resources::Key& Texture(uint32_t slot) const noexcept {
        return slot ? extraTextures[slot - 1] : texture;
    }

    const resources::Batch& BatchAt(uint32_t slot) const noexcept {
        return slot ? extraBatches[slot - 1] : batch;
    }

    resources::Revision revision{};
    uint64_t rejectedNs = 0;
    uint64_t retryDelayNs = 0;
    uint64_t submission = 0;
    uint32_t requested = 0;
    Status stopError = Status::Ok;
    bool ownsAssets = false;
    bool ownsWorlds = false;
    bool warming = true;
    bool retryAfterLoss = false;
    bool retryRequested = false;
    bool ready = false;
    bool stopping = false;
};

[[nodiscard]] Status Prepare(Delivery&, const Config&, const Package&) noexcept;
[[nodiscard]] Status UpdateContent(State&, Frame&, const resources::MountInfo&) noexcept;
} // namespace nova::app
