#pragma once

#include "application.hpp"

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
    resources::ServiceConfig assets{};
    world::ServiceConfig worlds{};
    graphics::Config graphics{};
    project::Game game{};
    resources::Key texture{};
    resources::Batch batch{};
    resources::Change change{};
    uint64_t submission = 0;
    uint32_t requested = 0;
    Status stopError = Status::Ok;
    bool ownsAssets = false;
    bool ownsWorlds = false;
    bool warming = true;
    bool retryAfterLoss = false;
    bool ready = false;
    bool stopping = false;
};

[[nodiscard]] Status Prepare(Delivery&, const Config&, const Package&) noexcept;
} // namespace nova::app
