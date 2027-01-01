#pragma once

#include <nova/direct_preview.hpp>

#include "graphics_internal.hpp"

namespace nova::preview::detail {
namespace gd = graphics::detail;
using Result = nova::Status;

struct Slot {
    Texture id = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    graphics::Rect slice{};
};

// Window, runtime and store live longer than the graphics backend. Each slot
// maps to one private image, with index zero reserved for the white brush.
struct Session {
    Display id = 0;
    RuntimeToken runtime{};
    resources::ServiceConfig service{};
    bool owns = false;
    bool closing = false;
    graphics::Config config{};
    graphics::Display* device = nullptr;
    uint32_t capacity = 0;
    Slot slots[kMaxTextureCapacity + 1]{};
    uint64_t lastSequence = 0;
    uint64_t clock = 0;
};

struct Submission {
    graphics::Display& device;
    gd::Packet& packet;
    Pixels pixels;
    graphics::Receipt result{};
};
} // namespace nova::preview::detail
