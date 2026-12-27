#pragma once

#include <nova/resources_change.hpp>
#include <nova/world_draw.hpp>

namespace nova::graphics {
struct Display;
// The host owns the native window or WebGL2 canvas. Retain its name and
// surface until the resource service finishes shutdown or replaces it.
struct Surface {
    void* window = nullptr;
    const char* canvas = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t target = 1;
    uint64_t generation = 1;
};
struct Limits {
    uint64_t textures = 128ull * 1024 * 1024;
    uint64_t staging = 32ull * 1024 * 1024;
    uint64_t fixed = 32ull * 1024 * 1024;
    uint32_t images = 4096;
    uint32_t records = 65536;
    uint32_t identities = 131072;
};
struct Config {
    Surface surface{};
    Limits limits{};
    Display* display = nullptr;
};
struct Rect {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};
struct BatchItem {
    uint32_t view = 0;
    uint32_t span = 0;
    uint32_t item = 0;
    resources::Batch batch{};
};
// Optional synchronous readback in top-left order. Caller-owned, never retained.
struct Pixels {
    uint8_t* rgba = nullptr;
    uint64_t bytes = 0;
};
struct Output {
    // One viewport per partition. Null and zero select the whole surface.
    const Rect* areas = nullptr;
    uint32_t areaCount = 0;
    const BatchItem* batches = nullptr;
    uint32_t batchCount = 0;
    Pixels readback{};
};
struct Token {
    RuntimeToken runtime{};
    uint64_t device = 0;
    uint64_t epoch = 0;
    uint64_t value = 0;
    constexpr bool operator==(const Token&) const noexcept = default;
};
struct Receipt {
    FrameToken frame{};
    resources::MountInfo mount{};
    uint64_t submission = 0;
    uint64_t target = 0;
    uint64_t targetGeneration = 0;
    Token token{};
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t records = 0;
    bool redrawn = false;
    Status readback = Status::Unavailable;
    Status present = Status::Unavailable;
};
enum class State : uint32_t { Offline, Ready, Lost, Quarantined, Stopping };
struct Stats {
    State state = State::Offline;
    uint64_t device = 0;
    uint64_t active = 0;
    uint64_t candidate = 0;
    uint64_t retired = 0;
    uint64_t staging = 0;
    uint64_t fixed = 0;
    uint64_t peakTextures = 0;
    uint64_t peakStaging = 0;
    uint64_t uploaded = 0;
    uint64_t uploads = 0;
    uint64_t submitted = 0;
    uint64_t presented = 0;
    uint64_t reclaimed = 0;
    uint64_t abandoned = 0;
    uint64_t shortage = 0;
    uint64_t heldGuid = 0;
    uint32_t heldReaders = 0;
    uint32_t pending = 0;
    uint32_t images = 0;
    uint32_t deferred = 0;
    uint32_t quarantined = 0;
    Status lastError = Status::Ok;
    // Physical adapter ids when provided by this device, otherwise zero.
    uint32_t adapterVendor = 0;
    uint32_t adapterDevice = 0;
};
// Owner only. Once at Ready after EnableChanges and before QueueChange.
// Keep config stable until resource cleanup clears display.
[[nodiscard]] Status Open(resources::Store&, Config&) noexcept;
[[nodiscard]] Status Inspect(Display&, Stats&) noexcept;
// Call from FrameWork.submit. The world matrix maps the top-left unit quad
// into viewport-local pixels. Submission, readback, present and completion
// are distinct outcomes. Failed submissions leave the receipt intact.
[[nodiscard]] Status Draw(Display&, world::Store&, FrameToken, const world::DrawRequest&, const Output&,
                          Receipt&) noexcept;
[[nodiscard]] Status Completed(Display&, Token, bool&) noexcept;
// First submission of an actual image since this mount, Unavailable if unused.
[[nodiscard]] Status First(Display&, resources::Key, FrameToken&) noexcept;
[[nodiscard]] Status First(Display&, world::ComponentRef, uint64_t field, resources::Key, FrameToken&) noexcept;
[[nodiscard]] Status First(Display&, resources::Batch, resources::Key, FrameToken&) noexcept;
// Host resizes the same window or canvas first. Between frames, pass a
// new Surface with the measured pixel size and a strictly newer generation.
// Success updates Config::surface, keeps the device and expires Redraw until
// the next draw. On backend failure retry with the live extent before drawing.
// Do not pass an edited Config::surface.
[[nodiscard]] Status Resize(Display&, const Surface&) noexcept;
// Recover only after confirmed loss. Redraw uses the latest accepted frame
// for this mount. Neither operation invokes game code.
[[nodiscard]] Status Recover(Display&, const Surface&) noexcept;
[[nodiscard]] Status Redraw(Display&, Pixels, Receipt&) noexcept;
} // namespace nova::graphics
