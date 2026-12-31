#pragma once

#include "application.hpp"

namespace rfobs {
struct Event;

// The isolated development copy of shared/frame.cpp redirects only its draw call here.
[[nodiscard]] nova::Status Draw(nova::graphics::Display&, nova::world::Store&, nova::FrameToken,
                                const nova::world::DrawRequest&, const nova::graphics::Output&,
                                nova::graphics::Receipt&) noexcept;

// Single owner. The caller retains the window, session text and output path until return.
// Pending is retryable exclusively before a game dispatch.
[[nodiscard]] nova::Status Tick(nova::app::Application&, uint64_t now, const Event&, const char* session,
                                const wchar_t* directory, uint32_t& version) noexcept;
} // namespace rfobs
