#pragma once

#include <nova/direct_preview.hpp>
#include <stdint.h>

namespace counter {

// Display owner thread. Borrow the complete source decoder's RGBA8 buffer
// through this call only. The caller owns the texture on success and releases
// it through the same display. A rejected stage leaves the output unchanged.
[[nodiscard]] nova::preview::Status StagePng(nova::preview::Display display, const uint8_t* rgba, uint64_t size,
                                             uint32_t width, uint32_t height, uint32_t x, uint32_t y,
                                             uint32_t sliceWidth, uint32_t sliceHeight,
                                             nova::preview::Texture& texture) noexcept;

} // namespace counter
