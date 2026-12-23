#pragma once

#include <stdint.h>

namespace nova::rhi {
// One burst, optionally delayed with a single trail. Position and size are in pixels, +Y down. Replaying
// the same absolute step regenerates exactly the same premultiplied image.
struct VulkanVfxDesc {
    uint64_t instanceId = 0;
    uint64_t worldKey = 0;
    uint64_t assetGuid = 0;
    uint64_t step = 0;
    uint64_t deviceGeneration = 0;
    uint32_t playGeneration = 0;
    uint32_t particleCount = 0;
    uint32_t lifetimeSteps = 0;
    uint32_t stepHz = 0;
    uint32_t textureSide = 0;
    float velocityX = 0;
    float velocityY = 0;
    float sizeX = 0;
    float sizeY = 0;
    float angularVelocity = 0;
    float speedLimit = 0;
    uint32_t firstStep = 0;
    uint32_t historyCapacity = 0;
    uint32_t historyLifetimeSteps = 0;
    float historySpacing = 0;
    float historyWidth = 0;
    bool keepTail = false;
};

#if defined(NOVA_LIVE_VFX_PROBE)
struct VulkanTrailPoint {
    float x, y, width;
    uint32_t birth;
};
struct VulkanTrailPage {
    uint32_t head, count, step, reserved;
    VulkanTrailPoint points[256];
};
#endif
} // namespace nova::rhi
