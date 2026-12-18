#pragma once

#include <cstddef>
#include <cstdint>

#include "batch_frames2d.hpp"
#include "device/device.hpp"
#include "memory/allocator.hpp"
#include "resources/descriptors.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"

namespace nova::render {

// Multi-texture LRU view cache key: exact device epoch + full 64-bit TextureHandle
// identity (epoch | generation | slot) + normalized TextureViewDesc (RFC-0012 Pillar 3).
struct TextureViewCacheKey2D {
    uint32_t deviceEpoch = 0u;
    rhi::TextureHandle texture{};
    rhi::NormalizedTextureViewDesc viewDesc{};

    [[nodiscard]] constexpr bool operator==(const TextureViewCacheKey2D& other) const noexcept {
        return deviceEpoch == other.deviceEpoch && texture == other.texture &&
               viewDesc.viewType == other.viewDesc.viewType &&
               viewDesc.range.aspect == other.viewDesc.range.aspect &&
               viewDesc.range.baseMipLevel == other.viewDesc.range.baseMipLevel &&
               viewDesc.range.mipLevelCount == other.viewDesc.range.mipLevelCount &&
               viewDesc.range.baseArrayLayer == other.viewDesc.range.baseArrayLayer &&
               viewDesc.range.layerCount == other.viewDesc.range.layerCount;
    }

    [[nodiscard]] constexpr bool operator!=(const TextureViewCacheKey2D& other) const noexcept {
        return !(*this == other);
    }
};

struct TextureViewCacheStats2D {
    size_t capacity = 0u;
    size_t liveCount = 0u;
    uint64_t hits = 0u;
    uint64_t misses = 0u;
    uint64_t creates = 0u;
    uint64_t evictions = 0u;
    uint64_t invalidations = 0u;
    uint64_t residentBytes = 0u;
};

// Bounded cross-frame LRU cache for RHI TextureViews.
// - Keyed by (deviceEpoch, full TextureHandle.value, NormalizedTextureViewDesc) with exact equality.
// - Pins views acquired in the active frame so mid-frame eviction never drops live bindings.
// - Steady-state zero heap allocations after Initialize().
// - Never destroys old-epoch views through a new device after context loss/rebind.
class TextureViewCache2D {
public:
    TextureViewCache2D() noexcept = default;
    ~TextureViewCache2D();
    TextureViewCache2D(const TextureViewCache2D&) = delete;
    TextureViewCache2D& operator=(const TextureViewCache2D&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, rhi::IDevice& device,
                                          size_t capacity = 256u) noexcept;
    [[nodiscard]] Result<void> Shutdown(BatchFrames2D* dependentFrames = nullptr) noexcept;
    [[nodiscard]] Result<void> RebindDevice(rhi::IDevice& device,
                                            BatchFrames2D* dependentFrames = nullptr) noexcept;

    void BeginFrame() noexcept;
    void EndFrame() noexcept;

    // Acquires (or creates) a cached view matching (deviceEpoch, texture, normalized viewDesc).
    // On hit, updates LRU tick and pins for the current frame. If contentGeneration changed since
    // last acquisition, bumps viewGeneration so callers can refresh bind groups safely.
    [[nodiscard]] Result<rhi::TextureViewHandle> AcquireView(
        rhi::TextureHandle texture, const rhi::TextureViewDesc& desc = rhi::TextureViewDesc{},
        uint64_t contentGeneration = 1u, uint64_t* outViewGeneration = nullptr,
        BatchFrames2D* dependentFrames = nullptr) noexcept;

    // Explicit invalidation for UI window close, font swap, locale switch, or texture unload.
    // Must be called when no invalidated view is pinned in an active frame.
    [[nodiscard]] Result<uint32_t> InvalidateTexture(rhi::TextureHandle texture,
                                                     BatchFrames2D* dependentFrames = nullptr) noexcept;
    [[nodiscard]] Result<bool> InvalidateView(rhi::TextureViewHandle view,
                                              BatchFrames2D* dependentFrames = nullptr) noexcept;
    [[nodiscard]] Result<void> InvalidateAll(BatchFrames2D* dependentFrames = nullptr) noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_device != nullptr; }
    [[nodiscard]] uint32_t DeviceEpoch() const noexcept { return m_epoch; }
    [[nodiscard]] TextureViewCacheStats2D Stats() const noexcept;

private:
    struct Entry {
        TextureViewCacheKey2D key{};
        rhi::TextureViewHandle view{};
        uint64_t contentGeneration = 0u;
        uint64_t viewGeneration = 0u;
        uint64_t lastUsedTick = 0u;
        bool pinned = false;
    };

    [[nodiscard]] bool Live() const noexcept;
    [[nodiscard]] Result<void> EvictAt(size_t index, BatchFrames2D* dependentFrames, bool countAsEviction) noexcept;

    rhi::IDevice* m_device = nullptr;
    uint32_t m_epoch = 0u;
    size_t m_capacity = 0u;
    uint64_t m_accessTick = 0u;
    uint64_t m_nextViewGeneration = 1u;
    bool m_inFrame = false;
    Array<Entry> m_entries;
    TextureViewCacheStats2D m_stats{};
};

} // namespace nova::render
