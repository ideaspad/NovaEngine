#pragma once

#include "device/handles.hpp"
#include "device/rhi_types.hpp"

namespace nova::rhi {

enum class SurfaceState : u8 {
    Active = 0,
    OutOfDate,
    Minimized,
    Lost,
};

[[nodiscard]] constexpr bool IsValidSurfaceState(SurfaceState state) noexcept {
    return static_cast<u8>(state) <= static_cast<u8>(SurfaceState::Lost);
}

[[nodiscard]] inline const char* SurfaceStateName(SurfaceState state) noexcept {
    switch (state) {
        case SurfaceState::Active: return "Active";
        case SurfaceState::OutOfDate: return "OutOfDate";
        case SurfaceState::Minimized: return "Minimized";
        case SurfaceState::Lost: return "Lost";
    }
    return "Unknown";
}

[[nodiscard]] constexpr bool IsValidSurfaceExtent(Extent2D extent, u32 maxDimension = UINT32_MAX) noexcept {
    return extent.width > 0u && extent.height > 0u && extent.width <= maxDimension && extent.height <= maxDimension;
}

[[nodiscard]] constexpr SurfaceState EvaluateSurfaceState(SurfaceState reported, Extent2D currentExtent,
                                                          Extent2D swapchainExtent = Extent2D{0u, 0u}) noexcept {
    if (!IsValidSurfaceState(reported) || reported == SurfaceState::Lost) {
        return SurfaceState::Lost;
    }
    if (currentExtent.width == 0u || currentExtent.height == 0u) {
        return SurfaceState::Minimized;
    }
    if (reported == SurfaceState::Minimized) {
        return SurfaceState::Minimized;
    }
    if (reported == SurfaceState::OutOfDate) {
        return SurfaceState::OutOfDate;
    }
    if (swapchainExtent.width != 0u && swapchainExtent.height != 0u &&
        (currentExtent.width != swapchainExtent.width || currentExtent.height != swapchainExtent.height)) {
        return SurfaceState::OutOfDate;
    }
    return SurfaceState::Active;
}

[[nodiscard]] constexpr SurfaceState NextSurfaceStateOnExtentChange(SurfaceState current, Extent2D previousExtent,
                                                                    Extent2D nextExtent) noexcept {
    if (!IsValidSurfaceState(current) || current == SurfaceState::Lost) {
        return SurfaceState::Lost;
    }
    if (nextExtent.width == 0u || nextExtent.height == 0u) {
        return SurfaceState::Minimized;
    }
    if (current == SurfaceState::Minimized || current == SurfaceState::OutOfDate) {
        return SurfaceState::OutOfDate;
    }
    if (nextExtent.width != previousExtent.width || nextExtent.height != previousExtent.height) {
        return SurfaceState::OutOfDate;
    }
    return SurfaceState::Active;
}

[[nodiscard]] constexpr SurfaceState NextSurfaceStateOnRecover(SurfaceState current, Extent2D currentExtent) noexcept {
    if (!IsValidSurfaceState(current) || current == SurfaceState::Lost) {
        return SurfaceState::Lost;
    }
    if (currentExtent.width == 0u || currentExtent.height == 0u) {
        return SurfaceState::Minimized;
    }
    return SurfaceState::Active;
}

[[nodiscard]] constexpr bool CanPresentOnSurface(SurfaceState state, Extent2D currentExtent,
                                                 Extent2D swapchainExtent) noexcept {
    return IsValidSurfaceExtent(swapchainExtent) &&
           EvaluateSurfaceState(state, currentExtent, swapchainExtent) == SurfaceState::Active;
}

class ISurface {
public:
    virtual ~ISurface() = default;
    [[nodiscard]] virtual Extent2D Extent() const noexcept = 0;
    [[nodiscard]] virtual SurfaceState State() const noexcept = 0;
    [[nodiscard]] virtual Format PreferredFormat() const noexcept = 0;
    virtual void Recover() noexcept = 0;
};

struct SwapchainDesc {
    StringView label;
    ISurface* surface = nullptr;
    u32 width = 0;
    u32 height = 0;
    u32 imageCount = 2;
    Format format = Format::BGRA8Unorm;
    bool vsync = true;
};

struct SwapchainImage {
    TextureHandle texture{};
    TextureViewHandle view{};
    u32 imageIndex = 0;
    u32 epoch = 0;
    bool valid = false;
};

[[nodiscard]] constexpr bool IsValidSwapchainImage(const SwapchainImage& image, u32 expectedEpoch = 0u) noexcept {
    return image.valid && image.epoch != 0u && image.epoch <= kHandleEpochMask &&
           image.texture.MatchesEpoch(image.epoch) && image.view.MatchesEpoch(image.epoch) &&
           (expectedEpoch == 0u || image.epoch == expectedEpoch);
}

} // namespace nova::rhi
