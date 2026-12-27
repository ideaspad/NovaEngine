#pragma once
#include <nova/trace.hpp>
namespace nova::trace {
[[nodiscard]] Status Copy(const Plan&, const world::DrawFrame&, const graphics::Output&, const graphics::Receipt&,
                          Record* rows, uint32_t capacity) noexcept;
} // namespace nova::trace
