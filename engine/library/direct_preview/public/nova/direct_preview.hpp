#pragma once

#include <stdint.h>

#if defined(NOVA_DIRECT_PREVIEW_BUILD)
#define NOVA_DIRECT_PREVIEW_API __declspec(dllexport)
#else
#define NOVA_DIRECT_PREVIEW_API __declspec(dllimport)
#endif

namespace nova::preview {
using Display = uint64_t;
using Texture = uint64_t;
inline constexpr Texture kWhite = 0;
// Open keeps the three original slots. Explicit limits exclude kWhite.
inline constexpr uint32_t kMaxTextures = 3;
inline constexpr uint32_t kMaxTextureCapacity = 32;
inline constexpr uint32_t kMaxQuads = 65536;

enum class Status : uint32_t { Ok, Invalid, Capacity, Stale, Busy, Unavailable, Failed };

// Whole tightly packed straight-alpha RGBA8 image and a nonempty subrectangle.
struct Image {
    const uint8_t* rgba = nullptr;
    uint64_t bytes = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t sliceWidth = 0;
    uint32_t sliceHeight = 0;
};

// Unit square to top-left client pixels, row-major. Straight-alpha tint 0xRRGGBBAA.
struct Quad {
    Texture texture = kWhite;
    float m00 = 1;
    float m01 = 0;
    float m02 = 0;
    float m10 = 0;
    float m11 = 1;
    float m12 = 0;
    uint32_t rgba = 0xffffffffu;
};

struct Pixels {
    uint8_t* rgba = nullptr;
    uint64_t bytes = 0;
};

struct Receipt {
    uint64_t frame = 0;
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

struct Stats {
    uint64_t device = 0;
    uint64_t submitted = 0;
    uint64_t presented = 0;
    uint64_t lastSequence = 0;
    uint64_t textureBytes = 0;
    uint32_t live = 0;
    uint32_t retired = 0;
};

// HWND owner thread only. Keep the fixed-size window alive through Close.
// One display per thread. Start with a zero output handle.
[[nodiscard]] NOVA_DIRECT_PREVIEW_API Status Open(void* window, uint32_t width, uint32_t height,
                                                  Display& display) noexcept;

// 1..kMaxTextureCapacity slots shared by active, candidate and retiring images.
// The upload and resident byte limits are independent of this count.
[[nodiscard]] NOVA_DIRECT_PREVIEW_API Status OpenWithCapacity(void* window, uint32_t width, uint32_t height,
                                                              uint32_t textureCapacity, Display& display) noexcept;

// Copies the image before returning. Start with a zero output handle. Each
// success grants one independent owner. Never release the built-in white brush.
[[nodiscard]] NOVA_DIRECT_PREVIEW_API Status Stage(Display display, const Image& image, Texture& texture) noexcept;
[[nodiscard]] NOVA_DIRECT_PREVIEW_API Status Release(Display display, Texture texture) noexcept;

// A nonzero sequence must exceed the last accepted sequence. Ok means submitted,
// even if readback or presentation failed. Only present == Ok selects a new
// visible view. Empty Pixels skips readback. A rejected call preserves receipt.
// Receipt.present == Busy means DXGI reported occlusion after submission.
// Keep the commands and textures, throttle retries and use a new sequence.
// Check readback independently. Retrying presentation never requires a game tick.
[[nodiscard]] NOVA_DIRECT_PREVIEW_API Status Draw(Display display, uint64_t sequence, const Quad* quads, uint32_t count,
                                                  Pixels pixels, Receipt& receipt) noexcept;

// Poll retirements. Texture counts and bytes exclude the built-in brush.
[[nodiscard]] NOVA_DIRECT_PREVIEW_API Status Query(Display display, Stats& stats) noexcept;
// Releases outstanding textures. Retry Busy on the owner thread before
// destroying the window or unloading this module.
[[nodiscard]] NOVA_DIRECT_PREVIEW_API Status Close(Display display) noexcept;
} // namespace nova::preview

#undef NOVA_DIRECT_PREVIEW_API
