#pragma once

#include "math/color.hpp"
#include "sequence/error.hpp"

namespace nova::runtime2d::internal {

// TD-026 instance color. This slot belongs to a bound presentation sprite,
// not to a shared project pipeline or its constant buffer.
inline constexpr uint64_t kSpriteTintParamId = 1001u;
inline constexpr uint32_t kSpriteTintFloat4 = 1u;
inline constexpr size_t kMaxLiveSpriteTints = 64u;

struct LiveSpriteTint {
    float rgba[4]{1.0f, 1.0f, 1.0f, 1.0f};
    bool active = false;

    [[nodiscard]] uint32_t Resolve(float r, float g, float b, float a) const noexcept {
        return ColorRGBA8::FromFloats(r * rgba[0], g * rgba[1], b * rgba[2], a * rgba[3]).PackRGBA();
    }
};

struct SpriteTintWrite {
    uint64_t slotKey = 0u;
    uint32_t slotId = 0u;
    uint64_t parameter = 0u;
    uint32_t type = 0u;
    float rgba[4]{};
    bool clear = false;
};

} // namespace nova::runtime2d::internal
