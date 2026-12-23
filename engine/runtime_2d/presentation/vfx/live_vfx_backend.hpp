#pragma once

#include "device/handles.hpp"
#include "sequence/error.hpp"

namespace nova::runtime2d {

// A single NEF1 burst. Positions and sizes use design pixels (+Y down).
// Age is absolute, so retries and rebinds cannot apply a simulation delta twice.
// instanceId is an opaque, nonzero 64-bit lease key. Echo it unchanged in
// LiveVfxImage and use it with playGeneration through retire. Rebinding assigns
// a new key. It is independent of script handles, random seeds and draw order.
struct LiveVfxDispatch {
    uint64_t instanceId = 0u;
    uint64_t worldKey = 0u;
    uint64_t assetGuid = 0u;
    uint64_t step = 0u;
    uint64_t deviceGeneration = 0u;
    uint32_t playGeneration = 0u;
    uint32_t particleCount = 0u;
    uint32_t lifetimeSteps = 0u;
    uint32_t stepHz = 0u;
    uint32_t textureSide = 0u;
    float velocityX = 0.0f;
    float velocityY = 0.0f;
    float sizeX = 0.0f;
    float sizeY = 0.0f;
    float angularVelocity = 0.0f;
    float speedLimit = 0.0f;
    // Timed layout only. lifetimeSteps is a duration, not an absolute step.
    uint32_t firstStep = 0u;
    uint32_t historyCapacity = 0u;
    uint32_t historyLifetimeSteps = 0u;
    float historySpacing = 0.0f;
    float historyWidth = 0.0f;
    bool keepTail = false;

    [[nodiscard]] bool IsTimed() const noexcept { return firstStep != 0u || historyCapacity != 0u; }
    [[nodiscard]] uint64_t EndStep() const noexcept {
        return static_cast<uint64_t>(firstStep) + lifetimeSteps +
               (keepTail && historyLifetimeSteps > 0 ? historyLifetimeSteps - 1u : 0u);
    }
};

// The texture contains premultiplied color over transparent black, centered at
// the burst origin, ready for sampling by WorldCanvas on the same device.
struct LiveVfxImage {
    rhi::TextureHandle texture{};
    uint32_t dispatchCount = 0u;
    uint32_t drawCount = 0u;
    uint64_t instanceId = 0u;
    uint64_t step = 0u;
    uint64_t deviceGeneration = 0u;
    uint32_t playGeneration = 0u;
};

// Shell-owned. Bind after device creation. Unbind before destroying the shell's
// context or device. Successful prepare leases one output until retire. A failed
// prepare owns its cleanup. retire defers physical destruction through the RHI.
struct LiveVfxBackend {
    void* context = nullptr;
    Result<void> (*prepare)(void*, const LiveVfxDispatch&) noexcept = nullptr;
    Result<LiveVfxImage> (*dispatchDraw)(void*, const LiveVfxDispatch&) noexcept = nullptr;
    void (*retire)(void*, uint64_t instanceId, uint32_t playGeneration) noexcept = nullptr;
    bool supportsTimedTrail = false;

    [[nodiscard]] bool IsBound() const noexcept {
        return context != nullptr && prepare != nullptr && dispatchDraw != nullptr && retire != nullptr;
    }
    [[nodiscard]] bool IsEmpty() const noexcept {
        return context == nullptr && prepare == nullptr && dispatchDraw == nullptr && retire == nullptr &&
               !supportsTimedTrail;
    }
};

} // namespace nova::runtime2d
