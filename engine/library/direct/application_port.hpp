#pragma once

#include <nova/direct.hpp>

namespace nova::direct::detail {
// Private link between same-source Windows player components. The client is a
// fixed integer reduction of the canvas. Draw still reads the complete canvas.
[[nodiscard]] Status OpenApplicationV1(resources::Store& assets, Config& config) noexcept;
} // namespace nova::direct::detail
