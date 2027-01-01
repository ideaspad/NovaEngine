#pragma once

#include <nova/resources_change.hpp>

namespace nova::direct {
struct Display;

// The host owns the Win32 client area and the stable configuration through
// Runtime cleanup. Cleanup clears display. No scene or language service is required.
struct Config {
    void* window = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    Display* display = nullptr;
};

// Row-major transform from the unit square to client pixels, origin at top left.
// Track the texture and hold an independent AcquireBatch lease through Draw.
struct Sprite {
    resources::Batch batch{};
    resources::Lease texture{};
    float m00 = 1;
    float m01 = 0;
    float m02 = 0;
    float m10 = 0;
    float m11 = 1;
    float m12 = 0;
    uint32_t rgba = 0xffffffffu;
};

// Optional synchronous readback, top-left RGBA8, tightly packed.
struct Pixels {
    uint8_t* rgba = nullptr;
    uint64_t bytes = 0;
};

struct Receipt {
    FrameToken frame{};
    resources::Version version{};
    uint64_t device = 0;
    uint64_t epoch = 0;
    uint64_t completion = 0;
    uint32_t adapterVendor = 0;
    uint32_t adapterDevice = 0;
    uint32_t records = 0;
    uint32_t drawCalls = 0;
    Status readback = Status::Unavailable;
    Status present = Status::Unavailable;
};

// Owner only. Open after Mount and EnableChanges at Ready, before any QueueChange.
// A successful Open binds the device to the resource service's shutdown sequence.
[[nodiscard]] Status Open(resources::Store& assets, Config& config) noexcept;

// One accepted submission per frame, called from FrameWork.submit. Sprites are
// borrowed in painter order. A rejected submission leaves the receipt unchanged.
// On Ok inspect readback and present separately. Do not resubmit an accepted frame.
[[nodiscard]] Status Draw(Display& display, FrameToken frame, const Sprite* sprites, uint32_t count, Pixels pixels,
                          Receipt& receipt) noexcept;

// Owner only, after Draw has returned. Reports the last observed progress
// without waiting. Use Runtime Pump or BeginFrame to poll the device. Only Ok
// writes complete. A stale runtime, device or epoch is not evidence of
// completion. Presentation and readback have independent results.
[[nodiscard]] Status Completed(Display& display, const Receipt& receipt, bool& complete) noexcept;
} // namespace nova::direct
