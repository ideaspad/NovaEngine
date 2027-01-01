#pragma once

#include <stdint.h>

namespace replay {
constexpr uint32_t kFrames = 240;
constexpr uint32_t kCapacity = 128;
constexpr uint32_t kRowWords = 10;
constexpr uint32_t kWords = 1 + kRowWords * kCapacity;

struct Attributes {
    uint32_t rgba, tag, texture, id;
};
struct Row {
    float m00, m01, x, m10, m11, y;
    Attributes attributes;
};
static_assert(sizeof(Row) == kRowWords * sizeof(uint32_t));

// Caller supplies one contiguous row of kRowWords, borrowed until return.
Row Decode(const uint32_t* source) noexcept;
void Encode(uint32_t* target, const Row& row) noexcept;
} // namespace replay
