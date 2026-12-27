#pragma once

#include <nova/graphics.hpp>

namespace surface_case {
bool SetClient(const nova::graphics::Surface& current, uint32_t width, uint32_t height) noexcept;
bool Start(const nova::graphics::Surface& surface, int argc, char** argv) noexcept;
bool Tick() noexcept;
int Exit() noexcept;
} // namespace surface_case
