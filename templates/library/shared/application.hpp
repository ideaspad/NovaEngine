#pragma once

#include "project.hpp"

#include <nova/graphics.hpp>

namespace nova::app {
struct Package {
    const char* directory = nullptr;
    const char* compatibility = nullptr;
    const char* delivery = nullptr;
};

struct Config {
    graphics::Surface surface{};
    NovaLangGame game{};
    resources::Target target = resources::Target::None;
    resources::Profile profile = resources::Profile::None;
    uint32_t abi = 0;
    // Slot zero is required. Omit slot one by leaving every field null.
    Package packages[2]{};
};

struct State;
struct Application {
    RuntimeToken runtime{};
    graphics::Display* display = nullptr;
    graphics::Surface surface{};
    State* state = nullptr;
    project::Game finalGame{};
    uint64_t sourceReferences = 0;

    Application() noexcept = default;
    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;
};

struct Frame {
    FrameReport report{};
    graphics::Receipt receipt{};
    graphics::Stats gpu{};
    resources::Stats cpu{};
    // Selecting an absent alternate reports Rejected / Unsupported here.
    // The current version remains usable and no ticket is issued.
    resources::Revision change{};
    FrameToken first{};
    uint32_t outfit = 0;
    uint32_t desired = 0;
    uint32_t edges = 0;
    uint32_t alpha = 0;
    uint64_t elapsedNs = 0;
    uint64_t nowNs = 0;
    project::Game game{};
};

// One owner thread. The host keeps the window or canvas alive through Stop.
// Pass an empty application. On any failure call Stop until ownership clears.
[[nodiscard]] Status Open(Application&, const Config&) noexcept;
// One opportunity. Pending means no game dispatch. No replay after dispatch.
// Readback is optional. Only a matching receipt with a successful readback
// identifies the caller's current pixels. Presentation is a separate result.
[[nodiscard]] Status Tick(Application&, uint64_t monotonicNs, graphics::Pixels, Frame&) noexcept;
// After a missing file arrives, request a retry of this application's current
// rejected ticket. The next Tick checks game intent before queuing a new ticket.
// Web waits for this notification. Native hosts also retry with bounded backoff.
[[nodiscard]] Status RetryContent(Application&, uint64_t serial) noexcept;
[[nodiscard]] Status Resize(Application&, const graphics::Surface&) noexcept;
[[nodiscard]] Status Recover(Application&, const graphics::Surface&) noexcept;
// Pending retains ownership and asks the host to retry on its next pump.
[[nodiscard]] Status Stop(Application&) noexcept;
} // namespace nova::app
