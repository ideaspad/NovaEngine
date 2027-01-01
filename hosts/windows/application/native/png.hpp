#pragma once

#include "surface.hpp"

namespace surface {
struct Source {
    const uint8_t* data = nullptr;
    uint32_t bytes = 0;
};

struct Pixels {
    uint8_t* rgba = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bytes = 0;
    Pixels() = default;
    Pixels(const Pixels&) = delete;
    Pixels& operator=(const Pixels&) = delete;
    ~Pixels() {
        delete[] rgba;
    }
};

[[nodiscard]] Code Parse(const uint8_t* batch, uint32_t bytes, Source (&images)[kSlots], bool initial) noexcept;
[[nodiscard]] Code DecodePng(Source png, Pixels& pixels) noexcept;
} // namespace surface
