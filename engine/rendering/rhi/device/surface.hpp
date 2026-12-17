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

[[nodiscard]] inline const char* SurfaceStateName(SurfaceState state) noexcept {
    switch (state) {
        case SurfaceState::Active: return "Active";
        case SurfaceState::OutOfDate: return "OutOfDate";
        case SurfaceState::Minimized: return "Minimized";
        case SurfaceState::Lost: return "Lost";
    }
    return "Unknown";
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

} // namespace nova::rhi
