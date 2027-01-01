#pragma once

#include <nova/direct.hpp>

#include "graphics_internal.hpp"

namespace nova::direct {
// Value records for the existing synchronous graphics packet consumer.
struct Batch {
    explicit Batch(AllocatorContext allocator) noexcept : records(allocator), runs(allocator), items(allocator) {}

    Array<world::DrawRecord> records;
    Array<world::DrawRun> runs;
    Array<graphics::BatchItem> items;

    [[nodiscard]] Status Expand(resources::Store& store, const world::Version& version, const Sprite* sprites,
                                uint32_t count) noexcept;
};

// The direct-only producer is the sole creator of the underlying graphics
// configuration. Its resource hook returns ownership on final device cleanup.
struct Display final : graphics::Config {
    explicit Display(direct::Config& config, bool fixedClient = false) noexcept
        : owner(config), fixedIntegerClient(fixedClient) {
        surface = {config.window, nullptr, config.width, config.height};
    }

    direct::Config& owner;
    const bool fixedIntegerClient;
    // The graphics device is destroyed before this frontend. Its heap cannot
    // own the retained arrays. Destroy scratch before its own allocator.
    HeapAllocator scratchHeap{};
    Batch scratch{scratchHeap.Context()};
    bool scratchBusy = false;
};
} // namespace nova::direct

namespace nova::graphics::detail {
[[nodiscard]] Status OpenDirect(resources::Store&, direct::Display&) noexcept;
[[nodiscard]] Status SubmitDirect(Display&, const world::DrawFrame&, const Output&, Receipt&) noexcept;
} // namespace nova::graphics::detail
