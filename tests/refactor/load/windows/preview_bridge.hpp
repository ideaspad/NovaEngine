#pragma once

#include "hidden_window.hpp"
#include "project.hpp"

namespace rfload {
inline constexpr uint32_t kWidth = 960;
inline constexpr uint32_t kHeight = 540;

// The managed hook receives the same numeric verb in every phase of one request.
enum class Verb : uint32_t { Invalid, Open, Tick, Reload, Down, Up, FailUpload, FailPresent, Stale, Close };
struct Request {
    uint64_t seq = 0;
    Verb verb = Verb::Invalid;
    int x = 0;
    int y = 0;
};

struct Preview {
    const char* session = nullptr;
    nova::RuntimeToken runtime{};
    nova::project::Game game{};
    // Only a completed presentation advances these, independently of game.frames.
    uint64_t displayedFrame = 0;
    uint64_t displayedLayout = 0;
};

[[nodiscard]] const char* Name(Verb verb) noexcept;
// Owner thread only. The request and the target HWND are borrowed until return.
[[nodiscard]] bool Advance(Preview& preview, rfobs::HiddenWindow& window, const Request& request) noexcept;
} // namespace rfload
