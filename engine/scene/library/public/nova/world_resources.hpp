#pragma once
#include <nova/runtime.hpp>

namespace nova::world {

struct TextureKey {
    uint64_t guid = 0;
    uint64_t localId = 0;
    uint32_t hasLocalId = 0;
    uint32_t variant = 0;
    constexpr bool operator==(const TextureKey&) const noexcept = default;
};

struct Version {
    RuntimeToken runtime{};
    uint8_t revision[32]{};
    uint64_t mount = 0;
    uint64_t device = 0; // Zero for CPU-only data.
    constexpr bool operator==(const Version&) const noexcept = default;
};

struct Binding {
    TextureKey key{};
    Version version{};
    uint64_t lease = 0;
};

struct TextureView {
    const uint8_t* rgba = nullptr;
    uint64_t bytes = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t sliceWidth = 0;
    uint32_t sliceHeight = 0;
};

// Owner-thread operations for one Runtime. Acquire and retain each transfer
// one lease on success. Read borrows pixels until release. Check validates
// a lease against the selected version. Release consumes and clears it.
struct Resources {
    void* context = nullptr;
    Status (*current)(void*, Version&) noexcept = nullptr;
    Status (*acquire)(void*, const TextureKey&, const Version&, Binding&) noexcept = nullptr;
    Status (*retain)(void*, const Binding&, Binding&) noexcept = nullptr;
    Status (*read)(void*, const Binding&, TextureView&) noexcept = nullptr;
    Status (*check)(void*, const Binding&, const Version&) noexcept = nullptr;
    void (*release)(void*, Binding&) noexcept = nullptr;
};

} // namespace nova::world
